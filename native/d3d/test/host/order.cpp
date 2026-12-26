// Where the scene of a frame ends, with frames made up for it.
#include "../../src/order.h"

#include <cstdio>
#include <string>

static int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) failures++, printf("%s:%d: not so: %s\n", __FILE__, __LINE__, #condition); \
    } while (0)

// A frame, written down. A number is so many things, a small letter an effect that makes a new picture of the
// last one, into which things are drawn from then on, and a capital one that lays something over the last. Behind
// a letter * says that it ends light of any strength, _ that its picture keeps its size, and ~ that the picture
// is only looked at later, $ that it is dear; behind a number ! says that these are drawn into an empty picture of their own.
//
// Tells for each of these whether it was drawn as large as the game asked for (#) or may be smaller (.), and ?
// for things of which only the latter are large.
static std::string draw(gd::Order& order, const std::string& frame) {
    static const char pictures[256] = {};
    const char* into = &pictures[0];
    std::string sizes;
    for (size_t i = 0; i < frame.size(); i++) {
        const char c = frame[i];
        if (c == ' ') continue;
        if (c >= '0' && c <= '9') {
            size_t end = 0;
            const int things = std::stoi(frame.substr(i), &end);
            i += end - 1;
            const bool own = i + 1 < frame.size() && frame[i + 1] == '!';
            i += own;
            int large = 0;
            for (int k = 0; k < things; k++) order.thing(2, own ? &pictures[1] : into, own && !k, false), large += order.over();
            sizes += !large ? '.' : large == things ? '#' : '?';
            continue;
        }
        gd::Order::Effect e;
        e.key = uint64_t(c);
        e.replaces = c >= 'a';
        for (; i + 1 < frame.size() && (frame[i + 1] == '_' || frame[i + 1] == '*' || frame[i + 1] == '~' || frame[i + 1] == '$'); i++) {
            e.dear |= frame[i + 1] == '$';
            e.fixed |= frame[i + 1] == '_';
            e.tones |= frame[i + 1] == '*';
            if (frame[i + 1] == '~') e.to = &pictures[2];
        }
        if (!e.to) e.to = into = e.replaces ? &pictures[size_t(c)] : into;
        order.effect(e);
        sizes += order.over() ? '#' : '.';
    }
    order.frameEnds();
    return sizes;
}

// What becomes of a frame that comes again and again.
static std::string settled(gd::Order& order, const std::string& frame, int times = 100) {
    std::string sizes;
    for (int i = 0; i < times; i++) sizes = draw(order, frame);
    return sizes;
}
static std::string settled(const std::string& frame) {
    gd::Order order;
    return settled(order, frame);
}

#define SIZES(given, wanted) \
    do { \
        if (const std::string is = given; is != (wanted)) failures++, printf("%s:%d: %s is %s\n", __FILE__, __LINE__, #given, is.c_str()); \
    } while (0)

int main() {
    {
        // A scene, its glow, a picture that keeps its size, two more effects, what the player reads, one last
        // effect and the screen. Nothing small is looked at behind the one that keeps its size.
        gd::Order order;
        const std::string frame = "107 96 b c_ d e 16 f g";
        SIZES(settled(order, frame), "....#####");
        CHECK(order.apart());
        // Buttons that are not there for a while change nothing, and are sharp when they come back.
        SIZES(settled(order, "107 96 b c_ d e f g", 300), "....####");
        CHECK(order.apart());
        SIZES(draw(order, frame), "....#####");
        settled(order, "107 96 b c_ d e f g", 2000);
        CHECK(!order.apart());
        SIZES(draw(order, frame), "....#####");
        // One effect more or less, and at worst more is drawn large than need be, for a few frames.
        for (const char* other : {"107 96 b h c_ d e 16 f g", "107 96 b d e 16 f g", "107 96 b c_ d d e 16 f g"}) {
            const std::string first = draw(order, other), later = settled(order, other);
            CHECK(first[first.size() - 3] == '#' && later[later.size() - 3] == '#');
            CHECK(first.substr(0, 3) == "..." && later.substr(0, 3) == "...");
        }
    }
    {
        // Right from the first frame on nothing that may be text is drawn smaller.
        gd::Order order;
        SIZES(draw(order, "200 a b 30 c"), "...##");
        SIZES(draw(order, "200 a b 30 c"), "..###");
    }
    {
        // The scene goes onto the screen, and all else over it.
        gd::Order order;
        SIZES(settled(order, "300 a 50"), ".##");
        CHECK(order.apart());
        // Only a pointer is drawn there: what the player reads is likely part of the scene.
        gd::Order pointer;
        settled(pointer, "300 a 2");
        CHECK(!pointer.apart());
        // All in one go.
        gd::Order one;
        SIZES(settled(one, "300 a"), "..");
        CHECK(!one.apart());
    }
    // What the player reads goes through an effect too, and a pointer over that. Even if it is a line or two of text.
    SIZES(settled("200 a b 20 c d 2"), "..#####");
    SIZES(settled("200 a b 10 c d 8"), "..#####");
    // A dear effect at the end is drawn small, and only what comes upon it large.
    SIZES(settled("200 a b$ 30 c"), "...##");
    SIZES(settled("200 a b$ c$ 30 d"), "....##");
    SIZES(settled("107 96 b c_ d e$ 16 f g"), "....#.###");
    {
        gd::Order order;
        settled(order, "200 a b$ 30 c");
        SIZES(draw(order, "200 a b$ c"), "...#");
        SIZES(draw(order, "200 a b$ 30! c"), "...##");
    }
    // Haze looks at a copy of the scene, and the scene goes on where it was, with a leaf or two before that haze. However
    // many of them there are, nothing of it is large before the game draws what the player reads.
    for (const char* leaves : {"", "1 ", "5 "})
        for (const char* text : {"13 ", "30 "}) {
            const std::string frame = std::string("106 g~ 95 X ") + leaves + "h~ H b c_ d e$ " + text + "f g", sizes = settled(frame);
            SIZES(sizes, *leaves ? ".........#.###" : "........#.###");
        }
    {
        // Nor when there is nothing to read for a while, be it a short or a long one, and it is sharp when it comes back.
        gd::Order order;
        const std::string frame = "106 g~ 95 X 1 h~ H b c_ d e$ 13 f g", without = "106 g~ 95 X 1 h~ H b c_ d e$ f g";
        settled(order, frame);
        for (int frames : {30, 400, 3000}) {
            SIZES(settled(order, without, frames), ".........#.##");
            SIZES(settled(order, frame, 30), ".........#.###");
        }
    }
    // But not when what the player reads goes through it.
    SIZES(settled("200 a b 20 c$ d 2"), "..#####");
    // Light of any strength until an effect ends that: before it there is nothing to read.
    SIZES(settled("150 a 60 b c* 40 d"), "....###");
    // Something drawn before is the background of the scene. It is no reason to have all of that large.
    SIZES(settled("a 200 b"), "...");
    SIZES(settled("3 a 200 b 25 c"), "...###");
    SIZES(settled("200 a 45 b 20 c"), "...###");
    // Only laid over the scene, in the same picture.
    SIZES(settled("200 A 20 b"), ".###");
    // Water looks at a copy of the scene, into which nothing is drawn. The scene goes on in its own picture.
    SIZES(settled("120 a~ 90 b 20 c"), "...###");
    {
        gd::Order order;
        SIZES(settled(order, "120 a~ 90 b"), "....");
        CHECK(!order.apart());
    }
    // What the player reads has a picture of its own, which is laid over the scene at the end.
    SIZES(settled("200 a 20! A"), ".###");
    {
        // Where it was held to begin at first it no longer does once it is seen to begin later.
        gd::Order order;
        SIZES(settled(order, "200 a~ 10! B"), ".###");
        SIZES(settled(order, "200 a~ b c 20 d"), "...###");
        // But something that is drawn there again may be text.
        SIZES(draw(order, "200 a~ 10! B"), "..##");
    }
    {
        // Half of the scene comes behind an effect. That does not become text when the text goes.
        gd::Order order;
        SIZES(settled(order, "100 a 60 b 16 c"), "...###");
        SIZES(settled(order, "100 a 60 b c", 500), "...##");
        SIZES(draw(order, "100 a 60 b 16 c"), "...###");
    }
    {
        // The first layer over the scene and the last effect come and go, each for itself: all that is drawn
        // after the scene stays large, and the scene and what it goes through stay as they are.
        gd::Order order;
        const char* const frames[] = {"107 96 b c_ d e 1 16 f", "107 96 b c_ d 1 16 f", "107 96 b c_ d e 16 f", "107 96 b c_ d 16 f"};
        settled(order, frames[0]);
        int others = 0;
        for (int i = 0; i < 6000; i++) {
            const std::string sizes = draw(order, frames[(i / 7 + i / 300) % 4]);
            others += sizes.substr(0, 4) != "...." || sizes.find_first_not_of('#', 4) != std::string::npos;
        }
        CHECK(others == 0);
        CHECK(order.apart());
    }
    {
        // Something that is now a part of the scene and now is not does not make sizes jump for long.
        gd::Order order;
        int jumps = 0;
        char last = '.';
        for (int i = 0; i < 6000; i++) {
            const std::string sizes = draw(order, i % 20 < 10 ? "100 a 60 b 20 c" : "100 a 60 c");
            jumps += i > 3000 && sizes[2] != last;
            last = sizes[2];
        }
        printf("info: %d jumps in 3000 frames that change every ten\n", jumps);
        CHECK(jumps <= 6);
    }
    printf("%d failed\n", failures);
    return failures != 0;
}
