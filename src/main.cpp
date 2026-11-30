// main.cpp - fastchart: command line, window, frame loop, events, files, --script test driver, benchmark.
#include <SDL.h>
#include <epoxy/gl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "app.h"
#include "backup.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl2.h"
#include "imgui_internal.h"
#include "platform.h"
#include "theme.h"

App A;

// gpu=auto picks the NVIDIA GPU when its driver is loaded, but the GPU can be loaded and still dead (it fell off
// the bus, or did not wake from suspend): GLX then refuses a context. Start the program again on the default GPU.
// Returns only when there is nothing to retry.
char** startArgv = nullptr;
void retryOnDefaultGpu(const char* what) {
    if (!startArgv || !getenv("__NV_PRIME_RENDER_OFFLOAD") || getenv("FASTCHART_NVIDIA_FAILED")) return;
    if (!S.gpu.empty() && S.gpu != "auto" && S.gpu != "0") return;  // the user asked for this GPU: report the error
    fprintf(stderr, "fastchart: the NVIDIA GPU failed (%s: %s); starting again on the default GPU\n", what, SDL_GetError());
    setenv("FASTCHART_NVIDIA_FAILED", "1", 1);
    for (const char* v : {"__NV_PRIME_RENDER_OFFLOAD", "__GLX_VENDOR_LIBRARY_NAME", "__EGL_VENDOR_LIBRARY_FILENAMES"}) unsetenv(v);
    fflush(nullptr);
    execv("/proc/self/exe", startArgv);
    fprintf(stderr, "fastchart: restart failed: %s\n", strerror(errno));
}

namespace {

const char* USAGE =
    "usage: fastchart [file.fchart] [options]\n"
    "Options take one dash or two, and a value after a space or '=': -fps 120, --theme=dark.\n"
    "  -stress N         start with a generated grid of N boxes and N arrows\n"
    "  -view x,y,zoom    camera center (world units) and zoom (px per unit)\n"
    "  -size w,h         window size (not maximized)\n"
    "  -shot out.png     render one frame to a PNG and exit\n"
    "  -bench            run the scripted render benchmark and exit\n"
    "  -script file      drive the UI with synthetic input (testing), see tests/ui_test.txt\n"
    "Without a window (exit code 0 or 1; settings, backups and the recent list are not read or written):\n"
    "  -export out.png   render the file to PNG, JPG or SVG by extension (also .bmp .tga)\n"
    "  -export-scale S   output px per world unit, 0.02 .. 8 (default 1)\n"
    "  -export-region x,y,w,h   world rectangle to export (default: the whole diagram plus a margin)\n"
    "  -export-margin N  world units around the whole diagram (default: 5% of each side)\n"
    "  -export-bg C      #rrggbb or transparent (default #ffffff)\n"
    "  -export-list file one export per line: out.png scale [x y w h]\n"
    "  -measure          print 'id x y w h textW textH lines' (tabs) for every box with text; no GL\n"
    "  -gpu list, -theme list, -effi list   show the choices\n"
    "Settings (also saved in ~/.config/fastchart/settings.conf; a flag overrides it for this run):\n";

Uint32 THEME_EVENT = 0;
int themeIndex = 0;

}  // namespace

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void setStatus(const std::string& s, bool err) {
    A.status = s, A.statusT = now(), A.statusErr = err;
    A.log.push_back({timestampNow("%H:%M:%S"), (err ? "ERROR " : "") + s});
    if (A.log.size() > 400) A.log.erase(A.log.begin(), A.log.begin() + 100);
    if (err) fprintf(stderr, "fastchart: %s\n", s.c_str());
}

std::string secs(double t0) {
    char b[32];
    snprintf(b, sizeof b, "%.2f s", now() - t0);
    return b;
}

void settingsChanged() { A.settingsDirty = true, A.settingsDirtyT = now(); }

RenderParams renderParams(bool full) {
    RenderParams p;
    p.bg = T.bg, p.gridMinor = T.gridMinor, p.gridMajor = T.gridMajor, p.sel = T.sel, p.selLocked = T.selLocked;
    p.borderShade = T.borderShade;
    uint32_t bc = 0;
    if (!S.boxBorder.empty() && parseHexColor(S.boxBorder, bc)) p.borderColor = bc | 0xff000000u;
    p.adapt = S.adaptColors < 0 ? T.adapt : S.adaptColors;
    p.grid = S.grid, p.gridSize = S.gridSize;
    p.widthScale = S.arrowWidthScale, p.minLinePx = S.minLinePx * A.fbScale;
    p.textSharpness = S.textSharpness, p.textWeight = S.textWeight, p.textGamma = S.textGamma, p.subpixel = S.subpixel;
    applyQuality(full ? profiles()[0].q : A.q, full ? 0.f : A.level, p);  // profiles()[0]: High quality
    return p;
}

bool exportNow(const std::string& pathIn) {
    ExportOpts o = A.exp;
    std::string path = exportResolve(pathIn, o);  // a typed extension picks the format
    A.exp.format = o.format;
    ExportLayout L = exportLayout(A.doc, o, P().view);
    std::string err;
    bool ok = exportWrite(A.doc, L, o, renderParams(true), path, err);
    if (ok) setStatus("exported " + path + " (" + std::to_string(L.w) + " x " + std::to_string(L.h) + " px)");
    else setStatus("export failed: " + err, true);
    return ok;
}

void setTheme(int i) {
    std::string err;
    if (!themeLoad(i, err) && !err.empty()) setStatus("theme " + std::string(themeName(i)) + ": " + err, true);
    themeIndex = i;
    A.themeChanged = true;
}

// ---------------------------------------------------------------- files

namespace {

std::string shellQuote(const std::string& s) {
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r + "'";
}

std::string absPath(const std::string& p) {
    char* r = realpath(p.c_str(), nullptr);
    std::string s = r ? r : p;
    free(r);
    return s;
}

void pollDialog() {
    if (!A.dlgActive || !A.dlgDone) return;
    A.dlgThread.join();
    A.dlgActive = false;
    std::string r = A.dlgResult;
    if (r.empty()) {  // cancelled
        A.pending = Act::None;
        return;
    }
    if (A.dlgKind == 0) return openFile(r);
    bool noExt = r.find('.', r.find_last_of('/') + 1) == std::string::npos;
    if (A.dlgKind == 2) {  // exportNow adds the extension if missing
        A.exportPath = r;
        return;
    }
    if (noExt) r += ".fchart";
    if (saveTo(r)) run(A.dlgThen);
}

}  // namespace

void addRecent(const std::string& p) {
    std::string a = absPath(p), out = a;
    int n = 1;
    for (size_t s = 0; s < S.recent.size() && n < 12;) {
        size_t e = S.recent.find('\n', s);
        std::string f = S.recent.substr(s, e == std::string::npos ? std::string::npos : e - s);
        s = e == std::string::npos ? S.recent.size() : e + 1;
        if (!f.empty() && f != a) out += "\n" + f, n++;
    }
    S.recent = out;
    S.lastFile = a;
    settingsChanged();
}

void startDialog(int kind, Act then) {
    if (A.dlgActive) return;
    static int tool = -1;  // 0 zenity, 1 kdialog, 2 none
    if (tool < 0) tool = system("command -v zenity >/dev/null 2>&1") == 0 ? 0 : system("command -v kdialog >/dev/null 2>&1") == 0 ? 1 : 2;
    if (tool == 2) return setStatus("no file dialog found: install zenity, or pass the file on the command line", true);
    std::string def = A.path.empty() ? "untitled.fchart" : A.path, cmd;
    if (kind == 2) def = def.substr(0, def.find_last_of('.')) + EXPORT_EXT[A.exp.format];
    bool saving = kind != 0;
    std::string imgFilter = kind == 2 ? std::string(EXPORT_FORMATS[A.exp.format]) + " | *" + EXPORT_EXT[A.exp.format] : "";
    if (tool == 0) {
        const char* title = kind == 0 ? "'Open diagram'" : kind == 1 ? "'Save diagram'" : "'Export image'";
        cmd = std::string("zenity --file-selection --title=") + title +
              (kind == 2 ? " --file-filter=" + shellQuote(imgFilter) : " --file-filter='Diagrams | *.fchart *.txt' --file-filter='All files | *'");
        if (saving) cmd += " --save --filename=" + shellQuote(def);
    } else {
        std::string filter = kind == 2 ? shellQuote("*" + std::string(EXPORT_EXT[A.exp.format])) : "'*.fchart *.txt'";
        cmd = saving ? "kdialog --getsavefilename " + shellQuote(def) + " " + filter : "kdialog --getopenfilename . " + filter;
    }
    cmd += " 2>/dev/null";
    A.dlgActive = true, A.dlgKind = kind, A.dlgThen = then, A.dlgDone = false;
    // the dialog runs in its own process; a thread waits for it so the window keeps drawing
    A.dlgThread = std::thread([cmd] {
        std::string out;
        if (FILE* p = popen(cmd.c_str(), "r")) {
            char buf[4096];
            while (fgets(buf, sizeof buf, p)) out += buf;
            pclose(p);
        }
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        A.dlgResult = out;
        A.dlgDone = true;
        SDL_Event e{};
        e.type = SDL_USEREVENT;
        SDL_PushEvent(&e);
    });
}

bool saveTo(const std::string& p) {
    finishEdit();
    std::string err;
    double t0 = now();
    if (!A.doc.save(p, err)) {
        setStatus("save failed: " + p + ": " + err, true);
        return false;
    }
    A.path = p;
    addRecent(p);
    setStatus("saved " + p + " in " + secs(t0));
    return true;
}

void save(Act then) {
    if (A.path.empty()) startDialog(1, then);
    else if (saveTo(A.path)) run(then);
}

void openFile(const std::string& p) {
    std::string err;
    ParseStats st;
    double t0 = now();
    if (!A.doc.load(p, err, &st)) return setStatus("open failed: " + p + ": " + err, true);
    A.path = p, A.mode = Mode::Idle, A.editBox = -1;
    fit(true);
    addRecent(p);
    backupMarkClean();
    char b[256];
    snprintf(b, sizeof b, "opened %zu boxes, %zu arrows in %s", st.boxes, st.arrows, secs(t0).c_str());
    std::string msg = b;
    if (st.bad) snprintf(b, sizeof b, "; skipped %zu bad lines (first: line %zu)", st.bad, st.firstBad), msg += b;
    setStatus(msg, st.bad > 0);
}

void run(Act a) {
    A.pending = Act::None;
    switch (a) {
    case Act::New:
        A.doc.clear();
        A.path.clear();
        fit(true);
        backupMarkClean();
        break;
    case Act::Open:
        if (A.openArg.empty()) startDialog(0, Act::None);
        else openFile(A.openArg), A.openArg.clear();
        break;
    case Act::Quit: A.quit = true; break;
    case Act::Stress: {
        double t0 = now();
        A.doc.generate(size_t(A.stressN));
        A.path.clear();
        fit(true);
        backupMarkClean();  // regenerated in a second; not worth a backup until edited
        setStatus("generated " + std::to_string(A.stressN) + " boxes + " + std::to_string(A.doc.nArrows) + " arrows in " + secs(t0));
    } break;
    case Act::None: break;
    }
}

void request(Act a) {  // offers to save unsaved changes first
    finishEdit();
    if (A.doc.modified && !A.bench) {
        A.pending = a;
        A.askUnsaved = true;
        return;
    }
    run(a);
}

namespace {

// ---------------------------------------------------------------- benchmark

struct BenchPhase { const char* name; double zoom; float panPx; bool rebuild; };  // zoom 0 = fit all
const BenchPhase PHASES[] = {
    {"fit all, pan inside cull margin", 0, 1, false},
    {"fit all, full cull rebuild every frame", 0, 1, true},
    {"zoom 0.05, panning", 0.05, 30, false},
    {"zoom 0.4 (text visible), panning", 0.4, 30, false},
    {"zoom 2, panning", 2, 30, false},
};
struct {
    int phase = -1, frames = 0;
    double last = 0, sum = 0, worst = 0, gpu = 0;
} B;

void benchStep() {
    const int N = 300;
    double t = now();
    Pane& p = A.pane[0];
    const RenderStats& rs = renderStats(p.rv);
    if (B.phase >= 0 && B.frames > 0) {
        double dt = t - B.last;
        B.sum += dt, B.worst = std::max(B.worst, dt), B.gpu += rs.gpuMs;
    }
    B.last = t;
    if (B.phase < 0 || ++B.frames > N) {
        if (B.phase >= 0) {
            printf("%-40s avg %6.2f ms (%4.0f fps)  worst %6.2f ms  gpu %6.2f ms  cull %6.2f ms  drawing %zu boxes %zu arrows %zu glyphs\n",
                   PHASES[B.phase].name, B.sum / N * 1e3, N / B.sum, B.worst * 1e3, B.gpu / N, rs.buildMs, rs.boxes, rs.arrows, rs.glyphs);
            fflush(stdout);
        }
        if (++B.phase >= int(sizeof PHASES / sizeof PHASES[0])) return void(A.quit = true);
        B.frames = 0, B.sum = B.worst = B.gpu = 0;
        fitNow(p);
        if (PHASES[B.phase].zoom > 0) p.view.zoom = PHASES[B.phase].zoom * A.dpr;
    }
    p.view.cx += ((B.frames / 50) % 2 ? -1 : 1) * PHASES[B.phase].panPx / p.view.zoom;  // back and forth, stays on content
    if (PHASES[B.phase].rebuild) renderInvalidate();
}

// ---------------------------------------------------------------- UI script (tests)
// One command per frame, fed to ImGui as input events so the real UI code paths run:
//   mouse X Y | wmouse WX WY (world) | down|up [1-3] | hold|release ctrl|shift|alt|space | key [ctrl+][shift+]NAME
//   type TEXT | wheel DY | wait N | shot PATH | export PATH (Export window options; set them first with: exp scale|aa|area|background|grid N, same numbers as ExportOpts) | save PATH | dump | view | arrowwidth W | keydown KEY | keyup KEY | set KEY VALUE | qset KNOB VALUE | quality | split N
//   show WINDOW | backup | open PATH | close | quit
//   expanded: click WX WY, dclick WX WY, rclick WX WY, drag WX0 WY0 WX1 WY1
struct {
    std::vector<std::string> cmds;
    size_t pos = 0;
    int wait = 0;
    float mx = 0, my = 0;
    std::string shot;
} SC;

bool loadScript(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return false;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        std::string l(line);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        float a, b, c, d;
        char op[16] = {};
        sscanf(l.c_str(), "%15s", op);
        std::string o = op;
        if ((o == "click" || o == "dclick" || o == "rclick") && sscanf(l.c_str(), "%*s %f %f", &a, &b) == 2) {
            SC.cmds.push_back("wmouse " + std::to_string(a) + " " + std::to_string(b));
            const char* btn = o == "rclick" ? " 2" : " 1";
            for (int k = 0; k < (o == "dclick" ? 2 : 1); k++) SC.cmds.push_back(std::string("down") + btn), SC.cmds.push_back(std::string("up") + btn);
        } else if (o == "drag" && sscanf(l.c_str(), "%*s %f %f %f %f", &a, &b, &c, &d) == 4) {
            SC.cmds.push_back("wmouse " + std::to_string(a) + " " + std::to_string(b));
            SC.cmds.push_back("down 1");
            for (int k = 1; k <= 8; k++)
                SC.cmds.push_back("wmouse " + std::to_string(a + (c - a) * k / 8) + " " + std::to_string(b + (d - b) * k / 8));
            SC.cmds.push_back("up 1");
        } else {
            SC.cmds.push_back(l);
        }
    }
    fclose(f);
    return true;
}

ImGuiKey keyByName(const std::string& n) {
    if (n.size() == 1 && n[0] >= 'a' && n[0] <= 'z') return ImGuiKey(ImGuiKey_A + (n[0] - 'a'));
    if (n.size() == 1 && n[0] >= '0' && n[0] <= '9') return ImGuiKey(ImGuiKey_0 + (n[0] - '0'));
    static const std::pair<const char*, ImGuiKey> K[] = {
        {"delete", ImGuiKey_Delete}, {"backspace", ImGuiKey_Backspace}, {"enter", ImGuiKey_Enter}, {"escape", ImGuiKey_Escape},
        {"left", ImGuiKey_LeftArrow}, {"right", ImGuiKey_RightArrow}, {"up", ImGuiKey_UpArrow}, {"down", ImGuiKey_DownArrow},
        {"f2", ImGuiKey_F2}, {"f3", ImGuiKey_F3}, {"home", ImGuiKey_Home}, {"end", ImGuiKey_End}, {"space", ImGuiKey_Space}, {"tab", ImGuiKey_Tab},
        {"backslash", ImGuiKey_Backslash}, {"pageup", ImGuiKey_PageUp}, {"pagedown", ImGuiKey_PageDown}};
    for (auto& k : K)
        if (n == k.first) return k.second;
    return ImGuiKey_None;
}

void dumpDoc() {
    Doc& d = A.doc;
    static double t0 = now();
    printf("DUMP t=%.3f boxes=%zu arrows=%zu selBoxes=%zu selArrows=%zu undo=%d redo=%d modified=%d\n", now() - t0, d.nBoxes, d.nArrows,
           d.nSelBoxes, d.nSelArrows, d.canUndo(), d.canRedo(), d.modified);
    if (d.boxes.size() > 50) return (void)fflush(stdout);  // stress documents: summary only
    for (uint32_t i = 0; i < d.boxes.size(); i++) {
        const Box& b = d.boxes[i];
        if (!(b.flags & F_ALIVE)) continue;
        printf("  box %u %g,%g %gx%g group=%u%s%s%s", i, b.x, b.y, b.w, b.h, d.boxGroup[i], b.flags & F_SELECTED ? " sel" : "",
               b.flags & F_LOCKED ? " locked" : "", b.flags & F_BOLD ? " bold" : "");
        if (boxAlign(b.flags) || boxVAlign(b.flags)) printf(" align=%u,%u", boxAlign(b.flags), boxVAlign(b.flags));
        if (boxStyle(b.flags)) {
            const BoxStyle& s = d.styleOf(b);
            printf(" style=radius:%g,bw:%g,border:%s,pad:%g,lh:%g,wrap:%d fill=%s", double(s.radius), double(s.bw),
                   s.hasBorder ? hexOf(s.border).c_str() : "auto", double(s.pad), double(s.lh), !s.noWrap, hexOf(b.fill).c_str());
            if (!s.img.empty()) printf(" img=%s,fit:%d", s.img.c_str(), s.fit);
        }
        printf(" text=\"%s\"\n", d.texts[i].c_str());
    }
    for (uint32_t j = 0; j < d.arrows.size(); j++) {
        const Arrow& a = d.arrows[j];
        if (!(a.flags & F_ALIVE)) continue;
        printf("  arrow %u %d->%d p0=%g,%g c0=%g,%g c1=%g,%g p1=%g,%g group=%u%s%s", j, a.from, a.to, a.p0x, a.p0y, a.c0x, a.c0y, a.c1x,
               a.c1y, a.p1x, a.p1y, d.arrowGroup[j], a.flags & F_SELECTED ? " sel" : "", a.flags & F_LOCKED ? " locked" : "");
        if ((a.flags & (F_HEAD0 | F_HEAD1)) != F_HEAD1) printf(" heads=%u", (a.flags >> 6) & 3);
        if (a.width != DEF_WIDTH) printf(" width=%g", double(a.width));
        if (a.flags & F_AUTO) printf(" auto");
        if (arrowDash(a.flags)) printf(" dash=%u", arrowDash(a.flags));
        printf("\n");
    }
    fflush(stdout);
}

void scriptStep() {  // between the backend's NewFrame and ImGui::NewFrame, so these events win
    ImGuiIO& io = ImGui::GetIO();
    // The SDL backend reports the real cursor every frame; a later event overrides it. Queue the position
    // before this command's button events, and again after a move so it applies in this same frame.
    io.AddMousePosEvent(SC.mx, SC.my);
    struct Pos { ~Pos() { ImGui::GetIO().AddMousePosEvent(SC.mx, SC.my); } } pos;
    if (SC.wait > 0) return void(SC.wait--);
    if (SC.pos >= SC.cmds.size()) return void(A.quit = true);
    const std::string& c = SC.cmds[SC.pos++];
    char op[16] = {}, arg[512] = {};
    float a = 0, b = 0;
    sscanf(c.c_str(), "%15s %511[^\n]", op, arg);
    std::string o = op, s = arg;
    auto mod = [](const std::string& n) {
        return n == "ctrl" ? ImGuiMod_Ctrl : n == "shift" ? ImGuiMod_Shift : n == "alt" ? ImGuiMod_Alt : ImGuiKey_Space;
    };
    if (o == "mouse" && sscanf(arg, "%f %f", &a, &b) == 2) SC.mx = a, SC.my = b;
    else if (o == "wmouse" && sscanf(arg, "%f %f", &a, &b) == 2) {
        ImVec2 p = toUi(a, b);
        SC.mx = p.x, SC.my = p.y;
    } else if (o == "down" || o == "up") io.AddMouseButtonEvent(s.empty() ? 0 : atoi(arg) - 1, o == "down");
    else if (o == "hold" || o == "release") io.AddKeyEvent(mod(s), o == "hold");
    else if (o == "keydown" || o == "keyup") io.AddKeyEvent(keyByName(s), o == "keydown");  // two arrows at once: diagonals
    else if (o == "key") {
        std::vector<ImGuiKey> mods;
        size_t p;
        while ((p = s.find('+')) != std::string::npos) mods.push_back(mod(s.substr(0, p))), s = s.substr(p + 1);
        for (ImGuiKey m : mods) io.AddKeyEvent(m, true);
        io.AddKeyEvent(keyByName(s), true);
        io.AddKeyEvent(keyByName(s), false);
        for (ImGuiKey m : mods) io.AddKeyEvent(m, false);
        SC.wait = 2;
    } else if (o == "type") io.AddInputCharactersUTF8(arg);
    else if (o == "wheel") io.AddMouseWheelEvent(0, float(atof(arg)));
    else if (o == "wait") SC.wait = atoi(arg);
    else if (o == "shot") SC.shot = s;
    else if (o == "export") A.exportPath = s;  // what the Export window's dialog does, without the dialog
    else if (o == "exp") {  // exp KEY N: an Export window option (scale 0/1/2 = 1x/2x/4x, aa 0..2, area 0/1, background 0..2, grid 0/1)
        char key[16] = {};
        int v = 0;
        ExportOpts& e = A.exp;
        int* f = sscanf(arg, "%15s %d", key, &v) != 2 ? nullptr : std::string(key) == "scale" ? &e.scale : std::string(key) == "aa" ? &e.aa
               : std::string(key) == "area" ? &e.area : std::string(key) == "background" ? &e.background : std::string(key) == "grid" ? &e.grid : nullptr;
        if (f) *f = v;
        else fprintf(stderr, "script: bad export option: %s\n", arg);
    }
    else if (o == "open") A.openArg = s, request(Act::Open);  // like dropping the file on the window
    else if (o == "save") saveTo(s);
    else if (o == "backup") backupNow(true);
    else if (o == "quality") printf("QUALITY level=%.2f degrade=%.2f work=%.1fms idle=%.2fs/%.2fs\n", A.level, A.ctl.degrade, A.workMs, now() - A.lastInteract, now() - A.ctl.lastInteract), fflush(stdout);
    else if (o == "qset") {  // qset KNOB VALUE: change a knob of the quality in use
        char key[64] = {};
        float v = 0;
        bool ok = sscanf(arg, "%63s %f", key, &v) == 2;
        for (int k = 0; ok && k < NQKNOBS; k++)
            if (std::string(key) == QKNOBS[k].key) {
                char* p = reinterpret_cast<char*>(&A.q) + QKNOBS[k].off;
                if (QKNOBS[k].type == 'f') *reinterpret_cast<float*>(p) = v;
                else *reinterpret_cast<int*>(p) = int(v);
                key[0] = 0;
            }
        if (!ok || key[0]) fprintf(stderr, "script: bad knob: %s\n", arg);
    }
    else if (o == "dump") dumpDoc();
    else if (o == "arrowwidth") setAllArrowWidths(float(atof(arg)));  // what Settings > View > Arrow width does
    else if (o == "view") printf("VIEW %.1f,%.1f zoom=%.3f\n", P().view.cx, P().view.cy, P().view.zoom / A.dpr), fflush(stdout);
    else if (o == "split") setSplit(atoi(arg));
    else if (o == "show") {
        bool* w = s == "stats" ? &A.showStats : s == "effi" ? &A.showEffi : s == "settings" ? &A.showSettings : s == "help" ? &A.showHelp
                : s == "find" ? &A.showFind : s == "debug" ? &A.showDebug : s == "export" ? &A.showExport : nullptr;
        if (w) *w = !*w;
        else fprintf(stderr, "script: no window %s\n", arg);
    }
    else if (o == "set") {
        char key[64] = {}, val[256] = {};
        const SKey* k = sscanf(arg, "%63s %255[^\n]", key, val) == 2 ? findSetting(key) : nullptr;
        if (!k || !settingSet(*k, val)) fprintf(stderr, "script: bad setting: %s\n", arg);
        if (k && std::string(key) == "theme") setTheme(std::max(0, themeFind(val)));
    } else if (o == "quit") A.quit = true;
    else if (o == "close") {  // like the window close button
        SDL_Event e{};
        e.type = SDL_QUIT;
        SDL_PushEvent(&e);
    } else fprintf(stderr, "script: bad command: %s\n", c.c_str());
}

// ---------------------------------------------------------------- window, scale, frame

SDL_HitTestResult hitTest(SDL_Window* w, const SDL_Point* p, void*) {
    if (S.titleBar) return SDL_HITTEST_NORMAL;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(w, &ww, &wh);
    if (!(SDL_GetWindowFlags(w) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP))) {
        const int e = 5;  // resize borders of a window without decorations
        bool l = p->x < e, r = p->x >= ww - e, t = p->y < e, b = p->y >= wh - e;
        if (t && l) return SDL_HITTEST_RESIZE_TOPLEFT;
        if (t && r) return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (b && l) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (b && r) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (t) return SDL_HITTEST_RESIZE_TOP;
        if (b) return SDL_HITTEST_RESIZE_BOTTOM;
        if (l) return SDL_HITTEST_RESIZE_LEFT;
        if (r) return SDL_HITTEST_RESIZE_RIGHT;
    }
    const SDL_Rect& d = A.dragRect;  // the document title in the toolbar
    if (p->x >= d.x && p->x < d.x + d.w && p->y >= d.y && p->y < d.y + d.h) return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

// UI scale: remembered for this display, else the setting, else automatic (Xft.dpi). The canvas follows, so
// 100% zoom is the same physical size on a laptop and on a TV.
void updateScale() {
    int di = SDL_GetWindowDisplayIndex(A.win);
    const char* dn = di >= 0 ? SDL_GetDisplayName(di) : nullptr;
    A.displayName = dn ? dn : "display";
    float sc = S.uiScale;
    if (sc > 0) {
        std::string key = A.displayName + "=";
        for (size_t a = 0; a < S.uiScales.size();) {
            size_t e = S.uiScales.find(';', a);
            std::string item = S.uiScales.substr(a, e == std::string::npos ? std::string::npos : e - a);
            if (item.compare(0, key.size(), key) == 0) sc = float(atof(item.c_str() + key.size()));
            a = e == std::string::npos ? S.uiScales.size() : e + 1;
        }
    }
    if (sc <= 0) sc = displayDpiScale(A.win);
    if (sc <= 0) sc = 1;
    sc = std::clamp(sc, 0.5f, 4.f);
    float dpr = sc * A.fbScale;
    if (sc != A.ui) A.ui = sc, A.fontsDirty = true;
    if (dpr != A.dpr) {  // keep the zoom percentage
        for (Pane& p : A.pane) p.view.zoom *= dpr / A.dpr;
        A.dpr = dpr;
    }
}

void frame() {
    SDL_GL_GetDrawableSize(A.win, &A.fbW, &A.fbH);
    int ww = 0, wh = 0;
    SDL_GetWindowSize(A.win, &ww, &wh);
    float fbs = ww > 0 ? float(A.fbW) / float(ww) : 1.f;
    if (fbs != A.fbScale) A.fbScale = fbs, A.fontsDirty = true;
    updateScale();
    if (A.themeChanged || A.fontsDirty) applyUiStyle(), A.themeChanged = A.fontsDirty = false;
    pollDialog();

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    if (!SC.cmds.empty()) scriptStep();
    ImGui::NewFrame();
    toolbar();
    statusBar();
    layoutPanes();
    for (int i = 0; i < A.nPanes; i++) {
        Pane& p = A.pane[i];
        if (!p.fitPending || ImGui::GetFrameCount() <= 2) continue;
        fitNow(p);
        p.fitPending = false;
        if (A.viewSet && i == 0) p.view.cx = A.viewArg.cx, p.view.cy = A.viewArg.cy, p.view.zoom = A.viewArg.zoom, A.viewSet = false;
    }
    paneWidgets();
    editWindow();
    windows();
    popups();
    if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) shortcuts(), canvasInput();
    overlay();
    rulers();
    if (A.bench) benchStep();
    std::string t = (A.path.empty() ? std::string("untitled") : A.path.substr(A.path.find_last_of('/') + 1)) + (A.doc.modified ? " *" : "") + " - fastchart";
    static std::string title;
    if (t != title) title = t, SDL_SetWindowTitle(A.win, t.c_str());

    double tq = now();
    bool interacting = A.mode != Mode::Idle || A.panning || tq - A.lastInteract < 0.1;
    A.level = A.bench ? 0.f : A.ctl.update(A.q, A.workMs, interacting, tq);
    ImGui::Render();

    ImVec4 bg = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
    glViewport(0, 0, A.fbW, A.fbH);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(bg.x, bg.y, bg.z, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    renderUpload(A.doc);
    RenderParams rp = renderParams();
    bool moving = A.mode == Mode::Move;
    double gpu = 0;
    for (int i = 0; i < A.nPanes; i++) {
        Pane& p = A.pane[i];
        int glY = A.fbH - int(p.y) - p.view.h;
        uint64_t before = renderStats(p.rv).redraws;
        renderView(A.doc, p.rv, p.view, int(p.x), glY, moving ? A.dragX : 0, moving ? A.dragY : 0, rp);
        if (renderStats(p.rv).redraws != before) gpu += renderStats(p.rv).gpuMs;
    }
    if (!A.exportPath.empty()) {  // after the panes: the export draws offscreen and leaves the window alone
        std::string path = A.exportPath;
        A.exportPath.clear();
        exportNow(path);
    }
    if (renderOutOfMemory()) setStatus("out of GPU memory: drawing stopped; save your work (Ctrl+S)", true);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    A.workMs = std::max((now() - A.frameStart) * 1000, gpu);
    if (!SC.shot.empty()) {
        printf("%s %s\n", renderScreenshot(SC.shot.c_str(), 0, 0, A.fbW, A.fbH) ? "wrote" : "failed to write", SC.shot.c_str());
        SC.shot.clear();
    }
    if (!A.shotPath.empty() && ++A.frame >= 5) {
        bool ok = renderScreenshot(A.shotPath.c_str(), 0, 0, A.fbW, A.fbH);
        printf("%s %s\n", ok ? "wrote" : "failed to write", A.shotPath.c_str());
        A.quit = true;
    }
}

void handleEvent(const SDL_Event& e) {
    ImGui_ImplSDL2_ProcessEvent(&e);
    if (e.type == SDL_QUIT) {
        if (!A.scripted) backupNow(true);  // SIGTERM arrives as SDL_QUIT: the session may not wait for the dialog
        request(Act::Quit);
    } else if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE) {
        request(Act::Quit);
    } else if (e.type == SDL_DROPFILE) {
        A.openArg = e.drop.file;
        SDL_free(e.drop.file);
        request(Act::Open);
    } else if (e.type == THEME_EVENT) {
        setTheme(themeIndex);  // a theme file was saved
    }
}

void onFatalX() { emergencySave(); }

}  // namespace

// ---------------------------------------------------------------- headless: -export, -export-list, -measure
// No visible window, no ImGui, and nothing of the user's is touched: settings.conf, profiles.conf, themes, backups
// and the recent list are neither read nor written. S keeps its built-in defaults plus this command line's flags,
// and the look is RenderParams' own (the light theme's values) with the High quality knobs.

namespace {

struct ExportJob { std::string path; double scale = 1; bool hasRegion = false; double region[4] = {}; };

bool headlessGl(std::string& err) {
    std::string gpuName;
    if (!selectGpu(S.gpu, gpuName, err)) return false;
    bool up = false;  // the configured driver, SDL's own choice, then no display at all (EGL surfaceless)
    for (const char* drv : {S.video == "auto" ? "" : S.video.c_str(), "", "offscreen"}) {
        SDL_SetHint(SDL_HINT_VIDEODRIVER, drv);
        if ((up = SDL_Init(SDL_INIT_VIDEO) == 0)) break;
    }
    if (!up) return err = std::string("SDL_Init: ") + SDL_GetError(), false;
    platformEarlyX();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    A.win = SDL_CreateWindow("fastchart export", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!A.win) return retryOnDefaultGpu("window"), err = std::string("SDL_CreateWindow: ") + SDL_GetError(), false;
    SDL_GLContext gl = SDL_GL_CreateContext(A.win);
    if (!gl) return retryOnDefaultGpu("context"), err = std::string("OpenGL 4.3 context: ") + SDL_GetError(), false;
    SDL_GL_MakeCurrent(A.win, gl);
    if (renderInit(err)) return true;
    retryOnDefaultGpu(err.c_str());
    return false;
}

// -1: not a headless run. Otherwise the process exit code.
int headlessMain(int argc, char** argv) {
    auto keyOf = [](const std::string& a) {
        if (a.size() < 2 || a[0] != '-') return std::string();
        std::string k = a.substr(a[1] == '-' ? 2 : 1);
        return k.substr(0, k.find('='));
    };
    bool want = false;
    for (int i = 1; i < argc; i++) {
        std::string k = keyOf(argv[i]);
        want |= k == "export" || k == "export-list" || k == "measure";
    }
    if (!want) return -1;
    auto fail = [](const std::string& m) { return fprintf(stderr, "fastchart: %s\n", m.c_str()), 1; };
    std::string file, exportPath, listPath, bg = "#ffffff", err;
    ExportJob one;
    double margin = -1;
    bool measure = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i], key = keyOf(a), val;
        if (key.empty()) {
            file = a;
            continue;
        }
        size_t eq = a.find('=');
        auto next = [&]() -> std::string {
            if (eq != std::string::npos) return a.substr(eq + 1);
            return i + 1 < argc ? argv[++i] : (err = "missing value for " + a, std::string());
        };
        if (key == "measure") measure = true;
        else if (key == "export") exportPath = next();
        else if (key == "export-list") listPath = next();
        else if (key == "export-bg") bg = next();
        else if (key == "export-scale") {
            if (val = next(); sscanf(val.c_str(), "%lf", &one.scale) != 1) err = "bad -export-scale " + val;
        } else if (key == "export-margin") {
            if (val = next(); sscanf(val.c_str(), "%lf", &margin) != 1 || margin < 0) err = "bad -export-margin " + val;
        } else if (key == "export-region") {
            val = next();
            double* r = one.region;
            one.hasRegion = sscanf(val.c_str(), "%lf,%lf,%lf,%lf", r, r + 1, r + 2, r + 3) == 4 && r[2] > 0 && r[3] > 0;
            if (!one.hasRegion) err = "bad -export-region " + val + " (x,y,w,h in world units)";
        } else if (const SKey* k = findSetting(key)) {
            if (val = next(); !settingSet(*k, val)) err = "bad value '" + val + "' for -" + key;
        } else err = "unknown option " + a;
        if (!err.empty()) return fail(err);
    }
    if (file.empty()) return fail("no input file");
    ExportOpts o;  // 4 x 4 samples per px, PNG level 8, JPG quality 90
    if (bg == "transparent") o.background = 2;
    else if (parseHexColor(bg, o.bgColor)) o.background = 3;
    else return fail("bad -export-bg " + bg + " (#rrggbb or transparent)");
    std::vector<ExportJob> jobs;
    if (!exportPath.empty()) one.path = exportPath, jobs.push_back(one);
    if (!listPath.empty()) {  // out.png scale [x y w h]; the path may hold spaces, the numbers are the last fields
        FILE* f = fopen(listPath.c_str(), "r");
        if (!f) return fail("cannot read " + listPath);
        char line[4096];
        for (int ln = 1; fgets(line, sizeof line, f); ln++) {
            std::string l = line;
            while (!l.empty() && isspace(static_cast<unsigned char>(l.back()))) l.pop_back();
            if (l.empty() || l[0] == '#') continue;
            std::vector<double> nums;
            while (nums.size() < 5) {  // peel numbers off the end
                size_t sp = l.find_last_of(" \t");
                char* end = nullptr;
                double v = sp == std::string::npos ? 0 : strtod(l.c_str() + sp + 1, &end);
                if (sp == std::string::npos || !end || *end || end == l.c_str() + sp + 1) break;
                nums.insert(nums.begin(), v);
                l.erase(l.find_last_not_of(" \t", sp) + 1);
            }
            ExportJob j;
            j.path = l;
            if (nums.size() == 5) j.hasRegion = true, j.scale = nums[0], std::copy(nums.begin() + 1, nums.end(), j.region);
            else if (nums.size() == 1) j.scale = nums[0];
            else if (!nums.empty()) err = "want: out.png scale [x y w h]";
            if (j.hasRegion && !(j.region[2] > 0 && j.region[3] > 0)) err = "empty region";
            if (!err.empty()) return fclose(f), fail(listPath + " line " + std::to_string(ln) + ": " + err);
            jobs.push_back(j);
        }
        fclose(f);
    }
    for (const ExportJob& j : jobs)
        if (!(j.scale >= 0.02 && j.scale <= 8)) return fail("scale " + std::to_string(j.scale) + " for " + j.path + " is outside 0.02 .. 8");

    if (!renderFontInit(err, jobs.empty())) return fail(err);  // measuring alone needs no glyph images and no GL
    Doc& d = A.doc;
    ParseStats st;
    std::vector<uint32_t> boxes;
    std::vector<int64_t> ids;
    if (!d.load(file, err, &st, &boxes, &ids)) return fail("cannot open " + file + ": " + err);
    if (st.bad) fprintf(stderr, "fastchart: %s: skipped %zu bad lines (first: line %zu)\n", file.c_str(), st.bad, st.firstBad);
    if (measure) {
        for (size_t k = 0; k < boxes.size(); k++) {
            const Box& b = d.boxes[boxes[k]];
            if (d.texts[boxes[k]].empty()) continue;
            float tw = 0, th = 0;
            int lines = 0;
            renderMeasure(d, boxes[k], tw, th, lines);
            printf("%lld\t%.7g\t%.7g\t%.7g\t%.7g\t%.7g\t%.7g\t%d\n", ids[k] >= 0 ? (long long)ids[k] : -(long long)(k + 1), double(b.x),
                   double(b.y), double(b.w), double(b.h), double(tw), double(th), lines);
        }
        fflush(stdout);
    }
    if (jobs.empty()) return 0;
    if (!headlessGl(err)) return fail(err);
    RenderParams p;
    uint32_t bc = 0;
    if (!S.boxBorder.empty() && parseHexColor(S.boxBorder, bc)) p.borderColor = bc | 0xff000000u;
    p.widthScale = S.arrowWidthScale, p.minLinePx = S.minLinePx;
    p.textSharpness = S.textSharpness, p.textWeight = S.textWeight, p.textGamma = S.textGamma;
    applyQuality(exportQuality(), 0, p);
    renderUpload(d);
    int rc = 0;
    for (const ExportJob& j : jobs) {
        ExportOpts jo = o;
        std::string path = exportResolve(j.path, jo);
        ExportLayout L = exportRegion(d, j.scale, j.hasRegion ? j.region : nullptr, margin, jo.format);
        if (exportWrite(d, L, jo, p, path, err)) printf("wrote %s %dx%d\n", path.c_str(), L.w, L.h);
        else rc = fail(path + ": " + err);
    }
    fflush(stdout);
    return rc;
}

}  // namespace

int main(int argc, char** argv) {
    startArgv = argv;
    if (int rc = headlessMain(argc, argv); rc >= 0) return rc;
    loadSettings();
    A.doc.def.lineWidth = S.arrowWidth;
    if (!S.boxFill.empty()) parseHexColor(S.boxFill, A.doc.def.fill);
    std::string file;
    size_t stress = 0;
    double vx = 0, vy = 0, vz = 1;
    int winW = 1600, winH = 1000;
    bool sizeSet = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a.empty() || a[0] != '-' || a == "-") {
            file = a;
            continue;
        }
        std::string key = a.substr(a[1] == '-' ? 2 : 1), val;
        size_t eq = key.find('=');
        bool inl = eq != std::string::npos;
        if (inl) val = key.substr(eq + 1), key = key.substr(0, eq);
        auto next = [&]() -> std::string {
            if (inl) return val;
            if (i + 1 >= argc) fprintf(stderr, "missing value for %s\n", a.c_str()), exit(2);
            return argv[++i];
        };
        if (key == "h" || key == "help") return printf("%s%s", USAGE, settingsHelp().c_str()), 0;
        if (key == "bench") A.bench = true;
        else if (key == "stress") stress = strtoull(next().c_str(), nullptr, 10);
        else if (key == "shot") A.shotPath = next();
        else if (key == "view") A.viewSet = sscanf(next().c_str(), "%lf,%lf,%lf", &vx, &vy, &vz) == 3 && vz > 0;
        else if (key == "size") sizeSet = sscanf(next().c_str(), "%d,%d", &winW, &winH) == 2;
        else if (key == "script") {
            if (!loadScript(next())) return fprintf(stderr, "cannot read script\n"), 2;
        } else if (const SKey* k = findSetting(key)) {
            std::string v = next(), fileValue = settingGet(*k);
            if (v == "list" && key == "gpu") {
                std::vector<GpuInfo> g = listGpus();
                for (size_t n = 0; n < g.size(); n++)
                    printf("%zu %-8s %s %s [%s]%s\n", n + 1, g[n].name.c_str(), g[n].pci.c_str(), g[n].model.c_str(), g[n].driver.c_str(),
                           g[n].boot ? " (desktop)" : "");
                printf("auto: the NVIDIA GPU when its driver is loaded, else the desktop one\n");
                return 0;
            }
            if (v == "list" && key == "theme") return printf("%s", themeList().c_str()), 0;
            if (v == "list" && key == "effi") {
                for (const Profile& p : profiles()) printf("%s%s\n", p.name.c_str(), p.builtin ? " (built-in)" : "");
                return 0;
            }
            if (!settingSet(*k, v)) return fprintf(stderr, "bad value '%s' for -%s\n", v.c_str(), key.c_str()), 2;
            markCliOverride(*k, fileValue);
        } else {
            return fprintf(stderr, "unknown option %s (fastchart -help lists them)\n", a.c_str()), 2;
        }
    }
    std::string gpuName, err;
    if (!selectGpu(S.gpu, gpuName, err)) return fprintf(stderr, "fastchart: %s\n", err.c_str()), 2;
    if (!S.video.empty() && S.video != "auto") SDL_SetHint(SDL_HINT_VIDEODRIVER, S.video.c_str());
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        fprintf(stderr, "SDL_Init (%s): %s; trying the default video driver\n", S.video.c_str(), SDL_GetError());
        SDL_SetHint(SDL_HINT_VIDEODRIVER, "");
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) return fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()), 1;
    }
    THEME_EVENT = SDL_RegisterEvents(1);
    platformEarlyX();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    A.scripted = A.bench || !A.shotPath.empty() || !SC.cmds.empty();
    Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (!A.scripted && !sizeSet) flags |= SDL_WINDOW_MAXIMIZED;
    if (!A.scripted && !S.titleBar) flags |= SDL_WINDOW_BORDERLESS;
    A.win = SDL_CreateWindow("fastchart", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, std::max(winW, 200), std::max(winH, 150), flags);
    if (!A.win) return retryOnDefaultGpu("window"), fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()), 1;
    setAppIcon(A.win);
    SDL_GLContext gl = SDL_GL_CreateContext(A.win);
    if (!gl) return retryOnDefaultGpu("context"), fprintf(stderr, "OpenGL 4.3 context: %s\n", SDL_GetError()), 1;
    SDL_GL_MakeCurrent(A.win, gl);
    if (A.bench || SDL_GL_SetSwapInterval(S.vsync) != 0) SDL_GL_SetSwapInterval(A.bench ? 0 : S.vsync == -1 ? 1 : S.vsync);
    if (!renderInit(err)) {
        retryOnDefaultGpu(err.c_str());
        fprintf(stderr, "fastchart: %s\n", err.c_str());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "fastchart", err.c_str(), A.win);
        return 1;
    }
    printf("fastchart: %s (SDL video: %s, GPU: %s)\n", renderInfo().c_str(), SDL_GetCurrentVideoDriver(), gpuName.c_str());
    fflush(stdout);
    if (flags & SDL_WINDOW_MAXIMIZED) SDL_MaximizeWindow(A.win);  // some window managers ignore the creation flag
    SDL_SetWindowHitTest(A.win, hitTest, nullptr);
    platformInit(A.win, onFatalX);
    printf("%s", platformInfo().c_str());
    backupInit();
    int ti = S.theme.empty() ? themeDefault() : themeFind(S.theme);
    if (ti < 0) fprintf(stderr, "fastchart: unknown theme '%s'; themes:\n%s", S.theme.c_str(), themeList().c_str()), ti = themeDefault();
    setTheme(ti);
    themeWatch(THEME_EVENT);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigInputTextCursorBlink = false;  // frames are only drawn on input
    ImGui_ImplSDL2_InitForOpenGL(A.win, gl);
    ImGui_ImplOpenGL3_Init("#version 430");
    A.pane[0].rv = renderNewView();
    A.pane[1].rv = renderNewView();
    A.profile = findProfile(S.effi);
    if (A.profile < 0) setStatus("unknown efficiency profile '" + S.effi + "' (-effi list)", true), A.profile = std::max(0, findProfile("Everyday"));
    A.q = profiles()[size_t(A.profile)].q;
    A.frameHist.assign(240, 0.f);

    SDL_GL_GetDrawableSize(A.win, &A.fbW, &A.fbH);
    int ww = 0, wh = 0;
    SDL_GetWindowSize(A.win, &ww, &wh);
    A.fbScale = ww > 0 ? float(A.fbW) / float(ww) : 1.f;
    A.dpr = A.fbScale;
    updateScale();
    for (Pane& p : A.pane) p.view.w = A.fbW, p.view.h = A.fbH, p.view.zoom = A.dpr;
    if (!file.empty()) openFile(file);
    else if (stress) A.stressN = int(std::min<size_t>(stress, 20000000)), run(Act::Stress);
    else if (S.reopen && !A.scripted && !S.lastFile.empty() && access(S.lastFile.c_str(), R_OK) == 0) {
        openFile(S.lastFile);
        if (!A.viewSet) A.viewSet = sscanf(S.lastView.c_str(), "%lf,%lf,%lf", &vx, &vy, &vz) == 3 && vz > 0;
    } else {
        fit(true);
    }
    A.viewArg.cx = vx, A.viewArg.cy = vy, A.viewArg.zoom = vz;

    int settle = 3;  // frames still to draw after the last event (ImGui needs a couple to settle)
    while (!A.quit) {
        SDL_Event e;
        if (!A.scripted && settle <= 0) {
            double t = now(), wake = 1e9;  // seconds until something needs a frame without input
            if (!A.status.empty()) {
                double left = 6.0 - (t - A.statusT);
                if (left <= 0) A.status.clear();
                else wake = std::min(wake, left);
            }
            if (double due = backupDueIn(); due >= 0) wake = std::min(wake, due + 0.01);
            if (A.level > 0 && A.q.interactiveLod) wake = std::min(wake, std::max(0.0, A.ctl.lastInteract + 0.26 - t));  // full quality redraw
            if (A.showStats || A.showDebug) wake = std::min(wake, 1.0);
            if (A.settingsDirty) wake = std::min(wake, std::max(0.0, A.settingsDirtyT + 1.05 - t));
            int ms = wake >= 1e8 ? -1 : int(wake * 1000) + 1;
            if (ms < 0 ? SDL_WaitEvent(&e) : SDL_WaitEventTimeout(&e, ms)) handleEvent(e);
            settle = 3;
        }
        while (SDL_PollEvent(&e)) handleEvent(e), settle = 3;
        if (!A.bench && S.fps > 0) {  // frame cap: wait out the frame interval, still taking events
            double next = A.lastPresent + 1.0 / S.fps;
            for (double w; (w = next - now()) > 0.0005;)
                if (SDL_WaitEventTimeout(&e, std::max(1, int(w * 1000)))) {
                    handleEvent(e);
                    while (SDL_PollEvent(&e)) handleEvent(e);
                    settle = 3;
                }
        }
        settle--;
        A.frameStart = now();
        try {
            frame();
        } catch (const std::bad_alloc&) {  // the action that ran out of memory is lost; the document is not
            if (ImGui::GetCurrentContext()->WithinFrameScope) ImGui::EndFrame();
            setStatus("out of memory: the last action did not finish. Save your work (Ctrl+S)", true);
        }
        SDL_GL_SwapWindow(A.win);
        double t = now();
        A.frameHist[A.histPos] = float(A.workMs);
        A.histPos = (A.histPos + 1) % A.frameHist.size();
        A.lastPresent = t;
        A.frames++;
        backupTick();
        if (A.settingsDirty && t - A.settingsDirtyT > 1) {
            if (!A.scripted) {
                char v[96];
                snprintf(v, sizeof v, "%.9g,%.9g,%.9g", P().view.cx, P().view.cy, P().view.zoom);
                S.lastView = v;
                if (!saveSettings(err)) setStatus("saving settings failed: " + err, true);
            }
            A.settingsDirty = false;
        }
    }

    if (!A.scripted) {
        char v[96];
        snprintf(v, sizeof v, "%.9g,%.9g,%.9g", P().view.cx, P().view.cy, P().view.zoom);
        S.lastView = v;
        if (!saveSettings(err)) fprintf(stderr, "fastchart: saving settings failed: %s\n", err.c_str());
        backupOnExit();
    }
    if (A.dlgThread.joinable()) A.dlgThread.detach();  // an open file dialog dies with the process
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DeleteContext(gl);
    SDL_DestroyWindow(A.win);
    SDL_Quit();
    return 0;
}
