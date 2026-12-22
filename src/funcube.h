// FUNcube telemetry: 1200 bit/s BPSK with the AO-40 error correction, as sent by AO-73 and its relatives.
#pragma once
#include <complex>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace funcube
{
    struct Field
    {
        const char *group;
        std::string name, value;
    };
    struct Packet
    {
        std::string satellite, type, message; // message: text from the fitter message slots
        std::vector<Field> fields;
        long sequence = -1;
        int corrected = 0;
        uint8_t raw[256];
    };
    Packet parse(const uint8_t *frame);
    bool decode_block(const float *soft, uint8_t *frame, int &corrected); // 5200 soft bits, positive = 1

    // Takes samples at RATE and hands out symbols and decoded frames.
    class Receiver
    {
    public:
        static constexpr int SPS = 16, RATE = 1200 * SPS;
        std::function<void(const uint8_t *, int)> on_frame;
        std::function<void(std::complex<float>)> on_symbol;
        double carrier = 0;
        bool locked = false;
        int best_sync = 0; // sync bits matching at the last frame start, out of 65

        Receiver();
        void push(const std::complex<float> *in, int n);

    private:
        static constexpr int N = 4096, HOP = N / 2;
        std::vector<std::complex<float>> buf, fft_buf, history;
        std::vector<float> window, taps, soft;
        double rate = 0, prev_carrier = 0, nco = 0, next = 0, phase = 0, freq = 0;
        std::complex<double> clock;
        std::complex<float> last;
        int misses = 0, soft_at = 0, hist_at = 0;
        long count = 0;
        float level = 1, prev_soft = 0;
        void estimate();
        void derotate(std::complex<float> x, double f);
        void symbol(std::complex<float> z);
    };

    void register_module();   // before SatDump starts
    void register_pipeline(); // after it has loaded
    bool running();
    bool active();            // running, or results are still on show
    void dismiss();
    std::string note();
    void draw(); // telemetry of the latest frame, fills the current child window
}
