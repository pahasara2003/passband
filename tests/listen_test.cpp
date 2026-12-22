// Sends a 1 kHz tone through every mode, off centre and with noise, and checks what comes out.
#include "../src/listen.h"
#include <chrono>
#include <cstdio>
#include <random>

using namespace listen;

static std::vector<complex_t> signal(int mode, double rate, double offset, double seconds, float amp, float noise)
{
    std::mt19937 r(7);
    std::normal_distribution<float> g(0, noise * sqrt(rate / 48000));
    std::vector<complex_t> v(rate * seconds);
    for (size_t i = 0; i < v.size(); i++)
    {
        double t = i / rate, tone = 2 * M_PI * 1000 * t, c = 2 * M_PI * offset * t, a = amp;
        if (mode == NFM || mode == WFM)
            c += (mode == NFM ? 2500 : 60000) / 1000. * sin(tone);
        else if (mode == AM)
            a *= (1 + .8 * cos(tone)) / 1.8;
        else if (mode == DSB)
            a *= cos(tone);
        else if (mode != CW)
            c += mode == USB ? tone : -tone;
        v[i] = complex_t(a * cos(c) + g(r), a * sin(c) + g(r));
    }
    return v;
}

struct Result
{
    double seconds, clean, loud; // clean: tone against everything else, in dB
    float level;
    bool open;
};

static Result run(Settings s, double rate, const std::vector<complex_t> &in, double hz)
{
    Demod d(rate);
    std::vector<float> all, part;
    std::mt19937 r(3);
    for (size_t i = 0; i < in.size();)
    {
        size_t n = std::min<size_t>(in.size() - i, 1 + r() % 30000);
        d.process(s, &in[i], n, part);
        all.insert(all.end(), part.begin(), part.end());
        i += n;
    }
    double a = 0, b = 0, p = 0;
    int from = all.size() / 2, n = (all.size() - from) / 480 * 480;
    for (int i = 0; i < n; i++)
    {
        double x = all[from + i], w = 2 * M_PI * hz * i / AUDIO_RATE;
        a += x * cos(w), b += x * sin(w), p += x * x;
    }
    double tone = 2 * (a * a + b * b) / n;
    return {all.size() / (double)AUDIO_RATE, 10 * log10(tone / std::max(p - tone, 1e-12)), sqrt(2 * p / n), d.level, d.hearing};
}

int main()
{
    int bad = 0;
    auto check = [&](bool ok, const char *what) { if (!ok) bad++, printf("  FAIL %s\n", what); };
    for (double rate : {48000., 250000., 1024000., 2400000.})
        for (int m = 0; m < MODES; m++)
        {
            if (m == WFM && rate < 200000)
                continue;
            Settings s;
            s.mode = m;
            s.offset = m == WFM && rate < 1e6 ? 10000 : rate * .21;
            auto in = signal(m, rate, s.offset, 1, .1, .0005);
            auto began = std::chrono::steady_clock::now();
            Result r = run(s, rate, in, m == CW ? 700 : 1000);
            double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
            printf("%8.0f %s  tone %5.1f dB clean, amplitude %.2f, level %6.1f dB, %.3f s out, %.0f%% of one core\n", rate, names[m], r.clean, r.loud, r.level, r.seconds, took * 100);
            check(r.clean > 25, "tone is not clean");
            check(r.loud > .1 && r.loud <= 1.01, "wrong loudness");
            check(r.seconds <= 1.001 && r.seconds > (m == CW ? .92 : .97), "wrong amount of sound"); // filters fill once at the start
            check(took < .5, "too slow for live use");
        }
    { // a wider WFM filter has to let more through without changing the loudness
        Settings s;
        s.mode = WFM;
        auto quiet = signal(WFM, 2048000, 0, .5, 0, .01), in = signal(WFM, 2048000, 0, .5, .1, .0005);
        float narrow = run(s, 2048000, quiet, 1000).level, loud = run(s, 2048000, in, 1000).loud;
        s.width[WFM] = 400000;
        float wide = run(s, 2048000, quiet, 1000).level;
        Result r = run(s, 2048000, in, 1000);
        printf("WFM 400 kHz lets %.1f dB more noise through than 180 kHz, amplitude %.2f and %.2f\n", wide - narrow, loud, r.loud);
        check(fabs(wide - narrow - 10 * log10(400 / 180.)) < .6, "WFM is not as wide as asked");
        check(fabs(r.loud / loud - 1) < .05 && r.clean > 25, "WFM width changes the sound");
    }
    // The other sideband has to stay silent.
    for (int m : {USB, LSB})
    {
        Settings s;
        s.mode = m;
        s.offset = 50000;
        float mine = run(s, 1024000, signal(m, 1024000, 50000, .5, .1, 0), 1000).level, other = run(s, 1024000, signal(m == USB ? LSB : USB, 1024000, 50000, .5, .1, 0), 1000).level;
        printf("%s other sideband %.0f dB down\n", names[m], mine - other);
        check(mine - other > 55, "other sideband leaks");
    }
    { // a neighbour 25 kHz away and 30 dB stronger
        Settings s;
        s.offset = 200000;
        auto in = signal(NFM, 1024000, 200000, 1, .02, .0002);
        auto near = signal(CW, 1024000, 225000, 1, .02 * 31.6, 0);
        for (size_t i = 0; i < in.size(); i++)
            in[i].real += near[i].real, in[i].imag += near[i].imag;
        double c = run(s, 1024000, in, 1000).clean;
        printf("NFM beside a strong neighbour: %.1f dB clean\n", c);
        check(c > 20, "neighbour leaks in");
    }
    { // squelch
        Settings s;
        s.squelch = -50;
        Result quiet = run(s, 250000, signal(NFM, 250000, 0, .5, 0, .0005), 1000), loud = run(s, 250000, signal(NFM, 250000, 0, .5, .1, .0005), 1000);
        printf("squelch: noise %s (%.0f dB), signal %s (%.0f dB)\n", quiet.open ? "open" : "shut", quiet.level, loud.open ? "open" : "shut", loud.level);
        check(!quiet.open && quiet.loud < 1e-3 && loud.open, "squelch");
    }
    puts(bad ? "FAILED" : "all modes OK");
    return bad != 0;
}
