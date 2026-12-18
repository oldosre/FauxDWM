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

// ---------------------------------------------------------------- clients ---

struct Client {
    Window win = 0, frame = 0;
    int x = 0, y = 0, w = 100, h = 100;     // the client's rectangle, root coordinates
    int fx = 0, fy = 0, fw = 0, fh = 0;     // the frame's rectangle
    int offL = 0, offT = 0;                 // where the client sits inside the frame
    bool framed = false, mapped = false, iconic = false, maximized = false, fullscreen = false;
    bool above = false, below = false, dock = false, desktop = false, tool = false, dialog = false, active = false;
    bool csd = false;                       // draws its own decorations (GTK client-side)
    bool wantsFocus = true, takeFocusProto = false, deleteProto = false;
    int ignoreUnmap = 0;
    std::wstring title;
    Image iconImg; bool realIcon = false;
    Window transientFor = 0;
    XSizeHints nh{}; long nhFlags = 0;
    int sx = 0, sy = 0, sw = 0, sh = 0;     // geometry to return to
    FrameIn in; FrameOut out;
    Image buf;
    int hover = P_NONE, pressed = P_NONE;
    int curPart = -2;
    GC gc = 0;
    bool glass = false; Pixmap glassPm = 0; Picture glassPic = 0; int glassW = 0, glassH = 0;
    long maskKey[11] = {0};                 // what the glass mask was last built from; an unchanged mask is not rebuilt
    int upKey[6] = {0};                     // frame size and hole of the last upload; with the same ones only the frame ring is sent
    bool shapeStale = true;
    IRect vis;                              // the part of the frame image that is actually solid (frame coordinates)
    long strut[12] = {0}; bool hasStrut = false;
    uint32_t opacity = 0xffffffffu;
    int gen = -1;
    bool canResize() const {
        if (fullscreen) return false;
        if ((nhFlags & PMinSize) && (nhFlags & PMaxSize) && nh.min_width >= nh.max_width && nh.min_height >= nh.max_height) return false;
        return true;
    }
};
static std::vector<Client*> g_clients;      // in the order they were managed
static Client* g_active = nullptr;
static Image g_defaultIcon;
static Cursor g_cur[16], g_curMove, g_curArrow;
static Window g_wmCheck;

static Client* findWin(Window w) { for (Client* c : g_clients) if (c->win == w) return c; return nullptr; }
static Client* findFrame(Window w) { for (Client* c : g_clients) if (c->frame && c->frame == w) return c; return nullptr; }
static Client* findAny(Window w) { Client* c = findFrame(w); return c ? c : findWin(w); }
static inline Window topWin(const Client* c) { return c->frame ? c->frame : c->win; }

static void makeDefaultIcon() {
    g_defaultIcon.alloc(16, 16);
    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
        bool edge = x == 0 || y == 0 || x == 15 || y == 15 || y == 4;
        uint32_t c = y < 4 || (x == 0 || x == 15) ? 0xff3a6ea5 : edge ? 0xff56616e : 0xfff4f6f8;
        if (x < 1 && y < 1) c = 0;
        g_defaultIcon.px[y * 16 + x] = c;
    }
}

// ---- monitors and the work area
struct Mon { IRect r; };
static std::vector<Mon> g_mons;
static IRect g_work; // whole screen minus docks' struts
static void updateMonitors() {
    g_mons.clear();
    if (haveRandr) {
        int n = 0;
        XRRMonitorInfo* mi = XRRGetMonitors(dpy, root, True, &n);
        if (mi) { for (int i = 0; i < n; i++) g_mons.push_back(Mon{IRect{mi[i].x, mi[i].y, mi[i].x + mi[i].width, mi[i].y + mi[i].height}}); XRRFreeMonitors(mi); }
    }
    if (g_mons.empty()) g_mons.push_back(Mon{IRect{0, 0, scrW, scrH}});
}
static void updateWorkArea() {
    long l = 0, r = 0, t = 0, b = 0;
    for (Client* c : g_clients) if (c->hasStrut && c->mapped) {
        l = std::max(l, c->strut[0]); r = std::max(r, c->strut[1]); t = std::max(t, c->strut[2]); b = std::max(b, c->strut[3]);
    }
    g_work = IRect{(int)l, (int)t, scrW - (int)r, scrH - (int)b};
    if (g_work.empty()) g_work = IRect{0, 0, scrW, scrH};
    long wa[4] = {g_work.l, g_work.t, g_work.w(), g_work.h()};
    setCardinals(root, AT(A_NET_WORKAREA), wa, 4);
}
// the work area of the monitor that holds (px,py)
static IRect workAreaAt(int px, int py) {
    const Mon* best = &g_mons[0];
    for (const Mon& m : g_mons) if (m.r.has(px, py)) { best = &m; break; }
    IRect r = isect(best->r, g_work);
    return r.empty() ? best->r : r;
}

// ------------------------------------------------------------- frame layout ---

static void setFrameIn(Client* c) {
    FrameIn& in = c->in;
    in.dpi = g_dpi;
    in.nativeTitleH = (int)std::lround(g_titleH96 * g_dpi / 96.0);
    // real screen coordinates: styles pin their glass reflection to the screen, as Windows does
    in.inner = IRect{c->x, c->y, c->x + c->w, c->y + c->h};
    in.nativeVis = in.inner;
    in.active = c->active; in.maximized = c->maximized; in.tool = c->tool;
    in.rtl = in.rtlReading = false;
    in.resizable = c->canResize() && !c->maximized;
    in.hasClose = true;
    in.hasIcon = !c->tool;
    in.hasMinMax = !c->tool && !c->dialog;
    in.minEn = true; in.maxEn = c->canResize();
    in.closeEn = true;
    in.title = c->title;
    in.icon = c->realIcon ? (void*)&c->iconImg : (void*)&g_defaultIcon;
    in.hover = c->hover; in.pressed = c->pressed;
}
static void computeFrame(Client* c) {
    if (!c->framed) { c->offL = c->offT = 0; c->fx = c->x; c->fy = c->y; c->fw = c->w; c->fh = c->h; return; }
    setFrameIn(c);
    c->out = FrameOut();
    if (c->fullscreen) {
        c->out.outer = c->in.inner;
    } else g_engine->layout(c->in, c->out);
    const IRect& o = c->out.outer; const IRect& in = c->in.inner;
    c->offL = in.l - o.l; c->offT = in.t - o.t;
    c->fx = c->x - c->offL; c->fy = c->y - c->offT; c->fw = o.w(); c->fh = o.h();
}

static void sendConfigureNotify(Client* c) {
    XConfigureEvent ev; memset(&ev, 0, sizeof ev);
    ev.type = ConfigureNotify; ev.event = c->win; ev.window = c->win;
    ev.x = c->x; ev.y = c->y; ev.width = c->w; ev.height = c->h; ev.border_width = 0; ev.above = None; ev.override_redirect = False;
    XSendEvent(dpy, c->win, False, StructureNotifyMask, (XEvent*)&ev);
}
static void setFrameExtents(Client* c) {
    long e[4] = {c->offL, c->framed ? c->fw - c->offL - c->w : 0, c->offT, c->framed ? c->fh - c->offT - c->h : 0};
    setCardinals(c->win, AT(A_NET_FRAME_EXTENTS), e, 4);
}

// ---- drawing a frame into its window
static void freeGlassMask(Client* c) {
    if (c->glassPic) { XRenderFreePicture(dpy, c->glassPic); c->glassPic = 0; }
    if (c->glassPm) { XFreePixmap(dpy, c->glassPm); c->glassPm = 0; }
    c->maskKey[0] = 0;
}
static void uploadGlassMask(Client* c, int radius) {
    int W = c->buf.w, H = c->buf.h;
    if (!c->glassPm || c->glassW != W || c->glassH != H) {
        freeGlassMask(c);
        c->glassPm = XCreatePixmap(dpy, root, W, H, 8);
        XRenderPictFormat* f = XRenderFindStandardFormat(dpy, PictStandardA8);
        c->glassPic = XRenderCreatePicture(dpy, c->glassPm, f, 0, nullptr);
        c->glassW = W; c->glassH = H;
    }
    // Glass lies inside the visible (rounded) window and outside the client's hole. Alpha of the frame art is
    // no guide to that: glass is translucent by design, and the art's soft outer glow is not glass at all.
    std::vector<unsigned char> m((size_t)W * H, 0);
    IRect hole{c->in.inner.l - c->out.outer.l, c->in.inner.t - c->out.outer.t, c->in.inner.r - c->out.outer.l, c->in.inner.b - c->out.outer.t};
    const IRect v = c->vis;
    long key[11] = {1, W, H, hole.l, hole.t, hole.r, hole.b, v.l, v.t, v.r, v.b};
    key[0] = 1 + radius * 4096L;
    if (c->glassPm && c->glassW == W && c->glassH == H && memcmp(key, c->maskKey, sizeof key) == 0) return; // same mask as last time
    memcpy(c->maskKey, key, sizeof key);
    const float R = (float)std::min(radius, std::min(v.w(), v.h()) / 2), hx = v.w() * 0.5f, hy = v.h() * 0.5f, cx = v.l + hx, cy = v.t + hy;
    for (int y = std::max(v.t, 0); y < std::min(v.b, H); y++) for (int x = std::max(v.l, 0); x < std::min(v.r, W); x++) {
        if (hole.has(x, y)) continue;
        float qx = std::fabs(x + 0.5f - cx) - (hx - R), qy = std::fabs(y + 0.5f - cy) - (hy - R);
        float d = std::sqrt(std::max(qx, 0.0f) * std::max(qx, 0.0f) + std::max(qy, 0.0f) * std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - R;
        m[(size_t)y * W + x] = (unsigned char)std::lround(255 * std::clamp(0.5f - d, 0.0f, 1.0f));
    }
    XImage* im = XCreateImage(dpy, DefaultVisual(dpy, scr), 8, ZPixmap, 0, (char*)m.data(), W, H, 8, W);
    GC gc = XCreateGC(dpy, c->glassPm, 0, nullptr);
    XPutImage(dpy, c->glassPm, gc, im, 0, 0, 0, 0, W, H);
    XFreeGC(dpy, gc); im->data = nullptr; XDestroyImage(im);
}
// Without compositing the frame is an opaque window; its rounded corners are cut with the Shape extension.
static void updateShape(Client* c) {
    if (!haveShape) return;
    int W = c->buf.w, H = c->buf.h, stride = (W + 7) / 8;
    std::vector<unsigned char> bits((size_t)stride * H, 0);
    IRect hole{c->in.inner.l - c->out.outer.l, c->in.inner.t - c->out.outer.t, c->in.inner.r - c->out.outer.l, c->in.inner.b - c->out.outer.t};
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++)
        if (hole.has(x, y) || (c->buf.px[(size_t)y * W + x] >> 24) >= 128) bits[(size_t)y * stride + x / 8] |= (unsigned char)(1 << (x % 8));
    Pixmap pm = XCreateBitmapFromData(dpy, c->frame, (const char*)bits.data(), W, H);
    XShapeCombineMask(dpy, c->frame, ShapeBounding, 0, 0, pm, ShapeSet);
    XFreePixmap(dpy, pm);
}
static void drawClient(Client* c) {
    if (!c->framed || !c->mapped || c->iconic || c->fullscreen || !c->frame) return;
    setFrameIn(c);
    FrameOut out; g_engine->layout(c->in, out);
    if (out.outer.w() != c->fw || out.outer.h() != c->fh) { // the engine now wants another size (state change)
        c->out = out;
        c->offL = c->in.inner.l - out.outer.l; c->offT = c->in.inner.t - out.outer.t;
        c->fx = c->x - c->offL; c->fy = c->y - c->offT; c->fw = out.outer.w(); c->fh = out.outer.h();
        XMoveResizeWindow(dpy, c->frame, c->fx, c->fy, c->fw, c->fh);
        XMoveResizeWindow(dpy, c->win, c->offL, c->offT, c->w, c->h);
        c->shapeStale = true;
    }
    c->out = out;
    int W = c->fw, H = c->fh;
    c->buf.alloc(W, H);
    prof::Scope pDraw(prof::Draw);
    Surface s = surfaceOf(c->buf, out.outer.l, out.outer.t);
    { prof::Scope p(prof::DrawEngine); g_engine->draw(s, c->in, c->out); }
    { prof::Scope p(prof::DrawVis); // bounding box of the solid pixels: shadows follow the visible window, not the window's rectangle
        auto rowSolid = [&](int y) { int n = 0, need = std::min(W / 3, 24); for (int x = 0; x < W; x++) if ((c->buf.px[(size_t)y * W + x] >> 24) >= 128 && ++n >= need) return true; return false; };
        auto colSolid = [&](int x) { int n = 0, need = std::min(H / 3, 24); for (int y = 0; y < H; y++) if ((c->buf.px[(size_t)y * W + x] >> 24) >= 128 && ++n >= need) return true; return false; };
        int t = 0, bt = H, l = 0, r = W;
        while (t < H && !rowSolid(t)) t++;
        while (bt > t && !rowSolid(bt - 1)) bt--;
        while (l < W && !colSolid(l)) l++;
        while (r > l && !colSolid(r - 1)) r--;
        c->vis = IRect{l, t, r, bt};
    }
    if (g_forceGlass) for (uint32_t& px : c->buf.px) { uint32_t a = (px >> 24) * 90 / 255, rr = ((px >> 16) & 255) * 90 / 255, gg = ((px >> 8) & 255) * 90 / 255, bb = (px & 255) * 90 / 255; px = (a << 24) | (rr << 16) | (gg << 8) | bb; } // test switch: make the frame art translucent so the blur shows
    GlassSpec gs = g_engine->glass(c->in, c->out);
    if (g_forceGlass && !gs.on) { gs.on = true; gs.radius = std::max(1, (int)(8 * g_dpi / 96.0)); } // developer switch for testing the blur path without an Aero style
    c->glass = g_comp && g_wantBlur && gs.on;
    if (c->glass) { prof::Scope p(prof::DrawMask); uploadGlassMask(c, gs.radius + 2); }
    if (!c->gc) c->gc = XCreateGC(dpy, c->frame, 0, nullptr);
    if (g_comp) {
        prof::Scope p(prof::DrawUpload);
        XImage* im = XCreateImage(dpy, vis32, 32, ZPixmap, 0, (char*)c->buf.px.data(), W, H, 32, W * 4);
        // The client window sits in the hole, so when nothing about the frame's size or hole changed only the
        // ring around it needs to be sent; otherwise the whole image goes (a new window area has no contents yet).
        IRect hl{std::clamp(c->in.inner.l - out.outer.l, 0, W), std::clamp(c->in.inner.t - out.outer.t, 0, H), std::clamp(c->in.inner.r - out.outer.l, 0, W), std::clamp(c->in.inner.b - out.outer.t, 0, H)};
        int key[6] = {W, H, hl.l, hl.t, hl.r, hl.b};
        auto put = [&](int x, int y, int w, int h) { if (w <= 0 || h <= 0) return; XPutImage(dpy, c->frame, c->gc, im, x, y, x, y, w, h); prof::add(prof::cDrawBytes, (uint64_t)w * h * 4); };
        if (memcmp(key, c->upKey, sizeof key) == 0 && !hl.empty()) {
            put(0, 0, W, hl.t); put(0, hl.b, W, H - hl.b); put(0, hl.t, hl.l, hl.b - hl.t); put(hl.r, hl.t, W - hl.r, hl.b - hl.t);
        } else { put(0, 0, W, H); memcpy(c->upKey, key, sizeof key); }
        im->data = nullptr; XDestroyImage(im);
        if (prof::on) { prof::Scope q(prof::DrawSync); XSync(dpy, False); }
    } else {
        std::vector<uint32_t> tmp(c->buf.px.size());
        for (size_t i = 0; i < tmp.size(); i++) {
            uint32_t p = c->buf.px[i], a = p >> 24;
            if (a == 255) tmp[i] = p;
            else if (a == 0) tmp[i] = 0;
            else { auto un = [&](uint32_t v) { return std::min<uint32_t>(255, (v * 255 + a / 2) / a); }; tmp[i] = 0xff000000u | (un((p >> 16) & 255) << 16) | (un((p >> 8) & 255) << 8) | un(p & 255); }
        }
        XImage* im = XCreateImage(dpy, DefaultVisual(dpy, scr), depthDef, ZPixmap, 0, (char*)tmp.data(), W, H, 32, W * 4);
        XPutImage(dpy, c->frame, c->gc, im, 0, 0, 0, 0, W, H);
        im->data = nullptr; XDestroyImage(im);
        if (c->shapeStale) { updateShape(c); c->shapeStale = false; }
    }
    XFlush(dpy);
}

// ---------------------------------------------------------------- EWMH bits ---

static void stackingBottomToTop(std::vector<Window>& out) {
    Window r, p, *ch = nullptr; unsigned n = 0;
    out.clear();
    if (XQueryTree(dpy, root, &r, &p, &ch, &n) && ch) { out.assign(ch, ch + n); XFree(ch); }
}
static void updateClientLists() {
    std::vector<Window> a, st, all;
    for (Client* c : g_clients) if (!c->dock || true) a.push_back(c->win);
    stackingBottomToTop(all);
    for (Window w : all) if (Client* c = findAny(w)) st.push_back(c->win);
    setWindows(root, AT(A_NET_CLIENT_LIST), a.data(), (int)a.size());
    setWindows(root, AT(A_NET_CLIENT_STACK), st.data(), (int)st.size());
}
static void setWmState(Client* c, long state) {
    long d[2] = {state, 0};
    XChangeProperty(dpy, c->win, AT(A_WM_STATE), AT(A_WM_STATE), 32, PropModeReplace, (unsigned char*)d, 2);
}
static void updateNetState(Client* c) {
    Atom st[8]; int n = 0;
    if (c->maximized) { st[n++] = AT(A_NET_WM_STATE_MAXV); st[n++] = AT(A_NET_WM_STATE_MAXH); }
    if (c->fullscreen) st[n++] = AT(A_NET_WM_STATE_FULLSCREEN);
    if (c->iconic) st[n++] = AT(A_NET_WM_STATE_HIDDEN);
    if (c->above) st[n++] = AT(A_NET_WM_STATE_ABOVE);
    if (c->below) st[n++] = AT(A_NET_WM_STATE_BELOW);
    if (c->active) st[n++] = AT(A_NET_WM_STATE_FOCUSED);
    setAtoms(c->win, AT(A_NET_WM_STATE), st, n);
}

static void applyGeometry(Client* c, bool redraw = true) {
    computeFrame(c);
    if (c->framed) {
        XMoveResizeWindow(dpy, c->frame, c->fx, c->fy, c->fw, c->fh);
        XMoveResizeWindow(dpy, c->win, c->offL, c->offT, c->w, c->h);
        c->shapeStale = true;
    } else XMoveResizeWindow(dpy, c->win, c->x, c->y, c->w, c->h);
    sendConfigureNotify(c);
    setFrameExtents(c);
    if (redraw) drawClient(c);
}

// ------------------------------------------------------------------ layers ---

// Docks stay above ordinary windows, fullscreen windows above docks.
static int layerOf(const Client* c) {
    if (c->desktop || c->below) return 0;
    if (c->fullscreen) return 4;
    if (c->dock) return 3;
    if (c->above) return 2;
    return 1;
}
static void restackLayers() {
    std::vector<Window> all; stackingBottomToTop(all);
    std::vector<std::pair<int, Window>> items;
    for (Window w : all) { Client* c = findAny(w); if (c) items.push_back({layerOf(c), w}); }
    // a stable sort keeps the existing order inside a layer; raise each window in turn
    std::stable_sort(items.begin(), items.end(), [](auto& a, auto& b) { return a.first < b.first; });
    // find the first window whose position is wrong and re-raise from there
    std::vector<Window> now; for (Window w : all) if (findAny(w)) now.push_back(w);
    bool same = true; for (size_t i = 0; i < items.size(); i++) if (now[i] != items[i].second) { same = false; break; }
    if (same) return;
    for (auto& it : items) XRaiseWindow(dpy, it.second);
}
static void raiseClient(Client* c) {
    XRaiseWindow(dpy, topWin(c));
    for (Client* t : g_clients) if (t->transientFor == c->win && t->mapped && t != c) XRaiseWindow(dpy, topWin(t));
    restackLayers();
    updateClientLists();
}

static void focusClient(Client* c);
static void markWinFull(Window id);
static void markScreen();
static void setActive(Client* c) {
    if (g_active == c) return;
    Client* old = g_active; g_active = c;
    if (old) { old->active = false; updateNetState(old); drawClient(old); markWinFull(topWin(old)); }
    if (c) { c->active = true; updateNetState(c); drawClient(c); markWinFull(topWin(c)); }
    Window w = c ? c->win : None;
    setWindows(root, AT(A_NET_ACTIVE), &w, 1);
}
static void iconify(Client* c);
static void deiconify(Client* c) {
    if (!c->iconic) return;
    c->iconic = false;
    c->ignoreUnmap = std::max(0, c->ignoreUnmap);
    if (c->frame) { XMapWindow(dpy, c->win); XMapWindow(dpy, c->frame); }
    else XMapWindow(dpy, c->win);
    setWmState(c, NormalState); updateNetState(c);
    drawClient(c);
}
static void focusClient(Client* c) {
    if (!c) { XSetInputFocus(dpy, root, RevertToPointerRoot, CurrentTime); setActive(nullptr); return; }
    if (c->iconic) deiconify(c);
    if (!c->mapped) return;
    raiseClient(c);
    if (c->wantsFocus) XSetInputFocus(dpy, c->win, RevertToPointerRoot, CurrentTime);
    if (c->takeFocusProto) sendClientMsg(c->win, AT(A_WM_PROTOCOLS), AT(A_WM_TAKE_FOCUS), CurrentTime);
    setActive(c);
}
static Client* topClient(bool visibleOnly = true) {
    std::vector<Window> all; stackingBottomToTop(all);
    for (int i = (int)all.size() - 1; i >= 0; i--) {
        Client* c = findAny(all[i]);
        if (c && c->mapped && !c->dock && !c->desktop && (!visibleOnly || !c->iconic)) return c;
    }
    return nullptr;
}
static void iconify(Client* c) {
    if (c->iconic || !c->mapped) return;
    c->iconic = true;
    if (c->frame) { c->ignoreUnmap++; XUnmapWindow(dpy, c->win); XUnmapWindow(dpy, c->frame); }
    setWmState(c, IconicState); updateNetState(c);
    XLowerWindow(dpy, topWin(c));
    if (g_active == c) { setActive(nullptr); focusClient(topClient()); }
    updateClientLists();
}
static void closeClient(Client* c) {
    if (c->deleteProto) sendClientMsg(c->win, AT(A_WM_PROTOCOLS), AT(A_WM_DELETE_WINDOW), CurrentTime);
    else XKillClient(dpy, c->win);
}
static void setMaximized(Client* c, bool on) {
    if (!c->framed || c->maximized == on || c->fullscreen) return;
    if (on && !c->canResize()) return;
    if (on) {
        c->sx = c->x; c->sy = c->y; c->sw = c->w; c->sh = c->h;
        c->maximized = true;
        IRect wa = workAreaAt(c->x + c->w / 2, c->y + c->h / 2);
        computeFrame(c);
        int ew = c->fw - c->w, eh = c->fh - c->h;
        c->w = std::max(1, wa.w() - ew); c->h = std::max(1, wa.h() - eh);
        computeFrame(c);
        c->x = wa.l + c->offL; c->y = wa.t + c->offT;
    } else {
        c->maximized = false;
        c->x = c->sx; c->y = c->sy; c->w = c->sw; c->h = c->sh;
    }
    updateNetState(c);
    markScreen();
    applyGeometry(c);
}
static void setFullscreen(Client* c, bool on) {
    if (c->fullscreen == on || c->dock || c->desktop) return;
    if (on) {
        if (!c->maximized) { c->sx = c->x; c->sy = c->y; c->sw = c->w; c->sh = c->h; }
        c->fullscreen = true;
        IRect m = g_mons[0].r;
        for (const Mon& mm : g_mons) if (mm.r.has(c->x + c->w / 2, c->y + c->h / 2)) { m = mm.r; break; }
        c->x = m.l; c->y = m.t; c->w = m.w(); c->h = m.h();
    } else {
        c->fullscreen = false;
        if (c->maximized) { c->maximized = false; setMaximized(c, true); updateNetState(c); return; }
        c->x = c->sx; c->y = c->sy; c->w = c->sw; c->h = c->sh;
    }
    updateNetState(c);
    markScreen();
    applyGeometry(c);
    if (!on) c->shapeStale = true;
    if (c->frame && !g_comp && haveShape) { if (on) XShapeCombineMask(dpy, c->frame, ShapeBounding, 0, 0, None, ShapeSet); }
    raiseClient(c);
    drawClient(c);
}

// -------------------------------------------------------- managing windows ---

static void readTitle(Client* c) {
    std::string t = getTextProp(c->win, AT(A_NET_WM_NAME), AT(A_UTF8));
    if (!t.empty()) { c->title = utf8ToW(t); return; }
    char* n = nullptr;
    if (XFetchName(dpy, c->win, &n) && n) { c->title.clear(); for (const char* p = n; *p; p++) c->title += (wchar_t)(unsigned char)*p; XFree(n); }
    else c->title.clear();
}
static void readIcon(Client* c) {
    std::vector<long> v;
    c->realIcon = false;
    if (!getProp(c->win, AT(A_NET_WM_ICON), XA_CARDINAL, v, 1 << 20)) return;
    int want = (int)std::lround(16 * g_dpi / 96.0), bestOff = -1, bestScore = 1 << 30;
    for (size_t i = 0; i + 2 <= v.size();) {
        long w = v[i], h = v[i + 1];
        if (w <= 0 || h <= 0 || i + 2 + (size_t)w * h > v.size()) break;
        int score = w >= want ? (int)(w - want) : 100000 + (int)(want - w);
        if (score < bestScore) { bestScore = score; bestOff = (int)i; }
        i += 2 + (size_t)w * h;
    }
    if (bestOff < 0) return;
    int w = (int)v[bestOff], h = (int)v[bestOff + 1];
    c->iconImg.alloc(w, h);
    for (int i = 0; i < w * h; i++) {
        uint32_t p = (uint32_t)(v[bestOff + 2 + i] & 0xffffffffu);
        c->iconImg.px[i] = premul(RGBA{(uint8_t)(p >> 16), (uint8_t)(p >> 8), (uint8_t)p, (uint8_t)(p >> 24)});
    }
    c->realIcon = true;
}
static void readStrut(Client* c) {
    std::vector<long> v;
    c->hasStrut = false;
    if (getProp(c->win, AT(A_NET_STRUT_PARTIAL), XA_CARDINAL, v) && v.size() >= 4) { for (int i = 0; i < 4; i++) c->strut[i] = v[i]; c->hasStrut = true; }
    else if (getProp(c->win, AT(A_NET_STRUT), XA_CARDINAL, v) && v.size() >= 4) { for (int i = 0; i < 4; i++) c->strut[i] = v[i]; c->hasStrut = true; }
}
static void readNormalHints(Client* c) {
    long supplied; XSizeHints h; memset(&h, 0, sizeof h);
    if (XGetWMNormalHints(dpy, c->win, &h, &supplied)) { c->nh = h; c->nhFlags = h.flags; } else c->nhFlags = 0;
}
static void readWmHints(Client* c, bool* iconicStart) {
    c->wantsFocus = true;
    if (XWMHints* wh = XGetWMHints(dpy, c->win)) {
        if (wh->flags & InputHint) c->wantsFocus = wh->input != False;
        if (iconicStart) *iconicStart = (wh->flags & StateHint) && wh->initial_state == IconicState;
        XFree(wh);
    }
}
static void readProtocols(Client* c) {
    c->takeFocusProto = c->deleteProto = false;
    Atom* pr = nullptr; int n = 0;
    if (XGetWMProtocols(dpy, c->win, &pr, &n)) {
        for (int i = 0; i < n; i++) { if (pr[i] == AT(A_WM_DELETE_WINDOW)) c->deleteProto = true; if (pr[i] == AT(A_WM_TAKE_FOCUS)) c->takeFocusProto = true; }
        XFree(pr);
    }
}
static void applyNetState(Client* c, Atom a, int action /*0 remove,1 add,2 toggle*/);

static void grabClientButtons(Client* c) {
    XGrabButton(dpy, AnyButton, AnyModifier, c->win, False, ButtonPressMask, GrabModeSync, GrabModeAsync, None, None);
}

static void constrainSize(Client* c, int& w, int& h) {
    const XSizeHints& s = c->nh;
    int bw = 0, bh = 0;
    if (c->nhFlags & PBaseSize) { bw = s.base_width; bh = s.base_height; }
    else if (c->nhFlags & PMinSize) { bw = s.min_width; bh = s.min_height; }
    if (c->nhFlags & PResizeInc) {
        int iw = std::max(s.width_inc, 1), ih = std::max(s.height_inc, 1);
        if (w > bw) w = bw + ((w - bw) / iw) * iw;
        if (h > bh) h = bh + ((h - bh) / ih) * ih;
    }
    if (c->nhFlags & PMaxSize) { if (s.max_width > 0) w = std::min(w, s.max_width); if (s.max_height > 0) h = std::min(h, s.max_height); }
    if (c->nhFlags & PMinSize) { w = std::max(w, s.min_width); h = std::max(h, s.min_height); }
    w = std::max(w, 1); h = std::max(h, 1);
}

static Client* manage(Window w, bool existing) {
    XWindowAttributes a;
    if (!XGetWindowAttributes(dpy, w, &a) || a.override_redirect || a.c_class == InputOnly) return nullptr;
    if (w == g_wmCheck) return nullptr;
    Client* c = new Client();
    c->win = w; c->x = a.x; c->y = a.y; c->w = std::max(a.width, 1); c->h = std::max(a.height, 1);
    bool iconicStart = false;
    readNormalHints(c); readWmHints(c, &iconicStart); readProtocols(c); readTitle(c); readIcon(c); readStrut(c);
    Window tr = 0; if (XGetTransientForHint(dpy, w, &tr)) c->transientFor = tr;
    // type
    std::vector<long> v; Atom type = 0;
    if (getProp(w, AT(A_NET_WM_TYPE), XA_ATOM, v)) type = (Atom)v[0];
    bool naked = false;
    if (type == AT(A_TYPE_DOCK)) { c->dock = true; naked = true; }
    else if (type == AT(A_TYPE_DESKTOP)) { c->desktop = true; naked = true; }
    else if (type == AT(A_TYPE_MENU) || type == AT(A_TYPE_DROPDOWN) || type == AT(A_TYPE_POPUP) || type == AT(A_TYPE_TOOLTIP) ||
             type == AT(A_TYPE_NOTIFICATION) || type == AT(A_TYPE_COMBO) || type == AT(A_TYPE_DND) || type == AT(A_TYPE_SPLASH)) naked = true;
    else if (type == AT(A_TYPE_TOOLBAR) || type == AT(A_TYPE_UTILITY)) c->tool = true;
    else if (type == AT(A_TYPE_DIALOG) || (!type && c->transientFor)) c->dialog = true;
    if (getProp(w, AT(A_GTK_FRAME_EXTENTS), XA_CARDINAL, v)) { c->csd = true; naked = true; }
    if (getProp(w, AT(A_MOTIF_HINTS), AnyPropertyType, v) && v.size() >= 3 && (v[0] & 2) && v[2] == 0) naked = true;
    // initial _NET_WM_STATE
    bool wantMax = false, wantFull = false;
    if (getProp(w, AT(A_NET_WM_STATE), XA_ATOM, v)) for (long s : v) {
        if ((Atom)s == AT(A_NET_WM_STATE_MAXV) || (Atom)s == AT(A_NET_WM_STATE_MAXH)) wantMax = true;
        if ((Atom)s == AT(A_NET_WM_STATE_FULLSCREEN)) wantFull = true;
        if ((Atom)s == AT(A_NET_WM_STATE_ABOVE)) c->above = true;
        if ((Atom)s == AT(A_NET_WM_STATE_BELOW)) c->below = true;
    }
    c->framed = !naked;
    computeFrame(c);

    // placement of a window that did not ask for a place
    bool wantsPos = (c->nhFlags & (USPosition | PPosition)) || existing;
    IRect wa = workAreaAt(scrW / 2, scrH / 2);
    if (c->framed && !wantsPos) {
        static int cascade = 0;
        int totW = c->fw, totH = c->fh;
        int px = wa.l + (wa.w() - totW) / 2, py = wa.t + (wa.h() - totH) / 2;
        Client* par = c->transientFor ? findWin(c->transientFor) : nullptr;
        if (par) { px = par->fx + (par->fw - totW) / 2; py = par->fy + (par->fh - totH) / 2; }
        else { px += (cascade % 8) * 28 - 80; py += (cascade % 8) * 28 - 80; cascade++; }
        px = std::clamp(px, wa.l, std::max(wa.l, wa.r - totW)); py = std::clamp(py, wa.t, std::max(wa.t, wa.b - totH));
        c->x = px + c->offL; c->y = py + c->offT;
        computeFrame(c);
    } else if (c->framed) {
        if (c->fy < wa.t) { c->y += wa.t - c->fy; computeFrame(c); } // never leave the title bar above the screen
    }

    if (c->framed) {
        XSetWindowAttributes sa; memset(&sa, 0, sizeof sa);
        sa.background_pixmap = None; sa.border_pixel = 0; sa.event_mask = SubstructureRedirectMask | ButtonPressMask | ButtonReleaseMask |
            PointerMotionMask | LeaveWindowMask | EnterWindowMask | ExposureMask;
        unsigned long mask = CWBackPixmap | CWBorderPixel | CWEventMask;
        if (g_comp) { sa.colormap = cmap32; mask |= CWColormap; }
        c->frame = XCreateWindow(dpy, root, c->fx, c->fy, c->fw, c->fh, 0, g_comp ? 32 : CopyFromParent, InputOutput,
                                 g_comp ? vis32 : CopyFromParent, mask, &sa);
        XSetWindowBorderWidth(dpy, w, 0);
        if (a.map_state != IsUnmapped) c->ignoreUnmap++;
        XSelectInput(dpy, w, PropertyChangeMask | StructureNotifyMask | FocusChangeMask);
        XAddToSaveSet(dpy, w);
        XReparentWindow(dpy, w, c->frame, c->offL, c->offT);
        XDefineCursor(dpy, c->frame, g_curArrow);
    } else {
        XSelectInput(dpy, w, PropertyChangeMask | StructureNotifyMask | FocusChangeMask);
    }
    if (!c->dock && !c->desktop) grabClientButtons(c);
    g_clients.push_back(c);
    setFrameExtents(c);

    bool visible = a.map_state != IsUnmapped || !existing;
    if (iconicStart && !existing) visible = false;
    if (visible) {
        c->mapped = true;
        if (c->frame) { XMapWindow(dpy, w); XMapWindow(dpy, c->frame); } else XMapWindow(dpy, w);
        setWmState(c, NormalState);
    } else {
        c->mapped = true; c->iconic = true; setWmState(c, IconicState);
    }
    updateNetState(c);
    if (wantFull) setFullscreen(c, true);
    else if (wantMax) setMaximized(c, true);
    drawClient(c);
    if (c->hasStrut) updateWorkArea();
    restackLayers();
    updateClientLists();
    if (!c->dock && !c->desktop && !c->iconic && !(existing)) focusClient(c);
    return c;
}

static void unmanage(Client* c, bool destroyed);
static struct Drag { Client* c = nullptr; bool deferRestore = false; int mode = 0, part = P_NONE, px0 = 0, py0 = 0, x0 = 0, y0 = 0, w0 = 0, h0 = 0; double fracX = 0; } g_drag;
static void endDrag() {
    if (!g_drag.c) return;
    XUngrabPointer(dpy, CurrentTime);
    g_drag = Drag();
}
static void unmanage(Client* c, bool destroyed) {
    if (g_drag.c == c) endDrag();
    if (!destroyed) {
        XSelectInput(dpy, c->win, NoEventMask);
        XUngrabButton(dpy, AnyButton, AnyModifier, c->win);
        if (c->frame) XReparentWindow(dpy, c->win, root, c->x, c->y);
        XRemoveFromSaveSet(dpy, c->win);
        setWmState(c, WithdrawnState);
        XDeleteProperty(dpy, c->win, AT(A_NET_WM_STATE));
        XDeleteProperty(dpy, c->win, AT(A_NET_FRAME_EXTENTS));
    }
    if (c->gc) XFreeGC(dpy, c->gc);
    freeGlassMask(c);
    if (c->frame) XDestroyWindow(dpy, c->frame);
    bool wasActive = g_active == c;
    g_clients.erase(std::remove(g_clients.begin(), g_clients.end(), c), g_clients.end());
    if (wasActive) g_active = nullptr;
    bool hadStrut = c->hasStrut;
    delete c;
    if (hadStrut) updateWorkArea();
    updateClientLists();
    if (wasActive) {
        long none = None; setWindows(root, AT(A_NET_ACTIVE), (Window*)&none, 1);
        focusClient(topClient());
    }
}

// ----------------------------------------------------- hit testing and drag ---

static int hitPart(Client* c, int px, int py) {
    if (!c->framed || c->fullscreen) return P_NONE;
    const IRect& o = c->out.outer; const IRect& in = c->in.inner;
    int x = px + o.l, y = py + o.t;
    if (!o.has(x, y) || in.has(x, y)) return P_NONE;
    if (c->out.rIcon.has(x, y)) return P_ICON;
    if (c->out.rMin.has(x, y)) return P_MIN;
    if (c->out.rMax.has(x, y)) return P_MAX;
    if (c->out.rClose.has(x, y)) return P_CLOSE;
    if (c->in.resizable) {
        int band = std::max(4 * g_dpi / 96, 2), cg = 14 * g_dpi / 96;
        bool L = x < in.l || x < o.l + band, R = x >= in.r || x >= o.r - band, T = y < o.t + band, B = y >= in.b;
        bool nl = x < o.l + cg, nr = x >= o.r - cg, nt = y < o.t + cg, nb = y >= o.b - cg;
        if ((T && nl) || (L && nt)) return P_TL;
        if ((T && nr) || (R && nt)) return P_TR;
        if ((B && nl) || (L && nb)) return P_BL;
        if ((B && nr) || (R && nb)) return P_BR;
        if (T) return P_T;
        if (B) return P_B;
        if (L) return P_L;
        if (R) return P_R;
    }
    return y < in.t ? P_CAPTION : P_BORDER;
}
static Cursor cursorFor(int part) {
    switch (part) {
        case P_L: return g_cur[0]; case P_R: return g_cur[1]; case P_T: return g_cur[2]; case P_B: return g_cur[3];
        case P_TL: return g_cur[4]; case P_TR: return g_cur[5]; case P_BL: return g_cur[6]; case P_BR: return g_cur[7];
        default: return g_curArrow;
    }
}
static void beginDrag(Client* c, int part, int rx, int ry, bool move) {
    if (c->fullscreen) return;
    g_drag = Drag();
    g_drag.c = c; g_drag.mode = move ? 1 : 2; g_drag.part = part; g_drag.px0 = rx; g_drag.py0 = ry;
    g_drag.deferRestore = move && c->maximized; // a maximized window is restored once the pointer really moves
    g_drag.x0 = c->x; g_drag.y0 = c->y; g_drag.w0 = c->w; g_drag.h0 = c->h;
    Cursor cur = move ? g_curMove : cursorFor(part);
    if (XGrabPointer(dpy, root, False, ButtonReleaseMask | PointerMotionMask | ButtonPressMask, GrabModeAsync, GrabModeAsync, None, cur, CurrentTime) != GrabSuccess) g_drag = Drag();
}
static void dragMotion(int rx, int ry) {
    Client* c = g_drag.c; if (!c) return;
    int dx = rx - g_drag.px0, dy = ry - g_drag.py0;
    if (g_drag.deferRestore) {
        if (std::abs(dx) + std::abs(dy) < 5) return;
        g_drag.deferRestore = false;
        double frac = c->fw > 0 ? (double)(rx - c->fx) / c->fw : 0.5;
        int offY = ry - c->fy;
        setMaximized(c, false);
        c->x = rx - (int)(frac * c->fw) + c->offL; c->y = ry - offY + c->offT;
        applyGeometry(c);
        g_drag.x0 = c->x; g_drag.y0 = c->y; g_drag.w0 = c->w; g_drag.h0 = c->h; g_drag.px0 = rx; g_drag.py0 = ry;
        return;
    }
    if (g_drag.mode == 1) {
        c->x = g_drag.x0 + dx; c->y = g_drag.y0 + dy;
        computeFrame(c);
        if (c->fy < g_work.t) { c->y += g_work.t - c->fy; }
        computeFrame(c);
        XMoveWindow(dpy, c->frame ? c->frame : c->win, c->fx, c->fy);
        sendConfigureNotify(c);
        if (c->glass) drawClient(c); // the reflection stays put on the screen while the window moves
        return;
    }
    int p = g_drag.part;
    bool L = p == P_L || p == P_TL || p == P_BL, R = p == P_R || p == P_TR || p == P_BR, T = p == P_T || p == P_TL || p == P_TR, B = p == P_B || p == P_BL || p == P_BR;
    int nw = g_drag.w0 + (R ? dx : L ? -dx : 0), nh = g_drag.h0 + (B ? dy : T ? -dy : 0);
    int minw = std::max(40 * g_dpi / 96, 1), minh = 1;
    nw = std::max(nw, minw); nh = std::max(nh, minh);
    constrainSize(c, nw, nh);
    c->x = L ? g_drag.x0 + g_drag.w0 - nw : g_drag.x0;
    c->y = T ? g_drag.y0 + g_drag.h0 - nh : g_drag.y0;
    c->w = nw; c->h = nh;
    applyGeometry(c);
}

static void spawn(const std::string& cmd) {
    if (cmd.empty()) return;
    pid_t p = fork();
    if (p == 0) { setsid(); execl("/bin/sh", "sh", "-c", cmd.c_str(), (char*)nullptr); _exit(127); }
}

// Alt+Tab: bring the window that has been below the others longest to the front.
static void cycleWindows(bool backwards) {
    std::vector<Window> all; stackingBottomToTop(all);
    std::vector<Client*> cand;
    for (Window w : all) { Client* c = findAny(w); if (c && c->mapped && !c->dock && !c->desktop) cand.push_back(c); }
    if (cand.size() < 2 && !(cand.size() == 1 && cand[0]->iconic)) return;
    if (!backwards) focusClient(cand.front());
    else {
        Client* top = cand.back();
        XLowerWindow(dpy, topWin(top));
        cand.pop_back(); cand.insert(cand.begin(), top);
        focusClient(cand.back());
    }
}

// ------------------------------------------------------------- compositor ---
// Everything is composed server-side with XRender into a back buffer that is copied to the composite
// overlay window. Only the damaged rectangle is repainted. Per window: a soft shadow (nine-piece
// gaussian masks), for glass frames a blurred copy of what lies behind (downscale, separable
// convolution, upscale), then the window itself.

// The blurred picture of what lies behind a glass frame is kept between repaints: it only has to be made again when
// something below the window changed (or the window moved or changed shape), not when its own contents did.
struct BlurCache {
    Pixmap pm[4] = {0, 0, 0, 0}; Picture pic[4] = {0, 0, 0, 0};   // [0] scratch, [1..nl] the picture at 1/2, 1/4 (1/8) scale
    int key[9] = {0};                                              // window area, hole and scale it was made for
    bool valid = false;
};
struct CWin {
    Window id = 0; int x = 0, y = 0, w = 0, h = 0, bw = 0;
    bool mapped = false, argb = false, shaped = false, hasShadow = false;
    Visual* visual = nullptr;
    Pixmap pix = 0; Picture pic = 0; Damage dmg = 0;
    BlurCache bl;
};
static std::vector<CWin> g_cw; // bottom to top
static IRect cwRectOf(const CWin& c) { return IRect{c.x, c.y, c.x + c.w + 2 * c.bw, c.y + c.h + 2 * c.bw}; }
static Window g_overlay = 0;
static Pixmap g_backPm = 0; static Picture g_backPic = 0, g_targetPic = 0, g_bgPic = 0;
static Pixmap g_wallPm = 0;
static IRect g_dirty; static bool g_dirtyAny = false;
static XRenderPictFormat* g_fmtRoot; static XRenderPictFormat* g_fmtA8;
struct ShadowSet { int m = 0, dpi = 0; Pixmap pm[8] = {0}; Picture pic[8] = {0}; Picture solid[2] = {0, 0}; } g_sh;

static CWin* cwFind(Window id) { for (CWin& c : g_cw) if (c.id == id) return &c; return nullptr; }
// src: the window whose own damage this is, if any. Damage inside a window cannot change the glass that
// lies on that same window, nor glass further down; everything else clears the cached blurs it touches.
static void markDirty(IRect r, Window src = 0) {
    r = isect(r, IRect{0, 0, scrW, scrH});
    if (r.empty()) return;
    {
        long si = -1;
        if (src) for (size_t i = 0; i < g_cw.size(); i++) if (g_cw[i].id == src) { si = (long)i; break; }
        for (size_t i = 0; i < g_cw.size(); i++) {
            BlurCache& b = g_cw[i].bl;
            if (!b.valid || (long)i <= si) continue;
            IRect wr = cwRectOf(g_cw[i]);
            if (!isect(wr, r).empty()) b.valid = false;
        }
    }
    if (!g_dirtyAny) { g_dirty = r; g_dirtyAny = true; }
    else { g_dirty.l = std::min(g_dirty.l, r.l); g_dirty.t = std::min(g_dirty.t, r.t); g_dirty.r = std::max(g_dirty.r, r.r); g_dirty.b = std::max(g_dirty.b, r.b); }
}
static void markAll() { markDirty(IRect{0, 0, scrW, scrH}); }
static IRect cwRect(const CWin& c) { return IRect{c.x, c.y, c.x + c.w + 2 * c.bw, c.y + c.h + 2 * c.bw}; }
static int g_shM = 0; // shadow margin in use (0 = no shadows)
// the window plus whatever its shadow covers; this is what has to be repainted when the window appears or moves
static IRect cwFullRect(CWin& c) {
    IRect r = cwRect(c);
    if (g_shM > 0) {
        if (Client* cl = findFrame(c.id)) c.hasShadow = cl->framed && !cl->maximized && !cl->fullscreen; // else: remembered from last time
        if (c.hasShadow) {
            int off = std::max(1, (int)std::lround(3 * g_dpi / 96.0));
            r.l -= g_shM; r.r += g_shM; r.t -= g_shM; r.b += g_shM + off;
        }
    }
    return r;
}
static void markWinFull(Window id) { if (g_comp) if (CWin* c = cwFind(id)) markDirty(cwFullRect(*c)); }
static void markScreen() { if (g_comp) markAll(); }
static void cwFreePic(CWin& c) {
    if (c.pic) { XRenderFreePicture(dpy, c.pic); c.pic = 0; }
    if (c.pix) { XFreePixmap(dpy, c.pix); c.pix = 0; }
}
static void cwAdd(Window id, Window above = None) {
    if (id == g_overlay || id == g_wmCheck || cwFind(id)) return;
    XWindowAttributes a;
    if (!XGetWindowAttributes(dpy, id, &a) || a.c_class == InputOnly) return;
    CWin c; c.id = id; c.x = a.x; c.y = a.y; c.w = a.width; c.h = a.height; c.bw = a.border_width;
    c.mapped = a.map_state == IsViewable; c.visual = a.visual;
    XRenderPictFormat* f = XRenderFindVisualFormat(dpy, a.visual);
    c.argb = f && f->direct.alphaMask != 0;
    c.dmg = XDamageCreate(dpy, id, XDamageReportBoundingBox);
    if (haveShape) XShapeSelectInput(dpy, id, ShapeNotifyMask);
    auto it = g_cw.end();
    if (above) { for (auto i = g_cw.begin(); i != g_cw.end(); ++i) if (i->id == above) { it = i + 1; break; } }
    g_cw.insert(it, c);
    if (c.mapped) markDirty(cwFullRect(c));
}
static void blurFree(CWin& c) {
    for (int i = 0; i < 4; i++) { if (c.bl.pic[i]) XRenderFreePicture(dpy, c.bl.pic[i]); if (c.bl.pm[i]) XFreePixmap(dpy, c.bl.pm[i]); c.bl.pic[i] = 0; c.bl.pm[i] = 0; }
    c.bl.valid = false; memset(c.bl.key, 0, sizeof c.bl.key);
}
static void cwRemove(Window id) {
    for (auto it = g_cw.begin(); it != g_cw.end(); ++it) if (it->id == id) {
        markDirty(cwFullRect(*it));
        cwFreePic(*it); blurFree(*it);
        // the damage object dies with the window; destroying it explicitly is harmless
        g_cw.erase(it); return;
    }
}
static void cwRestack(Window id, Window above) {
    size_t i = 0; for (; i < g_cw.size(); i++) if (g_cw[i].id == id) break;
    if (i == g_cw.size()) return;
    CWin c = g_cw[i]; g_cw.erase(g_cw.begin() + i);
    size_t at = 0;
    if (above) { for (size_t k = 0; k < g_cw.size(); k++) if (g_cw[k].id == above) { at = k + 1; break; } }
    g_cw.insert(g_cw.begin() + at, c);
    markDirty(cwFullRect(c));
}
static void cwEnsurePic(CWin& c) {
    if (c.pic || !c.mapped) return;
    c.pix = XCompositeNameWindowPixmap(dpy, c.id);
    XRenderPictFormat* f = XRenderFindVisualFormat(dpy, c.visual);
    if (!c.pix || !f) return;
    c.pic = XRenderCreatePicture(dpy, c.pix, f, 0, nullptr);
    c.shaped = false;
    if (haveShape) {
        int xs, ys; unsigned ws, hs; int bs; int xb, yb; unsigned wb, hb; Bool b1, c1;
        if (XShapeQueryExtents(dpy, c.id, &b1, &xs, &ys, &ws, &hs, &c1, &xb, &yb, &wb, &hb) && b1) {
            XserverRegion r = XFixesCreateRegionFromWindow(dpy, c.id, ShapeBounding);
            XFixesTranslateRegion(dpy, r, c.bw, c.bw);
            XFixesSetPictureClipRegion(dpy, c.pic, 0, 0, r);
            XFixesDestroyRegion(dpy, r);
            c.shaped = true; (void)bs;
        }
    }
}

// ---- soft shadows
static void freeShadows() {
    for (int i = 0; i < 8; i++) { if (g_sh.pic[i]) XRenderFreePicture(dpy, g_sh.pic[i]); if (g_sh.pm[i]) XFreePixmap(dpy, g_sh.pm[i]); g_sh.pic[i] = 0; g_sh.pm[i] = 0; }
    for (int i = 0; i < 2; i++) if (g_sh.solid[i]) { XRenderFreePicture(dpy, g_sh.solid[i]); g_sh.solid[i] = 0; }
}
static Picture makeMask(const std::vector<unsigned char>& d, int w, int h, bool repeat, Pixmap& pmOut) {
    pmOut = XCreatePixmap(dpy, root, w, h, 8);
    XImage* im = XCreateImage(dpy, DefaultVisual(dpy, scr), 8, ZPixmap, 0, (char*)d.data(), w, h, 8, w);
    GC gc = XCreateGC(dpy, pmOut, 0, nullptr);
    XPutImage(dpy, pmOut, gc, im, 0, 0, 0, 0, w, h);
    XFreeGC(dpy, gc); im->data = nullptr; XDestroyImage(im);
    XRenderPictureAttributes pa; pa.repeat = repeat ? RepeatNormal : RepeatNone;
    return XRenderCreatePicture(dpy, pmOut, g_fmtA8, CPRepeat, &pa);
}
static void buildShadows() {
    freeShadows();
    double s = g_dpi / 96.0;
    int m = std::max(4, (int)std::lround(16 * s));
    g_sh.m = m; g_sh.dpi = g_dpi; g_shM = g_wantShadow ? m : 0;
    double sigma = m / 2.2;
    auto Phi = [&](double z) { return 0.5 * std::erfc(-z / (std::sqrt(2.0) * sigma)); }; // z in pixels
    // corners: 2m x 2m squares centred on the box corner; index 0 TL, 1 TR, 2 BL, 3 BR
    for (int k = 0; k < 4; k++) {
        std::vector<unsigned char> d((size_t)4 * m * m);
        for (int j = 0; j < 2 * m; j++) for (int i = 0; i < 2 * m; i++) {
            double u = i + 0.5 - m, v = j + 0.5 - m;  // + = towards the inside of the box for TL
            if (k & 1) u = -u;                        // right corners
            if (k & 2) v = -v;                        // bottom corners
            d[(size_t)j * 2 * m + i] = (unsigned char)std::lround(255 * Phi(u) * Phi(v));
        }
        g_sh.pic[k] = makeMask(d, 2 * m, 2 * m, false, g_sh.pm[k]);
    }
    // edges: 2m long across the box edge (m outside, m inside), 1 px wide along it
    std::vector<unsigned char> col(2 * m), colb(2 * m);
    for (int j = 0; j < 2 * m; j++) col[j] = (unsigned char)std::lround(255 * Phi(j + 0.5 - m));
    for (int j = 0; j < 2 * m; j++) colb[j] = col[2 * m - 1 - j];
    g_sh.pic[4] = makeMask(col, 1, 2 * m, true, g_sh.pm[4]);   // top
    g_sh.pic[5] = makeMask(colb, 1, 2 * m, true, g_sh.pm[5]);  // bottom
    g_sh.pic[6] = makeMask(col, 2 * m, 1, true, g_sh.pm[6]);   // left
    g_sh.pic[7] = makeMask(colb, 2 * m, 1, true, g_sh.pm[7]);  // right
    XRenderColor act = {0, 0, 0, (unsigned short)(0xffff * 0.85)}, ina = {0, 0, 0, (unsigned short)(0xffff * 0.5)};
    g_sh.solid[0] = XRenderCreateSolidFill(dpy, &act); g_sh.solid[1] = XRenderCreateSolidFill(dpy, &ina);
}
static void clipTo(Picture p, const IRect& r) {
    XRectangle xr = {(short)r.l, (short)r.t, (unsigned short)r.w(), (unsigned short)r.h()};
    XRenderSetPictureClipRectangles(dpy, p, 0, 0, &xr, 1);
}
static void paintShadow(const CWin& c, const Client* cl, const IRect& dirty) {
    int m = g_sh.m; int off = std::max(1, (int)std::lround(3 * g_dpi / 96.0));
    IRect v = cl->vis; if (v.empty()) v = IRect{0, 0, c.w, c.h};
    int wx = c.x + c.bw + v.l, wy = c.y + c.bw + v.t, sw = v.w(), sh = v.h();
    int sx = wx, sy = wy + off;
    IRect shadowBox{sx - m, sy - m, sx + sw + m, sy + sh + m};
    if (isect(shadowBox, dirty).empty() || sw < 2 || sh < 2) return;
    // paint only outside the window itself: the glass must not be darkened by its own shadow
    XRectangle dr = {(short)dirty.l, (short)dirty.t, (unsigned short)dirty.w(), (unsigned short)dirty.h()};
    XRectangle wr = {(short)wx, (short)wy, (unsigned short)sw, (unsigned short)sh};
    XserverRegion rg = XFixesCreateRegion(dpy, &dr, 1), wrg = XFixesCreateRegion(dpy, &wr, 1);
    XFixesSubtractRegion(dpy, rg, rg, wrg);
    XFixesSetPictureClipRegion(dpy, g_backPic, 0, 0, rg);
    XFixesDestroyRegion(dpy, rg); XFixesDestroyRegion(dpy, wrg);
    Picture src = g_sh.solid[cl && cl->active ? 0 : 1];
    auto piece = [&](int k, int dx, int dy, int w, int h) {
        if (w <= 0 || h <= 0) return;
        XRenderComposite(dpy, PictOpOver, src, g_sh.pic[k], g_backPic, 0, 0, 0, 0, dx, dy, w, h);
    };
    int cs = 2 * m;
    piece(0, sx - m, sy - m, cs, cs); piece(1, sx + sw - m, sy - m, cs, cs);
    piece(2, sx - m, sy + sh - m, cs, cs); piece(3, sx + sw - m, sy + sh - m, cs, cs);
    piece(4, sx + m, sy - m, sw - 2 * m, 2 * m); piece(5, sx + m, sy + sh - m, sw - 2 * m, 2 * m);
    piece(6, sx - m, sy + m, 2 * m, sh - 2 * m); piece(7, sx + sw - m, sy + m, 2 * m, sh - 2 * m);
    clipTo(g_backPic, dirty);
}

// ---- glass: blur what is behind a frame
static XTransform scaleXf(double k) {
    XTransform t; memset(&t, 0, sizeof t);
    t.matrix[0][0] = XDoubleToFixed(k); t.matrix[1][1] = XDoubleToFixed(k); t.matrix[2][2] = XDoubleToFixed(1.0);
    return t;
}
static void setKernel(Picture p, int n, bool horizontal, double sigma) {
    std::vector<XFixed> k(2 + n);
    k[0] = XDoubleToFixed(horizontal ? n : 1); k[1] = XDoubleToFixed(horizontal ? 1 : n);
    double sum = 0, r = (n - 1) / 2.0; std::vector<double> w(n);
    for (int i = 0; i < n; i++) { double d = i - r; w[i] = std::exp(-d * d / (2 * sigma * sigma)); sum += w[i]; }
    for (int i = 0; i < n; i++) k[2 + i] = XDoubleToFixed(w[i] / sum);
    XRenderSetPictureFilter(dpy, p, "convolution", k.data(), (int)k.size());
}
// ---- glass: blur what lies under a frame, only where the frame is glass (the ring around the client's hole)
struct BlurGeom { IRect R, hole; int sd, nl, r; };
static BlurGeom blurGeom(const CWin& c, const Client* cl) {
    BlurGeom g;
    int W = c.w + 2 * c.bw, H = c.h + 2 * c.bw;
    int r4 = std::max(3, (int)std::lround(4.0 * g_dpi / 96.0));
    g.sd = r4 >= 6 ? 8 : 4;                 // high-dpi screens blur at 1/8 scale: the same softness for a quarter of the work
    g.nl = g.sd == 8 ? 3 : 2;
    g.r = g.sd == 8 ? std::max(2, r4 / 2) : r4;
    int m = g.sd - 1;
    g.R = IRect{c.x & ~m, c.y & ~m, (c.x + W + m) & ~m, (c.y + H + m) & ~m};
    g.hole = IRect{c.x + cl->in.inner.l - cl->out.outer.l, c.y + cl->in.inner.t - cl->out.outer.t, c.x + cl->in.inner.r - cl->out.outer.l, c.y + cl->in.inner.b - cl->out.outer.t};
    return g;
}
static void blurKey(const BlurGeom& g, int* k) { k[0] = g.R.l; k[1] = g.R.t; k[2] = g.R.r; k[3] = g.R.b; k[4] = g.hole.l; k[5] = g.hole.t; k[6] = g.hole.r; k[7] = g.hole.b; k[8] = g.sd * 100 + g.r; }
static bool blurCurrent(const CWin& c, const Client* cl) {
    BlurGeom g = blurGeom(c, cl); int k[9]; blurKey(g, k);
    return c.bl.valid && memcmp(k, c.bl.key, sizeof k) == 0;
}
typedef std::vector<IRect> RectList;
static IRect clampR(IRect r, int w, int h) { return IRect{std::max(r.l, 0), std::max(r.t, 0), std::min(r.r, w), std::min(r.b, h)}; }
static RectList grow(const RectList& in, int dx, int dy, int w, int h) { RectList o; for (const IRect& r : in) { IRect g = clampR(IRect{r.l - dx, r.t - dy, r.r + dx, r.b + dy}, w, h); if (!g.empty()) o.push_back(g); } return o; }
// the glass of a frame is the window minus its hole: up to four rectangles, in coordinates relative to g.R
static RectList ringRects(const BlurGeom& g) {
    int rw = g.R.w(), rh = g.R.h(); RectList o;
    IRect h = clampR(IRect{g.hole.l - g.R.l, g.hole.t - g.R.t, g.hole.r - g.R.l, g.hole.b - g.R.t}, rw, rh);
    if (h.empty()) { o.push_back(IRect{0, 0, rw, rh}); return o; }
    if (h.t > 0) o.push_back(IRect{0, 0, rw, h.t});
    if (h.b < rh) o.push_back(IRect{0, h.b, rw, rh});
    if (h.l > 0) o.push_back(IRect{0, h.t, h.l, h.b});
    if (h.r < rw) o.push_back(IRect{h.r, h.t, rw, h.b});
    return o;
}
static void blurMake(CWin& c, const Client* cl) {
    BlurGeom g = blurGeom(c, cl); int k[9]; blurKey(g, k);
    BlurCache& bc = c.bl;
    int rw = g.R.w(), rh = g.R.h();
    if (rw < 16 || rh < 16) { bc.valid = false; return; }
    int lw[4], lh[4]; for (int i = 0; i <= g.nl; i++) { lw[i] = rw >> i; lh[i] = rh >> i; }
    bool sameSize = bc.pic[1] && bc.key[2] - bc.key[0] == rw && bc.key[3] - bc.key[1] == rh && bc.key[8] / 100 == g.sd;
    if (!sameSize) {
        blurFree(c);
        int depth = DefaultDepth(dpy, scr);
        XRenderPictureAttributes at; at.repeat = RepeatPad;
        for (int i = 0; i <= g.nl; i++) {
            int lv = i == 0 ? g.nl : i;
            bc.pm[i] = XCreatePixmap(dpy, root, lw[lv], lh[lv], depth);
            bc.pic[i] = XRenderCreatePicture(dpy, bc.pm[i], g_fmtRoot, CPRepeat, &at);
        }
    }
    memcpy(bc.key, k, sizeof k);
    Picture C = bc.pic[0], B = bc.pic[g.nl];
    int Bw = lw[g.nl], Bh = lh[g.nl], n = 2 * g.r + 1; double sigma = g.r * 0.6;
    // which parts of each stage are needed: the glass ring, widened by whatever the stages after it read
    RectList ring = ringRects(g), E0;
    for (const IRect& r : ring) { IRect q = clampR(IRect{r.l / g.sd - 1, r.t / g.sd - 1, (r.r + g.sd - 1) / g.sd + 1, (r.b + g.sd - 1) / g.sd + 1}, Bw, Bh); if (!q.empty()) E0.push_back(q); }
    RectList V2 = E0, H2 = grow(V2, 0, g.r, Bw, Bh), V1 = grow(H2, g.r, 0, Bw, Bh), H1 = grow(V1, 0, g.r, Bw, Bh), need = grow(H1, g.r, 0, Bw, Bh);
    // 1) halve the back buffer under the window down to B (bilinear halvings, i.e. a box average)
    XRenderPictureAttributes rp; rp.repeat = RepeatPad;
    XRenderChangePicture(dpy, g_backPic, CPRepeat, &rp);
    clipTo(g_backPic, IRect{0, 0, scrW, scrH}); // sample outside the dirty box too
    XTransform half = scaleXf(2.0), ident = scaleXf(1.0);
    RectList lv[4]; lv[g.nl] = need;
    for (int i = g.nl - 1; i >= 1; i--) for (const IRect& r : lv[i + 1]) { IRect q = clampR(IRect{r.l * 2 - 1, r.t * 2 - 1, r.r * 2 + 1, r.b * 2 + 1}, lw[i], lh[i]); if (!q.empty()) lv[i].push_back(q); }
    XRenderSetPictureTransform(dpy, g_backPic, &half); XRenderSetPictureFilter(dpy, g_backPic, "bilinear", nullptr, 0);
    for (const IRect& q : lv[1]) XRenderComposite(dpy, PictOpSrc, g_backPic, None, bc.pic[1], g.R.l / 2 + q.l, g.R.t / 2 + q.t, 0, 0, q.l, q.t, q.w(), q.h());
    XRenderSetPictureTransform(dpy, g_backPic, &ident);
    for (int i = 2; i <= g.nl; i++) {
        XRenderSetPictureTransform(dpy, bc.pic[i - 1], &half); XRenderSetPictureFilter(dpy, bc.pic[i - 1], "bilinear", nullptr, 0);
        for (const IRect& q : lv[i]) XRenderComposite(dpy, PictOpSrc, bc.pic[i - 1], None, bc.pic[i], q.l, q.t, 0, 0, q.l, q.t, q.w(), q.h());
    }
    // 2) gaussian, separable, twice
    XRenderSetPictureTransform(dpy, B, &ident);
    auto run = [&](const RectList& rl, Picture src, Picture dst) { for (const IRect& q : rl) XRenderComposite(dpy, PictOpSrc, src, None, dst, q.l, q.t, 0, 0, q.l, q.t, q.w(), q.h()); };
    for (int pass = 0; pass < 2; pass++) {
        setKernel(B, n, true, sigma);  run(pass == 0 ? H1 : H2, B, C);
        setKernel(C, n, false, sigma); run(pass == 0 ? V1 : V2, C, B);
    }
    XRenderSetPictureFilter(dpy, B, "bilinear", nullptr, 0);
    bc.valid = true;
}
// The blurred backdrop goes on through the frame's glass mask, ring only.
static void blurBehind(CWin& c, const Client* cl, const IRect& dirty) {
    if (!cl->glassPic) return;
    if (!blurCurrent(c, cl)) { blurMake(c, cl); clipTo(g_backPic, dirty); }
    if (!c.bl.valid) return;
    BlurGeom g = blurGeom(c, cl);
    XTransform up = scaleXf(1.0 / g.sd);
    Picture B = c.bl.pic[g.nl];
    XRenderSetPictureTransform(dpy, B, &up);
    for (const IRect& r : ringRects(g)) {
        int x = g.R.l + r.l, y = g.R.t + r.t;
        // composite() takes source coordinates in destination space: B's origin sits at g.R
        XRenderComposite(dpy, PictOpOver, B, cl->glassPic, g_backPic, x - g.R.l, y - g.R.t, x - c.x, y - c.y, x, y, r.w(), r.h());
    }
    XTransform ident = scaleXf(1.0);
    XRenderSetPictureTransform(dpy, B, &ident);
}

static void paintBackground(const IRect& d) {
    if (g_bgPic) XRenderComposite(dpy, PictOpSrc, g_bgPic, None, g_backPic, d.l, d.t, 0, 0, d.l, d.t, d.w(), d.h());
    else {
        XRenderColor col = {(unsigned short)(((g_bgColor >> 16) & 255) * 257), (unsigned short)(((g_bgColor >> 8) & 255) * 257), (unsigned short)((g_bgColor & 255) * 257), 0xffff};
        XRenderFillRectangle(dpy, PictOpSrc, g_backPic, &col, d.l, d.t, d.w(), d.h());
    }
}
static void reloadBackground() {
    if (g_bgPic) { XRenderFreePicture(dpy, g_bgPic); g_bgPic = 0; }
    Pixmap pm = 0;
    std::vector<long> v;
    if (g_wallPm) pm = g_wallPm;
    else if (getProp(root, AT(A_XROOTPMAP), XA_PIXMAP, v) || getProp(root, AT(A_ESETROOT), XA_PIXMAP, v)) pm = (Pixmap)v[0];
    if (pm) {
        XRenderPictureAttributes pa; pa.repeat = RepeatNormal;
        g_bgPic = XRenderCreatePicture(dpy, pm, g_fmtRoot, CPRepeat, &pa);
    }
}
static void compPaint() {
    if (!g_dirtyAny) return;
    IRect d = isect(g_dirty, IRect{0, 0, scrW, scrH});
    g_dirtyAny = false;
    if (d.empty()) return;
    // a glass frame is blurred from what is under it, so repaint it as a whole
    for (bool again = true; again;) {
        again = false;
        for (CWin& c : g_cw) {
            if (!c.mapped) continue;
            Client* cl = findFrame(c.id);
            if (!cl || !cl->glass || blurCurrent(c, cl)) continue;
            IRect r = cwRect(c), rr = isect(r, IRect{0, 0, scrW, scrH}), u = isect(rr, d);
            if (rr.empty() || u.empty() || (u.l == rr.l && u.t == rr.t && u.r == rr.r && u.b == rr.b)) continue;
            d.l = std::min(d.l, r.l); d.t = std::min(d.t, r.t); d.r = std::max(d.r, r.r); d.b = std::max(d.b, r.b);
            d = isect(d, IRect{0, 0, scrW, scrH}); again = true; prof::add(prof::cGlassRepaintGrow);
        }
    }
    prof::Scope pAll(prof::Paint); prof::add(prof::cPaintPx, (uint64_t)d.w() * d.h());
    clipTo(g_backPic, d);
    { prof::Scope p(prof::PaintBg, true); paintBackground(d); }
    int off = std::max(1, (int)std::lround(3 * g_dpi / 96.0));
    for (CWin& c : g_cw) {
        if (!c.mapped) continue;
        IRect r = cwRect(c);
        Client* cl = findFrame(c.id);
        bool shadow = g_wantShadow && cl && cl->framed && !cl->maximized && !cl->fullscreen;
        IRect rs = r; if (shadow) { rs.l -= g_sh.m; rs.r += g_sh.m; rs.t -= g_sh.m; rs.b += g_sh.m + off; }
        if (isect(rs, d).empty()) continue;
        cwEnsurePic(c);
        if (!c.pic) continue;
        if (shadow) { prof::Scope p(prof::PaintShadow, true); paintShadow(c, cl, d); }
        if (cl && cl->glass && cl->glassPic) { prof::Scope p(prof::PaintBlur, true); clipTo(g_backPic, d); blurBehind(c, cl, d); }
        { prof::Scope p(prof::PaintWin, true); XRenderComposite(dpy, PictOpOver, c.pic, None, g_backPic, 0, 0, 0, 0, c.x, c.y, c.w + 2 * c.bw, c.h + 2 * c.bw); }
    }
    { prof::Scope p(prof::PaintCopy, true); XRenderComposite(dpy, PictOpSrc, g_backPic, None, g_targetPic, d.l, d.t, 0, 0, d.l, d.t, d.w(), d.h()); }
    XFlush(dpy);
    if (prof::on) { prof::Scope p(prof::PaintSync); XSync(dpy, False); } // the X server works asynchronously; wait here so its time is counted
}

static bool compInit() {
    int ev, er, maj = 0, min = 0;
    if (!XCompositeQueryExtension(dpy, &ev, &er)) { logf_("no Composite extension"); return false; }
    XCompositeQueryVersion(dpy, &maj, &min);
    if (maj == 0 && min < 4) { logf_("Composite too old (%d.%d)", maj, min); return false; }
    int rev, rer; if (!XRenderQueryExtension(dpy, &rev, &rer)) return false;
    int der; if (!XDamageQueryExtension(dpy, &evDamageBase, &der)) return false;
    int fer; if (!XFixesQueryExtension(dpy, &evFixesBase, &fer)) return false;
    // another compositing manager already running?
    Atom cm = AT(A_NET_CM_S0);
    if (XGetSelectionOwner(dpy, cm) != None) { logf_("another compositing manager is running; compositing disabled"); return false; }
    XVisualInfo vi;
    if (!XMatchVisualInfo(dpy, scr, 32, TrueColor, &vi)) { logf_("no 32-bit visual"); return false; }
    XRenderPictFormat* f = XRenderFindVisualFormat(dpy, vi.visual);
    if (!f || !f->direct.alphaMask) { logf_("32-bit visual has no alpha"); return false; }
    vis32 = vi.visual; cmap32 = XCreateColormap(dpy, root, vis32, AllocNone);
    g_fmtRoot = XRenderFindVisualFormat(dpy, DefaultVisual(dpy, scr));
    g_fmtA8 = XRenderFindStandardFormat(dpy, PictStandardA8);
    XSetErrorHandler(xerrStartup); g_redirectFailed = false;
    XCompositeRedirectSubwindows(dpy, root, CompositeRedirectManual);
    XSync(dpy, False);
    XSetErrorHandler(xerrIgnore);
    if (g_redirectFailed) { logf_("could not redirect windows (another compositor?)"); return false; }
    XSetSelectionOwner(dpy, cm, g_wmCheck, CurrentTime);
    g_overlay = XCompositeGetOverlayWindow(dpy, root);
    XserverRegion empty = XFixesCreateRegion(dpy, nullptr, 0);
    XFixesSetWindowShapeRegion(dpy, g_overlay, ShapeInput, 0, 0, empty);
    XFixesDestroyRegion(dpy, empty);
    g_backPm = XCreatePixmap(dpy, root, scrW, scrH, DefaultDepth(dpy, scr));
    g_backPic = XRenderCreatePicture(dpy, g_backPm, g_fmtRoot, 0, nullptr);
    XRenderPictureAttributes pa; pa.subwindow_mode = IncludeInferiors;
    g_targetPic = XRenderCreatePicture(dpy, g_overlay, g_fmtRoot, CPSubwindowMode, &pa);
    buildShadows();
    reloadBackground();
    return true;
}
static void compResize() {
    if (!g_comp) return;
    XRenderFreePicture(dpy, g_backPic); XFreePixmap(dpy, g_backPm);
    g_backPm = XCreatePixmap(dpy, root, scrW, scrH, DefaultDepth(dpy, scr));
    g_backPic = XRenderCreatePicture(dpy, g_backPm, g_fmtRoot, 0, nullptr);
    markAll();
}
static void compShutdown() {
    if (!g_comp) return;
    XCompositeUnredirectSubwindows(dpy, root, CompositeRedirectManual);
    if (g_overlay) XCompositeReleaseOverlayWindow(dpy, root);
}

// ------------------------------------------------------------------ events ---

static void applyNetState(Client* c, Atom a, int action) {
    auto want = [&](bool cur) { return action == 2 ? !cur : action == 1; };
    if (a == AT(A_NET_WM_STATE_MAXV) || a == AT(A_NET_WM_STATE_MAXH)) setMaximized(c, want(c->maximized));
    else if (a == AT(A_NET_WM_STATE_FULLSCREEN)) setFullscreen(c, want(c->fullscreen));
    else if (a == AT(A_NET_WM_STATE_HIDDEN)) { if (want(c->iconic)) iconify(c); else deiconify(c); }
    else if (a == AT(A_NET_WM_STATE_ABOVE)) { c->above = want(c->above); restackLayers(); updateNetState(c); }
    else if (a == AT(A_NET_WM_STATE_BELOW)) { c->below = want(c->below); restackLayers(); updateNetState(c); }
}

static void reloadTheme(bool keepEngine = false) {
    if (!keepEngine) {
        std::string err;
        std::unique_ptr<Engine> e = loadThemeEngine(g_themeDir, g_prefer, err);
        if (!e) { fprintf(stderr, "fauxwm: %s\nfauxwm: keeping the current theme.\n", err.c_str()); return; }
        g_engine = std::move(e);
    }
    g_engineGen++;
    g_engine->setBlurBacked(g_comp && g_wantBlur);
    for (Client* c : g_clients) {
        if (!c->framed) continue;
        if (c->maximized && !c->fullscreen) {
            c->maximized = false; c->x = c->sx; c->y = c->sy; c->w = c->sw; c->h = c->sh;
            setMaximized(c, true);
        } else applyGeometry(c);
    }
    markAll();
}

static void handleFramePress(Client* c, XButtonEvent& e) {
    int part = hitPart(c, e.x, e.y);
    if (e.button == Button1) {
        if (part == P_MIN || part == P_MAX || part == P_CLOSE) {
            focusClient(c); c->pressed = part; c->hover = part; drawClient(c);
        } else if (part == P_CAPTION) {
            static Time lastT = 0; static Window lastW = 0;
            focusClient(c);
            if (lastW == c->win && e.time - lastT < 400) { lastW = 0; if (c->canResize()) setMaximized(c, !c->maximized); }
            else { lastW = c->win; lastT = e.time; beginDrag(c, P_CAPTION, e.x_root, e.y_root, true); }
        } else if (part == P_ICON) {
            static Time lastT = 0; static Window lastW = 0;
            focusClient(c);
            if (lastW == c->win && e.time - lastT < 400) { lastW = 0; closeClient(c); } else { lastW = c->win; lastT = e.time; }
        } else if (part >= P_L && part <= P_BR) { focusClient(c); beginDrag(c, part, e.x_root, e.y_root, false); }
        else focusClient(c);
    } else if (e.button == Button2 && part == P_CAPTION) {
        XLowerWindow(dpy, c->frame); updateClientLists();
    }
}
static void handleFrameRelease(Client* c, XButtonEvent& e) {
    if (c->pressed == P_NONE) return;
    int part = hitPart(c, e.x, e.y), pr = c->pressed;
    c->pressed = P_NONE; c->hover = P_NONE;
    if (part == pr) {
        if (pr == P_CLOSE) { drawClient(c); closeClient(c); return; }
        if (pr == P_MIN) { iconify(c); return; }
        if (pr == P_MAX) { if (c->canResize()) setMaximized(c, !c->maximized); return; }
    }
    drawClient(c);
}
static void handleFrameMotion(Client* c, XMotionEvent& e) {
    int part = hitPart(c, e.x, e.y);
    int hov = (part == P_MIN || part == P_MAX || part == P_CLOSE) ? part : P_NONE;
    if (c->pressed != P_NONE && hov != c->pressed) hov = P_NONE;
    if (part != c->curPart) { c->curPart = part; XDefineCursor(dpy, c->frame, cursorFor(part)); }
    if (hov != c->hover) { c->hover = hov; drawClient(c); }
}
static void handleClientPress(Client* c, XButtonEvent& e) {
    bool alt = (e.state & Mod1Mask) != 0;
    if (alt && e.button == Button1 && !c->dock && !c->desktop) {
        XAllowEvents(dpy, AsyncPointer, e.time);
        focusClient(c);
        beginDrag(c, P_CAPTION, e.x_root, e.y_root, true);
        return;
    }
    if (alt && e.button == Button3 && c->framed && c->canResize() && !c->maximized) {
        XAllowEvents(dpy, AsyncPointer, e.time);
        focusClient(c);
        double fx = (double)(e.x_root - c->x) / std::max(c->w, 1), fy = (double)(e.y_root - c->y) / std::max(c->h, 1);
        int part = fy < 0.5 ? (fx < 0.5 ? P_TL : P_TR) : (fx < 0.5 ? P_BL : P_BR);
        beginDrag(c, part, e.x_root, e.y_root, false);
        return;
    }
    if (!(g_active == c && topClient() == c)) focusClient(c);
    XAllowEvents(dpy, ReplayPointer, e.time);
}

static void handleClientMessage(XClientMessageEvent& e) {
    Client* c = findWin(e.window);
    if (e.message_type == AT(A_NET_REQUEST_FRAME_EXTENTS)) {
        Client tmp; tmp.win = e.window; tmp.framed = true; tmp.w = 200; tmp.h = 100;
        computeFrame(&tmp);
        long ex[4] = {tmp.offL, tmp.fw - tmp.offL - tmp.w, tmp.offT, tmp.fh - tmp.offT - tmp.h};
        setCardinals(e.window, AT(A_NET_FRAME_EXTENTS), ex, 4);
        return;
    }
    if (!c) return;
    if (e.message_type == AT(A_NET_ACTIVE)) focusClient(c);
    else if (e.message_type == AT(A_NET_CLOSE)) closeClient(c);
    else if (e.message_type == AT(A_NET_WM_STATE)) {
        applyNetState(c, (Atom)e.data.l[1], (int)e.data.l[0]);
        if (e.data.l[2]) applyNetState(c, (Atom)e.data.l[2], (int)e.data.l[0]);
    } else if (e.message_type == AT(A_WM_CHANGE_STATE)) { if (e.data.l[0] == IconicState) iconify(c); }
    else if (e.message_type == AT(A_NET_WM_MOVERESIZE)) {
        int dir = (int)e.data.l[2];
        static const int parts[8] = {P_TL, P_T, P_TR, P_R, P_BR, P_B, P_BL, P_L};
        if (dir == 8) beginDrag(c, P_CAPTION, (int)e.data.l[0], (int)e.data.l[1], true);
        else if (dir >= 0 && dir < 8 && c->framed && c->canResize()) beginDrag(c, parts[dir], (int)e.data.l[0], (int)e.data.l[1], false);
        else if (dir == 11) endDrag();
    } else if (e.message_type == AT(A_NET_MOVERESIZE_WINDOW)) {
        long fl = e.data.l[0];
        if (fl & 0x100) c->x = (int)e.data.l[1];
        if (fl & 0x200) c->y = (int)e.data.l[2];
        if (fl & 0x400) c->w = std::max(1, (int)e.data.l[3]);
        if (fl & 0x800) c->h = std::max(1, (int)e.data.l[4]);
        applyGeometry(c);
    }
}

static void handlePropertyNotify(XPropertyEvent& e) {
    if (e.window == root) {
        if (e.atom == AT(A_XROOTPMAP) || e.atom == AT(A_ESETROOT)) { if (g_comp) { reloadBackground(); markAll(); } }
        return;
    }
    Client* c = findWin(e.window);
    if (!c) return;
    if (e.atom == AT(A_NET_WM_NAME) || e.atom == XA_WM_NAME) { readTitle(c); drawClient(c); }
    else if (e.atom == AT(A_NET_WM_ICON)) { readIcon(c); drawClient(c); }
    else if (e.atom == XA_WM_NORMAL_HINTS) { readNormalHints(c); drawClient(c); }
    else if (e.atom == XA_WM_HINTS) readWmHints(c, nullptr);
    else if (e.atom == AT(A_NET_STRUT) || e.atom == AT(A_NET_STRUT_PARTIAL)) { readStrut(c); updateWorkArea(); }
    else if (e.atom == XA_WM_TRANSIENT_FOR) { Window t = 0; c->transientFor = XGetTransientForHint(dpy, c->win, &t) ? t : 0; }
}

static void screenChanged(XEvent* ev) {
    XRRUpdateConfiguration(ev); // must be given the event: it updates Xlib's idea of the screen size from it
    scrW = DisplayWidth(dpy, scr); scrH = DisplayHeight(dpy, scr);
    g_screenRect = IRect{0, 0, scrW, scrH};
    updateMonitors(); updateWorkArea();
    long g[2] = {scrW, scrH}; setCardinals(root, AT(A_NET_DESK_GEOM), g, 2);
    compResize();
    for (Client* c : g_clients) {
        if (c->maximized && !c->fullscreen) { c->maximized = false; c->x = c->sx; c->y = c->sy; c->w = c->sw; c->h = c->sh; setMaximized(c, true); }
        else if (c->fullscreen) { c->fullscreen = false; setFullscreen(c, true); }
    }
}

static void handleEvent(XEvent& ev) {
    switch (ev.type) {
    case MapRequest: {
        Client* c = findWin(ev.xmaprequest.window);
        if (c) { if (c->iconic) focusClient(c); else XMapWindow(dpy, c->frame ? c->frame : c->win); }
        else if (!manage(ev.xmaprequest.window, false)) XMapWindow(dpy, ev.xmaprequest.window);
        break; }
    case ConfigureRequest: {
        XConfigureRequestEvent& e = ev.xconfigurerequest;
        Client* c = findWin(e.window);
        if (c) {
            if (!c->maximized && !c->fullscreen) {
                if (e.value_mask & CWX) c->x = e.x;
                if (e.value_mask & CWY) c->y = e.y;
                if (e.value_mask & CWWidth) c->w = std::max(e.width, 1);
                if (e.value_mask & CWHeight) c->h = std::max(e.height, 1);
            }
            if ((e.value_mask & CWStackMode) && e.detail == Above && !c->dock) raiseClient(c);
            applyGeometry(c);
        } else {
            XWindowChanges wc; wc.x = e.x; wc.y = e.y; wc.width = e.width; wc.height = e.height; wc.border_width = e.border_width; wc.sibling = e.above; wc.stack_mode = e.detail;
            XConfigureWindow(dpy, e.window, (unsigned)e.value_mask, &wc);
        }
        break; }
    case UnmapNotify: {
        XUnmapEvent& e = ev.xunmap;
        if (g_comp && e.event == root) if (CWin* w = cwFind(e.window)) { w->mapped = false; cwFreePic(*w); markDirty(cwFullRect(*w)); }
        if (e.event == e.window || e.send_event) {
            Client* c = findWin(e.window);
            if (c) {
                if (c->ignoreUnmap > 0 && !e.send_event) c->ignoreUnmap--;
                else unmanage(c, false);
            }
        }
        break; }
    case DestroyNotify: {
        XDestroyWindowEvent& e = ev.xdestroywindow;
        if (g_comp && e.event == root) cwRemove(e.window);
        if (e.event == e.window) if (Client* c = findWin(e.window)) unmanage(c, true);
        break; }
    case MapNotify: {
        XMapEvent& e = ev.xmap;
        if (g_comp && e.event == root) {
            CWin* w = cwFind(e.window);
            if (!w) { cwAdd(e.window); w = cwFind(e.window); }
            if (w) { w->mapped = true; cwFreePic(*w); markDirty(cwFullRect(*w)); }
        }
        break; }
    case CreateNotify: if (g_comp && ev.xcreatewindow.parent == root) cwAdd(ev.xcreatewindow.window, g_cw.empty() ? None : g_cw.back().id); break;
    case ReparentNotify: if (g_comp && ev.xreparent.event == root) { if (ev.xreparent.parent == root) cwAdd(ev.xreparent.window, g_cw.empty() ? None : g_cw.back().id); else cwRemove(ev.xreparent.window); } break;
    case ConfigureNotify: {
        XConfigureEvent& e = ev.xconfigure;
        if (e.window == root) { if (e.width != scrW || e.height != scrH) screenChanged(&ev); break; }
        if (g_comp && e.event == root) if (CWin* w = cwFind(e.window)) {
            markDirty(cwFullRect(*w));
            if (w->w != e.width || w->h != e.height || w->bw != e.border_width) cwFreePic(*w);
            w->x = e.x; w->y = e.y; w->w = e.width; w->h = e.height; w->bw = e.border_width;
            cwRestack(e.window, e.above);
            markDirty(cwFullRect(*w));
        }
        break; }
    case CirculateNotify: if (g_comp && ev.xcirculate.event == root) cwRestack(ev.xcirculate.window, ev.xcirculate.place == PlaceOnTop ? (g_cw.empty() ? None : g_cw.back().id) : None); break;
    case PropertyNotify: handlePropertyNotify(ev.xproperty); break;
    case ClientMessage: handleClientMessage(ev.xclient); break;
    case ButtonPress: {
        XButtonEvent& e = ev.xbutton;
        if (g_drag.c) break;
        if (Client* c = findFrame(e.window)) handleFramePress(c, e);
        else if (Client* c2 = findWin(e.window)) handleClientPress(c2, e);
        break; }
    case ButtonRelease: {
        XButtonEvent& e = ev.xbutton;
        if (g_drag.c) { endDrag(); break; }
        if (Client* c = findFrame(e.window)) handleFrameRelease(c, e);
        break; }
    case MotionNotify: {
        XEvent last = ev; while (XCheckTypedEvent(dpy, MotionNotify, &last)) {}
        if (g_drag.c) dragMotion(last.xmotion.x_root, last.xmotion.y_root);
        else if (Client* c = findFrame(last.xmotion.window)) handleFrameMotion(c, last.xmotion);
        break; }
    case LeaveNotify: {
        if (Client* c = findFrame(ev.xcrossing.window)) if (!g_drag.c && c->hover != P_NONE && c->pressed == P_NONE) { c->hover = P_NONE; drawClient(c); }
        break; }
    case Expose: if (ev.xexpose.count == 0) if (Client* c = findFrame(ev.xexpose.window)) { c->upKey[0] = 0; drawClient(c); } break;
    case KeyPress: {
        KeySym ks = XLookupKeysym(&ev.xkey, 0);
        unsigned st = ev.xkey.state & ~(LockMask | Mod2Mask);
        Client* a = g_active;
        if (st == Mod1Mask && ks == XK_Tab) cycleWindows(false);
        else if (st == (Mod1Mask | ShiftMask) && ks == XK_Tab) cycleWindows(true);
        else if (st == Mod1Mask && ks == XK_F4 && a) closeClient(a);
        else if (st == Mod1Mask && ks == XK_F10 && a && a->canResize()) setMaximized(a, !a->maximized);
        else if (st == Mod1Mask && ks == XK_F9 && a) iconify(a);
        else if (st == Mod1Mask && ks == XK_F11 && a) setFullscreen(a, !a->fullscreen);
        else if (st == (Mod1Mask | ControlMask) && ks == XK_t) spawn(g_term);
        else if (st == (Mod1Mask | ControlMask) && ks == XK_q) g_quit = true;
        else if (st == (Mod1Mask | ControlMask) && ks == XK_r) g_reload = true;
        break; }
    case SelectionClear: g_quit = true; break;
    default:
        if (g_comp && ev.type == evDamageBase + XDamageNotify) {
            XDamageNotifyEvent& d = *(XDamageNotifyEvent*)&ev;
            if (CWin* w = cwFind(d.drawable)) {
                XDamageSubtract(dpy, d.damage, None, None);
                markDirty(IRect{w->x + w->bw + d.area.x, w->y + w->bw + d.area.y, w->x + w->bw + d.area.x + d.area.width, w->y + w->bw + d.area.y + d.area.height}, w->id);
            }
        } else if (haveShape && ev.type == evShapeBase + ShapeNotify) {
            if (g_comp) if (CWin* w = cwFind(((XShapeEvent*)&ev)->window)) { cwFreePic(*w); markDirty(cwFullRect(*w)); }
        } else if (haveRandr && ev.type == evRandrBase + RRScreenChangeNotify) screenChanged(&ev);
        break;
    }
}

// -------------------------------------------------------------------- setup ---

static void grabKeys() {
    struct K { KeySym ks; unsigned mods; };
    const K keys[] = {{XK_Tab, Mod1Mask}, {XK_Tab, Mod1Mask | ShiftMask}, {XK_F4, Mod1Mask}, {XK_F9, Mod1Mask}, {XK_F10, Mod1Mask}, {XK_F11, Mod1Mask},
                      {XK_t, Mod1Mask | ControlMask}, {XK_q, Mod1Mask | ControlMask}, {XK_r, Mod1Mask | ControlMask}};
    const unsigned extra[] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask};
    for (const K& k : keys) {
        KeyCode kc = XKeysymToKeycode(dpy, k.ks);
        if (!kc) continue;
        for (unsigned x : extra) XGrabKey(dpy, kc, k.mods | x, root, False, GrabModeAsync, GrabModeAsync);
    }
}
static void makeCursors() {
    g_curArrow = XCreateFontCursor(dpy, XC_left_ptr); g_curMove = XCreateFontCursor(dpy, XC_fleur);
    g_cur[0] = XCreateFontCursor(dpy, XC_left_side); g_cur[1] = XCreateFontCursor(dpy, XC_right_side);
    g_cur[2] = XCreateFontCursor(dpy, XC_top_side); g_cur[3] = XCreateFontCursor(dpy, XC_bottom_side);
    g_cur[4] = XCreateFontCursor(dpy, XC_top_left_corner); g_cur[5] = XCreateFontCursor(dpy, XC_top_right_corner);
    g_cur[6] = XCreateFontCursor(dpy, XC_bottom_left_corner); g_cur[7] = XCreateFontCursor(dpy, XC_bottom_right_corner);
}
static int detectDpi() {
    if (const char* rm = XResourceManagerString(dpy)) {
        const char* p = strstr(rm, "Xft.dpi:");
        if (p) { int v = atoi(p + 8); if (v >= 48 && v <= 480) return v; }
    }
    return 96;
}
static void loadWallpaperFile() {
    Image img;
    if (g_wallpaper.empty() || !platLoadImage(g_wallpaper, img)) { if (!g_wallpaper.empty()) fprintf(stderr, "fauxwm: cannot read wallpaper %s (PNG only)\n", g_wallpaper.c_str()); return; }
    Image out; out.alloc(scrW, scrH);
    double k = std::max((double)scrW / img.w, (double)scrH / img.h);
    int sw = (int)std::ceil(img.w * k), sh = (int)std::ceil(img.h * k);
    Surface s = surfaceOf(out);
    drawSub(s, img, IRect{0, 0, img.w, img.h}, IRect{(scrW - sw) / 2, (scrH - sh) / 2, (scrW - sw) / 2 + sw, (scrH - sh) / 2 + sh});
    g_wallPm = XCreatePixmap(dpy, root, scrW, scrH, DefaultDepth(dpy, scr));
    XImage* im = XCreateImage(dpy, DefaultVisual(dpy, scr), DefaultDepth(dpy, scr), ZPixmap, 0, (char*)out.px.data(), scrW, scrH, 32, scrW * 4);
    GC gc = XCreateGC(dpy, g_wallPm, 0, nullptr);
    XPutImage(dpy, g_wallPm, gc, im, 0, 0, 0, 0, scrW, scrH);
    XFreeGC(dpy, gc); im->data = nullptr; XDestroyImage(im);
}

static void onSignal(int sig) { if (sig == SIGHUP) g_reload = true; else g_quit = true; }

static void usage() {
    printf("fauxwm - a window manager that wears Windows, GTK, xfwm4, Metacity and Openbox themes\n\n"
           "usage: fauxwm [options] [THEME]\n"
           "  THEME                a theme folder (xfwm4/, metacity-1/, openbox-3/, gtk-3.0/) or a .msstyles file\n"
           "  --engine NAME        force xfwm4, metacity, openbox, msstyles or flat\n"
           "  --variant NAME       colour scheme of a Windows XP style (homestead, metallic, ...)\n"
           "  --no-composite       do not composite (frames get square-cut shapes, no shadows or glass)\n"
           "  --no-shadow          no window shadows       --no-blur   no glass blur\n"
           "  --profile            write timings to /tmp/fauxwm-profile.txt every 2 s\n"
           "  --dpi N              override the screen DPI (default: Xft.dpi, else 96)\n"
           "  --titlebar-height N  caption height at 96 dpi that themes size their title bar from (default 31)\n"
           "  --wallpaper FILE.png / --bg RRGGBB   the desktop background\n"
           "  --font FAMILY        title font (default: Sans)\n"
           "  --dark | --light     title bar colours of flat styles (default: follow GTK)\n"
           "  --win10              flat Windows styles with square corners (no Windows 11 rounding)\n"
           "  --term CMD           what Ctrl+Alt+T starts       --run CMD   start a program when ready (repeatable)\n"
           "  --replace            replace a running window manager\n"
           "options can also live in ~/.config/fauxwm/config, one per line (\"theme /path/to/aero.msstyles\", \"wallpaper /path.png\", \"no-shadow\")\n"
           "  --verbose            log what is going on to stderr\n\n"
           "keys: Alt+Tab / Alt+Shift+Tab switch, Alt+F4 close, Alt+F10 maximise, Alt+F9 minimise, Alt+F11 fullscreen,\n"
           "      Alt+drag move, Alt+right-drag resize, Ctrl+Alt+T terminal, Ctrl+Alt+R reload theme, Ctrl+Alt+Q quit\n");
}

int main(int argc, char** argv) {
    std::vector<std::string> runCmds;
    g_term = "x-terminal-emulator || xterm || gnome-terminal || konsole || xfce4-terminal";
    // options come from ~/.config/fauxwm/config (one "option value" per line, "#" comments; a bare path is the theme),
    // then from the command line, which wins
    std::vector<std::string> args;
    {
        std::string cfg; const char* xdg = getenv("XDG_CONFIG_HOME"); const char* home = getenv("HOME");
        std::string path = xdg && *xdg ? std::string(xdg) + "/fauxwm/config" : std::string(home ? home : "") + "/.config/fauxwm/config";
        if (platReadFile(path, cfg)) for (std::string line : splitLines(cfg)) {
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;
            size_t sp = line.find_first_of(" \t=");
            if (line[0] == '/' || line[0] == '~' || line[0] == '.') { if (line[0] == '~' && home) line = std::string(home) + line.substr(1); args.push_back(line); continue; }
            std::string key = trim(line.substr(0, sp)), val = sp == std::string::npos ? "" : trim(line.substr(sp + 1));
            if (!val.empty() && val[0] == '=') val = trim(val.substr(1));
            if (key == "theme") { if (!val.empty() && val[0] == '~' && home) val = std::string(home) + val.substr(1); args.push_back(val); continue; }
            args.push_back("--" + key); if (!val.empty()) args.push_back(val);
        }
        for (int i = 1; i < argc; i++) args.push_back(argv[i]);
    }
    bool dpiForced = false;
    for (size_t i = 0; i < args.size(); i++) {
        std::string a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--help" || a == "-h") { usage(); return 0; }
        else if (a == "--engine") g_prefer = lower(next());
        else if (a == "--variant") g_styleVariant = next();
        else if (a == "--no-composite") g_wantComp = false;
        else if (a == "--no-shadow") g_wantShadow = false;
        else if (a == "--no-blur") g_wantBlur = false;
        else if (a == "--dpi") { g_dpi = std::clamp(atoi(next().c_str()), 48, 480); dpiForced = true; }
        else if (a == "--titlebar-height") g_titleH96 = std::clamp(atoi(next().c_str()), 12, 80);
        else if (a == "--wallpaper") g_wallpaper = next();
        else if (a == "--bg") g_bgColor = (uint32_t)strtoul(next().c_str(), nullptr, 16);
        else if (a == "--font") g_fontFamily = next();
        else if (a == "--dark") { g_darkMode = true; g_darkForced = true; }
        else if (a == "--light") { g_darkMode = false; g_darkForced = true; }
        else if (a == "--win10") g_fakeBuild = 19045;
        else if (a == "--term") g_term = next();
        else if (a == "--run") runCmds.push_back(next());
        else if (a == "--replace") g_replace = true;
        else if (a == "--verbose" || a == "-v") g_verbose = true;
        else if (a == "--profile") { prof::on = true; prof::syncFn = [] { XSync(dpy, False); }; }
        else if (a == "--force-glass") g_forceGlass = true;
        else if (a == "--display") setenv("DISPLAY", next().c_str(), 1);
        else if (!a.empty() && a[0] == '-') { fprintf(stderr, "fauxwm: unknown option %s (try --help)\n", a.c_str()); return 2; }
        else g_themeDir = a;
    }
    dpy = XOpenDisplay(nullptr);
    if (!dpy) { fprintf(stderr, "fauxwm: cannot open the X display\n"); return 1; }
    scr = DefaultScreen(dpy); root = RootWindow(dpy, scr);
    scrW = DisplayWidth(dpy, scr); scrH = DisplayHeight(dpy, scr); depthDef = DefaultDepth(dpy, scr);
    XInternAtoms(dpy, (char**)atomNames, A_COUNT, False, atoms);
    if (!dpiForced) g_dpi = detectDpi();
    signal(SIGCHLD, SIG_IGN); signal(SIGPIPE, SIG_IGN);
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = onSignal;
    sigaction(SIGTERM, &sa, nullptr); sigaction(SIGINT, &sa, nullptr); sigaction(SIGHUP, &sa, nullptr);
    XSetErrorHandler(xerrIgnore);

    // ---- become the window manager
    g_wmCheck = XCreateSimpleWindow(dpy, root, -100, -100, 1, 1, 0, 0, 0);
    XSelectInput(dpy, g_wmCheck, StructureNotifyMask);
    Window oldOwner = XGetSelectionOwner(dpy, AT(A_WM_S0));
    if (oldOwner && !g_replace) { fprintf(stderr, "fauxwm: another window manager is running (use --replace to take over)\n"); return 1; }
    XSetSelectionOwner(dpy, AT(A_WM_S0), g_wmCheck, CurrentTime);
    if (oldOwner) {
        XSelectInput(dpy, oldOwner, StructureNotifyMask);
        for (int i = 0; i < 100; i++) { XEvent e; bool gone = false; while (XCheckTypedWindowEvent(dpy, oldOwner, DestroyNotify, &e)) gone = true; if (gone) break; usleep(50000); }
    }
    XSetErrorHandler(xerrStartup); g_redirectFailed = false;
    XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask | PropertyChangeMask | StructureNotifyMask | ButtonPressMask);
    XSync(dpy, False);
    XSetErrorHandler(xerrIgnore);
    if (g_redirectFailed) { fprintf(stderr, "fauxwm: another window manager is already running\n"); return 1; }

    int sev, ser; haveShape = XShapeQueryExtension(dpy, &evShapeBase, &ser);
    { int rer; haveRandr = XRRQueryExtension(dpy, &evRandrBase, &rer); }
    if (haveRandr) XRRSelectInput(dpy, root, RRScreenChangeNotifyMask);
    (void)sev;
    g_screenRect = IRect{0, 0, scrW, scrH};
    makeCursors(); makeDefaultIcon();
    XDefineCursor(dpy, root, g_curArrow);
    updateMonitors(); updateWorkArea();

    // EWMH
    Window chk = g_wmCheck;
    setWindows(root, AT(A_NET_SUPPORTING), &chk, 1); setWindows(g_wmCheck, AT(A_NET_SUPPORTING), &chk, 1);
    XChangeProperty(dpy, g_wmCheck, AT(A_NET_WM_NAME), AT(A_UTF8), 8, PropModeReplace, (const unsigned char*)"fauxwm", 6);
    Atom sup[] = {AT(A_NET_SUPPORTED), AT(A_NET_SUPPORTING), AT(A_NET_CLIENT_LIST), AT(A_NET_CLIENT_STACK), AT(A_NET_ACTIVE), AT(A_NET_NUM_DESK), AT(A_NET_CUR_DESK),
        AT(A_NET_DESK_GEOM), AT(A_NET_DESK_VIEW), AT(A_NET_WORKAREA), AT(A_NET_WM_NAME), AT(A_NET_WM_ICON), AT(A_NET_WM_STATE), AT(A_NET_WM_STATE_FULLSCREEN),
        AT(A_NET_WM_STATE_MAXV), AT(A_NET_WM_STATE_MAXH), AT(A_NET_WM_STATE_HIDDEN), AT(A_NET_WM_STATE_ABOVE), AT(A_NET_WM_STATE_BELOW), AT(A_NET_WM_STATE_FOCUSED),
        AT(A_NET_WM_TYPE), AT(A_TYPE_DESKTOP), AT(A_TYPE_DOCK), AT(A_TYPE_TOOLBAR), AT(A_TYPE_MENU), AT(A_TYPE_UTILITY), AT(A_TYPE_SPLASH), AT(A_TYPE_DIALOG),
        AT(A_TYPE_NORMAL), AT(A_NET_FRAME_EXTENTS), AT(A_NET_CLOSE), AT(A_NET_MOVERESIZE_WINDOW), AT(A_NET_WM_MOVERESIZE), AT(A_NET_REQUEST_FRAME_EXTENTS),
        AT(A_NET_STRUT), AT(A_NET_STRUT_PARTIAL)};
    setAtoms(root, AT(A_NET_SUPPORTED), sup, (int)(sizeof sup / sizeof sup[0]));
    long one = 1, zero = 0, geom[2] = {scrW, scrH}, vp[2] = {0, 0};
    setCardinals(root, AT(A_NET_NUM_DESK), &one, 1); setCardinals(root, AT(A_NET_CUR_DESK), &zero, 1);
    setCardinals(root, AT(A_NET_DESK_GEOM), geom, 2); setCardinals(root, AT(A_NET_DESK_VIEW), vp, 2);

    // ---- compositing
    g_comp = g_wantComp && compInit();
    if (g_wantComp && !g_comp) fprintf(stderr, "fauxwm: compositing is not available here; running without it\n");
    loadWallpaperFile();
    if (g_comp) reloadBackground();
    else {
        if (g_wallPm) XSetWindowBackgroundPixmap(dpy, root, g_wallPm); else XSetWindowBackground(dpy, root, g_bgColor);
        XClearWindow(dpy, root);
    }

    // ---- the theme
    std::string err;
    g_engine = loadThemeEngine(g_themeDir, g_prefer, err);
    if (!g_engine) { fprintf(stderr, "fauxwm: %s\nfauxwm: using the built-in flat theme instead.\n", err.c_str()); g_engine.reset(new FlatEngine()); }
    g_engine->setBlurBacked(g_comp && g_wantBlur);
    logf_("engine=%s composite=%d dpi=%d", g_engine->kind(), (int)g_comp, g_dpi);

    grabKeys();
    // ---- adopt windows that are already there
    {
        Window r, p, *ch = nullptr; unsigned n = 0;
        if (XQueryTree(dpy, root, &r, &p, &ch, &n) && ch) {
            if (g_comp) for (unsigned i = 0; i < n; i++) cwAdd(ch[i]);
            for (unsigned i = 0; i < n; i++) {
                XWindowAttributes a;
                if (!XGetWindowAttributes(dpy, ch[i], &a) || a.override_redirect || a.c_class == InputOnly) continue;
                if (a.map_state == IsViewable) manage(ch[i], true);
            }
            XFree(ch);
        }
    }
    focusClient(topClient());
    if (g_comp) markAll();
    for (const std::string& c : runCmds) spawn(c);
    XFlush(dpy);

    // ---- main loop
    int fd = ConnectionNumber(dpy);
    uint64_t lastPaint = 0;
    while (!g_quit) {
        while (XPending(dpy)) {
            XEvent ev; XNextEvent(dpy, &ev);
            if (prof::on) { if (ev.type == MotionNotify) prof::add(prof::cMotion); else if (ev.type == Expose) prof::add(prof::cExpose); else if (g_comp && ev.type == evDamageBase + XDamageNotify) prof::add(prof::cDamage); }
            { prof::Scope p(prof::Ev); handleEvent(ev); }
            if (g_quit) break;
        }
        prof::report(scrW, scrH);
        if (g_reload) { g_reload = false; reloadTheme(); }
        int timeout = 300;
        if (g_comp && g_dirtyAny) {
            uint64_t now = nowMs();
            if (now - lastPaint >= 7) { compPaint(); lastPaint = nowMs(); timeout = XPending(dpy) ? 0 : 300; }
            else timeout = (int)(7 - (now - lastPaint));
        }
        if (XPending(dpy)) continue;
        struct pollfd pf = {fd, POLLIN, 0};
        poll(&pf, 1, timeout);
    }
    // ---- give the windows back
    while (!g_clients.empty()) unmanage(g_clients.back(), false);
    compShutdown();
    XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
    XDeleteProperty(dpy, root, AT(A_NET_ACTIVE)); XDeleteProperty(dpy, root, AT(A_NET_SUPPORTING));
    XSync(dpy, False);
    XCloseDisplay(dpy);
    return 0;
}
