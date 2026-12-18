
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
