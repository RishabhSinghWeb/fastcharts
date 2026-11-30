// theme.h - UI and canvas colors and sizes from theme files: themes/common.theme sets every key, each theme's
// own file overrides any of them. The list of themes (names, files, default) is THEMES in theme.cpp.
#pragma once
#include <cstdint>
#include <string>

#include "icons.h"
#include "imgui.h"

struct Theme {
    std::string name;
    // canvas, RGBA8 with red in the low byte (like document colors)
    uint32_t bg = 0, gridMinor = 0, gridMajor = 0, sel = 0, selLocked = 0;
    float borderShade = 0.55f;
    int adapt = 0;  // draw document colors with inverted lightness
    // overlays and chrome, ImGui colors
    ImU32 handle = 0, handleFill = 0, guide = 0, rubber = 0, attach = 0, rulerBg = 0, rulerText = 0, rulerTick = 0;
    ImU32 rulerMark = 0, splitter = 0, ok = 0, err = 0;
    ImU32 icon[IG_COUNT] = {};  // icon color per group (icons.h); 0 = the text color
    float rulerPx = 20, fontPx = 16, handlePx = 4.5f;  // UI units at 100% scale
    ImGuiStyle style;  // ImGui colors and sizes at 100% scale
};
extern Theme T;

int themeCount();
const char* themeName(int i);
int themeDefault();
int themeFind(const std::string& nameOrNumber);  // index, -1 if unknown
bool themeLoad(int i, std::string& err);         // on failure T keeps working built-in values
std::string themeDir();
std::string themeList();                         // "1 light (default)\n2 dark\n..."
void themeWatch(uint32_t sdlEvent);              // pushes sdlEvent when a file in themeDir() changes
