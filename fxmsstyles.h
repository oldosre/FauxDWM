// fxmsstyles.h - Windows visual style (.msstyles) engine: draws the Aero glass
// frame from the DWMWindow class of a Vista-layout aero.msstyles.
// Included from fxthemes.h.
//
// A .msstyles file is a resource-only DLL. The pieces used here:
//   CMAP              class names (UTF-16, NUL separated); the index is the class id
//   VARIANT/NORMAL    property records: 32-byte header {name, type, class, part,
//                     state, short, reserved, size} + data, padded to 8 bytes
//   STREAM/<id>       one PNG atlas holding every DWMWindow image; each part
//                     has an ATLASRECT, its states are stacked vertically, and
//                     every image carries a 1-pixel replicated border
// The glass itself (blur + tint) was produced live by the compositor and is
// not in the file; here it is a translucent tint in the desktop accent colour.
#pragma once

// ------------------------------------------------- PE resource directory ---

struct PeResources {
    std::string data;
    size_t rsrcOff = 0, rsrcRva = 0;
    struct Sec { uint32_t va, vsize, raw, rawSize; };
    std::vector<Sec> secs;
    uint32_t u32(size_t o) const { uint32_t v = 0; if (o + 4 <= data.size()) memcpy(&v, data.data() + o, 4); return v; }
    uint16_t u16(size_t o) const { uint16_t v = 0; if (o + 2 <= data.size()) memcpy(&v, data.data() + o, 2); return v; }
    bool rvaToOff(uint32_t rva, size_t& off) const {
        for (const Sec& s : secs)
            if (rva >= s.va && rva < s.va + std::max(s.vsize, s.rawSize)) { off = (size_t)s.raw + (rva - s.va); return off < data.size(); }
        return false;
    }
    bool open(const std::string& path) {
        if (!platReadFile(path, data) || data.size() < 0x100 || data.compare(0, 2, "MZ") != 0) return false;
        size_t pe = u32(0x3c);
        if (pe + 24 > data.size() || data.compare(pe, 4, std::string("PE\0\0", 4)) != 0) return false;
        int nsec = u16(pe + 6), optSize = u16(pe + 20);
        size_t opt = pe + 24;
        uint16_t magic = u16(opt);
        size_t dirs = opt + (magic == 0x20b ? 112 : 96);
        uint32_t rva = u32(dirs + 2 * 8);
        size_t sec = opt + optSize;
        for (int i = 0; i < nsec; i++, sec += 40) secs.push_back(Sec{u32(sec + 12), u32(sec + 8), u32(sec + 20), u32(sec + 16)});
        rsrcRva = rva;
        return rva && rvaToOff(rva, rsrcOff);
    }
    // One directory level: find the entry named `str` (case-insensitive ASCII) or, if str is null, with id `id`
    // (id < 0: take the first entry). Returns the entry's OffsetToData field.
    bool entry(size_t dir, const char* str, int id, uint32_t& out) const {
        int named = u16(dir + 12), ids = u16(dir + 14);
        for (int i = 0; i < named + ids; i++) {
            size_t e = dir + 16 + (size_t)i * 8;
            uint32_t name = u32(e);
            bool hit = false;
            if (!str && id < 0) hit = true;
            else if (name & 0x80000000u) {
                if (str) {
                    size_t so = rsrcOff + (name & 0x7fffffff);
                    size_t len = u16(so), want = strlen(str);
                    hit = len == want;
                    for (size_t k = 0; hit && k < len; k++) hit = toupper(u16(so + 2 + k * 2) & 0xff) == toupper((unsigned char)str[k]) && u16(so + 2 + k * 2) < 128;
                }
            } else hit = !str && (int)name == id;
            if (hit) { out = u32(e + 4); return true; }
        }
        return false;
    }
    // The names of the entries under a named resource type (e.g. "TEXTFILE").
    bool names(const char* type, std::vector<std::string>& out) const {
        uint32_t a;
        if (!entry(rsrcOff, type, 0, a) || !(a & 0x80000000u)) return false;
        size_t dir = rsrcOff + (a & 0x7fffffff);
        int named = u16(dir + 12);
        for (int i = 0; i < named; i++) {
            uint32_t name = u32(dir + 16 + (size_t)i * 8);
            if (!(name & 0x80000000u)) continue;
            size_t so = rsrcOff + (name & 0x7fffffff), len = u16(so);
            std::string n;
            for (size_t k = 0; k < len; k++) n += (char)u16(so + 2 + k * 2);
            out.push_back(n);
        }
        return !out.empty();
    }
    // Same as find(), for a numeric resource type (2 = RT_BITMAP).
    bool findT(int typeId, const char* nameStr, const uint8_t*& p, size_t& n) const {
        uint32_t a, b, c;
        if (!entry(rsrcOff, nullptr, typeId, a) || !(a & 0x80000000u)) return false;
        if (!entry(rsrcOff + (a & 0x7fffffff), nameStr, 0, b) || !(b & 0x80000000u)) return false;
        if (!entry(rsrcOff + (b & 0x7fffffff), nullptr, -1, c) || (c & 0x80000000u)) return false;
        size_t de = rsrcOff + c, off;
        uint32_t rva = u32(de), size = u32(de + 4);
        if (!rvaToOff(rva, off) || off + size > data.size()) return false;
        p = (const uint8_t*)data.data() + off; n = size;
        return true;
    }
    bool find(const char* type, const char* nameStr, int nameId, const uint8_t*& p, size_t& n) const {
        uint32_t a, b, c;
        if (!entry(rsrcOff, type, 0, a) || !(a & 0x80000000u)) return false;
        if (!entry(rsrcOff + (a & 0x7fffffff), nameStr, nameId, b) || !(b & 0x80000000u)) return false;
        if (!entry(rsrcOff + (b & 0x7fffffff), nullptr, -1, c) || (c & 0x80000000u)) return false;
        size_t de = rsrcOff + c, off;
        uint32_t rva = u32(de), size = u32(de + 4);
        if (!rvaToOff(rva, off) || off + size > data.size()) return false;
        p = (const uint8_t*)data.data() + off; n = size;
        return true;
    }
};

// ---------------------------------------------------------------- engine ---

struct MsStylesEngine : Engine {
    // DWMWindow part numbers in the Vista aero.msstyles atlas
    enum { PT_FRAME_BOTTOM = 36, PT_EDGE_LEFT = 37, PT_FRAME_TOP = 39, PT_STRIPES = 40,
           PT_MIN = 3, PT_MAX = 5, PT_CLOSE = 7, PT_CLOSE_ALONE = 9, PT_GLOW_CLOSE = 11, PT_GLOW_BUTTON = 16,
           PT_GLYPH_CLOSE = 12, PT_GLYPH_HELP = 17, PT_GLYPH_MAX = 21, PT_GLYPH_MIN = 25, PT_GLYPH_RESTORE = 29,
           PT_MAXPART = 96 };
    // Parts that sit at different numbers in different Windows generations (set in load()).
    int ptTextGlow = 56, ptSmallClose = 46, ptSmallGlow = 48, ptGlyphSmallClose = 49;
    bool flat = false;      // Windows 8/10/11: a flat solid frame; the art only supplies the caption buttons
    const char* gen = "Vista";
    struct PartDef { IRect rc; int count = 1; int ml = 0, mr = 0, mt = 0, mb = 0; bool ok = false; };
    PartDef parts[PT_MAXPART];
    Image atlas;
    std::map<int, Image> cache;       // part*16 + state -> image with the padding stripped
    std::map<int, std::vector<int>> insets; // corner profiles per scale
    RGBA glassCol[2], edge[2]; // frame glass tint, active / inactive
    bool blurBacked = false; // the host put a real blurred backdrop behind the frame
    bool aeroArt = false;    // the frame art is rounded and translucent: Aero, not a flat theme

    const char* kind() const override { return "msstyles"; }
    void setBlurBacked(bool on) override { blurBacked = on; }
    bool wantsGlassBackdrop() const override { return aeroArt; }

    bool load(const std::string& path, std::string& err) {
        PeResources pe;
        if (!pe.open(path)) { err = "not a readable .msstyles (PE resource) file"; return false; }
        const uint8_t *cm, *var; size_t cmN, varN;
        if (!pe.find("CMAP", "CMAP", 0, cm, cmN) || !pe.find("VARIANT", "NORMAL", 0, var, varN)) {
            err = "no CMAP / VARIANT resources: this is not a Vista-or-later visual style"; return false;
        }
        int dwmClass = -1, idx = 0;
        std::string cur;
        for (size_t i = 0; i + 1 < cmN; i += 2) {
            unsigned ch = cm[i] | (cm[i + 1] << 8);
            if (ch) { cur += (char)(ch < 128 ? ch : '?'); continue; }
            if (cur.empty()) continue;
            if (cur == "DWMWindow") dwmClass = idx;
            idx++; cur.clear();
        }
        if (dwmClass < 0) { err = "the style has no DWMWindow class (no Aero glass frame)"; return false; }
        int atlasId = -1;
        for (size_t o = 0; o + 32 <= varN;) {
            int32_t h[8];
            memcpy(h, var + o, 32);
            size_t size = (size_t)std::max(h[7], 0);
            const uint8_t* d = var + o + 32;
            if (o + 32 + size > varN) break;
            if (h[2] == dwmClass) {
                int part = h[3];
                int32_t v[4] = {0, 0, 0, 0};
                memcpy(v, d, std::min<size_t>(size, 16));
                if (part == 0 && h[5] > 0) atlasId = h[5];
                if (part > 0 && part < PT_MAXPART && h[4] == 0) {
                    PartDef& p = parts[part];
                    if (h[0] == 8002 && size >= 16) { p.rc = IRect{v[0], v[1], v[2], v[3]}; p.ok = true; } // ATLASRECT
                    else if (h[0] == 2401 && size >= 4) p.count = std::clamp((int)v[0], 1, 16);           // IMAGECOUNT
                    else if (h[0] == 3601 && size >= 16) { p.ml = v[0]; p.mr = v[1]; p.mt = v[2]; p.mb = v[3]; } // SIZINGMARGINS
                }
            }
            o += 32 + size; o = (o + 7) & ~(size_t)7;
        }
        const uint8_t* png; size_t pngN;
        if (!(atlasId > 0 && pe.find("STREAM", nullptr, atlasId, png, pngN)) && !pe.find("STREAM", nullptr, -1, png, pngN)) {
            err = "no image atlas (STREAM resource) for the glass frame"; return false;
        }
        if (!platDecodeImage(png, pngN, atlas)) { err = "could not decode the frame image atlas"; return false; }
        // Which generation of style is this? The glass styles (Vista, 7) have the big reflection-stripes image;
        // Windows 8/10/11 have none and draw a flat, solid frame (the colour comes from the system, not the file).
        flat = !(parts[PT_STRIPES].ok && parts[PT_STRIPES].rc.w() > 400);
        if (flat) {
            gen = "Windows 8/10/11 (flat)";
            for (int need : {PT_MIN, PT_MAX, PT_CLOSE})
                if (!parts[need].ok || parts[need].rc.r > atlas.w || parts[need].rc.b > atlas.h) {
                    err = "the DWMWindow parts are not laid out like any known Windows style (caption button part " + std::to_string(need) + " missing)";
                    return false;
                }
            for (int fam = 0; fam < 5; fam++)
                if (!parts[flatGlyph(fam, false)].ok && !parts[flatGlyph(fam, true)].ok) { err = "the style has no caption button glyphs"; return false; }
            return true;
        }
        if (!(parts[42].ok && parts[42].rc.w() == 228)) { // Windows 7 / 8 keep Vista's numbers up to 41 and drop one part after that
            gen = "Windows 7";
            ptTextGlow = 55; ptSmallClose = 45; ptSmallGlow = 47; ptGlyphSmallClose = 48;
        }
        for (int need : {PT_FRAME_TOP, PT_FRAME_BOTTOM, PT_EDGE_LEFT, PT_MIN, PT_MAX, PT_CLOSE, PT_GLYPH_CLOSE})
            if (!parts[need].ok || parts[need].rc.r > atlas.w || parts[need].rc.b > atlas.h) {
                err = "the DWMWindow parts are not laid out like Windows Vista's aero.msstyles (part " + std::to_string(need) + " missing)";
                return false;
            }
        RGBA tint{64, 158, 254, 255}; // Vista's default "Frost"-ish blue
        platAccentColor(tint);
        const RGBA white{255, 255, 255, 255};
        glassCol[0] = mix(white, tint, 0.50); glassCol[0].a = 208;
        glassCol[1] = mix(white, tint, 0.22); glassCol[1].a = 176;
        for (int st = 0; st < 2; st++) { // colour of the line around the client area: last pixel of the edge profile
            const Image& e = img(PT_EDGE_LEFT, st);
            edge[st] = RGBA{24, 24, 24, 146};
            if (e.ok()) { uint32_t p = e.px[e.w - 1]; uint32_t a = p >> 24; if (a) edge[st] = RGBA{(uint8_t)(((p >> 16) & 255) * 255 / a), (uint8_t)(((p >> 8) & 255) * 255 / a), (uint8_t)((p & 255) * 255 / a), (uint8_t)a}; }
        }
        // Aero is the look whose frame art rounds its corners and lets the desktop through it. Themes
        // that draw a flat, solid frame (Classic, and most others) ask for no blur and no glass fill.
        for (int n : cornerInset(0, 1.0)) if (n > 0) { aeroArt = true; break; }
        return true;
    }
    // State image `state` of a part, without its 1-pixel padding.
    const Image& img(int part, int state) {
        int key = part * 16 + state;
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
        Image& out = cache[key];
        if (part <= 0 || part >= PT_MAXPART || !parts[part].ok) return out;
        const PartDef& p = parts[part];
        state = std::clamp(state, 0, p.count - 1);
        int each = p.rc.h() / p.count;
        IRect r{p.rc.l + 1, p.rc.t + state * each + 1, p.rc.r - 1, p.rc.t + (state + 1) * each - 1};
        r = isect(r, IRect{0, 0, atlas.w, atlas.h});
        if (r.empty()) return out;
        out.alloc(r.w(), r.h());
        for (int y = 0; y < r.h(); y++) memcpy(&out.px[(size_t)y * out.w], &atlas.px[(size_t)(r.t + y) * atlas.w + r.l], (size_t)out.w * 4);
        return out;
    }

    // Where state `state` of a part lies in the atlas, 1-pixel padding removed (empty if the part is missing).
    IRect atlasRect(int part, int state) const {
        if (part <= 0 || part >= PT_MAXPART || !parts[part].ok) return IRect{};
        const PartDef& p = parts[part];
        state = std::clamp(state, 0, p.count - 1);
        int each = p.rc.h() / p.count;
        IRect r{p.rc.l + 1, p.rc.t + state * each + 1, p.rc.r - 1, p.rc.t + (state + 1) * each - 1};
        r = isect(r, IRect{0, 0, atlas.w, atlas.h});
        return r.empty() ? IRect{} : r;
    }

    static int px(double n, double s) { return std::max(1, (int)std::lround(n * s)); }
    enum { CORNER_W = 8, CORNER_H = 7 }; // corner block of the frame art, in art pixels

    // How far the rounded outline is inset on each row of a corner, at scale s. which: 0 top-left, 1 top-right,
    // 2 bottom-left, 3 bottom-right. Rows run from the outer edge inwards.
    const std::vector<int>& cornerInset(int which, double s) {
        int key = (int)std::lround(s * 100) * 4 + which;
        auto it = insets.find(key);
        if (it != insets.end()) return it->second;
        const Image& art = img(which < 2 ? PT_FRAME_TOP : PT_FRAME_BOTTOM, 0);
        int cw = px(CORNER_W, s), ch = px(CORNER_H, s);
        Image tmp; tmp.alloc(cw, ch);
        bool right = which & 1, bottom = which >= 2;
        IRect src{right ? art.w - CORNER_W : 0, bottom ? art.h - CORNER_H : 0, right ? art.w : CORNER_W, bottom ? art.h : CORNER_H};
        drawSub(surfaceOf(tmp), art, src, IRect{0, 0, cw, ch});
        std::vector<int>& v = insets[key];
        v.assign(ch, 0);
        for (int row = 0; row < ch; row++) {
            int y = bottom ? ch - 1 - row : row, n = 0;
            // The outline of the window is the ridge of strongest alpha on each row: the art also carries a faint,
            // semi-transparent glow outside that ridge, and treating that glow as "inside" left the corners
            // nearly square. The window's edge is where the row first reaches most of its peak alpha.
            uint32_t peak = 0;
            for (int x = 0; x < cw; x++) peak = std::max(peak, tmp.px[(size_t)y * cw + x] >> 24);
            const uint32_t need = std::max<uint32_t>(60, peak * 4 / 5);
            for (; n < cw; n++) {
                int x = right ? cw - 1 - n : n;
                if ((tmp.px[(size_t)y * cw + x] >> 24) >= need) break;
            }
            // A row with no frame art at all lies outside the rounded corner: clip the whole row
            // rather than letting the glass paint a square corner over it.
            v[row] = n >= cw ? cw : n;
        }
        return v;
    }


    // ---- flat (Windows 8/10/11) styles
    // The glyph part for a caption-button family (0 close, 1 help, 2 maximize, 3 minimize, 4 restore); `dark`: the
    // black set drawn on light title bars (the white set otherwise). Four sizes follow each base part.
    int flatGlyph(int fam, bool darkGlyphs) const {
        static const int onLight[5] = {11, 15, 19, 23, 27}, onDark[5] = {64, 68, 72, 76, 80}; // dark glyphs for light bars, light glyphs for dark bars
        return darkGlyphs ? onLight[fam] : onDark[fam];
    }
    static constexpr int PT_FLAT_SMALL_GLYPH_ON_LIGHT = 38, PT_FLAT_SMALL_GLYPH_ON_DARK = 84, PT_FLAT_SMALL_CLOSE = 36;

    void layoutFlat(const FrameIn& in, FrameOut& o) {
        const double s = in.dpi / 96.0;
        const int B = px(1, s);
        int bl = B, br = B, bb = B;
        coverNative(in, bl, br, bb);
        const int titleH = in.nativeTitleH, top = in.inner.t - titleH;
        o.outer = IRect{in.inner.l - bl, top, in.inner.r + br, in.inner.b + bb};
        o.v[2] = B;
        const int bh = std::min(titleH - (in.maximized ? 0 : B), px(32, s)), bw = in.tool ? px(34, s) : px(46, s);
        const int y0 = top + (in.maximized ? 0 : B);
        int x = o.outer.r - (in.maximized ? 0 : br);
        if (in.hasClose) { o.rClose = IRect{x - bw, y0, x, y0 + bh}; x -= bw; }
        if (in.hasMinMax && !in.tool) {
            o.rMax = IRect{x - bw, y0, x, y0 + bh}; x -= bw;
            o.rMin = IRect{x - bw, y0, x, y0 + bh}; x -= bw;
        }
        int lx = o.outer.l + px(12, s);
        if (in.hasIcon) {
            int isz = std::min(px(16, s), std::max(titleH - 4, 4));
            int ix = o.outer.l + px(8, s), iy = top + (titleH - isz) / 2;
            o.rIcon = IRect{ix, iy, ix + isz, iy + isz};
            lx = ix + isz + px(8, s);
        }
        o.v[0] = lx; o.v[1] = std::max(x - px(8, s), lx);
    }

    bool describeFlat(const FrameIn& in, const FrameOut& o, GpuFrame& g) {
        const int st = in.active ? 0 : 1;
        const double s = in.dpi / 96.0;
        const IRect ou = o.outer, inn = in.inner;
        const bool light = platAppsLight();
        g = GpuFrame();
        g.outer = ou; g.hole = inn; g.glass = false; g.scale = (float)s; g.titleH = inn.t - ou.t;
        g.rounded = !in.maximized && platWinBuild() >= 22000; // Windows 11 rounds its windows by 8 px
        RGBA bar = light ? (in.active ? RGBA{243, 243, 243, 255} : RGBA{251, 251, 251, 255}) : (in.active ? RGBA{32, 32, 32, 255} : RGBA{43, 43, 43, 255});
        g.tint[0] = bar.r / 255.0f; g.tint[1] = bar.g / 255.0f; g.tint[2] = bar.b / 255.0f; g.tint[3] = 1.0f;
        auto pm = [](RGBA c, float a255, float* out) { float a = a255 / 255.0f; out[0] = c.r / 255.0f * a; out[1] = c.g / 255.0f * a; out[2] = c.b / 255.0f * a; out[3] = a; };
        auto add = [&](const GpuSprite& sp) { if ((int)g.sprites.size() < GPU_MAX_SPRITES) g.sprites.push_back(sp); };
        const float R = 8.0f;
        if (g.rounded) {
            g.cornerRows = 8;
            for (int c = 0; c < 4; c++)
                for (int i = 0; i < 8; i++) { float y = R - i - 0.5f; g.inset[c][i] = R - std::sqrt(R * R - y * y); }
        }
        // the 1-pixel outline of the window
        g.outlineOn = true;
        if (light) pm(RGBA{0, 0, 0, 255}, in.active ? 96.0f : 56.0f, g.outline); else pm(RGBA{255, 255, 255, 255}, in.active ? 60.0f : 35.0f, g.outline);
        g.outlineRadius = g.rounded ? (float)(R * s) : 0.0f; g.outlineThick = (float)px(1, s);
        g.nPre = 0;

        // caption buttons: the face (state images in the art) and the glyph on it
        const int gi = in.dpi >= 192 ? 3 : in.dpi >= 144 ? 2 : in.dpi >= 120 ? 1 : 0;
        static const int glyphDpi[4] = {96, 120, 144, 192};
        double gs = (double)in.dpi / glyphDpi[gi];
        if (gs < 1.15) gs = 1.0;
        struct B { int part; IRect r; bool en; int face, glyph; };
        std::vector<B> btns;
        auto glyphFor = [&](int fam) { int b = flatGlyph(fam, light); if (!parts[b].ok) b = flatGlyph(fam, !light); return b; };
        auto smallGlyph = [&]() { int b = light ? PT_FLAT_SMALL_GLYPH_ON_LIGHT : PT_FLAT_SMALL_GLYPH_ON_DARK; if (!parts[b].ok) b = light ? PT_FLAT_SMALL_GLYPH_ON_DARK : PT_FLAT_SMALL_GLYPH_ON_LIGHT; return b; };
        if (in.tool) btns.push_back(B{P_CLOSE, o.rClose, in.closeEn, (parts[PT_FLAT_SMALL_CLOSE].ok ? PT_FLAT_SMALL_CLOSE : PT_CLOSE) + st, smallGlyph()});
        else {
            bool alone = !in.hasMinMax;
            btns.push_back(B{P_MIN, o.rMin, in.minEn, PT_MIN + st, glyphFor(3)});
            btns.push_back(B{P_MAX, o.rMax, in.maxEn, PT_MAX + st, glyphFor(in.maximized ? 4 : 2)});
            btns.push_back(B{P_CLOSE, o.rClose, in.closeEn, (alone && parts[PT_CLOSE_ALONE].ok ? PT_CLOSE_ALONE : PT_CLOSE) + st, glyphFor(0)});
        }
        for (const B& b : btns) {
            if (b.r.empty()) continue;
            bool hot = b.en && in.hover == b.part, down = hot && in.pressed == b.part;
            int state = !b.en ? 3 : down ? 2 : hot ? 1 : 0;
            const PartDef& pd = parts[b.face];
            IRect f0 = atlasRect(b.face, state);
            if (!f0.empty())
                add(gpuNine(f0, b.r, std::max(pd.ml - 1, 0), std::max(pd.mr - 1, 0), std::max(pd.mt - 1, 0), std::max(pd.mb - 1, 0), s, ou));
            int gstate = !b.en ? 3 : (!in.active && !hot) ? 3 : state;
            IRect gl = atlasRect(b.glyph + gi, gstate);
            if (!gl.empty()) {
                int gw = (int)std::lround(gl.w() * gs), gh = (int)std::lround(gl.h() * gs);
                int x = b.r.l + (b.r.w() - gw) / 2, y = b.r.t + (b.r.h() - gh) / 2;
                add(gpuStretch(gl, IRect{x, y, x + gw, y + gh}, isect(b.r, ou)));
            }
        }

        // title strip: icon and text
        const IRect strip{ou.l, ou.t, ou.r, inn.t};
        FontSpec f; f.tiny = in.tool;
        int avail = std::max(o.v[1] - o.v[0], 0), tw = std::min(platTextWidth(in.title, f, in.dpi), avail);
        g.tiny = in.tool;
        g.decor = strip; g.iconBox = o.rIcon; g.textClip = IRect{o.v[0], ou.t, o.v[1], inn.t};
        g.hasDecor = !strip.empty();
        RGBA tc = light ? (in.active ? RGBA{0, 0, 0, 255} : RGBA{112, 112, 112, 255}) : (in.active ? RGBA{255, 255, 255, 255} : RGBA{150, 150, 150, 255});
        g.textRGB[0] = tc.r; g.textRGB[1] = tc.g; g.textRGB[2] = tc.b;
        if (tw > 0) {
            int th = platTextHeight(f, in.dpi);
            g.textBox = IRect{o.v[0], ou.t + (g.titleH - th) / 2, o.v[0] + tw, ou.t + (g.titleH - th) / 2 + th};
        }
        if (g.hasDecor) add(gpuStretch(IRect{0, 0, strip.w(), strip.h()}, strip, strip, 1.0f, 1));
        return true;
    }

    // Software version of a flat frame: the shader's CPU reference over the frame's pixels, then the text and icon.
    void drawFlat(const Surface& s0, const FrameIn& in, const FrameOut& o) {
        GpuFrame g;
        describeFlat(in, o, g);
        const IRect ou = o.outer, inn = in.inner;
        const Surface cv = s0.clipped(ou);
        GpuRefEnv e; e.atlas = &atlas; e.decor = nullptr; e.canvasW = s0.clip.w(); e.canvasH = s0.clip.h();
        for (int y = cv.clip.t; y < cv.clip.b; y++)
            for (int x = cv.clip.l; x < cv.clip.r; x++) {
                if (inn.has(x, y)) continue;
                float c[4];
                gpuRefShade(g, e, x + 0.5f, y + 0.5f, c);
                if (c[3] <= 0.0f) continue;
                auto q = [&](float v) { return (uint32_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255); };
                uint32_t a = q(c[3]);
                uint32_t pmv = (a << 24) | (std::min(q(c[0]), a) << 16) | (std::min(q(c[1]), a) << 8) | std::min(q(c[2]), a);
                uint32_t* d = cv.at(x, y);
                *d = over(*d, pmv);
            }
        if (!o.rIcon.empty() && in.icon) platDrawIcon(const_cast<Surface&>(cv), in.icon, o.rIcon, 255);
        if (!g.textBox.empty()) {
            FontSpec f; f.tiny = in.tool;
            Surface cs = cv.clipped(g.textClip);
            platDrawText(cs, in.title, f, in.dpi, g.textBox, RGBA{g.textRGB[0], g.textRGB[1], g.textRGB[2], 255}, in.rtlReading);
        }
    }

    // v[]: 0 text left, 1 text right, 2 border width
    void layout(const FrameIn& in, FrameOut& o) override {
        if (flat) { layoutFlat(in, o); return; }
        double s = in.dpi / 96.0;
        int B = px(8, s), bl = B, br = B, bb = B;
        coverNative(in, bl, br, bb);
        int titleH = in.nativeTitleH, top = in.inner.t - titleH;
        o.outer = IRect{in.inner.l - bl, top, in.inner.r + br, in.inner.b + bb};
        o.v[2] = B;
        int x = o.outer.r - (in.maximized ? px(2, s) : px(6, s)), y0 = in.maximized ? top : top + px(1, s), bh = std::min(px(18, s), titleH);
        if (in.tool) {
            int sz = std::min(px(13, s), titleH - 2), y = top + (in.maximized ? 0 : px(3, s)) + (titleH - (in.maximized ? 0 : px(3, s)) - sz) / 2;
            if (in.hasClose) { o.rClose = IRect{x - sz, y, x, y + sz}; x -= sz; }
        } else {
            if (in.hasClose) { int w = px(44, s); o.rClose = IRect{x - w, y0, x, y0 + bh}; x -= w; }
            if (in.hasMinMax) {
                int w = px(26, s);
                o.rMax = IRect{x - w, y0, x, y0 + bh}; x -= w;
                o.rMin = IRect{x - w, y0, x, y0 + bh}; x -= w;
            }
        }
        int lx = o.outer.l + (in.maximized ? px(2, s) : B);
        if (in.hasIcon) {
            int isz = std::min(px(16, s), std::max(titleH - 4, 4)), band = in.maximized ? 0 : std::min(px(6, s), titleH / 4);
            int y = top + band + (titleH - band - isz) / 2;
            o.rIcon = IRect{lx, y, lx + isz, y + isz};
            lx += isz + px(5, s);
        }
        o.v[0] = lx; o.v[1] = std::max(x - px(10, s), lx);
    }

    // The frame asks the host for real glass behind it; the host answers with setBlurBacked().
    GlassSpec glass(const FrameIn& in, const FrameOut& o) const override {
        GlassSpec gs;
        if (!aeroArt) return gs;
        gs.on = true;
        gs.tint = glassCol[in.active ? 0 : 1];
        gs.radius = in.maximized ? 0 : std::max(1, px(4, in.dpi / 96.0));
        if (gs.radius * 2 > std::min(o.outer.w(), o.outer.h())) gs.radius = std::max(0, std::min(o.outer.w(), o.outer.h()) / 2);
        return gs;
    }

    const Image* gpuAtlas() const override { return atlas.ok() ? &atlas : nullptr; }

    // The same frame as draw() below, described for the GPU compositor instead of rasterised: the shader
    // (fxd3d.h, mirrored by gpuRefShade in fxgpu.h) draws it in one pass together with the window's
    // content, over a blurred copy of whatever lies behind the window. Keep the two in step.
    bool gpuDescribe(const FrameIn& in, const FrameOut& o, GpuFrame& g) override {
        if (flat) return describeFlat(in, o, g);
        if (!aeroArt) return false;
        const int st = in.active ? 0 : 1;
        const double s = in.dpi / 96.0;
        const IRect ou = o.outer, inn = in.inner;
        const int cw = px(CORNER_W, s), ch = px(CORNER_H, s);
        const bool rounded = !in.maximized;
        g = GpuFrame();
        g.outer = ou; g.hole = inn; g.glass = true; g.rounded = rounded; g.scale = (float)s;
        g.titleH = inn.t - ou.t;
        auto pm = [](RGBA c, float a255, float* out) { float a = a255 / 255.0f; out[0] = c.r / 255.0f * a; out[1] = c.g / 255.0f * a; out[2] = c.b / 255.0f * a; out[3] = a; };
        auto add = [&](const GpuSprite& sp) { if ((int)g.sprites.size() < GPU_MAX_SPRITES) g.sprites.push_back(sp); };

        // ---- glass: the blurred backdrop, a tint over it, a soft highlight towards the top, the stripes
        RGBA gc = glassCol[st];
        g.tint[0] = gc.r / 255.0f; g.tint[1] = gc.g / 255.0f; g.tint[2] = gc.b / 255.0f;
        g.tint[3] = in.active ? 0.60f : 0.50f;
        g.hiPeak = (in.active ? 150 : 95) / 255.0f;
        g.reflect = in.active ? 1.0f : 0.45f;
        if (rounded) { // Aero's soft shadow around the window
            g.shadowMargin = (float)px(12, s); g.shadowRadius = (float)px(7, s); g.shadowOffset = (float)px(2, s);
            g.shadowAlpha = in.active ? 0.46f : 0.26f;
        }
        if (!in.active) pm(RGBA{26, 27, 32, 255}, 45, g.veil);
        g.stripes = atlasRect(PT_STRIPES, 0);
        g.stripeAlpha = g.stripes.empty() ? 0.0f : (in.active ? 230 : 110) / 255.0f;

        // ---- the rounded outline, read from the frame art (see cornerInset)
        if (rounded) {
            g.cornerRows = 0;
            for (int w = 0; w < 4; w++) {
                const std::vector<int>& v = cornerInset(w, 1.0);
                g.cornerRows = std::max(g.cornerRows, std::min((int)v.size(), 8));
                for (int i = 0; i < 8; i++) g.inset[w][i] = i < (int)v.size() ? (float)v[i] : 0.0f;
            }
        }

        // ---- outline art plus an inner highlight
        if (rounded) {
            const IRect top = atlasRect(PT_FRAME_TOP, st), bot = atlasRect(PT_FRAME_BOTTOM, st);
            int one = px(1, s);
            float hi[4]; pm(RGBA{255, 255, 255, 255}, (float)(in.active ? 120 : 80), hi);
            float hi2[4] = {hi[0] * 150 / 255, hi[1] * 150 / 255, hi[2] * 150 / 255, hi[3] * 150 / 255};
            add(gpuSolid(IRect{ou.l + cw, ou.t + one, ou.r - cw, ou.t + 2 * one}, hi, ou));
            add(gpuSolid(IRect{ou.l + one, ou.t + ch, ou.l + 2 * one, ou.b - ch}, hi, ou));
            add(gpuSolid(IRect{ou.r - 2 * one, ou.t + ch, ou.r - one, ou.b - ch}, hi2, ou));
            auto sub = [&](const IRect& art, IRect from, IRect to) {
                add(gpuStretch(IRect{art.l + from.l, art.t + from.t, art.l + from.r, art.t + from.b}, to, ou));
            };
            if (!top.empty() && top.w() > 2 * CORNER_W && top.h() > CORNER_H + 6) {
                int mid = CORNER_H + 5, tw = top.w(), tH = 0; (void)tH;
                sub(top, IRect{0, 0, CORNER_W, CORNER_H}, IRect{ou.l, ou.t, ou.l + cw, ou.t + ch});
                sub(top, IRect{CORNER_W, 0, tw - CORNER_W, CORNER_H}, IRect{ou.l + cw, ou.t, ou.r - cw, ou.t + ch});
                sub(top, IRect{tw - CORNER_W, 0, tw, CORNER_H}, IRect{ou.r - cw, ou.t, ou.r, ou.t + ch});
                sub(top, IRect{0, mid, CORNER_W, mid + 1}, IRect{ou.l, ou.t + ch, ou.l + cw, ou.b - ch});
                sub(top, IRect{tw - CORNER_W, mid, tw, mid + 1}, IRect{ou.r - cw, ou.t + ch, ou.r, ou.b - ch});
            }
            if (!bot.empty() && bot.w() > 2 * CORNER_W && bot.h() >= CORNER_H) {
                int y0 = bot.h() - CORNER_H, bw = bot.w(), bh = bot.h();
                sub(bot, IRect{0, y0, CORNER_W, bh}, IRect{ou.l, ou.b - ch, ou.l + cw, ou.b});
                sub(bot, IRect{CORNER_W, y0, bw - CORNER_W, bh}, IRect{ou.l + cw, ou.b - ch, ou.r - cw, ou.b});
                sub(bot, IRect{bw - CORNER_W, y0, bw, bh}, IRect{ou.r - cw, ou.b - ch, ou.r, ou.b});
            }
        }

        // ---- the line around the client area
        {
            int one = px(1, s);
            pm(edge[st], (float)edge[st].a, g.edge);
            if (rounded) {
                int rr = std::clamp(px(2, s), one, std::max(one, o.v[2] - one));
                g.edgeOn = true;
                g.edgeBox = IRect{inn.l - one, inn.t - one, inn.r + one, inn.b + one};
                g.edgeRadius = rr > one ? (float)rr : 0.0f;
                g.edgeThick = (float)one;
            } else {
                add(gpuSolid(IRect{ou.l, inn.t - one, ou.r, inn.t}, g.edge, ou));
            }
        }
        g.nPre = (int)g.sprites.size();

        // ---- caption buttons: glow, button face, glyph
        int gi = in.dpi >= 192 ? 3 : in.dpi >= 144 ? 2 : in.dpi >= 120 ? 1 : 0;
        static const int glyphDpi[4] = {96, 120, 144, 192};
        double gs = (double)in.dpi / glyphDpi[gi];
        if (gs < 1.15) gs = 1.0;
        struct B { int part; IRect r; bool en; int face, glyph, glow; };
        bool alone = !in.hasMinMax;
        std::vector<B> btns;
        if (in.tool) btns.push_back(B{P_CLOSE, o.rClose, in.closeEn, ptSmallClose + st, ptGlyphSmallClose, ptSmallGlow});
        else {
            btns.push_back(B{P_MIN, o.rMin, in.minEn, PT_MIN + st, PT_GLYPH_MIN, PT_GLOW_BUTTON});
            btns.push_back(B{P_MAX, o.rMax, in.maxEn, PT_MAX + st, in.maximized ? PT_GLYPH_RESTORE : PT_GLYPH_MAX, PT_GLOW_BUTTON});
            btns.push_back(B{P_CLOSE, o.rClose, in.closeEn, (alone ? PT_CLOSE_ALONE : PT_CLOSE) + st, PT_GLYPH_CLOSE, PT_GLOW_CLOSE});
        }
        for (const B& b : btns) {
            if (b.r.empty() || !(b.en && in.hover == b.part)) continue;
            IRect g0 = atlasRect(b.glow, 0);
            if (g0.empty()) continue;
            const PartDef& pd = parts[b.glow];
            int gx = px(9, s), gy = px(9, s);
            add(gpuNine(g0, IRect{b.r.l - gx, b.r.t - gy, b.r.r + gx, b.r.b + gy}, std::max(pd.ml - 1, 0), std::max(pd.mr - 1, 0),
                        std::max(pd.mt - 1, 0), std::max(pd.mb - 1, 0), s, ou));
        }
        for (const B& b : btns) {
            if (b.r.empty()) continue;
            bool hot = b.en && in.hover == b.part, down = hot && in.pressed == b.part;
            int state = !b.en ? 3 : down ? 2 : hot ? 1 : 0;
            const PartDef& pd = parts[b.face];
            IRect f0 = atlasRect(b.face, state);
            if (!f0.empty())
                add(gpuNine(f0, b.r, std::max(pd.ml - 1, 0), std::max(pd.mr - 1, 0), std::max(pd.mt - 1, 0), std::max(pd.mb - 1, 0), s, ou));
            IRect gl = atlasRect(b.glyph + gi, state);
            if (!gl.empty()) {
                int gw = (int)std::lround(gl.w() * gs), gh = (int)std::lround(gl.h() * gs);
                int x = b.r.l + (b.r.w() - gw) / 2, y = b.r.t + (b.r.h() - gh) / 2;
                add(gpuStretch(gl, IRect{x, y, x + gw, y + gh}, isect(b.r, ou)));
            }
        }

        // ---- the title: Vista's white glow behind it as a sprite; the text and the icon in the title strip
        const IRect strip{ou.l, ou.t, ou.r, inn.t};
        FontSpec f; f.tiny = in.tool;
        int avail = std::max(o.v[1] - o.v[0], 0), tw = std::min(platTextWidth(in.title, f, in.dpi), avail);
        g.tiny = in.tool;
        g.decor = strip; g.iconBox = o.rIcon; g.textClip = IRect{o.v[0], ou.t, o.v[1], inn.t};
        g.hasDecor = !strip.empty();
        if (tw > 0) {
            int th = platTextHeight(f, in.dpi), band = in.maximized ? 0 : std::min(px(6, s), g.titleH / 4);
            int ty = ou.t + band + (g.titleH - band - th) / 2;
            IRect tb{o.v[0], ty, o.v[0] + tw, ty + th};
            g.textBox = tb;
            IRect gl = atlasRect(ptTextGlow, 0);
            const PartDef& pd = parts[ptTextGlow];
            if (!gl.empty())
                add(gpuNine(gl, IRect{tb.l - px(14, s), tb.t - px(9, s), tb.r + px(14, s), tb.b + px(9, s)}, std::max(pd.ml - 1, 0),
                            std::max(pd.mr - 1, 0), std::max(pd.mt - 1, 0), std::max(pd.mb - 1, 0), s, strip, in.active ? 1.0f : 170 / 255.0f));
        }
        if (g.hasDecor) add(gpuStretch(IRect{0, 0, strip.w(), strip.h()}, strip, strip, 1.0f, 1));
        return true;
    }

    void draw(const Surface& s0, const FrameIn& in, const FrameOut& o) override {
        if (flat) { drawFlat(s0, in, o); return; }
        const int st = in.active ? 0 : 1;
        const double s = in.dpi / 96.0;
        const IRect ou = o.outer, inn = in.inner;
        const Surface cv = s0.clipped(ou);
        const IRect screen = g_screenRect.empty() ? s0.clip : g_screenRect; // the stripes are anchored to the desktop, as on Vista
        const int cw = px(CORNER_W, s), ch = px(CORNER_H, s);
        const bool rounded = !in.maximized;

        // ---- glass: tint, a soft highlight towards the top, and the diagonal reflection stripes
        const Image& stripes = img(PT_STRIPES, 0);
        const std::vector<int> none;
        const std::vector<int>& tl = rounded ? cornerInset(0, s) : none; const std::vector<int>& tr = rounded ? cornerInset(1, s) : none;
        const std::vector<int>& bl = rounded ? cornerInset(2, s) : none; const std::vector<int>& br = rounded ? cornerInset(3, s) : none;
        int titleH = inn.t - ou.t;
        auto glassRow = [&](int y, int x0, int x1) {
            int fromTop = y - ou.t, fromBottom = ou.b - 1 - y;
            if (fromTop < (int)tl.size()) x0 = std::max(x0, ou.l + tl[fromTop]);
            if (fromTop < (int)tr.size()) x1 = std::min(x1, ou.r - tr[fromTop]);
            if (fromBottom < (int)bl.size()) x0 = std::max(x0, ou.l + bl[fromBottom]);
            if (fromBottom < (int)br.size()) x1 = std::min(x1, ou.r - br[fromBottom]);
            IRect r = isect(IRect{x0, y, x1, y + 1}, cv.clip);
            if (r.empty()) return;
            double hl = fromTop < titleH ? 0.38 * (1.0 - (double)fromTop / std::max(titleH, 1)) : 0.0;
            // With a real blurred backdrop behind the frame the tint comes from the blur, so only
            // the glass highlight (and a slight veil on inactive frames) is painted here.
            RGBA c = blurBacked ? RGBA{0, 0, 0, 0} : mix(glassCol[st], RGBA{255, 255, 255, glassCol[st].a}, hl);
            uint32_t pm = premul(c);
            uint32_t glow = blurBacked ? premul(RGBA{255, 255, 255, (uint8_t)std::lround(hl * (in.active ? 150 : 95))}) : 0;
            uint32_t veil = blurBacked && !in.active ? premul(RGBA{26, 27, 32, 45}) : 0;
            uint32_t* d = cv.at(r.l, y);
            int sa = in.active ? 230 : 110;
            for (int x = r.l; x < r.r; x++, d++) {
                if (pm) *d = over(*d, pm);
                if (glow) *d = over(*d, glow);
                if (veil) *d = over(*d, veil);
                if (stripes.ok() && screen.w() > 0 && screen.h() > 0) {
                    uint32_t t = sampleBilinear(stripes, (x - screen.l + 0.5) * stripes.w / screen.w() - 0.5, (y - screen.t + 0.5) * stripes.h / screen.h() - 0.5);
                    // the atlas stores the stripes as grey with alpha; they read as a white sheen
                    uint32_t a = (t >> 24) * sa / 255;
                    if (a) *d = over(*d, (a << 24) | (a << 16) | (a << 8) | a);
                }
            }
        };
        for (int y = std::max(ou.t, cv.clip.t); y < std::min(ou.b, cv.clip.b); y++) {
            if (y < inn.t || y >= inn.b) glassRow(y, ou.l, ou.r);
            else { glassRow(y, ou.l, inn.l); glassRow(y, inn.r, ou.r); }
        }

        // ---- outer outline from the frame art (top block, sides, bottom block) plus an inner highlight
        if (rounded) {
            const Image& top = img(PT_FRAME_TOP, st);
            const Image& bot = img(PT_FRAME_BOTTOM, st);
            int one = px(1, s);
            uint32_t hi = premul(RGBA{255, 255, 255, (uint8_t)(in.active ? 120 : 80)});
            fill(cv, IRect{ou.l + cw, ou.t + one, ou.r - cw, ou.t + 2 * one}, hi);
            fill(cv, IRect{ou.l + one, ou.t + ch, ou.l + 2 * one, ou.b - ch}, hi);
            fill(cv, IRect{ou.r - 2 * one, ou.t + ch, ou.r - one, ou.b - ch}, scale8(hi, 150));
            if (top.ok() && top.w > 2 * CORNER_W && top.h > CORNER_H + 6) {
                int mid = CORNER_H + 5; // a row well below the corner: the plain side profile
                drawSub(cv, top, IRect{0, 0, CORNER_W, CORNER_H}, IRect{ou.l, ou.t, ou.l + cw, ou.t + ch});
                drawSub(cv, top, IRect{CORNER_W, 0, top.w - CORNER_W, CORNER_H}, IRect{ou.l + cw, ou.t, ou.r - cw, ou.t + ch});
                drawSub(cv, top, IRect{top.w - CORNER_W, 0, top.w, CORNER_H}, IRect{ou.r - cw, ou.t, ou.r, ou.t + ch});
                drawSub(cv, top, IRect{0, mid, CORNER_W, mid + 1}, IRect{ou.l, ou.t + ch, ou.l + cw, ou.b - ch});
                drawSub(cv, top, IRect{top.w - CORNER_W, mid, top.w, mid + 1}, IRect{ou.r - cw, ou.t + ch, ou.r, ou.b - ch});
            }
            if (bot.ok() && bot.w > 2 * CORNER_W && bot.h >= CORNER_H) {
                int y0 = bot.h - CORNER_H;
                drawSub(cv, bot, IRect{0, y0, CORNER_W, bot.h}, IRect{ou.l, ou.b - ch, ou.l + cw, ou.b});
                drawSub(cv, bot, IRect{CORNER_W, y0, bot.w - CORNER_W, bot.h}, IRect{ou.l + cw, ou.b - ch, ou.r - cw, ou.b});
                drawSub(cv, bot, IRect{bot.w - CORNER_W, y0, bot.w, bot.h}, IRect{ou.r - cw, ou.b - ch, ou.r, ou.b});
            }
        }
        // ---- the line around the client area (Aero rounds its top corners a little, so the
        //      content hole reads as part of the rounded frame instead of a square box in it)
        {
            int one = px(1, s);
            uint32_t pm = premul(edge[st]);
            IRect r{inn.l - one, inn.t - one, inn.r + one, inn.b + one};
            int rr = rounded ? std::clamp(px(2, s), one, std::max(one, o.v[2] - one)) : 0;
            if (rr > one) {
                fill(cv, IRect{r.l + rr, r.t, r.r - rr, r.t + one}, pm);            // top
                fill(cv, IRect{r.l, r.t + rr, r.l + one, r.b - one}, pm);           // left
                fill(cv, IRect{r.r - one, r.t + rr, r.r, r.b - one}, pm);           // right
                fill(cv, IRect{r.l + one, r.b - one, r.r - one, r.b}, pm);          // bottom
                fill(cv, IRect{r.l, r.b - one, r.l + one, r.b}, pm);
                fill(cv, IRect{r.r - one, r.b - one, r.r, r.b}, pm);
                drawArc(cv, r.l, r.t, rr * 2, rr * 2, 270, 90, false, pm);           // top-left
                drawArc(cv, r.r - rr * 2, r.t, rr * 2, rr * 2, 0, 90, false, pm);    // top-right
            } else if (rounded) outlineRect(cv, r, pm, one);
            else fill(cv, IRect{ou.l, inn.t - one, ou.r, inn.t}, pm);
        }

        // ---- caption buttons: glow, button face, glyph
        int gi = in.dpi >= 192 ? 3 : in.dpi >= 144 ? 2 : in.dpi >= 120 ? 1 : 0;
        static const int glyphDpi[4] = {96, 120, 144, 192};
        double gs = (double)in.dpi / glyphDpi[gi];
        if (gs < 1.15) gs = 1.0;
        struct B { int part; IRect r; bool en; int face, glyph, glow; };
        bool alone = !in.hasMinMax;
        std::vector<B> btns;
        if (in.tool) btns.push_back(B{P_CLOSE, o.rClose, in.closeEn, ptSmallClose + st, ptGlyphSmallClose, ptSmallGlow});
        else {
            btns.push_back(B{P_MIN, o.rMin, in.minEn, PT_MIN + st, PT_GLYPH_MIN, PT_GLOW_BUTTON});
            btns.push_back(B{P_MAX, o.rMax, in.maxEn, PT_MAX + st, in.maximized ? PT_GLYPH_RESTORE : PT_GLYPH_MAX, PT_GLOW_BUTTON});
            btns.push_back(B{P_CLOSE, o.rClose, in.closeEn, (alone ? PT_CLOSE_ALONE : PT_CLOSE) + st, PT_GLYPH_CLOSE, PT_GLOW_CLOSE});
        }
        for (const B& b : btns) { // glows first so a neighbour's face is not drawn over
            if (b.r.empty() || !(b.en && in.hover == b.part)) continue;
            const Image& g = img(b.glow, 0);
            const PartDef& pd = parts[b.glow];
            int gx = px(9, s), gy = px(9, s);
            drawNine(cv, g, IRect{b.r.l - gx, b.r.t - gy, b.r.r + gx, b.r.b + gy}, std::max(pd.ml - 1, 0), std::max(pd.mr - 1, 0),
                     std::max(pd.mt - 1, 0), std::max(pd.mb - 1, 0), s);
        }
        for (const B& b : btns) {
            if (b.r.empty()) continue;
            bool hot = b.en && in.hover == b.part, down = hot && in.pressed == b.part;
            int state = !b.en ? 3 : down ? 2 : hot ? 1 : 0;
            const PartDef& pd = parts[b.face];
            drawNine(cv, img(b.face, state), b.r, std::max(pd.ml - 1, 0), std::max(pd.mr - 1, 0), std::max(pd.mt - 1, 0), std::max(pd.mb - 1, 0), s);
            const Image& g = img(b.glyph + gi, state);
            if (g.ok()) {
                int gw = (int)std::lround(g.w * gs), gh = (int)std::lround(g.h * gs);
                int x = b.r.l + (b.r.w() - gw) / 2, y = b.r.t + (b.r.h() - gh) / 2;
                drawSub(cv.clipped(b.r), g, IRect{0, 0, g.w, g.h}, IRect{x, y, x + gw, y + gh});
            }
        }

        // ---- icon, then the title with Vista's white glow behind it
        if (!o.rIcon.empty() && in.icon) platDrawIcon(const_cast<Surface&>(cv), in.icon, o.rIcon, 255);
        FontSpec f; f.tiny = in.tool;
        int avail = std::max(o.v[1] - o.v[0], 0), tw = std::min(platTextWidth(in.title, f, in.dpi), avail);
        if (tw > 0) {
            int th = platTextHeight(f, in.dpi), band = in.maximized ? 0 : std::min(px(6, s), titleH / 4);
            int ty = ou.t + band + (titleH - band - th) / 2;
            IRect tb{o.v[0], ty, o.v[0] + tw, ty + th};
            const Image& glow = img(ptTextGlow, 0);
            const PartDef& pd = parts[ptTextGlow];
            Surface ts = cv.clipped(IRect{ou.l, ou.t, ou.r, inn.t});
            if (glow.ok())
                drawNine(ts, glow, IRect{tb.l - px(14, s), tb.t - px(9, s), tb.r + px(14, s), tb.b + px(9, s)}, std::max(pd.ml - 1, 0),
                         std::max(pd.mr - 1, 0), std::max(pd.mt - 1, 0), std::max(pd.mb - 1, 0), s, in.active ? 255 : 170);
            Surface cs = ts.clipped(IRect{o.v[0], ou.t, o.v[1], inn.t});
            platDrawText(cs, in.title, f, in.dpi, tb, RGBA{0, 0, 0, 255}, in.rtlReading);
        }
    }
};
