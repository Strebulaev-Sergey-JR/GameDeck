// Threads, locks and waiting, and the threads that do the work of a ThreadPool.
#include <condition_variable>

#include "icalls.h"
#include "locks.h"
#include "threads.h"

namespace clr {

namespace {

// ---- The pool. What there is to do is kept by the library, which only asks for hands.

std::mutex poolLock;
std::condition_variable wanted;
int asked, idle, workers, least = 0, most = 0;

int leastWorkers() { return least ? least : sys::cores(); }
int mostWorkers() { return most ? most : sys::cores() * 100; }

void work(void*) {
    Thread* const thread = attach();
    Object* const internal = internalOf(thread);
    changeState(internal, BACKGROUND, 0);
    internal->at<u8>(CLR_FIELD(known.internalThread, "threadpool_thread")->offset) = 1;
    sys::nameThread("clr pool");
    static Method* const perform = findMethod(findKnown("System.Threading", "_ThreadPoolWaitCallback"), "PerformWaitCallback", 0);
    std::unique_lock guard(poolLock);
    for (;;) {
        if (!asked) {
            idle++;
            const bool come = wanted.wait_for(guard, std::chrono::seconds(20), [] { return asked > 0; });
            idle--;
            if (!come) break;
        }
        asked--;
        guard.unlock();
        Object* thrown = nullptr;
        invoke(perform, nullptr, nullptr, &thrown);
        if (thrown && !isInstance(thrown, known.threadAbort)) { unhandled(thrown); if (!threadsMayFail()) endAtOnce(1); }
        guard.lock();
    }
    workers--;
    guard.unlock();
    detach(thread);
}

bool requestWorker() {
    bool more = false;
    {
        const std::lock_guard guard(poolLock);
        asked++;
        // One that waits comes at once; new ones are made while there are few, or when all are held up.
        if (idle < asked && workers < mostWorkers()) { more = true; workers++; }
    }
    wanted.notify_one();
    if (more && !sys::start(work, nullptr, 1 << 20)) {
        const std::lock_guard guard(poolLock);
        workers--;
        return workers > 0;
    }
    return true;
}

// ---- Waiting

struct InWait {
    Object* const internal = internalOf(self());
    InWait() { changeState(internal, WAITING, 0); }
    ~InWait() { changeState(internal, 0, WAITING); }
};
i32 waitFor(const sys::Handle* handles, i32 count, bool all, i32 milliseconds) {
    checkEnding();
    const u64 begun = sys::ticks();
    for (i32 left = milliseconds;;) {
        u32 result;
        {
            const InWait waiting;
            result = sys::wait(handles, count, all, left);
        }
        if (result != sys::WAIT_ALERTED) return i32(result);
        // A thread that is to end is woken as well, and waits on when it may not end here.
        checkInterrupted(self());
        if (milliseconds >= 0) left = i32(std::max<i64>(0, milliseconds - i64(sys::ticks() - begun) / 10000));
    }
}

Class* notOwner() { return KNOWN("System.Threading", "SynchronizationLockException"); }
const char* const NOT_OWNER = "Object synchronization method was called from an unsynchronized block of code.";

template <class T> T readOrdered(T* at) { return std::atomic_ref<T>(*at).load(std::memory_order_acquire); }
template <class T> void writeOrdered(T* at, T value) { std::atomic_ref<T>(*at).store(value, std::memory_order_release); }
template <class T> T exchange(T* at, T value) { return std::atomic_ref<T>(*at).exchange(value); }
template <class T> T compareExchange(T* at, T value, T with) { std::atomic_ref<T>(*at).compare_exchange_strong(with, value); return with; }
template <class T> T addTo(T* at, T value) { return T(std::atomic_ref<T>(*at).fetch_add(value) + value); }
// Bits that are equal are what counts, also for numbers with a point.
float compareReal(float* at, float value, float with) { return std::bit_cast<float>(compareExchange(reinterpret_cast<u32*>(at), std::bit_cast<u32>(value), std::bit_cast<u32>(with))); }
double compareReal(double* at, double value, double with) { return std::bit_cast<double>(compareExchange(reinterpret_cast<u64*>(at), std::bit_cast<u64>(value), std::bit_cast<u64>(with))); }

const Internal locks[] = {
    INTERNAL("System.Threading.Monitor::Enter", (Object* object) -> void { if (!object) raiseNull("obj"); enter(object, -1); }),
    INTERNAL("System.Threading.Monitor::Exit", (Object* object) -> void { if (!object) raiseNull("obj"); if (!leave(object)) raise(notOwner(), NOT_OWNER); }),
    INTERNAL("System.Threading.Monitor::try_enter_with_atomic_var", (Object* object, i32 milliseconds, u8* taken) -> void {
        if (!object) raiseNull("obj");
        if (*taken) raise("ArgumentException", "Argument must be initialized to false");
        *taken = enter(object, milliseconds);
    }),
    INTERNAL("System.Threading.Monitor::Monitor_test_synchronised", (Object* object) -> bool { return isLocked(object); }),
    INTERNAL("System.Threading.Monitor::Monitor_test_owner", (Object* object) -> bool { return holds(object); }),
    INTERNAL("System.Threading.Monitor::Monitor_pulse", (Object* object) -> void { if (!pulse(object, false)) raise(notOwner(), NOT_OWNER); }),
    INTERNAL("System.Threading.Monitor::Monitor_pulse_all", (Object* object) -> void { if (!pulse(object, true)) raise(notOwner(), NOT_OWNER); }),
    INTERNAL("System.Threading.Monitor::Monitor_wait", (Object* object, i32 milliseconds) -> bool {
        if (!holds(object)) raise(notOwner(), NOT_OWNER);
        bool come;
        {
            const InWait waiting;
            come = waitOn(object, milliseconds);
        }
        checkInterrupted(self());
        return come;
    }),

    INTERNAL("System.Threading.WaitHandle::Wait_internal", (const sys::Handle* handles, i32 count, bool all, i32 milliseconds) -> i32 { return waitFor(handles, count, all, milliseconds); }),
    INTERNAL("System.Threading.WaitHandle::SignalAndWait_Internal", (sys::Handle set, sys::Handle wait, i32 milliseconds) -> i32 {
        if (!sys::setEvent(set) && !sys::releaseMutex(set)) sys::releaseSemaphore(set, 1, nullptr);
        return waitFor(&wait, 1, false, milliseconds);
    }),
    INTERNAL("System.Threading.Mutex::CreateMutex_icall", (bool owned, const char16* name, i32 length, bool* made) -> sys::Handle { return sys::newMutex(owned, name, length, made); }),
    INTERNAL("System.Threading.Mutex::OpenMutex_icall", (const char16* name, i32 length, u32 rights, i32* error) -> sys::Handle { return sys::openNamed(1, name, length, rights, error); }),
    INTERNAL("System.Threading.Mutex::ReleaseMutex_internal", (sys::Handle handle) -> bool { return sys::releaseMutex(handle); }),
    INTERNAL("System.Threading.NativeEventCalls::CreateEvent_icall", (bool manual, bool set, const char16* name, i32 length, i32* error) -> sys::Handle { return sys::newEvent(manual, set, name, length, error); }),
    INTERNAL("System.Threading.NativeEventCalls::OpenEvent_icall", (const char16* name, i32 length, u32 rights, i32* error) -> sys::Handle { return sys::openNamed(0, name, length, rights, error); }),
    INTERNAL("System.Threading.NativeEventCalls::SetEvent_internal", (sys::Handle handle) -> bool { return sys::setEvent(handle); }),
    INTERNAL("System.Threading.NativeEventCalls::ResetEvent_internal", (sys::Handle handle) -> bool { return sys::resetEvent(handle); }),
    INTERNAL("System.Threading.NativeEventCalls::CloseEvent_internal", (sys::Handle handle) -> void { sys::close(handle); }),
    INTERNAL("System.Threading.Semaphore::CreateSemaphore_icall", (i32 count, i32 most, const char16* name, i32 length, i32* error) -> sys::Handle { return sys::newSemaphore(count, most, name, length, error); }),
    INTERNAL("System.Threading.Semaphore::OpenSemaphore_icall", (const char16* name, i32 length, u32 rights, i32* error) -> sys::Handle { return sys::openNamed(2, name, length, rights, error); }),
    INTERNAL("System.Threading.Semaphore::ReleaseSemaphore_internal", (sys::Handle handle, i32 count, i32* before) -> bool { return sys::releaseSemaphore(handle, count, before); }),

    INTERNAL("System.Threading.Interlocked::CompareExchange(int&,int,int)", (i32* at, i32 value, i32 with) -> i32 { return compareExchange(at, value, with); }),
    INTERNAL("System.Threading.Interlocked::CompareExchange(int&,int,int,bool&)", (i32* at, i32 value, i32 with, bool* done) -> i32 { const i32 before = compareExchange(at, value, with); *done = before == with; return before; }),
    INTERNAL("System.Threading.Interlocked::CompareExchange(long&,long,long)", (i64* at, i64 value, i64 with) -> i64 { return compareExchange(at, value, with); }),
    INTERNAL("System.Threading.Interlocked::CompareExchange(intptr&,intptr,intptr)", (i64* at, i64 value, i64 with) -> i64 { return compareExchange(at, value, with); }),
    INTERNAL("System.Threading.Interlocked::CompareExchange(single&,single,single)", (float* at, float value, float with) -> float { return compareReal(at, value, with); }),
    INTERNAL("System.Threading.Interlocked::CompareExchange(double&,double,double)", (double* at, double value, double with) -> double { return compareReal(at, value, with); }),
    INTERNAL("System.Threading.Interlocked::CompareExchange(object&,object&,object&,object&)", (Object** at, Object** value, Object** with, Object** result) -> void {
        Object* const before = compareExchange(at, *value, *with);
        if (*value) shade(*value);
        store(result, before);
    }),
    INTERNAL("System.Threading.Interlocked::Exchange(int&,int)", (i32* at, i32 value) -> i32 { return exchange(at, value); }),
    INTERNAL("System.Threading.Interlocked::Exchange(long&,long)", (i64* at, i64 value) -> i64 { return exchange(at, value); }),
    INTERNAL("System.Threading.Interlocked::Exchange(intptr&,intptr)", (i64* at, i64 value) -> i64 { return exchange(at, value); }),
    INTERNAL("System.Threading.Interlocked::Exchange(single&,single)", (float* at, float value) -> float { return std::bit_cast<float>(exchange(reinterpret_cast<u32*>(at), std::bit_cast<u32>(value))); }),
    INTERNAL("System.Threading.Interlocked::Exchange(double&,double)", (double* at, double value) -> double { return std::bit_cast<double>(exchange(reinterpret_cast<u64*>(at), std::bit_cast<u64>(value))); }),
    INTERNAL("System.Threading.Interlocked::Exchange(object&,object&,object&)", (Object** at, Object** value, Object** result) -> void {
        Object* const before = exchange(at, *value);
        if (*value) shade(*value);
        store(result, before);
    }),
    INTERNAL("System.Threading.Interlocked::Increment(int&)", (i32* at) -> i32 { return addTo(at, 1); }),
    INTERNAL("System.Threading.Interlocked::Increment(long&)", (i64* at) -> i64 { return addTo<i64>(at, 1); }),
    INTERNAL("System.Threading.Interlocked::Decrement(int&)", (i32* at) -> i32 { return addTo(at, -1); }),
    INTERNAL("System.Threading.Interlocked::Decrement(long&)", (i64* at) -> i64 { return addTo<i64>(at, -1); }),
    INTERNAL("System.Threading.Interlocked::Add(int&,int)", (i32* at, i32 value) -> i32 { return addTo(at, value); }),
    INTERNAL("System.Threading.Interlocked::Add(long&,long)", (i64* at, i64 value) -> i64 { return addTo(at, value); }),
    INTERNAL("System.Threading.Interlocked::Read(long&)", (i64* at) -> i64 { return readOrdered(at); }),
    INTERNAL("System.Threading.Interlocked::MemoryBarrierProcessWide", () -> void { std::atomic_thread_fence(std::memory_order_seq_cst); }),
};

#define ORDERED_ACCESS(type, kind) \
    INTERNAL("System.Threading.Thread::VolatileRead(" type "&)", (kind* at) -> kind { return readOrdered(at); }), \
    INTERNAL("System.Threading.Thread::VolatileWrite(" type "&," type ")", (kind* at, kind value) -> void { writeOrdered(at, value); }), \
    INTERNAL("System.Threading.Volatile::Read(" type "&)", (kind* at) -> kind { return readOrdered(at); }), \
    INTERNAL("System.Threading.Volatile::Write(" type "&," type ")", (kind* at, kind value) -> void { writeOrdered(at, value); })

Object* threadName(Object* internal) {
    const auto* const chars = get<const char16*>(internal, CLR_FIELD(known.internalThread, "name_chars"));
    return chars ? newString(chars, size_t(get<i32>(internal, CLR_FIELD(known.internalThread, "name_length")))) : nullptr;
}

const Internal all[] = {
    INTERNAL("System.Threading.Thread::GetCurrentThread", () -> Object* { return currentThread(); }),
    INTERNAL("System.Threading.Thread::GetCurrentThread_icall", (Object** to) -> void { store(to, currentThread()); }),
    INTERNAL("System.Exception::ReportUnhandledException", (Object* exception) -> void {
        unhandled(exception);
        if (!threadsMayFail()) endAtOnce(1);
    }),
    INTERNAL("System.Threading.Thread::ConstructInternalThread", (Object* thread) -> void { constructInternal(thread); }),
    INTERNAL("System.Threading.Thread::Thread_internal", (Object* thread, Object* start) -> bool { return startThread(thread, start); }),
    INTERNAL("System.Threading.Thread::JoinInternal", (Object* thread, i32 milliseconds) -> bool { return join(get<Object*>(thread, CLR_FIELD(known.thread, "internal_thread")), milliseconds); }),
    INTERNAL("System.Threading.Thread::SleepInternal", (i32 milliseconds) -> void {
        if (!milliseconds) return sys::yield();
        static const sys::Handle never = sys::newEvent(true, false, nullptr, 0, nullptr);
        waitFor(&never, 1, false, milliseconds);
    }),
    INTERNAL("System.Threading.Thread::YieldInternal", () -> bool { sys::yield(); return true; }),
    INTERNAL("System.Threading.Thread::SpinWait_nop", () -> void { __asm__ volatile("yield"); }),
    INTERNAL("System.Threading.Thread::MemoryBarrier", () -> void { std::atomic_thread_fence(std::memory_order_seq_cst); }),
    INTERNAL("System.Threading.Thread::GetDomainID", () -> i32 { return 1; }),
    INTERNAL("System.Threading.Thread::ByteArrayToRootDomain", (Object* bytes) -> Object* { return bytes; }),
    INTERNAL("System.Threading.Thread::ByteArrayToCurrentDomain", (Object* bytes) -> Object* { return bytes; }),
    INTERNAL("System.Threading.Thread::GetPriorityNative", (Object* thread) -> i32 { return get<i32>(get<Object*>(thread, CLR_FIELD(known.thread, "internal_thread")), CLR_FIELD(known.internalThread, "priority")); }),
    INTERNAL("System.Threading.Thread::SetPriorityNative", (Object* thread, i32 priority) -> void { get<Object*>(thread, CLR_FIELD(known.thread, "internal_thread"))->at<i32>(CLR_FIELD(known.internalThread, "priority")->offset) = priority; }),
    INTERNAL("System.Threading.Thread::GetName_internal", (Object* internal) -> Object* { return threadName(internal); }),
    INTERNAL("System.Threading.Thread::SetName_icall", (Object* internal, const char16* name, i32 length) -> void {
        auto*& chars = internal->at<char16*>(CLR_FIELD(known.internalThread, "name_chars")->offset);
        char16* copy = nullptr;
        if (name) {
            copy = static_cast<char16*>(sys::allocateNative(size_t(length) * 2 + 2));
            memcpy(copy, name, size_t(length) * 2);
            copy[length] = 0;
        }
        char16* const before = chars;
        internal->at<i32>(CLR_FIELD(known.internalThread, "name_length")->offset) = name ? length : 0;
        chars = copy;
        sys::freeNative(before);
        if (name && threadOf(internal) == self()) sys::nameThread(toUtf8(name, size_t(length)).c_str());
    }),
    INTERNAL("System.Threading.Thread::SetState", (Object* internal, u32 state) -> void { changeState(internal, state, 0); }),
    INTERNAL("System.Threading.Thread::ClrState", (Object* internal, u32 state) -> void { changeState(internal, 0, state); }),
    INTERNAL("System.Threading.Thread::GetState", (Object* internal) -> u32 { return stateOf(internal); }),
    INTERNAL("System.Threading.Thread::InterruptInternal", (Object* thread) -> void {
        const Guard guard(threadLock);
        if (Thread* const other = threadOf(get<Object*>(thread, CLR_FIELD(known.thread, "internal_thread")))) { other->interrupted = true; interrupt(other); sys::wake(other->native); }
    }),
    INTERNAL("System.Threading.Thread::Abort_internal", (Object* internal, Object* reason) -> void { askToEnd(internal, reason); }),
    INTERNAL("System.Threading.Thread::ResetAbortNative", (Object*) -> void { forgiveEnding(); }),
    INTERNAL("System.Threading.Thread::GetAbortExceptionState", (Object*) -> Object* { return self()->endReason; }),
    INTERNAL("System.Threading.Thread::SystemMaxStackStize", () -> i32 { return 8 << 20; }),
    INTERNAL("System.Threading.Thread::GetStackTraces", (Object** list, Object** traces) -> void { *list = newArray(known.thread, 0); *traces = newArray(known.object, 0); }),
    INTERNAL("System.Threading.InternalThread::Thread_free_internal", (Object* internal) -> void { forgetThread(internal); }),
    ORDERED_ACCESS("byte", u8), ORDERED_ACCESS("sbyte", i8), ORDERED_ACCESS("int16", i16), ORDERED_ACCESS("uint16", u16), ORDERED_ACCESS("int", i32), ORDERED_ACCESS("uint", u32),
    ORDERED_ACCESS("long", i64), ORDERED_ACCESS("ulong", u64), ORDERED_ACCESS("intptr", i64), ORDERED_ACCESS("uintptr", u64), ORDERED_ACCESS("single", float), ORDERED_ACCESS("double", double),
    INTERNAL("System.Threading.Thread::VolatileRead(object&)", (Object** at) -> Object* { return readOrdered(at); }),
    INTERNAL("System.Threading.Thread::VolatileWrite(object&,object)", (Object** at, Object* value) -> void { store(at, value); }),

    INTERNAL("System.Threading.ThreadPool::InitializeVMTp", (bool* tracking) -> void { *tracking = false; }),
    INTERNAL("System.Threading.ThreadPool::RequestWorkerThread", () -> bool { return requestWorker(); }),
    INTERNAL("System.Threading.ThreadPool::SetMinThreadsNative", (i32 count, i32) -> bool { const std::lock_guard guard(poolLock); if (count < 0 || count > mostWorkers()) return false; least = count; return true; }),
    INTERNAL("System.Threading.ThreadPool::SetMaxThreadsNative", (i32 count, i32) -> bool { const std::lock_guard guard(poolLock); if (count < leastWorkers()) return false; most = count; return true; }),
    INTERNAL("System.Threading.ThreadPool::GetMinThreadsNative", (i32* count, i32* ports) -> void { *count = leastWorkers(); *ports = sys::cores(); }),
    INTERNAL("System.Threading.ThreadPool::GetMaxThreadsNative", (i32* count, i32* ports) -> void { *count = mostWorkers(); *ports = 200; }),
    INTERNAL("System.Threading.ThreadPool::GetAvailableThreadsNative", (i32* count, i32* ports) -> void { const std::lock_guard guard(poolLock); *count = mostWorkers() - (workers - idle); *ports = 200; }),
    INTERNAL("System.Threading.ThreadPool::NotifyWorkItemComplete", () -> bool { return true; }),
    INTERNAL("System.Threading.ThreadPool::NotifyWorkItemProgressNative", () -> void {}),
    INTERNAL("System.Threading.ThreadPool::NotifyWorkItemQueued", () -> void {}),
    INTERNAL("System.Threading.ThreadPool::ReportThreadStatus", (bool) -> void {}),
};

} // namespace

void addThreadInternals() {
    addInternals(locks, std::size(locks));
    addInternals(all, std::size(all));
}

} // namespace clr
