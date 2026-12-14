// fxthemes.h - theme engines for fauxdwm: flat (GTK colours), xfwm4 pixmaps,
// Openbox, (via fxmetacity.h) Metacity and (via fxmsstyles.h) Windows Aero
// visual styles; plus the loader that picks one.
#pragma once
#include "fxcore.h"

// ============================================================ flat engine ===
// Plain frame drawn in the GTK theme's colours, for themes with no window-
// manager theme of their own.

struct FlatEngine : Engine {
    RGBA titleBg[2] = {{0xe1, 0xde, 0xdb, 255}, {0xf6, 0xf5, 0xf4, 255}};
    RGBA text[2] = {{0x2e, 0x34, 0x36, 255}, {0x92, 0x95, 0x95, 255}};
    RGBA border[2] = {{0x9d, 0x9a, 0x96, 255}, {0xc0, 0xbc, 0xb8, 255}};
    RGBA accent = {0x35, 0x84, 0xe4, 255}, closeHot = {0xe0, 0x1b, 0x24, 255};

    const char* kind() const override { return "flat"; }
    void fromPalette(const GtkPalette& p) {
        RGBA tbg = p.pick({"titlebar_bg_color", "wm_bg", "wm_bg_focused", "theme_bg_color", "bg_color"}, p.bg);
        titleBg[0] = tbg;
        titleBg[1] = p.pick({"wm_bg_unfocused", "wm_unfocused_bg", "theme_unfocused_bg_color"}, tbg);
        text[0] = p.pick({"titlebar_fg_color", "wm_title", "wm_title_focused", "theme_fg_color", "fg_color"}, p.fg);
        text[1] = p.pick({"wm_unfocused_title", "wm_title_unfocused", "theme_unfocused_fg_color"}, mix(text[0], titleBg[1], 0.5));
        border[0] = p.pick({"wm_border", "wm_border_focused", "borders"}, scaleRgb(tbg, 0.7));
        border[1] = p.pick({"wm_border_unfocused", "unfocused_borders"}, scaleRgb(titleBg[1], 0.8));
        accent = p.sel;
        closeHot = p.pick({"destructive_color", "error_color"}, closeHot);
    }
    void layout(const FrameIn& in, FrameOut& o) override {
        double ds = in.dpi / 96.0;
        int titleH = in.nativeTitleH, top = in.inner.t - titleH;
        int bl = std::max(1, (int)std::lround(4 * ds)), br = bl, bb = bl;
        coverNative(in, bl, br, bb);
        o.outer = IRect{in.inner.l - bl, top, in.inner.r + br, in.inner.b + bb};
        int bw = in.tool ? titleH : std::max(titleH * 46 / 31, 8), x = o.outer.r;
        if (in.hasClose) { o.rClose = IRect{x - bw, top, x, in.inner.t}; x -= bw; }
        if (in.hasMinMax) {
            o.rMax = IRect{x - bw, top, x, in.inner.t}; x -= bw;
            o.rMin = IRect{x - bw, top, x, in.inner.t}; x -= bw;
        }
        int lx = o.outer.l + (int)std::lround(8 * ds), isz = std::min((int)std::lround(16 * ds), std::max(titleH - 4, 4));
        if (in.hasIcon) { o.rIcon = IRect{lx, top + (titleH - isz) / 2, lx + isz, top + (titleH - isz) / 2 + isz}; lx += isz; }
        int pad = (int)std::lround(6 * ds);
        o.v[0] = lx + pad; o.v[1] = std::max(x - pad, lx + pad);
        if (in.rtl) {
            for (IRect* r : {&o.rIcon, &o.rMin, &o.rMax, &o.rClose}) *r = mirrorX(*r, o.outer);
            int a = o.outer.l + o.outer.r - o.v[1], b = o.outer.l + o.outer.r - o.v[0];
            o.v[0] = a; o.v[1] = b;
        }
    }
    void draw(const Surface& s, const FrameIn& in, const FrameOut& o) override {
        const int st = in.active ? 0 : 1;
        const IRect& in_ = in.inner; const IRect& ou = o.outer;
        double ds = in.dpi / 96.0;
        int px = std::max(1, (int)std::floor(ds));
        uint32_t bg = premul(titleBg[st]), bc = premul(border[st]);
        fill(s, IRect{ou.l, ou.t, ou.r, in_.t}, bg);
        fill(s, IRect{ou.l, in_.t, in_.l, ou.b}, bg);
        fill(s, IRect{in_.r, in_.t, ou.r, ou.b}, bg);
        fill(s, IRect{in_.l, in_.b, in_.r, ou.b}, bg);
        fill(s, IRect{in_.l, in_.t - px, in_.r, in_.t}, bc);
        if (!in.maximized) {
            outlineRect(s, ou, bc, px);
            if (in.active) fill(s, IRect{ou.l + px, ou.t + px, ou.r - px, ou.t + 2 * px}, premul(accent));
        }
        struct B { int part; IRect r; bool en; };
        for (const B& b : {B{P_MIN, o.rMin, in.minEn}, B{P_MAX, o.rMax, in.maxEn}, B{P_CLOSE, o.rClose, in.closeEn}}) {
            if (b.r.empty()) continue;
            bool hot = b.en && in.hover == b.part, down = hot && in.pressed == b.part;
            RGBA gc = b.en ? text[st] : mix(text[st], titleBg[st], 0.65);
            if (hot) {
                RGBA hb = b.part == P_CLOSE ? closeHot : mix(titleBg[st], text[0], 0.15);
                if (down) hb = scaleRgb(hb, 0.85);
                IRect r = b.r;
                if (!in.maximized) r.t += px;
                fill(s, r, premul(hb));
                if (b.part == P_CLOSE) gc = RGBA{255, 255, 255, 255};
            }
            drawGlyph(s, b.part, b.r, gc, ds, in.maximized);
        }
        if (!o.rIcon.empty() && in.icon) platDrawIcon(const_cast<Surface&>(s), in.icon, o.rIcon, 255);
        FontSpec f; f.tiny = in.tool;
        int avail = std::max(o.v[1] - o.v[0], 0), tw = std::min(platTextWidth(in.title, f, in.dpi), avail);
        if (tw > 0) {
            int tx = std::clamp((ou.l + ou.r - tw) / 2, o.v[0], std::max(o.v[1] - tw, o.v[0]));
            Surface c = s.clipped(IRect{o.v[0], ou.t, o.v[1], in_.t});
            platDrawText(c, in.title, f, in.dpi, IRect{tx, ou.t, tx + tw, in_.t}, text[st], in.rtlReading);
        }
    }
};

// =========================================================== xfwm4 engine ===

enum { F_TL, F_T1, F_T2, F_T3, F_T4, F_T5, F_TR, F_L, F_R, F_BL, F_B, F_BR, F_COUNT };
enum { B_CLOSE, B_HIDE, B_MAX, B_MAXT, B_COUNT };
enum { S_ACTIVE, S_INACTIVE, S_PRELIGHT, S_PRESSED, S_COUNT };

struct PixSet { // one xfwm4 pixmap set (xfwm4/, xfwm4_hidpi/...) at one size
    Image frame[2][F_COUNT];
    Image btn[B_COUNT][S_COUNT];
    double s = 1.0;
    int titleH = 0;
    std::string layout = "O|HMC";
    int btnOffset = 0, btnSpacing = 0, titleAlign = 1, titleHOffset = 0, titleVOffset[2] = {0, 0};
    int menuW = 0, menuH = 0; // size of the theme's menu button: the slot the window icon is scaled into
    RGBA text[2];
};

struct XfwmEngine : Engine {
    std::vector<PixSet> variants;
    std::map<int, PixSet> cache;

    const char* kind() const override { return "xfwm4"; }
    static bool loadPiece(const std::string& dir, const std::string& name, const ColorMap& sym, Image& out) {
        for (const char* ext : {".png", ".svg"})
            if (platIsFile(dir + name + ext) && loadImageAny(dir + name + ext, out)) return true;
        std::string s;
        return platReadFile(dir + name + ".xpm", s) && parseXpm(s, sym, out);
    }
    bool loadVariant(const std::string& xd, const GtkPalette& pal) {
        static const char* frameNames[F_COUNT] = {"top-left", "title-1", "title-2", "title-3", "title-4", "title-5",
                                                  "top-right", "left", "right", "bottom-left", "bottom", "bottom-right"};
        static const char* btnNames[B_COUNT] = {"close", "hide", "maximize", "maximize-toggled"};
        static const char* stateNames[S_COUNT] = {"active", "inactive", "prelight", "pressed"};
        // xfwm4's symbolic XPM colours: derived from the GTK style, then overridden by themerc
        ColorMap sym;
        auto ramp = [&](const std::string& pre, const std::string& suf, RGBA c) {
            sym[pre + "color" + suf] = c; sym[pre + "hilight" + suf] = shade(c, 1.3);
            sym[pre + "shadow" + suf] = shade(c, 0.7); sym[pre + "mid" + suf] = shade(c, 0.85);
        };
        ramp("active_", "_1", pal.sel); ramp("active_", "_2", pal.bg);
        ramp("inactive_", "_1", pal.bg); ramp("inactive_", "_2", pal.bg);
        sym["active_text_color"] = pal.selfg; sym["inactive_text_color"] = mix(pal.fg, pal.bg, 0.5);
        sym["active_text_shadow_color"] = shade(pal.sel, 0.7); sym["inactive_text_shadow_color"] = shade(pal.bg, 0.7);
        sym["active_border_color"] = shade(pal.bg, 0.6); sym["inactive_border_color"] = shade(pal.bg, 0.7);

        PixSet ps;
        std::string rc;
        if (platReadFile(xd + "themerc", rc)) {
            for (std::string line : splitLines(rc)) {
                line = trim(line);
                size_t eq = line.find('=');
                if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
                std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
                RGBA c;
                if (k == "button_layout") ps.layout = v;
                else if (k == "button_offset") ps.btnOffset = atoi(v.c_str());
                else if (k == "button_spacing") ps.btnSpacing = atoi(v.c_str());
                else if (k == "title_horizontal_offset") ps.titleHOffset = atoi(v.c_str());
                else if (k == "title_vertical_offset_active") ps.titleVOffset[0] = atoi(v.c_str());
                else if (k == "title_vertical_offset_inactive") ps.titleVOffset[1] = atoi(v.c_str());
                else if (k == "title_alignment") ps.titleAlign = v == "left" ? 0 : v == "right" ? 2 : 1;
                else if (parseHex(v, c)) sym[k] = c; // active_color_1=#000080 etc.
            }
        }
        ps.text[0] = sym["active_text_color"]; ps.text[1] = sym["inactive_text_color"];
        int found = 0;
        for (int st = 0; st < 2; st++)
            for (int i = 0; i < F_COUNT; i++)
                found += loadPiece(xd, std::string(frameNames[i]) + "-" + stateNames[st], sym, ps.frame[st][i]);
        for (int i = 0; i < F_COUNT; i++)
            if (!ps.frame[1][i].ok()) ps.frame[1][i] = ps.frame[0][i];
        for (int b = 0; b < B_COUNT; b++) {
            for (int st = 0; st < S_COUNT; st++)
                loadPiece(xd, std::string(btnNames[b]) + "-" + stateNames[st], sym, ps.btn[b][st]);
            for (int st = 1; st < S_COUNT; st++)
                if (!ps.btn[b][st].ok()) ps.btn[b][st] = ps.btn[b][S_ACTIVE];
        }
        for (int st = 0; st < S_COUNT; st++)
            if (!ps.btn[B_MAXT][st].ok()) ps.btn[B_MAXT][st] = ps.btn[B_MAX][st];
        Image menu;
        if (loadPiece(xd, "menu-active", sym, menu)) { ps.menuW = menu.w; ps.menuH = menu.h; }
        for (int i = F_TL; i <= F_TR; i++) ps.titleH = std::max(ps.titleH, ps.frame[0][i].h);
        if (found == 0 || ps.titleH <= 0) return false;
        variants.push_back(std::move(ps));
        return true;
    }
    const PixSet& get(int vi, int titleH) {
        int key = vi * 65536 + titleH;
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
        const PixSet& b = variants[vi];
        PixSet& o = cache[key];
        double s = (double)titleH / b.titleH;
        o.s = s; o.titleH = titleH; o.layout = b.layout; o.titleAlign = b.titleAlign;
        o.btnOffset = (int)std::lround(b.btnOffset * s); o.btnSpacing = (int)std::lround(b.btnSpacing * s);
        o.titleHOffset = (int)std::lround(b.titleHOffset * s);
        o.menuW = (int)std::lround(b.menuW * s); o.menuH = (int)std::lround(b.menuH * s);
        for (int i = 0; i < 2; i++) { o.titleVOffset[i] = (int)std::lround(b.titleVOffset[i] * s); o.text[i] = b.text[i]; }
        auto sc = [&](const Image& im) { return scaleImage(im, (int)std::lround(im.w * s), (int)std::lround(im.h * s)); };
        for (int st = 0; st < 2; st++)
            for (int i = 0; i < F_COUNT; i++) {
                const Image& im = b.frame[st][i];
                // title-row pieces must be exactly titleH tall so they cover the native caption
                o.frame[st][i] = i <= F_TR ? scaleImage(im, (int)std::lround(im.w * s), titleH) : sc(im);
            }
        for (int k = 0; k < B_COUNT; k++)
            for (int st = 0; st < S_COUNT; st++) o.btn[k][st] = sc(b.btn[k][st]);
        return o;
    }
    // Pick the pixmap set for a native caption of nativeH pixels. If some set, at an integer zoom, is
    // no shorter than the native caption and at most 30% taller, use it crisp and let the title bar
    // grow upward a little. Otherwise (or when maximized: exact) stretch the closest set.
    const PixSet& fit(int nativeH, bool exact) {
        int bestV = -1, bestH = 0;
        if (!exact)
            for (int v = 0; v < (int)variants.size(); v++)
                for (int k = 1; k <= 4; k++) {
                    int H = variants[v].titleH * k;
                    if (H >= nativeH && H * 10 <= nativeH * 13 && (bestV < 0 || H < bestH)) { bestV = v; bestH = H; }
                }
        if (bestV >= 0) return get(bestV, bestH);
        double bestD = 1e9;
        for (int v = 0; v < (int)variants.size(); v++) {
            double d = std::fabs(std::log((double)nativeH / variants[v].titleH));
            if (d < bestD) { bestD = d; bestV = v; }
        }
        return get(bestV, nativeH);
    }
    void layout(const FrameIn& in, FrameOut& o) override {
        const PixSet& ps = fit(in.nativeTitleH, in.maximized);
        o.priv = &ps;
        double ds = in.dpi / 96.0;
        int titleH = ps.titleH, top = in.inner.t - titleH;
        int bl = std::max(ps.frame[0][F_L].w, 1), br = std::max(ps.frame[0][F_R].w, 1), bb = std::max(ps.frame[0][F_B].h, 1);
        // xfwm4 (frame.c): buttons start at frameLeft + button_offset and end at frameWidth - frameRight -
        // button_offset, i.e. inside the side borders, and sit at y = (frameTop - button_height + 1) / 2.
        int offL = ps.btnOffset + (in.maximized ? 0 : ps.frame[0][F_L].w), offR = ps.btnOffset + (in.maximized ? 0 : ps.frame[0][F_R].w);
        coverNative(in, bl, br, bb);
        o.outer = IRect{in.inner.l - bl, top, in.inner.r + br, in.inner.b + bb};
        int fb = std::max(titleH * 6 / 10, 4), isq = std::min((int)std::lround(16 * ds), std::max(titleH - 4, 4));
        auto bsize = [&](int kind, int& w, int& h) {
            const Image& im = ps.btn[kind][0];
            if (im.ok()) { w = im.w; h = std::min(im.h, titleH); } else w = h = fb;
        };
        auto place = [&](char c, bool fromLeft, int& cur) {
            IRect* r; int w, h;
            switch (c) {
            case 'O': if (!in.hasIcon) return; r = &o.rIcon;
                if (ps.menuW > 0 && ps.menuH > 0) { w = std::min(ps.menuW, titleH); h = std::min(ps.menuH, titleH); } else w = h = isq;
                break;
            case 'H': if (!in.hasMinMax) return; r = &o.rMin; bsize(B_HIDE, w, h); break;
            case 'M': if (!in.hasMinMax) return; r = &o.rMax; bsize(in.maximized ? B_MAXT : B_MAX, w, h); break;
            case 'C': if (!in.hasClose) return; r = &o.rClose; bsize(B_CLOSE, w, h); break;
            default: return; // shade / stick have no Windows equivalent
            }
            int y = top + (titleH - h + 1) / 2;
            if (fromLeft) { *r = IRect{cur, y, cur + w, y + h}; cur += w + ps.btnSpacing; }
            else { *r = IRect{cur - w, y, cur, y + h}; cur -= w + ps.btnSpacing; }
        };
        size_t bar = ps.layout.find('|');
        std::string L = bar == std::string::npos ? ps.layout : ps.layout.substr(0, bar);
        std::string R = bar == std::string::npos ? std::string() : ps.layout.substr(bar + 1);
        int lcur = o.outer.l + offL, rcur = o.outer.r - offR, pad = (int)std::lround(2 * ds);
        for (char c : L) place(c, true, lcur);
        for (auto it = R.rbegin(); it != R.rend(); ++it) place(*it, false, rcur);
        o.v[0] = lcur + pad; o.v[1] = std::max(rcur - pad, lcur + pad);
        if (in.rtl) {
            for (IRect* r : {&o.rIcon, &o.rMin, &o.rMax, &o.rClose}) *r = mirrorX(*r, o.outer);
            int a = o.outer.l + o.outer.r - o.v[1], b = o.outer.l + o.outer.r - o.v[0];
            o.v[0] = a; o.v[1] = b;
        }
    }
    void draw(const Surface& s, const FrameIn& in, const FrameOut& o) override {
        const PixSet& ps = *(const PixSet*)o.priv;
        const int st = in.active ? 0 : 1;
        const IRect& in_ = in.inner; const IRect& ou = o.outer;
        const Image* F = ps.frame[st];
        const IRect titleRc{ou.l, ou.t, ou.r, in_.t};
        Surface ts = s.clipped(titleRc);
        FontSpec f; f.bold = true; f.tiny = in.tool; // xfwm4's default title font is bold
        int avail = std::max(o.v[1] - o.v[0], 0), tw = std::min(platTextWidth(in.title, f, in.dpi), avail), tx;
        int align = ps.titleAlign, hoff = ps.titleHOffset;
        if (in.rtl) { align = 2 - align; hoff = -hoff; }
        if (align == 0) tx = std::min(o.v[0] + hoff, std::max(o.v[1] - tw, o.v[0]));
        else if (align == 2) tx = o.v[1] - tw;
        else tx = std::clamp((ou.l + ou.r - tw) / 2, o.v[0], std::max(o.v[1] - tw, o.v[0]));

        blit(ts, F[F_TL], ou.l, ou.t);
        blit(ts, F[F_TR], ou.r - F[F_TR].w, ou.t);
        IRect mid{ou.l + F[F_TL].w, ou.t, ou.r - F[F_TR].w, in_.t};
        if (mid.r > mid.l) {
            int a = std::clamp(tx - F[F_T2].w, mid.l, mid.r), b = std::clamp(tx, a, mid.r);
            int c = std::clamp(tx + tw, b, mid.r), d = std::clamp(c + F[F_T4].w, c, mid.r);
            tile(ts, F[F_T1].ok() ? F[F_T1] : F[F_T3], IRect{mid.l, mid.t, a, mid.b});
            blit(ts.clipped(IRect{a, mid.t, b, mid.b}), F[F_T2], b - F[F_T2].w, mid.t);
            tile(ts, F[F_T3], IRect{b, mid.t, c, mid.b});
            blit(ts.clipped(IRect{c, mid.t, d, mid.b}), F[F_T4], c, mid.t);
            tile(ts, F[F_T5].ok() ? F[F_T5] : F[F_T3], IRect{d, mid.t, mid.r, mid.b});
        }
        if (!in.maximized) {
            int blh = F[F_BL].ok() ? F[F_BL].h : 0, brh = F[F_BR].ok() ? F[F_BR].h : 0;
            Surface bs = s.clipped(IRect{ou.l, in_.t, ou.r, ou.b});
            tile(s, F[F_L], IRect{ou.l, in_.t, in_.l, ou.b - blh});
            tile(s, F[F_R], IRect{in_.r, in_.t, ou.r, ou.b - brh});
            blit(bs, F[F_BL], ou.l, ou.b - blh);
            blit(bs, F[F_BR], ou.r - F[F_BR].w, ou.b - brh);
            tile(s, F[F_B], IRect{ou.l + F[F_BL].w, ou.b - F[F_B].h, ou.r - F[F_BR].w, ou.b});
        }
        struct B { int part; IRect r; bool en; int kind; };
        for (const B& b : {B{P_MIN, o.rMin, in.minEn, B_HIDE}, B{P_MAX, o.rMax, in.maxEn, in.maximized ? B_MAXT : B_MAX},
                           B{P_CLOSE, o.rClose, in.closeEn, B_CLOSE}}) {
            if (b.r.empty()) continue;
            bool hot = b.en && in.hover == b.part, down = hot && in.pressed == b.part;
            const Image& im = ps.btn[b.kind][down ? S_PRESSED : hot ? S_PRELIGHT : st];
            if (im.ok()) blit(ts, im, b.r.l, b.r.t + (b.r.h() - im.h) / 2, b.en ? 255 : 90);
            else drawGlyph(ts, b.part, b.r, ps.text[st], in.dpi / 96.0, in.maximized);
        }
        if (!o.rIcon.empty() && in.icon) platDrawIcon(ts, in.icon, o.rIcon, 255);
        if (tw > 0) {
            int voff = ps.titleVOffset[st];
            Surface c = ts.clipped(IRect{tx, ou.t, tx + tw, in_.t});
            platDrawText(c, in.title, f, in.dpi, IRect{tx, ou.t + voff, tx + tw, in_.t + voff}, ps.text[st], in.rtlReading);
        }
    }
};

// ================================================ logical-pixel rendering ===
// Metacity and Openbox themes are authored in 96-dpi pixels. Their frames are
// rendered at that logical size into small scratch strips (top, left, right,
// bottom), then enlarged by an integer zoom onto the canvas. The top and
// bottom strips are rendered as a left and a right half, each anchored to its
// own side, so both edges stay pixel-exact when the window size is not a
// multiple of the zoom. Text and icons are drawn afterwards at device
// resolution.

struct LFrame {
    int k = 1;              // zoom
    int W = 0, H = 0;       // logical frame size
    int left = 0, right = 0, top = 0, bottom = 0; // logical border sizes
    IRect outer, inner;     // device rectangles
    int lx(int x) const { return outer.l + x * k; }            // logical x -> device, anchored left
    int rx(int x) const { return outer.r - (W - x) * k; }      // logical x -> device, anchored right
    int ty(int y) const { return outer.t + y * k; }            // anchored top
    int by(int y) const { return outer.b - (H - y) * k; }      // anchored bottom
    void fromBorders(const IRect& in_, int k_, int l, int r, int t, int b) {
        k = k_; left = l; right = r; top = t; bottom = b; inner = in_;
        W = l + r + (in_.w() + k - 1) / k; H = t + b + (in_.h() + k - 1) / k;
        outer = IRect{in_.l - l * k, in_.t - t * k, in_.r + r * k, in_.b + b * k};
    }
    IRect devL(const IRect& r) const { return IRect{lx(r.l), ty(r.t), lx(r.r), ty(r.b)}; }
    IRect devR(const IRect& r) const { return IRect{rx(r.l), ty(r.t), rx(r.r), ty(r.b)}; }
};
struct Deferred { // text / icon to draw at device resolution after a strip is blitted
    int kind = 0; IRect box; IRect clip; bool hasClip = false; RGBA color; FontSpec font; int alpha = 255;
};
struct StripCtx {
    Surface ls;            // logical surface for this strip (frame coordinates)
    const LFrame* lf = nullptr;
    int devX0 = 0, devY0 = 0; // device position of the strip's logical origin
    int ox = 0, oy = 0;
    bool rightHalf = false, bottomPart = false;
    std::vector<Deferred>* deferred = nullptr;
    int dx(int x) const { return devX0 + (x - ox) * lf->k; }
    int dy(int y) const { return devY0 + (y - oy) * lf->k; }
};
template <class DrawFn, class PostFn>
static void renderStrips(const Surface& canvas, const LFrame& lf, const FrameIn& in, DrawFn drawLogical, PostFn post) {
    struct Strip { IRect lr; int devX, devY; IRect devClip; bool right, bottom; };
    int mid = lf.W / 2, k = lf.k;
    int midDev = lf.lx(mid);
    std::vector<Strip> strips;
    if (lf.top > 0) {
        strips.push_back({IRect{0, 0, mid, lf.top}, lf.outer.l, lf.outer.t, IRect{lf.outer.l, lf.outer.t, midDev, lf.inner.t}, false, false});
        strips.push_back({IRect{mid, 0, lf.W, lf.top}, lf.rx(mid), lf.outer.t, IRect{midDev, lf.outer.t, lf.outer.r, lf.inner.t}, true, false});
    }
    if (lf.left > 0)
        strips.push_back({IRect{0, lf.top, lf.left, lf.H - lf.bottom}, lf.outer.l, lf.inner.t, IRect{lf.outer.l, lf.inner.t, lf.inner.l, lf.inner.b}, false, false});
    if (lf.right > 0)
        strips.push_back({IRect{lf.W - lf.right, lf.top, lf.W, lf.H - lf.bottom}, lf.inner.r, lf.inner.t, IRect{lf.inner.r, lf.inner.t, lf.outer.r, lf.inner.b}, true, false});
    if (lf.bottom > 0) {
        strips.push_back({IRect{0, lf.H - lf.bottom, mid, lf.H}, lf.outer.l, lf.inner.b, IRect{lf.outer.l, lf.inner.b, midDev, lf.outer.b}, false, true});
        strips.push_back({IRect{mid, lf.H - lf.bottom, lf.W, lf.H}, lf.rx(mid), lf.inner.b, IRect{midDev, lf.inner.b, lf.outer.r, lf.outer.b}, true, true});
    }
    Image tmp;
    std::vector<Deferred> deferred;
    for (const Strip& st : strips) {
        // only the part of the strip that can reach the canvas needs rendering
        IRect vis = isect(st.devClip, canvas.clip);
        if (vis.empty() || st.lr.empty()) continue;
        IRect lr = st.lr;
        lr.l = std::max(lr.l, st.lr.l + (vis.l - st.devX) / k); lr.r = std::min(lr.r, st.lr.l + (vis.r - st.devX + k - 1) / k);
        lr.t = std::max(lr.t, st.lr.t + (vis.t - st.devY) / k); lr.b = std::min(lr.b, st.lr.t + (vis.b - st.devY + k - 1) / k);
        if (lr.empty()) continue;
        tmp.alloc(lr.w(), lr.h());
        StripCtx c;
        c.ls = surfaceOf(tmp, lr.l, lr.t); c.lf = &lf; c.ox = lr.l; c.oy = lr.t;
        c.devX0 = st.devX + (lr.l - st.lr.l) * k; c.devY0 = st.devY + (lr.t - st.lr.t) * k;
        c.rightHalf = st.right; c.bottomPart = st.bottom; c.deferred = &deferred;
        deferred.clear();
        drawLogical(c);
        post(c);
        Surface cs = canvas.clipped(st.devClip);
        blitZoomed(cs, tmp, c.devX0, c.devY0, k);
        for (const Deferred& d : deferred) {
            Surface ds = d.hasClip ? cs.clipped(d.clip) : cs;
            if (d.kind == 0) platDrawText(ds, in.title, d.font, in.dpi, d.box, d.color, in.rtlReading);
            else if (in.icon) platDrawIcon(ds, in.icon, d.box, d.alpha);
        }
    }
}

// ========================================================= Openbox engine ===

struct ObTexture {
    bool set = false, parentRel = false, gradient = false, split = false, border = false;
    GradType gt = GRAD_DIAGONAL;
    int relief = 1; // 0 flat, 1 raised, 2 sunken
    int bevel = 1, hl = 128, sh = 64;
    RGBA color{0xd4, 0xd0, 0xc8, 255}, colorTo{0xd4, 0xd0, 0xc8, 255}, splitTo, colorToSplitTo, borderColor{0, 0, 0, 255};
    int margin() const { return parentRel ? 0 : relief ? bevel : border ? 1 : 0; }
    void draw(const Surface& s, IRect r) const {
        if (parentRel || r.empty()) return;
        if (!gradient) fill(s, r, color);
        else if (split) { // openbox "splitvertical": two vertical gradients meeting in the middle
            int mid = r.t + r.h() / 2;
            drawGradient(s, IRect{r.l, r.t, r.r, mid}, GRAD_VERTICAL, {splitTo, color});
            drawGradient(s, IRect{r.l, mid, r.r, r.b}, GRAD_VERTICAL, {colorTo, colorToSplitTo});
        } else drawGradient(s, r, gt, {color, colorTo});
        if (relief) {
            auto adj = [&](IRect a, bool light) {
                a = isect(a, s.clip);
                for (int y = a.t; y < a.b; y++)
                    for (int x = a.l; x < a.r; x++) {
                        uint32_t* p = s.at(x, y); uint32_t o = *p & 0xFF000000;
                        for (int ch = 0; ch < 24; ch += 8) {
                            int v = (*p >> ch) & 255;
                            v = light ? std::min(255, v + v * hl / 256) : std::max(0, v - v * sh / 256);
                            o |= (uint32_t)v << ch;
                        }
                        *p = o;
                    }
            };
            int i = bevel == 2 ? 1 : 0;
            IRect b{r.l + i, r.t + i, r.r - i, r.b - i};
            bool up = relief == 1;
            adj(IRect{b.l, b.t, b.r - 1, b.t + 1}, up); adj(IRect{b.l, b.t + 1, b.l + 1, b.b - 1}, up);
            adj(IRect{b.l, b.b - 1, b.r, b.b}, !up); adj(IRect{b.r - 1, b.t, b.r, b.b - 1}, !up);
        } else if (border) outlineRect(s, r, premul(borderColor));
    }
};

struct ObEngine : Engine {
    // --- X resource database with wildcard matching
    struct Comp { std::string name; bool loose; };
    struct Entry { std::vector<Comp> pat; std::string value; int order; };
    std::vector<Entry> db;
    std::string dir;

    const char* kind() const override { return "openbox"; }
    bool loadRc(const std::string& path) {
        std::string s;
        if (!platReadFile(path, s)) return false;
        int order = 0;
        for (std::string line : splitLines(s)) {
            line = trim(line);
            size_t c = line.find(':');
            if (line.empty() || line[0] == '#' || line[0] == '!' || c == std::string::npos) continue;
            Entry e; e.value = trim(line.substr(c + 1)); e.order = order++;
            std::string pat = lower(trim(line.substr(0, c))), cur; bool loose = false;
            for (char ch : pat + ".") {
                if (ch == '.' || ch == '*') {
                    if (!cur.empty()) { e.pat.push_back(Comp{cur, loose}); cur.clear(); loose = false; }
                    if (ch == '*') loose = true;
                } else if (!isspace((unsigned char)ch)) cur += ch;
            }
            if (!e.pat.empty()) db.push_back(std::move(e));
        }
        return !db.empty();
    }
    static long long score(const std::vector<Comp>& p, size_t pi, const std::vector<std::string>& q, size_t qi) {
        if (pi == p.size()) return qi == q.size() ? 0 : -1;
        if (qi >= q.size()) return -1;
        auto weight = [&](size_t level) { long long w = 1; for (size_t i = level + 1; i < q.size(); i++) w *= 3; return w; };
        long long best = -1;
        size_t last = p[pi].loose ? q.size() - 1 : qi;
        for (size_t j = qi; j <= last; j++) {
            if (p[pi].name != q[j] && p[pi].name != "?") continue;
            long long rest = score(p, pi + 1, q, j + 1);
            if (rest < 0) continue;
            best = std::max(best, rest + (j == qi && !p[pi].loose ? 2 : 1) * weight(j));
        }
        return best;
    }
    // All values matching the resource name, most specific first.
    std::vector<std::string> lookupAll(const std::string& name) const {
        std::vector<std::string> q; std::string cur;
        for (char c : lower(name) + ".") { if (c == '.') { q.push_back(cur); cur.clear(); } else cur += c; }
        std::vector<std::pair<std::pair<long long, int>, const Entry*>> hits;
        for (const Entry& e : db) {
            long long sc = score(e.pat, 0, q, 0);
            if (sc >= 0) hits.push_back({{sc, e.order}, &e});
        }
        std::sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::vector<std::string> out;
        for (auto& h : hits) out.push_back(h.second->value);
        return out;
    }
    bool str(const std::string& name, std::string& out) const {
        auto v = lookupAll(name);
        if (v.empty()) return false;
        out = v[0]; return true;
    }
    int num(const std::string& name, int def) const {
        std::string s;
        return str(name, s) && !s.empty() && (isdigit((unsigned char)s[0]) || s[0] == '-') ? atoi(s.c_str()) : def;
    }
    bool color(const std::string& name, RGBA& out) const {
        for (const std::string& v : lookupAll(name))
            if (parseColor(v, out)) return true;
        return false;
    }
    ObTexture texture(const std::string& name) const {
        ObTexture t;
        std::string a;
        if (!str(name, a)) return t;
        a = lower(a); t.set = true;
        auto has = [&](const char* w) { return a.find(w) != std::string::npos; };
        t.parentRel = has("parentrelative");
        if (has("gradient")) {
            t.gradient = true;
            if (has("crossdiagonal")) t.gt = GRAD_CROSSDIAGONAL;
            else if (has("pyramid")) t.gt = GRAD_PYRAMID;
            else if (has("mirrorhorizontal")) t.gt = GRAD_MIRRORH;
            else if (has("horizontal")) t.gt = GRAD_HORIZONTAL;
            else if (has("splitvertical")) { t.gt = GRAD_VERTICAL; t.split = true; }
            else if (has("vertical")) t.gt = GRAD_VERTICAL;
            else t.gt = GRAD_DIAGONAL;
        }
        t.relief = has("sunken") ? 2 : has("flat") ? 0 : has("raised") ? 1 : t.parentRel ? 0 : 1;
        t.border = t.relief == 0 && has("border");
        t.bevel = has("bevel2") ? 2 : 1;
        color(name + ".color", t.color);
        t.colorTo = t.color;
        color(name + ".colorTo", t.colorTo);
        t.splitTo = scaleRgb(t.color, 1.25); t.colorToSplitTo = scaleRgb(t.colorTo, 15.0 / 16);
        color(name + ".color.splitTo", t.splitTo); color(name + ".colorTo.splitTo", t.colorToSplitTo);
        color(name + ".border.color", t.borderColor);
        t.hl = std::clamp(num(name + ".highlight", 128), 0, 512); t.sh = std::clamp(num(name + ".shadow", 64), 0, 256);
        return t;
    }

    // --- resolved theme
    struct Btn { ObTexture bg[4]; RGBA img[4]; Bitmask mask[4], maskT[4]; }; // states: unpressed, hover, pressed, disabled
    struct Side {
        ObTexture title, label, handle, grip;
        RGBA border, separator, client, text;
        Btn btn[3]; // iconify, max, close
    } side[2];
    int bw = 1, padx = 3, pady = 3, handleH = 6, cbx = 0, cby = 0, sepW = 1, justify = 0;

    bool load(const std::string& themeDir) {
        dir = themeDir + "/openbox-3/";
        if (!loadRc(dir + "themerc")) return false;
        bw = std::clamp(num("border.width", 1), 0, 32);
        padx = std::clamp(num("padding.width", 3), 0, 64); pady = std::clamp(num("padding.height", padx), 0, 64);
        handleH = std::clamp(num("window.handle.width", 6), 0, 64);
        cbx = std::clamp(num("window.client.padding.width", 0), 0, 64); cby = std::clamp(num("window.client.padding.height", cbx), 0, 64);
        sepW = std::clamp(num("window.title.separator.width", bw), 0, 32);
        std::string j;
        if (str("window.label.text.justify", j)) { j = lower(j); justify = j == "center" ? 1 : j == "right" ? 2 : 0; }
        static const char* bname[3] = {"iconify", "max", "close"};
        static const char* sname[4] = {"unpressed", "hover", "pressed", "disabled"};
        static const char* fsuffix[4] = {"", "_hover", "_pressed", "_disabled"};
        for (int a = 0; a < 2; a++) {
            Side& sd = side[a];
            std::string w = a == 0 ? "window.active." : "window.inactive.";
            sd.title = texture(w + "title.bg"); sd.label = texture(w + "label.bg");
            sd.handle = texture(w + "handle.bg"); sd.grip = texture(w + "grip.bg");
            if (!sd.label.set) sd.label.parentRel = true;
            sd.border = RGBA{0, 0, 0, 255}; color(w + "border.color", sd.border);
            sd.separator = sd.border; color(w + "title.separator.color", sd.separator);
            sd.client = RGBA{255, 255, 255, 255}; color(w + "client.color", sd.client);
            sd.text = a == 0 ? RGBA{255, 255, 255, 255} : RGBA{200, 200, 200, 255}; color(w + "label.text.color", sd.text);
            for (int b = 0; b < 3; b++) {
                Btn& bt = sd.btn[b];
                for (int st = 0; st < 4; st++) {
                    // Stock Openbox has one texture per state for all buttons; some forks also allow
                    // per-button ones (window.active.button.close.hover.bg). Ask for the long name:
                    // wildcard patterns such as "*.button.*.bg" match both forms.
                    std::string base = w + "button." + bname[b] + "." + sname[st];
                    bt.bg[st] = texture(base + ".bg");
                    if (!bt.bg[st].set) { if (st) bt.bg[st] = bt.bg[0]; else bt.bg[st].parentRel = true; }
                    bt.img[st] = st ? bt.img[0] : sd.text;
                    color(base + ".image.color", bt.img[st]);
                    std::string x;
                    if (!(platReadFile(dir + bname[b] + fsuffix[st] + ".xbm", x) && parseXbm(x, bt.mask[st])) && st) bt.mask[st] = bt.mask[0];
                    if (b == 1 && !(platReadFile(dir + std::string("max_toggled") + fsuffix[st] + ".xbm", x) && parseXbm(x, bt.maskT[st])))
                        bt.maskT[st] = st ? bt.maskT[0] : bt.mask[0];
                }
            }
        }
        return true;
    }

    // v[]: 0 zoom, 1 title height (logical), 2 button size, 3 label height, 4 label x, 5 label right, 6 handle shown
    void geometry(const FrameIn& in, FrameOut& o, LFrame& lf) const {
        int k = zoomFor(in.dpi);
        FontSpec f; f.bold = true; f.tiny = in.tool;
        int fontH = (platTextHeight(f, in.dpi) + k - 1) / k;
        int labelH = fontH + 2 * std::max(side[0].label.margin(), side[1].label.margin());
        labelH += labelH % 2;
        int titleH = labelH + pady * 2, bsz = labelH - 2;
        bool handle = handleH > 0 && in.resizable && !in.maximized;
        int b = in.maximized ? 0 : bw;
        int left = b + (in.maximized ? 0 : cbx), right = left;
        int top = b + titleH + sepW + cby, bottom = in.maximized ? 0 : cby + (handle ? handleH + bw : 0) + bw;
        int need = (in.nativeTitleH + k - 1) / k;
        // cover the native caption; when maximized match it exactly so nothing sticks out above the screen
        if (top < need || in.maximized) { titleH = std::max(titleH + need - top, 4); top = need; }
        if (!in.maximized) { // keep the native border covered
            int nl = (in.inner.l - in.nativeVis.l + k - 1) / k, nr = (in.nativeVis.r - in.inner.r + k - 1) / k, nb = (in.nativeVis.b - in.inner.b + k - 1) / k;
            left = std::max(left, nl); right = std::max(right, nr); bottom = std::max(bottom, nb);
        }
        lf.fromBorders(in.inner, k, left, right, top, bottom);
        o.outer = lf.outer;
        o.v[0] = k; o.v[1] = titleH; o.v[2] = bsz; o.v[3] = labelH; o.v[6] = handle;
    }
    void layout(const FrameIn& in, FrameOut& o) override {
        LFrame lf;
        geometry(in, o, lf);
        int b = in.maximized ? 0 : bw, titleH = o.v[1], bsz = o.v[2], labelH = o.v[3];
        int y = b + (titleH - labelH) / 2, bwid = bsz + padx + 1;
        int x0 = b, x1 = lf.W - b; // title strip
        int lx = x0 + padx + 1, rx = x1;
        IRect icon, bmin, bmax, bclose;
        if (in.hasIcon) { icon = IRect{lx, y, lx + bsz + 2, y + bsz + 2}; lx += bwid + 2; }
        if (in.hasClose) { rx -= bwid; bclose = IRect{rx, y + 1, rx + bsz, y + 1 + bsz}; }
        if (in.hasMinMax) {
            rx -= bwid; bmax = IRect{rx, y + 1, rx + bsz, y + 1 + bsz};
            rx -= bwid; bmin = IRect{rx, y + 1, rx + bsz, y + 1 + bsz};
        }
        o.v[4] = lx; o.v[5] = std::max(lx, rx - (padx + 1));
        o.rIcon = lf.devL(icon); o.rMin = lf.devR(bmin); o.rMax = lf.devR(bmax); o.rClose = lf.devR(bclose);
        // (WS_EX_LAYOUTRTL is not mirrored for Openbox themes)
    }
    void draw(const Surface& s, const FrameIn& in, const FrameOut& o) override {
        LFrame lf;
        FrameOut tmp = o;
        geometry(in, tmp, lf);
        const Side& sd = side[in.active ? 0 : 1];
        int k = lf.k, b = in.maximized ? 0 : bw, titleH = o.v[1], bsz = o.v[2], labelH = o.v[3];
        bool handle = o.v[6] != 0;
        FontSpec f; f.bold = true; f.tiny = in.tool;
        auto toL = [&](const IRect& d, bool right) { // device button rect back to logical
            int x = right ? lf.W - (lf.outer.r - d.l) / k : (d.l - lf.outer.l) / k, y = (d.t - lf.outer.t) / k;
            return IRect{x, y, x + d.w() / k, y + d.h() / k};
        };
        renderStrips(s, lf, in, [&](StripCtx& c) {
            const Surface& ls = c.ls;
            fill(ls, IRect{0, 0, lf.W, lf.H}, sd.border);
            IRect title{b, b, lf.W - b, b + titleH};
            int clientB = lf.H - (in.maximized ? 0 : bw) - (handle ? handleH + bw : 0);
            fill(ls, IRect{b, title.b, lf.W - b, title.b + sepW}, sd.separator);
            fill(ls, IRect{b, title.b + sepW, lf.W - b, clientB}, sd.client);
            sd.title.draw(ls, title);
            if (handle) {
                IRect h{bw, lf.H - bw - handleH, lf.W - bw, lf.H - bw};
                int gw = std::min(25, h.w() / 2);
                sd.handle.draw(ls, IRect{h.l + gw + bw, h.t, h.r - gw - bw, h.b});
                sd.grip.draw(ls, IRect{h.l, h.t, h.l + gw, h.b}); sd.grip.draw(ls, IRect{h.r - gw, h.t, h.r, h.b});
            }
            IRect label{o.v[4], b + (titleH - labelH) / 2, o.v[5], b + (titleH - labelH) / 2 + labelH};
            if (label.r > label.l) sd.label.draw(ls, label);
            struct B { int part, idx; IRect dev; bool en; };
            for (const B& bt : {B{P_MIN, 0, o.rMin, in.minEn}, B{P_MAX, 1, o.rMax, in.maxEn}, B{P_CLOSE, 2, o.rClose, in.closeEn}}) {
                if (bt.dev.empty()) continue;
                IRect r = toL(bt.dev, true);
                r.r = r.l + bsz; r.b = r.t + bsz;
                bool hot = bt.en && in.hover == bt.part, down = hot && in.pressed == bt.part;
                int st = !bt.en ? 3 : down ? 2 : hot ? 1 : 0;
                const Btn& bn = sd.btn[bt.idx];
                bn.bg[st].draw(ls, r);
                const Bitmask& m = bt.idx == 1 && in.maximized ? bn.maskT[st] : bn.mask[st];
                if (m.ok()) {
                    int mx = r.l + (bsz - m.w) / 2, my = r.t + (bsz - m.h) / 2;
                    uint32_t pm = premul(bn.img[st]);
                    Surface bs = ls.clipped(r);
                    for (int yy = 0; yy < m.h; yy++)
                        for (int xx = 0; xx < m.w; xx++)
                            if (m.bits[(size_t)yy * m.w + xx]) fill(bs, IRect{mx + xx, my + yy, mx + xx + 1, my + yy + 1}, pm);
                } else drawGlyph(ls, bt.part, r, bn.img[st], 1.0, in.maximized);
            }
            if (c.bottomPart || c.oy >= lf.top) return;
            if (!o.rIcon.empty() && !c.rightHalf) { Deferred d; d.kind = 1; d.box = o.rIcon; c.deferred->push_back(d); }
            int m = sd.label.margin();
            IRect tb{lf.lx(label.l + m), lf.ty(label.t), lf.lx(label.r - m), lf.ty(label.b)};
            int tw = std::min(platTextWidth(in.title, f, in.dpi), tb.w());
            if (tw > 0) {
                Deferred d; d.kind = 0; d.font = f; d.color = sd.text; d.hasClip = true; d.clip = tb;
                int tx = justify == 1 ? tb.l + (tb.w() - tw) / 2 : justify == 2 ? tb.r - tw : tb.l;
                d.box = IRect{tx, tb.t, tx + tw, tb.b};
                c.deferred->push_back(d);
            }
        }, [](StripCtx&) {});
    }
};

#include "fxgpu.h"
#include "fxmetacity.h"
#include "fxmsstyles.h"
#include "fxluna.h"

// ================================================================= loader ===

// Read "Key=value" from a freedesktop .theme/.ini file.
static inline std::string iniValue(const std::string& text, const std::string& key) {
    for (std::string line : splitLines(text)) {
        line = trim(line);
        if (line.compare(0, key.size() + 1, key + "=") == 0) return trim(line.substr(key.size() + 1));
    }
    return std::string();
}

// Load the window-border theme in `dir`. `prefer` may name an engine ("xfwm4", "metacity", "openbox",
// "flat"); otherwise the first one the theme provides is used, in that order. Returns null with `err`
// set when nothing usable is found.
static inline std::unique_ptr<Engine> loadThemeEngine(std::string dir, const std::string& prefer, std::string& err, int depth = 0) {
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    if (dir.empty()) return std::unique_ptr<Engine>(new FlatEngine());
    // A Windows visual style: either the .msstyles file itself or a folder holding aero.msstyles.
    std::string mss = dir.size() > 9 && lower(dir.substr(dir.size() - 9)) == ".msstyles" ? dir : dir + "/aero.msstyles";
    if (platIsFile(mss) && (prefer.empty() || prefer == "msstyles" || mss == dir)) {
        std::unique_ptr<MsStylesEngine> m(new MsStylesEngine());
        std::string merr;
        if (m->load(mss, merr)) return m;
        // not a Vista-or-later style: try it as a Windows XP style (Luna, Royale, ...)
        std::unique_ptr<LunaEngine> xp(new LunaEngine());
        std::string xerr;
        if (xp->load(mss, xerr)) return xp;
        if (mss == dir || prefer == "msstyles") {
            err = baseName(mss) + ": " + (merr.compare(0, 7, "no CMAP") == 0 ? xerr : merr);
            return nullptr;
        }
    }
    if (!platIsDir(dir)) { err = "Theme directory not found:\n" + dir; return nullptr; }
    // pointed straight at a sub-folder (xfwm4/, metacity-1/, openbox-3/)? use its parent
    std::string leaf = lower(baseName(dir));
    if (leaf.compare(0, 5, "xfwm4") == 0 || leaf == "metacity-1" || leaf == "openbox-3") dir = dirName(dir);

    GtkPalette pal;
    pal.load(dir);
    std::string tried;
    auto want = [&](const char* e) { return prefer.empty() || prefer == e; };
    if (want("xfwm4")) {
        std::unique_ptr<XfwmEngine> x(new XfwmEngine());
        for (const char* sub : {"/xfwm4/", "/xfwm4_hidpi/", "/xfwm4-hidpi/", "/xfwm4_xhdpi/", "/xfwm4-xhdpi/"})
            if (platIsDir(dir + sub)) x->loadVariant(dir + sub, pal);
        if (!x->variants.empty()) return x;
    }
    if (want("metacity") && platIsDir(dir + "/metacity-1")) {
        std::unique_ptr<MetacityEngine> m(new MetacityEngine());
        std::string merr;
        if (m->load(dir, pal, merr)) return m;
        tried += "metacity-1: " + merr + "\n";
    }
    if (want("openbox") && platIsDir(dir + "/openbox-3")) {
        std::unique_ptr<ObEngine> ob(new ObEngine());
        if (ob->load(dir)) return ob;
        tried += "openbox-3: no usable themerc\n";
    }
    if (want("flat") && pal.found) {
        std::unique_ptr<FlatEngine> f(new FlatEngine());
        f->fromPalette(pal);
        return f;
    }
    // A metatheme only names other themes; follow it to a sibling directory.
    std::string idx;
    if (depth < 3 && platReadFile(dir + "/index.theme", idx)) {
        std::string missing;
        for (const char* key : {"MetacityTheme", "GtkTheme"}) {
            std::string ref = iniValue(idx, key);
            if (ref.empty() || ref == baseName(dir)) continue;
            std::string sib = dirName(dir) + "/" + ref;
            if (platIsDir(sib)) {
                std::string e2;
                auto e = loadThemeEngine(sib, prefer, e2, depth + 1);
                if (e) return e;
            } else missing += (missing.empty() ? "" : ", ") + ref;
        }
        if (!missing.empty()) {
            err = "\"" + baseName(dir) + "\" is a metatheme that only points at other themes (" + missing +
                  "), and those are not next to it.\nCopy them into the same parent folder, or pass one of them directly.";
            return nullptr;
        }
    }
    err = "No window-border theme found in:\n" + dir + "\n\n" + tried +
          "Looked for xfwm4/, metacity-1/, openbox-3/, and GTK colours in gtk-3.0/gtk.css or gtk-2.0/gtkrc.";
    if (platIsDir(dir + "/cinnamon"))
        err += "\n\nThis folder only holds a Cinnamon desktop (panel/menu) theme, which does not define window borders.";
    return nullptr;
}
