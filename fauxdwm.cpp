// fauxdwm.cpp - a "fake compositor" shell for Windows 10/11.
//
//   * HOST window:    full-screen, click-through. Holds one DWM thumbnail per
//                     visible top-level window, at that window's real offset
//                     and in real z-order, so it re-draws the whole desktop.
//                     For windows that get a themed frame only the content
//                     (everything inside the native frame) is mirrored.
//   * OVERLAY window: full-screen per-pixel-alpha layered window above the
//                     host. Paints the themed frames. Alpha is 0 everywhere
//                     except on frames, so the mouse falls straight through to
//                     the real windows there; on frame pixels the overlay gets
//                     the mouse and manages the window (move/size/min/max/
//                     close/system menu).
//
// Themes (see fxthemes.h): pass a Linux theme directory on the command line.
//   xfwm4/        XFCE pixmap borders (XPM/PNG/simple SVG), incl. xfwm4_hidpi
//   metacity-1/   Metacity / Marco / Muffin XML themes (format 1-3)
//   openbox-3/    Openbox themerc + XBM button masks
//   otherwise     a flat frame in the colours of gtk-3.0/gtk.css or gtk-2.0/gtkrc
// Or pass a Windows Vista aero.msstyles file for the Aero glass frame (fxmsstyles.h).
//
// Usage:   fauxdwm.exe [--engine xfwm4|metacity|openbox|flat|msstyles] [--no-mirror] [--no-crop] [theme-directory | file.msstyles]
// Hotkeys: Ctrl+Alt+F12 quit, Ctrl+Alt+F11 reload theme, Ctrl+Alt+F10 or Ctrl+Alt+Shift+D write a geometry dump to %TEMP%.
//
// Build (MinGW): g++ -O2 -std=c++17 fauxdwm.cpp -o fauxdwm.exe -mwindows -static
//                    -ldwmapi -lgdiplus -lgdi32 -luser32 -lshell32 -lole32 -ladvapi32
// Build (MSVC):  cl /O2 /EHsc /std:c++17 fauxdwm.cpp /link /SUBSYSTEM:WINDOWS
// (fxcore.h, fxthemes.h, fxmetacity.h and fxmsstyles.h must sit next to this file.)

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "fxthemes.h"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <objidl.h>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>
#include <unordered_map>
#include "fxd3d.h"
#include "fxprof.h"
#include "fxwatch.h"

#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#endif

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif
#ifndef EVENT_OBJECT_UNCLOAKED
#define EVENT_OBJECT_UNCLOAKED 0x8018
#endif
#define WM_POPUPSYSTEMMENU 0x0313 // undocumented but stable since Win95
#define WM_APP_SCAN (WM_APP + 1)

// ----------------------------------------------------------------- canvas ---

static uint32_t* g_bits; // the overlay's 32-bit premultiplied DIB, top-down
static int g_cw, g_ch;
static HDC g_memDC;
static HBITMAP g_dib;

static Surface canvasSurface() {
    Surface s; s.px = g_bits; s.stride = g_cw; s.clip = IRect{0, 0, g_cw, g_ch};
    return s;
}
static IRect toI(const RECT& r) { return IRect{r.left, r.top, r.right, r.bottom}; }

// GDI (text, icons) zeroes or mangles the alpha byte. Save and restore it.
struct AlphaGuard {
    IRect r; std::vector<uint8_t> a;
    explicit AlphaGuard(IRect rc) : r(isect(rc, IRect{0, 0, g_cw, g_ch})) {
        if (r.empty()) return;
        GdiFlush();
        a.reserve((size_t)r.w() * r.h());
        for (int y = r.t; y < r.b; y++)
            for (int x = r.l; x < r.r; x++) a.push_back((uint8_t)(g_bits[(size_t)y * g_cw + x] >> 24));
    }
    ~AlphaGuard() {
        if (r.empty()) return;
        GdiFlush();
        size_t i = 0;
        for (int y = r.t; y < r.b; y++)
            for (int x = r.l; x < r.r; x++, i++) {
                uint32_t& p = g_bits[(size_t)y * g_cw + x];
                uint32_t al = a[i];
                if (al == 255) { p |= 0xFF000000; continue; }
                // keep the pixel validly premultiplied where the frame is translucent
                uint32_t rr = std::min((p >> 16) & 255, al), gg = std::min((p >> 8) & 255, al), bb = std::min(p & 255, al);
                p = (al << 24) | (rr << 16) | (gg << 8) | bb;
            }
    }
};

// --------------------------------------------------------- platform hooks ---

static std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
static std::string narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
bool platReadFile(const std::string& path, std::string& out) {
    FILE* f = _wfopen(widen(path).c_str(), L"rb");
    if (!f) return false;
    char buf[65536]; size_t n; out.clear();
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    fclose(f);
    return true;
}
bool platIsDir(const std::string& path) {
    DWORD a = GetFileAttributesW(widen(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
bool platIsFile(const std::string& path) {
    DWORD a = GetFileAttributesW(widen(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool fromBitmap(Gdiplus::Bitmap& bmp, Image& out) {
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;
    int w = (int)bmp.GetWidth(), h = (int)bmp.GetHeight();
    if (w <= 0 || h <= 0) return false;
    Gdiplus::Rect r(0, 0, w, h);
    Gdiplus::BitmapData bd;
    if (bmp.LockBits(&r, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &bd) != Gdiplus::Ok) return false;
    out.alloc(w, h);
    for (int y = 0; y < h; y++) memcpy(&out.px[(size_t)y * w], (BYTE*)bd.Scan0 + (ptrdiff_t)y * bd.Stride, (size_t)w * 4);
    bmp.UnlockBits(&bd);
    return true;
}
bool platLoadImage(const std::string& path, Image& out) {
    Gdiplus::Bitmap bmp(widen(path).c_str());
    return fromBitmap(bmp, out);
}
bool platDecodeImage(const void* data, size_t size, Image& out) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!mem) return false;
    if (void* p = GlobalLock(mem)) { memcpy(p, data, size); GlobalUnlock(mem); }
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(mem, TRUE, &stream)) || !stream) { GlobalFree(mem); return false; }
    bool ok;
    { Gdiplus::Bitmap bmp(stream); ok = fromBitmap(bmp, out); }
    stream->Release();
    return ok;
}
int platWinBuild() {
    typedef LONG (WINAPI* RtlGetVersionFn)(OSVERSIONINFOW*);
    static int build = 0;
    if (!build) {
        OSVERSIONINFOW vi{}; vi.dwOSVersionInfoSize = sizeof vi;
        if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
            if (auto f = (RtlGetVersionFn)(void*)GetProcAddress(nt, "RtlGetVersion")) if (f(&vi) == 0) build = (int)vi.dwBuildNumber;
        if (!build) build = 19045;
    }
    return build;
}
bool platAppsLight() {
    DWORD light = 1, cb = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &cb);
    return light != 0;
}
bool platAccentColor(RGBA& out) {
    DWORD argb = 0; BOOL opaque = FALSE;
    if (FAILED(DwmGetColorizationColor(&argb, &opaque))) return false;
    out = RGBA{(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb, 255};
    return true;
}

// Windows 10 1607+ DPI functions, loaded at startup when present
static HRESULT (WINAPI* pGetDpiForMonitor)(HMONITOR, int, UINT*, UINT*);
static BOOL (WINAPI* pAdjustWindowRectExForDpi)(RECT*, DWORD, BOOL, DWORD, UINT);
static BOOL (WINAPI* pSystemParametersInfoForDpi)(UINT, UINT, void*, UINT, UINT);

// Title fonts: the Windows caption font (per-DPI), optionally bold / small-caption / scaled by the theme.
struct FontInfo { HFONT font; int height; };
static const FontInfo& fontFor(const FontSpec& f, int dpi) {
    static std::map<std::string, FontInfo> cache;
    static NONCLIENTMETRICSW ncm; static int sysDpi;
    if (!sysDpi) {
        ncm.cbSize = sizeof ncm;
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
        HDC dc = GetDC(nullptr); sysDpi = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(nullptr, dc);
        if (!sysDpi) sysDpi = 96;
    }
    std::string key = std::to_string(dpi) + "/" + std::to_string(std::lround(f.scale * 1000)) + (f.bold ? "b" : "n") + (f.tiny ? "t" : "r");
    if (f.face) key += "/" + narrow(f.face) + "/" + std::to_string(std::lround(f.points * 10));
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    LOGFONTW lf = f.tiny ? ncm.lfSmCaptionFont : ncm.lfCaptionFont;
    NONCLIENTMETRICSW nd{};
    nd.cbSize = sizeof nd;
    if (pSystemParametersInfoForDpi && pSystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof nd, &nd, 0, (UINT)dpi)) {
        // the exact caption font Windows itself uses at this DPI
        lf = f.tiny ? nd.lfSmCaptionFont : nd.lfCaptionFont;
        lf.lfHeight = -std::max(6, (int)std::lround(std::abs(lf.lfHeight) * f.scale));
    } else lf.lfHeight = -std::max(6, (int)std::lround(std::abs(lf.lfHeight) * (double)dpi / sysDpi * f.scale));
    if (f.face && *f.face) { // a particular typeface (XP styles)
        wcsncpy(lf.lfFaceName, f.face, LF_FACESIZE - 1);
        if (f.points > 0) lf.lfHeight = -std::max(6, (int)std::lround(f.points * dpi / 72.0 * f.scale));
        lf.lfWeight = f.bold ? FW_BOLD : FW_NORMAL; lf.lfItalic = 0;
    }
    lf.lfQuality = CLEARTYPE_QUALITY;
    if (f.bold) lf.lfWeight = FW_BOLD;
    FontInfo fi{CreateFontIndirectW(&lf), 0};
    HGDIOBJ old = SelectObject(g_memDC, fi.font);
    TEXTMETRICW tm{};
    GetTextMetricsW(g_memDC, &tm);
    SelectObject(g_memDC, old);
    fi.height = tm.tmHeight;
    return cache[key] = fi;
}
int platTextHeight(const FontSpec& f, int dpi) { return fontFor(f, dpi).height; }
int platTextWidth(const std::wstring& s, const FontSpec& f, int dpi) {
    if (s.empty()) return 0;
    HGDIOBJ old = SelectObject(g_memDC, fontFor(f, dpi).font);
    SIZE sz{0, 0};
    GetTextExtentPoint32W(g_memDC, s.c_str(), (int)s.size(), &sz);
    SelectObject(g_memDC, old);
    return sz.cx;
}
void platDrawText(Surface& s, const std::wstring& text, const FontSpec& f, int dpi, IRect box, RGBA color, bool rtlReading) {
    IRect clip = isect(box, s.clip);
    if (s.px != g_bits || clip.empty() || text.empty()) return; // GDI can only reach the main canvas
    AlphaGuard guard(clip);
    HGDIOBJ old = SelectObject(g_memDC, fontFor(f, dpi).font);
    HRGN rgn = CreateRectRgn(clip.l, clip.t, clip.r, clip.b);
    SelectClipRgn(g_memDC, rgn);
    SetBkMode(g_memDC, TRANSPARENT);
    SetTextColor(g_memDC, RGB(color.r, color.g, color.b));
    RECT rc{box.l, box.t, box.r, box.b};
    UINT fl = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | DT_LEFT;
    if (rtlReading) fl |= DT_RTLREADING;
    DrawTextW(g_memDC, text.c_str(), (int)text.size(), &rc, fl);
    SelectClipRgn(g_memDC, nullptr);
    DeleteObject(rgn);
    SelectObject(g_memDC, old);
}
void platDrawIcon(Surface& s, void* icon, IRect box, int) {
    IRect clip = isect(box, s.clip);
    if (s.px != g_bits || clip.empty() || !icon) return;
    AlphaGuard guard(clip);
    HRGN rgn = CreateRectRgn(clip.l, clip.t, clip.r, clip.b);
    SelectClipRgn(g_memDC, rgn);
    DrawIconEx(g_memDC, box.l, box.t, (HICON)icon, box.w(), box.h(), 0, nullptr, DI_NORMAL);
    SelectClipRgn(g_memDC, nullptr);
    DeleteObject(rgn);
}

// ---------------------------------------------------------------- windows ---

struct WinInfo {
    HWND h = nullptr;
    IRect wr, fr; // window rect, visible frame bounds (overlay coordinates)
    DWORD style = 0, ex = 0;
    bool occluder = true, decorated = false;
    bool clientOnly = false; // the hole is exactly the client area (no menu bar or other non-client extras)
    int measuredTitleH = 0, stdTitleH = 0, winDpi = 0;
    RECT dbgClient{}, dbgTitle{}; int dbgCx = 0, dbgCy = 0; bool dbgMenu = false; // raw metrics, for the debug dump
    FrameIn in;   // what the theme engine is told
    FrameOut out; // what it decided
};
// kind: 0 window, 1 window cropped with a source rectangle, 2 the opaque backdrop behind a themed window.
// mode (what was last applied): 0 whole window, 1 cropped, 2 client area, 3 backdrop.
// retired = unregistered a moment later, so the window it shows never blinks out while DWM is
// still producing the first frames of the thumbnail that replaced it.
struct Thumb { HWND src; int kind; HTHUMBNAIL th; IRect dst, srcRect; int mode = -1; SIZE ss{}; DWORD retireAt = 0; };
struct CacheEnt { HICON icon; bool closeEn; DWORD tick; };
struct Hot { HWND h = nullptr; int part = P_NONE; bool operator!=(const Hot& o) const { return h != o.h || part != o.part; } };
struct Drag { HWND h = nullptr; int part = P_NONE; POINT start{}; RECT orig{}; bool moved = false, wasMax = false; };

static std::unique_ptr<Engine> g_engine;
static std::string g_themeDir, g_prefer;
static HWND g_host, g_overlay, g_backdrop;
enum { BACKDROP_DIV = 2 };
static bool g_mirror = true, g_crop = true;
static int g_ox, g_oy; // virtual-screen origin
static std::vector<WinInfo> g_wins; // top -> bottom
static std::vector<Thumb> g_thumbs;  // bottom -> top
static std::vector<Thumb> g_retiring; // kept on screen a few more frames, see syncThumbs()
static uint64_t g_renderSig; static bool g_renderValid; // nothing to redraw when these match
static std::unordered_map<HWND, CacheEnt> g_cache;
static Hot g_hover, g_pressed;
static Drag g_drag;
static bool g_scanPending, g_tracking;
static DWORD g_lastRaise;
static HWND g_lastClickWnd; static DWORD g_lastClickTime; static POINT g_lastClickPt; static int g_lastClickPart;
static UINT (WINAPI* pGetDpiForWindow)(HWND);

// Frames are drawn in physical pixels on a monitor, so they are sized by that monitor's DPI. The
// window's own DPI is not usable for this: Windows reports 96 for DPI-unaware programs (and the
// system DPI for system-aware ones) and then stretches them, which made their frames, title text
// and buttons come out at half size next to modern windows.
static UINT dpiOf(HWND h) {
    UINT d = 0, dy = 0;
    if (pGetDpiForMonitor && SUCCEEDED(pGetDpiForMonitor(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), 0 /* MDT_EFFECTIVE_DPI */, &d, &dy)) && d) return d;
    d = pGetDpiForWindow ? pGetDpiForWindow(g_overlay) : 0;
    if (!d) { HDC dc = GetDC(nullptr); d = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(nullptr, dc); }
    return d ? d : 96;
}
static UINT winDpiOf(HWND h) { return pGetDpiForWindow ? pGetDpiForWindow(h) : 0; }

static const CacheEnt& cached(HWND h, bool wantIcon, bool wantClose) {
    DWORD now = GetTickCount();
    auto it = g_cache.find(h);
    if (it != g_cache.end() && now - it->second.tick < 2000) return it->second;
    CacheEnt e{nullptr, true, now};
    if (it != g_cache.end()) e = it->second, e.tick = now;
    if (wantIcon) {
        DWORD_PTR r = 0;
        if (!IsHungAppWindow(h)) {
            for (WPARAM k : {(WPARAM)ICON_SMALL2, (WPARAM)ICON_SMALL}) {
                if (r) break;
                SendMessageTimeoutW(h, WM_GETICON, k, 0, SMTO_ABORTIFHUNG, 30, &r);
            }
        }
        if (!r) r = GetClassLongPtrW(h, GCLP_HICONSM);
        if (!r) r = GetClassLongPtrW(h, GCLP_HICON);
        if (!r) r = (DWORD_PTR)LoadIconW(nullptr, IDI_APPLICATION);
        e.icon = (HICON)r;
    }
    if (wantClose) {
        e.closeEn = !(GetClassLongPtrW(h, GCL_STYLE) & CS_NOCLOSE);
        if (HMENU m = GetSystemMenu(h, FALSE)) {
            UINT st = GetMenuState(m, SC_CLOSE, MF_BYCOMMAND);
            // -1 means the app has no standard Close item in its system menu (custom or missing menu): that
            // doesn't disable the button, so only an explicit grayed state does.
            if (st != (UINT)-1 && (st & (MF_GRAYED | MF_DISABLED))) e.closeEn = false;
        }
    }
    return g_cache[h] = e;
}

// Translate the window's styles into the frame elements Windows itself would show, then let the
// theme engine place them.
// Height from the top of the visible frame to the client area that Windows gives a window with these
// styles at this DPI. (On Windows 10/11 the top sizing border is part of the visible frame.)
static int standardTitleH(const WinInfo& w) {
    if (!pAdjustWindowRectExForDpi) return 0;
    DWORD st = w.style & ~(WS_VSCROLL | WS_HSCROLL);
    RECT rc{0, 0, 100, 100};
    if (!pAdjustWindowRectExForDpi(&rc, st, FALSE, w.ex, (UINT)w.in.dpi)) return 0;
    int full = -rc.top;
    if (!w.in.maximized) return full;
    // maximized: the sizing border hangs off the top of the screen; only the caption remains
    RECT rb{0, 0, 100, 100};
    if (!pAdjustWindowRectExForDpi(&rb, st & ~WS_DLGFRAME, FALSE, w.ex, (UINT)w.in.dpi)) return 0;
    return std::max(full + (int)rb.top, 0);
}

static void computeLayout(WinInfo& w, int top) {
    FrameIn& in = w.in;
    // Theme engines size the title bar, its text and buttons from the native caption height. That
    // varies between windows for reasons the user never sees (stretched DPI-unaware programs, odd
    // non-client handling), so a window whose caption is near the standard height for its styles
    // gets exactly the standard height. Only the content is mirrored (crop mode), so a frame a few
    // pixels shorter than the native caption hides nothing.
    w.measuredTitleH = in.inner.t - top;
    w.stdTitleH = standardTitleH(w);
    in.nativeTitleH = w.measuredTitleH;
    if (w.stdTitleH > 0) {
        if (g_crop && w.measuredTitleH * 10 >= w.stdTitleH * 6 && w.measuredTitleH * 10 <= w.stdTitleH * 15) in.nativeTitleH = w.stdTitleH;
        else if (!g_crop) in.nativeTitleH = std::max(w.measuredTitleH, w.stdTitleH);
    }
    in.nativeVis = w.fr;
    in.rtl = (w.ex & WS_EX_LAYOUTRTL) != 0;
    in.rtlReading = (w.ex & WS_EX_RTLREADING) != 0;
    in.tool = (w.ex & WS_EX_TOOLWINDOW) != 0;
    in.hasClose = (w.style & WS_SYSMENU) != 0;
    in.hasMinMax = in.hasClose && !in.tool && (w.style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX));
    in.minEn = (w.style & WS_MINIMIZEBOX) != 0;
    in.maxEn = (w.style & WS_MAXIMIZEBOX) != 0;
    in.hasIcon = in.hasClose && !in.tool && !(w.ex & WS_EX_DLGMODALFRAME);
    in.resizable = (w.style & WS_THICKFRAME) && !in.maximized;
    const CacheEnt& ce = cached(w.h, in.hasIcon, in.hasClose);
    in.icon = ce.icon; in.closeEn = ce.closeEn;
    w.out = FrameOut();
    g_engine->layout(in, w.out);
}

static BOOL CALLBACK enumProc(HWND h, LPARAM lp) {
    ((std::vector<HWND>*)lp)->push_back(h);
    return TRUE;
}

// ------------------------------------------------------------------ glass ---
// Aero frames want more than a flat tint: what lies behind them should come through blurred. Each
// frame that has glass gets its own layered "pane", sized to exactly that frame's box, so the blur
// the compositor draws behind it can only ever cover that box. The pane's window region is the
// frame's glass ring - rounded corners, title bar, side and bottom borders - with the content area
// and anything above the frame cut out. A pane paints nothing itself: the blur and its tint are the
// compositor's, while the highlight, the reflection stripes, the title and the buttons stay on the
// overlay above. Where the compositor will not blur, the engine goes on painting its own tint
// instead (see setBlurBacked).

// ACCENT_POLICY and its friends, from uxtheme's undocumented-but-everywhere interface.
struct AccentPolicy { int state; int flags; DWORD gradient; int anim; };
struct CompAttr { DWORD attr; void* data; size_t size; };
typedef BOOL (WINAPI* CompAttrFn)(HWND, CompAttr*);

struct GlassPane {
    HWND h = nullptr;
    HBITMAP dib = nullptr;
    IRect box;                          // the frame's outer box, in overlay coordinates
    uint64_t sig = ~(uint64_t)0;        // hash of the region it was last given
};

static std::vector<GlassPane> g_panes;  // one per frame with glass, front to back
static HDC g_glassDC;
static int g_glassMode;                 // 0 none, 1 accent policy, 2 DWM blur behind
static bool g_glassFailed;              // blur was asked for and is not available: stop trying
static bool g_blur = true;
static uint32_t g_accentTint = 0xffffffffu;

static CompAttrFn accFn(bool set) {
    static CompAttrFn pSet, pGet; static bool looked;
    if (!looked) {
        looked = true;
        HMODULE u = GetModuleHandleW(L"user32.dll");
        pSet = (CompAttrFn)(void*)GetProcAddress(u, "SetWindowCompositionAttribute");
        pGet = (CompAttrFn)(void*)GetProcAddress(u, "GetWindowCompositionAttribute");
    }
    return set ? pSet : pGet;
}

// Asks for blur behind a window and reports whether the request was taken. The system accepts this
// call on versions that then ignore it - with transparency effects switched off, for one - so the
// answer is read back rather than assumed.
static bool accentBlur(HWND h, RGBA tint, bool on) {
    CompAttrFn f = accFn(true);
    if (!f) return false;
    AccentPolicy ap{on ? 3 : 0, 0, (DWORD)tint.r | ((DWORD)tint.g << 8) | ((DWORD)tint.b << 16) | ((DWORD)96u << 24), 0};
    CompAttr ca{19 /* WCA_ACCENT_POLICY */, &ap, sizeof ap};
    if (!f(h, &ca)) return false;
    if (CompAttrFn g = accFn(false)) {
        AccentPolicy back{};
        CompAttr cb{19, &back, sizeof back};
        if (g(h, &cb) && back.state != ap.state) return false;
    }
    return true;
}

// Windows major version, 0 if unknown.
static int winMajor() {
    static int major = -1;
    if (major < 0) {
        major = 0;
        struct OsVer { DWORD size, major, minor, build, platform; WCHAR csd[128]; };
        if (HMODULE nt = GetModuleHandleW(L"ntdll.dll")) {
            typedef LONG (WINAPI* RtlGetVersionFn)(OsVer*);
            if (auto f = (RtlGetVersionFn)(void*)GetProcAddress(nt, "RtlGetVersion")) {
                OsVer vi{}; vi.size = sizeof vi;
                if (f(&vi) == 0) major = (int)vi.major;
            }
        }
    }
    return major;
}

// Windows 7 and earlier: the real Aero blur, bounded by the region it is given (the region is not
// owned by the call, so the caller still frees it).
static bool dwmBlur(HWND h, HRGN rgn) {
    DWM_BLURBEHIND bb{ DWM_BB_ENABLE | DWM_BB_BLURREGION, TRUE, rgn, FALSE };
    return SUCCEEDED(DwmEnableBlurBehindWindow(h, &bb));
}

static RGBA frameTint() {
    for (const WinInfo& w : g_wins) {
        if (!w.decorated) continue;
        GlassSpec gs = g_engine ? g_engine->glass(w.in, w.out) : GlassSpec();
        if (gs.on) return gs.tint;
    }
    return RGBA{220, 228, 240, 200};
}

static void destroyPane(GlassPane& p) {
    if (p.h) DestroyWindow(p.h);
    if (p.dib) DeleteObject(p.dib);
    p = GlassPane{};
}

static void destroyGlass() {
    for (GlassPane& p : g_panes) destroyPane(p);
    g_panes.clear();
    g_glassMode = 0; g_accentTint = 0xffffffffu;
}

// Creates a pane for one frame and decides, the first time, how blur can be had on this system.
static bool createPane(GlassPane& p, const IRect& box, RGBA tint) {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSW gc{};
        gc.hInstance = inst; gc.lpfnWndProc = DefWindowProcW; gc.lpszClassName = L"FauxDwmGlass";
        RegisterClassW(&gc);
        registered = true;
    }
    p.box = box;
    p.h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                          L"FauxDwmGlass", L"fauxdwm glass", WS_POPUP,
                          g_ox + box.l, g_oy + box.t, box.w(), box.h(), nullptr, nullptr, inst, nullptr);
    if (!p.h) return false;
    // A transparent sheet: with per-pixel alpha at nothing everywhere, only what the compositor puts
    // behind the window is visible.
    if (!g_glassDC) g_glassDC = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = box.w(); bi.bmiHeader.biHeight = -box.h();
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    p.dib = CreateDIBSection(g_glassDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!p.dib) return false;
    memset(bits, 0, (size_t)box.w() * box.h() * 4);
    HBITMAP old = (HBITMAP)SelectObject(g_glassDC, p.dib);
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    POINT dst{g_ox + box.l, g_oy + box.t}, src{0, 0};
    SIZE sz{box.w(), box.h()};
    UpdateLayeredWindow(p.h, nullptr, &dst, &sz, g_glassDC, &src, 0, &bf, ULW_ALPHA);
    SelectObject(g_glassDC, old);

    if (!g_glassMode) {
        int major = winMajor();
        if (major && major < 10) {
            HRGN none = CreateRectRgn(0, 0, 0, 0);
            if (dwmBlur(p.h, none)) g_glassMode = 2;
            DeleteObject(none);
        }
        if (!g_glassMode && accentBlur(p.h, tint, true)) g_glassMode = 1;
        return g_glassMode != 0;
    }
    if (g_glassMode == 2) {
        HRGN none = CreateRectRgn(0, 0, 0, 0);
        dwmBlur(p.h, none);
        DeleteObject(none);
        return true;
    }
    return accentBlur(p.h, tint, true);
}

// Recomputes the panes. Each glass frame is cut into its glass strips - title bar, left and right
// borders, bottom border - and every strip gets a pane sized to exactly that strip, with the frame's
// rounded outline as its region. The content area is in no strip, so no blur can reach it: the blur
// is drawn over a pane's whole box, and on the systems seen so far the window region does not limit
// it (conhost came out blurred inside its client area when one pane covered the whole frame).
static void updateGlass() {
    if (!g_blur || g_glassFailed) return;
    RGBA tint = frameTint();
    size_t used = 0;
    std::vector<IRect> above;
    for (const WinInfo& w : g_wins) {
        if (w.decorated && !w.out.outer.empty()) {
            GlassSpec gs = g_engine ? g_engine->glass(w.in, w.out) : GlassSpec();
            if (gs.on) {
                const IRect o = w.out.outer;
                IRect strips[4]; int ns = 0;
                if (w.in.inner.empty()) strips[ns++] = o;
                else {
                    const IRect& in = w.in.inner;
                    const IRect c[4] = {
                        IRect{o.l, o.t, o.r, std::min(in.t, o.b)},                                   // title bar
                        IRect{o.l, std::max(in.t, o.t), std::min(in.l, o.r), std::min(in.b, o.b)},   // left
                        IRect{std::max(in.r, o.l), std::max(in.t, o.t), o.r, std::min(in.b, o.b)},   // right
                        IRect{o.l, std::max(in.b, o.t), o.r, o.b}};                                  // bottom
                    for (const IRect& q : c) if (!q.empty()) strips[ns++] = q;
                }
                for (int i = 0; i < ns; i++) {
                    const IRect S = strips[i];
                    // the frame's rounded outline, in this strip's own coordinates, clipped to the strip
                    HRGN r = CreateRoundRectRgn(o.l - S.l, o.t - S.t, o.r - S.l + 1, o.b - S.t + 1, gs.radius * 2, gs.radius * 2);
                    HRGN box = CreateRectRgn(0, 0, S.w(), S.h());
                    CombineRgn(r, r, box, RGN_AND);
                    DeleteObject(box);
                    uint64_t ps = 1469598103934665603ull;
                    auto mixp = [&](int v) { ps = (ps ^ (uint64_t)(uint32_t)v) * 1099511628211ull; };
                    mixp(S.l - o.l); mixp(S.t - o.t); mixp(S.w()); mixp(S.h()); mixp(gs.radius); mixp(7);
                    for (const IRect& a : above) { // a frame with another window over it is not glass there
                        HRGN ar = CreateRectRgn(a.l - S.l, a.t - S.t, a.r - S.l, a.b - S.t);
                        CombineRgn(r, r, ar, RGN_DIFF);
                        DeleteObject(ar);
                        mixp(a.l - S.l); mixp(a.t - S.t); mixp(a.r - S.l); mixp(a.b - S.t); mixp(13);
                    }

                    if (used >= g_panes.size()) g_panes.emplace_back();
                    GlassPane& p = g_panes[used++];
                    bool moved = !p.h || p.box.l != S.l || p.box.t != S.t || p.box.w() != S.w() || p.box.h() != S.h();
                    if (moved) {
                        destroyPane(p);
                        if (!createPane(p, S, tint)) { // no blur on this system: leave the tint to the themes
                            DeleteObject(r);
                            destroyGlass();
                            g_glassFailed = true;
                            return;
                        }
                        p.sig = ~(uint64_t)0;
                    }
                    if (p.sig != ps) {
                        p.sig = ps;
                        if (g_glassMode == 2) dwmBlur(p.h, r); // the region is copied by the call, not kept
                        SetWindowRgn(p.h, r, TRUE);            // the window owns r from here on
                        r = nullptr;
                        SetWindowPos(p.h, g_overlay, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                    }
                    if (r) DeleteObject(r);
                    if (!IsWindowVisible(p.h)) ShowWindow(p.h, SW_SHOWNOACTIVATE);
                }
            }
        }
        // What hides the desktop from here downwards: the whole window for an ordinary one, and for
        // a themed maximized one just its content, since its frame is glass and lets the blur through.
        if (w.occluder) above.push_back(w.decorated && w.in.maximized
                                ? IRect{w.out.outer.l, w.out.outer.t, w.out.outer.r, w.in.inner.b} : w.fr);
    }
    while (g_panes.size() > used) { destroyPane(g_panes.back()); g_panes.pop_back(); }
}

// ------------------------------------------------------- glass backdrop ---
// Surfaces an application marks as acrylic or Mica are filled with the desktop's glass in this
// theme: the wallpaper, softened and tinted with the frame colour. It is built once in software, so
// it looks the same whether or not the compositor will blur anything.

static void blurPixels(uint32_t* px, int w, int h, int r) {
    if (r < 1 || w < 3 || h < 3) return;
    std::vector<uint32_t> tmp((size_t)w * h);
    const int win = 2 * r + 1;
    long ar, ag, ab;
    auto put = [&](uint32_t* d, long r0, long g0, long b0) {
        *d = 0xff000000u | ((uint32_t)(r0 / win) << 16) | ((uint32_t)(g0 / win) << 8) | (uint32_t)(b0 / win);
    };
    auto grab = [](uint32_t v, long& r0, long& g0, long& b0) {
        r0 += (v >> 16) & 0xff; g0 += (v >> 8) & 0xff; b0 += v & 0xff;
    };
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++) { // along the rows
            uint32_t* s = px + (size_t)y * w, *d = tmp.data() + (size_t)y * w;
            ar = ag = ab = 0;
            for (int k = -r; k <= r; k++) grab(s[std::clamp(k, 0, w - 1)], ar, ag, ab);
            for (int x = 0; x < w; x++) {
                put(d + x, ar, ag, ab);
                uint32_t add = s[std::min(x + r + 1, w - 1)], sub = s[std::max(x - r, 0)];
                ar += (long)((add >> 16) & 0xff) - (long)((sub >> 16) & 0xff);
                ag += (long)((add >> 8) & 0xff) - (long)((sub >> 8) & 0xff);
                ab += (long)(add & 0xff) - (long)(sub & 0xff);
            }
        }
        for (int x = 0; x < w; x++) { // and back along the columns
            uint32_t* s = tmp.data() + x, *d = px + x;
            ar = ag = ab = 0;
            for (int k = -r; k <= r; k++) grab(s[(size_t)std::clamp(k, 0, h - 1) * w], ar, ag, ab);
            for (int y = 0; y < h; y++) {
                put(d + (size_t)y * w, ar, ag, ab);
                uint32_t add = s[(size_t)std::min(y + r + 1, h - 1) * w], sub = s[(size_t)std::max(y - r, 0) * w];
                ar += (long)((add >> 16) & 0xff) - (long)((sub >> 16) & 0xff);
                ag += (long)((add >> 8) & 0xff) - (long)((sub >> 8) & 0xff);
                ab += (long)(add & 0xff) - (long)(sub & 0xff);
            }
        }
    }
}

static void paintBackdrop() {
    if (!g_backdrop) return;
    RECT rc{};
    GetWindowRect(g_backdrop, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w < 2 || h < 2) return;
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) { DeleteDC(dc); return; }
    HGDIOBJ old = SelectObject(dc, dib);
    uint32_t* px = (uint32_t*)bits;
    DWORD light = 1, cb = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &light, &cb);
    // not gated on the compositor: this one is built here, so it works either way
    bool glass = g_engine && g_engine->wantsGlassBackdrop();

    if (!glass) {
        // A theme without glass leaves this to the application's own background colour.
        uint32_t c = light ? 0xfff3f3f3u : 0xff202020u;
        for (int i = 0; i < w * h; i++) px[i] = c;
    } else {
        bool drew = false;
        wchar_t wp[MAX_PATH]{};
        if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, wp, 0) && wp[0]) {
            Gdiplus::Image img(wp);
            if (img.GetLastStatus() == Gdiplus::Ok && img.GetWidth() > 0 && img.GetHeight() > 0) {
                Gdiplus::Graphics g(dc);
                g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
                double k = std::max((double)w / img.GetWidth(), (double)h / img.GetHeight());
                int dw = (int)std::lround(img.GetWidth() * k), dh = (int)std::lround(img.GetHeight() * k);
                g.DrawImage(&img, (w - dw) / 2, (h - dh) / 2, dw, dh);
                GdiFlush();
                drew = true;
            }
        }
        RGBA tint = frameTint();
        if (!drew) for (int i = 0; i < w * h; i++) px[i] = 0xff000000u | ((uint32_t)tint.b << 16) | ((uint32_t)tint.g << 8) | tint.r;
        blurPixels(px, w, h, std::max(2, w / 96));
        // tinted like the glass it stands in for, and opaque: it is a backdrop, not a layer
        for (int i = 0; i < w * h; i++) {
            uint32_t v = px[i];
            uint32_t r = ((v >> 16) & 0xff) * 3 / 4 + tint.r * 1 / 4;
            uint32_t gch = ((v >> 8) & 0xff) * 3 / 4 + tint.g * 1 / 4;
            uint32_t b = (v & 0xff) * 3 / 4 + tint.b * 1 / 4;
            px[i] = 0xff000000u | (r << 16) | (gch << 8) | b;
        }
    }
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    POINT dst{rc.left, rc.top}, src{0, 0};
    SIZE sz{w, h};
    UpdateLayeredWindow(g_backdrop, nullptr, &dst, &sz, dc, &src, 0, &bf, ULW_ALPHA);
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
}

// Everything the drawing depends on, folded into one number. Scans run four times a second and on
// every window event; without this, the same frame is redrawn and pushed to the screen dozens of
// times a second over a live mirror, which is half of what made switching windows look unsteady.
// What the invisible input layer depends on: where the frames and holes are, not how they look.
static uint64_t sigInputLayer() {
    uint64_t s = 1469598103934665603ull;
    auto mixv = [&](uint64_t v) { s = (s ^ v) * 1099511628211ull; };
    auto mixr = [&](const IRect& r) { mixv((uint32_t)r.l); mixv((uint32_t)r.t); mixv((uint32_t)r.r); mixv((uint32_t)r.b); };
    mixv(g_wins.size()); mixv((uint64_t)(uintptr_t)g_bits); mixv((uint32_t)g_cw); mixv((uint32_t)g_ch);
    for (const WinInfo& w : g_wins) {
        mixv((uint64_t)(uintptr_t)w.h);
        mixv((uint32_t)w.decorated | ((uint32_t)w.occluder << 1) | ((uint32_t)w.in.maximized << 3));
        mixr(w.fr); mixr(w.in.inner); mixr(w.out.outer);
    }
    return s;
}
static uint64_t g_inputSig; static bool g_inputValid;

static uint64_t sigInputs() {
    uint64_t s = 1469598103934665603ull;
    auto mixv = [&](uint64_t v) { s = (s ^ v) * 1099511628211ull; };
    auto mixr = [&](const IRect& r) { mixv((uint32_t)r.l); mixv((uint32_t)r.t); mixv((uint32_t)r.r); mixv((uint32_t)r.b); };
    mixv(g_wins.size());
    for (const WinInfo& w : g_wins) {
        mixv((uint64_t)(uintptr_t)w.h);
        mixv((uint32_t)w.decorated | ((uint32_t)w.occluder << 1) | ((uint32_t)w.in.active << 2) | ((uint32_t)w.in.maximized << 3));
        mixv((uint32_t)w.in.dpi); mixv((uint32_t)w.in.hasIcon); mixv((uint32_t)w.in.hover); mixv((uint32_t)w.in.pressed);
        mixr(w.wr); mixr(w.fr); mixr(w.in.inner); mixr(w.out.outer);
        for (int i = 0; i < 8; i++) mixv((uint32_t)w.out.v[i]);
        for (wchar_t c : w.in.title) mixv((uint32_t)c); // the characters, never the buffer's address
        mixv(w.in.title.size());
    }
    mixv((uint64_t)(uintptr_t)g_hover.h); mixv((uint32_t)g_hover.part);
    mixv((uint64_t)(uintptr_t)g_pressed.h); mixv((uint32_t)g_pressed.part);
    mixv((uint32_t)g_cw); mixv((uint32_t)g_ch); mixv((uint64_t)(uintptr_t)g_engine.get());
    return s;
}


// ------------------------------------------------------------ GPU compositor ---
// With a theme whose frame art is rounded glass (aero.msstyles), every window is drawn by
// Direct3D 11 (fxd3d.h): its frame and its captured contents in one draw call, over a blurred copy
// of everything behind it. The software overlay stays on as the input layer only.

static bool g_gpuWanted = true, g_contentOpaque = false;
static bool g_gpu;                       // the compositor is running
static HWND g_gpuWnd;
static fxd3d::Compositor g_comp;
static std::string g_gpuErr;             // why it is not running, if it was asked to
static int g_engineGen;
static std::vector<GpuItem> g_items;     // last scene, bottom to top
static std::vector<HWND> g_itemWnds;
static std::unordered_map<HWND, Image> g_decorImgs;
static bool g_gpuDirty;
static DWORD g_lastSync;

static void loadWallpaper(Image& out, int w, int h) {
    out = Image();
    wchar_t wp[MAX_PATH]{};
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, wp, 0) || !wp[0]) return;
    Gdiplus::Image img(wp);
    if (img.GetLastStatus() != Gdiplus::Ok || img.GetWidth() == 0 || img.GetHeight() == 0) return;
    out.alloc(w, h);
    Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppPARGB, (BYTE*)out.px.data());
    Gdiplus::Graphics g(&bmp);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    double k = std::max((double)w / img.GetWidth(), (double)h / img.GetHeight());
    int dw = (int)std::lround(img.GetWidth() * k), dh = (int)std::lround(img.GetHeight() * k);
    g.DrawImage(&img, (w - dw) / 2, (h - dh) / 2, dw, dh);
    for (uint32_t& p : out.px) p |= 0xff000000u;
}

// The title strip (icon and text) is rasterised by GDI, in two passes on black and on white, which
// recovers premultiplied colour and coverage whatever GDI does to the alpha byte.
static void renderDecor(const WinInfo& w, const GpuFrame& f, Image& out, uint64_t& key) {
    int sw = f.decor.w(), sh = f.decor.h();
    out = Image();
    if (sw <= 0 || sh <= 0) return;
    uint64_t k = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { k = (k ^ v) * 1099511628211ull; };
    mix(sw); mix(sh); mix(((uint64_t)f.textRGB[0] << 16) | (f.textRGB[1] << 8) | f.textRGB[2]); mix((uint64_t)(uintptr_t)w.in.icon); mix(w.in.dpi); mix(w.in.tool); mix(w.in.rtlReading);
    for (wchar_t c : w.in.title) mix(c);
    for (int v : {f.iconBox.l, f.iconBox.t, f.iconBox.r, f.iconBox.b, f.textBox.l, f.textBox.t, f.textBox.r, f.textBox.b,
                  f.textClip.l, f.textClip.r}) mix((uint32_t)v);
    key = k;
    std::vector<uint32_t> pass[2];
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = sw; bi.bmiHeader.biHeight = -sh;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) { DeleteDC(dc); return; }
    HGDIOBJ old = SelectObject(dc, dib);
    FontSpec fs; fs.tiny = w.in.tool;
    IRect ic{f.iconBox.l - f.decor.l, f.iconBox.t - f.decor.t, f.iconBox.r - f.decor.l, f.iconBox.b - f.decor.t};
    IRect tb{f.textBox.l - f.decor.l, f.textBox.t - f.decor.t, f.textBox.r - f.decor.l, f.textBox.b - f.decor.t};
    IRect tc{f.textClip.l - f.decor.l, 0, f.textClip.r - f.decor.l, sh};
    for (int ps = 0; ps < 2; ps++) {
        uint32_t bg = ps ? 0xffffffffu : 0xff000000u;
        uint32_t* px = (uint32_t*)bits;
        for (int i = 0; i < sw * sh; i++) px[i] = bg;
        GdiFlush();
        if (w.in.icon && !ic.empty()) DrawIconEx(dc, ic.l, ic.t, (HICON)w.in.icon, ic.w(), ic.h(), 0, nullptr, DI_NORMAL);
        if (!tb.empty() && !w.in.title.empty()) {
            HGDIOBJ of = SelectObject(dc, fontFor(fs, w.in.dpi).font);
            HRGN rgn = CreateRectRgn(tc.l, tc.t, tc.r, tc.b);
            SelectClipRgn(dc, rgn);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(f.textRGB[0], f.textRGB[1], f.textRGB[2]));
            RECT rc{tb.l, tb.t, tb.r, tb.b};
            UINT fl = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | DT_LEFT;
            if (w.in.rtlReading) fl |= DT_RTLREADING;
            DrawTextW(dc, w.in.title.c_str(), (int)w.in.title.size(), &rc, fl);
            SelectClipRgn(dc, nullptr);
            DeleteObject(rgn);
            SelectObject(dc, of);
        }
        GdiFlush();
        pass[ps].assign(px, px + (size_t)sw * sh);
    }
    SelectObject(dc, old); DeleteObject(dib); DeleteDC(dc);
    out.alloc(sw, sh);
    for (size_t i = 0; i < out.px.size(); i++) {
        uint32_t b = pass[0][i], wv = pass[1][i];
        int da = 0;
        for (int sft = 0; sft <= 16; sft += 8) da += (int)((wv >> sft) & 255) - (int)((b >> sft) & 255);
        int a = std::clamp(255 - da / 3, 0, 255);
        uint32_t r = std::min<uint32_t>((b >> 16) & 255, a), g = std::min<uint32_t>((b >> 8) & 255, a), bl = std::min<uint32_t>(b & 255, a);
        out.px[i] = ((uint32_t)a << 24) | (r << 16) | (g << 8) | bl;
    }
}

static void stopGpu() {
    if (!g_gpu && !g_gpuWnd) return;
    g_comp = fxd3d::Compositor();
    if (g_gpuWnd) { DestroyWindow(g_gpuWnd); g_gpuWnd = nullptr; }
    g_gpu = false;
    g_items.clear(); g_itemWnds.clear(); g_decorImgs.clear();
}

// Start or stop the compositor to match the current theme. Any failure is reported once and the
// software path carries on.
static void updateGpuMode() {
    if (!g_overlay) return;
    bool want = g_gpuWanted && g_engine && g_engine->gpuAtlas() != nullptr;
    if (!want && g_gpu) {
        stopGpu();
        if (g_host) ShowWindow(g_host, SW_SHOWNOACTIVATE);
        if (g_backdrop) ShowWindow(g_backdrop, SW_SHOWNOACTIVATE);
        g_renderValid = g_inputValid = false;
        return;
    }
    if (!want || g_gpu) return;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static bool reg;
    if (!reg) {
        WNDCLASSW wc{};
        wc.hInstance = inst; wc.lpfnWndProc = DefWindowProcW; wc.lpszClassName = L"FauxDwmGpu";
        RegisterClassW(&wc);
        reg = true;
    }
    g_gpuWnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                               L"FauxDwmGpu", L"fauxdwm gpu", WS_POPUP, g_ox, g_oy, g_cw, g_ch, nullptr, nullptr, inst, nullptr);
    bool ok = g_gpuWnd != nullptr;
    if (ok) {
        SetLayeredWindowAttributes(g_gpuWnd, 0, 255, LWA_ALPHA);
        SetWindowPos(g_gpuWnd, HWND_TOPMOST, g_ox, g_oy, g_cw, g_ch, SWP_NOACTIVATE);
        g_comp = fxd3d::Compositor();
        g_comp.contentOpaque = g_contentOpaque;
        ok = g_comp.init(g_gpuWnd, g_cw, g_ch);
    } else g_comp.err = "could not create the compositor window";
    if (!ok) {
        g_gpuErr = g_comp.err;
        stopGpu();
        static bool told;
        if (!told) {
            told = true;
            fxwatch::modal++;
            MessageBoxW(nullptr, (L"The Direct3D 11 compositor could not start:\n\n" + widen(g_gpuErr) + L"\n\nUsing the software renderer instead.").c_str(),
                        L"fauxdwm", MB_ICONWARNING | MB_TOPMOST);
            fxwatch::modal--;
        }
        return;
    }
    g_gpu = true; g_gpuErr.clear();
    Image wp; loadWallpaper(wp, g_cw, g_ch);
    g_comp.setWallpaper(wp);
    ShowWindow(g_gpuWnd, SW_SHOWNOACTIVATE);
    SetWindowPos(g_overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); // input layer above the picture
    if (g_host) ShowWindow(g_host, SW_HIDE);
    if (g_backdrop) ShowWindow(g_backdrop, SW_HIDE);
    destroyGlass();
    g_renderValid = g_inputValid = false;
}

// Build the scene for the compositor and draw it.
static void renderGpu() {
    if (!g_gpu) return;
    fxwatch::at("renderGpu");
    fxprof::Scope spRG(fxprof::CpuRenderGpu);
    fxprof::count(fxprof::CRenderGpu);
    if (!g_comp.ok) { g_gpuErr = g_comp.err; stopGpu(); updateGpuMode(); return; }
    g_comp.setAtlas(g_engine->gpuAtlas(), (const void*)(uintptr_t)g_engineGen);
    std::vector<GpuItem> items;
    std::vector<HWND> hs;
    for (auto it = g_wins.rbegin(); it != g_wins.rend(); ++it) {
        WinInfo& w = *it;
        GpuItem gi;
        gi.h = w.h; gi.fr = w.fr; gi.themed = false;
        if (w.decorated) {
            w.in.hover = g_hover.h == w.h ? g_hover.part : P_NONE;
            w.in.pressed = g_pressed.h == w.h ? g_pressed.part : P_NONE;
            if (g_engine->gpuDescribe(w.in, w.out, gi.frame)) {
                gi.themed = true;
                if (gi.frame.hasDecor) {
                    Image& di = g_decorImgs[w.h];
                    Image fresh; uint64_t key = 0;
                    { fxprof::Scope spD(fxprof::CpuDecor); renderDecor(w, gi.frame, fresh, key); }
                    di = std::move(fresh);
                    gi.decor = &di; gi.decorKey = key;
                }
            }
        }
        hs.push_back(w.h);
        items.push_back(std::move(gi));
    }
    g_comp.syncCaptures(hs);
    if (fxprof::on) {
        fxprof::nWindows = 0; fxprof::nGlass = 0;
        for (const GpuItem& i : items) if (i.themed) { fxprof::nWindows++; if (i.frame.glass) fxprof::nGlass++; }
        fxprof::nCaptures = (int)g_comp.caps.size(); fxprof::canvasW = g_cw; fxprof::canvasH = g_ch;
    }
    g_items = std::move(items);
    g_itemWnds = std::move(hs);
    g_comp.render(g_items);
    g_gpuDirty = false;
}

// Which windows keep producing frames: every captured frame costs a full redraw, so an animating window is expensive.
static std::string captureRates() {
    static std::unordered_map<HWND, unsigned> prev; static double prevT = 0;
    double t = fxprof::nowMs(), secs = prevT ? (t - prevT) / 1000.0 : 1.0;
    prevT = t;
    std::vector<std::pair<double, HWND>> v;
    for (auto& kv : g_comp.caps) { unsigned before = prev.count(kv.first) ? prev[kv.first] : 0; v.push_back({(kv.second.frames - before) / secs, kv.first}); }
    prev.clear();
    for (auto& kv : g_comp.caps) prev[kv.first] = kv.second.frames;
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string s = "\r\ncaptured frames per second, by window\r\n";
    for (size_t i = 0; i < v.size() && i < 10; i++) {
        wchar_t cls[80] = L"", ttl[80] = L"";
        GetClassNameW(v[i].second, cls, 80); InternalGetWindowText(v[i].second, ttl, 80);
        char b[400];
        snprintf(b, sizeof b, "  %6.1f  %p  %s  \"%s\"\r\n", v[i].first, (void*)v[i].second, narrow(cls).c_str(), narrow(ttl).c_str());
        s += b;
    }
    return s;
}

// Called every few ms: pick up new captured frames, redraw when something changed.
static void gpuTick() {
    fxprof::tick([]() { return g_gpu ? g_comp.describe() + captureRates() : std::string("software renderer: no GPU numbers\r\n"); });
    if (!g_gpu) return;
    if (fxprof::on) { g_comp.gtRender.collect(fxprof::GpuClearWall, 4); g_comp.gtPoll.collect(fxprof::GpuCapture, 1); }
    double t0 = fxprof::on ? fxprof::nowMs() : 0;
    fxwatch::at("gpuTick: poll captures");
    bool ch = g_comp.poll();
    DWORD now = GetTickCount();
    if (now - g_lastSync > 1000) { g_lastSync = now; g_comp.syncCaptures(g_itemWnds); }
    if (ch || g_gpuDirty) {
        if (!fxwatch::wantedSince.load()) fxwatch::wantedSince.store(GetTickCount64());
        if (g_comp.ok) {
            fxwatch::at("gpuTick: compositor render");
            g_comp.render(g_items); g_gpuDirty = false;
            fxwatch::wantedSince.store(0);
        }
    }
    fxwatch::at("message loop");
    if (fxprof::on && (ch || g_gpuDirty)) fxprof::add(fxprof::CpuTick, fxprof::nowMs() - t0);
}

static void render() {
    if (!g_bits) return;
    fxprof::count(fxprof::CRender);
    uint64_t sig = sigInputs();
    if (g_renderValid && sig == g_renderSig) { fxprof::count(fxprof::CRenderSkipped); return; }
    g_renderSig = sig; g_renderValid = true;
    if (g_gpu) { // the input layer changes only when frames or holes move: a hover or a title change just redraws the picture
        uint64_t si = sigInputLayer();
        if (g_inputValid && si == g_inputSig) { renderGpu(); return; }
        g_inputSig = si; g_inputValid = true;
    }
    GdiFlush();
    double tIn0 = fxprof::on ? fxprof::nowMs() : 0;
    memset(g_bits, 0, (size_t)g_cw * g_ch * 4);
    Surface cs = canvasSurface();
    if (g_gpu) {
        // The picture is the compositor's. This layer only has to catch the mouse on the frames: alpha 1
        // (invisible) there, 0 everywhere else.
        // Only the frames matter (the layer starts out all zero), so paint just the ring around each hole, and clear a
        // window's area only where an earlier window's ring lies under it. Filling whole windows cost tens of ms at 4K.
        std::vector<IRect> rings;
        for (auto it = g_wins.rbegin(); it != g_wins.rend(); ++it) {
            WinInfo& w = *it;
            if (w.occluder) {
                IRect a = w.decorated && w.in.maximized ? IRect{w.out.outer.l, w.out.outer.t, w.out.outer.r, w.in.inner.b} : w.fr;
                for (const IRect& rg : rings) { IRect x = isect(rg, a); if (!x.empty()) fill(cs, x, 0, true); }
            }
            if (!w.decorated) continue;
            const IRect o = w.out.outer, n = w.in.inner;
            const IRect strips[4] = { IRect{o.l, o.t, o.r, n.t}, IRect{o.l, n.t, n.l, n.b}, IRect{n.r, n.t, o.r, n.b}, IRect{o.l, n.b, o.r, o.b} };
            for (const IRect& st : strips) if (!st.empty()) { fill(cs, st, 0x01000000u, true); rings.push_back(st); }
        }
        POINT dst{g_ox, g_oy}, src{0, 0};
        SIZE sz{g_cw, g_ch};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        double tIn1 = fxprof::on ? fxprof::nowMs() : 0;
        UpdateLayeredWindow(g_overlay, nullptr, &dst, &sz, g_memDC, &src, 0, &bf, ULW_ALPHA);
        if (fxprof::on) { fxprof::add(fxprof::CpuInputBuild, tIn1 - tIn0); fxprof::add(fxprof::CpuInputUpload, fxprof::nowMs() - tIn1); }
        renderGpu();
        return;
    }
    for (auto it = g_wins.rbegin(); it != g_wins.rend(); ++it) {
        WinInfo& w = *it;
        if (w.occluder) fill(cs, w.decorated && w.in.maximized ? IRect{w.out.outer.l, w.out.outer.t, w.out.outer.r, w.in.inner.b} : w.fr, 0, true);
        if (!w.decorated) continue;
        w.in.hover = g_hover.h == w.h ? g_hover.part : P_NONE;
        w.in.pressed = g_pressed.h == w.h ? g_pressed.part : P_NONE;
        g_engine->draw(cs, w.in, w.out);
        GdiFlush();
        fill(cs, w.in.inner, 0, true); // the content area always stays click-through
    }
    POINT dst{g_ox, g_oy}, src{0, 0};
    SIZE sz{g_cw, g_ch};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_overlay, nullptr, &dst, &sz, g_memDC, &src, 0, &bf, ULW_ALPHA);
}

static void syncThumbs() {
    if (!g_mirror) return;
    // What the host should hold, bottom to top. DWM stacks thumbnails in registration order.
    struct Want { HWND h; int kind; const WinInfo* w; };
    std::vector<Want> wants;
    for (auto it = g_wins.rbegin(); it != g_wins.rend(); ++it) {
        bool themed = g_crop && it->decorated;
        // Apps that rely on the system backdrop (Mica) leave parts of their client area transparent;
        // natively DWM fills those. Put an opaque backdrop under every themed window's content.
        if (themed && g_backdrop) wants.push_back(Want{it->h, 2, &*it});
        wants.push_back(Want{it->h, themed && !it->clientOnly ? 1 : 0, &*it});
    }
    // Keep the longest bottom run of the new order that already exists, in order, among the current
    // thumbnails; only what sits above it is registered again. Raising, opening or closing a window
    // therefore touches one thumbnail instead of all of them.
    std::vector<Thumb> next;
    std::vector<char> kept(g_thumbs.size(), 0);
    size_t k = 0, j = 0;
    for (; k < wants.size(); k++) {
        size_t idx = j;
        while (idx < g_thumbs.size() && !(g_thumbs[idx].src == wants[k].h && g_thumbs[idx].kind == wants[k].kind)) idx++;
        if (idx == g_thumbs.size()) break;
        kept[idx] = 1; next.push_back(g_thumbs[idx]); j = idx + 1;
    }
    for (; k < wants.size(); k++) {
        Thumb t{}; t.src = wants[k].h; t.kind = wants[k].kind; t.mode = -1;
        if (FAILED(DwmRegisterThumbnail(g_host, t.kind == 2 ? g_backdrop : t.src, &t.th))) t.th = nullptr;
        next.push_back(t);
    }
    // New thumbnails are registered and positioned before the ones they replace are removed (below),
    // so no window is ever missing from the picture for a frame.
    for (size_t i = 0; i < next.size(); i++) {
        Thumb& t = next[i];
        const WinInfo& w = *wants[i].w;
        if (!t.th) continue;
        if (t.kind == 2) {
            IRect dst = w.in.inner;
            if (t.mode == 3 && !memcmp(&dst, &t.dst, sizeof dst)) continue;
            DWM_THUMBNAIL_PROPERTIES p{};
            p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
            p.rcDestination = RECT{dst.l, dst.t, dst.r, dst.b}; p.fVisible = !dst.empty(); p.opacity = 255; p.fSourceClientAreaOnly = TRUE;
            // take a piece of the backdrop window with the same proportions as the destination
            p.dwFlags |= DWM_TNP_RECTSOURCE;
            // The backdrop is the screen at 1/BACKDROP_DIV, so the piece under a window is the one
            // at the same place: what shows through a glass window is the desktop behind it.
            p.rcSource = RECT{dst.l / BACKDROP_DIV, dst.t / BACKDROP_DIV,
                              dst.l / BACKDROP_DIV + std::max(dst.w() / BACKDROP_DIV, 1),
                              dst.t / BACKDROP_DIV + std::max(dst.h() / BACKDROP_DIV, 1)};
            HRESULT hr = DwmUpdateThumbnailProperties(t.th, &p);
            t.ss = SIZE{(LONG)hr, 0};
            if (SUCCEEDED(hr)) { t.dst = dst; t.mode = 3; }
            continue;
        }
        IRect dst, src{0, 0, 0, 0};
        int mode = 0;
        SIZE ss{};
        bool known = SUCCEEDED(DwmQueryThumbnailSourceSize(t.th, &ss));
        t.ss = ss;
        if (t.kind == 0 && g_crop && w.decorated) {
            // Themed window whose content is exactly its client area: let DWM hand us the client area
            // itself. No guessing about border sizes, and nothing of the native frame can show through
            // rounded or translucent parts of the themed frame.
            mode = 2; dst = w.in.inner;
        } else {
            // Otherwise the thumbnail is the whole window. Measured on Windows 11 (debug dumps):
            //  * Left alone, DWM shows the window's visible frame bounds - the reported source size
            //    equals the frame bounds for normal, fixed-size and maximized windows alike - so the
            //    uncropped copy belongs exactly on the frame bounds.
            //  * A source rectangle, however, is measured from the corner of the full window
            //    rectangle, invisible resize border included.
            // The reported size is in the source's own units (not screen pixels for a DPI-scaled
            // program), so it only serves to recognise the rectangle and as a scale.
            IRect whole = w.fr;
            if (known && ss.cx > 0 && ss.cy > 0 && !w.fr.empty() && !w.wr.empty()) {
                bool isFr = ss.cx == w.fr.w() && ss.cy == w.fr.h(), isWr = ss.cx == w.wr.w() && ss.cy == w.wr.h();
                double a = (double)ss.cx / ss.cy;
                if (!isFr && (isWr || std::fabs(a - (double)w.wr.w() / w.wr.h()) < std::fabs(a - (double)w.fr.w() / w.fr.h()))) whole = w.wr;
            }
            dst = whole;
            if (t.kind == 1 && !whole.empty()) { // menu bar, scroll bars etc.: crop the native frame off instead
                mode = 1; dst = isect(w.in.inner, whole);
                double kx = known && ss.cx > 0 ? (double)ss.cx / whole.w() : 1.0, ky = known && ss.cy > 0 ? (double)ss.cy / whole.h() : 1.0;
                src = IRect{(int)std::lround((dst.l - w.wr.l) * kx), (int)std::lround((dst.t - w.wr.t) * ky),
                            (int)std::lround((dst.r - w.wr.l) * kx), (int)std::lround((dst.b - w.wr.t) * ky)};
            }
        }
        if (mode == t.mode && !memcmp(&dst, &t.dst, sizeof dst) && !memcmp(&src, &t.srcRect, sizeof src)) continue;
        DWM_THUMBNAIL_PROPERTIES p{};
        p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
        p.rcDestination = RECT{dst.l, dst.t, dst.r, dst.b}; p.fVisible = !dst.empty(); p.opacity = 255;
        p.fSourceClientAreaOnly = mode == 2;
        if (mode == 1) { p.dwFlags |= DWM_TNP_RECTSOURCE; p.rcSource = RECT{src.l, src.t, src.r, src.b}; }
        if (SUCCEEDED(DwmUpdateThumbnailProperties(t.th, &p))) { t.dst = dst; t.srcRect = src; t.mode = mode; }
    }
    // Thumbnails that are no longer wanted are not dropped straight away. A thumbnail that has just
    // been registered shows nothing until DWM has composed its first frame, and the mirror behind it
    // is opaque black, so removing the old copy in the same pass made every window that changed
    // place - every switch to another window - blink black for a frame or two. Keeping the replaced
    // copy for a few more frames covers that gap exactly, and by then the new one has content.
    DWORD now = GetTickCount();
    for (size_t i = 0; i < g_thumbs.size(); i++) {
        if (kept[i] || !g_thumbs[i].th) continue;
        HWND src = g_thumbs[i].src;
        // Only hold on to what is still on screen: the copy of a window that has gone away would be
        // a ghost of its last content, not a stand-in for anything.
        if (g_thumbs[i].kind != 2 && IsWindow(src) && IsWindowVisible(src) && g_retiring.size() < 16) {
            Thumb t = g_thumbs[i];
            t.retireAt = now + 120;
            g_retiring.push_back(t);
            if (g_overlay) SetTimer(g_overlay, 2, 30, nullptr);
        } else DwmUnregisterThumbnail(g_thumbs[i].th);
    }
    g_thumbs.swap(next);
}

// Drops replaced thumbnails once their replacements have had time to appear.
static void reapThumbs() {
    if (g_retiring.empty()) return;
    DWORD now = GetTickCount();
    for (size_t i = 0; i < g_retiring.size();) {
        if ((long)(now - g_retiring[i].retireAt) >= 0) {
            if (g_retiring[i].th) DwmUnregisterThumbnail(g_retiring[i].th);
            g_retiring.erase(g_retiring.begin() + (ptrdiff_t)i);
        } else i++;
    }
    if (g_retiring.empty() && g_overlay) KillTimer(g_overlay, 2);
}

static void scan() {
    fxprof::Scope spScan(fxprof::CpuScan);
    fxwatch::at("scan: enumerating windows");
    std::vector<HWND> all;
    { fxprof::Scope spE(fxprof::ScanEnum); EnumWindows(enumProc, (LPARAM)&all); }
    HWND fg = GetForegroundWindow();
    fxwatch::at("scan: examining windows");
    std::vector<WinInfo> wins;
    bool seenOurs = false, aboveUs = false;
    for (HWND h : all) {
        if (h == g_overlay || h == g_host) { seenOurs = true; continue; }
        if (h == g_backdrop) continue;
        { // never mirror our own windows: the glass panes would feed their own blur back into the mirror
          DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
          if (pid == GetCurrentProcessId()) continue; }
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) continue;
        fxwatch::probe.store(h);
        WinInfo w; w.h = h;
        RECT wr, fr, inner{};
        if (!GetWindowRect(h, &wr) || IsRectEmpty(&wr)) continue;
        if (!seenOurs) aboveUs = true;
        if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof fr)) || IsRectEmpty(&fr)) fr = wr;
        w.style = (DWORD)GetWindowLongPtrW(h, GWL_STYLE);
        w.ex = (DWORD)GetWindowLongPtrW(h, GWL_EXSTYLE);
        w.in.dpi = (int)dpiOf(h);
        w.winDpi = (int)winDpiOf(h);
        w.in.active = h == fg;
        w.in.maximized = IsZoomed(h) != 0;
        // click-through or fully transparent windows hide nothing
        if ((w.ex & WS_EX_LAYERED) && (w.ex & WS_EX_TRANSPARENT)) w.occluder = false;
        BYTE la = 255; DWORD lf = 0;
        if ((w.ex & WS_EX_LAYERED) && GetLayeredWindowAttributes(h, nullptr, &la, &lf) && (lf & LWA_ALPHA) && la == 0) w.occluder = false;

        int top = fr.top;
        if ((w.style & WS_CAPTION) == WS_CAPTION && !(w.style & WS_CHILD)) {
            TITLEBARINFO tbi{}; tbi.cbSize = sizeof tbi;
            WINDOWINFO wi{}; wi.cbSize = sizeof wi;
            RECT cr{};
            bool probed;
            { fxprof::Scope spP(fxprof::ScanProbe); probed = GetTitleBarInfo(h, &tbi) && !(tbi.rgstate[0] & STATE_SYSTEM_INVISIBLE) && GetWindowInfo(h, &wi) && GetClientRect(h, &cr); }
            if (probed) {
                // Where the content really is: ask for the client rectangle in screen coordinates rather
                // than deriving it from border metrics. Fixed-size (thin-border) and DPI-scaled windows
                // do not sit inside their window rectangle the way the metrics suggest.
                MapWindowPoints(h, nullptr, (POINT*)&cr, 2);
                if (cr.left > cr.right) std::swap(cr.left, cr.right); // mirrored (RTL) windows
                POINT cp{cr.left, cr.top};
                bool hasMenu = GetMenu(h) != nullptr, ncScroll = (w.style & (WS_HSCROLL | WS_VSCROLL)) != 0;
                bool sane = cr.right > cr.left && cr.bottom > cr.top && cr.left >= wr.left && cr.right <= wr.right && cr.bottom <= wr.bottom;
                w.dbgClient = cr; w.dbgTitle = tbi.rcTitleBar; w.dbgCx = (int)wi.cxWindowBorders; w.dbgCy = (int)wi.cyWindowBorders; w.dbgMenu = hasMenu;
                if (sane && !ncScroll) inner = RECT{cr.left, tbi.rcTitleBar.bottom, cr.right, cr.bottom};
                else if (sane && !w.in.maximized) {
                    // Window-level scroll bars (consoles) sit outside the client area but belong to the
                    // content. Measure the border on the left, where there is no scroll bar, and
                    // apply it to the right and bottom.
                    LONG b = cr.left - wr.left;
                    inner = RECT{cr.left, tbi.rcTitleBar.bottom, wr.right - b, wr.bottom - b};
                } else inner = RECT{wr.left + (LONG)wi.cxWindowBorders, tbi.rcTitleBar.bottom,
                                  wr.right - (LONG)wi.cxWindowBorders, wr.bottom - (LONG)wi.cyWindowBorders};
                // No menu bar and nothing else between caption and client: the hole is the client area.
                if (sane && !ncScroll && !hasMenu && std::abs(cr.top - tbi.rcTitleBar.bottom) <= MulDiv(4, w.in.dpi, 96)) {
                    inner.top = cr.top;
                    w.clientOnly = true;
                }
                if (w.in.maximized) {
                    MONITORINFO mi{}; mi.cbSize = sizeof mi;
                    if (GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) {
                        top = std::max(top, (int)mi.rcWork.top);
                        inner.left = std::max(inner.left, mi.rcWork.left);
                        inner.right = std::min(inner.right, mi.rcWork.right);
                        inner.bottom = std::min(inner.bottom, mi.rcWork.bottom);
                    }
                }
                // A real non-client caption exists only if the client area starts below it. Apps that
                // draw their own title bar (Chrome, UWP, Win11 Explorer...) fail this and are left alone.
                w.decorated = inner.top - top >= 12 && cp.y >= inner.top - 2 && inner.right > inner.left && inner.bottom >= inner.top;
            }
        }
        for (RECT* r : {&wr, &fr, &inner}) OffsetRect(r, -g_ox, -g_oy);
        w.wr = toI(wr); w.fr = toI(fr); w.in.inner = toI(inner);
        if (w.decorated) {
            wchar_t buf[512];
            int n = InternalGetWindowText(h, buf, 512);
            w.in.title.assign(buf, n > 0 ? n : 0);
            { fxprof::Scope spL(fxprof::ScanLayout); computeLayout(w, top - g_oy); }
        }
        wins.push_back(std::move(w));
    }
    fxwatch::probe.store(nullptr);
    g_wins.swap(wins);
    fxwatch::at("scan: render");
    if (!g_gpu) syncThumbs();
    render();
    if (g_glassMode == 1) { // follow the colour of whichever frame is active
        RGBA t = frameTint();
        uint32_t key = (uint32_t)t.r | ((uint32_t)t.g << 8) | ((uint32_t)t.b << 16) | ((uint32_t)t.a << 24);
        if (key != g_accentTint) {
            bool ok = true;
            for (const GlassPane& p : g_panes) ok = accentBlur(p.h, t, true) && ok;
            if (ok) g_accentTint = key;
        }
    }
    if (!g_gpu) { updateGlass(); reapThumbs(); }
    DWORD now = GetTickCount();
    if (aboveUs && now - g_lastRaise > 250) { // stay above other topmost windows
        g_lastRaise = now;
        if (g_host && !g_gpu) SetWindowPos(g_host, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (g_gpuWnd) SetWindowPos(g_gpuWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(g_overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        // the glass has to stay directly between the mirror and the frames
        for (const GlassPane& p : g_panes) SetWindowPos(p.h, g_overlay, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
}

static void requestScan() {
    if (g_scanPending) return;
    g_scanPending = true;
    PostMessageW(g_overlay, WM_APP_SCAN, 0, 0);
}

// ------------------------------------------------------------------ input ---

static const WinInfo* findWin(HWND h) {
    for (auto& w : g_wins) if (w.h == h) return &w;
    return nullptr;
}

static Hot hitTest(int x, int y) {
    for (const WinInfo& w : g_wins) {
        const IRect& o = w.out.outer; const IRect& in = w.in.inner;
        if (w.decorated && o.has(x, y) && !in.has(x, y)) {
            if (w.out.rIcon.has(x, y)) return Hot{w.h, P_ICON};
            if (w.out.rMin.has(x, y)) return Hot{w.h, P_MIN};
            if (w.out.rMax.has(x, y)) return Hot{w.h, P_MAX};
            if (w.out.rClose.has(x, y)) return Hot{w.h, P_CLOSE};
            if (w.in.resizable) {
                int band = std::max(MulDiv(4, w.in.dpi, 96), 2), cg = MulDiv(14, w.in.dpi, 96);
                bool L = x < in.l || x < o.l + band, R = x >= in.r || x >= o.r - band;
                bool T = y < o.t + band, B = y >= in.b;
                bool nl = x < o.l + cg, nr = x >= o.r - cg, nt = y < o.t + cg, nb = y >= o.b - cg;
                if ((T && nl) || (L && nt)) return Hot{w.h, P_TL};
                if ((T && nr) || (R && nt)) return Hot{w.h, P_TR};
                if ((B && nl) || (L && nb)) return Hot{w.h, P_BL};
                if ((B && nr) || (R && nb)) return Hot{w.h, P_BR};
                if (T) return Hot{w.h, P_T};
                if (B) return Hot{w.h, P_B};
                if (L) return Hot{w.h, P_L};
                if (R) return Hot{w.h, P_R};
            }
            return Hot{w.h, y < in.t ? P_CAPTION : P_BORDER};
        }
        if (w.occluder && w.fr.has(x, y)) return Hot{};
    }
    return Hot{};
}

static void sysMenu(const WinInfo& w, int sx, int sy) {
    if (w.style & WS_SYSMENU) PostMessageW(w.h, WM_POPUPSYSTEMMENU, 0, MAKELPARAM(sx, sy));
}

// Move/resize is driven from here with SetWindowPos. (Asking the target to run its own modal loop via
// WM_SYSCOMMAND SC_MOVE does not work across processes: the target's thread never saw the button go
// down, so its loop exits immediately.)
static void beginDrag(const WinInfo& w, int part, int sx, int sy) {
    g_drag = Drag{};
    g_drag.h = w.h; g_drag.part = part; g_drag.start = POINT{sx, sy}; g_drag.wasMax = w.in.maximized;
    GetWindowRect(w.h, &g_drag.orig);
    SetCapture(g_overlay);
}

static void dragMove() {
    Drag& d = g_drag;
    POINT cur;
    if (!d.h || !GetCursorPos(&cur)) return;
    if (!IsWindow(d.h)) { d = Drag{}; ReleaseCapture(); return; }
    int dx = cur.x - d.start.x, dy = cur.y - d.start.y;
    if (!d.moved) {
        if (std::abs(dx) < GetSystemMetrics(SM_CXDRAG) && std::abs(dy) < GetSystemMetrics(SM_CYDRAG)) return;
        d.moved = true;
        PostMessageW(d.h, WM_ENTERSIZEMOVE, 0, 0);
        if (d.part == P_CAPTION && d.wasMax) { // dragging a maximized window by its caption restores it under the cursor
            WINDOWPLACEMENT wp{}; wp.length = sizeof wp;
            if (IsHungAppWindow(d.h) || !GetWindowPlacement(d.h, &wp)) return;
            int nw = wp.rcNormalPosition.right - wp.rcNormalPosition.left, nh = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
            int mw = std::max<int>(d.orig.right - d.orig.left, 1);
            int nl = cur.x - MulDiv(cur.x - d.orig.left, nw, mw), nt = cur.y - (d.start.y - d.orig.top);
            wp.rcNormalPosition = RECT{nl, nt, nl + nw, nt + nh};
            wp.showCmd = SW_SHOWNORMAL; wp.flags = 0;
            SetWindowPlacement(d.h, &wp);
            d.orig = wp.rcNormalPosition; d.start = cur; d.wasMax = false;
            dx = dy = 0;
        }
    }
    const UINT fl = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS;
    if (d.part == P_CAPTION) {
        SetWindowPos(d.h, nullptr, d.orig.left + dx, d.orig.top + dy, 0, 0, fl | SWP_NOSIZE);
        return;
    }
    RECT r = d.orig;
    int minW = GetSystemMetrics(SM_CXMINTRACK), minH = GetSystemMetrics(SM_CYMINTRACK);
    bool L = d.part == P_L || d.part == P_TL || d.part == P_BL, R = d.part == P_R || d.part == P_TR || d.part == P_BR;
    bool T = d.part == P_T || d.part == P_TL || d.part == P_TR, B = d.part == P_B || d.part == P_BL || d.part == P_BR;
    if (L) r.left = std::min<LONG>(r.left + dx, r.right - minW);
    if (R) r.right = std::max<LONG>(r.right + dx, r.left + minW);
    if (T) r.top = std::min<LONG>(r.top + dy, r.bottom - minH);
    if (B) r.bottom = std::max<LONG>(r.bottom + dy, r.top + minH);
    SetWindowPos(d.h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, fl);
}

static void endDrag(bool commit) {
    Drag d = g_drag;
    if (!d.h) return;
    g_drag = Drag{};
    ReleaseCapture();
    if (!d.moved || !IsWindow(d.h)) return;
    PostMessageW(d.h, WM_EXITSIZEMOVE, 0, 0);
    POINT cur;
    if (commit && d.part == P_CAPTION && GetCursorPos(&cur)) { // dropped against the top edge: maximize
        MONITORINFO mi{}; mi.cbSize = sizeof mi;
        if (GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST), &mi) && cur.y <= mi.rcMonitor.top &&
            (GetWindowLongPtrW(d.h, GWL_STYLE) & WS_MAXIMIZEBOX))
            PostMessageW(d.h, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    }
}

static void onButtonDown(int x, int y, bool dbl) {
    Hot hit = hitTest(x, y);
    const WinInfo* w = hit.h ? findWin(hit.h) : nullptr;
    if (!w) return;
    int sx = x + g_ox, sy = y + g_oy;
    DWORD now = GetTickCount();
    if (!dbl && g_lastClickWnd == hit.h && g_lastClickPart == hit.part && now - g_lastClickTime <= GetDoubleClickTime() &&
        std::abs(x - g_lastClickPt.x) <= GetSystemMetrics(SM_CXDOUBLECLK) && std::abs(y - g_lastClickPt.y) <= GetSystemMetrics(SM_CYDOUBLECLK))
        dbl = true; // the target's modal menu loop can swallow the system's own double-click detection
    g_lastClickWnd = dbl ? nullptr : hit.h; g_lastClickPart = hit.part; g_lastClickTime = now; g_lastClickPt = POINT{x, y};

    if (!IsWindowEnabled(w->h)) { // blocked by a modal dialog: behave like Windows does
        HWND pop = GetWindow(w->h, GW_ENABLEDPOPUP);
        if (pop && pop != w->h) SetForegroundWindow(pop);
        MessageBeep(MB_OK);
        return;
    }
    SetForegroundWindow(w->h);
    LPARAM lp = MAKELPARAM(sx, sy);
    const FrameIn& in = w->in;
    switch (hit.part) {
    case P_MIN: case P_MAX: case P_CLOSE:
        if ((hit.part == P_MIN && !in.minEn) || (hit.part == P_MAX && !in.maxEn) || (hit.part == P_CLOSE && !in.closeEn)) break;
        g_pressed = hit; g_hover = hit;
        SetCapture(g_overlay);
        render();
        break;
    case P_ICON:
        if (dbl) { if (in.closeEn) PostMessageW(w->h, WM_SYSCOMMAND, SC_CLOSE, lp); }
        else sysMenu(*w, w->out.rIcon.l + g_ox, w->out.rIcon.b + g_oy);
        break;
    case P_CAPTION:
        if (dbl) { if (in.maxEn) PostMessageW(w->h, WM_SYSCOMMAND, in.maximized ? SC_RESTORE : SC_MAXIMIZE, lp); }
        else beginDrag(*w, P_CAPTION, sx, sy);
        break;
    case P_L: case P_R: case P_T: case P_TL: case P_TR: case P_B: case P_BL: case P_BR:
        beginDrag(*w, hit.part, sx, sy);
        break;
    }
}

static void onButtonUp(int x, int y) {
    if (g_drag.h) { endDrag(true); return; }
    if (!g_pressed.h) return;
    Hot pressed = g_pressed, hit = hitTest(x, y);
    g_pressed = Hot{};
    ReleaseCapture();
    const WinInfo* w = findWin(pressed.h);
    if (w && hit.h == pressed.h && hit.part == pressed.part) {
        WPARAM cmd = pressed.part == P_MIN ? SC_MINIMIZE : pressed.part == P_CLOSE ? SC_CLOSE : w->in.maximized ? SC_RESTORE : SC_MAXIMIZE;
        PostMessageW(w->h, WM_SYSCOMMAND, cmd, MAKELPARAM(x + g_ox, y + g_oy));
    }
    g_hover = hit;
    render();
}

// ------------------------------------------------------------------ shell ---

static void createCanvas() {
    g_ox = GetSystemMetrics(SM_XVIRTUALSCREEN); g_oy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (!g_memDC) g_memDC = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; // top-down
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(g_memDC, dib);
    if (g_dib) DeleteObject(g_dib);
    g_dib = dib; g_bits = (uint32_t*)bits; g_cw = w; g_ch = h;
    if (g_host) SetWindowPos(g_host, HWND_TOPMOST, g_ox, g_oy, w, h, SWP_NOACTIVATE);
    if (g_overlay) SetWindowPos(g_overlay, HWND_TOPMOST, g_ox, g_oy, w, h, SWP_NOACTIVATE);
    // half the screen in each direction: the mirror never has to enlarge it more than 2x
    if (g_backdrop) {
        SetWindowPos(g_backdrop, HWND_BOTTOM, g_ox, g_oy, w / BACKDROP_DIV + 1, h / BACKDROP_DIV + 1, SWP_NOACTIVATE);
        paintBackdrop();
    }
    if (g_gpu) {
        SetWindowPos(g_gpuWnd, HWND_TOPMOST, g_ox, g_oy, w, h, SWP_NOACTIVATE);
        if (!g_comp.resize(w, h)) { g_gpuErr = g_comp.err; stopGpu(); updateGpuMode(); }
        else { Image wp; loadWallpaper(wp, w, h); g_comp.setWallpaper(wp); }
    }
    destroyGlass(); // the panes follow the frames' new positions; updateGlass rebuilds them on the next scan
    g_glassFailed = false;
    g_renderValid = g_inputValid = false;
    for (auto& t : g_thumbs) t.dst = IRect{};
}

static void reloadTheme() {
    std::string err;
    std::unique_ptr<Engine> e = loadThemeEngine(g_themeDir, g_prefer, err);
    if (!e) {
        fxwatch::modal++;
        MessageBoxW(nullptr, (widen(err) + L"\n\nUsing the built-in theme instead.").c_str(), L"fauxdwm", MB_ICONWARNING | MB_TOPMOST);
        fxwatch::modal--;
        e.reset(new FlatEngine());
    }
    g_wins.clear(); // layouts point into the old engine
    g_engine = std::move(e);
    g_engineGen++;
    g_engine->setBlurBacked(g_glassMode != 0);
    g_renderValid = g_inputValid = false;
    paintBackdrop();
    updateGpuMode();
}

// Ctrl+Alt+F10: write what fauxdwm measured for every themed window, for diagnosing misplaced frames.
static void dumpDebug() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring path = std::wstring(tmp) + L"fauxdwm-debug.txt";
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    fprintf(f, "fauxdwm debug dump  engine=%s  theme=%s  origin=%d,%d canvas=%dx%d crop=%d mirror=%d\r\n\r\n", g_engine->kind(), g_themeDir.c_str(), g_ox, g_oy, g_cw, g_ch, g_crop, g_mirror);
    if (g_backdrop) {
        RECT br{}; GetWindowRect(g_backdrop, &br);
        fprintf(f, "backdrop hwnd=%p visible=%d rect=%ld,%ld,%ld,%ld\r\n\r\n", (void*)g_backdrop, IsWindowVisible(g_backdrop), br.left, br.top, br.right, br.bottom);
    }
    fprintf(f, "gpu: wanted=%d running=%d contentOpaque=%d\r\n", g_gpuWanted, g_gpu, g_contentOpaque);
    if (!g_gpuErr.empty()) fprintf(f, "gpu error: %s\r\n", g_gpuErr.c_str());
    if (g_gpu) fputs(g_comp.describe().c_str(), f);
    fprintf(f, "\r\n");
    if (fxprof::on && !fxprof::lastReport.empty()) fprintf(f, "%s\r\n", fxprof::lastReport.c_str());
    auto R = [&](const char* n, const IRect& r) { fprintf(f, "  %-10s %6d %6d %6d %6d  (%d x %d)\r\n", n, r.l, r.t, r.r, r.b, r.w(), r.h()); };
    for (const WinInfo& w : g_wins) {
        wchar_t cls[128] = L"", ttl[128] = L"";
        GetClassNameW(w.h, cls, 128); InternalGetWindowText(w.h, ttl, 128);
        fprintf(f, "%s hwnd=%p class=\"%s\" title=\"%s\"\r\n", w.decorated ? "THEMED " : "skipped", (void*)w.h, narrow(cls).c_str(), narrow(ttl).c_str());
        fprintf(f, "  monitorDpi=%d windowDpi=%d titleH measured=%d standard=%d used=%d\r\n", w.in.dpi, w.winDpi, w.measuredTitleH, w.stdTitleH, w.in.nativeTitleH);
        fprintf(f, "  style=%08lX ex=%08lX dpi=%d active=%d max=%d resizable=%d occluder=%d clientOnly=%d menu=%d cxB=%d cyB=%d\r\n", (unsigned long)w.style,
                (unsigned long)w.ex, w.in.dpi, w.in.active, w.in.maximized, w.in.resizable, w.occluder, w.clientOnly, w.dbgMenu, w.dbgCx, w.dbgCy);
        R("windowRect", w.wr); R("frameBnds", w.fr);
        MONITORINFO mi{}; mi.cbSize = sizeof mi;
        if (GetMonitorInfoW(MonitorFromWindow(w.h, MONITOR_DEFAULTTONEAREST), &mi)) {
            RECT a = mi.rcMonitor, b = mi.rcWork;
            OffsetRect(&a, -g_ox, -g_oy); OffsetRect(&b, -g_ox, -g_oy);
            R("monitor", toI(a)); R("workArea", toI(b));
        }
        if (w.decorated) {
            RECT c = w.dbgClient, t = w.dbgTitle;
            OffsetRect(&c, -g_ox, -g_oy); OffsetRect(&t, -g_ox, -g_oy);
            R("client", toI(c)); R("titleBar", toI(t)); R("hole", w.in.inner); R("themeOuter", w.out.outer);
            R("btnClose", w.out.rClose);
        }
        for (const Thumb& t : g_thumbs)
            if (t.src == w.h) {
                fprintf(f, "  thumb kind=%d mode=%d sourceSize=%ld x %ld registered=%d\r\n", t.kind, t.mode, t.ss.cx, t.ss.cy, t.th != nullptr);
                R("thumbDst", t.dst); R("thumbSrc", t.srcRect);
            }
        if (g_gpu) fputs(g_comp.describe(w.h).c_str(), f);
        fprintf(f, "\r\n");
    }
    fclose(f);
    ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static void CALLBACK winEvent(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || idChild != 0 || !hwnd) return;
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) return; // only top-level windows matter
    requestScan();
}

static LRESULT CALLBACK overlayProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    fxwatch::pulse(); fxwatch::lastMsg.store(m); fxwatch::at("handling a window message");
    switch (m) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_APP_SCAN: {
        // Window events arrive in bursts (switching to another window raises several). Fold what is
        // already queued into a single pass instead of scanning - and repainting - over and over.
        MSG m2;
        while (PeekMessageW(&m2, h, WM_APP_SCAN, WM_APP_SCAN, PM_REMOVE)) {}
        g_scanPending = false;
        scan();
        if (!g_gpu) DwmFlush(); // pace ourselves to the real compositor (the GPU path has its own loop)
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            for (auto it = g_cache.begin(); it != g_cache.end();) it = IsWindow(it->first) ? std::next(it) : g_cache.erase(it);
            scan();
        } else if (wp == 2) reapThumbs();
        else if (wp == 3) gpuTick();
        return 0;
    case WM_MOUSEMOVE: {
        if (!g_tracking) {
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
            g_tracking = TrackMouseEvent(&t) != 0;
        }
        if (g_drag.h) { dragMove(); return 0; }
        Hot hit = hitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (hit != g_hover) { g_hover = hit; render(); }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        if (g_hover.h && !g_pressed.h) { g_hover = Hot{}; render(); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            LPCWSTR id = IDC_ARROW;
            switch (g_pressed.h ? P_NONE : g_hover.part) {
            case P_L: case P_R: id = IDC_SIZEWE; break;
            case P_T: case P_B: id = IDC_SIZENS; break;
            case P_TL: case P_BR: id = IDC_SIZENWSE; break;
            case P_TR: case P_BL: id = IDC_SIZENESW; break;
            }
            SetCursor(LoadCursorW(nullptr, id));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: onButtonDown(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), false); return 0;
    case WM_LBUTTONDBLCLK: onButtonDown(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), true); return 0;
    case WM_LBUTTONUP: onButtonUp(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_CAPTURECHANGED:
        if (g_drag.h) endDrag(false);
        if (g_pressed.h) { g_pressed = Hot{}; render(); }
        return 0;
    case WM_RBUTTONUP: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        Hot hit = hitTest(x, y);
        const WinInfo* w = hit.h ? findWin(hit.h) : nullptr;
        if (w && (hit.part == P_CAPTION || hit.part == P_ICON) && IsWindowEnabled(w->h)) {
            SetForegroundWindow(w->h);
            sysMenu(*w, x + g_ox, y + g_oy);
        }
        return 0;
    }
    case WM_HOTKEY:
        if (wp == 1) DestroyWindow(h);
        else if (wp == 2) { reloadTheme(); scan(); }
        else if (wp == 3) { scan(); dumpDebug(); }
        return 0;
    case WM_SETTINGCHANGE:
        if (wp == SPI_SETDESKWALLPAPER || (lp && !lstrcmpiW((LPCWSTR)lp, L"ImmersiveColorSet"))) paintBackdrop();
        return 0;
    case WM_DISPLAYCHANGE: case WM_DPICHANGED:
        createCanvas();
        scan();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    typedef BOOL (WINAPI* SetCtx)(HANDLE);
    if (auto f = (SetCtx)(void*)GetProcAddress(u32, "SetProcessDpiAwarenessContext")) f((HANDLE)(INT_PTR)-4); // per-monitor v2
    else SetProcessDPIAware();
    pGetDpiForWindow = (UINT (WINAPI*)(HWND))(void*)GetProcAddress(u32, "GetDpiForWindow");
    pAdjustWindowRectExForDpi = (BOOL (WINAPI*)(RECT*, DWORD, BOOL, DWORD, UINT))(void*)GetProcAddress(u32, "AdjustWindowRectExForDpi");
    pSystemParametersInfoForDpi = (BOOL (WINAPI*)(UINT, UINT, void*, UINT, UINT))(void*)GetProcAddress(u32, "SystemParametersInfoForDpi");
    if (HMODULE sh = LoadLibraryW(L"shcore.dll"))
        pGetDpiForMonitor = (HRESULT (WINAPI*)(HMONITOR, int, UINT*, UINT*))(void*)GetProcAddress(sh, "GetDpiForMonitor");

    { // started by the watchdog: wait for the frozen copy to be gone so the single-instance check passes
        int ac = 0; LPWSTR* av = CommandLineToArgvW(GetCommandLineW(), &ac);
        for (int i = 1; av && i + 1 < ac; i++) if (!lstrcmpiW(av[i], L"--after-pid")) {
            if (HANDLE ph = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)_wtoi(av[i + 1]))) { WaitForSingleObject(ph, 15000); CloseHandle(ph); }
        }
    }
    HANDLE mtx = CreateMutexW(nullptr, TRUE, L"fauxdwm-single-instance");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    Gdiplus::GdiplusStartupInput gsi; ULONG_PTR gtok;
    Gdiplus::GdiplusStartup(&gtok, &gsi, nullptr);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int wdSeconds = 10, wdAction = 1, wdRestarts = 0;
    for (int i = 1; argv && i < argc; i++) {
        if (!lstrcmpiW(argv[i], L"--no-mirror")) g_mirror = false;
        else if (!lstrcmpiW(argv[i], L"--no-crop")) g_crop = false;
        else if (!lstrcmpiW(argv[i], L"--no-blur")) g_blur = false;
        else if (!lstrcmpiW(argv[i], L"--no-gpu")) g_gpuWanted = false;
        else if (!lstrcmpiW(argv[i], L"--profile")) fxprof::on = true;
        else if (!lstrcmpiW(argv[i], L"--watchdog") && i + 1 < argc) wdSeconds = _wtoi(argv[++i]);
        else if (!lstrcmpiW(argv[i], L"--watchdog-action") && i + 1 < argc) { ++i; wdAction = !lstrcmpiW(argv[i], L"none") ? 0 : !lstrcmpiW(argv[i], L"exit") ? 2 : 1; }
        else if (!lstrcmpiW(argv[i], L"--restarts") && i + 1 < argc) wdRestarts = _wtoi(argv[++i]);
        else if (!lstrcmpiW(argv[i], L"--after-pid") && i + 1 < argc) ++i;
        else if (!lstrcmpiW(argv[i], L"--variant") && i + 1 < argc) g_styleVariant = narrow(argv[++i]);
        else if (!lstrcmpiW(argv[i], L"--content-opaque")) g_contentOpaque = true;
        else if (!lstrcmpiW(argv[i], L"--engine") && i + 1 < argc) g_prefer = lower(narrow(argv[++i]));
        else g_themeDir = narrow(argv[i]);
    }
    std::replace(g_themeDir.begin(), g_themeDir.end(), '\\', '/');
    g_memDC = CreateCompatibleDC(nullptr);
    reloadTheme();

    WNDCLASSW wc{};
    wc.hInstance = inst; wc.lpfnWndProc = DefWindowProcW; wc.lpszClassName = L"FauxDwmHost";
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassW(&wc);
    wc.lpfnWndProc = overlayProc; wc.lpszClassName = L"FauxDwmOverlay"; wc.style = CS_DBLCLKS; wc.hbrBackground = nullptr;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    const DWORD exCommon = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED;
    if (g_mirror) {
        // WS_EX_TRANSPARENT + layered = every click falls through to the real windows underneath.
        g_host = CreateWindowExW(exCommon | WS_EX_TRANSPARENT, L"FauxDwmHost", L"fauxdwm mirror", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
        SetLayeredWindowAttributes(g_host, 0, 255, LWA_ALPHA);
    }
    if (g_mirror && g_crop) {
        // A plain window in the system's app background colour; pieces of it are mirrored under each
        // themed window's content (see syncThumbs). It is an ordinary visible window so that DWM is
        // certain to have a surface for it: it sits at the very bottom of the z-order, hidden behind
        // the mirror like every other real window, and is click-through. createCanvas() sizes it.
        DWORD light = 1, cb = sizeof light;
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                     RRF_RT_REG_DWORD, nullptr, &light, &cb);
        WNDCLASSW bc{};
        bc.hInstance = inst; bc.lpfnWndProc = DefWindowProcW; bc.lpszClassName = L"FauxDwmBackdrop";
        bc.hbrBackground = CreateSolidBrush(light ? RGB(243, 243, 243) : RGB(32, 32, 32));
        RegisterClassW(&bc);
        g_backdrop = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT, L"FauxDwmBackdrop", L"fauxdwm backdrop",
                                     WS_POPUP | WS_DISABLED, 0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
        if (g_backdrop) SetLayeredWindowAttributes(g_backdrop, 0, 255, LWA_ALPHA);
    }
    g_overlay = CreateWindowExW(exCommon, L"FauxDwmOverlay", L"fauxdwm frames", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
    if (!g_overlay) return 1;
    createCanvas();
    updateGpuMode();
    if (g_host && !g_gpu) ShowWindow(g_host, SW_SHOWNOACTIVATE);
    ShowWindow(g_overlay, SW_SHOWNOACTIVATE);
    if (g_backdrop && !g_gpu) { ShowWindow(g_backdrop, SW_SHOWNOACTIVATE); UpdateWindow(g_backdrop); }

    RegisterHotKey(g_overlay, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F12);
    RegisterHotKey(g_overlay, 2, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F11);
    RegisterHotKey(g_overlay, 3, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F10);
    RegisterHotKey(g_overlay, 3, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'D'); // same dump, in case F10 is taken
    HWINEVENTHOOK hk1 = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MINIMIZEEND, nullptr, winEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    HWINEVENTHOOK hk2 = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_UNCLOAKED, nullptr, winEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    // Compositor: pick up captured frames. A WM_TIMER fires at best every 15.6 ms and only when the queue is empty, which held
    // the picture to about 30 frames a second; a high-resolution waitable timer in the message loop does not have that limit.
    HANDLE tmr = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /*CREATE_WAITABLE_TIMER_HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
    if (!tmr) tmr = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    if (tmr) { LARGE_INTEGER due; due.QuadPart = -50000; SetWaitableTimer(tmr, &due, 5, nullptr, nullptr, FALSE); }
    else SetTimer(g_overlay, 3, 16, nullptr);
    SetTimer(g_overlay, 1, 500, nullptr); // safety net: titles, icons, style changes that raise no event
    scan();
    fxwatch::start(wdSeconds, wdAction, wdRestarts);

    MSG msg;
    if (!tmr) {
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    } else {
        DWORD lastTick = 0;
        bool quit = false;
        while (!quit) {
            fxwatch::pulse(); fxwatch::at("message loop");
            DWORD r = MsgWaitForMultipleObjectsEx(1, &tmr, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            fxwatch::pulse();
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { quit = true; break; }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            DWORD now = GetTickCount();
            if (!quit && (r == WAIT_OBJECT_0 || now - lastTick >= 8)) { gpuTick(); lastTick = now; }   // also under a flood of messages
        }
    }
    UnhookWinEvent(hk1); UnhookWinEvent(hk2);
    for (auto& t : g_thumbs) if (t.th) DwmUnregisterThumbnail(t.th);
    for (auto& t : g_retiring) if (t.th) DwmUnregisterThumbnail(t.th);
    Gdiplus::GdiplusShutdown(gtok);
    return 0;
}
