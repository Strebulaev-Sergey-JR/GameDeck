// Objects of all kinds, questions about them, and calls from outside into compiled code.
#include "runtime.h"

#include <algorithm>
#include <condition_variable>

#include "code.h"
#include "locks.h"
#include "threads.h"

namespace clr {

// ---- Tables of methods

u32 interfaceSlot(const Method* method) {
    u64 hash = mix(method->token, 3);
    const auto add = [&](const Span<Type*>& all) { for (const Type* const type : all) hash = mix(u64(type->cls->token) << 8 | u64(type->el), hash); };
    add(method->cls->arguments);
    add(method->arguments);
    return u32(hash >> 40) % INTERFACE_SLOTS;
}

VTable* tableOf(Class* cls) {
    if (VTable* const table = cls->table.load(std::memory_order_acquire)) return table;
    const Guard guard(typeLock);
    if (VTable* const table = cls->table.load(std::memory_order_acquire)) return table;
    if (!needTable(cls) || !needLayout(cls)) return nullptr;
    const size_t count = cls->slots.count;
    u8* const start = static_cast<u8*>(takeNear(INTERFACE_SLOTS * 8 + sizeof(VTable) + count * 8, 16));
    auto* const table = reinterpret_cast<VTable*>(start + INTERFACE_SLOTS * 8);
    table->cls = cls;
    table->size = cls->isArray() || cls == known.string ? 0 : u32(alignUp(cls->size, 16));
    table->element = cls->element;
    for (int n = 0; n < INTERFACE_SLOTS; n++) table->interfaces()[n] = stubs.resolveInterface;
    for (size_t n = 0; n < count; n++) table->slots[n] = cls->slots[n] ? unboxingEntryOf(cls->slots[n]) : nullptr;
    cls->table.store(table, std::memory_order_release);
    return table;
}

// ---- Making objects

static VTable* wanted(Class* cls) {
    VTable* const table = tableOf(cls);
    if (!table) raiseMissing();
    return table;
}

Object* newObject(Class* cls) {
    VTable* const table = wanted(cls);
    return allocate(table, cls->size);
}
String* newString(i32 length) {
    if (length < 0) raise("OutOfMemoryException");
    static VTable* const table = tableOf(known.string);
    auto* const text = static_cast<String*>(allocate(table, STRING_CHARS + (u32(length) + 1) * 2));
    text->length = length;
    return text;
}
String* newString(const char16* text, size_t length) {
    String* const made = newString(i32(length));
    memcpy(made->chars, text, length * 2);
    return made;
}
String* newString(std::string_view text) {
    const std::u16string wide = toUtf16(text);
    return newString(wide.data(), wide.size());
}
Array* newArrayOf(Class* cls, u64 length) {
    if (!needLayout(cls)) raiseMissing();
    const u64 size = ARRAY_DATA + length * cls->elementSize;
    if (length > INT32_MAX || size > UINT32_MAX - 64) raise("OutOfMemoryException");
    auto* const array = static_cast<Array*>(allocate(wanted(cls), u32(size)));
    array->length = length;
    return array;
}
Array* newArray(Class* element, u64 length) { return newArrayOf(arrayOf(element), length); }
Array* newArray(Class* cls, const u32* lengths, const i32* lowers) {
    if (!needLayout(cls)) raiseMissing();
    if (cls->type.el == El::SzArray) return newArrayOf(cls, lengths[0]);
    u64 length = 1;
    for (u32 n = 0; n < cls->rank; n++) {
        length *= lengths[n];
        if (length > INT32_MAX) raise("OutOfMemoryException");
    }
    // How long each dimension is comes behind the items.
    const u64 data = alignUp(length * cls->elementSize, 8), size = ARRAY_DATA + data + cls->rank * sizeof(Bounds);
    if (size > UINT32_MAX - 64) raise("OutOfMemoryException");
    auto* const array = static_cast<Array*>(allocate(wanted(cls), u32(size)));
    array->length = length;
    auto* const bounds = reinterpret_cast<Bounds*>(array->data + data);
    for (u32 n = 0; n < cls->rank; n++) bounds[n] = {lengths[n], lowers ? lowers[n] : 0};
    array->bounds = bounds;
    return array;
}
Object* box(Class* cls, const void* value) {
    if (!needLayout(cls)) raiseMissing();
    if (!cls->valueType) return *static_cast<Object* const*>(value);
    if (cls->nullable) {
        const Field *there = nullptr, *held = nullptr;
        for (const Field& field : cls->fields) if (!field.isStatic()) (same(field.name, "value") ? held : there) = &field;
        const u8* const at = static_cast<const u8*>(value);
        return at[there->offset - 16] ? box(cls->arguments[0]->cls, at + held->offset - 16) : nullptr;
    }
    Object* const object = newObject(cls);
    copyValue(object->value(), value, cls);
    return object;
}
u32 objectSize(const Object* object) {
    const Class* const cls = object->cls();
    if (cls == known.string) return STRING_CHARS + (u32(static_cast<const String*>(object)->length) + 1) * 2;
    if (!cls->isArray()) return cls->size;
    const auto* const array = static_cast<const Array*>(object);
    const u64 data = array->length * cls->elementSize;
    return u32(ARRAY_DATA + (array->bounds ? alignUp(data, 8) + cls->rank * sizeof(Bounds) : data));
}
Object* clone(Object* from) {
    const u32 size = objectSize(from);
    Object* const to = allocate(from->table, size);
    memcpy(to + 1, from + 1, size - sizeof(Object));
    Class* const cls = from->cls();
    if (cls->isArray()) {
        auto *const made = static_cast<Array*>(to), *const array = static_cast<Array*>(from);
        if (array->bounds) made->bounds = reinterpret_cast<Bounds*>(reinterpret_cast<u8*>(to) + (reinterpret_cast<u8*>(array->bounds) - reinterpret_cast<u8*>(from)));
        shadeRange(made->data, cls->element, made->length);
    } else if (cls->hasPointers) {
        shadeRange(to->value(), cls, 1);
    }
    return to;
}

// ---- Questions

Object* isInstance(Object* object, Class* cls) {
    if (!object) return nullptr;
    Class* const own = object->cls();
    if (own == cls) return object;
    if (cls->nullable) cls = cls->arguments[0]->cls;
    if (cls->hasTable.load(std::memory_order_acquire) && !cls->isInterface() && !cls->isArray() && !cls->delegate) {
        // Where a class stands among the parents of another is always the same place.
        const u32 depth = cls->supers.count;
        return depth && own->supers.count >= depth && own->supers[depth - 1] == cls ? object : nullptr;
    }
    // Asked again and again about the same two, mostly.
    struct Answer { std::atomic<u64> key; };
    static Answer answers[1024];
    const u64 key = mix(own, mix(cls, 3)) & ~1ull;
    Answer& answer = answers[key >> 32 & 1023];
    const u64 known = answer.key.load(std::memory_order_relaxed);
    if ((known & ~1ull) == key) return known & 1 ? object : nullptr;
    const bool yes = assignable(own, cls);
    answer.key.store(key | u64(yes), std::memory_order_relaxed);
    return yes ? object : nullptr;
}

std::string text(const String* string) { return string ? toUtf8(string->chars, size_t(string->length)) : std::string(); }

namespace {
std::mutex internLock;
std::unordered_multimap<u64, String*> interned;
String* findInterned(const char16* chars, i32 length, u64 hash) {
    const auto [first, last] = interned.equal_range(hash);
    for (auto at = first; at != last; ++at) if (at->second->length == length && !memcmp(at->second->chars, chars, size_t(length) * 2)) return at->second;
    return nullptr;
}
}

String* intern(String* string, bool add) {
    const u64 hash = hashBytes(string->chars, size_t(string->length) * 2);
    const std::lock_guard guard(internLock);
    if (String* const found = findInterned(string->chars, string->length, hash)) return found;
    if (!add) return nullptr;
    permanent(string);
    interned.emplace(hash, string);
    return string;
}
String* literal(Image* image, u32 token) {
    {
        const Guard guard(typeLock);
        const auto found = image->strings.find(token);
        if (found != image->strings.end()) return static_cast<String*>(found->second);
    }
    const Blob blob = image->userString(token & 0xFFFFFF);
    std::u16string chars(blob.size / 2, 0);
    memcpy(chars.data(), blob.data, blob.size / 2 * 2);
    String* const made = intern(newString(chars.data(), chars.size()), true);
    const Guard guard(typeLock);
    image->strings[token] = made;
    return made;
}

Field* fieldOf(Class* cls, const char* name) {
    Field* const field = findField(cls, name);
    if (!field || !needLayout(field->parent)) fatal("the class library has no %s.%s", nameOf(cls).c_str(), name);
    return field;
}
Method* constructorOf(Class* cls, std::initializer_list<Class*> parameters) {
    if (!needMethods(cls)) return nullptr;
    for (Method* const method : cls->methods) {
        if (!method->isCtor() || method->signature()->params.count != parameters.size()) continue;
        bool fits = true;
        u32 n = 0;
        for (const Class* const parameter : parameters) fits &= method->signature()->params[n++] == &parameter->type;
        if (fits) return method;
    }
    return nullptr;
}

// ---- Static initializers

static std::mutex initLock;
static std::condition_variable initDone;

bool tryStaticInit(Class* cls, Object** thrown) {
    if (cls->init.load(std::memory_order_acquire) == Init::Done) return true;
    needMethods(cls);
    staticsOf(cls);
    Thread* const thread = self();
    {
        std::unique_lock guard(initLock);
        while (cls->init.load() == Init::Running) {
            // In a circle the one that comes back gets what there is so far.
            if (cls->initThread == thread) return true;
            for (const Thread* other = static_cast<Thread*>(cls->initThread); other && other->initWaits; other = static_cast<Thread*>(other->initWaits->initThread)) if (static_cast<Thread*>(other->initWaits->initThread) == thread) return true;
            thread->initWaits = cls;
            initDone.wait(guard);
            thread->initWaits = nullptr;
        }
        if (cls->init.load() == Init::Done) return true;
        if (cls->init.load() == Init::Failed) { *thrown = cls->initFailure; return false; }
        if (!cls->cctor) { cls->init = Init::Done; return true; }
        cls->init = Init::Running;
        cls->initThread = thread;
    }
    Object* inner = nullptr;
    self()->initializing++;
    invoke(cls->cctor, nullptr, nullptr, &inner);
    self()->initializing--;
    Object* failure = nullptr;
    if (inner) {
        failure = makeException("System", "TypeInitializationException", kept("The type initializer for '" + nameOf(cls) + "' threw an exception."));
        store(&failure->at<Object*>(CLR_FIELD(known.exception, "_innerException")->offset), inner);
        store(&failure->at<Object*>(CLR_FIELD(failure->cls(), "_typeName")->offset), static_cast<Object*>(newString(nameOf(cls))));
        permanent(failure);
    }
    {
        const std::lock_guard guard(initLock);
        cls->initFailure = failure;
        cls->init.store(failure ? Init::Failed : Init::Done, std::memory_order_release);
        cls->initThread = nullptr;
    }
    initDone.notify_all();
    *thrown = failure;
    return !failure;
}
void runStaticInit(Class* cls) {
    Object* thrown = nullptr;
    if (!tryStaticInit(cls, &thrown)) raise(thrown);
}

// ---- Calls

// Gives back what came out as an exception.
static Object* enter(Method* method, Entering& entering, Thread* thread) {
    entering.thread = thread;
    entering.out = thread->out;
    thread->out = nullptr;
    const int failed = reinterpret_cast<EnterCode>(stubs.invoke)(entryOf(method), &entering);
    thread->out = entering.out;
    if (!failed) return nullptr;
    Object* const exception = thread->running;
    thread->running = nullptr;
    return exception;
}
Object* invoke(Method* method, void* self, void** arguments, Object** thrown) {
    if (thrown) *thrown = nullptr;
    Sig* const sig = method->signature();
    if (!sig->params.count && sig->ret->el == El::Void && !sig->ret->byref) {
        // What a player calls the most, for each object in each frame.
        Entering entering;
        entering.whole[0] = u64(uintptr_t(self));
        entering.stack = nullptr;
        entering.stackWords = 0;
        Object* const exception = enter(method, entering, clr::self());
        if (!exception) return nullptr;
        if (!thrown) raiseOn(exception);
        *thrown = exception;
        return nullptr;
    }
    const Shape& shape = *shapeOf(method);
    Entering entering{};
    u64 small[16] = {};
    std::vector<u64> large;
    const u32 words = shape.stack / 8;
    if (words > 16) large.resize(words);
    u64* const stack = words > 16 ? large.data() : small;
    const auto give = [&](const Passed& passed, const void* value) {
        const u8* const from = static_cast<const u8*>(value);
        if (passed.how == Passed::Address) {
            const u64 address = u64(uintptr_t(value));
            passed.parts[0].where == Place::Integer ? entering.whole[passed.parts[0].number] = address : stack[passed.parts[0].offset / 8] = address;
            return;
        }
        for (int n = 0; n < passed.count; n++) {
            const Place& part = passed.parts[n];
            u64 bits = 0;
            // The last piece of a struct may be a short one.
            const u32 size = passed.how == Passed::Parts && part.where != Place::Floating && part.mem == M::I64 ? std::min(8u, sizeOf(passed.type) - part.from) : memorySize(part.mem);
            memcpy(&bits, from + part.from, size);
            if (part.mem == M::I8) bits = u64(i64(i8(bits)));
            else if (part.mem == M::I16) bits = u64(i64(i16(bits)));
            if (part.where == Place::Integer) entering.whole[part.number] = bits;
            else if (part.where == Place::Floating) memcpy(&entering.real[part.number], &bits, 8);
            else memcpy(reinterpret_cast<u8*>(stack) + part.offset, &bits, passed.how == Passed::Parts ? size : 8);
        }
    };
    size_t at = 0;
    if (sig->hasThis) give(shape.arguments[at++], &self);
    for (u32 n = 0; n < sig->params.count; n++, at++) {
        Type* const type = sig->params[n];
        // References and addresses are told as they are, values by where they lie.
        const bool direct = type->byref || !type->cls->valueType;
        const bool pointer = type->el == El::Ptr || type->el == El::FnPtr;
        give(shape.arguments[at], direct && !(pointer && !type->byref) ? static_cast<const void*>(&arguments[n]) : pointer ? static_cast<const void*>(&arguments[n]) : arguments[n]);
    }
    const bool gives = sig->ret->el != El::Void || sig->ret->byref;
    alignas(16) u8 near[64] = {};
    std::vector<u64> far;
    u8* result = near;
    if (gives && shape.result.how == Passed::Address) {
        // It may hold references, so it has to be where the collector looks.
        const u32 size = sizeOf(sig->ret);
        if (size > sizeof(near)) result = static_cast<u8*>(newArray(known.i8, size / 8 + 1)->data + 0);
        entering.whole[8] = u64(uintptr_t(result));
    }
    entering.stack = stack;
    entering.stackWords = words;
    if (Object* const exception = enter(method, entering, clr::self())) {
        if (!thrown) { std::vector<u64>().swap(large); raiseOn(exception); }
        *thrown = exception;
        return nullptr;
    }
    if (!gives) return nullptr;
    const Passed& how = shape.result;
    if (how.how != Passed::Address) for (int n = 0; n < how.count; n++) {
        const Place& part = how.parts[n];
        const void* const from = part.where == Place::Floating ? static_cast<const void*>(&entering.realResult[part.number]) : &entering.wholeResult[part.number];
        memcpy(result + part.from, from, memorySize(part.mem));
    }
    if (sig->ret->byref) return box(sig->ret->cls, *reinterpret_cast<void**>(result));
    if (sig->ret->el == El::Ptr || sig->ret->el == El::FnPtr) return box(known.i, result);
    if (isReference(sig->ret)) return *reinterpret_cast<Object**>(result);
    if (shape.result.how == Passed::Address && result != near) {
        // Made here, so it can hold on to the memory until it is copied.
        Object* volatile holds = objectAt(result);
        Object* const boxed = box(sig->ret->cls, result);
        (void)holds;
        return boxed;
    }
    return box(sig->ret->cls, result);
}

Object* invokeBoxed(Method* method, void* self, Array* arguments, Object** thrown) {
    Sig* const sig = method->signature();
    const u32 count = sig->params.count;
    Object** const given = arguments ? arguments->items<Object*>() : nullptr;
    // Values of arguments that are given by address, and of ones that are nothing.
    Array* const room = newArray(known.object, count + 1);
    void** const raw = room->items<void*>();
    std::vector<std::pair<u32, Object*>> back;
    for (u32 n = 0; n < count; n++) {
        Type* const type = sig->params[n];
        Class* const cls = type->cls;
        Object* const value = given[n];
        if (type->byref) {
            if (!cls->valueType) {
                Array* const cell = newArray(known.object, 1);
                store(&cell->items<Object*>()[0], value);
                raw[n] = cell->data;
                back.push_back({n, cell});
            } else {
                Object* own;
                if (cls->nullable) {
                    own = newArray(known.i8, cls->valueSize() / 8 + 1);
                    u8* const at = static_cast<Array*>(own)->data;
                    if (value) {
                        for (const Field& field : cls->fields) {
                            if (field.isStatic()) continue;
                            if (same(field.name, "value")) memcpy(at + field.offset - 16, value->value(), cls->arguments[0]->cls->valueSize());
                            else at[field.offset - 16] = 1;
                        }
                    }
                    raw[n] = at;
                } else {
                    own = value ? value : newObject(cls);
                    raw[n] = own->value();
                }
                back.push_back({n, own});
            }
            continue;
        }
        if (cls->nullable) {
            Array* const cell = newArray(known.i8, cls->valueSize() / 8 + 1);
            u8* const at = cell->data;
            if (value) for (const Field& field : cls->fields) {
                if (field.isStatic()) continue;
                if (same(field.name, "value")) memcpy(at + field.offset - 16, value->value(), cls->arguments[0]->cls->valueSize());
                else at[field.offset - 16] = 1;
            }
            raw[n] = at;
        } else if (cls->valueType) {
            raw[n] = value ? value->value() : newObject(cls)->value();
        } else if (type->el == El::Ptr || type->el == El::FnPtr) {
            raw[n] = value ? *static_cast<void**>(value->value()) : nullptr;
        } else {
            raw[n] = value;
        }
    }
    Object* const result = invoke(method, self, raw, thrown);
    if (thrown && *thrown) return nullptr;
    for (const auto& [n, cell] : back) {
        Class* const cls = sig->params[n]->cls;
        store(&given[n], cls->valueType ? (cls->nullable ? box(cls, raw[n]) : cell) : *static_cast<Array*>(cell)->items<Object*>());
    }
    // Keeps what the raw addresses point into until here.
    std::atomic_signal_fence(std::memory_order_seq_cst);
    return room->length ? result : nullptr;
}

// ---- Beginning

static bool isStarted;
bool started() { return isStarted; }

void start(const char* library) {
    if (isStarted) return;
    if (!sys::reserveAll()) fatal("there is no room for the program's memory");
    startHeap();
    makeStubs();
    searchFolders.push_back(library);
    std::string why;
    Assembly* const corlib = loadAssembly((std::string(library) + "/mscorlib.dll").c_str(), &why);
    if (!corlib) fatal("the class library cannot be loaded: %s", why.c_str());
    if (!initTypes(corlib)) fatal("the class library is not one we know: %s", missing());
    attach();
    watchFaults();
    tombstone = permanent(newObject(known.object));
    // The library leaves this one to the engine.
    if (!needLayout(known.string)) fatal("texts cannot be used: %s", known.string->failure);
    store(reinterpret_cast<Object**>(staticsOf(known.string) + fieldOf(known.string, "Empty")->offset), static_cast<Object*>(intern(newString(0), true)));
    onCollection = [](int stage) { if (stage == 1) forgetMonitors(); };
    startThreads();
    isStarted = true;
}

} // namespace clr
