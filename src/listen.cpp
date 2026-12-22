#include "listen.h"
#include "logger.h"
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <thread>
#include <volk/volk.h>

namespace listen
{
    const char *const names[MODES] = {"NFM", "WFM", "AM", "DSB", "USB", "LSB", "CW"};

    void Settings::passband(float &lo, float &hi) const
    {
        float w = width[mode];
        lo = mode == USB ? 100 : mode == LSB ? -w : -w / 2;
        hi = mode == USB ? w : mode == LSB ? -100 : w / 2;
    }

    // ------------------------------------------------------------ filters

    static double sinc(double x) { return fabs(x) < 1e-9 ? 1 : sin(M_PI * x) / (M_PI * x); }
    static double bessel(double x)
    {
        double s = 1, t = 1;
        for (int k = 1; k < 40; k++)
            s += t *= x * x / (4. * k * k);
        return s;
    }
    static double kaiser(double x) { return fabs(x) >= 1 ? 0 : bessel(7 * sqrt(1 - x * x)) / bessel(7); } // about 70 dB
    static int length(double rate, double transition) { return std::clamp((int)(4.5 * rate / transition), 8, 60000) | 1; }

    static std::vector<float> lowpass(double rate, double cutoff, double transition)
    {
        int n = length(rate, transition);
        std::vector<float> h(n);
        double sum = 0;
        for (int i = 0; i < n; i++)
            sum += h[i] = sinc(2 * cutoff / rate * (i - n / 2)) * kaiser((i - n / 2) / (n / 2 + 1.));
        for (float &v : h)
            v /= sum;
        return h;
    }

    static void dot(complex_t *r, const complex_t *x, const float *h, int n) { volk_32fc_32f_dot_prod_32fc((lv_32fc_t *)r, (const lv_32fc_t *)x, h, n); }
    static void dot(float *r, const float *x, const float *h, int n) { volk_32f_x2_dot_prod_32f(r, x, h, n); }

    template <typename T>
    Resampler<T>::Resampler(double in, double out, double pass) : step(in / out)
    {
        double low = std::min(in, out), transition = std::max(low - 2 * pass, low * .1);
        taps = (length(in, transition) + 1) & ~1;
        phases = step > 8 ? 32 : 256;
        h.resize((phases + 1) * taps);
        for (int p = 0; p <= phases; p++)
        {
            double sum = 0;
            for (int k = 0; k < taps; k++)
            {
                double t = k - (taps / 2 - 1) - (double)p / phases;
                sum += h[p * taps + k] = sinc(low / in * t) * kaiser(t / (taps / 2 + 1.));
            }
            for (int k = 0; k < taps; k++)
                h[p * taps + k] /= sum;
        }
        hist.assign(taps, T());
    }

    template <typename T>
    void Resampler<T>::process(const T *in, int n, std::vector<T> &out)
    {
        hist.insert(hist.end(), in, in + n);
        out.clear();
        while ((int)pos + taps <= (int)hist.size())
        {
            T r;
            dot(&r, &hist[(int)pos], &h[(int)((pos - (int)pos) * phases + .5) * taps], taps);
            out.push_back(r);
            pos += step;
        }
        int used = std::min<int>(pos, hist.size());
        hist.erase(hist.begin(), hist.begin() + used);
        pos -= used;
    }
    template class Resampler<float>;
    template class Resampler<complex_t>;

    // ------------------------------------------------------------ demodulators

    void Demod::build(const Settings &n)
    {
        double want = std::min(rate, n.mode == WFM ? 480e3 : 48e3);
        bool fresh = !ready || want != channel_rate, mode = fresh || n.mode != s.mode;
        if (fresh)
        {
            channel_rate = want;
            down = want < rate ? std::make_unique<Resampler<complex_t>>(rate, want, want * .42) : nullptr;
            up = want != AUDIO_RATE ? std::make_unique<Resampler<float>>(want, AUDIO_RATE, std::min(want * .45, 17e3)) : nullptr;
        }
        if (mode)
            carrier = peak = low = soft = 0, tail.clear(), last = complex_t(0, 0);
        if (mode || n.width[n.mode] != s.width[s.mode] || n.pitch != s.pitch)
        {
            float lo, hi;
            n.passband(lo, hi);
            float edge = channel_rate * .45;
            lo = std::max(lo, -edge), hi = std::min(hi, edge);
            double w = std::max(hi - lo, 50.f), mid = (hi + lo) / 2;
            auto h = lowpass(channel_rate, w / 2, std::max(w * .15, 100.));
            channel_taps.resize(h.size());
            for (int i = 0; i < (int)h.size(); i++) // filter taps run backwards in a dot product, hence the sign
                channel_taps[i] = h[i] * std::exp(lv_32fc_t(0, -2 * M_PI * mid / channel_rate * (i - (int)h.size() / 2)));
            double top = n.mode == WFM ? 15000 : n.mode == NFM ? std::min(w / 2, 5000.) : n.mode == CW ? n.pitch + w / 2 : std::max(fabs(lo), fabs(hi));
            audio_taps = lowpass(AUDIO_RATE, std::min(top * 1.05, 20e3), std::max(top * .2, 200.));
        }
        s = n;
        ready = true;
    }

    void Demod::process(const Settings &n, const complex_t *in, int count, std::vector<float> &audio)
    {
        build(n);
        // Bring the chosen frequency to zero, then keep only a narrow slice of the band.
        mixed.resize(count);
        double turn = -2 * M_PI * s.offset / rate;
        lv_32fc_t inc(cos(turn), sin(turn));
        volk_32fc_s32fc_x2_rotator2_32fc((lv_32fc_t *)mixed.data(), (const lv_32fc_t *)in, &inc, &phase, count);
        static thread_local std::vector<complex_t> slice;
        if (down)
            down->process(mixed.data(), count, slice);
        else
            slice = mixed;
        narrow.insert(narrow.end(), slice.begin(), slice.end());

        int taps = channel_taps.size(), out = std::max(0, (int)narrow.size() - taps + 1);
        base.resize(out);
        float dt = 1 / channel_rate, k_power = 1 - expf(-dt / .02f), k_carrier = 1 - expf(-dt / .15f), k_up = 1 - expf(-dt / .004f), k_down = 1 - expf(-dt / .6f), ramp = dt / .005f;
        float shut = powf(10, (s.squelch - 2) / 10), pass = powf(10, s.squelch / 10);
        float deviation = channel_rate / (2 * M_PI * (s.mode == WFM ? std::min(s.width[WFM], 180e3f) * .5 : s.width[s.mode] * .35)); // a wide filter must not make stations quieter
        for (int i = 0; i < out; i++)
        {
            lv_32fc_t y;
            volk_32fc_x2_dot_prod_32fc(&y, (const lv_32fc_t *)&narrow[i], channel_taps.data(), taps);
            float mag2 = std::norm(y), v;
            power += (mag2 - power) * k_power;
            switch (s.mode)
            {
            case NFM:
            case WFM:
            {
                lv_32fc_t d = y * std::conj(lv_32fc_t(last.real, last.imag));
                v = atan2f(d.imag(), d.real()) * deviation;
                last = complex_t(y.real(), y.imag());
                break;
            }
            case AM:
            {
                float m = sqrtf(mag2);
                if (carrier == 0)
                    carrier = m;
                carrier += (m - carrier) * k_carrier;
                v = (m - carrier) / std::max(carrier, 1e-7f) * .7f;
                break;
            }
            default:
                if (s.mode == CW)
                {
                    tone = fmod(tone + 2 * M_PI * s.pitch / channel_rate, 2 * M_PI);
                    v = y.real() * cosf(tone) - y.imag() * sinf(tone);
                }
                else
                    v = y.real();
                float m = sqrtf(mag2); // even out loud and quiet stations
                peak += (m - peak) * (m > peak ? k_up : k_down);
                v *= .4f / std::max(peak, 1e-7f);
            }
            open = s.squelch <= SQUELCH_OFF || power > (open ? shut : pass);
            gate = std::clamp(gate + (open ? ramp : -ramp), 0.f, 1.f);
            base[i] = v * gate;
        }
        narrow.erase(narrow.begin(), narrow.begin() + out);
        level = 10 * log10f(power + 1e-15f);
        hearing = open;

        static thread_local std::vector<float> wide;
        if (up)
            up->process(base.data(), out, wide);
        else
            wide = base;
        tail.insert(tail.end(), wide.begin(), wide.end());
        taps = audio_taps.size(), out = std::max(0, (int)tail.size() - taps + 1);
        audio.resize(out);
        float k_low = 1 - expf(-2 * M_PI * (s.mode == NFM ? 120 : 20) / AUDIO_RATE), k_soft = s.mode == WFM && s.deemphasis ? 1 - expf(-1e6f / (s.deemphasis * AUDIO_RATE)) : 1;
        for (int i = 0; i < out; i++)
        {
            float v;
            dot(&v, &tail[i], audio_taps.data(), taps);
            soft += (v - soft) * k_soft;
            low += (soft - low) * k_low; // removes hum and any constant offset
            audio[i] = std::clamp(soft - low, -1.f, 1.f);
        }
        tail.erase(tail.begin(), tail.begin() + out);
    }

    // ------------------------------------------------------------ sound card

    namespace
    {
        std::mutex mtx;
        std::string problem;
        std::atomic<float> volume{.5f};

        // Playback runs on its own thread, so a slow sound server never holds up the radio.
        class Speaker
        {
            std::deque<float> q;
            std::mutex m;
            std::condition_variable cv;
            size_t cushion = AUDIO_RATE / 15;
            bool run = true;
            std::thread th{[this] { work(); }};

            void work()
            {
                pa_sample_spec f{PA_SAMPLE_S16LE, AUDIO_RATE, 1};
                pa_buffer_attr b{(uint32_t)-1, AUDIO_RATE / 10 * 2, (uint32_t)-1, (uint32_t)-1, (uint32_t)-1};
                int err = 0;
                pa_simple *out = pa_simple_new(nullptr, "Passband", PA_STREAM_PLAYBACK, nullptr, "Radio", &f, nullptr, &b, &err);
                if (!out)
                {
                    logger->error("Could not open the sound output: %s", pa_strerror(err));
                    std::lock_guard<std::mutex> g(mtx);
                    problem = pa_strerror(err);
                    return;
                }
                bool starved = true;
                float vol = 0;
                std::vector<int16_t> pcm(AUDIO_RATE / 100);
                while (true)
                {
                    {
                        std::unique_lock<std::mutex> l(m);
                        cv.wait(l, [&] { return !run || q.size() >= (starved ? std::max(cushion, pcm.size()) : pcm.size()); });
                        if (!run)
                            break;
                        for (int16_t &s : pcm)
                        {
                            vol += (volume - vol) * .002f;
                            s = q.front() * vol * 32000;
                            q.pop_front();
                        }
                        starved = q.size() < pcm.size();
                    }
                    if (pa_simple_write(out, pcm.data(), pcm.size() * 2, &err) < 0)
                    {
                        logger->error("Sound output stopped: %s", pa_strerror(err));
                        std::lock_guard<std::mutex> g(mtx);
                        problem = pa_strerror(err);
                        break;
                    }
                }
                pa_simple_free(out);
            }

        public:
            void push(const std::vector<float> &a)
            {
                std::lock_guard<std::mutex> l(m);
                cushion = std::max<size_t>(AUDIO_RATE / 15, a.size() * 3 / 2);
                q.insert(q.end(), a.begin(), a.end());
                if (q.size() > cushion * 2 + AUDIO_RATE / 4) // the radio's clock runs a little faster than the sound card's
                    q.erase(q.begin(), q.end() - cushion);
                cv.notify_one();
            }
            ~Speaker()
            {
                {
                    std::lock_guard<std::mutex> l(m);
                    run = false;
                }
                cv.notify_one();
                th.join();
            }
        };

        struct Receiver
        {
            std::shared_ptr<dsp::SplitterBlock> splitter;
            std::shared_ptr<dsp::stream<complex_t>> in;
            double rate;
            Demod demod;
            Speaker speaker;
            std::thread th;
            Receiver(std::shared_ptr<dsp::SplitterBlock> s, double r) : splitter(s), rate(r), demod(r) {}
        };
        std::unique_ptr<Receiver> rx;
        Settings current;
    }

    void start(std::shared_ptr<dsp::SplitterBlock> from, double samplerate)
    {
        stop();
        {
            std::lock_guard<std::mutex> g(mtx);
            problem.clear();
        }
        rx = std::make_unique<Receiver>(from, samplerate);
        from->add_output("listen");
        from->reset_output("listen");
        rx->in = from->get_output("listen");
        rx->th = std::thread([r = rx.get()] {
            std::vector<float> audio;
            while (true)
            {
                int n = r->in->read();
                if (n < 0)
                    break;
                Settings s;
                {
                    std::lock_guard<std::mutex> g(mtx);
                    s = current;
                }
                r->demod.process(s, r->in->readBuf, n, audio);
                r->in->flush();
                r->speaker.push(audio);
            }
        });
        from->set_enabled("listen", true);
    }

    void stop()
    {
        if (!rx)
            return;
        rx->splitter->set_enabled("listen", false); // while the thread still reads, or the splitter could wait forever
        rx->in->stopReader();
        rx->th.join();
        rx.reset();
    }

    bool running() { return rx != nullptr; }
    double samplerate() { return rx ? rx->rate : 0; }
    void set(const Settings &s)
    {
        std::lock_guard<std::mutex> g(mtx);
        current = s;
    }
    void set_volume(float v) { volume = v * v; } // closer to how loudness is heard
    float level() { return rx ? rx->demod.level.load() : -150; }
    bool hearing() { return rx && rx->demod.hearing; }
    std::string error()
    {
        std::lock_guard<std::mutex> g(mtx);
        return problem;
    }
}
