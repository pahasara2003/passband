// Shared pieces of the terminal front end that hosts SatDump's own GUI.
#pragma once
#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include <cstdint>
#include <string>
#include <vector>

// ImGui works in "units": a terminal cell is always UW x UH units, so text lands exactly on cells.
constexpr float UW = 8;
extern float UH;

struct Cell
{
    uint32_t ch = ' ', fg = 0, bg = 0;
    bool bold = false, clear = false; // clear: no background, the picture underneath shows
    bool operator==(const Cell &o) const { return ch == o.ch && fg == o.fg && bg == o.bg && bold == o.bold && clear == o.clear; }
    bool operator!=(const Cell &o) const { return !(*this == o); }
};

struct Region // a rectangle of cells drawn as pixels
{
    int c0, r0, c1, r1, w = 0, h = 0;
    uint64_t hash = 0;
    std::vector<uint32_t> px;
};

struct Frame
{
    int cols = 0, rows = 0;
    std::vector<Cell> cells;
    std::vector<Region> regions;
};

namespace term
{
    extern bool kitty;
    extern int cols, rows, cell_w, cell_h;
    bool open();
    void close();
    bool read_input(int timeout_ms); // false when nothing arrived
    void present(Frame &f);
    void set_clipboard(const char *text);
}

namespace render
{
    void setup_textures();
    void frame(ImDrawData *data, Frame &out);
}

namespace deck
{
    void mark_graph(ImDrawList *list, ImRect rect);
    struct Marked
    {
        ImDrawList *list;
        ImRect rect;
    };
    extern std::vector<Marked> graphs;
    extern ImRect nav_rect;
    extern ImDrawList *nav_list;
    extern int want_tab;    // main tab asked for by a shortcut, -1 for none
    extern bool want_quit, want_help, want_log;
    extern bool config_ready;
    extern std::string *module_title; // set just before a module draws: receives its window title
    extern ImFont *logo_font;
}

namespace live
{
    void start();
    void stop();
    float panel_width(float total);
    void draw(); // fills the current child window
    bool shown();
    std::string note();
    void toggle();
}

namespace picker
{
    int client(int argc, char **argv); // runs when SatDump launches us as its file dialog
    void start(const char *self);
    void stop();
    void draw();
}
