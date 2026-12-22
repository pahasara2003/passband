// SatTrack: which satellite rises next, where to point, what to tune to, and how strong it should be.
#include "pages.h"
#include "common/tracking/tle.h"
#include "core/config.h"
#include "core/style.h"
#include "imgui/imgui_stdlib.h"
#include "map.h"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <fstream>
#include <future>

using namespace kit;
using namespace orbits;

namespace
{
    constexpr double RAD = M_PI / 180;
    constexpr ImU32 LOCK = LIME, TRACK = SKY;
    double wall() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }
    ImU32 fade(ImU32 c, float a) { return (c & 0xffffff) | (ImU32)(a * 255) << 24; }

    // ------------------------------------------------------------ settings

    struct Settings
    {
        double min_el = 12, hours = 168, gain_low = 2, gain_high = 20; // degrees, hours, dBi below and in L-band
        int norad = 59051, channel = 0, sort = 0;
        std::vector<int> panels = {0, 1, 2, 3};
        std::string name = "My station";
    } cfg;

    void save()
    {
        satdump::config::main_cfg["user"]["sattrack"] = {{"min_el", cfg.min_el}, {"hours", cfg.hours}, {"gain_vhf", cfg.gain_low}, {"gain_lband", cfg.gain_high}, {"norad", cfg.norad}, {"channel", cfg.channel}, {"sort", cfg.sort}, {"panels", cfg.panels}, {"name", cfg.name}};
        satdump::config::saveUserConfig();
    }

    void load()
    {
        static bool done = false;
        if (done)
            return;
        done = true;
        auto &j = satdump::config::main_cfg["user"]["sattrack"];
        if (j.is_object())
        {
            cfg.min_el = j.value("min_el", cfg.min_el), cfg.hours = j.value("hours", cfg.hours);
            cfg.gain_low = j.value("gain_vhf", cfg.gain_low), cfg.gain_high = j.value("gain_lband", cfg.gain_high);
            cfg.norad = j.value("norad", cfg.norad), cfg.channel = j.value("channel", 0), cfg.sort = ImClamp(j.value("sort", 0), 0, 2);
            cfg.name = j.value("name", cfg.name);
            auto p = j.value("panels", cfg.panels), sorted = p;
            std::sort(sorted.begin(), sorted.end());
            if (sorted == std::vector<int>{0, 1, 2, 3})
                cfg.panels = p;
            return;
        }
        // First time: take over the station from the separate SatTrack app, if it was used here.
        std::string dir = getenv("XDG_CONFIG_HOME") ? getenv("XDG_CONFIG_HOME") : std::string(getenv("HOME") ? getenv("HOME") : "") + "/.config";
        std::ifstream f(dir + "/sattrack/config.toml");
        std::string line;
        Station s;
        while (std::getline(f, line))
        {
            size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            k.erase(std::remove(k.begin(), k.end(), ' '), k.end());
            if (k == "name" && std::count(v.begin(), v.end(), '"') == 2)
                s.name = v.substr(v.find('"') + 1, v.rfind('"') - v.find('"') - 1);
            double n = atof(v.c_str());
            if (k == "lat_deg")
                s.lat = n;
            else if (k == "lon_deg")
                s.lon = n;
            else if (k == "alt_m")
                s.alt = n;
            else if (k == "min_elevation_deg")
                cfg.min_el = n;
            else if (k == "antenna_gain_vhf_dbi")
                cfg.gain_low = n;
            else if (k == "antenna_gain_lband_dbi")
                cfg.gain_high = n;
            else if (k == "predict_hours")
                cfg.hours = ImClamp(n, 1., 240.);
            else if (k == "selected_norad")
                cfg.norad = n;
        }
        if (s.known() && !station::get().known())
            station::set(s);
    }

    // ------------------------------------------------------------ words

    std::string text_of(const char *f, ...)
    {
        char s[300];
        va_list a;
        va_start(a, f);
        vsnprintf(s, sizeof s, f, a);
        va_end(a);
        return s;
    }
    const char *cardinal(double az)
    {
        static const char *d[] = {"N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE", "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"};
        return d[(int)((az - 360 * floor(az / 360) + 11.25) / 22.5) % 16];
    }
    std::string clock_time(double t, const char *f = "%H:%M")
    {
        time_t x = t;
        char s[40];
        strftime(s, sizeof s, f, localtime(&x));
        return s;
    }
    std::string day_time(double t, double now) // "Today 16:19", "Tomorrow 04:11", "Tue 04:00", "Dec 30 04:00"
    {
        auto day = [](double x) { time_t q = x; tm d = *localtime(&q); d.tm_hour = 12, d.tm_min = d.tm_sec = 0; return (long)lround(timegm(&d) / 86400.); };
        long n = day(t) - day(now);
        return n == 0 ? "Today " + clock_time(t) : n == 1 ? "Tomorrow " + clock_time(t) : n == -1 ? "Yesterday " + clock_time(t) : clock_time(t, n > 1 && n < 7 ? "%a %H:%M" : "%b %-d %H:%M");
    }
    std::string span(double secs) // "45 s", "4 min 05 s", "3 h 45 min", "1 d 21 h"
    {
        int s = std::max(0., secs), m = s / 60, h = s / 3600, d = s / 86400;
        if (s < 60)
            return text_of("%d s", s);
        if (s < 600)
            return text_of("%d min %02d s", m, s % 60);
        if (s < 3600)
            return text_of("%d min", m);
        if (s < 86400)
            return m % 60 ? text_of("%d h %d min", h, m % 60) : text_of("%d h", h);
        return h % 24 ? text_of("%d d %d h", d, h % 24) : text_of("%d d", d);
    }
    std::string age(double days)
    {
        return days < 1 / 24. ? "under 1 h old" : days < 1 ? text_of("%.0f h old", days * 24) : days < 1.5 ? "1 day old" : text_of("%.0f days old", days);
    }

    // ------------------------------------------------------------ satellites

    struct Sat
    {
        const Spec *spec;
        Orbit orbit;
        State state;
        bool fixed = false; // geostationary
        std::vector<Pass> passes;
    };
    std::vector<Sat> sats;
    int pass_index = 0;

    struct Signal
    {
        double below, loss, dbm;
        const char *grade;
    };
    Signal signal_of(const Channel &c, double alt, double el, double km)
    {
        double below = below_overhead(alt, el), loss = path_loss(km, c.mhz);
        return {below, loss, c.dbm - loss + (strcmp(c.band, "L-band") ? cfg.gain_low : cfg.gain_high), grade(below)};
    }
    Signal at_peak(const Sat &s, const Channel &c, const Pass &p) { return signal_of(c, s.state.alt, p.max_el, slant_km(s.state.alt, p.max_el)); }
    std::string signal_text(const Signal &s) { return std::isnan(s.dbm) ? s.grade : text_of("%.0f dBm", s.dbm); }
    void signal_tip(const Signal &s, double el, const Channel &c)
    {
        std::string t = text_of("At %.0f\u00b0 up: %.1f dB below overhead, %.0f dB path loss at %.3f MHz.\n", el, s.below, s.loss, c.mhz);
        t += std::isnan(s.dbm) ? "Nobody has published this transmitter's power, so this goes by distance alone."
                               : std::string("Expected at the antenna, with the gain in your station settings.\nTransmitter: ") + c.source + ".\nLeaves out polarization, cable loss, weather and the satellite's antenna pattern.";
        ImGui::SetItemTooltip("%s", t.c_str());
    }

    // Pass lists take a moment to work out, so that happens beside the interface, once a minute or when something changes.
    void refresh(const Station &home, double now)
    {
        static std::future<std::vector<Sat>> job;
        static double made = 0, updated_at = 0;
        static std::string made_for;
        std::string key = text_of("%.5f %.5f %.0f %.1f %.0f", home.lat, home.lon, home.alt, cfg.min_el, cfg.hours);
        if (job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            sats = job.get();
        if (!job.valid() && !updating() && (now - made > 60 || key != made_for || updated_at != updated()))
        {
            made = now, made_for = key, updated_at = updated();
            std::vector<Sat> next;
            for (auto &s : catalog())
            {
                auto t = satdump::general_tle_registry.get_from_norad(s.norad);
                Sat n{&s, t ? Orbit(t->line1, t->line2) : Orbit(s.line1, s.line2), {}, false, {}};
                if (!n.orbit.epoch)
                    n.orbit = Orbit(s.line1, s.line2);
                next.push_back(n);
            }
            job = std::async(std::launch::async, [next, home, now, hours = cfg.hours, min_el = cfg.min_el]() mutable {
                for (auto &s : next)
                    s.passes = passes(s.orbit, home, now, hours, min_el);
                return next;
            });
        }
        for (auto &s : sats)
        {
            s.state = s.orbit.at(now, home);
            s.fixed = s.state.alt > 30000;
            while (s.passes.size() && s.passes[0].set < now)
            {
                s.passes.erase(s.passes.begin());
                if (s.spec->norad == cfg.norad && pass_index > 0)
                    pass_index--;
            }
        }
    }

    Sat *chosen()
    {
        for (auto &s : sats)
            if (s.spec->norad == cfg.norad)
                return &s;
        return sats.empty() ? nullptr : &sats[0];
    }
    const Channel &channel(const Sat &s) { return s.spec->channels[ImClamp(cfg.channel, 0, (int)s.spec->channels.size() - 1)]; }
    void choose(const Sat &s, int pass)
    {
        if (s.spec->norad != cfg.norad)
            cfg.channel = 0;
        cfg.norad = s.spec->norad;
        pass_index = pass;
        save();
    }

    // ------------------------------------------------------------ list

    void sidebar(ImVec2 p, ImVec2 s, double now)
    {
        begin_card("##satlist", "SatTrack", p, s, LIME);
        float w = ImGui::GetContentRegionAvail().x;
        gap();
        const Sat *up = nullptr;
        for (auto &x : sats) // a pass under way first, else the next to rise
            if (x.passes.size() && (!up || (x.passes[0].rise <= now) > (up->passes[0].rise <= now) || ((x.passes[0].rise <= now) == (up->passes[0].rise <= now) && x.passes[0].rise < up->passes[0].rise)))
                up = &x;
        if (up)
        {
            bool live = up->passes[0].rise <= now;
            std::string t = std::string(up->spec->name) + (live ? "  " + span(up->passes[0].set - now) + " left" : "  in " + span(up->passes[0].rise - now)) + "###next";
            if (chunky(t.c_str(), w, live ? LIME : SKY))
                choose(*up, 0);
            ImGui::SetItemTooltip("Next up: rises %s, peaks at %.0f\u00b0", day_time(up->passes[0].rise, now).c_str(), up->passes[0].max_el);
            gap();
        }
        static std::string query;
        ImGui::SetNextItemWidth(w);
        ImGui::InputTextWithHint("##search", "Search", &query);
        gap();
        static const char *names[] = {"Timeline", "Satellites", "Highest"};
        ImGui::BeginChild("##sorttabs", ImVec2(w, 2 * UH));
        if (tabs("##sort", names, 3, cfg.sort, LIME))
            save();
        ImGui::EndChild();
        auto match = [&](const Sat &x) {
            std::string a = x.spec->name, b = query;
            for (auto *v : {&a, &b})
                std::transform(v->begin(), v->end(), v->begin(), [](unsigned char c) { return tolower(c); });
            return a.find(b) != std::string::npos;
        };
        ImGui::BeginChild("##rows", ImVec2(w, ImGui::GetContentRegionAvail().y - 5 * UH));
        float rw = ImGui::GetContentRegionAvail().x;
        ImDrawList *l = ImGui::GetWindowDrawList();
        auto row = [&](int id, int lines, bool on) {
            ImVec2 q = ImGui::GetCursorScreenPos();
            ImGui::PushID(id);
            bool hit = ImGui::InvisibleButton("##row", ImVec2(rw, lines * UH));
            ImGui::PopID();
            if (on || ImGui::IsItemHovered() || ImGui::IsItemFocused())
                l->AddRectFilled(q, q + ImVec2(rw, lines * UH), on ? IM_COL32(44, 58, 8, 255) : IM_COL32(36, 36, 42, 255));
            return hit;
        };
        auto right = [&](ImVec2 q, const std::string &t, ImU32 c) { text(l, q + ImVec2(rw - UW - ImGui::CalcTextSize(t.c_str()).x, 0), c, t.c_str()); };
        if (cfg.sort == 1 && sats.size())
        {
            for (auto &x : sats)
            {
                if (!match(x))
                    continue;
                ImVec2 q = ImGui::GetCursorScreenPos();
                int lines = 2 + x.spec->channels.size();
                if (row(x.spec->norad, lines, x.spec->norad == cfg.norad))
                    choose(x, 0);
                bool here = x.state.el > 0;
                text(l, q + ImVec2(UW, 0), here ? LOCK : EDGE, "\u25cf");
                text(l, q + ImVec2(3 * UW, 0), WHITE, x.spec->name);
                right(q, x.fixed ? here ? "always up" : "never up" : x.passes.empty() ? "no pass" : x.passes[0].rise <= now ? span(x.passes[0].set - now) + " left" : day_time(x.passes[0].rise, now), DIM);
                text(l, q + ImVec2(3 * UW, UH), DIM, x.spec->category);
                if (x.passes.size())
                    right(q + ImVec2(0, UH), text_of("%.0f\u00b0", x.passes[0].max_el), DIM);
                for (size_t i = 0; i < x.spec->channels.size(); i++)
                {
                    text(l, q + ImVec2(3 * UW, (2 + i) * UH), SKY, text_of("%8.3f", x.spec->channels[i].mhz).c_str());
                    text(l, q + ImVec2(13 * UW, (2 + i) * UH), IM_COL32(190, 190, 200, 255), x.spec->channels[i].service);
                }
                gap();
            }
        }
        else
        {
            std::vector<std::pair<const Sat *, int>> all;
            for (auto &x : sats)
                for (size_t i = 0; i < x.passes.size() && match(x); i++)
                    all.push_back({&x, i});
            std::sort(all.begin(), all.end(), [](auto &a, auto &b) {
                auto &p = a.first->passes[a.second], &q = b.first->passes[b.second];
                return cfg.sort == 2 ? p.max_el > q.max_el : p.rise < q.rise;
            });
            ImGuiListClipper clip;
            clip.Begin(all.size(), 3 * UH);
            const Sat *pick = nullptr;
            int pick_pass = 0;
            while (clip.Step())
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++)
                {
                    auto &[x, n] = all[i];
                    auto &a = x->passes[n];
                    bool live = a.rise <= now;
                    ImVec2 q = ImGui::GetCursorScreenPos();
                    if (row(i, 2, x->spec->norad == cfg.norad && n == pass_index))
                        pick = x, pick_pass = n;
                    text(l, q + ImVec2(UW, 0), live ? LOCK : EDGE, "\u25cf");
                    text(l, q + ImVec2(3 * UW, 0), WHITE, x->spec->name);
                    right(q, day_time(a.rise, now), IM_COL32(200, 200, 208, 255));
                    text(l, q + ImVec2(3 * UW, UH), live ? LOCK : DIM, (live ? "Live, " + span(a.set - now) + " left" : "in " + span(a.rise - now)).c_str());
                    right(q + ImVec2(0, UH), text_of("%.0f\u00b0", a.max_el), a.max_el >= 45 ? LIME : DIM);
                    gap();
                }
            clip.End();
            if (pick)
                choose(*pick, pick_pass);
            if (all.empty())
                ImGui::TextDisabled(!station::get().known() ? "Set your station to see its passes" : sats.empty() ? "Working out the passes\u2026" : query.size() ? "No match" : "No passes in this window");
        }
        ImGui::EndChild();
        gap();
        text(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), DIM, text_of("%s, above %.0f\u00b0, next %.0f h", station::get().name.c_str(), cfg.min_el, cfg.hours).c_str());
        ImGui::Dummy(ImVec2(w, UH));
        text(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), DIM, updated() ? ("Orbits from " + day_time(updated(), now)).c_str() : "Orbits never updated");
        ImGui::Dummy(ImVec2(w, UH));
        ImGui::BeginDisabled(updating());
        if (ImGui::Button(updating() ? "Updating orbits\u2026" : "Update orbits"))
            update();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Station"))
            station::open_dialog();
        end_card();
    }

    // ------------------------------------------------------------ ground track

    struct Hit
    {
        float d = 1e9;
        ImVec2 at;
        Point v;
    };
    template <typename F>
    void nearest(const std::vector<Point> &v, F place, float broken, Hit &best)
    {
        ImVec2 m = ImGui::GetMousePos();
        for (size_t i = 0; i + 1 < v.size(); i++)
        {
            ImVec2 a = place(v[i]), b = place(v[i + 1]), d = b - a;
            if (fabsf(d.x) > broken)
                continue;
            float k = ImClamp(((m.x - a.x) * d.x + (m.y - a.y) * d.y) / std::max(ImLengthSqr(d), 1e-6f), 0.f, 1.f);
            ImVec2 q = a + d * k;
            float r = sqrtf(ImLengthSqr(m - q));
            if (r >= best.d)
                continue;
            auto mix = [&](double x, double y) { return x + (y - x) * k; };
            auto turn = [&](double x, double y) { return x + remainder(y - x, 360) * k; };
            best = {r, q, {mix(v[i].t, v[i + 1].t), mix(v[i].lat, v[i + 1].lat), turn(v[i].lon, v[i + 1].lon), turn(v[i].az, v[i + 1].az), mix(v[i].el, v[i + 1].el), mix(v[i].rate, v[i + 1].rate)}};
        }
    }
    void chevron(ImDrawList *l, ImVec2 a, ImVec2 b, ImU32 col)
    {
        ImVec2 d = b - a;
        float n = sqrtf(ImLengthSqr(d));
        if (n < .01f)
            return;
        d = d / n;
        ImVec2 side(-d.y, d.x), tip = a + d * 5;
        l->AddTriangleFilled(tip, a - d * 4 + side * 4.5f, a - d * 4 - side * 4.5f, col);
    }
    std::string place_text(double lat, double lon) { return text_of("%.1f\u00b0 %c, %.1f\u00b0 %c", fabs(lat), lat >= 0 ? 'N' : 'S', fabs(remainder(lon, 360)), remainder(lon, 360) >= 0 ? 'E' : 'W'); }

    void ground_track(const Sat &s, const Station &home, double now)
    {
        static MapView m(MapView::PHOTO, true);
        static std::vector<Point> past, future, later;
        static double made = 0;
        static std::string made_for;
        std::string key = text_of("%d %d %.4f %.4f", s.spec->norad, pass_index, home.lat, home.lon);
        const Pass *pass = !s.fixed && pass_index < (int)s.passes.size() ? &s.passes[pass_index] : nullptr;
        if (now - made > 2 || key != made_for)
        {
            static bool centred = false;
            if (!centred)
                m.lat = home.lat, m.lon = home.lon, centred = true;
            made = now, made_for = key;
            past = track(s.orbit, home, now - 45 * 60, now, 20);
            future = track(s.orbit, home, now, now + 95 * 60, 20);
            later.clear();
            if (pass && pass->rise > now + 95 * 60)
                later = track(s.orbit, home, pass->rise - 600, pass->set + 600, 20);
        }
        const State &a = s.state;
        ImU32 col = a.el > 0 ? LOCK : TRACK;
        m.night = now;
        m.shade.radius = acos(6371 / (6371 + a.alt)) / RAD;
        m.shade.lat = floor(a.lat * 4) / 4, m.shade.lon = floor(a.lon * 4) / 4, m.shade.col = col;
        ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
        m.begin("##track", at, room);
        ImDrawList *l = ImGui::GetWindowDrawList();
        for (int d = -150; d <= 180; d += 30)
            m.path(std::vector<map::Place>{{-90, (double)d}, {90, (double)d}}, IM_COL32(255, 255, 255, d ? 22 : 50), 1);
        for (int d = -60; d <= 60; d += 30)
            for (int x = -180; x < 180; x += 90)
                m.path(std::vector<map::Place>{{(double)d, (double)x}, {(double)d, x + 89.99}}, IM_COL32(255, 255, 255, d ? 22 : 50), 1);
        double sun_lat, sun_lon;
        map::sun(now, sun_lat, sun_lon);
        ImVec2 sun = m.at(sun_lat, sun_lon);
        l->AddCircleFilled(sun, 4, IM_COL32(255, 214, 0, 255), 20);
        l->AddCircle(sun, 7, IM_COL32(255, 214, 0, 160), 24, 1.2f);

        Hit hit;
        auto spot = [&](const Point &p) { return m.at(p.lat, p.lon); };
        if (m.hovered())
            for (auto *v : {&future, &past, &later})
                nearest(*v, spot, m.world() / 2, hit);
        bool on_track = hit.d < 22;
        const Sat *peer = nullptr;
        for (auto &x : sats)
            if (&x != &s)
            {
                ImVec2 q = m.at(x.state.lat, x.state.lon);
                l->AddCircleFilled(q, 3, x.state.el > 0 ? LOCK : IM_COL32(200, 200, 210, 200), 16);
                if (!on_track && m.hovered() && ImLengthSqr(ImGui::GetMousePos() - q) < 14 * 14)
                    peer = &x;
            }
        m.path(map::circle(a.lat, a.lon, m.shade.radius), fade(col, .6f), 1.3f);
        m.path(past, IM_COL32(210, 210, 220, 150), 1.3f, 5);
        m.path(future, fade(TRACK, .18f), 5);
        m.path(future, TRACK, 2);
        auto above = [&](const std::vector<Point> &v) {
            std::vector<Point> run;
            for (auto &p : v)
                if (pass && p.t >= pass->rise - 20 && p.t <= pass->set + 20)
                    run.push_back(p);
            m.path(run, LOCK, 2.8f);
        };
        above(future);
        for (size_t i = 45; i + 1 < future.size(); i += 45) // every 15 minutes
            chevron(l, spot(future[i]), spot(future[i + 1]), WHITE);
        if (later.size())
        {
            m.path(later, fade(TRACK, .7f), 1.6f, 6);
            above(later);
            auto &q = *std::min_element(later.begin(), later.end(), [&](auto &x, auto &y) { return fabs(x.t - pass->rise) < fabs(y.t - pass->rise); });
            m.label(spot(q) + ImVec2(2 * UW, 0), ("Pass " + clock_time(pass->rise, "%a %H:%M")).c_str(), LOCK);
        }
        ImVec2 h = m.at(home.lat, home.lon), q = m.at(a.lat, a.lon);
        if (a.el > 0 && fabsf(h.x - q.x) < m.world() / 2)
            m.path(std::vector<map::Place>{{home.lat, home.lon}, {a.lat, a.lon}}, fade(LOCK, .8f), 1.3f, 4);
        for (int i = 0; i < 4; i++)
        {
            ImVec2 d(i == 0 ? 1 : i == 1 ? -1 : 0, i == 2 ? 1 : i == 3 ? -1 : 0);
            l->AddLine(h + d * 3, h + d * 8, WHITE, 1.4f);
        }
        l->AddCircleFilled(h, 2, WHITE, 12);
        m.label(h + ImVec2(1.5f * UW, UH * .6f), home.name.c_str(), IM_COL32(210, 210, 218, 255));
        l->AddCircleFilled(q, 10, fade(col, .28f), 32);
        l->AddCircle(q, 6.5f, col, 28, 1.8f);
        l->AddCircleFilled(q, 2.8f, WHITE, 16);
        m.label(q + ImVec2(2 * UW, -UH), text_of("%s  %.3f MHz", s.spec->name, channel(s).mhz).c_str(), WHITE);
        if (peer)
            m.label(m.at(peer->state.lat, peer->state.lon) + ImVec2(UW, -UH), peer->spec->name, LOCK);
        if (on_track)
        {
            l->AddLine(ImGui::GetMousePos(), hit.at, IM_COL32(255, 255, 255, 110), 1);
            l->AddCircleFilled(hit.at, 4, WHITE, 20);
            double d = hit.v.t - now;
            std::string t = clock_time(hit.v.t, "%H:%M:%S") + (d < 0 ? "  " + span(-d) + " ago" : "  in " + span(d)) + "\n";
            double f = channel(s).mhz, k = shift(f, hit.v.rate);
            t += hit.v.el > 0 ? text_of("In view, %.0f\u00b0 up  %.4f MHz (%+.1f kHz)", hit.v.el, f + k, k * 1000) : "Below the horizon, over " + place_text(hit.v.lat, hit.v.lon);
            ImGui::SetTooltip("%s", t.c_str());
        }
        else if (m.hovered())
        {
            double la, lo;
            m.place(ImGui::GetMousePos(), la, lo);
            m.label(at + ImVec2(UW, room.y - UH), place_text(la, lo).c_str(), WHITE);
        }
        m.end();
    }

    // ------------------------------------------------------------ sky

    void sky(const Sat &s, double now)
    {
        const Pass *pass = !s.fixed && pass_index < (int)s.passes.size() ? &s.passes[pass_index] : nullptr;
        const State &a = s.state;
        ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
        ImDrawList *l = ImGui::GetWindowDrawList();
        std::string head = pass ? "Rises " + clock_time(pass->rise) + text_of("  \u00b7  peaks %.0f\u00b0 at ", pass->max_el) + clock_time(pass->peak) + "  \u00b7  sets " + clock_time(pass->set) : s.fixed ? a.el > 0 ? "Fixed in your sky" : "Never above your horizon" : "No pass climbs high enough in this window";
        text(l, at + ImVec2(UW, 0), IM_COL32(205, 205, 214, 255), head.c_str());
        at.y += UH, room.y = floorf(room.y / UH) * UH - UH;
        ImGui::SetCursorScreenPos(at);
        ImGui::InvisibleButton("##sky", ImMax(room, ImVec2(1, 1)));
        bool hover = ImGui::IsItemHovered();
        float R = std::min(room.x / 2 - 4 * UW, room.y / 2 - UH * 1.2f);
        if (R < 3 * UH)
            return;
        ImVec2 c(roundf((at.x + room.x / 2) / UW) * UW, at.y + room.y / 2);
        deck::mark_graph(l, ImRect(at, at + room));
        l->PushClipRect(at, at + room, true);
        // The dome takes the light of the hour of the pass.
        double sun_lat, sun_lon, t = pass ? pass->peak : now;
        map::sun(t, sun_lat, sun_lon);
        auto home = station::get();
        float height = asin(sin(sun_lat * RAD) * sin(home.lat * RAD) + cos(sun_lat * RAD) * cos(home.lat * RAD) * cos((sun_lon - home.lon) * RAD)) / RAD;
        float light = ImClamp((height + 12) / 18, 0.f, 1.f);
        for (int i = 0; i < 12; i++)
            l->AddCircleFilled(c, R * (1 - i / 12.f), blend(blend(IM_COL32(16, 18, 30, 255), IM_COL32(34, 66, 104, 255), light), blend(IM_COL32(5, 6, 12, 255), IM_COL32(16, 32, 60, 255), light), i / 11.f), 60);
        for (uint32_t i = 0; i < 60 && light < .8f; i++)
        {
            uint32_t h = (i + 1) * 2654435761u, g = (i + 1) * 2246822519u;
            float r = sqrtf((h >> 8) / 16777216.f) * (R - 4), k = (g >> 8) / 16777216.f * 2 * M_PI;
            ImVec2 q = c + ImVec2(cosf(k) * r, sinf(k) * r);
            l->AddRectFilled(q, q + ImVec2(1.2f, 1.2f), IM_COL32(255, 255, 255, (int)((1 - light) * (60 + g % 130))));
        }
        for (int d = 0; d < 360; d += 15)
        {
            ImVec2 v(sinf(d * RAD), -cosf(d * RAD));
            if (d % 45 == 0)
                l->AddLine(c + v * 6, c + v * R, IM_COL32(255, 255, 255, 26), 1);
            l->AddLine(c + v * R, c + v * (R + (d % 90 == 0 ? 6 : d % 30 == 0 ? 4 : 2.5f)), IM_COL32(180, 180, 195, 170), 1.2f);
        }
        l->AddCircle(c, R, IM_COL32(255, 255, 255, 110), 90, 1.4f);
        for (int e : {30, 60})
        {
            l->AddCircle(c, R * (90 - e) / 90, IM_COL32(255, 255, 255, 44), 72, 1);
            float k = R * (90 - e) / 90 * .7071f;
            text(l, ImVec2(roundf((c.x + k) / UW + .6f) * UW, floorf((c.y - k) / UH) * UH), DIM, text_of("%d\u00b0", e).c_str());
        }
        auto word = [&](ImVec2 q, const char *t, ImU32 k) { text(l, ImVec2(roundf((q.x - ImGui::CalcTextSize(t).x / 2) / UW) * UW, roundf((q.y - UH / 2) / UH) * UH), k, t); };
        word(c - ImVec2(0, R + UH * .7f), "N", ORANGE), word(c + ImVec2(R + 2 * UW, 0), "E", DIM), word(c + ImVec2(0, R + UH * .7f), "S", DIM), word(c - ImVec2(R + 2 * UW, 0), "W", DIM);

        auto xy = [&](double az, double el) {
            float r = R * (90 - ImClamp(el, 0., 90.)) / 90;
            return c + ImVec2(r * sin(az * RAD), -r * cos(az * RAD));
        };
        auto spot = [&](const Point &p) { return xy(p.az, p.el); };
        if (pass && pass->sky.size() > 1)
        {
            std::vector<ImVec2> flown, ahead;
            for (auto &p : pass->sky)
                (p.t <= now ? flown : ahead).push_back(spot(p));
            if (flown.size() && ahead.size())
                ahead.insert(ahead.begin(), flown.back());
            for (auto &[v, k] : {std::pair(&flown, LOCK), std::pair(&ahead, TRACK)})
            {
                l->AddPolyline(v->data(), v->size(), fade(k, .2f), 0, 6);
                l->AddPolyline(v->data(), v->size(), k, 0, 2.4f);
            }
            size_t mid = pass->sky.size() / 2;
            chevron(l, spot(pass->sky[mid - 1]), spot(pass->sky[mid]), WHITE);
            for (auto &[p, t, k] : {std::tuple(spot(pass->sky[0]), "Rise", LOCK), std::tuple(spot(pass->sky.back()), "Set", IM_COL32(200, 200, 210, 255))})
            {
                l->AddCircleFilled(p, 4, k, 20);
                ImVec2 d = (p - c) / std::max(sqrtf(ImLengthSqr(p - c)), 1.f);
                float aside = fabsf(d.x) < .25f ? (d.x < 0 ? -3 : 3) * UW : 0; // clear of the N and S
                word(p + ImVec2(d.x * 3.4f * UW + aside, d.y * UH * .9f + (fabsf(d.y) < .2f ? UH : 0)), t, k);
            }
            ImVec2 top = xy(pass->peak_az, pass->max_el);
            l->AddCircle(top, 5.5f, ORANGE, 24, 1.8f);
            text(l, ImVec2(roundf(top.x / UW + 1.3f) * UW, floorf(top.y / UH) * UH), WHITE, text_of("%.0f\u00b0", pass->max_el).c_str());
        }
        if (a.el >= 0)
        {
            ImVec2 q = xy(a.az, a.el);
            l->AddCircleFilled(q, 10, fade(LOCK, .28f), 32);
            l->AddCircle(q, 6.5f, LOCK, 28, 1.8f);
            l->AddCircleFilled(q, 2.6f, WHITE, 16);
            text(l, ImVec2(roundf(q.x / UW + 1.5f) * UW, floorf(q.y / UH - .5f) * UH), WHITE, s.spec->name);
        }
        if (Hit hit; pass && hover)
        {
            nearest(pass->sky, spot, 1e9, hit);
            if (hit.d < 32)
            {
                l->AddLine(ImGui::GetMousePos(), hit.at, IM_COL32(255, 255, 255, 110), 1);
                l->AddCircleFilled(hit.at, 4, WHITE, 20);
                double f = channel(s).mhz, k = shift(f, hit.v.rate), az = hit.v.az - 360 * floor(hit.v.az / 360);
                ImGui::SetTooltip("%s  %s into the pass\nPoint %s %.0f\u00b0, %.0f\u00b0 up  \u00b7  signal %s\n%.4f MHz (%+.2f kHz)", clock_time(hit.v.t, "%H:%M:%S").c_str(), span(hit.v.t - pass->rise).c_str(), cardinal(az), az, hit.v.el, grade(below_overhead(a.alt, hit.v.el)), f + k, k * 1000);
            }
        }
        l->PopClipRect();
    }

    // ------------------------------------------------------------ downlink and passes

    void downlink(const Sat &s, double now)
    {
        const Channel &c = channel(s);
        const State &a = s.state;
        const Pass *next = s.passes.size() ? &s.passes[0] : nullptr;
        bool here = a.el > 0;
        double k = shift(c.mhz, a.rate), f = c.mhz + k;
        ImDrawList *l = ImGui::GetWindowDrawList();
        float w = ImGui::GetContentRegionAvail().x;
        ImGui::TextUnformatted(s.spec->name);
        ImGui::SameLine(0, 2 * UW);
        ImGui::TextDisabled("%s", s.spec->category);
        std::string caption = s.fixed ? here ? "Fixed in your sky, almost no Doppler" : "Below your horizon from this station" : next && now >= next->rise ? "Tune to this now, " + span(next->set - now) + " left" : here ? "Tune to this now, low in the sky" : next ? "Below the horizon, rises in " + span(next->rise - now) : "Below the horizon";
        ImGui::TextColored(ImColor(here ? LOCK : DIM), "%s", caption.c_str());
        gap();
        ImVec2 q = ImGui::GetCursorScreenPos();
        std::string digits = text_of("%.6f", f);
        for (char ch : digits)
        {
            deck::logo_font->RenderChar(l, UH * 2, q, here ? LOCK : WHITE, ch);
            q.x += ch == '.' ? UW : 2 * UW;
        }
        text(l, q + ImVec2(UW, UH), DIM, "MHz");
        ImGui::Dummy(ImVec2(w, 2 * UH));
        gap();
        ImGui::TextColored(ImColor(SKY), "%+.2f kHz", k * 1000);
        ImGui::SetItemTooltip("Doppler shift right now");
        ImGui::SameLine(0, 2 * UW);
        ImGui::TextDisabled("%s", fabs(a.rate) < .01 ? "holding its distance" : text_of("%s at %.2f km/s", a.rate > 0 ? "moving away" : "approaching", fabs(a.rate)).c_str());
        if (here || (next && !s.fixed))
        {
            Signal g = here ? signal_of(c, a.alt, a.el, a.range) : at_peak(s, c, *next);
            std::string t = here ? std::isnan(g.dbm) ? text_of("Signal %s, %.0f dB path loss", g.grade, g.loss) : text_of("Expect %.0f dBm, signal %s", g.dbm, g.grade) : std::isnan(g.dbm) ? text_of("Next pass: %s signal at its peak", g.grade) : text_of("Next pass peaks at %.0f dBm", g.dbm);
            ImGui::TextUnformatted(t.c_str());
            signal_tip(g, here ? a.el : next->max_el, c);
        }
        gap();
        for (size_t i = 0; i < s.spec->channels.size() && s.spec->channels.size() > 1; i++)
        {
            if (i)
                ImGui::SameLine();
            bool on = &s.spec->channels[i] == &c;
            for (int x : {ImGuiCol_Button, ImGuiCol_ButtonHovered, ImGuiCol_ButtonActive})
                if (on)
                    ImGui::PushStyleColor(x, SKY);
            if (ImGui::Button(text_of("%.3f", s.spec->channels[i].mhz).c_str()))
                cfg.channel = i, save();
            if (on)
                ImGui::PopStyleColor(3);
        }
        if (s.spec->channels.size() > 1)
            gap();
        static double copied = -9;
        if (ImGui::Button(ImGui::GetTime() - copied < 1.2 ? "Copied ###copy" : "Copy Hz###copy"))
            ImGui::SetClipboardText(text_of("%.0f", f * 1e6).c_str()), copied = ImGui::GetTime();
        ImGui::SameLine();
        ImGui::BeginDisabled(radio::tracking_planes());
        if (ImGui::Button("Tune the radio"))
            radio::tune(f * 1e6);
        ImGui::EndDisabled();
        ImGui::SetItemTooltip(radio::started() ? "Sets the radio on the Receive page to this frequency" : "Sets the frequency; start the radio on the Receive page");
        gap();
        auto fact = [&](const char *name, const std::string &v) {
            ImGui::TextDisabled("%s", name);
            ImGui::SameLine(14 * UW);
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(v.c_str());
            ImGui::PopTextWrapPos();
        };
        fact("Service", c.service);
        fact("Mode", c.modulation);
        fact("Bandwidth", c.bandwidth);
        fact("Polarization", c.polarization);
        fact("Where", text_of("%s %d\u00b0, %.0f\u00b0 up, %.0f km away", cardinal(a.az), (int)lround(a.az) % 360, a.el, a.range));
        fact("Height", text_of("%.0f km, %.2f km/s, %s", a.alt, a.speed, a.sunlit ? "in sunlight" : "in Earth's shadow"));
        fact("Orbit data", age((now - s.orbit.epoch) / 86400));
        fact("Notes", c.notes);
    }

    void pass_list(const Sat &s, double now)
    {
        if (s.fixed)
            return ImGui::TextDisabled("Geostationary: it stays put in your sky, so it has no passes.");
        if (s.passes.empty())
            return ImGui::TextDisabled("No passes high enough in the time ahead.");
        const Channel &c = channel(s);
        float w = ImGui::GetContentRegionAvail().x;
        static const char *names[] = {"Rises", "Peak", "Path", "Length", "Signal", ""};
        static const int wide[] = {16, 6, 17, 8, 9, 20};
        bool show[6] = {};
        int used = 0;
        for (int k : {0, 1, 4, 5, 3, 2})
            if ((used + wide[k]) * UW <= w)
                show[k] = true, used += wide[k];
        float x[6] = {}, at = UW;
        for (int k = 0; k < 6; k++)
            if (show[k])
                x[k] = at, at += wide[k] * UW;
        ImDrawList *l = ImGui::GetWindowDrawList();
        ImVec2 o = ImGui::GetCursorScreenPos();
        for (int k = 0; k < 6; k++)
            if (show[k])
                text(l, o + ImVec2(x[k], 0), DIM, names[k]);
        ImGui::Dummy(ImVec2(w, 2 * UH));
        ImGui::BeginChild("##passes");
        l = ImGui::GetWindowDrawList();
        w = ImGui::GetContentRegionAvail().x;
        ImGuiListClipper clip;
        clip.Begin(s.passes.size(), 2 * UH);
        while (clip.Step())
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++)
            {
                auto &p = s.passes[i];
                bool live = p.rise <= now;
                ImVec2 q = ImGui::GetCursorScreenPos();
                ImGui::PushID(i);
                if (ImGui::InvisibleButton("##pass", ImVec2(w, UH)))
                    pass_index = i;
                ImGui::PopID();
                Signal g = at_peak(s, c, p);
                signal_tip(g, p.max_el, c);
                if (i == pass_index || ImGui::IsItemHovered() || ImGui::IsItemFocused())
                    l->AddRectFilled(q, q + ImVec2(w, UH), i == pass_index ? IM_COL32(12, 48, 70, 255) : IM_COL32(36, 36, 42, 255));
                auto cell = [&](int k, const std::string &v, ImU32 col) {
                    if (show[k])
                        text(l, q + ImVec2(x[k], 0), col, v.c_str());
                };
                cell(0, day_time(p.rise, now), WHITE);
                cell(1, text_of("%.0f\u00b0", p.max_el), p.max_el >= 45 ? LIME : IM_COL32(210, 210, 218, 255));
                cell(2, std::string(cardinal(p.rise_az)) + " \u2192 " + cardinal(p.peak_az) + " \u2192 " + cardinal(p.set_az), DIM);
                cell(3, text_of("%.0f min", (p.set - p.rise) / 60), DIM);
                cell(4, signal_text(g), !strcmp(g.grade, "Strong") ? LIME : !strcmp(g.grade, "Weak") ? ORANGE : IM_COL32(210, 210, 218, 255));
                cell(5, live ? "Live, " + span(p.set - now) + " left" : "in " + span(p.rise - now), live ? LOCK : DIM);
                gap();
            }
        clip.End();
        ImGui::EndChild();
    }

    const char *const PANELS[] = {"Ground track", "Your sky", "Downlink", "Upcoming passes"};

    void panel(int id, ImVec2 p, ImVec2 s, const Sat &sat, const Station &home, double now)
    {
        static const ImU32 col[] = {SKY, VIOLET, LIME, PINK};
        begin_card(PANELS[id], PANELS[id], p, s, col[id], nullptr, id == 0 ? 0 : 1);
        switch (id)
        {
        case 0: ground_track(sat, home, now); break;
        case 1: sky(sat, now); break;
        case 2: downlink(sat, now); break;
        case 3: pass_list(sat, now); break;
        }
        end_card();
    }
}

namespace station
{
    static bool want = false;
    void open_dialog() { want = true; }

    void dialog()
    {
        static Station edit;
        static Settings more;
        if (want)
        {
            want = false;
            load();
            edit = get();
            more = cfg;
            ImGui::OpenPopup("##station");
        }
        ImVec2 s = ImGui::GetIO().DisplaySize, z = ImMin(ImVec2(62 * UW, 23 * UH), s), p(floorf((s.x - z.x) / 2 / UW) * UW, floorf((s.y - z.y) / 2 / UH) * UH);
        ImGui::SetNextWindowPos(p);
        ImGui::SetNextWindowSize(z);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        bool shown = ImGui::BeginPopupModal("##station", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        ImGui::PopStyleVar();
        if (!shown)
            return;
        begin_card("##stationcard", "Station", p, z, SKY, "stays on this computer", 2);
        gap();
        {
            Roomy r;
            auto field = [](const char *name, const char *id, double &v, const char *f, double lo, double hi) {
                label(name, 26);
                ImGui::InputDouble(id, &v, 0, 0, f);
                v = ImClamp(v, lo, hi);
            };
            label("Name", 26);
            ImGui::InputText("##name", &edit.name);
            field("Latitude (\u00b0, south is -)", "##lat", edit.lat, "%.4f", -90, 90);
            field("Longitude (\u00b0, west is -)", "##lon", edit.lon, "%.4f", -180, 180);
            field("Altitude (m)", "##alt", edit.alt, "%.0f", -500, 9000);
            field("Lowest peak to list (\u00b0)", "##minel", more.min_el, "%.0f", 0, 89);
            field("Look ahead (hours)", "##hours", more.hours, "%.0f", 1, 240);
            field("VHF/UHF antenna (dBi)", "##gain1", more.gain_low, "%.1f", -10, 60);
            field("L-band antenna (dBi)", "##gain2", more.gain_high, "%.1f", -10, 60);
        }
        gap();
        float w = floorf((ImGui::GetContentRegionAvail().x / UW - 2) / 2) * UW;
        bool ok = chunky("Save", w, LIME);
        ImGui::SameLine(w + 2 * UW);
        bool no = chunky("Cancel", w, ORANGE) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        end_card();
        if (ok)
        {
            cfg.min_el = more.min_el, cfg.hours = more.hours, cfg.gain_low = more.gain_low, cfg.gain_high = more.gain_high;
            set(edit);
        }
        if (ok || no)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    Station get()
    {
        load();
        Station s;
        s.name = cfg.name;
        try
        {
            auto &g = satdump::config::main_cfg["satdump_general"];
            s.lat = g["qth_lat"]["value"], s.lon = g["qth_lon"]["value"], s.alt = g["qth_alt"]["value"];
        }
        catch (std::exception &)
        {
        }
        return s;
    }
    void set(const Station &s)
    {
        auto &g = satdump::config::main_cfg["satdump_general"];
        g["qth_lat"]["value"] = s.lat, g["qth_lon"]["value"] = s.lon, g["qth_alt"]["value"] = s.alt;
        cfg.name = s.name.empty() ? "My station" : s.name;
        save();
        moved(s);
    }
}

namespace sattrack
{
    void draw(ImVec2 p, ImVec2 s)
    {
        load();
        double now = floor(wall()); // one step a second, or the pictures would be sent again for every frame
        auto home = station::get();
        if (home.known())
            refresh(home, now);
        else
            sats.clear();
        float left = ImClamp(floorf(s.x * .22f / UW), 42.f, 50.f) * UW;
        sidebar(p, ImVec2(left, s.y), now);
        p.x += left, s.x -= left;
        Sat *sat = chosen();
        if (!sat || !home.known())
        {
            begin_card("##empty", nullptr, p, s, SKY, nullptr, 0);
            art_satellite(ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail(), home.known() ? "Working out the passes" : "Where are you?", home.known() ? "" : "Press Station and enter your latitude and longitude");
            end_card();
            return;
        }
        pass_index = ImClamp(pass_index, 0, std::max(0, (int)sat->passes.size() - 1));
        if (s.x < 100 * UW || s.y < 30 * UH) // room for one panel at a time
        {
            static int one = 0;
            ImGui::SetCursorScreenPos(p + ImVec2(UW, 0));
            ImGui::BeginChild("##paneltabs", ImVec2(s.x - 2 * UW, 2 * UH));
            tabs("##panels", PANELS, 4, one, SKY);
            ImGui::EndChild();
            return panel(one, p + ImVec2(0, 2 * UH), s - ImVec2(0, 2 * UH), *sat, home, now);
        }
        float w = floorf(s.x * .56f / UW) * UW, h = floorf(s.y / 2 / UH) * UH;
        ImRect box[4] = {{p, p + ImVec2(w, h)}, {p + ImVec2(w, 0), p + ImVec2(s.x, h)}, {p + ImVec2(0, h), p + ImVec2(w, s.y)}, {p + ImVec2(w, h), p + s}};
        // Drag a title onto another panel to swap the two.
        static int held = -1;
        for (int i = 0; i < 4; i++)
        {
            panel(cfg.panels[i], box[i].Min, box[i].GetSize(), *sat, home, now);
            ImGui::SetCursorScreenPos(box[i].Min);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##title", ImVec2(box[i].GetWidth(), UH));
            ImGui::PopID();
            if (ImGui::IsItemActivated())
                held = i;
            if (ImGui::IsItemHovered() && held < 0)
                text(ImGui::GetWindowDrawList(), box[i].Min + ImVec2(box[i].GetWidth() - 18 * UW, 0), DIM, " drag to swap ");
        }
        if (held >= 0)
            for (int i = 0; i < 4; i++)
                if (i != held && box[i].Contains(ImGui::GetMousePos()))
                {
                    ImGui::GetForegroundDrawList()->AddText(style::baseFont, UH, box[i].Min + ImVec2(3 * UW, UH), LIME, (std::string(" Swap with ") + PANELS[cfg.panels[held]] + " ").c_str());
                    if (!ImGui::IsMouseDown(0))
                        std::swap(cfg.panels[i], cfg.panels[held]), save(), held = -1;
                    break;
                }
        if (!ImGui::IsMouseDown(0))
            held = -1;
    }
}
