#include "adsb.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <thread>
#include <volk/volk.h>

namespace adsb
{
    static constexpr double RAD = M_PI / 180;

    uint32_t checksum(const uint8_t *m, int bytes)
    {
        uint32_t r = 0;
        for (int i = 0; i < bytes - 3; i++)
        {
            r ^= m[i] << 16;
            for (int b = 0; b < 8; b++)
                r = r & 0x800000 ? r << 1 ^ 0x1FFF409 : r << 1;
        }
        return (r ^ (m[bytes - 3] << 16 | m[bytes - 2] << 8 | m[bytes - 1])) & 0xffffff;
    }

    double distance_km(double lat1, double lon1, double lat2, double lon2)
    {
        double a = sin((lat2 - lat1) * RAD / 2), b = sin((lon2 - lon1) * RAD / 2);
        return 12742 * asin(sqrt(std::min(1., a * a + cos(lat1 * RAD) * cos(lat2 * RAD) * b * b)));
    }
    double bearing(double lat1, double lon1, double lat2, double lon2)
    {
        double d = (lon2 - lon1) * RAD;
        double a = atan2(sin(d) * cos(lat2 * RAD), cos(lat1 * RAD) * sin(lat2 * RAD) - sin(lat1 * RAD) * cos(lat2 * RAD) * cos(d)) / RAD;
        return a < 0 ? a + 360 : a;
    }

    // ---------------------------------------------------------------- fields

    // The 13 identity bits arrive as C1 A1 C2 A2 C4 A4 - B1 D1 B2 D2 B4 D4. Returns them as four hex digits ABCD.
    static int identity(int v)
    {
        static const int to[13] = {0x0004, 0x0400, 0x0002, 0x0200, 0x0001, 0x0100, 0, 0x4000, 0x0040, 0x2000, 0x0020, 0x1000, 0x0010};
        int r = 0;
        for (int i = 0; i < 13; i++)
            if (v >> i & 1)
                r |= to[i];
        return r;
    }
    static int squawk_of(int v)
    {
        int h = identity(v);
        return (h >> 12) * 1000 + (h >> 8 & 15) * 100 + (h >> 4 & 15) * 10 + (h & 15);
    }

    static int altitude(int v) // the 13 altitude bits, in feet
    {
        if (!v || v & 0x40) // 0x40: metres, which nobody sends
            return UNKNOWN;
        if (v & 0x10)
            return ((v & 0x1f80) >> 2 | (v & 0x20) >> 1 | (v & 15)) * 25 - 1000;
        // Older transponders: steps of 100 ft in a Gray code spread over the identity bits.
        int g = identity(v), five = 0, one = 0;
        if (g & 0x8889 || !(g & 0xf0))
            return UNKNOWN;
        static const int hundreds[][2] = {{0x10, 7}, {0x20, 3}, {0x40, 1}}, fives[][2] = {{2, 0xff}, {4, 0x7f}, {0x1000, 0x3f}, {0x2000, 0x1f}, {0x4000, 0x0f}, {0x100, 7}, {0x200, 3}, {0x400, 1}};
        for (auto &x : hundreds)
            if (g & x[0])
                one ^= x[1];
        if ((one & 5) == 5)
            one ^= 2;
        if (one > 5)
            return UNKNOWN;
        for (auto &x : fives)
            if (g & x[0])
                five ^= x[1];
        if (five & 1)
            one = 6 - one;
        return (five * 5 + one - 13) * 100;
    }

    static float ground_speed(int v)
    {
        static const float from[] = {0, .125f, 1, 2, 15, 70, 100, 175}, step[] = {0, .125f, .25f, .5f, 1, 2, 5};
        static const int code[] = {1, 2, 9, 13, 39, 94, 109, 124};
        if (v < 1 || v > 124)
            return -1;
        for (int i = 6; i >= 0; i--)
            if (v >= code[i])
                return v == 124 ? 175 : from[i] + (v - code[i]) * step[i];
        return -1;
    }

    static const char *category_of(int type, int c)
    {
        static const char *a[] = {"", "Light", "Small", "Large", "Large, strong wake", "Heavy", "Fast jet", "Helicopter"}, *b[] = {"", "Glider", "Balloon", "Parachutist", "Ultralight", "", "Drone", "Spacecraft"}, *g[] = {"", "Emergency vehicle", "Service vehicle", "Obstacle", "Obstacles", "Obstacles", "", ""};
        return type == 4 ? a[c] : type == 3 ? b[c] : type == 2 ? g[c] : "";
    }

    static std::string say(const char *f, ...)
    {
        char s[160];
        va_list a;
        va_start(a, f);
        vsnprintf(s, sizeof s, f, a);
        va_end(a);
        return s;
    }

    // ---------------------------------------------------------------- positions

    static int zones(double lat) // how many longitude zones circle the Earth at this latitude
    {
        lat = fabs(lat);
        if (lat >= 87)
            return lat > 87 ? 1 : 2;
        double c = cos(lat * RAD);
        return floor(2 * M_PI / acos(1 - (1 - cos(M_PI / 30)) / (c * c)));
    }
    static double mod(double a, double b) { return a - b * floor(a / b); }

    static void near(double part_lat, double part_lon, bool odd, double span, double rlat, double rlon, double &lat, double &lon)
    {
        double d = span / (60 - odd);
        lat = d * (floor(rlat / d) + floor(.5 + mod(rlat, d) / d - part_lat) + part_lat);
        d = span / std::max(zones(lat) - odd, 1);
        lon = d * (floor(rlon / d) + floor(.5 + mod(rlon, d) / d - part_lon) + part_lon);
    }

    bool Tracker::locate(Plane &p, const uint8_t *me, bool surface, double t)
    {
        bool odd = me[2] >> 2 & 1;
        auto &h = p.half[odd];
        if (surface != p.ground) // the two grids of a position must be of the same kind
            p.half[!odd].t = -1e9;
        h = {((me[2] & 3) << 15 | me[3] << 7 | me[4] >> 1) / 131072., ((me[4] & 1) << 16 | me[5] << 8 | me[6]) / 131072., t};
        const auto &e = p.half[0], &o = p.half[1];
        double lat, lon;
        bool recent = p.located && t - p.located_at < 60;
        if (surface)
        {
            if (!recent && !has_station)
                return false;
            near(h.lat, h.lon, odd, 90, recent ? p.lat : this->lat, recent ? p.lon : this->lon, lat, lon);
        }
        else if (fabs(e.t - o.t) < 10)
        {
            double j = floor(59 * e.lat - 60 * o.lat + .5), la = 6 * (mod(j, 60) + e.lat), lb = 360. / 59 * (mod(j, 59) + o.lat);
            la -= la >= 270 ? 360 : 0, lb -= lb >= 270 ? 360 : 0;
            int n = zones(la);
            if (fabs(la) > 90 || fabs(lb) > 90 || n != zones(lb)) // crossed into another zone between the two
                return false;
            lat = odd ? lb : la;
            double m = floor(e.lon * (n - 1) - o.lon * n + .5);
            int k = std::max(n - odd, 1);
            lon = 360. / k * (mod(m, k) + h.lon);
        }
        else if (recent)
            near(h.lat, h.lon, odd, 360, p.lat, p.lon, lat, lon);
        else
            return false;
        lon = mod(lon + 180, 360) - 180;
        if (has_station && distance_km(this->lat, this->lon, lat, lon) > 800) // beyond any plane's horizon
        {
            p.far = true;
            return false;
        }
        if (recent && distance_km(p.lat, p.lon, lat, lon) > 3 + (t - p.located_at) * .6 && ++p.strays < 4)
            return false;
        p.strays = 0, p.far = false;
        p.lat = lat, p.lon = lon, p.located = true, p.located_at = t;
        return true;
    }

    // ---------------------------------------------------------------- messages

    void Tracker::report(Plane &p, const uint8_t *me, double t, const char *&kind, std::string &text)
    {
        int type = me[0] >> 3, sub = me[0] & 7;
        auto height = [&] { return p.alt == UNKNOWN ? std::string() : say("  %d ft", p.alt); };
        if (type >= 1 && type <= 4)
        {
            static const char *abc = "#ABCDEFGHIJKLMNOPQRSTUVWXYZ##### ###############0123456789######";
            uint64_t v = 0;
            for (int i = 1; i < 7; i++)
                v = v << 8 | me[i];
            std::string f;
            for (int i = 42; i >= 0; i -= 6)
                f += abc[v >> i & 63];
            f.erase(f.find_last_not_of(' ') + 1);
            kind = "identity";
            if (f.empty() || f.find('#') != std::string::npos)
                return;
            p.flight = f;
            p.category = category_of(type, sub);
            text = f + (p.category.empty() ? "" : "  " + p.category);
        }
        else if (type >= 5 && type <= 8)
        {
            kind = "on ground";
            p.speed = ground_speed((me[0] & 7) << 4 | me[1] >> 4);
            if (me[1] & 8)
                p.track = ((me[1] & 7) << 4 | me[2] >> 4) * 360 / 128.f;
            bool ok = locate(p, me, true, t);
            p.ground = true;
            p.alt = p.climb = UNKNOWN;
            text = ok ? say("%.4f, %.4f", p.lat, p.lon) : p.far ? "too far from your station to be right" : "position half received";
            if (p.speed >= 0)
                text += say("  %.0f kt", p.speed);
        }
        else if ((type >= 9 && type <= 18) || (type >= 20 && type <= 22))
        {
            kind = "position";
            int v = me[1] << 4 | me[2] >> 4;
            int a = type >= 20 ? (int)lround(v / .3048) : altitude((v & 0xfc0) << 1 | (v & 0x3f));
            if (a != UNKNOWN)
                p.alt = a, p.alt_at = t;
            bool ok = locate(p, me, false, t);
            p.ground = false;
            text = (ok ? say("%.4f, %.4f", p.lat, p.lon) : p.far ? "too far from your station to be right" : "half received") + height();
        }
        else if (type == 19 && sub >= 1 && sub <= 4)
        {
            kind = "velocity";
            int a = (me[1] & 3) << 8 | me[2], b = (me[3] & 0x7f) << 3 | me[4] >> 5, k = sub == 2 || sub == 4 ? 4 : 1;
            if (sub <= 2 && a && b)
            {
                double x = (a - 1) * k * (me[1] & 4 ? -1 : 1), y = (b - 1) * k * (me[3] & 0x80 ? -1 : 1);
                p.speed = hypot(x, y);
                p.track = mod(atan2(x, y) / RAD, 360);
            }
            else if (sub >= 3)
            {
                if (me[1] & 4)
                    p.track = a * 360 / 1024.f;
                if (b)
                    p.speed = (b - 1) * k;
            }
            if (int r = (me[4] & 7) << 6 | me[5] >> 2)
                p.climb = (r - 1) * (me[4] & 8 ? -64 : 64);
            if (p.speed >= 0)
                text = say("%.0f kt", p.speed);
            if (p.track >= 0)
                text += say("  heading %.0f\u00b0", p.track);
            if (p.climb != UNKNOWN)
                text += p.climb ? say("  %s %d ft/min", p.climb > 0 ? "climbing" : "descending", abs(p.climb)) : "  level";
        }
        else if (type == 28 && sub == 1)
        {
            kind = "status";
            static const char *why[] = {"", "general emergency", "medical emergency", "low on fuel", "no radio", "unlawful interference", "downed aircraft", ""};
            p.squawk = squawk_of((me[1] & 31) << 8 | me[2]);
            text = say("squawk %04d", p.squawk);
            if (*why[me[1] >> 5])
                text += std::string("  ") + why[me[1] >> 5];
        }
        else
            kind = "other", text = say("type %d", type);
    }

    bool Tracker::take(uint8_t *m, int bytes, double t, float level)
    {
        int df = m[0] >> 3;
        uint32_t rest = checksum(m, bytes), icao = m[1] << 16 | m[2] << 8 | m[3];
        auto known = [&](uint32_t a) { auto i = planes.find(a); return i != planes.end() && t - i->second.seen < 60; };
        bool broadcast = df == 17 || df == 18;
        if (broadcast && bytes == 14)
        {
            // One wrong bit leaves a remainder of its own. Only trust the repair for planes already heard.
            for (int i = 5; rest && i < 112; i++)
            {
                uint8_t one[14] = {};
                one[i / 8] = 0x80 >> i % 8;
                if (checksum(one, 14) != rest)
                    continue;
                m[i / 8] ^= one[i / 8];
                icao = m[1] << 16 | m[2] << 8 | m[3];
                if (!known(icao))
                    return false;
                rest = 0;
            }
            if (rest)
                return false;
        }
        else if (df == 11 && bytes == 7)
        {
            if (rest & 0xffff80 || (rest && !known(icao))) // the low bits name the radar that asked
                return false;
        }
        else if (((df == 0 || df == 4 || df == 5) && bytes == 7) || ((df == 16 || df == 20 || df == 21) && bytes == 14))
        {
            icao = rest; // these carry their address inside the checksum, so only a known one proves anything
            if (!known(icao))
                return false;
        }
        else
            return false;
        if (!icao || (df == 18 && (m[0] & 7) > 1)) // rebroadcasts by ground stations use other formats
            return false;

        Plane &p = planes[icao];
        p.icao = icao;
        p.seen = t;
        p.messages++;
        p.level = p.messages == 1 ? level : p.level + (level - p.level) * .1f;
        messages++;
        const char *kind = "hello";
        std::string text;
        int v = (m[2] & 31) << 8 | m[3];
        if (broadcast)
            report(p, m + 4, t, kind, text);
        else if (df == 5 || df == 21)
        {
            int s = squawk_of(v);
            kind = "squawk";
            text = say("%04d", s);
            if (p.new_squawk == s) // believed once it has been heard twice
                p.squawk = s;
            p.new_squawk = s;
        }
        else if (df != 11)
        {
            kind = "altitude";
            int a = altitude(v);
            if (a != UNKNOWN && !p.ground && (t - p.alt_at > 20 || abs(a - p.alt) < 2000))
            {
                p.alt = a, p.alt_at = t;
                text = say("%d ft", a);
            }
        }
        else
            text = "answering a radar";
        if (p.located && p.located_at == t && (p.trail.empty() || t - p.trail_at > 4) && (p.trail.empty() || distance_km(p.lat, p.lon, p.trail.back().lat, p.trail.back().lon) > .15))
        {
            p.trail.push_back({p.lat, p.lon, p.alt});
            p.trail_at = t;
            if (p.trail.size() > 1000)
                p.trail.erase(p.trail.begin(), p.trail.begin() + 100);
        }
        Line l{t, icao, kind, p.flight, text, {}};
        for (int i = 0; i < bytes; i++)
            l.raw += say("%02X", m[i]);
        lines.push_back(std::move(l));
        total_lines++;
        if (lines.size() > 1000)
            lines.pop_front();
        return true;
    }

    void Tracker::forget(double t)
    {
        for (auto i = planes.begin(); i != planes.end();)
            i = t - i->second.seen > 120 ? planes.erase(i) : std::next(i);
    }

    // ---------------------------------------------------------------- radio

    // At these rates a sample often holds the end of one bit and the start of the next. This finds the row of bits that
    // explains all samples best, looking at each together with the one before it. `on` and `off`: levels with and without a pulse.
    static void best_bits(const float *mag, double start, double chip, float on, float off, int bits, uint8_t *m)
    {
        auto share = [&](int j, double from) { return (float)std::max(0., std::min(j + 1., from + chip) - std::max<double>(j, from)); };
        float cost[2] = {0, 0}, gain = std::max(on * on - off * off, 1e-12f);
        uint8_t from[112];
        for (int i = 0; i < bits; i++)
        {
            double t = start + (16 + 2 * i) * chip;
            float next[2] = {1e30f, 1e30f}, add[2][2] = {};
            for (int j = t; j + 1 <= t + 2 * chip; j++)
                for (int b = 0; b < 2; b++)
                    for (int before = 0; before < 2; before++)
                    {
                        float pulse = share(j, t + (b ? 0 : chip)) + (i ? share(j, t - (before ? 2 : 1) * chip) : 0);
                        float d = mag[j] - sqrtf(off * off + pulse * pulse * gain);
                        add[b][before] += d * d;
                    }
            from[i] = 0;
            for (int b = 0; b < 2; b++)
                for (int before = 0; before < 2; before++)
                    if (float c = cost[before] + add[b][before]; c < next[b])
                        next[b] = c, from[i] = (from[i] & ~(1 << b)) | before << b;
            cost[0] = next[0], cost[1] = next[1];
        }
        for (int i = bits - 1, b = cost[1] < cost[0]; i >= 0; b = from[i--] >> b & 1)
            if (b)
                m[i / 8] |= 0x80 >> i % 8;
    }

    // A message is a preamble of four pulses and then one pulse per bit, in the first or second half of its microsecond.
    // Everything is measured as energy between two moments, so any sample rate works; below 2.4 MHz many messages get lost.
    void Demod::process(const complex_t *in, int n, const std::function<bool(uint8_t *, int, double, float)> &take)
    {
        size_t had = mag.size();
        mag.resize(had + n);
        volk_32fc_magnitude_32f(&mag[had], (const lv_32fc_t *)in, n);
        // The energy of one half-bit starting at every quarter sample, so the search below is only lookups.
        size_t last = mag.size() - std::min<size_t>(mag.size(), (size_t)ceil(chip) + 2);
        grid.resize(last * 4);
        for (int f = 0; f < 4; f++)
        {
            float w[8] = {}; // how much each sample overlaps the half-bit
            int taps = std::min<int>(ceil(chip + f * .25), 8);
            for (int k = 0; k < taps; k++)
                w[k] = std::min(k + 1., f * .25 + chip) - std::max<double>(k, f * .25);
            for (size_t i = 0; i < last; i++)
            {
                float e = 0;
                for (int k = 0; k < taps; k++)
                    e += w[k] * mag[i + k];
                grid[i * 4 + f] = e;
            }
        }
        // With little gain an 8-bit radio reads zero most of the time, and any two flickers look like pulses.
        // So the gaps never count as quieter than the usual noise.
        std::vector<float> some;
        for (size_t i = 0; i < mag.size(); i += 16)
            some.push_back(mag[i]);
        std::nth_element(some.begin(), some.begin() + some.size() * 7 / 10, some.end());
        float quiet = std::max(some.empty() ? 0 : some[some.size() * 7 / 10] * 12 * (float)chip * .6f, 1e-9f);
        int off[240];
        for (int k = 0; k < 240; k++)
            off[k] = lround(k * chip * 4);
        size_t need = ceil(chip * 240) + 4, p = 1;
        while (p + need < last)
        {
            bool got = false;
            for (int half = 0; half < 2 && !got; half++)
            {
                const float *g = &grid[p * 4 + half * 2];
                auto contrast = [&](const float *g, float &high) {
                    high = g[0] + g[off[2]] + g[off[7]] + g[off[9]];
                    float low = 0;
                    for (int k : {1, 3, 4, 5, 6, 8, 10, 11, 12, 13, 14, 15})
                        low += g[off[k]];
                    return high * 3 / std::max(low, quiet);
                };
                if (g[0] + g[off[2]] + g[off[7]] + g[off[9]] < 1.5f * (g[off[1]] + g[off[3]] + g[off[6]] + g[off[8]]))
                    continue;
                float high;
                if (contrast(g, high) < 1.8f || std::min({g[0], g[off[2]], g[off[7]], g[off[9]]}) < high * .04f)
                    continue;
                std::pair<float, const float *> tries[4];
                for (int k = 0; k < 4; k++)
                    tries[k] = {contrast(g + k - 1, high), g + k - 1};
                std::sort(tries, tries + 4, [](auto &x, auto &y) { return x.first > y.first; });
                for (auto &[c, s] : tries)
                {
                    if (c < 2) // too faint to decode
                        break;
                    uint8_t m[14] = {};
                    int bits = 56;
                    for (int i = 0; i < bits; i++)
                    {
                        if (s[off[16 + 2 * i]] > s[off[17 + 2 * i]])
                            m[i / 8] |= 0x80 >> i % 8;
                        if (i == 0 && m[0])
                            bits = 112;
                    }
                    contrast(s, high);
                    double start = (s - grid.data()) / 4., when = (done + start) / rate;
                    float level = 20 * log10(std::max<double>(high / 4 / chip, 1e-6));
                    bool ok = take(m, bits / 8, when, level);
                    if (!ok)
                    {
                        float spread = 0; // pulses that straddle samples look weaker than they are
                        for (int k : {0, 2, 7, 9})
                            for (int j = start + k * chip; j < start + (k + 1) * chip; j++)
                            {
                                double w = std::min(j + 1., start + (k + 1) * chip) - std::max<double>(j, start + k * chip);
                                spread += w * w;
                            }
                        memset(m, 0, sizeof m);
                        float on = high / spread, off = high / c / 4 / chip;
                        best_bits(mag.data(), start, chip, on, off, 8, m); // the type first: most noise ends here
                        int type = m[0] >> 3;
                        if (type == 17 || type == 18 || type == 11 || type == 0 || type == 4 || type == 5 || type == 16 || type == 20 || type == 21)
                        {
                            bits = type >= 16 ? 112 : 56;
                            memset(m, 0, sizeof m);
                            best_bits(mag.data(), start, chip, on, off, bits, m);
                            ok = m[0] >> 7 == (bits == 112) && take(m, bits / 8, when, level);
                        }
                    }
                    if (ok)
                    {
                        p = start + chip * (16 + 2 * bits);
                        got = true;
                        break;
                    }
                }
            }
            if (!got)
                p++;
        }
        p = std::min(p - 1, mag.size());
        mag.erase(mag.begin(), mag.begin() + p);
        done += p;
    }

    namespace
    {
        std::mutex mtx;
        Tracker sky;
        struct Receiver
        {
            std::shared_ptr<dsp::SplitterBlock> splitter;
            std::shared_ptr<dsp::stream<complex_t>> in;
            Demod demod;
            std::thread th;
            Receiver(std::shared_ptr<dsp::SplitterBlock> s, double rate) : splitter(s), demod(rate) {}
        };
        std::unique_ptr<Receiver> rx;
    }

    std::mutex &mutex() { return mtx; }
    Tracker &tracker() { return sky; }
    bool running() { return rx != nullptr; }

    void start(std::shared_ptr<dsp::SplitterBlock> from, double samplerate)
    {
        stop();
        rx = std::make_unique<Receiver>(from, samplerate);
        from->add_output("planes");
        from->reset_output("planes");
        rx->in = from->get_output("planes");
        rx->th = std::thread([r = rx.get()] {
            // Times are those of the samples, on the clock the interface uses.
            double begin = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
            while (true)
            {
                int n = r->in->read();
                if (n < 0)
                    break;
                r->demod.process(r->in->readBuf, n, [&](uint8_t *m, int bytes, double t, float level) {
                    std::lock_guard<std::mutex> g(mtx);
                    return sky.take(m, bytes, begin + t, level);
                });
                r->in->flush();
            }
        });
        from->set_enabled("planes", true);
    }

    void stop()
    {
        if (!rx)
            return;
        rx->splitter->set_enabled("planes", false); // while the thread still reads, or the splitter could wait forever
        rx->in->stopReader();
        rx->th.join();
        rx.reset();
    }
}
