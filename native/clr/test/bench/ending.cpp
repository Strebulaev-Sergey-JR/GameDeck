// Does a program end that is told to end while one of its threads stops another for a moment, as
// garbage collectors do? The thread that would let the other go on may be gone by then. There is no
// engine for C# programs in this one, so that it says something of Windows, or of what stands for it.
// Usage: ending MINUTES AT_ONCE [LOG]
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static FILE* out = stdout;
static CRITICAL_SECTION lock;

struct Way {
    const char* name;
    volatile LONG begun, ended, held, other;
};
// Windows too leaves a program that calls ExitProcess stopped now and then, because that ends the other
// threads first and nobody is left to let the last one go on. So being left stopped there is told and
// not judged. The last way is for comparison: nobody stops anybody there.
static Way ways[] = {{"terminate"}, {"exit"}, {"terminate-alone"}};

static int child(const std::string& how, int wait) {
    HANDLE first = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &first, 0, FALSE, DUPLICATE_SAME_ACCESS);
    if (how != "terminate-alone") std::thread([first] {
        for (;;) {
            if (SuspendThread(first) == DWORD(-1)) return;
            CONTEXT context;
            context.ContextFlags = CONTEXT_FULL;
            GetThreadContext(first, &context);
            ResumeThread(first);
            Sleep(0);
        }
    }).detach();
    LARGE_INTEGER each, from, now;
    QueryPerformanceFrequency(&each);
    QueryPerformanceCounter(&from);
    do QueryPerformanceCounter(&now); while ((now.QuadPart - from.QuadPart) * 1000000 / each.QuadPart < wait);
    if (how == "exit") ExitProcess(0);
    TerminateProcess(GetCurrentProcess(), 0);
    return 1;
}

static void round(Way& way, const std::string& own, int wait) {
    std::string line = "\"" + own + "\" child " + way.name + " " + std::to_string(wait);
    STARTUPINFOA how{};
    how.cb = sizeof(how);
    PROCESS_INFORMATION made{};
    if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &how, &made)) return;
    InterlockedIncrement(&way.begun);
    if (WaitForSingleObject(made.hProcess, 20000) == WAIT_OBJECT_0) {
        InterlockedIncrement(&way.ended);
    } else {
        // One that only waits to be let go on comes to its end now.
        const DWORD count = ResumeThread(made.hThread);
        const bool over = WaitForSingleObject(made.hProcess, 5000) == WAIT_OBJECT_0;
        InterlockedIncrement(count && count != DWORD(-1) && over ? &way.held : &way.other);
        if (!over) TerminateProcess(made.hProcess, 9);
        EnterCriticalSection(&lock);
        fprintf(out, "%s %d: did not end, was stopped %ld times, %s once it was let go on\n", way.name, wait, long(count), over ? "ended" : "did not end");
        fflush(out);
        LeaveCriticalSection(&lock);
    }
    CloseHandle(made.hThread);
    CloseHandle(made.hProcess);
}

int main(int count, char** all) {
    if (count == 4 && !strcmp(all[1], "child")) return child(all[2], atoi(all[3]));
    if (count < 3) return 2;
    if (count > 3 && !(out = fopen(all[3], "w"))) return 2;
    InitializeCriticalSection(&lock);
    char own[1024];
    GetModuleFileNameA(nullptr, own, sizeof(own));
    const DWORD from = GetTickCount(), most = DWORD(atoi(all[1])) * 60000;
    std::vector<std::thread> lanes;
    for (int lane = 0; lane < atoi(all[2]); lane++) lanes.emplace_back([=] {
        for (int n = lane; GetTickCount() - from < most; n++) round(ways[n % 3], own, 1000 + n * 7919 % 5000);
    });
    for (std::thread& one : lanes) one.join();
    LONG begun = 0, ended = 0, hung = 0;
    for (const Way& way : ways) {
        fprintf(out, "%s: begun %ld, ended %ld, left stopped for ever %ld, hung for another reason %ld\n", way.name, way.begun, way.ended, way.held, way.other);
        const LONG allowed = strcmp(way.name, "exit") ? 0 : way.held;
        begun += way.begun - allowed, ended += way.ended, hung += way.held - allowed + way.other;
    }
    fprintf(out, "passes begun %ld, ended %ld, stood still 0, hung at their end %ld, broken off 0\n", begun, ended, hung);
    fflush(out);
    return hung ? 1 : 0;
}
