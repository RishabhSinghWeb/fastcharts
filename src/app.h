// app.h - state shared by the app modules:
//   main.cpp    window, frame loop, events, files, --script test driver, benchmark
//   canvas.cpp  panes (split views), coordinates, mouse and keyboard on the canvas, overlays, rulers, snapping
//   ui.cpp      toolbar, text editor, status bar and debug panel, windows (stats, effi, settings, find, help)
//   backup.cpp  rotating backups and crash-time emergency saves
// The document (doc.h) and the renderer (render.h) know nothing about these.
#pragma once
#include <SDL.h>

#include <atomic>
#include <cmath>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "doc.h"
#include "export.h"
#include "imgui.h"
#include "render.h"
#include "settings.h"

enum class Tool { Select, Box, Arrow };
enum class Mode { Idle, Pending, Rubber, Move, Resize, Handle, NewBox, NewArrow };
enum class Act { None, New, Open, Quit, Stress };

struct Pane {
    View view;           // camera; w, h = canvas size in framebuffer px
    float x = 0, y = 0;  // canvas top-left corner in framebuffer px, window coordinates (y down)
    int rv = -1;         // renderer view id
    bool fitPending = false;
};

struct App {
    SDL_Window* win = nullptr;
    Doc doc;
    Pane pane[2];
    int nPanes = 1, cur = 0;  // cur: the pane the mouse works in (and keyboard view commands apply to)
    int split = 0;            // 0 one view, 1 side by side, 2 stacked
    float splitFrac = 0.5f;
    bool splitDrag = false;
    Tool tool = Tool::Select;
    Mode mode = Mode::Idle;
    std::string path;
    bool quit = false;
    float fbScale = 1;  // framebuffer px per window unit
    float ui = 1;       // UI scale
    float dpr = 1;      // framebuffer px per world unit at 100% zoom (ui * fbScale)
    float uiTop = 0, uiBottom = 0;  // framebuffer px covered by the toolbar and the status bar
    int fbW = 1, fbH = 1;
    bool viewSet = false;
    View viewArg;
    std::string displayName;

    // current mouse press, positions in framebuffer px and world units
    float downX = 0, downY = 0, downWX = 0, downWY = 0;
    float lastX = -1, lastY = -1;
    View lastView;
    bool additive = false, pressedSelected = false, panning = false, rightDown = false, shiftDown = false;
    float rightX = 0, rightY = 0, rightTravel = 0;  // press point and travel of a right or Shift+left drag
    int hitBox = -1, hitArrow = -1;
    MoveSet ms;
    std::vector<std::pair<uint32_t, Arrow>> autoMove;  // F_AUTO arrows re-routed live during a move, with their old shape
    float dragX = 0, dragY = 0, primX = 0, primY = 0;  // live drag offset; snap reference point
    int resBox = -1, resHandle = -1;
    Box resOrig{};
    std::vector<uint32_t> resArrows;
    int hArrow = -1, hKind = -1;  // dragged arrow handle: 0 start, 1 start handle, 2 end handle, 3 end
    float hGrabX = 0, hGrabY = 0;
    int hoverBox = -1;  // attach target while placing an arrow end
    int newFrom = -1;
    int hoverObj = 0;   // under the cursor while idle: 0 nothing, 1 object
    double lastInteract = 0;

    // snap to align: edges and centers of the boxes in view, collected when a drag starts
    std::vector<float> alignX, alignY;
    Rect moveBounds{};
    float guideX = NAN, guideY = NAN;  // world positions of the guides shown

    // text editing
    int editBox = -1, editPane = 0;
    int editEndFrame = -1;             // the Enter / Esc that ended an edit must not reach the canvas shortcuts
    std::string editOrig;
    uint64_t liveEdits = 0;            // text changes not yet in the undo history

    // keyboard linking: 1 = a new box (Ctrl+E / Ctrl+L in the editor), its arrow's tail picked with the arrow keys;
    // 2 = an arrow from a box (Ctrl+A), its head picked with the arrow keys. Enter (or typing, for 1) makes it.
    struct KLink { int kind = 0, tail = -1, head = -1, style = -1; Rect box{}; bool rev = false; } link;

    // internal clipboard: the system clipboard gets text only up to a size X11 handles
    Clip clip;
    std::string clipText;

    std::string status;
    double statusT = 0;
    bool statusErr = false;
    std::vector<std::pair<std::string, std::string>> log;  // time, message

    std::thread dlgThread;
    std::atomic<bool> dlgDone{false};
    bool dlgActive = false;
    int dlgKind = 0;  // 0 open, 1 save, 2 export
    Act dlgThen = Act::None;
    std::string dlgResult;
    Act pending = Act::None;
    bool askUnsaved = false, askStress = false;
    int stressN = 1000000;
    std::string openArg;  // file for Act::Open (command line, drag and drop); empty = ask
    std::string exportPath;  // set by the Export dialog or the script's `export`; written by the frame after the panes
    ExportOpts exp;          // Export window options (kept for the session)

    // windows
    bool showStats = false, showEffi = false, showSettings = false, showFind = false, showHelp = false, showDebug = false;
    bool showExport = false;
    bool findFocus = false;

    // quality
    Quality q;        // knobs in use (the selected profile, possibly edited)
    int profile = 1;  // index in profiles()
    bool qEdited = false;
    QualityCtl ctl;
    float level = 0;  // quality lowering used this frame

    // frame timing
    double frameStart = 0, lastPresent = 0, workMs = 0;
    std::vector<float> frameHist;  // work ms of the last frames
    size_t histPos = 0;
    uint64_t frames = 0;

    bool themeChanged = true, fontsDirty = true, settingsDirty = false;
    double settingsDirtyT = 0;
    SDL_Rect dragRect{};  // toolbar area that moves the window (no title bar)
    bool bench = false, scripted = false;
    std::string shotPath;
    int frame = 0;
};
extern App A;

double now();
void setStatus(const std::string& s, bool err = false);
std::string secs(double t0);
void settingsChanged();

// canvas.cpp
Pane& P();  // A.pane[A.cur]
void layoutPanes();
int paneAt(float mx, float my);  // framebuffer px; -1 outside every canvas
void setSplit(int mode);
void toWorld(float px, float py, float& wx, float& wy);  // window framebuffer px -> world, current pane
void toPx(float wx, float wy, float& px, float& py);
ImVec2 toUi(float wx, float wy);
float snapv(float v);
bool snapping();
double zoomMin();
double zoomMax();
void zoomAt(double px, double py, double f);  // window framebuffer px
void zoomTo(Pane& p, double zoom);
void fit(bool allPanes = false);
void fitNow(Pane& p);
void centerOn(Pane& p, const Rect& r, bool zoomToFit);
int singleBox();
int singleArrow();
void canvasInput();
void shortcuts();
void overlay();
void rulers();
void paneWidgets();
void doUndo();
void doRedo();
void copySel();
void pasteClipboard();
void duplicateSel();
void toggleLock();
void toggleBold();
void escape();
void arrange(int op);
void toggleHead(uint32_t arrow, bool start);
void setHeads(uint32_t mask, bool on);
template <class F> void editBoxes(const char* tag, int what, F&& f) {
    std::vector<uint32_t> sel = A.doc.selBoxes();
    A.doc.beginUndo(tag, true);
    for (uint32_t i : sel) {
        if (A.doc.boxes[i].flags & F_LOCKED) continue;
        A.doc.saveBox(i);
        f(A.doc.boxes[i]);
        A.doc.touchBox(i, what);
    }
    A.doc.endUndo();
}
template <class F> void editArrows(const char* tag, int what, F&& f) {
    std::vector<uint32_t> sel = A.doc.selArrows();
    A.doc.beginUndo(tag, true);
    for (uint32_t j : sel) {
        if (A.doc.arrows[j].flags & F_LOCKED) continue;
        A.doc.saveArrow(j);
        f(A.doc.arrows[j]);
        A.doc.touchArrow(j, what);
    }
    A.doc.endUndo();
}

// ui.cpp
void finishEdit();
void cancelEdit();
void startEdit(int b);
void setAllArrowWidths(float w);
// keyboard building (canvas.cpp): called from the editor with the box being edited
void kbNewBox(int box);             // Ctrl+N: a box to the right of box, edited next
void kbLink(bool child, int box);   // Ctrl+E: a sibling (arrow from the parent), Ctrl+L: a child (arrow from box)
void kbArrow(int box, bool reverse);  // Ctrl+A: an arrow from box to a box picked with the arrow keys; Ctrl+Shift+A: into box
void linkOverlay(ImDrawList* dl);
void editType(const std::string& s);  // ui.cpp: text into the active editor
void setAllBoxFills(uint32_t c);         // boxes with the default fill and new boxes; coalesced undo       // every arrow and the default for new ones, one undo step
bool iconButton(const char* label, ImVec2 size = ImVec2(0, 0), bool on = false, int group = -1);  // ui.cpp
void editWindow();                        // formatting bar and keys of the in-place text editor
bool editHit(float mx, float my);         // framebuffer point over the box being edited (current pane)
void editPress(float mx, float my, bool shift, bool dbl);  // caret / word selection at the point
void editMouse(float mx, float my);       // drag-selecting while the button is down
void editOverlay(ImDrawList* dl);         // caret and selection over the box (current pane)
void toolbar();
void statusBar();
void popups();
void windows();
void applyUiStyle();  // theme + UI scale -> ImGui style and fonts (between frames)
void findNext(int dir);

// main.cpp
void request(Act a);
void run(Act a);
void save(Act then = Act::None);
bool saveTo(const std::string& p);
void openFile(const std::string& p);
void startDialog(int kind, Act then);
void addRecent(const std::string& p);
RenderParams renderParams(bool full = false);  // full: best quality profile, no automatic lowering (export)
bool exportNow(const std::string& path);       // writes the active view or the diagram with A.exp; sets the status
void setTheme(int i);
