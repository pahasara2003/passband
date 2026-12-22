// Encodes a known frame the way the satellites do, sends it through noise and Doppler, and decodes it again.
// With a file argument (complex float, 19200 samples/s) it prints what the file contains instead.
#include "../src/funcube.h"
#include "common/codings/randomization.h"
extern "C"
{
#include "libs/correct/correct.h"
}
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
using cf = std::complex<float>;

int main(int argc, char **argv)
{
    std::vector<cf> x;
    uint8_t sent[256] = {};
    if (argc > 1)
    {
        std::ifstream f(argv[1], std::ios::binary);
        cf s;
        while (f.read((char *)&s, 8))
            x.push_back(s);
    }
    else
    {
        std::mt19937 rng(7);
        sent[0] = 2 << 6 | 13; // AO-73, first fitter message
        for (int i = 1; i < 56; i++)
            sent[i] = rng();
        strcpy((char *)sent + 56, "HELLO FROM ORBIT");
        uint8_t code[321] = {};
        auto *rs = correct_reed_solomon_create(correct_rs_primitive_polynomial_ccsds, 112, 11, 32);
        for (int j = 0; j < 2; j++)
        {
            uint8_t in[223] = {}, out[255];
            for (int k = 0; k < 128; k++)
                in[95 + k] = sent[j + 2 * k];
            correct_reed_solomon_encode(rs, in, 223, out);
            for (int k = 0; k < 160; k++)
                code[j + 2 * k] = out[95 + k];
        }
        derand_ccsds(code, 320);
        const char *sync = "11111110000111011110010110010010000001000100110001011101011011000";
        std::vector<int> bits(5200);
        for (int i = 0; i < 65; i++)
            bits[80 * i] = sync[i] == '1';
        for (int t = 0, reg = 0, i = 65; t < 2566; t++)
        {
            reg = (reg << 1 | (t < 2560 ? code[t / 8] >> (7 - t % 8) & 1 : 0)) & 127;
            for (int b : {__builtin_parity(reg & 0x4f), 1 ^ __builtin_parity(reg & 0x6d)})
                bits[80 * (i % 65) + i / 65] = b, i++;
        }
        // Two frames with random bits around them; 1 = phase kept.
        std::vector<float> sym;
        float s = 1;
        auto put = [&](int b) { sym.push_back(s *= b ? 1 : -1); };
        for (int i = 0; i < 1500; i++)
            put(rng() & 1);
        for (int r = 0; r < 2; r++)
            for (int b : bits)
                put(b);
        for (int i = 0; i < 600; i++)
            put(rng() & 1);
        std::normal_distribution<float> n(0, 1);
        const double fs = 19200, es_n0 = pow(10, .3); // 3 dB per symbol
        float sigma = sqrt(.5 * 16 / es_n0);
        for (size_t i = 0; i < sym.size() * 16; i++)
        {
            double t = i / fs, at = (i + 5.3) / 16; // raised-cosine pulses off the sample grid
            float v = 0;
            for (int k = (int)at - 5; k <= (int)at + 5; k++)
                if (k >= 0 && k < (int)sym.size())
                {
                    double u = at - k, d = 1 - pow(.7 * u, 2);
                    v += sym[k] * (fabs(u) < 1e-9 ? 1 : sin(M_PI * u) / (M_PI * u) * (fabs(d) < 1e-6 ? M_PI / 4 : cos(M_PI * .35 * u) / d));
                }
            x.push_back(v * std::polar(1.f, (float)fmod(2 * M_PI * (5200 * t - 25 * t * t), 2 * M_PI)) + sigma * cf(n(rng), n(rng)));
        }
    }
    x.resize(x.size() + 9600);
    funcube::Receiver rx;
    int frames = 0, good = 0;
    rx.on_frame = [&](const uint8_t *f, int fixed)
    {
        frames++;
        auto p = funcube::parse(f);
        printf("%s, %s, %d bytes corrected, carrier %.0f Hz %s\n", p.satellite.c_str(), p.type.c_str(), fixed, rx.carrier, p.message.c_str());
        if (argc > 1)
            for (auto &v : p.fields)
                printf("  %s / %s: %s\n", v.group, v.name.c_str(), v.value.c_str());
        else
            good += !memcmp(f, sent, 256);
    };
    for (size_t i = 0; i < x.size(); i += 1000)
        rx.push(&x[i], std::min<size_t>(1000, x.size() - i));
    printf("%d frames\n", frames);
    return argc > 1 || (frames == 2 && good == 2) ? 0 : 1;
}
