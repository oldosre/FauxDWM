// fxd3d.h - Direct3D 11 compositor: draws every window itself, each in a single draw call.
//
//   * Window contents come from Windows.Graphics.Capture, one capture session per window; each
//     arrives as a GPU texture and is copied into a texture of our own (GPU to GPU).
//   * The scene is painted back to front into an off-screen target. A window that has glass first
//     gets what has been painted so far blurred (dual-Kawase, a handful of small passes), and then
//     its frame AND its contents are drawn together by one pixel shader: the shader paints the Aero
//     frame (glass over the blurred backdrop, highlight, stripes, outline art, buttons, glows, title)
//     where the frame is, and samples the captured content where the content is. The shape of the
//     window - its rounded corners - comes from the frame art, per pixel, with coverage.
//   * A second target keeps a coverage mask. Anything not painted (the desktop, and any window whose
//     capture is not available yet or fails) stays transparent, so the real thing shows through the
//     presented picture; nothing disappears.
//   * The picture goes to a DirectComposition visual on a click-through window.
//
// The pixel shader mirrors gpuRefShade() in fxgpu.h. Keep the two in step.
#pragma once

#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d3dcompiler.h>
#include "fxprof.h"
#include "fxwatch.h"
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

template <class T> struct Com {
    T* p = nullptr;
    Com() {}
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    Com(Com&& o) noexcept : p(o.p) { o.p = nullptr; }
    Com& operator=(Com&& o) noexcept { if (this != &o) { reset(); p = o.p; o.p = nullptr; } return *this; }
    ~Com() { reset(); }
    void reset() { if (p) { p->Release(); p = nullptr; } }
    T** put() { reset(); return &p; }
    void** putv() { reset(); return (void**)&p; }
    T* operator->() const { return p; }
    T* get() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// One window, as the compositor is asked to paint it. Lists are bottom to top.
struct GpuItem {
    HWND h = nullptr;
    IRect fr;                        // the window's visible bounds, canvas px
    bool themed = false;             // draw `frame` around the content
    bool skip = false;               // nothing to paint (desktop windows)
    GpuFrame frame;
    const Image* decor = nullptr;    // title strip pixels (text, icon); re-uploaded when decorKey changes
    uint64_t decorKey = 0;
};

namespace fxd3d {

using namespace ABI::Windows::Graphics::Capture;
using ABI::Windows::Graphics::SizeInt32;
using ABI::Windows::Graphics::DirectX::DirectXPixelFormat;
using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface;
typedef Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess DxgiAccess;

// GUIDs of the interfaces used here, from the Windows SDK headers
static const GUID kIID_Interop      = {0x3628e81b, 0x3cac, 0x4c60, {0xb7, 0xf4, 0x23, 0xce, 0x0e, 0x0c, 0x33, 0x56}};
static const GUID kIID_Item         = {0x79c3f95b, 0x31f7, 0x4ec2, {0xa4, 0x64, 0x63, 0x2e, 0xf5, 0xd3, 0x07, 0x60}};
static const GUID kIID_PoolStatics2 = {0x589b103f, 0x6bbc, 0x5df5, {0xa9, 0x91, 0x02, 0xe2, 0x8b, 0x3b, 0x66, 0xd5}};
static const GUID kIID_Session2     = {0x2c39ae40, 0x7d2e, 0x5044, {0x80, 0x4e, 0x8b, 0x67, 0x99, 0xd4, 0xcf, 0x9e}};
static const GUID kIID_Session3     = {0xf2cdd966, 0x22ae, 0x5ea1, {0x95, 0x96, 0x3a, 0x28, 0x93, 0x44, 0xc3, 0xbe}};
static const GUID kIID_Device       = {0xa37624ab, 0x8d5f, 0x4650, {0x9d, 0x3e, 0x9e, 0xae, 0x3d, 0x9b, 0xc6, 0x70}};
static const GUID kIID_Access       = {0xa9b3d012, 0x3df2, 0x4ee3, {0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1}};

// ----------------------------------------------------------------- shaders ---

static const char* kHlsl = R"HLSL(
Texture2D tAtlas   : register(t0);
Texture2D tDecor   : register(t1);
Texture2D tContent : register(t2);
Texture2D tBlur    : register(t3);
Texture2D tSrc     : register(t4);
Texture2D tScene   : register(t5);
Texture2D tMask    : register(t6);
SamplerState sLin  : register(s0);

#define MAXSP 40

cbuffer CB : register(b0)
{
    float4 uOuter;     // window outline l t r b, canvas px
    float4 uHole;      // where the content shows
    float4 uSrc;       // content source rect, content texels
    float4 uSizes0;    // canvas size .xy, atlas size .zw
    float4 uSizes1;    // content size .xy, title strip size .zw
    float4 uBlurA;     // blur texture origin .xy (canvas px), canvas px -> blur texels .z
    float4 uBlurB;     // blur texture size in texels .xy
    float4 uTint;      // rgb, a = tint over the blurred backdrop
    float4 uGlass;     // x highlight peak, y title height, z stripe alpha, w flags (1 glass, 2 rounded)
    float4 uVeil;      // premultiplied
    float4 uStripes;   // atlas texels l t r b
    float4 uShape;     // x scale, y corner rows
    float4 uInset[8];  // corner profiles: corner * 2 + (row >> 2), component row & 3
    float4 uEdge;      // premultiplied colour of the line around the content
    float4 uEdgeBox;   // l t r b of the outer side of that line
    float4 uEdgeP;     // x radius of the top corners, y thickness
    float4 uMisc;      // x sprite count, y sprites before the edge line, z content is opaque
    float4 uFx;        // x reflection strength, y shadow reach, z shadow alpha, w shadow corner radius
    float4 uFx2;       // x shadow offset down
    float4 uOut;       // premultiplied colour of the outline along the window's border
    float4 uOutP;      // x outline corner radius, y thickness, z on
    float4 uSp[MAXSP * 6];
};

struct VSOut { float4 pos : SV_Position; };

VSOut VSQuad(uint id : SV_VertexID)
{
    float2 c = float2((float)(id & 1u), (float)(id >> 1));
    float2 p = lerp(uOuter.xy - uFx.y, uOuter.zw + uFx.y, c);
    VSOut o;
    o.pos = float4(p.x / uSizes0.x * 2.0 - 1.0, 1.0 - p.y / uSizes0.y * 2.0, 0.0, 1.0);
    return o;
}

float4 over4(float4 d, float4 s) { return s + d * (1.0 - s.a); }

float getInset(int corner, int i)
{
    float4 v = uInset[corner * 2 + (i >> 2)];
    return v[i & 3];
}

float cornerCov(float along, float down, int corner)
{
    float s = uShape.x;
    float ys = down / s;
    float rows = uShape.y;
    if (ys >= rows) return 1.0;
    float idx = clamp(ys - 0.5, 0.0, rows - 1.0);
    int i0 = (int)floor(idx);
    float fr = idx - (float)i0;
    int i1 = min(i0 + 1, (int)rows - 1);
    float inset = lerp(getInset(corner, i0), getInset(corner, i1), fr) * s;
    return saturate(along - inset + 0.5);
}

float shapeCov(float2 lp, float2 size, bool rounded)
{
    if (!rounded || uShape.y <= 0.0) return 1.0;
    float c = cornerCov(lp.x, lp.y, 0);
    c = min(c, cornerCov(size.x - lp.x, lp.y, 1));
    c = min(c, cornerCov(lp.x, size.y - lp.y, 2));
    c = min(c, cornerCov(size.x - lp.x, size.y - lp.y, 3));
    return c;
}

float edgeCov(float2 p)
{
    float2 c = (uEdgeBox.xy + uEdgeBox.zw) * 0.5;
    float2 h = (uEdgeBox.zw - uEdgeBox.xy) * 0.5;
    float2 q = p - c;
    float rr = q.y < 0.0 ? uEdgeP.x : 0.0;
    float2 d = abs(q) - h + rr;
    float dd = length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - rr;
    return saturate(0.5 - dd) * saturate(dd + uEdgeP.y + 0.5);
}

float reflectBands(float2 lp, float2 size)
{
    float s = (lp.x + 0.9 * lp.y) / (size.x + 0.9 * size.y);
    float a = smoothstep(0.06, 0.26, s) * (1.0 - smoothstep(0.26, 0.50, s));
    float b = smoothstep(0.55, 0.66, s) * (1.0 - smoothstep(0.66, 0.88, s));
    return 0.34 * a + 0.18 * b;
}

float shadowAlpha(float2 lp, float2 size)
{
    float2 h = size * 0.5;
    float2 q = lp - (h + float2(0.0, uFx2.x));
    float R = uFx.w;
    float2 d = abs(q) - h + R;
    float sd = length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - R;
    float k = saturate(1.0 - sd / uFx.y);
    return uFx.z * k * k;
}

float outlineCov(float2 lp, float2 size)
{
    float2 h = size * 0.5;
    float2 q = lp - h;
    float R = uOutP.x;
    float2 d = abs(q) - h + R;
    float dd = length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - R;
    return saturate(0.5 - dd) * saturate(dd + uOutP.y + 0.5);
}

float4 glassBase(float2 p)
{
    float2 uv = (p - uBlurA.xy) * uBlurA.z / uBlurB.xy;
    float3 b = tBlur.SampleLevel(sLin, uv, 0).rgb;
    return float4(lerp(b, uTint.rgb, uTint.a), 1.0);
}

float4 spriteAt(int i, float2 p)
{
    int b = i * 6;
    float4 X = uSp[b + 0], SX = uSp[b + 1], Y = uSp[b + 2], SY = uSp[b + 3], clipR = uSp[b + 4], par = uSp[b + 5];
    if (p.x < clipR.x || p.x >= clipR.z || p.y < clipR.y || p.y >= clipR.w) return float4(0, 0, 0, 0);
    if (p.x < X.x || p.x >= X.w || p.y < Y.x || p.y >= Y.w) return float4(0, 0, 0, 0);
    int ci = p.x < X.y ? 0 : (p.x < X.z ? 1 : 2);
    int ri = p.y < Y.y ? 0 : (p.y < Y.z ? 1 : 2);
    float x0 = X[ci], x1 = X[ci + 1], y0 = Y[ri], y1 = Y[ri + 1];
    if (x1 <= x0 || y1 <= y0) return float4(0, 0, 0, 0);
    if (par.z > 0.5) return SX * par.x;
    float sx0 = SX[ci], sx1 = SX[ci + 1], sy0 = SY[ri], sy1 = SY[ri + 1];
    if (sx1 <= sx0 || sy1 <= sy0) return float4(0, 0, 0, 0);
    float tx = sx0 + (p.x - x0) * (sx1 - sx0) / (x1 - x0);
    float ty = sy0 + (p.y - y0) * (sy1 - sy0) / (y1 - y0);
    tx = clamp(tx, sx0 + 0.5, sx1 - 0.5);
    ty = clamp(ty, sy0 + 0.5, sy1 - 0.5);
    float4 c;
    if (par.y > 0.5) c = tDecor.SampleLevel(sLin, float2(tx, ty) / uSizes1.zw, 0);
    else             c = tAtlas.SampleLevel(sLin, float2(tx, ty) / uSizes0.zw, 0);
    return c * par.x;
}

struct PSOut { float4 c : SV_Target0; float4 m : SV_Target1; };

PSOut PSWindow(VSOut v)
{
    float2 p = v.pos.xy;
    float2 lp = p - uOuter.xy;
    float2 size = uOuter.zw - uOuter.xy;
    int flags = (int)(uGlass.w + 0.5);
    bool glass = (flags & 1) != 0;
    bool rounded = (flags & 2) != 0;
    bool themed = (flags & 4) != 0;
    bool inRect = lp.x >= 0.0 && lp.y >= 0.0 && lp.x < size.x && lp.y < size.y;
    float cov = inRect ? shapeCov(lp, size, rounded) : 0.0;
    float sa = 0.0;
    if (uFx.y > 0.0 && cov < 1.0) sa = shadowAlpha(lp, size);
    if (cov <= 0.0 && sa <= 0.0) discard;

    float4 col = float4(0.0, 0.0, 0.0, 0.0);
    if (cov > 0.0) {
    bool inHole = p.x >= uHole.x && p.x < uHole.z && p.y >= uHole.y && p.y < uHole.w;
    if (inHole) {
        float2 hsz = uHole.zw - uHole.xy;
        float2 ss = uSrc.zw - uSrc.xy;
        float2 t = uSrc.xy + (p - uHole.xy) * ss / hsz;
        t = clamp(t, uSrc.xy + 0.5, uSrc.zw - 0.5);
        float4 c = tContent.SampleLevel(sLin, t / uSizes1.xy, 0);
        if (uMisc.z > 0.5) c.a = 1.0;
        col = c;
        if (glass && c.a < 1.0) col = c + (1.0 - c.a) * glassBase(p);
    } else {
        col = glassBase(p);
        float rowv = floor(lp.y);
        float hl = rowv < uGlass.y ? 0.38 * (1.0 - rowv / max(uGlass.y, 1.0)) : 0.0;
        float ga = hl * uGlass.x;
        col = over4(col, float4(ga, ga, ga, ga));
        if (uFx.x > 0.0) { float ra = reflectBands(lp, size) * uFx.x; col = over4(col, float4(ra, ra, ra, ra)); }
        if (uVeil.a > 0.0) col = over4(col, uVeil);
        if (uGlass.z > 0.0) {
            float2 st = uStripes.xy + (p / uSizes0.xy) * (uStripes.zw - uStripes.xy);
            st = clamp(st, uStripes.xy + 0.5, uStripes.zw - 0.5);
            float a = tAtlas.SampleLevel(sLin, st / uSizes0.zw, 0).a * uGlass.z;
            col = over4(col, float4(a, a, a, a));
        }
        if (uOutP.z > 0.5) { float oa = outlineCov(lp, size); if (oa > 0.0) col = over4(col, uOut * oa); }
        int n = (int)(uMisc.x + 0.5);
        int pre = (int)(uMisc.y + 0.5);
        [loop] for (int i = 0; i < pre; i++) {
            float4 s = spriteAt(i, p);
            if (s.a > 0.0) col = over4(col, s);
        }
        if (uEdgeP.z > 0.5) {
            float a = edgeCov(p);
            if (a > 0.0) col = over4(col, uEdge * a);
        }
        [loop] for (int j = pre; j < n; j++) {
            float4 s = spriteAt(j, p);
            if (s.a > 0.0) col = over4(col, s);
        }
    }
    }
    float4 oc = col * cov;
    float4 res = oc + float4(0.0, 0.0, 0.0, sa) * (1.0 - oc.a);
    // a themed window owns its whole rectangle: the corners show what is behind it in the scene, not the
    // real window's own corners underneath
    float m = (themed && inRect) ? 1.0 : res.a;
    PSOut o;
    o.c = res;
    o.m = float4(m, m, m, m);
    return o;
}

// An area whose real window shows through: coverage 0.
PSOut PSHole(VSOut v)
{
    PSOut o;
    o.c = float4(0, 0, 0, 0);
    o.m = float4(0, 0, 0, 0);
    return o;
}

// ---- blur: dual Kawase down and up passes over a region of a texture
cbuffer CBBlur : register(b1)
{
    float4 bSrc;     // region origin in source texels .xy, source texture size .zw
    float4 bBounds;  // the region's extent in source texels: min .xy, max .zw (taps are kept inside)
    float4 bParam;   // x tap offset
};

float4 VSFull(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((float)((id << 1) & 2u), (float)(id & 2u));
    return float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
}

float4 fetchSrc(float2 pos)
{
    pos = clamp(pos, bBounds.xy + 0.5, bBounds.zw - 0.5);
    return tSrc.SampleLevel(sLin, pos / bSrc.zw, 0);
}

float4 PSDown(float4 sv : SV_Position) : SV_Target
{
    float2 s = bSrc.xy + sv.xy * 2.0;
    float o = bParam.x;
    float4 sum = fetchSrc(s) * 4.0;
    sum += fetchSrc(s + float2(-o, -o));
    sum += fetchSrc(s + float2(o, -o));
    sum += fetchSrc(s + float2(-o, o));
    sum += fetchSrc(s + float2(o, o));
    return sum / 8.0;
}

float4 PSUp(float4 sv : SV_Position) : SV_Target
{
    float2 s = bSrc.xy + sv.xy * 0.5;
    float o = bParam.x * 0.5;
    float4 sum = fetchSrc(s + float2(-2.0 * o, 0.0));
    sum += fetchSrc(s + float2(-o, o)) * 2.0;
    sum += fetchSrc(s + float2(0.0, 2.0 * o));
    sum += fetchSrc(s + float2(o, o)) * 2.0;
    sum += fetchSrc(s + float2(2.0 * o, 0.0));
    sum += fetchSrc(s + float2(o, -o)) * 2.0;
    sum += fetchSrc(s + float2(0.0, -2.0 * o));
    sum += fetchSrc(s + float2(-o, -o)) * 2.0;
    return sum / 12.0;
}

// ---- presenting: premultiply by the coverage mask, so unpainted areas are transparent
float4 PSPresent(float4 sv : SV_Position) : SV_Target
{
    int3 ip = int3((int)sv.x, (int)sv.y, 0);
    float3 c = tScene.Load(ip).rgb;
    float m = tMask.Load(ip).r;
    return float4(c * m, m);
}
)HLSL";

// ------------------------------------------------------------ constant data ---

struct CBFrame {
    float outer[4], hole[4], src[4], sizes0[4], sizes1[4], blurA[4], blurB[4], tint[4], glass[4], veil[4], stripes[4], shape[4];
    float inset[8][4];
    float edge[4], edgeBox[4], edgeP[4], misc[4], fx[4], fx2[4], out[4], outp[4];
    float sp[GPU_MAX_SPRITES * 6][4];
};
struct CBBlur { float src[4], bounds[4], param[4]; };

static inline void setv(float* d, float a, float b, float c, float e) { d[0] = a; d[1] = b; d[2] = c; d[3] = e; }
static inline std::string hrs(HRESULT hr) { char b[32]; snprintf(b, sizeof b, "0x%08lX", (unsigned long)hr); return b; }

// One window's captured content, and its title strip.
struct Cap {
    Com<IGraphicsCaptureItem> item;
    Com<IDirect3D11CaptureFramePool> pool;
    Com<IGraphicsCaptureSession> session;
    Com<ID3D11Texture2D> tex; Com<ID3D11ShaderResourceView> srv;
    int tw = 0, th = 0;
    SizeInt32 poolSize{0, 0};
    bool failed = false; HRESULT hr = S_OK; DWORD failTick = 0, retryMs = 2000;
    unsigned frames = 0;
    bool seen = false;
};
struct DecorTex { Com<ID3D11Texture2D> tex; Com<ID3D11ShaderResourceView> srv; int w = 0, h = 0; uint64_t key = ~0ull; bool seen = false; };
// GPU timestamps for the built-in profiler (fxprof.h). A ring of small query sets: marks are recorded while the frame is
// built and read back a few frames later, so measuring never makes the CPU wait for the GPU.
struct GpuTimer {
    static const int R = 8, M = 96;
    struct Slot { Com<ID3D11Query> disj; Com<ID3D11Query> ts[M]; unsigned char cat[M]; int n = 0; bool busy = false; };
    Slot s[R];
    int cur = -1, next = 0;
    ID3D11Device* d = nullptr; ID3D11DeviceContext* c = nullptr;
    void init(ID3D11Device* dev, ID3D11DeviceContext* ctx) { d = dev; c = ctx; }
    bool begin() {
        if (!fxprof::on || !d || cur >= 0) return false;
        for (int k = 0; k < R; k++) {
            int i = (next + k) % R;
            Slot& t = s[i];
            if (t.busy) continue;
            if (!t.disj) { D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}; if (FAILED(d->CreateQuery(&qd, t.disj.put()))) return false; }
            cur = i; next = (i + 1) % R; t.n = 0;
            c->Begin(t.disj.get());
            mark(-1);
            return true;
        }
        return false;   // the GPU is behind: drop this measurement
    }
    // the time since the previous mark is charged to `cat`
    void mark(int cat) {
        if (cur < 0) return;
        Slot& t = s[cur];
        if (t.n >= M) return;
        if (!t.ts[t.n]) { D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP, 0}; if (FAILED(d->CreateQuery(&qd, t.ts[t.n].put()))) return; }
        c->End(t.ts[t.n].get());
        t.cat[t.n] = (unsigned char)(cat + 1);
        t.n++;
    }
    void end() {
        if (cur < 0) return;
        Slot& t = s[cur];
        c->End(t.disj.get());
        t.busy = true;
        cur = -1;
    }
    // read back whatever has finished; category k is reported as fxprof id firstId + k
    void collect(int firstId, int nCats) {
        if (!fxprof::on) return;
        for (int i = 0; i < R; i++) {
            Slot& t = s[i];
            if (!t.busy) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            if (c->GetData(t.disj.get(), &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;   // not ready yet
            UINT64 prev = 0; bool have = true; double sum[16] = {};
            for (int k = 0; k < t.n; k++) {
                UINT64 v = 0;
                if (c->GetData(t.ts[k].get(), &v, sizeof v, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) { have = false; break; }
                if (k > 0 && !dj.Disjoint && dj.Frequency) { int cat = (int)t.cat[k] - 1; if (cat >= 0 && cat < 16) sum[cat] += (double)(v - prev) * 1000.0 / (double)dj.Frequency; }
                prev = v;
            }
            if (!have) continue;
            if (!dj.Disjoint) for (int cat = 0; cat < nCats; cat++) if (sum[cat] > 0) fxprof::add((fxprof::Id)(firstId + cat), sum[cat]);
            t.busy = false;
        }
    }
};

struct Level { Com<ID3D11Texture2D> tex; Com<ID3D11RenderTargetView> rtv; Com<ID3D11ShaderResourceView> srv; int w = 0, h = 0; };

struct Compositor {
    std::string err;
    int W = 0, H = 0;
    bool ok = false;
    bool contentOpaque = false;

    // library entry points, loaded when needed
    typedef HRESULT (WINAPI* PRoInit)(int);
    typedef HRESULT (WINAPI* PRoGetFactory)(HSTRING, REFIID, void**);
    typedef HRESULT (WINAPI* PWinCreateString)(PCNZWCH, UINT32, HSTRING*);
    typedef HRESULT (WINAPI* PWinDeleteString)(HSTRING);
    typedef HRESULT (WINAPI* PMakeDevice)(IDXGIDevice*, IInspectable**);
    typedef HRESULT (WINAPI* PD3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    typedef HRESULT (WINAPI* PDCompCreate)(IUnknown*, REFIID, void**);
    PRoGetFactory pGetFactory = nullptr; PWinCreateString pCreateString = nullptr; PWinDeleteString pDeleteString = nullptr;
    PMakeDevice pMakeDevice = nullptr; PD3DCompile pCompile = nullptr; PDCompCreate pDCompCreate = nullptr;

    Com<ID3D11Device> dev; Com<ID3D11DeviceContext> ctx; Com<IDXGIDevice> dxgi;
    Com<IDXGISwapChain1> sc; Com<IDCompositionDevice> dcDev; Com<IDCompositionTarget> dcTarget; Com<IDCompositionVisual> dcVisual;
    Com<IDirect3DDevice> rtDev;                       // the same device, as the WinRT type capture wants
    Com<IGraphicsCaptureItemInterop> interop; Com<IDirect3D11CaptureFramePoolStatics2> statics;

    Com<ID3D11VertexShader> vsQuad, vsFull;
    Com<ID3D11PixelShader> psWindow, psHole, psDown, psUp, psPresent;
    Com<ID3D11SamplerState> samp;
    Com<ID3D11BlendState> bsWindow, bsScene, bsHole, bsNone;
    Com<ID3D11RasterizerState> rs;
    Com<ID3D11Buffer> cbFrame, cbBlur;
    Com<ID3D11Texture2D> scene, mask; Com<ID3D11RenderTargetView> sceneRtv, maskRtv; Com<ID3D11ShaderResourceView> sceneSrv, maskSrv;
    Level down[5], up[4];                             // dual-Kawase pyramid, index = level (1 = half size)
    Com<ID3D11Texture2D> atlasTex; Com<ID3D11ShaderResourceView> atlasSrv; int atlasW = 1, atlasH = 1; const void* atlasOf = nullptr;
    Com<ID3D11Texture2D> wallTex; Com<ID3D11ShaderResourceView> wallSrv; int wallW = 0, wallH = 0;
    Com<ID3D11Texture2D> dummyTex; Com<ID3D11ShaderResourceView> dummySrv;
    std::unordered_map<HWND, Cap> caps;
    // Starting a capture is a call into another process (GraphicsCapture.dll talks to the desktop compositor and the target
    // window) with no timeout, and a window that does not answer used to freeze fauxdwm completely. So starting and stopping
    // captures happens on short-lived worker threads, and a start that takes too long is given up on.
    struct StartJob { HWND h = nullptr; Cap cap; std::atomic<int> state{0}; std::atomic<const char*> step{"queued"}; DWORD t0 = 0; bool abandoned = false; };
    std::unordered_map<HWND, std::shared_ptr<StartJob>> starting;
    std::unordered_map<HWND, DecorTex> decors;
    unsigned drawCalls = 0, blurPasses = 0;
    GpuTimer gtRender, gtPoll;                        // profiler: GPU timestamps for the frame and for the capture copies
    double lastPresentMs = 0;

    // ---------------------------------------------------------------- setup ---

    HSTRING hs(const wchar_t* s) { HSTRING h = nullptr; pCreateString(s, (UINT32)wcslen(s), &h); return h; }
    template <class T> HRESULT factory(const wchar_t* cls, const GUID& iid, Com<T>& out) {
        HSTRING h = hs(cls);
        HRESULT hr = pGetFactory(h, iid, out.putv());
        pDeleteString(h);
        return hr;
    }
    bool fail(const std::string& what, HRESULT hr) { err = what + " failed: " + hrs(hr); return false; }

    bool compile(const char* entry, const char* profile, Com<ID3DBlob>& out) {
        Com<ID3DBlob> errs;
        HRESULT hr = pCompile(kHlsl, strlen(kHlsl), "fauxdwm.hlsl", nullptr, nullptr, entry, profile, 0, 0, out.put(), errs.put());
        if (FAILED(hr)) {
            err = std::string("shader ") + entry + " did not compile: ";
            if (errs) err.append((const char*)errs->GetBufferPointer(), errs->GetBufferSize());
            return false;
        }
        return true;
    }

    bool init(HWND host, int w, int h) {
        W = w; H = h;
        HMODULE combase = LoadLibraryW(L"combase.dll");
        HMODULE d3dc = LoadLibraryW(L"d3dcompiler_47.dll");
        HMODULE dcomp = LoadLibraryW(L"dcomp.dll");
        HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");
        if (!combase || !d3dc || !dcomp || !d3d11) { err = "combase, d3dcompiler_47, dcomp or d3d11 is missing"; return false; }
        auto sym = [&](HMODULE m, const char* n) { return (void*)GetProcAddress(m, n); };
        pGetFactory = (PRoGetFactory)sym(combase, "RoGetActivationFactory");
        pCreateString = (PWinCreateString)sym(combase, "WindowsCreateString");
        pDeleteString = (PWinDeleteString)sym(combase, "WindowsDeleteString");
        PRoInit pRoInit = (PRoInit)sym(combase, "RoInitialize");
        pMakeDevice = (PMakeDevice)sym(d3d11, "CreateDirect3D11DeviceFromDXGIDevice");
        pCompile = (PD3DCompile)sym(d3dc, "D3DCompile");
        pDCompCreate = (PDCompCreate)sym(dcomp, "DCompositionCreateDevice");
        if (!pGetFactory || !pCreateString || !pDeleteString || !pRoInit || !pMakeDevice || !pCompile || !pDCompCreate) {
            err = "this Windows has no Windows.Graphics.Capture / DirectComposition entry points"; return false;
        }
        pRoInit(1 /* RO_INIT_MULTITHREADED */);

        HRESULT hr;
        D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        D3D_FEATURE_LEVEL got;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, lv, 2, D3D11_SDK_VERSION, dev.put(), &got, ctx.put());
        if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, lv + 1, 1, D3D11_SDK_VERSION, dev.put(), &got, ctx.put());
        if (FAILED(hr)) return fail("D3D11CreateDevice", hr);
        if (FAILED(hr = dev->QueryInterface(__uuidof(IDXGIDevice), dxgi.putv()))) return fail("IDXGIDevice", hr);
        { // capture frames are produced on other threads with this same device
            Com<ID3D11Multithread> mt;
            if (SUCCEEDED(dev->QueryInterface(__uuidof(ID3D11Multithread), mt.putv()))) mt->SetMultithreadProtected(TRUE);
        }

        // WinRT view of the device, and the capture factories
        Com<IInspectable> insp;
        if (FAILED(hr = pMakeDevice(dxgi.get(), insp.put()))) return fail("CreateDirect3D11DeviceFromDXGIDevice", hr);
        if (FAILED(hr = insp->QueryInterface(kIID_Device, rtDev.putv()))) return fail("IDirect3DDevice", hr);
        if (FAILED(hr = factory(L"Windows.Graphics.Capture.GraphicsCaptureItem", kIID_Interop, interop))) return fail("GraphicsCaptureItem factory (needs Windows 10 1903 or later)", hr);
        if (FAILED(hr = factory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", kIID_PoolStatics2, statics))) return fail("Direct3D11CaptureFramePool factory (needs Windows 10 2004 or later)", hr);

        // swap chain on a DirectComposition visual: premultiplied alpha, click-through window
        Com<IDXGIAdapter> adapter; Com<IDXGIFactory2> fac;
        if (FAILED(hr = dxgi->GetAdapter(adapter.put()))) return fail("GetAdapter", hr);
        if (FAILED(hr = adapter->GetParent(__uuidof(IDXGIFactory2), fac.putv()))) return fail("IDXGIFactory2", hr);
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = (UINT)W; sd.Height = (UINT)H; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2; sd.Scaling = DXGI_SCALING_STRETCH;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(hr = fac->CreateSwapChainForComposition(dev.get(), &sd, nullptr, sc.put()))) return fail("CreateSwapChainForComposition", hr);
        if (FAILED(hr = pDCompCreate(dxgi.get(), __uuidof(IDCompositionDevice), dcDev.putv()))) return fail("DCompositionCreateDevice", hr);
        if (FAILED(hr = dcDev->CreateTargetForHwnd(host, TRUE, dcTarget.put()))) return fail("CreateTargetForHwnd", hr);
        if (FAILED(hr = dcDev->CreateVisual(dcVisual.put()))) return fail("CreateVisual", hr);
        if (FAILED(hr = dcVisual->SetContent(sc.get()))) return fail("SetContent", hr);
        if (FAILED(hr = dcTarget->SetRoot(dcVisual.get()))) return fail("SetRoot", hr);
        if (FAILED(hr = dcDev->Commit())) return fail("Commit", hr);

        // shaders
        Com<ID3DBlob> b;
        if (!compile("VSQuad", "vs_5_0", b)) return false;
        if (FAILED(hr = dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, vsQuad.put()))) return fail("vsQuad", hr);
        if (!compile("VSFull", "vs_5_0", b)) return false;
        if (FAILED(hr = dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, vsFull.put()))) return fail("vsFull", hr);
        struct PS { const char* name; Com<ID3D11PixelShader>* out; } list[] = {
            {"PSWindow", &psWindow}, {"PSHole", &psHole}, {"PSDown", &psDown}, {"PSUp", &psUp}, {"PSPresent", &psPresent}};
        for (PS& e : list) {
            if (!compile(e.name, "ps_5_0", b)) return false;
            if (FAILED(hr = dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, e.out->put()))) return fail(e.name, hr);
        }

        // fixed state
        D3D11_SAMPLER_DESC sm{};
        sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sm.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(hr = dev->CreateSamplerState(&sm, samp.put()))) return fail("sampler", hr);
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
        if (FAILED(hr = dev->CreateRasterizerState(&rd, rs.put()))) return fail("rasterizer", hr);
        auto blend = [&](Com<ID3D11BlendState>& out, bool over0, UINT mask0, bool over1, UINT mask1) {
            D3D11_BLEND_DESC bd{};
            bd.IndependentBlendEnable = TRUE;
            D3D11_RENDER_TARGET_BLEND_DESC* r[2] = {&bd.RenderTarget[0], &bd.RenderTarget[1]};
            bool ov[2] = {over0, over1}; UINT mk[2] = {mask0, mask1};
            for (int i = 0; i < 2; i++) {
                r[i]->BlendEnable = ov[i];
                r[i]->SrcBlend = D3D11_BLEND_ONE; r[i]->DestBlend = D3D11_BLEND_INV_SRC_ALPHA; r[i]->BlendOp = D3D11_BLEND_OP_ADD;
                r[i]->SrcBlendAlpha = D3D11_BLEND_ONE; r[i]->DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; r[i]->BlendOpAlpha = D3D11_BLEND_OP_ADD;
                r[i]->RenderTargetWriteMask = (UINT8)mk[i];
            }
            return dev->CreateBlendState(&bd, out.put());
        };
        const UINT all = D3D11_COLOR_WRITE_ENABLE_ALL, red = D3D11_COLOR_WRITE_ENABLE_RED;
        if (FAILED(hr = blend(bsWindow, true, all, true, red))) return fail("blend window", hr);    // premultiplied over, colour and mask
        if (FAILED(hr = blend(bsScene, false, all, false, 0))) return fail("blend scene", hr);       // replace colour, leave the mask
        if (FAILED(hr = blend(bsHole, false, 0, false, red))) return fail("blend hole", hr);         // leave colour, clear the mask
        if (FAILED(hr = blend(bsNone, false, all, false, all))) return fail("blend none", hr);

        D3D11_BUFFER_DESC bdsc{};
        bdsc.ByteWidth = sizeof(CBFrame); bdsc.Usage = D3D11_USAGE_DYNAMIC; bdsc.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bdsc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(hr = dev->CreateBuffer(&bdsc, nullptr, cbFrame.put()))) return fail("frame constants", hr);
        bdsc.ByteWidth = sizeof(CBBlur);
        if (FAILED(hr = dev->CreateBuffer(&bdsc, nullptr, cbBlur.put()))) return fail("blur constants", hr);

        // a 1x1 texture for slots that have nothing to show
        uint32_t zero = 0;
        if (!makeTexture(1, 1, &zero, dummyTex, dummySrv)) return false;
        if (!makeTargets()) return false;
        gtRender.init(dev.get(), ctx.get()); gtPoll.init(dev.get(), ctx.get());
        ok = true;
        return true;
    }

    // ------------------------------------------------------------ resources ---

    bool makeTexture(int w, int h, const void* px, Com<ID3D11Texture2D>& tex, Com<ID3D11ShaderResourceView>& srv) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd{px, (UINT)w * 4, 0};
        HRESULT hr = dev->CreateTexture2D(&td, px ? &sd : nullptr, tex.put());
        if (FAILED(hr)) return fail("CreateTexture2D", hr);
        if (FAILED(hr = dev->CreateShaderResourceView(tex.get(), nullptr, srv.put()))) return fail("CreateShaderResourceView", hr);
        return true;
    }
    bool makeTarget(int w, int h, DXGI_FORMAT fmt, Com<ID3D11Texture2D>& tex, Com<ID3D11RenderTargetView>& rtv, Com<ID3D11ShaderResourceView>& srv) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = fmt;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        HRESULT hr = dev->CreateTexture2D(&td, nullptr, tex.put());
        if (FAILED(hr)) return fail("render target", hr);
        if (FAILED(hr = dev->CreateRenderTargetView(tex.get(), nullptr, rtv.put()))) return fail("render target view", hr);
        if (FAILED(hr = dev->CreateShaderResourceView(tex.get(), nullptr, srv.put()))) return fail("render target SRV", hr);
        return true;
    }
    // the scene, its mask, and the blur pyramid (sized for the largest region: the whole canvas plus padding)
    bool makeTargets() {
        if (!makeTarget(W, H, DXGI_FORMAT_B8G8R8A8_UNORM, scene, sceneRtv, sceneSrv)) return false;
        if (!makeTarget(W, H, DXGI_FORMAT_R8_UNORM, mask, maskRtv, maskSrv)) return false;
        for (int k = 1; k <= 4; k++) {
            int w = (W + 64) >> k, h = (H + 64) >> k;
            w = std::max(w + 2, 2); h = std::max(h + 2, 2);
            down[k].w = w; down[k].h = h;
            if (!makeTarget(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, down[k].tex, down[k].rtv, down[k].srv)) return false;
            if (k < 4) { up[k].w = w; up[k].h = h; if (!makeTarget(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, up[k].tex, up[k].rtv, up[k].srv)) return false; }
        }
        return true;
    }
    bool resize(int w, int h) {
        if (!ok || (w == W && h == H)) return true;
        W = w; H = h;
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        sceneRtv.reset(); sceneSrv.reset(); scene.reset(); maskRtv.reset(); maskSrv.reset(); mask.reset();
        for (auto& l : down) { l.rtv.reset(); l.srv.reset(); l.tex.reset(); }
        for (auto& l : up) { l.rtv.reset(); l.srv.reset(); l.tex.reset(); }
        HRESULT hr = sc->ResizeBuffers(0, (UINT)W, (UINT)H, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) { ok = false; return fail("ResizeBuffers", hr); }
        if (!makeTargets()) { ok = false; return false; }
        return true;
    }

    // the style's image atlas (premultiplied BGRA), uploaded when the engine changes
    bool setAtlas(const Image* a, const void* owner) {
        if (atlasOf == owner && atlasTex) return true;
        atlasOf = owner; atlasTex.reset(); atlasSrv.reset();
        if (!a || !a->ok()) { atlasW = atlasH = 1; return true; }
        atlasW = a->w; atlasH = a->h;
        return makeTexture(a->w, a->h, a->px.data(), atlasTex, atlasSrv);
    }
    // the desktop picture, already scaled to the canvas: only ever seen through the blur
    bool setWallpaper(const Image& im) {
        wallTex.reset(); wallSrv.reset(); wallW = wallH = 0;
        if (!im.ok()) return true;
        wallW = im.w; wallH = im.h;
        return makeTexture(im.w, im.h, im.px.data(), wallTex, wallSrv);
    }

    // ------------------------------------------------------------- capture ---

    bool startCapture(HWND h, Cap& c, std::atomic<const char*>* step = nullptr) {
        auto at = [&](const char* t) { if (step) step->store(t); };
        at("CreateForWindow");
        HRESULT hr = interop->CreateForWindow(h, kIID_Item, c.item.putv());
        if (FAILED(hr)) { c.hr = hr; return false; }
        at("item size");
        SizeInt32 sz{0, 0};
        if (FAILED(hr = c.item->get_Size(&sz)) || sz.Width <= 0 || sz.Height <= 0) { c.hr = FAILED(hr) ? hr : E_FAIL; return false; }
        at("CreateFreeThreaded");
        hr = statics->CreateFreeThreaded(rtDev.get(), ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, 3, sz, c.pool.put());
        if (FAILED(hr)) { c.hr = hr; return false; }
        c.poolSize = sz;
        at("CreateCaptureSession");
        if (FAILED(hr = c.pool->CreateCaptureSession(c.item.get(), c.session.put()))) { c.hr = hr; return false; }
        at("session options");
        Com<IGraphicsCaptureSession2> s2;
        if (SUCCEEDED(c.session->QueryInterface(kIID_Session2, s2.putv()))) s2->put_IsCursorCaptureEnabled(FALSE); // the real cursor is not part of the picture
        Com<IGraphicsCaptureSession3> s3;
        if (SUCCEEDED(c.session->QueryInterface(kIID_Session3, s3.putv()))) s3->put_IsBorderRequired(FALSE);        // may be refused; the border is under our window anyway
        at("StartCapture");
        if (FAILED(hr = c.session->StartCapture())) { c.hr = hr; return false; }
        return true;
    }

    struct StartArg { Compositor* self; std::shared_ptr<StartJob> job; };
    static DWORD WINAPI startThread(LPVOID p) {
        StartArg* a = (StartArg*)p;
        typedef HRESULT (WINAPI* PRoInit)(int);
        if (auto ri = (PRoInit)(void*)GetProcAddress(GetModuleHandleW(L"combase.dll"), "RoInitialize")) ri(1);
        bool ok = a->self->startCapture(a->job->h, a->job->cap, &a->job->step);
        if (!ok) { a->job->cap.session.reset(); a->job->cap.pool.reset(); a->job->cap.item.reset(); }
        a->job->step.store("done");
        a->job->state.store(ok ? 1 : 2);
        delete a;   // if the job was given up on, this also frees the capture on this thread
        return 0;
    }
    void startAsync(HWND h) {
        auto job = std::make_shared<StartJob>();
        job->h = h; job->t0 = GetTickCount();
        starting[h] = job;
        HANDLE t = CreateThread(nullptr, 0, startThread, new StartArg{this, job}, 0, nullptr);
        if (t) CloseHandle(t);
        else { job->state.store(2); }
    }
    // closing a capture talks to the other side as well: let a worker thread do it
    static DWORD WINAPI disposeThread(LPVOID p) { delete (Cap*)p; return 0; }
    static void dispose(Cap& c) {
        if (!c.session && !c.pool && !c.item) return;
        Cap* mv = new Cap(std::move(c));
        HANDLE t = CreateThread(nullptr, 0, disposeThread, mv, 0, nullptr);
        if (t) CloseHandle(t); else delete mv;
    }
    // move finished starts into `caps`; give up on the ones that take too long
    void reapStarts() {
        if (starting.empty()) return;
        const DWORD now = GetTickCount();
        for (auto it = starting.begin(); it != starting.end();) {
            StartJob& j = *it->second;
            int st = j.state.load();
            if (st != 0) {
                Cap& c = caps[it->first];
                c = std::move(j.cap);
                c.seen = true;
                if (st == 2) { c.failed = true; c.failTick = now; c.retryMs = 2000; }
                it = starting.erase(it);
            } else if (now - j.t0 > 5000) {
                char b[300];
                snprintf(b, sizeof b, "starting a capture of this window has taken over 5 s and was given up on; it is stuck in: %s", j.step.load());
                fxwatch::note(it->first, b);
                Cap& c = caps[it->first];
                c.failed = true; c.failTick = now; c.retryMs = 60000; c.seen = true;   // try again in a minute
                it = starting.erase(it);
            } else ++it;
        }
    }

    // Start capturing the windows we are asked to paint, stop capturing the ones that went away.
    void syncCaptures(const std::vector<HWND>& wanted) {
        reapStarts();
        for (auto& kv : caps) kv.second.seen = false;
        for (auto& kv : decors) kv.second.seen = false;
        for (HWND h : wanted) {
            auto it = caps.find(h);
            if (it == caps.end()) {
                if (!starting.count(h)) startAsync(h);
            } else {
                it->second.seen = true;
                if (it->second.failed && GetTickCount() - it->second.failTick > it->second.retryMs && !starting.count(h)) {
                    dispose(it->second); caps.erase(it); startAsync(h);
                }
            }
            auto d = decors.find(h);
            if (d != decors.end()) d->second.seen = true;
        }
        for (auto it = starting.begin(); it != starting.end();) {   // windows that went away while their capture was starting
            if (std::find(wanted.begin(), wanted.end(), it->first) == wanted.end()) {
                if (it->second->state.load() == 0) it->second->abandoned = true;
                it = starting.erase(it);   // the worker owns the job now and frees it when it finishes
            } else ++it;
        }
        for (auto it = caps.begin(); it != caps.end();) {
            if (it->second.seen) ++it; else { dispose(it->second); it = caps.erase(it); }
        }
        for (auto it = decors.begin(); it != decors.end();) it = it->second.seen ? std::next(it) : decors.erase(it);
    }

    // Take the newest frame of every capture. Returns true when anything changed.
    bool poll() {
        fxprof::Scope sp(fxprof::CpuPoll);
        reapStarts();
        bool changed = false, timing = false;
        for (auto& kv : caps) {
            Cap& c = kv.second;
            if (c.failed || !c.pool) continue;
            Com<IDirect3D11CaptureFrame> last;
            for (int guard = 0; guard < 8; guard++) {
                Com<IDirect3D11CaptureFrame> f;
                if (FAILED(c.pool->TryGetNextFrame(f.put())) || !f) break;
                last = std::move(f);
            }
            if (!last) continue;
            SizeInt32 cs{0, 0};
            Com<IDirect3DSurface> surf; Com<DxgiAccess> acc; Com<ID3D11Texture2D> src;
            if (FAILED(last->get_ContentSize(&cs)) || cs.Width <= 0 || cs.Height <= 0) continue;
            if (FAILED(last->get_Surface(surf.put())) || FAILED(surf->QueryInterface(kIID_Access, acc.putv())) ||
                FAILED(acc->GetInterface(__uuidof(ID3D11Texture2D), src.putv()))) continue;
            D3D11_TEXTURE2D_DESC sd{};
            src->GetDesc(&sd);
            int cw = std::min<int>(cs.Width, (int)sd.Width), ch = std::min<int>(cs.Height, (int)sd.Height);
            if (c.tw != cw || c.th != ch || !c.tex) {
                c.tex.reset(); c.srv.reset();
                D3D11_TEXTURE2D_DESC td{};
                td.Width = (UINT)cw; td.Height = (UINT)ch; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                if (FAILED(dev->CreateTexture2D(&td, nullptr, c.tex.put())) || FAILED(dev->CreateShaderResourceView(c.tex.get(), nullptr, c.srv.put()))) { c.tex.reset(); c.srv.reset(); continue; }
                c.tw = cw; c.th = ch;
            }
            D3D11_BOX box{0, 0, 0, (UINT)cw, (UINT)ch, 1};
            if (fxprof::on && !timing) timing = gtPoll.begin();
            ctx->CopySubresourceRegion(c.tex.get(), 0, 0, 0, 0, src.get(), 0, &box);
            fxprof::count(fxprof::CCapFrames); fxprof::count(fxprof::CCopyMPix, (double)cw * ch / 1e6);
            if (cs.Width != c.poolSize.Width || cs.Height != c.poolSize.Height) { // the window was resized: new buffers of the new size
                if (SUCCEEDED(c.pool->Recreate(rtDev.get(), ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, 3, cs))) c.poolSize = cs;
            }
            c.frames++;
            changed = true;
        }
        if (timing) { gtPoll.mark(0); gtPoll.end(); }
        gtPoll.collect(fxprof::GpuCapture, 1);
        return changed;
    }

    bool haveContent(HWND h) const {
        auto it = caps.find(h);
        return it != caps.end() && it->second.tex && it->second.srv;
    }

    // ------------------------------------------------------------- drawing ---

    void setViewport(int w, int h) {
        D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
        ctx->RSSetViewports(1, &vp);
    }
    void unbindSrvs() {
        ID3D11ShaderResourceView* nul[7] = {};
        ctx->PSSetShaderResources(0, 7, nul);
    }

    // The dual-Kawase pyramid over region `r` of the scene. Returns the region actually blurred; the
    // result is in up[1] (half size), whose texel (0, 0) lies at the region's top-left.
    IRect blurRegion(IRect outer, double scale) {
        int L = scale >= 1.5 ? 4 : 3;
        int unit = 1 << L, pad = unit * 2;
        IRect r = isect(IRect{outer.l - pad, outer.t - pad, outer.r + pad, outer.b + pad}, IRect{0, 0, W, H});
        if (r.empty()) return IRect{};
        int rw = (r.w() + unit - 1) / unit * unit, rh = (r.h() + unit - 1) / unit * unit;
        unbindSrvs();
        ctx->VSSetShader(vsFull.get(), nullptr, 0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->OMSetBlendState(bsNone.get(), nullptr, 0xffffffff);
        ctx->PSSetSamplers(0, 1, &samp.p);
        ctx->PSSetConstantBuffers(1, 1, &cbBlur.p);
        auto pass = [&](Level& dst, int dw, int dh, ID3D11ShaderResourceView* srcSrv, float ox, float oy, float tw, float th, float bw, float bh, bool upPass) {
            ID3D11RenderTargetView* rtv = dst.rtv.get();
            ctx->OMSetRenderTargets(1, &rtv, nullptr);
            setViewport(dw, dh);
            CBBlur cb{};
            setv(cb.src, ox, oy, tw, th); setv(cb.bounds, 0, 0, bw, bh); setv(cb.param, 1.0f, 0, 0, 0);
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ctx->Map(cbBlur.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, &cb, sizeof cb); ctx->Unmap(cbBlur.get(), 0); }
            ctx->PSSetShader(upPass ? psUp.get() : psDown.get(), nullptr, 0);
            ctx->PSSetShaderResources(4, 1, &srcSrv);
            ctx->Draw(3, 0);
            ID3D11ShaderResourceView* nul = nullptr;
            ctx->PSSetShaderResources(4, 1, &nul);
            blurPasses++;
        };
        // down: scene -> half -> quarter ...
        pass(down[1], rw >> 1, rh >> 1, sceneSrv.get(), (float)r.l, (float)r.t, (float)W, (float)H, (float)W, (float)H, false);
        for (int k = 2; k <= L; k++)
            pass(down[k], rw >> k, rh >> k, down[k - 1].srv.get(), 0, 0, (float)down[k - 1].w, (float)down[k - 1].h, (float)(rw >> (k - 1)), (float)(rh >> (k - 1)), false);
        // up: back to half size
        for (int k = L - 1; k >= 1; k--) {
            Level& from = k == L - 1 ? down[L] : up[k + 1];
            pass(up[k], rw >> k, rh >> k, from.srv.get(), 0, 0, (float)from.w, (float)from.h, (float)(rw >> (k + 1)), (float)(rh >> (k + 1)), true);
        }
        return r;
    }

    void uploadDecor(HWND h, const Image* im, uint64_t key) {
        if (!im || !im->ok()) return;
        DecorTex& d = decors[h];
        d.seen = true;
        if (d.key == key && d.tex && d.w == im->w && d.h == im->h) return;
        if (!d.tex || d.w != im->w || d.h != im->h) {
            d.tex.reset(); d.srv.reset();
            if (!makeTexture(im->w, im->h, im->px.data(), d.tex, d.srv)) return;
            d.w = im->w; d.h = im->h;
        } else ctx->UpdateSubresource(d.tex.get(), 0, nullptr, im->px.data(), (UINT)im->w * 4, 0);
        d.key = key;
    }

    void fillCB(CBFrame& cb, const GpuItem& it, const Cap* cap, bool plain, const IRect& blurR, double scale) {
        memset(&cb, 0, sizeof cb);
        const GpuFrame& f = it.frame;
        IRect outer = plain ? it.fr : f.outer, hole = plain ? it.fr : f.hole;
        setv(cb.outer, (float)outer.l, (float)outer.t, (float)outer.r, (float)outer.b);
        setv(cb.hole, (float)hole.l, (float)hole.t, (float)hole.r, (float)hole.b);
        float tw = cap ? (float)cap->tw : 1.0f, th = cap ? (float)cap->th : 1.0f;
        if (plain) setv(cb.src, 0, 0, tw, th);
        else {
            // the capture's top-left is the window's visible top-left; the hole is a piece of it
            float kx = it.fr.w() > 0 ? tw / (float)it.fr.w() : 1.0f, ky = it.fr.h() > 0 ? th / (float)it.fr.h() : 1.0f;
            setv(cb.src, (hole.l - it.fr.l) * kx, (hole.t - it.fr.t) * ky, (hole.r - it.fr.l) * kx, (hole.b - it.fr.t) * ky);
        }
        auto d = decors.find(it.h);
        float dw = d != decors.end() ? (float)d->second.w : 1.0f, dh = d != decors.end() ? (float)d->second.h : 1.0f;
        setv(cb.sizes0, (float)W, (float)H, (float)atlasW, (float)atlasH);
        setv(cb.sizes1, tw, th, dw, dh);
        if (plain) return;
        (void)scale;
        setv(cb.blurA, (float)blurR.l, (float)blurR.t, 0.5f, 0);
        setv(cb.blurB, (float)up[1].w, (float)up[1].h, 0, 0);
        memcpy(cb.tint, f.tint, sizeof cb.tint);
        setv(cb.glass, f.hiPeak, (float)f.titleH, f.stripeAlpha, (float)((f.glass ? 1 : 0) | (f.rounded ? 2 : 0) | 4));
        setv(cb.fx, f.reflect, f.shadowMargin, f.shadowAlpha, f.shadowRadius);
        setv(cb.fx2, f.shadowOffset, 0, 0, 0);
        memcpy(cb.out, f.outline, sizeof cb.out);
        setv(cb.outp, f.outlineRadius, f.outlineThick, f.outlineOn ? 1.0f : 0.0f, 0);
        memcpy(cb.veil, f.veil, sizeof cb.veil);
        setv(cb.stripes, (float)f.stripes.l, (float)f.stripes.t, (float)f.stripes.r, (float)f.stripes.b);
        setv(cb.shape, f.scale, (float)(f.rounded ? f.cornerRows : 0), 0, 0);
        for (int c = 0; c < 4; c++) { memcpy(cb.inset[c * 2], &f.inset[c][0], 16); memcpy(cb.inset[c * 2 + 1], &f.inset[c][4], 16); }
        memcpy(cb.edge, f.edge, sizeof cb.edge);
        setv(cb.edgeBox, (float)f.edgeBox.l, (float)f.edgeBox.t, (float)f.edgeBox.r, (float)f.edgeBox.b);
        setv(cb.edgeP, f.edgeRadius, f.edgeThick, f.edgeOn ? 1.0f : 0.0f, 0);
        int n = (int)std::min<size_t>(f.sprites.size(), GPU_MAX_SPRITES);
        setv(cb.misc, (float)n, (float)std::min(f.nPre, n), 0, 0);
        for (int i = 0; i < n; i++) {
            const GpuSprite& s = f.sprites[i];
            float (*q)[4] = &cb.sp[i * 6];
            memcpy(q[0], s.X, 16);
            if (s.solid) memcpy(q[1], s.color, 16); else memcpy(q[1], s.SX, 16);
            memcpy(q[2], s.Y, 16); memcpy(q[3], s.SY, 16);
            memcpy(q[4], s.clip, 16);
            setv(q[5], s.opacity, (float)s.tex, s.solid ? 1.0f : 0.0f, 0);
        }
    }

    void drawQuad(const CBFrame& cb, ID3D11ShaderResourceView* content, ID3D11ShaderResourceView* decor, ID3D11ShaderResourceView* blur) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(cbFrame.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
        memcpy(m.pData, &cb, sizeof cb);
        ctx->Unmap(cbFrame.get(), 0);
        ctx->VSSetConstantBuffers(0, 1, &cbFrame.p);
        ctx->PSSetConstantBuffers(0, 1, &cbFrame.p);
        ID3D11ShaderResourceView* srvs[4] = {atlasSrv ? atlasSrv.get() : dummySrv.get(), decor ? decor : dummySrv.get(), content, blur ? blur : dummySrv.get()};
        ctx->PSSetShaderResources(0, 4, srvs);
        ctx->Draw(4, 0);
        drawCalls++;
    }

    // Paint the scene back to front and present it. `items` is bottom to top.
    bool render(const std::vector<GpuItem>& items) {
        if (!ok) return false;
        fxprof::Scope spRender(fxprof::CpuComp);
        drawCalls = blurPasses = 0;
        const bool timing = gtRender.begin();
        fxwatch::at("compositor: building the frame");
        for (const GpuItem& it : items) if (it.themed && it.decor) uploadDecor(it.h, it.decor, it.decorKey);

        const float zero[4] = {0, 0, 0, 0};
        unbindSrvs();
        ctx->ClearRenderTargetView(sceneRtv.get(), zero);
        ctx->ClearRenderTargetView(maskRtv.get(), zero);
        ctx->RSSetState(rs.get());
        ctx->PSSetSamplers(0, 1, &samp.p);

        // the desktop picture: paint it into the scene, not into the mask (so the real desktop stays visible)
        ID3D11RenderTargetView* rt2[2] = {sceneRtv.get(), maskRtv.get()};
        ctx->OMSetRenderTargets(2, rt2, nullptr);
        setViewport(W, H);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetShader(vsQuad.get(), nullptr, 0);
        ctx->PSSetShader(psWindow.get(), nullptr, 0);
        if (wallSrv) {
            ctx->OMSetBlendState(bsScene.get(), nullptr, 0xffffffff);
            GpuItem wp; wp.fr = IRect{0, 0, W, H};
            CBFrame cb;
            Cap fake; fake.tw = wallW; fake.th = wallH;
            fillCB(cb, wp, &fake, true, IRect{}, 1.0);
            cb.misc[2] = 1.0f; // opaque
            drawQuad(cb, wallSrv.get(), nullptr, nullptr);
        }
        if (timing) gtRender.mark(0);

        for (const GpuItem& it : items) {
            if (it.skip) continue;
            auto ci = caps.find(it.h);
            bool have = haveContent(it.h);
            if (!have) { // nothing to paint yet (or ever): leave a hole so the real window shows
                ctx->OMSetRenderTargets(2, rt2, nullptr);
                ctx->OMSetBlendState(bsHole.get(), nullptr, 0xffffffff);
                ctx->VSSetShader(vsQuad.get(), nullptr, 0);
                ctx->PSSetShader(psHole.get(), nullptr, 0);
                setViewport(W, H);
                CBFrame cb; GpuItem q; q.fr = it.fr;
                fillCB(cb, q, nullptr, true, IRect{}, 1.0);
                drawQuad(cb, dummySrv.get(), nullptr, nullptr);
                continue;
            }
            const Cap& cap = ci->second;
            IRect br;
            bool glass = it.themed && it.frame.glass;
            if (glass) {
                br = blurRegion(it.frame.outer, it.frame.scale);
                if (br.empty()) glass = false;
                if (timing) gtRender.mark(1);
            }
            ctx->OMSetRenderTargets(2, rt2, nullptr);
            setViewport(W, H);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            ctx->VSSetShader(vsQuad.get(), nullptr, 0);
            ctx->PSSetShader(psWindow.get(), nullptr, 0);
            ctx->OMSetBlendState(bsWindow.get(), nullptr, 0xffffffff);
            ctx->PSSetSamplers(0, 1, &samp.p);
            CBFrame cb;
            GpuItem draw = it;
            if (!glass) draw.frame.glass = false;
            fillCB(cb, draw, &cap, !it.themed, br, it.frame.scale);
            if (contentOpaque) cb.misc[2] = 1.0f;
            if (it.themed && !glass) cb.tint[3] = 1.0f; // no blur to show through: plain tint
            auto d = decors.find(it.h);
            // the one draw call of this window: its frame and its contents together
            drawQuad(cb, cap.srv.get(), d != decors.end() ? d->second.srv.get() : nullptr, glass ? up[1].srv.get() : nullptr);
            unbindSrvs();
            if (timing) gtRender.mark(2);
        }

        // present: colour times coverage, into the swap chain
        Com<ID3D11Texture2D> back;
        if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), back.putv()))) return false;
        Com<ID3D11RenderTargetView> brtv;
        if (FAILED(dev->CreateRenderTargetView(back.get(), nullptr, brtv.put()))) return false;
        ID3D11RenderTargetView* r1 = brtv.get();
        ctx->OMSetRenderTargets(1, &r1, nullptr);
        setViewport(W, H);
        ctx->OMSetBlendState(bsNone.get(), nullptr, 0xffffffff);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vsFull.get(), nullptr, 0);
        ctx->PSSetShader(psPresent.get(), nullptr, 0);
        ID3D11ShaderResourceView* srvs[2] = {sceneSrv.get(), maskSrv.get()};
        ctx->PSSetShaderResources(5, 2, srvs);
        ctx->Draw(3, 0);
        unbindSrvs();
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        if (timing) { gtRender.mark(3); gtRender.end(); }
        double tp0 = fxprof::on ? fxprof::nowMs() : 0;
        fxwatch::at("compositor: Present");
        HRESULT hr = sc->Present(0, 0);
        if (fxprof::on) {
            double tp1 = fxprof::nowMs();
            fxprof::add(fxprof::CpuPresent, tp1 - tp0);
            if (lastPresentMs) fxprof::add(fxprof::FrameGap, tp1 - lastPresentMs);
            lastPresentMs = tp1;
            fxprof::count(fxprof::CFrames); fxprof::count(fxprof::CBlurPasses, blurPasses); fxprof::count(fxprof::CDrawCalls, drawCalls);
            gtRender.collect(fxprof::GpuClearWall, 4);
        }
        if (FAILED(hr)) { err = "Present failed: " + hrs(hr); if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) ok = false; return false; }
        return true;
    }

    // for the debug dump
    std::string describe() const {
        std::string s;
        char b[256];
        snprintf(b, sizeof b, "gpu compositor: %s  canvas %dx%d  captures=%zu  draw calls last frame=%u  blur passes=%u\r\n", ok ? "running" : "NOT running", W, H, caps.size(), drawCalls, blurPasses);
        s += b;
        if (!err.empty()) s += "  last error: " + err + "\r\n";
        return s;
    }
    std::string describe(HWND h) const {
        auto it = caps.find(h);
        char b[200];
        if (it == caps.end()) return "  capture: none\r\n";
        const Cap& c = it->second;
        SizeInt32 sz{0, 0};
        if (c.item) c.item->get_Size(&sz);
        snprintf(b, sizeof b, "  capture: %s hr=%s frames=%u texture=%dx%d itemSize=%dx%d\r\n", c.failed ? "FAILED" : (c.tex ? "ok" : "waiting"), hrs(c.hr).c_str(), c.frames, c.tw, c.th, (int)sz.Width, (int)sz.Height);
        return b;
    }
};

} // namespace fxd3d
