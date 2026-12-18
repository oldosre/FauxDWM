// fxcore.h - portable part of fauxdwm: pixels, software drawing, colour and
// file-format helpers, and the theme-engine interface. Nothing in here touches
// the Windows API, so the theme engines can be built and test-rendered on any
// OS; the host program supplies the plat*() hooks declared below.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

// ------------------------------------------------------------ basic types ---

struct RGBA { uint8_t r = 0, g = 0, b = 0, a = 255; };
struct IRect {
    int l = 0, t = 0, r = 0, b = 0;
    int w() const { return r - l; }
    int h() const { return b - t; }
    bool empty() const { return r <= l || b <= t; }
    bool has(int x, int y) const { return x >= l && x < r && y >= t && y < b; }
};
static inline IRect isect(const IRect& a, const IRect& b) {
    return IRect{std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b)};
}
struct Image {
    int w = 0, h = 0;
    std::vector<uint32_t> px; // premultiplied 0xAARRGGBB
    bool ok() const { return w > 0 && h > 0; }
    void alloc(int W, int H) { w = std::max(W, 0); h = std::max(H, 0); px.assign((size_t)w * h, 0); }
};

// A drawing target. Coordinates passed to the drawing functions are in the
// surface's own space; pixel (x,y) of that space lives at px[(y-oy)*stride+(x-ox)].
// Everything is clipped to `clip`, which always lies inside the pixel buffer.
struct Surface {
    uint32_t* px = nullptr;
    int stride = 0, ox = 0, oy = 0;
    IRect clip;
    uint32_t* at(int x, int y) const { return px + (size_t)(y - oy) * stride + (x - ox); }
    Surface clipped(const IRect& c) const { Surface s = *this; s.clip = isect(clip, c); return s; }
};
static inline Surface surfaceOf(Image& im, int ox = 0, int oy = 0) {
    Surface s; s.px = im.px.data(); s.stride = im.w; s.ox = ox; s.oy = oy;
    s.clip = IRect{ox, oy, ox + im.w, oy + im.h};
    return s;
}

// --------------------------------------------------------- platform hooks ---
// Implemented by the host (fauxdwm.cpp on Windows, the test harness elsewhere).

struct FontSpec {
    double scale = 1.0; bool bold = false, tiny = false;
    const wchar_t* face = nullptr; // a particular typeface instead of the system caption font (XP styles)
    double points = 0;             // with `face`: size in points (0 = the system size)
};
bool platReadFile(const std::string& path, std::string& out); // UTF-8 path, '/' separators
bool platIsDir(const std::string& path);
bool platIsFile(const std::string& path);
bool platLoadImage(const std::string& path, Image& out); // PNG at least
int platTextHeight(const FontSpec& f, int dpi); // line height in device pixels
int platTextWidth(const std::wstring& s, const FontSpec& f, int dpi);
// Draw one line of text left-aligned in `box`, vertically centred, ellipsized, clipped to box and s.clip.
void platDrawText(Surface& s, const std::wstring& text, const FontSpec& f, int dpi, IRect box, RGBA color, bool rtlReading);
void platDrawIcon(Surface& s, void* icon, IRect box, int alpha);
bool platDecodeImage(const void* data, size_t size, Image& out); // PNG held in memory
bool platAccentColor(RGBA& out);
// The desktop rectangle in the coordinates frames are drawn in. Unset (empty): the drawing surface is the desktop (Windows).
// The X11 window manager draws each frame into its own small surface and sets this so the glass reflection stays pinned to the screen.
inline IRect g_screenRect{0, 0, 0, 0};
bool platAppsLight(); // the user's "app mode": true = light
int platWinBuild();   // Windows build number (22000 and up = Windows 11) // the desktop's accent / colorization colour, if there is one

// ----------------------------------------------------------------- pixels ---

static inline uint32_t premul(RGBA c) {
    return ((uint32_t)c.a << 24) | (((c.r * c.a + 127) / 255) << 16) | (((c.g * c.a + 127) / 255) << 8) | ((c.b * c.a + 127) / 255);
}
static inline uint32_t scale8(uint32_t p, uint32_t a) { // multiply all four channels by a/255
    uint32_t rb = (p & 0xFF00FF) * a + 0x800080;
    rb = ((rb + ((rb >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF;
    uint32_t ag = ((p >> 8) & 0xFF00FF) * a + 0x800080;
    ag = (ag + ((ag >> 8) & 0xFF00FF)) & 0xFF00FF00;
    return rb | ag;
}
static inline uint32_t over(uint32_t d, uint32_t s) {
    uint32_t sa = s >> 24;
    if (sa == 255) return s;
    if (!sa) return d;
    return s + scale8(d, 255 - sa);
}
static inline RGBA mix(RGBA a, RGBA b, double f) {
    RGBA o;
    o.r = (uint8_t)std::lround(a.r + (b.r - a.r) * f); o.g = (uint8_t)std::lround(a.g + (b.g - a.g) * f);
    o.b = (uint8_t)std::lround(a.b + (b.b - a.b) * f); o.a = (uint8_t)std::lround(a.a + (b.a - a.a) * f);
    return o;
}
static inline RGBA scaleRgb(RGBA c, double f) { // plain per-channel multiply
    auto k = [&](uint8_t v) { return (uint8_t)std::clamp((int)std::lround(v * f), 0, 255); };
    return RGBA{k(c.r), k(c.g), k(c.b), c.a};
}
// gtk_style_shade(): scale lightness and saturation in HLS space.
static inline RGBA shade(RGBA c, double k) {
    double r = c.r / 255.0, g = c.g / 255.0, b = c.b / 255.0;
    double mx = std::max({r, g, b}), mn = std::min({r, g, b}), l = (mx + mn) / 2, s = 0, h = 0;
    if (mx != mn) {
        double d = mx - mn;
        s = l <= 0.5 ? d / (mx + mn) : d / (2 - mx - mn);
        if (r == mx) h = (g - b) / d; else if (g == mx) h = 2 + (b - r) / d; else h = 4 + (r - g) / d;
        h *= 60; if (h < 0) h += 360;
    }
    l = std::clamp(l * k, 0.0, 1.0); s = std::clamp(s * k, 0.0, 1.0);
    auto out = [&](double hue) {
        double m2 = l <= 0.5 ? l * (1 + s) : l + s - l * s, m1 = 2 * l - m2;
        while (hue > 360) hue -= 360;
        while (hue < 0) hue += 360;
        double v = hue < 60 ? m1 + (m2 - m1) * hue / 60 : hue < 180 ? m2 : hue < 240 ? m1 + (m2 - m1) * (240 - hue) / 60 : m1;
        return (uint8_t)std::clamp((int)std::lround(v * 255), 0, 255);
    };
    if (s == 0) { uint8_t v = (uint8_t)std::lround(l * 255); return RGBA{v, v, v, c.a}; }
    return RGBA{out(h + 120), out(h), out(h - 120), c.a};
}

static inline void fill(const Surface& s, IRect r, uint32_t pm, bool overwrite = false) {
    r = isect(r, s.clip);
    if (r.empty()) return;
    bool solid = overwrite || (pm >> 24) == 255;
    for (int y = r.t; y < r.b; y++) {
        uint32_t* d = s.at(r.l, y);
        if (solid) std::fill(d, d + r.w(), pm);
        else for (int x = 0; x < r.w(); x++) d[x] = over(d[x], pm);
    }
}
static inline void fill(const Surface& s, IRect r, RGBA c) { fill(s, r, premul(c)); }
static inline void blit(const Surface& s, const Image& im, int x, int y, int alpha = 255) {
    if (!im.ok()) return;
    IRect r = isect(IRect{x, y, x + im.w, y + im.h}, s.clip);
    for (int yy = r.t; yy < r.b; yy++) {
        const uint32_t* sp = &im.px[(size_t)(yy - y) * im.w + (r.l - x)];
        uint32_t* d = s.at(r.l, yy);
        for (int xx = r.l; xx < r.r; xx++, sp++, d++) *d = over(*d, alpha == 255 ? *sp : scale8(*sp, alpha));
    }
}
static inline void tile(const Surface& s, const Image& im, IRect area, int alpha = 255) {
    if (!im.ok()) return;
    IRect c = isect(area, s.clip);
    for (int y = c.t; y < c.b; y++) {
        const uint32_t* row = &im.px[(size_t)((y - area.t) % im.h) * im.w];
        uint32_t* d = s.at(c.l, y);
        for (int x = c.l; x < c.r; x++, d++) {
            uint32_t p = row[(x - area.l) % im.w];
            *d = over(*d, alpha == 255 ? p : scale8(p, alpha));
        }
    }
}
static inline uint32_t sampleBilinear(const Image& im, double fx, double fy) {
    fx = std::clamp(fx, 0.0, im.w - 1.0); fy = std::clamp(fy, 0.0, im.h - 1.0);
    int x0 = (int)fx, y0 = (int)fy, x1 = std::min(x0 + 1, im.w - 1), y1 = std::min(y0 + 1, im.h - 1);
    uint32_t wx = (uint32_t)((fx - x0) * 256), wy = (uint32_t)((fy - y0) * 256);
    uint32_t p00 = im.px[(size_t)y0 * im.w + x0], p01 = im.px[(size_t)y0 * im.w + x1];
    uint32_t p10 = im.px[(size_t)y1 * im.w + x0], p11 = im.px[(size_t)y1 * im.w + x1];
    uint32_t out = 0;
    for (int ch = 0; ch < 32; ch += 8) {
        uint32_t a = ((p00 >> ch) & 255) * (256 - wx) + ((p01 >> ch) & 255) * wx;
        uint32_t b = ((p10 >> ch) & 255) * (256 - wx) + ((p11 >> ch) & 255) * wx;
        out |= (((a * (256 - wy) + b * wy) + 32768) >> 16) << ch;
    }
    return out;
}
// Draw `im` stretched into dst (only the clipped part is sampled).
static inline void drawScaled(const Surface& s, const Image& im, IRect dst, int alpha = 255, bool nearest = false) {
    if (!im.ok() || dst.empty()) return;
    if (dst.w() == im.w && dst.h() == im.h) { blit(s, im, dst.l, dst.t, alpha); return; }
    IRect c = isect(dst, s.clip);
    for (int y = c.t; y < c.b; y++) {
        uint32_t* d = s.at(c.l, y);
        for (int x = c.l; x < c.r; x++, d++) {
            uint32_t p;
            if (nearest) p = im.px[(size_t)((y - dst.t) * (int64_t)im.h / dst.h()) * im.w + (x - dst.l) * (int64_t)im.w / dst.w()];
            else p = sampleBilinear(im, (x - dst.l + 0.5) * im.w / dst.w() - 0.5, (y - dst.t + 0.5) * im.h / dst.h() - 0.5);
            *d = over(*d, alpha == 255 ? p : scale8(p, alpha));
        }
    }
}
// Draw the sub-rectangle `src` of `im` stretched into dst; sampling never leaves `src`.
static inline void drawSub(const Surface& s, const Image& im, IRect src, IRect dst, int alpha = 255, bool nearest = false) {
    src = isect(src, IRect{0, 0, im.w, im.h});
    if (!im.ok() || src.empty() || dst.empty()) return;
    IRect c = isect(dst, s.clip);
    for (int y = c.t; y < c.b; y++) {
        uint32_t* d = s.at(c.l, y);
        double fy = std::clamp(src.t + (y - dst.t + 0.5) * src.h() / dst.h() - 0.5, (double)src.t, src.b - 1.0);
        int y0 = (int)fy, y1 = std::min(y0 + 1, src.b - 1); uint32_t wy = (uint32_t)((fy - y0) * 256);
        for (int x = c.l; x < c.r; x++, d++) {
            double fx = std::clamp(src.l + (x - dst.l + 0.5) * src.w() / dst.w() - 0.5, (double)src.l, src.r - 1.0);
            int x0 = (int)fx, x1 = std::min(x0 + 1, src.r - 1); uint32_t wx = (uint32_t)((fx - x0) * 256);
            uint32_t p;
            if (nearest) p = im.px[(size_t)(int)(fy + 0.5) * im.w + (int)(fx + 0.5)];
            else {
                uint32_t p00 = im.px[(size_t)y0 * im.w + x0], p01 = im.px[(size_t)y0 * im.w + x1];
                uint32_t p10 = im.px[(size_t)y1 * im.w + x0], p11 = im.px[(size_t)y1 * im.w + x1];
                p = 0;
                for (int ch = 0; ch < 32; ch += 8) {
                    uint32_t a = ((p00 >> ch) & 255) * (256 - wx) + ((p01 >> ch) & 255) * wx;
                    uint32_t b = ((p10 >> ch) & 255) * (256 - wx) + ((p11 >> ch) & 255) * wx;
                    p |= (((a * (256 - wy) + b * wy) + 32768) >> 16) << ch;
                }
            }
            *d = over(*d, alpha == 255 ? p : scale8(p, alpha));
        }
    }
}
// Nine-slice: corners keep their size (times `scale`), edges and centre stretch.
static inline void drawNine(const Surface& s, const Image& im, IRect dst, int ml, int mr, int mt, int mb, double scale = 1.0, int alpha = 255, bool nearest = false) {
    if (!im.ok() || dst.empty()) return;
    ml = std::clamp(ml, 0, im.w); mr = std::clamp(mr, 0, im.w - ml); mt = std::clamp(mt, 0, im.h); mb = std::clamp(mb, 0, im.h - mt);
    int dl = (int)std::lround(ml * scale), dr = (int)std::lround(mr * scale), dt = (int)std::lround(mt * scale), db = (int)std::lround(mb * scale);
    if (dl + dr > dst.w()) { dl = dst.w() * dl / std::max(dl + dr, 1); dr = dst.w() - dl; }
    if (dt + db > dst.h()) { dt = dst.h() * dt / std::max(dt + db, 1); db = dst.h() - dt; }
    int sx[4] = {0, ml, im.w - mr, im.w}, sy[4] = {0, mt, im.h - mb, im.h};
    int dx[4] = {dst.l, dst.l + dl, dst.r - dr, dst.r}, dy[4] = {dst.t, dst.t + dt, dst.b - db, dst.b};
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++)
            drawSub(s, im, IRect{sx[i], sy[j], sx[i + 1], sy[j + 1]}, IRect{dx[i], dy[j], dx[i + 1], dy[j + 1]}, alpha, nearest);
}
static inline Image scaleImage(const Image& src, int nw, int nh) { // nearest when enlarging, bilinear otherwise
    if (!src.ok()) return src;
    nw = std::max(nw, 1); nh = std::max(nh, 1);
    if (nw == src.w && nh == src.h) return src;
    Image o; o.alloc(nw, nh);
    drawScaled(surfaceOf(o), src, IRect{0, 0, nw, nh}, 255, nw >= src.w && nh >= src.h);
    return o;
}
static inline void outlineRect(const Surface& s, IRect r, uint32_t pm, int th = 1) { // outline inside r
    fill(s, IRect{r.l, r.t, r.r, r.t + th}, pm); fill(s, IRect{r.l, r.b - th, r.r, r.b}, pm);
    fill(s, IRect{r.l, r.t + th, r.l + th, r.b - th}, pm); fill(s, IRect{r.r - th, r.t + th, r.r, r.b - th}, pm);
}
// Line with both end points included (GDK semantics, which is what theme authors assumed).
static inline void drawLine(const Surface& s, int x1, int y1, int x2, int y2, uint32_t pm, int width = 1) {
    width = std::max(width, 1);
    if (y1 == y2) { fill(s, IRect{std::min(x1, x2), y1, std::max(x1, x2) + 1, y1 + width}, pm); return; }
    if (x1 == x2) { fill(s, IRect{x1, std::min(y1, y2), x1 + width, std::max(y1, y2) + 1}, pm); return; }
    int dx = std::abs(x2 - x1), dy = -std::abs(y2 - y1), sx = x1 < x2 ? 1 : -1, sy = y1 < y2 ? 1 : -1, err = dx + dy;
    for (;;) {
        fill(s, IRect{x1, y1, x1 + width, y1 + width}, pm);
        if (x1 == x2 && y1 == y2) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x1 += sx; }
        if (e2 <= dx) { err += dx; y1 += sy; }
    }
}
// Anti-aliased thick line segment (used for glyphs).
static inline void aaLine(const Surface& s, double x0, double y0, double x1, double y1, double width, uint32_t pm) {
    double hw = width / 2;
    IRect bb = isect(IRect{(int)std::floor(std::min(x0, x1) - hw - 1), (int)std::floor(std::min(y0, y1) - hw - 1),
                           (int)std::ceil(std::max(x0, x1) + hw + 1), (int)std::ceil(std::max(y0, y1) + hw + 1)}, s.clip);
    double dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    for (int y = bb.t; y < bb.b; y++)
        for (int x = bb.l; x < bb.r; x++) {
            int cov = 0;
            for (int j = 0; j < 4; j++)
                for (int i = 0; i < 4; i++) {
                    double px = x + (i + 0.5) / 4, py = y + (j + 0.5) / 4;
                    double t = len2 > 0 ? std::clamp(((px - x0) * dx + (py - y0) * dy) / len2, 0.0, 1.0) : 0;
                    double ex = px - (x0 + t * dx), ey = py - (y0 + t * dy);
                    if (ex * ex + ey * ey <= hw * hw) cov++;
                }
            if (cov) { uint32_t* d = s.at(x, y); *d = over(*d, scale8(pm, cov * 255 / 16)); }
        }
}
// Elliptical arc inside the box (x,y,w,h). Angles in degrees, 0 = 12 o'clock, clockwise (Metacity).
static inline void drawArc(const Surface& s, int x, int y, int w, int h, double start, double extent, bool filled, uint32_t pm) {
    if (w <= 0 || h <= 0) return;
    if (extent < 0) { start += extent; extent = -extent; }
    double rx = w / 2.0, ry = h / 2.0, cx = x + rx + (filled ? 0 : 0.5), cy = y + ry + (filled ? 0 : 0.5);
    IRect bb = isect(IRect{x - 1, y - 1, x + w + 2, y + h + 2}, s.clip);
    for (int py = bb.t; py < bb.b; py++)
        for (int px = bb.l; px < bb.r; px++) {
            int cov = 0;
            for (int j = 0; j < 4; j++)
                for (int i = 0; i < 4; i++) {
                    double dx = px + (i + 0.5) / 4 - cx, dy = py + (j + 0.5) / 4 - cy;
                    double d = std::sqrt(dx * dx / (rx * rx) + dy * dy / (ry * ry));
                    if (filled ? d > 1 : std::fabs(d - 1) * std::min(rx, ry) > 0.5) continue;
                    if (extent < 360) {
                        double a = std::atan2(dx, -dy) * 180 / 3.14159265358979323846 - start;
                        a = std::fmod(a, 360); if (a < 0) a += 360;
                        if (a > extent) continue;
                    }
                    cov++;
                }
            if (cov) { uint32_t* d = s.at(px, py); *d = over(*d, scale8(pm, cov * 255 / 16)); }
        }
}
enum GradType { GRAD_VERTICAL, GRAD_HORIZONTAL, GRAD_DIAGONAL, GRAD_CROSSDIAGONAL, GRAD_PYRAMID, GRAD_MIRRORH };
static inline void drawGradient(const Surface& s, IRect r, GradType type, const std::vector<RGBA>& stops, int alpha = 255) {
    if (stops.empty() || r.empty()) return;
    IRect c = isect(r, s.clip);
    double W = std::max(r.w() - 1, 1), H = std::max(r.h() - 1, 1);
    for (int y = c.t; y < c.b; y++) {
        uint32_t* d = s.at(c.l, y);
        double fy = (y - r.t) / H;
        for (int x = c.l; x < c.r; x++, d++) {
            double fx = (x - r.l) / W, t;
            switch (type) {
            case GRAD_VERTICAL: t = fy; break;
            case GRAD_HORIZONTAL: t = fx; break;
            case GRAD_DIAGONAL: t = (fx + fy) / 2; break;
            case GRAD_CROSSDIAGONAL: t = (1 - fx + fy) / 2; break;
            case GRAD_PYRAMID: t = std::min(std::min(fx, 1 - fx), std::min(fy, 1 - fy)) * 2; break;
            default: t = 1 - std::fabs(fx * 2 - 1); break;
            }
            double pos = std::clamp(t, 0.0, 1.0) * (stops.size() - 1);
            size_t i = std::min((size_t)pos, stops.size() - 1), j = std::min(i + 1, stops.size() - 1);
            uint32_t p = premul(mix(stops[i], stops[j], pos - i));
            *d = over(*d, alpha == 255 ? p : scale8(p, alpha));
        }
    }
}
// Blit `im` enlarged by the integer factor k with its top-left at (x,y).
static inline void blitZoomed(const Surface& s, const Image& im, int x, int y, int k) {
    if (!im.ok()) return;
    if (k <= 1) { blit(s, im, x, y); return; }
    IRect c = isect(IRect{x, y, x + im.w * k, y + im.h * k}, s.clip);
    for (int yy = c.t; yy < c.b; yy++) {
        const uint32_t* row = &im.px[(size_t)((yy - y) / k) * im.w];
        uint32_t* d = s.at(c.l, yy);
        for (int xx = c.l; xx < c.r; xx++, d++) *d = over(*d, row[(xx - x) / k]);
    }
}

// ---------------------------------------------------------------- strings ---

static inline std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
static inline std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
static inline std::string stripCComments(const std::string& s) {
    std::string o; o.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '*') {
            size_t e = s.find("*/", i + 2);
            if (e == std::string::npos) break;
            i = e + 2; o += ' ';
        } else o += s[i++];
    }
    return o;
}
static inline std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> v; size_t pos = 0;
    while (pos <= s.size()) {
        size_t e = s.find('\n', pos);
        if (e == std::string::npos) e = s.size();
        v.push_back(s.substr(pos, e - pos));
        pos = e + 1;
    }
    return v;
}
static inline std::string dirName(const std::string& p) {
    size_t i = p.find_last_of("/\\");
    return i == std::string::npos ? std::string(".") : p.substr(0, i);
}
static inline std::string baseName(const std::string& p) {
    size_t i = p.find_last_of("/\\");
    return i == std::string::npos ? p : p.substr(i + 1);
}

// ---------------------------------------------------------------- colours ---

static inline bool parseHex(const std::string& s, RGBA& out) {
    if (s.empty() || s[0] != '#') return false;
    std::string h = s.substr(1);
    for (char c : h) if (!isxdigit((unsigned char)c)) return false;
    auto hx = [&](size_t i, size_t n) { return (int)strtol(h.substr(i, n).c_str(), nullptr, 16); };
    switch (h.size()) {
    case 3: out = RGBA{(uint8_t)(hx(0, 1) * 17), (uint8_t)(hx(1, 1) * 17), (uint8_t)(hx(2, 1) * 17), 255}; return true;
    case 6: out = RGBA{(uint8_t)hx(0, 2), (uint8_t)hx(2, 2), (uint8_t)hx(4, 2), 255}; return true;
    case 8: out = RGBA{(uint8_t)hx(0, 2), (uint8_t)hx(2, 2), (uint8_t)hx(4, 2), (uint8_t)hx(6, 2)}; return true;
    case 12: out = RGBA{(uint8_t)hx(0, 2), (uint8_t)hx(4, 2), (uint8_t)hx(8, 2), 255}; return true;
    }
    return false;
}
static inline bool namedColor(const std::string& name, RGBA& out) { // the X11 names themes actually use
    struct N { const char* n; uint32_t rgb; };
    static const N t[] = {
        {"black", 0x000000}, {"white", 0xffffff}, {"red", 0xff0000}, {"green", 0x00ff00}, {"blue", 0x0000ff},
        {"yellow", 0xffff00}, {"cyan", 0x00ffff}, {"magenta", 0xff00ff}, {"gray", 0xbebebe}, {"grey", 0xbebebe},
        {"darkgray", 0xa9a9a9}, {"darkgrey", 0xa9a9a9}, {"dimgray", 0x696969}, {"dimgrey", 0x696969},
        {"lightgray", 0xd3d3d3}, {"lightgrey", 0xd3d3d3}, {"gainsboro", 0xdcdcdc}, {"silver", 0xc0c0c0},
        {"whitesmoke", 0xf5f5f5}, {"snow", 0xfffafa}, {"ivory", 0xfffff0}, {"navy", 0x000080}, {"navyblue", 0x000080},
        {"darkblue", 0x00008b}, {"mediumblue", 0x0000cd}, {"royalblue", 0x4169e1}, {"steelblue", 0x4682b4},
        {"lightblue", 0xadd8e6}, {"skyblue", 0x87ceeb}, {"lightskyblue", 0x87cefa}, {"deepskyblue", 0x00bfff},
        {"dodgerblue", 0x1e90ff}, {"cornflowerblue", 0x6495ed}, {"slateblue", 0x6a5acd}, {"midnightblue", 0x191970},
        {"lightsteelblue", 0xb0c4de}, {"teal", 0x008080}, {"darkcyan", 0x008b8b}, {"turquoise", 0x40e0d0},
        {"darkgreen", 0x006400}, {"forestgreen", 0x228b22}, {"limegreen", 0x32cd32}, {"seagreen", 0x2e8b57},
        {"olive", 0x808000}, {"darkred", 0x8b0000}, {"firebrick", 0xb22222}, {"maroon", 0xb03060}, {"crimson", 0xdc143c},
        {"tomato", 0xff6347}, {"orangered", 0xff4500}, {"orange", 0xffa500}, {"darkorange", 0xff8c00}, {"gold", 0xffd700},
        {"khaki", 0xf0e68c}, {"tan", 0xd2b48c}, {"brown", 0xa52a2a}, {"sienna", 0xa0522d}, {"chocolate", 0xd2691e},
        {"beige", 0xf5f5dc}, {"wheat", 0xf5deb3}, {"pink", 0xffc0cb}, {"hotpink", 0xff69b4}, {"purple", 0xa020f0},
        {"violet", 0xee82ee}, {"orchid", 0xda70d6}, {"plum", 0xdda0dd}, {"indigo", 0x4b0082}, {"slategray", 0x708090},
        {"slategrey", 0x708090}, {"lightslategray", 0x778899}, {"darkslategray", 0x2f4f4f}, {"darkslategrey", 0x2f4f4f}};
    std::string n = lower(name);
    n.erase(std::remove(n.begin(), n.end(), ' '), n.end());
    if (n == "transparent" || n == "none") { out = RGBA{0, 0, 0, 0}; return true; }
    if (n.size() > 4 && (n.compare(0, 4, "gray") == 0 || n.compare(0, 4, "grey") == 0) && isdigit((unsigned char)n[4])) {
        int v = std::clamp(atoi(n.c_str() + 4), 0, 100) * 255 / 100;
        out = RGBA{(uint8_t)v, (uint8_t)v, (uint8_t)v, 255}; return true;
    }
    for (const N& e : t)
        if (n == e.n) { out = RGBA{(uint8_t)(e.rgb >> 16), (uint8_t)(e.rgb >> 8), (uint8_t)e.rgb, 255}; return true; }
    return false;
}
static inline bool parseColor(const std::string& s, RGBA& out) {
    std::string t = trim(s);
    if (t.compare(0, 4, "rgb:") == 0) { // X11 rgb:RR/GG/BB
        unsigned r, g, b;
        if (sscanf(t.c_str() + 4, "%2x/%2x/%2x", &r, &g, &b) == 3) { out = RGBA{(uint8_t)r, (uint8_t)g, (uint8_t)b, 255}; return true; }
    }
    return parseHex(t, out) || namedColor(t, out);
}

typedef std::map<std::string, RGBA> ColorMap;

// GTK3 CSS colour expressions: #hex, rgb()/rgba(), @name, shade(), mix(), alpha(), lighter(), darker()
struct CssColors {
    std::map<std::string, std::string> raw;
    static std::vector<std::string> args(const std::string& s) {
        std::vector<std::string> v; int depth = 0; std::string cur;
        for (char c : s) {
            if (c == '(') depth++;
            if (c == ')') depth--;
            if (c == ',' && depth == 0) { v.push_back(trim(cur)); cur.clear(); } else cur += c;
        }
        if (!trim(cur).empty()) v.push_back(trim(cur));
        return v;
    }
    bool eval(std::string e, RGBA& out, int depth = 0) const {
        e = trim(e);
        if (e.empty() || depth > 24) return false;
        if (e[0] == '#') return parseHex(e, out);
        if (e[0] == '@') {
            auto it = raw.find(e.substr(1));
            return it != raw.end() && eval(it->second, out, depth + 1);
        }
        size_t p = e.find('(');
        if (p != std::string::npos && e.back() == ')') {
            std::string fn = lower(trim(e.substr(0, p)));
            auto a = args(e.substr(p + 1, e.size() - p - 2));
            auto num = [](const std::string& s, double full) {
                double v = atof(s.c_str());
                return s.find('%') != std::string::npos ? v * full / 100.0 : v;
            };
            if ((fn == "rgb" || fn == "rgba") && a.size() >= 3) {
                out.r = (uint8_t)std::clamp(num(a[0], 255), 0.0, 255.0);
                out.g = (uint8_t)std::clamp(num(a[1], 255), 0.0, 255.0);
                out.b = (uint8_t)std::clamp(num(a[2], 255), 0.0, 255.0);
                out.a = a.size() > 3 ? (uint8_t)std::clamp(num(a[3], 1) * 255, 0.0, 255.0) : 255;
                return true;
            }
            RGBA c1, c2;
            if (fn == "shade" && a.size() == 2 && eval(a[0], c1, depth + 1)) { out = shade(c1, atof(a[1].c_str())); return true; }
            if (fn == "lighter" && a.size() == 1 && eval(a[0], c1, depth + 1)) { out = shade(c1, 1.3); return true; }
            if (fn == "darker" && a.size() == 1 && eval(a[0], c1, depth + 1)) { out = shade(c1, 0.7); return true; }
            if (fn == "alpha" && a.size() == 2 && eval(a[0], c1, depth + 1)) {
                out = c1; out.a = (uint8_t)std::clamp(c1.a * atof(a[1].c_str()), 0.0, 255.0); return true;
            }
            if (fn == "mix" && a.size() == 3 && eval(a[0], c1, depth + 1) && eval(a[1], c2, depth + 1)) {
                out = mix(c1, c2, atof(a[2].c_str())); return true;
            }
            return false;
        }
        return namedColor(e, out);
    }
    void load(const std::string& path, int depth = 0) {
        std::string s;
        if (depth > 8 || !platReadFile(path, s)) return;
        s = stripCComments(s);
        std::string dir = dirName(path) + "/";
        for (size_t i = 0; (i = s.find('@', i)) != std::string::npos; i++) {
            if (s.compare(i, 7, "@import") == 0) {
                size_t e = s.find(';', i);
                if (e == std::string::npos) break;
                std::string v = s.substr(i + 7, e - i - 7);
                size_t q1 = v.find_first_of("\"'"), q2 = v.find_last_of("\"'");
                if (q1 != std::string::npos && q2 > q1) {
                    std::string f = v.substr(q1 + 1, q2 - q1 - 1);
                    if (f.find("resource:") == std::string::npos) load(dir + f, depth + 1);
                }
            } else if (s.compare(i, 13, "@define-color") == 0) {
                size_t e = s.find(';', i);
                if (e == std::string::npos) break;
                std::string v = trim(s.substr(i + 13, e - i - 13));
                size_t sp = v.find_first_of(" \t\r\n");
                if (sp != std::string::npos) raw[v.substr(0, sp)] = trim(v.substr(sp));
            }
        }
    }
};

// GTK2: gtk-color-scheme = "bg_color:#ededed\nfg_color:#000000\n..."
static inline void loadGtk2Colors(const std::string& path, ColorMap& out) {
    std::string s;
    if (!platReadFile(path, s)) return;
    for (size_t i = 0; (i = s.find("\\n", i)) != std::string::npos;) s.replace(i, 2, "\n");
    for (size_t i = 0; (i = s.find(':', i)) != std::string::npos; i++) {
        size_t b = i;
        while (b > 0 && (isalnum((unsigned char)s[b - 1]) || s[b - 1] == '_')) b--;
        size_t v = i + 1;
        while (v < s.size() && (s[v] == ' ' || s[v] == '\t')) v++;
        if (b == i || v >= s.size() || s[v] != '#') continue;
        size_t e = v + 1;
        while (e < s.size() && isxdigit((unsigned char)s[e])) e++;
        RGBA c;
        if (parseHex(s.substr(v, e - v), c)) out[s.substr(b, i - b)] = c;
    }
}

// The handful of GTK style colours window-manager themes ask for.
struct GtkPalette {
    ColorMap named; // every colour the GTK theme defines (gtk-color-scheme names and @define-color names)
    RGBA bg{0xf6, 0xf5, 0xf4, 255}, fg{0x2e, 0x34, 0x36, 255}, base{255, 255, 255, 255}, text{0, 0, 0, 255};
    RGBA sel{0x35, 0x84, 0xe4, 255}, selfg{255, 255, 255, 255};
    bool found = false;
    RGBA pick(std::initializer_list<const char*> names, RGBA def) const {
        for (const char* n : names) {
            auto it = named.find(n);
            if (it != named.end() && it->second.a > 0) { RGBA c = mix(def, it->second, it->second.a / 255.0); c.a = 255; return c; }
        }
        return def;
    }
    void load(const std::string& dir) {
        loadGtk2Colors(dir + "/gtk-2.0/gtkrc", named);
        CssColors css;
        for (const char* v : {"/gtk-3.0/gtk.css", "/gtk-3.20/gtk.css", "/gtk-3.24/gtk.css", "/gtk-4.0/gtk.css"})
            if (platIsFile(dir + v)) { css.load(dir + v); break; }
        for (auto& kv : css.raw) {
            RGBA c;
            if (css.eval(kv.second, c)) named[kv.first] = c;
        }
        found = !named.empty();
        bg = pick({"theme_bg_color", "bg_color"}, bg); fg = pick({"theme_fg_color", "fg_color"}, fg);
        base = pick({"theme_base_color", "base_color"}, base); text = pick({"theme_text_color", "text_color"}, text);
        sel = pick({"theme_selected_bg_color", "selected_bg_color"}, sel);
        selfg = pick({"theme_selected_fg_color", "selected_fg_color"}, selfg);
    }
    // gtk:bg[NORMAL] style lookups (component and state already lower-cased)
    RGBA style(const std::string& comp, const std::string& state) const {
        RGBA b = state == "selected" ? sel : state == "active" ? shade(bg, 0.9) : state == "prelight" ? shade(bg, 1.05) : bg;
        RGBA f = state == "selected" ? selfg : state == "insensitive" ? mix(fg, bg, 0.5) : fg;
        if (comp == "bg") return b;
        if (comp == "fg") return f;
        if (comp == "base") return state == "selected" ? sel : base;
        if (comp == "text") return state == "selected" ? selfg : state == "insensitive" ? mix(text, base, 0.5) : text;
        if (comp == "text_aa") return mix(text, base, 0.5);
        if (comp == "light") return shade(b, 1.3);
        if (comp == "dark") return shade(b, 0.7);
        if (comp == "mid") return mix(shade(b, 1.3), shade(b, 0.7), 0.5);
        return b;
    }
};

// ------------------------------------------------------------ XPM and XBM ---

static inline bool parseXpm(const std::string& src, const ColorMap& symbolic, Image& out) {
    std::string s = stripCComments(src);
    std::vector<std::string> strs;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '"') continue;
        std::string cur;
        for (i++; i < s.size() && s[i] != '"'; i++) {
            if (s[i] == '\\' && i + 1 < s.size()) i++;
            cur += s[i];
        }
        strs.push_back(cur);
    }
    if (strs.empty()) return false;
    int w = 0, h = 0, nc = 0, cpp = 0;
    if (sscanf(strs[0].c_str(), "%d %d %d %d", &w, &h, &nc, &cpp) != 4) return false;
    if (w <= 0 || h <= 0 || nc <= 0 || cpp <= 0 || cpp > 4 || w > 4096 || h > 4096) return false;
    if ((int)strs.size() < 1 + nc + h) return false;
    std::unordered_map<std::string, uint32_t> pal;
    for (int i = 0; i < nc; i++) {
        const std::string& l = strs[1 + i];
        if ((int)l.size() < cpp) return false;
        std::string key = l.substr(0, cpp), cval, sval, *cur = nullptr;
        size_t p = cpp;
        while (p < l.size()) {
            while (p < l.size() && isspace((unsigned char)l[p])) p++;
            size_t e = p;
            while (e < l.size() && !isspace((unsigned char)l[e])) e++;
            std::string tok = l.substr(p, e - p);
            p = e;
            if (tok.empty()) break;
            if (tok == "c") cur = &cval;
            else if (tok == "s") cur = &sval;
            else if (tok == "m" || tok == "g" || tok == "g4") cur = nullptr;
            else if (cur) { if (!cur->empty()) *cur += ' '; *cur += tok; }
        }
        RGBA c{0, 0, 0, 0};
        auto it = symbolic.find(sval);
        if (!sval.empty() && it != symbolic.end()) c = it->second;
        else if (!cval.empty() && !parseColor(cval, c)) c = RGBA{128, 128, 128, 255};
        pal[key] = premul(c);
    }
    out.alloc(w, h);
    for (int y = 0; y < h; y++) {
        const std::string& row = strs[1 + nc + y];
        for (int x = 0; x < w && (x + 1) * cpp <= (int)row.size(); x++) {
            auto it = pal.find(row.substr((size_t)x * cpp, cpp));
            if (it != pal.end()) out.px[(size_t)y * w + x] = it->second;
        }
    }
    return true;
}

struct Bitmask { int w = 0, h = 0; std::vector<uint8_t> bits; bool ok() const { return w > 0 && h > 0; } };
static inline bool parseXbm(const std::string& src, Bitmask& out) {
    std::string s = stripCComments(src);
    int w = 0, h = 0;
    for (const std::string& line : splitLines(s)) {
        char name[256]; int v;
        if (sscanf(line.c_str(), " #define %255s %d", name, &v) == 2) {
            std::string n = name;
            if (n.size() >= 6 && n.compare(n.size() - 6, 6, "_width") == 0) w = v;
            else if (n.size() >= 7 && n.compare(n.size() - 7, 7, "_height") == 0) h = v;
        }
    }
    size_t brace = s.find('{');
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || brace == std::string::npos) return false;
    std::vector<int> bytes;
    for (size_t i = brace + 1; i < s.size() && s[i] != '}';) {
        if (isdigit((unsigned char)s[i])) { char* e; bytes.push_back((int)strtol(s.c_str() + i, &e, 0)); i = e - s.c_str(); }
        else i++;
    }
    int rowBytes = (w + 7) / 8;
    if ((int)bytes.size() < rowBytes * h) return false;
    out.w = w; out.h = h; out.bits.assign((size_t)w * h, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) out.bits[(size_t)y * w + x] = (bytes[y * rowBytes + x / 8] >> (x % 8)) & 1;
    return true;
}

// ------------------------------------------------------------- tiny XML ---

struct XNode {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<XNode> kids;
    const std::string* attr(const char* n) const {
        for (auto& a : attrs) if (a.first == n) return &a.second;
        return nullptr;
    }
    std::string get(const char* n, const std::string& def = std::string()) const {
        const std::string* a = attr(n);
        return a ? *a : def;
    }
};
static inline std::string xmlUnescape(const std::string& s) {
    if (s.find('&') == std::string::npos) return s;
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '&') { o += s[i]; continue; }
        size_t e = s.find(';', i);
        std::string ent = e == std::string::npos ? std::string() : s.substr(i + 1, e - i - 1);
        if (ent == "lt") o += '<'; else if (ent == "gt") o += '>'; else if (ent == "amp") o += '&';
        else if (ent == "quot") o += '"'; else if (ent == "apos") o += '\'';
        else { o += s[i]; continue; }
        i = e;
    }
    return o;
}
static inline bool parseXml(const std::string& s, XNode& root) {
    std::vector<XNode*> stack{&root};
    size_t i = 0, n = s.size();
    while (i < n) {
        size_t lt = s.find('<', i);
        if (lt == std::string::npos) break;
        if (s.compare(lt, 4, "<!--") == 0) { size_t e = s.find("-->", lt + 4); if (e == std::string::npos) break; i = e + 3; continue; }
        if (s.compare(lt, 2, "<?") == 0) { size_t e = s.find("?>", lt + 2); if (e == std::string::npos) break; i = e + 2; continue; }
        if (s.compare(lt, 2, "<!") == 0) { size_t e = s.find('>', lt + 2); if (e == std::string::npos) break; i = e + 1; continue; }
        if (s.compare(lt, 2, "</") == 0) {
            size_t e = s.find('>', lt);
            if (e == std::string::npos) break;
            if (stack.size() > 1) stack.pop_back();
            i = e + 1; continue;
        }
        size_t p = lt + 1;
        auto isName = [](char c) { return isalnum((unsigned char)c) || c == '_' || c == '-' || c == ':' || c == '.'; };
        size_t ns = p;
        while (p < n && isName(s[p])) p++;
        XNode node; node.name = s.substr(ns, p - ns);
        bool selfClose = false;
        while (p < n) {
            while (p < n && isspace((unsigned char)s[p])) p++;
            if (p >= n) break;
            if (s[p] == '/') { selfClose = true; p++; continue; }
            if (s[p] == '>') { p++; break; }
            size_t as = p;
            while (p < n && isName(s[p])) p++;
            std::string an = s.substr(as, p - as);
            while (p < n && isspace((unsigned char)s[p])) p++;
            if (p < n && s[p] == '=') {
                p++;
                while (p < n && isspace((unsigned char)s[p])) p++;
                if (p < n && (s[p] == '"' || s[p] == '\'')) {
                    char q = s[p++]; size_t vs = p;
                    while (p < n && s[p] != q) p++;
                    node.attrs.push_back({an, xmlUnescape(s.substr(vs, p - vs))});
                    if (p < n) p++;
                }
            } else if (an.empty()) p++; // stray character: skip it
        }
        stack.back()->kids.push_back(std::move(node));
        if (!selfClose) stack.push_back(&stack.back()->kids.back());
        i = p;
    }
    return !root.kids.empty();
}


// ------------------------------------------------------------ minimal SVG ---
// Enough of SVG for the flat icon assets window themes ship: filled <path>,
// <rect>, <circle>, <ellipse>, <polygon> with solid colours. No strokes,
// gradients, transforms or text.

struct SvgShape { std::vector<std::vector<std::pair<double, double>>> contours; RGBA fill; bool evenOdd = false; };
static inline void svgArc(std::vector<std::pair<double, double>>& pts, double x0, double y0, double rx, double ry, double phiDeg,
                          bool large, bool sweep, double x, double y) {
    const double PI = 3.14159265358979323846;
    if (rx == 0 || ry == 0) { pts.push_back({x, y}); return; }
    rx = std::fabs(rx); ry = std::fabs(ry);
    double phi = phiDeg * PI / 180, cp = std::cos(phi), sp = std::sin(phi);
    double dx = (x0 - x) / 2, dy = (y0 - y) / 2, x1 = cp * dx + sp * dy, y1 = -sp * dx + cp * dy;
    double lam = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
    if (lam > 1) { rx *= std::sqrt(lam); ry *= std::sqrt(lam); }
    double num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    double co = den == 0 ? 0 : std::sqrt(std::max(0.0, num / den)) * (large == sweep ? -1 : 1);
    double cxp = co * rx * y1 / ry, cyp = -co * ry * x1 / rx;
    double cx = cp * cxp - sp * cyp + (x0 + x) / 2, cy = sp * cxp + cp * cyp + (y0 + y) / 2;
    double t1 = std::atan2((y1 - cyp) / ry, (x1 - cxp) / rx), t2 = std::atan2((-y1 - cyp) / ry, (-x1 - cxp) / rx), dt = t2 - t1;
    if (sweep && dt < 0) dt += 2 * PI;
    if (!sweep && dt > 0) dt -= 2 * PI;
    int n = std::max(4, (int)std::ceil(std::fabs(dt) / (PI / 16)));
    for (int i = 1; i <= n; i++) {
        double t = t1 + dt * i / n, ex = rx * std::cos(t), ey = ry * std::sin(t);
        pts.push_back({cp * ex - sp * ey + cx, sp * ex + cp * ey + cy});
    }
}
static inline void svgPath(const std::string& d, SvgShape& sh) {
    const char* p = d.c_str();
    std::vector<std::pair<double, double>> cur;
    double x = 0, y = 0, sx = 0, sy = 0, lcx = 0, lcy = 0;
    char cmd = 0, last = 0;
    auto num = [&](double& out) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        char* e; out = strtod(p, &e);
        if (e == p) return false;
        p = e; return true;
    };
    auto flag = [&](bool& out) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (*p != '0' && *p != '1') return false;
        out = *p++ == '1'; return true;
    };
    auto flush = [&]() { if (cur.size() > 2) sh.contours.push_back(cur); cur.clear(); };
    auto bez = [&](double x1, double y1, double x2, double y2, double x3, double y3) {
        for (int i = 1; i <= 12; i++) {
            double t = i / 12.0, u = 1 - t;
            cur.push_back({u * u * u * x + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x3,
                           u * u * u * y + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y3});
        }
    };
    for (int guard = 0; guard < 100000; guard++) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (!*p) break;
        if (isalpha((unsigned char)*p)) cmd = *p++;
        else if (!cmd) break;
        else if (cmd == 'M') cmd = 'L'; else if (cmd == 'm') cmd = 'l';
        bool rel = islower((unsigned char)cmd);
        double a, b, c, e, f, g;
        switch (toupper(cmd)) {
        case 'M': if (!num(a) || !num(b)) return; flush(); x = rel ? x + a : a; y = rel ? y + b : b; sx = x; sy = y; cur.push_back({x, y}); break;
        case 'L': if (!num(a) || !num(b)) return; x = rel ? x + a : a; y = rel ? y + b : b; cur.push_back({x, y}); break;
        case 'H': if (!num(a)) return; x = rel ? x + a : a; cur.push_back({x, y}); break;
        case 'V': if (!num(a)) return; y = rel ? y + a : a; cur.push_back({x, y}); break;
        case 'C': if (!num(a) || !num(b) || !num(c) || !num(e) || !num(f) || !num(g)) return;
            if (rel) { a += x; b += y; c += x; e += y; f += x; g += y; }
            bez(a, b, c, e, f, g); lcx = c; lcy = e; x = f; y = g; break;
        case 'S': if (!num(c) || !num(e) || !num(f) || !num(g)) return;
            if (rel) { c += x; e += y; f += x; g += y; }
            a = toupper(last) == 'C' || toupper(last) == 'S' ? 2 * x - lcx : x; b = toupper(last) == 'C' || toupper(last) == 'S' ? 2 * y - lcy : y;
            bez(a, b, c, e, f, g); lcx = c; lcy = e; x = f; y = g; break;
        case 'Q': if (!num(a) || !num(b) || !num(f) || !num(g)) return;
            if (rel) { a += x; b += y; f += x; g += y; }
            bez(x + 2.0 / 3 * (a - x), y + 2.0 / 3 * (b - y), f + 2.0 / 3 * (a - f), g + 2.0 / 3 * (b - g), f, g); lcx = a; lcy = b; x = f; y = g; break;
        case 'T': if (!num(f) || !num(g)) return;
            if (rel) { f += x; g += y; }
            a = toupper(last) == 'Q' || toupper(last) == 'T' ? 2 * x - lcx : x; b = toupper(last) == 'Q' || toupper(last) == 'T' ? 2 * y - lcy : y;
            bez(x + 2.0 / 3 * (a - x), y + 2.0 / 3 * (b - y), f + 2.0 / 3 * (a - f), g + 2.0 / 3 * (b - g), f, g); lcx = a; lcy = b; x = f; y = g; break;
        case 'A': { bool lg, sw; if (!num(a) || !num(b) || !num(c) || !flag(lg) || !flag(sw) || !num(f) || !num(g)) return;
            if (rel) { f += x; g += y; }
            svgArc(cur, x, y, a, b, c, lg, sw, f, g); x = f; y = g; break; }
        case 'Z': flush(); x = sx; y = sy; cur.push_back({x, y}); cmd = 0; break;
        default: return;
        }
        last = cmd ? cmd : 'Z';
    }
    flush();
}
static inline bool loadSvg(const std::string& text, Image& out) {
    XNode doc;
    if (!parseXml(text, doc)) return false;
    const XNode* svg = nullptr;
    for (const XNode& n : doc.kids) if (n.name == "svg") svg = &n;
    if (!svg) return false;
    double vb[4] = {0, 0, 0, 0}, w = atof(svg->get("width", "0").c_str()), h = atof(svg->get("height", "0").c_str());
    std::string vbs = svg->get("viewBox");
    for (char& ch : vbs) if (ch == ',') ch = ' ';
    if (sscanf(vbs.c_str(), "%lf %lf %lf %lf", &vb[0], &vb[1], &vb[2], &vb[3]) != 4) { vb[0] = vb[1] = 0; vb[2] = w; vb[3] = h; }
    if (w <= 0) w = vb[2];
    if (h <= 0) h = vb[3];
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048 || vb[2] <= 0 || vb[3] <= 0) return false;
    std::vector<SvgShape> shapes;
    struct Walk {
        std::vector<SvgShape>& shapes;
        static std::string styleProp(const XNode& n, const char* prop) {
            std::string st = n.get("style"), key = std::string(prop) + ":";
            for (size_t pos = 0; pos < st.size();) {
                size_t e = st.find(';', pos);
                if (e == std::string::npos) e = st.size();
                std::string item = trim(st.substr(pos, e - pos));
                if (item.compare(0, key.size(), key) == 0) return trim(item.substr(key.size()));
                pos = e + 1;
            }
            return n.get(prop);
        }
        void go(const XNode& n, RGBA fill, bool none, double opacity) {
            std::string f = styleProp(n, "fill");
            if (!f.empty()) { if (f == "none") none = true; else { RGBA c; if (parseColor(f, c)) { fill = c; none = false; } } }
            for (const char* op : {"opacity", "fill-opacity"}) { std::string o = styleProp(n, op); if (!o.empty()) opacity *= atof(o.c_str()); }
            if (n.name == "defs" || n.name == "metadata" || n.name == "clipPath" || n.name == "mask") return;
            SvgShape sh; sh.fill = fill; sh.fill.a = (uint8_t)std::clamp(fill.a * opacity, 0.0, 255.0);
            sh.evenOdd = styleProp(n, "fill-rule") == "evenodd";
            auto A = [&](const char* a) { return atof(n.get(a, "0").c_str()); };
            if (n.name == "path") svgPath(n.get("d"), sh);
            else if (n.name == "rect") {
                double x = A("x"), y = A("y"), w = A("width"), h = A("height");
                sh.contours.push_back({{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}});
            } else if (n.name == "circle" || n.name == "ellipse") {
                double cx = A("cx"), cy = A("cy"), rx = n.name == "circle" ? A("r") : A("rx"), ry = n.name == "circle" ? A("r") : A("ry");
                std::vector<std::pair<double, double>> c;
                for (int i = 0; i < 64; i++) c.push_back({cx + rx * std::cos(i * 3.14159265358979 / 32), cy + ry * std::sin(i * 3.14159265358979 / 32)});
                sh.contours.push_back(c);
            } else if (n.name == "polygon") {
                std::string pts = n.get("points"); const char* p = pts.c_str(); std::vector<std::pair<double, double>> c;
                for (;;) {
                    char* e; while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
                    double x = strtod(p, &e); if (e == p) break; p = e;
                    while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
                    double y = strtod(p, &e); if (e == p) break; p = e;
                    c.push_back({x, y});
                }
                sh.contours.push_back(c);
            }
            if (!sh.contours.empty() && !none && sh.fill.a) shapes.push_back(std::move(sh));
            for (const XNode& k : n.kids) go(k, fill, none, opacity);
        }
    } walk{shapes};
    walk.go(*svg, RGBA{0, 0, 0, 255}, false, 1.0);
    int W = (int)std::lround(w), H = (int)std::lround(h);
    out.alloc(W, H);
    double sx = vb[2] / W, sy = vb[3] / H;
    for (const SvgShape& sh : shapes) {
        uint32_t pm = premul(sh.fill);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                int cov = 0;
                for (int j = 0; j < 4; j++)
                    for (int i = 0; i < 4; i++) {
                        double px = vb[0] + (x + (i + 0.5) / 4) * sx, py = vb[1] + (y + (j + 0.5) / 4) * sy;
                        int wind = 0, cross = 0;
                        for (auto& c : sh.contours)
                            for (size_t e = 0, m = c.size(); e < m; e++) {
                                auto& a = c[e]; auto& b = c[(e + 1) % m];
                                if ((a.second <= py) == (b.second <= py)) continue;
                                double xi = a.first + (py - a.second) * (b.first - a.first) / (b.second - a.second);
                                if (xi > px) { cross++; wind += b.second > a.second ? 1 : -1; }
                            }
                        if (sh.evenOdd ? (cross & 1) : wind != 0) cov++;
                    }
                if (cov) { uint32_t& d = out.px[(size_t)y * W + x]; d = over(d, scale8(pm, cov * 255 / 16)); }
            }
    }
    return true;
}
static inline bool loadImageAny(const std::string& path, Image& out) {
    if (path.size() > 4 && lower(path.substr(path.size() - 4)) == ".svg") {
        std::string s;
        return platReadFile(path, s) && loadSvg(s, out);
    }
    return platLoadImage(path, out);
}

// ------------------------------------------------------- engine interface ---

enum Part { P_NONE, P_BORDER, P_CAPTION, P_ICON, P_MIN, P_MAX, P_CLOSE, P_L, P_R, P_T, P_TL, P_TR, P_B, P_BL, P_BR };

// What the window manager knows about one window. All rectangles are in canvas (device) pixels.
struct FrameIn {
    int dpi = 96;
    int nativeTitleH = 0; // height of the native caption that must end up covered
    IRect inner;          // the hole: everything inside is the window's own content
    IRect nativeVis;      // visible bounds of the native frame
    bool active = false, maximized = false, tool = false, rtl = false, rtlReading = false, resizable = false;
    bool hasIcon = false, hasMinMax = false, hasClose = false, minEn = false, maxEn = false, closeEn = true;
    std::wstring title;
    void* icon = nullptr;
    int hover = P_NONE, pressed = P_NONE; // button under the mouse / held down
};
// What a theme engine decides: where the frame and its controls go. Empty rect = not present.
struct FrameOut {
    IRect outer, rIcon, rMin, rMax, rClose;
    int v[8] = {0}; // engine-private layout values carried from layout() to draw()
    const void* priv = nullptr;
};
// Where a frame would like real glass (blur + tint) behind it. The host is free to ignore this;
// if it does provide a blurred backdrop it says so with setBlurBacked(true) and the engine then
// leaves those pixels translucent instead of painting an opaque tint over them.
struct GlassSpec {
    bool on = false;      // this frame wants glass behind it
    int radius = 0;       // outer corner radius, device pixels (0 = square corners)
    RGBA tint{0, 0, 0, 0}; // the colour the frame's glass is tinted with
};
struct GpuFrame; // fxgpu.h
struct Engine {
    virtual ~Engine() {}
    virtual const char* kind() const = 0;
    virtual void layout(const FrameIn& in, FrameOut& out) = 0;
    virtual void draw(const Surface& s, const FrameIn& in, const FrameOut& out) = 0;
    virtual GlassSpec glass(const FrameIn&, const FrameOut&) const { return GlassSpec(); }
    virtual void setBlurBacked(bool) {}
    // Surfaces the applications mark as acrylic / Mica should be filled with this theme's glass,
    // not with the system's own idea of it. Only themes that have glass to offer say yes.
    virtual bool wantsGlassBackdrop() const { return false; }
    // Describe a frame for the GPU compositor (fxgpu.h): shape, glass and the images to draw, instead
    // of drawing it. Engines that can be drawn that way return true and supply their image atlas.
    virtual bool gpuDescribe(const FrameIn&, const FrameOut&, GpuFrame&) { return false; }
    virtual const Image* gpuAtlas() const { return nullptr; }
};

// Borders must at least cover the native visible frame.
static inline void coverNative(const FrameIn& in, int& bl, int& br, int& bb) {
    if (in.maximized) { bl = br = bb = 0; return; }
    bl = std::max(bl, in.inner.l - in.nativeVis.l); br = std::max(br, in.nativeVis.r - in.inner.r);
    bb = std::max(bb, in.nativeVis.b - in.inner.b);
}
static inline IRect mirrorX(const IRect& r, const IRect& within) {
    if (r.empty()) return r;
    return IRect{within.l + within.r - r.r, r.t, within.l + within.r - r.l, r.b};
}
// Integer zoom for themes authored in 96-dpi pixels (Metacity, Openbox).
static inline int zoomFor(int dpi) { return std::max(1, (int)std::floor(dpi / 96.0 + 0.25)); }

// Simple vector glyphs for themes that ship none.
static inline void drawGlyph(const Surface& s, int part, IRect r, RGBA c, double ds, bool maximized) {
    uint32_t pm = premul(c);
    int th = std::max(1, (int)std::floor(ds));
    int h = std::max(2, (int)std::min<double>(5.0 * ds, r.h() * 0.22));
    int cx = (r.l + r.r) / 2, cy = (r.t + r.b) / 2, x0 = cx - h, y0 = cy - h, d = h * 2;
    if (part == P_MIN) fill(s, IRect{x0, cy, x0 + d + 1, cy + th}, pm);
    else if (part == P_MAX && !maximized) outlineRect(s, IRect{x0, y0, x0 + d + 1, y0 + d + 1}, pm, th);
    else if (part == P_MAX) {
        int o = std::max(2, d / 4);
        outlineRect(s, IRect{x0, y0 + o, x0 + d + 1 - o, y0 + d + 1}, pm, th);
        fill(s, IRect{x0 + o, y0, x0 + d + 1, y0 + th}, pm);
        fill(s, IRect{x0 + d + 1 - th, y0, x0 + d + 1, y0 + d + 1 - o}, pm);
        fill(s, IRect{x0 + o, y0, x0 + o + th, y0 + o}, pm);
        fill(s, IRect{x0 + d + 1 - o, y0 + d + 1 - o - th, x0 + d + 1, y0 + d + 1 - o}, pm);
    } else {
        aaLine(s, x0 + 0.5, y0 + 0.5, x0 + d + 0.5, y0 + d + 0.5, th + 0.2, pm);
        aaLine(s, x0 + 0.5, y0 + d + 0.5, x0 + d + 0.5, y0 + 0.5, th + 0.2, pm);
    }
}
