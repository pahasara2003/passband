#include "pages.h"
#include "adsb.h"
#include "core/config.h"
#include "map.h"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

using namespace kit;

namespace
{
    double wall() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

    ImU32 height_colour(const adsb::Plane &p)
    {
        static const ImU32 stops[] = {ORANGE, IM_COL32(255, 214, 0, 255), LIME, SKY, VIOLET, PINK};
        if (p.ground || p.alt == adsb::UNKNOWN)
            return IM_COL32(175, 175, 185, 255);
        float t = ImClamp(p.alt / 9000.f, 0.f, 4.999f);
        return blend(stops[(int)t], stops[(int)t + 1], t - (int)t);
    }

    std::string thousands(int v)
    {
        std::string s = std::to_string(abs(v));
        for (int i = (int)s.size() - 3; i > 0; i -= 3)
            s.insert(i, ",");
        return (v < 0 ? "-" : "") + s;
    }
    std::string altitude(const adsb::Plane &p) { return p.ground ? "ground" : p.alt == adsb::UNKNOWN ? "\u2013" : thousands(p.alt) + " ft"; }
    const char *arrow(const adsb::Plane &p) { return p.climb == adsb::UNKNOWN || abs(p.climb) < 200 ? " " : p.climb > 0 ? "\u2191" : "\u2193"; }
    std::string name(const adsb::Plane &p)
    {
        char t[8];
        snprintf(t, sizeof t, "%06X", p.icao);
        return p.flight.empty() ? t : p.flight;
    }
    std::string number(double v, const char *f)
    {
        char t[32];
        snprintf(t, sizeof t, f, v);
        return t;
    }

    void plane_icon(ImDrawList *l, ImVec2 at, float track, float size, ImU32 col)
    {
        // Seen from above, nose up: body, wings and tail.
        static const ImVec2 body[] = {{0, -1}, {.13f, -.72f}, {.13f, .72f}, {0, .95f}, {-.13f, .72f}, {-.13f, -.72f}},
                            left[] = {{-.05f, -.3f}, {-.05f, .12f}, {-.95f, .42f}, {-.95f, .22f}}, right[] = {{.05f, -.3f}, {.95f, .22f}, {.95f, .42f}, {.05f, .12f}},
                            tail_l[] = {{-.05f, .5f}, {-.05f, .8f}, {-.4f, .95f}, {-.4f, .8f}}, tail_r[] = {{.05f, .5f}, {.4f, .8f}, {.4f, .95f}, {.05f, .8f}};
        float a = track * M_PI / 180, c = cosf(a), s = sinf(a);
        auto shape = [&](const ImVec2 *v, int n, float grow, ImU32 k) {
            ImVec2 q[6];
            for (int i = 0; i < n; i++)
            {
                ImVec2 d = v[i] * size;
                float len = std::max(sqrtf(ImLengthSqr(d)), .01f);
                d = d * ((len + grow) / len);
                q[i] = at + ImVec2(d.x * c - d.y * s, d.x * s + d.y * c);
            }
            l->AddConvexPolyFilled(q, n, k);
        };
        for (int pass = 0; pass < 2; pass++) // a dark edge first, so it stands out on any map
        {
            float g = pass ? 0 : 1.6f;
            ImU32 k = pass ? col : IM_COL32(5, 5, 8, 230);
            shape(left, 4, g, k), shape(right, 4, g, k), shape(tail_l, 4, g, k), shape(tail_r, 4, g, k), shape(body, 6, g, k);
        }
    }

    uint32_t chosen = 0;
    int request = -1; // start or stop once the tracker is no longer locked
    bool follow = false, only_chosen = false;
    std::string problem;
    MapView &view()
    {
        static MapView v(MapView::STREET, false);
        return v;
    }
    auto &saved() { return satdump::config::main_cfg["user"]["planes"]; }

    // Where a plane is now: the last report carried on along its track for a few seconds.
    adsb::Fix now_at(const adsb::Plane &p, double t)
    {
        double ahead = ImClamp(floor(t - p.located_at), 0., 8.) * std::max(p.speed, 0.f) / 3600 / 60;
        if (p.track < 0)
            ahead = 0;
        double a = p.track * M_PI / 180;
        return {p.lat + ahead * cos(a), p.lon + ahead * sin(a) / std::max(cos(p.lat * M_PI / 180), .05), p.alt};
    }

    void map_card(ImVec2 p, ImVec2 s, const orbits::Station &home, double t)
    {
        MapView &m = view();
        auto &sky = adsb::tracker();
        static bool placed = false;
        if (!placed)
        {
            auto first = std::find_if(sky.planes.begin(), sky.planes.end(), [](auto &x) { return x.second.located; });
            m.zoom = home.known() || first != sky.planes.end() ? 7.4 : 0;
            if (home.known())
                m.lat = home.lat, m.lon = home.lon, placed = true;
            else if (first != sky.planes.end())
                m.lat = first->second.lat, m.lon = first->second.lon, placed = true;
        }
        if (follow && sky.planes.count(chosen) && sky.planes[chosen].located)
        {
            auto f = now_at(sky.planes[chosen], t);
            ImVec2 d = m.at(f.lat, f.lon) - m.at(m.lat, m.lon);
            if (ImLengthSqr(d) > 1) // less than a pixel is not worth a new map
                m.lat = f.lat, m.lon = f.lon;
        }
        begin_card("##planemap", "Map", p, s, SKY, m.style == MapView::STREET && map::offline() ? "street map not reachable" : nullptr, 0);
        ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
        bool click = m.begin("##view", at, room);
        if (m.moved)
            follow = false, placed = true;
        ImDrawList *l = ImGui::GetWindowDrawList();
        if (home.known())
        {
            for (int km : {50, 100, 200, 400})
            {
                auto ring = map::circle(home.lat, home.lon, km / 111.195);
                m.path(ring, IM_COL32(255, 255, 255, 60), 1, 5);
                ImVec2 top = m.at(ring[0].lat, ring[0].lon);
                if (ImRect(at, at + room).Contains(top) && m.world() * km / 40000 > 5 * UW)
                    m.label(top - ImVec2(3 * UW, 0), (std::to_string(km) + " km").c_str(), DIM);
            }
            ImVec2 h = m.at(home.lat, home.lon);
            l->AddCircleFilled(h, 4.5f, IM_COL32(5, 5, 8, 230), 16);
            l->AddCircleFilled(h, 3, WHITE, 16);
        }
        uint32_t under = 0;
        float best = 16 * 16;
        for (auto &[id, a] : sky.planes)
            if (a.located && a.messages > 1)
            {
                auto f = now_at(a, t);
                ImVec2 q = ImFloor(m.at(f.lat, f.lon) + ImVec2(.5f, .5f));
                float d = ImLengthSqr(ImGui::GetMousePos() - q);
                if (m.hovered() && d < best)
                    best = d, under = id;
            }
        for (int pass = 0; pass < 2; pass++) // the chosen plane on top
            for (auto &[id, a] : sky.planes)
            {
                if (!a.located || a.messages < 2 || (id == chosen) != pass)
                    continue;
                auto f = now_at(a, t);
                ImVec2 q = ImFloor(m.at(f.lat, f.lon) + ImVec2(.5f, .5f));
                ImU32 col = height_colour(a);
                bool quiet = t - a.seen > 30;
                if (quiet)
                    col = blend(col, INK, .55f);
                if (a.trail.size())
                {
                    size_t from = pass ? 0 : a.trail.size() - std::min<size_t>(a.trail.size(), 40);
                    std::vector<adsb::Fix> tail(a.trail.begin() + from, a.trail.end());
                    tail.push_back(f);
                    m.path(tail, (col & 0xffffff) | (pass ? 0xe0000000 : 0x78000000), pass ? 2.f : 1.3f);
                }
                if (!ImRect(at - ImVec2(12, 12), at + room + ImVec2(12, 12)).Contains(q))
                    continue;
                if (pass)
                    l->AddCircle(q, 17, WHITE, 32, 1.5f);
                plane_icon(l, q, std::max(a.track, 0.f), pass ? 12 : 10, col);
                if (sky.planes.size() < 40 || m.zoom > 8 || pass || id == under)
                {
                    m.label(q + ImVec2(2 * UW, -UH * .5f), name(a).c_str(), quiet ? DIM : WHITE);
                    if (pass || id == under || m.zoom > 8)
                        m.label(q + ImVec2(2 * UW, UH * .5f), altitude(a).c_str(), col);
                }
            }
        if (click)
        {
            chosen = under;
            follow = false;
        }
        if (under && m.hovered())
        {
            auto &a = sky.planes[under];
            ImGui::SetTooltip("%s  %s\n%s  %s\nClick to choose it", name(a).c_str(), a.category.c_str(), altitude(a).c_str(), a.speed >= 0 ? number(a.speed, "%.0f kt").c_str() : "");
        }
        if (sky.planes.empty())
            m.label(at + ImVec2(UW, UH), radio::tracking_planes() ? "Listening for planes\u2026" : "Press Track planes to start", WHITE);
        m.end();
        // Buttons over the map, from the right edge inwards
        float edge = room.x;
        auto button = [&](const char *t, const char *tip) {
            float w = ImGui::CalcTextSize(t).x + 2 * UW;
            edge -= w + UW;
            ImGui::SetCursorScreenPos(at + ImVec2(edge, 0));
            bool hit = ImGui::Button(t, ImVec2(w, UH));
            ImGui::SetItemTooltip("%s", tip);
            return hit;
        };
        if (button("\u2302", home.known() ? "Back to your station" : "Set where you are"))
        {
            follow = false;
            if (home.known())
                m.lat = home.lat, m.lon = home.lon, m.zoom = 7.4;
            else
                station::open_dialog();
        }
        if (button("+", "Closer"))
            m.zoom += .5;
        if (button("-", "Farther"))
            m.zoom -= .5;
        if (button(m.style == MapView::STREET ? "Offline map" : "Street map", "The street map comes from openstreetmap.org, which sees the area you look at.\nThe offline map is on this computer."))
        {
            m.style = m.style == MapView::STREET ? MapView::PHOTO : MapView::STREET;
            saved()["offline_map"] = m.style == MapView::PHOTO;
        }
        end_card();
    }

    void control_card(ImVec2 p, ImVec2 s, const orbits::Station &home, double t)
    {
        auto &sky = adsb::tracker();
        begin_card("##planeradio", "Radio", p, s, LIME, "1090 MHz");
        gap();
        bool on = radio::tracking_planes();
        float w = ImGui::GetContentRegionAvail().x;
        if (chunky(on ? "\u25a0  Stop tracking###track" : "\u25b6  Track planes###track", w, on ? ORANGE : LIME))
            request = !on;
        gap();
        static double since = 0, rate = 0;
        static long last = 0;
        if (t - since >= 1)
        {
            rate = since ? (sky.messages - last) / (t - since) : 0;
            since = t, last = sky.messages;
        }
        if (problem.size())
        {
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(ImColor(RED), "%s", problem.c_str());
            ImGui::PopTextWrapPos();
        }
        else
        {
            int placed = 0, far = 0;
            for (auto &x : sky.planes)
                placed += x.second.located, far += x.second.far;
            ImVec2 at = ImGui::GetCursorScreenPos();
            ImDrawList *l = ImGui::GetWindowDrawList();
            std::pair<std::string, const char *> facts[] = {{std::to_string(sky.planes.size()), "planes"}, {std::to_string(placed), "on the map"}, {number(rate, "%.0f"), "messages/s"}};
            for (int i = 0; i < 3; i++)
            {
                ImVec2 q = at + ImVec2(floorf(w * i / 3 / UW) * UW, 0);
                text(l, q, WHITE, facts[i].first.c_str());
                text(l, q + ImVec2((facts[i].first.size() + 1) * UW, 0), DIM, facts[i].second);
            }
            ImGui::Dummy(ImVec2(w, UH));
            gap();
            if (far > 1 && !placed)
                ImGui::TextColored(ImColor(ORANGE), "All far away. Is your station right?");
            else if (home.known())
                ImGui::TextDisabled("Distances from %s", home.name.c_str());
            else
                ImGui::TextColored(ImColor(ORANGE), "Set your station to see distances");
            ImGui::SameLine(w - 9 * UW);
            if (ImGui::Button("Station"))
                station::open_dialog();
        }
        end_card();
    }

    void list_card(ImVec2 p, ImVec2 s, const orbits::Station &home, double t)
    {
        auto &sky = adsb::tracker();
        begin_card("##planelist", "Planes", p, s, PINK);
        enum
        {
            FLIGHT,
            HEIGHT,
            SPEED,
            TRACK,
            DISTANCE,
            SQUAWK,
            HEARD,
            COLUMNS
        };
        static const char *names[] = {"Flight", "Altitude", "Speed", "Track", "Distance", "Squawk", "Heard"};
        static const int wide[] = {9, 11, 8, 7, 10, 8, 6};
        static int sort = DISTANCE;
        static bool down = false;
        float w = ImGui::GetContentRegionAvail().x;
        int cols = 0, used = 0;
        bool show[COLUMNS] = {};
        for (int k : {FLIGHT, HEIGHT, SPEED, HEARD, DISTANCE, TRACK, SQUAWK}) // the most useful ones first when space is short
            if ((used + wide[k]) * UW <= w && (k != DISTANCE || home.known()))
                show[k] = true, used += wide[k], cols++;
        int spare = cols > 1 ? ImClamp((int)(w / UW - used) / (cols - 1), 0, 3) : 0;
        float x[COLUMNS] = {}, at = 0;
        for (int k = 0; k < COLUMNS; k++)
            if (show[k])
                x[k] = at, at += (wide[k] + spare) * UW;
        gap();
        ImVec2 o = ImGui::GetCursorScreenPos();
        ImDrawList *l = ImGui::GetWindowDrawList();
        for (int k = 0; k < COLUMNS; k++)
        {
            if (!show[k])
                continue;
            ImGui::SetCursorScreenPos(o + ImVec2(x[k], 0));
            if (ImGui::InvisibleButton(names[k], ImVec2(wide[k] * UW, UH)))
                down = sort == k && !down, sort = k;
            std::string h = std::string(names[k]) + (sort == k ? down ? "\u2193" : "\u2191" : "");
            text(l, o + ImVec2(x[k], 0), sort == k ? PINK : ImGui::IsItemHovered() ? WHITE : DIM, h.c_str());
        }
        ImGui::SetCursorScreenPos(o + ImVec2(0, 2 * UH));
        ImGui::BeginChild("##rows");
        std::vector<std::pair<double, adsb::Plane *>> rows;
        for (auto &[id, a] : sky.planes)
        {
            if (a.messages < 2)
                continue;
            double km = a.located && home.known() ? adsb::distance_km(home.lat, home.lon, a.lat, a.lon) : 1e6;
            double k = sort == HEIGHT ? (a.ground ? 0 : a.alt) : sort == SPEED ? a.speed : sort == TRACK ? a.track : sort == DISTANCE ? km : sort == SQUAWK ? a.squawk : sort == HEARD ? floor(t - a.seen) : 0;
            rows.push_back({k, &a});
        }
        std::stable_sort(rows.begin(), rows.end(), [&](auto &a, auto &b) {
            if (sort == FLIGHT)
                return down ? name(*a.second) > name(*b.second) : name(*a.second) < name(*b.second);
            return down ? a.first > b.first : a.first < b.first;
        });
        l = ImGui::GetWindowDrawList();
        for (auto &[key, a] : rows)
        {
            ImVec2 q = ImGui::GetCursorScreenPos();
            float rw = ImGui::GetContentRegionAvail().x;
            ImGui::PushID(a->icao);
            if (ImGui::InvisibleButton("##row", ImVec2(rw, 2 * UH)))
            {
                follow = a->located && !(chosen == a->icao && follow);
                chosen = a->icao;
                view().zoom = std::max(view().zoom, 8.);
            }
            bool on = chosen == a->icao, hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            ImGui::PopID();
            if (!ImGui::IsRectVisible(q, q + ImVec2(rw, UH)))
                continue;
            if (on || hot)
                l->AddRectFilled(q, q + ImVec2(rw, UH), on ? IM_COL32(80, 26, 52, 255) : IM_COL32(36, 36, 42, 255));
            bool quiet = t - a->seen > 30;
            ImU32 plain = quiet ? DIM : IM_COL32(215, 215, 222, 255);
            auto cell = [&](int k, const std::string &v, ImU32 c) {
                if (show[k])
                    text(l, q + ImVec2(x[k], 0), c, v.c_str());
            };
            bool alarm = a->squawk == 7500 || a->squawk == 7600 || a->squawk == 7700;
            cell(FLIGHT, name(*a), alarm ? RED : quiet ? DIM : WHITE);
            cell(HEIGHT, altitude(*a) + arrow(*a), quiet ? DIM : height_colour(*a));
            cell(SPEED, a->speed >= 0 ? number(a->speed, "%.0f kt") : "\u2013", plain);
            cell(TRACK, a->track >= 0 ? number(a->track, "%.0f\u00b0") : "\u2013", plain);
            if (show[DISTANCE])
                cell(DISTANCE, a->located ? number(adsb::distance_km(home.lat, home.lon, a->lat, a->lon), "%.0f km") : "\u2013", plain);
            cell(SQUAWK, a->squawk >= 0 ? number(a->squawk, "%04.0f") : "\u2013", alarm ? RED : plain);
            cell(HEARD, number(std::max(0., t - a->seen), "%.0f s"), DIM);
        }
        if (rows.empty())
        {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled(radio::tracking_planes() ? "Nothing heard yet. Planes need a clear view of the sky: try the antenna by a window or outside. The best one for 1090 MHz is a wire about 6.9 cm long." : "Planes appear here once tracking runs.");
            ImGui::PopTextWrapPos();
        }
        ImGui::EndChild();
        end_card();
    }

    void chosen_card(ImVec2 p, ImVec2 s, const orbits::Station &home, double t)
    {
        auto &a = adsb::tracker().planes[chosen];
        char id[8];
        snprintf(id, sizeof id, "%06X", a.icao);
        begin_card("##plane", name(a).c_str(), p, s, height_colour(a), id);
        float w = ImGui::GetContentRegionAvail().x, half = floorf(w / 2 / UW) * UW;
        ImDrawList *l = ImGui::GetWindowDrawList();
        ImVec2 o = ImGui::GetCursorScreenPos();
        int n = 0;
        auto fact = [&](const char *k, const std::string &v, ImU32 c = WHITE) {
            ImVec2 q = o + ImVec2(n % 2 * half, n / 2 * UH);
            text(l, q, DIM, k);
            text(l, q + ImVec2(10 * UW, 0), c, v.c_str());
            n++;
        };
        fact("Altitude", altitude(a), height_colour(a));
        fact("Climb", a.climb == adsb::UNKNOWN ? "\u2013" : a.climb ? thousands(a.climb) + " ft/min" : "level");
        fact("Speed", a.speed >= 0 ? number(a.speed, "%.0f kt") : "\u2013");
        fact("Track", a.track >= 0 ? number(a.track, "%.0f\u00b0") : "\u2013");
        fact("Position", a.located ? number(a.lat, "%.3f") + ", " + number(a.lon, "%.3f") : "not yet known");
        fact("Squawk", a.squawk >= 0 ? number(a.squawk, "%04.0f") : "\u2013");
        if (home.known() && a.located)
        {
            fact("Distance", number(adsb::distance_km(home.lat, home.lon, a.lat, a.lon), "%.0f km"));
            fact("Look", number(adsb::bearing(home.lat, home.lon, a.lat, a.lon), "%.0f\u00b0"));
        }
        fact("Type", a.category.empty() ? "\u2013" : a.category);
        fact("Signal", number(a.level, "%.0f dB") + ", " + std::to_string(a.messages) + " heard");
        ImGui::SetCursorScreenPos(o + ImVec2(0, 6 * UH));
        ImGui::BeginDisabled(!a.located);
        if (ImGui::Button(follow ? "Stop following" : "Follow on the map"))
            follow = !follow;
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Close"))
            chosen = 0, follow = false;
        end_card();
    }

    void decode_card(ImVec2 p, ImVec2 s)
    {
        auto &sky = adsb::tracker();
        begin_card("##planelines", "Live decode", p, s, ORANGE, chosen ? nullptr : (thousands(sky.messages) + " messages").c_str());
        if (chosen)
        {
            ImGui::Checkbox("Only the chosen plane", &only_chosen);
            ImGui::BeginChild("##lines");
        }
        std::vector<const adsb::Line *> show;
        for (auto &x : sky.lines)
            if (!only_chosen || !chosen || x.icao == chosen)
                show.push_back(&x);
        float w = ImGui::GetContentRegionAvail().x;
        ImDrawList *l = ImGui::GetWindowDrawList();
        bool raw = w > 96 * UW;
        ImGuiListClipper clip;
        clip.Begin(show.size(), UH);
        while (clip.Step())
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++)
            {
                auto &x = *show[i];
                ImVec2 q = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(w, UH));
                time_t when = x.t;
                char clock[12], id[8];
                strftime(clock, sizeof clock, "%H:%M:%S", gmtime(&when));
                snprintf(id, sizeof id, "%06X", x.icao);
                ImU32 c = !strcmp(x.kind, "position") || !strcmp(x.kind, "on ground") ? LIME : !strcmp(x.kind, "velocity") ? SKY : !strcmp(x.kind, "identity") ? PINK : !strcmp(x.kind, "squawk") || !strcmp(x.kind, "status") ? ORANGE : !strcmp(x.kind, "altitude") ? VIOLET : DIM;
                text(l, q, DIM, clock);
                text(l, q + ImVec2(10 * UW, 0), IM_COL32(190, 190, 200, 255), id);
                text(l, q + ImVec2(18 * UW, 0), WHITE, x.flight.c_str());
                text(l, q + ImVec2(28 * UW, 0), c, x.kind);
                l->PushClipRect(q, q + ImVec2(w - (raw ? 30 * UW : 0), UH), true);
                text(l, q + ImVec2(39 * UW, 0), IM_COL32(220, 220, 228, 255), x.text.c_str());
                l->PopClipRect();
                if (raw)
                    text(l, q + ImVec2(w - 28 * UW, 0), IM_COL32(96, 96, 108, 255), x.raw.c_str());
            }
        clip.End();
        // Stay at the newest line unless the reader scrolled up.
        static float low = 0;
        if (ImGui::GetScrollY() >= low - UH)
            ImGui::SetScrollY(1e9f);
        low = ImGui::GetScrollMaxY();
        if (show.empty())
            ImGui::TextDisabled("Every message appears here as it is decoded.");
        if (chosen)
            ImGui::EndChild();
        end_card();
    }
}

namespace planes
{
    static void page(ImVec2 p, ImVec2 s)
    {
        static bool loaded = false;
        if (!loaded)
        {
            loaded = true;
            if (saved().is_object() && saved().value("offline_map", false))
                view().style = MapView::PHOTO;
        }
        auto home = station::get();
        std::lock_guard<std::mutex> g(adsb::mutex());
        auto &sky = adsb::tracker();
        double t = wall();
        sky.has_station = home.known(), sky.lat = home.lat, sky.lon = home.lon;
        sky.forget(t);
        if (!sky.planes.count(chosen))
            chosen = 0, follow = false;
        auto rows = [&](float share) { return floorf(s.y * share / UH) * UH; };
        float top = 11 * UH, detail = chosen ? 9 * UH : 0;
        if (s.x >= 130 * UW)
        {
            float right = ImClamp(floorf(s.x * .36f / UW), 56.f, 78.f) * UW, h = rows(.68f);
            map_card(p, ImVec2(s.x - right, h), home, t);
            decode_card(p + ImVec2(0, h), ImVec2(s.x - right, s.y - h));
            ImVec2 q = p + ImVec2(s.x - right, 0);
            control_card(q, ImVec2(right, top), home, t);
            list_card(q + ImVec2(0, top), ImVec2(right, s.y - top - detail), home, t);
            if (chosen)
                chosen_card(q + ImVec2(0, s.y - detail), ImVec2(right, detail), home, t);
        }
        else
        {
            static int tab = 0;
            static const char *names[] = {"Planes", "Live decode", "Radio"};
            float h = rows(.5f);
            map_card(p, ImVec2(s.x, h), home, t);
            ImGui::SetCursorScreenPos(p + ImVec2(UW, h));
            ImGui::BeginChild("##tabs", ImVec2(s.x - 2 * UW, 2 * UH));
            tabs("##planetabs", names, 3, tab, PINK);
            ImGui::EndChild();
            if (!radio::tracking_planes() && sky.planes.empty())
                tab = 2;
            ImVec2 q = p + ImVec2(0, h + 2 * UH), z(s.x, s.y - h - 2 * UH);
            if (tab == 0)
                list_card(q, z, home, t);
            else if (tab == 1)
                decode_card(q, z);
            else
                control_card(q, z, home, t);
        }
    }

    void draw(ImVec2 p, ImVec2 s)
    {
        page(p, s);
        if (request >= 0)
            problem = radio::track_planes(request);
        request = -1;
    }
}
