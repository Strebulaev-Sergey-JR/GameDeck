#include "marshal.h"

#include <cstdlib>

#include "helpers.h"
#include "icalls.h"
#include "import.h"
#include "locks.h"

namespace clr {

void* (*findPlugin)(const char*);

// ---- What is said about a value

namespace {

enum Unmanaged : u32 {
    BOOL = 2, I1 = 3, U1 = 4, I2 = 5, U2 = 6, I4 = 7, U4 = 8, I8 = 9, U8 = 10, R4 = 11, R8 = 12, BSTR = 19, LPSTR = 20, LPWSTR = 21, LPTSTR = 22,
    BYVALTSTR = 23, STRUCT = 27, BYVALARRAY = 30, SYSINT = 31, SYSUINT = 32, TBSTR = 36, VARIANT_BOOL = 37, FUNCTION = 38, LPARRAY = 42,
    LPSTRUCT = 43, LPUTF8STR = 48, NOTHING = 0x50,
};

NativeType number(u32 size, Way way = Way::Same) { return {way, size, size}; }

bool wideByName(Class* cls) { return (cls->flags & 0x30000) != 0; }  // Unicode, or the system's own

Blob specOf(Image* image, u32 token) {
    const u32 row = image->find(FIELD_MARSHAL, 0, encode(Coded::HasFieldMarshal, token));
    return row ? image->blob(FIELD_MARSHAL, row, 1) : Blob{nullptr, 0};
}

} // namespace

NativeType nativeOf(Image* image, Type* type, Blob spec, bool wide, bool inside) {
    Class* const cls = type->cls;
    Reader reader{spec.data, spec.data + spec.size};
    const u32 said = spec.size ? reader.number() : NOTHING;
    if (!cls->valueType && (type->el == El::Ptr || type->el == El::FnPtr)) return {};
    if (cls->valueType) {
        needLayout(cls);
        const El el = cls->storage();
        if (el == El::Bool) return said == I1 || said == U1 ? number(1, Way::Flag1) : said == VARIANT_BOOL ? number(2, Way::Flag2) : number(4, Way::Flag4);
        if (el == El::Char) return said == I1 || said == U1 || (said == NOTHING && !wide) ? number(1, Way::Narrow) : number(2);
        if (el != El::Struct && el != El::Inst && el != El::TypedRef) { const u32 size = cls->valueSize(); return {Way::Same, size, size}; }
        if (cls == KNOWN("System.Runtime.InteropServices", "HandleRef")) return {Way::Reference, 8, 8, cls};
        const NativeLayout* const layout = nativeLayoutOf(cls);
        if (!layout) return {Way::Unsupported, 8, 8, cls};
        return {layout->same ? Way::Same : Way::Struct, layout->size, layout->align, cls};
    }
    if (cls == known.string) {
        switch (said) {
            case BYVALTSTR: { const u32 count = reader.number(); return {wide ? Way::WideFixed : Way::Fixed, count * (wide ? 2 : 1), wide ? 2u : 1u, cls, count}; }
            case LPSTR: case LPUTF8STR: return {Way::Text, 8, 8, cls};
            case LPWSTR: return {Way::Wide, 8, 8, cls};
            case BSTR: case TBSTR: return {Way::Bstr, 8, 8, cls};
            default: return {wide ? Way::Wide : Way::Text, 8, 8, cls};
        }
    }
    if (cls == KNOWN("System.Text", "StringBuilder")) return {said == LPWSTR || (said != LPSTR && wide) ? Way::WideBuilder : Way::Builder, 8, 8, cls};
    if (cls->delegate || cls == known.delegate || cls == known.multicast) return {Way::Function, 8, 8, cls};
    if (subclassOf(cls, KNOWN("System.Runtime.InteropServices", "SafeHandle"))) return {Way::Safe, 8, 8, cls};
    if (cls->type.el == El::SzArray) {
        NativeType item;
        {
            // What its items are may be said as well.
            u8 inner = NOTHING;
            u32 count = 0;
            if (said == BYVALARRAY) { count = reader.number(); if (reader.at < reader.end) inner = u8(reader.number()); }
            else if (said == LPARRAY && reader.at < reader.end) inner = u8(reader.number());
            const u8 byte = inner == NOTHING || !inner ? u8(NOTHING) : inner;
            item = nativeOf(image, &cls->element->type, byte == NOTHING ? Blob{nullptr, 0} : Blob{&byte, 1}, wide, true);
            if (item.way == Way::Unsupported || item.way == Way::Function) return {Way::Unsupported, 8, 8, cls};
            const Guard guard(typeLock);
            auto* const kept = typeArena.make<NativeType>();
            *kept = item;
            if (said == BYVALARRAY) return {Way::Inline, item.size * count, item.align, cls, count, kept};
            if (inside) return {Way::Unsupported, 8, 8, cls};
            return {Way::Items, 8, 8, cls, 0, kept};
        }
    }
    if ((cls->flags & flag::LAYOUT_MASK) && !cls->isArray()) {
        const NativeLayout* const layout = nativeLayoutOf(cls);
        if (!layout) return {Way::Unsupported, 8, 8, cls};
        if (inside) return {Way::Struct, layout->size, layout->align, cls, 1};
        return {Way::Object, 8, 8, cls};
    }
    return {Way::Unsupported, 8, 8, cls};
}

const NativeLayout* nativeLayoutOf(Class* cls) {
    const Guard guard(typeLock);
    if (cls->marshalInfo) return static_cast<const NativeLayout*>(cls->marshalInfo);
    if (!needLayout(cls)) return nullptr;
    auto* const layout = new NativeLayout();
    std::vector<Class*> line;
    for (Class* at = cls; at && at != known.object && at != known.valueType; at = at->parent) line.insert(line.begin(), at);
    const bool wide = wideByName(cls);
    bool possible = true;
    u32 size = 0;
    for (Class* const each : line) {
        const u32 row = each->token && !each->isArray() ? each->image->find(CLASS_LAYOUT, column::LAYOUT_PARENT, each->token & 0xFFFFFF) : 0;
        const u32 packing = row ? each->image->get(CLASS_LAYOUT, row, column::LAYOUT_PACKING) : 0;
        const u32 least = row ? each->image->get(CLASS_LAYOUT, row, column::LAYOUT_SIZE) : 0;
        const bool byOffset = (each->flags & flag::LAYOUT_MASK) == flag::EXPLICIT;
        const u32 start = size;
        for (Field& field : each->fields) {
            if (field.isStatic()) continue;
            Class* const from = each->definition ? each->definition : each;
            NativeType type = nativeOf(each->image, field.type, specOf(from->image, field.token), wide, true);
            if (type.way == Way::Unsupported) possible = false;
            u32 align = packing ? std::min(packing, type.align) : type.align;
            if (!align) align = 1;
            const u32 at = byOffset ? start + field.offset - (each->parent && each->parent != known.valueType ? each->parent->size : 16) : u32(alignUp(size, align));
            layout->fields.push_back({&field, at, type});
            size = std::max(size, at + type.size);
            layout->align = std::max(layout->align, align);
            layout->same &= type.way == Way::Same && at == field.offset - 16;
        }
        size = std::max(size, start + least);
    }
    layout->size = u32(alignUp(std::max(size, 1u), layout->align));
    layout->same &= cls->valueType ? layout->size == cls->valueSize() : true;
    // One that holds references cannot lie outside, whatever its fields are called.
    layout->same &= !cls->hasPointers;
    if (!possible) { delete layout; return nullptr; }
    cls->marshalInfo = layout;
    return layout;
}

// ---- One value

namespace {

template <class T> T read(const void* at) { T value; memcpy(&value, at, sizeof(T)); return value; }
template <class T> void write(void* at, T value) { memcpy(at, &value, sizeof(T)); }

char* narrowCopy(std::string_view text) {
    char* const to = static_cast<char*>(sys::allocateNative(text.size() + 1));
    memcpy(to, text.data(), text.size());
    to[text.size()] = 0;
    return to;
}
std::string builderText(Object* builder) {
    static Method* const say = findMethod(known.object, "ToString", 0);
    return text(static_cast<String*>(invoke(virtualTarget(builder->cls(), say), builder, nullptr, nullptr)));
}
u32 builderCapacity(Object* builder) {
    Class* const cls = builder->cls();
    const Array* const chars = get<Array*>(builder, CLR_FIELD(cls, "m_ChunkChars"));
    return u32(chars ? chars->length : 0) + u32(get<i32>(builder, CLR_FIELD(cls, "m_ChunkOffset")));
}
void setBuilder(Object* builder, const char16* text, size_t length) {
    Class* const cls = builder->cls();
    const u32 capacity = std::max(builderCapacity(builder), u32(length));
    Array* const chars = newArray(known.character, std::max(capacity, 16u));
    memcpy(chars->data, text, length * 2);
    store(&builder->at<Object*>(CLR_FIELD(cls, "m_ChunkChars")->offset), static_cast<Object*>(chars));
    builder->at<Object*>(CLR_FIELD(cls, "m_ChunkPrevious")->offset) = nullptr;
    builder->at<i32>(CLR_FIELD(cls, "m_ChunkLength")->offset) = i32(length);
    builder->at<i32>(CLR_FIELD(cls, "m_ChunkOffset")->offset) = 0;
}
size_t wideLength(const char16* text) { size_t n = 0; while (text[n]) n++; return n; }

void structToNative(Class* cls, u8* to, const u8* from) {
    const NativeLayout& layout = *nativeLayoutOf(cls);
    memset(to, 0, layout.size);
    for (const NativeField& field : layout.fields) toNative(field.type, to + field.at, from + field.field->offset - 16);
}
void structToManaged(Class* cls, u8* to, const u8* from) {
    for (const NativeField& field : nativeLayoutOf(cls)->fields) toManaged(field.type, to + field.field->offset - 16, from + field.at);
}

} // namespace

void toNative(const NativeType& type, void* to, const void* from) {
    Object* const object = type.way >= Way::Text && type.way != Way::Struct && type.way != Way::Reference ? read<Object*>(from) : nullptr;
    switch (type.way) {
        case Way::Same: memcpy(to, from, type.size); return;
        case Way::Flag4: write<i32>(to, read<u8>(from) != 0); return;
        case Way::Flag2: write<i16>(to, read<u8>(from) ? -1 : 0); return;
        case Way::Flag1: write<u8>(to, read<u8>(from) != 0); return;
        case Way::Narrow: { const char16 c = read<char16>(from); write<u8>(to, c < 256 ? u8(c) : u8('?')); return; }
        case Way::Text: write(to, object ? narrowCopy(text(static_cast<String*>(object))) : nullptr); return;
        case Way::Wide: case Way::Bstr: {
            if (!object) { write<void*>(to, nullptr); return; }
            const auto* const string = static_cast<String*>(object);
            const size_t bytes = size_t(string->length) * 2, front = type.way == Way::Bstr ? 8 : 0;
            u8* const copy = static_cast<u8*>(sys::allocateNative(front + bytes + 2));
            if (front) { write<u32>(copy, 0); write<u32>(copy + 4, u32(bytes)); }
            memcpy(copy + front, string->chars, bytes);
            write<u16>(copy + front + bytes, 0);
            write(to, copy + front);
            return;
        }
        case Way::Builder: case Way::WideBuilder: {
            if (!object) { write<void*>(to, nullptr); return; }
            const std::string had = builderText(object);
            const u32 capacity = builderCapacity(object);
            // Room for the end behind what it says to have room for.
            if (type.way == Way::Builder) {
                char* const copy = static_cast<char*>(sys::allocateNative(std::max(size_t(capacity) * 3, had.size()) + 1));
                memset(copy, 0, std::max(size_t(capacity) * 3, had.size()) + 1);
                memcpy(copy, had.data(), had.size());
                write(to, copy);
            } else {
                const std::u16string wide = toUtf16(had);
                const size_t bytes = (std::max(size_t(capacity), wide.size()) + 1) * 2;
                u8* const copy = static_cast<u8*>(sys::allocateNative(bytes));
                memset(copy, 0, bytes);
                memcpy(copy, wide.data(), wide.size() * 2);
                write(to, copy);
            }
            return;
        }
        case Way::Items: {
            auto* const array = static_cast<Array*>(object);
            if (!array) { write<void*>(to, nullptr); return; }
            if (type.item->way == Way::Same) { write<void*>(to, array->data); return; }
            u8* const copy = static_cast<u8*>(sys::allocateNative(size_t(array->length) * type.item->size + 8));
            for (u64 n = 0; n < array->length; n++) toNative(*type.item, copy + n * type.item->size, array->data + n * array->cls()->elementSize);
            write(to, copy);
            return;
        }
        case Way::Inline: {
            memset(to, 0, type.size);
            auto* const array = static_cast<Array*>(object);
            if (array) for (u64 n = 0; n < std::min<u64>(array->length, type.count); n++) toNative(*type.item, static_cast<u8*>(to) + n * type.item->size, array->data + n * array->cls()->elementSize);
            return;
        }
        case Way::Struct: {
            // With a count it is an object that lies inside of another one.
            const u8* const value = type.count ? (read<Object*>(from) ? static_cast<const u8*>(read<Object*>(from)->value()) : nullptr) : static_cast<const u8*>(from);
            if (value) structToNative(type.cls, static_cast<u8*>(to), value);
            else memset(to, 0, type.size);
            return;
        }
        case Way::Object: {
            if (!object) { write<void*>(to, nullptr); return; }
            const NativeLayout* const layout = nativeLayoutOf(object->cls());
            if (!layout) raise(makeException("System.Runtime.InteropServices", "MarshalDirectiveException", kept(nameOf(object->cls()))));
            if (layout->same) { write<void*>(to, object->value()); return; }
            u8* const copy = static_cast<u8*>(sys::allocateNative(layout->size));
            structToNative(object->cls(), copy, static_cast<const u8*>(object->value()));
            write(to, copy);
            return;
        }
        case Way::Function: write(to, object ? functionFor(object) : nullptr); return;
        case Way::Safe: {
            if (!object) raiseNull("handle");
            static Method* const add = findMethod(KNOWN("System.Runtime.InteropServices", "SafeHandle"), "DangerousAddRef", 1);
            u8 done = 0;
            void* arguments[] = {&done};
            invoke(add, object, arguments, nullptr);
            write(to, get<void*>(object, CLR_FIELD(KNOWN("System.Runtime.InteropServices", "SafeHandle"), "handle")));
            return;
        }
        case Way::Reference: write(to, read<void*>(static_cast<const u8*>(from) + CLR_FIELD(KNOWN("System.Runtime.InteropServices", "HandleRef"), "_handle")->offset - 16)); return;
        case Way::Fixed: {
            memset(to, 0, type.size);
            const std::string had = text(static_cast<String*>(object));
            if (type.count) memcpy(to, had.data(), std::min<size_t>(had.size(), type.count - 1));
            return;
        }
        case Way::WideFixed: {
            memset(to, 0, type.size);
            if (object && type.count) memcpy(to, static_cast<String*>(object)->chars, std::min<size_t>(size_t(static_cast<String*>(object)->length), type.count - 1) * 2);
            return;
        }
        case Way::Unsupported: help::raiseRefused(kept("Cannot marshal " + nameOf(type.cls)));
    }
}

void toManaged(const NativeType& type, void* to, const void* from) {
    const auto give = [&](Object* object) { store(static_cast<Object**>(to), object); };
    switch (type.way) {
        case Way::Same: memcpy(to, from, type.size); return;
        case Way::Flag4: write<u8>(to, read<i32>(from) != 0); return;
        case Way::Flag2: write<u8>(to, read<i16>(from) != 0); return;
        case Way::Flag1: write<u8>(to, read<u8>(from) != 0); return;
        case Way::Narrow: write<char16>(to, read<u8>(from)); return;
        case Way::Text: { const char* const text = read<const char*>(from); give(text ? newString(std::string_view(text)) : nullptr); return; }
        case Way::Wide: { const char16* const text = read<const char16*>(from); give(text ? newString(text, wideLength(text)) : nullptr); return; }
        case Way::Bstr: { const u8* const text = read<const u8*>(from); give(text ? newString(reinterpret_cast<const char16*>(text), read<u32>(text - 4) / 2) : nullptr); return; }
        case Way::Builder: case Way::WideBuilder: {
            Object* const builder = read<Object*>(to);
            if (!builder || !read<void*>(from)) return;
            if (type.way == Way::Builder) { const std::u16string wide = toUtf16(read<const char*>(from)); setBuilder(builder, wide.data(), wide.size()); }
            else { const char16* const text = read<const char16*>(from); setBuilder(builder, text, wideLength(text)); }
            return;
        }
        case Way::Items: {
            auto* const array = read<Array*>(to);
            const u8* const items = read<const u8*>(from);
            if (!array || !items || type.item->way == Way::Same) return;
            for (u64 n = 0; n < array->length; n++) toManaged(*type.item, array->data + n * array->cls()->elementSize, items + n * type.item->size);
            return;
        }
        case Way::Inline: {
            Array* const array = newArrayOf(type.cls, type.count);
            for (u32 n = 0; n < type.count; n++) toManaged(*type.item, array->data + n * type.cls->elementSize, static_cast<const u8*>(from) + n * type.item->size);
            give(array);
            return;
        }
        case Way::Struct: {
            if (!type.count) return structToManaged(type.cls, static_cast<u8*>(to), static_cast<const u8*>(from));
            Object* const object = newObject(type.cls);
            structToManaged(type.cls, static_cast<u8*>(object->value()), static_cast<const u8*>(from));
            give(object);
            return;
        }
        case Way::Object: {
            Object* object = read<Object*>(to);
            const u8* const value = read<const u8*>(from);
            if (!value || (object && value == object->value())) { if (!value) give(nullptr); return; }
            if (!object) give(object = newObject(type.cls));
            structToManaged(object->cls(), static_cast<u8*>(object->value()), value);
            return;
        }
        case Way::Function: { void* const function = read<void*>(from); give(function ? delegateFor(function, type.cls) : nullptr); return; }
        case Way::Safe: {
            Object* const object = newObject(type.cls);
            Object* thrown = nullptr;
            Method* const make = constructorOf(type.cls, {});
            if (!make) raise("MissingMethodException", kept("Default constructor not found for type " + nameOf(type.cls)));
            invoke(make, object, nullptr, &thrown);
            if (thrown) raise(thrown);
            object->at<void*>(CLR_FIELD(KNOWN("System.Runtime.InteropServices", "SafeHandle"), "handle")->offset) = read<void*>(from);
            give(object);
            return;
        }
        case Way::Reference: return;
        case Way::Fixed: { const char* const text = static_cast<const char*>(from); give(newString(std::string_view(text, strnlen(text, type.count)))); return; }
        case Way::WideFixed: { const auto* const text = static_cast<const char16*>(from); size_t n = 0; while (n < type.count && text[n]) n++; give(newString(text, n)); return; }
        case Way::Unsupported: help::raiseRefused(kept("Cannot marshal " + nameOf(type.cls)));
    }
}

void releaseNative(const NativeType& type, void* native) {
    void* const pointer = type.way >= Way::Text && type.way != Way::Struct && type.way < Way::Fixed ? read<void*>(native) : nullptr;
    switch (type.way) {
        case Way::Text: case Way::Wide: case Way::Builder: case Way::WideBuilder: sys::freeNative(pointer); return;
        case Way::Bstr: if (pointer) sys::freeNative(static_cast<u8*>(pointer) - 8); return;
        case Way::Struct: for (const NativeField& field : nativeLayoutOf(type.cls)->fields) releaseNative(field.type, static_cast<u8*>(native) + field.at); return;
        case Way::Inline: for (u32 n = 0; n < type.count; n++) releaseNative(*type.item, static_cast<u8*>(native) + n * type.item->size); return;
        default: return;
    }
}

// ---- What is said about a method

static Passing passingOf(Image* image, Type* type, Blob spec, u32 said, bool wide) {
    Passing one;
    one.byref = type->byref;
    one.type = nativeOf(image, type->byref ? &type->cls->type : type, spec, wide, false);
    const bool builder = one.type.way == Way::Builder || one.type.way == Way::WideBuilder;
    one.in = said != 2 || builder;
    one.out = said ? said & 2 : one.byref || builder;
    return one;
}
const Outside* outsideOf(Image* image, const Sig* sig) {
    auto* const all = new Outside();
    for (Type* const type : sig->params) all->arguments.push_back(passingOf(image, type, {nullptr, 0}, 0, false));
    if (sig->ret->el != El::Void || sig->ret->byref) all->result = passingOf(image, sig->ret, {nullptr, 0}, 0, false);
    return all;
}
const Outside* outsideOf(Method* method) {
    auto* const all = new Outside();
    Method* const from = method->definition ? method->definition : method;
    Image* const image = from->cls->image;
    const Sig* const sig = method->signature();
    all->wide = wideByName(from->cls) && from->cls->delegate;
    if (method->isPInvoke()) {
        const u32 row = image->find(IMPL_MAP, column::MAP_MEMBER, encode(Coded::MemberForwarded, from->token));
        const u32 flags = row ? image->get(IMPL_MAP, row, column::MAP_FLAGS) : 0;
        all->wide = (flags & 6) == 4 || ((flags & 6) == 6 && sys::foreignCall());
        all->keepsError = flags & 0x40;
        all->plainResult = from->impl & 0x80;
    }
    std::vector<Blob> specs(sig->params.count + 1, Blob{nullptr, 0});
    std::vector<u32> flags(sig->params.count + 1);
    if (from->token >> 24 == METHOD_DEF) {
        u32 first, last;
        image->range(METHOD_DEF, from->token & 0xFFFFFF, column::METHOD_PARAMS, PARAM, first, last);
        for (u32 row = first; row < last; row++) {
            const u32 number = image->get(PARAM, row, column::PARAM_SEQUENCE);
            if (number >= specs.size()) continue;
            flags[number] = image->get(PARAM, row, column::PARAM_FLAGS);
            if (flags[number] & 0x2000) specs[number] = specOf(image, PARAM << 24 | row);
        }
    }
    const auto passing = [&](Type* type, u32 n) { return passingOf(image, type, specs[n], flags[n] & 3, all->wide); };
    for (u32 n = 0; n < sig->params.count; n++) all->arguments.push_back(passing(sig->params[n], n + 1));
    if (sig->ret->el != El::Void || sig->ret->byref) all->result = passing(sig->ret, 0);
    return all;
}

namespace {

void failLibrary(const char* kind, const std::string& text) { raise(kind, kept(text)); }

} // namespace

namespace {

// Libraries the player keeps inside of itself, and names it wants to be read as others.
struct Fallback {
    void* (*load)(const char* name, int flags, char** why, void* data);
    void* (*symbol)(void* library, const char* name, char** why, void* data);
    void* data;
};
std::mutex librariesLock;
std::vector<Fallback*> fallbacks;
std::unordered_map<std::string, std::string> renamed;

} // namespace

void* addLibraries(void* load, void* symbol, void*, void* data) {
    const std::lock_guard guard(librariesLock);
    fallbacks.push_back(new Fallback{reinterpret_cast<decltype(Fallback::load)>(load), reinterpret_cast<decltype(Fallback::symbol)>(symbol), data});
    return fallbacks.back();
}
void removeLibraries(void* all) {
    const std::lock_guard guard(librariesLock);
    std::erase(fallbacks, static_cast<Fallback*>(all));
}
void renameLibrary(const char* from, const char* to) {
    const std::lock_guard guard(librariesLock);
    if (to) renamed[from] = to; else renamed.erase(from);
}

void* resolveInternal(Method* method) {
    bool foreign;
    void* const function = internalFor(method, &foreign);
    if (!function) raise("MissingMethodException", kept(nameOf(method, true)));
    return function;
}

void* resolveNative(Method* method) {
    if (method->native) return method->native;
    Method* const from = method->definition ? method->definition : method;
    Image* const image = from->cls->image;
    const u32 row = image->find(IMPL_MAP, column::MAP_MEMBER, encode(Coded::MemberForwarded, from->token));
    if (!row) raise("EntryPointNotFoundException", method->name);
    std::string library = image->text(MODULE_REF, image->get(IMPL_MAP, row, column::MAP_SCOPE), 0);
    std::vector<Fallback*> others;
    {
        const std::lock_guard guard(librariesLock);
        if (const auto found = renamed.find(library); found != renamed.end()) library = found->second;
        others = fallbacks;
    }
    const std::string name = image->text(IMPL_MAP, row, column::MAP_NAME);
    const u32 flags = image->get(IMPL_MAP, row, column::MAP_FLAGS);
    std::string why;
    void* handle = nullptr;
    // First next to the game's code, then where the player says, then where the system looks.
    if (findPlugin) if (const char* const path = static_cast<const char*>(findPlugin(library.c_str()))) if (handle = sys::loadLibrary(path, &why); !handle) note("%s cannot be loaded: %s", path, why.c_str());
    if (!handle && image->assembly && !image->assembly->folder.empty() && library.find('/') == std::string::npos) handle = sys::loadLibrary((image->assembly->folder + library).c_str(), &why);
    if (!handle) handle = sys::loadLibrary(library == "__Internal" ? "" : library.c_str(), &why);
    const Fallback* inside = nullptr;
    for (const Fallback* const one : others) if (!handle && (handle = one->load(library.c_str(), 1, nullptr, one->data))) inside = one;
    if (!handle) {
        note("%s cannot be loaded: %s", library.c_str(), why.c_str());
        failLibrary("DllNotFoundException", library);
    }
    void* found = nullptr;
    const auto find = [&](const char* called) { return inside ? inside->symbol(handle, called, nullptr, inside->data) : sys::findSymbol(handle, called); };
    const bool wide = (flags & 6) == 4 || (flags & 6) == 6;
    if (!name.empty() && name[0] == '#') found = find(reinterpret_cast<const char*>(uintptr_t(strtoul(name.c_str() + 1, nullptr, 10))));
    else if (flags & 1) found = find(name.c_str());
    else {
        if (wide) found = find((name + "W").c_str());
        if (!found) found = find(name.c_str());
        if (!found && !wide) found = find((name + "A").c_str());
    }
    if (!found) failLibrary("EntryPointNotFoundException", name + " in " + library);
    return method->native = found;
}

// ---- Methods the engine makes up. Each is written with the same pieces as what is read from IL.

using Maker = std::function<void(Importer&, Importer::Level&)>;

Method* synthetic(const char* name, Class* cls, Sig* sig) {
    const Guard guard(typeLock);
    auto* const method = new (takeNear(sizeof(Method), 16)) Method();
    method->cls = cls;
    method->name = name;
    method->sig = sig;
    method->flags = sig->hasThis ? 0 : flag::STATIC;
    method->special = Special::Synthetic;
    method->noInline = true;
    return method;
}
static Method* synthetic(const char* name, Class* cls, Sig* sig, Maker maker) {
    Method* const method = synthetic(name, cls, sig);
    method->extra = new Maker(std::move(maker));
    return method;
}

static Sig* newSig(Type* ret, const std::vector<Type*>& params) {
    const Guard guard(typeLock);
    Sig* const sig = typeArena.make<Sig>();
    sig->ret = ret;
    sig->params = typeArena.copy(params);
    return sig;
}

// Where Windows wants the arguments of its own calling convention, in the registers that stand for its.
static Shape foreignShape(const Sig* sig) {
    Shape shape;
    u32 at = 0;
    const auto place = [&](Type* type) {
        Passed out;
        out.type = type;
        const u32 size = isPlain(type) ? 8 : sizeOf(type);
        M mem = isPlain(type) ? memoryOf(type) : M::I64;
        if (!isPlain(type)) {
            out.how = size == 1 || size == 2 || size == 4 || size == 8 ? Passed::Parts : Passed::Address;
            if (out.how == Passed::Parts) mem = size == 1 ? M::U8 : size == 2 ? M::U16 : size == 4 ? M::I32 : M::I64;
        }
        const bool real = mem >= M::F32;
        out.count = 1;
        out.parts[0] = at < 4 ? Place{real ? Place::Floating : Place::Integer, u8(at), mem, 0, 0} : Place{Place::Stack, 0, mem, at * 8, 0};
        at++;
        return out;
    };
    const bool gives = sig->ret->el != El::Void || sig->ret->byref;
    if (gives) {
        shape.result = place(sig->ret);
        at = 0;
        Place& result = shape.result.parts[0];
        if (shape.result.how == Passed::Address) { shape.result.count = 0; at = 1; }
        else if (result.where == Place::Integer) result.number = 8;
    }
    for (Type* const type : sig->params) shape.arguments.push_back(place(type));
    shape.stack = u32(alignUp(std::max(at, 4u) * 8, 16));
    return shape;
}

// The arguments of the method itself, each time as a copy of its own.
static Value argument(Importer& to, const Importer::Level& own, size_t n) {
    const Importer::Argument& one = own.arguments[n];
    if (!one.value.isStruct()) return {one.value.ins, one.type};
    return to.loadValue(one.type, to.slotAddress(one.slot), 0, nullptr, 0);
}

void Importer::callOutside(Sig* sig, std::vector<Value>& arguments, Ins* target) {
    // Code out there keeps no chain of frames, so where it was called from is written down. Only this
    // thread reads that, or one that has stopped it, so nothing has to be waited for.
    static Place place{Place::Integer, THREAD_REGISTER, M::I64, 0, 0};
    Block* const first = c.blocks[0];
    Ins* const thread = c.make(Op::Param, K::I64);
    thread->ref = &place;
    if (first->first) c.insertBefore(first->first, thread); else c.append(first, thread);
    Slot* const crossing = c.newSlot(sizeof(Crossing), 8);
    crossing->exposed = true;
    Slot* const frame = c.newSlot(0, 8);
    frame->exposed = true;
    frame->offset = 0;
    static const char alias = 0;
    Ins* const before = load(M::I64, thread, offsetof(Thread, out), &alias, 0);
    store(M::I64, slotAddress(crossing), offsetof(Crossing, before), before, nullptr, 0);
    store(M::I64, slotAddress(crossing), offsetof(Crossing, frame), slotAddress(frame), nullptr, 0);
    store(M::I64, thread, offsetof(Thread, out), slotAddress(crossing), &alias, 0);
    CallInfo* const info = c.newCall();
    info->managed = false;
    info->how = sys::foreignCall() ? CallInfo::Foreign : CallInfo::Pointer;
    emitCall(info, sys::foreignCall() ? foreignShape(sig) : shapeOf(sig, nullptr), sig->ret, arguments, target);
    store(M::I64, thread, offsetof(Thread, out), before, &alias, 0);
}

namespace {

u64 give(const Passing* passing, void* managed, void* native) {
    if (passing->in) toNative(passing->type, native, managed);
    else memset(native, 0, passing->type.size);
    // An array or object of the program itself needs no copy, even when it is only written to.
    if (!passing->in && !passing->byref && (passing->type.way == Way::Items || passing->type.way == Way::Object)) toNative(passing->type, native, managed);
    return u64(uintptr_t(native));
}
void take(const Passing* passing, void* managed, void* native) {
    if (passing->out) {
        // Fields may be references now, and the collector has to hear of them.
        toManaged(passing->type, managed, native);
        if (passing->byref && passing->type.way == Way::Struct && passing->type.cls->hasPointers) shadeRange(managed, passing->type.cls, 1);
    }
    const Way way = passing->type.way;
    if (way == Way::Safe && !passing->byref) {
        static Method* const release = findMethod(KNOWN("System.Runtime.InteropServices", "SafeHandle"), "DangerousRelease", 0);
        invoke(release, *static_cast<Object**>(managed), nullptr, nullptr);
        return;
    }
    if (way == Way::Items) {
        auto* const array = *static_cast<Array**>(managed);
        u8* const copy = read<u8*>(native);
        if (!array || passing->type.item->way == Way::Same) return;
        for (u64 n = 0; n < array->length; n++) releaseNative(*passing->type.item, copy + n * passing->type.item->size);
        return sys::freeNative(copy);
    }
    if (way == Way::Object) {
        Object* const object = *static_cast<Object**>(managed);
        void* const copy = read<void*>(native);
        if (object && copy && copy != object->value()) {
            const NativeType type{Way::Struct, 0, 0, object->cls()};
            if (!passing->byref) { releaseNative(type, copy); sys::freeNative(copy); }
        }
        return;
    }
    // What the other side has put there is its own, unless it was made for us.
    if (!passing->byref || passing->type.way == Way::Struct || !passing->out) releaseNative(passing->type, native);
    else if (way == Way::Text || way == Way::Wide || way == Way::Bstr) releaseNative(passing->type, native);
}
Object* takeResult(const Passing* passing, void* native) {
    Object* object = nullptr;
    toManaged(passing->type, &object, &native);
    if (passing->type.way == Way::Text || passing->type.way == Way::Wide || passing->type.way == Way::Bstr) releaseNative(passing->type, &native);
    return object;
}
void keepError() { self()->error = sys::lastError(); }
void checkResult(i32 result) {
    if (result >= 0) return;
    static Method* const tell = findMethod(KNOWN("System.Runtime.InteropServices", "Marshal"), "ThrowExceptionForHR", 1);
    void* arguments[] = {&result};
    invoke(tell, nullptr, arguments, nullptr);
}

} // namespace

// Leaves what the function gives back on the stack.
void Importer::importNative(const Outside& outside, Sig* sig, std::vector<Value>& arguments, Ins* target) {
    std::vector<Type*> types;
    std::vector<Value> given;
    struct After { const Passing* passing; Ins* managed; Slot* native; };
    std::vector<After> after;
    Type* const whole = &known.i->type;
    const auto refuse = [&](Class* cls) {
        c.refused.push_back(cls);
        // The class library is ready for that in places. What a game does with it, nobody knows.
        const char* const text = kept("Cannot marshal " + nameOf(cls));
        if (!isLibrary(level->image)) helper(help::raiseRefused, K::None, {symbol(SymKind::Words, const_cast<char*>(text))}, false);
        else helper(help::raiseMissing, K::None, {symbol(SymKind::Words, const_cast<char*>("System.Runtime.InteropServices")), symbol(SymKind::Words, const_cast<char*>("MarshalDirectiveException")), symbol(SymKind::Words, const_cast<char*>(text))}, false);
    };
    for (size_t n = 0; n < arguments.size(); n++) {
        const Passing& passing = outside.arguments[n];
        const Way way = passing.type.way;
        Value& value = arguments[n];
        if (way == Way::Unsupported) return refuse(passing.type.cls);
        if (way == Way::Same) {
            types.push_back(sig->params[n]->byref ? whole : sig->params[n]);
            given.push_back(value);
            continue;
        }
        if (!passing.byref && (way == Way::Flag4 || way == Way::Flag1 || way == Way::Narrow)) {
            types.push_back(way == Way::Flag4 ? &known.i4->type : &known.u1->type);
            given.push_back({value.ins, types.back()});
            continue;
        }
        if (!passing.byref && way == Way::Reference) {
            types.push_back(whole);
            given.push_back({load(M::I64, addressOf(value), CLR_FIELD(passing.type.cls, "_handle")->offset - 16, nullptr, 0), whole});
            continue;
        }
        // A text is told where it lies: it has an end of its own.
        if (!passing.byref && way == Way::Wide) {
            Slot* const slot = c.newSlot(8, 8);
            store(M::I64, slotAddress(slot), 0, number(K::I64, 0), nullptr, 0);
            Block *const some = fresh(), *const on = fresh();
            branch(Cond::Eq, value.ins, number(K::I64, 0), on, some);
            now = some;
            store(M::I64, slotAddress(slot), 0, offset(value.ins, STRING_CHARS), nullptr, 0);
            jump(on);
            now = on;
            types.push_back(whole);
            given.push_back({load(M::I64, slotAddress(slot), 0, nullptr, 0), whole});
            continue;
        }
        Slot* const native = c.newSlot(u32(alignUp(std::max(passing.type.size, 8u), 8)), 16);
        native->exposed = true;
        Ins* managed;
        if (passing.byref) {
            managed = value.ins;
        } else {
            // It stays where the collector sees it until the call is over.
            Slot* const holds = value.isStruct() ? value.slot : c.newSlot(8, 8);
            holds->exposed = true;
            if (!value.isStruct()) store(memoryOf(sig->params[n]), slotAddress(holds), 0, value.ins, nullptr, 0);
            managed = slotAddress(holds);
        }
        helper(give, K::I64, {symbol(SymKind::Raw, const_cast<Passing*>(&passing)), managed, slotAddress(native)});
        after.push_back({&passing, managed, native});
        const u32 size = passing.type.size;
        if (passing.byref || (way == Way::Struct && size > (sys::foreignCall() ? 8u : 16u))) {
            types.push_back(whole);
            given.push_back({slotAddress(native), whole});
        } else {
            for (u32 at = 0; at < size; at += 8) {
                types.push_back(whole);
                given.push_back({load(M::I64, slotAddress(native), at, nullptr, 0), whole});
            }
        }
    }
    const bool gives = sig->ret->el != El::Void || sig->ret->byref;
    const Way way = gives ? outside.result.type.way : Way::Same;
    Type* ret = sig->ret;
    if (way == Way::Unsupported || way == Way::Struct || way == Way::Items) return refuse(outside.result.type.cls);
    if (way == Way::Flag4) ret = &known.i4->type;
    else if (way == Way::Flag2 || way == Way::Flag1 || way == Way::Narrow) ret = way == Way::Flag2 ? &known.i2->type : &known.u1->type;
    else if (way != Way::Same || ret->byref) ret = whole;
    Slot* answer = nullptr;
    if (!outside.plainResult) {
        if (gives) {
            answer = c.newSlot(8, 8);
            answer->exposed = true;
            store(M::I64, slotAddress(answer), 0, number(K::I64, 0), nullptr, 0);
            types.push_back(whole);
            given.push_back({slotAddress(answer), whole});
        }
        ret = &known.i4->type;
    }
    callOutside(newSig(ret, types), given, target);
    if (outside.keepsError) helper(keepError, K::None, {});
    Value result;
    if (gives || !outside.plainResult) result = pop();
    if (!outside.plainResult) {
        helper(checkResult, K::None, {result.ins});
        if (gives) result = way == Way::Same ? loadValue(sig->ret, slotAddress(answer), 0, nullptr, 0) : Value{load(M::I64, slotAddress(answer), 0, nullptr, 0), whole};
    }
    Slot* kept = nullptr;
    if (gives && way >= Way::Text) {
        result = {helper(takeResult, K::I64, {symbol(SymKind::Raw, const_cast<Passing*>(&outside.result)), result.ins}), sig->ret};
        kept = c.newSlot(8, 8);
        kept->exposed = true;
        store(M::I64, slotAddress(kept), 0, result.ins, nullptr, 0);
    }
    for (const After& one : after) helper(take, K::None, {symbol(SymKind::Raw, const_cast<Passing*>(one.passing)), one.managed, slotAddress(one.native)});
    if (!gives) return;
    if (way == Way::Flag4 || way == Way::Flag2 || way == Way::Flag1) result = {compare(Cond::Ne, asKind(result.ins, K::I32), number(K::I32, 0)), sig->ret};
    else if (way == Way::Narrow) result = {result.ins, sig->ret};
    else if (kept) result = {load(M::I64, slotAddress(kept), 0, nullptr, 0), sig->ret};
    push(result);
}

bool Importer::importMade(Level& own) {
    Method* const method = own.method;
    Sig* const sig = method->signature();
    const size_t count = own.arguments.size();
    const auto rest = [&](size_t from) {
        std::vector<Value> all;
        for (size_t n = from; n < count; n++) all.push_back(argument(*this, own, n));
        return all;
    };
    if (method->special == Special::Synthetic) {
        (*static_cast<Maker*>(method->extra))(*this, own);
    } else if (method->isPInvoke()) {
        Ins* target = load(M::I64, symbol(SymKind::MethodPtr, method), offsetof(Method, native), nullptr, 0);
        Slot* const slot = c.newSlot(8, 8);
        store(M::I64, slotAddress(slot), 0, target, nullptr, 0);
        rarely(Cond::Eq, target, number(K::I64, 0), [&] { store(M::I64, slotAddress(slot), 0, helper(resolveNative, K::I64, {symbol(SymKind::MethodPtr, method)}), nullptr, 0); });
        target = load(M::I64, slotAddress(slot), 0, nullptr, 0);
        std::vector<Value> arguments = rest(0);
        importNative(*outsideOf(method), sig, arguments, target);
    } else if (method->isInternal()) {
        bool foreign = false;
        void* const function = internalFor(method, &foreign);
        std::vector<Value> arguments = rest(0);
        if (!function && isLibrary(method->cls->image)) {
            helper(help::raiseAbsent, K::None, {symbol(SymKind::Words, const_cast<char*>(kept(nameOf(method, true))))}, false);
        } else if (!function || foreign) {
            std::vector<Type*> types;
            for (const Argument& one : own.arguments) types.push_back(one.type);
            // The player names its functions when the game starts, some of them later than others.
            Slot* const slot = c.newSlot(8, 8);
            Ins* const target = load(M::I64, symbol(SymKind::MethodPtr, method), offsetof(Method, internal), nullptr, 0);
            store(M::I64, slotAddress(slot), 0, target, nullptr, 0);
            rarely(Cond::Eq, target, number(K::I64, 0), [&] { store(M::I64, slotAddress(slot), 0, helper(resolveInternal, K::I64, {symbol(SymKind::MethodPtr, method)}), nullptr, 0); });
            callOutside(newSig(sig->ret, types), arguments, load(M::I64, slotAddress(slot), 0, nullptr, 0));
        } else {
            call(method, arguments, false);
        }
    } else if (method->special == Special::DelegateBegin || method->special == Special::DelegateEnd) {
        importAsync(own);
    } else if (method->cls->isArray()) {
        std::vector<Value> arguments = rest(0);
        arrayCall(method, arguments);
    } else {
        return unsupported("it is of a kind that is not known");
    }
    if (failed) return false;
    if (now) importReturn(0);
    return !failed;
}

// ---- Delegates

namespace {

struct Parts { u32 pointer, impl, target, method, extra, code, info, data, isVirtual, all; };
const Parts& parts() {
    static const Parts all = [] {
        Class* const cls = known.delegate;
        const auto at = [&](const char* name) { return fieldOf(cls, name)->offset; };
        return Parts{at("method_ptr"), at("invoke_impl"), at("m_target"), at("method"), at("extra_arg"), at("method_code"), at("method_info"), at("data"), at("method_is_virtual"),
            fieldOf(known.multicast, "delegates")->offset};
    }();
    return all;
}

// The methods made for a class of delegates, by what they are for.
struct Made { Method *open = nullptr, *openVirtual = nullptr, *many = nullptr, *outside = nullptr; };
std::recursive_mutex madeLock;
std::unordered_map<Class*, Made> made;
std::unordered_map<Object*, void*> functions;  // of delegates that were given out; those live on

Sig* invokeSig(Class* cls) { return invokeOf(cls)->signature(); }

void pointerCall(Importer& to, Sig* sig, Class* self, std::vector<Value>& arguments, Ins* target, Method* method) {
    CallInfo* const info = to.c.newCall();
    info->how = CallInfo::Pointer;
    info->method = method;
    to.emitCall(info, shapeOf(sig, self), sig->ret, arguments, target);
}

// Calls what the delegate holds with everything but the delegate itself.
Method* openCall(Class* cls, bool virtually) {
    Sig* const sig = invokeSig(cls);
    return synthetic("Invoke", cls, sig, [sig, virtually](Importer& to, Importer::Level& own) {
        std::vector<Value> arguments;
        for (size_t n = 1; n < own.arguments.size(); n++) arguments.push_back(argument(to, own, n));
        Ins* const self = own.arguments[0].value.ins;
        Ins* const target = virtually ? to.helper(help::virtualEntry, K::I64, {arguments[0].ins, to.load(M::I64, self, parts().method, nullptr, 0)}) : to.load(M::I64, self, parts().pointer, nullptr, 0);
        pointerCall(to, newSig(sig->ret, {sig->params.begin(), sig->params.end()}), nullptr, arguments, target, nullptr);
    });
}

Method* callAll(Class* cls) {
    Method* const invoke = invokeOf(cls);
    return synthetic("Invoke", cls, invoke->signature(), [cls, invoke](Importer& to, Importer::Level& own) {
        Compiler& c = to.c;
        Sig* const sig = invoke->signature();
        const bool gives = sig->ret->el != El::Void || sig->ret->byref;
        Slot* const result = gives ? to.temporary(sig->ret) : nullptr;
        if (gives) to.zero(to.slotAddress(result), sig->ret);
        Slot* const at = c.newSlot(4, 4);
        to.store(M::I32, to.slotAddress(at), 0, to.number(K::I32, 0), nullptr, 0);
        Ins* const list = to.load(M::I64, own.arguments[0].value.ins, parts().all, nullptr, 0);
        list->flags |= NOT_NULL;
        Ins* const count = to.load(M::I32, list, ARRAY_LENGTH, &aliasLength, 0);
        Block *const again = to.fresh(), *const end = to.fresh();
        to.jump(again);
        to.now = again;
        Ins* const index = to.load(M::I32, to.slotAddress(at), 0, nullptr, 0);
        Ins* const item = to.emit(Op::Add, K::I64, list, to.emit(Op::Shl, K::I64, to.emit(Op::Sext32, K::I64, index), to.number(K::I64, 3)));
        Ins* const one = to.load(M::I64, item, ARRAY_DATA, &aliasReferences, 0);
        one->flags |= NOT_NULL;
        std::vector<Value> arguments{{one, &cls->type}};
        for (size_t n = 1; n < own.arguments.size(); n++) arguments.push_back(argument(to, own, n));
        pointerCall(to, sig, cls, arguments, to.load(M::I64, one, parts().impl, nullptr, 0), invoke);
        if (gives) to.storeValue(sig->ret, to.slotAddress(result), 0, to.pop(), nullptr, 0);
        Ins* const next = to.emit(Op::Add, K::I32, to.load(M::I32, to.slotAddress(at), 0, nullptr, 0), to.number(K::I32, 1));
        to.store(M::I32, to.slotAddress(at), 0, next, nullptr, 0);
        to.branch(Cond::Lt, next, count, again, end);
        to.now = end;
        if (gives) to.push(to.loadValue(sig->ret, to.slotAddress(result), 0, nullptr, 0));
    });
}

Method* callFunction(Class* cls) {
    Method* const invoke = invokeOf(cls);
    return synthetic("Invoke", cls, invoke->signature(), [invoke](Importer& to, Importer::Level& own) {
        std::vector<Value> arguments;
        for (size_t n = 1; n < own.arguments.size(); n++) arguments.push_back(argument(to, own, n));
        to.importNative(*outsideOf(invoke), invoke->signature(), arguments, to.load(M::I64, own.arguments[0].value.ins, parts().extra, nullptr, 0));
    });
}

void* madeEntry(Class* cls, Method* Made::*which, Method* (*make)(Class*)) {
    const Guard guard(madeLock);
    Method*& method = made[cls].*which;
    if (!method) method = make(cls);
    return entryOf(method);
}

} // namespace

Method* invokeOf(Class* cls) {
    Method* const invoke = findMethod(cls, "Invoke", -1, false);
    if (!invoke) raise("ArgumentException", kept(nameOf(cls) + " is no delegate."));
    return invoke;
}

void setDelegate(Object* delegate, Object* target, Method* method, void* entry) {
    const Parts& at = parts();
    Class* const cls = delegate->cls();
    Method* const invoke = invokeOf(cls);
    const Sig *const own = method->signature(), *const wanted = invoke->signature();
    const bool closed = own->params.count + (own->hasThis ? 1 : 0) == wanted->params.count + 1;
    if (closed && own->hasThis && !target) raise("ArgumentException", "Delegate to an instance method cannot have null 'this'.");
    delegate->at<Method*>(at.method) = method;
    if (target) store(&delegate->at<Object*>(at.target), target);
    if (closed) {
        delegate->at<void*>(at.pointer) = entry ? entry : own->hasThis ? unboxingEntryOf(method) : entryOf(method);
        delegate->at<void*>(at.impl) = delegateEntry(*shapeOf(invoke), false);
        return;
    }
    delegate->at<void*>(at.pointer) = entry ? entry : entryOf(method);
    if (own->hasThis && method->isVirtual() && !method->cls->valueType) {
        delegate->at<u8>(at.isVirtual) = 1;
        delegate->at<void*>(at.impl) = madeEntry(cls, &Made::openVirtual, [](Class* of) { return openCall(of, true); });
        return;
    }
    void* const quick = delegateEntry(*shapeOf(invoke), true);
    delegate->at<void*>(at.impl) = quick ? quick : madeEntry(cls, &Made::open, [](Class* of) { return openCall(of, false); });
}
void makeMulticast(Object* delegate) { delegate->at<void*>(parts().impl) = madeEntry(delegate->cls(), &Made::many, callAll); }

Object* newDelegate(Class* cls, Object* target, Method* method) {
    Object* const delegate = newObject(cls);
    setDelegate(delegate, target, method);
    return delegate;
}
Method* methodOf(Object* delegate) { return delegate->at<Method*>(parts().method); }

namespace help {
Object* makeDelegate(Class* cls, Object* target, Method* method) { return newDelegate(cls, target, method); }
Object* makeDelegateFrom(Class* cls, Object* target, void* entry) {
    Method* const method = methodAt(entry);
    if (!method) clr::raise("ArgumentException", "The address is not that of a method.");
    Object* const delegate = newObject(cls);
    setDelegate(delegate, target, method);
    return delegate;
}
}

Object* delegateFor(void* function, Class* cls) {
    {
        // One of ours comes back as it was.
        const Guard guard(madeLock);
        for (const auto& [delegate, address] : functions) if (address == function) return delegate;
    }
    Object* const delegate = newObject(cls);
    delegate->at<void*>(parts().extra) = function;
    delegate->at<Method*>(parts().method) = invokeOf(cls);
    delegate->at<void*>(parts().impl) = madeEntry(cls, &Made::outside, callFunction);
    return delegate;
}

// ---- Calls from outside

namespace {

struct Callback { Object* delegate; Method* invoke; const Outside* outside; Shape shape, foreign; };

// The registers as they came in, and what is to be given back.
u64 enterCallback(const Callback* callback, const Shape& shape, u64* whole, double* real, const u8* stack) {
    Thread* const thread = self() ? self() : attach();
    Sig* const sig = callback->invoke->signature();
    const size_t count = sig->params.count;
    // Everything lies in one array, where the collector finds what it points to.
    u32 size = 0;
    std::vector<u32> places;
    for (Type* const type : sig->params) { places.push_back(size); size += u32(alignUp(type->byref ? 8 : sizeOf(type), 16)); }
    Array* const room = newArray(known.object, size / 8 + count + 1);
    void** const arguments = room->items<void*>() + size / 8;
    for (size_t n = 0; n < count; n++) {
        const Passing& passing = callback->outside->arguments[n];
        const Passed& passed = shape.arguments[n];
        u64 raw[4] = {};
        const void* from = raw;
        for (int k = 0; k < passed.count; k++) {
            const Place& part = passed.parts[k];
            const void* const at = part.where == Place::Integer ? static_cast<const void*>(&whole[part.number]) : part.where == Place::Floating ? static_cast<const void*>(&real[part.number]) : stack + part.offset;
            memcpy(reinterpret_cast<u8*>(raw) + part.from, at, passed.how == Passed::Parts ? memorySize(part.mem) : 8);
        }
        if (passed.how == Passed::Address) from = read<const void*>(raw);
        u8* const to = room->data + places[n];
        Type* const type = sig->params[n];
        if (passing.byref) {
            // Told by its address; only what looks different on this side is copied.
            void* const address = read<void*>(from);
            if (passing.type.way == Way::Same || !address) { arguments[n] = address; continue; }
            if (passing.in) toManaged(passing.type, to, address);
            arguments[n] = to;
            continue;
        }
        toManaged(passing.type, to, from);
        const bool direct = !type->cls->valueType;
        arguments[n] = direct ? read<void*>(to) : to;
    }
    Object* thrown = nullptr;
    Object* const result = invoke(callback->invoke, callback->delegate, arguments, &thrown);
    if (thrown) raiseOn(thrown);
    (void)thread;
    for (size_t n = 0; n < count; n++) {
        const Passing& passing = callback->outside->arguments[n];
        if (!passing.byref || !passing.out || passing.type.way == Way::Same) continue;
        const Passed& passed = shape.arguments[n];
        const Place& part = passed.parts[0];
        void* const address = part.where == Place::Integer ? read<void*>(&whole[part.number]) : read<void*>(stack + part.offset);
        if (address) toNative(passing.type, address, arguments[n]);
    }
    if (sig->ret->el == El::Void) return 0;
    const NativeType& type = callback->outside->result.type;
    u64 value[2] = {};
    if (sig->ret->cls->valueType && result) {
        if (type.size <= 16) toNative(type, value, result->value());
        else { memcpy(read<void*>(&whole[8]), result->value(), type.size); value[0] = whole[8]; }
    } else {
        toNative(type, value, &result);
    }
    // A small number is given back whole.
    if (type.way == Way::Same && sig->ret->cls->valueType) {
        const El el = sig->ret->cls->storage();
        if (el == El::I1) value[0] = u64(i64(i8(value[0])));
        if (el == El::I2) value[0] = u64(i64(i16(value[0])));
        if (el == El::I4) value[0] = u64(i64(i32(value[0])));
    }
    whole[1] = value[1];
    memcpy(&real[0], &value[0], 8);
    // Several real numbers have a register each.
    if (shape.result.how == Passed::Parts && shape.result.parts[0].where == Place::Floating) {
        for (int n = 0; n < shape.result.count; n++) memcpy(&real[n], reinterpret_cast<const u8*>(value) + shape.result.parts[n].from, memorySize(shape.result.parts[n].mem));
    }
    return value[0];
}
u64 onCallback(const Callback* callback, u64* whole, double* real, const u8* stack) { return enterCallback(callback, callback->shape, whole, real, stack); }
// x64 code brings the place for a large result as its first argument, and wants that back.
u64 onForeignCallback(const Callback* callback, u64* whole, double* real, const u8* stack) {
    whole[8] = whole[0];
    return enterCallback(callback, callback->foreign, whole, real, stack);
}

} // namespace

void* functionFor(Object* delegate) {
    const Guard guard(madeLock);
    if (void* const function = delegate->at<void*>(parts().extra); function && delegate->at<void*>(parts().impl) == madeEntry(delegate->cls(), &Made::outside, callFunction)) return function;
    const auto found = functions.find(delegate);
    if (found != functions.end()) return found->second;
    Method* const invoke = invokeOf(delegate->cls());
    const Outside* const outside = outsideOf(invoke);
    // Its arguments as the other side gives them.
    const Sig* const sig = invoke->signature();
    std::vector<Type*> types;
    const auto outer = [&](const Passing& passing, Type* type) -> Type* {
        if (passing.byref) return &known.i->type;
        switch (passing.type.way) {
            case Way::Same: return type;
            case Way::Flag4: return &known.i4->type;
            case Way::Flag2: return &known.i2->type;
            case Way::Flag1: case Way::Narrow: return &known.u1->type;
            case Way::Unsupported: help::raiseRefused(kept("Cannot marshal " + nameOf(passing.type.cls)));
            case Way::Struct: if (!passing.type.count) return type; [[fallthrough]];
            default: return &known.i->type;
        }
    };
    for (u32 n = 0; n < sig->params.count; n++) types.push_back(outer(outside->arguments[n], sig->params[n]));
    Sig* const other = newSig(sig->ret->el == El::Void && !sig->ret->byref ? sig->ret : outer(outside->result, sig->ret), types);
    auto* const callback = new Callback{permanent(delegate), invoke, outside, shapeOf(other, nullptr), foreignShape(other)};
    // Whoever has the address may call it at any time from now on.
    void* const function = callbackPiece(callback, reinterpret_cast<void*>(&onCallback), reinterpret_cast<void*>(&onForeignCallback));
    functions[delegate] = function;
    return function;
}

// ---- Calls that are put off

namespace {

Class* asyncResult() { return KNOWN("System.Runtime.Remoting.Messaging", "AsyncResult"); }

// What travels with it: the arguments, the result, the exception, the function to call at the end.
enum { ARGUMENTS, RESULT, THROWN, CALLBACK, COUNT };

Object* beginCall(Object* delegate, Array* arguments) {
    const u64 count = arguments->length - 2;
    Object** const all = arguments->items<Object*>();
    Array* const own = newArray(known.object, count);
    for (u64 n = 0; n < count; n++) store(&own->items<Object*>()[n], all[n]);
    Array* const work = newArray(known.object, COUNT);
    store(&work->items<Object*>()[ARGUMENTS], static_cast<Object*>(own));
    store(&work->items<Object*>()[CALLBACK], all[count]);
    Class* const cls = asyncResult();
    Object* const result = newObject(cls);
    store(&result->at<Object*>(CLR_FIELD(cls, "async_state")->offset), all[count + 1]);
    store(&result->at<Object*>(CLR_FIELD(cls, "async_delegate")->offset), delegate);
    store(&result->at<Object*>(CLR_FIELD(cls, "object_data")->offset), static_cast<Object*>(work));
    static Method* const queue = findMethod(KNOWN("System.Threading", "ThreadPool"), "UnsafeQueueCustomWorkItem", 2);
    u8 global = 0;
    void* given[] = {result, &global};
    invoke(queue, nullptr, given, nullptr);
    return result;
}

Object* endCall(Object* delegate, Array* arguments) {
    Object* const result = arguments->items<Object*>()[arguments->length - 1];
    Class* const cls = asyncResult();
    if (!isInstance(result, cls) || get<Object*>(result, CLR_FIELD(cls, "async_delegate")) != delegate)
        raise(makeException("System", "InvalidOperationException", "The IAsyncResult object provided does not match this delegate."));
    if (result->at<u8>(CLR_FIELD(cls, "endinvoke_called")->offset)) raise("InvalidOperationException", "Delegate EndInvoke method called more than once");
    result->at<u8>(CLR_FIELD(cls, "endinvoke_called")->offset) = 1;
    enter(result, -1);
    while (!std::atomic_ref<u8>(result->at<u8>(CLR_FIELD(cls, "completed")->offset)).load()) waitOn(result, -1);
    leave(result);
    Object** const work = static_cast<Array*>(get<Object*>(result, CLR_FIELD(cls, "object_data")))->items<Object*>();
    if (work[THROWN]) raise(work[THROWN]);
    // What the method has written to its arguments goes back to those of the same kind here.
    const Sig* const sig = invokeSig(delegate->cls());
    const Array* const own = static_cast<Array*>(work[ARGUMENTS]);
    u64 at = 0;
    for (u32 n = 0; n < sig->params.count; n++) if (sig->params[n]->byref && at + 1 < arguments->length) store(&arguments->items<Object*>()[at++], const_cast<Array*>(own)->items<Object*>()[n]);
    return work[RESULT];
}

void unboxInto(void* to, Object* object, Class* cls) {
    if (cls->nullable) return help::unboxNullable(to, object, cls);
    if (object) copyValue(to, object->value(), cls);
    else memset(to, 0, cls->valueSize());
}

} // namespace

Object* runAsync(Object* result) {
    Class* const cls = asyncResult();
    Object* const delegate = get<Object*>(result, CLR_FIELD(cls, "async_delegate"));
    Object** const work = static_cast<Array*>(get<Object*>(result, CLR_FIELD(cls, "object_data")))->items<Object*>();
    Object* thrown = nullptr;
    Object* const value = invokeBoxed(invokeOf(delegate->cls()), delegate, static_cast<Array*>(work[ARGUMENTS]), &thrown);
    store(&work[RESULT], value);
    store(&work[THROWN], thrown);
    enter(result, -1);
    std::atomic_ref<u8>(result->at<u8>(CLR_FIELD(cls, "completed")->offset)).store(1);
    Object* const handle = get<Object*>(result, CLR_FIELD(cls, "handle"));
    pulse(result, true);
    leave(result);
    if (handle) {
        static Method* const set = findMethod(KNOWN("System.Threading", "EventWaitHandle"), "Set", 0);
        invoke(set, handle, nullptr, nullptr);
    }
    if (work[CALLBACK]) {
        void* given[] = {result};
        invoke(invokeOf(work[CALLBACK]->cls()), work[CALLBACK], given, nullptr);
    }
    return value;
}

void Importer::importAsync(Level& own) {
    Method* const method = own.method;
    Sig* const sig = method->signature();
    const u32 count = sig->params.count;
    Class* const objects = arrayOf(known.object);
    needTable(objects);
    Ins* const array = helper(help::makeArray, K::I64, {symbol(SymKind::ClassPtr, objects), number(K::I64, count)});
    array->flags |= NOT_NULL;
    for (u32 n = 0; n < count; n++) {
        Type* const type = sig->params[n];
        Value value = argument(*this, own, n + 1);
        if (type->byref) {
            if (method->special == Special::DelegateEnd) continue;
            value = loadValue(&type->cls->type, value.ins, 0, nullptr, MAY_BE_NULL);
        }
        Ins* const object = type->cls->valueType ? helper(box, K::I64, {symbol(SymKind::ClassPtr, type->cls), addressOf(value)}) : value.ins;
        storeValue(&known.object->type, array, ARRAY_DATA + n * 8, {object, &known.object->type}, nullptr, 0);
    }
    Ins* const self = own.arguments[0].value.ins;
    if (method->special == Special::DelegateBegin) return push(helper(beginCall, K::I64, {self, array}), sig->ret);
    Ins* const result = helper(endCall, K::I64, {self, array});
    u32 at = 0;
    for (u32 n = 0; n < count; n++) {
        Type* const type = sig->params[n];
        if (!type->byref) continue;
        Ins* const object = load(M::I64, array, ARRAY_DATA + at++ * 8, nullptr, 0);
        if (type->cls->valueType) helper(unboxInto, K::None, {own.arguments[n + 1].value.ins, object, symbol(SymKind::ClassPtr, type->cls)});
        else storeValue(&type->cls->type, own.arguments[n + 1].value.ins, 0, {object, &type->cls->type}, nullptr, MAY_BE_NULL);
    }
    if (sig->ret->el == El::Void) return;
    if (!sig->ret->cls->valueType) return push(result, sig->ret);
    Slot* const slot = temporary(sig->ret);
    helper(unboxInto, K::None, {slotAddress(slot), result, symbol(SymKind::ClassPtr, sig->ret->cls)});
    push(loadValue(sig->ret, slotAddress(slot), 0, nullptr, 0));
}

} // namespace clr
