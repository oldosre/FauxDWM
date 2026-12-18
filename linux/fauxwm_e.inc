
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
