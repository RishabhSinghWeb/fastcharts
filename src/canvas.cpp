// canvas.cpp - panes (split views), coordinates, canvas mouse and keyboard handling, overlays, rulers, snapping.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#define IMGUI_DEFINE_MATH_OPERATORS
#include "app.h"
#include "icons.h"
#include "imgui_internal.h"  // ImTextCharToUtf8
#include "platform.h"
#include "theme.h"

namespace {

ImVec2 vmin(ImVec2 a, ImVec2 b) { return ImVec2(std::min(a.x, b.x), std::min(a.y, b.y)); }
ImVec2 vmax(ImVec2 a, ImVec2 b) { return ImVec2(std::max(a.x, b.x), std::max(a.y, b.y)); }
float handle() { return T.handlePx * A.ui; }  // half size of a handle, UI units
float rulerPx() { return S.rulers ? T.rulerPx * A.ui * A.fbScale : 0.f; }
float pickTol() { return 6.f * A.ui * A.fbScale / float(P().view.zoom); }

struct PaneScope {  // temporarily makes another pane current (drawing overlays in every pane)
    int saved;
    explicit PaneScope(int i) : saved(A.cur) { A.cur = i; }
    ~PaneScope() { A.cur = saved; }
};

}  // namespace

// ---------------------------------------------------------------- panes and coordinates

Pane& P() { return A.pane[A.cur]; }

void layoutPanes() {
    float x0 = 0, y0 = A.uiTop, x1 = float(A.fbW), y1 = float(A.fbH) - A.uiBottom;
    float gap = A.nPanes > 1 ? std::max(4.f, 6.f * A.ui) * A.fbScale : 0.f, r = rulerPx();
    for (int i = 0; i < A.nPanes; i++) {
        float a0 = x0, b0 = y0, a1 = x1, b1 = y1;
        if (A.nPanes > 1 && A.split == 1) {
            float m = x0 + (x1 - x0) * A.splitFrac;
            (i == 0 ? a1 : a0) = i == 0 ? m - gap * 0.5f : m + gap * 0.5f;
        } else if (A.nPanes > 1) {
            float m = y0 + (y1 - y0) * A.splitFrac;
            (i == 0 ? b1 : b0) = i == 0 ? m - gap * 0.5f : m + gap * 0.5f;
        }
        Pane& p = A.pane[i];
        p.x = std::floor(a0 + r), p.y = std::floor(b0 + r);
        p.view.w = std::max(1, int(a1 - p.x)), p.view.h = std::max(1, int(b1 - p.y));
    }
}

int paneAt(float mx, float my) {
    for (int i = 0; i < A.nPanes; i++) {
        const Pane& p = A.pane[i];
        if (mx >= p.x && my >= p.y && mx < p.x + p.view.w && my < p.y + p.view.h) return i;
    }
    return -1;
}

void setSplit(int mode) {
    if (mode == A.split) return;
    if (mode && A.nPanes == 1) {
        A.pane[1].view = A.pane[0].view;  // the new view starts where the first one is
        A.pane[1].fitPending = false;
    }
    if (!mode && A.cur == 1) A.pane[0].view = A.pane[1].view;  // keep the view that was in use
    A.split = mode;
    A.nPanes = mode ? 2 : 1;
    A.cur = 0;
    layoutPanes();
}

void toWorld(float px, float py, float& wx, float& wy) {
    const Pane& p = P();
    wx = float((px - p.x - p.view.w * 0.5) / p.view.zoom + p.view.cx);
    wy = float((py - p.y - p.view.h * 0.5) / p.view.zoom + p.view.cy);
}
void toPx(float wx, float wy, float& px, float& py) {
    const Pane& p = P();
    px = float((wx - p.view.cx) * p.view.zoom + p.view.w * 0.5 + p.x);
    py = float((wy - p.view.cy) * p.view.zoom + p.view.h * 0.5 + p.y);
}
ImVec2 toUi(float wx, float wy) {
    float px, py;
    toPx(wx, wy, px, py);
    return ImVec2(px / A.fbScale, py / A.fbScale);
}
bool snapping() { return S.snap && !ImGui::GetIO().KeyAlt; }  // Alt held: no snapping
float snapv(float v) { return snapping() ? std::round(v / S.gridSize) * S.gridSize : v; }

double zoomMin() { return 1e-8 * A.dpr; }
double zoomMax() { return 64.0 * A.dpr; }

void zoomAt(double px, double py, double f) {
    Pane& pn = P();
    View& v = pn.view;
    px -= pn.x, py -= pn.y;
    double wx = (px - v.w * 0.5) / v.zoom + v.cx, wy = (py - v.h * 0.5) / v.zoom + v.cy;
    v.zoom = std::clamp(v.zoom * f, zoomMin(), zoomMax());
    v.cx = wx - (px - v.w * 0.5) / v.zoom;
    v.cy = wy - (py - v.h * 0.5) / v.zoom;
    A.lastInteract = now();
}

void zoomTo(Pane& p, double zoom) {
    p.view.zoom = std::clamp(zoom, zoomMin(), zoomMax());
    A.lastInteract = now();
}

void fitNow(Pane& p) {
    View& v = p.view;
    Rect r = A.doc.bounds();
    if (r.x0 > r.x1) {  // empty: world origin near the top-left corner
        v.zoom = A.dpr;
        v.cx = (v.w * 0.5 - 40) / v.zoom;
        v.cy = (v.h * 0.5 - 40) / v.zoom;
        return;
    }
    centerOn(p, r, true);
}

void centerOn(Pane& p, const Rect& r, bool zoomToFit) {
    View& v = p.view;
    double bw = std::max(double(r.x1 - r.x0), 1.0), bh = std::max(double(r.y1 - r.y0), 1.0);
    if (zoomToFit) v.zoom = std::clamp(std::min(v.w / bw, v.h / bh) * 0.92, zoomMin(), 2.0 * A.dpr);
    v.cx = (r.x0 + r.x1) * 0.5;
    v.cy = (r.y0 + r.y1) * 0.5;
}

// The toolbar and status bar heights are known only after ImGui has laid them out, so fits wait for that.
void fit(bool allPanes) {
    for (int i = 0; i < 2; i++)
        if (allPanes || i == A.cur) A.pane[i].fitPending = true;
}

int singleBox() { return A.doc.nSelBoxes == 1 && A.doc.nSelArrows == 0 ? int(A.doc.selBoxes()[0]) : -1; }
int singleArrow() { return A.doc.nSelArrows == 1 && A.doc.nSelBoxes == 0 ? int(A.doc.selArrows()[0]) : -1; }

// ---------------------------------------------------------------- edit commands

void doUndo() {
    finishEdit();
    if (A.mode != Mode::Idle) return;
    if (!A.doc.undo()) setStatus("nothing to undo");
    A.tool = Tool::Select;
}
void doRedo() {
    finishEdit();
    if (A.mode != Mode::Idle) return;
    if (!A.doc.redo()) setStatus("nothing to redo");
    A.tool = Tool::Select;
}

// The system clipboard gets the copy as text (pastes into editors, scripts, other fastchart windows) only while it
// is small: an oversized X11 selection fails (BadLength), and nothing outside this app wants megabytes of it.
// The full copy always stays in A.clip.
void copySel() {
    finishEdit();
    size_t n = A.doc.nSelBoxes + A.doc.nSelArrows;
    if (!n) return;
    A.doc.copySelected(A.clip);
    constexpr size_t TEXT_MAX = 20000;
    A.clipText = n <= TEXT_MAX ? A.clip.serialize()
                               : "# fastchart: " + std::to_string(n) + " objects copied; too many for the system clipboard, paste them in fastchart\n";
    SDL_SetClipboardText(A.clipText.c_str());
    setStatus("copied " + std::to_string(n) + " objects");
}

namespace {

void selectNew(const std::vector<uint32_t>& nb, const std::vector<uint32_t>& na) {
    Doc& d = A.doc;
    d.clearSelection();
    for (uint32_t i : nb) d.setSelBox(i, true);
    for (uint32_t j : na) d.setSelArrow(j, true);
}

Rect clipBounds(const Clip& c) {
    Rect r{1e30f, 1e30f, -1e30f, -1e30f};
    auto grow = [&](Rect o) { r = {std::min(r.x0, o.x0), std::min(r.y0, o.y0), std::max(r.x1, o.x1), std::max(r.y1, o.y1)}; };
    for (const Box& b : c.boxes) grow({b.x, b.y, b.x + b.w, b.y + b.h});
    for (const Arrow& a : c.arrows) grow(arrowRect(a));
    return r;
}

// offset that puts r at the mouse (pasting over the canvas) or shifts it by (offX, offY)
void pasteOffset(const Rect& r, bool atMouse, float offX, float offY, float& dx, float& dy) {
    dx = offX, dy = offY;
    if (atMouse) {
        ImVec2 m = ImGui::GetIO().MousePos;
        float wx, wy;
        toWorld(m.x * A.fbScale, m.y * A.fbScale, wx, wy);
        dx = wx - (r.x0 + r.x1) * 0.5f, dy = wy - (r.y0 + r.y1) * 0.5f;
    }
    dx = snapv(dx), dy = snapv(dy);  // keeps grid-aligned content aligned
}

bool pasteClip(const Clip& c, bool atMouse, float offX, float offY) {
    // paste doubles a document quickly; stop before the machine runs out of memory instead of being killed
    size_t need = c.boxes.size() * 400 + c.arrows.size() * 400, avail = memAvailable();
    for (const std::string& t : c.texts) need += t.size() * 3;
    if (avail && need > avail * 7 / 10) {
        char b[160];
        snprintf(b, sizeof b, "not pasted: %zu objects need about %.1f GB, %.1f GB available", c.size(), need / 1e9, avail / 1e9);
        setStatus(b, true);
        return false;
    }
    float dx, dy;
    pasteOffset(clipBounds(c), atMouse, offX, offY, dx, dy);
    std::vector<uint32_t> nb, na;
    double t0 = now();
    A.doc.beginUndo("paste");
    A.doc.paste(c, dx, dy, nb, na);
    A.doc.endUndo();
    selectNew(nb, na);
    setStatus("pasted " + std::to_string(nb.size() + na.size()) + " objects in " + secs(t0));
    return true;
}

// Pasted text in the file format adds its objects; any other text becomes a new box.
void pasteText(const char* text, bool atMouse, float offX, float offY) {
    Doc& d = A.doc;
    std::vector<uint32_t> nb, na;
    d.beginUndo("paste");
    ParseStats st = d.parse(text, strlen(text), &nb, &na);
    if (nb.empty() && na.empty() && st.bad) {
        Box b{0, 0, DEF_W, DEF_H, d.def.fill, d.def.textColor, d.def.fontSize, d.def.boxFlags()};
        nb.push_back(d.addBox(b, text));
    }
    if (nb.empty() && na.empty()) return (void)d.endUndo();
    Rect r{1e30f, 1e30f, -1e30f, -1e30f};
    auto grow = [&](Rect o) { r = {std::min(r.x0, o.x0), std::min(r.y0, o.y0), std::max(r.x1, o.x1), std::max(r.y1, o.y1)}; };
    for (uint32_t i : nb) grow({d.boxes[i].x, d.boxes[i].y, d.boxes[i].x + d.boxes[i].w, d.boxes[i].y + d.boxes[i].h});
    for (uint32_t j : na) grow(arrowRect(d.arrows[j]));
    float dx, dy;
    pasteOffset(r, atMouse, offX, offY, dx, dy);
    d.translate(nb, na, dx, dy);
    d.endUndo();
    selectNew(nb, na);
    std::string msg = "pasted " + std::to_string(nb.size() + na.size()) + " objects";
    if (st.bad && st.boxes + st.arrows) msg += ", skipped " + std::to_string(st.bad) + " bad lines";
    setStatus(msg, st.bad && st.boxes + st.arrows);
}

}  // namespace

void pasteClipboard() {
    finishEdit();
    bool overCanvas = !ImGui::GetIO().WantCaptureMouse;
    char* t = SDL_HasClipboardText() ? SDL_GetClipboardText() : nullptr;
    bool ours = t && !A.clipText.empty() && A.clipText == t;  // our own copy: paste the exact objects
    if (ours || (!t && A.clip.size())) pasteClip(A.clip, overCanvas, 20, 20);
    else if (t && *t) pasteText(t, overCanvas, 20, 20);
    SDL_free(t);
}

void duplicateSel() {
    finishEdit();
    if (!A.doc.nSelBoxes && !A.doc.nSelArrows) return;
    Clip c;
    A.doc.copySelected(c);
    float off = snapping() ? S.gridSize * 2 : 20;
    pasteClip(c, false, off, off);
}

void toggleLock() {
    Doc& d = A.doc;
    bool anyUnlocked = false;
    for (uint32_t i : d.selBoxes()) anyUnlocked |= !(d.boxes[i].flags & F_LOCKED);
    for (uint32_t j : d.selArrows()) anyUnlocked |= !(d.arrows[j].flags & F_LOCKED);
    d.lockSelected(anyUnlocked);
}

void toggleBold() {
    Doc& d = A.doc;
    if (!d.nSelBoxes) {
        d.def.bold = !d.def.bold;
        return;
    }
    bool allBold = true;
    for (uint32_t i : d.selBoxes()) allBold &= (d.boxes[i].flags & (F_BOLD | F_LOCKED)) != 0;
    editBoxes("bold", T_GPU | T_LAYOUT, [&](Box& b) { b.flags = allBold ? b.flags & ~F_BOLD : b.flags | F_BOLD; });
}

void toggleHead(uint32_t j, bool start) {
    Doc& d = A.doc;
    if (d.arrows[j].flags & F_LOCKED) return;
    d.beginUndo("arrowhead");
    d.saveArrow(j);
    d.arrows[j].flags ^= start ? F_HEAD0 : F_HEAD1;
    Doc::finishArrow(d.arrows[j]);
    d.touchArrow(j, T_GPU | T_BOUNDS);  // T_BOUNDS: the views rebuild their head lists
    d.endUndo();
}

void setHeads(uint32_t mask, bool on) {
    Doc& d = A.doc;
    if (!d.nSelArrows) {
        d.def.heads = on ? d.def.heads | mask : d.def.heads & ~mask;
        return;
    }
    editArrows("arrowheads", T_GPU | T_BOUNDS, [&](Arrow& a) {
        a.flags = on ? a.flags | mask : a.flags & ~mask;
        Doc::finishArrow(a);
    });
}

void setAllArrowWidths(float w) {
    Doc& d = A.doc;
    finishEdit();
    d.def.lineWidth = S.arrowWidth = w;
    d.beginUndo("arrow width");
    for (uint32_t j = 0; j < d.arrows.size(); j++) {
        Arrow& a = d.arrows[j];
        if (!(a.flags & F_ALIVE) || (a.flags & F_LOCKED) || a.width == w) continue;
        d.saveArrow(j);
        a.width = w;
        Doc::finishArrow(a);
        d.touchArrow(j, T_GPU | T_BOUNDS);
    }
    d.endUndo();
    settingsChanged();
}

void setAllBoxFills(uint32_t c) {
    Doc& d = A.doc;
    uint32_t old = d.def.fill;
    d.beginUndo("box fill", true);
    for (uint32_t i = 0; i < d.boxes.size(); i++) {
        Box& b = d.boxes[i];
        if (!(b.flags & F_ALIVE) || (b.flags & F_LOCKED) || b.fill != old || old == c) continue;
        d.saveBox(i);
        b.fill = c;
        d.touchBox(i, T_GPU);
    }
    d.endUndo();
    d.def.fill = c;
    S.boxFill = c == DEF_FILL ? "" : hexOf(c);
    settingsChanged();
}

// ---------------------------------------------------------------- keyboard building

namespace {

// Arrow keys pressed together are one diagonal: directions collect while any arrow key is down and count when the
// last one is released. needCtrl: only presses made with Ctrl held collect.
bool arrowCombo(bool needCtrl, int& dx, int& dy) {
    static unsigned acc = 0;
    static const ImGuiKey K[4] = {ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow, ImGuiKey_DownArrow};
    bool down = false;
    for (int i = 0; i < 4; i++) {
        if (ImGui::IsKeyPressed(K[i], false) && (!needCtrl || ImGui::GetIO().KeyCtrl)) acc |= 1u << i;
        down |= ImGui::IsKeyDown(K[i]);
    }
    if (down || !acc) return false;
    dx = int((acc >> 1) & 1) - int(acc & 1), dy = int((acc >> 3) & 1) - int((acc >> 2) & 1);
    acc = 0;
    return dx || dy;
}

Rect boxRectOf(int b) { const Box& x = A.doc.boxes[b]; return {x.x, x.y, x.x + x.w, x.y + x.h}; }

void showRect(const Rect& r) {  // scroll the current view so r is inside it
    float wx0, wy0, wx1, wy1;
    toWorld(P().x, P().y, wx0, wy0);
    toWorld(P().x + P().view.w, P().y + P().view.h, wx1, wy1);
    if (r.x0 < wx0 || r.x1 > wx1 || r.y0 < wy0 || r.y1 > wy1) centerOn(P(), r, false);
}

void focusBox(int b) {  // select it and bring it into view
    Doc& d = A.doc;
    d.clearSelection();
    d.setSelBox(uint32_t(b), true);
    showRect(boxRectOf(b));
}

// First free place for a w x h box starting at (x, y), stepping right.
Rect freeSpot(float x, float y, float w, float h, float step) {
    for (int i = 0; i < 200; i++, x += step)
        if (!A.doc.anyBoxIn({x - 8, y - 8, x + w + 8, y + h + 8})) break;
    return {x, y, x + w, y + h};
}

Box styledLike(int from, const Rect& r) {
    const Box& s = A.doc.boxes[from];
    Box b = s;
    b.x = r.x0, b.y = r.y0, b.w = r.x1 - r.x0, b.h = r.y1 - r.y0;
    b.flags = (s.flags & ~(F_TRANSIENT | F_LOCKED)) | F_ALIVE;
    return b;
}

int parentOf(int b) {  // the box with an arrow into b (the first one)
    const Doc& d = A.doc;
    for (const Arrow& a : d.arrows)
        if ((a.flags & F_ALIVE) && a.to == b && a.from >= 0) return a.from;
    return -1;
}

// Keyboard arrows are F_AUTO: until shaped by hand they pick their sides again whenever their boxes move.
void addAutoArrow(int from, int to) {
    Doc& d = A.doc;
    Arrow a = d.makeArrow(from, 0, 0, to, 0, 0);
    a.flags |= F_AUTO;
    d.autoRoute(a);
    d.addArrow(a);
}

void commitLink(const std::string& typed) {
    Doc& d = A.doc;
    App::KLink k = A.link;
    A.link = {};
    if (k.kind == 1) {
        d.beginUndo("add box");
        uint32_t nb = d.addBox(styledLike(k.style, k.box), "");
        addAutoArrow(k.tail, int(nb));
        d.endUndo();
        focusBox(int(nb));
        startEdit(int(nb));
        if (!typed.empty()) editType(typed);
    } else if (k.kind == 2 && k.head >= 0) {
        d.beginUndo("add arrow");
        k.rev ? addAutoArrow(k.head, k.tail) : addAutoArrow(k.tail, k.head);
        d.endUndo();
        focusBox(k.head);
    }
}

// Keys while linking. True when the link mode took the frame's keys.
bool linkKeys() {
    if (!A.link.kind) return false;
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        int back = A.link.kind == 1 ? A.link.style : A.link.tail;
        A.link = {};
        if (back >= 0) focusBox(back);
        return true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) return commitLink(""), true;
    std::string typed;
    for (ImWchar c : io.InputQueueCharacters)
        if (c >= 32 && c != 127) {
            char u[5] = {};
            ImTextCharToUtf8(u, c);
            typed += u;
        }
    if (A.link.kind == 1 && !typed.empty()) return commitLink(typed), true;
    int dx, dy;
    if (arrowCombo(false, dx, dy)) {
        int& end = A.link.kind == 1 ? A.link.tail : A.link.head;
        int from = end >= 0 ? end : A.link.tail;
        int n = A.doc.nearestBoxToward(uint32_t(from), dx, dy, A.link.kind == 2 ? A.link.tail : -1);
        if (n >= 0) end = n, showRect(boxRectOf(n));
    }
    return true;
}

}  // namespace

void kbNewBox(int b) {
    if (b < 0) return;
    finishEdit();
    const Box& s = A.doc.boxes[b];
    Rect r = freeSpot(snapv(s.x + s.w + 40), snapv(s.y + 20), s.w, s.h, s.w + 40);
    Doc& d = A.doc;
    d.beginUndo("add box");
    uint32_t nb = d.addBox(styledLike(b, r), "");
    d.endUndo();
    focusBox(int(nb));
    startEdit(int(nb));
}

void kbLink(bool child, int b) {
    if (b < 0) return;
    finishEdit();
    const Box& s = A.doc.boxes[b];
    int parent = parentOf(b);
    A.link = {};
    A.link.kind = 1;
    A.link.style = b;
    A.link.tail = child || parent < 0 ? b : parent;
    // a child goes under the box, a sibling beside it
    A.link.box = child ? freeSpot(s.x, snapv(s.y + s.h + 60), s.w, s.h, s.w + 40)
                       : freeSpot(snapv(s.x + s.w + 40), s.y, s.w, s.h, s.w + 40);
    showRect(A.link.box);
    setStatus(child ? "New child: arrow keys pick where the arrow comes from, Enter or typing makes it, Esc cancels"
                    : "New sibling: arrow keys pick where the arrow comes from, Enter or typing makes it, Esc cancels");
}

void kbArrow(int b, bool reverse) {
    if (b < 0) return;
    finishEdit();
    A.link = {};
    A.link.kind = 2, A.link.tail = b, A.link.rev = reverse;
    setStatus(reverse ? "New arrow into this box: arrow keys pick where it comes from, Enter makes it, Esc cancels"
                      : "New arrow: arrow keys pick the box it points to, Enter makes it, Esc cancels");
}

// Preview of a keyboard link: the tail box (green frame), the new box or the head box, and the arrow between.
void linkOverlay(ImDrawList* dl) {
    const App::KLink& k = A.link;
    if (!k.kind) return;
    Doc& d = A.doc;
    auto frame = [&](const Rect& r, ImU32 c) { dl->AddRect(toUi(r.x0, r.y0) - ImVec2(4, 4), toUi(r.x1, r.y1) + ImVec2(4, 4), c, 3, 0, 2.5f); };
    if (k.tail >= 0) frame(boxRectOf(k.tail), T.attach);
    Rect hb{};
    if (k.kind == 1) {
        hb = k.box;
        ImU32 fill = (T.rubber & ~IM_COL32_A_MASK) | (40u << IM_COL32_A_SHIFT);
        dl->AddRectFilled(toUi(hb.x0, hb.y0), toUi(hb.x1, hb.y1), fill);
        dl->AddRect(toUi(hb.x0, hb.y0), toUi(hb.x1, hb.y1), T.rubber, 0, 0, 2.f);
    } else if (k.head >= 0) {
        hb = boxRectOf(k.head);
        frame(hb, T.rubber);
    } else {
        return;
    }
    Arrow a{};  // the route it will get (rev: from the picked box into this one)
    a.flags = F_HEAD1;
    a.from = k.rev ? k.head : k.tail;
    a.to = k.kind == 1 ? -1 : k.rev ? k.tail : k.head;
    d.routeAround(a, boxRectOf(a.from), k.rev ? boxRectOf(k.tail) : hb);
    ImVec2 p0 = toUi(a.p0x, a.p0y), q0 = toUi(a.c0x, a.c0y), q1 = toUi(a.c1x, a.c1y), p1 = toUi(a.p1x, a.p1y);
    dl->AddBezierCubic(p0, q0, q1, p1, T.rubber, 2.5f);
    ImVec2 dir = p1 - q1;
    float len = std::sqrt(dir.x * dir.x + dir.y * dir.y), hl = 10 * A.ui;
    if (len > 1e-3f) {
        dir = dir / len;
        ImVec2 base = p1 - dir * hl, perp(-dir.y * hl * 0.45f, dir.x * hl * 0.45f);
        dl->AddTriangleFilled(p1, base + perp, base - perp, T.rubber);
    }
}

// PageUp / PageDown: each selected box trades places in the drawing order with the nearest box above / below that
// it overlaps. shortcut: a swap, so that other box also passes any boxes between the two; a full reorder would
// shift indices (and undo records) of everything in between, which can be millions.
void restack(bool up) {
    Doc& d = A.doc;
    finishEdit();
    std::vector<uint32_t> sel = d.selBoxes();
    std::sort(sel.begin(), sel.end());
    if (up) std::reverse(sel.begin(), sel.end());
    size_t moved = 0;
    d.beginUndo(up ? "bring forward" : "send backward");
    for (uint32_t i : sel) {
        if (d.boxes[i].flags & F_LOCKED) continue;
        int k = d.overlapNeighbor(i, up ? 1 : -1, true);
        if (k >= 0) d.swapBoxes(i, uint32_t(k)), moved++;
    }
    d.endUndo();
    if (!sel.empty() && !moved) setStatus(up ? "Already above every box it overlaps" : "Already below every box it overlaps");
}

// Align and distribute the selected boxes; arrows attached to them follow.
void arrange(int op) {
    Doc& d = A.doc;
    std::vector<uint32_t> bs;
    for (uint32_t i : d.selBoxes())
        if (!(d.boxes[i].flags & F_LOCKED)) bs.push_back(i);
    if (bs.size() < 2) return setStatus("select two or more unlocked boxes to align them");
    Rect u{1e30f, 1e30f, -1e30f, -1e30f};
    float sw = 0, sh = 0, maxW = 0, maxH = 0;
    for (uint32_t i : bs) {
        const Box& b = d.boxes[i];
        u = {std::min(u.x0, b.x), std::min(u.y0, b.y), std::max(u.x1, b.x + b.w), std::max(u.y1, b.y + b.h)};
        sw += b.w, sh += b.h, maxW = std::max(maxW, b.w), maxH = std::max(maxH, b.h);
    }
    std::vector<Rect> rs(bs.size());
    if (op == 6 || op == 7) {  // distribute: equal gaps, in order of position
        std::vector<size_t> ord(bs.size());
        for (size_t k = 0; k < ord.size(); k++) ord[k] = k;
        bool h = op == 6;
        std::sort(ord.begin(), ord.end(), [&](size_t a, size_t b) { return h ? d.boxes[bs[a]].x < d.boxes[bs[b]].x : d.boxes[bs[a]].y < d.boxes[bs[b]].y; });
        float gap = ((h ? u.x1 - u.x0 : u.y1 - u.y0) - (h ? sw : sh)) / float(bs.size() - 1), pos = h ? u.x0 : u.y0;
        for (size_t k : ord) {
            const Box& b = d.boxes[bs[k]];
            rs[k] = h ? Rect{pos, b.y, pos + b.w, b.y + b.h} : Rect{b.x, pos, b.x + b.w, pos + b.h};
            pos += (h ? b.w : b.h) + gap;
        }
    } else {
        for (size_t k = 0; k < bs.size(); k++) {
            const Box& b = d.boxes[bs[k]];
            float x = b.x, y = b.y, w = b.w, h = b.h;
            switch (op) {
            case 0: x = u.x0; break;                              // left
            case 1: x = (u.x0 + u.x1) * 0.5f - w * 0.5f; break;  // center
            case 2: x = u.x1 - w; break;                          // right
            case 3: y = u.y0; break;                              // top
            case 4: y = (u.y0 + u.y1) * 0.5f - h * 0.5f; break;  // middle
            case 5: y = u.y1 - h; break;                          // bottom
            case 8: w = maxW, h = maxH; break;                    // same size
            }
            rs[k] = {x, y, x + w, y + h};
        }
    }
    d.beginUndo("arrange");
    d.placeBoxes(bs, rs);
    d.endUndo();
}

namespace { void finishMove(float dx, float dy); }

void escape() {
    Doc& d = A.doc;
    if (A.mode == Mode::Move) finishMove(0, 0);
    if ((A.mode == Mode::Resize || A.mode == Mode::Handle) && d.endUndo()) d.undo();  // revert the live edit
    A.guideX = A.guideY = NAN;
    if (A.mode != Mode::Idle) {
        A.mode = Mode::Idle;
        A.hoverBox = A.newFrom = -1;
        return;
    }
    if (A.tool != Tool::Select) A.tool = Tool::Select;
    else d.clearSelection();
}

// ---------------------------------------------------------------- snap to align

namespace {

// Edges and centers of the boxes in view (not the dragged ones), sorted, for snapping and guides.
void collectAlign(bool skipSelected) {
    A.alignX.clear(), A.alignY.clear();
    A.guideX = A.guideY = NAN;
    if (!S.snapAlign) return;
    Doc& d = A.doc;
    const View& v = P().view;
    double hw = v.w * 0.5 / v.zoom, hh = v.h * 0.5 / v.zoom;
    Rect r{float(v.cx - hw), float(v.cy - hh), float(v.cx + hw), float(v.cy + hh)};
    d.refitChunks();
    const size_t CH = size_t(1) << Doc::CHUNK_SHIFT, LIMIT = 30000;  // past this many boxes guides are noise
    for (size_t c = 0; c < d.boxChunks.size() && A.alignX.size() < LIMIT * 3; c++) {
        const Rect& cr = d.boxChunks[c];
        if (cr.x0 > r.x1 || cr.x1 < r.x0 || cr.y0 > r.y1 || cr.y1 < r.y0) continue;
        for (size_t i = c * CH, e = std::min(d.boxes.size(), i + CH); i < e; i++) {
            const Box& b = d.boxes[i];
            if (!(b.flags & F_ALIVE) || (skipSelected && (b.flags & F_SELECTED))) continue;
            if (b.x > r.x1 || b.x + b.w < r.x0 || b.y > r.y1 || b.y + b.h < r.y0) continue;
            A.alignX.insert(A.alignX.end(), {b.x, b.x + b.w * 0.5f, b.x + b.w});
            A.alignY.insert(A.alignY.end(), {b.y, b.y + b.h * 0.5f, b.y + b.h});
        }
    }
    for (auto* v2 : {&A.alignX, &A.alignY}) {
        std::sort(v2->begin(), v2->end());
        v2->erase(std::unique(v2->begin(), v2->end()), v2->end());
    }
}

// Smallest correction that puts one of vals[] on a collected line, within tol; 0 if none. hit = the line.
float alignDelta(const std::vector<float>& lines, std::initializer_list<float> vals, float tol, float& hit) {
    float best = tol + 1;
    for (float v : vals) {
        auto it = std::lower_bound(lines.begin(), lines.end(), v);
        for (auto j : {it, it == lines.begin() ? it : it - 1})
            if (j != lines.end() && std::fabs(*j - v) < std::fabs(best)) best = *j - v, hit = *j;
    }
    return std::fabs(best) <= tol ? best : 0.f;
}

void snapPoint(float& wx, float& wy) {  // resize handles, new box corners
    A.guideX = A.guideY = NAN;
    if (!S.snapAlign || ImGui::GetIO().KeyAlt) return;
    float tol = 6.f * A.ui * A.fbScale / float(P().view.zoom), hx = 0, hy = 0;
    float ddx = alignDelta(A.alignX, {wx}, tol, hx), ddy = alignDelta(A.alignY, {wy}, tol, hy);
    if (ddx != 0 || (A.alignX.size() && std::fabs(hx - wx) < 1e-6f)) wx += ddx, A.guideX = hx;
    if (ddy != 0 || (A.alignY.size() && std::fabs(hy - wy) < 1e-6f)) wy += ddy, A.guideY = hy;
}

}  // namespace

// ---------------------------------------------------------------- canvas interaction

namespace {

void boxHandles(const Box& b, float hx[8], float hy[8]) {  // 0 TL, 1 T, 2 TR, 3 R, 4 BR, 5 B, 6 BL, 7 L
    float x0, y0, x1, y1;
    toPx(b.x, b.y, x0, y0);
    toPx(b.x + b.w, b.y + b.h, x1, y1);
    float xm = (x0 + x1) * 0.5f, ym = (y0 + y1) * 0.5f;
    const float xs[8] = {x0, xm, x1, x1, x1, xm, x0, x0}, ys[8] = {y0, y0, y0, ym, y1, y1, y1, ym};
    std::copy(xs, xs + 8, hx);
    std::copy(ys, ys + 8, hy);
}

// Handle under (mx, my): box resize handle 0-7, or 10 + arrow handle 0-3; -1 if none.
int handleAt(float mx, float my) {
    float r = (handle() + 3) * A.fbScale;
    int b = singleBox();
    if (b >= 0 && !(A.doc.boxes[b].flags & F_LOCKED)) {
        float hx[8], hy[8];
        boxHandles(A.doc.boxes[b], hx, hy);
        for (int k = 0; k < 8; k++)
            if (std::fabs(mx - hx[k]) <= r && std::fabs(my - hy[k]) <= r) return k;
    }
    int a = singleArrow();
    if (a >= 0 && !(A.doc.arrows[a].flags & F_LOCKED)) {
        const Arrow& ar = A.doc.arrows[a];
        const float pts[4][2] = {{ar.p0x, ar.p0y}, {ar.c0x, ar.c0y}, {ar.c1x, ar.c1y}, {ar.p1x, ar.p1y}};
        int best = -1;
        float bd = r * r;
        for (int k : {1, 2, 0, 3}) {  // end points win ties with their handles
            float px, py;
            toPx(pts[k][0], pts[k][1], px, py);
            float dd = (px - mx) * (px - mx) + (py - my) * (py - my);
            if (dd <= bd) bd = dd, best = k;
        }
        if (best >= 0) return 10 + best;
    }
    return -1;
}

void grabHandle(int h, float mx, float my) {
    Doc& d = A.doc;
    if (h < 10) {
        A.mode = Mode::Resize;
        A.resBox = singleBox();
        A.resHandle = h;
        A.resOrig = d.boxes[A.resBox];
        d.arrowsAttachedTo(uint32_t(A.resBox), A.resArrows);
        d.beginUndo("resize");
        d.saveBox(uint32_t(A.resBox));
        for (uint32_t j : A.resArrows) d.saveArrow(j);
        collectAlign(true);
        return;
    }
    A.mode = Mode::Handle;
    A.hArrow = singleArrow();
    A.hKind = h - 10;
    const Arrow& a = d.arrows[A.hArrow];
    float wx = A.hKind == 0 ? a.p0x : A.hKind == 1 ? a.c0x : A.hKind == 2 ? a.c1x : a.p1x;
    float wy = A.hKind == 0 ? a.p0y : A.hKind == 1 ? a.c0y : A.hKind == 2 ? a.c1y : a.p1y;
    float px, py;
    toPx(wx, wy, px, py);
    A.hGrabX = px - mx, A.hGrabY = py - my;  // no jump when grabbed off-center
    d.beginUndo("edit arrow");
    d.saveArrow(uint32_t(A.hArrow));
}

void dragResize(float mx, float my) {
    float wx, wy;
    toWorld(mx, my, wx, wy);
    wx = snapv(wx), wy = snapv(wy);
    snapPoint(wx, wy);
    const Box& o = A.resOrig;
    float x0 = o.x, y0 = o.y, x1 = o.x + o.w, y1 = o.y + o.h;
    int h = A.resHandle;
    if (h == 0 || h == 6 || h == 7) x0 = std::min(wx, x1 - 4);
    if (h == 2 || h == 3 || h == 4) x1 = std::max(wx, x0 + 4);
    if (h == 0 || h == 1 || h == 2) y0 = std::min(wy, y1 - 4);
    if (h == 4 || h == 5 || h == 6) y1 = std::max(wy, y0 + 4);
    if (h == 1 || h == 5) A.guideX = NAN;  // that handle does not move x
    if (h == 3 || h == 7) A.guideY = NAN;
    A.doc.setBoxRect(uint32_t(A.resBox), x0, y0, x1 - x0, y1 - y0, A.resArrows);
}

// Box an arrow end at (wx, wy) attaches to: under it, or within the magnet distance. -1 = none.
int attachTarget(float wx, float wy, int exclude) {
    if (!S.magnet) return -1;
    Doc& d = A.doc;
    int b = d.pickBox(wx, wy);
    if (b < 0 && S.magnetPx > 0) {
        float r = S.magnetPx * A.ui * A.fbScale / float(P().view.zoom);
        for (float ox : {-r, 0.f, r})
            for (float oy : {-r, 0.f, r})
                if (b < 0 && (ox != 0 || oy != 0)) b = d.pickBox(wx + ox, wy + oy);
    }
    return b == exclude ? -1 : b;
}

// Anchor for an end attached to box b near (x, y): side midpoints, or with Shift the nearest point of the edge.
uint32_t anchorFor(const Box& b, float x, float y) {
    if (!ImGui::GetIO().KeyShift) return Doc::nearestAnchor(b, x, y);
    float u = std::clamp((x - b.x) / b.w, 0.f, 1.f), v = std::clamp((y - b.y) / b.h, 0.f, 1.f);
    float du = std::min(u, 1 - u) * b.w, dv = std::min(v, 1 - v) * b.h;  // push to the closer edge
    if (du < dv) u = u < 0.5f ? 0.f : 1.f;
    else v = v < 0.5f ? 0.f : 1.f;
    return packAnchor(u, v);
}

// The arrow being drawn from the press point to (wx, wy). Each attached end takes the anchor nearest the point it
// was pressed or dropped at; a point in the middle of a box leaves that end to the automatic routing.
Arrow newArrow(int to, float wx, float wy) {
    Doc& d = A.doc;
    Arrow a = d.makeArrow(A.newFrom, snapv(A.downWX), snapv(A.downWY), to, snapv(wx), snapv(wy));
    auto central = [](const Box& b, float x, float y) {
        return std::fabs((x - b.x) / b.w - 0.5f) < 0.15f && std::fabs((y - b.y) / b.h - 0.5f) < 0.15f;
    };
    bool a0 = A.newFrom < 0 || central(d.boxes[A.newFrom], A.downWX, A.downWY), a1 = to < 0 || central(d.boxes[to], wx, wy);
    if (a0 && a1) return a;
    if (!a0) a.fromAnchor = anchorFor(d.boxes[A.newFrom], A.downWX, A.downWY);
    if (!a1) a.toAnchor = anchorFor(d.boxes[to], wx, wy);
    d.routeArrow(a, a0, a1, true, true);
    return a;
}

void dragHandle(float mx, float my) {
    Doc& d = A.doc;
    Arrow& a = d.arrows[A.hArrow];
    a.flags &= ~F_AUTO;  // shaped by hand: it keeps its sides from now on
    float wx, wy, cwx, cwy;
    toWorld(mx + A.hGrabX, my + A.hGrabY, wx, wy);
    toWorld(mx, my, cwx, cwy);
    A.hoverBox = -1;
    if (A.hKind == 1 || A.hKind == 2) {
        (A.hKind == 1 ? a.c0x : a.c1x) = snapv(wx);
        (A.hKind == 1 ? a.c0y : a.c1y) = snapv(wy);
    } else {  // end point: attaches to a box under or near the cursor
        bool start = A.hKind == 0;
        int b = attachTarget(cwx, cwy, start ? a.to : a.from);
        float &px = start ? a.p0x : a.p1x, &py = start ? a.p0y : a.p1y;
        float &cx = start ? a.c0x : a.c1x, &cy = start ? a.c0y : a.c1y;
        float nx = snapv(wx), ny = snapv(wy);
        if (b >= 0) {
            uint32_t anc = anchorFor(d.boxes[b], cwx, cwy);
            Doc::anchorPoint(d.boxes[b], anc, nx, ny);
            (start ? a.fromAnchor : a.toAnchor) = anc;
            A.hoverBox = b;
        }
        (start ? a.from : a.to) = b;
        cx += nx - px, cy += ny - py;  // the end's handle travels with it
        px = nx, py = ny;
    }
    Doc::finishArrow(a);
    d.touchArrow(uint32_t(A.hArrow), T_GPU | T_BOUNDS);
}

// Ends a mouse move. No offset (or Esc): live-routed keyboard arrows get their geometry back (no undo step is kept).
void finishMove(float dx, float dy) {
    Doc& d = A.doc;
    if (dx == 0 && dy == 0)
        for (auto& [j, o] : A.autoMove) {
            uint32_t f = d.arrows[j].flags;
            d.arrows[j] = o, d.arrows[j].flags = f;
            d.touchArrow(j, T_GPU | T_BOUNDS);
        }
    A.autoMove.clear();
    d.endMove(A.ms, dx, dy);
    A.dragX = A.dragY = 0;
}

void startMove() {
    Doc& d = A.doc;
    d.beginMove(A.ms, "move", false);
    if (A.ms.boxes.empty() && A.ms.arrows.empty()) {
        d.endMove(A.ms, 0, 0);
        A.mode = Mode::Idle;
        setStatus("selection is locked or attached: nothing to move");
        return;
    }
    if (A.hitBox >= 0) A.primX = d.boxes[A.hitBox].x, A.primY = d.boxes[A.hitBox].y;
    else A.primX = d.arrows[A.hitArrow].p0x, A.primY = d.arrows[A.hitArrow].p0y;
    Rect r{1e30f, 1e30f, -1e30f, -1e30f};
    for (uint32_t i : A.ms.boxes) {
        const Box& b = d.boxes[i];
        r = {std::min(r.x0, b.x), std::min(r.y0, b.y), std::max(r.x1, b.x + b.w), std::max(r.y1, b.y + b.h)};
    }
    A.moveBounds = r;
    // keyboard arrows re-route live (not shader-shifted): their sides change during the drag
    A.autoMove.clear();
    for (uint32_t j : A.ms.arrows) {
        Arrow& a = d.arrows[j];
        if (!(a.flags & F_AUTO) || a.from < 0 || a.to < 0) continue;
        A.autoMove.push_back({j, a});
        a.flags &= ~(F_MOVE_P0 | F_MOVE_P1);
        d.touchArrow(j, T_GPU);
    }
    if (A.ms.boxes.size() <= 20000) collectAlign(true);
    else A.alignX.clear(), A.alignY.clear();
    A.mode = Mode::Move;
}

void onPress(float mx, float my, bool mod) {
    Doc& d = A.doc;
    A.downX = mx, A.downY = my;
    toWorld(mx, my, A.downWX, A.downWY);
    A.dragX = A.dragY = 0;
    A.hitBox = A.hitArrow = A.hoverBox = -1;
    A.guideX = A.guideY = NAN;
    if (A.tool == Tool::Box) {
        A.mode = Mode::NewBox;
        collectAlign(false);
        return;
    }
    if (A.tool == Tool::Arrow) {
        A.newFrom = attachTarget(A.downWX, A.downWY, -1);
        A.mode = Mode::NewArrow;
        return;
    }
    int h = mod ? -1 : handleAt(mx, my);
    if (h >= 0) return grabHandle(h, mx, my);
    int a = d.pickArrow(A.downWX, A.downWY, pickTol());
    int b = a < 0 ? d.pickBox(A.downWX, A.downWY) : -1;
    if (a < 0 && b < 0) {
        A.mode = Mode::Rubber;
        A.additive = mod;
        return;
    }
    bool isArrow = a >= 0;
    uint32_t i = uint32_t(isArrow ? a : b);
    bool selected = ((isArrow ? d.arrows[i].flags : d.boxes[i].flags) & F_SELECTED) != 0;
    if (mod) return d.selectWithGroup(isArrow, i, !selected);
    if (!selected) d.clearSelection(), d.selectWithGroup(isArrow, i, true);
    A.pressedSelected = selected;
    A.hitArrow = a, A.hitBox = b;
    A.mode = Mode::Pending;
}

void onDoubleClick(float mx, float my) {
    Doc& d = A.doc;
    float wx, wy;
    toWorld(mx, my, wx, wy);
    A.mode = Mode::Idle;
    int b = d.pickBox(wx, wy);
    if (b >= 0) {
        d.clearSelection();
        d.setSelBox(uint32_t(b), true);
        return startEdit(b);
    }
    if (d.pickArrow(wx, wy, pickTol()) >= 0) return;
    Box nb{snapv(wx - DEF_W / 2), snapv(wy - DEF_H / 2), DEF_W, DEF_H, d.def.fill, d.def.textColor, d.def.fontSize, d.def.boxFlags()};
    d.beginUndo("add box");
    uint32_t i = d.addBox(nb, "");
    d.endUndo();
    d.clearSelection();
    d.setSelBox(i, true);
    startEdit(int(i));
}

void onDrag(float mx, float my) {
    float wx, wy;
    toWorld(mx, my, wx, wy);
    A.lastInteract = now();
    switch (A.mode) {
    case Mode::Pending:
        if (std::fabs(mx - A.downX) <= 3 * A.fbScale && std::fabs(my - A.downY) <= 3 * A.fbScale) break;
        startMove();
        if (A.mode != Mode::Move) break;
        [[fallthrough]];
    case Mode::Move: {
        float dx = wx - A.downWX, dy = wy - A.downWY;
        if (snapping()) dx = snapv(A.primX + dx) - A.primX, dy = snapv(A.primY + dy) - A.primY;
        A.guideX = A.guideY = NAN;
        if (S.snapAlign && !ImGui::GetIO().KeyAlt && !A.alignX.empty()) {  // edges and centers line up with others
            const Rect& r = A.moveBounds;
            float tol = 6.f * A.ui * A.fbScale / float(P().view.zoom), hx = NAN, hy = NAN;
            float raw = wx - A.downWX, rawy = wy - A.downWY;
            float ax = alignDelta(A.alignX, {r.x0 + raw, (r.x0 + r.x1) * 0.5f + raw, r.x1 + raw}, tol, hx);
            float ay = alignDelta(A.alignY, {r.y0 + rawy, (r.y0 + r.y1) * 0.5f + rawy, r.y1 + rawy}, tol, hy);
            if (ax != 0 || hx == hx) dx = raw + ax, A.guideX = hx;
            if (ay != 0 || hy == hy) dy = rawy + ay, A.guideY = hy;
        }
        if (dx != A.dragX || dy != A.dragY)
            for (auto& m : A.autoMove) A.doc.autoRoute(A.doc.arrows[m.first], dx, dy), A.doc.touchArrow(m.first, T_GPU | T_BOUNDS);
        A.dragX = dx, A.dragY = dy;  // drawn by the shaders; applied to the data on release
    } break;
    case Mode::Resize: dragResize(mx, my); break;
    case Mode::Handle: dragHandle(mx, my); break;
    case Mode::NewArrow: A.hoverBox = attachTarget(wx, wy, A.newFrom); break;
    case Mode::NewBox: {
        float sx = snapv(wx), sy = snapv(wy);
        snapPoint(sx, sy);
    } break;
    default: break;
    }
}

void onRelease(float mx, float my) {
    Doc& d = A.doc;
    float wx, wy;
    toWorld(mx, my, wx, wy);
    bool click = std::fabs(mx - A.downX) < 4 * A.fbScale && std::fabs(my - A.downY) < 4 * A.fbScale;
    switch (A.mode) {
    case Mode::Pending:  // click on an already selected object: select just it
        if (A.pressedSelected) {
            d.clearSelection();
            d.selectWithGroup(A.hitArrow >= 0, uint32_t(A.hitArrow >= 0 ? A.hitArrow : A.hitBox), true);
        }
        break;
    case Mode::Move: finishMove(A.dragX, A.dragY); break;
    case Mode::Rubber: {
        if (!A.additive) d.clearSelection();
        if (click) break;
        Rect r{std::min(A.downWX, wx), std::min(A.downWY, wy), std::max(A.downWX, wx), std::max(A.downWY, wy)};
        std::vector<uint32_t> bs, as;
        d.collectInRect(r, bs, as);
        for (uint32_t i : bs) d.setSelBox(i, true);
        for (uint32_t j : as) d.setSelArrow(j, true);
        d.expandGroups();
    } break;
    case Mode::Resize:
    case Mode::Handle: d.endUndo(); break;
    case Mode::NewBox: {
        float x0 = snapv(A.downWX), y0 = snapv(A.downWY), x1 = snapv(wx), y1 = snapv(wy);
        snapPoint(x1, y1);
        Box b{std::min(x0, x1), std::min(y0, y1), std::fabs(x1 - x0), std::fabs(y1 - y0), d.def.fill, d.def.textColor, d.def.fontSize, d.def.boxFlags()};
        if (click || b.w < 4 || b.h < 4) b.x = x0, b.y = y0, b.w = DEF_W, b.h = DEF_H;
        d.beginUndo("add box");
        uint32_t i = d.addBox(b, "");
        d.endUndo();
        d.clearSelection();
        d.setSelBox(i, true);
        A.tool = Tool::Select;  // one box per use of the tool
    } break;
    case Mode::NewArrow: {
        int to = attachTarget(wx, wy, A.newFrom);
        if (click) break;
        d.beginUndo("add arrow");
        uint32_t j = d.addArrow(newArrow(to, wx, wy));
        d.endUndo();
        d.clearSelection();
        d.setSelArrow(j, true);
        A.tool = Tool::Select;
    } break;
    default: break;
    }
    A.mode = Mode::Idle;
    A.newFrom = A.hoverBox = -1;
    A.guideX = A.guideY = NAN;
}

// Right click (no drag) on a selected arrow toggles the arrowhead of the nearer end.
void onRightClick(float mx, float my) {
    Doc& d = A.doc;
    float wx, wy;
    toWorld(mx, my, wx, wy);
    int a = d.pickArrow(wx, wy, pickTol() * 2);
    if (a < 0 || !(d.arrows[a].flags & F_SELECTED)) return;
    const Arrow& ar = d.arrows[a];
    float best = 1e30f, bt = 0;
    for (int k = 0; k <= 64; k++) {  // nearest curve parameter
        float t = k / 64.f, u = 1 - t;
        float x = u * u * u * ar.p0x + 3 * u * u * t * ar.c0x + 3 * u * t * t * ar.c1x + t * t * t * ar.p1x;
        float y = u * u * u * ar.p0y + 3 * u * u * t * ar.c0y + 3 * u * t * t * ar.c1y + t * t * t * ar.p1y;
        float dd = (x - wx) * (x - wx) + (y - wy) * (y - wy);
        if (dd < best) best = dd, bt = t;
    }
    toggleHead(uint32_t(a), bt < 0.5f);
}

void splitterInput(float mx, float my) {
    if (A.nPanes < 2) return;
    ImGuiIO& io = ImGui::GetIO();
    const Pane &a = A.pane[0], &b = A.pane[1];
    bool side = A.split == 1;
    float lo = side ? a.x + a.view.w : a.y + a.view.h, hi = side ? b.x - rulerPx() : b.y - rulerPx();
    float m = side ? mx : my;
    bool over = !io.WantCaptureMouse && m >= lo - 2 && m <= hi + 2 && paneAt(mx, my) < 0 && my > A.uiTop;
    if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) A.splitDrag = true;
    if (A.splitDrag) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) A.splitDrag = false;
        float t0 = side ? 0.f : A.uiTop, t1 = side ? float(A.fbW) : float(A.fbH) - A.uiBottom;
        A.splitFrac = std::clamp((m - t0) / std::max(t1 - t0, 1.f), 0.1f, 0.9f);
    }
    if (over || A.splitDrag) ImGui::SetMouseCursor(side ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
}

}  // namespace

void canvasInput() {
    ImGuiIO& io = ImGui::GetIO();
    Doc& d = A.doc;
    float mx = io.MousePos.x * A.fbScale, my = io.MousePos.y * A.fbScale;
    splitterInput(mx, my);
    // the pane under the mouse is current, except during a drag, which stays in the pane it started in
    bool busy = A.mode != Mode::Idle || A.panning || A.splitDrag;
    int hp = paneAt(mx, my);
    if (!busy && hp >= 0) A.cur = hp;
    bool overCanvas = !io.WantCaptureMouse && hp >= 0 && !A.splitDrag;
    bool space = !io.WantCaptureKeyboard && A.editBox < 0 && ImGui::IsKeyDown(ImGuiKey_Space);

    // touchpad pinch (XInput 2.4 gestures): zoom at the fingers, two-finger motion pans
    Pinch pn;
    static float pinchScale = 1;
    if (takePinch(pn)) {
        if (pn.began) pinchScale = 1;
        int pp = paneAt(pn.x * A.fbScale, pn.y * A.fbScale);
        if (pp >= 0 && !busy) A.cur = pp;
        if (pn.scale > 0) zoomAt(pn.x * A.fbScale, pn.y * A.fbScale, pn.scale / pinchScale), pinchScale = pn.scale;
        P().view.cx -= pn.dx * A.fbScale / P().view.zoom;
        P().view.cy -= pn.dy * A.fbScale / P().view.zoom;
    }

    bool rightClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Right), leftClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    // Shift+left drag pans like the middle button; a Shift+click without moving still adds to the selection
    bool shiftPan = overCanvas && leftClicked && io.KeyShift && !io.KeyCtrl && !space && A.tool == Tool::Select &&
                    A.mode == Mode::Idle && !editHit(mx, my) && handleAt(mx, my) < 0;
    if (overCanvas && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || rightClicked || shiftPan || (space && leftClicked)))
        A.panning = true;
    if (overCanvas && rightClicked) A.rightDown = true, A.rightX = mx, A.rightY = my, A.rightTravel = 0;
    if (shiftPan) A.shiftDown = true, A.rightX = mx, A.rightY = my, A.rightTravel = 0;
    if (A.panning) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Middle) || ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
            ((space || A.shiftDown) && ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
            P().view.cx -= io.MouseDelta.x * A.fbScale / P().view.zoom;
            P().view.cy -= io.MouseDelta.y * A.fbScale / P().view.zoom;
            A.rightTravel += std::fabs(io.MouseDelta.x) + std::fabs(io.MouseDelta.y);
            if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0) A.lastInteract = now();
        } else {
            A.panning = false;
        }
    }
    if (A.shiftDown && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        A.shiftDown = false;
        if (A.rightTravel < 4) {
            finishEdit();
            onPress(A.rightX, A.rightY, true);
            onRelease(A.rightX, A.rightY);
        }
    }
    if (A.rightDown && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        A.rightDown = false;
        if (A.rightTravel < 4 && A.mode == Mode::Idle) onRightClick(A.rightX, A.rightY);
    }
    if (overCanvas && (io.MouseWheel != 0 || io.MouseWheelH != 0)) {
        A.lastInteract = now();
        if (io.KeyCtrl) {
            zoomAt(mx, my, std::pow(1.2, io.MouseWheel));
        } else {
            double step = 60.0 * A.ui * A.fbScale / P().view.zoom;
            float wx = io.MouseWheelH, wy = io.MouseWheel;
            if (io.KeyShift && wx == 0) std::swap(wx, wy);
            P().view.cx -= wx * step;
            P().view.cy -= wy * step;
        }
    }

    editMouse(mx, my);
    if (overCanvas && !space && !shiftPan && leftClicked && editHit(mx, my) && handleAt(mx, my) < 0) {
        editPress(mx, my, io.KeyShift, ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
    } else if (overCanvas && !space && !shiftPan && leftClicked) {
        finishEdit();
        A.link = {};
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && A.tool == Tool::Select) onDoubleClick(mx, my);
        else onPress(mx, my, io.KeyCtrl || io.KeyShift);
        A.lastX = mx, A.lastY = my, A.lastView = P().view;
    }
    if (A.mode != Mode::Idle) {
        const View& lv = A.lastView;
        bool moved = mx != A.lastX || my != A.lastY || lv.cx != P().view.cx || lv.cy != P().view.cy || lv.zoom != P().view.zoom;
        bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        if ((released || ImGui::IsMouseDown(ImGuiMouseButton_Left)) && moved) onDrag(mx, my);  // incl. a move in the release frame
        A.lastX = mx, A.lastY = my, A.lastView = P().view;
        if (released) onRelease(mx, my);
    }

    // cursor shape
    if (!overCanvas) return;
    if (A.mode == Mode::Move || A.panning) return ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    if (A.mode != Mode::Idle || A.tool != Tool::Select) return;
    int h = handleAt(mx, my);
    if (h >= 10) return ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (h >= 0) {
        static const ImGuiMouseCursor C[8] = {ImGuiMouseCursor_ResizeNWSE, ImGuiMouseCursor_ResizeNS, ImGuiMouseCursor_ResizeNESW, ImGuiMouseCursor_ResizeEW,
                                              ImGuiMouseCursor_ResizeNWSE, ImGuiMouseCursor_ResizeNS, ImGuiMouseCursor_ResizeNESW, ImGuiMouseCursor_ResizeEW};
        return ImGui::SetMouseCursor(C[h]);
    }
    if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0) {
        float wx, wy;
        toWorld(mx, my, wx, wy);
        A.hoverObj = d.pickArrow(wx, wy, pickTol()) >= 0 || d.pickBox(wx, wy) >= 0;
    }
    if (A.hoverObj) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
}

// ---------------------------------------------------------------- overlays

namespace {

void highlightBox(ImDrawList* dl, int b) {
    const Box& x = A.doc.boxes[b];
    ImVec2 p0 = toUi(x.x, x.y), p1 = toUi(x.x + x.w, x.y + x.h), m = (p0 + p1) * 0.5f;
    dl->AddRect(p0 - ImVec2(3, 3), p1 + ImVec2(3, 3), T.attach, 0, 0, 2.f);
    for (ImVec2 c : {ImVec2(m.x, p0.y), ImVec2(p1.x, m.y), ImVec2(m.x, p1.y), ImVec2(p0.x, m.y)}) dl->AddCircleFilled(c, 4.f * A.ui, T.attach);
}

void paneOverlay(ImDrawList* dl, bool active) {
    Doc& d = A.doc;
    ImVec2 m = ImGui::GetIO().MousePos;
    float wx, wy;
    toWorld(m.x * A.fbScale, m.y * A.fbScale, wx, wy);
    ImVec2 down(A.downX / A.fbScale, A.downY / A.fbScale);
    ImU32 rubberFill = (T.rubber & ~IM_COL32_A_MASK) | (30u << IM_COL32_A_SHIFT);
    const Pane& pn = P();
    ImVec2 c0(pn.x / A.fbScale, pn.y / A.fbScale), c1((pn.x + pn.view.w) / A.fbScale, (pn.y + pn.view.h) / A.fbScale);
    if (active) {
        if (A.mode == Mode::Rubber) {
            dl->AddRectFilled(vmin(down, m), vmax(down, m), rubberFill);
            dl->AddRect(vmin(down, m), vmax(down, m), T.rubber);
        }
        if (A.mode == Mode::NewBox) {
            float sx = snapv(wx), sy = snapv(wy);
            snapPoint(sx, sy);
            ImVec2 p0 = toUi(snapv(A.downWX), snapv(A.downWY)), p1 = toUi(sx, sy);
            dl->AddRect(vmin(p0, p1), vmax(p0, p1), T.rubber, 0, 0, 1.5f);
        }
        if (A.mode == Mode::NewArrow) {
            Arrow a = newArrow(A.hoverBox, wx, wy);
            ImVec2 p0 = toUi(a.p0x, a.p0y), q0 = toUi(a.c0x, a.c0y), q1 = toUi(a.c1x, a.c1y), p1 = toUi(a.p1x, a.p1y);
            dl->AddBezierCubic(p0, q0, q1, p1, T.rubber, 2.f);
            ImVec2 dir = p1 - q1;
            float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
            if (len > 1e-3f) {
                dir = dir / len;
                float hl = std::max(headLength(a.width) * float(pn.view.zoom) / A.fbScale, 6.f);
                ImVec2 base = p1 - dir * hl, perp(-dir.y * hl * 0.45f, dir.x * hl * 0.45f);
                dl->AddTriangleFilled(p1, base + perp, base - perp, T.rubber);
            }
            if (A.newFrom >= 0) highlightBox(dl, A.newFrom);
        }
        if (A.hoverBox >= 0 && (A.mode == Mode::NewArrow || A.mode == Mode::Handle)) highlightBox(dl, A.hoverBox);
        if (A.guideX == A.guideX) dl->AddLine(ImVec2(toUi(A.guideX, 0).x, c0.y), ImVec2(toUi(A.guideX, 0).x, c1.y), T.guide, 1.f);
        if (A.guideY == A.guideY) dl->AddLine(ImVec2(c0.x, toUi(0, A.guideY).y), ImVec2(c1.x, toUi(0, A.guideY).y), T.guide, 1.f);
    }
    if (A.mode == Mode::Move) return;
    float hs = handle();
    int b = singleBox();
    if (b >= 0 && !(d.boxes[b].flags & F_LOCKED)) {
        float hx[8], hy[8];
        boxHandles(d.boxes[b], hx, hy);
        for (int k = 0; k < 8; k++) {
            ImVec2 c(hx[k] / A.fbScale, hy[k] / A.fbScale), r(hs, hs);
            dl->AddRectFilled(c - r, c + r, T.handleFill);
            dl->AddRect(c - r, c + r, T.handle, 0, 0, 1.5f);
        }
    }
    int ai = singleArrow();
    if (ai >= 0 && !(d.arrows[ai].flags & F_LOCKED)) {
        const Arrow& a = d.arrows[ai];
        ImVec2 p0 = toUi(a.p0x, a.p0y), q0 = toUi(a.c0x, a.c0y), q1 = toUi(a.c1x, a.c1y), p1 = toUi(a.p1x, a.p1y), r(hs, hs);
        ImU32 faint = (T.handle & ~IM_COL32_A_MASK) | (150u << IM_COL32_A_SHIFT);
        dl->AddLine(p0, q0, faint, 1.f);
        dl->AddLine(p1, q1, faint, 1.f);
        for (ImVec2 c : {q0, q1}) dl->AddCircleFilled(c, hs, T.handleFill), dl->AddCircle(c, hs, T.handle, 0, 1.5f);
        // end points: filled when attached to a box
        dl->AddRectFilled(p0 - r, p0 + r, a.from >= 0 ? T.handle : T.handleFill);
        dl->AddRect(p0 - r, p0 + r, T.handle, 0, 0, 1.5f);
        dl->AddRectFilled(p1 - r, p1 + r, a.to >= 0 ? T.handle : T.handleFill);
        dl->AddRect(p1 - r, p1 + r, T.handle, 0, 0, 1.5f);
    }
}

}  // namespace

void overlay() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    int active = A.cur;
    for (int i = 0; i < A.nPanes; i++) {
        PaneScope ps(i);
        const Pane& pn = P();
        dl->PushClipRect(ImVec2(pn.x / A.fbScale, pn.y / A.fbScale), ImVec2((pn.x + pn.view.w) / A.fbScale, (pn.y + pn.view.h) / A.fbScale), true);
        paneOverlay(dl, i == active);
        editOverlay(dl);
        linkOverlay(dl);
        dl->PopClipRect();
    }
    if (A.nPanes > 1) {  // splitter bar
        const Pane &a = A.pane[0], &b = A.pane[1];
        ImVec2 p0 = A.split == 1 ? ImVec2((a.x + a.view.w) / A.fbScale, A.uiTop / A.fbScale) : ImVec2(0, (a.y + a.view.h) / A.fbScale);
        ImVec2 p1 = A.split == 1 ? ImVec2((b.x - rulerPx()) / A.fbScale, (A.fbH - A.uiBottom) / A.fbScale) : ImVec2(A.fbW / A.fbScale, (b.y - rulerPx()) / A.fbScale);
        dl->AddRectFilled(p0, p1, T.splitter);
    }
}

// ---------------------------------------------------------------- rulers

namespace {

std::string rulerLabel(double v, double step) {
    double a = std::fabs(step);
    const char* unit = "";
    double div = 1;
    if (a >= 1e9) unit = "G", div = 1e9;
    else if (a >= 1e6) unit = "M", div = 1e6;
    else if (a >= 1e3) unit = "k", div = 1e3;
    double s = a / div;
    int dec = s >= 1 ? 0 : int(std::ceil(-std::log10(s) - 1e-9));
    char b[48];
    snprintf(b, sizeof b, "%.*f%s", std::min(dec, 9), v / div, unit);
    if (strcmp(b, "-0") == 0) return "0";
    return b;
}

// Tick spacing: 1, 2 or 5 times a power of ten, at least minPx apart on screen.
double rulerStep(double zoom, double minPx, int& minorDiv) {
    double raw = minPx / zoom, p = std::pow(10.0, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 5.0, 10.0})
        if (m * p >= raw) {
            minorDiv = m == 2.0 ? 4 : 5;
            return m * p;
        }
    minorDiv = 5;
    return 10 * p;
}

// Map-style scale at the bottom left of the current pane: a round length in world units (px at 100% zoom).
void scaleBar(ImDrawList* dl) {
    const Pane& pn = P();
    double zoomUi = pn.view.zoom / A.fbScale;  // UI px per world unit
    double raw = 110.0 * A.ui / zoomUi, p = std::pow(10.0, std::floor(std::log10(raw))), len = p;
    for (double m : {2.0, 5.0, 10.0})
        if (m * p <= raw) len = m * p;
    float w = float(len * zoomUi), fs = ImGui::GetFontSize() * 0.8f, t = std::max(1.5f, 2 * A.ui);
    ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    ImVec2 o(pn.x / A.fbScale + 10 * A.ui, (pn.y + pn.view.h) / A.fbScale - 10 * A.ui);
    std::string label = rulerLabel(len, len) + " px";
    ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, label.c_str());
    ImU32 bg = (T.rulerBg & ~IM_COL32_A_MASK) | (200u << IM_COL32_A_SHIFT);
    dl->AddRectFilled(ImVec2(o.x - 4 * A.ui, o.y - ts.y - 9 * A.ui), ImVec2(o.x + std::max(w, ts.x) + 4 * A.ui, o.y + 3 * A.ui), bg, 3 * A.ui);
    dl->AddLine(ImVec2(o.x, o.y), ImVec2(o.x + w, o.y), ink, t);
    for (float x : {o.x, o.x + w}) dl->AddLine(ImVec2(x, o.y + t * 0.5f), ImVec2(x, o.y - 5 * A.ui), ink, t);
    dl->AddText(ImGui::GetFont(), fs, ImVec2(o.x + (w - ts.x) * 0.5f, o.y - ts.y - 6 * A.ui), ink, label.c_str());
}

}  // namespace

void rulers() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (int i = 0; i < A.nPanes; i++) {
        PaneScope ps(i);
        scaleBar(dl);
    }
    if (!S.rulers) return;
    float r = rulerPx() / A.fbScale, fs = ImGui::GetFontSize() * 0.8f;
    ImFont* font = ImGui::GetFont();
    ImVec2 mouse = ImGui::GetIO().MousePos;
    static Rect selR;  // selection extent, cached per selection version
    static uint64_t selVer = 0, listVer = 0;
    Doc& d = A.doc;
    if (selVer != d.selVersion || listVer != d.listVersion) {
        selVer = d.selVersion, listVer = d.listVersion;
        selR = {1e30f, 1e30f, -1e30f, -1e30f};
        if (d.nSelBoxes + d.nSelArrows <= 200000) {
            for (uint32_t i : d.selBoxes()) {
                const Box& b = d.boxes[i];
                selR = {std::min(selR.x0, b.x), std::min(selR.y0, b.y), std::max(selR.x1, b.x + b.w), std::max(selR.y1, b.y + b.h)};
            }
            for (uint32_t j : d.selArrows()) {
                Rect a = arrowRect(d.arrows[j]);
                float m = headLength(d.arrows[j].width) + d.arrows[j].width;
                selR = {std::min(selR.x0, a.x0 + m), std::min(selR.y0, a.y0 + m), std::max(selR.x1, a.x1 - m), std::max(selR.y1, a.y1 - m)};
            }
        }
    }
    for (int i = 0; i < A.nPanes; i++) {
        PaneScope ps(i);
        const Pane& pn = P();
        ImVec2 o(pn.x / A.fbScale, pn.y / A.fbScale), e((pn.x + pn.view.w) / A.fbScale, (pn.y + pn.view.h) / A.fbScale);
        dl->AddRectFilled(ImVec2(o.x - r, o.y - r), ImVec2(e.x, o.y), T.rulerBg);
        dl->AddRectFilled(ImVec2(o.x - r, o.y), ImVec2(o.x, e.y), T.rulerBg);
        dl->AddLine(ImVec2(o.x - r, o.y - 0.5f), ImVec2(e.x, o.y - 0.5f), T.rulerTick);
        dl->AddLine(ImVec2(o.x - 0.5f, o.y - r), ImVec2(o.x - 0.5f, e.y), T.rulerTick);
        if (A.nPanes > 1 && i == ps.saved) dl->AddRectFilled(ImVec2(o.x - r + 3, o.y - r + 3), ImVec2(o.x - 3, o.y - 3), T.rulerMark);  // active view
        double zoomUi = pn.view.zoom * A.fbScale;  // UI px per world unit
        int minorDiv = 5;
        double step = rulerStep(zoomUi, 80.0 * A.ui, minorDiv), minor = step / minorDiv;
        float w0x, w0y, w1x, w1y;
        toWorld(pn.x, pn.y, w0x, w0y);
        toWorld(pn.x + pn.view.w, pn.y + pn.view.h, w1x, w1y);
        // selection extent and mouse position
        if (selR.x0 <= selR.x1) {
            ImU32 band = (T.rulerMark & ~IM_COL32_A_MASK) | (60u << IM_COL32_A_SHIFT);
            float sx0 = std::max(toUi(selR.x0, 0).x, o.x), sx1 = std::min(toUi(selR.x1, 0).x, e.x);
            float sy0 = std::max(toUi(0, selR.y0).y, o.y), sy1 = std::min(toUi(0, selR.y1).y, e.y);
            if (sx0 < sx1) dl->AddRectFilled(ImVec2(sx0, o.y - r), ImVec2(sx1, o.y), band);
            if (sy0 < sy1) dl->AddRectFilled(ImVec2(o.x - r, sy0), ImVec2(o.x, sy1), band);
        }
        // horizontal ruler
        dl->PushClipRect(ImVec2(o.x, o.y - r), ImVec2(e.x, o.y), true);
        for (double v = std::floor(w0x / minor) * minor; v <= w1x + minor; v += minor) {
            float x = toUi(float(v), 0).x;
            bool major = std::fabs(std::remainder(v, step)) < minor * 0.5;
            dl->AddLine(ImVec2(x, o.y - (major ? r : r * 0.3f)), ImVec2(x, o.y), T.rulerTick);
            if (major) dl->AddText(font, fs, ImVec2(x + 3, o.y - r + 1), T.rulerText, rulerLabel(std::round(v / step) * step, step).c_str());
        }
        if (mouse.x >= o.x && mouse.x < e.x && mouse.y >= o.y && mouse.y < e.y) dl->AddLine(ImVec2(mouse.x, o.y - r), ImVec2(mouse.x, o.y), T.rulerMark, 1.5f);
        dl->PopClipRect();
        // vertical ruler: labels drawn sideways is costly in ImGui; small horizontal labels instead
        dl->PushClipRect(ImVec2(o.x - r, o.y), ImVec2(o.x, e.y), true);
        for (double v = std::floor(w0y / minor) * minor; v <= w1y + minor; v += minor) {
            float y = toUi(0, float(v)).y;
            bool major = std::fabs(std::remainder(v, step)) < minor * 0.5;
            dl->AddLine(ImVec2(o.x - (major ? r : r * 0.3f), y), ImVec2(o.x, y), T.rulerTick);
            if (major) {  // the label turned 90 degrees clockwise, reading downward from the tick
                std::string s = rulerLabel(std::round(v / step) * step, step);
                float tw = font->CalcTextSizeA(fs, 1e9f, 0, s.c_str()).x;
                if (y + 3 < o.y || y + 3 + tw > e.y) continue;
                ImVec2 pivot(o.x - 1, y + 3);
                dl->PushClipRectFullScreen();  // the unturned text runs into the canvas; nothing may cull it there
                int v0 = dl->VtxBuffer.Size;
                dl->AddText(font, fs, pivot, T.rulerText, s.c_str());
                for (int k = v0; k < dl->VtxBuffer.Size; k++) {
                    ImVec2 q = dl->VtxBuffer[k].pos - pivot;
                    dl->VtxBuffer[k].pos = ImVec2(pivot.x - q.y, pivot.y + q.x);
                }
                dl->PopClipRect();
            }
        }
        if (mouse.x >= o.x && mouse.x < e.x && mouse.y >= o.y && mouse.y < e.y) dl->AddLine(ImVec2(o.x - r, mouse.y), ImVec2(o.x, mouse.y), T.rulerMark, 1.5f);
        dl->PopClipRect();
    }
}

// ---------------------------------------------------------------- per pane widgets: zoom slider

void paneWidgets() {
    for (int i = 0; i < A.nPanes; i++) {
        Pane& pn = A.pane[i];
        // slider position t in [-1, 1]: 0 = 100%, -1 = fully out, +1 = fully in (logarithmic on each side)
        double z = pn.view.zoom / A.dpr, zmin = zoomMin() / A.dpr, zmax = zoomMax() / A.dpr;
        float t = float(z <= 1 ? -std::log(z) / std::log(zmin) : std::log(z) / std::log(zmax));
        char label[32];
        double pct = z * 100;
        if (pct >= 10) snprintf(label, sizeof label, "%.0f%%%%", pct);
        else snprintf(label, sizeof label, "%.3g%%%%", pct);
        ImGui::SetNextWindowPos(ImVec2((pn.x + pn.view.w) / A.fbScale - 6 * A.ui, (pn.y + pn.view.h) / A.fbScale - 6 * A.ui), ImGuiCond_Always, ImVec2(1, 1));
        ImGui::SetNextWindowBgAlpha(0.85f);
        char id[16];
        snprintf(id, sizeof id, "##zoom%d", i);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4 * A.ui, 3 * A.ui));
        ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                      ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
        auto setZoom = [&](double nz) {
            A.cur = i;
            double cx = pn.x + pn.view.w * 0.5, cy = pn.y + pn.view.h * 0.5;
            zoomAt(cx, cy, nz * A.dpr / pn.view.zoom);
        };
        if (iconButton(ICON_ZOOM_OUT "##zout")) setZoom(z / 1.25);
        ImGui::SameLine(0, 2);
        ImGui::SetNextItemWidth(170 * A.ui);
        if (ImGui::SliderFloat("##z", &t, -1, 1, label)) setZoom(t <= 0 ? std::pow(zmin, -t) : std::pow(zmax, t));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Zoom: left = all the way out, middle = 100%%, right = all the way in.\nDouble-click: 100%%");
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) setZoom(1);
        }
        ImGui::SameLine(0, 2);
        if (iconButton(ICON_ZOOM_IN "##zin")) setZoom(z * 1.25);
        ImGui::SameLine(0, 2);
        char pid[16];
        snprintf(pid, sizeof pid, "zoomp%d", i);
        if (iconButton(ICON_MORE "##zmore")) ImGui::OpenPopup(pid);
        if (ImGui::BeginPopup(pid)) {
            for (double p : {0.001, 0.01, 0.1, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0}) {
                char b[16];
                snprintf(b, sizeof b, "%g%%", p * 100);
                if (ImGui::Selectable(b)) setZoom(p);
            }
            ImGui::Separator();
            if (ImGui::Selectable("Fit everything (F)")) A.cur = i, fit();
            ImGui::EndPopup();
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
}

// ---------------------------------------------------------------- keyboard

void shortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    auto P_ = [](ImGuiKey k, bool repeat = false) { return ImGui::IsKeyPressed(k, repeat); };
    if (P_(ImGuiKey_F1)) A.showHelp = !A.showHelp;
    if (P_(ImGuiKey_F11)) {
        bool fs = SDL_GetWindowFlags(A.win) & SDL_WINDOW_FULLSCREEN_DESKTOP;
        SDL_SetWindowFullscreen(A.win, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
    }
    if (io.KeyCtrl && P_(ImGuiKey_F)) A.showFind = true, A.findFocus = true;
    if (P_(ImGuiKey_F3)) findNext(io.KeyShift ? -1 : 1);
    if (io.WantCaptureKeyboard || A.editBox >= 0 || A.editEndFrame == ImGui::GetFrameCount()) return;
    if (linkKeys()) return;
    Doc& d = A.doc;
    int ndx, ndy;  // Ctrl+arrows (two together: diagonal) move the focus to the nearest box that way
    if (arrowCombo(true, ndx, ndy)) {
        int b = singleBox(), n = -1;
        if (b >= 0) n = d.nearestBoxToward(uint32_t(b), ndx, ndy);
        else {  // nothing focused: the box nearest the middle of the view
            float best = INFINITY;
            for (uint32_t i = 0; i < d.boxes.size(); i++) {
                const Box& x = d.boxes[i];
                if (!(x.flags & F_ALIVE)) continue;
                float dd = std::hypot(x.x + x.w * 0.5f - float(P().view.cx), x.y + x.h * 0.5f - float(P().view.cy));
                if (dd < best) best = dd, n = int(i);
            }
        }
        if (n >= 0) focusBox(n);
        return;
    }
    if (io.KeyCtrl && (ImGui::IsKeyDown(ImGuiKey_LeftArrow) || ImGui::IsKeyDown(ImGuiKey_RightArrow) ||
                       ImGui::IsKeyDown(ImGuiKey_UpArrow) || ImGui::IsKeyDown(ImGuiKey_DownArrow)))
        return;  // a Ctrl+arrow being held: no nudging
    if (P_(ImGuiKey_Escape)) return escape();
    if (A.mode != Mode::Idle) return;  // no edits in the middle of a drag
    const Pane& pn = P();
    double cx = pn.x + pn.view.w * 0.5, cy = pn.y + pn.view.h * 0.5;
    if (io.KeyCtrl) {
        if (P_(ImGuiKey_N)) kbNewBox(singleBox());  // as while typing; a new file is the toolbar's job
        else if (P_(ImGuiKey_E)) kbLink(false, singleBox());
        else if (P_(ImGuiKey_L)) io.KeyShift ? toggleLock() : kbLink(true, singleBox());
        else if (P_(ImGuiKey_O)) request(Act::Open);
        else if (P_(ImGuiKey_S)) io.KeyShift ? (finishEdit(), startDialog(1, Act::None)) : save();
        else if (P_(ImGuiKey_Z, true)) io.KeyShift ? doRedo() : doUndo();
        else if (P_(ImGuiKey_Y, true)) doRedo();
        else if (P_(ImGuiKey_A) && singleBox() >= 0) kbArrow(singleBox(), io.KeyShift);  // Shift: into this box
        else if (P_(ImGuiKey_A)) d.selectAll();
        else if (P_(ImGuiKey_C)) copySel();
        else if (P_(ImGuiKey_X)) copySel(), d.deleteSelected();
        else if (P_(ImGuiKey_V)) pasteClipboard();
        else if (P_(ImGuiKey_D)) duplicateSel();
        else if (P_(ImGuiKey_G)) io.KeyShift ? d.ungroupSelected() : d.groupSelected();
        else if (P_(ImGuiKey_B)) toggleBold();
        else if (P_(ImGuiKey_Backslash)) setSplit(A.split == 0 ? 1 : A.split == 1 ? 2 : 0);
        else if (P_(ImGuiKey_0) || P_(ImGuiKey_Keypad0)) zoomAt(cx, cy, A.dpr / pn.view.zoom);
        else if (P_(ImGuiKey_Equal, true) || P_(ImGuiKey_KeypadAdd, true)) zoomAt(cx, cy, 1.25);
        else if (P_(ImGuiKey_Minus, true) || P_(ImGuiKey_KeypadSubtract, true)) zoomAt(cx, cy, 0.8);
        return;
    }
    float step = (snapping() ? S.gridSize : 1.f) * (io.KeyShift ? 10.f : 1.f);
    auto nudge = [&](float dx, float dy) {
        if (!d.nSelBoxes && !d.nSelArrows) return;
        d.beginMove(A.ms, "nudge", true);
        d.endMove(A.ms, dx, dy);
    };
    if (P_(ImGuiKey_Delete) || P_(ImGuiKey_Backspace)) d.deleteSelected();
    else if (P_(ImGuiKey_V)) A.tool = Tool::Select;
    else if (P_(ImGuiKey_R)) A.tool = Tool::Box;
    else if (P_(ImGuiKey_A)) A.tool = Tool::Arrow;
    else if (P_(ImGuiKey_G)) S.snap = !S.snap, settingsChanged();
    else if (P_(ImGuiKey_F) || P_(ImGuiKey_Home)) fit();
    else if (P_(ImGuiKey_Enter) || P_(ImGuiKey_KeypadEnter) || P_(ImGuiKey_F2)) startEdit(singleBox());
    else if (P_(ImGuiKey_PageUp, true)) restack(true);
    else if (P_(ImGuiKey_PageDown, true)) restack(false);
    else if (P_(ImGuiKey_LeftArrow, true)) nudge(-step, 0);
    else if (P_(ImGuiKey_RightArrow, true)) nudge(step, 0);
    else if (P_(ImGuiKey_UpArrow, true)) nudge(0, -step);
    else if (P_(ImGuiKey_DownArrow, true)) nudge(0, step);
}
