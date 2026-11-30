// theme.cpp - see theme.h
#include "theme.h"

#include <SDL.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "platform.h"

Theme T;

namespace {

// The theme list: edit names, order or files here. -theme takes the number (1 = first) or the name.
struct ThemeEntry { const char* name; const char* file; };
const ThemeEntry THEMES[] = {
    {"light", "light.theme"},
    {"dark", "dark.theme"},
    {"midnight", "midnight.theme"},
    {"tv", "tv.theme"},
};
const char* const DEFAULT_THEME = "light";
const char* const COMMON_FILE = "common.theme";  // every key; theme files override some of them

bool parseColor(const std::string& s, uint32_t& out) {  // #rgb, #rrggbb, #rrggbbaa -> RGBA8, red low
    if (s.empty() || s[0] != '#') return false;
    auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    uint32_t v[4] = {0, 0, 0, 255};
    if (s.size() == 4) {
        for (int i = 0; i < 3; i++) {
            int h = hex(s[1 + i]);
            if (h < 0) return false;
            v[i] = uint32_t(h * 17);
        }
    } else if (s.size() == 7 || s.size() == 9) {
        for (size_t i = 0; i < (s.size() - 1) / 2; i++) {
            int a = hex(s[1 + 2 * i]), b = hex(s[2 + 2 * i]);
            if (a < 0 || b < 0) return false;
            v[i] = uint32_t(a * 16 + b);
        }
    } else {
        return false;
    }
    out = v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24;
    return true;
}

ImVec4 toVec4(uint32_t c) {
    return ImVec4(float(c & 255) / 255.f, float((c >> 8) & 255) / 255.f, float((c >> 16) & 255) / 255.f, float(c >> 24) / 255.f);
}

struct StyleVar { const char* name; size_t off; int n; };  // n floats
#define SV(m, n) {#m, offsetof(ImGuiStyle, m), n}
const StyleVar STYLE_VARS[] = {
    SV(Alpha, 1), SV(WindowPadding, 2), SV(WindowRounding, 1), SV(WindowBorderSize, 1), SV(ChildRounding, 1),
    SV(ChildBorderSize, 1), SV(PopupRounding, 1), SV(PopupBorderSize, 1), SV(FramePadding, 2), SV(FrameRounding, 1),
    SV(FrameBorderSize, 1), SV(ItemSpacing, 2), SV(ItemInnerSpacing, 2), SV(IndentSpacing, 1), SV(ScrollbarSize, 1),
    SV(ScrollbarRounding, 1), SV(GrabMinSize, 1), SV(GrabRounding, 1), SV(TabRounding, 1), SV(TabBorderSize, 1),
};

struct Loaded {
    std::vector<std::pair<std::string, std::string>> kv;
};

bool readTheme(const std::string& path, Loaded& out, std::string& err) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return err = "cannot read " + path, false;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        std::string l = line;
        size_t eq = l.find('=');
        size_t s = l.find_first_not_of(" \t");
        if (s == std::string::npos || l[s] == '#' || eq == std::string::npos) continue;
        auto trim = [](std::string x) {
            size_t a = x.find_first_not_of(" \t\r\n"), b = x.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : x.substr(a, b - a + 1);
        };
        std::string key = trim(l.substr(0, eq)), val = trim(l.substr(eq + 1));
        size_t c = val.find(" #");  // trailing comment; colors start with # but never after a space
        if (c == std::string::npos) c = val.find("\t#");
        if (c != std::string::npos) val = trim(val.substr(0, c));
        out.kv.push_back({key, val});
    }
    fclose(f);
    return true;
}

void apply(const Loaded& L, Theme& t, std::string& bad) {
    std::string base = "light";
    for (auto& [k, v] : L.kv)
        if (k == "base") base = v;
    ImGuiStyle st;
    if (base == "dark") ImGui::StyleColorsDark(&st);
    else if (base == "classic") ImGui::StyleColorsClassic(&st);
    else ImGui::StyleColorsLight(&st);
    struct C32 { const char* key; uint32_t* p; };
    const C32 canvas[] = {{"canvas.bg", &t.bg}, {"canvas.grid_minor", &t.gridMinor}, {"canvas.grid_major", &t.gridMajor},
                          {"canvas.selection", &t.sel}, {"canvas.selection_locked", &t.selLocked}};
    struct CU { const char* key; ImU32* p; };
    const CU chrome[] = {{"overlay.handle", &t.handle}, {"overlay.handle_fill", &t.handleFill}, {"overlay.guide", &t.guide},
                         {"overlay.rubber", &t.rubber}, {"overlay.attach", &t.attach}, {"ruler.bg", &t.rulerBg},
                         {"ruler.text", &t.rulerText}, {"ruler.tick", &t.rulerTick}, {"ruler.mark", &t.rulerMark},
                         {"split.color", &t.splitter}, {"status.ok", &t.ok}, {"status.err", &t.err}};
    struct F { const char* key; float* p; };
    const F floats[] = {{"canvas.border_shade", &t.borderShade}, {"ruler.px", &t.rulerPx}, {"font.px", &t.fontPx},
                        {"handle.px", &t.handlePx}};
    for (auto& [k, v] : L.kv) {
        bool ok = k == "base";
        uint32_t c;
        for (auto& e : canvas)
            if (k == e.key) ok = parseColor(v, c), *e.p = ok ? c : *e.p;
        for (auto& e : chrome)
            if (k == e.key) ok = parseColor(v, c), *e.p = ok ? ImGui::ColorConvertFloat4ToU32(toVec4(c)) : *e.p;
        for (auto& e : floats)
            if (k == e.key) *e.p = float(atof(v.c_str())), ok = true;
        if (k == "canvas.adapt_colors") t.adapt = atoi(v.c_str()), ok = true;
        for (int g = 0; g < IG_COUNT; g++)
            if (k == ICON_GROUP_KEYS[g]) ok = parseColor(v, c), t.icon[g] = ok ? ImGui::ColorConvertFloat4ToU32(toVec4(c)) : t.icon[g];
        if (k.rfind("ui.", 0) == 0)  // any ImGui color by its ImGuiCol_ name
            for (int i = 0; i < ImGuiCol_COUNT; i++)
                if (k.compare(3, std::string::npos, ImGui::GetStyleColorName(i)) == 0 && parseColor(v, c)) st.Colors[i] = toVec4(c), ok = true;
        if (k.rfind("style.", 0) == 0)
            for (const StyleVar& sv : STYLE_VARS)
                if (k.compare(6, std::string::npos, sv.name) == 0) {
                    float* p = reinterpret_cast<float*>(reinterpret_cast<char*>(&st) + sv.off);
                    float a = 0, b = 0;
                    int n = sscanf(v.c_str(), "%f , %f", &a, &b);
                    if (n >= 1) p[0] = a, ok = true;
                    if (sv.n == 2) p[1] = n == 2 ? b : a;
                }
        if (!ok) bad += (bad.empty() ? "" : ", ") + k;
    }
    t.style = st;
}

}  // namespace

int themeCount() { return int(sizeof THEMES / sizeof THEMES[0]); }
const char* themeName(int i) { return i >= 0 && i < themeCount() ? THEMES[i].name : "?"; }
int themeDefault() {
    int i = themeFind(DEFAULT_THEME);
    return i < 0 ? 0 : i;
}

int themeFind(const std::string& s) {
    char* end = nullptr;
    long n = strtol(s.c_str(), &end, 10);
    if (!s.empty() && *end == 0) return n >= 1 && n <= themeCount() ? int(n - 1) : -1;
    for (int i = 0; i < themeCount(); i++)
        if (s == THEMES[i].name) return i;
    return -1;
}

std::string themeDir() {
    for (const std::string& d : {exeDir() + "/themes", std::string("themes"), configDir() + "/themes"})
        if (access((d + "/" + COMMON_FILE).c_str(), R_OK) == 0) return d;
    return exeDir() + "/themes";
}

std::string themeList() {
    std::string r;
    for (int i = 0; i < themeCount(); i++)
        r += std::to_string(i + 1) + " " + THEMES[i].name + (i == themeDefault() ? " (default)" : "") + "\n";
    return r;
}

bool themeLoad(int i, std::string& err) {
    if (i < 0 || i >= themeCount()) i = themeDefault();
    std::string dir = themeDir();
    Loaded L;
    bool ok = readTheme(dir + "/" + COMMON_FILE, L, err);
    ok = readTheme(dir + "/" + THEMES[i].file, L, err) && ok;  // later keys win
    Theme t;
    std::string bad;
    apply(L, t, bad);
    t.name = THEMES[i].name;
    if (!ok && T.name.empty()) {  // no theme files at all: a usable light look
        t.bg = 0xffffffff, t.gridMinor = 0xffececec, t.gridMajor = 0xffdbdbdb, t.sel = 0xfff2731a, t.selLocked = 0xff1a73eb;
        t.handle = t.rubber = t.rulerMark = IM_COL32(26, 115, 242, 255), t.handleFill = IM_COL32_WHITE;
        t.guide = IM_COL32(224, 33, 138, 255), t.attach = IM_COL32(20, 160, 80, 255), t.rulerBg = IM_COL32(243, 243, 243, 255);
        t.rulerText = IM_COL32(85, 85, 85, 255), t.rulerTick = IM_COL32(154, 154, 154, 255), t.splitter = IM_COL32(176, 176, 176, 255);
        t.ok = IM_COL32(26, 115, 38, 255), t.err = IM_COL32(191, 26, 26, 255);
    }
    if (ok || T.name.empty()) T = t;
    if (!bad.empty()) err = (err.empty() ? "" : err + "; ") + "unknown or bad theme keys: " + bad;
    return ok && bad.empty();
}

void themeWatch(uint32_t sdlEvent) {
    int fd = inotify_init1(IN_CLOEXEC);
    if (fd < 0 || inotify_add_watch(fd, themeDir().c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE) < 0) {
        if (fd >= 0) close(fd);
        return;
    }
    std::thread([fd, sdlEvent] {
        alignas(inotify_event) char buf[4096];
        while (read(fd, buf, sizeof buf) > 0) {
            SDL_Event e{};
            e.type = sdlEvent;
            SDL_PushEvent(&e);
        }
    }).detach();
}
