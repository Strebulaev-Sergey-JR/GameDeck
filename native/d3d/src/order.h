// Where in a frame the scene is over and what lies upon it begins.
//
// A scene may be drawn smaller than the game asked for, text may not. Nothing says which is which, but
// nearly all games go the same way: they draw their scene, send all of it through some effects, and draw
// what the player reads over the result. So a frame is seen here as effects, each of which looks at a
// picture drawn before it and covers all of another, and as things, which is all else. What comes behind
// the last effects is learnt from the frames before, and the next ones are drawn by it.
//
// When it is not sure things are drawn as large as the game asked for, and at once; to have them smaller
// it takes several frames that agree, and more of them each time that was wrong.
//
// The last effect itself may be drawn small or large, as nothing that is read has come yet. Large is better,
// but not where it is dear: then only what it has made is made large, before the first thing is drawn upon it.
//
// Nothing here knows of a graphics chip, so that it can be tried out with frames that are made up.
#pragma once
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gd {

class Order {
public:
    struct Effect {
        uint64_t key = 0;         // the same in every frame
        const void* to = nullptr;  // the picture it draws into
        bool replaces = false;    // what was there before is gone; else it only lays something over it
        bool fixed = false;       // that picture is about as large as the screen, but of a size that stays
        bool tones = false;       // out of light of any strength it makes what a screen can show
        bool dear = false;        // it takes far longer than making a picture large does
    };

    // Each of these is told before it is drawn. True when this very draw is the first after the scene.
    bool effect(const Effect& e) {
        // A program that draws for long without showing anything has no frames.
        if (events_.size() >= 200) return false;
        uint64_t nth = 0;
        for (auto& o : events_) nth += o.key == e.key;
        Event& now = events_.emplace_back();
        static_cast<Effect&>(now) = e;
        now.place = (e.key ^ (nth + 1) * 0x9E3779B97F4A7C15ull) * 0xD6E8FEB86659FD93ull;
        // What is drawn there from now on comes after it.
        since(e.to) = events_.size();
        const bool starts = known_[now.place].starts;
        if (e.dear && (late_ || (over_ ? !upon_ : starts))) {
            late_ = true;
            over_ = false;
            return false;
        }
        return !over_ && (starts || late_) && (over_ = true);
    }
    // The same for what is drawn into something as large as the screen, or onto [screen]. [anew]: nothing of
    // what was there before is left.
    bool thing(uint32_t triangles, const void* to, bool anew, bool screen) {
        triangles = std::min(triangles, 1000u);
        if (screen) screenThings_++, screenTriangles_ += triangles;
        const bool begins = late_ && !over_;
        over_ |= begins;
        upon_ |= over_;
        // A picture of the scene may be made on the way, for water to look at. What is drawn into the scene
        // itself then has nothing to do with that.
        size_t& after = since(to);
        if (anew) after = events_.size();
        if (!after) {
            first_++;
            return begins;
        }
        Event& e = events_[after - 1];
        e.things++;
        e.triangles += triangles;
        return begins || (!over_ && !known_[e.place].small && (over_ = upon_ = true));
    }

    // Whether the scene of this frame is over.
    bool over() const { return over_; }

    // Whether what the player reads lies upon the scene, rather than in it. It may well be gone for a while.
    bool apart() const { return apart_; }

    void frameEnds() {
        const size_t begins = beginning(), last = std::min(begins, events_.size());
        uint32_t things = 0, triangles = 0;
        for (size_t i = last; i < events_.size(); i++) things += events_[i].things, triangles += events_[i].triangles;
        if (much(things, triangles) || much(screenThings_, screenTriangles_)) {
            without_ = 0;
            with_ = std::min(with_ + 1, SURE);
        } else if (++without_ >= LONG) {
            with_ = 0;
        }
        apart_ = with_ >= SURE;
        if (!gone(begins)) learn(begins);
        if (known_.size() > 500) known_.clear();
        events_.clear();
        pictures_.clear();
        first_ = screenThings_ = screenTriangles_ = 0;
        over_ = late_ = upon_ = false;
    }

private:
    struct Event : Effect {
        uint64_t place = 0;  // its key, and how often that had come in the frame before
        uint32_t things = 0, triangles = 0;
    };
    struct Known {
        bool starts = false;  // what comes after the scene begins with it
        bool small = false;   // what follows it is still a part of the scene
        uint32_t agree = 0, needed = 8;
        uint32_t idle = 0;    // how often nothing followed it though something came later
    };
    static constexpr uint32_t SURE = 60, LONG = 1800;  // frames

    // Whether what always came after the scene is only not there just now, so that it seems to begin earlier.
    bool gone(size_t begins) const {
        const auto known = [&](size_t i) {
            const auto k = known_.find(events_[i].place);
            return k == known_.end() ? Known() : k->second;
        };
        if (!apart_ || begins >= events_.size() || !known(begins).small) return false;
        for (size_t i = begins + 1; i < events_.size(); i++)
            if (known(i).starts) return true;
        return false;
    }
    void learn(size_t begins) {
        const size_t last = std::min(begins, events_.size());
        for (size_t i = 0; i < last; i++) {
            bool followed = false;
            for (size_t k = i; k < last; k++) followed |= events_[k].things != 0;
            Known& k = known_[events_[i].place];
            if (followed && !k.small && ++k.agree >= k.needed) {
                k.small = true;
                k.starts = false;
            }
            // One that nothing follows says little: what the player reads may just not be there. But when that
            // is seen to begin later it no longer begins here, unless something is drawn here again.
            if (!followed && k.starts && begins < events_.size() && ++k.idle >= 8) k.starts = false;
        }
        if (begins < events_.size()) {
            Known& k = known_[events_[begins].place];
            if (k.small) k.needed = std::min(k.needed * 2, 1000u);
            k.starts = true;
            k.small = false;
            k.agree = k.idle = 0;
        }
    }

    // More than a pointer, or a black sheet that comes and goes.
    static bool much(uint32_t things, uint32_t triangles) { return things >= 4 || triangles >= 40; }

    // Whether anything was drawn upon the picture an effect made, or upon what was laid over that.
    bool drawnUpon(size_t effect) const {
        for (size_t i = effect; i < events_.size(); i++)
            if (events_[i].things && events_[i].to == events_[effect].to) return true;
        return false;
    }

    // How many effects there had been when a picture was last begun, or gone over by one.
    size_t& since(const void* picture) {
        for (auto& p : pictures_)
            if (p.first == picture) return p.second;
        return pictures_.emplace_back(picture, events_.size()).second;
    }

    // With which effect of this frame that begins which comes after the scene; their number when with none.
    size_t beginning() const {
        const size_t count = events_.size();
        uint32_t all = first_;
        size_t toned = 0;
        for (size_t i = 0; i < count; i++) {
            all += events_[i].things;
            if (events_[i].tones) toned = i;
        }
        // The last one that things follow. But some games send what the player reads through an effect as
        // well, and draw a pointer over that: then it is an earlier one, if there is not much behind it.
        size_t found = count;
        uint32_t left = 0, triangles = 0, before = 0;
        bool enough = false;
        for (size_t i = count; i-- > toned;) {
            left += events_[i].things;
            triangles += events_[i].triangles;
            if (!events_[i].replaces || left == before) continue;
            // A copy that haze or water looks at while the scene goes on where it was: what comes behind it is not upon it.
            if (!drawnUpon(i)) continue;
            if (found != count && left * (enough ? 8 : 3) > all) break;
            // With next to nothing before it, it is the scene that begins there.
            if ((all - left) * 10 < all) break;
            found = i;
            before = left;
            enough = much(left, triangles);
        }
        if (found == count) {
            // Something was laid over the scene and things over that. One leaf in front of a haze is none of those.
            left = triangles = 0;
            for (size_t i = count; i-- > toned;) {
                left += events_[i].things;
                triangles += events_[i].triangles;
                if (much(left, triangles) && (all - left) * 10 >= all) return i;
            }
            return count;
        }
        // Once the picture has gone through one that keeps its size there is no use in making it smaller again.
        for (size_t i = found; i > toned && !events_[i - 1].things; i--)
            if (events_[i - 1].fixed && events_[i - 1].replaces) found = i;
        return found;
    }

    std::vector<Event> events_;
    std::vector<std::pair<const void*, size_t>> pictures_;
    std::unordered_map<uint64_t, Known> known_;
    uint32_t first_ = 0;  // things before any effect
    uint32_t screenThings_ = 0, screenTriangles_ = 0;
    uint32_t with_ = 0, without_ = 0;  // frames in which something lay upon the scene, and since the last of them
    bool over_ = false, apart_ = false;
    bool late_ = false;  // the scene is over but for dear effects, and whatever else comes is large
    bool upon_ = false;  // something was drawn upon it
};

}  // namespace gd
