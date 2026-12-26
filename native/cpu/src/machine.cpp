#include "cpu.h"

#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include "registers.h"
#include "rows.h"
#include "system.h"
#include "translator.h"

namespace cpu {

// ---- Flags as x86 keeps them ----

uint32_t State::flags() const {
    uint32_t result = 0x202;
    result |= (nzcv >> 29 & 1) ^ 1;
    result |= uint32_t(!__builtin_parity(uint32_t(parity) & 0xFF)) << 2;
    result |= uint32_t(adjust >> 4 & 1) << 4;
    result |= (nzcv >> 30 & 1) << 6;
    result |= (nzcv >> 31) << 7;
    result |= uint32_t(direction < 0) << 10;
    result |= (nzcv >> 28 & 1) << 11;
    return result;
}

void State::setFlags(uint32_t flags) {
    nzcv = (~flags & 1) << 29 | (flags >> 6 & 1) << 30 | (flags >> 7 & 1) << 31 | (flags >> 11 & 1) << 28;
    parity = ~flags >> 2 & 1;
    adjust = flags & 16;
    direction = flags & 0x400 ? -1 : 1;
}

void State::setVectorControl(uint32_t control) {
    vectorControl = control;
    const uint64_t flush = (control >> 15 | control >> 6) & 1;
    rounding = flush << 24 | uint64_t(control >> 13 & 1) << 23 | uint64_t(control >> 14 & 1) << 22;
}

// ---- The runner ----

using system::Holding;

namespace {

using system::clean;

// One instruction is replaced at once, so another thread that runs it sees the old or the new.
void replace(uint32_t* at, uint32_t word) {
    __atomic_store_n(at, word, __ATOMIC_RELEASE);
    clean(at, at + 1);
}

// A branch of any kind, or a call, so that it goes to one place, or to the other if it does not reach that far.
uint32_t branchFrom(const uint32_t* branch, const uint32_t* to, const uint32_t* otherwise) {
    const uint32_t word = *branch;
    if ((word & 0x7C000000) == 0x14000000) return (word & 0xFC000000) | (uint32_t(to - branch) & 0x03FFFFFF);
    const ptrdiff_t distance = to - branch;
    const uint32_t reached = uint32_t(distance >= -(1 << 18) && distance < 1 << 18 ? distance : otherwise - branch);
    return (word & ~(0x7FFFFu << 5)) | (reached & 0x7FFFF) << 5;
}

constexpr uint32_t NOTHING = 0xD503201F;  // the instruction that does nothing
constexpr uint64_t NOWHERE = ~0ull, PAGE = 0x1000;
constexpr size_t TABLE_SIZE = sizeof(TableEntry) << TABLE_BITS;
// Behind the table of a thread lies its ring of calls. What comes after that is never written to, and
// no return address looks like that.
constexpr size_t THREAD_SIZE = TABLE_SIZE + 5 * RING;
uint64_t endOfRing(const void* table) { return ((uint64_t(table) + TABLE_SIZE + 2 * RING - 1) & ~(2ull * RING - 1)) + 2 * RING; }

}  // namespace

struct Machine::Parts {
    // A stretch, or a piece of what was translated together. The numbers of others start at 1, so that 0 is none.
    struct Block {
        uint64_t key;          // of a piece only the address
        uint32_t length : 16;  // of the program's code
        uint32_t care : 2;
        // Its first word leads back to the runner, for the program's code may have changed. Whoever
        // comes, by whatever way, brings about another look at that. If nothing changed after all,
        // the first word returns to its place, and all is as before.
        uint32_t resting : 1;
        uint32_t worn : 1;     // it rests, and is to be made anew in any case
        uint32_t counted : 1;  // its first word is there only to lead elsewhere: at first to where its runs are counted
        uint32_t asked : 1;    // it ran often, and is to be translated with all that belongs to it
        uint32_t tries : 2;    // how often that brought nothing, or was soon over
        uint32_t piece : 1;
        uint32_t from;   // the first of the jumps that lead straight here
        uint32_t next;   // the one before it that starts in the same page
        uint32_t code;   // words from the start of the room
        uint32_t aside;  // the same for Written::aside
        uint32_t unit;   // the code that is used in its place, or of a piece the one it belongs to
    };
    static constexpr uint32_t TRIES = 3;
    // A jump of a room. Places are words from its start, where no jump is.
    struct Jump {
        uint32_t at : 31, returns : 1;
        uint32_t branch;
        uint32_t next;  // the next that leads to the same stretch, LAST, or 0 if it leads nowhere yet
    };
    static constexpr uint32_t LAST = ~0u;
    struct Made {
        uint32_t from;  // words from the start of the room
        uint32_t firstMark;
        uint64_t pc;
    };
    // What was translated together. It takes the place of the stretch that it starts with.
    struct Unit {
        uint32_t number;  // of that stretch, or 0 once this is over
        uint32_t code;
        bool resting;     // all gates lead out
        std::vector<Run> runs;
        std::vector<Gate> gates;
    };

    // What is known of every single instruction, so it is kept short. Mostly a byte says how much
    // further the instruction and its code are than the last one, and that all else is the same.
    class Marks {
    public:
        uint32_t end() const { return uint32_t(bytes.size()); }
        void add(const Mark* marks, size_t count) {
            Mark last{};
            for (size_t n = 0; n < count; n++) {
                const Mark& mark = marks[n];
                const uint32_t words = mark.word - last.word, length = mark.pc - last.pc;
                const bool same = mark.top == last.top && mark.added == last.added && mark.waiting == last.waiting;
                if (same && mark.pc >= last.pc && length < 16 && words < 256) {
                    if (words < 8) {
                        bytes.add(uint8_t(words << 4 | length));
                    } else {
                        bytes.add(uint8_t(LONGER | length));
                        bytes.add(uint8_t(words));
                    }
                } else {
                    bytes.add(WHOLE);
                    uint64_t all;
                    memcpy(&all, &mark, 8);
                    for (int b = 0; b < 7; b++) bytes.add(uint8_t(all >> 8 * b));
                }
                last = mark;
            }
        }
        // The last one before `end` that is not behind the word. The first is at `from`.
        bool find(uint32_t from, uint32_t end, uint32_t word, Mark& found) const {
            Mark mark{};
            bool any = false;
            while (from < end) {
                const uint8_t first = bytes[from++];
                if (first < LONGER) {
                    mark.word += first >> 4;
                    mark.pc += first & 15;
                } else if (first < WHOLE) {
                    mark.word += bytes[from++];
                    mark.pc += first & 15;
                } else {
                    uint64_t all = 0;
                    for (int n = 0; n < 7; n++) all |= uint64_t(bytes[from++]) << 8 * n;
                    memcpy(&mark, &all, 8);
                }
                if (mark.word > word) break;
                found = mark;
                any = true;
            }
            return any;
        }

    private:
        static_assert(sizeof(Mark) == 8);
        static constexpr uint8_t LONGER = 0x80, WHOLE = 0xC0;
        Row<uint8_t> bytes;
    };

    // A piece of a room, no larger than a branch on a condition reaches. Mostly running code lies at its
    // start, and the rest behind a split, each filled from its start on. One thread fills it.
    struct Chunk {
        Row<Made> made[2];  // all that was ever translated, in the order it lies in memory
        Marks marks[2];
        Row<Jump> jumps;    // in the same order
    };
    // Memory for code. It consists of parts within which direct jumps get everywhere, each with a copy of
    // what all stretches share. When it is full, everything starts anew in another one, since threads may
    // still be on their way through the old. They leave it before long, so it is given back when the one
    // after it is full as well.
    struct Room {
        static constexpr size_t CHUNK = 1 << 20;
        static constexpr int NUMBERS = 18;  // bits for the number of a jump in its chunk
        static_assert(CHUNK / 12 < 1 << NUMBERS);
        uint32_t number = 0;
        uint32_t* const start;
        const size_t size;
        const uint32_t part;  // words
        const uint32_t each;  // words of a chunk
        // Where there are several parts, so many chunks at the start of each are kept for the code that is
        // shared, and behind that for ways into other parts and for code that has to be close by.
        const uint32_t kept;
        std::vector<Shared> shared;  // of each part
        struct Kept { uint32_t *ways, *nextWay, *endOfWays, *next, *end; };
        std::vector<Kept> keeps;
        std::vector<std::unique_ptr<Chunk>> chunks;
        std::vector<uint32_t> splits;
        uint32_t taken = 0;
        uint32_t allowed;  // so many chunks may be taken for now
        bool closed = false;

        Room(size_t size, size_t reach) : start(system::takeCodeRoom(size)), size(size), part(uint32_t((size < reach ? size : reach) / 4)),
            each(uint32_t(size <= reach ? size < CHUNK ? size : CHUNK : reach / 16 < CHUNK ? reach / 16 : CHUNK) / 4),
            kept(size <= reach ? 0 : (part / 64 + each - 1) / each), shared(size / 4 / part), keeps(shared.size()),
            chunks(size / 4 / each), splits(chunks.size()), allowed(part / each) {}
        ~Room() { if (start) system::giveCodeRoom(start, size); }
        bool holds(const void* at) const { return at >= start && at < start + size / 4; }
        size_t partOf(const uint32_t* at) const { return size_t(at - start) / part; }
        const Shared& sharedAt(const uint32_t* at) const { return shared[partOf(at)]; }

        // Divides what is kept in a part, from behind the shared code on.
        void keep(size_t which, uint32_t* from) {
            uint32_t *const first = start + which * part, *const end = first + size_t(kept) * each, *const split = end - each / 4;
            for (uint32_t n = 0; n < kept; n++) splits[which * (part / each) + n] = n + 1 < kept ? each : uint32_t(split - (end - each));
            from += (first - from) & 3;
            keeps[which] = {from, from, split, split, end};
        }
        static constexpr int WAY = 4;       // words
        static constexpr int RESERVE = 64;  // so many ways are left for those who cannot do without
        uint64_t waysTaken() const {
            uint64_t all = 0;
            for (const Kept& k : keeps) all += uint64_t(k.nextWay - k.ways) / WAY;
            return all;
        }
        bool isWorn() const {
            for (const Kept& k : keeps) if (kept && k.endOfWays - k.nextWay < RESERVE * WAY) return true;
            return false;
        }
        // Where a direct jump has to go to get to some place: right there, or by way of a few words in its
        // own part. Nowhere if none are left.
        const uint32_t* wayTo(const uint32_t* at, const uint32_t* to, bool needed) {
            const ptrdiff_t distance = to - at, most = ptrdiff_t(part);
            if (distance > -most && distance < most) return to;
            Kept& k = keeps[partOf(at)];
            // If it goes by such a way already, that only has to lead somewhere else.
            const uint32_t now = __atomic_load_n(at, __ATOMIC_RELAXED);
            const uint32_t* const old = at + (int32_t(now << 6) >> 6);
            uint32_t* way = (now >> 26 & 31) == 5 && old >= k.ways && old < k.nextWay ? const_cast<uint32_t*>(old) : nullptr;
            const bool isNew = !way;
            if (isNew) {
                if (k.endOfWays - k.nextWay < (needed ? 1 : RESERVE) * WAY) return nullptr;
                way = k.nextWay;
                k.nextWay += WAY;
                way[0] = 0x58000040 | BRIEF;       // ldr x16, the address behind the next instruction
                way[1] = 0xD61F0000 | BRIEF << 5;  // br x16
            }
            __atomic_store_n(reinterpret_cast<uint64_t*>(way + 2), uint64_t(to), __ATOMIC_RELEASE);
            if (isNew) clean(way, way + 2);
            return way;
        }
        void aim(uint32_t* site, const uint32_t* to) { replace(site, Assembler::jumpFrom(site, wayTo(site, to, true))); }

        // The next chunk, split the way the last one was used. Any thread may ask for one.
        bool take(Ground& ground, const Options& options) {
            uint32_t n;
            do n = __atomic_fetch_add(&taken, 1, __ATOMIC_RELAXED); while (n < chunks.size() && n % (part / each) < kept);
            if (n >= chunks.size() || __atomic_load_n(&closed, __ATOMIC_RELAXED)) return false;
            // The room is only addresses until code is written there. A new one is begun at the latest when this
            // is full, and this one stays until that is full as well, so all of it counts twice.
            if (n >= __atomic_load_n(&allowed, __ATOMIC_RELAXED)) {
                if (options.spare && !options.spare(options.context, size_t(part) * 4)) {
                    __atomic_store_n(&closed, true, __ATOMIC_RELAXED);
                    return false;
                }
                __atomic_store_n(&allowed, (n / (part / each) + 1) * (part / each), __ATOMIC_RELAXED);
            }
            uint64_t split = each / 2;
            if (ground.hot) {
                const uint64_t hot = uint64_t(ground.hot - (ground.coldEnd - each)), cold = uint64_t(ground.cold - ground.hotEnd);
                split = each * hot / (hot + cold + 1);
                split = split < each / 4 ? each / 4 : split > each / 4 * 3 ? each / 4 * 3 : split;
            }
            splits[n] = uint32_t(split);
            uint32_t* const first = start + size_t(n) * each;
            ground = {first, first + split, first + split, first + each};
            return true;
        }

        uint32_t chunkOf(const uint32_t* at) const { return uint32_t(at - start) / each; }
        int sideOf(const uint32_t* at) const { return uint32_t(at - start) % each >= splits[chunkOf(at)]; }
        Chunk& chunkAt(const uint32_t* at) {
            std::unique_ptr<Chunk>& chunk = chunks[chunkOf(at)];
            if (!chunk) chunk = std::make_unique<Chunk>();
            return *chunk;
        }
        Jump& jump(uint32_t which) { return chunks[which >> NUMBERS]->jumps[which & ((1u << NUMBERS) - 1)]; }

        // Above the address of a part, what kind of code it is.
        static constexpr uint64_t WHOLE = 1ull << 62, LOOSE = 1ull << 63;

        void note(const Written& w) {
            const uint64_t kind = w.runs.front().care == Care::Loose ? LOOSE : w.aside ? 0 : WHOLE;
            for (const int side : {0, 1}) {
                for (size_t n = 0; n < w.parts[side].size(); n++) {
                    const Part& part = w.parts[side][n];
                    const size_t end = n + 1 < w.parts[side].size() ? w.parts[side][n + 1].firstMark : w.marks[side].size();
                    Chunk& chunk = chunkAt(part.from);
                    chunk.made[side].add({uint32_t(part.from - start), chunk.marks[side].end(), part.pc | kind});
                    chunk.marks[side].add(&w.marks[side][part.firstMark], end - part.firstMark);
                }
            }
        }
        // All from there on belongs to one instruction.
        void note(const uint32_t* from, Mark mark, uint64_t pc) {
            Chunk& chunk = chunkAt(from);
            const int side = sideOf(from);
            chunk.made[side].add({uint32_t(from - start), chunk.marks[side].end(), pc - mark.pc});
            mark.word = 0;
            chunk.marks[side].add(&mark, 1);
        }

        // The instruction that a word of the code belongs to.
        bool markOf(const uint32_t* at, Mark& mark, uint64_t& pc, uint64_t* kind = nullptr) const {
            const uint32_t word = uint32_t(at - start);
            const Chunk* const chunk = chunks[chunkOf(at)].get();
            if (!chunk) return false;
            const Row<Made>& made = chunk->made[sideOf(at)];
            const Marks& marks = chunk->marks[sideOf(at)];
            size_t low = 0, high = made.size();
            while (low < high) {
                const size_t middle = (low + high) / 2;
                if (made[middle].from <= word) low = middle + 1;
                else high = middle;
            }
            if (!low) return false;
            const Made& found = made[low - 1];
            const uint32_t end = low == made.size() ? marks.end() : made[low].firstMark;
            if (!marks.find(found.firstMark, end, word - found.from, mark)) return false;
            pc = (found.pc & ~(WHOLE | LOOSE)) + mark.pc;
            if (kind) *kind = found.pc & (WHOLE | LOOSE);
            return true;
        }

        // Has a jump go straight to where it leads. Some code `runs` already, and some was only just written.
        // False if there is no way.
        bool join(const Jump& jump, const uint32_t* to, bool runs) {
            uint32_t *const at = start + jump.at, *const branch = start + jump.branch;
            to = wayTo(at, to, false);
            if (!to) return false;
            const uint32_t word = Assembler::jumpFrom(at, to);
            if (runs) {
                replace(at, word);
                if (jump.branch) replace(branch, branchFrom(branch, to, at));
            } else {
                *at = word;
                if (jump.branch) *branch = branchFrom(branch, to, at);
            }
            return true;
        }
        // Has it ask for the way again.
        void unjoin(const Jump& jump) const {
            uint32_t *const at = start + jump.at, *const branch = start + jump.branch;
            replace(at, Assembler::callFrom(at, sharedAt(at).link));
            if (jump.branch) replace(branch, branchFrom(branch, at, at));
        }
        // The number of the jump at a place, where there is one.
        uint32_t jumpAt(const uint32_t* at) const {
            const uint32_t word = uint32_t(at - start), n = chunkOf(at);
            const Row<Jump>& jumps = chunks[n]->jumps;
            size_t low = 0, high = jumps.size();
            while (low < high) {
                const size_t middle = (low + high) / 2;
                if (jumps[middle].at < word) low = middle + 1;
                else high = middle;
            }
            return n << NUMBERS | uint32_t(low);
        }
    };

    Options options;
    Translator translator;
    system::Lock lock;
    Row<Block> blocks;
    uint32_t freeBlock = 0;
    std::vector<Unit> units;
    std::map<uint64_t, uint32_t> pages;  // the last stretch or piece that starts in each page
    uint64_t lastPage = NOWHERE;
    uint32_t* lastOfPage = nullptr;

    // Where the code of each stretch is. Threads look into this list at any time. An entry stays
    // with its key for good, and only its code goes when the stretch is dropped. A list that was
    // replaced has no code left, and hardly any memory. It is kept for those who are still looking.
    Fixed<uint64_t> list;
    const uint64_t* listNow = nullptr;  // the same, for them
    Fixed<uint32_t> numbers;  // of the stretches, in the order of the list
    std::vector<Fixed<uint64_t>> oldLists, olderLists;
    size_t taken = 0;
    uint32_t counters[1 << Shared::COUNTERS] = {};
    // A bit for each stretch of code that was translated, by its place and its bytes, to tell how often the
    // same work is done twice. Some share a bit, so the number is a little too high.
    static constexpr int SEEN = 23;  // bits, as a power of two
    Fixed<uint64_t> seenCode = Fixed<uint64_t>(1 << (SEEN - 6));
    std::vector<std::unique_ptr<Room>> rooms;
    Enter enter = nullptr;
    // Where the last two rooms start, for those who ask without the lock.
    const uint32_t* starts[2] = {};
    uint32_t newest = 0, tags = ~0u, roomsMade = 0;
    // The parts of what all stretches share where the state has the program's registers, counted from
    // where a part of a room starts: each from its first word to the one behind its last. They are the same
    // in all.
    uint32_t idle[3][2] = {}, partSize = 1;
    std::vector<TableEntry*> tables;  // of the threads
    std::vector<uint32_t*> changed;   // words that were written to, but not cleaned yet
    Counts counts;

    // Work for a thread of its own. It never holds the lock while it works, so it never keeps others from
    // going on. What it made is taken over by the next one who comes by with the lock.
    struct Wish {
        uint64_t key;
        Room* room;
        uint32_t *first, *aside;  // of that stretch
    };
    static constexpr uint32_t WISHES = 64, DONE = 32;
    Wish wishes[WISHES];
    struct { Written what; uint32_t room; bool ahead; } done[DONE];
    uint32_t wished = 0, served = 0, finished = 0, seen = 0;
    uint32_t alive = 0, bell = 0, leaving = 0;
    Translator maker;
    uint32_t makersRoom = 0;

    // When there is nothing that anybody waits for, that thread goes on with what ran in an earlier run
    // of the program, so that the program finds it there.
    static constexpr size_t BATCH = 64, WORTH = 64, MOST_NEW = 1 << 16;
    Ran likely[BATCH];
    size_t likelyCount = 0, nextLikely = 0;
    uint64_t aheadWords = 0;      // in this room
    uint32_t looking = 0;         // it is in a room, or looks into a list, without anybody's wish
    Room* present = nullptr;      // the newest room, for that thread
    uint32_t changes = 0, changesSeen = 0;  // of the program's code
    std::vector<Ran> fresh;       // what nobody had translated ahead
    uint32_t newsSeen = 0;

    explicit Parts(const Options& given) : options(given), translator(options), maker(options) {
        maker.known = [](const void* parts, uint64_t pc) { return static_cast<const Parts*>(parts)->ranBefore(pc); };
        maker.knownContext = this;
        maker.always = options.often == 0;
        newRoom();
    }
    ~Parts() {
        __atomic_store_n(&leaving, 1, __ATOMIC_SEQ_CST);
        ring();
        while (const uint32_t is = __atomic_load_n(&alive, __ATOMIC_ACQUIRE)) system::waitWhile(&alive, is);
        { const Holding untilItIsGone(lock); }
        tell();
        for (TableEntry* table : tables) system::giveRoom(table, THREAD_SIZE);
    }

    bool newRoom() {
        auto room = std::make_unique<Room>(options.room, options.reach);
        if (!room->start) return false;
        if (!rooms.empty()) {
            counts.distant += rooms.back()->waysTaken();
            empty(*rooms.back());
        }
        room->number = ++roomsMade;
        translator.ground = {};
        room->take(translator.ground, options);
        Assembler& a = translator;
        a.full = false;  // it was the old room that had no place left
        // One to twelve bits next to each other above all addresses, so that one instruction can change them.
        do tags++; while (tags % 16 + tags / 16 % 16 >= 12);
        Enter way = nullptr;
        for (size_t n = 0; n < room->shared.size(); n++) {
            Shared& shared = room->shared[n];
            shared.tag = ((2ull << tags / 16 % 16) - 1) << (48 + tags % 16);
            shared.list = &listNow;
            shared.counters = counters;
            uint32_t* const from = a.code = room->start + n * room->part;
            a.limit = from + room->each;
            const Enter one = Translator::writeShared(a, shared, options.wide, options.often);
            if (!way) way = one;
            clean(from, a.code);
            if (room->kept) room->keep(n, a.code);
            else translator.ground.hot = a.code;
        }
        translator.shared = room->sharedAt(translator.ground.hot);
        const Shared& first = room->shared[0];
        const uint32_t* const ends[3][2] = {{room->start, first.stop}, {first.saved, first.left}, {first.helped, first.end}};
        for (int n = 0; n < 3; n++) for (const int end : {0, 1}) idle[n][end] = uint32_t(ends[n][end] - room->start);
        partSize = room->part;
        __atomic_store_n(&starts[newest ^= 1], room->start, __ATOMIC_RELEASE);
        // Threads go in through this without the lock, so not a moment earlier.
        __atomic_store_n(&enter, way, __ATOMIC_RELEASE);
        __atomic_store_n(&present, room.get(), __ATOMIC_SEQ_CST);
        blocks.clear();
        units.clear();
        pages.clear();
        freeBlock = 0;
        lastPage = NOWHERE;
        // The other thread may be at work in a room, or look into a list, for longer than anybody else.
        const bool idle = __atomic_load_n(&served, __ATOMIC_SEQ_CST) == wished && !__atomic_load_n(&looking, __ATOMIC_SEQ_CST);
        if (idle) olderLists.clear();
        for (Fixed<uint64_t>& old : oldLists) olderLists.push_back(std::move(old));
        oldLists.clear();
        newList(list.get() ? numbers.size() : 1 << 12);
        if (idle) while (rooms.size() > 1) rooms.erase(rooms.begin());
        for (TableEntry* table : tables) clear(table);
        rooms.push_back(std::move(room));
        return true;
    }

    // Has everybody leave a room before long.
    void empty(Room& room) {
        for (const auto& chunk : room.chunks) {
            if (chunk) for (size_t n = 0; n < chunk->jumps.size(); n++) if (chunk->jumps[n].next) room.unjoin(chunk->jumps[n]);
        }
        for (Unit& unit : units) if (unit.number && !unit.resting) close(unit);
        // Every loop comes by the first word of a stretch whose runs are counted. From now on one is enough.
        for (const Shared& shared : room.shared) {
            if (shared.count) replace(const_cast<uint32_t*>(shared.count), Assembler::jumpFrom(shared.count, shared.enough));
        }
        for (size_t n = 0; n < blocks.size(); n++) {
            const Block& block = blocks[n];
            if (block.piece || !block.counted || block.resting) continue;
            uint32_t* const code = room.start + block.code;
            __atomic_store_n(code, Assembler::jumpFrom(code, room.start + block.aside), __ATOMIC_RELEASE);
            changed.push_back(code);
        }
        cleanChanged();
    }

    void cleanChanged() {
        system::cleanWords(changed.data(), changed.size());
        changed.clear();
    }

    // Which of the parts where the state has the registers this is, or 3 for translated code, or -1 if it
    // is neither. Asks for no lock.
    int partAt(const void* at) const {
        for (const auto& place : starts) {
            const uint32_t* const start = __atomic_load_n(&place, __ATOMIC_ACQUIRE);
            if (!start || at < start || at >= start + options.room / 4) continue;
            const auto word = uint32_t(static_cast<const uint32_t*>(at) - start) % partSize;
            for (int n = 0; n < 3; n++) if (word >= idle[n][0] && word < idle[n][1]) return n;
            return 3;
        }
        return -1;
    }

    Room* roomOf(const void* at) const {
        for (const auto& room : rooms) if (room->holds(at)) return room.get();
        return nullptr;
    }

    // The next chunk of a room for a translator, with what is shared there.
    bool give(Room& room, Translator& to) const {
        if (!room.take(to.ground, options)) return false;
        to.shared = room.sharedAt(to.ground.hot);
        return true;
    }

    // Adds what is known of new code, and joins its jumps with what is there already.
    void enlist(const Written& w) {
        Room& room = *rooms.back();
        room.note(w);
        for (const Site& site : w.sites) {
            Row<Jump>& jumps = room.chunkAt(site.at).jumps;
            const uint32_t which = room.chunkOf(site.at) << Room::NUMBERS | uint32_t(jumps.size());
            jumps.add({uint32_t(site.at - room.start), site.returns, site.branch ? uint32_t(site.branch - room.start) : 0, 0});
            uint64_t to;
            memcpy(&to, site.at + 1, 8);
            const size_t at = placeOf(to);
            if (entries(list.get())[at].code) lead(which, numbers[at], false);
        }
        for (const int side : {0, 1}) if (w.begin[side] != w.end[side]) clean(w.begin[side], w.end[side]);
        counts.words += uint64_t(w.end[0] - w.begin[0]);
        counts.coldWords += uint64_t(w.end[1] - w.begin[1]);
    }

    bool translate(uint64_t key, Translator::Kind kind) {
        if (rooms.back()->isWorn() && !newRoom()) return false;
        for (const bool last : {false, true}) {
            if (translator.translate(key, kind)) {
                enlist(translator);
                counts.blocks++;
                return true;
            }
            if (last || (!give(*rooms.back(), translator) && !newRoom())) break;
        }
        return false;
    }

    // Stands in the place of a stretch where the program goes on in code that is not x86.
    uint32_t* wayOut(uint64_t key) {
        for (;;) {
            Assembler& a = translator;
            Ground& ground = translator.ground;
            uint32_t* const first = a.code = ground.hot;
            a.limit = ground.hotEnd;
            a.full = false;
            a.movImm(PLACE, addressOf(key));
            a.movImm(BRIEF, uint64_t(options.leave));
            a.br(BRIEF);
            if (!a.full) {
                ground.hot = a.code;
                Mark mark{};
                mark.top = key >> Translator::TOP_AT & 7;
                rooms.back()->note(first, mark, addressOf(key));
                clean(first, a.code);
                return first;
            }
            if (!give(*rooms.back(), translator) && !newRoom()) return nullptr;
        }
    }

    static uint64_t addressOf(uint64_t key) { return key & ((1ull << Translator::TOP_AT) - 1); }
    static TableEntry* entries(uint64_t* list) { return reinterpret_cast<TableEntry*>(list + 2); }
    static const TableEntry* entries(const uint64_t* list) { return reinterpret_cast<const TableEntry*>(list + 2); }

    // Makes an empty list the one to use. What was in the other is gone.
    void newList(size_t size) {
        Fixed<uint64_t> next(2 + 2 * (size + NEARBY));
        next[0] = uint64_t(64 - __builtin_ctzll(size));
        for (size_t n = 0; n < size + NEARBY; n++) entries(next.get())[n].pc = NOWHERE;
        const size_t before = numbers.size();
        std::swap(list, next);
        numbers = Fixed<uint32_t>(size);
        taken = 0;
        __atomic_store_n(&listNow, list.get(), __ATOMIC_SEQ_CST);
        if (!next.get()) return;
        for (size_t n = 0; n < before; n++) __atomic_store_n(&entries(next.get())[n].code, nullptr, __ATOMIC_RELAXED);
        next.empty();
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        oldLists.push_back(std::move(next));
    }

    // The place of a key in the list, or the free one where it belongs.
    size_t placeOf(uint64_t key) const {
        size_t at = key * HASH >> list[0];
        for (const TableEntry* e = entries(list.get()); e[at].pc != key && e[at].pc != NOWHERE;) at = (at + 1) & (numbers.size() - 1);
        return at;
    }

    // The code of a stretch, if there is any. This one may be asked without the lock.
    const void* ready(uint64_t key) const {
        const uint64_t* const now = __atomic_load_n(&listNow, __ATOMIC_SEQ_CST);
        const TableEntry* const e = entries(now) + (key * HASH >> now[0]);
        for (int n = 0; n < NEARBY; n++) {
            if (__atomic_load_n(&e[n].pc, __ATOMIC_ACQUIRE) == key) return __atomic_load_n(&e[n].code, __ATOMIC_ACQUIRE);
        }
        return nullptr;
    }

    // Whether the program came there, whatever was on the stack of the x87 unit. 64-bit programs have no use for that.
    // What is there may also be only the way out to code that is not x86.
    bool ranBefore(uint64_t pc) const {
        if (options.leave && options.foreign(options.context, pc)) return false;
        for (uint32_t top = 0; top < (options.wide ? 1 : 8); top++) if (ready(Translator::keyOf(pc, top))) return true;
        return false;
    }

    void enlist(uint64_t key, const void* code, uint32_t number) {
        const size_t at = placeOf(key);
        TableEntry& e = entries(list.get())[at];
        numbers[at] = number;
        taken += e.pc == NOWHERE;
        __atomic_store_n(&e.code, code, __ATOMIC_RELEASE);
        __atomic_store_n(&e.pc, key, __ATOMIC_RELEASE);
    }

    // Adds a stretch and returns its number.
    uint32_t add(uint64_t key, const uint32_t* code) {
        if (2 * (taken + 1) > numbers.size()) {
            struct Kept { uint64_t key; const void* code; uint32_t number; };
            std::vector<Kept> kept;
            const TableEntry* const e = entries(list.get());
            for (size_t n = 0; n < numbers.size(); n++) if (e[n].code) kept.push_back({e[n].pc, e[n].code, numbers[n]});
            // Those that are gone take no place in the new one.
            newList(numbers.size() * (kept.size() * 4 > numbers.size() ? 2 : 1));
            for (const Kept& k : kept) enlist(k.key, k.code, k.number);
        }
        const uint32_t number = newBlock(addressOf(key));
        blocks[number - 1].key = key;
        enlist(key, code, number);
        return number;
    }

    // One among those that start in the same page.
    uint32_t newBlock(uint64_t pc) {
        if (!freeBlock) {
            blocks.add({});
            freeBlock = uint32_t(blocks.size());
        }
        const uint32_t number = freeBlock;
        Block& block = blocks[number - 1];
        freeBlock = block.next;
        // Most stretches are in the same page as the one before.
        const uint64_t page = pc / PAGE;
        if (page != lastPage) {
            lastPage = page;
            lastOfPage = &pages[page];
        }
        block = {};
        block.key = pc;
        block.next = *lastOfPage;
        *lastOfPage = number;
        return number;
    }

    // The number of a stretch, which is translated if it was not yet. 0 if there is no room. A new one
    // may be `counted`, and one that is not yet may have to be from now on.
    uint32_t find(uint64_t key, bool counted, bool fromNowOn) {
        const size_t at = placeOf(key);
        if (!entries(list.get())[at].code) return make(key, 0, counted);
        const uint32_t number = numbers[at];
        Block& block = blocks[number - 1];
        if (block.unit && units[block.unit - 1].resting) {
            Unit& unit = units[block.unit - 1];
            bool same = true;
            for (const Run& run : unit.runs) same = same && translator.isSame(run);
            if (same) open(unit);
            else end(unit);
        }
        if (block.resting) {
            uint32_t* const kept = keptOf(block);
            Run run = {addressOf(key), 0, 0, 0, block.length, Care(block.care), 0};
            memcpy(&run.sum, kept + 1, 8);
            if (block.worn || !translator.isSame(run)) return make(key, number, block.counted || counted);
            replace(rooms.back()->start + block.code, *kept);
            block.resting = 0;
            counts.kept++;
        }
        if (fromNowOn && !block.counted && options.often >= 0 && Care(block.care) != Care::Loose && block.aside) return make(key, number, true);
        return number;
    }

    // Translates a stretch, in the place of the one of that number if there is any.
    uint32_t make(uint64_t key, uint32_t number, bool counted) {
        const uint64_t pc = addressOf(key);
        if (number && blocks[number - 1].unit) end(units[blocks[number - 1].unit - 1]);
        const uint32_t room = rooms.back()->number;
        const bool foreign = options.leave && options.foreign(options.context, pc);
        uint32_t* const code = foreign ? wayOut(key) :
            translate(key, counted && options.often >= 0 ? Translator::Kind::Counted : Translator::Kind::Stretch) ? translator.first : nullptr;
        if (!code) return 0;
        uint32_t* const start = rooms.back()->start;
        const bool replaces = number && rooms.back()->number == room;
        if (!replaces) number = add(key, code);
        Block& block = blocks[number - 1];
        // Whoever still comes by the first word of the old code goes on in the new one.
        if (replaces) rooms.back()->aim(start + block.code, code);
        counts.anew += number && replaces;
        block.resting = block.worn = block.asked = 0;
        block.code = uint32_t(code - start);
        if (foreign) {
            block.length = 1;
            block.care = block.counted = block.aside = 0;
        } else {
            const uint64_t bit = ((key * HASH) ^ translator.runs.front().sum) * HASH >> (64 - SEEN);
            counts.again += seenCode[bit >> 6] >> (bit & 63) & 1;
            seenCode[bit >> 6] |= 1ull << (bit & 63);
            describe(block, translator);
            counts.loose += Care(block.care) == Care::Loose;
            if (options.ran && Care(block.care) == Care::None && fresh.size() < MOST_NEW) fresh.push_back({pc, uint8_t(key >> Translator::TOP_AT), translator.counted});
        }
        if (replaces) leadAllTo(number, code);
        return number;
    }

    void describe(Block& block, const Written& w) {
        block.length = w.runs.front().length & 0xFFFF;
        block.care = uint32_t(w.runs.front().care) & 3;
        block.counted = w.counted;
        block.aside = uint32_t(w.aside - rooms.back()->start);
    }

    // Has everybody who goes to that stretch go to this code.
    void leadAllTo(uint32_t number, uint32_t* code) {
        const Block& block = blocks[number - 1];
        __atomic_store_n(&entries(list.get())[placeOf(block.key)].code, code, __ATOMIC_RELEASE);
        Room& room = *rooms.back();
        for (uint32_t which = block.from; which;) {
            const Jump& jump = room.jump(which - 1);
            // The one that finds no way asks for it each time.
            if (!room.join(jump, code, true)) room.unjoin(jump);
            which = jump.next == LAST ? 0 : jump.next;
        }
    }

    // Where a stretch is entered.
    uint32_t* codeOf(uint32_t number) const {
        const Block& block = blocks[number - 1];
        return rooms.back()->start + (block.unit ? units[block.unit - 1].code : block.code);
    }

    uint32_t* keptOf(const Block& block) const { return rooms.back()->start + block.aside + (block.counted ? Written::COUNTING : 0); }

    // From now on nobody gets into a stretch without another look at the program's code.
    void rest(Block& block) {
        uint32_t* const code = rooms.back()->start + block.code;
        uint32_t* const kept = keptOf(block);
        *kept = *code;
        block.resting = 1;
        __atomic_store_n(code, Assembler::jumpFrom(code, kept + Written::WAY_AGAIN), __ATOMIC_RELEASE);
        changed.push_back(code);
    }

    // Has the first word of a stretch that is counted lead to some place, or if to none, do nothing.
    void leadFirst(Block& block, const uint32_t* to) {
        uint32_t* const code = rooms.back()->start + block.code;
        const uint32_t word = to ? Assembler::jumpFrom(code, rooms.back()->wayTo(code, to, true)) : NOTHING;
        if (block.resting) *keptOf(block) = word;
        else replace(code, word);
    }
    // To where its runs are counted, unless that is of no use any more.
    void countAgain(Block& block) { leadFirst(block, block.tries < TRIES ? rooms.back()->start + block.aside : nullptr); }

    // A stretch that looks after itself found that it is not what the program's code says any more, or
    // it is time to find out whether that still has to be asked each time.
    void wear(uint64_t key) {
        const size_t at = placeOf(key);
        if (!entries(list.get())[at].code) return;
        Block& block = blocks[numbers[at] - 1];
        if (Care(block.care) != Care::Loose) return;
        if (!block.resting) {
            rest(block);
            cleanChanged();
        }
        block.worn = 1;
    }

    // Has a jump of the present room, by its number there, go straight to a stretch.
    void lead(uint32_t which, uint32_t number, bool runs) {
        Room& room = *rooms.back();
        Jump& jump = room.jump(which);
        if (!room.join(jump, codeOf(number), runs)) return;
        // Another thread may have come from the same jump just before.
        if (jump.next) return;
        uint32_t& from = blocks[number - 1].from;
        jump.next = from ? from : LAST;
        from = which + 1;
    }

    // ---- What is translated together ----

    // Whoever is in there leaves by the next gate.
    void close(Unit& unit) {
        for (Gate& gate : unit.gates) {
            gate.kept = __atomic_load_n(gate.word, __ATOMIC_RELAXED);
            __atomic_store_n(gate.word, Assembler::jumpFrom(gate.word, gate.way), __ATOMIC_RELEASE);
            changed.push_back(gate.word);
        }
        unit.resting = true;
    }
    void open(Unit& unit) {
        for (const Gate& gate : unit.gates) {
            __atomic_store_n(gate.word, gate.kept, __ATOMIC_RELEASE);
            changed.push_back(gate.word);
        }
        cleanChanged();
        unit.resting = false;
        counts.kept++;
    }
    // Its stretch is used again.
    void end(Unit& unit) {
        if (!unit.number) return;
        if (!unit.resting) close(unit);
        cleanChanged();
        Block& block = blocks[unit.number - 1];
        block.unit = 0;
        if (block.tries < TRIES) block.tries++;
        countAgain(block);
        leadAllTo(unit.number, rooms.back()->start + block.code);
        unit = {};
        counts.closed++;
    }

    void ring() {
        __atomic_fetch_add(&bell, 1, __ATOMIC_SEQ_CST);
        system::wakeAll(&bell);
    }

    // A stretch ran often.
    void wish(uint64_t key) {
        const size_t at = placeOf(key);
        if (!entries(list.get())[at].code) return;
        Block& block = blocks[numbers[at] - 1];
        if (!block.counted || block.unit || block.resting) return;
        leadFirst(block, nullptr);
        if (block.asked || block.tries >= TRIES) return;
        if (wished - __atomic_load_n(&served, __ATOMIC_ACQUIRE) >= WISHES) return countAgain(block);
        block.asked = 1;
        wishes[wished % WISHES] = {key, rooms.back().get(), rooms.back()->start + block.code, rooms.back()->start + block.aside};
        __atomic_store_n(&wished, wished + 1, __ATOMIC_SEQ_CST);
        if (hasHelp()) return ring();
        while (served != wished) {
            serve();
            takeOver();
        }
    }

    // Whether the other thread is there. It is started where it is not.
    bool hasHelp() {
        if (options.apart && !alive) {
            alive = 1;
            if (!system::startThread([](void* parts) { static_cast<Parts*>(parts)->work(); }, this)) {
                alive = 0;
                options.apart = false;
                // Nobody waits for work that is only likely to be of use.
                options.likely = nullptr;
                options.ran = nullptr;
            }
        }
        return options.apart;
    }

    // There may be something to translate ahead, or enough that is new to be kept in mind.
    void lookAhead() {
        if (!options.likely) return;
        const uint32_t now = __atomic_load_n(options.news, __ATOMIC_RELAXED);
        if (now == newsSeen && (alive || fresh.size() < WORTH)) return;
        const bool isNew = now != newsSeen;
        newsSeen = now;
        if (options.apart) {
            if (hasHelp() && isNew) ring();
            return;
        }
        while (ahead()) takeOver();
    }

    // Passes on what is new. Not for a thread that has the lock.
    void tell() {
        std::vector<Ran> all;
        {
            const Holding holding(lock);
            all.swap(fresh);
        }
        if (options.ran && !all.empty()) options.ran(options.context, all.data(), all.size());
    }

    // What the other thread does.
    void work() {
        // Nobody can tell when a program ends: on a phone it is gone from one moment to the next. So what is
        // new is told while there is more to do as well.
        constexpr uint64_t OFTEN_ENOUGH = 2000000000;
        uint64_t told = system::ticks();
        for (int idle = 0;;) {
            if (const uint64_t now = system::ticks(); now - told >= OFTEN_ENOUGH) {
                tell();
                told = now;
            }
            const uint32_t rang = __atomic_load_n(&bell, __ATOMIC_SEQ_CST);
            if (!__atomic_load_n(&leaving, __ATOMIC_SEQ_CST)) {
                if (served != __atomic_load_n(&wished, __ATOMIC_ACQUIRE)) {
                    serve();
                    idle = 0;
                    continue;
                }
                if (ahead()) {
                    idle = 0;
                    continue;
                }
                // A program may end when its last thread does, so this one does not stay for nothing.
                constexpr int SECOND = 10, LONGEST = 2 * SECOND;
                const bool looks = options.look && options.look(options.context);
                if (idle++ < LONGEST || looks) {
                    system::waitWhile(&bell, rang, 1000 / SECOND);
                    continue;
                }
                tell();
            }
            const Holding holding(lock);
            if ((served != wished || bell != rang) && !leaving) continue;
            __atomic_store_n(&alive, 0, __ATOMIC_RELEASE);
            system::wakeAll(&alive);
            return;
        }
    }

    // Waits for a place for one more that is done. False if there is no use in that any more.
    bool waitForPlace() {
        while (finished - __atomic_load_n(&seen, __ATOMIC_ACQUIRE) >= DONE) {
            if (__atomic_load_n(&leaving, __ATOMIC_RELAXED)) return false;
            system::waitWhile(&seen, finished - DONE);
            // Where nobody came by in all this time, nobody is kept waiting either.
            if (finished - __atomic_load_n(&seen, __ATOMIC_ACQUIRE) >= DONE && lock.tryLock()) {
                takeOver();
                lock.unlock();
            }
        }
        return true;
    }

    // Whether there is a part of that room to write to, which is taken if there was none yet.
    bool enterRoom(Room& room) {
        if (makersRoom == room.number) return true;
        maker.ground = {};
        if (!give(room, maker)) return false;
        makersRoom = room.number;
        aheadWords = 0;
        return true;
    }
    bool makeIn(Room& room, uint64_t key, Translator::Kind kind) {
        return maker.translate(key, kind) || (maker.full && give(room, maker) && maker.translate(key, kind));
    }

    void hand(const Room& room, bool ahead) {
        auto& place = done[finished % DONE];
        std::swap(static_cast<Written&>(maker), place.what);
        place.room = room.number;
        place.ahead = ahead;
        __atomic_store_n(&finished, finished + 1, __ATOMIC_RELEASE);
    }

    // Translates one more place that is likely to be needed. False if there is none.
    bool ahead() {
        // The program itself needs most of a room.
        if (!options.likely || aheadWords > options.room / 4 / 6) return false;
        if (nextLikely == likelyCount) {
            nextLikely = 0;
            likelyCount = options.likely(options.context, likely, BATCH);
            if (!likelyCount) return false;
        }
        if (!waitForPlace()) return false;
        const Ran& place = likely[nextLikely++];
        const uint64_t key = Translator::keyOf(place.pc, place.top);
        // From here on no room and no list goes away.
        __atomic_store_n(&looking, 1, __ATOMIC_SEQ_CST);
        Room& room = *__atomic_load_n(&present, __ATOMIC_SEQ_CST);
        if (!ready(key) && !(options.leave && options.foreign(options.context, place.pc)) && enterRoom(room)) {
            const uint32_t now = __atomic_load_n(&changes, __ATOMIC_ACQUIRE);
            if (now != changesSeen) maker.forget();
            changesSeen = now;
            const Ground before = maker.ground;
            const bool made = makeIn(room, key, place.counted && options.often >= 0 ? Translator::Kind::Counted : Translator::Kind::Stretch);
            const Run* const run = made ? &maker.runs.front() : nullptr;
            if (made && run->length && run->care == Care::None) {
                aheadWords += uint64_t(maker.end[0] - maker.begin[0]) + uint64_t(maker.end[1] - maker.begin[1]);
                hand(room, true);
            } else if (made && maker.begin[0] == before.hot) {
                maker.ground = before;
            }
        }
        __atomic_store_n(&looking, 0, __ATOMIC_RELEASE);
        return true;
    }

    void serve() {
        const Wish wish = wishes[served % WISHES];
        if (!waitForPlace()) return __atomic_store_n(&served, served + 1, __ATOMIC_RELEASE);
        Room& room = *wish.room;
        const bool good = __atomic_load_n(&starts[__atomic_load_n(&newest, __ATOMIC_RELAXED)], __ATOMIC_ACQUIRE) == room.start && enterRoom(room) &&
            makeIn(room, wish.key, Translator::Kind::Whole);
        maker.key = wish.key;
        if (!good) maker.first = nullptr;
        hand(room, false);
        if (good) {
            // The next one who comes to that stretch leaves it to take this over.
            __atomic_store_n(&counters[Shared::counterOf(wish.key)], (1u << options.often) - 1, __ATOMIC_RELAXED);
            uint32_t nothing = NOTHING;
            const uint32_t word = Assembler::jumpFrom(wish.first, wish.aside);
            if (__atomic_compare_exchange_n(wish.first, &nothing, word, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) clean(wish.first, wish.first + 1);
        }
        __atomic_store_n(&served, served + 1, __ATOMIC_SEQ_CST);
    }

    void takeOver() {
        while (seen != __atomic_load_n(&finished, __ATOMIC_ACQUIRE)) {
            const auto& place = done[seen % DONE];
            if (place.room == rooms.back()->number) place.ahead ? useAhead(place.what) : use(place.what);
            __atomic_store_n(&seen, seen + 1, __ATOMIC_RELEASE);
            if (options.apart) system::wake(&seen);
        }
    }

    // Adds a stretch that nobody asked for yet.
    void useAhead(const Written& w) {
        if (entries(list.get())[placeOf(w.key)].code || !translator.isSame(w.runs.front())) return;
        enlist(w);
        Block& block = blocks[add(w.key, w.first) - 1];
        block.code = uint32_t(w.first - rooms.back()->start);
        describe(block, w);
        counts.blocks++;
        counts.ahead++;
        __atomic_fetch_add(&facts.ahead, 1, __ATOMIC_RELAXED);
    }

    void use(const Written& w) {
        const size_t at = placeOf(w.key);
        if (!entries(list.get())[at].code) return;
        const uint32_t number = numbers[at];
        Block& block = blocks[number - 1];
        if (!block.counted || block.unit || !block.asked) return;
        block.asked = 0;
        if (rooms.back()->isWorn()) return countAgain(block);
        if (!w.first) {
            block.tries = TRIES;
            return leadFirst(block, nullptr);
        }
        // Only now it is certain that changes to the program's code are heard of.
        bool same = true;
        for (const Run& run : w.runs) same = same && translator.isSame(run);
        if (!same) {
            block.tries++;
            return countAgain(block);
        }
        enlist(w);
        uint32_t* const start = rooms.back()->start;
        units.push_back({number, uint32_t(w.first - start), false, w.runs, w.gates});
        block.unit = uint32_t(units.size());
        for (const Run& run : w.runs) {
            for (uint32_t done = 0; done < run.length; done += LONGEST) {
                Block& piece = blocks[newBlock(run.pc + done) - 1];
                piece.piece = 1;
                piece.length = (run.length - done < LONGEST ? run.length - done : LONGEST) & 0xFFFF;
                piece.care = uint32_t(run.care) & 3;
                piece.unit = uint32_t(units.size());
            }
        }
        leadFirst(block, w.first);
        leadAllTo(number, w.first);
        for (TableEntry* table : tables) {
            TableEntry& e = entry(table, w.key);
            if (__atomic_load_n(&e.pc, __ATOMIC_RELAXED) == w.key) __atomic_store_n(&e.code, w.first, __ATOMIC_RELAXED);
        }
        counts.wholes++;
        __atomic_fetch_add(&facts.wholes, 1, __ATOMIC_RELAXED);
    }

    // ---- Changes ----

    static TableEntry& entry(void* table, uint64_t key) { return static_cast<TableEntry*>(table)[key & ((1u << TABLE_BITS) - 1)]; }
    // Zeros are nobody's key anywhere but in the first place, where a key of 0 belongs. So a new table
    // is as good as empty, and a thread that runs little code has only a little of it in memory.
    static TableEntry* newTable() {
        auto* const table = static_cast<TableEntry*>(system::takeRoom(THREAD_SIZE));
        table[0].pc = NOWHERE;
        return table;
    }
    static void clear(TableEntry* table) {
        for (size_t n = 0; n < size_t(1) << TABLE_BITS; n++) {
            if (__atomic_load_n(&table[n].pc, __ATOMIC_RELAXED)) __atomic_store_n(&table[n].pc, NOWHERE, __ATOMIC_RELAXED);
        }
    }

    // No stretch and no piece is longer than this, in bytes.
    static constexpr uint32_t LONGEST = Translator::LONGEST * 15;

    // The program's code from here to there may not be what it was. Stretches that look after
    // themselves notice that without us, unless even that is not possible any more.
    void drop(uint64_t from, uint64_t to, bool all) {
        auto page = pages.lower_bound((from > LONGEST ? from - LONGEST : 0) / PAGE);
        for (; page != pages.end() && page->first * PAGE < to; ++page) {
            for (uint32_t* link = &page->second; *link;) {
                const uint32_t number = *link;
                Block& block = blocks[number - 1];
                const uint64_t pc = addressOf(block.key);
                const Care care = Care(block.care);
                const bool isOver = block.piece && !units[block.unit - 1].number;
                if (!isOver && (pc >= to || pc + block.length <= from)) {
                    link = &block.next;
                    continue;
                }
                if (block.piece) {
                    if (!isOver) {
                        Unit& unit = units[block.unit - 1];
                        if (care == Care::None) end(unit);
                        else if (!unit.resting) close(unit);
                    }
                    if (units[block.unit - 1].number) {
                        link = &block.next;
                        continue;
                    }
                } else if (care != Care::None) {
                    if (!block.resting && (all || care == Care::Watched)) rest(block);
                    link = &block.next;
                    continue;
                } else {
                    if (block.unit) end(units[block.unit - 1]);
                    forget(block.key);
                    while (block.from) {
                        Jump& jump = rooms.back()->jump(block.from - 1);
                        rooms.back()->unjoin(jump);
                        block.from = jump.next == LAST ? 0 : jump.next;
                        jump.next = 0;
                    }
                }
                *link = block.next;
                block = {};
                block.next = freeBlock;
                freeBlock = number;
            }
        }
        cleanChanged();
    }

    void forget(uint64_t key) {
        __atomic_store_n(&entries(list.get())[placeOf(key)].code, nullptr, __ATOMIC_RELAXED);
        // A thread that just found it there notes that down first and then looks once more.
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        for (TableEntry* table : tables) {
            TableEntry& e = entry(table, key);
            if (__atomic_load_n(&e.pc, __ATOMIC_RELAXED) == key) __atomic_store_n(&e.pc, NOWHERE, __ATOMIC_RELAXED);
        }
    }

    // The code of a stretch that is known already, noted down for this thread.
    const void* note(TableEntry& known, uint64_t key) {
        const void* const code = ready(key);
        if (!code) return nullptr;
        known.code = code;
        __atomic_store_n(&known.pc, key, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (ready(key) == code) return code;
        __atomic_store_n(&known.pc, NOWHERE, __ATOMIC_RELAXED);
        return nullptr;
    }
};

Machine::Machine(const Options& options) : parts(std::make_unique<Parts>(options)) {}
Machine::~Machine() = default;
bool Machine::ready() const { return !parts->rooms.empty(); }

Counts Machine::counts() const {
    const Holding holding(parts->lock);
    Counts result = parts->counts;
    result.instructions = parts->translator.instructions;
    if (ready()) {
        const Parts::Room& room = *parts->rooms.back();
        result.code = room.start;
        result.rooms = parts->roomsMade;
        result.distant += room.waysTaken();
        result.size = uint64_t(room.allowed) * room.each * 4;
        result.full = uint64_t(room.taken < room.allowed ? room.taken : room.allowed) * 100 / room.allowed;
    }
    return result;
}

// Those that programs know of each other's threads. The carry is kept the other way around here.
static void takeRegisters(State& state, const Registers& program) {
    for (int r = 0; r < 16; r++) state.gpr[r] = r == 4 ? program.sp : program.x[HOST[r]];
    state.nzcv = program.nzcv ^ 1u << 29;
    memcpy(state.vector, program.v, sizeof(state.vector));
}

Stop Machine::run(State& state, uint64_t finish, bool stopped) {
    Parts& p = *parts;
    if (!state.table) {
        const Holding holding(p.lock);
        p.tables.push_back(Parts::newTable());
        state.table = p.tables.back();
        state.returns = 0;
    }
    if (!state.returns) state.returns = endOfRing(state.table);
    const auto isOurs = [](Stop stop) { return stop == Stop::Link || stop == Stop::Lookup || stop == Stop::Stale || stop == Stop::Again || stop == Stop::Often; };
    if (stopped && !isOurs(state.stop) && !state.wanted) return state.stop;
    // How the thread came here.
    for (Stop why = stopped ? state.stop : Stop::None;; why = state.stop) {
        if (state.wanted) {
            takeRegisters(state, *state.wanted);
            state.pc = state.wanted->pc;
            state.once = 0;
            __atomic_store_n(&state.wanted, nullptr, __ATOMIC_RELEASE);
            why = Stop::None;
        }
        if (state.pc == finish) return Stop::Finished;
        const uint64_t key = Translator::keyOf(state.pc, state.top);
        const void* code = nullptr;
        TableEntry& known = Parts::entry(state.table, key);
        // From a jump that can go straight from now on, or from code that may not be what it was, or may
        // be replaced by better: then what is noted down for this thread leads nowhere else.
        const bool plain = why == Stop::None || why == Stop::Lookup;
        if (state.once) {
            const Holding holding(p.lock);
            if (p.translate(key, Translator::Kind::Once)) code = p.translator.first;
            state.once = 0;
        } else if (plain && known.pc == key) {
            code = known.code;
        } else if (p.options.foreign && (state.top || !p.options.leave) && p.options.foreign(p.options.context, state.pc)) {
            return state.stop = Stop::Foreign;
        } else if (!plain || !(code = p.note(known, key))) {
            const uint64_t asked = system::ticks();
            const Holding holding(p.lock);
            const uint64_t begun = system::ticks();
            p.counts.waited += begun - asked;
            p.takeOver();
            p.lookAhead();
            if (why == Stop::Stale) p.wear(key);
            if (why == Stop::Often) p.wish(key);
            // A direct jump reaches only as far as the same room.
            const uint32_t* const site = why == Stop::Link ? reinterpret_cast<const uint32_t*>(state.link) - 1 : nullptr;
            const uint32_t room = p.rooms.back()->number;
            const bool near = site && p.rooms.back()->holds(site);
            const uint32_t jump = near ? p.rooms.back()->jumpAt(site) : 0;
            // Runs are counted where the program can come again and again.
            const bool returns = plain || (near && p.rooms.back()->jump(jump).returns);
            if (const uint32_t number = p.find(key, returns || !site, returns)) {
                code = p.codeOf(number);
                if (near && p.rooms.back()->number == room) p.lead(jump, number, true);
                known.code = code;
                known.pc = key;
            }
            p.counts.spent += system::ticks() - begun;
        }
        if (!code) return Stop::Full;
        p.counts.entries++;
        __atomic_load_n(&p.enter, __ATOMIC_ACQUIRE)(&state, code);
        if (!isOurs(state.stop)) return state.stop;
    }
}

bool Machine::holds(const void* at) const {
    for (const auto& place : parts->starts) {
        const uint32_t* const start = __atomic_load_n(&place, __ATOMIC_ACQUIRE);
        if (start && at >= start && at < start + parts->options.room / 4) return true;
    }
    return false;
}

uint64_t Machine::instructionAt(const void* at) {
    const Holding holding(parts->lock);
    uint64_t pc = 0;
    Mark mark;
    if (const Parts::Room* room = parts->roomOf(at)) room->markOf(static_cast<const uint32_t*>(at), mark, pc);
    return pc;
}

bool Machine::look(const void* at, Sight& sight) {
    if (!holds(at)) return false;
    const auto* const word = static_cast<const uint32_t*>(at);
    const uint32_t now = __atomic_load_n(word, __ATOMIC_RELAXED);
    const uint32_t distant = now & 0x3F200C00;
    // Fences, loads and stores that keep the order, those that lock, and changes made at once.
    sight.orders = (now & 0xFFFFF0FF) == 0xD50330BF || (now & 0x3F000000) == 0x08000000 || (now & 0x3FFFFC00) == Assembler::LDAPR ||
        distant == 0x19000000 || (now & 0x3B200C00) == 0x38200000;
    const Holding holding(parts->lock);
    const Parts::Room* const room = parts->roomOf(at);
    Mark mark;
    uint64_t kind;
    if (!room || !room->markOf(word, mark, sight.pc, &kind)) return false;
    sight.whole = kind == Parts::Room::WHOLE;
    sight.loose = kind == Parts::Room::LOOSE;
    return true;
}

bool Machine::capture(State& state, const Registers& from) {
    Parts& p = *parts;
    // A helper finds the state saved, and its own place in the code next to it.
    const bool helping = state.helping;
    const auto* at = reinterpret_cast<const uint32_t*>(helping ? state.helping - 4 : from.pc);
    const Holding holding(p.lock);
    const Parts::Room* room = p.roomOf(at);
    if (!room) return false;
    uint64_t pc = 0;
    Mark mark;
    if (!room->markOf(at, mark, pc)) return false;
    state.pc = pc;
    state.top = mark.top;
    if (helping) return true;
    for (int r = 0; r < 16; r++) state.gpr[r] = p.options.wide ? from.x[HOST[r]] : uint32_t(from.x[HOST[r]]);
    state.nzcv = mark.added ? from.nzcv ^ 1u << 29 : from.nzcv;
    state.parity = from.x[PARITY];
    state.adjust = from.x[ADJUST];
    state.returns = from.x[RETURNS];
    memcpy(state.vector, from.v, sizeof(state.vector));
    for (int n = 0; n < 8; n++) memcpy(&state.media[n], from.v[MEDIA + n], 8);
    for (int n = 0; n < WAITERS; n++) {
        const uint32_t waiter = mark.waiting >> 6 * n & 63;
        if (waiter & 32) memcpy(state.vector[waiter & 15], from.v[WAITING + n], waiter & 16 ? 8 : 4);
    }
    return true;
}

void Machine::leave(State& state, Registers& registers) {
    const auto* frame = reinterpret_cast<const uint64_t*>(state.frame);
    for (int n = 0; n < 12; n++) registers.x[19 + n] = frame[n];
    for (int n = 0; n < 8; n++) memcpy(registers.v[8 + n], &frame[12 + n], 8);
    registers.sp = state.frame + ENTRY_FRAME;
    registers.pc = registers.x[30];
    state.helping = 0;
    state.stop = Stop::Lookup;
}

void Machine::note(State& state, const Registers& from) const {
    if (parts->partAt(reinterpret_cast<const void*>(from.pc)) != 3) return;
    for (int r = 0; r < 16; r++) state.gpr[r] = from.x[HOST[r]];
    state.nzcv = from.nzcv;
}

void Machine::see(const State& state, const Registers& from, Registers& program, Glue glue, uint64_t to) const {
    Parts& p = *parts;
    if (const Registers* const wanted = state.wanted) {
        program = *wanted;
        return;
    }
    program = from;
    const auto* at = reinterpret_cast<const uint32_t*>(from.pc);
    const int part = p.partAt(at);
    const bool live = part == 3 || glue == Glue::Live;
    if (live) {
        program.sp = from.x[STACK];
        program.pc = glue == Glue::Live ? to : state.pc;
    } else {
        for (int r = 0; r < 16; r++) (r == 4 ? program.sp : program.x[HOST[r]]) = state.gpr[r];
        program.nzcv = state.nzcv;
        program.pc = state.pc;
        memcpy(program.v, state.vector, sizeof(state.vector));
        // In a helper, or on the way back from it.
        const uint64_t helping = state.helping ? state.helping : part == 2 ? state.link : 0;
        at = helping ? reinterpret_cast<const uint32_t*>(helping) - 1 : nullptr;
    }
    program.nzcv ^= 1u << 29;
    if (glue != Glue::None || !at) return;

    // Whoever has the lock is done soon, unless it is stopped as well. Those who come meanwhile wait for
    // a moment at most and are not woken, since that is the system's work.
    constexpr int TURNS = 20000;
    bool ours = false;
    for (int n = 0; n < TURNS && !(ours = p.lock.tryLock(system::PASSING)); n++) asm volatile("yield");
    if (!ours) return;
    uint64_t pc = 0;
    Mark mark;
    const Parts::Room* const room = p.roomOf(at);
    const Shared* const shared = room ? &room->sharedAt(at) : nullptr;
    // On the way to a helper: what called it is in the register for that.
    if (live && shared && at >= shared->help && at < shared->helped) at = reinterpret_cast<const uint32_t*>(from.x[LINK]) - 1;
    if (room && room->markOf(at, mark, pc)) {
        program.pc = pc;
        if (live && mark.added) program.nzcv ^= 1u << 29;
        for (int n = 0; n < WAITERS && live; n++) {
            const uint32_t waiter = mark.waiting >> 6 * n & 63;
            if (waiter & 32) memcpy(program.v[waiter & 15], from.v[WAITING + n], waiter & 16 ? 8 : 4);
        }
    } else if (live && shared && at >= shared->lookup && at < shared->help) {
        program.pc = from.x[PLACE] & ((1ull << Translator::TOP_AT) - 1);
    }
    p.lock.drop();
}

Machine::Going Machine::change(State& state, Registers& from, const Registers& given, const Registers& program, Registers& place, Glue glue) const {
    // What the program has no name for is not compared.
    uint32_t others = 0, vectors = 0;
    for (int r = 0; r < 16; r++) if (r == 4 ? given.sp != program.sp : given.x[HOST[r]] != program.x[HOST[r]]) others |= 1u << r;
    for (int r = 0; r < 16; r++) if (memcmp(given.v[r], program.v[r], 16)) vectors |= 1u << r;
    const int part = parts->partAt(reinterpret_cast<const void*>(from.pc));
    const bool elsewhere = given.pc != program.pc;
    if (!elsewhere && !others && !vectors) return Going::On;
    if (part == 3 || glue == Glue::Live) {
        if (elsewhere) return Going::Anew;
        for (int r = 0; r < 16; r++) if (others >> r & 1) from.x[HOST[r]] = r == 4 ? program.sp : program.x[HOST[r]];
        for (int r = 0; r < 16; r++) if (vectors >> r & 1) memcpy(from.v[r], program.v[r], 16);
        return Going::Changed;
    }
    if (part >= 0 || glue == Glue::Idle) {
        // Nothing here has a lock, or is half done.
        state.helping = 0;
        state.wanted = nullptr;
        return Going::Anew;
    }
    if (!elsewhere && !state.wanted) {
        for (int r = 0; r < 16; r++) if (others >> r & 1) state.gpr[r] = r == 4 ? program.sp : program.x[HOST[r]];
        for (int r = 0; r < 16; r++) if (vectors >> r & 1) memcpy(state.vector[r], program.v[r], 16);
        return Going::On;
    }
    place = program;
    __atomic_store_n(&state.wanted, &place, __ATOMIC_RELEASE);
    return Going::On;
}

bool Machine::unaligned(void* at) {
    Parts& p = *parts;
    const Holding holding(p.lock);
    Parts::Room* const room = p.roomOf(at);
    if (!room) return false;
    auto* const word = static_cast<uint32_t*>(at);
    const uint32_t found = __atomic_load_n(word, __ATOMIC_ACQUIRE);
    // Another thread may have been here first.
    if ((found & 0xFC000000) == 0x14000000) return true;
    const uint32_t kind = found & 0x3FFFFC00, distant = found & 0x3FE00C00;
    const bool isLoad = kind == Assembler::LDAR || kind == Assembler::LDAPR || distant == Assembler::LDAPUR;
    const bool isStore = kind == Assembler::STLR || distant == Assembler::STLUR;
    const uint32_t offset = distant == Assembler::LDAPUR || distant == Assembler::STLUR ? found >> 12 & 0x1FF : 0;
    // The plain ones that take any small distance.
    const uint32_t plain = (isLoad ? 0x38400000u : 0x38000000u) | (found & 0xC00003FF) | offset << 12;
    uint64_t pc = 0;
    Mark mark;
    if ((!isLoad && !isStore) || !room->markOf(word, mark, pc)) return false;
    constexpr int LENGTH = 4;
    // It has to be close, for on the way there no register may be used.
    uint32_t *&next = room->kept ? room->keeps[room->partOf(word)].next : p.translator.ground.cold;
    uint32_t* const& end = room->kept ? room->keeps[room->partOf(word)].end : p.translator.ground.coldEnd;
    const bool isNew = room == p.rooms.back().get();
    if (!isNew || (end - next < LENGTH && (room->kept || !p.give(*room, p.translator)))) {
        // Nothing can be added to an old room, and soon nobody is there. The plain kind will do.
        replace(word, plain);
        return true;
    }
    Assembler& a = p.translator;
    uint32_t* const aside = a.code = next;
    a.limit = end;
    if (isStore) a.barrier();
    a.put(plain);
    if (isLoad) a.barrierAfterLoad();
    a.jump(word + 1);
    next = a.code;
    room->note(aside, mark, pc);
    clean(aside, a.code);
    room->aim(word, aside);
    return true;
}

void Machine::forgetThread(State& state) {
    const Holding holding(parts->lock);
    auto& tables = parts->tables;
    for (size_t n = 0; n < tables.size(); n++) {
        if (tables[n] != state.table) continue;
        system::giveRoom(tables[n], THREAD_SIZE);
        tables.erase(tables.begin() + ptrdiff_t(n));
        break;
    }
    state.table = nullptr;
    state.returns = 0;
}

void Machine::forget(uint64_t from, uint64_t size) {
    Parts& p = *parts;
    const Holding holding(p.lock);
    p.translator.forget();
    __atomic_fetch_add(&p.changes, 1, __ATOMIC_RELEASE);
    p.drop(from, from + size, false);
}

void Machine::forget(uint64_t from, uint64_t size, const std::function<void()>& then) {
    Parts& p = *parts;
    const Holding holding(p.lock);
    p.translator.forget();
    p.drop(from, from + size, true);
    then();
    __atomic_fetch_add(&p.changes, 1, __ATOMIC_RELEASE);
}

}  // namespace cpu
