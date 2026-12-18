// fxluna.h - Windows XP visual styles (Luna, Royale, Royale Noir and the like).
// Included from fxthemes.h after fxmsstyles.h.
//
// An XP .msstyles file is a resource-only DLL as well, but much simpler than the Vista kind:
//   TEXTFILE/<SIZE><COLOUR>_INI   the style as an INI text file (UTF-16). One per colour scheme and size.
//   2 (RT_BITMAP)/<DIR>_<NAME>_BMP  every image the INI refers to ("Blue\FrameCaption.bmp" is BLUE_FRAMECAPTION_BMP)
// The window frame is the [Window.*] sections: a caption image, left/right/bottom frame images and one
// image per caption button, all as stacks of states cut into nine pieces. XP has no glass: it is all
// drawn here in software.
#pragma once

// Name of the colour scheme to use when a file holds several ("homestead", "metallic"); empty = the first.
inline std::string g_styleVariant;

struct LunaEngine : Engine {
    std::map<std::string, std::map<std::string, std::string>> ini;
    PeResources pe;
    std::string variant;

    // A stack of states cut out of one image, with its nine-slice margins and placement.
    struct Art {
        Image img; int count = 1; bool horiz = false;
        int ml = 0, mr = 0, mt = 0, mb = 0, offx = 0, offy = 0; bool ok = false, hasOffset = false;
        std::map<int, Image> cache;
        int fw() const { return ok ? (horiz ? img.w / std::max(count, 1) : img.w) : 0; }
        int fh() const { return ok ? (horiz ? img.h : img.h / std::max(count, 1)) : 0; }
        const Image& state(int i) {
            i = std::clamp(i, 0, std::max(count, 1) - 1);
            auto it = cache.find(i);
            if (it != cache.end()) return it->second;
            Image& o = cache[i];
            int w = fw(), h = fh();
            if (w <= 0 || h <= 0) return o;
            o.alloc(w, h);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    o.px[(size_t)y * w + x] = img.px[(size_t)(horiz ? y : y + i * h) * img.w + (horiz ? x + i * w : x)];
            return o;
        }
    };
    Art caption, maxCaption, smallCaption, frameL, frameR, frameB, smallL, smallR, smallB;
    Art bClose, bMax, bRestore, bMin, bSmallClose, bSys;
    std::vector<Art> gClose, gMax, gRestore, gMin, gSmall; // glyph images, small to large
    RGBA textActive{255, 255, 255, 255}, textInactive{216, 228, 248, 255}, shadowCol{10, 24, 131, 255};
    int shadowX = 1, shadowY = 1;
    std::wstring fontFace = L"Trebuchet MS", smallFace = L"Tahoma";
    double fontPt = 10, smallPt = 8; bool fontBold = true, smallBold = true;

    const char* kind() const override { return "luna"; }

    // ---- INI helpers
    std::string get(const std::string& sect, const std::string& key) const {
        auto s = ini.find(lower(sect));
        if (s == ini.end()) return std::string();
        auto k = s->second.find(lower(key));
        return k == s->second.end() ? std::string() : k->second;
    }
    static std::vector<int> ints(const std::string& v) {
        std::vector<int> r;
        const char* p = v.c_str();
        while (*p) {
            while (*p && !(isdigit((unsigned char)*p) || *p == '-')) p++;
            if (!*p) break;
            char* e; long n = strtol(p, &e, 10);
            if (e == p) break;
            r.push_back((int)n); p = e;
        }
        return r;
    }
    void parseIni(const std::string& raw) {
        std::string t;
        if (raw.size() >= 2 && raw[1] == 0) { // UTF-16LE without a BOM
            for (size_t i = 0; i + 1 < raw.size(); i += 2) { unsigned c = (unsigned char)raw[i] | ((unsigned char)raw[i + 1] << 8); t += (char)(c < 128 ? c : '?'); }
        } else t = raw;
        std::string cur;
        for (std::string line : splitLines(t)) {
            size_t sc = line.find(';');
            if (sc != std::string::npos) line.erase(sc);
            line = trim(line);
            if (line.empty()) continue;
            if (line[0] == '[') { size_t e = line.find(']'); if (e != std::string::npos) cur = lower(trim(line.substr(1, e - 1))); continue; }
            size_t eq = line.find('=');
            if (eq == std::string::npos || cur.empty()) continue;
            ini[cur][lower(trim(line.substr(0, eq)))] = trim(line.substr(eq + 1));
        }
    }

    // ---- bitmaps from the resource section
    static bool decodeDib(const uint8_t* d, size_t n, Image& out, bool& hasAlpha) {
        if (n < 40) return false;
        auto rd32 = [&](size_t o) { uint32_t v; memcpy(&v, d + o, 4); return v; };
        uint32_t hs = rd32(0);
        int w = (int)rd32(4), h = (int)rd32(8), bpp = d[14] | (d[15] << 8);
        uint32_t comp = rd32(16), used = rd32(32);
        if (hs < 40 || w <= 0 || h == 0 || w > 8192 || std::abs(h) > 65536) return false;
        bool topDown = h < 0; h = std::abs(h);
        if (comp != 0 && !(comp == 3 && bpp == 32)) return false;
        size_t pal = hs, nPal = 0;
        if (bpp <= 8) nPal = used ? used : (size_t)1 << bpp;
        size_t pix = pal + nPal * 4 + (comp == 3 && hs == 40 ? 12 : 0);
        size_t stride = (((size_t)w * bpp + 31) / 32) * 4;
        if (pix + stride * h > n) return false;
        out.alloc(w, h); hasAlpha = false;
        bool anyA = false;
        for (int y = 0; y < h; y++) {
            const uint8_t* row = d + pix + stride * (size_t)(topDown ? y : h - 1 - y);
            for (int x = 0; x < w; x++) {
                uint32_t r, g, b, a = 255;
                if (bpp == 32) { b = row[x * 4]; g = row[x * 4 + 1]; r = row[x * 4 + 2]; a = row[x * 4 + 3]; if (a) anyA = true; }
                else if (bpp == 24) { b = row[x * 3]; g = row[x * 3 + 1]; r = row[x * 3 + 2]; }
                else {
                    uint32_t idx = bpp == 8 ? row[x] : bpp == 4 ? (row[x / 2] >> (x & 1 ? 0 : 4)) & 15 : (row[x / 8] >> (7 - (x & 7))) & 1;
                    if (idx >= nPal) idx = 0;
                    const uint8_t* q = d + pal + idx * 4; b = q[0]; g = q[1]; r = q[2];
                }
                out.px[(size_t)y * w + x] = (a << 24) | (r << 16) | (g << 8) | b; // straight alpha for now
            }
        }
        hasAlpha = bpp == 32 && anyA;
        if (bpp == 32 && !anyA) for (uint32_t& p : out.px) p |= 0xff000000u;
        for (uint32_t& p : out.px) { // premultiply
            uint32_t a = p >> 24;
            if (a == 255) continue;
            p = (a << 24) | ((((p >> 16) & 255) * a / 255) << 16) | ((((p >> 8) & 255) * a / 255) << 8) | ((p & 255) * a / 255);
        }
        return true;
    }
    // "Blue\FrameCaption.bmp" -> the bitmap resource BLUE_FRAMECAPTION_BMP. `key`: colour that means transparent (-1 = none).
    bool loadBmp(const std::string& path, int64_t key, Image& out) {
        std::string dir, stem = path;
        size_t sl = stem.find_last_of("\\/");
        if (sl != std::string::npos) { dir = stem.substr(0, sl); stem = stem.substr(sl + 1); }
        size_t dot = stem.rfind('.');
        if (dot != std::string::npos) stem.erase(dot);
        std::string name = upper(dir.empty() ? stem : dir + "_" + stem) + "_BMP";
        for (char& c : name) if (c == '\\' || c == '/') c = '_';
        const uint8_t* p; size_t n;
        if (!pe.findT(2, name.c_str(), p, n)) return false;
        bool alpha = false;
        if (!decodeDib(p, n, out, alpha)) return false;
        if (!alpha && key >= 0)
            for (uint32_t& px : out.px) if ((px & 0xffffff) == (uint32_t)key) px = 0;
        return true;
    }
    static std::string upper(std::string s) { for (char& c : s) c = (char)toupper((unsigned char)c); return s; }

    bool loadArt(const std::string& sect, Art& a, bool forceTransparent = false, const std::string& fileKey = "imagefile") {
        a = Art();
        std::string file = get(sect, fileKey);
        if (file.empty()) return false;
        bool tr = forceTransparent || lower(get(sect, "transparent")) == "true";
        int64_t key = 0xff00ff; // Windows keys out pure magenta in bitmaps without an alpha channel even when the style forgot to say so
        if (tr) {
            std::vector<int> c = ints(get(sect, "transparentcolor"));
            key = c.size() >= 3 ? ((int64_t)c[0] << 16) | (c[1] << 8) | c[2] : (int64_t)0xff00ff;
        }
        if (!loadBmp(file, key, a.img)) return false;
        std::string cnt = get(sect, "imagecount");
        a.count = cnt.empty() ? 1 : std::max(1, atoi(cnt.c_str()));
        a.horiz = lower(get(sect, "imagelayout")).find("horiz") != std::string::npos;
        std::vector<int> m = ints(get(sect, "sizingmargins"));
        if (m.size() >= 4) { a.ml = m[0]; a.mr = m[1]; a.mt = m[2]; a.mb = m[3]; }
        std::vector<int> o = ints(get(sect, "offset"));
        if (o.size() >= 2) { a.offx = o[0]; a.offy = o[1]; a.hasOffset = true; }
        a.ok = true;
        return true;
    }
    // ImageFile1..5: the glyphs of a caption button, in the order the style lists them
    void loadGlyphs(const std::string& sect, std::vector<Art>& out) {
        out.clear();
        int count = std::max(1, atoi(get(sect, "imagecount").c_str()));
        for (int i = 1; i <= 8; i++) {
            Art g;
            if (!loadArt(sect, g, true, "imagefile" + std::to_string(i))) continue;
            g.count = count; g.horiz = false;
            if (g.img.h < g.img.w * count) g.count = std::max(1, g.img.h / std::max(g.img.w, 1)); // not stacked 8 high
            out.push_back(std::move(g));
        }
        std::sort(out.begin(), out.end(), [](const Art& a, const Art& b) { return a.img.w < b.img.w; });
    }
    static void parseFont(const std::string& v, std::wstring& face, double& pt, bool& bold) {
        size_t c1 = v.find(',');
        if (c1 == std::string::npos) return;
        std::string f = trim(v.substr(0, c1));
        face.assign(f.begin(), f.end());
        std::vector<int> n = ints(v.substr(c1 + 1));
        if (!n.empty() && n[0] > 0) pt = n[0];
        bold = lower(v).find("bold") != std::string::npos;
    }
    static RGBA rgbOf(const std::string& v, RGBA def) {
        std::vector<int> c = ints(v);
        return c.size() >= 3 ? RGBA{(uint8_t)c[0], (uint8_t)c[1], (uint8_t)c[2], 255} : def;
    }

    bool load(const std::string& path, std::string& err) {
        if (!pe.open(path)) { err = "not a readable .msstyles (PE resource) file"; return false; }
        std::vector<std::string> names;
        if (!pe.names("TEXTFILE", names)) { err = "no INI text resources: this is not a Windows XP visual style"; return false; }
        std::vector<std::string> cand;
        for (const std::string& n : names) {
            std::string u = upper(n);
            if (u.size() > 4 && u.compare(u.size() - 4, 4, "_INI") == 0 && u.compare(0, 6, "NORMAL") == 0) cand.push_back(n);
        }
        if (cand.empty()) for (const std::string& n : names) if (upper(n) != "THEMES_INI") cand.push_back(n);
        if (cand.empty()) { err = "the style has no colour scheme"; return false; }
        std::string pick = cand[0];
        if (!g_styleVariant.empty())
            for (const std::string& n : cand) if (upper(n).find(upper(g_styleVariant)) != std::string::npos) { pick = n; break; }
        const uint8_t* p; size_t n;
        if (!pe.find("TEXTFILE", pick.c_str(), 0, p, n)) { err = "could not read the style's INI"; return false; }
        parseIni(std::string((const char*)p, n));
        variant = pick;
        if (!loadArt("window.caption", caption) || !loadArt("window.frameleft", frameL) || !loadArt("window.framebottom", frameB)) {
            err = "the style's Window frame images are missing"; return false;
        }
        loadArt("window.frameright", frameR);
        if (!frameR.ok) frameR = frameL;
        loadArt("window.maxcaption", maxCaption);
        loadArt("window.smallcaption", smallCaption);
        loadArt("window.smallframeleft", smallL); loadArt("window.smallframeright", smallR); loadArt("window.smallframebottom", smallB);
        loadArt("window.closebutton", bClose); loadArt("window.maxbutton", bMax); loadArt("window.restorebutton", bRestore);
        loadArt("window.minbutton", bMin); loadArt("window.smallclosebutton", bSmallClose);
        loadArt("window.sysbutton", bSys); // only an offset
        loadGlyphs("window.closebutton", gClose); loadGlyphs("window.maxbutton", gMax);
        loadGlyphs("window.restorebutton", gRestore); loadGlyphs("window.minbutton", gMin);
        loadGlyphs("window.smallclosebutton", gSmall);
        if (gSmall.empty()) gSmall = gClose;
        if (!bClose.ok || !bMax.ok || !bMin.ok) { err = "the style's caption button images are missing"; return false; }
        if (!bRestore.ok) { bRestore = bMax; gRestore = gMax; }
        textActive = rgbOf(get("sysmetrics", "captiontext"), textActive);
        textInactive = rgbOf(get("sysmetrics", "inactivecaptiontext"), textInactive);
        shadowCol = rgbOf(get("window", "textshadowcolor"), shadowCol);
        std::vector<int> so = ints(get("window", "textshadowoffset"));
        if (so.size() >= 2) { shadowX = so[0]; shadowY = so[1]; }
        parseFont(get("sysmetrics", "captionfont"), fontFace, fontPt, fontBold);
        parseFont(get("sysmetrics", "smallcaptionfont"), smallFace, smallPt, smallBold);
        return true;
    }

    static int S(int v, double s) { return (int)std::lround(v * s); }
    Art& capFor(const FrameIn& in) {
        if (in.maximized && maxCaption.ok) return maxCaption;
        if (in.tool && smallCaption.ok) return smallCaption;
        return caption;
    }

    void layout(const FrameIn& in, FrameOut& o) override {
        const double s = in.dpi / 96.0;
        const bool small = in.tool && smallCaption.ok;
        Art& fl = small && smallL.ok ? smallL : frameL;
        Art& fr = small && smallR.ok ? smallR : frameR;
        Art& fb = small && smallB.ok ? smallB : frameB;
        int bl = S(fl.fw(), s), br = S(fr.fw(), s), bb = S(fb.fh(), s);
        coverNative(in, bl, br, bb);
        Art& cap = capFor(in);
        int titleH = in.nativeTitleH > 0 ? in.nativeTitleH : S(cap.fh(), s);
        int top = in.inner.t - titleH;
        o.outer = IRect{in.inner.l - bl, top, in.inner.r + br, in.inner.b + bb};
        o.v[2] = bl;
        auto place = [&](const Art& a, int fallbackOffX) {
            int w = S(a.fw(), s), h = S(a.fh(), s);
            int ox = a.hasOffset ? a.offx : fallbackOffX;
            int x = o.outer.r + S(ox, s) - (in.maximized ? S(2, s) : 0);
            int y = top + (a.hasOffset ? S(a.offy, s) : S(5, s));
            if (in.maximized) y = top + std::max(0, (titleH - h) / 2);
            return IRect{x, y, x + w, y + h};
        };
        if (in.hasClose) o.rClose = place(in.tool && bSmallClose.ok ? bSmallClose : bClose, -25);
        if (in.hasMinMax && !in.tool) {
            o.rMax = place(in.maximized ? bRestore : bMax, -49);
            o.rMin = place(bMin, -73);
        }
        int lx = o.outer.l + (in.maximized ? S(2, s) : S(4, s));
        if (in.hasIcon) {
            int isz = std::min(S(16, s), std::max(titleH - 4, 4));
            int x = o.outer.l + (in.maximized ? S(2, s) : bSys.hasOffset ? S(bSys.offx, s) : S(6, s));
            int y = top + (in.maximized ? 0 : S(4, s)) + (titleH - (in.maximized ? 0 : S(4, s)) - isz) / 2;
            o.rIcon = IRect{x, y, x + isz, y + isz};
            lx = x + isz + S(4, s);
        }
        int right = o.rMin.empty() ? (o.rClose.empty() ? o.outer.r - S(4, s) : o.rClose.l) : o.rMin.l;
        o.v[0] = lx; o.v[1] = std::max(right - S(4, s), lx);
    }

    // The glyph for a button of width `bw` (image pixels): the largest that fits comfortably.
    static Art* pickGlyph(std::vector<Art>& v, int bw) {
        Art* best = nullptr;
        for (Art& g : v) if (g.fw() * 100 <= bw * 66 || !best) best = &g;
        return best;
    }

    void drawButton(const Surface& cv, Art& face, std::vector<Art>& glyphs, IRect r, bool enabled, bool hot, bool down, bool active, double s, bool nearest) {
        if (r.empty() || !face.ok) return;
        int st = !enabled ? 3 : down ? 2 : hot ? 1 : active ? 0 : 4;
        drawNine(cv, face.state(st), r, face.ml, face.mr, face.mt, face.mb, s, 255, nearest);
        if (Art* g = pickGlyph(glyphs, face.fw())) {
            const Image& gi = g->state(st);
            if (gi.ok()) {
                int gw = S(gi.w, s), gh = S(gi.h, s);
                int x = r.l + (r.w() - gw) / 2, y = r.t + (r.h() - gh) / 2;
                drawSub(cv, gi, IRect{0, 0, gi.w, gi.h}, IRect{x, y, x + gw, y + gh}, 255, nearest);
            }
        }
    }

    void draw(const Surface& s0, const FrameIn& in, const FrameOut& o) override {
        const double s = in.dpi / 96.0;
        const bool nearest = s >= 1.99;
        const int st = in.active ? 0 : 1;
        const IRect ou = o.outer, inn = in.inner;
        const Surface cv = s0.clipped(ou);
        const bool small = in.tool && smallCaption.ok;
        Art& cap = capFor(in);
        // caption
        IRect cr{ou.l, ou.t, ou.r, inn.t};
        drawNine(cv, cap.state(st), cr, cap.ml, cap.mr, cap.mt, cap.mb, s, 255, nearest);
        // frame
        if (!in.maximized) {
            Art& fl = small && smallL.ok ? smallL : frameL;
            Art& fr = small && smallR.ok ? smallR : frameR;
            Art& fb = small && smallB.ok ? smallB : frameB;
            drawNine(cv, fl.state(st), IRect{ou.l, inn.t, inn.l, inn.b}, fl.ml, fl.mr, fl.mt, fl.mb, s, 255, nearest);
            drawNine(cv, fr.state(st), IRect{inn.r, inn.t, ou.r, inn.b}, fr.ml, fr.mr, fr.mt, fr.mb, s, 255, nearest);
            drawNine(cv, fb.state(st), IRect{ou.l, inn.b, ou.r, ou.b}, fb.ml, fb.mr, fb.mt, fb.mb, s, 255, nearest);
        }
        // buttons
        auto hotOf = [&](int part) { return in.hover == part; };
        auto downOf = [&](int part) { return in.hover == part && in.pressed == part; };
        if (!o.rClose.empty()) drawButton(cv, in.tool && bSmallClose.ok ? bSmallClose : bClose, in.tool ? gSmall : gClose, o.rClose, in.closeEn, in.closeEn && hotOf(P_CLOSE), in.closeEn && downOf(P_CLOSE), in.active, s, nearest);
        if (!o.rMax.empty()) drawButton(cv, in.maximized ? bRestore : bMax, in.maximized ? gRestore : gMax, o.rMax, in.maxEn, in.maxEn && hotOf(P_MAX), in.maxEn && downOf(P_MAX), in.active, s, nearest);
        if (!o.rMin.empty()) drawButton(cv, bMin, gMin, o.rMin, in.minEn, in.minEn && hotOf(P_MIN), in.minEn && downOf(P_MIN), in.active, s, nearest);
        // icon and title
        if (!o.rIcon.empty() && in.icon) platDrawIcon(const_cast<Surface&>(cv), in.icon, o.rIcon, 255);
        FontSpec f; f.tiny = in.tool;
        f.face = in.tool ? smallFace.c_str() : fontFace.c_str(); f.points = in.tool ? smallPt : fontPt; f.bold = in.tool ? smallBold : fontBold;
        int avail = std::max(o.v[1] - o.v[0], 0), tw = std::min(platTextWidth(in.title, f, in.dpi), avail);
        if (tw > 0) {
            int th = platTextHeight(f, in.dpi);
            int topB = in.maximized ? 0 : S(4, s);
            int ty = ou.t + topB + (inn.t - ou.t - topB - th) / 2;
            IRect tb{o.v[0], ty, o.v[0] + tw, ty + th};
            Surface cs = cv.clipped(IRect{o.v[0], ou.t, o.v[1], inn.t});
            if (in.active) { // the title's drop shadow, drawn only on the active window
                IRect sb{tb.l + S(shadowX, s), tb.t + S(shadowY, s), tb.r + S(shadowX, s), tb.b + S(shadowY, s)};
                platDrawText(cs, in.title, f, in.dpi, sb, shadowCol, in.rtlReading);
            }
            platDrawText(cs, in.title, f, in.dpi, tb, in.active ? textActive : textInactive, in.rtlReading);
        }
    }
};
