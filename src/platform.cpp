// platform.cpp - see platform.h
#include "platform.h"

#include <SDL_syswm.h>
#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

Pinch pinch;

namespace {

int xiOpcode = -1;
bool pinchPending = false;
std::string info;
void (*fatalCb)() = nullptr;
int xErrors = 0;

std::string readSmall(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return {};
    char b[256] = {};
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    std::string s(b, n);
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

// Protocol errors are logged and ignored: by default Xlib prints them and exits, which loses the document.
int onXError(Display* d, XErrorEvent* e) {
    if (xErrors++ < 20) {
        char msg[256] = {};
        XGetErrorText(d, e->error_code, msg, sizeof msg);
        fprintf(stderr, "fastchart: X error ignored: %s (request %d.%d)\n", msg, e->request_code, e->minor_code);
    }
    return 0;
}

int onXIOError(Display*) {
    fprintf(stderr, "fastchart: lost the connection to the X server\n");
    if (fatalCb) fatalCb();
    return 0;  // Xlib exits when this returns
}

// SDL calls this while the X event is still valid. Pinch gestures are recorded; every other raw X event is dropped
// so it does not wake the event loop.
int eventFilter(void*, SDL_Event* e) {
    if (e->type != SDL_SYSWMEVENT) return 1;
    const SDL_SysWMmsg* m = e->syswm.msg;
    if (!m || m->subsystem != SDL_SYSWM_X11) return 0;
    const XEvent& xe = m->msg.x11.event;
    if (xe.type != GenericEvent || xe.xcookie.extension != xiOpcode || !xe.xcookie.data) return 0;
    int t = xe.xcookie.evtype;
    if (t != XI_GesturePinchBegin && t != XI_GesturePinchUpdate && t != XI_GesturePinchEnd) return 0;
    const auto* g = static_cast<const XIGesturePinchEvent*>(xe.xcookie.data);
    if (t == XI_GesturePinchBegin) pinch.began = pinch.active = true;
    if (t == XI_GesturePinchEnd) pinch.ended = true, pinch.active = false;
    pinch.scale = float(g->scale);
    pinch.x = float(g->event_x), pinch.y = float(g->event_y);
    pinch.dx += float(g->delta_x), pinch.dy += float(g->delta_y);
    pinchPending = true;
    return 1;
}

void initPinch(Display* dpy, Window w) {
    int ev = 0, er = 0;
    if (!XQueryExtension(dpy, "XInputExtension", &xiOpcode, &ev, &er)) {
        info += "touchpad pinch: no XInput extension\n";
        return;
    }
    int major = 2, minor = 4;
    if (XIQueryVersion(dpy, &major, &minor) != Success || major * 100 + minor < 204) {
        info += "touchpad pinch: needs XInput 2.4, the X server offers " + std::to_string(major) + "." + std::to_string(minor) + "\n";
        return;
    }
    // add the gesture bits to whatever SDL already selected on the window for all master devices
    unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {};
    int n = 0;
    if (XIEventMask* cur = XIGetSelectedEvents(dpy, w, &n)) {
        for (int i = 0; i < n; i++)
            if (cur[i].deviceid == XIAllMasterDevices) memcpy(bits, cur[i].mask, std::min(size_t(cur[i].mask_len), sizeof bits));
        XFree(cur);
    }
    XISetMask(bits, XI_GesturePinchBegin);
    XISetMask(bits, XI_GesturePinchUpdate);
    XISetMask(bits, XI_GesturePinchEnd);
    XIEventMask m{XIAllMasterDevices, int(sizeof bits), bits};
    XISelectEvents(dpy, w, &m, 1);
    XSync(dpy, False);
    SDL_EventState(SDL_SYSWMEVENT, SDL_ENABLE);
    SDL_SetEventFilter(eventFilter, nullptr);
    info += "touchpad pinch: XInput " + std::to_string(major) + "." + std::to_string(minor) + " gestures selected\n";
}

Display* x11Display(SDL_Window* win, Window* w = nullptr) {
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (!win || !SDL_GetWindowWMInfo(win, &wm) || wm.subsystem != SDL_SYSWM_X11) return nullptr;
    if (w) *w = wm.info.x11.window;
    return wm.info.x11.display;
}

std::string pciModel(const std::string& vendor, const std::string& device) {
    for (const char* p : {"/usr/share/misc/pci.ids", "/usr/share/hwdata/pci.ids"}) {
        FILE* f = fopen(p, "r");
        if (!f) continue;
        char line[512];
        bool inVendor = false;
        std::string r;
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '#' || line[0] == '\n') continue;
            if (line[0] != '\t') {
                if (inVendor) break;
                inVendor = strncmp(line, vendor.c_str(), 4) == 0;
            } else if (inVendor && line[1] != '\t' && strncmp(line + 1, device.c_str(), 4) == 0) {
                r = line + 7;
                while (!r.empty() && (r.back() == '\n' || r.back() == '\r')) r.pop_back();
                break;
            }
        }
        fclose(f);
        return r;
    }
    return {};
}

}  // namespace

std::vector<GpuInfo> listGpus() {
    std::vector<GpuInfo> v;
    const std::string base = "/sys/bus/pci/devices/";
    if (DIR* d = opendir(base.c_str())) {
        while (dirent* e = readdir(d)) {
            if (e->d_name[0] == '.') continue;
            std::string dir = base + e->d_name;
            if (readSmall(dir + "/class").rfind("0x03", 0) != 0) continue;  // display controllers
            GpuInfo g;
            g.pci = e->d_name;
            std::string vendor = readSmall(dir + "/vendor"), device = readSmall(dir + "/device");
            g.boot = readSmall(dir + "/boot_vga") == "1";
            char link[512] = {};
            ssize_t n = readlink((dir + "/driver").c_str(), link, sizeof link - 1);
            if (n > 0) g.driver = strrchr(link, '/') ? strrchr(link, '/') + 1 : link;
            g.name = vendor == "0x8086" ? "intel" : vendor == "0x10de" ? "nvidia" : vendor == "0x1002" ? "amd" : "gpu";
            if (vendor.size() == 6 && device.size() == 6) g.model = pciModel(vendor.substr(2), device.substr(2));
            v.push_back(g);
        }
        closedir(d);
    }
    std::sort(v.begin(), v.end(), [](const GpuInfo& a, const GpuInfo& b) { return a.pci < b.pci; });
    for (size_t i = 0; i < v.size(); i++) {  // nvidia, nvidia2, ...
        int same = 0;
        for (size_t k = 0; k < i; k++) same += v[k].name.rfind(v[i].name, 0) == 0;
        if (same) v[i].name += std::to_string(same + 1);
    }
    return v;
}

bool selectGpu(const std::string& spec, std::string& chosen, std::string& err) {
    std::vector<GpuInfo> gpus = listGpus();
    const GpuInfo* g = nullptr;
    if (spec.empty() || spec == "auto" || spec == "0") {
        // the discrete NVIDIA GPU draws millions of objects several times faster than the integrated one
        // FASTCHART_NVIDIA_FAILED: an earlier start found the NVIDIA GPU unable to give a context (see main.cpp)
        if (access("/proc/driver/nvidia/version", R_OK) == 0 && !getenv("FASTCHART_NVIDIA_FAILED"))
            for (const GpuInfo& x : gpus)
                if (x.driver == "nvidia") g = &x;
        if (!g) {
            chosen = "default";
            return true;
        }
    } else {
        char* end = nullptr;
        long n = strtol(spec.c_str(), &end, 10);
        if (*end == 0 && n >= 1 && size_t(n) <= gpus.size()) g = &gpus[size_t(n - 1)];
        for (const GpuInfo& x : gpus)
            if (!g && (x.name == spec || x.pci == spec || x.pci.substr(5) == spec)) g = &x;
        if (!g && spec == "default") {
            chosen = "default";
            return true;
        }
        if (!g) {
            err = "unknown GPU '" + spec + "' (see -gpu list)";
            return false;
        }
    }
    unsetenv("__NV_PRIME_RENDER_OFFLOAD");
    unsetenv("__GLX_VENDOR_LIBRARY_NAME");
    unsetenv("__EGL_VENDOR_LIBRARY_FILENAMES");
    unsetenv("DRI_PRIME");
    if (g->driver == "nvidia") {  // PRIME render offload
        setenv("__NV_PRIME_RENDER_OFFLOAD", "1", 1);
        setenv("__GLX_VENDOR_LIBRARY_NAME", "nvidia", 1);
        setenv("__EGL_VENDOR_LIBRARY_FILENAMES", "/usr/share/glvnd/egl_vendor.d/10_nvidia.json", 1);
    } else if (!g->boot) {  // Mesa: pick the device by PCI address
        std::string p = "pci-" + g->pci;
        std::replace(p.begin() + 4, p.end(), ':', '_');
        std::replace(p.begin() + 4, p.end(), '.', '_');
        setenv("DRI_PRIME", p.c_str(), 1);
    }
    chosen = g->name + " (" + g->pci + (g->model.empty() ? "" : ", " + g->model) + ")";
    return true;
}

void platformInit(SDL_Window* win, void (*onFatalX)()) {
    fatalCb = onFatalX;
    Window w = 0;
    Display* dpy = x11Display(win, &w);
    if (!dpy) {
        info += std::string("video driver ") + SDL_GetCurrentVideoDriver() + ": no X11 error handlers or pinch gestures\n";
        return;
    }
    XSetErrorHandler(onXError);
    XSetIOErrorHandler(onXIOError);
    info += "X errors: logged, not fatal\n";
    initPinch(dpy, w);
}

void platformEarlyX() { XSetErrorHandler(onXError); }
int platformXErrors() { return xErrors; }

std::string platformInfo() { return info + (xErrors ? "X errors so far: " + std::to_string(xErrors) + "\n" : ""); }

bool takePinch(Pinch& out) {
    if (!pinchPending) return false;
    out = pinch;
    pinch.began = pinch.ended = false;
    pinch.dx = pinch.dy = 0;
    pinchPending = false;
    return true;
}

float displayDpiScale(SDL_Window* win) {
    Display* dpy = x11Display(win);
    if (!dpy) return 0;
    const char* rms = XResourceManagerString(dpy);  // GNOME sets Xft.dpi from the text and display scale
    const char* p = rms ? strstr(rms, "Xft.dpi:") : nullptr;
    if (!p) return 0;
    double dpi = atof(p + 8);
    return dpi > 0 ? float(dpi / 96.0) : 0.f;
}

size_t memAvailable() {
    FILE* f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[256];
    size_t kb = 0;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "MemAvailable: %zu kB", &kb) == 1) break;
    fclose(f);
    return kb * 1024;
}

size_t memRss() {
    size_t pages = 0, rss = 0;
    FILE* f = fopen("/proc/self/statm", "r");
    if (!f) return 0;
    if (fscanf(f, "%zu %zu", &pages, &rss) != 2) rss = 0;
    fclose(f);
    return rss * size_t(sysconf(_SC_PAGESIZE));
}

std::string exeDir() {
    char b[4096] = {};
    ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1);
    if (n <= 0) return ".";
    std::string s(b, size_t(n));
    return s.substr(0, s.find_last_of('/'));
}

bool makeDirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); i++)
        if (i == path.size() || path[i] == '/')
            if (mkdir(path.substr(0, i).c_str(), 0755) != 0 && errno != EEXIST) return false;
    return true;
}

static std::string xdgDir(const char* env, const char* fallback) {
    const char* e = getenv(env);
    const char* home = getenv("HOME");
    std::string d = e && *e ? std::string(e) : std::string(home ? home : "/tmp") + fallback;
    d += "/fastchart";
    makeDirs(d);
    return d;
}
std::string configDir() { return xdgDir("XDG_CONFIG_HOME", "/.config"); }
std::string dataDir() { return xdgDir("XDG_DATA_HOME", "/.local/share"); }

bool writeFileAtomic(const std::string& path, const std::string& data, std::string& err) {
    std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return err = strerror(errno), false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        err = strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

void openInFileManager(const std::string& path) {
    std::string q = "'";
    for (char c : path) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    q += "'";
    if (system(("xdg-open " + q + " >/dev/null 2>&1 &").c_str()) != 0) fprintf(stderr, "fastchart: xdg-open failed\n");
}

std::string timestampNow(const char* fmt) {
    time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    char b[64];
    strftime(b, sizeof b, fmt, &tm);
    return b;
}

// ---------------------------------------------------------------- app icon

std::vector<uint32_t> appIconPixels(int n) {
    std::vector<uint32_t> px(size_t(n) * size_t(n));
    float k = n / 128.f;  // drawn on a 128 grid
    auto rrect = [](float x, float y, float x0, float y0, float x1, float y1, float r) {  // signed distance
        float qx = std::fabs(x - (x0 + x1) / 2) - ((x1 - x0) / 2 - r), qy = std::fabs(y - (y0 + y1) / 2) - ((y1 - y0) / 2 - r);
        return std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) + std::min(std::max(qx, qy), 0.f) - r;
    };
    // the arrow: cubic from the bottom of the upper box, turning right into the lower box
    float bx[33], by[33];
    for (int i = 0; i <= 32; i++) {
        float t = i / 32.f, u = 1 - t;
        bx[i] = u * u * u * 44 + 3 * u * u * t * 44 + 3 * u * t * t * 40 + t * t * t * 50;
        by[i] = u * u * u * 54 + 3 * u * u * t * 80 + 3 * u * t * t * 92 + t * t * t * 92;
    }
    for (int py = 0; py < n; py++)
        for (int pxi = 0; pxi < n; pxi++) {
            float x = (pxi + 0.5f) / k, y = (py + 0.5f) / k, aa = 0.5f / k;
            float r = 0, g = 0, b = 0, a = 0;
            auto over = [&](float d, float cr, float cg, float cb) {  // straight alpha "over" with 1 px smoothing
                float c = std::clamp(0.5f - d / (2 * aa), 0.f, 1.f), na = c + a * (1 - c);
                if (na <= 0) return;
                r = (cr * c + r * a * (1 - c)) / na, g = (cg * c + g * a * (1 - c)) / na, b = (cb * c + b * a * (1 - c)) / na;
                a = na;
            };
            float shade = 1 - 0.25f * y / 128;
            over(rrect(x, y, 4, 4, 124, 124, 26), 0.17f * shade, 0.40f * shade, 0.66f * shade);
            over(rrect(x, y, 16, 22, 72, 54, 7), 0.86f, 0.91f, 0.98f);
            over(rrect(x, y, 58, 78, 112, 106, 7), 1.0f, 0.82f, 0.45f);
            float dl = 1e9f;
            for (int i = 0; i < 32; i++) {
                float ex = bx[i + 1] - bx[i], ey = by[i + 1] - by[i];
                float t = std::clamp(((x - bx[i]) * ex + (y - by[i]) * ey) / (ex * ex + ey * ey), 0.f, 1.f);
                dl = std::min(dl, std::hypot(x - bx[i] - t * ex, y - by[i] - t * ey));
            }
            over(dl - 3.2f, 1, 1, 1);
            // arrowhead: tip at the lower box's left edge
            float dh = std::max({48 - x, (y - 92) * 0.8f + (x - 58) * 0.6f, -(y - 92) * 0.8f + (x - 58) * 0.6f});
            over(dh, 1, 1, 1);
            auto q = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.f, 1.f) * 255)); };
            px[size_t(py) * size_t(n) + size_t(pxi)] = q(r) | q(g) << 8 | q(b) << 16 | q(a) << 24;
        }
    return px;
}

void setAppIcon(SDL_Window* w) {
    static std::vector<uint32_t> px = appIconPixels(128);
    SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom(px.data(), 128, 128, 32, 128 * 4, SDL_PIXELFORMAT_ABGR8888);
    if (!s) return;
    SDL_SetWindowIcon(w, s);
    SDL_FreeSurface(s);
}
