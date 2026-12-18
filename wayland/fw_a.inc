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
