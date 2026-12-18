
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
