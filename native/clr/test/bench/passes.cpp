// Runs the passes of the comparison inside the app, where a player's Wine and translator are, and
// writes down what they say. One that does not come to its end is worse than any number, so these are
// counted, and what they said last is told.
// Usage: passes compare | passes level | passes endure|leave MINUTES AT_ONCE ours|theirs
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static FILE* out;
static CRITICAL_SECTION lock, starting;
static volatile LONG begun, ended, stoodStill, hungAtTheEnd, brokenOff;

static void say(const std::string& text) {
    EnterCriticalSection(&lock);
    fprintf(out, "%s\n", text.c_str());
    fflush(out);
    LeaveCriticalSection(&lock);
}

static std::string contents(const std::string& path) {
    std::string text;
    if (FILE* const file = fopen(path.c_str(), "rb")) {
        char room[4096];
        for (size_t got; (got = fread(room, 1, sizeof(room), file)) > 0;) text.append(room, got);
        fclose(file);
    }
    return text;
}

// Returns whether the program ended by itself in this time.
static bool runs(std::string line, const std::string& log, DWORD most) {
    SECURITY_ATTRIBUTES shared{sizeof(shared), nullptr, TRUE};
    // A program started meanwhile by another lane would get this file too, and hold it while it runs.
    EnterCriticalSection(&starting);
    const HANDLE file = CreateFileA(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &shared, CREATE_ALWAYS, 0, nullptr);
    STARTUPINFOA how{};
    how.cb = sizeof(how);
    how.dwFlags = STARTF_USESTDHANDLES;
    how.hStdOutput = how.hStdError = file;
    PROCESS_INFORMATION made{};
    bool over = false;
    const bool started = file != INVALID_HANDLE_VALUE && CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &how, &made);
    const DWORD error = GetLastError();
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    LeaveCriticalSection(&starting);
    if (started) {
        over = WaitForSingleObject(made.hProcess, most) == WAIT_OBJECT_0;
        if (!over) {
            // One whose first thread is only stopped, with nobody left to let it go on, ends now.
            const DWORD held = ResumeThread(made.hThread);
            const bool then = WaitForSingleObject(made.hProcess, 5000) == WAIT_OBJECT_0;
            say("its first thread was stopped " + std::to_string(int(held)) + " times, and once let go on it " + (then ? "ended" : "did not end"));
            if (!then) {
                TerminateProcess(made.hProcess, 9);
                // As long as it is there it holds the file that the next pass of this lane writes to.
                WaitForSingleObject(made.hProcess, 20000);
            }
        }
        CloseHandle(made.hThread);
        CloseHandle(made.hProcess);
    } else {
        say("cannot start " + line + ": " + std::to_string(error));
    }
    return over;
}

// Several at once share the processor, and a phone's would be slower still.
constexpr DWORD LONGEST = 200000;

static void pass(const std::string& name, const char* engine, const char* what, bool steps, const std::string& log, bool numbers, DWORD longest = LONGEST) {
    InterlockedIncrement(&begun);
    const DWORD start = GetTickCount();
    const bool over = runs(std::string("run.exe ./") + engine + "/mono-2.0-bdwgc.dll managed managed/Bench.dll " + what + (steps ? " steps" : "") + (what == std::string("Leave") ? " leave" : ""), log, longest);
    const std::string text = contents(log);
    const bool done = text.find("\nover") != std::string::npos;
    if (over && done) {
        InterlockedIncrement(&ended);
        say("ended " + name + " " + what + " in " + std::to_string((GetTickCount() - start) / 1000) + " s");
        for (size_t at = 0; numbers && at < text.size();) {
            size_t to = text.find('\n', at);
            if (to == text.npos) to = text.size();
            std::string line = text.substr(at, to - at);
            while (!line.empty() && line.back() == '\r') line.pop_back();
            for (const char* const kind : {"start ", "turn ", "frames ", "large ", "paced ", "memory "})
                if (!line.compare(0, strlen(kind), kind)) say("result " + name + " " + what + " " + line);
            at = to + 1;
        }
        return;
    }
    InterlockedIncrement(over ? &brokenOff : done ? &hungAtTheEnd : &stoodStill);
    say(std::string(over ? "== broken off: " : done ? "== hung at its end: " : "== stood still: ") + name + " " + what + "\n" + (text.size() > 4000 ? text.substr(text.size() - 4000) : text) + "\n==");
}

int main(int count, char** all) {
    char own[1024];
    GetModuleFileNameA(nullptr, own, sizeof(own));
    *strrchr(own, '\\') = 0;
    SetCurrentDirectoryA(own);
    InitializeCriticalSection(&lock);
    InitializeCriticalSection(&starting);
    out = fopen("C:\\gamedeck-test.log", "w");
    if (count < 2 || !out) return 2;
    const std::string what = all[1];
    say("it begins: " + what);
    if ((what == "endure" || what == "leave") && count > 4) {
        const DWORD from = GetTickCount(), most = DWORD(atoi(all[2])) * 60000;
        const char* const engine = all[4];
        const bool leave = what == "leave";
        std::vector<std::thread> lanes;
        for (int n = 1; n <= atoi(all[3]); n++) lanes.emplace_back([=] {
            for (int round = 1; GetTickCount() - from < most; round++) pass(std::to_string(n) + "-" + std::to_string(round) + (round % 2 ? "" : "-in-steps"), engine, leave ? "Leave" : "Bench", round % 2 == 0, "lane" + std::to_string(n) + ".log", false, leave ? 30000 : LONGEST);
        });
        for (std::thread& one : lanes) one.join();
    } else {
        const bool everything = what == "compare";
        if (everything) {
            // What our engine compiles while a game downloads is there at its start.
            CreateDirectoryA("store", nullptr);
            runs("clr-prepare.exe ./ours/mono-2.0-bdwgc.dll managed run.exe store", "prepare.log", LONGEST);
            const std::string verdict = contents("store/verdict");
            say("the check says: " + verdict);
            if (verdict.compare(0, 3, "yes")) InterlockedIncrement(&brokenOff);
        }
        for (int round = 0; round < 3; round++) {
            for (const char* const engine : {"theirs", "ours"}) for (const bool steps : {false, true}) {
                const std::string name = engine + std::string(steps ? "-in-steps" : "");
                if (everything) pass(name, engine, "Bench", steps, "pass.log", true);
                pass(name, engine, "Level", steps, "pass.log", true);
            }
            if (!everything) continue;
            SetEnvironmentVariableA("CLR_STORE", "store");
            pass("ours-prepared", "ours", "Bench", false, "pass.log", true);
            SetEnvironmentVariableA("CLR_STORE", nullptr);
        }
    }
    say("passes begun " + std::to_string(begun) + ", ended " + std::to_string(ended) + ", stood still " + std::to_string(stoodStill) + ", hung at their end " + std::to_string(hungAtTheEnd) + ", broken off " + std::to_string(brokenOff));
}
