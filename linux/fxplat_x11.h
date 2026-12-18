// fxplat_x11.h - the plat*() hooks for Linux: files, PNG decoding and text, all through cairo.
// (Pango is deliberately not used: cairo's own text API with fontconfig is enough for title bars.)
#pragma once
#include "../fxcore.h"
#include <cairo.h>
#include <sys/stat.h>
#include <fstream>
#include <sstream>

static std::string g_fontFamily = "Sans"; // --font overrides
static bool g_darkMode = false, g_darkForced = false;
static int g_fakeBuild = 22621;           // Windows-11-like rounded flat frames; --win10 turns that off

static inline std::string wToUtf8(const std::wstring& w) {
    std::string o;
    for (wchar_t c : w) {
        uint32_t u = (uint32_t)c;
        if (u < 0x80) o += (char)u;
        else if (u < 0x800) { o += (char)(0xC0 | (u >> 6)); o += (char)(0x80 | (u & 63)); }
        else if (u < 0x10000) { o += (char)(0xE0 | (u >> 12)); o += (char)(0x80 | ((u >> 6) & 63)); o += (char)(0x80 | (u & 63)); }
        else { o += (char)(0xF0 | (u >> 18)); o += (char)(0x80 | ((u >> 12) & 63)); o += (char)(0x80 | ((u >> 6) & 63)); o += (char)(0x80 | (u & 63)); }
    }
    return o;
}
static inline std::wstring utf8ToW(const std::string& s) {
    std::wstring o;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i]; uint32_t u; int n;
        if (c < 0x80) { u = c; n = 1; }
        else if ((c >> 5) == 6) { u = c & 31; n = 2; }
        else if ((c >> 4) == 14) { u = c & 15; n = 3; }
        else if ((c >> 3) == 30) { u = c & 7; n = 4; }
        else { o += L'?'; i++; continue; }
        if (i + n > s.size()) break;
        for (int k = 1; k < n; k++) u = (u << 6) | ((unsigned char)s[i + k] & 63);
        o += (wchar_t)u; i += n;
    }
    return o;
}

bool platReadFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss; ss << f.rdbuf(); out = ss.str();
    struct stat st; return !stat(path.c_str(), &st) && S_ISREG(st.st_mode);
}
bool platIsDir(const std::string& p) { struct stat s; return !stat(p.c_str(), &s) && S_ISDIR(s.st_mode); }
bool platIsFile(const std::string& p) { struct stat s; return !stat(p.c_str(), &s) && S_ISREG(s.st_mode); }

static bool imageFromCairo(cairo_surface_t* sf, Image& out) {
    if (!sf || cairo_surface_status(sf) != CAIRO_STATUS_SUCCESS) { if (sf) cairo_surface_destroy(sf); return false; }
    cairo_surface_flush(sf);
    int w = cairo_image_surface_get_width(sf), h = cairo_image_surface_get_height(sf), st = cairo_image_surface_get_stride(sf);
    const unsigned char* d = cairo_image_surface_get_data(sf);
    out.alloc(w, h); // cairo's ARGB32 is premultiplied native-endian 0xAARRGGBB: exactly our Image format
    for (int y = 0; y < h; y++) memcpy(&out.px[(size_t)y * w], d + (size_t)y * st, (size_t)w * 4);
    cairo_surface_destroy(sf);
    return true;
}
bool platLoadImage(const std::string& path, Image& out) { return imageFromCairo(cairo_image_surface_create_from_png(path.c_str()), out); }
struct PngCursor { const unsigned char* p; size_t n, at; };
bool platDecodeImage(const void* data, size_t size, Image& out) {
    PngCursor pc{(const unsigned char*)data, size, 0};
    auto rd = [](void* c, unsigned char* buf, unsigned len) -> cairo_status_t {
        PngCursor* p = (PngCursor*)c;
        if (p->at + len > p->n) return CAIRO_STATUS_READ_ERROR;
        memcpy(buf, p->p + p->at, len); p->at += len; return CAIRO_STATUS_SUCCESS;
    };
    return imageFromCairo(cairo_image_surface_create_from_png_stream(rd, &pc), out);
}
bool platAccentColor(RGBA&) { return false; }
bool platAppsLight() {
    if (!g_darkForced) {
        g_darkForced = true;
        std::string s; const char* home = getenv("HOME");
        if (home && platReadFile(std::string(home) + "/.config/gtk-3.0/settings.ini", s)) {
            std::string l = s; for (char& c : l) c = (char)tolower((unsigned char)c);
            size_t p = l.find("gtk-application-prefer-dark-theme");
            if (p != std::string::npos) { size_t e = l.find('\n', p); std::string v = l.substr(p, e == std::string::npos ? e : e - p); if (v.find("true") != std::string::npos || v.find("=1") != std::string::npos) g_darkMode = true; }
            p = l.find("gtk-theme-name");
            if (p != std::string::npos) { size_t e = l.find('\n', p); std::string v = l.substr(p, e == std::string::npos ? e : e - p); if (v.find("dark") != std::string::npos) g_darkMode = true; }
        }
    }
    return !g_darkMode;
}
int platWinBuild() { return g_fakeBuild; }

// ---- text
static double fontPx(const FontSpec& f, int dpi) {
    double pt = f.points > 0 ? f.points : (f.tiny ? 8.0 : 9.0);
    return std::max(6.0, pt * dpi / 72.0 * f.scale);
}
static void applyFont(cairo_t* cr, const FontSpec& f, int dpi) {
    std::string fam = f.face ? wToUtf8(f.face) : g_fontFamily;
    cairo_select_font_face(cr, fam.c_str(), CAIRO_FONT_SLANT_NORMAL, f.bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, fontPx(f, dpi));
}
static cairo_t* measureCr() {
    static cairo_surface_t* sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    static cairo_t* cr = cairo_create(sf);
    return cr;
}
int platTextHeight(const FontSpec& f, int dpi) { return (int)std::lround(fontPx(f, dpi) * 1.3); }
int platTextWidth(const std::wstring& s, const FontSpec& f, int dpi) {
    cairo_t* cr = measureCr(); applyFont(cr, f, dpi);
    cairo_text_extents_t te; cairo_text_extents(cr, wToUtf8(s).c_str(), &te);
    return (int)std::ceil(te.x_advance);
}
void platDrawText(Surface& s, const std::wstring& text, const FontSpec& f, int dpi, IRect box, RGBA color, bool) {
    IRect c = isect(box, s.clip);
    if (c.empty() || text.empty() || box.empty()) return;
    cairo_surface_t* sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, box.w(), box.h());
    cairo_t* cr = cairo_create(sf);
    applyFont(cr, f, dpi);
    cairo_font_extents_t fe; cairo_font_extents(cr, &fe);
    std::string u = wToUtf8(text);
    cairo_text_extents_t te; cairo_text_extents(cr, u.c_str(), &te);
    if (te.x_advance > box.w() + 0.5) { // too long: cut and add an ellipsis
        std::wstring t = text;
        while (t.size() > 1) {
            t.pop_back();
            std::string cand = wToUtf8(t) + "\xE2\x80\xA6";
            cairo_text_extents(cr, cand.c_str(), &te);
            if (te.x_advance <= box.w() + 0.5) { u = cand; break; }
        }
    }
    cairo_set_source_rgba(cr, color.r / 255.0, color.g / 255.0, color.b / 255.0, color.a / 255.0);
    cairo_move_to(cr, 0, (box.h() - (fe.ascent + fe.descent)) / 2 + fe.ascent);
    cairo_show_text(cr, u.c_str());
    cairo_destroy(cr);
    cairo_surface_flush(sf);
    int st = cairo_image_surface_get_stride(sf); const unsigned char* d = cairo_image_surface_get_data(sf);
    for (int y = c.t; y < c.b; y++) {
        uint32_t* dst = s.at(c.l, y);
        const uint32_t* src = (const uint32_t*)(d + (size_t)(y - box.t) * st) + (c.l - box.l);
        for (int x = 0; x < c.w(); x++) dst[x] = over(dst[x], src[x]);
    }
    cairo_surface_destroy(sf);
}
// `icon` is an Image* (the window's _NET_WM_ICON, or a generic placeholder)
void platDrawIcon(Surface& s, void* icon, IRect b, int alpha) {
    const Image* im = (const Image*)icon;
    if (im && im->ok()) drawSub(s, *im, IRect{0, 0, im->w, im->h}, b, alpha);
}
