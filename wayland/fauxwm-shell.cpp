// fauxwm-shell - fauxwm for Wayland: a shell plugin for the Weston compositor (libweston 13).
//
// Wayland has no separate window manager: the compositor is the window manager. This plugin is Weston's
// "shell": it lays out the windows, handles the keyboard and mouse for them, and draws the frames with the
// same theme engines as the Windows and X11 editions (xfwm4, Metacity, Openbox, GTK, Windows .msstyles).
//
// Weston cannot draw anything of its own, so a small client that lives inside this process (the "helper")
// owns the shared-memory buffers that the frames, the wallpaper and the mouse cursors are made of.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <xcb/xcb.h>
#include <set>
#include <libweston/libweston.h>
#include <libweston/desktop.h>
#include <libweston/xwayland-api.h>
#include <weston/weston.h>
#include <wayland-server-core.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <linux/input-event-codes.h>
#include "xdg-decoration-unstable-v1-server-protocol.h"
#include "viewporter-client-protocol.h"

#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <cstdarg>
#include <unordered_map>

#include "../fxcore.h"
#include "../fxthemes.h"
#include "../linux/fxplat_x11.h"

#define FX_EXPORT extern "C" __attribute__((visibility("default")))

// ----------------------------------------------------------------- settings ---

static weston_compositor* g_ec;
static weston_desktop* g_desktop;
static wl_event_loop* g_loop;
static weston_layer g_bgLayer, g_normal, g_hidden;
static std::unique_ptr<Engine> g_engine;
static int g_dpi = 96, g_S = 1;            // g_S: the output scale; frames are drawn at g_S times the logical size
static bool g_dpiForced = false, g_wantShadow = true, g_verbose = false;
static int g_titleH96 = 31;
static int g_shM = 0;                      // shadow margin in device pixels (0 = no shadows)
static std::string g_themeDir, g_prefer, g_wallpaper, g_term;
static uint32_t g_bgColor = 0x1b2838;
static std::vector<std::string> g_runCmds;
static Image g_defaultIcon, g_wallImg;

static void logf_(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char* fmt, ...) {
    if (!g_verbose) return;
    char buf[512]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    weston_log("fauxwm: %s\n", buf);
}
static uint64_t nowMs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static inline int dnS(int v) { return (int)std::floor((double)v / g_S) * g_S; }
static inline int upS(int v) { return (int)std::ceil((double)v / g_S) * g_S; }
static inline int fdivS(int v) { return (int)std::floor((double)v / g_S); }
static inline int cdivS(int v) { return (int)std::ceil((double)v / g_S); }

struct Win;
struct HSurf;

// --------------------------------------------------- the helper client ---
// A real Wayland client connected to ourselves through a socket pair and served from Weston's own event
// loop. It makes the surfaces whose pixels this shell draws: frames, wallpaper, the mouse cursor.

struct Helper {
    wl_client* sc = nullptr;                 // the server's end
    wl_display* cd = nullptr;                // the client's end
    wl_registry* reg = nullptr;
    wl_compositor* comp = nullptr; wl_shm* shm = nullptr; wl_seat* seat = nullptr; wl_pointer* ptr = nullptr;
    wp_viewporter* vp = nullptr;
    wl_event_source* src = nullptr;
    wl_cursor_theme* theme = nullptr; wl_surface* curSurf = nullptr;
    uint32_t serial = 0; bool inFocus = false; bool ready = false; bool flushPending = false;
    std::string want = "left_ptr", applied;
};
static Helper H;

struct HSurf {
    wl_surface* cs = nullptr; uint32_t id = 0;
    weston_surface* ws = nullptr; weston_view* view = nullptr;
    wl_buffer* buf = nullptr; uint32_t* px = nullptr; size_t bytes = 0; int bw = 0, bh = 0;
    wl_buffer* oldBuf = nullptr;
    wp_viewport* vpt = nullptr;
    weston_layer* layer = nullptr; weston_layer* layerCur = nullptr; bool mapped = false, hasContent = false;
    double gx = 0, gy = 0;                   // where the view is, logical global coordinates
    int kind = 0;                            // 0 frame piece, 1 wallpaper, 2 grab focus
    Win* owner = nullptr; int piece = 0;
};
static std::unordered_map<uint32_t, HSurf*> g_hsById;
static std::vector<HSurf*> g_freePieces;
static void restackSoon();

static void helperFlushSoon() {
    if (H.flushPending || !H.cd) return;
    H.flushPending = true;
    wl_event_loop_add_idle(g_loop, [](void*) { H.flushPending = false; if (H.cd) wl_display_flush(H.cd); }, nullptr);
}

static HSurf* hsNew(int kind) {
    HSurf* hs = new HSurf();
    hs->kind = kind;
    hs->cs = wl_compositor_create_surface(H.comp);
    hs->id = wl_proxy_get_id((wl_proxy*)hs->cs);
    g_hsById[hs->id] = hs;
    helperFlushSoon();
    return hs;
}
static void hsApply(HSurf* hs) {
    if (!hs->ws) return;
    if (!hs->view) hs->view = weston_view_create(hs->ws);
    weston_coord_global p; p.c = weston_coord(hs->gx, hs->gy);
    weston_view_set_position(hs->view, p);
    if (hs->layer && weston_surface_has_content(hs->ws)) {
        // committing no buffer unmaps a surface for good: look at the real state, not at what we did last
        if (!weston_surface_is_mapped(hs->ws)) weston_surface_map(hs->ws);
        hs->mapped = true;
        if (!weston_view_is_mapped(hs->view) || hs->layerCur != hs->layer) {
            weston_view_move_to_layer(hs->view, &hs->layer->view_list);
            hs->layerCur = hs->layer;
            if (hs->kind == 0) restackSoon();   // a frame has to sit under its own window
        }
    }
    weston_view_update_transform(hs->view);
}
static void hsCommitted(weston_surface* s, struct weston_coord_surface) {
    HSurf* hs = (HSurf*)s->committed_private;
    if (hs) hsApply(hs);
}
static HSurf* hsOfSurface(weston_surface* s) {
    return s && s->committed == hsCommitted ? (HSurf*)s->committed_private : nullptr;
}
// The server learns of the helper's surfaces through create_surface_signal; pair them up by object id.
static wl_listener g_createSurfaceL;
static void onCreateSurface(wl_listener*, void* data) {
    weston_surface* ws = (weston_surface*)data;
    if (!H.sc || !ws->resource || wl_resource_get_client(ws->resource) != H.sc) return;
    auto it = g_hsById.find(wl_resource_get_id(ws->resource));
    if (it == g_hsById.end()) return;
    HSurf* hs = it->second;
    hs->ws = ws;
    weston_surface_set_role(ws, "fauxwm-shell", nullptr, 0);
    ws->committed = hsCommitted; ws->committed_private = hs;
    hsApply(hs);
}

// shared-memory pixels for a surface; returns where to draw
static uint32_t* hsBuffer(HSurf* hs, int w, int h) {
    if (hs->buf && hs->bw == w && hs->bh == h) return hs->px;
    if (hs->oldBuf) { wl_buffer_destroy(hs->oldBuf); hs->oldBuf = nullptr; }
    if (hs->buf) { hs->oldBuf = hs->buf; hs->buf = nullptr; }
    if (hs->px) { munmap(hs->px, hs->bytes); hs->px = nullptr; }
    size_t bytes = (size_t)w * h * 4;
    int fd = memfd_create("fauxwm-frame", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)bytes) < 0) { if (fd >= 0) close(fd); return nullptr; }
    void* m = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) { close(fd); return nullptr; }
    wl_shm_pool* pool = wl_shm_create_pool(H.shm, fd, (int32_t)bytes);
    hs->buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool); close(fd);
    hs->px = (uint32_t*)m; hs->bytes = bytes; hs->bw = w; hs->bh = h;
    return hs->px;
}
static void hsInput(HSurf* hs, const std::vector<IRect>& rects) {
    wl_region* r = wl_compositor_create_region(H.comp);
    for (const IRect& q : rects) if (!q.empty()) wl_region_add(r, q.l, q.t, q.w(), q.h());
    wl_surface_set_input_region(hs->cs, r);
    wl_region_destroy(r);
}
static void hsCommit(HSurf* hs, int scale) {
    wl_surface_set_buffer_scale(hs->cs, scale);
    wl_surface_attach(hs->cs, hs->buf, 0, 0);
    wl_surface_damage_buffer(hs->cs, 0, 0, hs->bw, hs->bh);
    wl_surface_commit(hs->cs);
    if (hs->oldBuf) { wl_buffer_destroy(hs->oldBuf); hs->oldBuf = nullptr; }
    hs->hasContent = true;
    helperFlushSoon();
}
// take the picture away (the surface stays, to be used again)
static void hsHide(HSurf* hs) {
    if (!hs->hasContent) return;
    wl_surface_attach(hs->cs, nullptr, 0, 0);
    wl_surface_commit(hs->cs);
    if (hs->buf) { wl_buffer_destroy(hs->buf); hs->buf = nullptr; }
    if (hs->oldBuf) { wl_buffer_destroy(hs->oldBuf); hs->oldBuf = nullptr; }
    if (hs->px) { munmap(hs->px, hs->bytes); hs->px = nullptr; }
    hs->bw = hs->bh = 0; hs->hasContent = false; hs->mapped = false; hs->layerCur = nullptr;
    helperFlushSoon();
}
static void hsPlace(HSurf* hs, double x, double y, weston_layer* layer) {
    hs->gx = x; hs->gy = y; hs->layer = layer;
    hsApply(hs);
}

// ---- the mouse cursor: the helper owns the pointer image whenever the pointer is over one of its surfaces
static void applyCursor() {
    if (!H.ready || !H.ptr || !H.inFocus || !H.theme || !H.curSurf) return;
    const char* names[] = {H.want.c_str(), "left_ptr", "default", "arrow"};
    wl_cursor* c = nullptr;
    for (const char* n : names) if ((c = wl_cursor_theme_get_cursor(H.theme, n)) != nullptr) break;
    if (!c || c->image_count == 0) return;
    wl_cursor_image* im = c->images[0];
    wl_surface_set_buffer_scale(H.curSurf, g_S);
    wl_surface_attach(H.curSurf, wl_cursor_image_get_buffer(im), 0, 0);
    wl_surface_damage_buffer(H.curSurf, 0, 0, (int)im->width, (int)im->height);
    wl_surface_commit(H.curSurf);
    wl_pointer_set_cursor(H.ptr, H.serial, H.curSurf, (int)im->hotspot_x / g_S, (int)im->hotspot_y / g_S);
    helperFlushSoon();
}
static void setCursor(const char* name) {
    if (H.want == name && H.applied == name) return;
    H.want = name; H.applied = name;
    applyCursor();
}
static void loadCursorTheme() {
    if (H.theme) { wl_cursor_theme_destroy(H.theme); H.theme = nullptr; }
    const char* sz = getenv("XCURSOR_SIZE");
    int size = sz && atoi(sz) > 0 ? atoi(sz) : 24;
    H.theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), size * g_S, H.shm);
}
static void ptrEnter(void*, wl_pointer*, uint32_t serial, wl_surface*, wl_fixed_t, wl_fixed_t) { H.serial = serial; H.inFocus = true; H.applied.clear(); applyCursor(); H.applied = H.want; }
static void ptrLeave(void*, wl_pointer*, uint32_t, wl_surface*) { H.inFocus = false; }
static void ptrNop2(void*, wl_pointer*, uint32_t, wl_fixed_t, wl_fixed_t) {}
static void ptrNopB(void*, wl_pointer*, uint32_t, uint32_t, uint32_t, uint32_t) {}
static void ptrNopA(void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {}
static void ptrNop0(void*, wl_pointer*) {}
static void ptrNopU(void*, wl_pointer*, uint32_t) {}
static void ptrNopUU(void*, wl_pointer*, uint32_t, uint32_t) {}
static void ptrNopUI(void*, wl_pointer*, uint32_t, int32_t) {}
static void seatCaps(void*, wl_seat* seat, uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !H.ptr) {
        H.ptr = wl_seat_get_pointer(seat);
        static wl_pointer_listener pl;
        pl.enter = ptrEnter; pl.leave = ptrLeave; pl.motion = ptrNop2; pl.button = ptrNopB; pl.axis = ptrNopA;
        pl.frame = ptrNop0; pl.axis_source = ptrNopU; pl.axis_stop = ptrNopUU; pl.axis_discrete = ptrNopUI;
        pl.axis_value120 = ptrNopUI; pl.axis_relative_direction = ptrNopUU;
        wl_pointer_add_listener(H.ptr, &pl, nullptr);
    }
}
static void seatName(void*, wl_seat*, const char*) {}

static void shellReady();
static void regGlobal(void*, wl_registry* reg, uint32_t name, const char* iface, uint32_t ver) {
    if (!strcmp(iface, "wl_compositor")) H.comp = (wl_compositor*)wl_registry_bind(reg, name, &wl_compositor_interface, std::min(ver, 4u));
    else if (!strcmp(iface, "wl_shm")) H.shm = (wl_shm*)wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "wp_viewporter")) H.vp = (wp_viewporter*)wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    else if (!strcmp(iface, "wl_seat") && !H.seat) {
        H.seat = (wl_seat*)wl_registry_bind(reg, name, &wl_seat_interface, std::min(ver, 5u));
        static wl_seat_listener sl; sl.capabilities = seatCaps; sl.name = seatName;
        wl_seat_add_listener(H.seat, &sl, nullptr);
    }
    if (!H.ready && H.comp && H.shm && H.seat) {
        H.ready = true;
        H.curSurf = wl_compositor_create_surface(H.comp);
        loadCursorTheme();
        shellReady();
    }
}
static void regRemove(void*, wl_registry*, uint32_t) {}
static int helperIO(int, uint32_t mask, void*) {
    if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) { logf_("the helper connection broke"); return 0; }
    while (wl_display_prepare_read(H.cd) != 0) wl_display_dispatch_pending(H.cd);
    wl_display_read_events(H.cd);
    wl_display_dispatch_pending(H.cd);
    wl_display_flush(H.cd);
    return 0;
}
static bool helperInit() {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) return false;
    H.sc = wl_client_create(g_ec->wl_display, sv[0]);
    H.cd = wl_display_connect_to_fd(sv[1]);
    if (!H.sc || !H.cd) return false;
    H.reg = wl_display_get_registry(H.cd);
    static wl_registry_listener rl; rl.global = regGlobal; rl.global_remove = regRemove;
    wl_registry_add_listener(H.reg, &rl, nullptr);
    H.src = wl_event_loop_add_fd(g_loop, wl_display_get_fd(H.cd), WL_EVENT_READABLE, helperIO, nullptr);
    wl_display_flush(H.cd);
    return true;
}

// ------------------------------------------------------------------ outputs ---

struct Out { weston_output* o = nullptr; HSurf* bg = nullptr; Image blur; int bq = 4; };
static std::vector<Out*> g_outs;
static IRect outRect(const weston_output* o) {
    int x = (int)std::lround(o->pos.c.x), y = (int)std::lround(o->pos.c.y);
    return IRect{x, y, x + o->width, y + o->height};
}
static IRect firstOutRect() { return g_outs.empty() ? IRect{0, 0, 1280, 800} : outRect(g_outs[0]->o); }
// the output holding (px,py), logical global coordinates
static IRect outRectAt(int px, int py) {
    for (Out* o : g_outs) { IRect r = outRect(o->o); if (r.has(px, py)) return r; }
    return firstOutRect();
}
static IRect devOf(const IRect& r) { return IRect{r.l * g_S, r.t * g_S, r.r * g_S, r.b * g_S}; }

// ------------------------------------------------------------------ windows ---

struct Win {
    weston_desktop_surface* ds = nullptr; weston_surface* surf = nullptr; weston_view* view = nullptr;
    std::wstring title; std::string appId; Image icon; bool realIcon = false;
    int x = 0, y = 0, w = 0, h = 0;          // the content (window geometry): logical global coordinates
    int gx = 0, gy = 0;                      // where that geometry starts inside the surface
    bool mapped = false, ssd = false, xwl = false, maximized = false, fullscreen = false, minimized = false;
    bool active = false, glass = false, dead = false;
    Win* parent = nullptr;
    int rx = 0, ry = 0, rw = 0, rh = 0;      // geometry to go back to
    bool applyPos = false; int tx = 0, ty = 0, tw = 0, th = 0; // position to take once the client has resized
    int edges = 0, anchorR = 0, anchorB = 0; // while being resized
    bool xwlPosSet = false; int xwlX = 0, xwlY = 0;
    FrameIn in; FrameOut out; IRect pr[4]; HSurf* pc[4] = {nullptr, nullptr, nullptr, nullptr}; Image pimg[4];
    IRect box;                               // the solid part of the frame (device pixels): shadows follow it
    int hover = P_NONE, pressed = P_NONE;
    bool redrawQueued = false; unsigned redrawMask = 0;
    int lastW = -1, lastH = -1;
    wl_listener metaL; wl_resource* decoRes = nullptr;
    bool frameOn() const { return ssd && mapped && !fullscreen; }
    bool canResize() const {
        if (fullscreen) return false;
        weston_size mn = weston_desktop_surface_get_min_size(ds), mx = weston_desktop_surface_get_max_size(ds);
        return !(mx.width > 0 && mx.height > 0 && mn.width >= mx.width && mn.height >= mx.height);
    }
};
static std::vector<Win*> g_wins;             // in the order they appeared
static std::vector<Win*> g_stack;            // bottom to top
static Win* g_active = nullptr;
static int g_cascade = 0;

static Win* winOfSurface(weston_surface* s) {
    if (!s) return nullptr;
    s = weston_surface_get_main_surface(s);
    if (!s || !weston_surface_is_desktop_surface(s)) return nullptr;
    weston_desktop_surface* ds = weston_surface_get_desktop_surface(s);
    return ds ? (Win*)weston_desktop_surface_get_user_data(ds) : nullptr;
}
static bool winAlive(Win* w) { return std::find(g_wins.begin(), g_wins.end(), w) != g_wins.end(); }
static weston_layer* layerFor(const Win* w) { return w->minimized ? &g_hidden : &g_normal; }
static weston_seat* firstSeat() {
    if (wl_list_empty(&g_ec->seat_list)) return nullptr;
    return wl_container_of(g_ec->seat_list.next, (weston_seat*)nullptr, link);
}

// ---- icons: Wayland has no window icon protocol, so look the application's icon up by its app id
static std::string findIconFile(const std::string& id) {
    if (id.empty()) return "";
    std::vector<std::string> dirs;
    const char* xdh = getenv("XDG_DATA_HOME"); const char* home = getenv("HOME");
    if (xdh && *xdh) dirs.push_back(xdh); else if (home) dirs.push_back(std::string(home) + "/.local/share");
    std::string xd = getenv("XDG_DATA_DIRS") ? getenv("XDG_DATA_DIRS") : "/usr/local/share:/usr/share";
    for (size_t p = 0; p <= xd.size();) { size_t e = xd.find(':', p); if (e == std::string::npos) e = xd.size(); if (e > p) dirs.push_back(xd.substr(p, e - p)); p = e + 1; }
    for (const std::string& d : dirs)
        for (const char* sz : {"48x48", "64x64", "32x32", "128x128", "256x256", "24x24"})
            for (const char* th : {"hicolor", "Adwaita", "gnome", "Humanity"}) {
                std::string f = d + "/icons/" + th + "/" + sz + "/apps/" + id + ".png";
                if (platIsFile(f)) return f;
            }
    for (const std::string& d : dirs) { std::string f = d + "/pixmaps/" + id + ".png"; if (platIsFile(f)) return f; }
    return "";
}
static void makeDefaultIcon() {
    g_defaultIcon.alloc(16, 16);
    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
        bool edge = x == 0 || y == 0 || x == 15 || y == 15 || y == 4;
        uint32_t c = y < 4 || (x == 0 || x == 15) ? 0xff3a6ea5 : edge ? 0xff56616e : 0xfff4f6f8;
        if (x < 1 && y < 1) c = 0;
        g_defaultIcon.px[y * 16 + x] = c;
    }
}
static void refreshMeta(Win* w) {
    const char* t = weston_desktop_surface_get_title(w->ds);
    w->title = utf8ToW(t ? t : "");
    const char* a = weston_desktop_surface_get_app_id(w->ds);
    std::string id = a ? a : "";
    if (id != w->appId || (!w->realIcon && w->icon.w == 0)) {
        w->appId = id; w->realIcon = false; w->icon = Image();
        std::string f = findIconFile(id);
        if (!f.empty() && platLoadImage(f, w->icon) && w->icon.ok()) w->realIcon = true;
    }
}

// ----------------------------------------------------------- frame layout ---

static void setFrameIn(Win* w) {
    FrameIn& in = w->in;
    in.dpi = g_dpi;
    in.nativeTitleH = (int)std::lround(g_titleH96 * g_dpi / 96.0);
    // global device coordinates: styles pin their glass reflection to the screen
    in.inner = IRect{w->x * g_S, w->y * g_S, (w->x + w->w) * g_S, (w->y + w->h) * g_S};
    in.nativeVis = in.inner;
    in.active = w->active; in.maximized = w->maximized; in.tool = false;
    in.rtl = in.rtlReading = false;
    in.resizable = w->canResize() && !w->maximized;
    in.hasClose = true; in.hasIcon = true; in.hasMinMax = !w->parent;
    in.minEn = true; in.maxEn = w->canResize(); in.closeEn = true;
    in.title = w->title;
    in.icon = w->realIcon ? (void*)&w->icon : (void*)&g_defaultIcon;
    in.hover = w->hover; in.pressed = w->pressed;
}
static IRect screenOfWin(const Win* w) { return outRectAt(w->x + w->w / 2, w->y + w->h / 2); }
static void frameLayout(Win* w) {
    g_screenRect = devOf(screenOfWin(w));
    setFrameIn(w);
    w->out = FrameOut();
    g_engine->layout(w->in, w->out);
}
struct Insets { int l, t, r, b; };          // logical
static Insets insetsOf(Win* w) {
    if (!w->ssd) return Insets{0, 0, 0, 0};
    frameLayout(w);
    const IRect& o = w->out.outer; const IRect& in = w->in.inner;
    return Insets{cdivS(std::max(0, in.l - o.l)), cdivS(std::max(0, in.t - o.t)), cdivS(std::max(0, o.r - in.r)), cdivS(std::max(0, o.b - in.b))};
}

// ---- shadows: a soft dark halo around the visible window, computed per frame piece
static void updateShadowMargin() {
    g_shM = g_wantShadow ? upS(std::max(4, (int)std::lround(16 * g_dpi / 96.0))) : 0;
}
static void shadowOn(Image& im, const IRect& pr, const IRect& box, bool active) {
    const double m = g_shM, sigma = m / 2.2, off = std::max(1, (int)std::lround(3 * g_dpi / 96.0));
    auto Phi = [&](double z) { return 0.5 * std::erfc(-z / (std::sqrt(2.0) * sigma)); };
    std::vector<float> sx(im.w), sy(im.h);
    for (int x = 0; x < im.w; x++) { double g = pr.l + x + 0.5; sx[x] = (float)(Phi(g - box.l) - Phi(g - box.r)); }
    for (int y = 0; y < im.h; y++) { double g = pr.t + y + 0.5 - off; sy[y] = (float)(Phi(g - box.t) - Phi(g - box.b)); }
    const float peak = active ? 0.46f : 0.30f;
    for (int y = 0; y < im.h; y++) {
        if (sy[y] < 0.003f) continue;
        uint32_t* row = &im.px[(size_t)y * im.w];
        for (int x = 0; x < im.w; x++) {
            uint32_t p = row[x], fa = p >> 24;
            if (fa == 255) continue;
            float a = sx[x] * sy[y] * peak;
            if (a < 0.003f) continue;
            uint32_t sa = (uint32_t)std::lround(a * 255);
            uint32_t na = fa + (sa * (255 - fa) + 127) / 255;      // a black shadow behind the frame: only alpha grows
            row[x] = (p & 0x00ffffffu) | (na << 24);
        }
    }
}
static IRect solidBox(Win* w) {
    auto solid = [](uint32_t p) { return (p >> 24) >= 128; };
    IRect b = w->out.outer;
    const Image& T = w->pimg[0]; const Image& L = w->pimg[1]; const Image& R = w->pimg[2]; const Image& B = w->pimg[3];
    if (T.ok()) {
        int need = std::min(T.w / 3, 24);
        for (int y = 0; y < T.h; y++) { int n = 0; for (int x = 0; x < T.w && n < need; x++) n += solid(T.px[(size_t)y * T.w + x]); if (n >= need) { b.t = w->pr[0].t + y; break; } }
    }
    if (B.ok()) {
        int need = std::min(B.w / 3, 24);
        for (int y = B.h - 1; y >= 0; y--) { int n = 0; for (int x = 0; x < B.w && n < need; x++) n += solid(B.px[(size_t)y * B.w + x]); if (n >= need) { b.b = w->pr[3].t + y + 1; break; } }
    }
    if (L.ok()) {
        int need = std::min(L.h / 3, 24);
        for (int x = 0; x < L.w; x++) { int n = 0; for (int y = 0; y < L.h && n < need; y++) n += solid(L.px[(size_t)y * L.w + x]); if (n >= need) { b.l = w->pr[1].l + x; break; } }
    }
    if (R.ok()) {
        int need = std::min(R.h / 3, 24);
        for (int x = R.w - 1; x >= 0; x--) { int n = 0; for (int y = 0; y < R.h && n < need; y++) n += solid(R.px[(size_t)y * R.w + x]); if (n >= need) { b.r = w->pr[2].l + x + 1; break; } }
    }
    return b;
}

// ---- the frame is four strips round the client (top with the caption, left, right, bottom), each its own surface
static HSurf* acquirePiece(Win* w, int i) {
    HSurf* hs;
    if (!g_freePieces.empty()) { hs = g_freePieces.back(); g_freePieces.pop_back(); }
    else hs = hsNew(0);
    hs->owner = w; hs->piece = i;
    return hs;
}
static void releasePieces(Win* w) {
    for (int i = 0; i < 4; i++) if (w->pc[i]) {
        hsHide(w->pc[i]); w->pc[i]->owner = nullptr; g_freePieces.push_back(w->pc[i]); w->pc[i] = nullptr;
    }
}
static void computePieces(Win* w) {
    int M = w->maximized ? 0 : g_shM;
    const IRect o = w->out.outer, in = w->in.inner;
    IRect f{dnS(o.l - M), dnS(o.t - M), upS(o.r + M), upS(o.b + M)};
    f.l = std::min(f.l, in.l); f.t = std::min(f.t, in.t); f.r = std::max(f.r, in.r); f.b = std::max(f.b, in.b);
    w->pr[0] = IRect{f.l, f.t, f.r, in.t};
    w->pr[1] = IRect{f.l, in.t, in.l, in.b};
    w->pr[2] = IRect{in.r, in.t, f.r, in.b};
    w->pr[3] = IRect{f.l, in.b, f.r, f.b};
}
static void placeViews(Win* w) {
    weston_coord_global p; p.c = weston_coord(w->x - w->gx, w->y - w->gy);
    weston_view_set_position(w->view, p);
    weston_view_update_transform(w->view);
    for (int i = 0; i < 4; i++) if (w->pc[i]) hsPlace(w->pc[i], w->pr[i].l / g_S, w->pr[i].t / g_S, layerFor(w));
}
// Weston cannot blur what is behind a window, so glass is laid over a blurred copy of the wallpaper instead:
// it reads as frosted glass and nothing from the windows underneath shows through the caption.
static void glassBackdrop(Image& im, const IRect& r, const IRect& o) {
    for (Out* e : g_outs) {
        if (!e->blur.ok()) continue;
        const IRect or_ = outRect(e->o);
        const int ol = or_.l * g_S, ot = or_.t * g_S, q = e->bq;
        if (!(isect(IRect{ol, ot, or_.r * g_S, or_.b * g_S}, o).w() > 0)) continue;
        const int y0 = std::max(r.t, o.t), y1 = std::min(r.b, o.b), x0 = std::max(r.l, o.l), x1 = std::min(r.r, o.r);
        for (int y = y0; y < y1; y++) {
            uint32_t* row = &im.px[(size_t)(y - r.t) * im.w - r.l];
            const int by = std::clamp((y - ot) / q, 0, e->blur.h - 1);
            for (int x = x0; x < x1; x++) {
                uint32_t p = row[x]; uint32_t a = p >> 24;
                if (a == 255 || a == 0) continue;
                const int bx = std::clamp((x - ol) / q, 0, e->blur.w - 1);
                uint32_t b = e->blur.px[(size_t)by * e->blur.w + bx];
                uint32_t k = 255 - a;
                uint32_t rr = std::min(255u, ((p >> 16) & 255) + (((b >> 16) & 255) * k + 127) / 255);
                uint32_t gg = std::min(255u, ((p >> 8) & 255) + (((b >> 8) & 255) * k + 127) / 255);
                uint32_t bb = std::min(255u, (p & 255) + ((b & 255) * k + 127) / 255);
                row[x] = 0xff000000u | rr << 16 | gg << 8 | bb;
            }
        }
        return;
    }
}
static void drawPieces(Win* w, unsigned mask) {
    const IRect o = w->out.outer;
    // the engine paints each strip; it knows nothing of the strips and just clips to what it is given
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i))) continue;
        const IRect r = w->pr[i];
        if (r.empty()) { w->pimg[i] = Image(); if (w->pc[i]) hsHide(w->pc[i]); continue; }
        Image& im = w->pimg[i]; im.alloc(r.w(), r.h());
        Surface s = surfaceOf(im, r.l, r.t);
        g_engine->draw(s, w->in, w->out);
        if (w->glass && !w->maximized) glassBackdrop(im, r, o);
    }
    if (g_shM && !w->maximized) { if (mask == 15) w->box = solidBox(w); }
    else w->box = o;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i)) || w->pr[i].empty()) continue;
        const IRect r = w->pr[i];
        Image& im = w->pimg[i];
        if (g_shM && !w->maximized) shadowOn(im, r, w->box, w->active);
        if (!w->pc[i]) w->pc[i] = acquirePiece(w, i);
        HSurf* hs = w->pc[i];
        uint32_t* dst = hsBuffer(hs, r.w(), r.h());
        if (!dst) continue;
        memcpy(dst, im.px.data(), im.px.size() * 4);
        // only the visible frame takes the pointer: the shadow and the client's hole let it through
        IRect q = isect(r, o);
        int ox = r.l / g_S, oy = r.t / g_S;
        hsInput(hs, {IRect{fdivS(q.l) - ox, fdivS(q.t) - oy, cdivS(q.r) - ox, cdivS(q.b) - oy}});
        hsCommit(hs, g_S);
        hsPlace(hs, ox, oy, layerFor(w));
    }
}
static void relayout(Win* w, unsigned mask = 15) {
    if (!H.ready || w->dead) return;
    if (!w->frameOn()) { releasePieces(w); return; }
    frameLayout(w);
    w->glass = g_engine->glass(w->in, w->out).on;
    computePieces(w);
    drawPieces(w, mask);
    placeViews(w);
}
static void scheduleRedraw(Win* w, unsigned mask = 15) {
    w->redrawMask |= mask;
    if (w->redrawQueued) return;
    w->redrawQueued = true;
    wl_event_loop_add_idle(g_loop, [](void* d) {
        Win* w = (Win*)d;
        if (!winAlive(w)) return;
        w->redrawQueued = false;
        unsigned m = w->redrawMask; w->redrawMask = 0;
        relayout(w, m);
    }, w);
}

// ---------------------------------------------------------- stacking and focus ---

static void moveWinToTop(Win* w) {
    weston_layer* L = layerFor(w);
    for (int i = 0; i < 4; i++) if (w->pc[i] && w->pc[i]->view && weston_view_is_mapped(w->pc[i]->view)) {
        w->pc[i]->layer = L; w->pc[i]->layerCur = L;
        weston_view_move_to_layer(w->pc[i]->view, &L->view_list);
    }
    if (w->mapped) weston_view_move_to_layer(w->view, &L->view_list);
    weston_desktop_surface_propagate_layer(w->ds);
}
static void restackAll() {
    for (Win* w : g_stack) moveWinToTop(w);
}
static bool g_restackQueued = false;
static void restackSoon() {
    if (g_restackQueued) return;
    g_restackQueued = true;
    wl_event_loop_add_idle(g_loop, [](void*) { g_restackQueued = false; restackAll(); }, nullptr);
}
static void raiseWin(Win* w) {
    auto it = std::find(g_stack.begin(), g_stack.end(), w);
    if (it != g_stack.end() && it + 1 == g_stack.end()) return;
    if (it != g_stack.end()) g_stack.erase(it);
    g_stack.push_back(w);
    moveWinToTop(w);
}
static void setActive(Win* w, uint32_t flags = WESTON_ACTIVATE_FLAG_NONE) {
    Win* old = g_active;
    if (old && old != w) {
        old->active = false;
        weston_desktop_surface_set_activated(old->ds, false);
        scheduleRedraw(old, 1);
    }
    g_active = w;
    if (!w) {
        if (weston_seat* seat = firstSeat()) if (weston_keyboard* k = weston_seat_get_keyboard(seat)) weston_keyboard_set_focus(k, nullptr);
        return;
    }
    bool was = w->active;
    w->active = true;
    weston_desktop_surface_set_activated(w->ds, true);
    if (weston_seat* seat = firstSeat()) weston_view_activate_input(w->view, seat, flags);
    if (!was) scheduleRedraw(w, 1);
}
static Win* topWin(Win* except = nullptr) {
    for (auto it = g_stack.rbegin(); it != g_stack.rend(); ++it) if (*it != except && (*it)->mapped && !(*it)->minimized) return *it;
    return nullptr;
}
static void focusWin(Win* w, uint32_t flags = WESTON_ACTIVATE_FLAG_NONE) {
    if (!w) return;
    if (w->minimized) { w->minimized = false; restackSoon(); }
    raiseWin(w);
    setActive(w, flags);
}
static void minimizeWin(Win* w) {
    if (w->minimized) return;
    w->minimized = true;
    moveWinToTop(w);
    if (g_active == w) { w->active = false; weston_desktop_surface_set_activated(w->ds, false); g_active = nullptr; setActive(topWin(w)); }
}
static void closeWin(Win* w) { weston_desktop_surface_close(w->ds); }

// --------------------------------------------------- maximize, fullscreen ---

static void setMaximized(Win* w, bool on);
static void setFullscreen(Win* w, bool on) {
    if (on == w->fullscreen) return;
    if (on) {
        if (!w->maximized) { w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h; }
        IRect o = screenOfWin(w);
        w->fullscreen = true;
        weston_desktop_surface_set_fullscreen(w->ds, true);
        weston_desktop_surface_set_size(w->ds, o.w(), o.h());
        w->tx = o.l; w->ty = o.t; w->tw = o.w(); w->th = o.h(); w->applyPos = true;
        releasePieces(w);
    } else {
        w->fullscreen = false;
        weston_desktop_surface_set_fullscreen(w->ds, false);
        if (w->maximized) { w->maximized = false; setMaximized(w, true); return; }
        weston_desktop_surface_set_size(w->ds, w->rw, w->rh);
        w->tx = w->rx; w->ty = w->ry; w->tw = w->rw; w->th = w->rh; w->applyPos = true;
    }
    scheduleRedraw(w);
}
static void setMaximized(Win* w, bool on) {
    if (on == w->maximized) return;
    if (on) {
        if (!w->fullscreen) { w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h; }
        IRect o = screenOfWin(w);
        w->maximized = true;
        Insets ins = insetsOf(w);
        weston_desktop_surface_set_maximized(w->ds, true);
        w->tx = o.l + ins.l; w->ty = o.t + ins.t; w->tw = o.w() - ins.l - ins.r; w->th = o.h() - ins.t - ins.b;
        weston_desktop_surface_set_size(w->ds, w->tw, w->th);
    } else {
        w->maximized = false;
        weston_desktop_surface_set_maximized(w->ds, false);
        w->tx = w->rx; w->ty = w->ry; w->tw = w->rw; w->th = w->rh;
        weston_desktop_surface_set_size(w->ds, w->rw, w->rh);
    }
    if (w->tw == w->w && w->th == w->h) { w->x = w->tx; w->y = w->ty; w->applyPos = false; }
    else w->applyPos = true;
    scheduleRedraw(w);
}

// ------------------------------------------------------------ first mapping ---

static void placeNew(Win* w) {
    IRect wa = firstOutRect();
    if (weston_seat* seat = firstSeat()) if (weston_pointer* p = weston_seat_get_pointer(seat)) wa = outRectAt((int)p->pos.c.x, (int)p->pos.c.y);
    w->x = wa.l; w->y = wa.t;
    Insets ins = insetsOf(w);
    int availW = wa.w() - ins.l - ins.r, availH = wa.h() - ins.t - ins.b;
    if (w->w > availW || w->h > availH) {
        int nw = std::min(w->w, availW), nh = std::min(w->h, availH);
        weston_desktop_surface_set_size(w->ds, nw, nh);
        w->w = nw; w->h = nh;
    }
    int x, y;
    if (w->xwl && w->xwlPosSet) { x = w->xwlX; y = w->xwlY; }
    else if (w->parent && w->parent->mapped) { x = w->parent->x + (w->parent->w - w->w) / 2; y = w->parent->y + (w->parent->h - w->h) / 2; }
    else {
        int n = g_cascade++ % 10;
        x = wa.l + ins.l + 28 * n + (wa.w() - w->w) / 8; y = wa.t + ins.t + 28 * n + (wa.h() - w->h) / 8;
    }
    x = std::max(wa.l + ins.l, std::min(x, wa.r - ins.r - w->w));
    y = std::max(wa.t + ins.t, std::min(y, wa.b - ins.b - w->h));
    w->x = x; w->y = y;
}

// -------------------------------------------------- hit testing and the pointer ---

static int hitPart(Win* w, double fx, double fy) {
    if (!w->frameOn()) return P_NONE;
    int x = (int)std::floor(fx * g_S), y = (int)std::floor(fy * g_S);
    const IRect& o = w->out.outer; const IRect& in = w->in.inner;
    if (!o.has(x, y) || in.has(x, y)) return P_NONE;
    if (w->out.rIcon.has(x, y)) return P_ICON;
    if (w->out.rMin.has(x, y)) return P_MIN;
    if (w->out.rMax.has(x, y)) return P_MAX;
    if (w->out.rClose.has(x, y)) return P_CLOSE;
    if (w->in.resizable) {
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
static const char* cursorFor(int part) {
    switch (part) {
        case P_L: return "left_side"; case P_R: return "right_side"; case P_T: return "top_side"; case P_B: return "bottom_side";
        case P_TL: return "top_left_corner"; case P_TR: return "top_right_corner";
        case P_BL: return "bottom_left_corner"; case P_BR: return "bottom_right_corner";
        default: return "left_ptr";
    }
}
static int edgesOf(int part) {
    switch (part) {
        case P_L: return WESTON_DESKTOP_SURFACE_EDGE_LEFT; case P_R: return WESTON_DESKTOP_SURFACE_EDGE_RIGHT;
        case P_T: return WESTON_DESKTOP_SURFACE_EDGE_TOP; case P_B: return WESTON_DESKTOP_SURFACE_EDGE_BOTTOM;
        case P_TL: return WESTON_DESKTOP_SURFACE_EDGE_TOP_LEFT; case P_TR: return WESTON_DESKTOP_SURFACE_EDGE_TOP_RIGHT;
        case P_BL: return WESTON_DESKTOP_SURFACE_EDGE_BOTTOM_LEFT; case P_BR: return WESTON_DESKTOP_SURFACE_EDGE_BOTTOM_RIGHT;
        default: return 0;
    }
}
static const char* cursorForEdges(int e) {
    switch (e) {
        case WESTON_DESKTOP_SURFACE_EDGE_LEFT: return "left_side"; case WESTON_DESKTOP_SURFACE_EDGE_RIGHT: return "right_side";
        case WESTON_DESKTOP_SURFACE_EDGE_TOP: return "top_side"; case WESTON_DESKTOP_SURFACE_EDGE_BOTTOM: return "bottom_side";
        case WESTON_DESKTOP_SURFACE_EDGE_TOP_LEFT: return "top_left_corner"; case WESTON_DESKTOP_SURFACE_EDGE_TOP_RIGHT: return "top_right_corner";
        case WESTON_DESKTOP_SURFACE_EDGE_BOTTOM_LEFT: return "bottom_left_corner"; case WESTON_DESKTOP_SURFACE_EDGE_BOTTOM_RIGHT: return "bottom_right_corner";
        default: return "left_ptr";
    }
}

static Win* g_hoverWin = nullptr;
static void setHover(Win* w, int part) {
    int hv = (part == P_MIN || part == P_MAX || part == P_CLOSE) ? part : P_NONE;
    if (g_hoverWin && g_hoverWin != w && winAlive(g_hoverWin) && g_hoverWin->hover != P_NONE) { g_hoverWin->hover = P_NONE; scheduleRedraw(g_hoverWin, 1); }
    g_hoverWin = w;
    if (w && w->hover != hv) { w->hover = hv; scheduleRedraw(w, 1); }
}

// ---- move, resize and button-press grabs
struct FGrab {
    weston_pointer_grab g;
    Win* w = nullptr; int mode = 0;          // 0 move, 1 resize, 2 caption button
    int part = P_NONE, edges = 0;
    double px0 = 0, py0 = 0; int x0 = 0, y0 = 0, w0 = 0, h0 = 0;
    bool defer = false;
};
static FGrab* g_grab = nullptr;
static void endGrab();

static void gNop(weston_pointer_grab*) {}
static void gAxis(weston_pointer_grab*, const timespec*, weston_pointer_axis_event*) {}
static void gAxisSrc(weston_pointer_grab*, uint32_t) {}
static void gMotion(weston_pointer_grab* grab, const timespec*, weston_pointer_motion_event* ev) {
    weston_pointer* p = grab->pointer;
    weston_pointer_move(p, ev);
    FGrab* g = g_grab;
    if (!g || !g->w || !winAlive(g->w)) return;
    Win* w = g->w;
    double dx = p->pos.c.x - g->px0, dy = p->pos.c.y - g->py0;
    if (g->mode == 0) {
        if (g->defer) {                      // a maximized window is restored once the pointer really moves
            if (std::fabs(dx) + std::fabs(dy) < 5) return;
            g->defer = false;
            const IRect o = w->out.outer;
            double ow = std::max(1, o.w() / g_S), frac = (p->pos.c.x - o.l / (double)g_S) / ow, offY = p->pos.c.y - o.t / (double)g_S;
            setMaximized(w, false);
            Insets ins = insetsOf(w);
            int nx = (int)std::lround(p->pos.c.x - frac * (w->rw + ins.l + ins.r)) + ins.l, ny = (int)std::lround(p->pos.c.y - offY) + ins.t;
            w->tx = nx; w->ty = ny;
            g->x0 = nx; g->y0 = ny; g->px0 = p->pos.c.x; g->py0 = p->pos.c.y;
            return;
        }
        int nx = g->x0 + (int)std::lround(dx), ny = g->y0 + (int)std::lround(dy);
        if (w->applyPos) { w->tx = nx; w->ty = ny; return; }
        w->x = nx; w->y = ny;
        if (w->frameOn()) { frameLayout(w); computePieces(w); }
        placeViews(w);
        if (w->glass) scheduleRedraw(w);     // the glass reflection is pinned to the screen: it has to be painted again
        weston_compositor_schedule_repaint(g_ec);
    } else if (g->mode == 1) {
        int nw = g->w0, nh = g->h0;
        if (g->edges & WESTON_DESKTOP_SURFACE_EDGE_RIGHT) nw = g->w0 + (int)std::lround(dx);
        if (g->edges & WESTON_DESKTOP_SURFACE_EDGE_LEFT) nw = g->w0 - (int)std::lround(dx);
        if (g->edges & WESTON_DESKTOP_SURFACE_EDGE_BOTTOM) nh = g->h0 + (int)std::lround(dy);
        if (g->edges & WESTON_DESKTOP_SURFACE_EDGE_TOP) nh = g->h0 - (int)std::lround(dy);
        weston_size mn = weston_desktop_surface_get_min_size(w->ds), mx = weston_desktop_surface_get_max_size(w->ds);
        nw = std::max(nw, std::max(mn.width, 120)); nh = std::max(nh, std::max(mn.height, 60));
        if (mx.width > 0) nw = std::min(nw, mx.width);
        if (mx.height > 0) nh = std::min(nh, mx.height);
        weston_desktop_surface_set_size(w->ds, nw, nh);
    } else {
        int part = hitPart(w, p->pos.c.x, p->pos.c.y);
        int hv = part == g->part ? g->part : P_NONE;
        if (w->hover != hv || w->pressed != (hv == P_NONE ? P_NONE : g->part)) {
            w->hover = hv; w->pressed = hv == P_NONE ? P_NONE : g->part;
            scheduleRedraw(w, 1);
        }
    }
}
static void gButton(weston_pointer_grab* grab, const timespec*, uint32_t, uint32_t state) {
    if (state == WL_POINTER_BUTTON_STATE_RELEASED && grab->pointer->button_count == 0) endGrab();
}
static void gCancel(weston_pointer_grab*) { endGrab(); }
static const weston_pointer_grab_interface g_grabIface = {gNop, gMotion, gButton, gAxis, gAxisSrc, gNop, gCancel};

static void endGrab() {
    FGrab* g = g_grab;
    if (!g) return;
    g_grab = nullptr;
    weston_pointer* p = g->g.pointer;
    Win* w = g->w && winAlive(g->w) ? g->w : nullptr;
    int part = P_NONE;
    if (w && g->mode == 2) part = hitPart(w, p->pos.c.x, p->pos.c.y);
    if (w) {
        if (g->mode == 1) { weston_desktop_surface_set_resizing(w->ds, false); w->edges = 0; }
        if (g->mode == 2) { w->pressed = P_NONE; w->hover = P_NONE; scheduleRedraw(w, 1); }
    }
    int grabbedPart = g->part, mode = g->mode;
    delete g;
    weston_pointer_end_grab(p);               // hands the pointer back and works out what is under it again
    if (w && mode == 2 && part == grabbedPart) {
        if (part == P_CLOSE) closeWin(w);
        else if (part == P_MIN) minimizeWin(w);
        else if (part == P_MAX && w->canResize()) setMaximized(w, !w->maximized);
    }
    setCursor("left_ptr");
}
static bool startGrab(Win* w, weston_pointer* p, int mode, int part, int edges) {
    if (g_grab || !w || !w->mapped) return false;
    if (mode != 2 && w->fullscreen) return false;
    if (mode == 1 && (!w->canResize() || w->maximized)) return false;
    FGrab* g = new FGrab();
    g->w = w; g->mode = mode; g->part = part; g->edges = edges;
    g->px0 = p->pos.c.x; g->py0 = p->pos.c.y; g->x0 = w->x; g->y0 = w->y; g->w0 = w->w; g->h0 = w->h;
    g->defer = mode == 0 && w->maximized;
    g->g.interface = &g_grabIface;
    g_grab = g;
    weston_seat_break_desktop_grabs(p->seat);
    weston_pointer_start_grab(p, &g->g);
    if (mode == 1) { w->edges = edges; w->anchorR = w->x + w->w; w->anchorB = w->y + w->h; weston_desktop_surface_set_resizing(w->ds, true); setCursor(cursorForEdges(edges)); }
    else if (mode == 0) setCursor("fleur");
    else { w->pressed = part; w->hover = part; scheduleRedraw(w, 1); }
    return true;
}

// ---- a press on a window or on its frame
static Win* winUnder(weston_pointer* p, HSurf** hsOut) {
    *hsOut = nullptr;
    if (!p->focus) return nullptr;
    HSurf* hs = hsOfSurface(p->focus->surface);
    if (hs) { *hsOut = hs; return hs->kind == 0 ? hs->owner : nullptr; }
    return winOfSurface(p->focus->surface);
}
static void onPress(weston_pointer* p, const timespec* t, uint32_t button, void*) {
    if (p->grab != &p->default_grab) return;
    HSurf* hs; Win* w = winUnder(p, &hs);
    if (!w) return;
    focusWin(w, WESTON_ACTIVATE_FLAG_CLICKED);
    if (!hs) return;                          // a click in the client's own area: it only needed the focus
    int part = hitPart(w, p->pos.c.x, p->pos.c.y);
    uint64_t ms = (uint64_t)t->tv_sec * 1000 + t->tv_nsec / 1000000;
    static uint64_t lastMs = 0; static Win* lastWin = nullptr; static int lastPart = P_NONE;
    bool dbl = lastWin == w && lastPart == part && ms - lastMs < 400;
    lastMs = ms; lastWin = w; lastPart = part;
    if (button == BTN_LEFT) {
        if (part == P_MIN || part == P_MAX || part == P_CLOSE) startGrab(w, p, 2, part, 0);
        else if (part == P_CAPTION) {
            if (dbl) { lastWin = nullptr; if (w->canResize()) setMaximized(w, !w->maximized); }
            else startGrab(w, p, 0, part, 0);
        } else if (part == P_ICON) { if (dbl) { lastWin = nullptr; closeWin(w); } }
        else if (part >= P_L && part <= P_BR) startGrab(w, p, 1, part, edgesOf(part));
    } else if (button == BTN_MIDDLE && part == P_CAPTION) {
        auto it = std::find(g_stack.begin(), g_stack.end(), w);
        if (it != g_stack.end()) { g_stack.erase(it); g_stack.insert(g_stack.begin(), w); restackAll(); setActive(topWin()); }
    }
}
static void onAltDrag(weston_pointer* p, const timespec*, uint32_t button, void*) {
    if (p->grab != &p->default_grab) return;
    HSurf* hs; Win* w = winUnder(p, &hs);
    if (!w || !w->mapped) return;
    focusWin(w, WESTON_ACTIVATE_FLAG_CLICKED);
    if (button == BTN_LEFT) startGrab(w, p, 0, P_CAPTION, 0);
    else {                                    // Alt + right button resizes from the nearest corner or edge
        double fx = (p->pos.c.x - w->x) / std::max(1, w->w), fy = (p->pos.c.y - w->y) / std::max(1, w->h);
        int e = 0;
        e |= fx < 0.33 ? WESTON_DESKTOP_SURFACE_EDGE_LEFT : fx > 0.66 ? WESTON_DESKTOP_SURFACE_EDGE_RIGHT : 0;
        e |= fy < 0.33 ? WESTON_DESKTOP_SURFACE_EDGE_TOP : fy > 0.66 ? WESTON_DESKTOP_SURFACE_EDGE_BOTTOM : 0;
        if (!e) e = WESTON_DESKTOP_SURFACE_EDGE_BOTTOM_RIGHT;
        startGrab(w, p, 1, P_NONE, e);
    }
}
static wl_listener g_motionL;
static void onMotion(wl_listener*, void* data) {
    weston_pointer* p = (weston_pointer*)data;
    if (p->grab != &p->default_grab) return;
    HSurf* hs; Win* w = winUnder(p, &hs);
    if (w && hs) {
        int part = hitPart(w, p->pos.c.x, p->pos.c.y);
        setHover(w, part);
        setCursor(cursorFor(part));
    } else {
        setHover(nullptr, P_NONE);
        if (hs) setCursor("left_ptr");        // over the wallpaper
    }
}

// ----------------------------------------------------------------- the keyboard ---

static void spawn(const std::string& cmd) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        sigset_t s; sigemptyset(&s); sigprocmask(SIG_SETMASK, &s, nullptr);
        signal(SIGCHLD, SIG_DFL); signal(SIGPIPE, SIG_DFL);
        if (fork() != 0) _exit(0);
        execl("/bin/sh", "sh", "-c", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    if (pid > 0) waitpid(pid, nullptr, 0);
}
static void kTab(weston_keyboard*, const timespec*, uint32_t, void*) {
    for (Win* w : g_stack) if (w->mapped) { focusWin(w); return; }   // the window that has been waiting the longest
}
static void kShiftTab(weston_keyboard*, const timespec*, uint32_t, void*) {
    Win* a = g_active ? g_active : topWin();
    if (!a) return;
    auto it = std::find(g_stack.begin(), g_stack.end(), a);
    if (it != g_stack.end()) { g_stack.erase(it); g_stack.insert(g_stack.begin(), a); }
    restackAll();
    focusWin(topWin());
}
static void kClose(weston_keyboard*, const timespec*, uint32_t, void*) { if (g_active) closeWin(g_active); }
static void kMin(weston_keyboard*, const timespec*, uint32_t, void*) { if (g_active) minimizeWin(g_active); }
static void kMax(weston_keyboard*, const timespec*, uint32_t, void*) { if (g_active && g_active->canResize()) setMaximized(g_active, !g_active->maximized); }
static void kFull(weston_keyboard*, const timespec*, uint32_t, void*) { if (g_active) setFullscreen(g_active, !g_active->fullscreen); }
static void kTerm(weston_keyboard*, const timespec*, uint32_t, void*) { spawn(g_term); }
static void kQuit(weston_keyboard*, const timespec*, uint32_t, void*) { weston_compositor_exit(g_ec); }
static void reloadTheme() {
    std::string err;
    std::unique_ptr<Engine> e = loadThemeEngine(g_themeDir, g_prefer, err);
    if (!e) { weston_log("fauxwm: %s\nfauxwm: keeping the current theme.\n", err.c_str()); return; }
    g_engine = std::move(e);
    g_engine->setBlurBacked(false);
    for (Win* w : g_wins) {
        if (!w->mapped || !w->ssd) continue;
        if (w->maximized && !w->fullscreen) { w->maximized = false; w->w = w->rw; w->h = w->rh; w->x = w->rx; w->y = w->ry; setMaximized(w, true); }
        else scheduleRedraw(w);
    }
}
static void kReload(weston_keyboard*, const timespec*, uint32_t, void*) { reloadTheme(); }

// ------------------------------------------- server-side decorations (xdg-decoration) ---
// Without this protocol GTK 4, Qt and friends draw their own title bars; with it, they ask us to.

static void setSsd(Win* w, bool on) {
    if (w->ssd == on) return;
    w->ssd = on;
    if (!w->mapped) return;
    if (!on) releasePieces(w);
    scheduleRedraw(w);
}
struct DecoRef { weston_desktop_surface* ds; wl_resource* res; Win* w; };
static std::vector<DecoRef> g_decos;   // a toplevel is only handed to the shell at its first commit, so remember who asked
static void decoDestroyReq(wl_client*, wl_resource* r) { wl_resource_destroy(r); }
static void decoSetMode(wl_client*, wl_resource* r, uint32_t) { zxdg_toplevel_decoration_v1_send_configure(r, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE); }
static void decoUnsetMode(wl_client*, wl_resource* r) { zxdg_toplevel_decoration_v1_send_configure(r, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE); }
static const struct zxdg_toplevel_decoration_v1_interface g_decoImpl = {decoDestroyReq, decoSetMode, decoUnsetMode};
static void decoResDestroyed(wl_resource* r) {
    for (size_t i = 0; i < g_decos.size(); i++) if (g_decos[i].res == r) {
        Win* w = g_decos[i].w;
        g_decos.erase(g_decos.begin() + i);
        if (w && winAlive(w)) { w->decoRes = nullptr; setSsd(w, w->xwl ? w->ssd : true); }
        return;
    }
}
static void mgrDestroy(wl_client*, wl_resource* r) { wl_resource_destroy(r); }
static void mgrGetDeco(wl_client* c, wl_resource* mgr, uint32_t id, wl_resource* toplevel) {
    weston_desktop_surface* ds = nullptr;
    if (!strcmp(wl_resource_get_class(toplevel), "xdg_toplevel"))    // libweston-desktop keeps the desktop surface as its user data
        ds = (weston_desktop_surface*)wl_resource_get_user_data(toplevel);
    wl_resource* r = wl_resource_create(c, &zxdg_toplevel_decoration_v1_interface, wl_resource_get_version(mgr), id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &g_decoImpl, nullptr, decoResDestroyed);
    if (ds) {
        Win* w = nullptr;
        for (Win* o : g_wins) if (o->ds == ds) w = o;
        g_decos.push_back(DecoRef{ds, r, w});
        logf_("decoration requested: window %p", (void*)w);
        if (w) { w->decoRes = r; setSsd(w, true); }
    }
    zxdg_toplevel_decoration_v1_send_configure(r, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}
static const struct zxdg_decoration_manager_v1_interface g_mgrImpl = {mgrDestroy, mgrGetDeco};
static void bindDeco(wl_client* c, void*, uint32_t ver, uint32_t id) {
    wl_resource* r = wl_resource_create(c, &zxdg_decoration_manager_v1_interface, std::min(ver, 1u), id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &g_mgrImpl, nullptr, nullptr);
}

// -------------------------------------------------- libweston-desktop callbacks ---

static void metaChanged(wl_listener*, void* d) {
    Win* w = (Win*)weston_desktop_surface_get_user_data((weston_desktop_surface*)d);
    if (!w || !winAlive(w)) return;
    w->parent = nullptr;
    if (weston_desktop_surface* par = weston_desktop_surface_get_parent(w->ds)) { Win* pw = (Win*)weston_desktop_surface_get_user_data(par); if (pw && winAlive(pw)) w->parent = pw; }
    refreshMeta(w);
    scheduleRedraw(w, 1);
}
// ---- X11 windows -------------------------------------------------------------------------------------------
// Weston's own X window manager draws a frame into every X11 window unless the window says (via _MOTIF_WM_HINTS) that it
// wants no decorations, and it re-reads that property when it changes. So we connect to Xwayland as an ordinary X client
// and set "no decorations" on every managed window; Weston then drops its frame and ours is the only one.
static xcb_connection_t* g_xc = nullptr;
static bool g_xcTried = false;
static xcb_atom_t g_motif = XCB_ATOM_NONE, g_netName = XCB_ATOM_NONE, g_utf8 = XCB_ATOM_NONE;
static std::set<xcb_window_t> g_xDone;
static std::vector<xcb_window_t> g_xPend;
static wl_event_source* g_xTimer = nullptr;
// a second step, a little later: once Weston has taken the hint, asking for the window's current size makes it lay the
// window out again without the frame (it does that from the ConfigureRequest, not from the property)
static int xwlRelayout(void*) {
    g_xTimer = nullptr;
    if (!g_xc) return 0;
    for (xcb_window_t id : g_xPend) {
        xcb_get_geometry_reply_t* gr = xcb_get_geometry_reply(g_xc, xcb_get_geometry(g_xc, id), nullptr);
        if (!gr) continue;
        uint32_t v[2] = { gr->width, gr->height };
        xcb_configure_window(g_xc, id, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
        free(gr);
    }
    g_xPend.clear();
    xcb_flush(g_xc);
    return 0;
}
static bool xwlConnect() {
    if (g_xc) return true;
    const char* dn = getenv("DISPLAY");
    if (!dn || !*dn) return false;
    xcb_connection_t* c = xcb_connect(dn, nullptr);
    if (!c || xcb_connection_has_error(c)) { if (c) xcb_disconnect(c); if (!g_xcTried) logf_("fauxwm: cannot reach Xwayland on %s; X11 windows keep Weston's frame", dn); g_xcTried = true; return false; }
    xcb_intern_atom_reply_t* r = xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, 15, "_MOTIF_WM_HINTS"), nullptr);
    if (!r) { xcb_disconnect(c); return false; }
    g_motif = r->atom; free(r);
    if (xcb_intern_atom_reply_t* r2 = xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, 12, "_NET_WM_NAME"), nullptr)) { g_netName = r2->atom; free(r2); }
    if (xcb_intern_atom_reply_t* r3 = xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, 11, "UTF8_STRING"), nullptr)) { g_utf8 = r3->atom; free(r3); }
    g_xc = c;
    return true;
}
// returns true when the X server could be told (the window then loses Weston's frame within a moment)
static bool xwlStrip() {
    if (!xwlConnect()) return false;
    xcb_screen_t* sc = xcb_setup_roots_iterator(xcb_get_setup(g_xc)).data;
    xcb_query_tree_reply_t* root = xcb_query_tree_reply(g_xc, xcb_query_tree(g_xc, sc->root), nullptr);
    if (!root) return false;
    xcb_window_t* top = xcb_query_tree_children(root);
    for (int i = 0, n = xcb_query_tree_children_length(root); i < n; i++) {   // Weston's frame windows: each holds one client window
        xcb_query_tree_reply_t* fr = xcb_query_tree_reply(g_xc, xcb_query_tree(g_xc, top[i]), nullptr);
        if (!fr) continue;
        xcb_window_t* kids = xcb_query_tree_children(fr);
        for (int j = 0, m = xcb_query_tree_children_length(fr); j < m; j++) {
            if (g_xDone.count(kids[j])) continue;
            xcb_get_window_attributes_reply_t* at = xcb_get_window_attributes_reply(g_xc, xcb_get_window_attributes(g_xc, kids[j]), nullptr);
            bool oor = !at || at->override_redirect; free(at);
            if (oor) continue;
            uint32_t hints[5] = { 2 /*MWM_HINTS_DECORATIONS*/, 0, 0 /*none*/, 0, 0 };
            xcb_change_property(g_xc, XCB_PROP_MODE_REPLACE, kids[j], g_motif, g_motif, 32, 5, hints);
            // Weston only re-reads a window's properties (and so notices the hint) when its title changes: rewrite the title as it is
            xcb_atom_t na = g_netName, nt = g_utf8;
            xcb_get_property_reply_t* nm = na ? xcb_get_property_reply(g_xc, xcb_get_property(g_xc, 0, kids[j], na, nt, 0, 4096), nullptr) : nullptr;
            if (!nm || xcb_get_property_value_length(nm) == 0) { free(nm); na = XCB_ATOM_WM_NAME; nt = XCB_ATOM_STRING; nm = xcb_get_property_reply(g_xc, xcb_get_property(g_xc, 0, kids[j], na, nt, 0, 4096), nullptr); }
            if (nm) xcb_change_property(g_xc, XCB_PROP_MODE_REPLACE, kids[j], na, nt, 8, xcb_get_property_value_length(nm), xcb_get_property_value(nm));
            else xcb_change_property(g_xc, XCB_PROP_MODE_REPLACE, kids[j], XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, 0, "");
            free(nm);
            g_xDone.insert(kids[j]);
            g_xPend.push_back(kids[j]);
        }
        free(fr);
    }
    free(root);
    xcb_flush(g_xc);
        if (!g_xPend.empty() && !g_xTimer) { g_xTimer = wl_event_loop_add_timer(g_loop, xwlRelayout, nullptr); wl_event_source_timer_update(g_xTimer, 40); }
    free(xcb_get_input_focus_reply(g_xc, xcb_get_input_focus(g_xc), nullptr));   // round trip: the server has taken it before we go on
    return true;
}
static void dsPing(weston_desktop_client*, void*) {}
static void dsAdded(weston_desktop_surface* ds, void*) {
    Win* w = new Win();
    w->ds = ds; w->surf = weston_desktop_surface_get_surface(ds);
    w->view = weston_desktop_surface_create_view(ds);
    weston_desktop_surface_set_user_data(ds, w);
    static const weston_xwayland_surface_api* xapi = nullptr;
    if (!xapi) xapi = weston_xwayland_surface_get_api(g_ec);
    w->xwl = xapi && xapi->is_xwayland_surface(w->surf);
    w->ssd = false;
    if (w->xwl) w->ssd = xwlStrip();          // true once Weston's own frame has been switched off; otherwise leave it alone rather than stack two
    for (DecoRef& d : g_decos) if (d.ds == ds) { d.w = w; w->decoRes = d.res; w->ssd = true; }
    w->metaL.notify = metaChanged;
    weston_desktop_surface_add_metadata_listener(ds, &w->metaL);
    refreshMeta(w);
    g_wins.push_back(w);
}
static void dsRemoved(weston_desktop_surface* ds, void*) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    if (!w) return;
    w->dead = true;
    if (g_hoverWin == w) g_hoverWin = nullptr;
    if (g_grab && g_grab->w == w) g_grab->w = nullptr;
    releasePieces(w);
    wl_list_remove(&w->metaL.link);
    g_wins.erase(std::remove(g_wins.begin(), g_wins.end(), w), g_wins.end());
    g_stack.erase(std::remove(g_stack.begin(), g_stack.end(), w), g_stack.end());
    for (Win* o : g_wins) if (o->parent == w) o->parent = nullptr;
    for (DecoRef& d : g_decos) if (d.w == w) d.w = nullptr;
    bool was = g_active == w;
    if (was) { g_active = nullptr; setActive(topWin()); }
    weston_desktop_surface_set_user_data(ds, nullptr);
    weston_desktop_surface_unlink_view(w->view);
    weston_view_destroy(w->view);
    delete w;
}
static void dsCommitted(weston_desktop_surface* ds, struct weston_coord_surface, void*) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    if (!w || w->dead) return;
    weston_surface* s = w->surf;
    if (s->width == 0 || s->height == 0) return;
    weston_geometry g = weston_desktop_surface_get_geometry(ds);
    if (g.width <= 0 || g.height <= 0) { g.x = g.y = 0; g.width = s->width; g.height = s->height; }
    if (w->xwl && w->ssd && !weston_desktop_surface_get_fullscreen(ds) && s->width > 64 && s->height > 64) {
        // an X window without Weston's frame sits in a 32px margin that only carries Weston's shadow; the geometry it reports
        // for the surface is not the window, so take the window to be what is inside that margin
        g.x = g.y = 32; g.width = s->width - 64; g.height = s->height - 64;
    }
    w->gx = g.x; w->gy = g.y;
    if (w->xwl && w->ssd) weston_view_set_mask(w->view, g.x, g.y, g.width, g.height);   // hide the shadow Weston paints around X windows
    if (!w->mapped) {
        w->w = g.width; w->h = g.height;
        if (weston_desktop_surface* par = weston_desktop_surface_get_parent(ds)) { Win* pw = (Win*)weston_desktop_surface_get_user_data(par); if (pw && winAlive(pw)) w->parent = pw; }
        refreshMeta(w);
        bool wantMax = weston_desktop_surface_get_pending_maximized(ds) || w->maximized, wantFull = weston_desktop_surface_get_pending_fullscreen(ds) || w->fullscreen;
        w->maximized = w->fullscreen = false;
        w->mapped = true;
        logf_("map %s ssd=%d xwl=%d size=%dx%d", w->appId.c_str(), (int)w->ssd, (int)w->xwl, w->w, w->h);
        placeNew(w);
        w->view->is_mapped = true;
        weston_surface_map(s);
        weston_view_move_to_layer(w->view, &g_normal.view_list);
        g_stack.push_back(w);
        placeViews(w);
        relayout(w);
        focusWin(w);
        if (wantFull) setFullscreen(w, true);
        else if (wantMax) setMaximized(w, true);
        return;
    }
    bool sizeChanged = g.width != w->w || g.height != w->h;
    w->w = g.width; w->h = g.height;
    if (w->edges) {
        if (w->edges & WESTON_DESKTOP_SURFACE_EDGE_LEFT) w->x = w->anchorR - w->w;
        if (w->edges & WESTON_DESKTOP_SURFACE_EDGE_TOP) w->y = w->anchorB - w->h;
    }
    if (w->applyPos && (sizeChanged || (w->w == w->tw && w->h == w->th))) { w->x = w->tx; w->y = w->ty; w->applyPos = false; }
    if (sizeChanged || w->lastW < 0) relayout(w); else placeViews(w);
    w->lastW = w->w;
}
static Win* seatWin(weston_seat* seat, uint32_t serial, weston_desktop_surface* ds, weston_pointer** pout) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    weston_pointer* p = seat ? weston_seat_get_pointer(seat) : nullptr;
    if (!w || !p || !p->focus || p->button_count == 0 || p->grab_serial != serial) return nullptr;
    if (weston_surface_get_main_surface(p->focus->surface) != w->surf) return nullptr;
    *pout = p;
    return w;
}
static void dsMove(weston_desktop_surface* ds, weston_seat* seat, uint32_t serial, void*) {
    weston_pointer* p = nullptr; Win* w = seatWin(seat, serial, ds, &p);
    if (w) startGrab(w, p, 0, P_CAPTION, 0);
}
static void dsResize(weston_desktop_surface* ds, weston_seat* seat, uint32_t serial, weston_desktop_surface_edge edges, void*) {
    weston_pointer* p = nullptr; Win* w = seatWin(seat, serial, ds, &p);
    if (w) startGrab(w, p, 1, P_NONE, (int)edges);
}
static void dsSetParent(weston_desktop_surface* ds, weston_desktop_surface* parent, void*) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    Win* pw = parent ? (Win*)weston_desktop_surface_get_user_data(parent) : nullptr;
    if (w) { w->parent = pw && winAlive(pw) ? pw : nullptr; scheduleRedraw(w); }
}
static void dsFullscreen(weston_desktop_surface* ds, bool on, weston_output*, void*) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    if (!w) return;
    if (!w->mapped) { w->fullscreen = on; return; }
    setFullscreen(w, on);
}
static void dsMaximized(weston_desktop_surface* ds, bool on, void*) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    if (!w) return;
    if (!w->mapped) { w->maximized = on; return; }
    setMaximized(w, on);
}
static void dsMinimized(weston_desktop_surface* ds, void*) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    if (w && w->mapped) minimizeWin(w);
}
static void dsXwlPos(weston_desktop_surface* ds, weston_coord_global pos, void*) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    if (w) { w->xwlX = (int)pos.c.x; w->xwlY = (int)pos.c.y; w->xwlPosSet = true; }
}
static void dsGetPos(weston_desktop_surface* ds, int32_t* x, int32_t* y, void*) {
    Win* w = (Win*)weston_desktop_surface_get_user_data(ds);
    *x = w && w->view ? (int)w->view->geometry.pos_offset.x : 0;
    *y = w && w->view ? (int)w->view->geometry.pos_offset.y : 0;
}
static wl_listener g_transformL;
static void onTransform(wl_listener*, void* data) {   // tell X programs where their windows are
    weston_surface* s = (weston_surface*)data;
    static const weston_xwayland_surface_api* xapi = nullptr;
    if (!xapi) xapi = weston_xwayland_surface_get_api(g_ec);
    Win* w = winOfSurface(s);
    if (!w || !xapi || !xapi->is_xwayland_surface(s) || !w->view || !weston_view_is_mapped(w->view)) return;
    xapi->send_position(s, (int32_t)w->view->geometry.pos_offset.x, (int32_t)w->view->geometry.pos_offset.y);
}

// ---------------------------------------------------- outputs and the desktop ---

// a quarter-size, blurred copy of what the wallpaper looks like: the backdrop of every glass frame
static void makeBlur(Out* o, const Image* wall, int W, int Hh) {
    const int q = o->bq; const int w = std::max(1, W / q), h = std::max(1, Hh / q);
    Image& b = o->blur; b.alloc(w, h);
    if (wall) {
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            uint32_t r = 0, g = 0, bl = 0; int n = 0;
            for (int j = 0; j < q; j += 2) for (int i = 0; i < q; i += 2) {
                int sx = std::min(W - 1, x * q + i), sy = std::min(Hh - 1, y * q + j);
                uint32_t p = wall->px[(size_t)sy * wall->w + sx]; r += (p >> 16) & 255; g += (p >> 8) & 255; bl += p & 255; n++;
            }
            b.px[(size_t)y * w + x] = 0xff000000u | (r / n) << 16 | (g / n) << 8 | (bl / n);
        }
        const int rad = std::max(2, (int)std::lround(6.0 * g_dpi / 96.0 / 2));
        std::vector<uint32_t> t((size_t)w * h);
        for (int pass = 0; pass < 3; pass++) for (int dir = 0; dir < 2; dir++) {
            const int len = dir ? h : w, cnt = dir ? w : h;
            for (int c = 0; c < cnt; c++) {
                auto at = [&](int i) -> uint32_t& { return dir ? b.px[(size_t)i * w + c] : b.px[(size_t)c * w + i]; };
                auto ot = [&](int i) -> uint32_t& { return dir ? t[(size_t)i * w + c] : t[(size_t)c * w + i]; };
                uint32_t sr = 0, sg = 0, sb = 0;
                for (int i = -rad; i <= rad; i++) { uint32_t p = at(std::clamp(i, 0, len - 1)); sr += (p >> 16) & 255; sg += (p >> 8) & 255; sb += p & 255; }
                const uint32_t m = 2 * rad + 1;
                for (int i = 0; i < len; i++) {
                    ot(i) = 0xff000000u | (sr / m) << 16 | (sg / m) << 8 | (sb / m);
                    uint32_t a = at(std::clamp(i + rad + 1, 0, len - 1)), z = at(std::clamp(i - rad, 0, len - 1));
                    sr += ((a >> 16) & 255) - ((z >> 16) & 255); sg += ((a >> 8) & 255) - ((z >> 8) & 255); sb += (a & 255) - (z & 255);
                }
            }
            b.px.swap(t);
        }
    } else {
        std::fill(b.px.begin(), b.px.end(), 0xff000000u | g_bgColor);
    }
}
static void updateBackground(Out* o) {
    if (!H.ready) return;
    const IRect r = outRect(o->o);
    if (!o->bg) o->bg = hsNew(1);
    HSurf* bg = o->bg;
    if (g_wallImg.ok()) {
        const int W = r.w() * g_S, Hh = r.h() * g_S;
        Image out; out.alloc(W, Hh);
        double k = std::max((double)W / g_wallImg.w, (double)Hh / g_wallImg.h);
        int sw = (int)std::ceil(g_wallImg.w * k), sh = (int)std::ceil(g_wallImg.h * k);
        Surface s = surfaceOf(out);
        drawSub(s, g_wallImg, IRect{0, 0, g_wallImg.w, g_wallImg.h}, IRect{(W - sw) / 2, (Hh - sh) / 2, (W - sw) / 2 + sw, (Hh - sh) / 2 + sh});
        for (uint32_t& p : out.px) p |= 0xff000000u;
        makeBlur(o, &out, W, Hh);
        if (bg->vpt) { wp_viewport_destroy(bg->vpt); bg->vpt = nullptr; }
        if (uint32_t* d = hsBuffer(bg, W, Hh)) { memcpy(d, out.px.data(), out.px.size() * 4); hsCommit(bg, g_S); }
    } else if (makeBlur(o, nullptr, std::max(1, r.w() * g_S), std::max(1, r.h() * g_S)), H.vp) {   // a single pixel, stretched over the output
        if (uint32_t* d = hsBuffer(bg, 1, 1)) {
            d[0] = 0xff000000u | g_bgColor;
            if (!bg->vpt) bg->vpt = wp_viewporter_get_viewport(H.vp, bg->cs);
            wp_viewport_set_destination(bg->vpt, r.w(), r.h());
            hsCommit(bg, 1);
        }
    } else if (uint32_t* d = hsBuffer(bg, r.w(), r.h())) {
        for (int i = 0; i < r.w() * r.h(); i++) d[i] = 0xff000000u | g_bgColor;
        hsCommit(bg, 1);
    }
    hsPlace(bg, r.l, r.t, &g_bgLayer);
}
static void updateScale() {
    int s = 1;
    for (Out* o : g_outs) s = std::max(s, (int)o->o->current_scale);
    if (s == g_S) return;
    g_S = s;
    if (!g_dpiForced) g_dpi = 96 * g_S;
    updateShadowMargin();
    if (H.ready) loadCursorTheme();
    for (Out* o : g_outs) updateBackground(o);
    for (Win* w : g_wins) if (w->mapped) { releasePieces(w); scheduleRedraw(w); }
}
static void addOutput(weston_output* o) {
    for (Out* e : g_outs) if (e->o == o) return;
    Out* e = new Out(); e->o = o;
    g_outs.push_back(e);
    updateScale();
    updateBackground(e);
}
static wl_listener g_outCreatedL, g_outDestroyedL, g_outResizedL, g_outMovedL;
static void onOutCreated(wl_listener*, void* d) { addOutput((weston_output*)d); }
static void onOutDestroyed(wl_listener*, void* d) {
    weston_output* o = (weston_output*)d;
    for (size_t i = 0; i < g_outs.size(); i++) if (g_outs[i]->o == o) {
        if (g_outs[i]->bg) hsHide(g_outs[i]->bg);
        delete g_outs[i]; g_outs.erase(g_outs.begin() + i); break;
    }
    updateScale();
}
static void onOutChanged(wl_listener*, void* d) {
    weston_output* o = (weston_output*)d;
    for (Out* e : g_outs) if (e->o == o) updateBackground(e);
    updateScale();
    for (Win* w : g_wins) {                  // windows that fill the output follow it
        if (!w->mapped) continue;
        if (w->fullscreen) { w->fullscreen = false; setFullscreen(w, true); }
        else if (w->maximized) { w->maximized = false; setMaximized(w, true); }
    }
}
// the helper is connected: everything that needed it can now be drawn
static void shellReady() {
    for (Out* o : g_outs) updateBackground(o);
    for (Win* w : g_wins) if (w->mapped) scheduleRedraw(w);
}

// -------------------------------------------------------------------- start ---

static void usage() {
    fprintf(stderr,
        "fauxwm for Wayland - a Weston shell that wears Windows, GTK, xfwm4, Metacity and Openbox themes\n\n"
        "  fauxwm-wayland [options] [THEME] [-- weston options]\n\n"
        "  THEME                a theme folder (xfwm4/, metacity-1/, openbox-3/, gtk-3.0/) or a .msstyles file\n"
        "  --engine NAME        force xfwm4, metacity, openbox, msstyles or flat\n"
        "  --variant NAME       colour scheme of a Windows XP style (homestead, metallic, ...)\n"
        "  --no-shadow          no window shadows\n"
        "  --dpi N              override the DPI (default: 96 times the output scale)\n"
        "  --titlebar-height N  caption height at 96 dpi that themes size their title bar from (default 31)\n"
        "  --wallpaper FILE.png / --bg RRGGBB   the desktop background\n"
        "  --font FAMILY        title font (default: Sans)\n"
        "  --dark | --light     title bar colours of flat styles (default: follow GTK)\n"
        "  --win10              flat Windows styles with square corners (no Windows 11 rounding)\n"
        "  --term CMD           what Ctrl+Alt+T starts       --run CMD   start a program when ready (repeatable)\n"
        "  --verbose            log what is going on\n");
}

static std::vector<std::string> collectArgs(int argc, char** argv) {
    std::vector<std::string> args;
    const char* xdg = getenv("XDG_CONFIG_HOME"); const char* home = getenv("HOME");
    std::string cfg, path = xdg && *xdg ? std::string(xdg) + "/fauxwm/config" : std::string(home ? home : "") + "/.config/fauxwm/config";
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
    if (const char* e = getenv("FAUXWM_ARGS")) for (const std::string& a : splitLines(e)) if (!a.empty()) args.push_back(a);   // set by fauxwm-wayland, one per line
    for (int i = 1; i < argc; i++) args.push_back(argv[i]);
    return args;
}
static bool parseArgs(const std::vector<std::string>& args) {
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--help" || a == "-h") { usage(); return false; }
        else if (a == "--engine") g_prefer = lower(next());
        else if (a == "--variant") g_styleVariant = next();
        else if (a == "--no-shadow") g_wantShadow = false;
        else if (a == "--no-composite" || a == "--no-blur" || a == "--replace") {}      // X11 options: nothing to do here
        else if (a == "--dpi") { g_dpi = std::clamp(atoi(next().c_str()), 48, 480); g_dpiForced = true; }
        else if (a == "--titlebar-height") g_titleH96 = std::clamp(atoi(next().c_str()), 12, 80);
        else if (a == "--wallpaper") g_wallpaper = next();
        else if (a == "--bg") g_bgColor = (uint32_t)strtoul(next().c_str(), nullptr, 16);
        else if (a == "--font") g_fontFamily = next();
        else if (a == "--dark") { g_darkMode = true; g_darkForced = true; }
        else if (a == "--light") { g_darkMode = false; g_darkForced = true; }
        else if (a == "--win10") g_fakeBuild = 19045;
        else if (a == "--term") g_term = next();
        else if (a == "--run") g_runCmds.push_back(next());
        else if (a == "--verbose" || a == "-v") g_verbose = true;
        else if (!a.empty() && a[0] == '-') weston_log("fauxwm: ignoring unknown option %s\n", a.c_str());
        else g_themeDir = a;
    }
    return true;
}

static wl_listener g_destroyL;
static weston_desktop_api g_api;
static void onDestroy(wl_listener*, void*) {
    wl_list_remove(&g_destroyL.link);
    wl_list_remove(&g_createSurfaceL.link); wl_list_remove(&g_motionL.link); wl_list_remove(&g_transformL.link);
    wl_list_remove(&g_outCreatedL.link); wl_list_remove(&g_outDestroyedL.link); wl_list_remove(&g_outResizedL.link); wl_list_remove(&g_outMovedL.link);
    for (Win* w : g_wins) w->dead = true;
    if (g_desktop) { weston_desktop_destroy(g_desktop); g_desktop = nullptr; }
    if (H.src) { wl_event_source_remove(H.src); H.src = nullptr; }
    if (H.sc) { wl_client_destroy(H.sc); H.sc = nullptr; }
    if (H.cd) { wl_display_disconnect(H.cd); H.cd = nullptr; }
    weston_layer_fini(&g_bgLayer); weston_layer_fini(&g_normal); weston_layer_fini(&g_hidden);
}

FX_EXPORT WL_EXPORT int wet_shell_init(weston_compositor* ec, int* argc, char* argv[]) {
    g_ec = ec;
    g_loop = wl_display_get_event_loop(ec->wl_display);
    g_term = "foot || weston-terminal || alacritty || kitty || gnome-terminal || konsole || xfce4-terminal || xterm";
    if (!parseArgs(collectArgs(argc ? *argc : 0, argv))) return -1;
    if (!weston_compositor_add_destroy_listener_once(ec, &g_destroyL, onDestroy)) return 0;

    makeDefaultIcon();
    std::string err;
    g_engine = loadThemeEngine(g_themeDir, g_prefer, err);
    if (!g_engine) { weston_log("fauxwm: %s\nfauxwm: using the built-in flat theme instead.\n", err.c_str()); g_engine.reset(new FlatEngine()); }
    g_engine->setBlurBacked(false);          // Weston cannot blur what is behind a window: glass frames get an opaque tint
    if (!g_wallpaper.empty() && !platLoadImage(g_wallpaper, g_wallImg)) weston_log("fauxwm: cannot read wallpaper %s (PNG only)\n", g_wallpaper.c_str());

    weston_layer_init(&g_bgLayer, ec); weston_layer_init(&g_normal, ec); weston_layer_init(&g_hidden, ec);
    weston_layer_set_position(&g_bgLayer, WESTON_LAYER_POSITION_BACKGROUND);
    weston_layer_set_position(&g_hidden, WESTON_LAYER_POSITION_HIDDEN);
    weston_layer_set_position(&g_normal, WESTON_LAYER_POSITION_NORMAL);     // Xwayland puts its pop-up windows one above

    memset(&g_api, 0, sizeof g_api);
    g_api.struct_size = sizeof g_api;
    g_api.ping_timeout = dsPing; g_api.pong = dsPing;
    g_api.surface_added = dsAdded; g_api.surface_removed = dsRemoved; g_api.committed = dsCommitted;
    g_api.move = dsMove; g_api.resize = dsResize; g_api.set_parent = dsSetParent;
    g_api.fullscreen_requested = dsFullscreen; g_api.maximized_requested = dsMaximized; g_api.minimized_requested = dsMinimized;
    g_api.set_xwayland_position = dsXwlPos; g_api.get_position = dsGetPos;
    g_desktop = weston_desktop_create(ec, &g_api, nullptr);
    if (!g_desktop) return -1;

    wl_global_create(ec->wl_display, &zxdg_decoration_manager_v1_interface, 1, nullptr, bindDeco);

    g_createSurfaceL.notify = onCreateSurface; wl_signal_add(&ec->create_surface_signal, &g_createSurfaceL);
    g_transformL.notify = onTransform; wl_signal_add(&ec->transform_signal, &g_transformL);
    g_outCreatedL.notify = onOutCreated; wl_signal_add(&ec->output_created_signal, &g_outCreatedL);
    g_outDestroyedL.notify = onOutDestroyed; wl_signal_add(&ec->output_destroyed_signal, &g_outDestroyedL);
    g_outResizedL.notify = onOutChanged; wl_signal_add(&ec->output_resized_signal, &g_outResizedL);
    g_outMovedL.notify = onOutChanged; wl_signal_add(&ec->output_moved_signal, &g_outMovedL);
    weston_output* o;
    wl_list_for_each(o, &ec->output_list, link) addOutput(o);
    updateShadowMargin();

    // pointer motion (for the hot-tracking of title bar buttons and the resize cursors)
    if (weston_seat* seat = firstSeat()) if (weston_pointer* p = weston_seat_get_pointer(seat)) { g_motionL.notify = onMotion; wl_signal_add(&p->motion_signal, &g_motionL); }
    if (!g_motionL.notify) {                 // no pointer yet: wait for the seat
        static wl_listener seatL;
        seatL.notify = [](wl_listener*, void* d) {
            weston_seat* s = (weston_seat*)d;
            if (weston_pointer* p = weston_seat_get_pointer(s)) if (!g_motionL.notify) { g_motionL.notify = onMotion; wl_signal_add(&p->motion_signal, &g_motionL); }
        };
        wl_signal_add(&ec->seat_created_signal, &seatL);
    }

    for (uint32_t b : {(uint32_t)BTN_LEFT, (uint32_t)BTN_RIGHT, (uint32_t)BTN_MIDDLE})
        weston_compositor_add_button_binding(ec, b, (weston_keyboard_modifier)0, onPress, nullptr);
    weston_compositor_add_button_binding(ec, BTN_LEFT, MODIFIER_ALT, onAltDrag, nullptr);
    weston_compositor_add_button_binding(ec, BTN_RIGHT, MODIFIER_ALT, onAltDrag, nullptr);
    weston_compositor_add_key_binding(ec, KEY_TAB, MODIFIER_ALT, kTab, nullptr);
    weston_compositor_add_key_binding(ec, KEY_TAB, (weston_keyboard_modifier)(MODIFIER_ALT | MODIFIER_SHIFT), kShiftTab, nullptr);
    weston_compositor_add_key_binding(ec, KEY_F4, MODIFIER_ALT, kClose, nullptr);
    weston_compositor_add_key_binding(ec, KEY_F9, MODIFIER_ALT, kMin, nullptr);
    weston_compositor_add_key_binding(ec, KEY_F10, MODIFIER_ALT, kMax, nullptr);
    weston_compositor_add_key_binding(ec, KEY_F11, MODIFIER_ALT, kFull, nullptr);
    weston_compositor_add_key_binding(ec, KEY_T, (weston_keyboard_modifier)(MODIFIER_CTRL | MODIFIER_ALT), kTerm, nullptr);
    weston_compositor_add_key_binding(ec, KEY_R, (weston_keyboard_modifier)(MODIFIER_CTRL | MODIFIER_ALT), kReload, nullptr);
    weston_compositor_add_key_binding(ec, KEY_Q, (weston_keyboard_modifier)(MODIFIER_CTRL | MODIFIER_ALT), kQuit, nullptr);

    if (!helperInit()) { weston_log("fauxwm: cannot start the drawing helper\n"); return -1; }
    // programs for --run wait until the compositor is serving clients
    if (!g_runCmds.empty()) {
        wl_event_source* t = wl_event_loop_add_timer(g_loop, [](void*) -> int { for (const std::string& c : g_runCmds) spawn(c); return 0; }, nullptr);
        wl_event_source_timer_update(t, 400);
    }
    logf_("engine=%s dpi=%d scale=%d", g_engine->kind(), g_dpi, g_S);
    return 0;
}
