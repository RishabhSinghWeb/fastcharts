// settings.h - user settings (command line flags and config file share one registry), efficiency profiles and
// the dynamic quality controller. No GUI code here.
#pragma once
#include <string>
#include <vector>

#include "render.h"

// Performance vs quality knobs. A profile is one set of these. When frames are slow the controller moves each knob
// toward its QKNOBS[].fast value, by up to maxDegrade (0..1).
struct Quality {
    float textMinPx = 3, arrowPointPx = 2, headMinPx = 1.5f, curveQuality = 1, spriteMaxPx = 64, aaPx = 1;
    float renderScale = 1, cullMargin = 0.5f;
    int textSupersample = 1, borders = 1, cache = 1, threads = 8;
    int autoQuality = 1, interactiveLod = 1;
    float targetFps = 50, maxDegrade = 0.6f;
};
struct QKnob { const char* key; const char* label; char type; size_t off; float lo, hi, fast; const char* help; };
extern const QKnob QKNOBS[];  // type 'f' float, 'b' bool (int 0/1), 'i' int; fast < 0: never lowered
extern const int NQKNOBS;

struct Profile { std::string name; Quality q; bool builtin = false; };
std::vector<Profile>& profiles();  // built-in ones first
Quality exportQuality();           // the built-in High quality knobs, without reading profiles.conf (headless export)
int findProfile(const std::string& name);
bool saveProfiles(std::string& err);  // custom ones only

// Fills the cost fields of p from q lowered by `level` (0 = as set, 1 = all the way to the fast values).
void applyQuality(const Quality& q, float level, RenderParams& p);

struct QualityCtl {
    float degrade = 0;      // where auto quality sits now (0..maxDegrade)
    float level = 0;        // what the last frame used
    double lastInteract = -1e9;
    // Feed the cost of the last frame; returns the level for the next one.
    float update(const Quality& q, double workMs, bool interacting, double now);
    bool refineDue(const Quality& q, double now) const;  // a lowered still frame should be redrawn at full quality
};

struct Settings {
    // view and rendering
    int fps = 60;     // frame cap, 0 = unlimited
    int vsync = 1;    // 0 off, 1 on, -1 adaptive
    int rulers = 1, grid = 1, snap = 1, snapAlign = 1, magnet = 1;
    float gridSize = 10, magnetPx = 14, arrowWidthScale = 1, minLinePx = 1, arrowWidth = 2;
    int adaptColors = -1;  // -1 = the theme decides
    float textSharpness = 1, textWeight = 0, textGamma = 1;
    int subpixel = 0;
    std::string effi = "Everyday";
    // UI
    std::string theme;   // name or number, empty = default
    float uiScale = 0;   // 0 = automatic
    std::string uiScales;  // remembered per display: name=scale;name=scale
    std::string uiFont;  // TrueType file, empty = the canvas font
    float uiFontPx = 0;  // 0 = from the theme
    int uiOversample = 2, uiPixelSnap = 0;
    float uiRasterMul = 1;
    int titleBar = 0;
    // startup only
    std::string gpu = "auto", video = "x11";
    std::string boxFill, boxBorder;  // #rrggbb; empty = built-in fill / darker fill
    // files
    int backups = 1, backupKeep = 10, backupHours = 10;
    float backupMinutes = 5;
    int reopen = 1;
    std::string lastFile, lastView, recent;  // recent: '\n' separated
};
extern Settings S;

struct SKey { const char* key; char type; void* ptr; float lo, hi; const char* help; };  // type 'i' 'f' 's'
const std::vector<SKey>& settingKeys();
const SKey* findSetting(const std::string& key);
bool settingSet(const SKey& k, const std::string& value);
std::string settingGet(const SKey& k);
std::string settingsPath();
void loadSettings();
bool saveSettings(std::string& err);
void markCliOverride(const SKey& k, const std::string& fileValue);  // keeps command line values out of the file
std::string cliForChanges();  // command line flags that reproduce the settings that differ from the defaults
std::string settingsHelp();   // one line per flag
