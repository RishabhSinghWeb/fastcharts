// ui.cpp - toolbar, text editor, status bar and debug panel, and the windows: stats, efficiency, settings, find, help.
#include <dirent.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

#define IMGUI_DEFINE_MATH_OPERATORS
#include "app.h"
#include "icons.h"
#include "backup.h"
#include "imgui_impl_opengl3.h"
#include "imgui_internal.h"
#include "platform.h"
#include "stb_truetype.h"  // implementation in render.cpp
#include "theme.h"

// ImGui button whose icon (label prefix) takes its group color; on = toggled, a tint of that color behind it.
bool iconButton(const char* label, ImVec2 size, bool on, int group) {
    int g = group >= 0 ? group : iconGroup(label);
    ImU32 c = g >= 0 ? T.icon[g] : 0;
    int pushed = 0;
    if (c) ImGui::PushStyleColor(ImGuiCol_Text, c), pushed++;
    if (on && c) {
        ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(v.x, v.y, v.z, 0.28f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(v.x, v.y, v.z, 0.42f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(v.x, v.y, v.z, 0.9f));
        pushed += 3;
    } else if (on) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)), pushed++;
    }
    bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(pushed);
    return r;
}

namespace {

void tip(const char* t) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", t);
}

float flowY = -1, flowReserve = 0;  // first toolbar line: room kept free on the right (window buttons)
Rect tall{0, 0, 0, -1};             // the two-line Delete button (window coords): items of its second line skip it

// An item w wide at the cursor would be under the tall Delete button: continue right of it (or on the next line).
void avoidTall(float w) {
    ImVec2 c = ImGui::GetCursorPos();
    if (c.y + 0.5f >= tall.y0 && c.y < tall.y1 - 0.5f && c.x < tall.x1 && c.x + w > tall.x0) {
        ImGui::SetCursorPosX(tall.x1 + ImGui::GetStyle().ItemSpacing.x);
        if (ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();
    }
}

// Starts a new toolbar line when the next item would not fit; under the tall Delete button, continues right of it.
void flow(const char* label, float extra = 0) {
    ImGuiStyle& st = ImGui::GetStyle();
    float w = ImGui::CalcTextSize(label, nullptr, true).x + st.FramePadding.x * 2 + extra;
    ImGui::SameLine();
    float avail = ImGui::GetContentRegionAvail().x;
    if (ImGui::GetCursorPosY() <= flowY + 0.5f) avail -= flowReserve;
    if (avail < w) ImGui::NewLine();
    avoidTall(w);
}

bool button(const char* label, const char* tipText, bool enabled = true, bool on = false) {
    flow(label);
    ImGui::BeginDisabled(!enabled);
    bool r = iconButton(label, ImVec2(0, 0), on);
    ImGui::EndDisabled();
    if (tipText) tip(tipText);
    return r;
}

// An icon in front of a value control (control width: extra, default a swatch), in its group color; the name as tooltip.
void iconLabel(const char* icon, const char* t, float extra = -1) {
    flow(icon, extra < 0 ? ImGui::GetFrameHeight() : extra);
    ImGui::AlignTextToFramePadding();
    int g = iconGroup(icon);
    if (g >= 0 && T.icon[g]) ImGui::PushStyleColor(ImGuiCol_Text, T.icon[g]);
    ImGui::TextUnformatted(icon);
    if (g >= 0 && T.icon[g]) ImGui::PopStyleColor();
    tip(t);
    ImGui::SameLine(0, 2 * A.ui);
}

// Arrowhead toggle: an arrow (line and filled head), mirrored for the start head (the font has no left-pointing one).
bool headButton(bool start, bool on, const char* tipText) {
    flow(ICON_HEAD);
    ImVec2 ts = ImGui::CalcTextSize(ICON_HEAD), pad = ImGui::GetStyle().FramePadding;
    ImGui::PushID(start);
    bool r = iconButton("##head", ImVec2(ts.x + pad.x * 2, 0), on);
    ImGui::PopID();
    ImFont* f = ImGui::GetFont();
    if (const ImFontGlyph* g = f->FindGlyph(0xE941)) {  // ICON_HEAD, drawn 1.5x: the glyph is small in its em square
        float k = ImGui::GetFontSize() / f->FontSize * 1.5f;
        ImVec2 c = (ImGui::GetItemRectMin() + ImGui::GetItemRectMax()) * 0.5f, h((g->X1 - g->X0) * k * 0.5f, (g->Y1 - g->Y0) * k * 0.5f);
        ImGui::GetWindowDrawList()->AddImage(f->ContainerAtlas->TexID, c - h, c + h, ImVec2(start ? g->U1 : g->U0, g->V0),
                                             ImVec2(start ? g->U0 : g->U1, g->V1), ImGui::GetColorU32(ImGuiCol_Text));
    }
    tip(tipText);
    return r;
}

// Icon button that shows and flips a setting.
bool toggle(const char* label, int* v, const char* tipText) {
    bool r = button(label, tipText, true, *v != 0);
    if (r) *v = !*v, settingsChanged();
    return r;
}

void sep() {
    flow("|");
    ImGui::TextDisabled("|");
}

void toF3(uint32_t c, float f[3]) {
    for (int i = 0; i < 3; i++) f[i] = float((c >> (8 * i)) & 255) / 255.f;
}
uint32_t fromF3(const float f[3]) {
    auto q = [](float x) { return uint32_t(std::lround(std::clamp(x, 0.f, 1.f) * 255.f)); };
    return rgba(q(f[0]), q(f[1]), q(f[2]));
}
std::string hexColor(uint32_t c) {
    char b[8];
    snprintf(b, sizeof b, "#%02x%02x%02x", c & 255, (c >> 8) & 255, (c >> 16) & 255);
    return b;
}

// Color picker for inside a popup: the square, R G B fields and hex. Keyboard: Up/Down change the current field
// (Shift: 10), Left/Right go to the previous/next field (looping), Enter closes. True when c changed.
bool colorPicker(uint32_t& c) {
    static int field = 0;
    bool ch = false;
    float f[3];
    toF3(c, f);
    if (ImGui::ColorPicker3("##sq", f, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoSidePreview |
                                           ImGuiColorEditFlags_NoSmallPreview | ImGuiColorEditFlags_NoAlpha))
        c = fromF3(f), ch = true;
    int v[3] = {int(c & 255), int((c >> 8) & 255), int((c >> 16) & 255)};
    static const char* N[] = {"R", "G", "B"};
    for (int i = 0; i < 3; i++) {
        if (i) ImGui::SameLine();
        ImGui::PushID(i);
        bool cur = i == field;
        if (cur) ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark)), ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2 * A.ui);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 2.6f);
        if (ImGui::InputInt(N[i], &v[i], 0, 0)) ch = true;
        if (ImGui::IsItemActivated()) field = i;
        if (cur) ImGui::PopStyleVar(), ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::SameLine();
    char hex[16];
    snprintf(hex, sizeof hex, "%s", hexColor(c).c_str());
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.5f);
    if (ImGui::InputText("##hex", hex, sizeof hex, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
        uint32_t h;
        if (parseHexColor(hex, h)) c = h | 0xff000000u, v[0] = int(c & 255), v[1] = int((c >> 8) & 255), v[2] = int((c >> 16) & 255), ch = true;
    }
    if (!ImGui::IsAnyItemActive() && ImGui::IsWindowFocused()) {
        int step = ImGui::GetIO().KeyShift ? 10 : 1;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) field = (field + 2) % 3;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) field = (field + 1) % 3;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) v[field] += step, ch = true;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) v[field] -= step, ch = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) ImGui::CloseCurrentPopup();
    }
    ImGui::TextDisabled("Up/Down: change   Left/Right: next field   Enter: done");
    if (ch) {
        for (int& x : v) x = std::clamp(x, 0, 255);
        c = rgba(uint8_t(v[0]), uint8_t(v[1]), uint8_t(v[2]));
    }
    return ch;
}

// A color swatch that opens colorPicker. True when c changed (every change while picking).
bool colorSwatch(const char* id, uint32_t& c, const char* tipText) {
    float f[3];
    toF3(c, f);
    ImGui::PushID(id);
    if (ImGui::ColorButton("##sw", ImVec4(f[0], f[1], f[2], 1), ImGuiColorEditFlags_NoTooltip)) ImGui::OpenPopup("pick");
    if (tipText) tip(tipText);
    bool ch = false;
    if (ImGui::BeginPopup("pick")) ch = colorPicker(c), ImGui::EndPopup();
    ImGui::PopID();
    return ch;
}

// Mouse wheel over the last item changes v by step (Shift: 10x). True if it changed.
bool wheelAdjust(float& v, float step, float lo, float hi) {
    if (!ImGui::IsItemHovered() || ImGui::GetIO().MouseWheel == 0) return false;
    float w = ImGui::GetIO().MouseWheel * step * (ImGui::GetIO().KeyShift ? 10.f : 1.f);
    float nv = std::clamp(std::round((v + w) / step) * step, lo, hi);
    ImGui::GetIO().MouseWheel = 0;  // the canvas must not scroll too
    if (nv == v) return false;
    v = nv;
    return true;
}

const float SIZES[] = {6, 8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 32, 36, 40, 48, 56, 64, 72, 96, 128, 160, 200};

// Font size field: type a value, wheel over it, or pick from the list. True when *v changed.
bool sizeField(const char* id, float* v) {
    ImGui::PushID(id);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 3.2f);
    bool ch = ImGui::InputFloat("##v", v, 0, 0, "%.0f");
    bool done = ImGui::IsItemDeactivatedAfterEdit();
    ch = done || (ch && !ImGui::IsItemActive());
    ch |= wheelAdjust(*v, 1, 2, 2000);
    tip("Text size: type, scroll the mouse wheel over it (Shift: x10), or pick from the list");
    ImVec2 left = ImGui::GetItemRectMin();
    ImGui::SameLine(0, 0);
    if (ImGui::Button(ICON_DROPDOWN "##open")) ImGui::OpenPopup("##list");
    // the list opens under the field, left edges aligned, as wide as field + button
    ImGui::SetNextWindowPos(ImVec2(left.x, ImGui::GetItemRectMax().y));
    ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::GetItemRectMax().x - left.x, 0), ImVec2(FLT_MAX, ImGui::GetFontSize() * 20));
    if (ImGui::BeginPopup("##list")) {
        for (float s : SIZES) {
            char b[16];
            snprintf(b, sizeof b, "%g", double(s));
            if (ImGui::Selectable(b, *v == s)) *v = s, ch = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    *v = std::clamp(*v, 2.f, 2000.f);
    return ch;
}

}  // namespace

// ---------------------------------------------------------------- style and fonts

// Material Icons compiled into the binary (assets/, Apache 2.0): nothing to install or find at run time.
asm(".pushsection .rodata\n.global fc_icon_font\n.global fc_icon_font_end\n.balign 16\nfc_icon_font:\n"
    ".incbin \"assets/MaterialIcons-Regular.ttf\"\nfc_icon_font_end:\n.popsection");
extern "C" const unsigned char fc_icon_font[], fc_icon_font_end[];

// Vertical shift that puts icons (size ipx) on the middle of the text line of the font just added (size px):
// ImGui draws merged glyphs from the main font's baseline.
float iconOffsetY(const ImFontConfig& main, float px, float ipx) {
    stbtt_fontinfo m, ic;
    auto* data = static_cast<const unsigned char*>(main.FontData);
    if (!data || !stbtt_InitFont(&m, data, stbtt_GetFontOffsetForIndex(data, main.FontNo)) || !stbtt_InitFont(&ic, fc_icon_font, 0))
        return px * 0.25f;
    int a, d, g, x0, y0, x1, y1;
    stbtt_GetFontVMetrics(&m, &a, &d, &g);
    float ascent = std::ceil(float(a) * stbtt_ScaleForPixelHeight(&m, px));  // as ImGui computes it
    if (!stbtt_GetCodepointBox(&ic, 0xE3C6, &x0, &y0, &x1, &y1)) return px * 0.25f;  // crop_square: the design grid
    return px * 0.5f - ascent + float(y0 + y1) * 0.5f * stbtt_ScaleForPixelHeight(&ic, ipx);
}

void applyUiStyle() {
    ImGuiIO& io = ImGui::GetIO();
    ImGuiStyle& st = ImGui::GetStyle();
    st = T.style;
    st.ScaleAllSizes(A.ui);
    io.Fonts->Clear();
    ImFontConfig cfg;
    cfg.OversampleH = std::clamp(S.uiOversample, 1, 4);
    cfg.OversampleV = 1;
    cfg.PixelSnapH = S.uiPixelSnap != 0;
    cfg.RasterizerMultiply = std::clamp(S.uiRasterMul, 0.3f, 3.f);
    // Latin, general punctuation, arrows, box drawing and geometric shapes (toolbar symbols)
    static const ImWchar ranges[] = {0x0020, 0x00FF, 0x2000, 0x206F, 0x2190, 0x21FF, 0x2500, 0x25FF, 0};
    float px = (S.uiFontPx > 0 ? S.uiFontPx : T.fontPx) * A.ui * A.fbScale;
    const char* path = !S.uiFont.empty() ? S.uiFont.c_str() : renderFontPath(false);
    if (!io.Fonts->AddFontFromFileTTF(path, px, &cfg, ranges)) io.Fonts->AddFontDefault();
    // icons merged into the same font: one atlas, the theme's text color, same scaling
    ImFontConfig ic;
    ic.MergeMode = true;
    ic.FontDataOwnedByAtlas = false;
    ic.PixelSnapH = true;
    ic.GlyphMinAdvanceX = px * 1.2f;  // square icons
    ic.GlyphOffset = ImVec2(0, std::round(iconOffsetY(io.Fonts->Sources.back(), px, px * 1.2f)));
    static const ImWchar iconRanges[] = {ICON_RANGES};
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(fc_icon_font), int(fc_icon_font_end - fc_icon_font), px * 1.2f, &ic, iconRanges);
    io.FontGlobalScale = 1.f / A.fbScale;  // fonts are rasterized at framebuffer resolution
    ImGui_ImplOpenGL3_DestroyFontsTexture();
    ImGui_ImplOpenGL3_CreateFontsTexture();
}

// ---------------------------------------------------------------- text editing
// In place: the box on the canvas shows the text as it will look (tags hidden), with a caret and selection drawn
// over it. The editor works on RichText (doc.h, plain text + styles) and writes its markup into the box on every
// change. A small bar next to the box holds the formatting buttons.

namespace {

struct Editor {
    RichText rt;
    size_t cur = 0, anchor = 0;  // byte offsets; the selection is between them
    RichStyle typing;            // style for the next typed text when set by B / Color / Size without a selection
    bool typingSet = false, dragging = false, lastTyped = false;
    float goalX = NAN;           // Up / Down keep this x
    std::vector<Caret> carets;   // per codepoint, from the renderer's layout
    std::vector<size_t> cps;     // byte offset of each codepoint
    std::vector<std::pair<RichText, size_t>> undo, redo;
} E;

size_t selA() { return std::min(E.cur, E.anchor); }
size_t selB() { return std::max(E.cur, E.anchor); }

void layoutCarets() {
    E.cps.clear();
    for (size_t i = 0; i < E.rt.text.size(); i++)
        if ((static_cast<unsigned char>(E.rt.text[i]) & 0xC0) != 0x80) E.cps.push_back(i);
    renderCarets(A.doc, uint32_t(A.editBox), E.carets);
}

size_t cpIndex(size_t pos) { return size_t(std::lower_bound(E.cps.begin(), E.cps.end(), pos) - E.cps.begin()); }
size_t cpPos(size_t k) { return k < E.cps.size() ? E.cps[k] : E.rt.text.size(); }
Caret caretOf(size_t pos) { return E.carets.empty() ? Caret{} : E.carets[std::min(cpIndex(pos), E.carets.size() - 1)]; }
size_t prevPos(size_t p) { size_t k = cpIndex(p); return k ? cpPos(k - 1) : 0; }
size_t nextPos(size_t p) { return p < E.rt.text.size() ? cpPos(cpIndex(p) + 1) : p; }
bool spaceAt(size_t p) { return p < E.rt.text.size() && (E.rt.text[p] == ' ' || E.rt.text[p] == '\n' || E.rt.text[p] == '\t'); }
size_t wordLeft(size_t p) {
    while (p > 0 && spaceAt(p - 1)) p--;
    while (p > 0 && !spaceAt(p - 1)) p--;
    return p;  // stops after a space byte, so on a codepoint boundary
}
size_t wordRight(size_t p) {
    size_t n = E.rt.text.size();
    while (p < n && !spaceAt(p)) p++;
    while (p < n && spaceAt(p)) p++;
    return p;
}

// Nearest caret stop to a box-relative point: the closest line first, then the closest x.
size_t posAt(float x, float y) {
    size_t best = 0;
    float bd = INFINITY, bx = INFINITY;
    for (size_t k = 0; k < E.carets.size(); k++) {
        const Caret& c = E.carets[k];
        float dy = y < c.y ? c.y - y : y > c.y + c.h ? y - c.y - c.h : 0, dx = std::fabs(x - c.x);
        if (dy < bd - 1e-4f || (dy <= bd + 1e-4f && dx < bx)) bd = dy, bx = dx, best = k;
    }
    return cpPos(best);
}

// Stop on the visual line above (dir -1) or below (+1) closest to x; pos itself when there is none.
size_t verticalPos(size_t pos, int dir, float x) {
    Caret c = caretOf(pos);
    float target = NAN;
    for (const Caret& o : E.carets)
        if (dir < 0 ? o.y < c.y - 1e-3f && !(o.y <= target) : o.y > c.y + 1e-3f && !(o.y >= target)) target = o.y;
    if (std::isnan(target)) return dir < 0 ? 0 : E.rt.text.size();
    return posAt(x, target + 1e-3f);
}

size_t lineEdge(size_t pos, bool end) {  // start or end of the visual line
    float y = caretOf(pos).y;
    size_t k = cpIndex(pos);
    if (end) while (k + 1 < E.carets.size() && E.carets[k + 1].y == y) k++;
    else while (k > 0 && E.carets[k - 1].y == y) k--;
    return cpPos(k);
}

void snapshot(bool typing) {
    if (!(typing && E.lastTyped)) {
        E.undo.emplace_back(E.rt, E.cur);
        if (E.undo.size() > 300) E.undo.erase(E.undo.begin());
        E.redo.clear();
    }
    E.lastTyped = typing;
}

void commit() {  // the box shows the change at once
    Doc& d = A.doc;
    std::string m = E.rt.markup();
    if (m != d.texts[A.editBox]) {
        d.texts[A.editBox] = std::move(m);
        d.touchBox(uint32_t(A.editBox), T_LAYOUT | T_BOUNDS);
        A.liveEdits++;
    }
    layoutCarets();
}

RichStyle styleForTyping() {
    if (E.typingSet) return E.typing;
    const RichText& r = E.rt;
    size_t p = selA();
    if (p > 0 && r.text[p - 1] != '\n') return r.style[p - 1];
    if (p < r.text.size() && r.text[p] != '\n') return r.style[p];
    return RichStyle{};
}

void moveTo(size_t p, bool extend) {
    E.cur = p;
    if (!extend) E.anchor = p;
    E.typingSet = false, E.lastTyped = false;
    E.goalX = NAN;
}

void replaceSel(const std::string& s, bool typing) {
    snapshot(typing);
    RichStyle st = styleForTyping();
    size_t a = selA();
    E.rt.erase(a, selB());
    E.rt.insert(a, s, st);
    E.cur = E.anchor = a + s.size();
    E.goalX = NAN;
    commit();
}

void eraseRange(size_t a, size_t b) {
    if (a >= b) return;
    snapshot(false);
    E.rt.erase(a, b);
    E.cur = E.anchor = a;
    E.typingSet = false, E.goalX = NAN;
    commit();
}

// Applies f to the style of the selected text, or to the style of the next typed text when nothing is selected.
template <class F> void restyle(F&& f) {
    if (selA() == selB()) {
        E.typing = styleForTyping();
        f(E.typing);
        E.typingSet = true;
        return;
    }
    snapshot(false);
    for (size_t i = selA(); i < selB(); i++) f(E.rt.style[i]);
    commit();
}

void toggleBold() {
    bool all = true;
    for (size_t i = selA(); i < selB(); i++) all &= E.rt.text[i] == '\n' || E.rt.style[i].bold;
    if (selA() == selB()) all = styleForTyping().bold;
    restyle([&](RichStyle& s) { s.bold = !all; });
}

void alignLines(uint8_t al) {  // the lines the selection touches; al = AL_* + 1, 0 = the box's alignment
    snapshot(false);
    size_t l0 = E.rt.lineOf(selA()), l1 = E.rt.lineOf(selB() > selA() ? selB() - 1 : selB());
    for (size_t l = l0; l <= l1 && l < E.rt.align.size(); l++) E.rt.align[l] = al;
    commit();
}

std::string selectedText() { return E.rt.text.substr(selA(), selB() - selA()); }

void undoStep(bool redo) {
    auto& from = redo ? E.redo : E.undo;
    auto& to = redo ? E.undo : E.redo;
    if (from.empty()) return;
    to.emplace_back(E.rt, E.cur);
    E.rt = std::move(from.back().first);
    E.cur = E.anchor = std::min(from.back().second, E.rt.text.size());
    from.pop_back();
    E.lastTyped = false;
    commit();
}

void editKeys() {
    ImGuiIO& io = ImGui::GetIO();
    auto key = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, true); };
    bool ctrl = io.KeyCtrl, shift = io.KeyShift;
    std::string typed;  // Ctrl combinations bring no characters; text typed just before one arrives with Ctrl down
    for (ImWchar c : io.InputQueueCharacters)
        if (c >= 32 && c != 127) {
            char u[5] = {};
            ImTextCharToUtf8(u, c);
            typed += u;
        }
    if (!typed.empty()) replaceSel(typed, true);
    size_t n = E.rt.text.size();
    if (ctrl && key(ImGuiKey_N)) return kbNewBox(A.editBox);
    if (ctrl && key(ImGuiKey_E)) return kbLink(false, A.editBox);
    if (ctrl && key(ImGuiKey_L)) return kbLink(true, A.editBox);
    if (ctrl && shift && key(ImGuiKey_A)) return kbArrow(A.editBox, true);
    if (key(ImGuiKey_Enter) || key(ImGuiKey_KeypadEnter)) {
        if (shift || ctrl) replaceSel("\n", false);
        else return finishEdit();
    } else if (key(ImGuiKey_Escape)) {
        return cancelEdit();
    } else if (key(ImGuiKey_Backspace)) {
        if (selA() != selB()) eraseRange(selA(), selB());
        else eraseRange(ctrl ? wordLeft(E.cur) : prevPos(E.cur), E.cur);
    } else if (key(ImGuiKey_Delete)) {
        if (selA() != selB()) eraseRange(selA(), selB());
        else eraseRange(E.cur, ctrl ? wordRight(E.cur) : nextPos(E.cur));
    } else if (key(ImGuiKey_LeftArrow)) {
        moveTo(ctrl ? wordLeft(E.cur) : !shift && selA() != selB() ? selA() : prevPos(E.cur), shift);
    } else if (key(ImGuiKey_RightArrow)) {
        moveTo(ctrl ? wordRight(E.cur) : !shift && selA() != selB() ? selB() : nextPos(E.cur), shift);
    } else if (key(ImGuiKey_UpArrow) || key(ImGuiKey_DownArrow)) {
        float g = std::isnan(E.goalX) ? caretOf(E.cur).x : E.goalX;
        moveTo(verticalPos(E.cur, key(ImGuiKey_UpArrow) ? -1 : 1, g), shift);
        E.goalX = g;
    } else if (key(ImGuiKey_Home)) {
        moveTo(ctrl ? 0 : lineEdge(E.cur, false), shift);
    } else if (key(ImGuiKey_End)) {
        moveTo(ctrl ? n : lineEdge(E.cur, true), shift);
    } else if (ctrl && key(ImGuiKey_A)) {
        E.anchor = 0, E.cur = n;
    } else if (ctrl && (key(ImGuiKey_C) || key(ImGuiKey_X)) && selA() != selB()) {
        ImGui::SetClipboardText(selectedText().c_str());
        if (ImGui::IsKeyPressed(ImGuiKey_X)) eraseRange(selA(), selB());
    } else if (ctrl && key(ImGuiKey_V)) {
        const char* c = ImGui::GetClipboardText();
        std::string t = c ? c : "";
        t.erase(std::remove(t.begin(), t.end(), '\r'), t.end());
        if (!t.empty() && t.size() < (1u << 20)) replaceSel(t, false);
    } else if (ctrl && key(ImGuiKey_B)) {
        toggleBold();
    } else if (ctrl && (key(ImGuiKey_Y) || (shift && key(ImGuiKey_Z)))) {
        undoStep(true);
    } else if (ctrl && key(ImGuiKey_Z)) {
        undoStep(false);
    }
}

void formatBar(const Pane& pn, ImVec2 p0, ImVec2 p1) {
    float fs = ImGui::GetFontSize();
    float top = pn.y / A.fbScale, bottom = (pn.y + pn.view.h) / A.fbScale, right = (pn.x + pn.view.w) / A.fbScale;
    float h = fs + 2 * ImGui::GetStyle().WindowPadding.y + 6 * A.ui;
    ImVec2 pos(p0.x, p0.y - h - 4);  // above the box; below it when there is no room
    if (pos.y < top) pos.y = p1.y + 4;
    pos.y = std::clamp(pos.y, top, std::max(top, bottom - h));
    pos.x = std::clamp(pos.x, pn.x / A.fbScale, std::max(pn.x / A.fbScale, right - 34 * fs));
    ImGui::SetNextWindowPos(pos);
    ImGui::Begin("##edit", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5 * A.ui, 2 * A.ui));
    if (iconButton(ICON_BOLD "##b")) toggleBold();
    tip("Bold the selected text (Ctrl+B)");
    ImGui::SameLine();
    static uint32_t pick = rgba(0xcc, 0x1a, 0x1a);
    if (iconButton(ICON_TEXT_COLOR "##color")) ImGui::OpenPopup("tcolor");
    tip("Color the selected text");
    if (ImGui::BeginPopup("tcolor")) {
        static const uint32_t PAL[] = {rgba(0, 0, 0), rgba(0x44, 0x44, 0x44), rgba(0x88, 0x88, 0x88), rgba(255, 255, 255),
                                       rgba(0xc0, 0, 0), rgba(0xe0, 0x6c, 0), rgba(0xd4, 0xa0, 0), rgba(0x1e, 0x8e, 0x3e),
                                       rgba(0, 0x7a, 0x87), rgba(0x1a, 0x73, 0xe8), rgba(0x5e, 0x35, 0xb1), rgba(0xc2, 0x18, 0x5b)};
        for (int i = 0; i < 12; i++) {
            float f[3];
            toF3(PAL[i], f);
            if (i % 6) ImGui::SameLine();
            ImGui::PushID(i);
            if (ImGui::ColorButton("##p", ImVec4(f[0], f[1], f[2], 1))) restyle([&](RichStyle& s) { s.color = PAL[i]; }), ImGui::CloseCurrentPopup();
            ImGui::PopID();
        }
        colorPicker(pick);
        if (ImGui::Button("Apply")) restyle([&](RichStyle& s) { s.color = pick; }), ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ImGui::Button("Box color")) restyle([](RichStyle& s) { s.color = 0; }), ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (iconButton(ICON_TEXT_SIZE "##size")) ImGui::OpenPopup("tsize");
    tip("Size of the selected text");
    if (ImGui::BeginPopup("tsize")) {
        if (ImGui::Selectable("Box size")) restyle([](RichStyle& s) { s.size = 0; });
        for (float sz : SIZES) {
            char lb[16];
            snprintf(lb, sizeof lb, "%g", double(sz));
            if (ImGui::Selectable(lb)) restyle([&](RichStyle& s) { s.size = sz; });
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    static const char* AL[] = {ICON_AL_LEFT "##l", ICON_AL_CENTER "##c", ICON_AL_RIGHT "##r"};
    static const char* ALT[] = {"These lines left (e.g. text under a centered heading)", "These lines centered", "These lines right"};
    static const uint8_t ALV[] = {AL_LEFT + 1, AL_CENTER + 1, AL_RIGHT + 1};
    for (int i = 0; i < 3; i++) {
        ImGui::SameLine();
        if (iconButton(AL[i])) alignLines(ALV[i]);
        tip(ALT[i]);
    }
    ImGui::SameLine();
    if (iconButton(ICON_CLEAR "##x")) alignLines(0);
    tip("These lines follow the box alignment again");
    ImGui::SameLine();
    ImGui::TextDisabled("Enter: done  Shift+Enter: new line  Esc: cancel");
    ImGui::PopStyleVar();
    ImGui::End();
}

}  // namespace

void finishEdit() {
    if (A.editBox < 0) return;
    int b = A.editBox;
    A.editBox = -1;
    A.editEndFrame = ImGui::GetFrameCount();
    E.dragging = false;
    Doc& d = A.doc;
    if (size_t(b) >= d.boxes.size() || !(d.boxes[b].flags & F_ALIVE) || d.texts[b] == A.editOrig) return;
    // one undo step for the whole edit: snapshot the original text, then put the new text back
    std::string text = std::move(d.texts[b]);
    d.texts[b] = A.editOrig;
    d.beginUndo("text");
    d.saveBox(uint32_t(b));
    d.texts[b] = std::move(text);
    d.touchBox(uint32_t(b), T_LAYOUT | T_BOUNDS);
    d.endUndo();
}

void cancelEdit() {
    if (A.editBox < 0) return;
    Doc& d = A.doc;
    if (size_t(A.editBox) < d.boxes.size() && d.texts[A.editBox] != A.editOrig) {
        d.texts[A.editBox] = A.editOrig;
        d.touchBox(uint32_t(A.editBox), T_LAYOUT | T_BOUNDS);
    }
    A.editBox = -1;
    A.editEndFrame = ImGui::GetFrameCount();
    E.dragging = false;
}

void startEdit(int b) {
    finishEdit();
    if (b < 0 || (A.doc.boxes[b].flags & F_LOCKED)) return;
    A.editBox = b;
    A.editPane = A.cur;
    A.editOrig = A.doc.texts[b];
    E = Editor{};
    E.rt = RichText::parse(A.editOrig);
    E.cur = E.anchor = E.rt.text.size();  // caret at the end
    layoutCarets();
}

void editType(const std::string& s) {
    if (A.editBox >= 0 && !s.empty()) replaceSel(s, true);
}

bool editHit(float mx, float my) {
    if (A.editBox < 0 || A.cur != A.editPane) return false;
    const Box& b = A.doc.boxes[A.editBox];
    float wx, wy, m = 4 * A.dpr / float(P().view.zoom);
    toWorld(mx, my, wx, wy);
    return wx >= b.x - m && wx <= b.x + b.w + m && wy >= b.y - m && wy <= b.y + b.h + m;
}

void editPress(float mx, float my, bool shift, bool dbl) {
    const Box& b = A.doc.boxes[A.editBox];
    float wx, wy;
    toWorld(mx, my, wx, wy);
    size_t p = posAt(wx - b.x, wy - b.y);
    if (dbl) {  // select the word
        size_t a = p, e = p;
        while (a > 0 && !spaceAt(a - 1)) a--;
        while (e < E.rt.text.size() && !spaceAt(e)) e++;
        E.anchor = a, E.cur = e;
        return;
    }
    moveTo(p, shift);
    E.dragging = true;
}

void editMouse(float mx, float my) {
    if (!E.dragging || A.editBox < 0) return;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        E.dragging = false;
        return;
    }
    const Box& b = A.doc.boxes[A.editBox];
    float wx, wy;
    toWorld(mx, my, wx, wy);
    E.cur = posAt(wx - b.x, wy - b.y);
}

void editOverlay(ImDrawList* dl) {
    if (A.editBox < 0 || A.cur != A.editPane || E.carets.empty()) return;
    const Box& b = A.doc.boxes[A.editBox];
    ImVec2 o = toUi(b.x, b.y);
    float z = float(P().view.zoom) / A.fbScale;
    auto at = [&](const Caret& c, float dy) { return ImVec2(o.x + c.x * z, o.y + (c.y + dy) * z); };
    ImU32 selFill = (T.sel & ~IM_COL32_A_MASK) | (70u << IM_COL32_A_SHIFT);
    for (size_t k = cpIndex(selA()), e = cpIndex(selB()); k < e && k + 1 < E.carets.size(); k++) {
        const Caret &c = E.carets[k], &d = E.carets[k + 1];
        float x1 = d.y == c.y && d.x > c.x ? d.x : c.x + c.h * 0.3f;  // a newline or wrap shows as a small block
        dl->AddRectFilled(at(c, 0), ImVec2(o.x + x1 * z, o.y + (c.y + c.h) * z), selFill);
    }
    Caret c = caretOf(E.cur);
    ImVec2 c0 = at(c, 0), c1 = at(c, c.h);
    dl->AddLine(c0, c1, T.sel | IM_COL32_A_MASK, 1.5f * A.ui);
}

void editWindow() {
    Doc& d = A.doc;
    if (A.editBox < 0) return;
    if (size_t(A.editBox) >= d.boxes.size() || !(d.boxes[A.editBox].flags & F_ALIVE)) {
        A.editBox = -1;
        return;
    }
    if (d.texts[A.editBox] != E.rt.markup()) {  // changed from outside (undo, file reload): follow it
        E.rt = RichText::parse(d.texts[A.editBox]);
        E.cur = std::min(E.cur, E.rt.text.size()), E.anchor = std::min(E.anchor, E.rt.text.size());
    }
    layoutCarets();  // the box may have been resized or realigned
    int saved = A.cur;
    A.cur = std::min(A.editPane, A.nPanes - 1);
    const Box& b = d.boxes[A.editBox];
    ImVec2 p0 = toUi(b.x, b.y), p1 = toUi(b.x + b.w, b.y + b.h);
    const Pane& pn = P();
    A.cur = saved;
    formatBar(pn, p0, p1);
    bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (A.editBox >= 0 && !popup && !ImGui::IsAnyItemActive() && !ImGui::GetIO().WantTextInput) editKeys();
}

// ---------------------------------------------------------------- toolbar

namespace {

void properties() {
    Doc& d = A.doc;
    const std::vector<uint32_t>& sb = d.selBoxes();  // nothing below changes the selection
    const std::vector<uint32_t>& sa = d.selArrows();
    bool any = !sb.empty() || !sa.empty();
    const char* head = any ? "Selection:" : "New objects:";
    avoidTall(ImGui::CalcTextSize(head).x);  // starts the line below the title
    ImGui::TextDisabled("%s", head);
    const Box* fb = sb.empty() ? nullptr : &d.boxes[sb[0]];
    const Arrow* fa = sa.empty() ? nullptr : &d.arrows[sa[0]];
    uint32_t fill = fb ? fb->fill : d.def.fill, text = fb ? fb->textColor : d.def.textColor, line = fa ? fa->color : d.def.lineColor;
    float size = fb ? fb->fontSize : d.def.fontSize, width = fa ? fa->width : d.def.lineWidth;
    bool bold = fb ? (fb->flags & F_BOLD) != 0 : d.def.bold;
    uint32_t bflags = fb ? fb->flags : d.def.align;
    uint32_t heads = fa ? fa->flags : d.def.heads;

    ImGui::BeginDisabled(any && sb.empty());  // with a selection, controls edit it; otherwise new-object style
    iconLabel(ICON_FILL, "Fill color");
    if (colorSwatch("fill", fill, "Fill color")) {
        uint32_t c = fill;
        // a styled box keeps its fill alpha (the swatch picks RGB); it also decides the draw order in render.cpp
        any ? editBoxes("fill", T_GPU, [&](Box& b) { b.fill = boxStyle(b.flags) ? (c & 0xffffffu) | (b.fill & 0xff000000u) : c; })
            : (void(d.def.fill = c), void(S.boxFill = c == DEF_FILL ? "" : hexOf(c)), settingsChanged());
    }
    iconLabel(ICON_TEXT_COLOR, "Text color");
    if (colorSwatch("text", text, "Text color of the whole box. For part of the text use the editor's color button")) {
        uint32_t c = text;
        any ? editBoxes("text color", T_GPU, [&](Box& b) { b.textColor = c; }) : void(d.def.textColor = c);
    }
    iconLabel(ICON_TEXT_SIZE, "Text size", ImGui::GetFontSize() * 4.5f);
    if (sizeField("fsize", &size)) any ? editBoxes("font size", T_ALL, [&](Box& b) { b.fontSize = size; }) : void(d.def.fontSize = size);
    if (button(ICON_BOLD "##bold", "Bold, the whole box. Part of the text: the editor's B or Ctrl+B", true, bold)) {
        bold = !bold;
        any ? editBoxes("bold", T_GPU | T_LAYOUT, [&](Box& b) { b.flags = bold ? b.flags | F_BOLD : b.flags & ~F_BOLD; }) : void(d.def.bold = bold);
    }
    auto alignBtn = [&](const char* label, uint32_t shift, uint32_t v, const char* t) {
        bool on = ((bflags >> shift) & 3) == v;
        if (button(label, t, true, on)) {
            auto f = [&](Box& b) { b.flags = (b.flags & ~(3u << shift)) | v << shift; };
            if (any) editBoxes("align", T_LAYOUT, f);
            else d.def.align = (d.def.align & ~(3u << shift)) | v << shift;
        }
    };
    sep();
    alignBtn(ICON_AL_LEFT "##al", ALIGN_SHIFT, AL_LEFT, "Text left");
    alignBtn(ICON_AL_CENTER "##ac", ALIGN_SHIFT, AL_CENTER, "Text centered");
    alignBtn(ICON_AL_RIGHT "##ar", ALIGN_SHIFT, AL_RIGHT, "Text right");
    alignBtn(ICON_VA_TOP "##vt", VALIGN_SHIFT, VA_TOP, "Text at the top");
    alignBtn(ICON_VA_MIDDLE "##vm", VALIGN_SHIFT, VA_MIDDLE, "Text in the middle");
    alignBtn(ICON_VA_BOTTOM "##vb", VALIGN_SHIFT, VA_BOTTOM, "Text at the bottom");
    ImGui::EndDisabled();
    flow(ICON_ARRANGE);
    ImGui::BeginDisabled(d.nSelBoxes < 2);
    if (iconButton(ICON_ARRANGE "##arrange")) ImGui::OpenPopup("arrange");
    ImGui::EndDisabled();
    tip("Arrange: align or distribute the selected boxes");
    if (ImGui::BeginPopup("arrange")) {
        const char* ops[] = {"Align left edges", "Align centers", "Align right edges", "Align top edges", "Align middles",
                             "Align bottom edges", "Distribute horizontally", "Distribute vertically", "Same size (largest)"};
        for (int i = 0; i < 9; i++)
            if (ImGui::Selectable(ops[i])) finishEdit(), arrange(i);
        ImGui::EndPopup();
    }
    sep();
    ImGui::BeginDisabled(any && sa.empty());
    iconLabel(ICON_LINE_COLOR, "Line color");
    if (colorSwatch("line", line, "Line color")) {
        uint32_t c = line;
        any ? editArrows("line color", T_GPU, [&](Arrow& a) { a.color = c; }) : void(d.def.lineColor = c);
    }
    iconLabel(ICON_LINE_WIDTH, "Line width", ImGui::GetFontSize() * 4.f);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 3.5f);
    bool wch = ImGui::DragFloat("##width", &width, 0.05f, 0.25f, 50.f, "%.2f");
    wch |= wheelAdjust(width, 0.25f, 0.25f, 50.f);
    tip("Line width: drag, double-click to type, or scroll the wheel over it");
    if (wch) {
        width = std::clamp(width, 0.25f, 50.f);
        any ? editArrows("line width", T_GPU | T_BOUNDS, [&](Arrow& a) { a.width = width, Doc::finishArrow(a); })
            : (void(d.def.lineWidth = S.arrowWidth = width), settingsChanged());
    }
    bool h0 = heads & F_HEAD0, h1 = heads & F_HEAD1;
    if (headButton(true, h0, "Arrowhead at the start. Right-click near an end of a selected arrow toggles that end")) setHeads(F_HEAD0, !h0);
    if (headButton(false, h1, "Arrowhead at the end")) setHeads(F_HEAD1, !h1);
    ImGui::EndDisabled();
}

}  // namespace

namespace {

// Minimize / maximize-restore / close.
void windowButtons(ImVec2 pos, float bw) {
    ImGui::SetCursorPos(pos);
    bool maxed = SDL_GetWindowFlags(A.win) & SDL_WINDOW_MAXIMIZED;
    if (ImGui::Button(ICON_MINIMIZE "##min", ImVec2(bw, 0))) SDL_MinimizeWindow(A.win);
    tip("Minimize");
    ImGui::SameLine();
    if (ImGui::Button(maxed ? ICON_RESTORE "##max" : ICON_MAXIMIZE "##max", ImVec2(bw, 0))) maxed ? SDL_RestoreWindow(A.win) : SDL_MaximizeWindow(A.win);
    tip(maxed ? "Restore (F11: full screen)" : "Maximize (F11: full screen)");
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.2f, 0.2f, 1));
    if (ImGui::Button(ICON_CLOSE "##close", ImVec2(bw, 0))) request(Act::Quit);
    ImGui::PopStyleColor();
    tip("Close");
}

}  // namespace

void toolbar() {
    ImGuiIO& io = ImGui::GetIO();
    Doc& d = A.doc;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x, 0));
    ImGui::Begin("##toolbar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    // window buttons go at the right end of the first line (there is no title bar); drawn last, see windowButtons()
    float bw = ImGui::GetFrameHeight() * 1.4f, sp = ImGui::GetStyle().ItemSpacing.x;
    float right = S.titleBar ? 0.f : bw * 3 + sp * 3;
    ImVec2 start = ImGui::GetCursorPos();
    flowY = start.y, flowReserve = right + 60 * A.ui, tall = {0, 0, 0, -1};
    if (button(ICON_NEW "##new", "New file")) request(Act::New);
    if (button(ICON_OPEN "##open", "Open  Ctrl+O (or drop a file on the window)")) request(Act::Open);
    ImGui::SameLine(0, 1);
    if (ImGui::Button(ICON_DROPDOWN "##recent")) ImGui::OpenPopup("recent");
    tip("Recent files");
    if (ImGui::BeginPopup("recent")) {
        size_t a = 0;
        int n = 0;
        while (a < S.recent.size()) {
            size_t e = S.recent.find('\n', a);
            std::string f = S.recent.substr(a, e == std::string::npos ? std::string::npos : e - a);
            a = e == std::string::npos ? S.recent.size() : e + 1;
            if (f.empty()) continue;
            n++;
            if (ImGui::Selectable(f.c_str())) A.openArg = f, request(Act::Open);
        }
        if (!n) ImGui::TextDisabled("no recent files");
        ImGui::EndPopup();
    }
    if (button(ICON_SAVE "##save", "Save  Ctrl+S")) save();
    if (button(ICON_SAVE_AS "##saveas", "Save as  Ctrl+Shift+S")) finishEdit(), startDialog(1, Act::None);
    if (button(ICON_EXPORT "##export", "Export image: PNG, JPG, BMP or TGA, scale, antialiasing, whole diagram or view", true, A.showExport))
        A.showExport = !A.showExport;
    sep();
    auto toolBtn = [](const char* label, Tool t, const char* tipText) {
        if (button(label, tipText, true, A.tool == t)) A.tool = t;
    };
    toolBtn(ICON_SELECT "##select", Tool::Select, "Select  V or Esc. Drag empty canvas to select an area, Ctrl/Shift+click to add or remove");
    toolBtn(ICON_BOX "##box", Tool::Box, "Box  R. Drag to draw, click for the default size. Double-click empty canvas also adds a box");
    toolBtn(ICON_ARROW "##arrow", Tool::Arrow, "Arrow  A. Drag from box to box. Select an arrow to drag its ends and curve handles");
    sep();
    if (button(ICON_UNDO "##undo", "Undo  Ctrl+Z", d.canUndo())) doUndo();
    if (button(ICON_REDO "##redo", "Redo  Ctrl+Y / Ctrl+Shift+Z", d.canRedo())) doRedo();
    sep();
    bool sel = d.nSelBoxes + d.nSelArrows > 0;
    if (button(ICON_GROUP "##group", "Group  Ctrl+G", d.nSelBoxes + d.nSelArrows > 1)) finishEdit(), d.groupSelected();
    if (button(ICON_UNGROUP "##ungroup", "Ungroup  Ctrl+Shift+G", sel)) finishEdit(), d.ungroupSelected();
    if (button(ICON_LOCK "##lock", "Lock  Ctrl+Shift+L toggles. Locked objects cannot be moved, resized, edited or deleted", sel)) finishEdit(), d.lockSelected(true);
    if (button(ICON_UNLOCK "##unlock", "Unlock  Ctrl+Shift+L", sel)) finishEdit(), d.lockSelected(false);
    {  // Delete: two lines tall (a big target); the items of the next line flow around it
        const char* lbl = ICON_DELETE " Delete##delete";
        flow(lbl);
        ImVec2 p = ImGui::GetCursorPos();
        float h = ImGui::GetFrameHeight() * 2 + ImGui::GetStyle().ItemSpacing.y;
        ImGui::BeginDisabled(!sel);
        bool del = iconButton(lbl, ImVec2(0, h), sel);
        ImGui::EndDisabled();
        tip("Delete the selection  Del");
        tall = {p.x, p.y, p.x + ImGui::GetItemRectSize().x, p.y + h};
        ImGui::GetCurrentWindow()->DC.PrevLineSize.y = ImGui::GetFrameHeight();  // its line stays one line tall
        if (del) finishEdit(), d.deleteSelected();
    }
    sep();
    toggle(ICON_SNAP "##snap", &S.snap, "Snap to grid  G. Hold Alt while dragging to place freely");
    flow("0000");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 3);
    if (ImGui::DragFloat("##gridsize", &S.gridSize, 0.5f, 1.f, 1000.f, "%.0f") || wheelAdjust(S.gridSize, 5, 1, 1000))
        S.gridSize = std::clamp(S.gridSize, 1.f, 1000.f), settingsChanged();
    tip("Grid size (wheel changes it)");
    toggle(ICON_GRID "##grid", &S.grid, "Show grid");
    toggle(ICON_ALIGN "##align", &S.snapAlign, "Snap to align: while dragging, edges and centers snap to other boxes (pink guides)");
    toggle(ICON_MAGNET "##magnet", &S.magnet, "Magnet: arrow ends attach to boxes near them (side midpoints; hold Shift for any point of the edge)");
    sep();
    if (button(ICON_FIT "##fit", "Fit  F or Home: everything in the view. Ctrl+wheel or pinch zooms, wheel scrolls, middle/right drag pans")) fit();
    if (button(A.split == 2 ? ICON_SPLIT_H "##split" : ICON_SPLIT "##split", "Split  Ctrl+\\: one view / side by side / stacked, all on the same document", true, A.split != 0))
        setSplit(A.split == 0 ? 1 : A.split == 1 ? 2 : 0);
    if (button(ICON_FIND "##find", "Find  Ctrl+F", true, A.showFind)) A.showFind = !A.showFind, A.findFocus = A.showFind;
    sep();
    if (button(ICON_STATS "##stats", "Stats: frame rate, work per second, frame cap", true, A.showStats)) A.showStats = !A.showStats;
    if (button(ICON_EFFI "##effi", "Effi, efficiency: trade quality for speed, profiles", true, A.showEffi)) A.showEffi = !A.showEffi;
    if (button(ICON_SETTINGS "##settings", "Settings", true, A.showSettings)) A.showSettings = !A.showSettings;
    if (button(ICON_HELP "##help", "Help  F1", true, A.showHelp)) A.showHelp = !A.showHelp;
    if (button(ICON_STRESS "##stress", "Stress test: replace the document with N boxes and N arrows")) A.askStress = true;
    // document title in the free space: it also moves the window (there is no title bar)
    ImGui::SameLine();
    std::string title = (A.path.empty() ? std::string("untitled") : A.path.substr(A.path.find_last_of('/') + 1)) + (d.modified ? " *" : "");
    ImVec2 c = ImGui::GetCursorPos();
    float avail = ImGui::GetWindowWidth() - c.x - ImGui::GetStyle().WindowPadding.x - (c.y <= flowY + 0.5f ? right : 0.f);
    A.dragRect = {0, 0, 0, 0};
    if (avail > 20) {
        A.dragRect = {int(c.x), int(c.y), int(avail), int(ImGui::GetFrameHeight())};
        ImVec2 ts = ImGui::CalcTextSize(title.c_str());
        if (avail > ts.x + 8) ImGui::SetCursorPosX(c.x + (avail - ts.x) * 0.5f), ImGui::AlignTextToFramePadding(), ImGui::TextDisabled("%s", title.c_str());
        else ImGui::Dummy(ImVec2(avail, ImGui::GetFrameHeight()));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("%s\nDrag here to move the window", A.path.empty() ? "untitled" : A.path.c_str());
    } else {
        ImGui::NewLine();
    }
    flowY = -1;
    properties();
    if (!S.titleBar) windowButtons(ImVec2(ImGui::GetWindowWidth() - right, start.y), bw);
    A.uiTop = ImGui::GetWindowHeight() * A.fbScale;
    ImGui::End();
}

// ---------------------------------------------------------------- status bar and debug panel

namespace {

struct Rates {  // per second, refreshed once a second
    double t = 0;
    uint64_t frames = 0, redraws = 0, blits = 0, builds = 0, upload = 0;
    double work = 0, drawn = 0, glyphs = 0;
    double fps = 0, redrawsPs = 0, blitsPs = 0, buildsPs = 0, mbPs = 0, busy = 0, drawnPs = 0, glyphsPs = 0;
} R;

void trackRates() {
    double t = now();
    if (R.t == 0) R.t = t;
    static uint64_t lastRedraw[2] = {};
    for (int i = 0; i < A.nPanes; i++) {
        const RenderStats& rs = renderStats(A.pane[i].rv);
        if (rs.redraws != lastRedraw[i]) R.drawn += double(rs.boxes + rs.arrows), R.glyphs += double(rs.glyphs);
        lastRedraw[i] = rs.redraws;
    }
    R.work += A.workMs;
    if (t - R.t < 1) return;
    double dt = t - R.t;
    uint64_t redraws = 0, blits = 0, builds = 0;
    for (int i = 0; i < 2; i++) {
        const RenderStats& rs = renderStats(A.pane[i].rv);
        redraws += rs.redraws, blits += rs.blits, builds += rs.builds;
    }
    R.fps = double(A.frames - R.frames) / dt;
    R.redrawsPs = double(redraws - R.redraws) / dt, R.blitsPs = double(blits - R.blits) / dt, R.buildsPs = double(builds - R.builds) / dt;
    R.mbPs = double(renderUploadBytes() - R.upload) / dt / 1048576.0;
    R.busy = R.work / (dt * 10.0);  // percent of wall time spent working on frames
    R.drawnPs = R.drawn / dt, R.glyphsPs = R.glyphs / dt;
    R.frames = A.frames, R.redraws = redraws, R.blits = blits, R.builds = builds, R.upload = renderUploadBytes();
    R.work = R.drawn = R.glyphs = 0;
    R.t = t;
}

std::string human(double v) {
    char b[32];
    if (v >= 1e9) snprintf(b, sizeof b, "%.2fG", v / 1e9);
    else if (v >= 1e6) snprintf(b, sizeof b, "%.2fM", v / 1e6);
    else if (v >= 1e4) snprintf(b, sizeof b, "%.1fk", v / 1e3);
    else snprintf(b, sizeof b, "%.0f", v);
    return b;
}

void debugPanel() {
    ImGuiIO& io = ImGui::GetIO();
    float h = io.DisplaySize.y * 0.55f;
    ImGui::SetNextWindowPos(ImVec2(0, io.DisplaySize.y - A.uiBottom / A.fbScale), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowSize(ImVec2(std::min(io.DisplaySize.x, 720 * A.ui), h));
    ImGui::Begin("Debug info", &A.showDebug, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
    Doc& d = A.doc;
    auto section = [](const char* name) { return ImGui::CollapsingHeader(name, ImGuiTreeNodeFlags_DefaultOpen); };
    if (section("Frames")) {
        ImGui::Text("%.1f frames/s presented, last frame %.2f ms of work, CPU busy %.0f%% of the time", R.fps, A.workMs, R.busy);
        ImGui::Text("canvas: %.1f redraws/s, %.1f cached copies/s, %.1f culls/s, %.2f MB/s uploaded", R.redrawsPs, R.blitsPs, R.buildsPs, R.mbPs);
        ImGui::Text("drawn: %s objects/s, %s glyphs/s", human(R.drawnPs).c_str(), human(R.glyphsPs).c_str());
        ImGui::Text("cap %d fps%s, vsync %s; frames are drawn only when something changes", S.fps, S.fps ? "" : " (none)",
                    S.vsync == 1 ? "on" : S.vsync == 0 ? "off" : "adaptive");
    }
    if (section("Document")) {
        ImGui::Text("%zu boxes (%zu slots), %zu arrows (%zu slots), %zu + %zu selected", d.nBoxes, d.boxes.size(), d.nArrows, d.arrows.size(),
                    d.nSelBoxes, d.nSelArrows);
        ImGui::Text("undo: %zu steps, %.1f MB; edit version %llu, %s", d.undoSteps(), d.undoMemory() / 1048576.0,
                    (unsigned long long)d.editVersion, d.modified ? "unsaved changes" : "saved");
        ImGui::TextWrapped("file: %s", A.path.empty() ? "(untitled)" : A.path.c_str());
        int sb = singleBox(), sa = singleArrow();
        if (sb >= 0) {
            const Box& b = d.boxes[sb];
            ImGui::Text("box %d: %g,%g %gx%g fill %s text %s size %g flags 0x%x group %u", sb, b.x, b.y, b.w, b.h, hexColor(b.fill).c_str(),
                        hexColor(b.textColor).c_str(), b.fontSize, b.flags, d.boxGroup[sb]);
        }
        if (sa >= 0) {
            const Arrow& a = d.arrows[sa];
            ImGui::Text("arrow %d: %d->%d p0 %g,%g c0 %g,%g c1 %g,%g p1 %g,%g width %g trim %.4f..%.4f flags 0x%x", sa, a.from, a.to, a.p0x,
                        a.p0y, a.c0x, a.c0y, a.c1x, a.c1y, a.p1x, a.p1y, a.width, trimStart(a), trimEnd(a), a.flags);
        }
    }
    for (int i = 0; i < A.nPanes; i++) {
        char name[32];
        snprintf(name, sizeof name, "View %d", i + 1);
        if (!section(name)) continue;
        const Pane& pn = A.pane[i];
        const View& v = pn.view;
        double hw = v.w * 0.5 / v.zoom, hh = v.h * 0.5 / v.zoom;
        ImGui::Text("center %.6g, %.6g  zoom %.6g px/unit (%.4g%%)  canvas %dx%d px", v.cx, v.cy, v.zoom, v.zoom / A.dpr * 100, v.w, v.h);
        ImGui::Text("visible %.6g,%.6g .. %.6g,%.6g", v.cx - hw, v.cy - hh, v.cx + hw, v.cy + hh);
        if (i == A.cur) {
            float wx, wy;
            toWorld(io.MousePos.x * A.fbScale, io.MousePos.y * A.fbScale, wx, wy);
            ImGui::Text("mouse at %.6g, %.6g", wx, wy);
        }
        const RenderStats& rs = renderStats(pn.rv);
        ImGui::Text("last cull %.2f ms, GPU %.2f ms; drawing %s boxes, %s arrows, %zu heads, %s glyphs", rs.buildMs, rs.gpuMs, human(double(rs.boxes)).c_str(),
                    human(double(rs.arrows)).c_str(), rs.heads, human(double(rs.glyphs)).c_str());
        ImGui::TextUnformatted(renderDebug(pn.rv).c_str());
    }
    if (section("Quality")) {
        RenderParams p = renderParams();
        ImGui::Text("profile %s%s, lowered %.0f%% now (auto quality at %.0f%%)", profiles()[size_t(A.profile)].name.c_str(), A.qEdited ? " (edited)" : "",
                    A.level * 100, A.ctl.degrade * 100);
        ImGui::Text("in use: text from %.1f px, arrows as dots below %.1f px, heads from %.1f px, curves x%.2f, resolution x%.3g",
                    p.textMinPx, p.arrowPointPx, p.headMinPx, p.curveQuality, p.renderScale);
        ImGui::Text("supersampled text %s, borders %s, cache %s, %d cull threads", p.textSupersample ? "on" : "off", p.borders ? "on" : "off",
                    p.cache ? "on" : "off", p.threads);
    }
    if (section("System")) {
        ImGui::TextWrapped("%s (SDL video: %s)", renderInfo().c_str(), SDL_GetCurrentVideoDriver());
        ImGui::Text("display %s, UI scale %.2f, framebuffer scale %.2f, Xft.dpi scale %.2f, window %dx%d px", A.displayName.c_str(), A.ui,
                    A.fbScale, displayDpiScale(A.win), A.fbW, A.fbH);
        ImGui::Text("memory: %.0f MB in use, %.0f MB available", memRss() / 1048576.0, memAvailable() / 1048576.0);
        ImGui::TextUnformatted(platformInfo().c_str());
        ImGui::TextWrapped("settings: %s", settingsPath().c_str());
    }
    if (section("Backups")) ImGui::TextWrapped("%s", backupInfo().c_str());
    if (section("Messages")) {
        for (size_t i = A.log.size() > 40 ? A.log.size() - 40 : 0; i < A.log.size(); i++)
            ImGui::TextWrapped("%s  %s", A.log[i].first.c_str(), A.log[i].second.c_str());
    }
    ImGui::End();
}

}  // namespace

void statusBar() {
    trackRates();
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, io.DisplaySize.y), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x, 0));
    ImGui::Begin("##status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (T.icon[IG_RARE]) ImGui::PushStyleColor(ImGuiCol_Text, T.icon[IG_RARE]);
    if (ImGui::SmallButton(ICON_INFO "##info")) A.showDebug = !A.showDebug;
    if (T.icon[IG_RARE]) ImGui::PopStyleColor();
    tip("Debug info: frames, document, views, renderer, quality, system, backups, messages");
    ImGui::SameLine();
    const RenderStats& rs = renderStats(P().rv);
    ImGui::Text("%zu boxes, %zu arrows | selected %zu | zoom %.4g%% | %.0f fps | drawing %s boxes, %s arrows, %s glyphs | cull %.2f ms, gpu %.2f ms%s%s",
                A.doc.nBoxes, A.doc.nArrows, A.doc.nSelBoxes + A.doc.nSelArrows, P().view.zoom / A.dpr * 100, R.fps,
                human(double(rs.boxes)).c_str(), human(double(rs.arrows)).c_str(), human(double(rs.glyphs)).c_str(), rs.buildMs, rs.gpuMs,
                rs.canvasCached ? " (cached)" : "", A.level > 0 ? " | quality lowered" : "");
    if (!A.status.empty() && now() - A.statusT < 6) {
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(A.statusErr ? T.err : T.ok), "| %s", A.status.c_str());
    }
    A.uiBottom = ImGui::GetWindowHeight() * A.fbScale;
    ImGui::End();
    if (A.showDebug) debugPanel();
}

// ---------------------------------------------------------------- popups

void popups() {
    if (A.askUnsaved) ImGui::OpenPopup("Unsaved changes"), A.askUnsaved = false;
    if (A.askStress) ImGui::OpenPopup("Stress test"), A.askStress = false;
    if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Save changes to %s first?", A.path.empty() ? "the untitled diagram" : A.path.c_str());
        ImGui::TextDisabled("Discarded changes are still in the last backup: %s", backupDir().c_str());
        if (ImGui::Button("Save")) ImGui::CloseCurrentPopup(), save(A.pending);
        ImGui::SameLine();
        if (ImGui::Button("Discard changes")) ImGui::CloseCurrentPopup(), run(A.pending);
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup(), A.pending = Act::None, A.openArg.clear();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopupModal("Stress test", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Replace the document with a grid of N boxes and N arrows.");
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        ImGui::InputInt("N", &A.stressN, 10000, 100000);
        A.stressN = std::clamp(A.stressN, 1, 20000000);
        if (ImGui::Button("Generate")) ImGui::CloseCurrentPopup(), request(Act::Stress);
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------- windows

namespace {

// "(default: X)" in grey after the last control. Without text, X is the field's built-in value (a default-constructed
// Settings at the same offset; the field must be in the registry), shown as on/off when onOff.
void showDefault(const void* field, const char* text = nullptr, bool onOff = false) {
    static const Settings D{};
    std::string v = text ? text : "";
    if (!text)
        for (const SKey& k : settingKeys()) {
            if (k.ptr != field) continue;
            const void* dp = reinterpret_cast<const char*>(&D) + (static_cast<const char*>(field) - reinterpret_cast<const char*>(&S));
            char b[32];
            if (k.type == 'i') snprintf(b, sizeof b, "%d", *static_cast<const int*>(dp)), v = onOff ? (*static_cast<const int*>(dp) ? "on" : "off") : b;
            else if (k.type == 'f') snprintf(b, sizeof b, "%g", double(*static_cast<const float*>(dp))), v = b;
            else v = static_cast<const std::string*>(dp)->empty() ? "none" : *static_cast<const std::string*>(dp);
        }
    ImGui::SameLine();
    ImGui::TextDisabled("(default: %s)", v.c_str());
}

void fpsControls() {
    static const int CAPS[] = {1, 10, 15, 30, 60, 75, 120, 144, 165, 240, 0};
    char cur[32];
    snprintf(cur, sizeof cur, S.fps ? "%d fps" : "unlimited", S.fps);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    if (ImGui::BeginCombo("Max fps", cur)) {
        for (int c : CAPS) {
            char b[32];
            snprintf(b, sizeof b, c ? "%d fps" : "unlimited", c);
            if (ImGui::Selectable(b, S.fps == c)) S.fps = c, settingsChanged();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
    if (ImGui::InputInt("##fps", &S.fps, 0)) S.fps = std::clamp(S.fps, 0, 1000), settingsChanged();
    tip("Frame rate cap (0 = unlimited). Frames are drawn only while something changes, so idle costs nothing");
    showDefault(&S.fps);
    const char* vs[] = {"adaptive", "off", "on"};
    int vi = S.vsync + 1;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    if (ImGui::Combo("VSync", &vi, vs, 3)) S.vsync = vi - 1, settingsChanged();
    tip("Wait for the display refresh. Off: no wait, frames can tear; the fps cap still applies");
    {
        static const Settings D{};
        showDefault(nullptr, vs[D.vsync + 1]);
    }
}

// first-time positions, so the windows do not open on top of each other
void placeWindow(float fx, float fy, float px, float py) {
    ImGuiIO& io = ImGui::GetIO();
    float top = A.uiTop / A.fbScale + 30 * A.ui;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * fx, top + (io.DisplaySize.y - top) * fy), ImGuiCond_FirstUseEver, ImVec2(px, py));
}

void statsWindow() {
    placeWindow(1, 0, 1.05f, 0);
    if (!ImGui::Begin("Stats", &A.showStats, ImGuiWindowFlags_AlwaysAutoResize)) return ImGui::End();
    ImGui::Text("%.1f fps (frames presented in the last second; none while nothing changes)", R.fps);
    std::vector<float> h(A.frameHist.size());
    float worst = 0, sum = 0;
    for (size_t i = 0; i < h.size(); i++) h[i] = A.frameHist[(A.histPos + i) % h.size()], worst = std::max(worst, h[i]), sum += h[i];
    char ov[96];
    snprintf(ov, sizeof ov, "work per frame (last %zu frames): avg %.2f ms, worst %.2f ms", h.size(), h.empty() ? 0.0 : sum / h.size(), worst);
    ImGui::PlotLines("##ft", h.data(), int(h.size()), 0, ov, 0, std::max(worst * 1.1f, 16.7f), ImVec2(560 * A.ui, 80 * A.ui));
    ImGui::SeparatorText("Every second");
    ImGui::Text("%.1f frames, %.1f canvas redraws, %.1f cached copies, %.1f culls", R.fps, R.redrawsPs, R.blitsPs, R.buildsPs);
    ImGui::Text("%s objects and %s glyphs drawn, %.2f MB uploaded", human(R.drawnPs).c_str(), human(R.glyphsPs).c_str(), R.mbPs);
    ImGui::Text("CPU busy with frames %.0f%% of the time (last frame %.2f ms)", R.busy, A.workMs);
    ImGui::SeparatorText("Now");
    ImGui::Text("document: %s boxes, %s arrows, %zu selected", human(double(A.doc.nBoxes)).c_str(), human(double(A.doc.nArrows)).c_str(),
                A.doc.nSelBoxes + A.doc.nSelArrows);
    for (int i = 0; i < A.nPanes; i++) {
        const RenderStats& rs = renderStats(A.pane[i].rv);
        ImGui::Text("view %d: %s boxes (%s quads, %s sprites, %s in runs), %s arrows (%s curves, %s dots), %zu heads, %s glyphs", i + 1,
                    human(double(rs.boxes)).c_str(), human(double(rs.quads)).c_str(), human(double(rs.sprites)).c_str(),
                    human(double(rs.runBoxes)).c_str(), human(double(rs.arrows)).c_str(), human(double(rs.strips)).c_str(),
                    human(double(rs.points + rs.runArrows)).c_str(), rs.heads, human(double(rs.glyphs)).c_str());
        ImGui::Text("        cull %.2f ms, GPU %.2f ms", rs.buildMs, rs.gpuMs);
    }
    ImGui::Text("quality lowered %.0f%% (%s)", A.level * 100, profiles()[size_t(A.profile)].name.c_str());
    ImGui::SeparatorText("Frame rate");
    fpsControls();
    ImGui::End();
}

void effiWindow() {
    placeWindow(0, 0, -0.1f, 0);
    ImGui::SetNextWindowSize(ImVec2(560 * A.ui, 0), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Efficiency", &A.showEffi)) return ImGui::End();
    auto& ps = profiles();
    A.profile = std::clamp(A.profile, 0, int(ps.size()) - 1);
    std::string cur = ps[size_t(A.profile)].name + (A.qEdited ? " (edited)" : "");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
    if (ImGui::BeginCombo("Profile", cur.c_str())) {
        for (size_t i = 0; i < ps.size(); i++) {
            if (i > 0 && ps[i - 1].builtin && !ps[i].builtin) ImGui::Separator();
            std::string label = ps[i].name + (ps[i].builtin ? "   (built-in)" : "");
            if (ImGui::Selectable(label.c_str(), int(i) == A.profile)) {
                A.profile = int(i), A.q = ps[i].q, A.qEdited = false;
                S.effi = ps[i].name, settingsChanged();
            }
        }
        ImGui::EndCombo();
    }
    const Profile& pr = ps[size_t(A.profile)];
    std::string err;
    ImGui::SameLine();
    ImGui::BeginDisabled(pr.builtin || !A.qEdited);
    if (ImGui::Button("Save")) {
        ps[size_t(A.profile)].q = A.q, A.qEdited = false;
        if (!saveProfiles(err)) setStatus("saving profiles failed: " + err, true);
    }
    ImGui::EndDisabled();
    tip("Built-in profiles are read only: use Save as new");
    ImGui::SameLine();
    static char newName[64] = "";
    if (ImGui::Button("Save as new")) ImGui::OpenPopup("newprofile"), snprintf(newName, sizeof newName, "%s copy", pr.name.c_str());
    if (ImGui::BeginPopup("newprofile")) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool enter = ImGui::InputText("Name", newName, sizeof newName, ImGuiInputTextFlags_EnterReturnsTrue);
        if ((ImGui::Button("Create") || enter) && newName[0] && findProfile(newName) < 0) {
            ps.push_back({newName, A.q, false});
            A.profile = int(ps.size() - 1), A.qEdited = false, S.effi = newName, settingsChanged();
            if (!saveProfiles(err)) setStatus("saving profiles failed: " + err, true);
            ImGui::CloseCurrentPopup();
        }
        if (newName[0] && findProfile(newName) >= 0) ImGui::TextColored(ImVec4(0.8f, 0.2f, 0.2f, 1), "that name exists");
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(pr.builtin);
    if (ImGui::Button("Delete")) {
        ps.erase(ps.begin() + A.profile);
        A.profile = std::max(0, findProfile("Everyday")), A.q = ps[size_t(A.profile)].q, A.qEdited = false;
        S.effi = ps[size_t(A.profile)].name, settingsChanged();
        if (!saveProfiles(err)) setStatus("saving profiles failed: " + err, true);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!A.qEdited);
    if (ImGui::Button("Revert")) A.q = ps[size_t(A.profile)].q, A.qEdited = false;
    ImGui::EndDisabled();
    char lv[64];
    snprintf(lv, sizeof lv, "lowered %.0f%% now", A.level * 100);
    ImGui::ProgressBar(A.level, ImVec2(-1, 0), lv);
    ImGui::TextDisabled("Left = best quality. Auto quality moves the knobs toward their fast values when frames are slow.");
    ImGui::Separator();
    for (int k = 0; k < NQKNOBS; k++) {
        const QKnob& kn = QKNOBS[k];
        char* base = reinterpret_cast<char*>(&A.q) + kn.off;
        bool ch = false;
        if (k == 12) ImGui::SeparatorText("Auto quality");
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (kn.type == 'f') ch = ImGui::SliderFloat(kn.label, reinterpret_cast<float*>(base), kn.lo, kn.hi, "%.2f");
        else if (kn.type == 'i') ch = ImGui::SliderInt(kn.label, reinterpret_cast<int*>(base), int(kn.lo), int(kn.hi));
        else {
            bool b = *reinterpret_cast<int*>(base) != 0;
            ch = ImGui::Checkbox(kn.label, &b);
            *reinterpret_cast<int*>(base) = b;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            if (kn.fast >= 0) ImGui::SetTooltip("%s\nfastest value: %g", kn.help, double(kn.fast));
            else ImGui::SetTooltip("%s", kn.help);
        }
        A.qEdited |= ch;
    }
    ImGui::End();
}

std::vector<std::string> fontFiles() {
    static std::vector<std::string> v;
    if (!v.empty()) return v;
    std::vector<std::string> dirs = {"/usr/share/fonts/truetype"};
    for (size_t i = 0; i < dirs.size() && i < 200; i++) {
        DIR* d = opendir(dirs[i].c_str());
        if (!d) continue;
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n[0] == '.') continue;
            std::string p = dirs[i] + "/" + n;
            if (n.size() > 4 && (n.compare(n.size() - 4, 4, ".ttf") == 0 || n.compare(n.size() - 4, 4, ".otf") == 0)) v.push_back(p);
            else if (e->d_type == DT_DIR) dirs.push_back(p);
        }
        closedir(d);
    }
    std::sort(v.begin(), v.end());
    return v;
}

void settingsWindow() {
    placeWindow(0.45f, 0, 0.5f, 0);
    ImGui::SetNextWindowSize(ImVec2(600 * A.ui, 520 * A.ui), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Settings", &A.showSettings)) return ImGui::End();
    auto fslider = [](const char* label, float* v, float lo, float hi, const char* t, const char* fmt = "%.2f") {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
        bool ch = ImGui::SliderFloat(label, v, lo, hi, fmt);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.5f);
        char id[64];
        snprintf(id, sizeof id, "##n%s", label);
        ch |= ImGui::InputFloat(id, v, 0, 0, fmt);
        *v = std::clamp(*v, lo, hi);
        tip(t);
        if (ch) settingsChanged();
        showDefault(v);
        return ch;
    };
    auto cbox = [](const char* label, int* v, const char* t) {
        bool b = *v != 0;
        if (ImGui::Checkbox(label, &b)) *v = b, settingsChanged();
        tip(t);
        showDefault(v, nullptr, true);
    };
    auto islider = [](const char* label, int* v, int lo, int hi, const char* t) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
        bool ch = ImGui::SliderInt(label, v, lo, hi);
        if (ch) settingsChanged();
        if (t) tip(t);
        showDefault(v);
        return ch;
    };
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("View")) {
            cbox("Rulers", &S.rulers, "Rulers on the top and left edge of every view (labels at least every ~90 px)");
            cbox("Grid", &S.grid, "Show the grid");
            cbox("Snap to grid", &S.snap, "G toggles; hold Alt while dragging to place freely");
            fslider("Grid size", &S.gridSize, 1, 200, "World units between grid lines", "%.0f");
            cbox("Snap to align", &S.snapAlign, "While moving, resizing or drawing, edges and centers snap to other boxes in view");
            cbox("Magnet", &S.magnet, "Arrow ends attach to boxes. Shift while dragging an end: any point of the edge");
            fslider("Magnet reach (px)", &S.magnetPx, 0, 48, "An arrow end this close to a box attaches to it", "%.0f");
            static bool widthPending = false;  // applied on release: one undo step, not one per drag frame
            widthPending |= fslider("Arrow width", &S.arrowWidth, 0.25f, 20, "Width of every arrow (locked ones keep theirs) and of new arrows. Undo restores");
            if (widthPending && !ImGui::IsAnyItemActive()) widthPending = false, setAllArrowWidths(S.arrowWidth);
            fslider("Arrow thickness on screen x", &S.arrowWidthScale, 0.1f, 10, "Multiplies the width of every arrow on screen only (files keep their widths), e.g. for a far away TV");
            fslider("Thinnest arrow (px)", &S.minLinePx, 0.25f, 6, "Arrows are never drawn thinner than this when zoomed out");
            // box colors for the whole document: background of the boxes that have the default one, and all borders
            uint32_t fill = A.doc.def.fill;
            if (colorSwatch("boxfill", fill, "Background of every box that has the default background, and of new boxes. Undo restores"))
                setAllBoxFills(fill);
            ImGui::SameLine();
            ImGui::TextUnformatted("Box background");
            ImGui::SameLine();
            ImGui::BeginDisabled(A.doc.def.fill == DEF_FILL);
            if (ImGui::Button("Reset##fill")) setAllBoxFills(DEF_FILL);
            ImGui::EndDisabled();
            showDefault(nullptr, hexColor(DEF_FILL).c_str());
            uint32_t border = 0;
            bool autoBorder = S.boxBorder.empty() || !parseHexColor(S.boxBorder, border);
            if (autoBorder) border = rgba(0x79, 0x80, 0x89);
            if (colorSwatch("boxborder", border, "Border color of every box (on screen and in exports; files keep no border color)"))
                S.boxBorder = hexColor(border), settingsChanged();
            ImGui::SameLine();
            ImGui::TextUnformatted(autoBorder ? "Box border (automatic)" : "Box border");
            ImGui::SameLine();
            ImGui::BeginDisabled(autoBorder);
            if (ImGui::Button("Reset##border")) S.boxBorder.clear(), settingsChanged();
            ImGui::EndDisabled();
            showDefault(nullptr, "automatic, a darker shade of the fill");
            int ad = S.adaptColors + 1;
            const char* adn[] = {"from the theme", "off", "on"};
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            if (ImGui::Combo("Dark-mode colors", &ad, adn, 3)) S.adaptColors = ad - 1, settingsChanged();
            tip("Draw diagram colors with inverted lightness (light boxes become dark). Files keep their colors");
            showDefault(nullptr, "from the theme");
            int sp = A.split;
            const char* spn[] = {"one view", "side by side", "stacked"};
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            if (ImGui::Combo("Split (Ctrl+\\)", &sp, spn, 3)) setSplit(sp);
            showDefault(nullptr, "one view");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Display")) {
            int ti = std::max(0, themeFind(S.theme.empty() ? themeName(themeDefault()) : S.theme));
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            if (ImGui::BeginCombo("Theme", themeName(ti))) {
                for (int i = 0; i < themeCount(); i++)
                    if (ImGui::Selectable(themeName(i), i == ti)) S.theme = themeName(i), setTheme(i), settingsChanged();
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Folder")) openInFileManager(themeDir());
            tip("Theme files reload by themselves when you save them. The theme list is THEMES in src/theme.cpp");
            showDefault(nullptr, themeName(themeDefault()));
            bool autoScale = S.uiScale == 0;
            if (ImGui::Checkbox("Automatic UI size", &autoScale)) S.uiScale = autoScale ? 0 : A.ui, A.fontsDirty = true, settingsChanged();
            tip("From the desktop's text scale (Xft.dpi). Off: the size below, remembered for this display");
            showDefault(nullptr, "on");
            ImGui::BeginDisabled(autoScale);
            // these two rebuild the fonts, so they apply on release; the value being dragged lives here meanwhile
            static float sc = 0, px = 0;
            static bool scHeld = false, pxHeld = false;
            if (!scHeld) sc = A.ui * 100;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            if (ImGui::SliderFloat("UI size %", &sc, 50, 300, "%.0f%%")) sc = std::round(sc / 5) * 5;
            scHeld = ImGui::IsItemActive();
            bool scDone = ImGui::IsItemDeactivatedAfterEdit();  // before showDefault adds an item
            {
                char b[48];
                snprintf(b, sizeof b, "automatic, %.0f%% here", double(std::max(displayDpiScale(A.win), 0.5f)) * 100);
                showDefault(nullptr, b);
            }
            if (scDone) {
                S.uiScale = sc / 100;
                std::string key = A.displayName + "=";
                std::string rest;  // remember per display
                for (size_t a = 0; a < S.uiScales.size();) {
                    size_t e = S.uiScales.find(';', a);
                    std::string item = S.uiScales.substr(a, e == std::string::npos ? std::string::npos : e - a);
                    if (!item.empty() && item.compare(0, key.size(), key) != 0) rest += item + ";";
                    a = e == std::string::npos ? S.uiScales.size() : e + 1;
                }
                S.uiScales = rest + key + std::to_string(S.uiScale);
                A.fontsDirty = true, settingsChanged();
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("display: %s", A.displayName.c_str());
            ImGui::SeparatorText("UI font");
            std::vector<std::string> fonts = fontFiles();
            const char* curFont = S.uiFont.empty() ? "(same as the canvas)" : S.uiFont.c_str();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
            if (ImGui::BeginCombo("Font", curFont, ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable("(same as the canvas)", S.uiFont.empty())) S.uiFont.clear(), A.fontsDirty = true, settingsChanged();
                for (const std::string& f : fonts)
                    if (ImGui::Selectable(f.c_str() + f.find_last_of('/') + 1, f == S.uiFont)) S.uiFont = f, A.fontsDirty = true, settingsChanged();
                ImGui::EndCombo();
            }
            showDefault(nullptr, "same as the canvas");
            if (!pxHeld) px = S.uiFontPx > 0 ? S.uiFontPx : T.fontPx;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            ImGui::SliderFloat("Size (px at 100%)", &px, 8, 40, "%.0f");
            pxHeld = ImGui::IsItemActive();
            if (ImGui::IsItemDeactivatedAfterEdit()) S.uiFontPx = std::round(px), A.fontsDirty = true, settingsChanged();
            {
                char b[48];
                snprintf(b, sizeof b, "%g, from the theme", double(T.fontPx));
                showDefault(nullptr, b);
            }
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            if (ImGui::SliderInt("Oversampling", &S.uiOversample, 1, 4)) A.fontsDirty = true, settingsChanged();
            tip("Horizontal oversampling of UI glyphs: smoother placement, slightly softer");
            showDefault(&S.uiOversample);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            ImGui::SliderFloat("Brightness", &S.uiRasterMul, 0.3f, 2.5f, "%.2f");
            if (ImGui::IsItemDeactivatedAfterEdit()) A.fontsDirty = true, settingsChanged();
            tip("Rasterizer multiplier: > 1 makes UI text heavier");
            showDefault(&S.uiRasterMul);
            bool snapPx = S.uiPixelSnap;
            if (ImGui::Checkbox("Snap glyphs to pixels", &snapPx)) S.uiPixelSnap = snapPx, A.fontsDirty = true, settingsChanged();
            showDefault(&S.uiPixelSnap, nullptr, true);
            ImGui::SeparatorText("Canvas text");
            fslider("Sharpness", &S.textSharpness, 0.1f, 4, "Edge smoothing width: below 1 crisper (more aliased), above 1 softer");
            fslider("Weight", &S.textWeight, -0.15f, 0.15f, "Above 0 bolder, below 0 thinner", "%.3f");
            fslider("Gamma", &S.textGamma, 0.3f, 3, "Coverage curve: below 1 darker and heavier, above 1 lighter");
            const char* spx[] = {"off (grayscale)", "RGB stripes", "BGR stripes"};
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            if (ImGui::Combo("Subpixel (LCD)", &S.subpixel, spx, 3)) settingsChanged();
            tip("ClearType-like text: one coverage per color stripe. Pick the stripe order of the screen; off for TVs that scale");
            showDefault(nullptr, "off (grayscale)");
            ImGui::TextDisabled("Supersampling and the size limits are in Effi");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Performance")) {
            fpsControls();
            if (ImGui::Button("Efficiency profiles...")) A.showEffi = true;
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Files")) {
            cbox("Backups", &S.backups, "Write a backup of the open document while you work");
            fslider("Every (minutes)", &S.backupMinutes, 0.5f, 60, "Minutes between backups (only when something changed)", "%.1f");
            islider("Keep newest", &S.backupKeep, 1, 50, nullptr);
            islider("Keep hourly", &S.backupHours, 0, 100, "Older backups: the newest of each hour is kept for this many hours");
            ImGui::TextWrapped("%s", backupInfo().c_str());
            if (ImGui::Button("Open backup folder")) openInFileManager(backupDir());
            ImGui::Separator();
            cbox("Reopen the last file", &S.reopen, "When started without a file");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Startup")) {
            ImGui::TextWrapped("These apply at the next start. Settings live in %s; command line flags of the same names override them.", settingsPath().c_str());
            std::vector<GpuInfo> gpus = listGpus();
            std::string g = S.gpu;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
            if (ImGui::BeginCombo("GPU", g.c_str())) {
                if (ImGui::Selectable("auto (NVIDIA when its driver is loaded)", g == "auto")) S.gpu = "auto", settingsChanged();
                for (size_t i = 0; i < gpus.size(); i++) {
                    std::string label = std::to_string(i + 1) + " " + gpus[i].name + " " + gpus[i].model + " [" + gpus[i].driver + "]";
                    if (ImGui::Selectable(label.c_str(), g == gpus[i].name)) S.gpu = gpus[i].name, settingsChanged();
                }
                ImGui::EndCombo();
            }
            showDefault(&S.gpu);
            const char* vd[] = {"x11", "wayland"};
            int vi = S.video == "wayland";
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            if (ImGui::Combo("Video driver", &vi, vd, 2)) S.video = vd[vi], settingsChanged();
            tip("wayland: sharp text with fractional display scaling; touchpad pinch works only on x11 for now");
            showDefault(&S.video);
            cbox("Title bar", &S.titleBar, "The window manager's title bar (off: the toolbar has the window buttons)");
            ImGui::SeparatorText("Command line for these settings (for your ff script)");
            static std::string cli;
            cli = "./fastchart " + cliForChanges();
            ImGui::InputTextMultiline("##cli", cli.data(), cli.size() + 1, ImVec2(-1, ImGui::GetFontSize() * 4), ImGuiInputTextFlags_ReadOnly);
            if (ImGui::Button("Copy")) ImGui::SetClipboardText(cli.c_str());
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

// ---------------------------------------------------------------- find

std::vector<uint32_t> found;
size_t foundAt = 0;
char findBuf[256] = "";
bool findCase = false;
uint64_t foundVer = 0;

void search() {
    found.clear(), foundAt = 0;
    foundVer = A.doc.listVersion;
    std::string q = findBuf;
    if (q.empty()) return;
    auto low = [](std::string s) {
        for (char& c : s) c = char(tolower(static_cast<unsigned char>(c)));
        return s;
    };
    if (!findCase) q = low(q);
    const Doc& d = A.doc;
    for (uint32_t i = 0; i < d.boxes.size() && found.size() < 1000000; i++) {
        if (!(d.boxes[i].flags & F_ALIVE) || d.texts[i].empty()) continue;
        if ((findCase ? d.texts[i] : low(d.texts[i])).find(q) != std::string::npos) found.push_back(i);
    }
}

void findWindow() {
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, A.uiTop / A.fbScale + 40 * A.ui), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0));
    if (!ImGui::Begin("Find", &A.showFind, ImGuiWindowFlags_AlwaysAutoResize)) return ImGui::End();
    if (A.findFocus) ImGui::SetKeyboardFocusHere(), A.findFocus = false;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
    bool enter = ImGui::InputText("##q", findBuf, sizeof findBuf, ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited()) search();
    if (enter) findNext(ImGui::GetIO().KeyShift ? -1 : 1), ImGui::SetKeyboardFocusHere(-1);
    ImGui::SameLine();
    if (ImGui::Checkbox("Aa", &findCase)) search();
    tip("Match case");
    if (ImGui::ArrowButton("##prev", ImGuiDir_Up)) findNext(-1);
    ImGui::SameLine();
    if (ImGui::ArrowButton("##next", ImGuiDir_Down)) findNext(1);
    ImGui::SameLine();
    if (found.empty()) ImGui::TextDisabled(findBuf[0] ? "no match" : "text in boxes");
    else ImGui::Text("%zu of %zu%s", foundAt + 1, found.size(), found.size() >= 1000000 ? "+" : "");
    ImGui::TextDisabled("Enter / F3: next   Shift: previous");
    ImGui::End();
}

void exportWindow() {
    ImGui::SetNextWindowSize(ImVec2(470 * A.ui, 0), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Export image", &A.showExport, ImGuiWindowFlags_AlwaysAutoResize)) return ImGui::End();
    ExportOpts& o = A.exp;
    static const char* formats[] = {"PNG  (lossless, transparency)", "JPG  (lossy, smallest)", "BMP  (uncompressed)",
                                    "TGA  (uncompressed, transparency)", "SVG  (vector: sharp at any zoom, text not embedded)"};
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
    ImGui::Combo("Format", &o.format, formats, 5);
    ImGui::Separator();
    ImGui::RadioButton("Whole diagram, 5% margin on each side", &o.area, 0);
    ImGui::RadioButton("Visible view", &o.area, 1);
    ImGui::TextUnformatted("Scale");
    ImGui::SameLine();
    ImGui::RadioButton("1x", &o.scale, 0);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("One pixel per canvas unit: a box 100 units wide is 100 px");
    ImGui::SameLine();
    ImGui::RadioButton("2x", &o.scale, 1);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Each canvas unit becomes 2 x 2 pixels: 4 pixels per unit");
    ImGui::SameLine();
    ImGui::RadioButton("4x", &o.scale, 2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Each canvas unit becomes 4 x 4 pixels");
    ImGui::BeginDisabled(o.format == 4);  // SVG has no pixels to antialias
    ImGui::TextUnformatted("Antialiasing");
    ImGui::SameLine();
    ImGui::RadioButton("Off", &o.aa, 0);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hard edges, one sample per pixel");
    ImGui::SameLine();
    ImGui::RadioButton("2x2", &o.aa, 1);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Each pixel averages 4 samples");
    ImGui::SameLine();
    ImGui::RadioButton("4x4", &o.aa, 2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Each pixel averages 16 samples: smoothest, slowest");
    ImGui::EndDisabled();
    ImGui::Separator();
    ImGui::BeginDisabled(o.format != 1);
    ImGui::SliderInt("JPG quality", &o.quality, 1, 100);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Bit rate of the JPG: higher is bigger and cleaner");
    ImGui::EndDisabled();
    ImGui::BeginDisabled(o.format != 0);
    ImGui::SliderInt("PNG compression", &o.compression, 0, 9);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zlib effort: 9 smallest and slowest; the image is the same either way");
    ImGui::EndDisabled();
    ImGui::TextUnformatted("Background");
    ImGui::SameLine();
    ImGui::RadioButton("Canvas color", &o.background, 0);
    ImGui::SameLine();
    ImGui::RadioButton("White", &o.background, 1);
    ImGui::SameLine();
    ImGui::RadioButton("Custom", &o.background, 3);
    ImGui::SameLine();
    if (colorSwatch("exportbg", o.bgColor, "Custom background color: click to pick. Picking one selects Custom")) {
        o.bgColor |= 0xff000000u;
        o.background = 3;
    }
    ImGui::SameLine();
    ImGui::RadioButton("Transparent", &o.background, 2);
    bool grid = o.grid != 0;
    ImGui::BeginDisabled(o.format == 4);  // the grid is not part of SVG
    if (ImGui::Checkbox("Grid", &grid)) o.grid = grid;
    ImGui::EndDisabled();
    if (o.background == 2 && (o.format == 1 || o.format == 2)) ImGui::TextDisabled("JPG and BMP have no transparency: white instead.");
    ImGui::Separator();
    ExportLayout L = exportLayout(A.doc, o, P().view);
    if (L.empty) {
        ImGui::TextDisabled("Nothing to export: the diagram is empty.");
    } else {
        ImGui::Text("Size: %d x %d px  (%.2f Mpx, %.0f MB in memory)", L.w, L.h, L.mpx(), L.w * double(L.h) * 4 / 1048576.0);
        if (L.tooBig)
            ImGui::TextColored(ImVec4(1.f, 0.45f, 0.3f, 1.f), "Too large, limit %.0f Mpx: lower the scale or antialiasing, or pick a smaller area.",
                               EXPORT_MAX_MPX);
    }
    ImGui::BeginDisabled(L.empty || L.tooBig);
    if (ImGui::Button("Export...")) finishEdit(), startDialog(2, Act::None);
    ImGui::EndDisabled();
    ImGui::End();
}

void helpWindow() {
    placeWindow(0.5f, 0.05f, 0.5f, 0);
    ImGui::SetNextWindowSize(ImVec2(640 * A.ui, 560 * A.ui), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Help", &A.showHelp)) return ImGui::End();
    static const char* rows[][2] = {
        {"New box", "R then drag (click = default size), or double-click empty canvas. The tool goes back to Select after"},
        {"Arrow", "A then drag from box to box; each end attaches to the side nearest where you press / release"},
        {"Build by keys", "typing in a box or one box selected: Ctrl+N a new box to the right. Ctrl+L a child below, arrow from this box. Ctrl+E a sibling beside it, arrow from its parent. Arrow keys then pick the box the arrow comes from; Enter or typing makes it, Esc cancels"},
        {"Focus", "Ctrl+arrows: the nearest box that way (two arrows together: diagonal). Enter edits it"},
        {"Arrow by keys", "one box selected: Ctrl+A an arrow from it, Ctrl+Shift+A (also while typing) an arrow into it; arrow keys pick the other box, Enter makes it. Arrows made by keys re-route themselves when their boxes move, until you drag one of their handles"},
        {"Stacking", "PageUp / PageDown: above / below the nearest box it overlaps"},
        {"Edit text", "double-click a box, or Enter / F2. Enter = done, Shift+Enter or Ctrl+Enter = new line, Esc = cancel"},
        {"Part of the text", "select it, then the bold / color / size icons above the box; the alignment icons align its lines"},
        {"Markup", "[b]bold[/b] [color=#c00]red[/color] [size=20]big[/size]; [left] [center] [right] align a line; [[ = ["},
        {"Select", "click; Ctrl/Shift+click adds or removes; drag on empty canvas selects objects fully inside"},
        {"Move", "drag a selection; arrow keys nudge (Shift = 10x); Alt while dragging = no snapping"},
        {"Resize", "drag a handle of a single selected box"},
        {"Curve", "select one arrow: drag its end squares (filled = attached) or its handle circles"},
        {"Arrowheads", "right-click near an end of a selected arrow, or the filled triangle toggles in the toolbar"},
        {"Group / ungroup", "Ctrl+G / Ctrl+Shift+G. Clicking a member selects the group"},
        {"Lock", "Ctrl+Shift+L toggles. Locked objects cannot be moved, resized, edited or deleted"},
        {"View", "wheel scrolls, Shift+wheel sideways, Ctrl+wheel or pinch zooms, middle/right drag or Space+drag pans"},
        {"Zoom", "the slider at the bottom right of each view; Ctrl+0 = 100%, Ctrl+= / Ctrl+-, F or Home = fit"},
        {"Split view", "Ctrl+\\ cycles one view / side by side / stacked; drag the bar between them"},
        {"Find", "Ctrl+F; Enter or F3 next, Shift+F3 previous"},
        {"Edit", "Ctrl+Z / Ctrl+Y (back to Select), Ctrl+A select all (not with one box selected), Ctrl+C/X/V, Ctrl+D duplicate, Delete"},
        {"Colors", "in a color picker: Up/Down change the field (Shift: 10), Left/Right next field, Enter done"},
        {"Files", "New (toolbar), Ctrl+O, Ctrl+S, Ctrl+Shift+S, drop a file on the window; backups in Settings > Files"},
        {"Window", "F11 full screen; drag the file name in the toolbar to move the window"},
        {"Info", "the Info button at the bottom left: frames, document, renderer, quality, memory, backups, messages"},
    };
    if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthFixed, 130 * A.ui);
        for (auto& r : rows) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r[0]);
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", r[1]);
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

}  // namespace

void findNext(int dir) {
    if (found.empty() || foundVer != A.doc.listVersion) search();
    if (found.empty()) return setStatus(findBuf[0] ? "not found" : "type something to find (Ctrl+F)");
    foundAt = (foundAt + found.size() + size_t(dir < 0 ? -1 : (dir > 0 ? 1 : 0))) % found.size();
    if (dir == 0) foundAt = 0;
    uint32_t i = found[foundAt];
    Doc& d = A.doc;
    if (!(d.boxes[i].flags & F_ALIVE)) return;
    d.clearSelection();
    d.setSelBox(i, true);
    const Box& b = d.boxes[i];
    Pane& p = P();
    Rect r{b.x, b.y, b.x + b.w, b.y + b.h};
    bool small = b.fontSize * p.view.zoom < 10 * A.ui * A.fbScale || b.w * p.view.zoom > p.view.w;
    centerOn(p, r, false);
    if (small) p.view.zoom = std::clamp(std::min(p.view.w / (b.w * 4.0), 16.0 * A.ui * A.fbScale / b.fontSize), zoomMin(), zoomMax());
}

void windows() {
    if (A.showStats) statsWindow();
    if (A.showEffi) effiWindow();
    if (A.showSettings) settingsWindow();
    if (A.showFind) findWindow();
    if (A.showHelp) helpWindow();
    if (A.showExport) exportWindow();
}
