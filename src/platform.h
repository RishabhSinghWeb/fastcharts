// platform.h - Linux/X11 specifics: GPU choice, X error handling, touchpad pinch, display scale, paths, memory.
#pragma once
#include <SDL.h>

#include <cstddef>
#include <string>
#include <vector>

struct GpuInfo {
    std::string name;   // short name used by -gpu: intel, nvidia, amd (+ a number when repeated)
    std::string pci;    // 0000:01:00.0
    std::string driver; // kernel driver: i915, nvidia, nouveau, amdgpu
    std::string model;  // from pci.ids when available
    bool boot = false;  // the GPU the desktop starts on
};
std::vector<GpuInfo> listGpus();
// RGBA8 (red in the low byte) app icon drawn in code: a tile with two boxes and a curved arrow. n x n pixels.
std::vector<uint32_t> appIconPixels(int n);
void setAppIcon(SDL_Window* w);
// spec: auto, a 1-based number from listGpus(), a name, or a PCI address. Sets the environment variables that
// pick the GPU; must run before SDL loads the GL library.
bool selectGpu(const std::string& spec, std::string& chosen, std::string& err);

// X error handlers that log instead of exiting, and touchpad pinch gestures (XInput 2.4). Call after the window
// exists. onFatalX runs when the X connection dies (the process exits right after it returns).
void platformInit(SDL_Window* win, void (*onFatalX)());
// The same logging X error handler, installed right after SDL_Init so a GPU driver that refuses a GLX context
// returns an error to SDL instead of exiting the process. Counts errors in platformXErrors().
void platformEarlyX();
int platformXErrors();
std::string platformInfo();  // what platformInit found, for the debug panel
// Pinch state collected from X events; the app reads and clears it each frame.
struct Pinch { bool active = false, began = false, ended = false; float scale = 1, x = 0, y = 0, dx = 0, dy = 0; };
extern Pinch pinch;
bool takePinch(Pinch& out);  // true when something happened since the last call
float displayDpiScale(SDL_Window* win);  // Xft.dpi / 96, 0 when unknown

size_t memAvailable();  // bytes, 0 when unknown
size_t memRss();
std::string exeDir();
std::string configDir();  // ~/.config/fastchart, created on demand
std::string dataDir();    // ~/.local/share/fastchart, created on demand
bool makeDirs(const std::string& path);
bool writeFileAtomic(const std::string& path, const std::string& data, std::string& err);
void openInFileManager(const std::string& path);
std::string timestampNow(const char* fmt);  // strftime of the local time
