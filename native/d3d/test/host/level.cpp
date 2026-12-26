// How large a scene is drawn, against chips made up for it.
#include "../../src/level.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <iterator>
#include <vector>

static int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) failures++, printf("%s:%d: not so: %s\n", __FILE__, __LINE__, #condition); \
    } while (0)

struct Run {
    std::vector<uint32_t> levels;
    // The rest over the second half: [late] are frames that took longer than was aimed at.
    uint32_t steps = 0, aims = 0, last = 0, aim = 0, late = 0;
};

struct Made {
    uint32_t frames, period, lowest = 2;
    uint32_t game = 0;    // what the game takes for a frame
    uint32_t others = 0;  // and what something else does, of which nobody knows
    bool slow = false;    // the chip runs slower when it has little to do
    // It does so in the steps of a real one, and its speed is measured; from a third of the way on that may be all there is.
    bool steps = false;
    float most = 1;
};

// [work]: what a frame takes whatever its size, and what goes with it, in microseconds.
static Run play(const Made& made, const std::function<std::pair<float, float>(uint32_t)>& work) {
    gd::Level level;
    Run run;
    uint32_t onTheWay[2] = {}, noise = 1;
    constexpr float STEPS[] = {0.287f, 0.417f, 0.538f, 0.704f, 0.92f, 1};
    float clock = 1, load = 0, seen[2] = {1, 1};
    for (uint32_t i = 0; i < made.frames; i++) {
        const uint32_t drawn = onTheWay[0];
        onTheWay[0] = onTheWay[1];
        onTheWay[1] = level.now();
        noise = noise * 1103515245 + 12345;
        const float side = gd::Level::SIDES[drawn], shake = 1 + float(noise >> 16 & 255) / 255 * 0.08f - 0.04f;
        const float time = float(level.aim() * made.period);
        auto [fixed, whole] = work(i);
        float busy = (fixed + whole * side * side) * shake;
        if (made.slow && busy < time * 0.7f) busy = std::min(busy * 1.6f, time * 0.75f);
        if (made.steps) {
            if (load > 0.9f) clock = *std::upper_bound(std::begin(STEPS), std::end(STEPS) - 1, clock);
            else if (const auto now = std::lower_bound(std::begin(STEPS), std::end(STEPS), clock - 0.01f); load < 0.6f && now != std::begin(STEPS) && load * clock / now[-1] < 0.85f) clock = now[-1];
            const float runs = i >= made.frames / 3 ? std::min(clock, made.most) : clock;
            busy /= runs;
            load += (busy / std::max(busy, time) - load) / 8;
            // Once in a while, and not quite right.
            if (i % 120 == 0) seen[1] = seen[0], seen[0] = runs * (0.98f + float(noise >> 8 & 15) / 15 * 0.04f);
        }
        const uint32_t interval = std::max({uint32_t(busy), made.period, made.game, made.others});
        const uint32_t before = level.now(), aim = level.aim();
        level.frame({uint32_t(busy), interval, made.period, made.game, drawn, std::min(std::max(seen[0], seen[1]), 1.f)}, made.lowest);
        run.levels.push_back(level.now());
        if (i < made.frames / 2) continue;
        run.steps += level.now() != before;
        run.aims += level.aim() != aim;
        run.late += busy > time;
        run.last = level.now();
        run.aim = level.aim();
    }
    return run;
}

int main() {
    // A quick chip draws everything as it is.
    Run r = play({6000, 11111}, [](uint32_t) { return std::pair(2000.f, 6000.f); });
    for (uint32_t l : r.levels) CHECK(l == 0);
    // Too much for it by a half: it goes down, stays there, and is in time.
    r = play({20000, 11111}, [](uint32_t) { return std::pair(3000.f, 13000.f); });
    CHECK(r.last >= 1 && r.aim == 1);
    CHECK(r.steps <= 6);
    CHECK(r.late < 400);
    // Every picture of the screen can only be had at the smallest size: then that is what it takes.
    r = play({20000, 16667}, [](uint32_t) { return std::pair(2000.f, 27000.f); });
    CHECK(r.last == 2 && r.aim == 1 && r.steps <= 2);
    CHECK(r.late < 400);
    // It cannot be had at all: the scene is as large as is in time for every second one, and no smaller.
    r = play({40000, 16667}, [](uint32_t) { return std::pair(15000.f, 30000.f); });
    CHECK(r.last >= 1 && r.aim == 2);
    CHECK(r.steps <= 12 && r.aims == 0);
    CHECK(r.late < 400);
    // Nor when it may not be made smaller than one step because of what is in it.
    r = play({20000, 16667, 1}, [](uint32_t) { return std::pair(3000.f, 40000.f); });
    CHECK(r.last <= 1 && r.aim == 2);
    CHECK(r.late < 400);
    // So slow that not even every second one can be had. Each frame counts, but figures are not to turn into blocks.
    for (auto work : {std::pair(40000.f, 60000.f), std::pair(22000.f, 69000.f), std::pair(5000.f, 200000.f)}) {
        r = play({20000, 16667}, [&](uint32_t) { return work; });
        CHECK(r.last == 2 && r.aim == 2 && r.steps == 0);
    }
    // And where a size hardly brings any it is not smaller for nothing.
    r = play({20000, 16667}, [](uint32_t) { return std::pair(45000.f, 8000.f); });
    CHECK(r.last <= 2);
    // A size that brings many more frames is had soon after a menu in which no size brought any.
    r = play({9000, 16667}, [](uint32_t i) { return i < 3000 ? std::pair(45000.f, 1000.f) : std::pair(12000.f, 47000.f); });
    CHECK(r.levels[3150] == 2 && r.last == 2 && r.steps == 0);
    // As it is where no aim can be had before or after.
    r = play({9000, 16667}, [](uint32_t i) { return i < 3000 ? std::pair(45000.f, 1000.f) : std::pair(30000.f, 45000.f); });
    CHECK(r.levels[3150] == 2 && r.last == 2 && r.steps == 0);
    r = play({6000, 16667, 1}, [](uint32_t) { return std::pair(40000.f, 60000.f); });
    CHECK(r.last == 1 && r.steps == 0);
    // The game itself is slower than the chip: nothing would be gained.
    r = play({6000, 11111, 2, 33000}, [](uint32_t) { return std::pair(3000.f, 12000.f); });
    CHECK(r.last == 0 && r.steps == 0);
    // It is a little slower than the screen, and the chip much: only as small as the game can make use of.
    r = play({20000, 16667, 2, 17400}, [](uint32_t) { return std::pair(5000.f, 27000.f); });
    CHECK(r.last == 2 && r.aim == 1);
    // The frames wait for something that does not get quicker with their size, whatever that is.
    r = play({60000, 16667, 2, 5000, 22000}, [](uint32_t) { return std::pair(3000.f, 22000.f); });
    uint32_t small = 0;
    for (uint32_t l : r.levels) small += l != 0;
    CHECK(small < 6000);
    CHECK(r.last == 0);
    // All of the time goes to something that has nothing to do with the size: it is not kept small for that.
    r = play({20000, 11111}, [](uint32_t) { return std::pair(16000.f, 100.f); });
    small = 0;
    for (uint32_t l : r.levels) small += l != 0;
    CHECK(small < 1000);
    // Nothing in it can be drawn smaller.
    r = play({6000, 11111, 0}, [](uint32_t) { return std::pair(3000.f, 40000.f); });
    CHECK(r.last == 0);
    // A heavy scene, and then a light one: it comes back to what the game wanted, also when the chip slows down.
    for (bool slow : {false, true}) {
        for (float fixed : {4000.f, 14000.f}) {
            r = play({40000, 16667, 2, 0, 0, slow}, [&](uint32_t i) { return i < 4000 ? std::pair(fixed, 26000.f) : std::pair(2000.f, 6000.f); });
            CHECK(r.levels[3999] >= 1);
            CHECK(r.last == 0 && r.aim == 1);
            CHECK(r.steps <= 2);
        }
        // And the other way round: frames that were there for every picture are for every second one.
        r = play({40000, 16667, 2, 0, 0, slow}, [](uint32_t i) { return i < 4000 ? std::pair(2000.f, 6000.f) : std::pair(18000.f, 24000.f); });
        CHECK(r.levels[3999] == 0);
        CHECK(r.aim == 2 && r.last >= 1);
        CHECK(r.aims <= 6);
    }
    // However long the heavy one was, and whatever it learnt there, it takes some seconds and then stays.
    for (uint32_t period : {8333u, 11111u, 16667u})
        for (uint32_t heavy : {300u, 2000u, 9000u})
            for (auto work : {std::pair(4000.f, 26000.f), std::pair(14000.f, 26000.f), std::pair(2500.f, 60000.f), std::pair(22000.f, 69000.f), std::pair(8000.f, 90000.f),
                              std::pair(4000.f, 48000.f), std::pair(3000.f, 20000.f)}) {
                r = play({heavy + 6000, period}, [&](uint32_t i) { return i < heavy ? work : std::pair(2500.f, 4000.f); });
                uint32_t last = 0, ups = 0;
                for (uint32_t i = heavy + 4; i < r.levels.size(); i++) {
                    if (r.levels[i]) last = i - heavy;
                    ups += r.levels[i] < r.levels[i - 1];
                }
                if (last > 700) printf("after %u of %.0f and %.0f at %u it took %u\n", heavy, double(work.first), double(work.second), period, last);
                CHECK(last <= 700);
                CHECK(ups <= 5);
            }
    // Also when the chip lowers its clock as soon as there is less to do and so is busy for as long as before.
    for (uint32_t period : {8333u, 11111u, 16667u})
        for (uint32_t heavy : {2000u, 9000u})
            for (auto work : {std::pair(4000.f, 26000.f), std::pair(14000.f, 26000.f), std::pair(2500.f, 60000.f), std::pair(8000.f, 90000.f), std::pair(3000.f, 20000.f)}) {
                r = play({.frames = heavy + 10000, .period = period, .steps = true}, [&](uint32_t i) { return i < heavy ? work : std::pair(2500.f, 4000.f); });
                uint32_t last = 0;
                for (uint32_t i = heavy + 4; i < r.levels.size(); i++)
                    if (r.levels[i]) last = i - heavy;
                if (last > 900) printf("after %u of %.0f and %.0f at %u it took %u with a chip that slows down\n", heavy, double(work.first), double(work.second), period, last);
                CHECK(last <= 900);
            }
    // And one that is held at a third of its speed is not taken for one with time over.
    for (float most : {1.f, 0.3f})
        for (uint32_t period : {8333u, 11111u, 16667u})
            for (float whole = 4000; whole < 60000; whole += 2000) {
                r = play({.frames = 40000, .period = period, .steps = true, .most = most}, [&](uint32_t) { return std::pair(2500.f, whole); });
                if (r.steps > 16 || r.aims > 6) printf("with %.0f at %u and %.1f of the clock there are %u steps and %u aims\n", double(whole), period, double(most), r.steps, r.aims);
                CHECK(r.steps <= 16);
                CHECK(r.aims <= 6);
            }
    // Between two steps it does not go to and fro, nor between two aims.
    for (uint32_t period : {8333u, 11111u, 16667u})
        for (float whole = 9000; whole < 60000; whole += 500) {
            r = play({40000, period}, [&](uint32_t) { return std::pair(2500.f, whole); });
            if (r.steps > 16 || r.aims > 6) printf("with %.0f at %u there are %u steps and %u aims, the last at %u for %u\n", double(whole), period, r.steps, r.aims, r.last, r.aim);
            CHECK(r.steps <= 16);
            CHECK(r.aims <= 6);
            CHECK(r.last == 2 || r.late < 2000);
        }
    printf("%d failed\n", failures);
    return failures != 0;
}
