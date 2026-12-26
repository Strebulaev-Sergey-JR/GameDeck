#include "meter.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace gd::meter {
namespace {

// Each program has a file of its own there: "name value" pairs, times in microseconds.
const std::string& place() {
    static const std::string path = [] {
        char folder[MAX_PATH];
        const DWORD length = GetEnvironmentVariableA("GAMEDECK_PACE", folder, sizeof folder);
        if (!length || length >= sizeof folder) return std::string();
        return std::string(folder) + "\\" + std::to_string(GetCurrentProcessId());
    }();
    return path;
}

const char* const names[PARTS] = {"behind", "held", "asked", "paced", "idle", "screen", "chip", "made", "drawn"};
const char* const counted[NUMBERS] = {"submissions", "passes", "draws", "dispatches", "pipelines", "answer", "wished", "questions", "roomless", "vain", "shorter", "partly"};

uint64_t microsOf(uint32_t part, uint64_t value) { return part == Drawn ? value / 1000 : value * 1000000 / uint64_t(second()); }

// ---- Whether the program runs at all ----

constexpr DWORD BEAT = 250;  // milliseconds
SRWLOCK beatLock = SRWLOCK_INIT;
LONGLONG beatAt = 0;
struct Stop {
    LONGLONG from, to;
} stops[4];
uint32_t stopCount = 0;

// A thread that does nothing but come by four times a second. Only when every thread is stopped does
// it stay away for long.
void beat() {
    AcquireSRWLockExclusive(&beatLock);
    const LONGLONG t = now(), usual = second() * BEAT / 1000;
    if (beatAt && t - beatAt > usual * 3) stops[stopCount++ % std::size(stops)] = {beatAt, t};
    beatAt = t;
    ReleaseSRWLockExclusive(&beatLock);
}
DWORD WINAPI beats(void*) {
    while (true) {
        beat();
        Sleep(BEAT);
    }
}
bool start(LPTHREAD_START_ROUTINE what) {
    // The library has to stay for as long as the thread does.
    HMODULE self;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<const char*>(&beats), &self)) return false;
    const HANDLE thread = CreateThread(nullptr, 64 << 10, what, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread) CloseHandle(thread);
    return thread;
}
bool startBeats() {
    beat();
    return start(beats);
}

// ---- The figures ----

SRWLOCK lock = SRWLOCK_INIT;
LONGLONG since = 0, last = 0, total = 0;
LONGLONG sizedAt = 0;  // when the size of scenes last changed, and how
std::string sizedWhy;
uint32_t frames = 0, slow = 0;
// What the ever growing figures were at the last frame, and what the frames that count added to them.
uint64_t partsBefore[PARTS], partsOf[PARTS];
uint32_t numbersBefore[NUMBERS], numbersOf[NUMBERS];
// The longest frames, the longest first, with what was waited for in each.
struct Long {
    LONGLONG time;
    uint64_t parts[PARTS];
    uint32_t pipelines;
} longest[3];
std::string passesOf, drawsOf;
struct Worked {
    uint32_t micros, draws, passes, speed;
} hardest;  // for the chip, of the frames since the figures were last written

// ---- Writing them down ----
// The storage may take seconds for a few words while it is busy with something else. No frame waits for that.

SRWLOCK toWriteLock = SRWLOCK_INIT;
CONDITION_VARIABLE somethingToWrite = CONDITION_VARIABLE_INIT;
std::string toWrite;
std::atomic<uint64_t> longestWrite = 0;  // in microseconds, of all so far

DWORD WINAPI writes(void*) {
    while (true) {
        AcquireSRWLockExclusive(&toWriteLock);
        while (toWrite.empty()) SleepConditionVariableSRW(&somethingToWrite, &toWriteLock, INFINITE, 0);
        const std::string text = std::exchange(toWrite, {});
        ReleaseSRWLockExclusive(&toWriteLock);
        const LONGLONG from = now();
        const HANDLE file = CreateFileA(place().c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) continue;
        DWORD written;
        WriteFile(file, text.data(), DWORD(text.size()), &written, nullptr);
        CloseHandle(file);
        longestWrite = std::max(longestWrite.load(), uint64_t(micros(now() - from)));
    }
}

void keep(const Long& frame) {
    for (Long& place : longest) {
        if (frame.time <= place.time) continue;
        std::move_backward(&place, std::end(longest) - 1, std::end(longest));
        place = frame;
        return;
    }
}

}  // namespace

bool wanted() { return !place().empty(); }

// How many seconds pass between two writings of the figures.
static LONGLONG every() {
    static const LONGLONG seconds = [] {
        char value[8];
        const DWORD length = GetEnvironmentVariableA("GAMEDECK_PACE_EVERY", value, sizeof value);
        return LONGLONG(length && length < sizeof value ? std::max(std::atoi(value), 1) : 15);
    }();
    return seconds;
}
bool often() { return every() < 15; }

bool stoppedSince(LONGLONG from) {
    // Whoever is the first to go on finds out.
    AcquireSRWLockExclusive(&beatLock);
    const bool beating = beatAt;
    ReleaseSRWLockExclusive(&beatLock);
    if (!beating) return false;
    beat();
    AcquireSRWLockExclusive(&beatLock);
    const bool stopped = std::any_of(std::begin(stops), std::end(stops), [&](const Stop& s) { return s.to > from; });
    ReleaseSRWLockExclusive(&beatLock);
    return stopped;
}

void sampled(std::string passes) {
    AcquireSRWLockExclusive(&lock);
    passesOf = std::move(passes);
    ReleaseSRWLockExclusive(&lock);
}

void worked(uint32_t micros, uint32_t draws, uint32_t passes, uint32_t speed) {
    AcquireSRWLockExclusive(&lock);
    if (micros > hardest.micros) hardest = {micros, draws, passes, speed};
    ReleaseSRWLockExclusive(&lock);
}

void sampledDraws(std::string draws) {
    AcquireSRWLockExclusive(&lock);
    drawsOf = std::move(draws);
    ReleaseSRWLockExclusive(&lock);
}

void sized(uint32_t size, const char* why) {
    AcquireSRWLockExclusive(&lock);
    sizedAt = now();
    sizedWhy = std::to_string(scene.exchange(size)) + ">" + std::to_string(size) + ":" + why;
    ReleaseSRWLockExclusive(&lock);
}

void frame(uint32_t width, uint32_t height) {
    if (!wanted()) return;
    static const bool beating = startBeats();
    AcquireSRWLockExclusive(&lock);
    const LONGLONG t = now();
    Long one = {t - last, {}, 0};
    uint32_t added[NUMBERS];
    for (uint32_t n = 0; n < PARTS; n++) {
        const uint64_t value = parts[n].load(std::memory_order_relaxed);
        one.parts[n] = value - std::exchange(partsBefore[n], value);
    }
    for (uint32_t n = 0; n < NUMBERS; n++) {
        const uint32_t value = numbers[n].load(std::memory_order_relaxed);
        added[n] = value - std::exchange(numbersBefore[n], value);
    }
    one.pipelines = added[Pipelines];
    // A frame in which the game was stopped, or which nobody could see, is none.
    const bool hidden = unseen.exchange(false, std::memory_order_relaxed);
    if (since && !hidden && !(beating && one.time > second() / 2 && stoppedSince(last))) {
        frames++;
        total += one.time;
        slow += one.time > second() / 20;
        for (uint32_t n = 0; n < PARTS; n++) partsOf[n] += one.parts[n];
        for (uint32_t n = 0; n < NUMBERS; n++) numbersOf[n] += added[n];
        keep(one);
    }
    if (!since) since = t;
    last = t;
    if (t - since < every() * second() || !frames) return ReleaseSRWLockExclusive(&lock);
    static const std::string program = [] {
        char path[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, path, sizeof path - 1);
        std::string name = path;
        name = name.substr(name.find_last_of('\\') + 1);
        std::replace(name.begin(), name.end(), ' ', '_');
        return name;
    }();
    std::string text = "program " + program + " ";
    const auto put = [&](const char* name, uint64_t number) { text += std::string(name) + " " + std::to_string(number) + " "; };
    put("time", uint64_t(micros(total)));
    put("frames", frames);
    put("longest", uint64_t(micros(longest[0].time)));
    put("slow", slow);
    put("width", width);
    put("height", height);
    put("scene", scene);
    if (sizedAt) text += "sized " + sizedWhy + ":" + std::to_string((t - sizedAt) / second()) + " ";
    put("together", together);
    put("rate", rate);
    put("aim", aim);
    put("clock", clock);
    put("speed", speed);
    put("partlyFor", partly.exchange(0, std::memory_order_relaxed));
    put("written", longestWrite);
    for (uint32_t n = 0; n < PARTS; n++) put(names[n], microsOf(n, partsOf[n]));
    for (uint32_t n = 0; n < NUMBERS; n++) put(counted[n], numbersOf[n]);
    if (hardest.micros)
        text += "hardest " + std::to_string(hardest.micros) + ":" + std::to_string(hardest.draws) + ":" + std::to_string(hardest.passes) + ":" +
                std::to_string(hardest.speed) + " ";
    hardest = {};
    // As "time:part=time:part=time,...", of the parts only those that matter.
    text += "worst ";
    for (const Long& l : longest) {
        if (!l.time) break;
        if (&l != longest) text += ",";
        text += std::to_string(micros(l.time));
        for (uint32_t n = 0; n < PARTS; n++)
            if (const uint64_t value = microsOf(n, l.parts[n]); value > uint64_t(micros(l.time)) / 10) text += std::string(":") + names[n] + "=" + std::to_string(value);
        if (l.pipelines) text += ":pipelines=" + std::to_string(l.pipelines);
    }
    if (!passesOf.empty()) text += " sampled " + std::exchange(passesOf, {});
    if (!drawsOf.empty()) text += " dearest " + std::exchange(drawsOf, {});
    since = t;
    total = 0;
    frames = slow = 0;
    std::fill(std::begin(longest), std::end(longest), Long());
    std::fill(std::begin(partsOf), std::end(partsOf), 0);
    std::fill(std::begin(numbersOf), std::end(numbersOf), 0);
    period++;
    ReleaseSRWLockExclusive(&lock);
    static const bool writing = start(writes);
    if (!writing) return;
    AcquireSRWLockExclusive(&toWriteLock);
    toWrite = std::move(text);
    ReleaseSRWLockExclusive(&toWriteLock);
    WakeConditionVariable(&somethingToWrite);
}

}  // namespace gd::meter
