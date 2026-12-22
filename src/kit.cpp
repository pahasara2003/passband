#include "kit.h"
#include "core/style.h"
#include <algorithm>
#include <cmath>

namespace kit
{
    static double sweep_from = -10;

    ImU32 blend(ImU32 a, ImU32 b, float t)
    {
        t = ImClamp(t, 0.f, 1.f);
        auto c = [&](int s) { return (ImU32)((a >> s & 255) + ((int)(b >> s & 255) - (int)(a >> s & 255)) * t) << s; };
        return c(0) | c(8) | c(16) | c(24);
    }

    ImU32 rainbow(float t)
    {
        static const ImU32 stops[] = {LIME, ORANGE, PINK, VIOLET, SKY};
        t = (t - floorf(t)) * 5;
        int i = (int)t % 5;
        return blend(stops[i], stops[(i + 1) % 5], t - (int)t);
    }

    void text(ImDrawList *l, ImVec2 p, ImU32 col, const char *s) { l->AddText(style::baseFont, UH, p, col, s); }

    static void glyphs(ImDrawList *l, ImVec2 p, const char *s, const std::function<ImU32(int)> &col)
    {
        for (int i = 0; *s; i++, p.x += UW)
        {
            unsigned cp;
            int n = ImTextCharFromUtf8(&cp, s, nullptr);
            if (cp != ' ')
                style::baseFont->RenderChar(l, UH, p, col(i), cp);
            s += n;
        }
    }

    void logo(ImDrawList *l, ImVec2 p, const char *word, float shimmer)
    {
        int i = 0;
        for (; *word; word++, i++, p.x += UW * 2) // the renderer draws big-font letters with block characters
            deck::logo_font->RenderChar(l, UH * 2, p, blend(LIME, WHITE, 1 - fabsf(i - shimmer) * .7f), *word);
    }

    void frame(ImDrawList *l, const char *title, ImVec2 p, ImVec2 s, ImU32 col, const char *note)
    {
        int w = (int)roundf(s.x / UW), h = (int)roundf(s.y / UH);
        if (w < 4 || h < 2)
            return;
        auto len = [](const char *t) { return t && *t ? (int)roundf(ImGui::CalcTextSize(t).x / UW) + 2 : 0; };
        int tw = len(title), nw = len(note);
        if (tw + nw + 5 > w)
            nw = 0;
        std::string top = "\u256d", bottom = "\u2570";
        for (int i = 1; i < w - 1; i++)
        {
            bool gap = (tw && i >= 2 && i < 2 + tw) || (nw && i >= w - 2 - nw && i < w - 2);
            top += gap ? " " : "\u2500";
            bottom += "\u2500";
        }
        top += "\u256e", bottom += "\u256f";
        text(l, p, EDGE, top.c_str());
        text(l, p + ImVec2(0, (h - 1) * UH), EDGE, bottom.c_str());
        for (int r = 1; r < h - 1; r++)
        {
            text(l, p + ImVec2(0, r * UH), EDGE, "\u2502");
            text(l, p + ImVec2((w - 1) * UW, r * UH), EDGE, "\u2502");
        }
        if (tw)
            text(l, p + ImVec2(3 * UW, 0), col, title);
        if (nw)
            text(l, p + ImVec2((w - 1 - nw) * UW, 0), DIM, note);
    }

    void begin_card(const char *id, const char *title, ImVec2 p, ImVec2 s, ImU32 col, const char *note, int pad)
    {
        frame(ImGui::GetWindowDrawList(), title, p, s, col, note);
        ImGui::SetCursorScreenPos(p + cells(1 + pad, 1));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild(id, ImMax(s - cells(2 + pad * 2, 2), cells(1, 1)));
        ImGui::PopStyleVar();
    }
    void end_card() { ImGui::EndChild(); }

    bool chunky(const char *label, float width, ImU32 col, bool enabled)
    {
        ImGuiWindow *w = ImGui::GetCurrentWindow();
        if (w->SkipItems)
            return false;
        width = floorf(width / UW) * UW;
        ImVec2 p = w->DC.CursorPos;
        ImRect bb(p, p + ImVec2(width, 3 * UH));
        ImGuiID id = w->GetID(label);
        ImGui::ItemSize(bb, 0);
        if (!ImGui::ItemAdd(bb, id))
            return false;
        bool hovered = false, held = false, pressed = false;
        if (enabled)
            pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
        ImU32 c = !enabled ? IM_COL32(50, 50, 58, 255) : held ? WHITE : hovered ? blend(col, WHITE, .35f) : col;
        if (enabled && !hovered) // a slow glow keeps the main action easy to find
            c = blend(col, WHITE, .10f + .10f * sinf(ImGui::GetTime() * 2.2f));
        if (GImGui->NavId == id && !GImGui->NavDisableHighlight)
            c = blend(col, SKY, .6f);
        std::string a, b;
        for (int i = 0; i < width / UW; i++)
            a += "\u2584", b += "\u2580";
        text(w->DrawList, p, c, a.c_str());
        text(w->DrawList, p + ImVec2(0, 2 * UH), c, b.c_str());
        w->DrawList->AddRectFilled(p + ImVec2(0, UH), p + ImVec2(width, 2 * UH), c);
        const char *end = ImGui::FindRenderedTextEnd(label);
        float tw = ImGui::CalcTextSize(label, end).x;
        w->DrawList->AddText(style::baseFont, UH, p + ImVec2(floorf((width - tw) / 2 / UW) * UW, UH), enabled ? INK : DIM, label, end);
        return pressed;
    }

    bool tabs(const char *id, const char *const *names, int n, int &sel, ImU32 col)
    {
        ImGui::PushID(id);
        ImGuiWindow *w = ImGui::GetCurrentWindow();
        bool changed = false;
        float x = 0, x0 = 0, x1 = 0, total = 0, sum = 0;
        ImVec2 p = w->DC.CursorPos;
        float avail = ImGui::GetContentRegionAvail().x;
        for (int i = 0; i < n; i++)
            sum += ImGui::CalcTextSize(names[i]).x;
        float space = ImClamp(floorf((avail - sum) / std::max(n - 1, 1) / UW), 1.f, 4.f) * UW;
        for (int i = 0; i < n; i++)
        {
            float tw = ImGui::CalcTextSize(names[i]).x;
            ImRect bb(p + ImVec2(x, 0), p + ImVec2(x + tw, UH * 2));
            ImGuiID bid = w->GetID(names[i]);
            bool h = false, d = false;
            if (ImGui::ItemAdd(bb, bid) && ImGui::ButtonBehavior(bb, bid, &h, &d))
                sel = i, changed = true;
            ImGui::RenderNavHighlight(ImRect(bb.Min, bb.Max - ImVec2(0, UH)), bid);
            w->DrawList->AddText(style::baseFont, UH, bb.Min, i == sel ? col : h ? WHITE : DIM, names[i]);
            if (i == sel)
                x0 = x, x1 = x + tw;
            x += tw + space;
        }
        total = std::max(x - space, avail);
        // The marker slides to the chosen tab.
        ImGuiStorage *st = ImGui::GetStateStorage();
        float &a = *st->GetFloatRef(w->GetID("a"), x0), &b = *st->GetFloatRef(w->GetID("b"), x1);
        float k = 1 - expf(-ImGui::GetIO().DeltaTime * 14);
        a += (x0 - a) * k;
        b += (x1 - b) * k;
        glyphs(w->DrawList, p + ImVec2(0, UH), std::string([&] { std::string s; for (int i = 0; i < total / UW; i++) { float c = (i + .5f) * UW; s += c >= a && c <= b ? "\u2501" : "\u2500"; } return s; }()).c_str(),
               [&](int i) { float c = (i + .5f) * UW; return c >= a && c <= b ? col : EDGE; });
        ImGui::ItemSize(ImVec2(total, UH * 2), 0);
        ImGui::PopID();
        return changed;
    }

    void label(const char *name, float column)
    {
        ImGui::TextColored(ImColor(DIM), "%s", name);
        ImGui::SameLine(column * UW);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    }
    void gap(float rows) { ImGui::Dummy(ImVec2(0, (Roomy::on() ? rows - 1 : rows) * UH)); }

    void meter(float v, float width, ImU32 col)
    {
        static const char *part[] = {" ", "\u258f", "\u258e", "\u258d", "\u258c", "\u258b", "\u258a", "\u2589", "\u2588"};
        ImVec2 p = ImGui::GetCursorScreenPos();
        int n = width / UW, e = ImClamp(v, 0.f, 1.f) * n * 8;
        ImDrawList *l = ImGui::GetWindowDrawList();
        l->AddRectFilled(p, p + ImVec2(n * UW, UH), IM_COL32(36, 36, 41, 255));
        std::string s;
        for (int i = 0; i < n; i++)
            s += part[ImClamp(e - i * 8, 0, 8)];
        glyphs(l, p, s.c_str(), [&](int i) { return blend(blend(col, INK, .45f), col, (float)i / n); });
        ImGui::Dummy(ImVec2(n * UW, UH));
    }

    static uint32_t noise(uint32_t x)
    {
        x ^= x << 13, x *= 0x9E3779B1u, x ^= x >> 15, x *= 0x85EBCA77u;
        return x ^ x >> 13;
    }

    void art_satellite(ImVec2 pos, ImVec2 size, const char *line1, const char *line2)
    {
        static const char *SAT[] = {
            "\u250c\u2500\u2500\u252c\u2500\u2500\u252c\u2500\u2500\u2510  \u256d\u2500\u2500\u2500\u2500\u256e  \u250c\u2500\u2500\u252c\u2500\u2500\u252c\u2500\u2500\u2510",
            "\u2502\u2592\u2592\u2502\u2592\u2592\u2502\u2592\u2592\u251c\u2501\u2501\u2525 \u25c9\u25c9 \u251d\u2501\u2501\u2524\u2592\u2592\u2502\u2592\u2592\u2502\u2592\u2592\u2502",
            "\u2514\u2500\u2500\u2534\u2500\u2500\u2534\u2500\u2500\u2518  \u2570\u2500\u252c\u252c\u2500\u256f  \u2514\u2500\u2500\u2534\u2500\u2500\u2534\u2500\u2500\u2518",
            "              \u2572\u2571              "};
        ImDrawList *l = ImGui::GetWindowDrawList();
        float t = ImGui::GetTime();
        int C = size.x / UW, R = size.y / UH;
        l->PushClipRect(pos, pos + size, true);
        for (int i = 0; i < C * R / 45; i++) // stars
        {
            uint32_t h = noise(i * 7919 + 3);
            float tw = .5f + .5f * sinf(t * (1 + h % 5 * .4f) + h % 100);
            text(l, pos + cells(h % std::max(C, 1), (h >> 12) % std::max(R, 1)), blend(INK, h % 7 == 0 ? SKY : WHITE, .12f + tw * .45f), h % 11 == 0 ? "\u2726" : h % 3 ? "\u00b7" : "+");
        }
        int cx = C / 2, need = 16, top = std::max(0, (R - need) / 2) + (int)roundf(.5f + .5f * sinf(t * .8f));
        if (C >= 34 && R >= 8)
        {
            for (int r = 0; r < 4; r++)
                glyphs(l, pos + cells(cx - 15, top + r), SAT[r], [&](int i) { bool panel = i < 10 || i > 19; float s = .5f + .5f * sinf(t * 1.5f - i * .35f); return r == 3 ? DIM : panel ? blend(SKY, WHITE, s * .5f) : ORANGE; });
            for (int k = 0; k < 5 && top + 4 + k < R - 4; k++) // signal rings travelling down
            {
                int half = 2 + k * 2;
                std::string s = "\u2570";
                for (int i = 0; i < half * 2 - 2; i++)
                    s += "\u2500";
                s += "\u256f";
                float a = powf(.5f + .5f * sinf(t * 5 - k * 1.1f), 3);
                text(l, pos + cells(cx - half, top + 4 + k), blend(IM_COL32(30, 32, 26, 255), LIME, a), s.c_str());
            }
        }
        l->PopClipRect();
        auto line = [&](int r, ImU32 col, const char *s)
        {
            float w = ImGui::CalcTextSize(s).x;
            if (w <= size.x && r < R)
                text(l, pos + ImVec2(floorf((size.x - w) / 2 / UW) * UW, r * UH), col, s);
        };
        int at = std::min(R - 3, std::max(top, 0) + (C >= 34 && R >= 8 ? 11 : 2));
        line(at, WHITE, line1);
        line(at + 1, DIM, line2);
    }

    void splash(float t, bool ready, const std::vector<std::string> &log)
    {
        static const char *BIG[] = {
            "██████╗  █████╗ ███████╗███████╗██████╗  █████╗ ███╗   ██╗██████╗ ",
            "██╔══██╗██╔══██╗██╔════╝██╔════╝██╔══██╗██╔══██╗████╗  ██║██╔══██╗",
            "██████╔╝███████║███████╗███████╗██████╔╝███████║██╔██╗ ██║██║  ██║",
            "██╔═══╝ ██╔══██║╚════██║╚════██║██╔══██╗██╔══██║██║╚██╗██║██║  ██║",
            "██║     ██║  ██║███████║███████║██████╔╝██║  ██║██║ ╚████║██████╔╝",
            "╚═╝     ╚═╝  ╚═╝╚══════╝╚══════╝╚═════╝ ╚═╝  ╚═╝╚═╝  ╚═══╝╚═════╝ "};
        static const char *SCRAMBLE = "01#%&$*+=<>/\\|";
        ImVec2 s = ImGui::GetIO().DisplaySize;
        int C = s.x / UW, R = s.y / UH;
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(s);
        ImGui::Begin("##splash", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        ImDrawList *l = ImGui::GetWindowDrawList();
        for (int i = 0; i < C * R / 40; i++) // stars streaming past
        {
            uint32_t h = noise(i * 7919 + 11);
            float x = fmodf(h % C + t * (2 + h % 9) * 2, C);
            text(l, cells(floorf(x), (h >> 10) % R), blend(INK, i % 6 ? WHITE : VIOLET, .1f + (h % 9) * .05f), h % 9 > 6 ? "\u2500" : "\u00b7");
        }
        int x0 = (C - 66) / 2, y0 = R / 2 - 6;
        if (C >= 69)
            for (int r = 0; r < 6; r++)
            {
                const char *p = BIG[r];
                for (int i = 0; *p; i++)
                {
                    unsigned cp;
                    p += ImTextCharFromUtf8(&cp, p, nullptr);
                    if (cp == ' ')
                        continue;
                    float lock = i * .010f + (noise(i * 31 + r) % 100) * .004f; // each cell settles at its own moment
                    if (t < lock * .4f)
                        continue;
                    bool done = t > lock + .15f;
                    if (!done)
                        cp = SCRAMBLE[noise(i * 131 + r * 17 + (int)(t * 25)) % 14];
                    ImU32 c = done ? rainbow(i / 95.f + r * .02f - t * .22f) : DIM;
                    float flash = 1 - fabsf(i - (t - .75f) * 90) / 7;
                    style::baseFont->RenderChar(l, UH, cells(x0 + i, y0 + r), flash > 0 ? blend(c, WHITE, flash) : c, cp);
                }
            }
        else
            logo(l, cells(C / 2 - 8, y0 + 2), "PASSBAND", t * 8);
        const char *sub = "SatDump, in your terminal";
        text(l, cells((C - 25) / 2, y0 + 7), blend(INK, WHITE, (t - .5f) * 2), sub);
        int bar = std::min(57, C - 4), bx = (C - bar) / 2;
        std::string line;
        for (int i = 0; i < bar; i++)
            line += "\u2501";
        glyphs(l, cells(bx, y0 + 9), line.c_str(), [&](int i) { return ready ? LIME : blend(EDGE, LIME, 1 - fabsf(fmodf(t * 45, bar + 24) - 12 - i) / 10); });
        int n = std::min<int>(log.size(), std::max(0, R - y0 - 12));
        for (int i = 0; i < n; i++)
        {
            std::string s = log[log.size() - n + i].substr(0, bar);
            text(l, cells(bx, y0 + 11 + i), blend(INK, DIM, (i + 1.f) / n), s.c_str());
        }
        ImGui::End();
    }

    void transition() { sweep_from = ImGui::GetTime(); }

    void effects(Frame &f)
    {
        static const bool off = getenv("PASSBAND_FX") && !strcmp(getenv("PASSBAND_FX"), "off");
        float t = (ImGui::GetTime() - sweep_from) / .28f;
        if (off || t >= 1.3f)
            return;
        uint32_t base = ImGui::GetColorU32(ImGuiCol_WindowBg) & 0xffffff;
        for (int r = 2; r < f.rows - 1; r++)
            for (int c = 0; c < f.cols; c++)
            {
                float d = (c + r * 2.f) / (f.cols + f.rows * 2.f), a = ImClamp((t - d) / .3f, 0.f, 1.f);
                if (a >= 1)
                    continue;
                Cell &k = f.cells[(size_t)r * f.cols + c];
                k.fg = blend(base, k.fg, a);
                k.bg = blend(base, k.bg, a);
                k.clear &= a > 0;
            }
    }
}
