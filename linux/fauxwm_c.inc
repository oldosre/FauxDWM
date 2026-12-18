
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
