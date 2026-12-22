// Listening to ordinary radio signals: one tunable receiver beside whatever SatDump is decoding.
#pragma once
#include "common/dsp/path/splitter.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace listen
{
    enum Mode
    {
        NFM,
        WFM,
        AM,
        DSB,
        USB,
        LSB,
        CW,
        MODES
    };
    extern const char *const names[MODES];
    constexpr float SQUELCH_OFF = -120;
    constexpr int AUDIO_RATE = 48000;

    struct Settings
    {
        int mode = NFM;
        double offset = 0; // Hz from the radio's centre
        float width[MODES] = {12500, 180000, 9000, 6000, 2700, 2700, 500};
        float squelch = SQUELCH_OFF;
        int deemphasis = 50; // microseconds, WFM only
        float pitch = 700;   // Hz, CW only
        void passband(float &lo, float &hi) const; // around offset
    };

    // Changes the sample rate by any ratio. Passes signals up to `pass` Hz.
    template <typename T>
    class Resampler
    {
        double step, pos = 0;
        int taps, phases;
        std::vector<float> h;
        std::vector<T> hist;

    public:
        Resampler(double in, double out, double pass);
        void process(const T *in, int n, std::vector<T> &out);
    };

    class Demod
    {
        double rate, channel_rate = 0;
        Settings s;
        bool ready = false;
        lv_32fc_t phase{1, 0};
        std::unique_ptr<Resampler<complex_t>> down;
        std::unique_ptr<Resampler<float>> up;
        std::vector<lv_32fc_t> channel_taps;
        std::vector<float> audio_taps, base, tail;
        std::vector<complex_t> mixed, narrow;
        complex_t last{0, 0};
        double tone = 0;
        float power = 0, carrier = 0, peak = 0, gate = 0, low = 0, soft = 0;
        bool open = false;
        void build(const Settings &n);

    public:
        std::atomic<float> level{-150}; // dB, inside the passband
        std::atomic<bool> hearing{false};
        explicit Demod(double samplerate) : rate(samplerate) {}
        void process(const Settings &n, const complex_t *in, int count, std::vector<float> &audio);
    };

    // The running receiver. Called from the interface thread.
    void start(std::shared_ptr<dsp::SplitterBlock> from, double samplerate);
    void stop();
    bool running();
    double samplerate();
    void set(const Settings &s);
    void set_volume(float v); // 0..1
    float level();
    bool hearing();
    std::string error();
}
