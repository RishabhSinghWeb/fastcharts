// settings.cpp - see settings.h
#include "settings.h"

#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "platform.h"

Settings S;

// ---------------------------------------------------------------- quality knobs and profiles

#define QF(m) offsetof(Quality, m)
const QKnob QKNOBS[] = {
    {"textMinPx", "Hide text below (px)", 'f', QF(textMinPx), 0, 40, 24, "Text smaller than this on screen is not drawn. Higher = faster when zoomed out"},
    {"arrowPointPx", "Arrow as dot below (px)", 'f', QF(arrowPointPx), 0.5f, 16, 8, "Arrows smaller than this are drawn as a single dot"},
    {"headMinPx", "Hide heads below (px)", 'f', QF(headMinPx), 0, 20, 8, "Arrowheads shorter than this are skipped"},
    {"curveQuality", "Curve smoothness", 'f', QF(curveQuality), 0.1f, 4, 0.25f, "Segments per curve, relative. Lower = faster and more angular"},
    {"spriteMaxPx", "Box sprite limit (px)", 'f', QF(spriteMaxPx), 1, 64, -1, "Boxes up to this size are one point each (cheap); bigger ones are quads"},
    {"aaPx", "Edge smoothing (px)", 'f', QF(aaPx), 0.25f, 3, -1, "Anti-aliasing width of arrows and arrowheads"},
    {"renderScale", "Render resolution", 'f', QF(renderScale), 0.25f, 1, 0.5f, "Canvas resolution factor: 0.5 draws a quarter of the pixels and scales up"},
    {"cullMargin", "Cull margin (views)", 'f', QF(cullMargin), 0.05f, 2, -1, "Area prepared around the view. Bigger = fewer rebuilds while panning, slower rebuilds"},
    {"textSupersample", "Text supersampling", 'b', QF(textSupersample), 0, 1, 0, "4 samples per text pixel: clearer small text, more GPU work"},
    {"borders", "Box borders", 'b', QF(borders), 0, 1, 0, "Draw box borders"},
    {"cache", "Canvas cache", 'b', QF(cache), 0, 1, -1, "Reuse the last canvas image while only the UI changes"},
    {"threads", "Cull threads", 'i', QF(threads), 1, 8, -1, "CPU threads used to cull large documents"},
    {"autoQuality", "Auto quality", 'b', QF(autoQuality), 0, 1, -1, "Lower the knobs above toward their fast values when frames are slow"},
    {"interactiveLod", "Refine when still", 'b', QF(interactiveLod), 0, 1, -1, "Lowered quality only while you pan, zoom or drag; full quality again when you stop"},
    {"targetFps", "Target fps", 'f', QF(targetFps), 5, 240, -1, "Auto quality aims for frames faster than this"},
    {"maxDegrade", "Max lowering", 'f', QF(maxDegrade), 0, 1, -1, "How far auto quality may go toward the fast values (0 = never, 1 = all the way)"},
};
const int NQKNOBS = int(sizeof QKNOBS / sizeof QKNOBS[0]);

namespace {

float* fptr(Quality& q, const QKnob& k) { return reinterpret_cast<float*>(reinterpret_cast<char*>(&q) + k.off); }
int* iptr(Quality& q, const QKnob& k) { return reinterpret_cast<int*>(reinterpret_cast<char*>(&q) + k.off); }

std::vector<Profile> makeBuiltins() {
    std::vector<Profile> v;
    v.push_back({"High quality", exportQuality(), true});
    v.push_back({"Everyday", Quality(), true});
    Quality ef;
    ef.textMinPx = 6, ef.arrowPointPx = 3, ef.headMinPx = 3, ef.curveQuality = 0.6f, ef.textSupersample = 0, ef.maxDegrade = 1;
    v.push_back({"Efficiency", ef, true});
    Quality mp;
    mp.textMinPx = 12, mp.arrowPointPx = 6, mp.headMinPx = 6, mp.curveQuality = 0.35f, mp.renderScale = 0.5f;
    mp.textSupersample = 0, mp.borders = 0, mp.maxDegrade = 1, mp.targetFps = 60;
    v.push_back({"Max performance", mp, true});
    return v;
}

std::string profilesPath() { return configDir() + "/profiles.conf"; }

void loadProfiles(std::vector<Profile>& v) {
    FILE* f = fopen(profilesPath().c_str(), "r");
    if (!f) return;
    char line[512];
    Profile* cur = nullptr;
    while (fgets(line, sizeof line, f)) {
        std::string l = line;
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        if (l[0] == '[' && l.back() == ']') {
            std::string name = l.substr(1, l.size() - 2);
            int i = -1;
            for (size_t k = 0; k < v.size(); k++)
                if (v[k].name == name) i = int(k);
            if (i >= 0 && v[size_t(i)].builtin) {
                cur = nullptr;  // built-ins are read only
                continue;
            }
            if (i < 0) v.push_back({name, Quality(), false}), i = int(v.size() - 1);
            cur = &v[size_t(i)];
            continue;
        }
        size_t eq = l.find('=');
        if (!cur || eq == std::string::npos) continue;
        std::string key = l.substr(0, eq), val = l.substr(eq + 1);
        for (const QKnob& k : QKNOBS)
            if (key == k.key) {
                float x = float(atof(val.c_str()));
                x = std::clamp(x, k.lo, k.hi);
                if (k.type == 'f') *fptr(cur->q, k) = x;
                else *iptr(cur->q, k) = int(std::lround(x));
            }
    }
    fclose(f);
}

}  // namespace

Quality exportQuality() {
    Quality hq;
    hq.textMinPx = 2, hq.arrowPointPx = 1, hq.headMinPx = 1, hq.curveQuality = 2, hq.autoQuality = 0;
    return hq;
}

std::vector<Profile>& profiles() {
    static std::vector<Profile> v;
    if (v.empty()) v = makeBuiltins(), loadProfiles(v);
    return v;
}

int findProfile(const std::string& name) {
    auto& v = profiles();
    for (size_t i = 0; i < v.size(); i++)
        if (v[i].name == name) return int(i);
    return -1;
}

bool saveProfiles(std::string& err) {
    std::string out = "# fastchart efficiency profiles (custom ones; the built-in ones live in settings.cpp)\n";
    for (Profile& p : profiles()) {
        if (p.builtin) continue;
        out += "[" + p.name + "]\n";
        for (const QKnob& k : QKNOBS) {
            char b[64];
            if (k.type == 'f') snprintf(b, sizeof b, "%s=%g\n", k.key, double(*fptr(p.q, k)));
            else snprintf(b, sizeof b, "%s=%d\n", k.key, *iptr(p.q, k));
            out += b;
        }
    }
    return writeFileAtomic(profilesPath(), out, err);
}

void applyQuality(const Quality& qIn, float level, RenderParams& p) {
    Quality q = qIn;
    level = std::clamp(level, 0.f, 1.f);
    for (const QKnob& k : QKNOBS) {
        if (k.fast < 0 || level <= 0) continue;
        if (k.type == 'f') *fptr(q, k) += (k.fast - *fptr(q, k)) * level;
        else if (level >= 0.5f) *iptr(q, k) = int(k.fast);
    }
    p.textMinPx = q.textMinPx, p.arrowPointPx = q.arrowPointPx, p.headMinPx = q.headMinPx;
    p.curveQuality = q.curveQuality, p.spriteMaxPx = q.spriteMaxPx, p.aaPx = q.aaPx, p.cullMargin = q.cullMargin;
    p.renderScale = std::max(0.125f, std::round(q.renderScale * 8) / 8);  // steps: each size change reallocates
    p.textSupersample = q.textSupersample, p.borders = q.borders, p.cache = q.cache, p.threads = q.threads;
}

float QualityCtl::update(const Quality& q, double workMs, bool interacting, double now) {
    if (interacting) lastInteract = now;
    if (!q.autoQuality) return level = degrade = 0;
    double budget = 1000.0 / std::max(double(q.targetFps), 1.0);
    if (interacting || !q.interactiveLod) {  // still frames are refined at full quality; their cost does not count
        if (workMs > budget * 1.1) degrade = std::min(q.maxDegrade, degrade + 0.25f);
        else if (workMs < budget * 0.4) degrade = std::max(0.f, degrade - 0.05f);
    }
    degrade = std::min(degrade, q.maxDegrade);
    bool still = q.interactiveLod && now - lastInteract > 0.25;
    return level = still ? 0.f : std::round(degrade * 4) / 4;  // steps: every change of level costs a new cull
}

bool QualityCtl::refineDue(const Quality& q, double now) const {
    return q.autoQuality && q.interactiveLod && level > 0 && now - lastInteract > 0.25;
}

// ---------------------------------------------------------------- settings registry

const std::vector<SKey>& settingKeys() {
    static const std::vector<SKey> keys = {
        {"fps", 'i', &S.fps, 0, 1000, "frame rate cap, 0 = unlimited"},
        {"vsync", 'i', &S.vsync, -1, 1, "wait for the display refresh: 1 on, 0 off, -1 adaptive"},
        {"effi", 's', &S.effi, 0, 0, "efficiency profile: High quality, Everyday, Efficiency, Max performance or a custom one"},
        {"theme", 's', &S.theme, 0, 0, "theme name or number (-theme list)"},
        {"gpu", 's', &S.gpu, 0, 0, "GPU: auto, a number or name from -gpu list (restart)"},
        {"video", 's', &S.video, 0, 0, "SDL video driver: x11 or wayland (restart)"},
        {"ui-scale", 'f', &S.uiScale, 0, 4, "UI size factor, 0 = automatic (Xft.dpi)"},
        {"ui-scales", 's', &S.uiScales, 0, 0, "UI size remembered per display: name=scale;..."},
        {"ui-font", 's', &S.uiFont, 0, 0, "TrueType file for the UI"},
        {"ui-font-px", 'f', &S.uiFontPx, 0, 64, "UI font size at 100%, 0 = from the theme"},
        {"ui-oversample", 'i', &S.uiOversample, 1, 4, "UI font horizontal oversampling (sharper subpixel positioning)"},
        {"ui-pixel-snap", 'i', &S.uiPixelSnap, 0, 1, "UI glyphs snapped to whole pixels (crisper, uneven spacing)"},
        {"ui-raster", 'f', &S.uiRasterMul, 0.3f, 3, "UI font brightness/weight multiplier"},
        {"title-bar", 'i', &S.titleBar, 0, 1, "show the window manager's title bar (restart)"},
        {"rulers", 'i', &S.rulers, 0, 1, "rulers on the canvas edges"},
        {"grid", 'i', &S.grid, 0, 1, "show the grid"},
        {"snap", 'i', &S.snap, 0, 1, "snap to grid"},
        {"grid-size", 'f', &S.gridSize, 1, 1000, "grid size, world units"},
        {"snap-align", 'i', &S.snapAlign, 0, 1, "snap edges and centers to other boxes while dragging (guides)"},
        {"magnet", 'i', &S.magnet, 0, 1, "arrow ends attach to boxes"},
        {"magnet-px", 'f', &S.magnetPx, 0, 64, "how close to a box an arrow end attaches, screen px"},
        {"arrow-width", 'f', &S.arrowWidthScale, 0.1f, 20, "multiplies the width of every arrow on screen only (files keep theirs)"},
        {"box-fill", 's', &S.boxFill, 0, 0, "fill of new boxes, #rrggbb (Settings > View also sets it on every box with the default fill)"},
        {"box-border", 's', &S.boxBorder, 0, 0, "border color of every box, #rrggbb; empty = a darker shade of the fill"},
        {"line-width", 'f', &S.arrowWidth, 0.25f, 50, "width of new arrows (Settings > View also sets it on every arrow)"},
        {"min-line-px", 'f', &S.minLinePx, 0.25f, 8, "thinnest arrow on screen, px"},
        {"adapt-colors", 'i', &S.adaptColors, -1, 1, "draw diagram colors with inverted lightness: 1 on, 0 off, -1 theme"},
        {"text-sharpness", 'f', &S.textSharpness, 0.1f, 4, "canvas text edge softness: < 1 crisper, > 1 smoother"},
        {"text-weight", 'f', &S.textWeight, -0.2f, 0.2f, "canvas text weight: > 0 bolder"},
        {"text-gamma", 'f', &S.textGamma, 0.3f, 3, "canvas text coverage curve: < 1 darker"},
        {"subpixel", 'i', &S.subpixel, 0, 2, "canvas text subpixel coverage: 0 off, 1 RGB, 2 BGR"},
        {"backups", 'i', &S.backups, 0, 1, "write rotating backups while you work"},
        {"backup-minutes", 'f', &S.backupMinutes, 0.5f, 120, "minutes between backups"},
        {"backup-keep", 'i', &S.backupKeep, 1, 1000, "newest backups kept per document"},
        {"backup-hours", 'i', &S.backupHours, 0, 1000, "older backups kept, one per hour"},
        {"reopen", 'i', &S.reopen, 0, 1, "open the last file when started without one"},
        {"last-file", 's', &S.lastFile, 0, 0, "(remembered) last opened file"},
        {"last-view", 's', &S.lastView, 0, 0, "(remembered) camera of the last file: x,y,zoom"},
        {"recent", 's', &S.recent, 0, 0, "(remembered) recent files"},
    };
    return keys;
}

const SKey* findSetting(const std::string& key) {
    for (const SKey& k : settingKeys())
        if (key == k.key) return &k;
    return nullptr;
}

bool settingSet(const SKey& k, const std::string& v) {
    if (k.type == 's') return *static_cast<std::string*>(k.ptr) = v, true;
    std::string s = v;
    if (s == "on" || s == "true" || s == "yes") s = "1";
    if (s == "off" || s == "false" || s == "no") s = "0";
    char* end = nullptr;
    double x = strtod(s.c_str(), &end);
    if (s.empty() || *end || !std::isfinite(x)) return false;
    x = std::clamp(x, double(k.lo), double(k.hi));
    if (k.type == 'i') *static_cast<int*>(k.ptr) = int(std::lround(x));
    else *static_cast<float*>(k.ptr) = float(x);
    return true;
}

std::string settingGet(const SKey& k) {
    char b[64];
    if (k.type == 's') return *static_cast<std::string*>(k.ptr);
    if (k.type == 'i') snprintf(b, sizeof b, "%d", *static_cast<int*>(k.ptr));
    else snprintf(b, sizeof b, "%g", double(*static_cast<float*>(k.ptr)));
    return b;
}

namespace {
std::map<std::string, std::pair<std::string, std::string>> cliOverrides;  // key -> file value, command line value

std::string escapeNl(const std::string& s) {
    std::string r;
    for (char c : s) r += c == '\n' ? std::string("\\n") : c == '\\' ? std::string("\\\\") : std::string(1, c);
    return r;
}
std::string unescapeNl(const std::string& s) {
    std::string r;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) r += s[i + 1] == 'n' ? '\n' : s[i + 1], i++;
        else r += s[i];
    }
    return r;
}
}  // namespace

std::string settingsPath() { return configDir() + "/settings.conf"; }

void loadSettings() {
    FILE* f = fopen(settingsPath().c_str(), "r");
    if (!f) return;
    char line[8192];
    while (fgets(line, sizeof line, f)) {
        std::string l = line;
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        size_t eq = l.find('=');
        if (l.empty() || l[0] == '#' || eq == std::string::npos) continue;
        if (const SKey* k = findSetting(l.substr(0, eq))) settingSet(*k, unescapeNl(l.substr(eq + 1)));
    }
    fclose(f);
}

void markCliOverride(const SKey& k, const std::string& fileValue) { cliOverrides[k.key] = {fileValue, settingGet(k)}; }

bool saveSettings(std::string& err) {
    std::string out = "# fastchart settings, written by the app. Command line flags of the same names override them.\n";
    for (const SKey& k : settingKeys()) {
        std::string v = settingGet(k);
        auto it = cliOverrides.find(k.key);
        if (it != cliOverrides.end() && v == it->second.second) v = it->second.first;  // unchanged since the flag
        out += std::string(k.key) + "=" + escapeNl(v) + "\n";
    }
    return writeFileAtomic(settingsPath(), out, err);
}

std::string cliForChanges() {
    static const Settings defaults;
    Settings now = S;
    std::string r;
    for (const SKey& k : settingKeys()) {
        if (k.help[0] == '(') continue;  // remembered state, not a preference
        std::string v = settingGet(k);
        S = defaults;
        std::string d = settingGet(k);
        S = now;
        if (v == d) continue;
        bool quote = v.empty() || v.find_first_of(" '\"\\$;&|") != std::string::npos;
        r += " -" + std::string(k.key) + " " + (quote ? "'" + v + "'" : v);
    }
    return r.empty() ? r : r.substr(1);
}

std::string settingsHelp() {
    std::string r;
    for (const SKey& k : settingKeys()) {
        if (k.help[0] == '(') continue;
        char b[256];
        snprintf(b, sizeof b, "  -%-16s %s\n", k.key, k.help);
        r += b;
    }
    return r;
}
