// Memory for objects. Nothing ever moves, because the player holds bare addresses. What is alive
// is found while the program runs on: it only stands still for a few moments, to agree that marking
// has begun and to look at what the stacks hold. A player that does not ask for steps
// may store references without telling. With that one everything alive is read once more, in the
// order of the memory and by several threads, while it stands still for the last time.
#include <algorithm>
#include <chrono>
#include <condition_variable>

#include "code.h"
#include "runtime.h"

namespace clr {

Object* tombstone;
void (*onCollection)(int stage);

namespace {

constexpr u32 BLOCK = 16 << 10, GRANULES = BLOCK / 16;
enum Kind : u8 { FREE, SMALL, LARGE, REST, DIRTY, LEAVING };  // DIRTY: free, with what was in it. LEAVING: free soon
bool isFree(u8 kind) { return kind == FREE || kind == DIRTY; }

struct Block {
    u32 size;                // of an object; of all of them for a large one
    u32 inverse;             // to divide by the size
    u32 epoch;               // the collection after which its books were put right
    u8 hasReferences, number;
    bool owned;              // a thread allocates from it
    u64 marks[GRANULES / 64], used[GRANULES / 64];
};

u8* base;
u8* kinds;                   // of each block
u32* distances;              // how far a later block of a large object is from its first one
Block* blocks;
u32 blockCount, highest, lowestFree;
u32 epoch = 1;

std::mutex heapLock;
std::atomic<u32> wanting;                   // threads of the program that wait for it
std::vector<u32> partly[2][SIZE_CLASSES];  // blocks with room that nobody uses
std::atomic<u64> used, allocated;          // bytes: after the last collection, and since then
// What may be allocated until the next collection begins, until the program is slowed down because that
// one takes too long, and until it has to wait.
std::atomic<u64> threshold, slowed, held;
std::atomic<u64> nextWait;                  // when that much was allocated, whoever allocates waits a moment
std::atomic<int> count;
u32 freeKept;                               // free blocks that still have their memory

std::mutex collectLock;
std::condition_variable collectAsked, collectDone;
bool noMore;                                               // the program ends, under collectLock
bool asked;
std::atomic<u64> finished, begun;
bool incremental, ready;
std::atomic<int> paused;
bool markingNow;

// The collector takes the lock again and again, and whoever waits for it would hardly get it.
struct Wanting {
    Wanting() { wanting++; heapLock.lock(); wanting--; }
    ~Wanting() { heapLock.unlock(); }
};

struct Spin {
    std::atomic_flag flag = ATOMIC_FLAG_INIT;
    void lock() { while (flag.test_and_set(std::memory_order_acquire)) sys::yield(); }
    void unlock() { flag.clear(std::memory_order_release); }
};

template <class T> T* table(size_t count) {
    u8* const at = sys::pages(count * sizeof(T));
    if (!at) fatal("there is no memory for the collector's books");
    return reinterpret_cast<T*>(at);
}

// A list that can be read while somebody adds to it, even by one who stopped halfway.
template <class T> struct Lasting {
    static constexpr u32 STEP = 4096;
    std::atomic<T*> chunks[4096] = {};
    std::atomic<u32> size{0};
    Spin lock;
    u32 add(const T& value) {
        const std::lock_guard guard(lock);
        const u32 at = size.load(std::memory_order_relaxed);
        std::atomic<T*>& chunk = chunks[at / STEP];
        if (!chunk.load()) chunk.store(table<T>(STEP));
        chunk.load()[at % STEP] = value;
        size.store(at + 1, std::memory_order_release);
        return at;
    }
    T& operator[](u32 n) { return chunks[n / STEP].load(std::memory_order_acquire)[n % STEP]; }
    template <class F> void each(F what) { for (u32 n = 0, end = size.load(std::memory_order_acquire); n < end; n++) what((*this)[n]); }
};

struct Statics { u8* at; Class* cls; };
struct Outside { u8* at; size_t size; };
Lasting<Object*> permanents;
Lasting<Statics> statics;
Lasting<Outside> outsides;
Lasting<Object*> finalizable, ephemerons;
struct Queue { Lasting<Object*> items; std::atomic<u32> taken{0}; };
Queue finalizing;
std::mutex finalizeLock;
std::condition_variable finalizeAsked;
bool finalizerWoken;
Spin finalizableLock, outsideLock;

// ---- Handles: slots in chunks that never move

struct HandleSlot { Object* object; u8 hold; bool taken; u32 nextFree; };
Lasting<HandleSlot> handles;
u32 freeHandles;                            // the first free one, counted from 1
Spin handleLock;

// ---- What is waiting to be looked at. Grows by pages, never through the C library, because a
// thread that stands still may hold its lock.

struct Stack {
    struct Chunk { Chunk* below; u32 count; Object* items[8189]; };
    Chunk* top = nullptr;
    Chunk* spare = nullptr;
    void push(Object* object) {
        if (!top || top->count == 8189) {
            Chunk* const chunk = spare ? spare : table<Chunk>(1);
            spare = nullptr;
            chunk->below = top;
            chunk->count = 0;
            top = chunk;
        }
        top->items[top->count++] = object;
    }
    Object* pop() {
        while (top && !top->count) {
            Chunk* const empty = top;
            top = top->below;
            if (spare) sys::freePages(reinterpret_cast<u8*>(empty), sizeof(Chunk));
            else spare = empty;
        }
        return top ? top->items[--top->count] : nullptr;
    }
    // Its oldest ones, behind which there is the most to be found.
    u32 part(Object** to, u32 most) {
        const u32 taken = top ? std::min(top->count / 2, most) : 0;
        if (!taken) return 0;
        memcpy(to, top->items, taken * sizeof(Object*));
        top->count -= taken;
        memmove(top->items, top->items + taken, top->count * sizeof(Object*));
        return taken;
    }
};
Stack grey;

// What running threads have found: handed over in pieces.
struct Handed { Handed* next; u32 count; Object* items[510]; };
std::atomic<Handed*> handed;

u32 blockOf(const void* at) { return u32((static_cast<const u8*>(at) - base) / BLOCK); }
bool inside(const void* at) { return at >= base && at < base + size_t(highest) * BLOCK; }

// Sets the mark; false when it was there already.
bool mark(Object* object) {
    const u32 number = blockOf(object);
    Block& block = blocks[number];
    if (kinds[number] == LARGE) return !(std::atomic_ref<u64>(block.marks[0]).fetch_or(1, std::memory_order_relaxed) & 1);
    const u32 granule = u32((reinterpret_cast<u8*>(object) - base) % BLOCK) / 16;
    const u64 bit = 1ull << (granule % 64);
    std::atomic_ref<u64> word(block.marks[granule / 64]);
    if (word.load(std::memory_order_relaxed) & bit) return false;
    return !(word.fetch_or(bit, std::memory_order_relaxed) & bit);
}
bool marked(const Object* object) {
    const u32 number = blockOf(object);
    if (kinds[number] == LARGE) return blocks[number].marks[0] & 1;
    const u32 granule = u32((reinterpret_cast<const u8*>(object) - base) % BLOCK) / 16;
    return blocks[number].marks[granule / 64] >> (granule % 64) & 1;
}
void reach(Object* object, Stack& to = grey) { if (object && inside(object) && mark(object)) to.push(object); }

void look(Object* object, Stack& to) {
    VTable* const table = object->table;
    if (!table) return;  // made this very moment
    const Class* const cls = table->cls;
    if (!cls->isArray()) {
        if (!cls->hasPointers) return;
        u64* const words = reinterpret_cast<u64*>(object);
        eachPointer(cls->pointers, [&](u32 word) { reach(reinterpret_cast<Object*>(std::atomic_ref<u64>(words[word]).load(std::memory_order_acquire)), to); });
        return;
    }
    const Class* const element = cls->element;
    Array* const array = static_cast<Array*>(object);
    if (isReference(&element->type)) {
        Object** const items = array->items<Object*>();
        for (u64 n = 0; n < array->length; n++) reach(std::atomic_ref<Object*>(items[n]).load(std::memory_order_acquire), to);
    } else if (element->hasPointers) {
        const u32 step = element->valueSize();
        u8* at = array->data;
        for (u64 n = 0; n < array->length; n++, at += step)
            // Told for the object, whose value comes after two words.
            eachPointer(element->pointers, [&](u32 word) { reach(reinterpret_cast<Object*>(std::atomic_ref<u64>(reinterpret_cast<u64*>(at)[i64(word) - 2]).load(std::memory_order_acquire)), to); });
    }
}

void takeHanded() {
    for (Handed* one = handed.exchange(nullptr, std::memory_order_acquire); one;) {
        for (u32 n = 0; n < one->count; n++) { mark(one->items[n]); grey.push(one->items[n]); }
        Handed* const next = one->next;
        sys::freePages(reinterpret_cast<u8*>(one), sizeof(Handed));
        one = next;
    }
}
// Looking is mostly waiting for memory, so the next few are asked for while others are looked at.
struct Ahead {
    Object* items[8];
    u32 at = 0, count = 0;
    Object* next(Stack& from) {
        while (count < 8) {
            Object* const object = from.pop();
            if (!object) break;
            __builtin_prefetch(object);
            items[(at + count++) % 8] = object;
        }
        if (!count) return nullptr;
        count--;
        return items[at++ % 8];
    }
};
u64 drain() {
    Ahead ahead;
    u64 count = 0;
    for (; Object* const object = ahead.next(grey); count++) look(object, grey);
    return count;
}

// ---- Several threads that look together, for when everything stands still until they are done. They
// are woken before that: a thread that stands still may hold what the system needs to wake another.

struct Together {
    static constexpr u32 MOST = 4, PIECE = 128;    // more than four of them wait for the memory anyway
    std::mutex lock;
    std::condition_variable asked;
    u64 turn = 0;
    int count = 0;                           // of the helpers there are
    enum Stage : u32 { Over, Soon, Now };
    std::atomic<u32> stage{Over}, looking{0}, idle{0}, here{0};
    std::atomic<u32> block{0};               // the first that is still to be read once more
    // What one has too much of, and whoever has nothing takes.
    Spin shelfLock;
    std::atomic<u32> onShelf{0};
    Object* shelf[PIECE * MOST];
};
Together together;

void give(Stack& own) {
    const std::lock_guard guard(together.shelfLock);
    const u32 there = together.onShelf.load(std::memory_order_relaxed);
    if (there + Together::PIECE <= std::size(together.shelf)) together.onShelf = there + own.part(together.shelf + there, Together::PIECE);
}
bool take(Stack& own) {
    const std::lock_guard guard(together.shelfLock);
    u32 there = together.onShelf.load(std::memory_order_relaxed);
    if (!there) return false;
    for (u32 n = 0; n < Together::PIECE && there; n++) own.push(together.shelf[--there]);
    together.onShelf = there;
    return true;
}
// What is marked in a few blocks, for references that came there after it was looked at.
bool lookAgain(Stack& own) {
    constexpr u32 FEW = 8;
    if (together.block.load(std::memory_order_relaxed) >= highest) return false;
    const u32 first = together.block.fetch_add(FEW);
    for (u32 number = first; number < std::min(first + FEW, highest); number++) {
        Block& block = blocks[number];
        u8* const at = base + size_t(number) * BLOCK;
        if (kinds[number] == LARGE && marked(reinterpret_cast<Object*>(at))) look(reinterpret_cast<Object*>(at), own);
        if (kinds[number] != SMALL || !block.hasReferences) continue;
        for (u32 n = 0; n < GRANULES / 64; n++)
            for (u64 bits = std::atomic_ref<u64>(block.marks[n]).load(std::memory_order_relaxed); bits; bits &= bits - 1)
                look(reinterpret_cast<Object*>(at + (n * 64 + u32(__builtin_ctzll(bits))) * 16), own);
    }
    return first < highest;
}
// Who is counted as looking may still put something on the shelf, so all is found when nobody is.
void lookTogether(Stack& own) {
    Ahead ahead;
    for (;;) {
        while (Object* const object = ahead.next(own)) {
            look(object, own);
            if (together.idle.load(std::memory_order_relaxed) && !together.onShelf.load(std::memory_order_relaxed)) give(own);
        }
        if (lookAgain(own) || take(own)) continue;
        together.idle++;
        together.looking--;
        for (;;) {
            if (!together.looking) { together.idle--; return; }
            if (!together.onShelf) { sys::yield(); continue; }
            together.looking++;
            if (take(own)) break;
            together.looking--;
        }
        together.idle--;
    }
}
void help(void*) {
    sys::nameThread("clr collector");
    Stack own;
    for (u64 seen = 0;;) {
        {
            std::unique_lock guard(together.lock);
            together.asked.wait(guard, [&] { return together.turn != seen; });
            seen = together.turn;
        }
        while (together.stage == Together::Soon) sys::yield();
        // Too late is as good as not at all.
        together.here++;
        if (together.stage == Together::Now) {
            together.looking++;
            lookTogether(own);
        }
        together.here--;
    }
}
void callHelpers() {
    const std::lock_guard guard(together.lock);
    const int wanted = std::min(int(Together::MOST), sys::cores()) - 1;
    while (together.count < wanted && sys::start(help, nullptr, 256 << 10)) together.count++;
    together.stage = Together::Soon;
    together.turn++;
    together.asked.notify_all();
}
void drainTogether(bool again) {
    together.block = again ? 0 : highest;
    together.looking = 1;
    together.stage = Together::Now;
    lookTogether(grey);
    together.stage = Together::Over;
    while (together.here) sys::yield();
}

Object* find(const void* pointer) {
    if (!inside(pointer)) return nullptr;
    u32 number = blockOf(pointer);
    if (kinds[number] == REST) number -= distances[number];
    if (kinds[number] == LARGE) return reinterpret_cast<Object*>(base + size_t(number) * BLOCK);
    if (kinds[number] != SMALL) return nullptr;
    const Block& block = blocks[number];
    const u32 offset = u32((static_cast<const u8*>(pointer) - base) % BLOCK);
    const u32 start = u32(u64(offset) * block.inverse >> 32) * block.size;
    if (start + block.size > BLOCK) return nullptr;
    const u32 granule = start / 16;
    if (!(block.used[granule / 64] >> (granule % 64) & 1)) return nullptr;
    return reinterpret_cast<Object*>(base + size_t(number) * BLOCK + start);
}

// Anything that looks like an address of an object keeps it.
void search(const void* from, const void* to) {
    for (const u64* at = reinterpret_cast<const u64*>(alignUp(uintptr_t(from), 8)); at + 1 <= to; at++)
        if (Object* const object = find(reinterpret_cast<const void*>(*at))) reach(object);
}

// ---- Blocks

u32 takeBlocks(u32 wanted) {
    u32 start = lowestFree, run = 0;
    for (u32 n = start; n < blockCount; n++) {
        if (!isFree(kinds[n])) { run = 0; start = n + 1; continue; }
        if (++run < wanted) continue;
        if (n + 1 > highest) {
            const u32 from = highest, to = u32(alignUp(n + 1, 64));
            if (!sys::commit(base + size_t(from) * BLOCK, size_t(std::min(to, blockCount) - from) * BLOCK)) return ~0u;
            highest = std::min(to, blockCount);
        }
        if (start == lowestFree) lowestFree = n + 1;
        return start;
    }
    return ~0u;
}
struct Stretch { u32 from, count; };
std::vector<Stretch> leaving;               // only the collector's thread has to do with it
void letGo(u32 number, u32 length) {
    // As much as is used until the next collection, or it would go and come back every time.
    const bool keeps = length == 1 && freeKept < threshold / BLOCK;
    for (u32 n = number; n < number + length; n++) kinds[n] = keeps ? DIRTY : LEAVING;
    if (keeps) {
        lowestFree = std::min(lowestFree, number);
        freeKept++;
        return;
    }
    if (!leaving.empty() && leaving.back().from + leaving.back().count == number) leaving.back().count += length;
    else leaving.push_back({number, length});
}
// Giving back takes the system long, and the more often it is asked the longer. So whole stretches go
// at a time, and nobody has to wait for that: it is done without the lock.
void giveBack(bool all) {
    constexpr u32 MANY = 1024;
    while (!leaving.empty() && (all || leaving.size() > 1 || leaving[0].count >= MANY)) {
        const Stretch one = leaving.front();
        leaving.erase(leaving.begin());
        sys::giveBack(base + size_t(one.from) * BLOCK, size_t(one.count) * BLOCK);
        const std::lock_guard guard(heapLock);
        memset(kinds + one.from, FREE, one.count);
        lowestFree = std::min(lowestFree, one.from);
    }
}

// After a collection what has a mark is what there is.
void sweep(u32 number) {
    Block& block = blocks[number];
    if (block.epoch == epoch || isFree(kinds[number]) || kinds[number] == REST || kinds[number] == LEAVING) return;
    block.epoch = epoch;
    if (kinds[number] == LARGE) {
        const bool alive = block.marks[0];
        block.marks[0] = 0;
        if (alive) used += block.size;
        else letGo(number, u32(alignUp(block.size, BLOCK) / BLOCK));
        return;
    }
    u32 alive = 0;
    for (u32 n = 0; n < GRANULES / 64; n++) {
        block.used[n] = block.marks[n];
        block.marks[n] = 0;
        alive += u32(__builtin_popcountll(block.used[n]));
    }
    used += u64(alive) * block.size;
    if (block.owned) return;
    if (!alive) { letGo(number, 1); return; }
    if ((alive + 1) * block.size <= BLOCK) partly[block.hasReferences][block.number].push_back(number);
}

// The objects a thread made since the last time get into the books.
void settleCache(Thread* thread, int references, int number) {
    Thread::Cache& cache = thread->caches[references][number];
    u8*& start = thread->begun[references][number];
    if (!start) return;
    Block& block = blocks[blockOf(cache.end - 1)];
    for (; start < cache.at; start += block.size) {
        const u32 granule = u32((start - base) % BLOCK) / 16;
        block.used[granule / 64] |= 1ull << (granule % 64);
    }
}
void settleCaches(Thread* thread) { for (int r = 0; r < 2; r++) for (int n = 0; n < SIZE_CLASSES; n++) settleCache(thread, r, n); }

// The next stretch of free places from a place on.
bool stretch(u32 number, u32 from, u8** start, u8** end) {
    const Block& block = blocks[number];
    const auto taken = [&](u32 offset) { const u32 granule = offset / 16; return block.used[granule / 64] >> (granule % 64) & 1; };
    u32 at = from;
    while (at + block.size <= BLOCK && taken(at)) at += block.size;
    if (at + block.size > BLOCK) return false;
    u32 to = at;
    while (to + block.size <= BLOCK && !taken(to)) to += block.size;
    *start = base + size_t(number) * BLOCK + at;
    *end = base + size_t(number) * BLOCK + to;
    return true;
}

bool refill(Thread* thread, int references, int number) {
    Thread::Cache& cache = thread->caches[references][number];
    u8*& first = thread->begun[references][number];
    u8 *start = nullptr, *end = nullptr;
    const Wanting guard;
    if (first) {
        const u32 current = blockOf(cache.end - 1);
        sweep(current);
        settleCache(thread, references, number);
        const u32 after = u32(cache.end - (base + size_t(current) * BLOCK));
        if (!stretch(current, after, &start, &end)) {
            blocks[current].owned = false;
            start = nullptr;
        }
    }
    auto& some = partly[references][number];
    while (!start && !some.empty()) {
        const u32 next = some.back();
        some.pop_back();
        if (kinds[next] != SMALL || blocks[next].owned || blocks[next].number != number || blocks[next].hasReferences != references) continue;
        if (!stretch(next, 0, &start, &end)) { start = nullptr; continue; }
        blocks[next].owned = true;
    }
    if (!start) {
        const u32 fresh = takeBlocks(1);
        if (fresh == ~0u) return false;
        if (kinds[fresh] == DIRTY) freeKept--;
        Block& block = blocks[fresh];
        memset(&block, 0, sizeof(block));
        block.size = classSize(number);
        block.inverse = u32((0x100000000ull + block.size - 1) / block.size);
        block.epoch = epoch;
        block.hasReferences = u8(references);
        block.number = u8(number);
        block.owned = true;
        kinds[fresh] = SMALL;
        start = base + size_t(fresh) * BLOCK;
        end = start + BLOCK / block.size * block.size;
    }
    memset(start, 0, size_t(end - start));
    allocated += u64(end - start);
    thread->allocated += u64(end - start);
    first = start;
    cache.at = start;
    cache.end = end;
    return true;
}

// Garbage may take a part of what the phone has left, and never much more than what is in use: where
// little is free, collecting more often is better than being ended by the system.
void setLimits() {
    const u64 left = sys::freeMemory();
    const auto within = [](u64 wanted, u64 least, u64 most) { return std::max(least, std::min(wanted, most)); };
    const u64 first = within(used / 2, 16 << 20, left / 8);
    // What was made while the last round came to its end is there already. The program is not to be stopped
    // for that at once: how far it may go is counted from here.
    const u64 second = std::max(first, allocated.load()) + within(first * 2, 8 << 20, left / 16);
    held = second + within(std::max<u64>(32 << 20, used / 2), 8 << 20, left / 16);
    slowed = second;
    threshold = first;
}

void consider() {
    if (allocated.load(std::memory_order_relaxed) < threshold.load(std::memory_order_relaxed) || paused.load(std::memory_order_relaxed) || !ready) return;
    collect(false);
    // Whoever makes objects faster than they are looked at, as while a level is loaded, is slowed down
    // in small pieces, the more the closer it gets to the limit: to wait for all of it would be one very
    // long frame. Only at the limit is there no other way.
    constexpr u64 PIECE = 256 << 10, MOST = 4;
    const u64 now = allocated.load(std::memory_order_relaxed), from = slowed.load(std::memory_order_relaxed), limit = held.load(std::memory_order_relaxed);
    if (now <= from) return;
    const bool far = now > limit;
    u64 next = nextWait.load(std::memory_order_relaxed);
    if (!far && (now < next || !nextWait.compare_exchange_strong(next, now + PIECE))) return;
    std::unique_lock guard(collectLock);
    const auto over = [goal = begun.load() + asked] { return finished.load() >= goal; };
    if (far) collectDone.wait(guard, over);
    else collectDone.wait_for(guard, std::chrono::microseconds(1000 + 1000 * MOST * (now - from) / (limit - from)), over);
}

Object* takeLarge(u64 size) {
    const Wanting guard;
    const u32 length = u32(alignUp(size, BLOCK) / BLOCK);
    const u32 number = takeBlocks(length);
    if (number == ~0u) return nullptr;
    Block& block = blocks[number];
    memset(&block, 0, sizeof(block));
    block.size = u32(size);
    block.epoch = epoch;
    u8* const at = base + size_t(number) * BLOCK;
    for (u32 n = 0; n < length; n++) {
        if (kinds[number + n] == DIRTY) { freeKept--; memset(at + size_t(n) * BLOCK, 0, BLOCK); }
        kinds[number + n] = n ? REST : LARGE;
        distances[number + n] = n;
    }
    allocated += size;
    return reinterpret_cast<Object*>(at);
}

// ---- A collection

void stopAll() {
    for (Thread* thread = threads; thread; thread = thread->next) {
        thread->isStopped = thread != self() && sys::suspend(thread->native, &thread->stopped);
    }
}
void goOn() { for (Thread* thread = threads; thread; thread = thread->next) if (thread->isStopped) { thread->isStopped = false; sys::resume(thread->native); } }

void searchThreads() {
    for (Thread* thread = threads; thread; thread = thread->next) {
        if (thread->isStopped) {
            const u8* const from = reinterpret_cast<const u8*>(thread->stopped.sp);
            search(thread->stopped.x, thread->stopped.x + 31);
            if (from >= thread->low && from < thread->high) search(from, thread->high);
            else search(thread->low, thread->high);
        }
        if (thread->statics) search(thread->statics, thread->statics + threadStaticsUsed);
        for (Object* const object : {thread->object, thread->managed, thread->running, thread->context, thread->endReason}) reach(object);
        // It may have stopped before the mark was made.
        if (thread->shaded) for (Object* const object : *thread->shaded) { mark(object); grey.push(object); }
    }
}

void searchRest(bool running) {
    permanents.each([](Object* object) { reach(object); });
    statics.each([](const Statics& one) {
        u64* const words = reinterpret_cast<u64*>(one.at);
        eachPointer(one.cls->staticPointers, [&](u32 word) { reach(reinterpret_cast<Object*>(words[word])); });
    });
    outsides.each([&](const Outside& one) {
        // While the program runs it may take such a place away. One that stands still may hold the lock.
        if (running) outsideLock.lock();
        if (one.at) search(one.at, one.at + one.size);
        if (running) outsideLock.unlock();
    });
    handles.each([](const HandleSlot& slot) { if (slot.taken && slot.hold >= u8(Hold::Strong)) reach(slot.object); });
    for (u32 n = finalizing.taken; n < finalizing.items.size; n++) reach(finalizing.items[n]);
}

struct Ephemeron { Object* key; Object* value; };

// A value of such a table lives as long as its key does.
void followEphemerons() {
    for (bool again = true; again;) {
        again = false;
        ephemerons.each([&](Object* table) {
            if (!table || !marked(table)) return;
            Array* const array = static_cast<Array*>(table);
            Ephemeron* const items = array->items<Ephemeron>();
            for (u64 n = 0; n < array->length; n++) {
                Object* const value = items[n].value;
                if (!items[n].key || !value || !inside(value) || marked(value) || (inside(items[n].key) && !marked(items[n].key))) continue;
                reach(value);
                again = true;
            }
        });
        drain();
    }
}
void clearWeak(Hold hold) {
    handles.each([&](HandleSlot& slot) { if (slot.taken && slot.hold == u8(hold) && slot.object && inside(slot.object) && !marked(slot.object)) slot.object = nullptr; });
}

bool finish() {
    followEphemerons();
    clearWeak(Hold::Weak);
    // What wants to be told of its end lives until that has happened.
    bool any = false;
    finalizable.each([&](Object*& object) {
        if (!object || marked(object)) return;
        finalizing.items.add(object);
        reach(object);
        object = nullptr;
        any = true;
    });
    drain();
    followEphemerons();
    clearWeak(Hold::WeakLong);
    ephemerons.each([&](Object*& table) {
        if (!table) return;
        if (!marked(table)) { table = nullptr; return; }
        Array* const array = static_cast<Array*>(table);
        Ephemeron* const items = array->items<Ephemeron>();
        for (u64 n = 0; n < array->length; n++) if (items[n].key && inside(items[n].key) && !marked(items[n].key)) items[n] = {tombstone, nullptr};
    });
    if (onCollection) onCollection(1);
    return any;
}

void tellThreads(u32 marking) { for (Thread* thread = threads; thread; thread = thread->next) thread->marking = marking; }

void run() {
    if (onCollection) onCollection(0);
    const bool steps = incremental;
    // What is made while others are looked at has to be found as well. So the stacks are looked at a few
    // times, until little is new: the rest is for the last time, when nothing goes on.
    constexpr u64 LITTLE = 2000;
    bool first = true;
    for (int turn = 0; turn < 6; turn++) {
        {
            const Guard guard(threadLock);
            const std::lock_guard heap(heapLock);
            stopAll();
            for (Thread* thread = threads; thread; thread = thread->next) settleCaches(thread);
            markingNow = true;
            tellThreads(1);
            searchThreads();
            goOn();
        }
        if (first) searchRest(true);
        u64 found = drain();
        for (int again = 0; again < 8 && handed.load(); again++) { takeHanded(); found += drain(); }
        if (!first && found < LITTLE) break;
        first = false;
    }
    callHelpers();
    {
        const Guard guard(threadLock);
        const std::lock_guard heap(heapLock);
        stopAll();
        for (Thread* thread = threads; thread; thread = thread->next) settleCaches(thread);
        searchThreads();
        for (Thread* thread = threads; thread; thread = thread->next) if (thread->shaded) thread->shaded->clear();
        takeHanded();
        if (!steps) searchRest(false);
        drainTogether(!steps);
        const bool toFinalize = finish();
        markingNow = false;
        tellThreads(0);
        epoch++;
        used = 0;
        allocated = 0;
        nextWait = 0;
        for (auto& kind : partly) for (auto& some : kind) some.clear();
        goOn();
        if (toFinalize) finalizeAsked.notify_all();
    }
    for (u32 n = 0; n < highest; n++) {
        while (wanting) sys::yield();
        {
            const std::lock_guard guard(heapLock);
            sweep(n);
        }
        giveBack(false);
    }
    giveBack(true);
    setLimits();
    count++;
    if (onCollection) onCollection(2);
}

void work(void*) {
    sys::nameThread("clr collector");
    std::unique_lock guard(collectLock);
    for (;;) {
        collectAsked.wait(guard, [] { return asked; });
        asked = false;
        begun++;
        guard.unlock();
        run();
        guard.lock();
        finished = begun.load();
        collectDone.notify_all();
    }
}

} // namespace

int sizeClass(u32 size) {
    if (size <= 256) return int((size + 15) / 16) - 1;             // 0 to 15: up to 256
    if (size <= 512) return 16 + int((size - 256 + 31) / 32) - 1;  // 16 to 23
    if (size <= 1024) return 24 + int((size - 512 + 127) / 128) - 1;
    return 28 + int((size - 1024 + 255) / 256) - 1;                // 28 to 31
}
u32 classSize(int number) {
    if (number < 16) return u32(number + 1) * 16;
    if (number < 24) return 256 + u32(number - 15) * 32;
    if (number < 28) return 512 + u32(number - 23) * 128;
    return 1024 + u32(number - 27) * 256;
}

void startHeap() {
    base = sys::heapStart();
    blockCount = u32((sys::heapEnd() - base) / BLOCK);
    kinds = table<u8>(blockCount);
    distances = table<u32>(blockCount);
    blocks = table<Block>(blockCount);
    rootStatics = [](u8* at, Class* cls) { statics.add({at, cls}); };
    setLimits();
    sys::start(work, nullptr, 512 << 10);
    ready = true;
}

Object* allocate(VTable* table, u32 size) {
    size = u32(alignUp(size, 16));
    consider();
    Object* object;
    if (size > LARGEST_SMALL) {
        object = takeLarge(size);
    } else {
        Thread* const thread = self();
        const int number = sizeClass(size), references = table->cls->hasPointers || (table->cls->isArray() && (isReference(&table->cls->element->type) || table->cls->element->hasPointers));
        Thread::Cache& cache = thread->caches[references][number];
        const u32 step = classSize(number);
        if (cache.at + step > cache.end && !refill(thread, references, number)) object = nullptr;
        else {
            object = reinterpret_cast<Object*>(cache.at);
            std::atomic_ref<u8*>(cache.at).store(cache.at + step, std::memory_order_relaxed);
        }
    }
    if (!object) {
        static thread_local bool again;
        if (again) fatal("there is no memory left for objects");
        again = true;
        collect(true);
        object = allocate(table, size);
        again = false;
        return object;
    }
    object->table = table;
    if (table->cls->finalizer) wantFinalizer(object, true);
    return object;
}

void leaveHeap(Thread* thread) {
    const std::lock_guard guard(heapLock);
    for (int r = 0; r < 2; r++) for (int n = 0; n < SIZE_CLASSES; n++) {
        u8*& first = thread->begun[r][n];
        if (!first) continue;
        const Thread::Cache& cache = thread->caches[r][n];
        const u32 number = blockOf(cache.end - 1);
        sweep(number);
        settleCache(thread, r, n);
        blocks[number].owned = false;
        partly[r][n].push_back(number);
        first = nullptr;
        thread->caches[r][n] = {};
    }
}

void shade(Object* object) {
    if (!object || !markingNow || !inside(object) || marked(object)) return;
    Thread* const thread = self();
    if (!thread) { note("a thread nobody knows stores references"); return; }
    if (!thread->shaded) thread->shaded = new std::vector<Object*>();
    thread->shaded->reserve(510);
    // First into the list and then the mark: the world may stand still between any two steps.
    thread->shaded->push_back(object);
    mark(object);
    if (thread->shaded->size() == 510) giveShaded(thread);
}
void giveShaded(Thread* thread) {
    if (thread->shaded->empty()) return;
    Handed* const piece = table<Handed>(1);
    piece->count = u32(thread->shaded->size());
    memcpy(piece->items, thread->shaded->data(), piece->count * 8);
    piece->next = handed.load();
    while (!handed.compare_exchange_weak(piece->next, piece, std::memory_order_release)) {}
    thread->shaded->clear();
}
void shadeRange(void* start, Class* cls, u64 count) {
    if (!markingNow || !count) return;
    u64* const words = static_cast<u64*>(start);
    if (isReference(&cls->type)) { for (u64 n = 0; n < count; n++) shade(reinterpret_cast<Object*>(words[n])); return; }
    if (!cls->hasPointers) return;
    u8* at = static_cast<u8*>(start);
    for (u64 n = 0; n < count; n++, at += cls->valueSize()) eachPointer(cls->pointers, [&](u32 word) { shade(reinterpret_cast<Object*>(reinterpret_cast<u64*>(at)[i64(word) - 2])); });
}
void copyValue(void* to, const void* from, Class* cls) {
    memmove(to, from, cls->valueSize());
    if (cls->hasPointers) shadeRange(to, cls, 1);
}

Object* permanent(Object* object) {
    if (object) { permanents.add(object); shade(object); }
    return object;
}
void addRoot(void* at, size_t size) { outsides.add({static_cast<u8*>(at), size}); }
void removeRoot(void* at) {
    const std::lock_guard guard(outsideLock);
    outsides.each([&](Outside& one) { if (one.at == at) one.at = nullptr; });
}

void collect(bool wait) {
    if (!ready) return;
    std::unique_lock guard(collectLock);
    if (noMore) return;
    if (!wait && (asked || begun.load() != finished.load())) return;
    const u64 goal = begun.load() + 1;
    asked = true;
    collectAsked.notify_one();
    if (wait) collectDone.wait(guard, [&] { return finished.load() >= goal; });
}
void setIncremental(bool on) { incremental = on; }
bool isIncremental() { return incremental; }
void setCollecting(bool on) { on ? paused-- : paused++; }
bool isCollecting() { return !paused.load(); }
u64 usedBytes() { return used + allocated; }
u64 heapBytes() { return u64(highest) * BLOCK; }
int collections() { return count; }
Object* objectAt(const void* pointer) { return find(pointer); }
bool isMarked(const Object* object) { return !inside(object) || marked(object); }

void wantFinalizer(Object* object, bool on) {
    if (on) {
        static std::atomic<u32> hole;
        const u32 at = hole.load();
        // Places of those that are gone are used again.
        const std::lock_guard guard(finalizableLock);
        for (u32 n = at; n < finalizable.size.load() && n < at + 8; n++) if (!finalizable[n]) { finalizable[n] = object; hole = n + 1; return; }
        hole = at + 8 < finalizable.size.load() ? at + 8 : 0;
        finalizable.add(object);
        return;
    }
    const std::lock_guard guard(finalizableLock);
    finalizable.each([&](Object*& one) { if (one == object) one = nullptr; });
}
Object* nextFinalizable() {
    const std::lock_guard guard(finalizeLock);
    if (finalizing.taken == finalizing.items.size) return nullptr;
    Object* const object = finalizing.items[finalizing.taken];
    finalizing.taken++;
    return object;
}
void waitForFinalizable() {
    std::unique_lock guard(finalizeLock);
    finalizeAsked.wait(guard, [] { return finalizerWoken || finalizing.taken != finalizing.items.size; });
    finalizerWoken = false;
}
void wakeFinalizer() {
    const std::lock_guard guard(finalizeLock);
    finalizerWoken = true;
    finalizeAsked.notify_all();
}
bool isMarking() { return markingNow; }
void addEphemerons(Array* array) { ephemerons.add(array); }

void stopWorld() {
    threadLock.lock();
    stopAll();
}
void startWorld() {
    goOn();
    threadLock.unlock();
}
void stopForGood() {
    const Guard guard(threadLock);
    for (Thread* thread = threads; thread; thread = thread->next) {
        if (thread == self() || !thread->ownStart) continue;
        // Only in the program's own code it holds no lock that somebody still needs. One that waits
        // for something is as good as stopped.
        for (int most = 100; most; most--) {
            if (!sys::suspend(thread->native, &thread->stopped)) break;
            if (findCode(thread->stopped.pc)) break;
            sys::resume(thread->native);
            sys::yield();
        }
    }
}
void collectNoMore() {
    std::unique_lock guard(collectLock);
    noMore = true;
    collectDone.wait(guard, [] { return !asked && begun.load() == finished.load(); });
}
void endAtOnce(int code) {
    // Whoever holds this lock may have stopped this thread, and would be gone before letting it go on.
    threadLock.lock();
    sys::endProcess(code);
}
void eachHeld(const std::function<void(Object*)>& each) { handles.each([&](const HandleSlot& slot) { if (slot.taken && slot.object && slot.hold >= u8(Hold::Strong)) each(slot.object); }); }
void eachStatics(const std::function<void(u8*, Class*)>& each) { statics.each([&](const Statics& one) { each(one.at, one.cls); }); }

// ---- Handles

u32 newHandle(Object* object, Hold hold) {
    const std::lock_guard guard(handleLock);
    HandleSlot slot{object, u8(hold), true, 0};
    u32 number;
    if (freeHandles) {
        number = freeHandles - 1;
        freeHandles = handles[number].nextFree;
        handles[number] = slot;
    } else {
        number = handles.add(slot);
    }
    if (hold >= Hold::Strong) shade(object);
    return (number + 1) << 3 | (u32(hold) + 1);
}
bool isHandle(u32 handle) { const u32 number = (handle >> 3) - 1; return handle >> 3 && number < handles.size.load() && handles[number].taken && handles[number].hold == (handle & 7) - 1; }
Object* handleTarget(u32 handle) {
    if (!isHandle(handle)) return nullptr;
    Object* const object = std::atomic_ref<Object*>(handles[(handle >> 3) - 1].object).load(std::memory_order_acquire);
    // Whoever got hold of it through a weak handle holds it for good.
    if (object && (handle & 7) - 1 < u32(Hold::Strong)) shade(object);
    return object;
}
void setHandleTarget(u32 handle, Object* object) {
    if (!isHandle(handle)) return;
    std::atomic_ref<Object*>(handles[(handle >> 3) - 1].object).store(object, std::memory_order_release);
    if (object) shade(object);
}
void freeHandle(u32 handle) {
    const std::lock_guard guard(handleLock);
    if (!isHandle(handle)) return;
    HandleSlot& slot = handles[(handle >> 3) - 1];
    slot.object = nullptr;
    slot.taken = false;
    slot.nextFree = freeHandles;
    freeHandles = handle >> 3;
}
Hold handleHold(u32 handle) { return Hold((handle & 7) - 1); }

} // namespace clr
