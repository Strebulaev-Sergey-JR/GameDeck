// Where the time of a frame goes, for the app's report: to the game, to the thread that records, to
// the chip, or to waiting for one of them. Costs next to nothing, so it is always on.
#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace gd::meter {

enum Part : uint32_t {
    Behind,  // the game waits in Present for the frames it is ahead of
    Held,    // the game is held back, for its next frame to begin no sooner than it must
    Asked,   // the game waits for what it reads back or writes over
    Paced,   // a frame is kept, for all of them to be seen equally long
    Idle,    // the recording thread has nothing to do
    Screen,  // the recording thread waits for a picture of the screen
    Chip,    // the recording thread waits for the chip
    Made,    // the recording thread has a pipeline made, or waits for it
    Drawn,   // the chip is at work
    PARTS
};
enum Number : uint32_t {
    Submissions,
    Passes,
    Draws,
    Dispatches,
    Pipelines,
    Answer,     // from the game's beginning of a frame to its end on the chip
    // Why a frame went to the chip in more than one piece: the game wished it, or asked for something that
    // was only just drawn, or the screen had no picture free. Else it was that the chip had nothing to do.
    Wished,
    Questions,
    Roomless,
    Vain,       // draws left out because nothing would have come of them
    Shorter,    // draws with a shader made for the numbers they have
    Partly,     // textures that were drawn while only a part of them was there
    NUMBERS
};

inline std::atomic<uint64_t> parts[PARTS];  // in ticks of the clock, Drawn in nanoseconds; they only grow
inline std::atomic<uint32_t> numbers[NUMBERS];
// Set when a frame could not be shown because there is no window to see it in: its time says nothing.
inline std::atomic<bool> unseen = false;
// How large scenes are drawn, in hundredths of each side.
inline std::atomic<uint32_t> scene = 100;
// Whether what the player reads cannot be told from the scene, which is then not made as small as it might be.
inline std::atomic<bool> together = false;
// For how long at most one was drawn like that without a pause, in milliseconds.
inline std::atomic<uint32_t> partly = 0;
// For how many pictures of the screen a frame may take, which the size of the scenes is chosen for.
inline std::atomic<uint32_t> aim = 1;
// How fast the chip runs: in millions of steps a second, 0 where that cannot be told, and in hundredths of the
// fastest it was yet.
inline std::atomic<uint32_t> clock = 0, speed = 0;
// How many pictures the screen shows a second, as far as is known.
inline std::atomic<uint32_t> rate = 0;
// How many times the figures were written down, for whoever adds something to each of them.
inline std::atomic<uint32_t> period = 0;

inline void count(Number n, uint32_t by = 1) { numbers[n].fetch_add(by, std::memory_order_relaxed); }
inline LONGLONG now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
inline LONGLONG second() {
    static const LONGLONG ticks = [] {
        LARGE_INTEGER t;
        QueryPerformanceFrequency(&t);
        return t.QuadPart;
    }();
    return ticks;
}
inline LONGLONG micros(LONGLONG ticks) { return ticks * 1000000 / second(); }

// Whether since [from] no thread of the program ran for a while. Android stops a game that is out of
// sight, and what it was waiting for then is nobody's fault.
bool stoppedSince(LONGLONG from);

class Span {
public:
    explicit Span(Part part) : part_(part), start_(now()) {}
    ~Span() {
        const LONGLONG time = now() - start_;
        if (time > second() / 2 && stoppedSince(start_)) return;
        parts[part_].fetch_add(uint64_t(time), std::memory_order_relaxed);
    }
    Span(const Span&) = delete;

private:
    Part part_;
    LONGLONG start_;
};

// Whether the figures are written down more often than in a game that is played, as a test does.
bool often();
// Whether anybody reads the figures.
bool wanted();
// Called by the game's thread for each frame. Every so often it writes down how the time went.
void frame(uint32_t width, uint32_t height);
// What the passes of one frame took, in the words of the renderer, to go with the next figures.
void sampled(std::string passes);
// A frame that the chip is done with: how long it was at work on it, what was in it and how fast the chip ran, in
// hundredths. The longest of them goes with the next figures, as one that took far longer than the others says
// little in the average.
void worked(uint32_t micros, uint32_t draws, uint32_t passes, uint32_t speed);
// The same for the draws that took the chip most in the passes that did.
void sampledDraws(std::string draws);
// Scenes are drawn at another size from now on, in hundredths, and the word that says why.
void sized(uint32_t size, const char* why);

}  // namespace gd::meter
