// fauxwm.cpp - the Linux / X11 edition of fauxdwm: a reparenting window manager whose title bars and
// borders come from the same theme engines (xfwm4, Metacity, Openbox, GTK colours, Windows .msstyles
// from XP to 11). When the X server supports compositing, fauxwm is also the compositing manager:
// it composites with XRender, adds soft shadows and blurs what lies behind glass frames.
#include "fxthemes.h"
#include "fxplat_x11.h"

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/Xresource.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <X11/extensions/Xrender.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/shape.h>
#include <X11/extensions/Xrandr.h>

#include <cstdarg>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <list>
#include <set>

// ------------------------------------------------------------------ state ---

static Display* dpy; static int scr; static Window root;
static int scrW, scrH;
static Visual* vis32; static Colormap cmap32; static int depthDef;
static bool g_comp = false;       // compositing is active
static bool g_wantComp = true, g_wantShadow = true, g_wantBlur = true;
static int g_dpi = 96;
static int g_titleH96 = 31;       // the height a native caption would have (96 dpi); engines size their title bar from it
static std::string g_themeDir, g_prefer, g_wallpaper, g_term;
static uint32_t g_bgColor = 0x1b2838;
static bool g_replace = false, g_quit = false, g_reload = false, g_verbose = false;
static std::unique_ptr<Engine> g_engine;
static int g_engineGen = 0;

static int evShapeBase = -1, evDamageBase = -1, evRandrBase = -1, evFixesBase = -1;
static bool haveShape, haveRandr;

enum AtomId {
    A_WM_PROTOCOLS, A_WM_DELETE_WINDOW, A_WM_TAKE_FOCUS, A_WM_STATE, A_WM_CHANGE_STATE, A_UTF8,
    A_NET_SUPPORTED, A_NET_SUPPORTING, A_NET_CLIENT_LIST, A_NET_CLIENT_STACK, A_NET_ACTIVE, A_NET_NUM_DESK, A_NET_CUR_DESK,
    A_NET_DESK_GEOM, A_NET_DESK_VIEW, A_NET_WORKAREA, A_NET_WM_NAME, A_NET_WM_ICON, A_NET_WM_STATE, A_NET_WM_STATE_FULLSCREEN,
    A_NET_WM_STATE_MAXV, A_NET_WM_STATE_MAXH, A_NET_WM_STATE_HIDDEN, A_NET_WM_STATE_ABOVE, A_NET_WM_STATE_BELOW,
    A_NET_WM_STATE_FOCUSED, A_NET_WM_STATE_SKIP_TASKBAR, A_NET_WM_TYPE, A_TYPE_DESKTOP, A_TYPE_DOCK, A_TYPE_TOOLBAR,
    A_TYPE_MENU, A_TYPE_UTILITY, A_TYPE_SPLASH, A_TYPE_DIALOG, A_TYPE_DROPDOWN, A_TYPE_POPUP, A_TYPE_TOOLTIP,
    A_TYPE_NOTIFICATION, A_TYPE_COMBO, A_TYPE_DND, A_TYPE_NORMAL, A_NET_FRAME_EXTENTS, A_NET_CLOSE, A_NET_MOVERESIZE_WINDOW,
    A_NET_WM_MOVERESIZE, A_NET_REQUEST_FRAME_EXTENTS, A_NET_STRUT, A_NET_STRUT_PARTIAL, A_NET_ALLOWED_ACTIONS,
    A_MOTIF_HINTS, A_GTK_FRAME_EXTENTS, A_WM_S0, A_NET_CM_S0, A_MANAGER, A_XROOTPMAP, A_ESETROOT, A_NET_WM_PID,
    A_NET_WM_OPACITY, A_COUNT
};
static const char* atomNames[A_COUNT] = {
    "WM_PROTOCOLS", "WM_DELETE_WINDOW", "WM_TAKE_FOCUS", "WM_STATE", "WM_CHANGE_STATE", "UTF8_STRING",
    "_NET_SUPPORTED", "_NET_SUPPORTING_WM_CHECK", "_NET_CLIENT_LIST", "_NET_CLIENT_LIST_STACKING", "_NET_ACTIVE_WINDOW",
    "_NET_NUMBER_OF_DESKTOPS", "_NET_CURRENT_DESKTOP", "_NET_DESKTOP_GEOMETRY", "_NET_DESKTOP_VIEWPORT", "_NET_WORKAREA",
    "_NET_WM_NAME", "_NET_WM_ICON", "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN", "_NET_WM_STATE_MAXIMIZED_VERT",
    "_NET_WM_STATE_MAXIMIZED_HORZ", "_NET_WM_STATE_HIDDEN", "_NET_WM_STATE_ABOVE", "_NET_WM_STATE_BELOW", "_NET_WM_STATE_FOCUSED",
    "_NET_WM_STATE_SKIP_TASKBAR", "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DESKTOP", "_NET_WM_WINDOW_TYPE_DOCK",
    "_NET_WM_WINDOW_TYPE_TOOLBAR", "_NET_WM_WINDOW_TYPE_MENU", "_NET_WM_WINDOW_TYPE_UTILITY", "_NET_WM_WINDOW_TYPE_SPLASH",
    "_NET_WM_WINDOW_TYPE_DIALOG", "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU", "_NET_WM_WINDOW_TYPE_POPUP_MENU",
    "_NET_WM_WINDOW_TYPE_TOOLTIP", "_NET_WM_WINDOW_TYPE_NOTIFICATION", "_NET_WM_WINDOW_TYPE_COMBO", "_NET_WM_WINDOW_TYPE_DND",
    "_NET_WM_WINDOW_TYPE_NORMAL", "_NET_FRAME_EXTENTS", "_NET_CLOSE_WINDOW", "_NET_MOVERESIZE_WINDOW", "_NET_WM_MOVERESIZE",
    "_NET_REQUEST_FRAME_EXTENTS", "_NET_WM_STRUT", "_NET_WM_STRUT_PARTIAL", "_NET_WM_ALLOWED_ACTIONS", "_MOTIF_WM_HINTS",
    "_GTK_FRAME_EXTENTS", "WM_S0", "_NET_WM_CM_S0", "MANAGER", "_XROOTPMAP_ID", "ESETROOT_PMAP_ID", "_NET_WM_PID",
    "_NET_WM_WINDOW_OPACITY"};
static Atom atoms[A_COUNT];
static inline Atom AT(AtomId i) { return atoms[i]; }

static void logf_(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char* fmt, ...) {
    if (!g_verbose) return;
    va_list ap; va_start(ap, fmt); fprintf(stderr, "fauxwm: "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n"); va_end(ap);
}

static bool g_redirectFailed = false;
static int xerrIgnore(Display*, XErrorEvent* e) {
    if (g_verbose && e->error_code != BadWindow) fprintf(stderr, "fauxwm: X error code=%d request=%d minor=%d res=0x%lx\n", e->error_code, e->request_code, e->minor_code, e->resourceid);
    return 0;
}
static int xerrStartup(Display*, XErrorEvent* e) { if (e->error_code == BadAccess) g_redirectFailed = true; return 0; }


// ---- profiler (--profile): CPU timers around the hot paths, written to /tmp/fauxwm-profile.txt every 2 s
static bool g_forceGlass = false;
namespace prof {
enum Id { Ev, EvDamage, Paint, PaintBg, PaintShadow, PaintBlur, PaintWin, PaintCopy, PaintSync, Draw, DrawEngine, DrawVis, DrawMask, DrawUpload, DrawSync, NID };
enum Cnt { cDamage, cMotion, cExpose, cPaintPx, cDrawBytes, cGlassRepaintGrow, NCNT };
static const char* idName[NID] = {"event (all)", "  damage event", "compPaint", "  background", "  shadow", "  blur-behind", "  window composite", "  copy to screen", "  XSync after paint", "drawClient", "  engine draw", "  solid-box scan", "  glass mask", "  XPutImage", "  XSync after upload"};
static const char* cntName[NCNT] = {"damage events", "motion events", "expose events", "painted pixels", "bytes uploaded", "glass-growth repaints"};
static bool on = false;
static double sum[NID], mx[NID]; static uint64_t n[NID]; static uint64_t cnt[NCNT];
static uint64_t t0 = 0;
static inline uint64_t us() { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000ull + ts.tv_nsec / 1000; }
static void (*syncFn)() = nullptr;
struct Scope { Id id; uint64_t s; bool sy; Scope(Id i, bool sync = false) : id(i), s(on ? us() : 0), sy(sync) {} ~Scope() { if (!on) return; if (sy && syncFn) syncFn(); double d = (us() - s) / 1000.0; sum[id] += d; if (d > mx[id]) mx[id] = d; n[id]++; } };
static inline void add(Cnt c, uint64_t v = 1) { if (on) cnt[c] += v; }
static void report(int scrW, int scrH) {
    if (!on) return;
    uint64_t now = us(); if (!t0) t0 = now;
    if (now - t0 < 2000000) return;
    double secs = (now - t0) / 1e6;
    FILE* f = fopen("/tmp/fauxwm-profile.txt", "w"); if (!f) return;
    fprintf(f, "fauxwm profile, %.1f s window, screen %dx%d\n", secs, scrW, scrH);
    fprintf(f, "%-24s %8s %9s %9s %10s\n", "scope", "per sec", "avg ms", "max ms", "load ms/s");
    for (int i = 0; i < NID; i++) if (n[i]) fprintf(f, "%-24s %8.1f %9.3f %9.3f %10.1f\n", idName[i], n[i] / secs, sum[i] / n[i], mx[i], sum[i] / secs);
    fprintf(f, "\n");
    for (int i = 0; i < NCNT; i++) fprintf(f, "%-24s %12.1f per sec\n", cntName[i], cnt[i] / secs);
    fclose(f);
    memset(sum, 0, sizeof sum); memset(mx, 0, sizeof mx); memset(n, 0, sizeof n); memset(cnt, 0, sizeof cnt);
    t0 = now;
}
}
static uint64_t nowMs() { struct timeval tv; gettimeofday(&tv, nullptr); return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000; }

// ---- property helpers
static bool getProp(Window w, Atom prop, Atom type, std::vector<long>& out, int maxItems = 4096) {
    Atom at; int fmt; unsigned long n, after; unsigned char* data = nullptr;
    out.clear();
    if (XGetWindowProperty(dpy, w, prop, 0, maxItems, False, type, &at, &fmt, &n, &after, &data) != Success || !data) return false;
    bool ok = (type == AnyPropertyType || at == type) && fmt != 0;
    if (ok) { out.assign((long*)data, (long*)data + n); }
    XFree(data);
    return ok && !out.empty();
}
static std::string getTextProp(Window w, Atom prop, Atom type) {
    Atom at; int fmt; unsigned long n, after; unsigned char* data = nullptr;
    std::string r;
    if (XGetWindowProperty(dpy, w, prop, 0, 1024, False, type, &at, &fmt, &n, &after, &data) == Success && data) {
        if (fmt == 8) r.assign((char*)data, n);
        XFree(data);
    }
    return r;
}
static void setCardinals(Window w, Atom prop, const long* v, int n) { XChangeProperty(dpy, w, prop, XA_CARDINAL, 32, PropModeReplace, (unsigned char*)v, n); }
static void setWindows(Window w, Atom prop, const Window* v, int n) { XChangeProperty(dpy, w, prop, XA_WINDOW, 32, PropModeReplace, (unsigned char*)v, n); }
static void setAtoms(Window w, Atom prop, const Atom* v, int n) { XChangeProperty(dpy, w, prop, XA_ATOM, 32, PropModeReplace, (unsigned char*)v, n); }
static void sendClientMsg(Window w, Atom type, long a, long b = 0, long c = 0, long d = 0) {
    XEvent ev; memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage; ev.xclient.window = w; ev.xclient.message_type = type; ev.xclient.format = 32;
    ev.xclient.data.l[0] = a; ev.xclient.data.l[1] = b; ev.xclient.data.l[2] = c; ev.xclient.data.l[3] = d;
    XSendEvent(dpy, w, False, NoEventMask, &ev);
}
