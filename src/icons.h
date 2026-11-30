// icons.h - Material Icons (assets/MaterialIcons-Regular.ttf, Apache 2.0) merged into the UI font, so icons scale
// with the UI. Use them as ImGui labels: ICON_UNDO "##undo". Names after // are the Material names
// (fonts.google.com/icons). Color goes by how often an icon is used: the frequent ones each get their own color,
// the rarely used ones a muted grey, the rest the text color (theme keys icon.<group>, see themes/common.theme);
// iconGroup() finds it from a label. Adding one: a #define, its pair in ICON_RANGES, a row in ICON_GROUPS if colored.
#pragma once
#include <cstring>

#define ICON_NEW         "\xee\xa2\x9c"  // note_add U+E89C
#define ICON_OPEN        "\xee\x8b\x88"  // folder_open U+E2C8
#define ICON_DROPDOWN    "\xee\x97\x85"  // arrow_drop_down U+E5C5
#define ICON_SAVE        "\xee\x85\xa1"  // save U+E161
#define ICON_SAVE_AS     "\xee\xad\xa0"  // save_as U+EB60
#define ICON_EXPORT      "\xee\x9a\xb8"  // ios_share U+E6B8
#define ICON_SELECT      "\xee\xbd\x92"  // highlight_alt U+EF52
#define ICON_BOX         "\xee\x8f\x86"  // crop_square U+E3C6
#define ICON_ARROW       "\xef\x87\xa1"  // north_east U+F1E1
#define ICON_UNDO        "\xee\x85\xa6"  // undo U+E166
#define ICON_REDO        "\xee\x85\x9a"  // redo U+E15A
#define ICON_GROUP       "\xee\x85\xa2"  // select_all U+E162
#define ICON_UNGROUP     "\xee\xae\xb6"  // deselect U+EBB6
#define ICON_LOCK        "\xee\xa2\x97"  // lock U+E897
#define ICON_UNLOCK      "\xee\xa2\x98"  // lock_open U+E898
#define ICON_DELETE      "\xee\xa1\xb2"  // delete U+E872
#define ICON_SNAP        "\xef\x80\x96"  // grid_4x4 U+F016
#define ICON_GRID        "\xee\x8f\xac"  // grid_on U+E3EC
#define ICON_ALIGN       "\xee\x80\x8f"  // align_horizontal_center U+E00F
#define ICON_MAGNET      "\xef\x87\x8d"  // anchor U+F1CD
#define ICON_FIT         "\xee\xa8\x90"  // fit_screen U+EA10
#define ICON_SPLIT       "\xee\xa5\x89"  // vertical_split U+E949
#define ICON_SPLIT_H     "\xef\x81\xad"  // splitscreen U+F06D
#define ICON_FIND        "\xee\xa2\xb6"  // search U+E8B6
#define ICON_STATS       "\xee\x93\xbc"  // query_stats U+E4FC
#define ICON_EFFI        "\xee\xa7\xa4"  // speed U+E9E4
#define ICON_SETTINGS    "\xee\xa2\xb8"  // settings U+E8B8
#define ICON_HELP        "\xee\xa3\xbd"  // help_outline U+E8FD
#define ICON_STRESS      "\xee\xa9\x8b"  // science U+EA4B
#define ICON_AL_LEFT     "\xee\x88\xb6"  // format_align_left U+E236
#define ICON_AL_CENTER   "\xee\x88\xb4"  // format_align_center U+E234
#define ICON_AL_RIGHT    "\xee\x88\xb7"  // format_align_right U+E237
#define ICON_VA_TOP      "\xee\x89\x9a"  // vertical_align_top U+E25A
#define ICON_VA_MIDDLE   "\xee\x89\x99"  // vertical_align_center U+E259
#define ICON_VA_BOTTOM   "\xee\x89\x98"  // vertical_align_bottom U+E258
#define ICON_BOLD        "\xee\x88\xb8"  // format_bold U+E238
#define ICON_ARRANGE     "\xee\xa1\xb1"  // dashboard U+E871
#define ICON_FILL        "\xee\x88\xba"  // format_color_fill U+E23A
#define ICON_TEXT_COLOR  "\xee\x88\xbc"  // format_color_text U+E23C
#define ICON_LINE_COLOR  "\xee\x88\xab"  // border_color U+E22B
#define ICON_LINE_WIDTH  "\xee\xa4\x9a"  // line_weight U+E91A
#define ICON_TEXT_SIZE   "\xee\x89\x85"  // format_size U+E245
#define ICON_HEAD        "\xee\xa5\x81"  // arrow_right_alt U+E941 (mirrored for the start head)
#define ICON_MINIMIZE    "\xee\xa4\xb1"  // minimize U+E931
#define ICON_MAXIMIZE    "\xee\x8f\x86"  // crop_square U+E3C6
#define ICON_RESTORE     "\xee\x8f\xa0"  // filter_none U+E3E0
#define ICON_CLOSE       "\xee\x97\x8d"  // close U+E5CD
#define ICON_ZOOM_OUT    "\xee\x85\x9b"  // remove U+E15B
#define ICON_ZOOM_IN     "\xee\x85\x85"  // add U+E145
#define ICON_MORE        "\xee\x97\x93"  // more_horiz U+E5D3
#define ICON_INFO        "\xee\xa2\x8e"  // info U+E88E
#define ICON_COLOR       "\xee\x90\x8a"  // palette U+E40A
#define ICON_CLEAR       "\xee\x88\xb9"  // format_clear U+E239

// codepoints used above, as ImGui glyph ranges (pairs, 0-terminated)
#define ICON_RANGES 0xE00F, 0xE00F, 0xE145, 0xE145, 0xE15A, 0xE15A, 0xE15B, 0xE15B, 0xE161, 0xE161, 0xE162, 0xE162, 0xE166, 0xE166, 0xE22B, 0xE22B, 0xE234, 0xE234, 0xE236, 0xE236, 0xE237, 0xE237, 0xE238, 0xE238, 0xE239, 0xE239, 0xE23A, 0xE23A, 0xE23C, 0xE23C, 0xE245, 0xE245, 0xE258, 0xE258, 0xE259, 0xE259, 0xE25A, 0xE25A, 0xE2C8, 0xE2C8, 0xE3C6, 0xE3C6, 0xE3E0, 0xE3E0, 0xE3EC, 0xE3EC, 0xE40A, 0xE40A, 0xE4FC, 0xE4FC, 0xE5C5, 0xE5C5, 0xE5CD, 0xE5CD, 0xE5D3, 0xE5D3, 0xE6B8, 0xE6B8, 0xE871, 0xE871, 0xE872, 0xE872, 0xE88E, 0xE88E, 0xE897, 0xE897, 0xE898, 0xE898, 0xE89C, 0xE89C, 0xE8B6, 0xE8B6, 0xE8B8, 0xE8B8, 0xE8FD, 0xE8FD, 0xE91A, 0xE91A, 0xE931, 0xE931, 0xE941, 0xE941, 0xE949, 0xE949, 0xE9E4, 0xE9E4, 0xEA10, 0xEA10, 0xEA4B, 0xEA4B, 0xEB60, 0xEB60, 0xEBB6, 0xEBB6, 0xEF52, 0xEF52, 0xF016, 0xF016, 0xF06D, 0xF06D, 0xF1CD, 0xF1CD, 0xF1E1, 0xF1E1, 0

enum IconGroup { IG_SELECT, IG_BOX, IG_ARROW, IG_HISTORY, IG_DELETE, IG_SAVE, IG_FIT, IG_RARE, IG_COUNT };
inline const char* const ICON_GROUP_KEYS[IG_COUNT] = {"icon.select", "icon.box", "icon.arrow", "icon.history", "icon.delete", "icon.save", "icon.fit", "icon.rare"};

// Color group of a label that starts with an icon; -1 = the text color (everyday but not constant use, window buttons).
inline int iconGroup(const char* label) {
    static const struct { const char* icon; int group; } ICON_GROUPS[] = {
        {ICON_SELECT, IG_SELECT},
        {ICON_BOX, IG_BOX},
        {ICON_ARROW, IG_ARROW},
        {ICON_UNDO, IG_HISTORY},
        {ICON_REDO, IG_HISTORY},
        {ICON_DELETE, IG_DELETE},
        {ICON_SAVE, IG_SAVE},
        {ICON_FIT, IG_FIT},
        {ICON_NEW, IG_RARE},
        {ICON_SAVE_AS, IG_RARE},
        {ICON_EXPORT, IG_RARE},
        {ICON_SPLIT, IG_RARE},
        {ICON_SPLIT_H, IG_RARE},
        {ICON_STATS, IG_RARE},
        {ICON_EFFI, IG_RARE},
        {ICON_SETTINGS, IG_RARE},
        {ICON_HELP, IG_RARE},
        {ICON_STRESS, IG_RARE},
        {ICON_INFO, IG_RARE},
    };
    for (auto& e : ICON_GROUPS)
        if (strncmp(label, e.icon, 3) == 0) return e.group;
    return -1;
}
