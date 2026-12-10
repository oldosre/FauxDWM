// fxmetacity.h - Metacity (metacity-1/metacity-theme-N.xml) theme engine.
// Included from fxthemes.h.
#pragma once

// ---------------------------------------------------------------- engine ---

struct MetacityEngine : Engine {
    enum { PC_ENTIRE, PC_TITLEBAR, PC_TITLEBAR_MIDDLE, PC_LEFT_TE, PC_RIGHT_TE, PC_TOP_TE, PC_BOTTOM_TE, PC_TITLE,
           PC_LEFT, PC_RIGHT, PC_BOTTOM, PC_OVERLAY, PC_COUNT };
    struct Border { int l = 0, r = 0, t = 0, b = 0; };
    struct Geom {
        int left_width = 0, right_width = 0, bottom_height = 0, left_titlebar_edge = 0, right_titlebar_edge = 0;
        int top_titlebar_edge = 0, bottom_titlebar_edge = 0, title_vertical_pad = 0, button_width = 16, button_height = 16;
        double aspect = 0; // > 0: buttons sized from the title height
        Border title_border, button_border;
        bool has_title = true, hide_buttons = false;
        double title_scale = 1.0;
        int rtl = 0, rtr = 0, rbl = 0, rbr = 0; // corner radii
    };
    struct Style {
        std::string parent, geom;
        const XNode* piece[PC_COUNT] = {nullptr};
        std::map<std::string, const XNode*> buttons; // "function/state"
    };
    struct StyleSet { std::string parent; std::vector<const XNode*> frames; };
    struct Env {
        int width = 0, height = 0, object_width = 0, object_height = 0, left_width = 0, right_width = 0, top_height = 0,
            bottom_height = 0, mini_icon_width = 16, mini_icon_height = 16, icon_width = 32, icon_height = 32,
            title_width = 0, title_height = 0, frame_x_center = 0, frame_y_center = 0;
    };

    XNode root;
    std::string dir;
    GtkPalette pal;
    double version = 1.0;
    std::map<std::string, std::string> constants;
    std::map<std::string, const XNode*> drawOps;
    std::map<std::string, Geom> geoms;
    std::map<std::string, Style> styles;
    std::map<std::string, StyleSet> sets;
    std::map<std::string, std::string> windowSets;
    std::map<std::string, Image> images;
    std::map<std::string, RGBA> colorCache;

    const char* kind() const override { return "metacity"; }

    // ---- version="..." filters
    bool okVersion(const XNode& n) const {
        const std::string* v = n.attr("version");
        if (!v || n.name == "metacity_theme") return true;
        std::string s = trim(*v);
        size_t i = 0;
        while (i < s.size() && (s[i] == '<' || s[i] == '>' || s[i] == '=')) i++;
        std::string op = s.substr(0, i);
        double want = atof(s.c_str() + i);
        if (op == "<") return version < want;
        if (op == "<=") return version <= want;
        if (op == ">") return version > want;
        if (op == ">=") return version >= want;
        return std::fabs(version - want) < 1e-9 || op.empty();
    }

    // ---- colours
    static std::vector<std::string> splitSlash(const std::string& s) {
        std::vector<std::string> v; std::string cur; int depth = 0;
        for (char c : s) {
            if (c == '(' || c == '[') depth++;
            if (c == ')' || c == ']') depth--;
            if (c == '/' && depth == 0) { v.push_back(cur); cur.clear(); } else cur += c;
        }
        v.push_back(cur);
        return v;
    }
    bool evalColor(const std::string& spec, RGBA& out, int depth = 0) const {
        std::string s = trim(spec);
        if (s.empty() || depth > 16) return false;
        auto ci = constants.find(s);
        if (ci != constants.end()) return evalColor(ci->second, out, depth + 1);
        if (s.compare(0, 11, "gtk:custom(") == 0 && s.back() == ')') {
            std::string in_ = s.substr(11, s.size() - 12);
            size_t comma = in_.find(',');
            std::string name = trim(in_.substr(0, comma));
            auto it = pal.named.find(name);
            if (it != pal.named.end()) { out = it->second; return true; }
            return comma != std::string::npos && evalColor(in_.substr(comma + 1), out, depth + 1);
        }
        if (s.compare(0, 4, "gtk:") == 0) {
            size_t lb = s.find('['), rb = s.find(']');
            if (lb == std::string::npos || rb == std::string::npos) return false;
            out = pal.style(lower(s.substr(4, lb - 4)), lower(s.substr(lb + 1, rb - lb - 1)));
            return true;
        }
        if (s.compare(0, 6, "blend/") == 0) {
            auto p = splitSlash(s);
            RGBA bg, fg;
            if (p.size() != 4 || !evalColor(p[1], bg, depth + 1) || !evalColor(p[2], fg, depth + 1)) return false;
            out = mix(bg, fg, atof(p[3].c_str())); out.a = 255;
            return true;
        }
        if (s.compare(0, 6, "shade/") == 0) {
            auto p = splitSlash(s);
            RGBA base;
            if (p.size() != 3 || !evalColor(p[1], base, depth + 1)) return false;
            out = shade(base, atof(p[2].c_str()));
            return true;
        }
        return parseColor(s, out);
    }
    RGBA color(const std::string& spec) {
        auto it = colorCache.find(spec);
        if (it != colorCache.end()) return it->second;
        RGBA c{0, 0, 0, 255};
        if (!evalColor(spec, c)) c = RGBA{255, 0, 255, 255};
        return colorCache[spec] = c;
    }

    // ---- expressions: + - * / % `min` `max`, parentheses, variables, constants
    struct Val { double v = 0; bool isInt = true; };
    struct Parser {
        const char* p; const Env& env; const MetacityEngine& eng; int depth;
        void ws() { while (*p && isspace((unsigned char)*p)) p++; }
        Val var(const std::string& n) {
            const Env& e = env;
#define FXV(x) if (n == #x) return Val{(double)e.x, true};
            FXV(width) FXV(height) FXV(object_width) FXV(object_height) FXV(left_width) FXV(right_width) FXV(top_height)
            FXV(bottom_height) FXV(mini_icon_width) FXV(mini_icon_height) FXV(icon_width) FXV(icon_height)
            FXV(title_width) FXV(title_height) FXV(frame_x_center) FXV(frame_y_center)
#undef FXV
            auto it = eng.constants.find(n);
            if (it != eng.constants.end() && depth < 8) {
                Parser sub{it->second.c_str(), env, eng, depth + 1};
                return sub.expr(1);
            }
            return Val{};
        }
        Val primary() {
            ws();
            if (*p == '(') { p++; Val v = expr(1); ws(); if (*p == ')') p++; return v; }
            if (*p == '-') { p++; Val v = primary(); v.v = -v.v; return v; }
            if (*p == '+') { p++; return primary(); }
            if (isdigit((unsigned char)*p) || *p == '.') {
                char* e; double d = strtod(p, &e);
                bool isInt = true;
                for (const char* q = p; q < e; q++) if (*q == '.' || *q == 'e' || *q == 'E') isInt = false;
                p = e;
                return Val{d, isInt};
            }
            if (isalpha((unsigned char)*p) || *p == '_') {
                const char* s = p;
                while (isalnum((unsigned char)*p) || *p == '_') p++;
                return var(std::string(s, p - s));
            }
            if (*p) p++; // unknown character: skip so we always make progress
            return Val{};
        }
        int peekOp(int& len) {
            ws();
            len = 1;
            switch (*p) {
            case '+': case '-': case '*': case '/': case '%': return *p;
            case '`':
                if (!strncmp(p, "`min`", 5)) { len = 5; return 'm'; }
                if (!strncmp(p, "`max`", 5)) { len = 5; return 'M'; }
            }
            return 0;
        }
        static int prec(int op) { return op == '+' || op == '-' ? 1 : op == 'm' || op == 'M' ? 3 : 2; }
        Val expr(int minPrec) {
            Val l = primary();
            for (;;) {
                int len, op = peekOp(len);
                if (!op || prec(op) < minPrec) break;
                p += len;
                Val r = expr(prec(op) + 1), o;
                o.isInt = l.isInt && r.isInt;
                switch (op) {
                case '+': o.v = l.v + r.v; break;
                case '-': o.v = l.v - r.v; break;
                case '*': o.v = l.v * r.v; break;
                case '/': o.v = r.v == 0 ? 0 : o.isInt ? (double)((long long)l.v / (long long)r.v) : l.v / r.v; break;
                case '%': o.v = r.v == 0 ? 0 : o.isInt ? (double)((long long)l.v % (long long)r.v) : std::fmod(l.v, r.v); break;
                case 'm': o.v = std::min(l.v, r.v); break;
                default: o.v = std::max(l.v, r.v); break;
                }
                l = o;
            }
            return l;
        }
    };
    double evalD(const std::string& e, const Env& env) const {
        Parser ps{e.c_str(), env, *this, 0};
        return ps.expr(1).v;
    }
    int eval(const XNode& n, const char* attr, const Env& env, int def) const {
        const std::string* a = n.attr(attr);
        return a ? (int)evalD(*a, env) : def;
    }
    static bool boolAttr(const XNode& n, const char* a, bool def) {
        const std::string* v = n.attr(a);
        return v ? lower(*v) == "true" : def;
    }

    // ---- loading
    static int intOf(const std::string& s, const std::map<std::string, std::string>& consts) {
        auto it = consts.find(trim(s));
        return atoi((it != consts.end() ? it->second : s).c_str());
    }
    void parseGeom(const XNode& n) {
        Geom g;
        std::string parent = n.get("parent");
        if (!parent.empty() && geoms.count(parent)) g = geoms[parent];
        g.has_title = boolAttr(n, "has_title", g.has_title);
        g.hide_buttons = boolAttr(n, "hide_buttons", g.hide_buttons);
        if (const std::string* ts = n.attr("title_scale")) {
            static const std::map<std::string, double> sc = {{"xx-small", 0.5787}, {"x-small", 0.6944}, {"small", 0.8333},
                                                             {"medium", 1.0}, {"large", 1.2}, {"x-large", 1.44}, {"xx-large", 1.728}};
            auto it = sc.find(lower(*ts));
            if (it != sc.end()) g.title_scale = it->second;
        }
        auto radius = [&](const char* a, int& out) {
            const std::string* v = n.attr(a);
            if (!v) return;
            std::string l = lower(*v);
            out = l == "true" ? 5 : l == "false" ? 0 : std::clamp(atoi(l.c_str()), 0, 64);
        };
        radius("rounded_top_left", g.rtl); radius("rounded_top_right", g.rtr);
        radius("rounded_bottom_left", g.rbl); radius("rounded_bottom_right", g.rbr);
        for (const XNode& c : n.kids) {
            if (!okVersion(c)) continue;
            std::string name = c.get("name");
            if (c.name == "distance") {
                int v = intOf(c.get("value"), constants);
#define FXD(x) if (name == #x) g.x = v;
                FXD(left_width) FXD(right_width) FXD(bottom_height) FXD(left_titlebar_edge) FXD(right_titlebar_edge)
                FXD(top_titlebar_edge) FXD(bottom_titlebar_edge) FXD(title_vertical_pad)
#undef FXD
                if (name == "button_width") { g.button_width = v; g.aspect = 0; }
                if (name == "button_height") { g.button_height = v; g.aspect = 0; }
            } else if (c.name == "border") {
                Border b;
                b.l = intOf(c.get("left"), constants); b.r = intOf(c.get("right"), constants);
                b.t = intOf(c.get("top"), constants); b.b = intOf(c.get("bottom"), constants);
                if (name == "title_border") g.title_border = b;
                if (name == "button_border") g.button_border = b;
            } else if (c.name == "aspect_ratio" && name == "button") {
                g.aspect = atof(c.get("value", "1").c_str());
            }
        }
        geoms[n.get("name")] = g;
    }
    const XNode* opsOf(const XNode& n) const { // draw_ops="name" attribute or an inline <draw_ops> child
        if (const std::string* ref = n.attr("draw_ops")) {
            auto it = drawOps.find(*ref);
            return it == drawOps.end() ? nullptr : it->second;
        }
        for (const XNode& c : n.kids) if (c.name == "draw_ops") return &c;
        return nullptr;
    }
    bool load(const std::string& themeDir, const GtkPalette& palette, std::string& err) {
        dir = themeDir + "/metacity-1/";
        pal = palette;
        std::string xml;
        int major = 0;
        for (int v : {3, 2, 1})
            if (platReadFile(dir + "metacity-theme-" + std::to_string(v) + ".xml", xml)) { major = v; break; }
        if (!major && !platReadFile(dir + "metacity-theme.xml", xml)) { err = "no metacity-theme-N.xml"; return false; }
        if (!major) major = 1;
        version = major == 3 ? 3.5 : major;
        XNode doc;
        if (!parseXml(xml, doc)) { err = "could not parse the XML"; return false; }
        const XNode* top = nullptr;
        for (const XNode& c : doc.kids) if (c.name == "metacity_theme") top = &c;
        if (!top) { err = "no <metacity_theme> element"; return false; }
        root = *top; // own the tree: everything below points into it
        static const char* pieceNames[PC_COUNT] = {"entire_background", "titlebar", "titlebar_middle", "left_titlebar_edge",
            "right_titlebar_edge", "top_titlebar_edge", "bottom_titlebar_edge", "title", "left_edge", "right_edge", "bottom_edge", "overlay"};
        for (const XNode& n : root.kids) if (n.name == "constant" && okVersion(n)) constants[n.get("name")] = n.get("value");
        for (const XNode& n : root.kids) if (n.name == "draw_ops" && okVersion(n)) drawOps[n.get("name")] = &n;
        for (const XNode& n : root.kids) {
            if (!okVersion(n)) continue;
            if (n.name == "frame_geometry") parseGeom(n);
            else if (n.name == "frame_style") {
                Style st; st.parent = n.get("parent"); st.geom = n.get("geometry");
                for (const XNode& c : n.kids) {
                    if (!okVersion(c)) continue;
                    if (c.name == "piece") {
                        std::string pos = c.get("position");
                        for (int i = 0; i < PC_COUNT; i++) if (pos == pieceNames[i]) st.piece[i] = opsOf(c);
                    } else if (c.name == "button") {
                        if (const XNode* ops = opsOf(c)) st.buttons[c.get("function") + "/" + c.get("state")] = ops;
                    }
                }
                styles[n.get("name")] = st;
            } else if (n.name == "frame_style_set") {
                StyleSet ss; ss.parent = n.get("parent");
                for (const XNode& c : n.kids) if (c.name == "frame" && okVersion(c)) ss.frames.push_back(&c);
                sets[n.get("name")] = ss;
            } else if (n.name == "window") windowSets[n.get("type")] = n.get("style_set");
        }
        if (styles.empty() || sets.empty()) { err = "theme defines no frame styles"; return false; }
        return true;
    }

    // ---- style lookup
    const Style* pickStyle(const FrameIn& in) const {
        const char* type = in.tool ? "utility" : (!in.hasMinMax && !in.resizable) ? "dialog" : "normal";
        auto ws = windowSets.find(type);
        if (ws == windowSets.end()) ws = windowSets.find("normal");
        std::string setName = ws != windowSets.end() ? ws->second : sets.begin()->first;
        const char* focus = in.active ? "yes" : "no";
        const char* state = in.maximized ? "maximized" : "normal";
        const char* resize = in.resizable ? "both" : "none";
        for (int pass = 0; pass < 2; pass++) { // second pass: any resize value
            std::string sn = setName;
            for (int hop = 0; hop < 8 && !sn.empty(); hop++) {
                auto si = sets.find(sn);
                if (si == sets.end()) break;
                for (const XNode* f : si->second.frames) {
                    if (f->get("focus") != focus || f->get("state") != state) continue;
                    if (!in.maximized && pass == 0 && f->get("resize", "both") != resize) continue;
                    auto st = styles.find(f->get("style"));
                    if (st != styles.end()) return &st->second;
                }
                sn = si->second.parent;
            }
        }
        return &styles.begin()->second;
    }
    const Geom& geomOf(const Style* st) const {
        static const Geom fallback;
        for (int hop = 0; hop < 8 && st; hop++) {
            auto g = geoms.find(st->geom);
            if (g != geoms.end()) return g->second;
            auto p = styles.find(st->parent);
            st = p == styles.end() ? nullptr : &p->second;
        }
        return fallback;
    }
    const XNode* pieceOf(const Style* st, int i) const {
        for (int hop = 0; hop < 8 && st; hop++) {
            if (st->piece[i]) return st->piece[i];
            auto p = styles.find(st->parent);
            st = p == styles.end() ? nullptr : &p->second;
        }
        return nullptr;
    }
    const XNode* buttonOf(const Style* style, const std::string& fn, const std::string& state) const {
        const Style* st = style;
        for (int hop = 0; hop < 8 && st; hop++) {
            auto b = st->buttons.find(fn + "/" + state);
            if (b != st->buttons.end()) return b->second;
            auto p = styles.find(st->parent);
            st = p == styles.end() ? nullptr : &p->second;
        }
        size_t single = fn.find("_single_background");
        if (single != std::string::npos) return buttonOf(style, fn.substr(0, single) + (fn[0] == 'l' ? "_left_background" : "_right_background"), state);
        if (fn == "left_left_background" || fn == "left_right_background") return buttonOf(style, "left_middle_background", state);
        if (fn == "right_left_background" || fn == "right_right_background") return buttonOf(style, "right_middle_background", state);
        if (state == "prelight") return buttonOf(style, fn, "normal");
        return nullptr;
    }

    // ---- geometry
    struct Calc {
        const Style* style = nullptr;
        Geom g;
        LFrame lf;
        IRect title, menu, bmin, bmax, bclose; // logical, frame coordinates
        FontSpec font;
        int textW = 0, textH = 0; // logical
        int dpi = 96;
    };
    void calc(const FrameIn& in, Calc& c) const {
        c.style = pickStyle(in);
        c.g = geomOf(c.style);
        const Geom& g = c.g;
        int k = zoomFor(in.dpi);
        c.dpi = in.dpi;
        c.font.scale = g.title_scale; c.font.bold = true;
        c.textH = (platTextHeight(c.font, in.dpi) + k - 1) / k;
        c.textW = (platTextWidth(in.title, c.font, in.dpi) + k - 1) / k;
        int buttonsH = (g.aspect > 0 ? 0 : g.button_height) + g.button_border.t + g.button_border.b;
        int titleH = c.textH + g.title_vertical_pad * 2 + g.title_border.t + g.title_border.b;
        int top = g.has_title ? std::max(buttonsH, titleH) : 0;
        int need = (in.nativeTitleH + k - 1) / k;
        // The native caption must end up covered; a maximized title bar must also not stick out above
        // the screen, so there it is made exactly as tall as the native one.
        top = in.maximized ? need : std::max(top, need);
        int left = g.left_width, right = g.right_width, bottom = g.bottom_height;
        if (in.maximized) left = right = bottom = 0;
        else {
            left = std::max(left, (in.inner.l - in.nativeVis.l + k - 1) / k); right = std::max(right, (in.nativeVis.r - in.inner.r + k - 1) / k);
            bottom = std::max(bottom, (in.nativeVis.b - in.inner.b + k - 1) / k);
        }
        c.lf.fromBorders(in.inner, k, left, right, top, bottom);
        int bh = g.aspect > 0 ? top - g.button_border.t - g.button_border.b : g.button_height;
        int bw = g.aspect > 0 ? (int)std::lround(bh / g.aspect) : g.button_width;
        int by = (top - (bh + g.button_border.t + g.button_border.b)) / 2 + g.button_border.t;
        int W = c.lf.W, lx = g.left_titlebar_edge, rx = W - g.right_titlebar_edge;
        auto right_ = [&](IRect& r) { r.l = rx - g.button_border.r - bw; r.r = r.l + bw; r.t = by; r.b = by + bh; rx = r.l - g.button_border.l; };
        if (!g.hide_buttons) {
            if (in.hasClose) right_(c.bclose);
            if (in.hasMinMax) { right_(c.bmax); right_(c.bmin); }
            if (in.hasIcon) {
                c.menu.l = lx + g.button_border.l; c.menu.r = c.menu.l + bw; c.menu.t = by; c.menu.b = by + bh;
                lx = c.menu.r + g.button_border.r;
            }
        }
        c.title = IRect{lx + g.title_border.l, g.title_border.t, std::max(rx - g.title_border.r, lx + g.title_border.l), top - g.title_border.b};
    }
    void layout(const FrameIn& in, FrameOut& o) override {
        Calc c;
        calc(in, c);
        o.outer = c.lf.outer;
        o.rIcon = c.lf.devL(c.menu); o.rMin = c.lf.devR(c.bmin); o.rMax = c.lf.devR(c.bmax); o.rClose = c.lf.devR(c.bclose);
    }

    // ---- drawing
    const Image* image(const std::string& file, const std::string& colorize) {
        std::string key = file + "|" + colorize;
        auto it = images.find(key);
        if (it != images.end()) return it->second.ok() ? &it->second : nullptr;
        Image& im = images[key];
        if (!loadImageAny(dir + file, im)) { im = Image(); return nullptr; }
        if (!colorize.empty()) { // Metacity's colorize: black -> colour at mid intensity -> white
            RGBA c = color(colorize);
            for (uint32_t& p : im.px) {
                uint32_t a = p >> 24;
                if (!a) continue;
                double r = ((p >> 16) & 255) * 255.0 / a, g = ((p >> 8) & 255) * 255.0 / a, b = (p & 255) * 255.0 / a;
                double in_ = (r * 0.30 + g * 0.59 + b * 0.11) / 255.0;
                auto ch = [&](uint8_t v) {
                    double o = in_ <= 0.5 ? v * in_ * 2 : v + (255 - v) * (in_ - 0.5) * 2;
                    return (uint8_t)std::clamp((int)std::lround(o), 0, 255);
                };
                p = premul(RGBA{ch(c.r), ch(c.g), ch(c.b), (uint8_t)a});
            }
        }
        return &im;
    }
    static int alphaOf(const XNode& n) {
        const std::string* a = n.attr("alpha");
        if (!a) return 255;
        return std::clamp((int)std::lround(atof(a->c_str()) * 255), 0, 255); // "a:b:c" gradients use the first value
    }
    // Run a <draw_ops> list. `rect` (logical frame coordinates) is the area the ops are positioned in.
    void runOps(const XNode* list, const Surface& target, StripCtx& ctx, const Calc& c, IRect rect, Env env, int depth) {
        if (!list || depth > 12 || rect.empty()) return;
        Surface s = target.clipped(rect);
        if (s.clip.empty()) return;
        env.width = rect.w(); env.height = rect.h();
        env.frame_x_center = c.lf.W / 2 - rect.l; env.frame_y_center = c.lf.H / 2 - rect.t;
        const int X = rect.l, Y = rect.t;
        for (const XNode& op : list->kids) {
            if (!okVersion(op)) continue;
            const std::string& t = op.name;
            if (t == "line") {
                int x1 = eval(op, "x1", env, 0), y1 = eval(op, "y1", env, 0), x2 = eval(op, "x2", env, 0), y2 = eval(op, "y2", env, 0);
                drawLine(s, X + x1, Y + y1, X + x2, Y + y2, premul(color(op.get("color"))), eval(op, "width", env, 1));
            } else if (t == "rectangle") {
                int x = eval(op, "x", env, 0), y = eval(op, "y", env, 0), w = eval(op, "width", env, 0), h = eval(op, "height", env, 0);
                uint32_t pm = premul(color(op.get("color")));
                if (boolAttr(op, "filled", false)) fill(s, IRect{X + x, Y + y, X + x + w, Y + y + h}, pm);
                else outlineRect(s, IRect{X + x, Y + y, X + x + w + 1, Y + y + h + 1}, pm); // GDK outline: w+1 by h+1
            } else if (t == "arc") {
                int x = eval(op, "x", env, 0), y = eval(op, "y", env, 0), w = eval(op, "width", env, 0), h = eval(op, "height", env, 0);
                double start = atof(op.get("start_angle", op.get("from", "0")).c_str());
                double extent = op.attr("extent_angle") ? atof(op.get("extent_angle").c_str()) : atof(op.get("to", "360").c_str()) - start;
                drawArc(s, X + x, Y + y, w, h, start, extent, boolAttr(op, "filled", false), premul(color(op.get("color"))));
            } else if (t == "clip") {
                int x = eval(op, "x", env, 0), y = eval(op, "y", env, 0), w = eval(op, "width", env, 0), h = eval(op, "height", env, 0);
                s = s.clipped(IRect{X + x, Y + y, X + x + w, Y + y + h});
            } else if (t == "tint") {
                int x = eval(op, "x", env, 0), y = eval(op, "y", env, 0), w = eval(op, "width", env, 0), h = eval(op, "height", env, 0);
                fill(s, IRect{X + x, Y + y, X + x + w, Y + y + h}, scale8(premul(color(op.get("color"))), alphaOf(op)));
            } else if (t == "gradient") {
                int x = eval(op, "x", env, 0), y = eval(op, "y", env, 0), w = eval(op, "width", env, 0), h = eval(op, "height", env, 0);
                std::vector<RGBA> stops;
                for (const XNode& cn : op.kids) if (cn.name == "color") stops.push_back(color(cn.get("value")));
                std::string ty = op.get("type", "vertical");
                drawGradient(s, IRect{X + x, Y + y, X + x + w, Y + y + h},
                             ty == "horizontal" ? GRAD_HORIZONTAL : ty == "diagonal" ? GRAD_DIAGONAL : GRAD_VERTICAL, stops, alphaOf(op));
            } else if (t == "image") {
                const Image* im = image(op.get("filename"), op.get("colorize"));
                if (!im) continue;
                Env e2 = env; e2.object_width = im->w; e2.object_height = im->h;
                int x = eval(op, "x", e2, 0), y = eval(op, "y", e2, 0), w = eval(op, "width", e2, im->w), h = eval(op, "height", e2, im->h);
                IRect dst{X + x, Y + y, X + x + w, Y + y + h};
                if (op.get("fill_type") == "tile") tile(s, *im, dst, alphaOf(op));
                else drawScaled(s, *im, dst, alphaOf(op));
            } else if (t == "gtk_box" || t == "gtk_vline" || t == "gtk_arrow") {
                // GTK-drawn widgets: approximate the box with the theme's background colour
                if (t != "gtk_box") continue;
                int x = eval(op, "x", env, 0), y = eval(op, "y", env, 0), w = eval(op, "width", env, 0), h = eval(op, "height", env, 0);
                fill(s, IRect{X + x, Y + y, X + x + w, Y + y + h}, pal.style("bg", lower(op.get("state", "normal"))));
            } else if (t == "icon") {
                Env e2 = env; e2.object_width = env.mini_icon_width; e2.object_height = env.mini_icon_height;
                int x = eval(op, "x", e2, 0), y = eval(op, "y", e2, 0), w = eval(op, "width", e2, 16), h = eval(op, "height", e2, 16);
                IRect lr{X + x, Y + y, X + x + w, Y + y + h};
                if (isect(lr, s.clip).empty() || target.px != ctx.ls.px) continue;
                Deferred d; d.kind = 1; d.alpha = alphaOf(op);
                d.box = IRect{ctx.dx(lr.l), ctx.dy(lr.t), ctx.dx(lr.r), ctx.dy(lr.b)};
                ctx.deferred->push_back(d);
            } else if (t == "title") {
                if (ctx.bottomPart || ctx.oy >= c.lf.top || target.px != ctx.ls.px) continue;
                int x = eval(op, "x", env, 0), y = eval(op, "y", env, 0);
                Deferred d; d.kind = 0; d.font = c.font; d.color = color(op.get("color"));
                int right = op.attr("ellipsize_width") ? X + x + eval(op, "ellipsize_width", env, 0) : rect.r;
                // text is always mapped from the left edge so both half-strips agree on where it sits
                d.box = IRect{c.lf.lx(X + x), c.lf.ty(Y + y), c.lf.lx(right), c.lf.ty(Y + y) + platTextHeight(c.font, c.dpi)};
                d.hasClip = true; d.clip = IRect{c.lf.lx(rect.l), c.lf.ty(rect.t), c.lf.lx(rect.r), c.lf.ty(rect.b)};
                ctx.deferred->push_back(d);
            } else if (t == "include" || t == "tile") {
                auto it = drawOps.find(op.get("name"));
                if (it == drawOps.end()) continue;
                int x = eval(op, "x", env, 0), y = eval(op, "y", env, 0), w = eval(op, "width", env, env.width), h = eval(op, "height", env, env.height);
                if (t == "include") { runOps(it->second, s, ctx, c, IRect{X + x, Y + y, X + x + w, Y + y + h}, env, depth + 1); continue; }
                int tw = eval(op, "tile_width", env, 0), th = eval(op, "tile_height", env, 0);
                int txo = eval(op, "tile_xoffset", env, 0), tyo = eval(op, "tile_yoffset", env, 0);
                if (tw <= 0 || th <= 0) continue;
                Surface ts = s.clipped(IRect{X + x, Y + y, X + x + w, Y + y + h});
                for (int ty = Y + y - tyo; ty < Y + y + h; ty += th)
                    for (int tx = X + x - txo; tx < X + x + w; tx += tw)
                        if (!isect(IRect{tx, ty, tx + tw, ty + th}, ts.clip).empty())
                            runOps(it->second, ts, ctx, c, IRect{tx, ty, tx + tw, ty + th}, env, depth + 1);
            }
        }
    }
    void draw(const Surface& canvas, const FrameIn& in, const FrameOut&) override {
        Calc c;
        calc(in, c);
        const LFrame& lf = c.lf;
        const Geom& g = c.g;
        Env env;
        env.left_width = lf.left; env.right_width = lf.right; env.top_height = lf.top; env.bottom_height = lf.bottom;
        env.title_width = c.textW; env.title_height = c.textH;
        const int W = lf.W, H = lf.H, top = lf.top;
        IRect pr[PC_COUNT];
        pr[PC_ENTIRE] = pr[PC_OVERLAY] = IRect{0, 0, W, H};
        pr[PC_TITLEBAR] = IRect{0, 0, W, top};
        pr[PC_LEFT_TE] = IRect{0, g.top_titlebar_edge, g.left_titlebar_edge, top - g.bottom_titlebar_edge};
        pr[PC_RIGHT_TE] = IRect{W - g.right_titlebar_edge, g.top_titlebar_edge, W, top - g.bottom_titlebar_edge};
        pr[PC_TOP_TE] = IRect{0, 0, W, g.top_titlebar_edge};
        pr[PC_BOTTOM_TE] = IRect{0, top - g.bottom_titlebar_edge, W, top};
        pr[PC_TITLEBAR_MIDDLE] = IRect{g.left_titlebar_edge, g.top_titlebar_edge, W - g.right_titlebar_edge, top - g.bottom_titlebar_edge};
        pr[PC_TITLE] = c.title;
        pr[PC_LEFT] = IRect{0, top, lf.left, H - lf.bottom};
        pr[PC_RIGHT] = IRect{W - lf.right, top, W, H - lf.bottom};
        pr[PC_BOTTOM] = IRect{0, H - lf.bottom, W, H};

        struct B { int part; const IRect* r; bool en; const char* fn; const char* bg; };
        int nRight = (in.hasClose ? 1 : 0) + (in.hasMinMax ? 2 : 0), ri = 0;
        std::vector<B> btns;
        if (!c.menu.empty()) btns.push_back(B{P_ICON, &c.menu, true, "menu", "left_single_background"});
        auto rightBg = [&]() { // position among the right-hand buttons, counted from the left
            int idx = ri++;
            return nRight == 1 ? "right_single_background" : idx == 0 ? "right_left_background" : idx == nRight - 1 ? "right_right_background" : "right_middle_background";
        };
        if (!c.bmin.empty()) btns.push_back(B{P_MIN, &c.bmin, in.minEn, "minimize", rightBg()});
        if (!c.bmax.empty()) btns.push_back(B{P_MAX, &c.bmax, in.maxEn, "maximize", rightBg()});
        if (!c.bclose.empty()) btns.push_back(B{P_CLOSE, &c.bclose, in.closeEn, "close", rightBg()});

        renderStrips(canvas, lf, in, [&](StripCtx& ctx) {
            for (int i = 0; i < PC_COUNT; i++) {
                if (i == PC_OVERLAY) { // buttons go just under the overlay
                    for (const B& b : btns) {
                        if (isect(*b.r, ctx.ls.clip).empty()) continue;
                        bool hot = b.en && in.hover == b.part, down = hot && in.pressed == b.part;
                        std::string state = down ? "pressed" : hot ? "prelight" : "normal";
                        const XNode* bg = buttonOf(c.style, b.bg, state);
                        const XNode* fn = nullptr;
                        if (b.part == P_MAX && in.maximized) fn = buttonOf(c.style, "unmaximize", state);
                        if (!fn) fn = buttonOf(c.style, b.fn, state);
                        if (b.en) {
                            runOps(bg, ctx.ls, ctx, c, *b.r, env, 0);
                            runOps(fn, ctx.ls, ctx, c, *b.r, env, 0);
                        } else { // Windows shows unavailable buttons greyed rather than hiding them
                            Image scratch; scratch.alloc(b.r->w(), b.r->h());
                            Surface ss = surfaceOf(scratch, b.r->l, b.r->t);
                            runOps(bg, ss, ctx, c, *b.r, env, 0);
                            runOps(fn, ss, ctx, c, *b.r, env, 0);
                            blit(ctx.ls, scratch, b.r->l, b.r->t, 90);
                        }
                    }
                }
                runOps(pieceOf(c.style, i), ctx.ls, ctx, c, pr[i], env, 0);
            }
        }, [&](StripCtx& ctx) {
            if (in.maximized) return;
            // Round the frame corners the way Metacity shapes the window.
            auto corner = [&](int radius, bool rightSide, bool bottomSide) {
                for (int i = 0; i < radius; i++) {
                    int w = (int)std::floor(0.5 + radius - std::sqrt((double)radius * radius - (radius - (i + 0.5)) * (radius - (i + 0.5))));
                    int y = bottomSide ? H - 1 - i : i;
                    IRect r = rightSide ? IRect{W - w, y, W, y + 1} : IRect{0, y, w, y + 1};
                    fill(ctx.ls, r, 0, true);
                }
            };
            corner(g.rtl, false, false); corner(g.rtr, true, false);
            corner(g.rbl, false, true); corner(g.rbr, true, true);
        });
    }
};
