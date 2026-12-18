
// ------------------------------------------------------------- compositor ---
// Everything is composed server-side with XRender into a back buffer that is copied to the composite
// overlay window. Only the damaged rectangle is repainted. Per window: a soft shadow (nine-piece
// gaussian masks), for glass frames a blurred copy of what lies behind (downscale, separable
// convolution, upscale), then the window itself.

// The blurred picture of what lies behind a glass frame is kept between repaints: it only has to be made again when
// something below the window changed (or the window moved or changed shape), not when its own contents did.
struct BlurCache {
    Pixmap pm[4] = {0, 0, 0, 0}; Picture pic[4] = {0, 0, 0, 0};   // [0] scratch, [1..nl] the picture at 1/2, 1/4 (1/8) scale
    int key[9] = {0};                                              // window area, hole and scale it was made for
    bool valid = false;
};
struct CWin {
    Window id = 0; int x = 0, y = 0, w = 0, h = 0, bw = 0;
    bool mapped = false, argb = false, shaped = false, hasShadow = false;
    Visual* visual = nullptr;
    Pixmap pix = 0; Picture pic = 0; Damage dmg = 0;
    BlurCache bl;
};
static std::vector<CWin> g_cw; // bottom to top
static IRect cwRectOf(const CWin& c) { return IRect{c.x, c.y, c.x + c.w + 2 * c.bw, c.y + c.h + 2 * c.bw}; }
static Window g_overlay = 0;
static Pixmap g_backPm = 0; static Picture g_backPic = 0, g_targetPic = 0, g_bgPic = 0;
static Pixmap g_wallPm = 0;
static IRect g_dirty; static bool g_dirtyAny = false;
static XRenderPictFormat* g_fmtRoot; static XRenderPictFormat* g_fmtA8;
struct ShadowSet { int m = 0, dpi = 0; Pixmap pm[8] = {0}; Picture pic[8] = {0}; Picture solid[2] = {0, 0}; } g_sh;

static CWin* cwFind(Window id) { for (CWin& c : g_cw) if (c.id == id) return &c; return nullptr; }
// src: the window whose own damage this is, if any. Damage inside a window cannot change the glass that
// lies on that same window, nor glass further down; everything else clears the cached blurs it touches.
static void markDirty(IRect r, Window src = 0) {
    r = isect(r, IRect{0, 0, scrW, scrH});
    if (r.empty()) return;
    {
        long si = -1;
        if (src) for (size_t i = 0; i < g_cw.size(); i++) if (g_cw[i].id == src) { si = (long)i; break; }
        for (size_t i = 0; i < g_cw.size(); i++) {
            BlurCache& b = g_cw[i].bl;
            if (!b.valid || (long)i <= si) continue;
            IRect wr = cwRectOf(g_cw[i]);
            if (!isect(wr, r).empty()) b.valid = false;
        }
    }
    if (!g_dirtyAny) { g_dirty = r; g_dirtyAny = true; }
    else { g_dirty.l = std::min(g_dirty.l, r.l); g_dirty.t = std::min(g_dirty.t, r.t); g_dirty.r = std::max(g_dirty.r, r.r); g_dirty.b = std::max(g_dirty.b, r.b); }
}
static void markAll() { markDirty(IRect{0, 0, scrW, scrH}); }
static IRect cwRect(const CWin& c) { return IRect{c.x, c.y, c.x + c.w + 2 * c.bw, c.y + c.h + 2 * c.bw}; }
static int g_shM = 0; // shadow margin in use (0 = no shadows)
// the window plus whatever its shadow covers; this is what has to be repainted when the window appears or moves
static IRect cwFullRect(CWin& c) {
    IRect r = cwRect(c);
    if (g_shM > 0) {
        if (Client* cl = findFrame(c.id)) c.hasShadow = cl->framed && !cl->maximized && !cl->fullscreen; // else: remembered from last time
        if (c.hasShadow) {
            int off = std::max(1, (int)std::lround(3 * g_dpi / 96.0));
            r.l -= g_shM; r.r += g_shM; r.t -= g_shM; r.b += g_shM + off;
        }
    }
    return r;
}
static void markWinFull(Window id) { if (g_comp) if (CWin* c = cwFind(id)) markDirty(cwFullRect(*c)); }
static void markScreen() { if (g_comp) markAll(); }
static void cwFreePic(CWin& c) {
    if (c.pic) { XRenderFreePicture(dpy, c.pic); c.pic = 0; }
    if (c.pix) { XFreePixmap(dpy, c.pix); c.pix = 0; }
}
static void cwAdd(Window id, Window above = None) {
    if (id == g_overlay || id == g_wmCheck || cwFind(id)) return;
    XWindowAttributes a;
    if (!XGetWindowAttributes(dpy, id, &a) || a.c_class == InputOnly) return;
    CWin c; c.id = id; c.x = a.x; c.y = a.y; c.w = a.width; c.h = a.height; c.bw = a.border_width;
    c.mapped = a.map_state == IsViewable; c.visual = a.visual;
    XRenderPictFormat* f = XRenderFindVisualFormat(dpy, a.visual);
    c.argb = f && f->direct.alphaMask != 0;
    c.dmg = XDamageCreate(dpy, id, XDamageReportBoundingBox);
    if (haveShape) XShapeSelectInput(dpy, id, ShapeNotifyMask);
    auto it = g_cw.end();
    if (above) { for (auto i = g_cw.begin(); i != g_cw.end(); ++i) if (i->id == above) { it = i + 1; break; } }
    g_cw.insert(it, c);
    if (c.mapped) markDirty(cwFullRect(c));
}
static void blurFree(CWin& c) {
    for (int i = 0; i < 4; i++) { if (c.bl.pic[i]) XRenderFreePicture(dpy, c.bl.pic[i]); if (c.bl.pm[i]) XFreePixmap(dpy, c.bl.pm[i]); c.bl.pic[i] = 0; c.bl.pm[i] = 0; }
    c.bl.valid = false; memset(c.bl.key, 0, sizeof c.bl.key);
}
static void cwRemove(Window id) {
    for (auto it = g_cw.begin(); it != g_cw.end(); ++it) if (it->id == id) {
        markDirty(cwFullRect(*it));
        cwFreePic(*it); blurFree(*it);
        // the damage object dies with the window; destroying it explicitly is harmless
        g_cw.erase(it); return;
    }
}
static void cwRestack(Window id, Window above) {
    size_t i = 0; for (; i < g_cw.size(); i++) if (g_cw[i].id == id) break;
    if (i == g_cw.size()) return;
    CWin c = g_cw[i]; g_cw.erase(g_cw.begin() + i);
    size_t at = 0;
    if (above) { for (size_t k = 0; k < g_cw.size(); k++) if (g_cw[k].id == above) { at = k + 1; break; } }
    g_cw.insert(g_cw.begin() + at, c);
    markDirty(cwFullRect(c));
}
static void cwEnsurePic(CWin& c) {
    if (c.pic || !c.mapped) return;
    c.pix = XCompositeNameWindowPixmap(dpy, c.id);
    XRenderPictFormat* f = XRenderFindVisualFormat(dpy, c.visual);
    if (!c.pix || !f) return;
    c.pic = XRenderCreatePicture(dpy, c.pix, f, 0, nullptr);
    c.shaped = false;
    if (haveShape) {
        int xs, ys; unsigned ws, hs; int bs; int xb, yb; unsigned wb, hb; Bool b1, c1;
        if (XShapeQueryExtents(dpy, c.id, &b1, &xs, &ys, &ws, &hs, &c1, &xb, &yb, &wb, &hb) && b1) {
            XserverRegion r = XFixesCreateRegionFromWindow(dpy, c.id, ShapeBounding);
            XFixesTranslateRegion(dpy, r, c.bw, c.bw);
            XFixesSetPictureClipRegion(dpy, c.pic, 0, 0, r);
            XFixesDestroyRegion(dpy, r);
            c.shaped = true; (void)bs;
        }
    }
}

// ---- soft shadows
static void freeShadows() {
    for (int i = 0; i < 8; i++) { if (g_sh.pic[i]) XRenderFreePicture(dpy, g_sh.pic[i]); if (g_sh.pm[i]) XFreePixmap(dpy, g_sh.pm[i]); g_sh.pic[i] = 0; g_sh.pm[i] = 0; }
    for (int i = 0; i < 2; i++) if (g_sh.solid[i]) { XRenderFreePicture(dpy, g_sh.solid[i]); g_sh.solid[i] = 0; }
}
static Picture makeMask(const std::vector<unsigned char>& d, int w, int h, bool repeat, Pixmap& pmOut) {
    pmOut = XCreatePixmap(dpy, root, w, h, 8);
    XImage* im = XCreateImage(dpy, DefaultVisual(dpy, scr), 8, ZPixmap, 0, (char*)d.data(), w, h, 8, w);
    GC gc = XCreateGC(dpy, pmOut, 0, nullptr);
    XPutImage(dpy, pmOut, gc, im, 0, 0, 0, 0, w, h);
    XFreeGC(dpy, gc); im->data = nullptr; XDestroyImage(im);
    XRenderPictureAttributes pa; pa.repeat = repeat ? RepeatNormal : RepeatNone;
    return XRenderCreatePicture(dpy, pmOut, g_fmtA8, CPRepeat, &pa);
}
static void buildShadows() {
    freeShadows();
    double s = g_dpi / 96.0;
    int m = std::max(4, (int)std::lround(16 * s));
    g_sh.m = m; g_sh.dpi = g_dpi; g_shM = g_wantShadow ? m : 0;
    double sigma = m / 2.2;
    auto Phi = [&](double z) { return 0.5 * std::erfc(-z / (std::sqrt(2.0) * sigma)); }; // z in pixels
    // corners: 2m x 2m squares centred on the box corner; index 0 TL, 1 TR, 2 BL, 3 BR
    for (int k = 0; k < 4; k++) {
        std::vector<unsigned char> d((size_t)4 * m * m);
        for (int j = 0; j < 2 * m; j++) for (int i = 0; i < 2 * m; i++) {
            double u = i + 0.5 - m, v = j + 0.5 - m;  // + = towards the inside of the box for TL
            if (k & 1) u = -u;                        // right corners
            if (k & 2) v = -v;                        // bottom corners
            d[(size_t)j * 2 * m + i] = (unsigned char)std::lround(255 * Phi(u) * Phi(v));
        }
        g_sh.pic[k] = makeMask(d, 2 * m, 2 * m, false, g_sh.pm[k]);
    }
    // edges: 2m long across the box edge (m outside, m inside), 1 px wide along it
    std::vector<unsigned char> col(2 * m), colb(2 * m);
    for (int j = 0; j < 2 * m; j++) col[j] = (unsigned char)std::lround(255 * Phi(j + 0.5 - m));
    for (int j = 0; j < 2 * m; j++) colb[j] = col[2 * m - 1 - j];
    g_sh.pic[4] = makeMask(col, 1, 2 * m, true, g_sh.pm[4]);   // top
    g_sh.pic[5] = makeMask(colb, 1, 2 * m, true, g_sh.pm[5]);  // bottom
    g_sh.pic[6] = makeMask(col, 2 * m, 1, true, g_sh.pm[6]);   // left
    g_sh.pic[7] = makeMask(colb, 2 * m, 1, true, g_sh.pm[7]);  // right
    XRenderColor act = {0, 0, 0, (unsigned short)(0xffff * 0.85)}, ina = {0, 0, 0, (unsigned short)(0xffff * 0.5)};
    g_sh.solid[0] = XRenderCreateSolidFill(dpy, &act); g_sh.solid[1] = XRenderCreateSolidFill(dpy, &ina);
}
static void clipTo(Picture p, const IRect& r) {
    XRectangle xr = {(short)r.l, (short)r.t, (unsigned short)r.w(), (unsigned short)r.h()};
    XRenderSetPictureClipRectangles(dpy, p, 0, 0, &xr, 1);
}
static void paintShadow(const CWin& c, const Client* cl, const IRect& dirty) {
    int m = g_sh.m; int off = std::max(1, (int)std::lround(3 * g_dpi / 96.0));
    IRect v = cl->vis; if (v.empty()) v = IRect{0, 0, c.w, c.h};
    int wx = c.x + c.bw + v.l, wy = c.y + c.bw + v.t, sw = v.w(), sh = v.h();
    int sx = wx, sy = wy + off;
    IRect shadowBox{sx - m, sy - m, sx + sw + m, sy + sh + m};
    if (isect(shadowBox, dirty).empty() || sw < 2 || sh < 2) return;
    // paint only outside the window itself: the glass must not be darkened by its own shadow
    XRectangle dr = {(short)dirty.l, (short)dirty.t, (unsigned short)dirty.w(), (unsigned short)dirty.h()};
    XRectangle wr = {(short)wx, (short)wy, (unsigned short)sw, (unsigned short)sh};
    XserverRegion rg = XFixesCreateRegion(dpy, &dr, 1), wrg = XFixesCreateRegion(dpy, &wr, 1);
    XFixesSubtractRegion(dpy, rg, rg, wrg);
    XFixesSetPictureClipRegion(dpy, g_backPic, 0, 0, rg);
    XFixesDestroyRegion(dpy, rg); XFixesDestroyRegion(dpy, wrg);
    Picture src = g_sh.solid[cl && cl->active ? 0 : 1];
    auto piece = [&](int k, int dx, int dy, int w, int h) {
        if (w <= 0 || h <= 0) return;
        XRenderComposite(dpy, PictOpOver, src, g_sh.pic[k], g_backPic, 0, 0, 0, 0, dx, dy, w, h);
    };
    int cs = 2 * m;
    piece(0, sx - m, sy - m, cs, cs); piece(1, sx + sw - m, sy - m, cs, cs);
    piece(2, sx - m, sy + sh - m, cs, cs); piece(3, sx + sw - m, sy + sh - m, cs, cs);
    piece(4, sx + m, sy - m, sw - 2 * m, 2 * m); piece(5, sx + m, sy + sh - m, sw - 2 * m, 2 * m);
    piece(6, sx - m, sy + m, 2 * m, sh - 2 * m); piece(7, sx + sw - m, sy + m, 2 * m, sh - 2 * m);
    clipTo(g_backPic, dirty);
}

// ---- glass: blur what is behind a frame
static XTransform scaleXf(double k) {
    XTransform t; memset(&t, 0, sizeof t);
    t.matrix[0][0] = XDoubleToFixed(k); t.matrix[1][1] = XDoubleToFixed(k); t.matrix[2][2] = XDoubleToFixed(1.0);
    return t;
}
static void setKernel(Picture p, int n, bool horizontal, double sigma) {
    std::vector<XFixed> k(2 + n);
    k[0] = XDoubleToFixed(horizontal ? n : 1); k[1] = XDoubleToFixed(horizontal ? 1 : n);
    double sum = 0, r = (n - 1) / 2.0; std::vector<double> w(n);
    for (int i = 0; i < n; i++) { double d = i - r; w[i] = std::exp(-d * d / (2 * sigma * sigma)); sum += w[i]; }
    for (int i = 0; i < n; i++) k[2 + i] = XDoubleToFixed(w[i] / sum);
    XRenderSetPictureFilter(dpy, p, "convolution", k.data(), (int)k.size());
}
// ---- glass: blur what lies under a frame, only where the frame is glass (the ring around the client's hole)
struct BlurGeom { IRect R, hole; int sd, nl, r; };
static BlurGeom blurGeom(const CWin& c, const Client* cl) {
    BlurGeom g;
    int W = c.w + 2 * c.bw, H = c.h + 2 * c.bw;
    int r4 = std::max(3, (int)std::lround(4.0 * g_dpi / 96.0));
    g.sd = r4 >= 6 ? 8 : 4;                 // high-dpi screens blur at 1/8 scale: the same softness for a quarter of the work
    g.nl = g.sd == 8 ? 3 : 2;
    g.r = g.sd == 8 ? std::max(2, r4 / 2) : r4;
    int m = g.sd - 1;
    g.R = IRect{c.x & ~m, c.y & ~m, (c.x + W + m) & ~m, (c.y + H + m) & ~m};
    g.hole = IRect{c.x + cl->in.inner.l - cl->out.outer.l, c.y + cl->in.inner.t - cl->out.outer.t, c.x + cl->in.inner.r - cl->out.outer.l, c.y + cl->in.inner.b - cl->out.outer.t};
    return g;
}
static void blurKey(const BlurGeom& g, int* k) { k[0] = g.R.l; k[1] = g.R.t; k[2] = g.R.r; k[3] = g.R.b; k[4] = g.hole.l; k[5] = g.hole.t; k[6] = g.hole.r; k[7] = g.hole.b; k[8] = g.sd * 100 + g.r; }
static bool blurCurrent(const CWin& c, const Client* cl) {
    BlurGeom g = blurGeom(c, cl); int k[9]; blurKey(g, k);
    return c.bl.valid && memcmp(k, c.bl.key, sizeof k) == 0;
}
typedef std::vector<IRect> RectList;
static IRect clampR(IRect r, int w, int h) { return IRect{std::max(r.l, 0), std::max(r.t, 0), std::min(r.r, w), std::min(r.b, h)}; }
static RectList grow(const RectList& in, int dx, int dy, int w, int h) { RectList o; for (const IRect& r : in) { IRect g = clampR(IRect{r.l - dx, r.t - dy, r.r + dx, r.b + dy}, w, h); if (!g.empty()) o.push_back(g); } return o; }
// the glass of a frame is the window minus its hole: up to four rectangles, in coordinates relative to g.R
static RectList ringRects(const BlurGeom& g) {
    int rw = g.R.w(), rh = g.R.h(); RectList o;
    IRect h = clampR(IRect{g.hole.l - g.R.l, g.hole.t - g.R.t, g.hole.r - g.R.l, g.hole.b - g.R.t}, rw, rh);
    if (h.empty()) { o.push_back(IRect{0, 0, rw, rh}); return o; }
    if (h.t > 0) o.push_back(IRect{0, 0, rw, h.t});
    if (h.b < rh) o.push_back(IRect{0, h.b, rw, rh});
    if (h.l > 0) o.push_back(IRect{0, h.t, h.l, h.b});
    if (h.r < rw) o.push_back(IRect{h.r, h.t, rw, h.b});
    return o;
}
static void blurMake(CWin& c, const Client* cl) {
    BlurGeom g = blurGeom(c, cl); int k[9]; blurKey(g, k);
    BlurCache& bc = c.bl;
    int rw = g.R.w(), rh = g.R.h();
    if (rw < 16 || rh < 16) { bc.valid = false; return; }
    int lw[4], lh[4]; for (int i = 0; i <= g.nl; i++) { lw[i] = rw >> i; lh[i] = rh >> i; }
    bool sameSize = bc.pic[1] && bc.key[2] - bc.key[0] == rw && bc.key[3] - bc.key[1] == rh && bc.key[8] / 100 == g.sd;
    if (!sameSize) {
        blurFree(c);
        int depth = DefaultDepth(dpy, scr);
        XRenderPictureAttributes at; at.repeat = RepeatPad;
        for (int i = 0; i <= g.nl; i++) {
            int lv = i == 0 ? g.nl : i;
            bc.pm[i] = XCreatePixmap(dpy, root, lw[lv], lh[lv], depth);
            bc.pic[i] = XRenderCreatePicture(dpy, bc.pm[i], g_fmtRoot, CPRepeat, &at);
        }
    }
    memcpy(bc.key, k, sizeof k);
    Picture C = bc.pic[0], B = bc.pic[g.nl];
    int Bw = lw[g.nl], Bh = lh[g.nl], n = 2 * g.r + 1; double sigma = g.r * 0.6;
    // which parts of each stage are needed: the glass ring, widened by whatever the stages after it read
    RectList ring = ringRects(g), E0;
    for (const IRect& r : ring) { IRect q = clampR(IRect{r.l / g.sd - 1, r.t / g.sd - 1, (r.r + g.sd - 1) / g.sd + 1, (r.b + g.sd - 1) / g.sd + 1}, Bw, Bh); if (!q.empty()) E0.push_back(q); }
    RectList V2 = E0, H2 = grow(V2, 0, g.r, Bw, Bh), V1 = grow(H2, g.r, 0, Bw, Bh), H1 = grow(V1, 0, g.r, Bw, Bh), need = grow(H1, g.r, 0, Bw, Bh);
    // 1) halve the back buffer under the window down to B (bilinear halvings, i.e. a box average)
    XRenderPictureAttributes rp; rp.repeat = RepeatPad;
    XRenderChangePicture(dpy, g_backPic, CPRepeat, &rp);
    clipTo(g_backPic, IRect{0, 0, scrW, scrH}); // sample outside the dirty box too
    XTransform half = scaleXf(2.0), ident = scaleXf(1.0);
    RectList lv[4]; lv[g.nl] = need;
    for (int i = g.nl - 1; i >= 1; i--) for (const IRect& r : lv[i + 1]) { IRect q = clampR(IRect{r.l * 2 - 1, r.t * 2 - 1, r.r * 2 + 1, r.b * 2 + 1}, lw[i], lh[i]); if (!q.empty()) lv[i].push_back(q); }
    XRenderSetPictureTransform(dpy, g_backPic, &half); XRenderSetPictureFilter(dpy, g_backPic, "bilinear", nullptr, 0);
    for (const IRect& q : lv[1]) XRenderComposite(dpy, PictOpSrc, g_backPic, None, bc.pic[1], g.R.l / 2 + q.l, g.R.t / 2 + q.t, 0, 0, q.l, q.t, q.w(), q.h());
    XRenderSetPictureTransform(dpy, g_backPic, &ident);
    for (int i = 2; i <= g.nl; i++) {
        XRenderSetPictureTransform(dpy, bc.pic[i - 1], &half); XRenderSetPictureFilter(dpy, bc.pic[i - 1], "bilinear", nullptr, 0);
        for (const IRect& q : lv[i]) XRenderComposite(dpy, PictOpSrc, bc.pic[i - 1], None, bc.pic[i], q.l, q.t, 0, 0, q.l, q.t, q.w(), q.h());
    }
    // 2) gaussian, separable, twice
    XRenderSetPictureTransform(dpy, B, &ident);
    auto run = [&](const RectList& rl, Picture src, Picture dst) { for (const IRect& q : rl) XRenderComposite(dpy, PictOpSrc, src, None, dst, q.l, q.t, 0, 0, q.l, q.t, q.w(), q.h()); };
    for (int pass = 0; pass < 2; pass++) {
        setKernel(B, n, true, sigma);  run(pass == 0 ? H1 : H2, B, C);
        setKernel(C, n, false, sigma); run(pass == 0 ? V1 : V2, C, B);
    }
    XRenderSetPictureFilter(dpy, B, "bilinear", nullptr, 0);
    bc.valid = true;
}
// The blurred backdrop goes on through the frame's glass mask, ring only.
static void blurBehind(CWin& c, const Client* cl, const IRect& dirty) {
    if (!cl->glassPic) return;
    if (!blurCurrent(c, cl)) { blurMake(c, cl); clipTo(g_backPic, dirty); }
    if (!c.bl.valid) return;
    BlurGeom g = blurGeom(c, cl);
    XTransform up = scaleXf(1.0 / g.sd);
    Picture B = c.bl.pic[g.nl];
    XRenderSetPictureTransform(dpy, B, &up);
    for (const IRect& r : ringRects(g)) {
        int x = g.R.l + r.l, y = g.R.t + r.t;
        // composite() takes source coordinates in destination space: B's origin sits at g.R
        XRenderComposite(dpy, PictOpOver, B, cl->glassPic, g_backPic, x - g.R.l, y - g.R.t, x - c.x, y - c.y, x, y, r.w(), r.h());
    }
    XTransform ident = scaleXf(1.0);
    XRenderSetPictureTransform(dpy, B, &ident);
}

static void paintBackground(const IRect& d) {
    if (g_bgPic) XRenderComposite(dpy, PictOpSrc, g_bgPic, None, g_backPic, d.l, d.t, 0, 0, d.l, d.t, d.w(), d.h());
    else {
        XRenderColor col = {(unsigned short)(((g_bgColor >> 16) & 255) * 257), (unsigned short)(((g_bgColor >> 8) & 255) * 257), (unsigned short)((g_bgColor & 255) * 257), 0xffff};
        XRenderFillRectangle(dpy, PictOpSrc, g_backPic, &col, d.l, d.t, d.w(), d.h());
    }
}
static void reloadBackground() {
    if (g_bgPic) { XRenderFreePicture(dpy, g_bgPic); g_bgPic = 0; }
    Pixmap pm = 0;
    std::vector<long> v;
    if (g_wallPm) pm = g_wallPm;
    else if (getProp(root, AT(A_XROOTPMAP), XA_PIXMAP, v) || getProp(root, AT(A_ESETROOT), XA_PIXMAP, v)) pm = (Pixmap)v[0];
    if (pm) {
        XRenderPictureAttributes pa; pa.repeat = RepeatNormal;
        g_bgPic = XRenderCreatePicture(dpy, pm, g_fmtRoot, CPRepeat, &pa);
    }
}
static void compPaint() {
    if (!g_dirtyAny) return;
    IRect d = isect(g_dirty, IRect{0, 0, scrW, scrH});
    g_dirtyAny = false;
    if (d.empty()) return;
    // a glass frame is blurred from what is under it, so repaint it as a whole
    for (bool again = true; again;) {
        again = false;
        for (CWin& c : g_cw) {
            if (!c.mapped) continue;
            Client* cl = findFrame(c.id);
            if (!cl || !cl->glass || blurCurrent(c, cl)) continue;
            IRect r = cwRect(c), rr = isect(r, IRect{0, 0, scrW, scrH}), u = isect(rr, d);
            if (rr.empty() || u.empty() || (u.l == rr.l && u.t == rr.t && u.r == rr.r && u.b == rr.b)) continue;
            d.l = std::min(d.l, r.l); d.t = std::min(d.t, r.t); d.r = std::max(d.r, r.r); d.b = std::max(d.b, r.b);
            d = isect(d, IRect{0, 0, scrW, scrH}); again = true; prof::add(prof::cGlassRepaintGrow);
        }
    }
    prof::Scope pAll(prof::Paint); prof::add(prof::cPaintPx, (uint64_t)d.w() * d.h());
    clipTo(g_backPic, d);
    { prof::Scope p(prof::PaintBg, true); paintBackground(d); }
    int off = std::max(1, (int)std::lround(3 * g_dpi / 96.0));
    for (CWin& c : g_cw) {
        if (!c.mapped) continue;
        IRect r = cwRect(c);
        Client* cl = findFrame(c.id);
        bool shadow = g_wantShadow && cl && cl->framed && !cl->maximized && !cl->fullscreen;
        IRect rs = r; if (shadow) { rs.l -= g_sh.m; rs.r += g_sh.m; rs.t -= g_sh.m; rs.b += g_sh.m + off; }
        if (isect(rs, d).empty()) continue;
        cwEnsurePic(c);
        if (!c.pic) continue;
        if (shadow) { prof::Scope p(prof::PaintShadow, true); paintShadow(c, cl, d); }
        if (cl && cl->glass && cl->glassPic) { prof::Scope p(prof::PaintBlur, true); clipTo(g_backPic, d); blurBehind(c, cl, d); }
        { prof::Scope p(prof::PaintWin, true); XRenderComposite(dpy, PictOpOver, c.pic, None, g_backPic, 0, 0, 0, 0, c.x, c.y, c.w + 2 * c.bw, c.h + 2 * c.bw); }
    }
    { prof::Scope p(prof::PaintCopy, true); XRenderComposite(dpy, PictOpSrc, g_backPic, None, g_targetPic, d.l, d.t, 0, 0, d.l, d.t, d.w(), d.h()); }
    XFlush(dpy);
    if (prof::on) { prof::Scope p(prof::PaintSync); XSync(dpy, False); } // the X server works asynchronously; wait here so its time is counted
}

static bool compInit() {
    int ev, er, maj = 0, min = 0;
    if (!XCompositeQueryExtension(dpy, &ev, &er)) { logf_("no Composite extension"); return false; }
    XCompositeQueryVersion(dpy, &maj, &min);
    if (maj == 0 && min < 4) { logf_("Composite too old (%d.%d)", maj, min); return false; }
    int rev, rer; if (!XRenderQueryExtension(dpy, &rev, &rer)) return false;
    int der; if (!XDamageQueryExtension(dpy, &evDamageBase, &der)) return false;
    int fer; if (!XFixesQueryExtension(dpy, &evFixesBase, &fer)) return false;
    // another compositing manager already running?
    Atom cm = AT(A_NET_CM_S0);
    if (XGetSelectionOwner(dpy, cm) != None) { logf_("another compositing manager is running; compositing disabled"); return false; }
    XVisualInfo vi;
    if (!XMatchVisualInfo(dpy, scr, 32, TrueColor, &vi)) { logf_("no 32-bit visual"); return false; }
    XRenderPictFormat* f = XRenderFindVisualFormat(dpy, vi.visual);
    if (!f || !f->direct.alphaMask) { logf_("32-bit visual has no alpha"); return false; }
    vis32 = vi.visual; cmap32 = XCreateColormap(dpy, root, vis32, AllocNone);
    g_fmtRoot = XRenderFindVisualFormat(dpy, DefaultVisual(dpy, scr));
    g_fmtA8 = XRenderFindStandardFormat(dpy, PictStandardA8);
    XSetErrorHandler(xerrStartup); g_redirectFailed = false;
    XCompositeRedirectSubwindows(dpy, root, CompositeRedirectManual);
    XSync(dpy, False);
    XSetErrorHandler(xerrIgnore);
    if (g_redirectFailed) { logf_("could not redirect windows (another compositor?)"); return false; }
    XSetSelectionOwner(dpy, cm, g_wmCheck, CurrentTime);
    g_overlay = XCompositeGetOverlayWindow(dpy, root);
    XserverRegion empty = XFixesCreateRegion(dpy, nullptr, 0);
    XFixesSetWindowShapeRegion(dpy, g_overlay, ShapeInput, 0, 0, empty);
    XFixesDestroyRegion(dpy, empty);
    g_backPm = XCreatePixmap(dpy, root, scrW, scrH, DefaultDepth(dpy, scr));
    g_backPic = XRenderCreatePicture(dpy, g_backPm, g_fmtRoot, 0, nullptr);
    XRenderPictureAttributes pa; pa.subwindow_mode = IncludeInferiors;
    g_targetPic = XRenderCreatePicture(dpy, g_overlay, g_fmtRoot, CPSubwindowMode, &pa);
    buildShadows();
    reloadBackground();
    return true;
}
static void compResize() {
    if (!g_comp) return;
    XRenderFreePicture(dpy, g_backPic); XFreePixmap(dpy, g_backPm);
    g_backPm = XCreatePixmap(dpy, root, scrW, scrH, DefaultDepth(dpy, scr));
    g_backPic = XRenderCreatePicture(dpy, g_backPm, g_fmtRoot, 0, nullptr);
    markAll();
}
static void compShutdown() {
    if (!g_comp) return;
    XCompositeUnredirectSubwindows(dpy, root, CompositeRedirectManual);
    if (g_overlay) XCompositeReleaseOverlayWindow(dpy, root);
}
