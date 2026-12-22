// The building blocks of Passband's own layout.
#pragma once
#include "deck.h"
#include <functional>

namespace kit
{
    constexpr ImU32 LIME = IM_COL32(200, 255, 0, 255), ORANGE = IM_COL32(255, 128, 0, 255), VIOLET = IM_COL32(172, 84, 255, 255), PINK = IM_COL32(255, 64, 150, 255),
                    SKY = IM_COL32(60, 185, 255, 255), WHITE = IM_COL32(250, 250, 252, 255), DIM = IM_COL32(142, 142, 152, 255), EDGE = IM_COL32(74, 74, 84, 255), INK = IM_COL32(9, 9, 11, 255), RED = IM_COL32(255, 70, 70, 255);

    inline ImVec2 cells(float c, float r) { return ImVec2(c * UW, r * UH); }
    ImU32 blend(ImU32 a, ImU32 b, float t);
    ImU32 rainbow(float t); // walks through the accent colours, repeating every 1.0

    void text(ImDrawList *l, ImVec2 p, ImU32 col, const char *s);
    void logo(ImDrawList *l, ImVec2 p, const char *word, float shimmer); // two rows tall

    // A rounded box with its title set into the top edge. Content goes between begin and end.
    void begin_card(const char *id, const char *title, ImVec2 pos, ImVec2 size, ImU32 col, const char *note = nullptr, int pad = 1);
    void end_card();
    void frame(ImDrawList *l, const char *title, ImVec2 pos, ImVec2 size, ImU32 col, const char *note = nullptr);

    bool chunky(const char *label, float width, ImU32 col, bool enabled = true); // three rows, soft top and bottom
    bool tabs(const char *id, const char *const *names, int n, int &sel, ImU32 col);
    void label(const char *name, float column = 17); // dim label on the left, control fills the rest
    void gap(float rows = 1);
    // While one of these lives, settings get a blank row between them. Lists stay tight.
    struct Roomy
    {
        Roomy() { ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, UH)); }
        ~Roomy() { ImGui::PopStyleVar(); }
        static bool on() { return ImGui::GetStyle().ItemSpacing.y >= UH; }
    };
    void meter(float value, float width, ImU32 col); // smooth bar, value 0..1
    void art_satellite(ImVec2 pos, ImVec2 size, const char *line1, const char *line2);

    void splash(float t, bool ready, const std::vector<std::string> &log);
    void transition(); // starts the page-change sweep
    void effects(Frame &f);
}

namespace ui
{
    void init();
    void draw();
}
