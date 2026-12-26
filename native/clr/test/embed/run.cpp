// Plays the player for programs: x64 code that starts an engine, lends it a few functions and calls
// the method Run of a class. Usage: run ENGINE.dll LIBRARIES PROGRAM.dll CLASS [steps] [leave]
// With "steps" garbage is collected in steps, as a game's player can ask for. With "leave" the program
// shuts the engine down and exits, as a player does, and otherwise it ends at once.
#include <windows.h>
#include <psapi.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct Domain; struct Image; struct Assembly; struct Class; struct Method; struct Object;
struct Text { void* table; void* lock; int32_t length; char16_t chars[1]; };
struct Vector { float x, y, z; };

#define FUNCTIONS(F) \
    F(void, mono_set_dirs, (const char*, const char*)) F(void, mono_set_assemblies_path_null_separated, (const char*)) F(void, mono_add_internal_call, (const char*, const void*)) \
    F(Domain*, mono_jit_init_version, (const char*, const char*)) F(Image*, mono_image_open_from_data_with_name, (char*, uint32_t, int, int*, int, const char*)) \
    F(Assembly*, mono_assembly_load_from_full, (Image*, const char*, int*, int)) F(Class*, mono_class_from_name, (Image*, const char*, const char*)) \
    F(Method*, mono_class_get_method_from_name, (Class*, const char*, int)) F(Object*, mono_runtime_invoke, (Method*, void*, void**, Object**)) \
    F(char*, mono_array_addr_with_size, (Object*, int, uintptr_t)) F(Class*, mono_object_get_class, (Object*)) F(const char*, mono_class_get_name, (Class*)) \
    F(void, mono_gc_set_incremental, (uint8_t)) F(void, mono_unity_jit_cleanup, (Domain*))
#define DECLARE(result, name, parameters) static result (*name) parameters;
FUNCTIONS(DECLARE)

static Vector place{1, 2, 3};
static Method* update;
static int add(int a, int b) { return a + b; }
static void getPosition(void*, Vector* out) { *out = place; }
static void setPosition(void*, const Vector* to) { place = *to; }
static int name(void*, Text* text) { return text->length; }
// The way a player calls Update of everything there is, once each frame.
static void updateAll(Object* all, int times) {
    const int64_t count = *reinterpret_cast<int64_t*>(reinterpret_cast<char*>(all) + 24);
    for (int turn = 0; turn < times; turn++) for (int64_t n = 0; n < count; n++) {
        Object* thrown = nullptr;
        mono_runtime_invoke(update, *reinterpret_cast<Object**>(mono_array_addr_with_size(all, 8, uintptr_t(n))), nullptr, &thrown);
    }
}
static void say(Text* text) {
    for (int n = 0; n < text->length; n++) putchar(char(text->chars[n]));
    putchar('\n');
    fflush(stdout);
}

int main(int count, char** all) {
    if (count < 5) return 2;
    HMODULE const engine = LoadLibraryA(all[1]);
    if (!engine) { printf("%s cannot be loaded: %lu\n", all[1], GetLastError()); return 1; }
#define FIND(result, name, parameters) if (!(name = reinterpret_cast<result (*) parameters>(reinterpret_cast<void*>(GetProcAddress(engine, #name))))) { printf("there is no %s\n", #name); return 1; }
    FUNCTIONS(FIND)
    mono_set_dirs(all[2], all[2]);
    const std::string paths = std::string(all[2]) + '\0' + '\0';
    mono_set_assemblies_path_null_separated(paths.c_str());
    bool leave = false;
    for (int n = 5; n < count; n++) {
        if (!strcmp(all[n], "steps")) mono_gc_set_incremental(1);
        else if (!strcmp(all[n], "leave")) leave = true;
    }
    LARGE_INTEGER each, begun, now;
    QueryPerformanceFrequency(&each);
    QueryPerformanceCounter(&begun);
    Domain* const domain = mono_jit_init_version("bench", "v4.0.30319");
    if (!domain) { printf("it does not start\n"); return 1; }
    const struct { const char* name; const void* function; } calls[] = {{"Player::Add", reinterpret_cast<void*>(add)}, {"Player::GetPosition", reinterpret_cast<void*>(getPosition)}, {"Player::SetPosition", reinterpret_cast<void*>(setPosition)},
        {"Player::Name", reinterpret_cast<void*>(name)}, {"Player::Update", reinterpret_cast<void*>(updateAll)}, {"Player::Say", reinterpret_cast<void*>(say)}};
    for (const auto& one : calls) mono_add_internal_call(one.name, one.function);
    FILE* const file = fopen(all[3], "rb");
    if (!file) return 1;
    std::vector<char> data;
    char room[4096];
    for (size_t got; (got = fread(room, 1, sizeof(room), file)) > 0;) data.insert(data.end(), room, room + got);
    int status = 0;
    Image* const image = mono_image_open_from_data_with_name(data.data(), uint32_t(data.size()), 1, &status, 0, all[3]);
    if (!image || !mono_assembly_load_from_full(image, all[3], &status, 0)) { printf("%s is not loaded: %d\n", all[3], status); return 1; }
    if (Class* const thing = mono_class_from_name(image, "", "Thing")) {
        update = mono_class_get_method_from_name(thing, "Update", 0);
        QueryPerformanceCounter(&now);
        printf("start %.1f\n", double(now.QuadPart - begun.QuadPart) * 1000 / double(each.QuadPart));
        fflush(stdout);
    }
    Object* thrown = nullptr;
    mono_runtime_invoke(mono_class_get_method_from_name(mono_class_from_name(image, "", all[4]), "Run", 0), nullptr, nullptr, &thrown);
    if (thrown) { printf("it threw %s\n", mono_class_get_name(mono_object_get_class(thrown))); return 1; }
    PROCESS_MEMORY_COUNTERS memory{};
    memory.cb = sizeof(memory);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) printf("memory %llu\n", static_cast<unsigned long long>(memory.PeakPagefileUsage >> 20));
    printf("over\n");
    fflush(stdout);
    if (leave) {
        mono_unity_jit_cleanup(domain);
        printf("shut down\n");
        fflush(stdout);
        ExitProcess(0);
    }
    TerminateProcess(GetCurrentProcess(), 0);
}
