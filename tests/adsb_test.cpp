// Decodes published messages with known answers, then messages sent through a simulated noisy radio.
// With arguments (file, latitude, longitude, seconds) it writes a recording of made-up traffic instead: 8-bit samples, 2.4 MHz.
#include "../src/adsb.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
using namespace adsb;

static int bad = 0;
#define CHECK(x) ((x) ? 0 : (bad++, printf("FAIL line %d: %s\n", __LINE__, #x)))
using Msg = std::vector<uint8_t>;

static Msg hex(const char *s)
{
    Msg m;
    for (unsigned v; sscanf(s, "%2x", &v) == 1; s += 2)
        m.push_back(v);
    return m;
}
static bool take(Tracker &t, const char *s, double when)
{
    Msg m = hex(s);
    return t.take(m.data(), m.size(), when);
}
static bool about(double a, double b, double e) { return fabs(a - b) < e; }

static void seal(Msg &m)
{
    uint32_t c = checksum(m.data(), m.size());
    for (int i = 0; i < 3; i++)
        m[m.size() - 3 + i] ^= c >> (16 - 8 * i);
}

static int zones(double lat) { return floor(2 * M_PI / acos(1 - (1 - cos(M_PI / 30)) / pow(cos(lat * M_PI / 180), 2))); }
static Msg position(uint32_t icao, double lat, double lon, int alt, bool odd)
{
    auto mod = [](double a, double b) { return a - b * floor(a / b); };
    double d = 360. / (60 - odd), y = floor(131072 * mod(lat, d) / d + .5), e = 360. / std::max(zones(d * (y / 131072 + floor(lat / d))) - odd, 1), x = floor(131072 * mod(lon, e) / e + .5);
    int n = (alt + 1000) / 25, a = (n >> 4) << 5 | 0x10 | (n & 15), Y = (int)y & 131071, X = (int)x & 131071;
    Msg m = {0x8D, uint8_t(icao >> 16), uint8_t(icao >> 8), uint8_t(icao), 11 << 3, uint8_t(a >> 4), uint8_t((a & 15) << 4 | odd << 2 | Y >> 15), uint8_t(Y >> 7), uint8_t(Y << 1 | X >> 16), uint8_t(X >> 8), uint8_t(X), 0, 0, 0};
    seal(m);
    return m;
}
static Msg velocity(uint32_t icao, double knots, double track, int climb)
{
    double x = knots * sin(track * M_PI / 180), y = knots * cos(track * M_PI / 180);
    int a = lround(fabs(x)) + 1, b = lround(fabs(y)) + 1, v = abs(climb) / 64 + 1;
    Msg m = {0x8D, uint8_t(icao >> 16), uint8_t(icao >> 8), uint8_t(icao), 19 << 3 | 1, uint8_t((x < 0) << 2 | a >> 8), uint8_t(a), uint8_t((y < 0) << 7 | b >> 3), uint8_t((b & 7) << 5 | (climb < 0) << 3 | v >> 6), uint8_t((v & 63) << 2), 0, 0, 0, 0};
    seal(m);
    return m;
}
static Msg name(uint32_t icao, const char *flight, int category)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
    {
        char c = i < (int)strlen(flight) ? flight[i] : ' ';
        v = v << 6 | (c >= 'A' ? c - 'A' + 1 : c);
    }
    Msg m = {0x8D, uint8_t(icao >> 16), uint8_t(icao >> 8), uint8_t(icao), uint8_t(4 << 3 | category)};
    for (int i = 40; i >= 0; i -= 8)
        m.push_back(v >> i);
    m.resize(14);
    seal(m);
    return m;
}

struct Air
{
    double rate;
    std::vector<complex_t> x;
    std::mt19937 rng{5};
    Air(double r, double seconds, float noise) : rate(r), x((size_t)(r * seconds))
    {
        std::normal_distribution<float> g(0, noise);
        for (auto &s : x)
            s = complex_t(g(rng), g(rng));
    }
    void send(const Msg &m, double t, float amp)
    {
        std::vector<int> chips(16 + m.size() * 16);
        for (int k : {0, 2, 7, 9})
            chips[k] = 1;
        for (size_t i = 0; i < m.size() * 8; i++)
            chips[16 + 2 * i + !(m[i / 8] >> (7 - i % 8) & 1)] = 1;
        float ph = rng() % 628 / 100.f;
        double at = t * rate, h = rate * .5e-6;
        for (size_t i = at; i < at + chips.size() * h + 1 && i < x.size(); i++)
        {
            float on = 0; // the share of this sample during which the transmitter was on
            for (int k = std::max(0., (i - at) / h - 1); k < (i + 1 - at) / h && k < (int)chips.size(); k++)
                on += chips[k] * std::max(0., std::min<double>(i + 1, at + (k + 1) * h) - std::max<double>(i, at + k * h));
            x[i] = complex_t(x[i].real + amp * on * cosf(ph + i * .3f), x[i].imag + amp * on * sinf(ph + i * .3f));
        }
    }
};

static int simulate(const char *file, double lat, double lon, double seconds)
{
    struct P
    {
        uint32_t icao;
        const char *flight;
        double lat, lon, knots, track, turn;
        int alt, climb, category;
    } list[] = {{0x4B1A2C, "DEMO101", .45, -.9, 455, 82, 0, 37000, 0, 5}, {0x3C6512, "DEMO27", -.5, .6, 430, 305, 0, 34000, 0, 3}, {0x40621D, "TEST8", .12, .25, 210, 200, .35, 6500, -832, 3}, {0xA05F21, "TEST44", -.15, -.35, 260, 45, -.2, 11000, 1536, 3},
                {0x485020, "DEMO9", .8, .5, 470, 190, 0, 39000, 0, 5}, {0x7C1B0D, "HELI2", .05, -.1, 95, 270, 1.2, 1500, 0, 7}, {0x896450, "DEMO305", -.9, -.6, 480, 25, 0, 41000, 0, 5}, {0x06A05B, "TEST71", .3, .9, 330, 250, .1, 18000, -1216, 3}};
    Air air(2.4e6, 1, .02f);
    FILE *f = fopen(file, "wb");
    if (!f)
        return 1;
    auto quiet = air.x;
    for (int s = 0; s < seconds; s++)
    {
        air.x = quiet;
        for (auto &p : list)
        {
            float amp = .08f + .5f * exp(-hypot(p.lat, p.lon) * 2.2);
            for (int h = 0; h < 2; h++)
            {
                double r = air.rng() % 4000 / 1e4 + h * .5;
                p.lat += p.knots / 3600 / 60 / 2 * cos(p.track * M_PI / 180);
                p.lon += p.knots / 3600 / 60 / 2 * sin(p.track * M_PI / 180) / cos(lat * M_PI / 180);
                p.track = fmod(p.track + p.turn / 2 + 360, 360);
                p.alt = std::max(1000., p.alt + p.climb / 120.);
                air.send(position(p.icao, lat + p.lat, lon + p.lon, p.alt, h), r, amp);
                air.send(velocity(p.icao, p.knots, p.track, p.climb), r + .05, amp);
            }
            if (s % 5 == p.category % 5 || s < 2)
                air.send(name(p.icao, p.flight, p.category), .97 + air.rng() % 200 / 1e4, amp);
        }
        std::vector<int8_t> out;
        for (auto &v : air.x)
            for (float k : {v.real, v.imag})
                out.push_back(std::max(-127.f, std::min(127.f, k * 127)));
        fwrite(out.data(), 1, out.size(), f);
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 5)
        return simulate(argv[1], atof(argv[2]), atof(argv[3]), atof(argv[4]));

    // Worked examples from "The 1090 Megahertz Riddle" by Junzi Sun.
    Tracker t;
    CHECK(take(t, "8D4840D6202CC371C32CE0576098", 1));
    CHECK(t.planes[0x4840D6].flight == "KLM1023");
    CHECK(take(t, "8D40621D58C386435CC412692AD6", 1) && !t.planes[0x40621D].located);
    CHECK(take(t, "8D40621D58C382D690C8AC2863A7", 2));
    auto &a = t.planes[0x40621D];
    CHECK(a.located && about(a.lat, 52.2572, .0001) && about(a.lon, 3.91937, .0001) && a.alt == 38000);
    CHECK(take(t, "8D485020994409940838175B284F", 3));
    auto &b = t.planes[0x485020];
    CHECK(about(b.speed, 159.2, .1) && about(b.track, 182.88, .01) && b.climb == -832);
    CHECK(take(t, "8DA05F219B06B6AF189400CBC33F", 3));
    auto &c = t.planes[0xA05F21];
    CHECK(about(c.speed, 375, .1) && about(c.track, 243.98, .01) && c.climb == -2304);
    t.has_station = true, t.lat = 51.99, t.lon = 4.375;
    CHECK(take(t, "8C4841753A8A35323FAEBDAC702D", 4));
    auto &d = t.planes[0x484175];
    CHECK(d.ground && about(d.lat, 52.32061, .0001) && about(d.lon, 4.73473, .0001));
    CHECK(take(t, "8C4841753A9A153237AEF0F275BE", 4) && about(d.speed, 17, .1) && about(d.track, 92.8, .1));

    // Damage: one wrong bit is repaired for a known plane only, two never.
    CHECK(take(t, "8D4840D6202CC371C32CE0576099", 5));
    CHECK(!take(t, "8D4840D6202CC371C32CE057609B", 5));
    Msg stranger = name(0x123456, "GHOST1", 3);
    stranger[7] ^= 4;
    CHECK(!t.take(stranger.data(), 14, 5) && !t.planes.count(0x123456));

    // A station far from every plane is most likely set wrong, and that must show.
    {
        Tracker w;
        w.has_station = true, w.lat = 30, w.lon = 11;
        Msg e = position(0xABCDEF, 51, 0, 30000, false), o = position(0xABCDEF, 51, 0, 30000, true);
        w.take(e.data(), 14, 1), w.take(o.data(), 14, 1.5);
        CHECK(!w.planes[0xABCDEF].located && w.planes[0xABCDEF].far);
        w.lat = 51, w.lon = 1;
        w.take(e.data(), 14, 2);
        CHECK(w.planes[0xABCDEF].located && !w.planes[0xABCDEF].far);
    }

    // Replies: squawk 7700 believed once heard twice, and an altitude, both under a known plane's address.
    auto reply = [&](int df, int field) {
        Msg m = {uint8_t(df << 3), 0, uint8_t(field >> 8), uint8_t(field), 0, 0, 0};
        seal(m);
        m[4] ^= 0x48, m[5] ^= 0x40, m[6] ^= 0xD6;
        return t.take(m.data(), 7, 6);
    };
    int s7700 = 1 << 11 | 1 << 9 | 1 << 7 | 1 << 5 | 1 << 3 | 1 << 1;
    CHECK(reply(5, s7700) && t.planes[0x4840D6].squawk == -1 && reply(5, s7700) && t.planes[0x4840D6].squawk == 7700);
    int n = (36000 + 1000) / 25;
    CHECK(reply(4, (n & 0x7e0) << 2 | (n & 0x10) << 1 | 0x10 | (n & 15)) && t.planes[0x4840D6].alt == 36000);
    t.forget(200);
    CHECK(t.planes.empty());

    // Positions all over the world survive encoding and decoding.
    std::mt19937 rng(3);
    for (int i = 0; i < 2000; i++)
    {
        Tracker w;
        double lat = (rng() % 170000) / 1000. - 85, lon = (rng() % 360000) / 1000. - 180;
        Msg e = position(0xABCDEF, lat, lon, 30000, false), o = position(0xABCDEF, lat, lon, 30000, true);
        w.take(e.data(), 14, 1), w.take(o.data(), 14, 1.5);
        auto &p = w.planes[0xABCDEF];
        if (p.located || zones(lat - .001) == zones(lat + .001)) // right on a zone edge there is no answer
            CHECK(p.located && distance_km(lat, lon, p.lat, p.lon) < .02);
    }

    // Over the air: pulses 15, 12 and 9 dB above the noise, at any moment between samples.
    for (double rate : {2.0e6, 2.4e6, 3.2e6})
        for (float amp : {5.6f, 4.f, 2.8f})
        {
            Air air(rate, 1, .05f / sqrtf(2));
            for (int i = 0; i < 1000; i++)
            {
                Msg m = velocity(0x400000 + i % 10, 300 + i % 50, i % 360, 0);
                air.send(m, i * .00099 + rng() % 1000 * 1e-7, amp * .05f);
            }
            Tracker sky;
            Demod demod(rate);
            for (size_t at = 0; at < air.x.size(); at += 65536)
                demod.process(&air.x[at], std::min<size_t>(65536, air.x.size() - at), [&](uint8_t *m, int n, double w, float l) { return sky.take(m, n, w, l); });
            printf("%.1f MHz, %2.0f dB: %ld of 1000 messages, %zu planes\n", rate / 1e6, 20 * log10(amp), sky.messages, sky.planes.size());
            CHECK(sky.messages <= 1000 && (rate < 2.4e6 || sky.messages >= (amp > 5 ? 995 : amp > 3 ? 930 : 30)));
        }
    // Nothing but noise must not make planes.
    Air noise(2.4e6, 10, .05f);
    Tracker ghosts;
    Demod demod(2.4e6);
    clock_t began = clock();
    for (size_t at = 0; at + 65536 <= noise.x.size(); at += 65536)
        demod.process(&noise.x[at], 65536, [&](uint8_t *m, int n, double w, float l) { return ghosts.take(m, n, w, l); });
    printf("noise: %zu planes, %.0f%% of one core\n", ghosts.planes.size(), 10. * (clock() - began) / CLOCKS_PER_SEC);
    // A quiet 8-bit radio reads mostly zeros, which must not look like endless pulses.
    for (float level : {.5f, .38f, .25f})
    {
        Air faint(2.4e6, 2, level / 127);
        for (auto &v : faint.x)
            v = complex_t(roundf(v.real * 127) / 127, roundf(v.imag * 127) / 127);
        adsb::Demod d(2.4e6);
        size_t tries = 0;
        for (size_t at = 0; at + 65536 <= faint.x.size(); at += 65536)
            d.process(&faint.x[at], 65536, [&](uint8_t *, int, double, float) { return tries++, false; });
        printf("quiet radio, %.2f steps of noise: %zu tries a second\n", level, tries / 2);
        CHECK(tries / 2 < 40000);
    }
    CHECK(ghosts.planes.empty());
    puts(bad ? "FAILED" : "All good");
    return bad != 0;
}
