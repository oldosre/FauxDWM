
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
