// How large a scene is drawn, for the chip to be done with its frames when the screen wants them.
//
// A screen shows pictures at a beat of its own, so it is of no use to be a little quicker than every second
// of them and not quick enough for each. A scene is drawn as large as is in time for each picture of the
// screen; where that cannot be had however small it is, for every second, and so on.
//
// Figures and lines as thin as theirs turn into blocks when a scene is very small. So however late frames are,
// a scene keeps a little over seven tenths of each side.
//
// The size goes in steps, and down quickly but up slowly: a step costs new images, and one that has to be
// taken back at once is seen. What a step will bring is reckoned from what the last one brought, as a part
// of each frame's work has nothing to do with the size.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gd {

class Level {
public:
    static constexpr uint32_t COUNT = 3;
    // Of each side.
    static constexpr float SIDES[COUNT] = {1, 0.85f, 0.72f};

    // A frame that is over, in microseconds.
    struct Frame {
        uint32_t busy = 0, interval = 0;  // how long the chip was at work on it, and how long after the one before it was done
        uint32_t period = 0, game = 0;    // how long the screen shows a picture, and the game takes for a frame when nothing keeps it
        uint32_t drawnAt = 0;             // at which level it was drawn
        float speed = 1;                  // how fast the chip ran, of the fastest it ever did
    };

    uint32_t now() const { return level_; }
    // For how many pictures of the screen a frame may take.
    uint32_t aim() const { return aim_; }

    // Why the level is what it is now, in a word.
    const char* why() const { return why_; }

    // [lowest]: the last level there may be, 0 when nothing in the frame can be drawn smaller.
    void frame(const Frame& f, uint32_t lowest) {
        lowest = std::min(lowest, COUNT - 1);
        period_ = float(f.period);
        game_ += (float(f.game) - game_) / (game_ > 0 ? 16.f : 1.f);
        if (level_ > lowest) return set(lowest, "limit");
        // Frames that were on their way when the level changed, and the first ones after it.
        if (f.drawnAt != level_ || (level_ != from_ && skipped_++ < 4)) return;
        frames_++;
        seen_++;
        speed_ = std::clamp(f.speed, 0.01f, 1.f);
        mean_ += (float(f.busy) - mean_) / float(std::min(seen_, 16u));
        every_ += (float(f.interval) - every_) / float(std::min(seen_, 16u));
        // What was learnt of another place in the game is forgotten by and by.
        share_ += (SHARE - share_) / 4096;
        if (rest_ && !--rest_) share_ = SHARE;
        if (level_ != from_ && seen_ == 16 && learn()) return;
        if (seen_ >= 16 && level_ == from_) {
            // A frame that takes far longer than it did at this very size is one of another place, after a menu for
            // example. What was learnt before says nothing of it.
            const float work = mean_ * speed_;
            if (learnt_ == 0 || work < learnt_) {
                learnt_ = work;
            } else if (work > learnt_ * 1.3f) {
                share_ = SHARE;
                known_ = false;
                rest_ = seen_ = over_ = 0;
                mean_ = every_ = learnt_ = 0;
                return;
            }
        }
        const uint32_t most = std::max(LONGEST / f.period, 1u);
        aim_ = std::min(aim_, most);
        if (!lowest) return;

        const float time = target(aim_);
        // A chip that works for longer than there is, and it is the chip that the game waits for.
        const bool late = float(f.busy) > time * 0.92f && float(f.busy) > float(f.interval) * 0.85f;
        over_ = late ? over_ + 1 : over_ ? over_ - 1 : 0;
        if (over_ >= 20 && !rest_) {
            const float room = level_ != lowest ? 0.95f : 1.08f;
            if (least(lowest) > time * room) {
                if (slower(most, lowest, "unreachable")) return;
                aim_ = most;
                return settle(lowest);
            }
            if (const uint32_t to = down(time, lowest); to != level_) return set(to, "late");
        }
        // It has time over, and yet the frames do not come: they wait for something that no size changes.
        vain_ = level_ && mean_ < time * 0.92f && every_ > time * 1.2f ? vain_ + 1 : 0;
        if (vain_ >= PATIENCE && slower(most, lowest, "others")) return;
        if (aim_ > 1 && quicker(time, lowest)) return;

        if (!level_) return;
        const float next = expected(level_ - 1);
        // A chip with little to do lowers its clock until it is busy for most of the time again. What it could do is
        // seen by its speed. One that is late although it runs slowly is held back by something: it has no more to give.
        const float spare = time * 0.8f;
        const bool easy = mean_ < time * 0.95f && float(f.interval) < time * 1.15f;
        const bool room = next < spare || (easy && next * speed_ < spare);
        // Where its speed is not known, now and then it is worth a try.
        const bool perhaps = next < time * 1.1f && mean_ < time * 0.85f && float(f.interval) < time * 1.15f;
        // How long to wait was learnt in a scene that may be over, after a fight or while something was loaded. When a
        // frame takes clearly less than it did at this very size, that is forgotten.
        if (seen_ >= 16) {
            const float work = mean_ * speed_;
            was_ = std::max(was_, work);
            if (work < was_ * 0.87f) patience_ = PATIENCE / 2, was_ = work;
        }
        calm_ = room ? calm_ + 4 : perhaps ? calm_ + 1 : 0;
        if (calm_ >= patience_ * 4) {
            wentUp_ = frames_;
            // Where there is time for more than the next size it is not gone through one by one.
            const bool two = level_ > 1 && next < time * 0.6f && expected(level_ - 2) < time * 0.6f;
            set(level_ - (two ? 2 : 1), "room");
        }
    }

private:
    static float area(uint32_t level) { return SIDES[level] * SIDES[level]; }
    // What a frame takes at a level, of what it would take at its full size.
    float part(uint32_t level) const { return 1 - share_ + share_ * area(level); }
    float expected(uint32_t level) const { return mean_ * part(level) / part(level_); }
    // The least it can come to. Before a step has shown it the best is hoped for.
    float least(uint32_t lowest) const { return known_ ? expected(lowest) : mean_ * area(lowest) / area(level_); }

    // How long a frame may take to be there for every [aim]th picture of the screen. A game that is itself
    // slower sets the pace, but where that is nearly every so many pictures, that many it will be, see Pace.
    float target(uint32_t aim) const {
        const float time = float(aim) * period_, even = std::ceil(game_ / period_) * period_;
        return game_ <= time ? time : game_ * 1.1f > even ? even : game_;
    }

    // The largest there is time for, or else the smallest there may be.
    uint32_t enough(float time, uint32_t lowest) const {
        for (uint32_t level = 0; level < lowest; level++)
            if (expected(level) <= time * 0.85f) return level;
        return lowest;
    }

    // No aim can be had. Then each frame counts, but only where a size really brings more of them.
    void settle(uint32_t lowest) {
        const float best = least(lowest);
        over_ = 0;
        if (best * 1.1f < mean_) {
            uint32_t to = 0;
            while (to < lowest && expected(to) > best * 1.08f) to++;
            set(known_ ? to : std::min(to, level_ + 2), "best");
        } else if (level_ && known_ && expected(level_ - 1) < best * 1.05f) {
            set(level_ - 1, "useless");
        }
    }

    // Frames are to come more seldom. False when that would not make them come in time either.
    bool slower(uint32_t most, uint32_t lowest, const char* why) {
        vain_ = 0;
        for (uint32_t aim = aim_ + 1; aim <= most; aim++) {
            const float time = target(aim);
            if (time < target(aim_) * 1.05f || least(lowest) > time * 0.95f) continue;
            missed_ = least(lowest) * speed_;
            // When it was only just tried it is not tried again for longer than the last time.
            faith_ = tried_ && frames_ - tried_ < 900 ? std::min(faith_ * 2, 28800u) : PATIENCE;
            aim_ = aim;
            start(enough(time, lowest), why);
            return true;
        }
        return false;
    }

    // Whether frames could come more often than they do, and are to from now on.
    bool quicker(float time, uint32_t lowest) {
        const float wanted = target(aim_ - 1), needed = least(lowest);
        // Here too a chip with little to do is not as slow as it seems.
        const bool sure = needed < wanted * 0.85f || (needed * speed_ < wanted * 0.85f && mean_ < time * 0.95f), perhaps = needed < wanted * 1.2f && mean_ < time * 0.85f;
        hope_ = wanted > time * 0.95f ? 0 : sure ? hope_ + 4 : perhaps ? hope_ + 1 : 0;
        if (hope_ < 4 * (needed * speed_ < missed_ * 0.85f ? PATIENCE : faith_)) return false;
        aim_--;
        tried_ = frames_;
        start(enough(wanted, lowest), "quicker");
        return true;
    }

    uint32_t down(float time, uint32_t lowest) {
        if (level_ >= lowest) return level_;
        // One that went up not long ago waits longer before it does so again.
        patience_ = wentUp_ && frames_ - wentUp_ < 1800 ? std::min(patience_ * 2, 7200u) : PATIENCE;
        uint32_t to = level_ + 1;
        while (to < lowest && to < level_ + 2 && expected(to) > time * 0.82f) to++;
        return to;
    }

    // What the last step has brought. True when it was for nothing and is taken back.
    bool learn() {
        const float now = mean_ / before_, less = (1 - area(level_)) - now * (1 - area(from_));
        known_ = true;
        if (level_ > from_ && now > 0.97f) {
            // It is something else that takes the time.
            rest_ = tired_;
            tired_ = std::min(tired_ * 2, 60000u);
            share_ = LEAST;
            set(from_, "useless");
            return true;
        }
        share_ = std::fabs(less) > 1e-3f ? std::clamp((1 - now) / less, LEAST, 1.f) : SHARE;
        from_ = level_;
        return false;
    }

    void start(uint32_t level, const char* why) {
        over_ = calm_ = hope_ = vain_ = 0;
        // Two steps down at once and no more: what they bring tells better than any reckoning whether to go on.
        set(std::min(level, level_ + 2), why);
    }

    void set(uint32_t level, const char* why) {
        if (level == level_) return;
        why_ = why;
        before_ = std::max(mean_, 1.f);
        from_ = level_;
        level_ = level;
        seen_ = skipped_ = over_ = calm_ = hope_ = vain_ = 0;
        mean_ = every_ = was_ = learnt_ = 0;
    }

    static constexpr uint32_t PATIENCE = 120;
    // Frames that come more seldom than thirty times a second are not made larger for being even: each counts.
    static constexpr uint32_t LONGEST = 34000;
    // How much of a frame's work goes with its size, as long as nothing is known, and what is believed at least.
    static constexpr float SHARE = 0.75f, LEAST = 0.15f;
    uint32_t level_ = 0, from_ = 0;  // now, and where the last step began until it is known what it brought
    uint32_t aim_ = 1;
    uint32_t seen_ = 0, skipped_ = 0, over_ = 0, calm_ = 0, hope_ = 0, vain_ = 0, frames_ = 0, wentUp_ = 0, tried_ = 0;
    uint32_t patience_ = PATIENCE, faith_ = PATIENCE, rest_ = 0, tired_ = 1800;
    float period_ = 16667, game_ = 0;
    float mean_ = 0, every_ = 0, before_ = 1, share_ = SHARE;
    float speed_ = 1;
    float was_ = 0;     // the most a frame would have taken at this level at full speed
    float learnt_ = 0;  // and the least
    float missed_ = 0;  // what the last aim that was given up would have taken at full speed
    bool known_ = false;
    const char* why_ = "none";
};

}  // namespace gd
