#include <algorithm>
// SatDump calls these through the dynamic linker, so the versions here replace its own:
// a cell-sized font, the Passband colours, and marks that read well as text.
#include "kit.h"
#include "core/backend.h"
#include "core/config.h"
#include "core/style.h"
#include "common/widgets/frequency_input.h"
#include <dlfcn.h>

namespace deck
{
    std::vector<Marked> graphs;
    ImRect nav_rect;
    ImDrawList *nav_list = nullptr;
    ImFont *logo_font = nullptr;
    int want_tab = -1;
    bool want_quit = false, want_help = false, want_log = false, config_ready = false;
    std::string *module_title = nullptr;

    void mark_graph(ImDrawList *list, ImRect rect)
    {
        rect.ClipWith(list->_CmdHeader.ClipRect);
        if (rect.GetWidth() > 0 && rect.GetHeight() > 0)
            graphs.push_back({list, rect});
    }
}

template <class F>
static F original(const char *symbol)
{
    return (F)dlsym(RTLD_NEXT, symbol);
}

static ImColor rgb(int r, int g, int b, float a = 1) { return ImColor(r / 255.f, g / 255.f, b / 255.f, a); }

namespace style
{
    static void own_colors();
    void setStyle()
    {
        ImGuiStyle &s = ImGui::GetStyle();
        if (!deck::config_ready) // the start screen runs before SatDump has read its settings
        {
            own_colors();
            return;
        }
        // Any theme picked in Settings keeps its own colours; the default one gets Passband's.
        static auto orig = original<void (*)()>("_ZN5style8setStyleEv");
        orig();
        ImVec4 colors[ImGuiCol_COUNT];
        memcpy(colors, s.Colors, sizeof colors);
        s = ImGuiStyle();
        memcpy(s.Colors, colors, sizeof colors);
        ui_scale = 1;
        s.WindowPadding = s.FramePadding = s.ItemSpacing = s.ItemInnerSpacing = ImVec2(UW, 0);
        s.CellPadding = ImVec2(UW / 2, 0);
        s.WindowMinSize = ImVec2(UW * 4, UH);
        s.IndentSpacing = UW * 2;
        s.ScrollbarSize = s.GrabMinSize = UW;
        s.WindowBorderSize = s.ChildBorderSize = s.PopupBorderSize = s.FrameBorderSize = s.TabBorderSize = s.TabBarBorderSize = 0;
        s.WindowRounding = s.ChildRounding = s.PopupRounding = s.FrameRounding = s.ScrollbarRounding = s.GrabRounding = s.TabRounding = 0;
        s.SeparatorTextBorderSize = 1;
        s.SeparatorTextPadding = ImVec2(UW, 0);
        s.TabMinWidthForCloseButton = FLT_MAX;
        s.DisplaySafeAreaPadding = s.DisplayWindowPadding = ImVec2(0, 0);
        s.AntiAliasedLines = s.AntiAliasedLinesUseTex = s.AntiAliasedFill = false;
        s.CircleTessellationMaxError = .3f;
        s.HoverDelayNormal = .3f;

        std::string name = satdump::config::main_cfg["user_interface"]["theme"]["value"];
        if (name == "Dark")
            own_colors();
    }

    static void own_colors()
    {
        ImGuiStyle &s = ImGui::GetStyle();
        ImColor bg = rgb(9, 9, 11), panel = rgb(21, 21, 24), raised = rgb(36, 36, 41), line = rgb(64, 64, 72), text = rgb(240, 240, 242), dim = rgb(142, 142, 152),
                lime = rgb(200, 255, 0), white = rgb(255, 255, 255), orange = rgb(255, 128, 0), violet = rgb(172, 84, 255), pink = rgb(255, 64, 150), sky = rgb(60, 185, 255), none = rgb(0, 0, 0, 0);
        ImVec4 *c = s.Colors;
        c[ImGuiCol_Text] = text;
        c[ImGuiCol_TextDisabled] = dim;
        c[ImGuiCol_WindowBg] = bg;
        c[ImGuiCol_ChildBg] = none;
        c[ImGuiCol_PopupBg] = rgb(28, 28, 33);
        c[ImGuiCol_Border] = c[ImGuiCol_Separator] = line;
        c[ImGuiCol_TableBorderLight] = c[ImGuiCol_TableBorderStrong] = rgb(64, 64, 73); // the renderer knows table rules by this shade
        c[ImGuiCol_FrameBg] = raised;
        c[ImGuiCol_FrameBgHovered] = rgb(54, 54, 62);
        c[ImGuiCol_FrameBgActive] = rgb(70, 70, 80);
        c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgCollapsed] = rgb(58, 30, 88);
        c[ImGuiCol_TitleBgActive] = violet;
        c[ImGuiCol_MenuBarBg] = panel;
        c[ImGuiCol_ScrollbarBg] = panel;
        c[ImGuiCol_ScrollbarGrab] = rgb(84, 84, 94);
        c[ImGuiCol_ScrollbarGrabHovered] = c[ImGuiCol_ScrollbarGrabActive] = lime;
        c[ImGuiCol_CheckMark] = lime;
        c[ImGuiCol_SliderGrab] = orange;
        c[ImGuiCol_SliderGrabActive] = white;
        c[ImGuiCol_Button] = ImColor(54, 54, 63);
        c[ImGuiCol_ButtonHovered] = lime;
        c[ImGuiCol_ButtonActive] = orange;
        c[ImGuiCol_Header] = rgb(44, 44, 51);
        c[ImGuiCol_HeaderHovered] = rgb(66, 66, 76);
        c[ImGuiCol_HeaderActive] = lime;
        c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = lime;
        c[ImGuiCol_ResizeGrip] = c[ImGuiCol_ResizeGripHovered] = c[ImGuiCol_ResizeGripActive] = none;
        c[ImGuiCol_Tab] = c[ImGuiCol_TabUnfocused] = raised;
        c[ImGuiCol_TabHovered] = white;
        c[ImGuiCol_TabActive] = c[ImGuiCol_TabUnfocusedActive] = lime;
        c[ImGuiCol_PlotLines] = c[ImGuiCol_PlotLinesHovered] = lime;
        c[ImGuiCol_PlotHistogram] = c[ImGuiCol_PlotHistogramHovered] = violet;
        c[ImGuiCol_TableHeaderBg] = raised;
        c[ImGuiCol_TableRowBg] = none;
        c[ImGuiCol_TableRowBgAlt] = panel;
        c[ImGuiCol_TextSelectedBg] = violet;
        c[ImGuiCol_NavHighlight] = sky;
        c[ImGuiCol_ModalWindowDimBg] = rgb(0, 0, 0, .6f);
        theme.red = rgb(255, 70, 70);
        theme.green = lime;
        theme.orange = theme.yellow = orange;
        theme.blue = theme.cyan = theme.light_cyan = sky;
        theme.magenta = theme.fuchsia = pink;
        theme.lavender = violet;
        theme.constellation = pink;
        theme.plot_bg = theme.widget_bg = rgb(14, 14, 17);
        theme.frame_bg = bg;
        theme.fft_graduations = rgb(70, 70, 80);
        theme.notification_bg = rgb(36, 36, 41);
        theme.overlay_bg = rgb(21, 21, 24, .8f);
        theme.freq_highlight = rgb(255, 128, 0, .55f);
    }

    void setFonts(float)
    {
        ImFontAtlas *a = ImGui::GetIO().Fonts;
        a->ClearFonts();
        // Glyphs carry their character code instead of a picture. Solid shapes are marked by uv.x < 0.
        a->TexUvWhitePixel = ImVec2(-1, -1);
        a->TexID = (void *)1;
        a->TexReady = true;
        for (int big = 0; big < 3; big++) // body text, headings with large digits, logo
        {
            ImFont *f = IM_NEW(ImFont);
            float h = big ? UH * 2 : UH;
            f->ContainerAtlas = a;
            f->FontSize = f->Ascent = h;
            f->Glyphs.reserve(0x5000);
            for (int cp = 0x20; cp < 0xfffe; cp++)
            {
                if (cp == 0x2fff)
                    cp = 0xe000;
                float w = big == 2 || (big && cp >= '0' && cp <= '9') ? UW * 2 : UW;
                f->AddGlyph(nullptr, cp, 0, 0, w, h, cp + .25f, big, cp + .5f, big, w);
            }
            f->FallbackChar = '?';
            f->BuildLookupTable();
            a->Fonts.push_back(f);
            (big == 2 ? deck::logo_font : big ? bigFont : baseFont) = f;
        }
        ImGui::GetIO().FontDefault = baseFont;
        ImGui::GetIO().FontGlobalScale = 1;
    }
}

static void mark(ImDrawList *l, float x, float y, ImU32 col, const char *s) { l->AddText(ImVec2(x, y), col, s); }

namespace ImGui
{
    // Used for the width of square buttons, which should cover exactly two cells.
    float GetFrameHeight() { return UW * 2; }
    void RenderCheckMark(ImDrawList *l, ImVec2 pos, ImU32 col, float) { mark(l, floorf(pos.x / UW) * UW, pos.y - 3, col, "\u2713"); }
    void RenderBullet(ImDrawList *l, ImVec2 pos, ImU32 col) { mark(l, pos.x - UW / 2, pos.y - UH / 2, col, "\u2022"); }
    void RenderArrow(ImDrawList *l, ImVec2 pos, ImU32 col, ImGuiDir dir, float)
    {
        mark(l, pos.x, pos.y, col, dir == ImGuiDir_Down ? "\u25bc" : dir == ImGuiDir_Up ? "\u25b2" : dir == ImGuiDir_Left ? "\u25c0" : "\u25b6");
    }

    void RenderNavHighlight(const ImRect &bb, ImGuiID id, ImGuiNavHighlightFlags flags)
    {
        ImGuiContext &g = *GImGui;
        if (id != g.NavId || (g.NavDisableHighlight && !(flags & ImGuiNavHighlightFlags_AlwaysDraw)) || g.CurrentWindow->DC.NavHideHighlightOneFrame)
            return;
        deck::nav_rect = bb;
        deck::nav_rect.ClipWith(g.CurrentWindow->ClipRect);
        deck::nav_list = g.CurrentWindow->DrawList;
    }

    bool CloseButton(ImGuiID id, const ImVec2 &pos)
    {
        const ImRect bb(pos, pos + ImVec2(UW, UH));
        bool clipped = !ItemAdd(bb, id), hovered, held;
        bool pressed = ButtonBehavior(bb, id, &hovered, &held);
        if (!clipped)
            mark(GetWindowDrawList(), pos.x, pos.y, hovered ? (ImU32)style::theme.red : GetColorU32(ImGuiCol_TextDisabled), "\u00d7");
        return pressed;
    }

    bool RadioButton(const char *label, bool active)
    {
        ImGuiWindow *w = GetCurrentWindow();
        if (w->SkipItems)
            return false;
        const ImGuiID id = w->GetID(label);
        const ImVec2 size = CalcTextSize(label, nullptr, true), pos = w->DC.CursorPos;
        const ImRect bb(pos, pos + ImVec2(UW * 2 + size.x, UH));
        ItemSize(bb, 0);
        if (!ItemAdd(bb, id))
            return false;
        bool hovered, held, pressed = ButtonBehavior(bb, id, &hovered, &held);
        if (pressed)
            MarkItemEdited(id);
        RenderNavHighlight(bb, id);
        mark(w->DrawList, pos.x, pos.y, GetColorU32(active || hovered ? ImGuiCol_CheckMark : ImGuiCol_TextDisabled), active ? "\u25cf" : "\u25cb");
        RenderText(pos + ImVec2(UW * 2, 0), label);
        return pressed;
    }

    void Separator()
    {
        ImGuiWindow *w = GetCurrentWindow();
        if (w->SkipItems)
            return;
        if (w->DC.LayoutType == ImGuiLayoutType_Horizontal)
        {
            SeparatorEx(ImGuiSeparatorFlags_Vertical, 1);
            return;
        }
        ImVec2 p = w->DC.CursorPos; // a whole text row keeps everything below it on the grid
        float x1 = w->DC.CurrentColumns ? p.x + GetContentRegionAvail().x : w->WorkRect.Max.x;
        ItemSize(ImVec2(0, UH), 0);
        w->DrawList->AddRectFilled(ImVec2(p.x, p.y + UH / 2), ImVec2(x1, p.y + UH / 2 + 1), GetColorU32(ImGuiCol_Separator));
    }

    // Each kind of section gets its own colour, so a long panel is easy to scan.
    // Sections never fold: a coloured title with a rule, and the content always below it.
    bool CollapsingHeader(const char *label, ImGuiTreeNodeFlags)
    {
        ImGuiWindow *w = GetCurrentWindow();
        if (w->SkipItems)
            return false;
        static const ImU32 tint[] = {IM_COL32(60, 185, 255, 255), IM_COL32(255, 64, 150, 255), IM_COL32(255, 128, 0, 255), IM_COL32(200, 255, 0, 255), IM_COL32(190, 120, 255, 255)};
        static std::vector<std::string> seen;
        size_t i = std::find(seen.begin(), seen.end(), label) - seen.begin();
        if (i == seen.size())
            seen.push_back(label);
        if (!kit::Roomy::on() && w->DC.CursorPos.y > w->DC.CursorStartPos.y + UH)
            Dummy(ImVec2(0, UH));
        const char *end = FindRenderedTextEnd(label);
        ImVec2 p = w->DC.CursorPos;
        float width = GetContentRegionAvail().x, tw = CalcTextSize(label, end).x;
        w->DrawList->AddText(style::baseFont, UH, p, tint[i % 5], label, end);
        std::string rule;
        for (float x = tw + UW; x < width; x += UW)
            rule += "\u2500";
        w->DrawList->AddText(style::baseFont, UH, p + ImVec2(tw + UW, 0), IM_COL32(74, 74, 84, 255), rule.c_str());
        Dummy(ImVec2(width, UH));
        return true;
    }

    void TableNextRow(ImGuiTableRowFlags flags, float height)
    {
        static auto orig = original<void (*)(ImGuiTableRowFlags, float)>("_ZN5ImGui12TableNextRowEif");
        orig(flags, kit::Roomy::on() ? ImMax(height, 2 * UH) : height);
    }

    bool Selectable(const char *label, bool selected, ImGuiSelectableFlags flags, const ImVec2 &size)
    {
        static auto orig = original<bool (*)(const char *, bool, ImGuiSelectableFlags, const ImVec2 &)>("_ZN5ImGui10SelectableEPKcbiRK6ImVec2");
        ImVec2 s = GetStyle().ItemSpacing;
        PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(s.x, 0));
        bool r = orig(label, selected, flags, size);
        PopStyleVar();
        return r;
    }

    void Spacing()
    {
        static auto orig = original<void (*)()>("_ZN5ImGui7SpacingEv");
        if (!kit::Roomy::on())
            orig();
    }

    // A switch that slides, three cells wide.
    bool Checkbox(const char *label, bool *v)
    {
        ImGuiWindow *w = GetCurrentWindow();
        if (w->SkipItems)
            return false;
        ImGuiID id = w->GetID(label);
        const char *end = FindRenderedTextEnd(label);
        float tw = end > label ? CalcTextSize(label, end).x + UW : 0;
        ImVec2 p = w->DC.CursorPos;
        ImRect bb(p, p + ImVec2(3 * UW + tw, UH));
        ItemSize(bb, 0);
        if (!ItemAdd(bb, id))
            return false;
        bool hovered, held, pressed = ButtonBehavior(bb, id, &hovered, &held);
        if (pressed)
        {
            *v = !*v;
            MarkItemEdited(id);
        }
        float to = *v ? 2.f : 0.f, &x = *w->StateStorage.GetFloatRef(id, to);
        x += (to - x) * (1 - expf(-GetIO().DeltaTime * 18));
        int knob = (int)roundf(x);
        ImU32 on = GetColorU32(*v ? ImGuiCol_CheckMark : hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled), track = *v ? on : IM_COL32(74, 74, 84, 255);
        for (int i = 0; i < 3; i++)
            w->DrawList->AddText(style::baseFont, UH, p + ImVec2(i * UW, 0), i == knob ? on : track, i == knob ? "\u25cf" : "\u2501");
        RenderNavHighlight(bb, id);
        if (tw)
            w->DrawList->AddText(style::baseFont, UH, p + ImVec2(4 * UW, 0), GetColorU32(ImGuiCol_Text), label, end);
        return pressed;
    }

    int PlotEx(ImGuiPlotType type, const char *label, float (*get)(void *, int), void *data, int n, int off, const char *text, float lo, float hi, const ImVec2 &size)
    {
        static auto orig = original<int (*)(ImGuiPlotType, const char *, float (*)(void *, int), void *, int, int, const char *, float, float, const ImVec2 &)>(
            "_ZN5ImGui6PlotExE13ImGuiPlotTypePKcPFfPviES3_iiS2_ffRK6ImVec2");
        ImVec2 p = GetCursorScreenPos();
        int r = orig(type, label, get, data, n, off, text, lo, hi, size);
        ImVec2 s = CalcItemSize(size, CalcItemWidth(), UH);
        deck::mark_graph(GetWindowDrawList(), ImRect(p, p + s));
        // Graphs are any height; put what follows back on a text row.
        ImGuiWindow *w = GetCurrentWindow();
        w->DC.CursorPos.y = ceilf(w->DC.CursorPos.y / UH - .01f) * UH;
        return r;
    }

    // While a decoder module draws itself, its window loses the title bar; the card around it shows the name.
    bool Begin(const char *name, bool *open, ImGuiWindowFlags flags)
    {
        static auto orig = original<bool (*)(const char *, bool *, ImGuiWindowFlags)>("_ZN5ImGui5BeginEPKcPbi");
        if (deck::module_title)
        {
            *deck::module_title = std::string(name, FindRenderedTextEnd(name));
            deck::module_title = nullptr;
            flags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBackground;
            flags &= ~ImGuiWindowFlags_NoBringToFrontOnFocus; // it would put a new window behind the page
        }
        bool shown = orig(name, open, flags);
        ImGuiWindow *w = GImGui->CurrentWindow; // GetCurrentWindow() would make ImGui show its fallback window
        if (w->ScrollbarY && w->BeginCount == 1) // keep a blank column beside the scrollbar
            w->WorkRect.Max.x -= UW, w->ContentRegionRect.Max.x -= UW;
        return shown;
    }
}

// The graph widgets keep SatDump's drawing code; we only note where they are so they become pixels.
extern "C"
{
    static void constellation(const char *symbol, void *self)
    {
        auto orig = original<void (*)(void *)>(symbol);
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList *l = ImGui::GetWindowDrawList();
        int first = l->CmdBuffer.Size - 1;
        orig(self);
        for (int i = std::max(first, 0); i < l->CmdBuffer.Size; i++) // it clips to its own box only, even when that is scrolled out of view
        {
            ImRect c(l->CmdBuffer[i].ClipRect);
            c.ClipWithFull(l->_CmdHeader.ClipRect);
            l->CmdBuffer[i].ClipRect = c.ToVec4();
        }
        deck::mark_graph(ImGui::GetWindowDrawList(), ImRect(p, ImGui::GetItemRectMax() - ImVec2(3, 3)));
    }
    void _ZN7widgets19ConstellationViewer4drawEv(void *self) { constellation("_ZN7widgets19ConstellationViewer4drawEv", self); }
    void _ZN7widgets24ConstellationViewerDVBS24drawEv(void *self) { constellation("_ZN7widgets24ConstellationViewerDVBS24drawEv", self); }
}

namespace widgets
{
    // One item with one selected digit. SatDump makes two buttons per digit, so the arrow keys also moved
    // the keyboard focus and the next press changed another digit.
    bool FrequencyInput(const char *label, uint64_t *hz, float, bool wheel)
    {
        static ImGuiID typing = 0, clicked = 0, back = 0;
        static bool opening = false;
        ImGuiContext &g = *GImGui;
        ImGui::PushID(label);
        ImGuiID id = ImGui::GetID("digits");
        std::string unit(label, strcspn(label, "#"));
        if (typing == id)
        {
            double mhz = *hz / 1e6;
            if (opening)
                ImGui::SetKeyboardFocusHere();
            ImGui::SetNextItemWidth(18 * UW);
            bool done = ImGui::InputDouble("##mhz", &mhz, 0, 0, "%.6f", ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            if (done || (!opening && !ImGui::IsItemActive()))
                typing = 0, back = done || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ? id : 0;
            opening = false;
            ImGui::SameLine();
            ImGui::TextDisabled("MHz, then Enter");
            ImGui::Dummy(ImVec2(0, UH)); // as tall as the digits, so nothing below moves
            ImGui::PopID();
            if (!done || mhz < 0 || mhz > 1e6)
                return false;
            *hz = llround(mhz * 1e6);
            return true;
        }

        float size = style::bigFont->FontSize;
        ImVec2 dot = style::bigFont->CalcTextSizeA(size, FLT_MAX, 0, "."), digit = style::bigFont->CalcTextSizeA(size, FLT_MAX, 0, "0");
        ImVec2 at = ImGui::GetCursorScreenPos() + ImVec2(1, 0);
        ImRect box(at, at + ImVec2(digit.x * 12 + dot.x * 3, digit.y));
        auto left = [&](int i) { return at.x + (11 - i) * digit.x + (11 - i) / 3 * dot.x; };
        int &sel = *ImGui::GetStateStorage()->GetIntRef(id, 6);
        auto pick = [&] {
            for (int i = 11; i >= 0; i--)
                if (g.IO.MousePos.x < left(i) + digit.x || i == 0)
                    return sel = i;
            return sel;
        };

        ImGui::ItemSize(box, 0);
        bool added = ImGui::ItemAdd(box, id), hovered = false, held = false;
        if (back == id) // after typing, the arrow keys work on the digits again
            ImGui::SetFocusID(id, g.CurrentWindow), clicked = id, back = 0;
        bool pressed = added && ImGui::ButtonBehavior(box, id, &hovered, &held, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_PressedOnClick);
        hovered = hovered && !g.NavDisableMouseHover;
        if (hovered && (g.IO.MouseDelta.x || g.IO.MouseDelta.y || g.IO.MouseWheel || ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1)))
            pick();
        if (pressed && ImGui::IsMouseClicked(0))
            clicked = id, pressed = false;
        if (clicked == id && g.NavId != id)
            clicked = 0;
        bool active = hovered || (g.NavId == id && g.NavWindow == g.CurrentWindow && (clicked == id || !g.NavDisableHighlight));

        int64_t place = 1, change = 0;
        for (int i = 0; i < sel; i++)
            place *= 10;
        if (active)
        {
            for (ImGuiKey k : {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_Enter, ImGuiKey_KeypadEnter})
                ImGui::SetKeyOwner(k, id);
            change += place * (ImGui::IsKeyPressed(ImGuiKey_UpArrow, id, ImGuiInputFlags_Repeat) - ImGui::IsKeyPressed(ImGuiKey_DownArrow, id, ImGuiInputFlags_Repeat));
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, id, ImGuiInputFlags_Repeat) || ImGui::IsKeyPressed(ImGuiKey_Backspace))
                sel = std::min(sel + 1, 11);
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, id, ImGuiInputFlags_Repeat))
                sel = std::max(sel - 1, 0);
            if (ImGui::IsKeyPressed(ImGuiKey_Enter, id) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, id))
                pressed = true;
            for (ImWchar c : g.IO.InputQueueCharacters)
                if (c >= '0' && c <= '9')
                {
                    change += place * (c - '0' - (int64_t)((*hz + change) / place % 10));
                    if (sel)
                        sel--, place /= 10;
                }
        }
        if (hovered && wheel && g.WheelingWindowReleaseTimer == 0)
        {
            ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, id);
            change += (int64_t)g.IO.MouseWheel * place;
        }
        if (hovered && ImGui::IsMouseClicked(1))
            change = -(int64_t)(*hz % (place * 10));

        ImDrawList *l = ImGui::GetWindowDrawList();
        uint64_t p10 = 100000000000ull;
        bool started = false;
        for (int i = 11; i >= 0; i--, p10 /= 10)
        {
            char t[2] = {(char)('0' + *hz / p10 % 10), 0};
            started |= t[0] != '0';
            ImU32 col = ImGui::GetColorU32(started ? ImGuiCol_Text : ImGuiCol_TextDisabled);
            ImVec2 p(left(i), at.y);
            if (active && i == sel)
                l->AddRectFilled(p, p + digit, style::theme.freq_highlight);
            l->AddText(style::bigFont, size, p, col, t);
            if (i % 3 == 0 && i)
                l->AddText(style::bigFont, size, p + ImVec2(digit.x, 0), col, ".");
        }
        ImGui::SetCursorScreenPos(ImVec2(box.Max.x + 5, at.y + UH));
        if (ImGui::Button(unit.c_str()) || pressed)
            typing = id, opening = true;
        ImGui::PopID();
        if (!change || (int64_t)*hz + change < 0 || *hz + change > 1000000000000ull)
            return false;
        *hz += change;
        return true;
    }
}

// SatDump turns on the RTL-SDR's automatic gain and then sends a fixed gain, which turns it off again.
extern "C"
{
    static bool rtl_auto = false;
    static int rtl(const char *name, void *dev, int v)
    {
        static void *lib = [] {
            void *h = nullptr;
            for (const char *so : {"librtlsdr.so.2", "librtlsdr.so.0", "librtlsdr.so"})
                if (!h)
                    h = dlopen(so, RTLD_LAZY | RTLD_NOLOAD);
            return h;
        }();
        auto f = lib ? (int (*)(void *, int))dlsym(lib, name) : nullptr;
        return f ? f(dev, v) : -1;
    }
    int rtlsdr_set_tuner_gain_mode(void *dev, int manual)
    {
        rtl_auto = !manual;
        return rtl("rtlsdr_set_tuner_gain_mode", dev, manual);
    }
    int rtlsdr_set_tuner_gain(void *dev, int gain) { return rtl_auto ? 0 : rtl("rtlsdr_set_tuner_gain", dev, gain); }
}
