#include "map.h"
#include "common/image/io.h"
#include "common/map/shapefile.h"
#include "imgui/imgui_image.h"
#include "init.h"
#include "logger.h"
#include "nlohmann/json.hpp"
#include "resources.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <curl/curl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

using namespace kit;

namespace
{
    constexpr double RAD = M_PI / 180;
    constexpr uint32_t SEA = 0x5e4a26, LAND = 0x2a2422; // close to the street map's
    using Pixels = std::vector<uint32_t>;
    std::mutex mtx;
    std::atomic<uint64_t> version{1}; // goes up whenever there is more map to draw

    uint32_t rgb(float r, float g, float b) { return (uint32_t)ImClamp(r, 0.f, 255.f) | (uint32_t)ImClamp(g, 0.f, 255.f) << 8 | (uint32_t)ImClamp(b, 0.f, 255.f) << 16; }
    uint32_t mix(uint32_t a, uint32_t b, uint32_t t) // t: 0..256
    {
        uint32_t rb = ((a & 0xff00ff) * (256 - t) + (b & 0xff00ff) * t) >> 8 & 0xff00ff, g = ((a & 0xff00) * (256 - t) + (b & 0xff00) * t) >> 8 & 0xff00;
        return rb | g;
    }

    // ------------------------------------------------------------ street tiles

    struct Tile
    {
        std::shared_ptr<Pixels> px;
        double used = 0, retry = 0;
        bool asked = false;
    };
    using Key = std::tuple<int, int, int>; // zoom, x, y
    std::map<Key, Tile> tiles;
    std::vector<Key> wanted; // newest last, fetched first
    std::condition_variable ask;
    std::atomic<bool> failing{false};

    size_t receive(char *d, size_t s, size_t n, void *to)
    {
        ((std::string *)to)->append(d, s * n);
        return s * n;
    }

    bool download(CURL *c, const std::string &url, std::string &to)
    {
        curl_easy_setopt(c, CURLOPT_URL, url.c_str());
        curl_easy_setopt(c, CURLOPT_USERAGENT, "passband");
        curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
        curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, receive);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &to);
        return curl_easy_perform(c) == CURLE_OK;
    }

    std::shared_ptr<Pixels> decode(std::string &png)
    {
        image::Image img;
        image::load_img(img, (uint8_t *)png.data(), png.size());
        if (img.width() != 256 || img.height() != 256)
            return nullptr;
        img = img.to8bits();
        img.to_rgb();
        auto px = std::make_shared<Pixels>(65536);
        for (int i = 0; i < 65536; i++)
        {
            float r = img.get(i), g = img.get(i + 65536), b = img.get(i + 131072);
            // Light becomes dark while hues stay. Water keeps its blue; the pale greens and browns of land would turn to mud, so they go grey.
            float y = r * .3f + g * .59f + b * .11f, keep = b > r + 12 ? 1 : std::max({r, g, b}) - std::min({r, g, b}) > 90 ? .75f : .12f;
            auto dark = [&](float v) { return (255 - y + (v - y) * keep) * .84f; };
            (*px)[i] = rgb(17 + dark(r), 18 + dark(g), 25 + dark(b));
        }
        return px;
    }

    void fetch_tiles()
    {
        CURL *c = curl_easy_init();
        while (true)
        {
            Key k;
            {
                std::unique_lock<std::mutex> l(mtx);
                ask.wait(l, [] { return !wanted.empty(); });
                k = wanted.back();
                wanted.pop_back();
            }
            auto [z, x, y] = k;
            std::string name = std::to_string(z) + "/" + std::to_string(x) + "/" + std::to_string(y) + ".png", path = satdump::user_path + "/osm_tiles/" + name, data;
            std::error_code ec;
            auto written = std::filesystem::last_write_time(path, ec);
            bool saved = !ec, old = saved && std::filesystem::file_time_type::clock::now() - written > std::chrono::hours(24 * 30);
            if (!saved || old)
            {
                bool ok = c && download(c, "https://tile.openstreetmap.org/" + name, data);
                if (ok)
                {
                    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
                    std::ofstream(path, std::ios::binary) << data;
                }
                else
                    data.clear();
                failing = !ok;
            }
            if (data.empty() && saved)
            {
                std::ifstream f(path, std::ios::binary);
                data.assign(std::istreambuf_iterator<char>(f), {});
            }
            std::shared_ptr<Pixels> px;
            if (data.size())
                try
                {
                    px = decode(data);
                }
                catch (std::exception &)
                {
                }
            if (!px && data.size())
                std::filesystem::remove(path, ec); // damaged
            std::lock_guard<std::mutex> g(mtx);
            Tile &t = tiles[k];
            t.px = px;
            t.asked = false;
            t.retry = ImGui::GetTime() + 30;
            version++;
        }
    }

    // The tile, or null after asking for it. Call with the lock held.
    std::shared_ptr<Pixels> tile(int z, int x, int y, bool fetch)
    {
        auto it = tiles.find({z, x, y});
        if (it == tiles.end() && !fetch)
            return nullptr;
        double now = ImGui::GetTime();
        Tile &t = it == tiles.end() ? tiles[{z, x, y}] : it->second;
        t.used = now;
        if (!t.px && !t.asked && now >= t.retry && fetch)
        {
            static bool started = false;
            if (!started)
            {
                started = true;
                curl_global_init(CURL_GLOBAL_ALL);
                for (int i = 0; i < 2; i++) // as many as the map service allows
                    std::thread(fetch_tiles).detach();
            }
            t.asked = true;
            wanted.push_back({z, x, y});
            ask.notify_one();
        }
        return t.px;
    }

    // ------------------------------------------------------------ photos and lines

    struct Photo
    {
        int w = 0, h = 0;
        Pixels px;
        uint32_t at(float x, float y) const // 0..1
        {
            x = (x - floorf(x)) * w - .5f, y = ImClamp(y * h - .5f, 0.f, h - 1.f);
            if (x < 0)
                x += w;
            int i = x, j = y, i2 = (i + 1) % w, j2 = std::min(j + 1, h - 1);
            uint32_t u = (x - i) * 256, v = (y - j) * 256;
            return mix(mix(px[(size_t)j * w + i], px[(size_t)j * w + i2], u), mix(px[(size_t)j2 * w + i], px[(size_t)j2 * w + i2], u), v);
        }
    };
    struct Line
    {
        float x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        bool border;
        std::vector<ImVec2> pts; // longitude, latitude
    };
    struct City
    {
        std::string name;
        float lat, lon;
        int rank;
    };
    std::shared_ptr<const Photo> day, dark;
    std::shared_ptr<const std::vector<Line>> lines;
    std::shared_ptr<const std::vector<City>> cities;

    std::shared_ptr<Photo> load_photo(const char *file)
    {
        image::Image img;
        image::load_jpeg(img, resources::getResourcePath(std::string("maps/") + file));
        auto p = std::make_shared<Photo>();
        int f = std::max<int>(1, img.width() / 2000);
        size_t W = img.width(), n = W * img.height();
        int ch = img.channels();
        p->w = W / f, p->h = img.height() / f;
        p->px.resize((size_t)p->w * p->h);
        for (int y = 0; y < p->h; y++)
            for (int x = 0; x < p->w; x++)
            {
                size_t i = (size_t)y * f * W + x * f;
                p->px[(size_t)y * p->w + x] = rgb(img.get(i), img.get(i + (ch > 1 ? n : 0)), img.get(i + (ch > 2 ? 2 * n : 0)));
            }
        return p;
    }

    void load_world()
    {
        static std::atomic<bool> begun{false};
        if (begun.exchange(true))
            return;
        std::thread([] {
            auto publish = [](auto &to, auto from) {
                std::lock_guard<std::mutex> g(mtx);
                to = from;
                version++;
            };
            try
            {
                publish(day, load_photo("nasa.jpg"));
                publish(dark, load_photo("nasa_night.jpg"));
                auto l = std::make_shared<std::vector<Line>>();
                for (const char *file : {"ne_10m_admin_0_countries.shp", "ne_10m_coastline.shp"})
                {
                    std::ifstream f(resources::getResourcePath(std::string("maps/") + file), std::ios::binary);
                    shapefile::Shapefile s(f);
                    auto add = [&](std::vector<std::vector<shapefile::point_t>> &parts, bool border) {
                        for (auto &part : parts)
                        {
                            Line n;
                            n.border = border;
                            for (auto &q : part)
                            {
                                n.pts.push_back(ImVec2(q.x, q.y));
                                n.x0 = std::min<float>(n.x0, q.x), n.x1 = std::max<float>(n.x1, q.x);
                                n.y0 = std::min<float>(n.y0, q.y), n.y1 = std::max<float>(n.y1, q.y);
                            }
                            l->push_back(std::move(n));
                        }
                    };
                    for (auto &r : s.polygon_records)
                        add(r.parts_points, true);
                    for (auto &r : s.polyline_records)
                        add(r.parts_points, false);
                }
                publish(lines, l);
                std::ifstream f(resources::getResourcePath("maps/ne_10m_populated_places_simple.json"));
                auto c = std::make_shared<std::vector<City>>();
                for (auto &x : nlohmann::json::parse(f)["features"])
                {
                    auto &q = x["properties"];
                    c->push_back({q["nameascii"], q["latitude"], q["longitude"], q["scalerank"]});
                }
                std::stable_sort(c->begin(), c->end(), [](auto &a, auto &b) { return a.rank < b.rank; });
                publish(cities, c);
            }
            catch (std::exception &e)
            {
                logger->error("Could not load the map: %s", e.what());
            }
        }).detach();
    }

    struct Canvas
    {
        int w, h;
        Pixels px;
        void dot(int x, int y, uint32_t col, float a)
        {
            if (x >= 0 && y >= 0 && x < w && y < h && a > 0)
            {
                uint32_t &d = px[(size_t)y * w + x];
                d = 0xff000000 | mix(d, col, a * 256);
            }
        }
        void line(ImVec2 a, ImVec2 b, uint32_t col, float alpha)
        {
            bool steep = fabsf(b.y - a.y) > fabsf(b.x - a.x);
            if (steep)
                std::swap(a.x, a.y), std::swap(b.x, b.y);
            if (a.x > b.x)
                std::swap(a, b);
            float g = (b.y - a.y) / std::max(b.x - a.x, 1e-6f);
            int most = steep ? h : w;
            for (int x = std::max(0, (int)ceilf(a.x)); x <= b.x && x < most; x++)
            {
                float y = a.y + (x - a.x) * g, f = y - floorf(y);
                int j = floorf(y);
                if (steep)
                    dot(j, x, col, (1 - f) * alpha), dot(j + 1, x, col, f * alpha);
                else
                    dot(x, j, col, (1 - f) * alpha), dot(x, j + 1, col, f * alpha);
            }
        }
    };
}

namespace map
{
    bool offline() { return failing; }

    std::vector<Place> circle(double lat, double lon, double degrees)
    {
        std::vector<Place> r;
        double a = lat * RAD, d = degrees * RAD;
        for (int i = 0; i <= 120; i++)
        {
            double b = i * M_PI / 60, y = asin(ImClamp(sin(a) * cos(d) + cos(a) * sin(d) * cos(b), -1., 1.));
            r.push_back({y / RAD, remainder(lon + atan2(sin(b) * sin(d) * cos(a), cos(d) - sin(a) * sin(y)) / RAD, 360)});
        }
        return r;
    }

    void sun(double t, double &lat, double &lon)
    {
        double d = t / 86400 - 10957.5, g = (357.529 + .98560028 * d) * RAD, q = 280.459 + .98564736 * d;
        double L = (q + 1.915 * sin(g) + .020 * sin(2 * g)) * RAD, e = (23.439 - .00000036 * d) * RAD;
        lat = asin(sin(e) * sin(L)) / RAD;
        lon = remainder(atan2(cos(e) * sin(L), cos(L)) / RAD - (280.46061837 + 360.98564736629 * d), 360);
    }
}

double MapView::row(double la) const
{
    if (flat)
        return (90 - la) / 180;
    double s = sin(ImClamp(la, -85.0511, 85.0511) * RAD);
    return .5 - log((1 + s) / (1 - s)) / (4 * M_PI);
}
double MapView::lat_of(double r) const { return flat ? 90 - r * 180 : atan(sinh(M_PI * (1 - 2 * r))) / RAD; }

ImVec2 MapView::at(double la, double lo) const
{
    return pos + ImVec2(size.x / 2 + remainder(lo - lon, 360) / 360 * world(), size.y / 2 + (row(la) - row(lat)) * tall());
}
void MapView::place(ImVec2 p, double &la, double &lo) const
{
    la = lat_of(ImClamp(row(lat) + (p.y - pos.y - size.y / 2) / tall(), 0., 1.));
    lo = remainder(lon + (p.x - pos.x - size.x / 2) / world() * 360, 360);
}

void MapView::segment(ImVec2 a, ImVec2 b, ImU32 col, float width, float dash, float &walked) const
{
    if (fabsf(a.x - b.x) > world() / 2)
        return;
    ImDrawList *l = ImGui::GetWindowDrawList();
    ImRect box(pos, pos + size);
    box.Expand(8);
    if (!box.Overlaps(ImRect(ImMin(a, b), ImMax(a, b))))
        return;
    if (!dash)
        return l->AddLine(a, b, col, width);
    float len = sqrtf(ImLengthSqr(b - a));
    for (float d = 0; d < len;)
    {
        float in = fmodf(walked + d, dash * 2), step = std::min((in < dash ? dash : dash * 2) - in + .01f, len - d);
        if (in < dash)
            l->AddLine(a + (b - a) * (d / len), a + (b - a) * ((d + step) / len), col, width);
        d += step;
    }
    walked += len;
}

void MapView::label(ImVec2 p, const char *s, ImU32 col)
{
    float w = ImGui::CalcTextSize(s).x;
    p = ImVec2(roundf(p.x / UW) * UW, floorf(p.y / UH) * UH);
    p.x = p.x + w > pos.x + size.x ? p.x - w - 3 * UW : p.x;
    float y = p.y;
    for (int step : {0, 1, -1, 2, -2})
    {
        p.y = y + step * UH;
        ImRect r(p - ImVec2(UW, 0), p + ImVec2(w + UW, UH - 1));
        if (std::none_of(labels.begin(), labels.end(), [&](ImRect &o) { return o.Overlaps(r); }))
            break;
        if (step == -2)
            p.y = y; // no room anywhere
    }
    if (p.x < pos.x || p.y < pos.y || p.y + UH > pos.y + size.y + 1)
        return;
    labels.push_back(ImRect(p, p + ImVec2(w, UH - 1)));
    ImDrawList *l = ImGui::GetWindowDrawList();
    l->AddRectFilled(p - ImVec2(UW / 2, 0), p + ImVec2(w + UW / 2, UH), IM_COL32(9, 9, 11, 150));
    text(l, p, col, s);
}

void MapView::paint(int w, int h, float sx, float sy)
{
    Canvas c{w, h, Pixels((size_t)w * h, 0xff1a1512)};
    std::shared_ptr<const Photo> day, dark;
    std::shared_ptr<const std::vector<Line>> lines;
    std::shared_ptr<const std::vector<City>> cities;
    double W = world() * sx, H = tall() * sy, left = (lon + 180) / 360 * W - w / 2., top = row(lat) * H - h / 2.; // in pixels
    std::vector<float> lats(h);
    for (int y = 0; y < h; y++)
        lats[y] = lat_of(ImClamp((top + y + .5) / H, 0., 1.));

    // The zoom level whose tiles come closest to their own size.
    int z = ImClamp((int)floor(log2(W / 256) + .15), 0, 18), n = 1 << z;
    double size = W / n, size_y = H / n;
    int tx0 = floor(left / size), tx1 = floor((left + w) / size), ty0 = std::max(0., floor(top / size_y)), ty1 = std::min<double>(n - 1, floor((top + h) / size_y));
    std::vector<std::shared_ptr<Pixels>> have((tx1 - tx0 + 1) * std::max(0, ty1 - ty0 + 1));
    std::vector<ImVec4> part(have.size()); // which piece of that tile: offset and scale
    {
        std::lock_guard<std::mutex> g(mtx);
        day = ::day, dark = ::dark, lines = ::lines, cities = ::cities;
        if (style == STREET)
        {
            wanted.erase(std::remove_if(wanted.begin(), wanted.end(), [&](Key &k) { tiles[k].asked = false; return true; }), wanted.end()); // no longer on screen
            for (int ty = ty0; ty <= ty1; ty++)
                for (int tx = tx0; tx <= tx1; tx++)
                {
                    int x = (tx % n + n) % n, i = (ty - ty0) * (tx1 - tx0 + 1) + tx - tx0;
                    have[i] = tile(z, x, ty, true);
                    part[i] = ImVec4(0, 0, 1, 1);
                    for (int up = 1; !have[i] && up <= std::min(z, 5); up++) // meanwhile, a piece of a coarser one
                        if ((have[i] = tile(z - up, x >> up, ty >> up, false)))
                            part[i] = ImVec4((x & ((1 << up) - 1)) / float(1 << up), (ty & ((1 << up) - 1)) / float(1 << up), 1.f / (1 << up), 1.f / (1 << up));
                }
            if (tiles.size() > 160)
            {
                std::vector<double> age;
                for (auto &t : tiles)
                    age.push_back(t.second.used);
                std::nth_element(age.begin(), age.begin() + 60, age.end());
                double limit = age[60];
                for (auto i = tiles.begin(); i != tiles.end();)
                    i = i->second.used < limit && !i->second.asked ? tiles.erase(i) : std::next(i);
            }
        }
    }

    double slat = 0, slon = 0;
    if (night)
        map::sun(night, slat, slon);
    bool shaded = shade.radius > 0;
    float cos_r = cos(shade.radius * RAD);
    uint32_t tint = shade.col & 0xffffff;
    std::vector<float> to_sun(w), to_shade(w);
    for (int x = 0; x < w; x++)
    {
        double lo = (left + x + .5) / W * 360 - 180;
        to_sun[x] = cos((lo - slon) * RAD);
        to_shade[x] = shaded ? cos((lo - shade.lon) * RAD) : 0;
    }
#pragma omp parallel for num_threads(4)
    for (int y = 0; y < h; y++)
    {
        uint32_t *out = &c.px[(size_t)y * w];
        double r = (top + y + .5) / H;
        if (r < 0 || r > 1)
            continue;
        float sl = sinf(lats[y] * RAD), cl = cosf(lats[y] * RAD), v = (90 - lats[y]) / 180;
        float s0 = sl * sin(slat * RAD), s1 = cl * cos(slat * RAD), c0 = sl * sin(shade.lat * RAD), c1 = cl * cos(shade.lat * RAD);
        for (int x = 0; x < w; x++)
        {
            uint32_t col = 0x1a1512;
            const Pixels *t = nullptr;
            int i = 0;
            if (style == STREET)
            {
                int tx = floor((left + x + .5) / size), ty = ImClamp((int)floor((top + y + .5) / size_y), ty0, ty1);
                i = (ty - ty0) * (tx1 - tx0 + 1) + ImClamp(tx, tx0, tx1) - tx0;
                t = have[i].get();
                if (t)
                {
                    float fx = (part[i].x + ((left + x + .5) / size - tx) * part[i].z) * 256 - .5f, fy = (part[i].y + ((top + y + .5) / size_y - ty) * part[i].w) * 256 - .5f;
                    fx = ImClamp(fx, 0.f, 255.f), fy = ImClamp(fy, 0.f, 255.f);
                    int a = fx, b = fy, a2 = std::min(a + 1, 255), b2 = std::min(b + 1, 255);
                    uint32_t u = (fx - a) * 256, q = (fy - b) * 256;
                    col = mix(mix((*t)[b * 256 + a], (*t)[b * 256 + a2], u), mix((*t)[b2 * 256 + a], (*t)[b2 * 256 + a2], u), q);
                }
            }
            if (!t && !flat)
                col = SEA;
            else if (!t && day)
            {
                float u = (left + x + .5) / W;
                col = mix(0, day->at(u, v), 225);
                if (night && dark)
                {
                    float up = s0 + s1 * to_sun[x], k = ImClamp((.10f - up) / .24f, 0.f, 1.f);
                    k = k * k * (3 - 2 * k);
                    if (k > 0)
                    {
                        uint32_t lit = dark->at(u, v), dim = mix(0, col, 70);
                        uint32_t glow = rgb(std::max(dim & 255, lit & 255), std::max(dim >> 8 & 255, lit >> 8 & 255), std::max(dim >> 16 & 255, lit >> 16 & 255));
                        col = mix(col, glow, k * 256);
                    }
                }
            }
            if (shaded && c0 + c1 * to_shade[x] >= cos_r)
                col = mix(col, tint, 44);
            out[x] = 0xff000000 | col;
        }
    }

    if (style == PHOTO && !flat && lines)
    {
        // Fill the countries: along each row of pixels, land begins and ends wherever a border is crossed.
#pragma omp parallel for num_threads(4) schedule(dynamic, 16)
        for (int y = 0; y < h; y++)
        {
            std::vector<float> cuts;
            for (auto &l : *lines)
            {
                if (!l.border || lats[y] < l.y0 || lats[y] > l.y1)
                    continue;
                for (size_t i = 0; i < l.pts.size(); i++)
                {
                    ImVec2 a = l.pts[i ? i - 1 : l.pts.size() - 1], b = l.pts[i]; // some outlines are left open
                    if ((a.y > lats[y]) != (b.y > lats[y]))
                        cuts.push_back(a.x + (lats[y] - a.y) / (b.y - a.y) * (b.x - a.x));
                }
            }
            std::sort(cuts.begin(), cuts.end());
            for (int turn = -1; turn <= 1; turn++)
                for (size_t i = 0; i + 1 < cuts.size(); i += 2)
                {
                    int x0 = std::max(0., round((cuts[i] + turn * 360 + 180) / 360 * W - left)), x1 = std::min<double>(w, round((cuts[i + 1] + turn * 360 + 180) / 360 * W - left));
                    if (x1 > x0)
                        std::fill(&c.px[(size_t)y * w + x0], &c.px[(size_t)y * w] + x1, 0xff000000 | LAND);
                }
        }
    }
    if (style == PHOTO && lines)
    {
        // Every coastline of the world, drawn no finer than the screen can show.
        double west = left / W * 360 - 180, east = (left + w) / W * 360 - 180, north = lats[0], south = lats[h - 1];
        for (int turn = -1; turn <= 1; turn++)
            for (auto &l : *lines)
            {
                if (l.x1 + turn * 360 < west || l.x0 + turn * 360 > east || l.y1 < south || l.y0 > north)
                    continue;
                ImVec2 last;
                for (size_t i = 0; i < l.pts.size(); i++)
                {
                    ImVec2 p((l.pts[i].x + turn * 360 + 180) / 360 * W - left, row(l.pts[i].y) * H - top);
                    if (i && ImLengthSqr(p - last) < 1.5f && i + 1 < l.pts.size())
                        continue;
                    bool seen = (p.x > -9 || last.x > -9) && (p.y > -9 || last.y > -9) && (p.x < w + 9 || last.x < w + 9) && (p.y < h + 9 || last.y < h + 9);
                    if (i && seen && !(l.pts[i].y < -89.9f))
                        c.line(last, p, l.border ? 0x9a8f8a : 0xffe0b0, l.border ? .35f : flat && zoom < 3 ? .4f : .8f);
                    last = p;
                }
            }
    }
    if (!texture)
        texture = makeImageTexture();
    updateImageTexture(texture, c.px.data(), w, h);
}

bool MapView::begin(const char *id, ImVec2 p, ImVec2 s)
{
    s.x = floorf(s.x / UW) * UW, s.y = floorf(s.y / UH) * UH;
    pos = p, size = s;
    labels.clear();
    if (style == PHOTO || !flat)
        load_world();
    ImGui::SetCursorScreenPos(p);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton(id, ImMax(s, ImVec2(UW, UH)));
    ImGuiIO &io = ImGui::GetIO();
    hover = ImGui::IsItemHovered();
    bool click = false;
    moved = false;
    if (ImGui::IsItemActivated())
        dragged = 0;
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(0))
    {
        dragged += fabsf(io.MouseDelta.x) + fabsf(io.MouseDelta.y);
        if (dragged > UW)
        {
            moved = true;
            lon -= io.MouseDelta.x / world() * 360;
            lat = lat_of(ImClamp(row(lat) - io.MouseDelta.y / tall(), 0., 1.));
        }
    }
    if (ImGui::IsItemDeactivated() && dragged <= UW)
        click = true;
    if (hover)
    {
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetItemID());
        if (io.MouseWheel)
        {
            double la, lo, la2, lo2;
            place(io.MousePos, la, lo);
            zoom += io.MouseWheel * .5;
            zoom = ImClamp(zoom, 0., 18.);
            place(io.MousePos, la2, lo2);
            lon += remainder(lo - lo2, 360);
            lat = lat_of(ImClamp(row(lat) + row(la) - row(la2), 0., 1.));
        }
    }
    // The world always covers the panel.
    zoom = ImClamp(zoom, std::max<double>(log2(s.x / 256), log2(s.y / 256) + flat), 18.);
    double half = s.y / 2 / tall();
    lat = lat_of(ImClamp(row(lat), half, 1 - half));
    lon = remainder(lon, 360);

    bool px = term::kitty;
    float sx = px ? term::cell_w / UW : 1 / UW, sy = px ? term::cell_h / UH : 2 / UH;
    int w = roundf(s.x * sx), h = roundf(s.y * sy);
    auto h64 = [](uint64_t a, double v) { uint64_t b; memcpy(&b, &v, 8); a = (a ^ b) * 0x9E3779B97F4A7C15ull; return a ^ a >> 31; };
    uint64_t view = 7;
    for (double v : {lat, lon, zoom, (double)w, (double)h, (double)style, night ? floor(night / 30) : 0, shade.radius, shade.lat, shade.lon, (double)shade.col})
        view = h64(view, v);
    uint64_t full = h64(view, version.load());
    static std::map<MapView *, uint64_t> last_view;
    double now = ImGui::GetTime();
    // Moving redraws at once. New tiles are gathered for a moment, and failed ones are asked for again now and then.
    if (w > 0 && h > 0 && (last_view[this] != view || (full != drawn && now - drawn_at > .15) || (style == STREET && failing && now - drawn_at > 31)))
    {
        paint(w, h, sx, sy);
        last_view[this] = view, drawn = full, drawn_at = now;
    }
    ImDrawList *l = ImGui::GetWindowDrawList();
    l->PushClipRect(p, p + s, true);
    deck::mark_graph(l, ImRect(p, p + s));
    l->AddImage((void *)(intptr_t)texture, p, p + s);

    if (style == PHOTO && !flat)
    {
        std::shared_ptr<const std::vector<City>> c;
        {
            std::lock_guard<std::mutex> g(mtx);
            c = cities;
        }
        std::vector<ImRect> taken;
        for (size_t i = 0; c && i < c->size() && (*c)[i].rank <= zoom * 1.6 - 5 && taken.size() < 40; i++)
        {
            ImVec2 q = at((*c)[i].lat, (*c)[i].lon);
            ImRect r(q - ImVec2(UW, UH), q + ImVec2(ImGui::CalcTextSize((*c)[i].name.c_str()).x + 3 * UW, UH));
            if (!ImRect(p, p + s).Contains(r) || std::any_of(taken.begin(), taken.end(), [&](ImRect &t) { return t.Overlaps(r); }))
                continue;
            taken.push_back(r);
            l->AddRectFilled(q - ImVec2(1.5f, 1.5f), q + ImVec2(1.5f, 1.5f), IM_COL32(230, 230, 236, 220));
            text(l, ImVec2(roundf(q.x / UW + 1) * UW, floorf(q.y / UH) * UH), IM_COL32(205, 205, 214, 255), (*c)[i].name.c_str());
        }
    }
    return click;
}

void MapView::end()
{
    if (style == STREET)
        label(pos + size - ImVec2(29 * UW, UH), "\u00a9 OpenStreetMap contributors", DIM);
    ImGui::GetWindowDrawList()->PopClipRect();
}
