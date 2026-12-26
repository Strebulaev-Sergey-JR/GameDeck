// What the player calls. Names and meaning are those of the engine it expects; everything behind
// them is ours. Pointers it holds are the engine's own structures, which it never looks into,
// except for the few places it asks about by number.
#include <cstdarg>
#include <cstdio>

#include "check.h"
#include "code.h"
#include "files.h"
#include "icalls.h"
#include "marshal.h"
#include "program.h"
#include "reflection.h"
#include "store.h"
#include "threads.h"

namespace clr {

namespace {

int (*printer)(const char* pattern, va_list arguments);

// Texts the player gives back with mono_unity_g_free.
char* give(const std::string& text) {
    char* const out = static_cast<char*>(sys::allocateNative(text.size() + 1));
    memcpy(out, text.c_str(), text.size() + 1);
    return out;
}

// Some of the engine's functions are asked for things that may not exist.
struct Failure { u16 code; u16 flags; const char* text; void* rest[11]; };
constexpr u16 TYPE_LOAD = 3;
template <class T> T* checked(T* found, Failure* error) {
    if (error) { error->code = found ? 0 : TYPE_LOAD; error->flags = 0; error->text = found ? nullptr : kept(missing()); }
    return found;
}

// Walks along a list with the place kept by the player.
template <class T> T* next(void** iterator, const Span<T>& all) {
    const u64 at = u64(uintptr_t(*iterator));
    if (at >= all.count) return nullptr;
    *iterator = reinterpret_cast<void*>(uintptr_t(at + 1));
    return &all[at];
}

bool rowExists(Image* image, u32 token) { return token & 0xFFFFFF && token >> 24 < 64 && (token & 0xFFFFFF) <= image->rows[token >> 24]; }

struct Domain { i32 id; } root{1}, child{2};
Domain* current = &root;
std::vector<std::string> fallbackFolders;
bool legacyPolicy;
i64 slice = 3000000;
int gcMode = 1;

} // namespace

bool threadsMayFail() { return legacyPolicy; }

} // namespace clr

using namespace clr;

#ifdef _WIN32
#define API extern "C"
#else
#define API extern "C" __attribute__((visibility("default")))
#endif

// ---- Before it begins

API void mono_set_dirs(const char* library, const char* settings) {
    if (library && *library) fallbackFolders.push_back(library);
    if (settings && *settings) settingsFolder = settings;
}
API void mono_set_assemblies_path_null_separated(const char* paths) {
    searchFolders.clear();
    for (const char* at = paths; at && *at; at += strlen(at) + 1) searchFolders.push_back(at);
}
API void mono_config_parse(const char*) {}
API void mono_set_defaults(int, u32) {}
API void mono_jit_parse_options(int, char**) {}
API int mono_parse_default_optimizations(const char*) { return 0; }
API void mono_set_crash_chaining(i32) {}
API void mono_set_signal_chaining(i32) {}
API void mono_verifier_set_mode(int) {}
API void mono_trace_set_level_string(const char*) {}
API void mono_trace_set_mask_string(const char*) {}
API void mono_trace_set_log_handler(void*, void*) {}
API void mono_unity_set_embeddinghostname(const char*) {}
API void mono_unity_set_data_dir(const char*) {}
API void mono_unity_install_memory_callbacks(void*) {}
API void mono_unity_install_unitytls_interface(const void* functions) { unityTls = functions; }
API void mono_unity_set_vprintf_func(int (*function)(const char*, va_list)) {
    printer = function;
    noteSink = [](const char* text) {
#ifdef _WIN32
        u64 all[] = {u64(uintptr_t(text))};
        printer("%s\n", reinterpret_cast<va_list>(all));
#else
        fprintf(stderr, "%s\n", text);
#endif
    };
}
API void mono_unity_runtime_set_main_args(int count, const char** all) { setCommandLine(std::vector<std::string>(all, all + count)); }
API void mono_unity_domain_set_config(Domain*, const char* folder, const char* file) {
    std::string at = folder ? folder : "", name = file ? file : "";
    if (!at.empty() && at.back() != '/' && at.back() != '\\') at += sys::WINDOWS ? '\\' : '/';
    if (const size_t slash = name.find_last_of("/\\"); slash != std::string::npos) name = name.substr(slash + 1);
    if (name.size() > 7 && name.compare(name.size() - 7, 7, ".config") == 0) name.resize(name.size() - 7);
    setProgram(at, name);
}
API void mono_runtime_unhandled_exception_policy_set(int policy) { legacyPolicy = policy == 0; }
API void mono_set_find_plugin_callback(void* (*find)(const char*)) { findPlugin = find; }
API void* mono_dl_fallback_register(void* load, void* symbol, void* close, void* data) { return addLibraries(load, symbol, close, data); }
API void mono_dl_fallback_unregister(void* all) { removeLibraries(all); }
API void mono_dllmap_insert(Image*, const char* library, const char* function, const char* realLibrary, const char* realFunction) {
    // With a function in it, it would be about that one alone. Nobody has asked for that.
    if (!function || !realFunction || same(function, realFunction)) renameLibrary(library, realLibrary);
}
API void mono_add_internal_call(const char* name, const void* function) { addInternalCall(name, function); }

API Domain* mono_jit_init_version(const char*, const char*) {
    addAllInternals();
    for (const std::string& folder : fallbackFolders) for (const char* const part : {"", "/mono/4.5", "/mono/unityjit", "/mono/unityjit-win32", "/mono/unity"}) searchFolders.push_back(folder + part);
    std::string library;
    for (const std::string& folder : searchFolders) if (library.empty() && sys::exists((folder + "/mscorlib.dll").c_str())) library = folder;
    if (library.empty()) return nullptr;
    // What was compiled for this game before it started.
    openStore();
    // It goes first from now on, so that the rest of the class library comes from the same place.
    const std::vector<std::string> before = std::move(searchFolders);
    searchFolders.clear();
    start(library.c_str());
    for (const std::string& folder : before) if (folder != library) searchFolders.push_back(folder);
    return &root;
}

// Not one of Mono's: what the app calls before the first start of a game.
API i32 clr_prepare(const char* managed, const char* player, const char* folder) { return prepareGame(managed, player, folder); }

// ---- The domain. There is only one, whatever the player calls it.

API Domain* mono_get_root_domain() { return started() ? &root : nullptr; }
API Domain* mono_domain_get() { return started() ? current : nullptr; }
API Domain* mono_domain_create_appdomain(char* name, char*) {
    if (name) setProgram(programFolder(), name);
    return &child;
}
API i32 mono_domain_set(Domain* domain, i32) { current = domain; return 1; }
API i32 mono_domain_get_id(Domain* domain) { return domain->id; }
API void mono_domain_unload(Domain*) { current = &root; }
API i32 mono_domain_finalize(Domain*, u32) { collect(true); waitForFinalizers(); return 1; }
API void mono_thread_push_appdomain_ref(Domain*) {}
API void mono_thread_pop_appdomain_ref() {}

// ---- Its end

API i32 mono_runtime_is_shutting_down() { return shuttingDown; }
API void mono_runtime_set_shutting_down() { shuttingDown = true; }
API void mono_threads_set_shutting_down() { shuttingDown = true; }
API void mono_thread_suspend_all_other_threads() { stopForGood(); }
API void mono_thread_pool_cleanup() {}
static void endIt() {
    static bool told;
    if (told || !started()) return;
    told = true;
    tellDomain("ProcessExit", nullptr);
    shuttingDown = true;
    setCollecting(false);
    // The player ends the program next, and nobody may be about to stop a thread then.
    collectNoMore();
}
API void mono_runtime_cleanup(Domain*) { endIt(); }
API void mono_unity_jit_cleanup(Domain*) { endIt(); }

// ---- Assemblies and their files

namespace {
enum { IMAGE_OK, IMAGE_NOT_FOUND, IMAGE_MISSING_REFERENCE, IMAGE_INVALID };
Assembly* openAssembly(const char* path, i32* status) {
    std::string why;
    Assembly* const assembly = loadAssembly(path, &why);
    if (status) *status = assembly ? IMAGE_OK : sys::exists(path) ? IMAGE_INVALID : IMAGE_NOT_FOUND;
    if (!assembly) note("%s cannot be loaded: %s", path, why.c_str());
    return assembly;
}
Image* openData(const char* data, u32 size, bool copy, i32* status, const char* name) {
    std::string why;
    Image* const image = data && size ? openImage(reinterpret_cast<const u8*>(data), size, copy, name ? name : "", &why) : nullptr;
    if (status) *status = image ? IMAGE_OK : IMAGE_INVALID;
    return image;
}
struct Table_ { Image* image; Table table; };
}
API Image* mono_image_open_from_data_full(char* data, u32 size, i32 copy, i32* status, i32) { return openData(data, size, copy, status, nullptr); }
API Image* mono_image_open_from_data_with_name(char* data, u32 size, i32 copy, i32* status, i32, const char* name) { return openData(data, size, copy, status, name); }
API void mono_image_close(Image*) {}     // what was loaded stays
API const char* mono_image_strerror(int status) { return status == IMAGE_OK ? "success" : status == IMAGE_NOT_FOUND ? "the file is not there" : status == IMAGE_MISSING_REFERENCE ? "an assembly it needs is not there" : "the file is not an assembly"; }
API Assembly* mono_image_get_assembly(Image* image) { return image->assembly; }
API const char* mono_image_get_filename(Image* image) { return image->path.c_str(); }
API const char* mono_image_get_name(Image* image) { return image->name.c_str(); }
API Image* mono_image_loaded(const char* name) {
    for (Assembly* const assembly : assemblies) if (assembly->name.name == name || assembly->image->path == name) return assembly->image;
    return nullptr;
}
API const Table_* mono_image_get_table_info(Image* image, int table) {
    if (table < 0 || table >= 64) return nullptr;
    static std::mutex lock;
    static std::unordered_map<u64, Table_*> all;
    const std::lock_guard guard(lock);
    Table_*& known = all[mix(image, u64(table))];
    if (!known) known = new Table_{image, Table(table)};
    return known;
}
API int mono_image_get_table_rows(Image* image, int table) { return table >= 0 && table < 64 ? int(image->rows[table]) : 0; }
API void mono_metadata_decode_row(const Table_* table, int row, u32* out, int count) {
    for (int n = 0; n < count && n < table->image->columnCount[table->table]; n++) out[n] = table->image->get(table->table, u32(row) + 1, n);
}

API Assembly* mono_assembly_load_from_full(Image* image, const char*, i32* status, i32) {
    Assembly* const assembly = loadAssembly(image);
    if (status) *status = assembly ? IMAGE_OK : IMAGE_INVALID;
    return assembly;
}
API Assembly* mono_assembly_load_from(Image* image, const char* name, i32* status) { return mono_assembly_load_from_full(image, name, status, 0); }
API Assembly* mono_assembly_open(const char* path, i32* status) { return openAssembly(path, status); }
API Assembly* mono_domain_assembly_open(Domain*, const char* path) { return openAssembly(path, nullptr); }
API void mono_assembly_close(Assembly*) {}
API Image* mono_assembly_get_image(Assembly* assembly) { return assembly->image; }
API Object* mono_assembly_get_object(Domain*, Assembly* assembly) { return assemblyObject(assembly); }
API void mono_assembly_foreach(void (*each)(void*, void*), void* data) {
    std::vector<Assembly*> all;
    { const Guard guard(typeLock); all = assemblies; }
    for (Assembly* const assembly : all) each(assembly, data);
}
API Assembly* mono_assembly_loaded(NativeName* name) { return loadedAssembly(name->name); }
API i32 mono_assembly_name_parse(const char* text, NativeName* out) {
    AssemblyName name;
    if (!parseAssemblyName(text, name)) return 0;
    fillName(out, name, nullptr);
    return 1;
}
API i32 mono_assembly_fill_assembly_name(Image* image, NativeName* out) {
    if (!image->assembly) return 0;
    fillName(out, image->assembly->name, keyOf(image));
    return 1;
}
API void mono_assembly_name_free(NativeName* name) { freeName(name, false); }
API char* mono_stringify_assembly_name(NativeName* name) {
    AssemblyName all;
    all.name = name->name ? name->name : "";
    all.culture = name->culture ? name->culture : "";
    for (int n = 0; n < 4; n++) all.version[n] = name->version[n];
    all.hasToken = name->token[0];
    for (int n = 0; n < 8 && all.hasToken; n++) { u32 value = 0; sscanf(name->token + n * 2, "%2x", &value); all.token[n] = u8(value); }
    return give(all.full());
}

// ---- Classes

API Image* mono_get_corlib() { return known.corlib->image; }
API Class* mono_get_object_class() { return known.object; }
API Class* mono_get_string_class() { return known.string; }
API Class* mono_get_array_class() { return known.array; }
API Class* mono_get_enum_class() { return known.enumeration; }
API Class* mono_get_exception_class() { return known.exception; }
API Class* mono_get_boolean_class() { return known.boolean; }
API Class* mono_get_byte_class() { return known.u1; }
API Class* mono_get_char_class() { return known.character; }
API Class* mono_get_int16_class() { return known.i2; }
API Class* mono_get_int32_class() { return known.i4; }
API Class* mono_get_int64_class() { return known.i8; }
API Class* mono_get_single_class() { return known.r4; }
API Class* mono_get_double_class() { return known.r8; }

namespace {
Class* named(Image* image, const char* space, const char* name, bool ignoreCase) {
    // An inner class is told behind the outer one.
    const char* const slash = strchr(name, '/');
    if (!slash) return findClass(image, space, name, ignoreCase);
    Class* cls = findClass(image, space, std::string(name, slash).c_str(), ignoreCase);
    for (const char* at = slash; cls && at; ) {
        const char* const from = at + 1;
        at = strchr(from, '/');
        cls = findNested(cls, (at ? std::string(from, at) : std::string(from)).c_str(), ignoreCase);
    }
    return cls;
}
Class* byToken(Image* image, u32 token) { return rowExists(image, token) ? classFromToken(image, token) : nullptr; }
}
API Class* mono_class_from_name(Image* image, const char* space, const char* name) { return named(image, space, name, false); }
API Class* mono_class_from_name_case(Image* image, const char* space, const char* name) { return named(image, space, name, true); }
API Class* mono_class_get(Image* image, u32 token) { return byToken(image, token); }
API Class* mono_unity_class_get(Image* image, u32 token) { return byToken(image, token); }
API Class* mono_unity_class_get_checked(Image* image, u32 token, Failure* error) { return checked(byToken(image, token), error); }
API Class* mono_class_from_mono_type(Type* type) { return type->cls; }
API Class* mono_type_get_class(Type* type) { return type->cls; }
API Class* mono_array_class_get(Class* element, u32 rank) { return rank == 1 ? arrayOf(element) : arrayOf(element, rank); }
API i32 mono_class_array_element_size(Class* cls) { return isReference(&cls->type) ? 8 : needLayout(cls) ? i32(cls->valueSize()) : 0; }
API i32 mono_array_element_size(Class* array) { return mono_class_array_element_size(array->element); }
API Type* mono_class_enum_basetype(Class* cls) { return cls->enumType ? &enumBase(cls)->type : nullptr; }
API Type* mono_class_get_type(Class* cls) { return &cls->type; }
API Type* mono_class_get_byref_type(Class* cls) { return &cls->byref; }
API Class* mono_class_get_element_class(Class* cls) { return cls->enumType ? enumBase(cls) : cls->element ? cls->element : cls; }
API u32 mono_class_get_flags(Class* cls) { return cls->flags; }
API Image* mono_class_get_image(Class* cls) { return cls->image; }
API const char* mono_class_get_name(Class* cls) { return cls->isArray() ? kept(nameOf(cls, false)) : cls->name; }
API const char* mono_class_get_namespace(Class* cls) { return cls->isArray() ? mono_class_get_namespace(cls->element) : cls->space; }
API Class* mono_class_get_nesting_type(Class* cls) { return cls->outer; }
API Class* mono_class_get_parent(Class* cls) { return cls->parent; }
API int mono_class_get_rank(Class* cls) { return cls->type.el == El::SzArray ? 1 : cls->rank; }
API u32 mono_class_get_type_token(Class* cls) { return cls->token; }
API i32 mono_class_instance_size(Class* cls) { return needLayout(cls) ? i32(cls->size) : 0; }
API i32 mono_class_is_enum(Class* cls) { return cls->enumType; }
API i32 mono_class_is_valuetype(Class* cls) { return cls->valueType; }
API i32 mono_class_is_generic(Class* cls) { return cls->isGenericDefinition(); }
API i32 mono_class_is_inflated(Class* cls) { return cls->definition != nullptr; }
API i32 mono_class_is_blittable(Class* cls) { return needLayout(cls) && cls->blittable; }
API i32 mono_class_is_subclass_of(Class* cls, Class* of, i32 interfaces) {
    return cls == of || of == known.object || (of->isInterface() ? interfaces && implements(cls, of) : !cls->isInterface() && subclassOf(cls, of));
}
API void* mono_class_get_userdata(Class* cls) { return cls->userData; }
API void mono_class_set_userdata(Class* cls, void* data) { cls->userData = data; }
API int mono_class_get_userdata_offset() { return int(offsetof(Class, userData)); }
API VTable* mono_class_vtable(Domain*, Class* cls) { return needTable(cls) && needLayout(cls) ? tableOf(cls) : nullptr; }
API i32 mono_unity_class_is_interface(Class* cls) { return cls->isInterface(); }
API i32 mono_unity_class_is_abstract(Class* cls) { return (cls->flags & flag::ABSTRACT_TYPE) != 0; }
API i32 mono_unity_class_is_open_constructed_type(Class* cls) { return cls->open; }
API i32 mono_unity_class_is_inited(Class* cls) { return cls->hasTable; }
API i32 mono_unity_class_has_failure(const Class* cls) { return cls->failure != nullptr; }
API u32 mono_unity_class_get_data_size(Class* cls) { return needLayout(cls) ? cls->staticSize : 0; }
API Class* mono_unity_class_get_generic_type_definition(Class* cls) { return cls->definition; }
API VTable* mono_unity_class_try_get_vtable(Domain*, Class* cls) { return cls->table.load(std::memory_order_acquire); }
API void* mono_unity_vtable_get_static_field_data(VTable* table) { return table->cls->staticSize ? staticsOf(table->cls) : nullptr; }
API void mono_unity_class_for_each(void (*each)(void*, void*), void* data) {
    struct Both { void (*each)(void*, void*); void* data; } both{each, data};
    forEachClass([](Class* cls, void* to) { if (cls->table.load()) static_cast<Both*>(to)->each(cls, static_cast<Both*>(to)->data); }, &both);
}

API Class* mono_class_get_interfaces(Class* cls, void** iterator) {
    if (!needFields(cls)) return nullptr;
    Class** const one = next(iterator, cls->declared);
    return one ? *one : nullptr;
}
API Class* mono_class_get_nested_types(Class* cls, void** iterator) {
    Class* const from = cls->definition ? cls->definition : cls;
    if (from->token >> 24 != TYPE_DEF) return nullptr;
    const std::vector<u32>& outer = from->image->nestedIn;
    for (u64 row = u64(uintptr_t(*iterator)) + 1; row < outer.size(); row++) {
        if (outer[row] != (from->token & 0xFFFFFF)) continue;
        *iterator = reinterpret_cast<void*>(uintptr_t(row));
        return classFromDefinition(from->image, u32(row));
    }
    return nullptr;
}
API Field* mono_class_get_fields(Class* cls, void** iterator) { return needLayout(cls) || needFields(cls) ? next(iterator, cls->fields) : nullptr; }
API Method* mono_class_get_methods(Class* cls, void** iterator) {
    if (!needMethods(cls)) return nullptr;
    Method** const one = next(iterator, cls->methods);
    return one ? *one : nullptr;
}
API Property* mono_class_get_properties(Class* cls, void** iterator) { needProperties(cls); return next(iterator, cls->properties); }
API Event* mono_class_get_events(Class* cls, void** iterator) { needEvents(cls); return next(iterator, cls->events); }
API Field* mono_class_get_field_from_name(Class* cls, const char* name) {
    Field* const field = findField(cls, name);
    if (field) needLayout(field->parent);
    return field;
}
API Method* mono_class_get_method_from_name(Class* cls, const char* name, int count) { return findMethod(cls, name, count); }
API Property* mono_class_get_property_from_name(Class* cls, const char* name) {
    for (; cls; cls = cls->parent) {
        needProperties(cls);
        for (Property& one : cls->properties) if (same(one.name, name)) return &one;
    }
    return nullptr;
}

// ---- Types

API int mono_type_get_type(Type* type) {
    const Class* const cls = type->cls;
    if (cls->definition) return int(El::Inst);
    return int(type->el);
}
API char* mono_type_get_name_full(Type* type, int format) { return give(typeName(type, Naming(format))); }
API char* mono_type_get_name(Type* type) { return mono_type_get_name_full(type, 0); }
API void mono_unity_type_get_name_full_chunked(Type* type, void (*each)(void*, void*), void* data) {
    std::string name = typeName(type, Naming::Qualified);
    each(name.data(), data);
}
API Object* mono_type_get_object(Domain*, Type* type) { return typeObject(type); }
API i32 mono_type_is_byref(Type* type) { return type->byref; }
API i32 mono_unity_type_is_pointer_type(Type* type) { return type->el == El::Ptr; }
// A type here does not know which field it was asked of.
API i32 mono_unity_type_is_static(Type*) { return 0; }
API i32 mono_metadata_type_equal(Type* a, Type* b) { return sameType(a, b); }
API i32 mono_metadata_signature_equal(Sig* a, Sig* b) { return sameSignature(a, b); }

// ---- Members

API u32 mono_field_get_flags(Field* field) { return field->flags; }
API const char* mono_field_get_name(Field* field) { return field->name; }
API Object* mono_field_get_object(Domain*, Class* cls, Field* field) { return fieldObject(field, cls); }
API u32 mono_field_get_offset(Field* field) { needLayout(field->parent); return field->offset; }
API Class* mono_field_get_parent(Field* field) { return field->parent; }
API Type* mono_field_get_type(Field* field) { return field->type; }
API i32 mono_unity_class_field_is_literal(Field* field) { return field->isLiteral(); }
namespace {
u8* placeOf(Object* object, Field* field) {
    needLayout(field->parent);
    if (!field->isStatic()) return reinterpret_cast<u8*>(object) + field->offset;
    return field->perThread ? self()->statics + field->offset : staticsOf(field->parent) + field->offset;
}
void readField(const u8* from, Field* field, void* out) {
    const Class* const cls = field->type->cls;
    memcpy(out, from, isReference(field->type) || field->type->byref || !cls->valueType ? 8 : cls->valueSize());
}
}
API void mono_field_get_value(Object* object, Field* field, void* out) { readField(placeOf(object, field), field, out); }
API void mono_field_static_get_value(VTable*, Field* field, void* out) {
    if (field->isLiteral()) {
        Object* const value = constantOf(field->parent->image, field->token, field->type);
        if (field->type->cls->valueType && value) memcpy(out, value->value(), field->type->cls->valueSize());
        else *static_cast<Object**>(out) = value;
        return;
    }
    readField(placeOf(nullptr, field), field, out);
}
API void mono_field_set_value(Object* object, Field* field, void* value) {
    u8* const to = placeOf(object, field);
    if (isReference(field->type)) store(reinterpret_cast<Object**>(to), static_cast<Object*>(value));
    else if (!field->type->cls->valueType) *reinterpret_cast<void**>(to) = value;
    else copyValue(to, value, field->type->cls);
}
API Field* mono_field_from_token(Image* image, u32 token, Class** cls, const Context* context) {
    Field* const field = rowExists(image, token) ? fieldFromToken(image, token, context ? *context : Context{}) : nullptr;
    if (field && cls) *cls = field->parent;
    return field;
}
API Field* mono_unity_field_from_token_checked(Image* image, u32 token, Class** cls, const Context* context, Failure* error) { return checked(mono_field_from_token(image, token, cls, context), error); }

API Method* mono_property_get_get_method(Property* property) { return property->get; }
API Method* mono_property_get_set_method(Property* property) { return property->set; }
API const char* mono_event_get_name(Event* event) { return event->name; }
API Method* mono_event_get_add_method(Event* event) { return event->add; }
API Method* mono_event_get_remove_method(Event* event) { return event->remove; }
API Method* mono_event_get_raise_method(Event* event) { return event->raise; }

API Method* mono_get_method(Image* image, u32 token, Class* cls) { return rowExists(image, token) ? methodFromToken(image, token, cls ? contextOf(cls) : Context{}) : nullptr; }
API Method* mono_unity_get_method_checked(Image* image, u32 token, Class* cls, const Context* context, Failure* error) {
    return checked(rowExists(image, token) ? methodFromToken(image, token, context ? *context : cls ? contextOf(cls) : Context{}) : nullptr, error);
}
API char* mono_method_full_name(Method* method, i32 signature) { return give(nameOf(method) + (signature ? " (" + parametersOf(method->signature()) + ")" : "")); }
API Class* mono_method_get_class(Method* method) { return method->cls; }
API const char* mono_method_get_name(Method* method) { return method->name; }
API Object* mono_method_get_object(Domain*, Method* method, Class* asked) { return methodObject(method, asked); }
API Sig* mono_method_signature(Method* method) { return method->signature(); }
API Sig* mono_method_signature_checked_slow(Method* method, Failure* error) { return checked(method->signature(), error); }
API u32 mono_signature_get_param_count(Sig* sig) { return sig->params.count; }
API Type* mono_signature_get_params(Sig* sig, void** iterator) {
    Type** const one = next(iterator, sig->params);
    return one ? *one : nullptr;
}
API Type* mono_signature_get_return_type(Sig* sig) { return sig->ret; }
API i32 mono_signature_is_instance(Sig* sig) { return sig->hasThis; }

// ---- Attributes

namespace { struct Attributes { Attributed of; }; }
static Attributes* attributesFrom(Image* image, u32 token) {
    u32 first = 0, last = 0;
    if (!image || !token) return nullptr;
    clr::attributesOf(image, token, first, last);
    return first < last ? new Attributes{{image, token}} : nullptr;
}
API Attributes* mono_custom_attrs_from_assembly(Assembly* assembly) { return attributesFrom(assembly->image, ASSEMBLY << 24 | 1); }
API Attributes* mono_custom_attrs_from_class(Class* cls) { return attributesFrom(cls->image, cls->definition ? cls->definition->token : cls->token); }
API Attributes* mono_custom_attrs_from_field(Class*, Field* field) { return attributesFrom(field->parent->image, field->token); }
API Attributes* mono_custom_attrs_from_method(Method* method) { return attributesFrom(method->cls->image, tokenOf(method)); }
API Attributes* mono_custom_attrs_from_property(Class*, Property* property) { return attributesFrom(property->parent->image, property->token); }
API void mono_custom_attrs_free(Attributes* all) { delete all; }
API i32 mono_custom_attrs_has_attr(Attributes* all, Class* wanted) { return isDefined(all->of, wanted); }
API Array* mono_custom_attrs_construct(Attributes* all) { return clr::attributesOf(all->of, nullptr); }
API Array* mono_unity_custom_attrs_construct(Attributes* all, Failure* error) { return checked(clr::attributesOf(all->of, nullptr), error); }
API Object* mono_custom_attrs_get_attr(Attributes* all, Class* wanted) {
    Array* const found = clr::attributesOf(all->of, wanted);
    return found && found->length ? found->items<Object*>()[0] : nullptr;
}
API Class* mono_custom_attrs_get_attrs(Attributes* all, void** iterator) {
    u32 first, last;
    clr::attributesOf(all->of.image, all->of.token, first, last);
    for (u64 at = u64(uintptr_t(*iterator)); first + at < last;) {
        Class* const cls = attributeClass(all->of.image, u32(first + at++));
        *iterator = reinterpret_cast<void*>(uintptr_t(at));
        if (cls) return cls;
    }
    return nullptr;
}
API Array* mono_reflection_get_custom_attrs_by_type(Object* provider, Class* wanted, Failure* error) { return checked(clr::attributesOf(attributedBy(provider), wanted), error); }

// ---- Objects

API Class* mono_object_get_class(Object* object) { return object->cls(); }
API u32 mono_object_get_size(Object* object) { return objectSize(object); }
API Object* mono_object_new(Domain*, Class* cls) { return newObject(cls); }
API void* mono_object_unbox(Object* object) { return object->value(); }
API Object* mono_object_isinst(Object* object, Class* cls) { return object ? isInstance(object, cls) : nullptr; }
API Method* mono_object_get_virtual_method(Object* object, Method* method) { return virtualTarget(object->cls(), method); }
API Object* mono_value_box(Domain*, Class* cls, void* value) { return box(cls, value); }
API Array* mono_array_new(Domain*, Class* element, uintptr_t length) { return newArray(element, length); }
API char* mono_array_addr_with_size(Array* array, int size, uintptr_t at) { return reinterpret_cast<char*>(array->data) + size_t(size) * at; }
API Array* mono_unity_array_new_2d(Domain*, Class* element, size_t a, size_t b) { const u32 lengths[] = {u32(a), u32(b)}; return newArray(arrayOf(element, 2), lengths, nullptr); }
API Array* mono_unity_array_new_3d(Domain*, Class* element, size_t a, size_t b, size_t c) { const u32 lengths[] = {u32(a), u32(b), u32(c)}; return newArray(arrayOf(element, 3), lengths, nullptr); }
API String* mono_string_new_len(Domain*, const char* text, u32 length) { return newString(std::string_view(text, length)); }
API String* mono_string_new_wrapper(const char* text) { return text ? newString(std::string_view(text)) : nullptr; }
API String* mono_string_new_utf16(Domain*, const char16* text, i32 length) { return newString(text, size_t(length)); }
API String* mono_string_from_utf16(const char16* text) {
    if (!text) return nullptr;
    size_t length = 0;
    while (text[length]) length++;
    return newString(text, length);
}
API String* mono_unity_string_empty_wrapper() { return *reinterpret_cast<String**>(staticsOf(known.string) + CLR_FIELD(known.string, "Empty")->offset); }

API u32 mono_unity_object_header_size() { return sizeof(Object); }
API u32 mono_unity_array_object_header_size() { return ARRAY_DATA; }
API u32 mono_unity_offset_of_array_length_in_array_object_header() { return ARRAY_LENGTH; }
API u32 mono_unity_offset_of_array_bounds_in_array_object_header() { return ARRAY_BOUNDS; }
API u32 mono_unity_allocation_granularity() { return 16; }

// ---- Calls and exceptions

API Object* mono_runtime_invoke(Method* method, void* self, void** arguments, Object** thrown) {
    if (thrown) *thrown = nullptr;
    return invoke(method, self, arguments, thrown);
}
API void mono_raise_exception(Object* exception) { raise(exception); }
API Object* mono_get_exception_argument_null(const char* name) {
    Object* const exception = makeException("System", "ArgumentNullException");
    if (name) store(&exception->at<Object*>(CLR_FIELD(exception->cls(), "m_paramName")->offset), static_cast<Object*>(newString(name)));
    return exception;
}
API Object* mono_exception_from_name_msg(Image* image, const char* space, const char* name, const char* message) {
    Class* const cls = findClass(image, space, name);
    return makeException(cls ? cls : known.exception, message);
}
API Object* mono_exception_from_name_two_strings(Image* image, const char* space, const char* name, String* a, String* b) {
    Class* const cls = findClass(image, space, name);
    if (!cls) return makeException(known.exception);
    Object* const exception = newObject(cls);
    void* given[] = {a, b};
    Object* thrown = nullptr;
    Method* const two = constructorOf(cls, {known.string, known.string});
    if (Method* const make = b && two ? two : constructorOf(cls, {known.string})) invoke(make, exception, given, &thrown);
    return exception;
}
API void mono_error_init(Failure* error) { *error = {}; }
API void mono_error_cleanup(Failure* error) { *error = {}; }
API i32 mono_error_ok(Failure* error) { return !error->code; }
API u16 mono_error_get_error_code(Failure* error) { return error->code; }
API const char* mono_error_get_message(Failure* error) { return error->code ? error->text : nullptr; }
API Object* mono_unity_error_convert_to_exception(Failure* error) {
    if (!error->code) return nullptr;
    Object* const exception = makeException("System", "TypeLoadException", error->text);
    *error = {};
    return exception;
}
API Object* mono_unity_loader_get_last_error_and_error_prepare_exception() { return nullptr; }

// ---- Threads

API Object* mono_thread_attach(Domain*) { attach(); return currentThread(); }
API Object* mono_thread_current() { attach(); return currentThread(); }
API void mono_thread_detach(Object*) { if (self()) detach(self()); }
API void mono_thread_exit() { if (self()) detach(self()); sys::endThread(); }
API void mono_thread_set_main(Object*) {}
API i32 mono_thread_has_sufficient_execution_stack() {
    const u8* const here = static_cast<const u8*>(__builtin_frame_address(0));
    return !self() || here - self()->low > 128 << 10;
}

// ---- What runs, for whoever wants to tell

using Walker = i32 (*)(Method* method, i32 native, i32 il, i32 managed, void* data);
static void walkFor(Walker each, void* data, bool lines) {
    if (!self()) return;
    eachFrame([&](const Frame& frame) {
        if (frame.code->wrapper) return true;
        return !each(frame.method, i32(frame.pc - u64(uintptr_t(frame.code->start))), lines ? lineAt(frame.code, frame.pc - 4) : -1, 1, data);
    });
}
API void mono_stack_walk(Walker each, void* data) { walkFor(each, data, true); }
API void mono_stack_walk_no_il(Walker each, void* data) { walkFor(each, data, false); }
API Method* mono_method_get_last_managed() { return self() ? callerOf(0) : nullptr; }
API const Code* mono_jit_info_table_find(Domain*, void* address) { return started() ? findCode(u64(uintptr_t(address))) : nullptr; }
API void* mono_jit_info_get_code_start(const Code* code) { return code->start; }
API int mono_jit_info_get_code_size(const Code* code) { return int(code->size); }
API char* mono_pmip(void* address) {
    const Code* const code = started() ? findCode(u64(uintptr_t(address))) : nullptr;
    return code ? give(" " + nameOf(code->method, true)) : nullptr;
}
struct CallstackOptions { const char* prefix; int count; const void* filters; };
API int mono_unity_managed_callstack(unsigned char* buffer, int size, const CallstackOptions*) {
    std::string all;
    if (self()) eachFrame([&](const Frame& frame) {
        if (!frame.code->wrapper) all += nameOf(frame.method, true) + "\n";
        return all.size() < size_t(size);
    });
    const int length = std::min(int(all.size()), size - 1);
    memcpy(buffer, all.data(), size_t(length));
    return length;
}
API void mono_unity_g_free(void* at) { sys::freeNative(at); }
API void* mono_unity_lock_dynamic_function_access_tables64(u32) { return nullptr; }
API void mono_unity_unlock_dynamic_function_access_tables64() {}

// Nobody debugs a game here, and what is measured is measured from outside.
API i32 mono_is_debugger_attached() { return 0; }
API void mono_debug_init(int) {}
API void mono_debug_open_image_from_memory(Image*, const u8*, int) {}
API void* mono_debug_find_method(Method*, Domain*) { return nullptr; }
API void mono_debug_free_method_jit_info(void*) {}
API void* mono_debug_lookup_source_location(Method*, u32, Domain*) { return nullptr; }
API void* mono_debug_lookup_source_location_by_il(Method*, u32, Domain*) { return nullptr; }
API void mono_debug_free_source_location(void*) {}
API void* mono_profiler_create(void* profiler) { return profiler; }
API void mono_profiler_load(const char*) {}
API void mono_profiler_install(void*, void*) {}
API void mono_profiler_install_gc(void*, void*) {}
API void mono_profiler_set_events(int) {}
API i32 mono_profiler_enable_coverage() { return 0; }
API void mono_profiler_set_coverage_filter_callback(void*, void*) {}
API i32 mono_profiler_get_coverage_data(void*, Method*, void*) { return 0; }
API i32 mono_profiler_get_all_coverage_data(void*, void*) { return 0; }
API i32 mono_profiler_reset_coverage(Method*) { return 0; }
API void mono_profiler_reset_all_coverage() {}

// ---- Memory

API void mono_gc_collect(int) { if (gcMode) collect(true); }
API int mono_gc_max_generation() { return 0; }
API i64 mono_gc_get_used_size() { return i64(usedBytes()); }
API i64 mono_gc_get_heap_size() { return i64(heapBytes()); }
API void mono_gc_set_incremental(u8 on) { setIncremental(on); }
API u8 mono_gc_is_incremental() { return isIncremental(); }
API i64 mono_gc_get_max_time_slice_ns() { return slice; }
API void mono_gc_set_max_time_slice_ns(i64 most) { slice = most; }
API void mono_gc_start_incremental_collection() { if (gcMode) collect(false); }
// The work is done elsewhere, so a frame never has to give time for it.
API int mono_gc_collect_a_little() { return 0; }
API void mono_gc_set_heap_validate_frequency(int) {}
API void mono_gc_set_heap_verifier_callback(void*) {}
API void mono_gc_wbarrier_set_field(Object*, void* field, Object* value) { store(static_cast<Object**>(field), value); }
API void mono_unity_gc_set_mode(int mode) {
    // 0 never, 1 whenever it is time, 2 only when asked.
    if ((mode == 1) != (gcMode == 1)) setCollecting(mode == 1);
    gcMode = mode;
}
API void mono_unity_gc_enable() { mono_unity_gc_set_mode(1); }
API void mono_unity_gc_disable() { mono_unity_gc_set_mode(0); }
API void mono_unity_stop_gc_world() { stopWorld(); }
API void mono_unity_start_gc_world() { startWorld(); }

API u64 mono_gchandle_new_v2(Object* object, i32 pinned) { return newHandle(object, pinned ? Hold::Pinned : Hold::Strong); }
API u64 mono_gchandle_new_weakref_v2(Object* object, i32 longer) { return newHandle(object, longer ? Hold::WeakLong : Hold::Weak); }
API Object* mono_gchandle_get_target_v2(u64 handle) { return handleTarget(u32(handle)); }
API void mono_gchandle_free_v2(u64 handle) { freeHandle(u32(handle)); }
API i32 mono_gchandle_is_in_domain_v2(u64, Domain*) { return 1; }

// Pictures of the memory, for the profiler of a development build.
namespace { struct Piece { void* at; size_t size; }; }
API void mono_unity_gc_heap_foreach(void (*each)(void*, void*), void* data) { Piece all{sys::heapStart(), size_t(heapBytes())}; each(&all, data); }
API void mono_unity_gc_handles_foreach_get_target(void (*each)(void*, void*), void* data) { eachHeld([&](Object* object) { each(object, data); }); }
API void mono_unity_domain_mempool_chunk_foreach(Domain*, void (*each)(void*, void*), void* data) { Piece all{sys::nearStart(), nearUsed()}; each(&all, data); }
API void mono_unity_root_domain_mempool_chunk_foreach(void (*)(void*, void*), void*) {}
API void mono_unity_image_set_mempool_chunk_foreach(void (*)(void*, void*), void*) {}
API void mono_unity_assembly_mempool_chunk_foreach(Assembly*, void (*)(void*, void*), void*) {}

// ---- What can still be reached, for the player to let go of the rest of its assets

namespace clr {
struct Liveness {
    Class* filter;
    void (*found)(void** all, int count, void* data);
    void* data;
    // Memory of its own, with room for any number of objects the heap can hold: while the world
    // stands still nobody may ask the C library for some.
    size_t heap;
    u64* seen;                              // a bit for each place an object can be at
    struct List { Object** all; size_t count; } waiting, results;
};
}
namespace {
void liveObject(Liveness& state, Object* object) {
    const u8* const at = reinterpret_cast<const u8*>(object);
    if (!object || at < sys::heapStart() || at >= sys::heapStart() + state.heap) return;
    const u64 number = u64(at - sys::heapStart()) / 16;
    u64& word = state.seen[number / 64];
    if (word >> (number % 64) & 1) return;
    word |= 1ull << (number % 64);
    const Class* const cls = object->cls();
    if (!state.filter || cls == state.filter || subclassOf(object->cls(), state.filter)) state.results.all[state.results.count++] = object;
    const bool holds = cls->isArray() ? isReference(&cls->element->type) || cls->element->hasPointers : cls->hasPointers;
    if (holds && cls != known.string) state.waiting.all[state.waiting.count++] = object;
}
void liveValue(Liveness& state, const Pointers& pointers, void* words) { eachPointer(pointers, [&](u32 word) { liveObject(state, static_cast<Object**>(words)[word]); }); }
void liveAll(Liveness& state) {
    while (state.waiting.count) {
        Object* const object = state.waiting.all[--state.waiting.count];
        Class* const cls = object->cls();
        if (!cls->isArray()) { liveValue(state, cls->pointers, object); continue; }
        Array* const array = static_cast<Array*>(object);
        if (isReference(&cls->element->type)) for (u64 n = 0; n < array->length; n++) liveObject(state, array->items<Object*>()[n]);
        else for (u64 n = 0; n < array->length; n++) liveValue(state, cls->element->pointers, array->data + n * cls->element->valueSize() - sizeof(Object));
    }
    for (size_t at = 0; at < state.results.count; at += 64) state.found(reinterpret_cast<void**>(state.results.all + at), int(std::min<size_t>(64, state.results.count - at)), state.data);
    state.results.count = 0;
}
}
static void prepare(Liveness& state) {
    if (state.seen) return;
    state.heap = size_t(alignUp(heapBytes(), 1 << 20));
    state.seen = reinterpret_cast<u64*>(sys::pages(state.heap / 128));
    for (Liveness::List* const list : {&state.waiting, &state.results}) list->all = reinterpret_cast<Object**>(sys::pages(state.heap / 2));
    if (!state.seen || !state.waiting.all || !state.results.all) fatal("there is no memory to look for assets that are used");
}
API Liveness* mono_unity_liveness_allocate_struct(Class* filter, u32, void (*found)(void**, int, void*), void* data, void*) { return new Liveness{filter, found, data, 0, nullptr, {}, {}}; }
API void mono_unity_liveness_calculation_from_root(Object* object, Liveness* state) {
    prepare(*state);
    liveObject(*state, object);
    liveAll(*state);
}
API void mono_unity_liveness_calculation_from_statics(Liveness* state) {
    prepare(*state);
    eachStatics([&](u8* at, Class* cls) { if (cls->image != known.corlib->image) liveValue(*state, cls->staticPointers, at); });
    liveAll(*state);
}
API void mono_unity_heap_validation_from_statics(Liveness*) {}
API void mono_unity_liveness_finalize(Liveness*) {}
API void mono_unity_liveness_free_struct(Liveness* state) {
    if (state->seen) {
        sys::freePages(reinterpret_cast<u8*>(state->seen), state->heap / 128);
        for (const Liveness::List* const list : {&state->waiting, &state->results}) sys::freePages(reinterpret_cast<u8*>(list->all), state->heap / 2);
    }
    delete state;
}
