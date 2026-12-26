// Drives the engine the way a player does: by the functions it exports, with functions of its own
// behind the internal calls. In a game this side is x64 code and the engine is not.
// Usage: host LIBRARY CLASS_LIBRARY_FOLDER GUEST.dll PLUGIN
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
static void* open(const char* path) { return LoadLibraryA(path); }
static void* symbol(void* library, const char* name) { return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name)); }
[[noreturn]] static void end(int code) { TerminateProcess(GetCurrentProcess(), UINT(code)); for (;;) {} }
#else
#include <dlfcn.h>
static void* open(const char* path) { void* const got = dlopen(path, RTLD_NOW); if (!got) printf("%s\n", dlerror()); return got; }
static void* symbol(void* library, const char* name) { return dlsym(library, name); }
[[noreturn]] static void end(int code) { _Exit(code); }
#endif

struct Domain; struct Image; struct Assembly; struct Class; struct Method; struct Field; struct Property; struct Type; struct Object; struct Attributes;
struct Text { void* table; void* lock; int32_t length; char16_t chars[1]; };
struct Numbers { void* table; void* lock; void* bounds; uint64_t length; int32_t items[1]; };
struct Vector { float x, y, z; };

#define FUNCTIONS(F) \
    F(void, mono_set_dirs, (const char*, const char*)) F(void, mono_set_assemblies_path_null_separated, (const char*)) F(void, mono_unity_set_vprintf_func, (int (*)(const char*, va_list))) \
    F(void, mono_runtime_unhandled_exception_policy_set, (int)) F(void, mono_add_internal_call, (const char*, const void*)) F(void, mono_set_find_plugin_callback, (const char* (*)(const char*))) \
    F(Domain*, mono_jit_init_version, (const char*, const char*)) F(Domain*, mono_domain_create_appdomain, (char*, char*)) F(int, mono_domain_set, (Domain*, int)) F(Domain*, mono_domain_get, ()) \
    F(Image*, mono_image_open_from_data_with_name, (char*, uint32_t, int, int*, int, const char*)) F(Assembly*, mono_assembly_load_from_full, (Image*, const char*, int*, int)) \
    F(Image*, mono_get_corlib, ()) F(Class*, mono_class_from_name, (Image*, const char*, const char*)) F(Method*, mono_class_get_method_from_name, (Class*, const char*, int)) F(const char*, mono_class_get_name, (Class*)) \
    F(Method*, mono_class_get_methods, (Class*, void**)) F(Field*, mono_class_get_fields, (Class*, void**)) F(Class*, mono_class_get_nested_types, (Class*, void**)) F(Class*, mono_class_get_parent, (Class*)) F(int, mono_class_instance_size, (Class*)) \
    F(Property*, mono_class_get_property_from_name, (Class*, const char*)) F(Method*, mono_property_get_get_method, (Property*)) F(int, mono_class_is_subclass_of, (Class*, Class*, int)) F(void*, mono_class_vtable, (Domain*, Class*)) \
    F(Field*, mono_class_get_field_from_name, (Class*, const char*)) F(const char*, mono_field_get_name, (Field*)) F(uint32_t, mono_field_get_offset, (Field*)) F(Type*, mono_field_get_type, (Field*)) F(char*, mono_type_get_name, (Type*)) F(int, mono_type_get_type, (Type*)) \
    F(void, mono_field_get_value, (Object*, Field*, void*)) F(void, mono_field_set_value, (Object*, Field*, void*)) F(void, mono_field_static_get_value, (void*, Field*, void*)) \
    F(Object*, mono_object_new, (Domain*, Class*)) F(Object*, mono_runtime_invoke, (Method*, void*, void**, Object**)) F(void*, mono_object_unbox, (Object*)) F(Class*, mono_object_get_class, (Object*)) F(Method*, mono_object_get_virtual_method, (Object*, Method*)) \
    F(Object*, mono_string_new_len, (Domain*, const char*, uint32_t)) F(Object*, mono_string_new_wrapper, (const char*)) F(char*, mono_array_addr_with_size, (Object*, int, uintptr_t)) F(void, mono_gc_wbarrier_set_field, (Object*, void*, Object*)) \
    F(void, mono_raise_exception, (Object*)) F(Object*, mono_exception_from_name_msg, (Image*, const char*, const char*, const char*)) F(const char*, mono_method_get_name, (Method*)) F(char*, mono_method_full_name, (Method*, int)) \
    F(uint64_t, mono_gchandle_new_v2, (Object*, int)) F(uint64_t, mono_gchandle_new_weakref_v2, (Object*, int)) F(Object*, mono_gchandle_get_target_v2, (uint64_t)) F(void, mono_gchandle_free_v2, (uint64_t)) \
    F(void, mono_gc_collect, (int)) F(void, mono_gc_set_incremental, (uint8_t)) F(int64_t, mono_gc_get_used_size, ()) F(void, mono_unity_gc_set_mode, (int)) F(Object*, mono_thread_attach, (Domain*)) F(void, mono_thread_detach, (Object*)) F(Object*, mono_thread_current, ()) \
    F(Attributes*, mono_custom_attrs_from_class, (Class*)) F(int, mono_custom_attrs_has_attr, (Attributes*, Class*)) F(Object*, mono_custom_attrs_get_attr, (Attributes*, Class*)) F(void, mono_custom_attrs_free, (Attributes*)) \
    F(void, mono_unity_g_free, (void*)) F(void*, mono_unity_liveness_allocate_struct, (Class*, uint32_t, void (*)(void**, int, void*), void*, void*)) F(void, mono_unity_liveness_calculation_from_statics, (void*)) F(void, mono_unity_liveness_finalize, (void*)) \
    F(void, mono_unity_liveness_free_struct, (void*)) F(void, mono_unity_stop_gc_world, ()) F(void, mono_unity_start_gc_world, ()) F(void, mono_unity_jit_cleanup, (Domain*)) F(void, mono_thread_suspend_all_other_threads, ()) \
    F(void, mono_stack_walk, (int (*)(Method*, int, int, int, void*), void*)) F(int, mono_unity_managed_callstack, (unsigned char*, int, const void*))
#define DECLARE(result, name, parameters) static result (*name) parameters;
FUNCTIONS(DECLARE)

static int failures;
static Domain* domain;
static Image* guest;
static Object* message(Object* exception);

static std::string narrow(Object* text) {
    if (!text) return "(null)";
    const auto* const all = reinterpret_cast<Text*>(text);
    std::string out;
    for (int n = 0; n < all->length; n++) out += all->chars[n] < 128 ? char(all->chars[n]) : '?';
    return out;
}
static void check(const char* what, const std::string& got, const std::string& wanted) {
    const bool good = got == wanted;
    if (!good) failures++;
    printf("%s %s: %s\n", good ? "ok    " : "FAILED", what, got.c_str());
    if (!good) printf("       wanted: %s\n", wanted.c_str());
    fflush(stdout);
}

// ---- Functions behind the internal calls

static int hostAdd(int a, int b) { return a + b; }
static float hostMix(float a, int b, double c, float d, int64_t e, float f) { return float(a * b + c * d + double(e >> 33) + f); }
static uint8_t hostIsLong(Text* text) { return text->length > 10; }
static Object* hostShout(Object* text) { std::string all = narrow(text); for (char& one : all) one = char(toupper(one)); return mono_string_new_len(mono_domain_get(), all.data(), uint32_t(all.size())); }
static void hostMove(Vector* place, Vector* by, Vector* result) { *result = {place->x + by->x, place->y + by->y, place->z + by->z}; }
static int hostSum(Numbers* all) { int sum = 0; for (uint64_t n = 0; n < all->length; n++) sum += all->items[n]; return sum; }
static void hostFill(Object* all, Object* with) { for (int n = 0; n < 3; n++) mono_gc_wbarrier_set_field(nullptr, mono_array_addr_with_size(all, 8, uintptr_t(n)), with); }
static void hostFail(Object* text) { mono_raise_exception(mono_exception_from_name_msg(guest, "Guest", "NativeError", narrow(text).c_str())); }
static int8_t hostTiny(int8_t value) { return int8_t(value * 2); }
static Object* hostAgain(Object* target, int depth) {
    Method* const method = mono_class_get_method_from_name(mono_class_from_name(guest, "Guest", "Tests"), "Nested", 2);
    void* arguments[] = {target, &depth};
    Object* thrown = nullptr;
    Object* const result = mono_runtime_invoke(method, nullptr, arguments, &thrown);
    if (thrown) mono_raise_exception(thrown);
    return result;
}
static double nativePower(double a, double b) { return a * a + b * b; }
struct Large { double a, b, c, d; };
static Large nativeBigger(Large value, int by) { return {value.a * by, value.b * by, value.c * by, value.d * by}; }
static void* hostFunction(int number) { return number ? reinterpret_cast<void*>(&nativeBigger) : reinterpret_cast<void*>(&nativePower); }
static int hostUse(int (*function)(int), int times) { int sum = 0; for (int n = 0; n < times; n++) sum += function(n); return sum; }
static void hostCollect() { mono_gc_collect(0); }
// Objects change places without a word to the collector, as a player may do it that never asked for steps.
static void hostSwap(Object* all, uint32_t seed, int length) {
    Object* volatile* const items = reinterpret_cast<Object* volatile*>(mono_array_addr_with_size(all, 8, 0));
    for (int n = 0; n < 2000; n++) {
        seed = seed * 1664525 + 1013904223;
        const uint32_t a = (seed >> 8) % uint32_t(length);
        seed = seed * 1664525 + 1013904223;
        const uint32_t b = (seed >> 8) % uint32_t(length);
        Object* const one = items[a];
        items[a] = items[b];
        items[b] = one;
    }
}
static void hostSay(Object* text) { printf("       %s\n", narrow(text).c_str()); }

static const char* pluginPath;
static const char* findPlugin(const char* name) { return !strcmp(name, "native") ? pluginPath : nullptr; }
static int print(const char* pattern, va_list arguments) { return vprintf(pattern, arguments); }

static Class* cls(const char* name) { Class* const found = mono_class_from_name(guest, "Guest", name); if (!found) { printf("FAILED no class %s\n", name); exit(1); } return found; }
static Object* invoke(Class* of, const char* name, void* self, std::vector<void*> arguments, std::string* failure = nullptr) {
    Method* const method = mono_class_get_method_from_name(of, name, int(arguments.size()));
    if (!method) { printf("FAILED no method %s\n", name); failures++; return nullptr; }
    Object* thrown = nullptr;
    Object* const result = mono_runtime_invoke(method, self, arguments.data(), &thrown);
    if (thrown && failure) *failure = std::string(mono_class_get_name(mono_object_get_class(thrown))) + ": " + narrow(message(thrown));
    else if (thrown) { printf("FAILED %s threw %s: %s\n", name, mono_class_get_name(mono_object_get_class(thrown)), narrow(message(thrown)).c_str()); failures++; }
    return result;
}
static Object* message(Object* exception) { Object* text = nullptr; mono_field_get_value(exception, mono_class_get_field_from_name(mono_object_get_class(exception), "_message"), &text); return text; }

int main(int count, char** all) {
    if (count == 6 && !strcmp(all[1], "--prepare")) {
        // What the app does once for each version of a game.
        void* const library = open(all[2]);
        auto* const prepare = library ? reinterpret_cast<int (*)(const char*, const char*, const char*)>(symbol(library, "clr_prepare")) : nullptr;
        end(prepare && prepare(all[3], strcmp(all[4], "-") ? all[4] : nullptr, all[5]) ? 0 : 1);
    }
    if (count == 3 && !strcmp(all[1], "say")) {
        // Started by the guest, to say something back.
        char line[64] = "";
        const char* const there = getenv("CLR_GUEST");
        if (fgets(line, sizeof(line), stdin)) line[strcspn(line, "\r\n")] = 0;
        // The class library begins with a mark that this is UTF-8.
        printf("%s %s %s\n", all[2], line + (strncmp(line, "\xEF\xBB\xBF", 3) ? 0 : 3), there ? there : "nothing");
        return 7;
    }
    if (count < 5) return 2;
    void* const library = open(all[1]);
    if (!library) { printf("%s cannot be loaded\n", all[1]); return 1; }
#define FIND(result, name, parameters) if (!(name = reinterpret_cast<result (*) parameters>(symbol(library, #name)))) { printf("FAILED there is no %s\n", #name); return 1; }
    FUNCTIONS(FIND)
    pluginPath = all[4];
    mono_unity_set_vprintf_func(print);
    std::string paths = std::string(all[2]) + '\0' + '\0';
    mono_set_assemblies_path_null_separated(paths.c_str());
    mono_runtime_unhandled_exception_policy_set(0);
    mono_set_find_plugin_callback(findPlugin);
    if (!mono_jit_init_version("host", "v4.0.30319")) { printf("FAILED it does not start\n"); return 1; }
    printf("it started\n"); fflush(stdout);
    char name[] = "child";
    domain = mono_domain_create_appdomain(name, nullptr);
    mono_domain_set(domain, 0);
    const struct { const char* name; const void* function; } calls[] = {{"Add", reinterpret_cast<void*>(hostAdd)}, {"Mix", reinterpret_cast<void*>(hostMix)}, {"IsLong", reinterpret_cast<void*>(hostIsLong)}, {"Shout", reinterpret_cast<void*>(hostShout)}, {"Move", reinterpret_cast<void*>(hostMove)},
        {"Sum", reinterpret_cast<void*>(hostSum)}, {"Fill", reinterpret_cast<void*>(hostFill)}, {"Fail", reinterpret_cast<void*>(hostFail)}, {"Again", reinterpret_cast<void*>(hostAgain)}, {"Tiny", reinterpret_cast<void*>(hostTiny)}, {"Function", reinterpret_cast<void*>(hostFunction)},
        {"Use", reinterpret_cast<void*>(hostUse)}, {"Collect", reinterpret_cast<void*>(hostCollect)}, {"Swap", reinterpret_cast<void*>(hostSwap)}, {"Say", reinterpret_cast<void*>(hostSay)}};
    for (const auto& one : calls) mono_add_internal_call((std::string("Guest.Host::") + one.name).c_str(), one.function);

    std::vector<char> data;
    FILE* const file = fopen(all[3], "rb");
    if (!file) return 1;
    char room[4096];
    for (size_t got; (got = fread(room, 1, sizeof(room), file)) > 0;) data.insert(data.end(), room, room + got);
    fclose(file);
    int status = 99;
    guest = mono_image_open_from_data_with_name(data.data(), uint32_t(data.size()), 1, &status, 0, all[3]);
    if (!guest || status || !mono_assembly_load_from_full(guest, all[3], &status, 0)) { printf("FAILED the assembly is not loaded: %d\n", status); return 1; }

    // Classes and what is in them.
    Class *const player = cls("Player"), *const behaviour = cls("Behaviour");
    std::string told;
    void* iterator = nullptr;
    while (Field* const field = mono_class_get_fields(player, &iterator)) { char* const type = mono_type_get_name(mono_field_get_type(field)); told += std::string(mono_field_get_name(field)) + ":" + type + ":" + std::to_string(mono_type_get_type(mono_field_get_type(field))) + " "; mono_unity_g_free(type); }
    check("fields", told, "speed:System.Single:12 place:Guest.Vector:17 things:System.Collections.Generic.List<System.String>:21 loot:System.Object:28 All:System.Collections.Generic.Dictionary<System.String,Guest.Player>:21 ");
    iterator = nullptr; told.clear();
    while (Class* const inner = mono_class_get_nested_types(player, &iterator)) told += std::string(mono_class_get_name(inner)).substr(0, 7) + " ";
    check("inner classes", told, "Inner <Steps> ");
    check("inner class by name", mono_class_from_name(guest, "Guest", "Player/Inner") ? "there" : "not there", "there");
    check("parents", std::string(mono_class_get_name(mono_class_get_parent(player))) + mono_class_get_name(mono_class_get_parent(behaviour)) + std::to_string(mono_class_is_subclass_of(player, behaviour, 0)) + std::to_string(mono_class_is_subclass_of(behaviour, player, 0)), "BehaviourObject10");
    char* const full = mono_method_full_name(mono_class_get_method_from_name(player, "Describe", 3), 1);
    check("a method's name", full, "Guest.Player:Describe (string,int,int&)");
    mono_unity_g_free(full);
    Attributes* const attributes = mono_custom_attrs_from_class(behaviour);
    Object* const mark = attributes ? mono_custom_attrs_get_attr(attributes, cls("MarkAttribute")) : nullptr;
    Object* text = nullptr;
    int order = 0;
    if (mark) { mono_field_get_value(mark, mono_class_get_field_from_name(cls("MarkAttribute"), "Text"), &text); mono_field_get_value(mark, mono_class_get_field_from_name(cls("MarkAttribute"), "Order"), &order); }
    check("an attribute", narrow(text) + std::to_string(order), "the base3");

    // An object of the game, held by a handle and run frame by frame.
    Object* object = mono_object_new(domain, player);
    invoke(player, ".ctor", object, {});
    const uint64_t handle = mono_gchandle_new_v2(object, 0);
    float time = 0.5f;
    Method* const update = mono_object_get_virtual_method(object, mono_class_get_method_from_name(behaviour, "Update", 1));
    for (int n = 0; n < 1000; n++) { void* arguments[] = {&time}; Object* thrown = nullptr; mono_runtime_invoke(update, mono_gchandle_get_target_v2(handle), arguments, &thrown); if (thrown) { failures++; break; } }
    int number = 21, back = 0;
    Object* const words = mono_string_new_wrapper("word");
    check("a call with all kinds of arguments", narrow(invoke(player, "Describe", object, {words, &number, &back})) + " " + std::to_string(back), "word211000,500,02 42");
    Vector around{1, 2, 3};
    float angle = 2;
    if (Object* const turned = invoke(player, "Turned", object, {&around, &angle})) { const auto* const v = static_cast<Vector*>(mono_object_unbox(turned)); check("a struct comes back", std::to_string(int(v->x)) + " " + std::to_string(int(v->y)) + " " + std::to_string(int(v->z)), "1002 502 3"); }
    float speed = 9;
    Field* const field = mono_class_get_field_from_name(player, "speed");
    mono_field_set_value(object, field, &speed);
    speed = 0;
    mono_field_get_value(object, field, &speed);
    check("a field", std::to_string(int(speed)) + " " + std::to_string(int(*reinterpret_cast<float*>(reinterpret_cast<char*>(object) + mono_field_get_offset(field)))), "9 9");
    int alive = 0;
    mono_field_static_get_value(mono_class_vtable(domain, behaviour), mono_class_get_field_from_name(behaviour, "alive"), &alive);
    check("a static field", std::to_string(alive), "1");
    Object* const kind = mono_runtime_invoke(mono_object_get_virtual_method(object, mono_property_get_get_method(mono_class_get_property_from_name(behaviour, "Kind"))), object, nullptr, nullptr);
    check("a property", kind ? std::to_string(*static_cast<int*>(mono_object_unbox(kind))) : "nothing", "7");

    // Exceptions, to the host and across it.
    std::string failure;
    for (int how = 0; how < 4; how++) { std::string one; invoke(player, "Break", object, {&how}, &one); failure += one.substr(0, one.find(':')) + " "; }
    check("exceptions come out", failure, "NativeError NullReferenceException IndexOutOfRangeException DivideByZeroException ");
    Class* const tests = cls("Tests");
    check("internal calls", narrow(invoke(tests, "Calls", nullptr, {})), "7 5.5 TrueFalse LOUD 11,22,33 15 xxx -10 from the host finally");
    const struct { const char *what, *method, *wanted; } outside[] = {{"numbers to a library", "PluginNumbers", "21 23.5"}, {"structs to a library", "PluginStructs", "12/14/21/4"},
        {"texts to a library", "PluginTexts", "5sdrow"}, {"an array to a library", "PluginArrays", "1,3,5,9"}, {"a library calls back", "PluginCallsBack", "11"},
        {"our function given out", "OursGivenOut", "20"}, {"their function as a delegate", "TheirsAsDelegate", "25"}, {"the same with structs", "TheirsWithStructs", "8"}};
    for (const auto& one : outside) check(one.what, narrow(invoke(tests, one.method, nullptr, {})), one.wanted);
    int depth = 5;
    check("back and forth", narrow(invoke(tests, "Nested", nullptr, {nullptr, &depth})), "deep1");
    check("failures inside", narrow(invoke(tests, "Faults", nullptr, {})), "NativeError NullReferenceException IndexOutOfRangeException DivideByZeroException 200");
    check("the library", narrow(invoke(tests, "Library", nullptr, {})).substr(0, 58), "[one, 1];[two, 2];[three, 3] 1,234.57 2025-02-28 7 5 " + std::string(sizeof(void*) == 8 ?
#ifdef _WIN32
        "Win32"
#else
        "Unix"
#endif
        : ""));
    check("a connection", narrow(invoke(tests, "Connection", nullptr, {})), "hi let go True 127.0.0.1");
#ifdef _WIN32
    char own[1024];
    GetModuleFileNameA(nullptr, own, sizeof(own));
    check("other programs", narrow(invoke(tests, "OtherPrograms", nullptr, {mono_string_new_wrapper(own)})), "hostTrueTrueTrue a b and back there True7 2");
#endif

    if (count > 5 && !strcmp(all[5], "fail")) {
        // Nobody takes this one. The program has to end, and soon: a game that hangs looks as if it ran.
        int how = 1;
        printf("it fails now\n"); fflush(stdout);
        invoke(tests, "Fail", nullptr, {&how});
        printf("it goes on\n");
        end(0);
    }

    // Garbage, while everything runs.
    for (const uint8_t incremental : {0, 1}) {
        mono_gc_set_incremental(incremental);
        int threads = 4;
        check(incremental ? "garbage found bit by bit" : "garbage", narrow(invoke(tests, "Garbage", nullptr, {&threads})), "0 wrong");
        if (!incremental) check("references nobody told of", narrow(invoke(tests, "Untold", nullptr, {})), "0 wrong");
        std::vector<std::thread> more;
        for (int n = 0; n < 3; n++) more.emplace_back([&] {
            Object* const thread = mono_thread_attach(domain);
            for (int turn = 0; turn < 50; turn++) invoke(tests, "Library", nullptr, {});
            mono_thread_detach(thread);
        });
        for (int turn = 0; turn < 10; turn++) mono_gc_collect(0);
        for (std::thread& one : more) one.join();
    }
    const uint64_t weak = mono_gchandle_new_weakref_v2(invoke(tests, "Library", nullptr, {}), 0);
    char stale[4096];
    memset(stale, 0, sizeof(stale));
    printf("       %d bytes in use, %s\n", int(mono_gc_get_used_size()), stale[count] ? "" : "all threads are back");
    mono_gc_collect(0);
    check("a handle holds", mono_gchandle_get_target_v2(handle) == object ? "yes" : "no", "yes");
    mono_gchandle_free_v2(weak);

    // What the player asks before it lets go of assets.
    struct Found { int count = 0; bool own = false; Object* object; } found;
    found.object = object;
    void* const state = mono_unity_liveness_allocate_struct(behaviour, 1000, [](void** some, int size, void* data) { auto* const to = static_cast<Found*>(data); to->count += size; for (int n = 0; n < size; n++) to->own |= some[n] == to->object; }, &found, nullptr);
    mono_unity_stop_gc_world();
    mono_unity_liveness_calculation_from_statics(state);
    mono_unity_liveness_finalize(state);
    mono_unity_start_gc_world();
    mono_unity_liveness_free_struct(state);
    mono_field_static_get_value(mono_class_vtable(domain, behaviour), mono_class_get_field_from_name(behaviour, "alive"), &alive);
    check("what is reached from static fields", std::to_string(found.count) + (found.own ? " with ours" : ""), std::to_string(alive) + " with ours");
    mono_thread_suspend_all_other_threads();
    mono_unity_jit_cleanup(domain);
    printf(failures ? "%d checks failed\n" : "all is well\n", failures);
    fflush(stdout);
    end(failures ? 1 : 0);
}
