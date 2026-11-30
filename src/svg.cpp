// svg.cpp - vector export: boxes, their text, arrows and arrowheads, in the renderer's colors (border, adapt,
// arrow trim, head sizes). Coordinates are canvas units: the viewBox is the exported area, width and height the
// output size, so the scale option only changes the on-screen size. Not kept: the grid, the selection highlight,
// and the renderer's glyphs (text is <text>, drawn with the viewer's font).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "export.h"
#include "render.h"

namespace {

struct Pt { double x, y; };
struct Col { float r, g, b, a; };

constexpr const char* SVG_FONT = "DejaVu Sans, Verdana, Arial, sans-serif";
std::string svgFont;  // the document's font first

Col unpackCol(uint32_t c) {
    return {float(c & 255) / 255, float((c >> 8) & 255) / 255, float((c >> 16) & 255) / 255, float(c >> 24) / 255};
}

// the renderer's adapt(): HSL lightness inversion (hue and saturation kept), clamped to the color range
void adaptCol(Col& c, bool on) {
    if (!on) return;
    float m = std::max(c.r, std::max(c.g, c.b)), n = std::min(c.r, std::min(c.g, c.b)), d = 1 - m - n;
    c.r = std::clamp(c.r + d, 0.f, 1.f), c.g = std::clamp(c.g + d, 0.f, 1.f), c.b = std::clamp(c.b + d, 0.f, 1.f);
}

std::string svgColor(const Col& c) {
    char b[8];
    snprintf(b, sizeof b, "#%02x%02x%02x", unsigned(std::lround(c.r * 255)), unsigned(std::lround(c.g * 255)),
             unsigned(std::lround(c.b * 255)));
    return b;
}

// up to 3 decimals, no trailing zeros
std::string num(double v) {
    char b[32];
    snprintf(b, sizeof b, "%.3f", v);
    std::string s = b;
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    return s == "-0" ? "0" : s;
}

std::string esc(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        default: o += c;
        }
    }
    return o;
}

Pt bezAt(const Pt P[4], double t) {
    double u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
    return {a * P[0].x + b * P[1].x + c * P[2].x + d * P[3].x, a * P[0].y + b * P[1].y + c * P[2].y + d * P[3].y};
}

// control points of the piece of the cubic between t0 and t1 (de Casteljau, two splits)
void subBez(const Pt P[4], double t0, double t1, Pt out[4]) {
    auto lerp = [](Pt a, Pt b, double t) { return Pt{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}; };
    Pt ab = lerp(P[0], P[1], t1), bc = lerp(P[1], P[2], t1), cd = lerp(P[2], P[3], t1);
    Pt abc = lerp(ab, bc, t1), bcd = lerp(bc, cd, t1), m = lerp(abc, bcd, t1);
    Pt L[4] = {P[0], ab, abc, m};  // the curve on [0, t1]
    double s = t0 / t1;
    Pt ef = lerp(L[0], L[1], s), fg = lerp(L[1], L[2], s), gh = lerp(L[2], L[3], s);
    Pt efg = lerp(ef, fg, s), fgh = lerp(fg, gh, s), n = lerp(efg, fgh, s);
    out[0] = n, out[1] = fgh, out[2] = gh, out[3] = L[3];
}

std::string base64(const std::string& in) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    o.reserve(in.size() * 4 / 3 + 4);
    for (size_t i = 0; i < in.size(); i += 3) {
        unsigned v = static_cast<unsigned char>(in[i]) << 16;
        if (i + 1 < in.size()) v |= static_cast<unsigned char>(in[i + 1]) << 8;
        if (i + 2 < in.size()) v |= static_cast<unsigned char>(in[i + 2]);
        o += T[v >> 18], o += T[(v >> 12) & 63];
        o += i + 1 < in.size() ? T[(v >> 6) & 63] : '=';
        o += i + 2 < in.size() ? T[v & 63] : '=';
    }
    return o;
}

// A box's image inside its border (inset `in`, corner radius `rad` there): the file itself embedded as a data URI, so
// the SVG stands alone. A file that cannot be read becomes the placeholder with its path.
std::string boxImage(Doc& d, const Box& b, const BoxStyle& st, double in, double rad, int id) {
    const double x = b.x + in, y = b.y + in, w = std::max(0.0, b.w - 2 * in), h = std::max(0.0, b.h - 2 * in);
    std::string data, rect = "x=\"" + num(x) + "\" y=\"" + num(y) + "\" width=\"" + num(w) + "\" height=\"" + num(h) + "\"";
    if (FILE* f = fopen(d.imagePath(st).c_str(), "rb")) {
        char buf[1 << 16];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) data.append(buf, n);
        fclose(f);
    }
    const bool png = data.compare(0, 4, "\x89PNG") == 0, jpg = data.compare(0, 2, "\xff\xd8") == 0;
    std::string rx = rad > 0 ? " rx=\"" + num(rad) + "\"" : "";
    if (!png && !jpg)
        return "<rect " + rect + rx + " fill=\"#eef0f3\"/>\n<text x=\"" + num(x + 4) + "\" y=\"" + num(y + 14) +
               "\" font-family=\"" + svgFont + "\" font-size=\"10\" fill=\"#6b7280\">" + esc(st.img) + "</text>\n";
    std::string s, clip;
    if (rad > 0) {
        s += "<clipPath id=\"fc" + std::to_string(id) + "\"><rect " + rect + rx + "/></clipPath>\n";
        clip = " clip-path=\"url(#fc" + std::to_string(id) + ")\"";
    }
    static const char* const FIT[3] = {"xMidYMid meet", "xMidYMid slice", "none"};
    return s + "<image " + rect + " preserveAspectRatio=\"" + FIT[st.fit < 3 ? st.fit : 0] + "\"" + clip + " href=\"data:image/" +
           (png ? "png" : "jpeg") + ";base64," + base64(data) + "\"/>\n";
}

// Box text: one <text> per line at the layout's baseline (so pad, lh and wrap carry over), one <tspan> per style run.
std::string boxText(Doc& d, uint32_t i, const Box& b, bool adapt) {
    RichText rt = RichText::parse(d.texts[i]);
    std::vector<Caret> car;
    renderCarets(d, i, car);
    std::string out;
    struct Run { std::string text; RichStyle st; };
    std::vector<Run> runs;
    double lx = 0, ly = 0, lbase = 0;
    bool haveStart = false;
    auto flush = [&] {
        if (haveStart && !runs.empty()) {
            std::string t = "<text x=\"" + num(b.x + lx) + "\" y=\"" + num(b.y + lbase) + "\" font-family=\"" +
                            svgFont + "\" font-size=\"" + num(b.fontSize) + "\" xml:space=\"preserve\"" +
                            ((b.flags & F_BOLD) ? " font-weight=\"bold\"" : "") + ">";
            for (const Run& r : runs) {
                Col c = unpackCol(r.st.color ? r.st.color : b.textColor);
                adaptCol(c, adapt);
                t += "<tspan fill=\"" + svgColor(c) + "\"";
                if (c.a < 1) t += " fill-opacity=\"" + num(c.a) + "\"";
                if (r.st.size > 0) t += " font-size=\"" + num(r.st.size) + "\"";
                if (r.st.bold) t += " font-weight=\"bold\"";
                if (r.st.italic) t += " font-style=\"italic\"";
                if (r.st.mono) t += " font-family=\"DejaVu Sans Mono, Menlo, Consolas, monospace\"";
                t += ">" + esc(r.text) + "</tspan>";
            }
            out += t + "</text>\n";
        }
        runs.clear(), haveStart = false;
    };
    for (size_t pos = 0, k = 0; pos < rt.text.size();) {
        unsigned char c = static_cast<unsigned char>(rt.text[pos]);
        size_t len = std::min<size_t>(c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4, rt.text.size() - pos);
        if (c == '\n') {
            flush();
        } else if (k < car.size()) {
            if (haveStart && std::fabs(car[k].y - ly) > 0.01) flush();  // soft wrap: the caret moved to the next line
            if (!haveStart) lx = car[k].x, ly = car[k].y, lbase = car[k].base, haveStart = true;
            RichStyle st = pos < rt.style.size() ? rt.style[pos] : RichStyle{};
            if (runs.empty() || !(runs.back().st == st)) runs.push_back({"", st});
            runs.back().text += rt.text.substr(pos, len);
        }
        pos += len, k++;
    }
    flush();
    return out;
}

}  // namespace

bool svgWrite(Doc& d, const ExportLayout& L, const ExportOpts& o, const RenderParams& p, const std::string& path, std::string& err) {
    (void)o;
    svgFont = d.font.empty() ? std::string(SVG_FONT) : "'" + esc(d.font) + "', " + SVG_FONT;
    const double k = L.perUnit, x0 = L.x0, y0 = L.y0, x1 = x0 + L.w / k, y1 = y0 + L.h / k;
    std::string s = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" +
                    std::to_string(L.w) + "\" height=\"" + std::to_string(L.h) + "\" viewBox=\"" + num(x0) + " " + num(y0) + " " +
                    num(x1 - x0) + " " + num(y1 - y0) + "\">\n";
    if (!p.transparent) s += "<rect x=\"" + num(x0) + "\" y=\"" + num(y0) + "\" width=\"" + num(x1 - x0) + "\" height=\"" +
                             num(y1 - y0) + "\" fill=\"" + svgColor(unpackCol(p.bg)) + "\"/>\n";

    // boxes first, then arrows over them, as the renderer draws them
    const double autoBw = p.borders ? std::max(1.0, k) / k : 0;  // one px at this scale, like the renderer's automatic border
    for (uint32_t i = 0; i < d.boxes.size(); i++) {
        const Box& b = d.boxes[i];
        if (!(b.flags & F_ALIVE) || b.w <= 0 || b.h <= 0) continue;
        if (b.x + b.w < x0 || b.x > x1 || b.y + b.h < y0 || b.y > y1) continue;
        const bool styled = boxStyle(b.flags) != 0;  // a box without style keys draws opaque (render.cpp BOX_VS)
        const BoxStyle& st = d.styleOf(b);
        const double half = std::min(b.w, b.h) / 2.0;
        const double bw = std::min(st.bw >= 0 ? double(st.bw) : autoBw, half), rad = std::min(double(st.radius), half);
        Col f = unpackCol(b.fill);
        if (!styled) f.a = 1;
        Col border = st.hasBorder ? unpackCol(st.border)
                     : (p.borderColor >> 24) ? unpackCol(p.borderColor) : Col{f.r * p.borderShade, f.g * p.borderShade, f.b * p.borderShade, 1};
        if (!st.hasBorder) border.a = f.a;  // the automatic border fades with its fill
        adaptCol(border, p.adapt);
        Col fill = f;
        adaptCol(fill, p.adapt);
        const bool stroke = bw > 0 && border.a > 0;
        if (fill.a > 0 || stroke) {  // the stroke is centered on its path: inset by half its width to stay inside the edge
            const double in = stroke ? bw / 2 : 0;
            s += "<rect x=\"" + num(b.x + in) + "\" y=\"" + num(b.y + in) + "\" width=\"" + num(std::max(0.0, b.w - 2 * in)) +
                 "\" height=\"" + num(std::max(0.0, b.h - 2 * in)) + "\"";
            if (rad > 0) s += " rx=\"" + num(std::max(0.0, rad - in)) + "\"";
            s += fill.a > 0 ? " fill=\"" + svgColor(fill) + "\"" : std::string(" fill=\"none\"");
            if (fill.a > 0 && fill.a < 1) s += " fill-opacity=\"" + num(fill.a) + "\"";
            if (stroke) s += " stroke=\"" + svgColor(border) + "\" stroke-width=\"" + num(bw) + "\"";
            if (stroke && border.a < 1) s += " stroke-opacity=\"" + num(border.a) + "\"";
            s += "/>\n";
        }
        if (!st.img.empty()) s += boxImage(d, b, st, stroke ? bw : 0, std::max(0.0, rad - (stroke ? bw : 0)), int(i));
        if (!d.texts[i].empty()) s += boxText(d, i, b, p.adapt);
    }

    // Arrows. A chain (Doc::arrowChains: pieces of one group that continue each other) is one <path>: separate
    // paths would each antialias their butt ends and leave a hairline at every joint, and a dash pattern would start
    // again there. Heads sit only at a chain's two ends.
    d.refitChunks();  // dash phases of chains
    std::vector<int32_t> next;
    std::vector<uint8_t> first, done(d.arrows.size(), 0);
    d.arrowChains(next, first);
    std::vector<uint32_t> ch;
    auto emit = [&](uint32_t start) {
        ch.clear();
        bool visible = false;
        for (int32_t j = int32_t(start); j >= 0 && !done[j]; j = next[j]) {
            done[j] = 1, ch.push_back(uint32_t(j));
            Rect r = arrowRect(d.arrows[j]);
            visible |= !(r.x1 < x0 || r.x0 > x1 || r.y1 < y0 || r.y0 > y1);
        }
        if (!visible) return;
        const Arrow& a = d.arrows[start];
        Col col = unpackCol(a.color);
        adaptCol(col, p.adapt);
        const std::string color = svgColor(col), op = col.a < 1 ? " stroke-opacity=\"" + num(col.a) + "\"" : "";
        const double w = std::max(double(a.width) * p.widthScale, double(p.minLinePx) / k);
        std::string path;
        double len = 0;
        for (uint32_t j : ch) {  // each piece between its trim points (the line stops short of a head)
            const Arrow& c = d.arrows[j];
            const double t0 = trimStart(c), t1 = trimEnd(c);
            if (t1 - t0 <= 1e-6) continue;
            const Pt P[4] = {{c.p0x, c.p0y}, {c.c0x, c.c0y}, {c.c1x, c.c1y}, {c.p1x, c.p1y}};
            Pt Q[4];
            subBez(P, t0, t1, Q);
            if (path.empty()) path = "M" + num(Q[0].x) + " " + num(Q[0].y);
            path += " C" + num(Q[1].x) + " " + num(Q[1].y) + " " + num(Q[2].x) + " " + num(Q[2].y) + " " + num(Q[3].x) + " " + num(Q[3].y);
            len += arrowLength(c, float(t0), float(t1));
        }
        if (!path.empty()) {
            std::string dash;  // the renderer's pattern (LINE_VS): lengths from the arrow's own width
            const double dw = a.width;
            const uint32_t kind = arrowDash(a.flags);
            if ((kind == DASH_DASHED || kind == DASH_DOTTED) && (a.flags & F_DASH_PHASE)) {  // a chain: where its first piece starts
                const double period = kind == DASH_DASHED ? (DASH_ON + DASH_GAP) * dw : DOT_STEP * dw, at = double(a.flags >> 16) / 65536.0 * period;
                dash = kind == DASH_DASHED ? " stroke-dasharray=\"" + num(DASH_ON * dw) + " " + num(DASH_GAP * dw) + "\" stroke-dashoffset=\"" + num(at) + "\""
                                           : " stroke-linecap=\"round\" stroke-dasharray=\"0 " + num(period) + "\" stroke-dashoffset=\"" + num(at - dw / 2) + "\"";
            } else if (kind == DASH_DASHED) {  // one arrow: fitted to its length
                const double n = std::max(1.0, std::floor((len + DASH_GAP * dw) / ((DASH_ON + DASH_GAP) * dw) + 0.5));
                dash = " stroke-dasharray=\"" + num(DASH_ON * dw) + " " + num(std::max((len + DASH_GAP * dw) / n - DASH_ON * dw, 0.0)) + "\"";
            } else if (kind == DASH_DOTTED) {
                const double n = std::max(1.0, std::floor(std::max(len - dw, 0.0) / (DOT_STEP * dw) + 0.5));
                dash = " stroke-linecap=\"round\" stroke-dasharray=\"0 " + num(std::max(len - dw, 0.0) / n) + "\" stroke-dashoffset=\"" + num(-dw / 2) + "\"";
            }
            s += "<path d=\"" + path + "\" fill=\"none\" stroke=\"" + color + "\" stroke-width=\"" + num(w) + "\"" + op + dash + "/>\n";
        }
        // the renderer's head: triangle from the tip back along the curve, length headLength() with the width scale
        auto head = [&](const Arrow& c, bool atStart) {
            const Pt P[4] = {{c.p0x, c.p0y}, {c.c0x, c.c0y}, {c.c1x, c.c1y}, {c.p1x, c.p1y}};
            const double hl = 6.0 + 3.0 * c.width * std::max(double(p.widthScale), 1.0), hw = hl * 0.45;
            Pt tip = atStart ? P[0] : P[3];
            double tb = atStart ? std::min(trimStart(c) / 0.7, 1.0) : std::max(1.0 - (1.0 - trimEnd(c)) / 0.7, 0.0);
            Pt base = bezAt(P, tb);
            double dx = tip.x - base.x, dy = tip.y - base.y, l = std::sqrt(dx * dx + dy * dy);
            if (l < 1e-9) return;
            dx /= l, dy /= l;
            Pt bc{tip.x - dx * hl, tip.y - dy * hl};
            s += "<polygon points=\"" + num(tip.x) + "," + num(tip.y) + " " + num(bc.x - dy * hw) + "," + num(bc.y + dx * hw) +
                 " " + num(bc.x + dy * hw) + "," + num(bc.y - dx * hw) + "\" fill=\"" + color + "\"" + (col.a < 1 ? " fill-opacity=\"" + num(col.a) + "\"" : "") + "/>\n";
        };
        for (uint32_t j : ch) {  // inside a chain no piece has a head at a joint, so these are the two ends
            if (d.arrows[j].flags & F_HEAD0) head(d.arrows[j], true);
            if (d.arrows[j].flags & F_HEAD1) head(d.arrows[j], false);
        }
    };
    for (uint32_t j = 0; j < d.arrows.size(); j++)
        if ((d.arrows[j].flags & F_ALIVE) && first[j]) emit(j);
    for (uint32_t j = 0; j < d.arrows.size(); j++)
        if ((d.arrows[j].flags & F_ALIVE) && !done[j]) emit(j);  // closed loops: no first piece
    s += "</svg>\n";

    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        err = "cannot write " + path;
        return false;
    }
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    ok = fclose(f) == 0 && ok;
    if (!ok) err = "cannot write " + path;
    return ok;
}
