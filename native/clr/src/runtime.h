// Objects in memory and what running code needs: the thread it runs on, making objects, casting,
// calling, throwing.
#pragma once
#include <functional>

#include "system.h"
#include "types.h"

namespace clr {

// How objects look is agreed upon with UnityPlayer, which reads some of them directly.
struct Object {
    VTable* table;
    std::atomic<u64> lock;   // see locks.cpp
    Class* cls() const;
    template <class T> T& at(u32 offset) { return *reinterpret_cast<T*>(reinterpret_cast<u8*>(this) + offset); }
    void* value() { return this + 1; }
};
static_assert(sizeof(Object) == 16);

struct String : Object {
    i32 length;
    char16 chars[1];
};
constexpr u32 STRING_LENGTH = 16, STRING_CHARS = 20;

struct Bounds { u32 length; i32 lower; };
struct Array : Object {
    Bounds* bounds;          // of arrays that are not plain
    u64 length;
    u8 data[8];
    template <class T> T* items() { return reinterpret_cast<T*>(data); }
};
constexpr u32 ARRAY_BOUNDS = 16, ARRAY_LENGTH = 24, ARRAY_DATA = 32;

constexpr int INTERFACE_SLOTS = 16;
struct VTable {
    Class* cls;
    u32 size;                // of an object, 0 when that depends on the object
    u32 flags;
    Class* element;
    void* slots[1];
    // In front of it are INTERFACE_SLOTS places for the methods of interfaces.
    void** interfaces() { return reinterpret_cast<void**>(this) - INTERFACE_SLOTS; }
};
inline Class* Object::cls() const { return table->cls; }

u32 interfaceSlot(const Method* method);  // the same one in every run

// Sizes of small objects, in steps the allocator keeps apart.
constexpr int SIZE_CLASSES = 32;
constexpr u32 LARGEST_SMALL = 2048;
int sizeClass(u32 size);
u32 classSize(int number);

// A call out of compiled code into code that keeps no chain of frames, or back into compiled code.
struct Crossing {
    Crossing* before;
    const u64* frame;        // of the piece that called out; whoever called that is told there
};

// A finally block or a filter the engine runs in the frame of its method.
struct Handling {
    Handling* before;
    u64 frame, stack, outgoing;
    u32 ilStart, ilEnd;      // of the block itself
    bool isFilter;
};

struct Thread {
    u32 marking = 0;         // the collector is looking for what is alive: tell it what is stored
    u32 id = 0;
    struct Cache { u8* at; u8* end; } caches[2][SIZE_CLASSES] = {};  // without references, with them
    u8* statics = nullptr;
    Crossing* out = nullptr; // the latest call out of compiled code
    Handling* handling = nullptr;
    void* foreignCall = sys::foreignCall();
    // From here on nothing is read by compiled code.
    sys::Native* native = nullptr;
    u8* begun[2][SIZE_CLASSES] = {};  // from here on the objects of a cache are not in the books yet
    std::vector<Object*>* shaded = nullptr;
    u8 *low = nullptr, *high = nullptr;
    Object* object = nullptr;        // System.Threading.InternalThread
    Object* managed = nullptr;       // System.Threading.Thread
    Object* context = nullptr;      // of remoting, when it is not the usual one
    Object* running = nullptr;       // the exception that is on its way
    u64 allocated = 0;
    void *waiting = nullptr, *entering = nullptr;  // see locks.cpp
    std::atomic<bool> interrupted{false}, inWait{false};
    enum : int { ASKED = 1, ON_ITS_WAY };
    std::atomic<int> ending{0};      // another thread wants this one to end (Thread.Abort)
    Object* endReason = nullptr;
    std::atomic<bool> socketClosed{false};  // what it waits for on the net is taken away
    u32 initializing = 0;            // static constructors it runs; those are not broken off
    bool ownStart = false, leaving = false;
    sys::Registers stopped = {};
    bool isStopped = false;
    i32 error = 0;                   // what the last function of the system said, for those who ask later
    Class* initWaits = nullptr;      // the class whose initializer it waits for
    Thread* next = nullptr;
};
constexpr int THREAD_REGISTER = 27;

// ---- Making objects (heap.cpp)

VTable* tableOf(Class* cls);
Object* allocate(VTable* table, u32 size);                 // zeroed; the size is a whole one
Object* newObject(Class* cls);
String* newString(i32 length);
String* newString(const char16* text, size_t length);
String* newString(std::string_view text);
Array* newArray(Class* element, u64 length);
Array* newArrayOf(Class* array, u64 length);
Array* newArray(Class* array, const u32* lengths, const i32* lowers);
Object* box(Class* cls, const void* value);
Object* clone(Object* from);
u32 objectSize(const Object* object);

// Stores of references go through here, so that the collector sees them.
void shade(Object* object);
template <class T> void store(T** place, std::type_identity_t<T>* value) {
    std::atomic_ref<T*>(*place).store(value, std::memory_order_release);
    if (value) shade(value);
}
void shadeRange(void* start, Class* cls, u64 count);       // values of a class were copied to that place
void copyValue(void* to, const void* from, Class* cls);

// ---- What is kept, and for how long (heap.cpp)

void startHeap();
void leaveHeap(Thread* thread);                            // gives back what the thread allocated from
Object* permanent(Object* object);                         // never collected from here on
void addRoot(void* at, size_t size);                       // memory of others that may hold references
void removeRoot(void* at);
void collect(bool wait);
void setIncremental(bool on);                              // whether the player tells of all its stores
bool isIncremental();
void setCollecting(bool on);
bool isCollecting();
u64 usedBytes();
u64 heapBytes();
int collections();
Object* objectAt(const void* pointer);                     // the object an address belongs to, if any
bool isMarked(const Object* object);                       // while the world stands still
void wantFinalizer(Object* object, bool on);
Object* nextFinalizable();                                 // null when there is none
void waitForFinalizable();                                 // or until it is woken
void wakeFinalizer();
bool isMarking();
void giveShaded(Thread* thread);
void addEphemerons(Array* array);
void stopWorld();                                          // all threads but this one, until startWorld
void startWorld();
void stopForGood();                                        // at the end: threads of the program that run its code
void collectNoMore();                                      // returns once nobody is at it
[[noreturn]] void endAtOnce(int code);                     // the program, whatever still runs
void eachHeld(const std::function<void(Object*)>& each);   // what strong handles hold
void eachStatics(const std::function<void(u8* at, Class* cls)>& each);  // fields of classes that hold references
extern Object* tombstone;                                  // stands for a key that is gone
extern void (*onCollection)(int stage);                    // 0 it begins, 1 the marks are complete, 2 it is over

// Handles as programs outside hold them. Weak ones let go of the object before its finalizer, or after.
enum class Hold : u8 { Weak, WeakLong, Strong, Pinned };
u32 newHandle(Object* object, Hold hold);
Object* handleTarget(u32 handle);
void setHandleTarget(u32 handle, Object* object);
void freeHandle(u32 handle);
bool isHandle(u32 handle);
Hold handleHold(u32 handle);

// ---- Questions (runtime.cpp)

Object* isInstance(Object* object, Class* cls);
String* literal(Image* image, u32 token);
String* intern(String* text, bool add);
Object* typeObject(Type* type);                            // reflection.cpp
void runStaticInit(Class* cls);                            // throws what the initializer threw
bool tryStaticInit(Class* cls, Object** thrown);

// ---- Calls

// Calls a method with pointers to values, references themselves for reference types. What it gives
// back is boxed. What it throws is put into thrown, or goes on through the caller when that is null.
Object* invoke(Method* method, void* self, void** arguments, Object** thrown);
Object* invokeBoxed(Method* method, void* self, Array* arguments, Object** thrown);
void* entryOf(Method* method);                             // where to call it, compiled or not yet
void* unboxingEntryOf(Method* method);

// ---- Exceptions (throw.cpp)

[[noreturn]] void raise(Object* exception);
[[noreturn]] void raise(Class* cls, const char* message);
Object* makeException(const char* space, const char* name, const char* message = nullptr);
Object* makeException(Class* cls, const char* message = nullptr);
[[noreturn]] void raise(const char* name, const char* message = nullptr);  // from the space System
[[noreturn]] void raiseMissing();                          // what the type system last complained about
[[noreturn]] void raiseNull(const char* argument = nullptr);

struct Frame {
    u64 pc, frame;
    Method* method = nullptr;
    const Code* code = nullptr;
};
// Calls each with the frames of compiled code, the latest first, until it gives false.
void walk(bool (*each)(const Frame& frame, void* data), void* data);
template <class F> void eachFrame(F each) { walk([](const Frame& frame, void* data) { return (*static_cast<F*>(data))(frame); }, &each); }
[[noreturn]] void raiseOn(Object* exception);              // goes on with one that was thrown already
void watchFaults();
Method* callerOf(int skip);

// ---- Threads (threads.cpp)

Thread* attach();
void detach(Thread* thread);
inline Thread* self() { return sys::current(); }
extern std::recursive_mutex threadLock;
extern Thread* threads;

// ---- Fields and texts

std::string text(const String* string);
Method* constructorOf(Class* cls, std::initializer_list<Class*> parameters);
template <class T> T get(Object* object, Field* field) { return object->at<T>(field->offset); }
Field* fieldOf(Class* cls, const char* name);              // ends the program when it is not there
// A field of a class of the library by its name, looked up once.
#define CLR_FIELD(cls, name) ([&]() -> Field* { static Field* const field = fieldOf(cls, name); return field; }())

void start(const char* library);                           // the class library's folder
bool started();

} // namespace clr
