// Runs x86 programs on a 64-bit ARM processor by turning their code into ARM code, a stretch at a time.
//
// Registers of the program live in registers of the processor for good, so nothing is loaded or
// stored between stretches. The places chosen are those that Windows expects on ARM for programs
// of the x64 kind (ARM64EC), so that code of both kinds can call each other.
//
// Flags live in the processor's own flags. The carry is kept the way ARM leaves it after a
// subtraction, which is the opposite of x86, since comparisons are what most flags come from.
// Flags that nobody looks at before they change again are never worked out.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace cpu {

enum class Stop : uint32_t {
    None, Link, Lookup,  // seen only by the runner itself
    Finished,            // came to the address that the caller named
    Breakpoint, Interrupt, Syscall, Trap, DivideError,
    Unknown,             // an instruction that is not known, or code that cannot be read
    Full,                // no room for more translated code
    Stale,               // seen only by the runner: the code is not what it was
    Again,               // seen only by the runner: the code may not be what it was
    Often,               // seen only by the runner: this stretch ran often enough to be worth more work
    Foreign,             // came to code that is not x86
};

struct Registers;

// A thread of the program while none of its code runs.
struct alignas(16) State {
    uint64_t gpr[16] = {};  // in the order x86 numbers them
    uint64_t pc = 0;
    uint64_t address = 0;
    uint32_t nzcv = 1u << 29;
    Stop stop = Stop::None;
    uint64_t parity = 1;  // a value whose lowest byte tells the parity flag
    uint64_t adjust = 0;  // a value whose bit 4 is the adjust flag
    uint64_t link = 0;
    uint64_t segment[2] = {};  // where FS and GS start
    void* table = nullptr;
    uint64_t frame = 0;    // the processor's own stack while code runs
    uint64_t helping = 0;  // not zero while a helper runs, and then where it was called from
    uint32_t once = 0;     // asks for one instruction only, not to be kept
    int32_t direction = 1;
    uint32_t fault = 0;
    uint64_t argument[3] = {};  // for helpers, with what they give back
    uint64_t result = 0;
    uint32_t top = 0;            // of the x87 stack
    uint32_t status = 0;         // of the x87 unit, without the top
    uint32_t control = 0x37F;    // of the x87 unit
    uint32_t vectorControl = 0x1F80;  // MXCSR
    uint64_t rounding = 0;       // the same as the processor has it
    alignas(16) uint8_t operand[16] = {};  // for helpers
    alignas(16) uint8_t vector[16][16] = {};
    uint64_t media[8] = {};  // the numbers of the x87 unit as doubles, or those of MMX
    alignas(16) uint8_t upper[16][16] = {};  // the upper halves of the registers of AVX
    alignas(16) uint8_t spare[16] = {};      // the upper half of what helpers get
    uint64_t written = 0;    // where code that has to look after itself wrote last
    // What ARM code last loaded from an odd address, to store there next.
    uint64_t exclusive = 0, exclusiveValue = 0;
    uint32_t exclusiveSize = 0;
    // Where the calls that have not come back yet are noted down: for each the program's address it
    // returns to, and the translated code for that. The processor foresees where its own returns go,
    // so the program's returns are made to be some as well, if they find there what they expect.
    // Whatever is in the list may be used at any time, so nobody has to keep it in order.
    uint64_t returns = 0;
    // Where the thread goes on instead, if somebody said so while it was stopped among our own code.
    // That is over first, as it may have a lock.
    const Registers* wanted = nullptr;
    // The place in the processor's own code at which the thread was last stopped. Others are told only of the
    // program's place there, and whoever asks where the time goes wants to know the other.
    uint64_t stoppedAt = 0;

    uint32_t flags() const;  // as x86 keeps them
    void setFlags(uint32_t flags);
    void setVectorControl(uint32_t control);  // MXCSR
    // The x87 unit and the vectors in the form of FXSAVE, 512 bytes.
    void saveFloat(uint8_t* to) const;
    void loadFloat(const uint8_t* from);
};

// How the program's code at some place may change once it was read.
enum class Care : uint8_t {
    None,     // only together with all that was mapped there
    Watched,  // word of it comes before, but mostly little really changes
    Loose,    // at any moment, so what was made of it has to look at it each time
};

// The ways to keep the order of memory that x86 promises. Which is the fastest differs between processors.
enum class Loads : uint8_t {
    Acquire,  // what ARM has for this, though it asks for more order than x86
    Newer,    // the loads of ARMv8.3 that ask for just as much
    Fenced,   // plain ones with a fence behind them
};
enum class Stores : uint8_t {
    Release,
    Fenced,  // plain ones with a fence for stores before them
    Barred,  // the same with a fence for everything, which some do faster
};

// How long other ways than the usual one took for some kinds of work, in hundredths of what that takes.
struct OrderCosts {
    static constexpr int WAYS = 6, KINDS = 4;
    static constexpr const char* NAMES[WAYS] = {"fenced loads", "with fenced stores", "with barred stores", "fenced stores", "barred stores", "linked loads"};
    uint16_t of[WAYS][KINDS] = {};
};

// What a processor may have beyond the first ones of 64 bits. Nothing of it is needed.
struct Extras {
    bool newer = false;     // Loads::Newer
    bool offsets = false;   // those and the stores that keep the order, with a distance
    bool atomics = false;   // memory is read and changed by one instruction
    bool checkSum = false;  // CRC32
    bool aes = false;
    bool multiply = false;  // without carries
};

// Where the program came to a stretch of its code.
struct Ran {
    uint64_t pc;
    uint8_t top;   // of the x87 stack
    bool counted;  // it may come there again and again
};

struct Options {
    bool wide = false;    // 64-bit code
    bool strict = true;   // other threads see memory change in the order x86 promises
    Loads loads = Loads::Acquire;
    Stores stores = Stores::Release;
    Extras extras;
    bool avx = false;     // tells the program that there is AVX; without that it works, but is not told of
    // When the room for code is full all of it is translated anew, so it takes large games for long. Only
    // what is used of it takes memory. A direct jump gets no further than `reach`.
    size_t room = 384u << 20, reach = 128u << 20;
    // Code that ran so often, as a power of two, is translated again together with all that belongs to
    // it, on a thread of its own or by whoever comes there. Below zero this never happens.
    int often = 10;
    bool apart = true;
    // Reads the program's code: how many bytes there were of those asked for. Where the program never
    // came to is only a `guess`: there may be anything, and looking at it must not change a thing.
    size_t (*read)(void* context, uint64_t from, uint8_t* to, size_t count, bool guess) = nullptr;
    void* context = nullptr;
    // How code that was just read may change. Without this, `forget` always tells of it.
    Care (*care)(void* context, uint64_t pc) = nullptr;
    // Tells where the order does not matter, as far as that is known: sets the bit of each byte after
    // `from` where an instruction starts whose loads and stores may be seen in any order.
    void (*free)(void* context, uint64_t from, uint64_t to, uint64_t* bits) = nullptr;
    // Whether what the program's code at `pc` finds at that address never changes.
    bool (*constant)(void* context, uint64_t pc, uint64_t address) = nullptr;
    // Whether there is memory to spare for so much more code. Asked each time before a room is filled further
    // than one jump reaches. If not, that much has to do, and what is in it is made anew sooner.
    bool (*spare)(void* context, size_t size) = nullptr;
    // Whether code there is meant for the processor itself.
    bool (*foreign)(void* context, uint64_t pc) = nullptr;
    // Where translated code goes for that, straight, with everything still in the registers and the
    // address in x17. Without this, `run` comes back with Stop::Foreign.
    const void* leave = nullptr;
    // What ran in an earlier run of the program is translated ahead, by the thread for work that can wait.
    // `likely` fills in some of it, at most so many, and tells how many, or 0 if it knows no more for now.
    // It is asked again once the number at `news` is another one. `ran` is told now and then where the
    // program came to code that nobody had translated for it, of the kind that Care::None is for.
    size_t (*likely)(void* context, Ran* places, size_t most) = nullptr;
    void (*ran)(void* context, const Ran* places, size_t count) = nullptr;
    const uint32_t* news = nullptr;
    // Asked by the same thread every tenth of a second. While this says yes the thread stays, though it
    // has nothing else to do.
    bool (*look)(void* context) = nullptr;
};

// What CPUID tells besides what is always there: of the system, and to programs that want to know how
// well they run also of the translator.
struct Facts {
    uint32_t processors = 1;
    Extras extras;
    bool strict = true;
    Loads loads = Loads::Acquire;
    Stores stores = Stores::Release;
    OrderCosts order;
    uint32_t lists = 0;  // modules that came with a list of what needs order
    uint32_t wholes = 0;  // how often code that runs often was translated together with all that belongs to it
    uint32_t ahead = 0;   // stretches that were translated before the program came there
    uint32_t writes = 0;  // writes that were kept back because of code on the same page
};
extern Facts facts;

// The processor's own registers at some moment. Or those of the program, in the same places but for the
// stack, which is in `sp`, and with the carry as x86 has it.
struct Registers {
    uint64_t x[31], sp, pc;
    uint32_t nzcv;
    alignas(16) uint8_t v[32][16];
};

struct Counts {
    uint64_t blocks = 0, instructions = 0, words = 0;
    uint64_t coldWords = 0;      // more of them, which are seldom needed
    uint64_t wholes = 0;         // how often code was translated once more, with all that belongs to it
    uint64_t closed = 0;         // how often that was over because the program's code changed
    uint64_t entries = 0;        // how often translated code was started from outside
    uint64_t kept = 0;           // how often code was looked at again and had stayed the same
    uint64_t ahead = 0;          // stretches among them that were translated before the program came there
    uint64_t loose = 0;          // and those that compare the program's code with what it was each time they run
    uint64_t anew = 0;           // and those that took the place of an earlier one
    uint64_t again = 0;          // and those made of code that had been translated before and is as it was then
    uint64_t rooms = 0;          // how many rooms were begun
    uint64_t full = 0;           // hundredths of the latest that are taken, of what it may fill for now
    uint64_t size = 0;           // and how many bytes that is
    uint64_t distant = 0;        // jumps in all of them that lead too far to go straight
    uint64_t spent = 0, waited = 0;  // for how long the program's threads translated, or waited to, in thousand millionths of a second
    const void* code = nullptr;  // where the latest of it starts
};

class Machine {
public:
    explicit Machine(const Options& options);
    ~Machine();
    bool ready() const;

    // Runs until something happens that the translated code cannot deal with by itself. `state.pc`
    // is then the instruction it happened at, or the next one for Breakpoint, Interrupt and Syscall.
    Stop run(State& state, uint64_t finish) { return run(state, finish, false); }
    // The same for a thread that found its own way into translated code and out of it again.
    Stop goOn(State& state) { return run(state, ~0ull, true); }

    // For when the processor stops inside translated code. `at` is where it stopped.
    bool holds(const void* at) const;
    // Which instruction of the program that was. Its registers are in their places as always.
    uint64_t instructionAt(const void* at);
    // The same, with what kind of code it stopped in. False if it was somewhere else.
    struct Sight {
        uint64_t pc;
        bool whole;   // translated together with all that belongs to it
        bool loose;   // it compares itself with the program's code
        bool orders;  // the next instruction keeps the order of memory
    };
    bool look(const void* at, Sight& sight);
    // Replaces an ordered load or store that cannot work at the address it was given. If this
    // gives back true, the thread can go on from the same place.
    bool unaligned(void* at);

    // Fills the state from the registers of a thread that stopped inside translated code, or inside
    // a helper called from there. False if it was neither.
    bool capture(State& state, const Registers& registers);
    // Code of the caller's between that of the program and ours, if the thread was stopped there.
    enum class Glue {
        None,
        Live,  // the program's registers are in their places
        Idle,  // the state has them
    };
    // What the program's registers are for others, wherever the thread was stopped in translated code or
    // among our own. This is for handlers of signals: it asks nothing of the system. `to` is where the
    // program goes on after `glue`. Only if another thread has our lock all the time, the place in the
    // program's code is the one where this thread last went into translated code.
    void see(const State& state, const Registers& from, Registers& program, Glue glue = Glue::None, uint64_t to = 0) const;
    // Somebody changed what `see` told, from `given` to `program`.
    enum class Going {
        On,       // the thread goes on as if nothing was
        Changed,  // it does so with the registers in `from`, which are others now
        Anew,     // whatever it was at is given up, and the program goes on from what was asked for
    };
    // `place` is for this thread alone, and has to stay.
    Going change(State& state, Registers& from, const Registers& given, const Registers& program, Registers& place, Glue glue = Glue::None) const;
    // Something went wrong in translated code. Until `capture` is asked, the state has to be what `see` needs.
    void note(State& state, const Registers& from) const;
    // Makes the registers look as if the thread had just come back to `run`, which then goes on
    // with whatever the state says.
    void leave(State& state, Registers& registers);

    // The thread will not run any more.
    void forgetThread(State& state);

    // The program's code there has changed.
    void forget(uint64_t from, uint64_t size);
    // It may change from now on. `then` lets that happen, once nobody gets into what was translated
    // without another look at the program's code, and before anybody can take that look.
    void forget(uint64_t from, uint64_t size, const std::function<void()>& then);
    Counts counts() const;

private:
    Stop run(State& state, uint64_t finish, bool stopped);
    struct Parts;
    std::unique_ptr<Parts> parts;
};

}  // namespace cpu
