// doc.cpp - see doc.h
#include "doc.h"

#include <cerrno>
#include <cfloat>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <unistd.h>
#include <unordered_map>

// 65532 = 4 * 3 * 43 * 127: halves, quarters and thirds of a box side are exact
constexpr float ANCHOR_SCALE = 65532.f;

uint32_t packAnchor(float u, float v) {
    auto q = [](float f) { return uint32_t(std::lround(std::clamp(f, 0.f, 1.f) * ANCHOR_SCALE)); };
    return q(u) | q(v) << 16;
}

void unpackAnchor(uint32_t a, float& u, float& v) {
    u = std::min(float(a & 0xffffu) / ANCHOR_SCALE, 1.f);
    v = std::min(float(a >> 16) / ANCHOR_SCALE, 1.f);
}

Rect arrowRect(const Arrow& a) {
    float m = headLength(a.width) + a.width;
    return {std::min({a.p0x, a.c0x, a.c1x, a.p1x}) - m, std::min({a.p0y, a.c0y, a.c1y, a.p1y}) - m,
            std::max({a.p0x, a.c0x, a.c1x, a.p1x}) + m, std::max({a.p0y, a.c0y, a.c1y, a.p1y}) + m};
}

namespace {

constexpr Rect EMPTY{FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX};
constexpr size_t CHUNK = size_t(1) << Doc::CHUNK_SHIFT;
constexpr size_t UNDO_BUDGET = size_t(512) << 20;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void grow(Rect& r, const Rect& o) {
    r.x0 = std::min(r.x0, o.x0);
    r.y0 = std::min(r.y0, o.y0);
    r.x1 = std::max(r.x1, o.x1);
    r.y1 = std::max(r.y1, o.y1);
}
Rect boxRect(const Box& b) { return {b.x, b.y, b.x + b.w, b.y + b.h}; }
bool overlaps(const Rect& a, const Rect& b) { return a.x0 <= b.x1 && a.x1 >= b.x0 && a.y0 <= b.y1 && a.y1 >= b.y0; }
bool inside(const Rect& r, float x, float y) { return x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1; }

struct V2 { float x, y; };
V2 bez(const Arrow& a, float t) {
    float u = 1 - t, b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t, b3 = t * t * t;
    return {b0 * a.p0x + b1 * a.c0x + b2 * a.c1x + b3 * a.p1x, b0 * a.p0y + b1 * a.c0y + b2 * a.c1y + b3 * a.p1y};
}
float segDist2(float px, float py, V2 a, V2 b) {
    float dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy;
    float t = l > 0 ? std::clamp(((px - a.x) * dx + (py - a.y) * dy) / l, 0.f, 1.f) : 0.f;
    float ex = a.x + t * dx - px, ey = a.y + t * dy - py;
    return ex * ex + ey * ey;
}

// Box sides: top, right, bottom, left -> anchor u,v and outward normal.
const float SIDE_U[4] = {0.5f, 1.f, 0.5f, 0.f}, SIDE_V[4] = {0.f, 0.5f, 1.f, 0.5f};
const float SIDE_NX[4] = {0, 1, 0, -1}, SIDE_NY[4] = {-1, 0, 1, 0};

int anchorSide(uint32_t anchor) {
    float u, v;
    unpackAnchor(anchor, u, v);
    float d[4] = {v, 1 - u, 1 - v, u};
    return int(std::min_element(d, d + 4) - d);
}

}  // namespace

// ---------------------------------------------------------------- objects and change tracking

void Doc::clear() {
    Style keep = def;
    uint64_t lv = listVersion, sv = selVersion, ev = editVersion, tv = styleVersion;
    *this = Doc();
    def = keep;
    listVersion = lv + 1;  // versions stay monotonic so the renderer and autosave notice
    selVersion = sv + 1;
    selCacheVer = selVersion;
    editVersion = ev + 1;
    styleVersion = tv + 1;
}

namespace {
std::string styleKey(const BoxStyle& s) {
    std::string k;
    auto put = [&](const void* p, size_t n) { k.append(static_cast<const char*>(p), n); };
    put(&s.radius, 4), put(&s.bw, 4), put(&s.border, 4), put(&s.pad, 4), put(&s.lh, 4), put(&s.hasBorder, 1), put(&s.noWrap, 1);
    put(&s.fit, 1), k += s.img;
    return k;
}
}  // namespace

std::string Doc::imagePath(const BoxStyle& s) const {
    if (s.img.empty() || s.img[0] == '/' || baseDir.empty()) return s.img;
    return baseDir + "/" + s.img;
}

uint32_t Doc::styleId(const BoxStyle& s) {
    if (s == styles[0]) return 0;
    auto [it, fresh] = styleMap.try_emplace(styleKey(s), 0);
    if (!fresh) return it->second;
    if (styles.size() > STYLE_MAX) return styleMap.erase(it), 0;  // shortcut: past 524287 distinct styles new ones draw legacy
    it->second = uint32_t(styles.size());
    styles.push_back(s);
    styleVersion++;
    return it->second;
}

uint32_t Doc::addBox(const Box& b, std::string text, uint32_t group) {
    uint32_t i = uint32_t(boxes.size());
    boxes.push_back(b);
    boxes.back().flags = (b.flags & ~F_TRANSIENT) | F_ALIVE;
    texts.push_back(std::move(text));
    boxGroup.push_back(group);
    boxStamp.push_back(0);
    nBoxes++;
    touchBox(i, T_ALL);
    return i;
}

uint32_t Doc::addArrow(const Arrow& a, uint32_t group) {
    uint32_t i = uint32_t(arrows.size());
    arrows.push_back(a);
    arrows.back().flags = (a.flags & ~F_TRANSIENT) | F_ALIVE;
    arrowGroup.push_back(group);
    arrowStamp.push_back(0);
    nArrows++;
    touchArrow(i, T_ALL);
    return i;
}

void Doc::touchBox(uint32_t i, int what) {
    if ((what & T_GPU) && !allBoxesDirty) {
        dirtyBoxes.push_back(i);
        if (dirtyBoxes.size() > boxes.size() / 4 + 4096) allBoxesDirty = true, dirtyBoxes.clear();
    }
    if (what & (T_BOUNDS | T_LAYOUT)) markChunk(false, i);
    if ((what & T_LAYOUT) && !allLayoutDirty) {
        layoutDirty.push_back(i);
        if (layoutDirty.size() > boxes.size() / 4 + 4096) allLayoutDirty = true, layoutDirty.clear();
    }
    if (what & (T_BOUNDS | T_LAYOUT)) listVersion++;
}

void Doc::touchArrow(uint32_t i, int what) {
    if ((what & T_GPU) && !allArrowsDirty) {
        dirtyArrows.push_back(i);
        if (dirtyArrows.size() > arrows.size() / 4 + 4096) allArrowsDirty = true, dirtyArrows.clear();
    }
    if (what & T_BOUNDS) markChunk(true, i), listVersion++;
    if (arrows[i].flags & (3u << DASH_SHIFT | F_DASH_PHASE)) dashChainsDirty = true;
}

void Doc::markChunk(bool isArrow, uint32_t i) {
    auto& chunks = isArrow ? arrowChunks : boxChunks;
    auto& flag = isArrow ? arrowChunkFlag : boxChunkFlag;
    uint32_t c = i >> CHUNK_SHIFT;
    if (c >= chunks.size()) {
        chunks.resize(c + 1, EMPTY), flag.resize(c + 1, 0);
        if (isArrow) arrowChunkExt.resize(c + 1, 0);
        else boxChunkExt.resize(c + 1, 0), boxChunkFont.resize(c + 1, 0), boxChunkStyled.resize(c + 1, 0);
    }
    if (!flag[c]) flag[c] = 1, (isArrow ? arrowChunkDirty : boxChunkDirty).push_back(c);
}

float arrowLength(const Arrow& a, float t0, float t1) {  // 8 point Gauss-Legendre, as LINE_VS arcLen
    static const double X[4] = {0.1834346424956498, 0.5255324099163290, 0.7966664774136267, 0.9602898564975363};
    static const double W[4] = {0.3626837833783620, 0.3137066458778873, 0.2223810344533745, 0.1012285362903763};
    auto speed = [&](double t) {
        double u = 1 - t;
        double x = 3 * u * u * (a.c0x - a.p0x) + 6 * u * t * (a.c1x - a.c0x) + 3 * t * t * (a.p1x - a.c1x);
        double y = 3 * u * u * (a.c0y - a.p0y) + 6 * u * t * (a.c1y - a.c0y) + 3 * t * t * (a.p1y - a.c1y);
        return std::sqrt(x * x + y * y);
    };
    double h = 0.5 * (double(t1) - t0), m = 0.5 * (double(t0) + t1), s = 0;
    for (int i = 0; i < 4; i++) s += W[i] * (speed(m - h * X[i]) + speed(m + h * X[i]));
    return float(s * h);
}

void Doc::arrowChains(std::vector<int32_t>& next, std::vector<uint8_t>& first) {
    next.assign(arrows.size(), -1);
    first.assign(arrows.size(), 1);
    std::vector<std::pair<uint32_t, uint32_t>> g;  // group, arrow
    for (uint32_t i = 0; i < arrows.size(); i++)
        if ((arrows[i].flags & F_ALIVE) && arrowGroup[i]) g.push_back({arrowGroup[i], i});
    std::sort(g.begin(), g.end());
    for (size_t a = 0, b; a < g.size(); a = b) {
        for (b = a; b < g.size() && g[b].first == g[a].first;) b++;
        if (b - a < 2 || b - a > 4096) continue;  // shortcut: pairs are tried one by one; bigger groups hold no chains
        for (size_t x = a; x < b; x++) {
            const Arrow& A = arrows[g[x].second];
            if (A.flags & F_HEAD1) continue;
            for (size_t y = a; y < b; y++) {
                const Arrow& B = arrows[g[y].second];
                if (x == y || !first[g[y].second] || (B.flags & F_HEAD0)) continue;
                if (B.width != A.width || B.color != A.color || arrowDash(B.flags) != arrowDash(A.flags)) continue;
                if (std::fabs(A.p1x - B.p0x) > 0.02f || std::fabs(A.p1y - B.p0y) > 0.02f) continue;
                next[g[x].second] = int32_t(g[y].second), first[g[y].second] = 0;
                break;
            }
        }
    }
}

// A dashed or dotted chain is one pattern: every piece starts where the one before stopped. The pattern keeps its
// nominal lengths and is shifted so the last piece ends on a dash (or with a dot touching its end), where the
// arrowhead is. The phase lives in the flags, so the line shader needs nothing else.
void Doc::fitDashChains() {
    std::vector<int32_t> next;
    std::vector<uint8_t> first;
    arrowChains(next, first);
    std::vector<uint32_t> want(arrows.size());
    for (size_t i = 0; i < arrows.size(); i++) want[i] = arrows[i].flags & (F_DASH_PHASE - 1);
    std::vector<uint8_t> seen(arrows.size(), 0);
    std::vector<uint32_t> ch;
    std::vector<double> at;
    auto walk = [&](uint32_t head) {
        ch.clear(), at.clear();
        double len = 0;
        for (int32_t k = int32_t(head); k >= 0 && !seen[k]; k = next[k]) {
            seen[k] = 1, ch.push_back(uint32_t(k)), at.push_back(len);
            len += arrowLength(arrows[k], trimStart(arrows[k]), trimEnd(arrows[k]));
        }
        const uint32_t dash = arrowDash(arrows[head].flags);
        if (ch.size() < 2 || (dash != DASH_DASHED && dash != DASH_DOTTED)) return;
        const double w = arrows[head].width, period = dash == DASH_DASHED ? (DASH_ON + DASH_GAP) * w : DOT_STEP * w;
        // pattern position 0 = the start of a dash / half a width before a dot's center
        const double shift = dash == DASH_DASHED ? DASH_ON * w - len : w - len;
        for (size_t k = 0; k < ch.size(); k++) {
            double f = (shift + at[k]) / period;
            f -= std::floor(f);
            want[ch[k]] |= F_DASH_PHASE | (uint32_t(f * 65536.0) & 0xffffu) << 16;
        }
    };
    for (uint32_t i = 0; i < arrows.size(); i++)
        if (first[i] && next[i] >= 0) walk(i);
    for (uint32_t i = 0; i < arrows.size(); i++)
        if (!seen[i] && next[i] >= 0) walk(i);  // closed loops have no first piece
    for (uint32_t i = 0; i < arrows.size(); i++)
        if (want[i] != arrows[i].flags) arrows[i].flags = want[i], touchArrow(i, T_GPU);
    dashChainsDirty = false;  // last: the touches above set it again
}

void Doc::refitChunks() {
    if (dashChainsDirty) fitDashChains();
    for (uint32_t c : boxChunkDirty) {
        Rect r = EMPTY;
        float ext = 0, font = 0;
        uint32_t styled = 0;
        size_t lo = size_t(c) << CHUNK_SHIFT, hi = std::min(boxes.size(), lo + CHUNK);
        for (size_t i = lo; i < hi; i++) {
            const Box& b = boxes[i];
            if (!(b.flags & F_ALIVE)) continue;
            styled |= b.flags & STYLE_MASK;
            grow(r, boxRect(b));
            ext = std::max(ext, std::max(b.w, b.h));
            if (!texts[i].empty()) font = std::max(font, textMaxSize(texts[i], b.fontSize));
            else if ((b.flags & STYLE_MASK) && !styleOf(b).img.empty()) font = std::max(font, b.fontSize);  // a missing image shows its path
        }
        boxChunks[c] = r;
        boxChunkExt[c] = ext;
        boxChunkFont[c] = font;
        boxChunkStyled[c] = styled != 0;
        boxChunkFlag[c] = 0;
    }
    boxChunkDirty.clear();
    for (uint32_t c : arrowChunkDirty) {
        Rect r = EMPTY;
        float ext = 0;
        size_t lo = size_t(c) << CHUNK_SHIFT, hi = std::min(arrows.size(), lo + CHUNK);
        for (size_t i = lo; i < hi; i++) {
            const Arrow& a = arrows[i];
            if (!(a.flags & F_ALIVE)) continue;
            Rect ar = arrowRect(a);
            grow(r, ar);
            float m = 2 * (headLength(a.width) + a.width);  // arrowRect margin, both sides
            ext = std::max(ext, std::max(ar.x1 - ar.x0, ar.y1 - ar.y0) - m);
        }
        arrowChunks[c] = r;
        arrowChunkExt[c] = ext;
        arrowChunkFlag[c] = 0;
    }
    arrowChunkDirty.clear();
}

void Doc::killBox(uint32_t i) {
    Box& b = boxes[i];
    if (!(b.flags & F_ALIVE)) return;
    if (b.flags & F_SELECTED) nSelBoxes--, selVersion++;
    b.flags &= ~(F_ALIVE | F_SELECTED);
    nBoxes--;
    touchBox(i, T_ALL);
}

void Doc::killArrow(uint32_t i) {
    Arrow& a = arrows[i];
    if (!(a.flags & F_ALIVE)) return;
    if (a.flags & F_SELECTED) nSelArrows--, selVersion++;
    a.flags &= ~(F_ALIVE | F_SELECTED);
    nArrows--;
    touchArrow(i, T_ALL);
}

// ---------------------------------------------------------------- selection

void Doc::refreshSel() {
    if (selCacheVer == selVersion) return;
    selBoxCache.clear();
    selArrowCache.clear();
    if (nSelBoxes)
        for (uint32_t i = 0; i < boxes.size(); i++)
            if (boxes[i].flags & F_SELECTED) selBoxCache.push_back(i);
    if (nSelArrows)
        for (uint32_t i = 0; i < arrows.size(); i++)
            if (arrows[i].flags & F_SELECTED) selArrowCache.push_back(i);
    selCacheVer = selVersion;
}

const std::vector<uint32_t>& Doc::selBoxes() { refreshSel(); return selBoxCache; }
const std::vector<uint32_t>& Doc::selArrows() { refreshSel(); return selArrowCache; }

void Doc::setSelBox(uint32_t i, bool on) {
    Box& b = boxes[i];
    if (!(b.flags & F_ALIVE) || bool(b.flags & F_SELECTED) == on) return;
    bool cacheOk = selCacheVer == selVersion;
    b.flags ^= F_SELECTED;
    touchBox(i, T_GPU);
    selVersion++;
    if (on) {
        nSelBoxes++;
        if (cacheOk) selBoxCache.push_back(i), selCacheVer = selVersion;
    } else {
        nSelBoxes--;
        if (cacheOk && selBoxCache.size() <= 4096)
            selBoxCache.erase(std::find(selBoxCache.begin(), selBoxCache.end(), i)), selCacheVer = selVersion;
    }
}

void Doc::setSelArrow(uint32_t i, bool on) {
    Arrow& a = arrows[i];
    if (!(a.flags & F_ALIVE) || bool(a.flags & F_SELECTED) == on) return;
    bool cacheOk = selCacheVer == selVersion;
    a.flags ^= F_SELECTED;
    touchArrow(i, T_GPU);
    selVersion++;
    if (on) {
        nSelArrows++;
        if (cacheOk) selArrowCache.push_back(i), selCacheVer = selVersion;
    } else {
        nSelArrows--;
        if (cacheOk && selArrowCache.size() <= 4096)
            selArrowCache.erase(std::find(selArrowCache.begin(), selArrowCache.end(), i)), selCacheVer = selVersion;
    }
}

void Doc::selectWithGroup(bool isArrow, uint32_t i, bool on) {
    uint32_t g = isArrow ? arrowGroup[i] : boxGroup[i];
    if (!g) {
        isArrow ? setSelArrow(i, on) : setSelBox(i, on);
        return;
    }
    for (uint32_t k = 0; k < boxes.size(); k++)
        if (boxGroup[k] == g) setSelBox(k, on);
    for (uint32_t k = 0; k < arrows.size(); k++)
        if (arrowGroup[k] == g) setSelArrow(k, on);
}

void Doc::expandGroups() {
    refreshSel();
    std::vector<uint8_t> mark;
    auto add = [&](uint32_t g) {
        if (!g) return;
        if (mark.size() <= g) mark.resize(g + 1, 0);
        mark[g] = 1;
    };
    for (uint32_t i : selBoxCache) add(boxGroup[i]);
    for (uint32_t i : selArrowCache) add(arrowGroup[i]);
    if (mark.empty()) return;
    auto in = [&](uint32_t g) { return g && g < mark.size() && mark[g]; };
    for (uint32_t k = 0; k < boxes.size(); k++)
        if (in(boxGroup[k])) setSelBox(k, true);
    for (uint32_t k = 0; k < arrows.size(); k++)
        if (in(arrowGroup[k])) setSelArrow(k, true);
}

void Doc::clearSelection() {
    if (!nSelBoxes && !nSelArrows) return;
    refreshSel();
    for (uint32_t i : selBoxCache) boxes[i].flags &= ~F_SELECTED, touchBox(i, T_GPU);
    for (uint32_t i : selArrowCache) arrows[i].flags &= ~F_SELECTED, touchArrow(i, T_GPU);
    selBoxCache.clear();
    selArrowCache.clear();
    nSelBoxes = nSelArrows = 0;
    selVersion++;
    selCacheVer = selVersion;
}

void Doc::selectAll() {
    selBoxCache.clear();
    selArrowCache.clear();
    for (uint32_t i = 0; i < boxes.size(); i++) {
        if (!(boxes[i].flags & F_ALIVE)) continue;
        if (!(boxes[i].flags & F_SELECTED)) boxes[i].flags |= F_SELECTED, touchBox(i, T_GPU);
        selBoxCache.push_back(i);
    }
    for (uint32_t i = 0; i < arrows.size(); i++) {
        if (!(arrows[i].flags & F_ALIVE)) continue;
        if (!(arrows[i].flags & F_SELECTED)) arrows[i].flags |= F_SELECTED, touchArrow(i, T_GPU);
        selArrowCache.push_back(i);
    }
    nSelBoxes = selBoxCache.size();
    nSelArrows = selArrowCache.size();
    selVersion++;
    selCacheVer = selVersion;
}

// ---------------------------------------------------------------- arrow geometry

void Doc::anchorPoint(const Box& b, uint32_t anchor, float& x, float& y) {
    float u, v;
    unpackAnchor(anchor, u, v);
    x = b.x + u * b.w;
    y = b.y + v * b.h;
}

uint32_t Doc::nearestAnchor(const Box& b, float x, float y) {
    int best = 0;
    float bd = FLT_MAX;
    for (int s = 0; s < 4; s++) {
        float dx = b.x + SIDE_U[s] * b.w - x, dy = b.y + SIDE_V[s] * b.h - y;
        if (dx * dx + dy * dy < bd) bd = dx * dx + dy * dy, best = s;
    }
    return packAnchor(SIDE_U[best], SIDE_V[best]);
}

void Doc::finishArrow(Arrow& a) {
    // A line end with an arrowhead stops 0.7 head lengths before the tip (bisection; distance grows away from it).
    float L2 = headLength(a.width) * 0.7f;
    L2 *= L2;
    auto d2 = [&](float t, float x, float y) {
        V2 p = bez(a, t);
        return (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y);
    };
    float t0 = 0, t1 = 1;
    if (a.flags & F_HEAD1) {
        float lo = 0, hi = 1;
        if (d2(0, a.p1x, a.p1y) <= L2) lo = 0;
        else
            for (int k = 0; k < 18; k++) {
                float m = 0.5f * (lo + hi);
                (d2(m, a.p1x, a.p1y) > L2 ? lo : hi) = m;
            }
        t1 = lo;
    }
    if (a.flags & F_HEAD0) {
        float lo = 0, hi = 1;
        if (d2(1, a.p0x, a.p0y) <= L2) hi = 1;
        else
            for (int k = 0; k < 18; k++) {
                float m = 0.5f * (lo + hi);
                (d2(m, a.p0x, a.p0y) > L2 ? hi : lo) = m;
            }
        t0 = hi;
    }
    if (t0 > t1) t0 = t1 = 0.5f * (t0 + t1);  // shorter than its heads
    auto q = [](float t) { return uint32_t(std::lround(std::clamp(t, 0.f, 1.f) * 65535.f)); };
    a.trim = q(t0) | q(t1) << 16;
}

namespace {

// Org-chart sides from ra to rb: any vertical gap means top/bottom; only side-by-side boxes connect left/right.
void prefSides(const Rect& ra, const Rect& rb, int& sa, int& sb) {
    float dx = (rb.x0 + rb.x1 - ra.x0 - ra.x1) * 0.5f, dy = (rb.y0 + rb.y1 - ra.y0 - ra.y1) * 0.5f;
    float gapY = std::max(rb.y0 - ra.y1, ra.y0 - rb.y1), gapX = std::max(rb.x0 - ra.x1, ra.x0 - rb.x1);
    bool vertical = gapY > 0 ? true : gapX > 0 ? false : std::fabs(dy) >= std::fabs(dx);
    sa = vertical ? (dy >= 0 ? 2 : 0) : (dx >= 0 ? 1 : 3);
    sb = (sa + 2) & 3;
}

// Handle of an end on side s: out along the side's normal, half the end-to-end distance that way (at least 20).
void sideHandle(float px, float py, float& cx, float& cy, int s, float ex, float ey, float bend = 1) {
    float k = bend * std::max(0.5f * std::fabs(ex * SIDE_NX[s] + ey * SIDE_NY[s]), 20.f);
    cx = px + SIDE_NX[s] * k, cy = py + SIDE_NY[s] * k;
}

}  // namespace

void Doc::routeArrow(Arrow& a, bool autoA0, bool autoA1, bool autoC0, bool autoC1) const {
    bool att0 = a.from >= 0, att1 = a.to >= 0;
    Rect ra = att0 ? boxRect(boxes[a.from]) : Rect{a.p0x, a.p0y, a.p0x, a.p0y};
    Rect rb = att1 ? boxRect(boxes[a.to]) : Rect{a.p1x, a.p1y, a.p1x, a.p1y};
    int sa, sb;
    prefSides(ra, rb, sa, sb);
    if (att0) {
        if (autoA0) a.fromAnchor = packAnchor(SIDE_U[sa], SIDE_V[sa]);
        else sa = anchorSide(a.fromAnchor);
        anchorPoint(boxes[a.from], a.fromAnchor, a.p0x, a.p0y);
    }
    if (att1) {
        if (autoA1) a.toAnchor = packAnchor(SIDE_U[sb], SIDE_V[sb]);
        else sb = anchorSide(a.toAnchor);
        anchorPoint(boxes[a.to], a.toAnchor, a.p1x, a.p1y);
    }
    float ex = a.p1x - a.p0x, ey = a.p1y - a.p0y;
    if (autoC0) sideHandle(a.p0x, a.p0y, a.c0x, a.c0y, sa, ex, ey);
    if (autoC1) sideHandle(a.p1x, a.p1y, a.c1x, a.c1y, sb, ex, ey);
    finishArrow(a);
}

Arrow Doc::makeArrow(int fromBox, float fx, float fy, int toBox, float tx, float ty) const {
    Arrow a{};
    a.p0x = fx, a.p0y = fy, a.p1x = tx, a.p1y = ty;
    a.color = def.lineColor;
    a.width = def.lineWidth;
    a.flags = F_ALIVE | def.heads;
    a.from = fromBox;
    a.to = toBox;
    routeArrow(a, true, true, true, true);
    return a;
}

void Doc::autoRoute(Arrow& a, float mdx, float mdy) {
    auto rectOf = [&](int32_t i) {
        Rect r = boxRect(boxes[i]);
        if (boxes[i].flags & F_MOVING) r.x0 += mdx, r.x1 += mdx, r.y0 += mdy, r.y1 += mdy;
        return r;
    };
    routeAround(a, rectOf(a.from), rectOf(a.to), mdx, mdy);
}

void Doc::routeAround(Arrow& a, const Rect& ra, const Rect& rb, float mdx, float mdy) {
    auto meets = [](const Rect& p, const Rect& q) { return !(p.x0 > q.x1 || p.x1 < q.x0 || p.y0 > q.y1 || p.y1 < q.y0); };
    auto make = [&](int sa, int sb, float bend) {
        Arrow c = a;
        c.fromAnchor = packAnchor(SIDE_U[sa], SIDE_V[sa]), c.toAnchor = packAnchor(SIDE_U[sb], SIDE_V[sb]);
        c.p0x = ra.x0 + SIDE_U[sa] * (ra.x1 - ra.x0), c.p0y = ra.y0 + SIDE_V[sa] * (ra.y1 - ra.y0);
        c.p1x = rb.x0 + SIDE_U[sb] * (rb.x1 - rb.x0), c.p1y = rb.y0 + SIDE_V[sb] * (rb.y1 - rb.y0);
        float ex = c.p1x - c.p0x, ey = c.p1y - c.p0y;
        sideHandle(c.p0x, c.p0y, c.c0x, c.c0y, sa, ex, ey, bend);
        sideHandle(c.p1x, c.p1y, c.c1x, c.c1y, sb, ex, ey, bend);
        return c;
    };
    int pa, pb;
    prefSides(ra, rb, pa, pb);
    std::vector<Arrow> cand{make(pa, pb, 1)};
    Rect area = arrowRect(cand[0]);
    for (int sa = 0; sa < 4; sa++)
        for (int sb = 0; sb < 4; sb++)
            for (float bend : {1.f, 2.f}) cand.push_back(make(sa, sb, bend)), grow(area, arrowRect(cand.back()));
    // obstacles: boxes in reach (moving ones where the drag shows them), not the ends and not boxes touching them
    // (containers, neighbors); the ends themselves only count inside
    const float M = 8;
    std::vector<Rect> obs{{ra.x0 + 2, ra.y0 + 2, ra.x1 - 2, ra.y1 - 2}, {rb.x0 + 2, rb.y0 + 2, rb.x1 - 2, rb.y1 - 2}};
    Rect from{area.x0 - mdx, area.y0 - mdy, area.x1 - mdx, area.y1 - mdy};  // stored place of moving boxes in reach
    refitChunks();
    for (size_t c = 0; c < boxChunks.size() && obs.size() < 2000; c++) {  // shortcut: 2000 boxes, plenty for a keyboard-built chart
        if (!meets(boxChunks[c], area) && !meets(boxChunks[c], from)) continue;
        for (size_t k = c << CHUNK_SHIFT, hi = std::min(boxes.size(), (c + 1) << CHUNK_SHIFT); k < hi; k++) {
            const Box& b = boxes[k];
            if (!(b.flags & F_ALIVE) || int32_t(k) == a.from || int32_t(k) == a.to) continue;
            Rect r = boxRect(b);
            if (b.flags & F_MOVING) r.x0 += mdx, r.x1 += mdx, r.y0 += mdy, r.y1 += mdy;
            if (!meets(r, area) || meets(r, ra) || meets(r, rb)) continue;
            obs.push_back({r.x0 - M, r.y0 - M, r.x1 + M, r.y1 + M});
        }
    }
    auto hits = [&](const Arrow& c) {
        int n = 0;
        for (int s = 1; s < 16; s++) {
            V2 p = bez(c, s / 16.f);
            for (const Rect& r : obs)
                if (p.x > r.x0 && p.x < r.x1 && p.y > r.y0 && p.y < r.y1) { n++; break; }
        }
        return n;
    };
    size_t best = 0;
    if (hits(cand[0])) {  // each sample inside a box costs about as much as 60 units of length
        float bestScore = INFINITY;
        for (size_t i = 0; i < cand.size(); i++) {
            const Arrow& c = cand[i];
            float len = 0;
            V2 q{c.p0x, c.p0y};
            for (int s = 1; s <= 16; s++) {
                V2 p = bez(c, s / 16.f);
                len += std::hypot(p.x - q.x, p.y - q.y), q = p;
            }
            float score = len + 60.f * float(hits(c)) + (i ? 40.f : 0.f);  // the org-chart sides win ties
            if (score < bestScore) bestScore = score, best = i;
        }
    }
    const Arrow& c = cand[best];
    a.fromAnchor = c.fromAnchor, a.toAnchor = c.toAnchor;
    a.p0x = c.p0x, a.p0y = c.p0y, a.c0x = c.c0x, a.c0y = c.c0y, a.c1x = c.c1x, a.c1y = c.c1y, a.p1x = c.p1x, a.p1y = c.p1y;
    finishArrow(a);
}

void Doc::reattach(Arrow& a) {
    auto fix = [&](int32_t& box, uint32_t anchor, float& px, float& py, float& cx, float& cy) {
        if (box < 0) return;
        if (size_t(box) >= boxes.size() || !(boxes[box].flags & F_ALIVE)) {
            box = -1;
            return;
        }
        float x, y;
        anchorPoint(boxes[box], anchor, x, y);
        cx += x - px, cy += y - py;
        px = x, py = y;
    };
    fix(a.from, a.fromAnchor, a.p0x, a.p0y, a.c0x, a.c0y);
    fix(a.to, a.toAnchor, a.p1x, a.p1y, a.c1x, a.c1y);
    if ((a.flags & F_AUTO) && a.from >= 0 && a.to >= 0) return autoRoute(a);
    finishArrow(a);
}

int Doc::overlapNeighbor(uint32_t i, int dir, bool skipSelected) {
    refitChunks();
    Rect r = boxRect(boxes[i]);
    auto meets = [&](const Rect& c) { return !(c.x0 > r.x1 || c.x1 < r.x0 || c.y0 > r.y1 || c.y1 < r.y0); };
    auto hit = [&](size_t k) {
        const Box& b = boxes[k];
        return (b.flags & F_ALIVE) && !(skipSelected && (b.flags & F_SELECTED)) && meets(boxRect(b));
    };
    size_t ci = i >> CHUNK_SHIFT;
    if (dir > 0) {
        for (size_t c = ci; c < boxChunks.size(); c++) {
            if (!meets(boxChunks[c])) continue;
            for (size_t k = std::max(c << CHUNK_SHIFT, size_t(i) + 1), hi = std::min(boxes.size(), (c + 1) << CHUNK_SHIFT); k < hi; k++)
                if (hit(k)) return int(k);
        }
    } else {
        for (size_t c = ci + 1; c-- > 0;) {
            if (!meets(boxChunks[c])) continue;
            for (size_t k = std::min(size_t(i), (c + 1) << CHUNK_SHIFT); k-- > (c << CHUNK_SHIFT);)
                if (hit(k)) return int(k);
        }
    }
    return -1;
}

bool Doc::anyBoxIn(const Rect& r) {
    refitChunks();
    for (size_t c = 0; c < boxChunks.size(); c++) {
        const Rect& cr = boxChunks[c];
        if (cr.x0 > r.x1 || cr.x1 < r.x0 || cr.y0 > r.y1 || cr.y1 < r.y0) continue;
        for (size_t k = c << CHUNK_SHIFT, hi = std::min(boxes.size(), (c + 1) << CHUNK_SHIFT); k < hi; k++) {
            const Box& b = boxes[k];
            if ((b.flags & F_ALIVE) && !(b.x > r.x1 || b.x + b.w < r.x0 || b.y > r.y1 || b.y + b.h < r.y0)) return true;
        }
    }
    return false;
}

int Doc::nearestBoxToward(uint32_t from, int dx, int dy, int exclude) {
    const Box& f = boxes[from];
    float cx = f.x + f.w * 0.5f, cy = f.y + f.h * 0.5f, ul = std::hypot(float(dx), float(dy));
    if (ul == 0) return -1;
    float ux = float(dx) / ul, uy = float(dy) / ul;
    float cosMin = dx && dy ? 0.82f : 0.64f;  // cone half angle: 35 degrees for diagonals, 50 straight
    int best = -1;
    float bestScore = INFINITY;
    for (uint32_t i = 0; i < boxes.size(); i++) {
        const Box& b = boxes[i];
        if (i == from || int(i) == exclude || !(b.flags & F_ALIVE)) continue;
        float vx = b.x + b.w * 0.5f - cx, vy = b.y + b.h * 0.5f - cy, L = std::hypot(vx, vy);
        if (L < 1e-3f) continue;
        float cs = (vx * ux + vy * uy) / L;
        if (cs < cosMin) continue;
        float score = L * (1 + 2 * (1 - cs));  // nearer and straighter ahead wins
        if (score < bestScore) bestScore = score, best = int(i);
    }
    return best;
}

void Doc::swapBoxes(uint32_t i, uint32_t j) {
    saveBox(i), saveBox(j);
    std::vector<uint32_t> att, aj;
    arrowsAttachedTo(i, att), arrowsAttachedTo(j, aj);
    att.insert(att.end(), aj.begin(), aj.end());
    std::sort(att.begin(), att.end());
    att.erase(std::unique(att.begin(), att.end()), att.end());
    bool si = boxes[i].flags & F_SELECTED, sj = boxes[j].flags & F_SELECTED;
    setSelBox(i, false), setSelBox(j, false);
    std::swap(boxes[i], boxes[j]), std::swap(texts[i], texts[j]), std::swap(boxGroup[i], boxGroup[j]);
    for (uint32_t k : att) {
        saveArrow(k);
        auto sw = [&](int32_t& b) { b = b == int32_t(i) ? int32_t(j) : b == int32_t(j) ? int32_t(i) : b; };
        sw(arrows[k].from), sw(arrows[k].to);
        touchArrow(k, T_GPU);
    }
    touchBox(i, T_ALL), touchBox(j, T_ALL);
    setSelBox(j, si), setSelBox(i, sj);
}

void Doc::setBoxRect(uint32_t i, float x, float y, float w, float h, const std::vector<uint32_t>& attached) {
    Box& b = boxes[i];
    b.x = x, b.y = y, b.w = w, b.h = h;
    touchBox(i, T_ALL);
    for (uint32_t j : attached) reattach(arrows[j]), touchArrow(j, T_GPU | T_BOUNDS);
}

void Doc::arrowsAttachedTo(uint32_t box, std::vector<uint32_t>& out) {
    out.clear();
    forArrowsIn(boxRect(boxes[box]), [&](uint32_t j) {
        if (arrows[j].from == int32_t(box) || arrows[j].to == int32_t(box)) out.push_back(j);
    });
}

// ---------------------------------------------------------------- edits

void Doc::beginMove(MoveSet& ms, const char* tag, bool coalesce) {
    ms.boxes.clear();
    ms.arrows.clear();
    refreshSel();
    beginUndo(tag, coalesce);
    Rect moved = EMPTY;
    for (uint32_t i : selBoxCache) {
        Box& b = boxes[i];
        if (b.flags & F_LOCKED) continue;
        saveBox(i);
        b.flags |= F_MOVING;
        touchBox(i, T_GPU);
        ms.boxes.push_back(i);
        grow(moved, boxRect(b));
    }
    auto consider = [&](uint32_t j) {
        Arrow& a = arrows[j];
        if (a.flags & (F_MOVE_P0 | F_MOVE_P1)) return;
        bool freeMoves = (a.flags & F_SELECTED) && !(a.flags & F_LOCKED);
        uint32_t bits = 0;
        if (a.from >= 0 ? (boxes[a.from].flags & F_MOVING) != 0 : freeMoves) bits |= F_MOVE_P0;
        if (a.to >= 0 ? (boxes[a.to].flags & F_MOVING) != 0 : freeMoves) bits |= F_MOVE_P1;
        if (!bits) return;
        saveArrow(j);
        a.flags |= bits;
        touchArrow(j, T_GPU);
        ms.arrows.push_back(j);
    };
    for (uint32_t j : selArrowCache) consider(j);
    // attached ends sit on their box border, so arrows following a moved box overlap the moved area
    if (!ms.boxes.empty()) forArrowsIn(moved, consider);
}

void Doc::endMove(MoveSet& ms, float dx, float dy) {
    bool moved = dx != 0 || dy != 0;
    int what = moved ? T_GPU | T_BOUNDS : T_GPU;
    for (uint32_t i : ms.boxes) {
        Box& b = boxes[i];
        b.x += dx, b.y += dy;
        b.flags &= ~F_MOVING;
        touchBox(i, what);
    }
    for (uint32_t j : ms.arrows) {
        Arrow& a = arrows[j];
        if ((a.flags & F_MOVE_P0) && a.from < 0) a.p0x += dx, a.p0y += dy, a.c0x += dx, a.c0y += dy;
        if ((a.flags & F_MOVE_P1) && a.to < 0) a.p1x += dx, a.p1y += dy, a.c1x += dx, a.c1y += dy;
        a.flags &= ~(F_MOVE_P0 | F_MOVE_P1);
        if (moved) reattach(a);
        touchArrow(j, what);
    }
    if (moved) endUndo();
    else discardUndo();
    ms.boxes.clear();
    ms.arrows.clear();
}

void Doc::translate(const std::vector<uint32_t>& bs, const std::vector<uint32_t>& as, float dx, float dy) {
    for (uint32_t i : bs) boxes[i].x += dx, boxes[i].y += dy, touchBox(i, T_GPU | T_BOUNDS);
    for (uint32_t j : as) {
        Arrow& a = arrows[j];
        if (a.from < 0) a.p0x += dx, a.p0y += dy, a.c0x += dx, a.c0y += dy;
        if (a.to < 0) a.p1x += dx, a.p1y += dy, a.c1x += dx, a.c1y += dy;
        reattach(a);
        touchArrow(j, T_GPU | T_BOUNDS);
    }
}

void Doc::deleteSelected() {
    refreshSel();
    std::vector<uint32_t> bl = selBoxCache, al = selArrowCache;
    if (bl.empty() && al.empty()) return;
    beginUndo("delete");
    std::vector<uint8_t> dead;
    Rect area = EMPTY;
    for (uint32_t i : bl) {
        if (boxes[i].flags & F_LOCKED) continue;
        if (dead.empty()) dead.resize(boxes.size(), 0);
        saveBox(i);
        grow(area, boxRect(boxes[i]));
        killBox(i);
        dead[i] = 1;
    }
    for (uint32_t j : al)
        if (!(arrows[j].flags & F_LOCKED)) saveArrow(j), killArrow(j);
    // arrows attached to deleted boxes stay, detached where they were
    if (!dead.empty())
        forArrowsIn(area, [&](uint32_t j) {
            Arrow& a = arrows[j];
            bool f = a.from >= 0 && dead[a.from], t = a.to >= 0 && dead[a.to];
            if (!f && !t) return;
            saveArrow(j);
            if (f) a.from = -1;
            if (t) a.to = -1;
            touchArrow(j, T_GPU | T_BOUNDS);
        });
    endUndo();
}

void Doc::groupSelected() {
    refreshSel();
    if (nSelBoxes + nSelArrows < 2) return;
    beginUndo("group");
    uint32_t g = nextGroup++;
    for (uint32_t i : selBoxCache) saveBox(i), boxGroup[i] = g;
    for (uint32_t j : selArrowCache) saveArrow(j), arrowGroup[j] = g;
    dashChainsDirty = true;  // chains are found by group
    endUndo();
}

void Doc::ungroupSelected() {
    refreshSel();
    beginUndo("ungroup");
    for (uint32_t i : selBoxCache)
        if (boxGroup[i]) saveBox(i), boxGroup[i] = 0;
    for (uint32_t j : selArrowCache)
        if (arrowGroup[j]) saveArrow(j), arrowGroup[j] = 0;
    dashChainsDirty = true;
    endUndo();
}

void Doc::placeBoxes(const std::vector<uint32_t>& bs, const std::vector<Rect>& rs) {
    std::vector<uint8_t> moved(boxes.size(), 0);
    for (size_t k = 0; k < bs.size(); k++) {
        uint32_t i = bs[k];
        saveBox(i);
        Box& b = boxes[i];
        b.x = rs[k].x0, b.y = rs[k].y0, b.w = std::max(rs[k].x1 - rs[k].x0, 1.f), b.h = std::max(rs[k].y1 - rs[k].y0, 1.f);
        touchBox(i, T_ALL);
        moved[i] = 1;
    }
    for (uint32_t j = 0; j < arrows.size(); j++) {  // attached ends follow their boxes
        Arrow& a = arrows[j];
        if (!(a.flags & F_ALIVE) || !((a.from >= 0 && moved[a.from]) || (a.to >= 0 && moved[a.to]))) continue;
        saveArrow(j);
        reattach(a);
        touchArrow(j, T_GPU | T_BOUNDS);
    }
}

void Doc::copySelected(Clip& c) {
    refreshSel();
    c = Clip();
    std::vector<uint32_t> bs = selBoxCache, as = selArrowCache;
    std::sort(bs.begin(), bs.end());  // index order is drawing order
    std::sort(as.begin(), as.end());
    std::vector<int32_t> map(bs.empty() ? 0 : boxes.size(), -1);  // doc box index -> clip index
    c.boxes.reserve(bs.size()), c.texts.reserve(bs.size()), c.boxGroup.reserve(bs.size());
    c.arrows.reserve(as.size()), c.arrowGroup.reserve(as.size());
    std::vector<uint32_t> smap;  // doc style -> clip style, filled when the first styled box comes by
    for (uint32_t i : bs) {
        map[i] = int32_t(c.boxes.size());
        c.boxes.push_back(boxes[i]);
        uint32_t& f = c.boxes.back().flags;
        f &= ~F_TRANSIENT;
        if (uint32_t si = boxStyle(f)) {
            if (smap.empty()) smap.assign(styles.size(), 0);
            if (si >= styles.size()) si = 0;
            else if (!smap[si]) smap[si] = uint32_t(c.styles.size()), c.styles.push_back(styles[si]);
            f = (f & ~STYLE_MASK) | (si ? smap[si] : 0u) << STYLE_SHIFT;
        }
        c.texts.push_back(texts[i]);
        c.boxGroup.push_back(boxGroup[i]);
    }
    for (uint32_t j : as) {
        Arrow a = arrows[j];
        a.flags &= ~F_TRANSIENT;
        a.from = a.from >= 0 && !map.empty() ? map[a.from] : -1;
        a.to = a.to >= 0 && !map.empty() ? map[a.to] : -1;
        c.arrows.push_back(a);
        c.arrowGroup.push_back(arrowGroup[j]);
    }
}

template <class T> static void reserveMore(std::vector<T>& v, size_t n) {
    if (v.size() + n > v.capacity()) v.reserve(std::max(v.size() + n, v.capacity() * 2));  // keeps doubling cheap
}

void Doc::paste(const Clip& c, float dx, float dy, std::vector<uint32_t>& nb, std::vector<uint32_t>& na) {
    std::unordered_map<uint32_t, uint32_t> groups;  // clip group -> new group
    auto mapGroup = [&](uint32_t g) -> uint32_t {
        if (!g) return 0;
        auto [it, fresh] = groups.try_emplace(g, 0);
        if (fresh) it->second = nextGroup++;
        return it->second;
    };
    reserveMore(boxes, c.boxes.size()), reserveMore(texts, c.boxes.size());
    reserveMore(boxGroup, c.boxes.size()), reserveMore(boxStamp, c.boxes.size());
    reserveMore(arrows, c.arrows.size()), reserveMore(arrowGroup, c.arrows.size()), reserveMore(arrowStamp, c.arrows.size());
    reserveMore(nb, c.boxes.size()), reserveMore(na, c.arrows.size());
    uint32_t base = uint32_t(boxes.size());
    std::vector<uint32_t> smap(c.styles.size(), UINT32_MAX);  // clip style -> this document's style
    for (size_t k = 0; k < c.boxes.size(); k++) {
        Box b = c.boxes[k];
        b.x += dx, b.y += dy;
        if (uint32_t si = boxStyle(b.flags)) {
            if (si >= smap.size()) si = 0;
            else if (smap[si] == UINT32_MAX) smap[si] = styleId(c.styles[si]);
            b.flags = (b.flags & ~STYLE_MASK) | (si ? smap[si] : 0u) << STYLE_SHIFT;
        }
        nb.push_back(addBox(b, c.texts[k], mapGroup(c.boxGroup[k])));
    }
    for (size_t k = 0; k < c.arrows.size(); k++) {
        Arrow a = c.arrows[k];
        a.p0x += dx, a.p0y += dy, a.c0x += dx, a.c0y += dy, a.c1x += dx, a.c1y += dy, a.p1x += dx, a.p1y += dy;
        if (a.from >= 0) a.from = int32_t(base + uint32_t(a.from));
        if (a.to >= 0) a.to = int32_t(base + uint32_t(a.to));
        na.push_back(addArrow(a, mapGroup(c.arrowGroup[k])));
    }
}

void Doc::lockSelected(bool lock) {
    refreshSel();
    beginUndo(lock ? "lock" : "unlock");
    for (uint32_t i : selBoxCache)
        if (bool(boxes[i].flags & F_LOCKED) != lock) saveBox(i), boxes[i].flags ^= F_LOCKED, touchBox(i, T_GPU);
    for (uint32_t j : selArrowCache)
        if (bool(arrows[j].flags & F_LOCKED) != lock) saveArrow(j), arrows[j].flags ^= F_LOCKED, touchArrow(j, T_GPU);
    endUndo();
}

// ---------------------------------------------------------------- picking

int Doc::pickBox(float x, float y) {
    refitChunks();
    for (size_t c = boxChunks.size(); c-- > 0;) {
        if (!inside(boxChunks[c], x, y)) continue;
        size_t lo = c << CHUNK_SHIFT, hi = std::min(boxes.size(), lo + CHUNK);
        for (size_t i = hi; i-- > lo;) {
            const Box& b = boxes[i];
            if ((b.flags & F_ALIVE) && x >= b.x && x <= b.x + b.w && y >= b.y && y <= b.y + b.h) return int(i);
        }
    }
    return -1;
}

int Doc::pickArrow(float x, float y, float tol) {
    refitChunks();
    for (size_t c = arrowChunks.size(); c-- > 0;) {
        const Rect& r = arrowChunks[c];
        if (x < r.x0 - tol || x > r.x1 + tol || y < r.y0 - tol || y > r.y1 + tol) continue;
        size_t lo = c << CHUNK_SHIFT, hi = std::min(arrows.size(), lo + CHUNK);
        for (size_t j = hi; j-- > lo;) {
            const Arrow& a = arrows[j];
            if (!(a.flags & F_ALIVE)) continue;
            float t = tol + a.width * 0.5f;
            if (x < std::min({a.p0x, a.c0x, a.c1x, a.p1x}) - t || x > std::max({a.p0x, a.c0x, a.c1x, a.p1x}) + t ||
                y < std::min({a.p0y, a.c0y, a.c1y, a.p1y}) - t || y > std::max({a.p0y, a.c0y, a.c1y, a.p1y}) + t)
                continue;
            float best = FLT_MAX;
            V2 prev{a.p0x, a.p0y};
            for (int k = 1; k <= 32; k++) {
                V2 p = bez(a, k / 32.f);
                best = std::min(best, segDist2(x, y, prev, p));
                prev = p;
            }
            if (best <= t * t) return int(j);
        }
    }
    return -1;
}

void Doc::collectInRect(const Rect& r, std::vector<uint32_t>& bs, std::vector<uint32_t>& as) {
    refitChunks();
    for (size_t c = 0; c < boxChunks.size(); c++) {
        if (!overlaps(boxChunks[c], r)) continue;
        size_t lo = c << CHUNK_SHIFT, hi = std::min(boxes.size(), lo + CHUNK);
        for (size_t i = lo; i < hi; i++) {
            const Box& b = boxes[i];
            if ((b.flags & F_ALIVE) && b.x >= r.x0 && b.y >= r.y0 && b.x + b.w <= r.x1 && b.y + b.h <= r.y1)
                bs.push_back(uint32_t(i));
        }
    }
    for (size_t c = 0; c < arrowChunks.size(); c++) {
        if (!overlaps(arrowChunks[c], r)) continue;
        size_t lo = c << CHUNK_SHIFT, hi = std::min(arrows.size(), lo + CHUNK);
        for (size_t j = lo; j < hi; j++) {
            const Arrow& a = arrows[j];
            if (!(a.flags & F_ALIVE)) continue;
            bool all = true;
            for (int k = 0; k <= 8 && all; k++) {
                V2 p = bez(a, k / 8.f);
                all = inside(r, p.x, p.y);
            }
            if (all) as.push_back(uint32_t(j));
        }
    }
}

Rect Doc::bounds() {
    refitChunks();
    Rect r = EMPTY;
    for (const Rect& c : boxChunks)
        if (c.x0 <= c.x1) grow(r, c);
    for (const Rect& c : arrowChunks)
        if (c.x0 <= c.x1) grow(r, c);
    return r;
}

// ---------------------------------------------------------------- undo

void Doc::beginUndo(const char* tag, bool coalesce) {
    if (undoOpen) endUndo();  // never nest
    if (coalesce && redoStack.empty() && !undoStack.empty() && undoStack.back().tag == tag &&
        now() - undoStack.back().time < 1.0) {
        undoOpen = undoReopened = true;  // e.g. dragging a color picker: one undo step
        return;
    }
    UndoEntry e;
    e.tag = tag;
    e.stamp = ++stampCounter;
    e.boxBase = e.boxRec = uint32_t(boxes.size());
    e.arrowBase = e.arrowRec = uint32_t(arrows.size());
    undoStack.push_back(std::move(e));
    undoOpen = true;
    undoReopened = false;
}

void Doc::saveBox(uint32_t i) {
    if (!undoOpen) return;
    UndoEntry& e = undoStack.back();
    if (i >= e.boxBase || boxStamp[i] == e.stamp) return;
    boxStamp[i] = e.stamp;
    Box b = boxes[i];
    b.flags &= ~F_TRANSIENT;
    e.boxes.push_back({i, b, boxGroup[i], texts[i]});
    size_t sz = sizeof(BoxRec) + texts[i].size();
    e.bytes += sz, undoBytes += sz;
}

void Doc::saveArrow(uint32_t i) {
    if (!undoOpen) return;
    UndoEntry& e = undoStack.back();
    if (i >= e.arrowBase || arrowStamp[i] == e.stamp) return;
    arrowStamp[i] = e.stamp;
    Arrow a = arrows[i];
    a.flags &= ~F_TRANSIENT;
    e.arrows.push_back({i, a, arrowGroup[i]});
    e.bytes += sizeof(ArrowRec), undoBytes += sizeof(ArrowRec);
}

bool Doc::endUndo() {
    if (!undoOpen) return false;
    undoOpen = false;
    UndoEntry& e = undoStack.back();
    // objects created by this entry did not exist before it: record them as dead
    for (uint32_t i = e.boxRec; i < boxes.size(); i++) {
        Box b = boxes[i];
        b.flags &= ~(F_TRANSIENT | F_ALIVE);
        e.boxes.push_back({i, b, boxGroup[i], {}});
        e.bytes += sizeof(BoxRec), undoBytes += sizeof(BoxRec);
    }
    for (uint32_t i = e.arrowRec; i < arrows.size(); i++) {
        Arrow a = arrows[i];
        a.flags &= ~(F_TRANSIENT | F_ALIVE);
        e.arrows.push_back({i, a, arrowGroup[i]});
        e.bytes += sizeof(ArrowRec), undoBytes += sizeof(ArrowRec);
    }
    e.boxRec = uint32_t(boxes.size());
    e.arrowRec = uint32_t(arrows.size());
    e.time = now();
    if (e.boxes.empty() && e.arrows.empty()) {
        undoStack.pop_back();
        return false;
    }
    for (UndoEntry& r : redoStack) undoBytes -= r.bytes;
    redoStack.clear();
    modified = true;
    editVersion++;
    trimUndo();
    return true;
}

void Doc::discardUndo() {
    if (!undoOpen) return;
    undoOpen = false;
    if (undoReopened) return;  // keep the earlier coalesced part
    undoBytes -= undoStack.back().bytes;
    undoStack.pop_back();
}

void Doc::trimUndo() {
    size_t drop = 0;
    while (undoBytes > UNDO_BUDGET && drop + 1 < undoStack.size()) undoBytes -= undoStack[drop++].bytes;
    if (drop) undoStack.erase(undoStack.begin(), undoStack.begin() + drop);
}

void Doc::applyEntry(UndoEntry& e, UndoEntry& inv) {
    for (BoxRec& r : e.boxes) {
        uint32_t i = r.i;
        Box cur = boxes[i];
        cur.flags &= ~F_TRANSIENT;
        inv.boxes.push_back({i, cur, boxGroup[i], texts[i]});
        inv.bytes += sizeof(BoxRec) + texts[i].size();
        bool was = boxes[i].flags & F_ALIVE, will = r.b.flags & F_ALIVE;
        if (was != will) will ? nBoxes++ : nBoxes--;
        boxes[i] = r.b;
        boxGroup[i] = r.group;
        texts[i] = std::move(r.text);
        touchBox(i, T_ALL);
    }
    for (ArrowRec& r : e.arrows) {
        uint32_t i = r.i;
        Arrow cur = arrows[i];
        cur.flags &= ~F_TRANSIENT;
        inv.arrows.push_back({i, cur, arrowGroup[i]});
        inv.bytes += sizeof(ArrowRec);
        bool was = arrows[i].flags & F_ALIVE, will = r.a.flags & F_ALIVE;
        if (was != will) will ? nArrows++ : nArrows--;
        arrows[i] = r.a;
        arrowGroup[i] = r.group;
        touchArrow(i, T_ALL);
    }
}

bool Doc::undo() {
    if (undoOpen) endUndo();
    if (undoStack.empty()) return false;
    clearSelection();
    UndoEntry e = std::move(undoStack.back());
    undoStack.pop_back();
    UndoEntry inv;
    inv.tag = e.tag;
    inv.stamp = ++stampCounter;
    applyEntry(e, inv);
    undoBytes += inv.bytes;
    undoBytes -= e.bytes;
    redoStack.push_back(std::move(inv));
    modified = true;
    editVersion++;
    return true;
}

bool Doc::redo() {
    if (undoOpen) endUndo();
    if (redoStack.empty()) return false;
    clearSelection();
    UndoEntry e = std::move(redoStack.back());
    redoStack.pop_back();
    UndoEntry inv;
    inv.tag = e.tag;
    inv.stamp = ++stampCounter;
    inv.boxBase = inv.boxRec = uint32_t(boxes.size());
    inv.arrowBase = inv.arrowRec = uint32_t(arrows.size());
    applyEntry(e, inv);  // inv.time stays 0, so a redone step never coalesces with a new edit
    undoBytes += inv.bytes;
    undoBytes -= e.bytes;
    undoStack.push_back(std::move(inv));
    modified = true;
    editVersion++;
    return true;
}

// ---------------------------------------------------------------- text format

namespace {

void putNum(std::string& o, float v) {
    char b[32];
    o.append(b, std::to_chars(b, b + sizeof b, v).ptr);
}
void putInt(std::string& o, uint64_t v) {
    char b[24];
    o.append(b, std::to_chars(b, b + sizeof b, v).ptr);
}
void putPair(std::string& o, const char* k, float x, float y) {
    o += ' ', o += k, o += '=';
    putNum(o, x);
    o += ',';
    putNum(o, y);
}
void putColor(std::string& o, const char* k, uint32_t c) {
    static const char* H = "0123456789abcdef";
    o += ' ', o += k, o += "=#";
    for (int i = 0, n = (c >> 24) == 255 ? 3 : 4; i < n; i++) {
        uint32_t byte = (c >> (8 * i)) & 255;
        o += H[byte >> 4], o += H[byte & 15];
    }
}
void putAnchor(std::string& o, const char* k, uint32_t a) {
    float u, v;
    unpackAnchor(a, u, v);
    float nu = std::round(u * 10000.f) / 10000.f, nv = std::round(v * 10000.f) / 10000.f;
    if (packAnchor(nu, nv) != a) nu = u, nv = v;  // short form only when it round-trips
    putPair(o, k, nu, nv);
}
void putText(std::string& o, const std::string& s, const char* key = "text") {
    o += ' ', o += key, o += "=\"";
    for (char ch : s) {
        switch (ch) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\t': o += "\\t"; break;
        case '\r': o += "\\r"; break;
        default: o += ch;
        }
    }
    o += '"';
}

struct Tok {
    std::string_view k, v;
    bool quoted;
};

bool isWs(char c) { return c == ' ' || c == '\t' || c == '\r'; }

// key=value pairs; values may be "quoted with \" escapes"
bool splitPairs(const char* p, const char* e, std::vector<Tok>& out) {
    out.clear();
    for (;;) {
        while (p < e && isWs(*p)) p++;
        if (p >= e) return true;
        const char* k = p;
        while (p < e && *p != '=' && !isWs(*p)) p++;
        if (p >= e || *p != '=') return false;
        std::string_view key(k, size_t(p - k));
        p++;
        if (p < e && *p == '"') {
            const char* v = ++p;
            while (p < e && *p != '"') p += (*p == '\\' && p + 1 < e) ? 2 : 1;
            if (p >= e) return false;
            out.push_back({key, std::string_view(v, size_t(p - v)), true});
            p++;
        } else {
            const char* v = p;
            while (p < e && !isWs(*p)) p++;
            out.push_back({key, std::string_view(v, size_t(p - v)), false});
        }
    }
}

std::string unescape(std::string_view s) {
    std::string r;
    r.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == '\\' && i + 1 < s.size()) {
            c = s[++i];
            c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
        }
        r += c;
    }
    return r;
}

bool num(std::string_view s, float& f) {
    float v;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size() || !std::isfinite(v) || std::fabs(v) > 1e9f) return false;
    f = v;
    return true;
}
bool num(std::string_view s, int64_t& out) {
    auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}
bool flag(std::string_view s, bool& b) {
    if (s == "1" || s == "true") return b = true, true;
    if (s == "0" || s == "false") return b = false, true;
    return false;
}
bool setBit(uint32_t& flags, uint32_t bit, std::string_view s) {
    bool on;
    if (!flag(s, on)) return false;
    flags = on ? flags | bit : flags & ~bit;
    return true;
}
bool pair(std::string_view s, float& a, float& b) {
    size_t c = s.find(',');
    return c != std::string_view::npos && num(s.substr(0, c), a) && num(s.substr(c + 1), b);
}
bool color(std::string_view s, uint32_t& out) {
    if (s.size() == 4 && s[0] == '#') {  // #rgb
        uint32_t v[3];
        for (int i = 0; i < 3; i++) {
            auto r = std::from_chars(s.data() + 1 + i, s.data() + 2 + i, v[i], 16);
            if (r.ec != std::errc() || r.ptr != s.data() + 2 + i) return false;
        }
        out = rgba(v[0] * 17, v[1] * 17, v[2] * 17);
        return true;
    }
    if ((s.size() != 7 && s.size() != 9) || s[0] != '#') return false;
    uint32_t v[4] = {0, 0, 0, 255};
    for (size_t i = 0; i < (s.size() - 1) / 2; i++) {
        const char* p = s.data() + 1 + 2 * i;
        auto r = std::from_chars(p, p + 2, v[i], 16);
        if (r.ec != std::errc() || r.ptr != p + 2) return false;
    }
    out = rgba(v[0], v[1], v[2], v[3]);
    return true;
}
// one of three names -> 2-bit field in flags
bool field(uint32_t& flags, uint32_t shift, std::string_view s, const char* const names[3]) {
    for (uint32_t k = 0; k < 3; k++)
        if (s == names[k]) return flags = (flags & ~(3u << shift)) | k << shift, true;
    return false;
}
const char* const ALIGN_NAMES[3] = {"center", "left", "right"};
const char* const VALIGN_NAMES[3] = {"middle", "top", "bottom"};
const char* const FIT_NAMES[3] = {"contain", "cover", "stretch"};

std::string serializeObjects(const std::vector<Box>& boxes, const std::vector<BoxStyle>& styles, const std::vector<std::string>& texts,
                             const std::vector<uint32_t>& boxGroup, const std::vector<Arrow>& arrows,
                             const std::vector<uint32_t>& arrowGroup, bool selectedOnly, size_t count, const std::string& font = {}) {
    std::string o;
    o.reserve(count * 80 + 64);
    o += "fastchart 1\n";
    if (!font.empty()) {  // bare when it can be, like the other keys
        bool bare = font.find_first_of(" \t\"\\#") == std::string::npos;
        if (bare) o += "doc font=" + font;
        else o += "doc", putText(o, font, "font");
        o += '\n';
    }
    std::vector<uint32_t> id(boxes.size(), 0);
    uint64_t next = 1;
    auto want = [&](uint32_t flags) { return (flags & F_ALIVE) && (!selectedOnly || (flags & F_SELECTED)); };
    for (uint32_t i = 0; i < boxes.size(); i++) {
        const Box& b = boxes[i];
        if (!want(b.flags)) continue;
        id[i] = uint32_t(next);
        o += "box id=";
        putInt(o, next++);
        o += " x=", putNum(o, b.x);
        o += " y=", putNum(o, b.y);
        o += " w=", putNum(o, b.w);
        o += " h=", putNum(o, b.h);
        if (b.fill != DEF_FILL) putColor(o, "fill", b.fill);
        if (b.textColor != DEF_TEXT) putColor(o, "color", b.textColor);
        if (b.fontSize != DEF_FONT) o += " size=", putNum(o, b.fontSize);
        if (b.flags & F_BOLD) o += " bold=1";
        if (uint32_t al = boxAlign(b.flags); al && al < 3) o += " align=", o += ALIGN_NAMES[al];
        if (uint32_t va = boxVAlign(b.flags); va && va < 3) o += " valign=", o += VALIGN_NAMES[va];
        if (uint32_t si = boxStyle(b.flags); si && si < styles.size()) {
            const BoxStyle& s = styles[si];
            if (s.radius != 0) o += " radius=", putNum(o, s.radius);
            if (s.hasBorder) putColor(o, "border", s.border);
            if (s.bw >= 0 && !(s.hasBorder && s.bw == 1)) o += " bw=", putNum(o, s.bw);
            if (s.pad != 6) o += " pad=", putNum(o, s.pad);
            if (s.lh != 0) o += " lh=", putNum(o, s.lh);
            if (s.noWrap) o += " wrap=0";
            if (!s.img.empty()) putText(o, s.img, "img");
            if (s.fit && s.fit < 3) o += " fit=", o += FIT_NAMES[s.fit];
        }
        if (b.flags & F_LOCKED) o += " lock=1";
        if (boxGroup[i]) o += " group=", putInt(o, boxGroup[i]);
        if (!texts[i].empty()) putText(o, texts[i]);
        o += '\n';
    }
    for (uint32_t j = 0; j < arrows.size(); j++) {
        const Arrow& a = arrows[j];
        if (!want(a.flags)) continue;
        o += "arrow id=";
        putInt(o, next++);
        if (a.from >= 0 && id[a.from]) o += " from=", putInt(o, id[a.from]), putAnchor(o, "fa", a.fromAnchor);
        else putPair(o, "p0", a.p0x, a.p0y);
        if (a.to >= 0 && id[a.to]) o += " to=", putInt(o, id[a.to]), putAnchor(o, "ta", a.toAnchor);
        else putPair(o, "p1", a.p1x, a.p1y);
        putPair(o, "c0", a.c0x, a.c0y);
        putPair(o, "c1", a.c1x, a.c1y);
        if (a.color != DEF_LINE) putColor(o, "color", a.color);
        if (a.width != DEF_WIDTH) o += " width=", putNum(o, a.width);
        uint32_t h = a.flags & (F_HEAD0 | F_HEAD1);
        if (h != F_HEAD1) o += " heads=", o += h == 0 ? "none" : h == F_HEAD0 ? "start" : "both";
        if (a.flags & F_LOCKED) o += " lock=1";
        if (a.flags & F_AUTO) o += " auto=1";
        if (uint32_t dash = arrowDash(a.flags); dash == DASH_DASHED || dash == DASH_DOTTED) o += " dash=", o += char('0' + dash);
        if (arrowGroup[j]) o += " group=", putInt(o, arrowGroup[j]);
        o += '\n';
    }
    return o;
}

}  // namespace

TextTag parseTag(const char* p, const char* e) {
    TextTag t;
    if (p + 1 < e && p[1] == '[') return t.kind = TextTag::Literal, t.len = 2, t;
    const char* q = static_cast<const char*>(memchr(p, ']', size_t(e - p)));
    if (!q || q - p > 24) return t;
    std::string_view s(p + 1, size_t(q - p - 1));
    static const std::pair<std::string_view, TextTag::Kind> K[] = {
        {"b", TextTag::Bold}, {"/b", TextTag::BoldEnd}, {"/color", TextTag::ColorEnd}, {"/c", TextTag::ColorEnd},
        {"/size", TextTag::SizeEnd}, {"/s", TextTag::SizeEnd}, {"left", TextTag::Left}, {"center", TextTag::Center},
        {"right", TextTag::Right}, {"i", TextTag::Italic}, {"/i", TextTag::ItalicEnd}, {"m", TextTag::Mono}, {"/m", TextTag::MonoEnd}};
    t.len = size_t(q - p + 1);
    for (auto& k : K)
        if (s == k.first) return t.kind = k.second, t;
    size_t eq = s.find('=');
    if (eq != std::string_view::npos) {
        std::string_view key = s.substr(0, eq), val = s.substr(eq + 1);
        if ((key == "color" || key == "c") && color(val, t.color)) return t.kind = TextTag::Color, t;
        float f;
        if ((key == "size" || key == "s") && num(val, f) && f >= 1 && f <= 2000) return t.kind = TextTag::Size, t.size = f, t;
    }
    return TextTag{};
}

float textMaxSize(const std::string& text, float base) {
    float m = base;
    const char *p = text.data(), *e = p + text.size();
    while ((p = static_cast<const char*>(memchr(p, '[', size_t(e - p))))) {
        TextTag t = parseTag(p, e);
        if (t.kind == TextTag::Size) m = std::max(m, t.size);
        p += t.len ? t.len : 1;
    }
    return m;
}

bool parseHexColor(std::string_view s, uint32_t& c) { return color(s, c); }
std::string hexOf(uint32_t c) {
    std::string o;
    putColor(o, "", c);
    return o.substr(2);  // putColor writes " =#..."
}

// Same tag semantics as layoutBox in render.cpp: bold, italic and mono count, color and size are stacks, alignment
// per line.
RichText RichText::parse(const std::string& m) {
    RichText r;
    r.align.assign(1, 0);
    int bold = 0, italic = 0, mono = 0;
    std::vector<uint32_t> colors;
    std::vector<float> sizes;
    auto cur = [&] { return RichStyle{colors.empty() ? 0u : colors.back(), sizes.empty() ? 0.f : sizes.back(), bold > 0, italic > 0, mono > 0}; };
    auto put = [&](char c) { r.text += c, r.style.push_back(cur()); };
    for (const char *p = m.data(), *e = p + m.size(); p < e;) {
        if (*p == '[') {
            TextTag t = parseTag(p, e);
            if (t.kind != TextTag::None) {
                p += t.len;
                switch (t.kind) {
                case TextTag::Literal: put('['); break;
                case TextTag::Bold: bold++; break;
                case TextTag::BoldEnd: bold = std::max(0, bold - 1); break;
                case TextTag::Italic: italic++; break;
                case TextTag::ItalicEnd: italic = std::max(0, italic - 1); break;
                case TextTag::Mono: mono++; break;
                case TextTag::MonoEnd: mono = std::max(0, mono - 1); break;
                case TextTag::Color: colors.push_back(t.color); break;
                case TextTag::ColorEnd: if (!colors.empty()) colors.pop_back(); break;
                case TextTag::Size: sizes.push_back(t.size); break;
                case TextTag::SizeEnd: if (!sizes.empty()) sizes.pop_back(); break;
                case TextTag::Left: r.align.back() = AL_LEFT + 1; break;
                case TextTag::Center: r.align.back() = AL_CENTER + 1; break;
                case TextTag::Right: r.align.back() = AL_RIGHT + 1; break;
                case TextTag::None: break;
                }
                continue;
            }
        }
        if (*p == '\r') { p++; continue; }
        if (*p == '\n') r.align.push_back(0);
        put(*p++);
    }
    return r;
}

std::string RichText::markup() const {
    static const char* AL[] = {"", "[center]", "[left]", "[right]"};
    std::string o;
    RichStyle on;  // what is open
    auto to = [&](const RichStyle& s) {
        if (s.bold != on.bold) o += s.bold ? "[b]" : "[/b]";
        if (s.italic != on.italic) o += s.italic ? "[i]" : "[/i]";
        if (s.mono != on.mono) o += s.mono ? "[m]" : "[/m]";
        if (s.color != on.color) {
            if (on.color) o += "[/color]";
            if (s.color) {
                std::string c;
                putColor(c, "", s.color);
                o += "[color" + c.substr(1) + "]";  // putColor writes " =#rrggbb"
            }
        }
        if (s.size != on.size) {
            if (on.size) o += "[/size]";
            if (s.size) {
                std::string n;
                putNum(n, s.size);
                o += "[size=" + n + "]";
            }
        }
        on = s;
    };
    size_t line = 0;
    o += AL[align.empty() ? 0 : align[0] & 3];
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '\n') {
            to(RichStyle{});
            o += '\n';
            line++;
            o += AL[line < align.size() ? align[line] & 3 : 0];
            continue;
        }
        to(style[i]);
        // escape a '[' only where it would read as a tag (a tag never contains '[', so tags around it cannot join)
        if (text[i] == '[' && parseTag(text.data() + i, text.data() + text.size()).kind != TextTag::None) o += '[';
        o += text[i];
    }
    to(RichStyle{});
    return o;
}

size_t RichText::lineOf(size_t pos) const {
    return size_t(std::count(text.begin(), text.begin() + long(std::min(pos, text.size())), '\n'));
}

void RichText::insert(size_t pos, const std::string& s, RichStyle st) {
    pos = std::min(pos, text.size());
    size_t l = lineOf(pos), nl = size_t(std::count(s.begin(), s.end(), '\n'));
    if (align.size() <= l) align.resize(l + 1, 0);
    align.insert(align.begin() + long(l) + 1, nl, align[l]);
    text.insert(pos, s);
    style.insert(style.begin() + long(pos), s.size(), st);
}

void RichText::erase(size_t a, size_t b) {
    b = std::min(b, text.size()), a = std::min(a, b);
    size_t l = lineOf(a), nl = size_t(std::count(text.begin() + long(a), text.begin() + long(b), '\n'));
    if (nl && l + 1 < align.size()) align.erase(align.begin() + long(l) + 1, align.begin() + long(std::min(align.size(), l + 1 + nl)));
    text.erase(a, b - a);
    style.erase(style.begin() + long(a), style.begin() + long(b));
}

std::string Doc::serialize(bool selectedOnly) {
    return serializeObjects(boxes, styles, texts, boxGroup, arrows, arrowGroup, selectedOnly,
                            selectedOnly ? nSelBoxes + nSelArrows : nBoxes + nArrows, selectedOnly ? std::string() : font);
}

std::string Clip::serialize() const { return serializeObjects(boxes, styles, texts, boxGroup, arrows, arrowGroup, false, size()); }

ParseStats Doc::parse(const char* s, size_t n, std::vector<uint32_t>* newBoxes, std::vector<uint32_t>* newArrows,
                      std::vector<int64_t>* boxIds) {
    ParseStats st;
    struct PendingArrow {
        Arrow a;
        int64_t from = -1, to = -1;
        bool fa = false, ta = false, p0 = false, p1 = false, c0 = false, c1 = false;
        uint32_t group = 0;
        size_t line = 0;
    };
    std::vector<PendingArrow> pend;
    std::vector<std::pair<int64_t, uint32_t>> ids;  // file id -> box index
    std::unordered_map<int64_t, uint32_t> groups;   // file group -> new group
    auto mapGroup = [&](int64_t g) -> uint32_t {
        if (g <= 0) return 0;
        auto [it, fresh] = groups.try_emplace(g, 0);
        if (fresh) it->second = nextGroup++;
        return it->second;
    };
    auto bad = [&](size_t line) {
        st.bad++;
        if (!st.firstBad || line < st.firstBad) st.firstBad = line;
    };
    std::vector<Tok> toks;
    const char *p = s, *end = s + n;
    size_t line = 0;
    while (p < end) {
        const char* le = static_cast<const char*>(memchr(p, '\n', size_t(end - p)));
        if (!le) le = end;
        line++;
        const char* q = p;
        p = le + 1;
        while (q < le && isWs(*q)) q++;
        if (q >= le || *q == '#') continue;
        const char* w = q;
        while (q < le && !isWs(*q)) q++;
        std::string_view head(w, size_t(q - w));
        if (head == "fastchart") continue;
        if (head == "doc") {  // document properties: font=NAME
            bool ok = splitPairs(q, le, toks);
            for (const Tok& t : toks) {
                if (t.k == "font") st.hasFont = true, st.font = t.quoted ? unescape(t.v) : std::string(t.v);
                else ok = false;
            }
            if (!ok) bad(line);
            continue;
        }
        bool isBox = head == "box", isArrow = head == "arrow";
        if ((!isBox && !isArrow) || !splitPairs(q, le, toks)) {
            bad(line);
            continue;
        }
        bool ok = true;
        int64_t iv = 0;
        if (isBox) {
            Box b{0, 0, DEF_W, DEF_H, DEF_FILL, DEF_TEXT, DEF_FONT, F_ALIVE};
            BoxStyle bs;
            std::string text;
            int64_t id = -1;
            uint32_t group = 0;
            for (const Tok& t : toks) {
                if (t.k == "id") ok &= num(t.v, id);
                else if (t.k == "x") ok &= num(t.v, b.x);
                else if (t.k == "y") ok &= num(t.v, b.y);
                else if (t.k == "w") ok &= num(t.v, b.w);
                else if (t.k == "h") ok &= num(t.v, b.h);
                else if (t.k == "text") text = t.quoted ? unescape(t.v) : std::string(t.v);
                else if (t.k == "fill") ok &= color(t.v, b.fill);
                else if (t.k == "color") ok &= color(t.v, b.textColor);
                else if (t.k == "size") ok &= num(t.v, b.fontSize);
                else if (t.k == "bold") ok &= setBit(b.flags, F_BOLD, t.v);
                else if (t.k == "align") ok &= field(b.flags, ALIGN_SHIFT, t.v, ALIGN_NAMES);
                else if (t.k == "valign") ok &= field(b.flags, VALIGN_SHIFT, t.v, VALIGN_NAMES);
                else if (t.k == "lock") ok &= setBit(b.flags, F_LOCKED, t.v);
                else if (t.k == "group") ok &= num(t.v, iv), group = mapGroup(iv);
                else if (t.k == "radius") ok &= num(t.v, bs.radius);
                else if (t.k == "border") { if (color(t.v, bs.border)) bs.hasBorder = 1; else ok = false; }
                else if (t.k == "bw") { float v = -1; ok &= num(t.v, v) && v >= 0; bs.bw = v; }
                else if (t.k == "pad") ok &= num(t.v, bs.pad);
                else if (t.k == "lh") ok &= num(t.v, bs.lh) && bs.lh > 0;
                else if (t.k == "wrap") { bool on = true; ok &= flag(t.v, on); bs.noWrap = !on; }
                else if (t.k == "img") bs.img = t.quoted ? unescape(t.v) : std::string(t.v);
                else if (t.k == "fit") { uint32_t f = 0; ok &= field(f, 0, t.v, FIT_NAMES); bs.fit = uint8_t(f); }
                else ok = false;
            }
            b.w = std::clamp(b.w, 1.f, 1e7f);
            b.h = std::clamp(b.h, 1.f, 1e7f);
            b.fontSize = std::clamp(b.fontSize, 1.f, 2000.f);
            bs.radius = std::clamp(bs.radius, 0.f, 1e7f);
            bs.pad = std::clamp(bs.pad, 0.f, 1e6f);
            bs.lh = bs.lh > 0 ? std::clamp(bs.lh, 0.1f, 100.f) : 0.f;
            if (bs.img.empty()) bs.fit = 0;  // fit alone is no style
            bs.bw = bs.bw < 0 ? (bs.hasBorder ? 1.f : -1.f) : std::min(bs.bw, 1e7f);  // a border color alone: 1 unit wide
            b.flags |= styleId(bs) << STYLE_SHIFT;
            uint32_t i = addBox(b, std::move(text), group);
            if (id >= 0) ids.push_back({id, i});
            if (newBoxes) newBoxes->push_back(i);
            if (boxIds) boxIds->push_back(id);
            st.boxes++;
        } else {
            PendingArrow pa;
            Arrow& a = pa.a;
            a = Arrow{};
            a.color = DEF_LINE;
            a.width = DEF_WIDTH;
            a.flags = F_ALIVE | F_HEAD1;
            a.from = a.to = -1;
            pa.line = line;
            for (const Tok& t : toks) {
                if (t.k == "id") ok &= num(t.v, iv);
                else if (t.k == "from") ok &= num(t.v, pa.from);
                else if (t.k == "to") ok &= num(t.v, pa.to);
                else if (t.k == "fa") { float u, v; if ((pa.fa = pair(t.v, u, v))) a.fromAnchor = packAnchor(u, v); else ok = false; }
                else if (t.k == "ta") { float u, v; if ((pa.ta = pair(t.v, u, v))) a.toAnchor = packAnchor(u, v); else ok = false; }
                else if (t.k == "p0") ok &= (pa.p0 = pair(t.v, a.p0x, a.p0y));
                else if (t.k == "p1") ok &= (pa.p1 = pair(t.v, a.p1x, a.p1y));
                else if (t.k == "c0") ok &= (pa.c0 = pair(t.v, a.c0x, a.c0y));
                else if (t.k == "c1") ok &= (pa.c1 = pair(t.v, a.c1x, a.c1y));
                else if (t.k == "color") ok &= color(t.v, a.color);
                else if (t.k == "width") ok &= num(t.v, a.width);
                else if (t.k == "heads") {
                    uint32_t h = t.v == "none" ? 0 : t.v == "start" ? F_HEAD0 : t.v == "end" ? F_HEAD1 : t.v == "both" ? F_HEAD0 | F_HEAD1 : ~0u;
                    if (h == ~0u) ok = false;
                    else a.flags = (a.flags & ~(F_HEAD0 | F_HEAD1)) | h;
                }
                else if (t.k == "lock") ok &= setBit(a.flags, F_LOCKED, t.v);
                else if (t.k == "auto") ok &= setBit(a.flags, F_AUTO, t.v);
                else if (t.k == "dash") {
                    uint32_t dash = t.v == "0" ? 0u : t.v == "1" ? 1u : t.v == "2" ? 2u : ~0u;
                    if (dash == ~0u) ok = false;
                    else a.flags = (a.flags & ~(3u << DASH_SHIFT)) | dash << DASH_SHIFT;
                }
                else if (t.k == "group") ok &= num(t.v, iv), pa.group = mapGroup(iv);
                else ok = false;
            }
            a.width = std::clamp(a.width, 0.1f, 200.f);
            pend.push_back(pa);
        }
        if (!ok) bad(line);
    }

    int64_t maxId = 0;
    for (auto& pr : ids) maxId = std::max(maxId, pr.first);
    bool dense = maxId < int64_t(ids.size()) * 4 + 1024;
    std::vector<int32_t> denseMap;
    std::unordered_map<int64_t, uint32_t> sparseMap;
    if (dense) {
        denseMap.assign(size_t(maxId) + 1, -1);
        for (auto& pr : ids) denseMap[size_t(pr.first)] = int32_t(pr.second);
    } else {
        for (auto& pr : ids) sparseMap[pr.first] = pr.second;
    }
    auto find = [&](int64_t id) -> int32_t {
        if (id < 0) return -1;
        if (dense) return id <= maxId ? denseMap[size_t(id)] : -1;
        auto it = sparseMap.find(id);
        return it == sparseMap.end() ? -1 : int32_t(it->second);
    };
    for (PendingArrow& pa : pend) {
        Arrow& a = pa.a;
        a.from = find(pa.from);
        a.to = find(pa.to);
        if ((a.from < 0 && !pa.p0) || (a.to < 0 && !pa.p1)) {
            bad(pa.line);  // an unattached end needs its point
            continue;
        }
        routeArrow(a, !pa.fa, !pa.ta, !pa.c0, !pa.c1);
        uint32_t j = addArrow(a, pa.group);
        if (newArrows) newArrows->push_back(j);
        st.arrows++;
    }
    return st;
}

bool Doc::save(const std::string& path, std::string& err) {
    std::string s = serialize(false);
    std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) {
        err = strerror(errno);
        return false;
    }
    // write a temp file and rename, so a failed save never destroys the previous file
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        err = strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    modified = false;
    size_t sl = path.find_last_of('/');
    std::string dir = sl == std::string::npos ? std::string() : sl ? path.substr(0, sl) : std::string("/");
    if (dir != baseDir) baseDir = dir, styleVersion++;  // relative image paths now start in another folder
    return true;
}

bool Doc::load(const std::string& path, std::string& err, ParseStats* stOut, std::vector<uint32_t>* boxesOut, std::vector<int64_t>* boxIds) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        err = strerror(errno);
        return false;
    }
    std::string data;
    char buf[1 << 16];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, got);
    bool readErr = ferror(f);
    fclose(f);
    if (readErr) {
        err = "read error";
        return false;
    }
    Doc tmp;  // parse aside, so a bad file leaves the current document untouched
    tmp.def = def;
    ParseStats st = tmp.parse(data.data(), data.size(), boxesOut, nullptr, boxIds);
    if (st.hasFont && st.font != "DejaVu Sans") tmp.font = st.font;  // the default by its name stays the default
    if (stOut) *stOut = st;
    if (st.boxes + st.arrows == 0 && st.bad > 0) {
        err = "no objects found (not a fastchart file?)";
        return false;
    }
    uint64_t lv = listVersion, sv = selVersion, ev = editVersion, tv = styleVersion;
    *this = std::move(tmp);
    listVersion = lv + 1;
    selVersion = sv + 1;
    selCacheVer = selVersion;
    editVersion = ev + 1;
    styleVersion += tv;
    if (size_t sl = path.find_last_of('/'); sl != std::string::npos) baseDir = sl ? path.substr(0, sl) : "/";
    modified = false;
    return true;
}

void Doc::generate(size_t n) {
    clear();
    boxes.reserve(n), texts.reserve(n), boxGroup.reserve(n), boxStamp.reserve(n);
    arrows.reserve(n), arrowGroup.reserve(n), arrowStamp.reserve(n);
    size_t cols = std::max<size_t>(1, size_t(std::ceil(std::sqrt(double(n)))));
    const uint32_t pal[6] = {DEF_FILL, rgba(0xfd, 0xe2, 0xc4), rgba(0xd4, 0xf0, 0xd4),
                             rgba(0xf6, 0xd5, 0xe8), rgba(0xfa, 0xf3, 0xc0), rgba(0xe4, 0xe4, 0xe4)};
    for (size_t i = 0; i < n; i++) {
        size_t r = i / cols, c = i % cols;
        Box b{float(c * 220), float(r * 120), DEF_W, DEF_H, pal[(r * 7 + c * 3) % 6], DEF_TEXT, DEF_FONT, F_ALIVE};
        addBox(b, "Box " + std::to_string(i));
    }
    // n arrows: mostly box -> box below, every third one diagonal (curved), rest horizontal
    size_t made = 0;
    for (size_t i = 0; i + cols < n && made < n; i++, made++) {
        size_t t = (i % 3 == 2 && i % cols + 1 < cols && i + cols + 1 < n) ? i + cols + 1 : i + cols;
        addArrow(makeArrow(int(i), 0, 0, int(t), 0, 0));
    }
    for (size_t i = 0; i + 1 < n && made < n; i++)
        if (i % cols + 1 < cols) addArrow(makeArrow(int(i), 0, 0, int(i + 1), 0, 0)), made++;
    modified = false;
}
