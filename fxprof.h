// fxprof.h - a small built-in profiler. Off unless fauxdwm is started with --profile.
//
// When on, it measures what each part of the pipeline costs and writes a report to
// %TEMP%\fauxdwm-profile.txt every two seconds (and into the Ctrl+Alt+F10 debug dump). Each row says how many
// times per second the thing ran, how long it took on average and at worst, and its "load": milliseconds spent
// per second of wall time (100 ms/s = 10 % of one core or of the GPU). Sort by load to see what to fix first.
#pragma once
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace fxprof {

inline bool on = false;

// timed things: CPU = measured with QueryPerformanceCounter on the thread, GPU = measured with timestamp queries
enum Id {
    CpuTick,        // one whole 16 ms timer tick that did any work
    CpuPoll,        // taking captured frames out of the capture pools and queueing the copies
    CpuRenderGpu,   // building the scene description and calling the compositor
    CpuDecor,       // drawing each window's frame art on the CPU (only when its look changed)
    CpuComp,        // the compositor's render(): CPU side of recording and submitting the frame
    CpuPresent,     // inside Present(): large values mean the GPU or the desktop compositor is the limit
    CpuInputBuild,  // rebuilding the invisible input layer (clear + hit-test shapes)
    CpuInputUpload, // UpdateLayeredWindow of that layer
    CpuScan,        // scan(): enumerating windows, measuring frames (the three rows below are parts of it)
    ScanEnum,       //   EnumWindows
    ScanProbe,      //   asking each window about its title bar and client area (talks to the other program's thread)
    ScanLayout,     //   fitting the theme's frame to each window
    GpuCapture,     // copying captured window frames into our textures
    GpuClearWall,   // clearing the scene and mask, painting the wallpaper
    GpuBlur,        // dual-Kawase blur passes (all glass windows)
    GpuWindows,     // drawing the windows' frames and contents
    GpuPresentPass, // the final pass into the swap chain
    FrameGap,       // time between presented frames
    IdCount
};
static const char* const idName[IdCount] = {
    "tick (whole)", "poll captures (cpu)", "renderGpu (cpu)", "frame art (cpu)", "compositor render (cpu)", "Present() (cpu wait)",
    "input layer build (cpu)", "input layer UpdateLayeredWindow", "scan() windows (cpu)", "  scan: EnumWindows", "  scan: probing windows", "  scan: theme layout",
    "capture copy (gpu)", "clear + wallpaper (gpu)", "blur (gpu)", "window draw (gpu)", "present pass (gpu)", "gap between frames"
};
static bool idIsGpu(int i) { return i >= GpuCapture && i <= GpuPresentPass; }

enum Cnt { CRender, CRenderSkipped, CRenderGpu, CFrames, CCapFrames, CBlurPasses, CDrawCalls, CCopyMPix, CntCount };
static const char* const cntName[CntCount] = {
    "render() calls", "  of which skipped (nothing changed)", "renderGpu() calls", "frames presented", "captured frames copied",
    "blur passes", "draw calls", "megapixels copied from captures"
};

struct Stat { double sum = 0, max = 0; unsigned n = 0; };
inline Stat cur[IdCount], snap[IdCount];
inline double ccur[CntCount], csnap[CntCount];
inline double winStart = 0, winLen = 1000;
inline int nWindows = 0, nGlass = 0, nCaptures = 0, canvasW = 0, canvasH = 0;
inline std::string lastReport;

inline double nowMs() {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}
inline void add(Id i, double ms) { Stat& s = cur[i]; s.sum += ms; s.n++; if (ms > s.max) s.max = ms; }
inline void count(Cnt c, double n = 1) { ccur[c] += n; }

struct Scope {
    Id id; double t0;
    explicit Scope(Id i) : id(i), t0(on ? nowMs() : 0) {}
    ~Scope() { if (on) add(id, nowMs() - t0); }
    Scope(const Scope&) = delete; Scope& operator=(const Scope&) = delete;
};

inline std::string build(const std::string& extra) {
    std::string s;
    char b[300];
    snprintf(b, sizeof b, "fauxdwm profile  window %.1f s   canvas %dx%d   themed windows %d   glass windows %d   captures %d\r\n\r\n",
             winLen / 1000.0, canvasW, canvasH, nWindows, nGlass, nCaptures);
    s += b;
    const double secs = winLen / 1000.0;
    auto rows = [&](bool gpu) {
        std::vector<int> order;
        for (int i = 0; i < IdCount; i++) if (idIsGpu(i) == gpu && i != FrameGap && snap[i].n) order.push_back(i);
        std::sort(order.begin(), order.end(), [&](int a, int c) { return snap[a].sum > snap[c].sum; });
        snprintf(b, sizeof b, "%-36s %9s %9s %9s %12s\r\n", gpu ? "GPU (per frame)" : "CPU", "per sec", "avg ms", "max ms", "load ms/s");
        s += b;
        for (int i : order) {
            const Stat& t = snap[i];
            snprintf(b, sizeof b, "%-36s %9.1f %9.3f %9.3f %12.1f\r\n", idName[i], t.n / secs, t.sum / t.n, t.max, t.sum / secs);
            s += b;
        }
        if (order.empty()) s += "  (nothing measured)\r\n";
        s += "\r\n";
    };
    rows(false);
    rows(true);
    const Stat& g = snap[FrameGap];
    if (g.n) {
        snprintf(b, sizeof b, "frames: %.1f per second, gap avg %.2f ms, worst %.2f ms\r\n\r\n", g.n / secs, g.sum / g.n, g.max);
        s += b;
    }
    s += "counters per second\r\n";
    for (int i = 0; i < CntCount; i++) { snprintf(b, sizeof b, "  %-40s %10.1f\r\n", cntName[i], csnap[i] / secs); s += b; }
    // the three costs that matter most, in plain words
    std::vector<int> all;
    for (int i = 0; i < IdCount; i++) if (i != FrameGap && i != CpuTick && snap[i].n) all.push_back(i);
    std::sort(all.begin(), all.end(), [&](int a, int c) { return snap[a].sum > snap[c].sum; });
    s += "\r\nlargest loads: ";
    for (size_t i = 0; i < all.size() && i < 3; i++) { snprintf(b, sizeof b, "%s%s (%.0f ms/s)", i ? ", " : "", idName[all[i]], snap[all[i]].sum / secs); s += b; }
    s += "\r\n";
    if (!extra.empty()) s += "\r\n" + extra;
    return s;
}

// Call often (every timer tick). Every two seconds it freezes the numbers, writes the report file and starts a new window.
template <class F> inline void tick(F extraFn) {
    if (!on) return;
    const double t = nowMs();
    if (!winStart) { winStart = t; return; }
    if (t - winStart < 2000) return;
    winLen = t - winStart; winStart = t;
    for (int i = 0; i < IdCount; i++) { snap[i] = cur[i]; cur[i] = Stat{}; }
    for (int i = 0; i < CntCount; i++) { csnap[i] = ccur[i]; ccur[i] = 0; }
    lastReport = build(extraFn());
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring path = std::wstring(tmp) + L"fauxdwm-profile.txt";
    if (FILE* f = _wfopen(path.c_str(), L"wb")) { fputs(lastReport.c_str(), f); fclose(f); }
}

} // namespace fxprof
