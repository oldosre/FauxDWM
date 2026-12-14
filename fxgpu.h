// fxgpu.h - a window frame described for the GPU, plus a CPU reference of the pixel shader.
// Portable: no Windows or D3D here. The Direct3D 11 compositor (fxd3d.h) draws a GpuFrame with a
// single pixel shader per window; fxgpu.h holds the data it is fed and a line-for-line CPU copy of
// that shader (gpuRefShade) so the layout can be checked off-Windows.
#pragma once

enum { GPU_MAX_SPRITES = 40 };

// One textured or solid rectangle, as a 3x3 grid: destination edges X[0..3] / Y[0..3] in canvas pixels
// and the matching source edges SX / SY in texels. A plain stretched image is the grid with the two
// outer rows/columns empty; a nine-slice has all nine cells. Cells whose destination is empty are skipped.
struct GpuSprite {
    float X[4] = {0, 0, 0, 0}, SX[4] = {0, 0, 0, 0}, Y[4] = {0, 0, 0, 0}, SY[4] = {0, 0, 0, 0};
    float clip[4] = {0, 0, 0, 0}; // canvas px l,t,r,b
    float opacity = 1;
    int tex = 0;                  // 0 = the style's image atlas, 1 = the window's own title strip (text, icon)
    bool solid = false;           // solid colour (premultiplied, in `color`) instead of a texture
    float color[4] = {0, 0, 0, 0};
};

struct GpuFrame {
    IRect outer, hole;            // canvas px; the hole is where the window's own content shows
    bool glass = false, rounded = false;
    float scale = 1;              // dpi / 96
    // glass: blurred backdrop, then this tint over it, then the highlight, veil and stripes
    float tint[4] = {0, 0, 0, 0}; // rgb 0..1, a = how much of the tint covers the blurred backdrop
    float hiPeak = 0;             // peak alpha of the white highlight at the very top of the title bar
    float reflect = 0;            // strength of the diagonal glass reflection bands (0 = none)
    // soft drop shadow around the rounded outline: how far it reaches, its darkest alpha, the corner
    // radius it follows and how far it is pushed down (px). Drawn by the shader only (not the CPU reference).
    float shadowMargin = 0, shadowAlpha = 0, shadowRadius = 0, shadowOffset = 0;
    int titleH = 0;
    float veil[4] = {0, 0, 0, 0}; // premultiplied
    float stripeAlpha = 0; IRect stripes; // atlas texels, 1-pixel padding already removed
    // The outline of the rounded window, taken from the frame art: for each corner (TL, TR, BL, BR),
    // how far in from the window edge the art starts on each row from the outside in, in art pixels.
    int cornerRows = 0; float inset[4][8] = {};
    // line around the content hole: a stroke `edgeThick` wide just inside `edgeBox`, with the top
    // corners rounded by edgeRadius
    bool edgeOn = false; float edge[4] = {0, 0, 0, 0}; IRect edgeBox; float edgeRadius = 0, edgeThick = 1;
    // 1-pixel outline along the window's own (rounded) border, for flat styles: radius in px, 0 = square
    bool outlineOn = false; float outline[4] = {0, 0, 0, 0}; float outlineRadius = 0, outlineThick = 1;
    uint8_t textRGB[3] = {0, 0, 0}; // colour of the title text in the title strip
    int nPre = 0;                 // sprites drawn before the edge line; the rest are drawn after it
    std::vector<GpuSprite> sprites;
    // the title strip texture (see the host): icon and title text
    IRect decor;                  // canvas px; the strip is this size
    IRect iconBox, textBox, textClip; bool tiny = false, hasDecor = false;
};

// Builders that mirror drawSub / drawNine / fill exactly, so a sprite lands on the same pixels the
// software engine would have drawn.
static inline GpuSprite gpuStretch(IRect src, IRect dst, IRect clip, float opacity = 1, int tex = 0) {
    GpuSprite s;
    s.X[0] = s.X[1] = (float)dst.l; s.X[2] = s.X[3] = (float)dst.r;
    s.Y[0] = s.Y[1] = (float)dst.t; s.Y[2] = s.Y[3] = (float)dst.b;
    s.SX[0] = s.SX[1] = (float)src.l; s.SX[2] = s.SX[3] = (float)src.r;
    s.SY[0] = s.SY[1] = (float)src.t; s.SY[2] = s.SY[3] = (float)src.b;
    s.clip[0] = (float)clip.l; s.clip[1] = (float)clip.t; s.clip[2] = (float)clip.r; s.clip[3] = (float)clip.b;
    s.opacity = opacity; s.tex = tex;
    return s;
}
static inline GpuSprite gpuNine(IRect src, IRect dst, int ml, int mr, int mt, int mb, double scale, IRect clip, float opacity = 1, int tex = 0) {
    int w = src.w(), h = src.h();
    ml = std::clamp(ml, 0, w); mr = std::clamp(mr, 0, w - ml); mt = std::clamp(mt, 0, h); mb = std::clamp(mb, 0, h - mt);
    int dl = (int)std::lround(ml * scale), dr = (int)std::lround(mr * scale), dt = (int)std::lround(mt * scale), db = (int)std::lround(mb * scale);
    if (dl + dr > dst.w()) { dl = dst.w() * dl / std::max(dl + dr, 1); dr = dst.w() - dl; }
    if (dt + db > dst.h()) { dt = dst.h() * dt / std::max(dt + db, 1); db = dst.h() - dt; }
    GpuSprite s;
    int sx[4] = {0, ml, w - mr, w}, sy[4] = {0, mt, h - mb, h};
    int dx[4] = {dst.l, dst.l + dl, dst.r - dr, dst.r}, dy[4] = {dst.t, dst.t + dt, dst.b - db, dst.b};
    for (int i = 0; i < 4; i++) { s.X[i] = (float)dx[i]; s.Y[i] = (float)dy[i]; s.SX[i] = (float)(src.l + sx[i]); s.SY[i] = (float)(src.t + sy[i]); }
    s.clip[0] = (float)clip.l; s.clip[1] = (float)clip.t; s.clip[2] = (float)clip.r; s.clip[3] = (float)clip.b;
    s.opacity = opacity; s.tex = tex;
    return s;
}
static inline GpuSprite gpuSolid(IRect dst, const float* premulColor, IRect clip) {
    GpuSprite s = gpuStretch(IRect{0, 0, 1, 1}, dst, clip);
    s.solid = true;
    for (int i = 0; i < 4; i++) s.color[i] = premulColor[i];
    return s;
}

// ------------------------------------------------------------ CPU reference ---
// Everything below mirrors the HLSL in fxd3d.h. Colours are premultiplied floats.

struct GpuRefEnv {
    const Image* atlas = nullptr;
    const Image* decor = nullptr;
    int canvasW = 0, canvasH = 0;
    // sample the window's content at texel coordinates (x, y), premultiplied
    std::function<void(float, float, float*)> content;
    IRect srcRect;                // content source rect in texels
    // the blurred backdrop at a canvas pixel centre
    std::function<void(float, float, float*)> blur;
};

static inline void gpuTex(const Image& im, float tx, float ty, float* o) {
    // bilinear, clamp to edge; texel i has its centre at i + 0.5
    float fx = tx - 0.5f, fy = ty - 0.5f;
    int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
    float wx = fx - x0, wy = fy - y0;
    auto at = [&](int x, int y, int c) {
        x = std::clamp(x, 0, im.w - 1); y = std::clamp(y, 0, im.h - 1);
        uint32_t p = im.px[(size_t)y * im.w + x];
        return ((p >> (c == 3 ? 24 : c == 0 ? 16 : c == 1 ? 8 : 0)) & 255) / 255.0f; // c: 0 r, 1 g, 2 b, 3 a
    };
    for (int c = 0; c < 4; c++) {
        float a = at(x0, y0, c) * (1 - wx) + at(x0 + 1, y0, c) * wx;
        float b = at(x0, y0 + 1, c) * (1 - wx) + at(x0 + 1, y0 + 1, c) * wx;
        o[c] = a * (1 - wy) + b * wy;
    }
}
static inline void gpuOver(float* d, const float* s) { // d = s over d, premultiplied
    float k = 1 - s[3];
    for (int i = 0; i < 4; i++) d[i] = s[i] + d[i] * k;
}

static inline void gpuSprite(const GpuFrame& f, const GpuSprite& sp, const GpuRefEnv& e, float px, float py, float* out) {
    out[0] = out[1] = out[2] = out[3] = 0;
    if (px < sp.clip[0] || px >= sp.clip[2] || py < sp.clip[1] || py >= sp.clip[3]) return;
    if (px < sp.X[0] || px >= sp.X[3] || py < sp.Y[0] || py >= sp.Y[3]) return;
    int ci = px < sp.X[1] ? 0 : (px < sp.X[2] ? 1 : 2), ri = py < sp.Y[1] ? 0 : (py < sp.Y[2] ? 1 : 2);
    float x0 = sp.X[ci], x1 = sp.X[ci + 1], y0 = sp.Y[ri], y1 = sp.Y[ri + 1];
    if (x1 <= x0 || y1 <= y0) return;
    if (sp.solid) { for (int i = 0; i < 4; i++) out[i] = sp.color[i] * sp.opacity; return; }
    float sx0 = sp.SX[ci], sx1 = sp.SX[ci + 1], sy0 = sp.SY[ri], sy1 = sp.SY[ri + 1];
    if (sx1 <= sx0 || sy1 <= sy0) return;
    float tx = sx0 + (px - x0) * (sx1 - sx0) / (x1 - x0), ty = sy0 + (py - y0) * (sy1 - sy0) / (y1 - y0);
    tx = std::clamp(tx, sx0 + 0.5f, sx1 - 0.5f); ty = std::clamp(ty, sy0 + 0.5f, sy1 - 0.5f);
    const Image* im = sp.tex ? e.decor : e.atlas;
    if (!im || !im->ok()) return;
    gpuTex(*im, tx, ty, out);
    for (int i = 0; i < 4; i++) out[i] *= sp.opacity;
}

static inline float gpuCornerCov(const GpuFrame& f, float along, float down, int corner) {
    float s = f.scale, ys = down / s;
    if (ys >= (float)f.cornerRows) return 1.0f;
    float idx = std::clamp(ys - 0.5f, 0.0f, (float)f.cornerRows - 1.0f);
    int i0 = (int)std::floor(idx); float fr = idx - i0;
    int i1 = std::min(i0 + 1, f.cornerRows - 1);
    float inset = (f.inset[corner][i0] * (1 - fr) + f.inset[corner][i1] * fr) * s;
    return std::clamp(along - inset + 0.5f, 0.0f, 1.0f);
}

static inline float gpuShape(const GpuFrame& f, float lx, float ly, float sw, float sh) {
    if (!f.rounded || f.cornerRows <= 0) return 1.0f;
    float c = gpuCornerCov(f, lx, ly, 0);
    c = std::min(c, gpuCornerCov(f, sw - lx, ly, 1));
    c = std::min(c, gpuCornerCov(f, lx, sh - ly, 2));
    c = std::min(c, gpuCornerCov(f, sw - lx, sh - ly, 3));
    return c;
}

static inline float gpuEdge(const GpuFrame& f, float px, float py) {
    float cx = (f.edgeBox.l + f.edgeBox.r) * 0.5f, cy = (f.edgeBox.t + f.edgeBox.b) * 0.5f;
    float hx = (f.edgeBox.r - f.edgeBox.l) * 0.5f, hy = (f.edgeBox.b - f.edgeBox.t) * 0.5f;
    float qx = px - cx, qy = py - cy;
    float rr = qy < 0 ? f.edgeRadius : 0.0f;
    float dx = std::fabs(qx) - hx + rr, dy = std::fabs(qy) - hy + rr;
    float dist = std::sqrt(std::max(dx, 0.0f) * std::max(dx, 0.0f) + std::max(dy, 0.0f) * std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - rr;
    return std::clamp(0.5f - dist, 0.0f, 1.0f) * std::clamp(dist + f.edgeThick + 0.5f, 0.0f, 1.0f);
}

static inline float gpuOutline(const GpuFrame& f, float lx, float ly, float sw, float sh) {
    float hx = sw * 0.5f, hy = sh * 0.5f, qx = lx - hx, qy = ly - hy, R = f.outlineRadius;
    float dx = std::fabs(qx) - hx + R, dy = std::fabs(qy) - hy + R;
    float dd = std::sqrt(std::max(dx, 0.0f) * std::max(dx, 0.0f) + std::max(dy, 0.0f) * std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - R;
    return std::clamp(0.5f - dd, 0.0f, 1.0f) * std::clamp(dd + f.outlineThick + 0.5f, 0.0f, 1.0f);
}

// The glass behind a pixel: the blurred backdrop with the frame's tint over it. Opaque.
static inline void gpuGlassBase(const GpuFrame& f, const GpuRefEnv& e, float px, float py, float* o) {
    float b[4] = {0, 0, 0, 1};
    if (e.blur) e.blur(px, py, b);
    for (int i = 0; i < 3; i++) o[i] = b[i] * (1 - f.tint[3]) + f.tint[i] * f.tint[3];
    o[3] = 1;
}

// One pixel of a frame, premultiplied, coverage included. (px, py) is the pixel centre in canvas px.
static inline float gpuSmooth(float a, float b, float x) { float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3 - 2 * t); }
// Two soft diagonal bands of light across the glass, like Aero's reflection. Same maths as the shader.
static inline float gpuReflect(float lx, float ly, float sw, float sh) {
    float s = (lx + 0.9f * ly) / (sw + 0.9f * sh);
    float a = gpuSmooth(0.06f, 0.26f, s) * (1 - gpuSmooth(0.26f, 0.50f, s));
    float b = gpuSmooth(0.55f, 0.66f, s) * (1 - gpuSmooth(0.66f, 0.88f, s));
    return 0.34f * a + 0.18f * b;
}
static inline void gpuRefShade(const GpuFrame& f, const GpuRefEnv& e, float px, float py, float* out) {
    out[0] = out[1] = out[2] = out[3] = 0;
    float lx = px - f.outer.l, ly = py - f.outer.t, sw = (float)f.outer.w(), sh = (float)f.outer.h();
    float cov = gpuShape(f, lx, ly, sw, sh);
    if (cov <= 0) return;
    bool inHole = px >= f.hole.l && px < f.hole.r && py >= f.hole.t && py < f.hole.b;
    float col[4];
    if (inHole) {
        float hw = (float)f.hole.w(), hh = (float)f.hole.h();
        float sw2 = (float)e.srcRect.w(), sh2 = (float)e.srcRect.h();
        float tx = e.srcRect.l + (px - f.hole.l) * sw2 / hw, ty = e.srcRect.t + (py - f.hole.t) * sh2 / hh;
        tx = std::clamp(tx, e.srcRect.l + 0.5f, e.srcRect.r - 0.5f); ty = std::clamp(ty, e.srcRect.t + 0.5f, e.srcRect.b - 0.5f);
        float c[4] = {0, 0, 0, 1};
        if (e.content) e.content(tx, ty, c);
        for (int i = 0; i < 4; i++) col[i] = c[i];
        if (f.glass && c[3] < 1) { // translucent content (acrylic / Mica surfaces) shows the glass
            float g[4]; gpuGlassBase(f, e, px, py, g);
            float k = 1 - c[3];
            for (int i = 0; i < 4; i++) col[i] = c[i] + k * g[i];
        }
    } else {
        gpuGlassBase(f, e, px, py, col);
        float row = std::floor(ly);
        float hl = row < f.titleH ? 0.38f * (1.0f - row / std::max((float)f.titleH, 1.0f)) : 0.0f;
        float ga = hl * f.hiPeak;
        float glow[4] = {ga, ga, ga, ga};
        gpuOver(col, glow);
        if (f.reflect > 0) { float ra = gpuReflect(lx, ly, sw, sh) * f.reflect, rf[4] = {ra, ra, ra, ra}; gpuOver(col, rf); }
        if (f.veil[3] > 0) gpuOver(col, f.veil);
        if (f.stripeAlpha > 0 && e.atlas && f.stripes.w() > 0) {
            float tx = f.stripes.l + px / e.canvasW * f.stripes.w(), ty = f.stripes.t + py / e.canvasH * f.stripes.h();
            tx = std::clamp(tx, f.stripes.l + 0.5f, f.stripes.r - 0.5f); ty = std::clamp(ty, f.stripes.t + 0.5f, f.stripes.b - 0.5f);
            float t[4]; gpuTex(*e.atlas, tx, ty, t);
            float a = t[3] * f.stripeAlpha, st[4] = {a, a, a, a};
            gpuOver(col, st);
        }
        if (f.outlineOn) {
            float a = gpuOutline(f, lx, ly, sw, sh);
            if (a > 0) { float ol[4] = {f.outline[0] * a, f.outline[1] * a, f.outline[2] * a, f.outline[3] * a}; gpuOver(col, ol); }
        }
        int n = (int)f.sprites.size();
        for (int i = 0; i < f.nPre; i++) {
            float s[4]; gpuSprite(f, f.sprites[i], e, px, py, s);
            if (s[3] > 0) gpuOver(col, s);
        }
        if (f.edgeOn) {
            float a = gpuEdge(f, px, py);
            if (a > 0) { float ed[4] = {f.edge[0] * a, f.edge[1] * a, f.edge[2] * a, f.edge[3] * a}; gpuOver(col, ed); }
        }
        for (int i = f.nPre; i < n; i++) {
            float s[4]; gpuSprite(f, f.sprites[i], e, px, py, s);
            if (s[3] > 0) gpuOver(col, s);
        }
    }
    for (int i = 0; i < 4; i++) out[i] = col[i] * cov;
}
