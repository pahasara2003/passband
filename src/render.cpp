// Turns ImGui's draw lists into terminal cells plus pixel regions for graphs and pictures.
#include "deck.h"
#include "imgui/imgui_image.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>

float UH = 16;

namespace
{
    struct Texture
    {
        uint64_t version = 0;
        struct Level
        {
            int w, h;
            std::vector<uint32_t> px;
        };
        std::vector<Level> levels;
    };
    std::mutex tex_mtx;
    std::map<unsigned, std::shared_ptr<Texture>> textures;
    unsigned next_texture = 100;
    uint64_t next_version = 1;

    void upload(unsigned id, uint32_t *buf, int w, int h, bool mips)
    {
        auto t = std::make_shared<Texture>();
        if (w > 0 && h > 0)
            t->levels.push_back({w, h, std::vector<uint32_t>(buf, buf + (size_t)w * h)});
        while (mips && t->levels.size() && t->levels.back().w > 64 && t->levels.back().h > 64)
        {
            const auto &s = t->levels.back();
            Texture::Level d{s.w / 2, s.h / 2, {}};
            d.px.resize((size_t)d.w * d.h);
#pragma omp parallel for if (d.h * d.w > 1000000) num_threads(4)
            for (int y = 0; y < d.h; y++)
                for (int x = 0; x < d.w; x++)
                {
                    const uint32_t *a = &s.px[(size_t)y * 2 * s.w + x * 2], *b = a + s.w;
                    uint32_t lo = ((a[0] & 0xff00ff) + (a[1] & 0xff00ff) + (b[0] & 0xff00ff) + (b[1] & 0xff00ff)) >> 2;
                    uint32_t hi = (((a[0] >> 8) & 0xff00ff) + ((a[1] >> 8) & 0xff00ff) + ((b[0] >> 8) & 0xff00ff) + ((b[1] >> 8) & 0xff00ff)) >> 2;
                    d.px[(size_t)y * d.w + x] = (lo & 0xff00ff) | ((hi & 0xff00ff) << 8);
                }
            t->levels.push_back(std::move(d));
        }
        std::lock_guard<std::mutex> g(tex_mtx);
        t->version = next_version++;
        textures[id] = t;
    }

    uint32_t mix(uint32_t under, uint32_t over, uint32_t a) // a: 0..255
    {
        uint32_t rb = ((under & 0xff00ff) * (255 - a) + (over & 0xff00ff) * a + 0x800080) >> 8 & 0xff00ff;
        uint32_t g = ((under & 0xff00) * (255 - a) + (over & 0xff00) * a + 0x8000) >> 8 & 0xff00;
        return a >= 255 ? over & 0xffffff : rb | g;
    }

    int luma(uint32_t c) { return ((c & 255) * 54 + (c >> 8 & 255) * 183 + (c >> 16 & 255) * 19) >> 8; }

    struct Prim
    {
        enum Kind
        {
            Rect,
            Glyph,
            Poly,
            Image
        } kind;
        int first, count; // points in `pts`
        ImRect box;       // unclipped bounds
        ImRect clip;
        ImU32 col, col2; // col2: colour of the bottom edge, for vertical gradients
        float u, v;
        unsigned tex;
        ImVec2 uv0, uv1;
    };
    std::vector<ImVec2> pts;
    std::vector<Prim> prims;

    void decode(const ImDrawList *list)
    {
        pts.clear();
        prims.clear();
        const auto *vb = list->VtxBuffer.Data;
        for (const ImDrawCmd &cmd : list->CmdBuffer)
        {
            if (cmd.UserCallback)
                continue;
            const ImDrawIdx *ix = list->IdxBuffer.Data + cmd.IdxOffset;
            vb = list->VtxBuffer.Data + cmd.VtxOffset;
            for (unsigned i = 0; i + 2 < cmd.ElemCount;)
            {
                // Consecutive triangles sharing their first corner form one convex shape.
                Prim p{};
                p.first = pts.size();
                p.clip = ImRect(cmd.ClipRect);
                auto a = ix[i];
                for (int k = 0; k < 3; k++)
                    pts.push_back(vb[ix[i + k]].pos);
                auto last = ix[i + 2];
                auto third = last;
                i += 3;
                while (i + 2 < cmd.ElemCount && ix[i] == a && ix[i + 1] == last)
                {
                    last = ix[i + 2];
                    pts.push_back(vb[last].pos);
                    i += 3;
                }
                p.count = pts.size() - p.first;
                p.col = vb[a].col;
                p.col2 = vb[third].col;
                p.box = ImRect(pts[p.first], pts[p.first]);
                for (int k = 1; k < p.count; k++)
                    p.box.Add(pts[p.first + k]);
                bool aligned = p.count == 4;
                for (int k = 0; aligned && k < 4; k++)
                {
                    auto q = pts[p.first + k];
                    aligned = (fabsf(q.x - p.box.Min.x) < .01f || fabsf(q.x - p.box.Max.x) < .01f) && (fabsf(q.y - p.box.Min.y) < .01f || fabsf(q.y - p.box.Max.y) < .01f);
                }
                unsigned tex = (unsigned)(intptr_t)cmd.GetTexID();
                if (tex != 1)
                {
                    p.kind = Prim::Image;
                    p.tex = tex;
                    p.uv0 = vb[a].uv;
                    p.uv1 = vb[third].uv;
                    // Keep the texture direction when the quad is drawn mirrored.
                    if (vb[a].pos.x > vb[third].pos.x)
                        std::swap(p.uv0.x, p.uv1.x);
                    if (vb[a].pos.y > vb[third].pos.y)
                        std::swap(p.uv0.y, p.uv1.y);
                }
                else if (vb[a].uv.x >= 0)
                {
                    p.kind = Prim::Glyph;
                    p.u = vb[a].uv.x;
                    p.v = vb[a].uv.y;
                }
                else
                    p.kind = aligned ? Prim::Rect : Prim::Poly;
                if (!((p.col | p.col2) >> 24) || !p.box.Overlaps(p.clip))
                {
                    pts.resize(p.first);
                    continue;
                }
                prims.push_back(p);
            }
        }
    }

    int cell_edge(float v, float unit) { return (int)floorf(v / unit + .5f + 1e-4f); } // same rounding as glyphs, so boxes stay with their text

    struct Raster
    {
        Region &g;
        float sx, sy;
        ImVec2 at(ImVec2 p) const { return {(p.x - g.c0 * UW) * sx, (p.y - g.r0 * UH) * sy}; }
        ImRect clip(const ImRect &c) const
        {
            ImRect r(at(c.Min), at(c.Max));
            r.ClipWith(ImRect(0, 0, g.w, g.h));
            return r;
        }
        void rect(const Prim &p)
        {
            ImRect c = clip(p.clip), b(at(p.box.Min), at(p.box.Max));
            int x0 = std::max((int)floorf(b.Min.x - .5f), (int)roundf(c.Min.x)), x1 = std::min((int)ceilf(b.Max.x + .5f), (int)roundf(c.Max.x));
            int y0 = std::max((int)floorf(b.Min.y - .5f), (int)roundf(c.Min.y)), y1 = std::min((int)ceilf(b.Max.y + .5f), (int)roundf(c.Max.y));
            uint32_t col = p.col & 0xffffff;
            float alpha = p.col >> 24, inv = 1 / std::max(b.GetHeight(), .001f);
            for (int y = y0; y < y1; y++)
            {
                if (p.col != p.col2)
                {
                    float t = ImClamp((y + .5f - b.Min.y) * inv, 0.f, 1.f);
                    col = mix(p.col & 0xffffff, p.col2 & 0xffffff, t * 255);
                    alpha = (p.col >> 24) * (1 - t) + (p.col2 >> 24) * t;
                }
                float cy = std::min({1.f, y + 1 - b.Min.y, b.Max.y - y});
                uint32_t *row = &g.px[(size_t)y * g.w];
                for (int x = x0; x < x1; x++)
                {
                    float cov = std::min({cy, x + 1 - b.Min.x, b.Max.x - x});
                    if (cov > 0)
                        row[x] = mix(row[x], col, (uint32_t)(alpha * cov));
                }
            }
        }
        void poly(const Prim &p)
        {
            if (p.kind == Prim::Rect)
                return rect(p);
            ImRect c = clip(p.clip);
            ImVec2 q[64];
            int n = std::min(p.count, 64);
            float area = 0;
            ImRect b(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
            for (int i = 0; i < n; i++)
            {
                q[i] = at(pts[p.first + i]);
                b.Add(q[i]);
            }
            for (int i = 0; i < n; i++)
                area += q[i].x * q[(i + 1) % n].y - q[(i + 1) % n].x * q[i].y;
            if (fabsf(area) < 1e-4f)
                return;
            float sg = area > 0 ? 1 : -1;
            struct
            {
                float a, b, c;
            } e[64];
            int m = 0;
            for (int i = 0; i < n; i++)
            {
                ImVec2 d = q[(i + 1) % n] - q[i];
                float len = sqrtf(d.x * d.x + d.y * d.y);
                if (len < 1e-3f)
                    continue;
                e[m] = {-d.y / len * sg, d.x / len * sg, 0};
                e[m].c = -(e[m].a * q[i].x + e[m].b * q[i].y);
                m++;
            }
            int y0 = std::max((int)floorf(b.Min.y - .5f), (int)roundf(c.Min.y)), y1 = std::min((int)ceilf(b.Max.y + .5f), (int)roundf(c.Max.y));
            uint32_t col = p.col & 0xffffff, alpha = p.col >> 24;
            for (int y = y0; y < y1; y++)
            {
                float lo = std::max(b.Min.x - .5f, roundf(c.Min.x)), hi = std::min(b.Max.x + .5f, roundf(c.Max.x));
                float in0 = lo, in1 = hi; // between these every pixel is fully covered
                for (int i = 0; i < m; i++) // narrow the row to where every edge can still contribute
                {
                    float rest = e[i].b * (y + .5f) + e[i].c + .5f;
                    if (e[i].a > 1e-6f)
                        lo = std::max(lo, -rest / e[i].a - .5f);
                    else if (e[i].a < -1e-6f)
                        hi = std::min(hi, -rest / e[i].a + .5f);
                    else if (rest <= 0)
                        hi = lo;
                    if (e[i].a > 1e-6f)
                        in0 = std::max(in0, (1 - rest) / e[i].a - .5f);
                    else if (e[i].a < -1e-6f)
                        in1 = std::min(in1, (1 - rest) / e[i].a - .5f);
                    else if (rest < 1)
                        in1 = in0;
                }
                uint32_t *row = &g.px[(size_t)y * g.w];
                for (int x = std::max(0, (int)floorf(lo)), xe = std::min((int)ceilf(hi), (int)roundf(c.Max.x)); x < xe; x++)
                {
                    float cov = 1;
                    for (int i = 0; i < m && (x < in0 || x > in1); i++)
                        cov = std::min(cov, e[i].a * (x + .5f) + e[i].b * (y + .5f) + e[i].c + .5f);
                    if (cov > 0)
                        row[x] = mix(row[x], col, (uint32_t)(alpha * cov));
                }
            }
        }
        void image(const Prim &p)
        {
            std::shared_ptr<Texture> t;
            {
                std::lock_guard<std::mutex> l(tex_mtx);
                auto it = textures.find(p.tex);
                if (it != textures.end())
                    t = it->second;
            }
            if (!t || t->levels.empty())
                return;
            ImRect c = clip(p.clip), b(at(p.box.Min), at(p.box.Max));
            if (b.GetWidth() < .5f || b.GetHeight() < .5f)
                return;
            float per_px = fabsf(p.uv1.y - p.uv0.y) * t->levels[0].h / b.GetHeight();
            size_t lvl = std::min(t->levels.size() - 1, (size_t)std::max(0.f, log2f(std::max(per_px, 1.f)) + .3f));
            const auto &L = t->levels[lvl];
            int x0 = std::max(c.Min.x, b.Min.x), x1 = ceilf(std::min(c.Max.x, b.Max.x)), y0 = std::max(c.Min.y, b.Min.y), y1 = ceilf(std::min(c.Max.y, b.Max.y));
            x1 = std::min(x1, g.w), y1 = std::min(y1, g.h);
            bool smooth = lvl > 0;
            struct Column
            {
                int i, j;
                uint32_t f;
            };
            static std::vector<Column> cols;
            cols.resize(std::max(0, x1 - x0));
            for (int x = x0; x < x1; x++)
            {
                float u = (p.uv0.x + (x + .5f - b.Min.x) / b.GetWidth() * (p.uv1.x - p.uv0.x)) * L.w - (smooth ? .5f : 0);
                int i = std::clamp((int)floorf(u), 0, L.w - 1);
                cols[x - x0] = {i, std::min(i + 1, L.w - 1), (uint32_t)std::clamp((u - i) * 255, 0.f, 255.f)};
            }
            const Column *col = cols.data();
            uint32_t tint = p.col >> 24;
#pragma omp parallel for if (smooth && (x1 - x0) * (y1 - y0) > 400000) num_threads(4)
            for (int y = y0; y < y1; y++)
            {
                float v = (p.uv0.y + (y + .5f - b.Min.y) / b.GetHeight() * (p.uv1.y - p.uv0.y)) * L.h - (smooth ? .5f : 0);
                int vi = std::clamp((int)floorf(v), 0, L.h - 1), vj = std::min(vi + 1, L.h - 1);
                uint32_t fv = std::clamp((v - vi) * 255, 0.f, 255.f);
                const uint32_t *r0 = &L.px[(size_t)vi * L.w], *r1 = &L.px[(size_t)vj * L.w];
                uint32_t *out = &g.px[(size_t)y * g.w + x0];
                for (int x = 0; x < x1 - x0; x++)
                {
                    uint32_t s = r0[col[x].i], a = s >> 24;
                    if (smooth)
                        s = mix(mix(s, r0[col[x].j], col[x].f), mix(r1[col[x].i], r1[col[x].j], col[x].f), fv);
                    if (a == 255 && tint == 255)
                        out[x] = s & 0xffffff;
                    else
                        out[x] = mix(out[x], s & 0xffffff, a * tint / 255);
                }
            }
        }
    };

    // 3x5 digits, one row per 3 bits, drawn with sextant characters as 2x2 cells.
    const uint16_t DIGITS[10] = {0b111101101101111, 0b010110010010111, 0b111001111100111, 0b111001111001111, 0b101101111001001, 0b111100111001111, 0b111100111101111, 0b111001010010010, 0b111101111101111, 0b111101111001111};
    uint16_t block_glyph(uint32_t cp) // 0 when there is no block version
    {
        if (cp >= '0' && cp <= '9')
            return DIGITS[cp - '0'];
        switch (cp)
        {
        case 'A': return 0b111101111101101;
        case 'C': return 0b111100100100111;
        case 'D': return 0b110101101101110;
        case 'E': return 0b111100111100111;
        case 'K': return 0b101101110101101;
        case 'S': return 0b111100111001111;
        case 'T': return 0b111010010010010;
        }
        return 0;
    }
    uint32_t sextant(int bits)
    {
        if (bits == 0)
            return ' ';
        if (bits == 63)
            return 0x2588;
        if (bits == 21)
            return 0x258c;
        if (bits == 42)
            return 0x2590;
        return 0x1fb00 + bits - 1 - (bits > 21) - (bits > 42);
    }

    uint64_t fnv(uint64_t h, const void *d, size_t n)
    {
        auto *b = (const uint8_t *)d;
        for (; n >= 8; n -= 8, b += 8)
        {
            uint64_t w;
            memcpy(&w, b, 8);
            h = (h ^ w) * 0x9E3779B97F4A7C15ull;
            h ^= h >> 29;
        }
        while (n--)
            h = (h ^ *b++) * 1099511628211ull;
        return h;
    }
}

namespace render
{
    void setup_textures()
    {
        maxTextureSize = 1 << 16;
        makeImageTexture = [] { std::lock_guard<std::mutex> g(tex_mtx); return next_texture++; };
        updateImageTexture = [](unsigned id, uint32_t *b, int w, int h) { upload(id, b, w, h, false); };
        updateMMImageTexture = [](unsigned id, uint32_t *b, int w, int h) { upload(id, b, w, h, true); };
        deleteImageTexture = [](unsigned id) { std::lock_guard<std::mutex> g(tex_mtx); textures.erase(id); };
    }

    void frame(ImDrawData *data, Frame &out)
    {
        int C = term::cols, R = term::rows;
        out.cols = C;
        out.rows = R;
        out.regions.clear();
        uint32_t base = ImGui::GetColorU32(ImGuiCol_WindowBg) & 0xffffff;
        uint32_t text_col = ImGui::GetColorU32(ImGuiCol_Text) & 0xffffff;
        uint32_t frame_col = ImGui::GetColorU32(ImGuiCol_FrameBg) & 0xffffff;
        out.cells.assign((size_t)C * R, Cell{' ', text_col, base, false, false});
        std::vector<int> owner((size_t)C * R, -1);
        // Pixels per cell; without a graphics protocol a cell shows two stacked blocks.
        int pw = term::kitty ? term::cell_w : 1, ph = term::kitty ? term::cell_h : 2;
        auto cell = [&](int c, int r) -> Cell & { return out.cells[(size_t)r * C + c]; };

        for (const ImDrawList *list : data->CmdLists)
        {
            decode(list);
            // 1. Which cells of this window hold graphs?
            std::vector<ImRect> areas;
            auto add = [&](ImRect b)
            {
                ImRect r(floorf(b.Min.x / UW + .02f), floorf(b.Min.y / UH + .02f), ceilf(b.Max.x / UW - .02f), ceilf(b.Max.y / UH - .02f));
                r.ClipWith(ImRect(0, 0, C, R));
                if (r.GetWidth() < 1 || r.GetHeight() < 1)
                    return;
                for (size_t i = 0; i < areas.size();)
                    if (areas[i].Contains(r))
                        return;
                    else if (areas[i].Overlaps(r))
                    {
                        r.Add(areas[i]);
                        areas.erase(areas.begin() + i);
                        i = 0;
                    }
                    else
                        i++;
                areas.push_back(r);
            };
            for (auto &m : deck::graphs)
                if (m.list == list)
                    add(m.rect);
            for (auto &p : prims)
                if (p.kind == Prim::Poly || p.kind == Prim::Image)
                {
                    ImRect b = p.box;
                    b.ClipWith(p.clip);
                    add(b);
                }
            size_t first = out.regions.size();
            for (auto &a : areas)
            {
                Region g{(int)a.Min.x, (int)a.Min.y, (int)a.Max.x, (int)a.Max.y, 0, 0, 0, {}};
                g.w = (g.c1 - g.c0) * pw;
                g.h = (g.r1 - g.r0) * ph;
                g.px.resize((size_t)g.w * g.h);
                for (int r = g.r0; r < g.r1; r++)
                    for (int c = g.c0; c < g.c1; c++)
                    {
                        Cell &k = cell(c, r);
                        for (int y = 0; y < ph; y++)
                            std::fill_n(&g.px[(size_t)((r - g.r0) * ph + y) * g.w + (c - g.c0) * pw], pw, k.bg);
                        k.ch = ' ';
                        k.clear = true;
                        owner[(size_t)r * C + c] = out.regions.size();
                    }
                out.regions.push_back(std::move(g));
            }
            // 2. Paint in order.
            for (auto &p : prims)
            {
                if (p.kind != Prim::Glyph)
                    for (size_t i = first; i < out.regions.size(); i++)
                    {
                        Region &g = out.regions[i];
                        if (!ImRect(g.c0 * UW, g.r0 * UH, g.c1 * UW, g.r1 * UH).Overlaps(p.box))
                            continue;
                        Raster ras{g, pw / UW, ph / UH};
                        if (p.kind == Prim::Image)
                            ras.image(p);
                        else
                            ras.poly(p);
                    }
                ImRect b = p.box;
                b.ClipWith(p.clip);
                if (p.kind == Prim::Glyph)
                {
                    uint32_t cp = p.u == 0xfc6e + .25f ? 0xf07c : p.u, col = p.col & 0xffffff, a = p.col >> 24;
                    int c = (int)floorf(p.box.Min.x / UW + .5f), r = (int)floorf(p.box.Min.y / UH + .5f);
                    if (!p.clip.Contains(ImVec2(p.box.GetCenter().x, (r + .5f) * UH))) // half-hidden rows are dropped whole
                        continue;
                    auto put = [&](int c, int r, uint32_t ch, bool bold)
                    {
                        if (c < 0 || r < 0 || c >= C || r >= R)
                            return;
                        Cell &k = cell(c, r);
                        k.ch = ch;
                        k.fg = a < 250 ? mix(k.bg, col, a) : col;
                        if (!k.clear && luma(k.bg) > 130 && luma(k.fg) > 90) // light text on a bright button
                            k.fg = 0x0b0909;
                        k.bold = bold;
                    };
                    bool big = p.v >= 1;
                    uint16_t art = p.v >= 2 || (big && cp <= '9') ? block_glyph(cp) : 0;
                    if (art && p.box.GetWidth() >= 14 && p.box.GetHeight() >= UH * 1.7f)
                    {
                        for (int cy = 0; cy < 2; cy++)
                            for (int cx = 0; cx < 2; cx++)
                            {
                                int bits = 0;
                                for (int y = 0; y < 3; y++)
                                    for (int x = 0; x < 2; x++)
                                    {
                                        int gx = cx * 2 + x, gy = cy * 3 + y;
                                        if (gx < 3 && gy < 5 && art >> (14 - gy * 3 - gx) & 1)
                                            bits |= 1 << (y * 2 + x);
                                    }
                                put(c + cx, r + cy, sextant(bits), false);
                            }
                    }
                    else
                        put(c, big && cp == '.' && p.box.GetHeight() >= UH * 1.7f ? r + 1 : r, cp, big);
                    continue;
                }
                if (p.kind != Prim::Rect)
                    continue;
                int c0 = std::clamp(cell_edge(b.Min.x, UW), 0, C), c1 = std::clamp(cell_edge(b.Max.x, UW), 0, C);
                int r0 = std::clamp(cell_edge(b.Min.y, UH), 0, R), r1 = std::clamp(cell_edge(b.Max.y, UH), 0, R);
                uint32_t col = p.col & 0xffffff, a = p.col >> 24;
                bool thin_y = p.box.GetHeight() < UH * .45f, thin_x = p.box.GetWidth() < UW * .45f;
                if (thin_x || thin_y)
                {
                    if ((thin_x && thin_y) || col == 0x494040 || col == frame_col) // dots, table grids and swatch outlines only add noise
                        continue;
                    float in_row = b.GetCenter().y / UH - floorf(b.GetCenter().y / UH);
                    if (thin_y && (in_row < .2f || in_row > .8f)) // table rules between rows have no cell of their own
                        continue;
                    if (thin_y)
                        r0 = std::clamp((int)floorf(b.GetCenter().y / UH), 0, R - 1), r1 = r0 + 1;
                    else
                        c0 = std::clamp((int)floorf(b.GetCenter().x / UW), 0, C - 1), c1 = c0 + 1;
                    bool caret = thin_x && col == text_col && r1 - r0 <= 1;
                    for (int r = r0; r < r1; r++)
                        for (int c = c0; c < c1; c++)
                        {
                            Cell &k = cell(c, r);
                            if (owner[(size_t)r * C + c] >= (int)first)
                                continue;
                            if (caret)
                            {
                                k.bg = text_col;
                                k.fg = base;
                            }
                            else if (k.ch == ' ')
                            {
                                k.ch = thin_y ? 0x2500 : 0x2502;
                                k.fg = mix(k.bg, col, a);
                            }
                        }
                    continue;
                }
                for (int r = r0; r < r1; r++)
                    for (int c = c0; c < c1; c++)
                    {
                        Cell &k = cell(c, r);
                        int o = owner[(size_t)r * C + c];
                        if (o >= (int)first)
                            continue;
                        if (o >= 0 && a < 230) // a dimmed graph stays visible
                        {
                            Region &g = out.regions[o];
                            for (int y = 0; y < ph; y++)
                                for (int x = 0; x < pw; x++)
                                {
                                    uint32_t &d = g.px[(size_t)((r - g.r0) * ph + y) * g.w + (c - g.c0) * pw + x];
                                    d = mix(d, col, a);
                                }
                            k.fg = mix(k.fg, col, a);
                            continue;
                        }
                        k.bg = mix(k.bg, col, a);
                        k.clear = false;
                        owner[(size_t)r * C + c] = -1;
                        if (a > 230)
                            k.ch = ' ';
                        else
                            k.fg = mix(k.fg, col, a);
                    }
            }
            if (deck::nav_list == list)
            {
                ImRect n = deck::nav_rect;
                uint32_t col = ImGui::GetColorU32(ImGuiCol_NavHighlight) & 0xffffff;
                for (int r = std::max(0, cell_edge(n.Min.y, UH)); r < std::min(R, cell_edge(n.Max.y, UH)); r++)
                    for (int c = std::max(0, cell_edge(n.Min.x, UW)); c < std::min(C, cell_edge(n.Max.x, UW)); c++)
                        if (owner[(size_t)r * C + c] < 0)
                            cell(c, r).bg = mix(cell(c, r).bg, col, 90);
            }
        }
        for (Region &g : out.regions)
        {
            g.hash = fnv(14695981039346656037ull, g.px.data(), g.px.size() * 4);
            if (!term::kitty)
                for (int r = g.r0; r < g.r1; r++)
                    for (int c = g.c0; c < g.c1; c++)
                    {
                        Cell &k = cell(c, r);
                        if (!k.clear)
                            continue;
                        uint32_t top = g.px[(size_t)(r - g.r0) * 2 * g.w + c - g.c0], bot = g.px[(size_t)((r - g.r0) * 2 + 1) * g.w + c - g.c0];
                        k.clear = false;
                        if (k.ch == ' ')
                            k.ch = 0x2580, k.fg = top, k.bg = bot;
                        else
                            k.bg = bot;
                    }
        }
    }
}
