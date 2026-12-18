// fxwatch.h - a watchdog thread for freezes.
//
// The window thread stamps a heartbeat every time round its message loop and notes what it is about to do (a "phase").
// A second thread looks at the heartbeat twice a second. If it has not moved for N seconds (default 10), the window
// thread is stuck: the watchdog writes %TEMP%\fauxdwm-freeze.txt (what it was doing, which window it was talking to,
// and a stack trace of the stuck thread as module+offset), then restarts fauxdwm so the desktop gets its frames back.
// It gives up restarting after three freezes in quick succession, so a bad one cannot loop forever.
//
//   --watchdog SECONDS            how long a stall must last (0 turns the watchdog off)
//   --watchdog-action restart|exit|none
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <string>

namespace fxwatch {

inline std::atomic<ULONGLONG> beat{0};
inline std::atomic<const char*> phase{"starting"};
inline std::atomic<HWND> probe{nullptr};          // the other program's window we are currently talking to, if any
inline std::atomic<unsigned> lastMsg{0};
inline std::atomic<ULONGLONG> wantedSince{0};     // a redraw was needed since then and has not been done
inline std::atomic<int> modal{0};                 // inside a dialog box: no heartbeats expected
inline std::atomic<bool> stop{false};

inline void pulse() { beat.store(GetTickCount64(), std::memory_order_relaxed); }
inline void at(const char* p) { phase.store(p, std::memory_order_relaxed); }

inline int g_limitSec = 10;
inline int g_action = 1;                          // 0 none, 1 restart, 2 exit
inline DWORD g_uiThread = 0;
inline int g_restarts = 0;

inline std::string moduleOf(ULONG64 ip) {
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    char out[MAX_PATH + 40];
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(ULONG_PTR)ip, &m) && m) {
        GetModuleFileNameA(m, name, MAX_PATH);
        const char* base = name;
        for (const char* c = name; *c; c++) if (*c == '\\' || *c == '/') base = c + 1;
        snprintf(out, sizeof out, "%s+0x%llx", base, (unsigned long long)(ip - (ULONG64)(ULONG_PTR)m));
    } else snprintf(out, sizeof out, "0x%llx", (unsigned long long)ip);
    return out;
}

// walk the stack of the stuck thread using the unwind tables (no symbols or debug library needed)
inline std::string stackOf(DWORD tid) {
    std::string s;
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!th) return "  (could not open the thread)\r\n";
    if (SuspendThread(th) == (DWORD)-1) { CloseHandle(th); return "  (could not suspend the thread)\r\n"; }
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    if (GetThreadContext(th, &ctx)) {
        for (int i = 0; i < 40 && ctx.Rip; i++) {
            char b[200];
            snprintf(b, sizeof b, "  #%02d %s\r\n", i, moduleOf(ctx.Rip).c_str());
            s += b;
            DWORD64 base = 0;
            UNWIND_HISTORY_TABLE hist{};
            PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &base, &hist);
            if (fe) {
                PVOID handler = nullptr; DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fe, &ctx, &handler, &frame, nullptr);
            } else {   // a leaf without unwind data: the return address is on top of the stack
                if (!ctx.Rsp) break;
                ctx.Rip = *(ULONG64*)ctx.Rsp; ctx.Rsp += 8;
            }
        }
    } else s = "  (could not read the thread's registers)\r\n";
    ResumeThread(th);
    CloseHandle(th);
    return s;
}

inline void report(const char* why, double ageSec) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring path = std::wstring(tmp) + L"fauxdwm-freeze.txt";
    FILE* f = _wfopen(path.c_str(), L"ab");
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "==== fauxdwm freeze  %04d-%02d-%02d %02d:%02d:%02d  pid %lu  restarts so far %d ====\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
            (unsigned long)GetCurrentProcessId(), g_restarts);
    fprintf(f, "%s (%.1f s without a heartbeat)\r\nphase: %s\r\nlast window message: 0x%04X\r\n", why, ageSec, phase.load(), lastMsg.load());
    HWND p = probe.load();
    if (p) {
        wchar_t cls[128] = L"", ttl[128] = L"";
        GetClassNameW(p, cls, 128);
        DWORD pid = 0; GetWindowThreadProcessId(p, &pid);
        typedef int (WINAPI* GT)(HWND, LPWSTR, int);
        if (auto it = (GT)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "InternalGetWindowText")) it(p, ttl, 128);
        char c8[256] = "", t8[256] = "";
        WideCharToMultiByte(CP_UTF8, 0, cls, -1, c8, sizeof c8, nullptr, nullptr);
        WideCharToMultiByte(CP_UTF8, 0, ttl, -1, t8, sizeof t8, nullptr, nullptr);
        fprintf(f, "talking to window %p  class \"%s\"  title \"%s\"  process %lu  hung=%d\r\n", (void*)p, c8, t8, (unsigned long)pid, IsHungAppWindow(p));
    }
    fprintf(f, "stack of the window thread:\r\n%s\r\n", stackOf(g_uiThread).c_str());
    fclose(f);
}

// something worth knowing that is not a freeze: written to the same file
inline void note(HWND h, const char* what) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring path = std::wstring(tmp) + L"fauxdwm-freeze.txt";
    FILE* f = _wfopen(path.c_str(), L"ab");
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t cls[128] = L"", ttl[128] = L"";
    GetClassNameW(h, cls, 128);
    typedef int (WINAPI* GT)(HWND, LPWSTR, int);
    if (auto it = (GT)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "InternalGetWindowText")) it(h, ttl, 128);
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    char c8[256] = "", t8[256] = "";
    WideCharToMultiByte(CP_UTF8, 0, cls, -1, c8, sizeof c8, nullptr, nullptr);
    WideCharToMultiByte(CP_UTF8, 0, ttl, -1, t8, sizeof t8, nullptr, nullptr);
    fprintf(f, "---- note %02d:%02d:%02d  window %p  class \"%s\"  title \"%s\"  process %lu  hung=%d\r\n     %s\r\n", st.wHour, st.wMinute, st.wSecond,
            (void*)h, c8, t8, (unsigned long)pid, IsHungAppWindow(h), what);
    fclose(f);
}

inline void restartSelf() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cl = L"\"" + std::wstring(exe) + L"\" ";
    // keep the original arguments, minus the program name
    std::wstring orig = GetCommandLineW();
    size_t i = 0;
    if (!orig.empty() && orig[0] == L'"') { i = orig.find(L'"', 1); i = i == std::wstring::npos ? orig.size() : i + 1; }
    else { i = orig.find(L' '); if (i == std::wstring::npos) i = orig.size(); }
    cl += orig.substr(i);
    cl += L" --after-pid " + std::to_wstring(GetCurrentProcessId()) + L" --restarts " + std::to_wstring(g_restarts + 1);
    STARTUPINFOW si{}; si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe, &cl[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}

inline DWORD WINAPI threadMain(LPVOID) {
    ULONGLONG lastWake = GetTickCount64(), graceUntil = 0;
    while (!stop.load()) {
        Sleep(500);
        ULONGLONG now = GetTickCount64();
        if (now - lastWake > 3000) graceUntil = now + (ULONGLONG)g_limitSec * 1000;   // the whole machine slept or was throttled: not our freeze
        lastWake = now;
        if (now < graceUntil || modal.load() > 0 || IsDebuggerPresent()) continue;
        ULONGLONG b = beat.load();
        if (!b) continue;
        double age = (double)(now - b) / 1000.0;
        ULONGLONG ws = wantedSince.load();
        double starved = ws ? (double)(now - ws) / 1000.0 : 0;
        const char* why = nullptr; double a = 0;
        if (age >= g_limitSec) { why = "window thread stopped responding"; a = age; }
        else if (starved >= g_limitSec * 2) { why = "a redraw has been needed and not done (compositor stalled)"; a = starved; }
        if (!why) continue;
        report(why, a);
        if (g_action == 1 && g_restarts < 3) restartSelf();
        if (g_action != 0) TerminateProcess(GetCurrentProcess(), 0xFA0D);
        graceUntil = now + 60000;   // action "none": say it once a minute at most
    }
    return 0;
}

inline void start(int seconds, int action, int restarts) {
    g_limitSec = seconds; g_action = action; g_restarts = restarts; g_uiThread = GetCurrentThreadId();
    if (seconds <= 0) return;
    pulse();
    HANDLE t = CreateThread(nullptr, 0, threadMain, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

} // namespace fxwatch
