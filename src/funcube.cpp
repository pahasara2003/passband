#include "funcube.h"
#include "kit.h"
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include "common/codings/randomization.h"
#include "core/config.h"
#include "core/pipeline.h"
#include "core/plugin.h"
#include "core/style.h"
#include "modules/demod/module_demod_base.h"
extern "C"
{
#include "libs/correct/correct.h"
}

namespace satdump
{
    void parsePipelines(); // exported by SatDump but not in its headers
}

namespace funcube
{
    using cf = std::complex<float>;

    // ------------------------------------------------------------ error correction

    static const char SYNC[] = "11111110000111011110010110010010000001000100110001011101011011000";

    // K=7, rate 1/2, polynomials 0x4f and inverted 0x6d; starts and ends in state 0.
    static void viterbi(const float *in, uint8_t *bytes)
    {
        constexpr int BITS = 2566;
        static thread_local uint64_t from[BITS];
        float m[64], n[64];
        std::fill(m, m + 64, -1e9f);
        m[0] = 0;
        for (int t = 0; t < BITS; t++)
        {
            float a = in[2 * t], b = -in[2 * t + 1];
            from[t] = 0;
            for (int s = 0; s < 64; s++) // s: newest six bits, newest lowest
            {
                float best = -1e30f;
                for (int old = 0; old < 2; old++)
                {
                    int reg = s | old << 6;
                    float v = m[reg >> 1] + (__builtin_parity(reg & 0x4f) ? a : -a) + (__builtin_parity(reg & 0x6d) ? b : -b);
                    if (v > best)
                    {
                        best = v;
                        from[t] = (from[t] & ~(1ull << s)) | (uint64_t)old << s;
                    }
                }
                n[s] = best;
            }
            memcpy(m, n, sizeof m);
        }
        memset(bytes, 0, 320);
        for (int t = BITS - 1, s = 0; t >= 0; t--)
        {
            if (t < 2560 && (s & 1))
                bytes[t / 8] |= 0x80 >> t % 8;
            s = (s | (from[t] >> s & 1) << 6) >> 1;
        }
    }

    bool decode_block(const float *soft, uint8_t *frame, int &corrected)
    {
        float coded[5132];
        for (int i = 0; i < 5132; i++)
            coded[i] = soft[80 * ((i + 65) % 65) + (i + 65) / 65];
        uint8_t bytes[320];
        viterbi(coded, bytes);
        derand_ccsds(bytes, 320);
        static correct_reed_solomon *rs = correct_reed_solomon_create(correct_rs_primitive_polynomial_ccsds, 112, 11, 32);
        corrected = 0;
        for (int j = 0; j < 2; j++)
        {
            uint8_t block[255] = {}, out[255];
            for (int k = 0; k < 160; k++)
                block[95 + k] = bytes[j + 2 * k];
            if (correct_reed_solomon_decode(rs, block, 255, out) != 223)
                return false;
            for (int k = 0; k < 95; k++) // the padding is known, so a "correction" there means a false decode
                if (out[k])
                    return false;
            for (int k = 0; k < 128; k++)
            {
                corrected += out[95 + k] != block[95 + k];
                frame[j + 2 * k] = out[95 + k];
            }
        }
        return true;
    }

    // ------------------------------------------------------------ demodulation

    static void fft(std::vector<cf> &a)
    {
        int n = a.size();
        for (int i = 1, j = 0; i < n; i++)
        {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1)
                j ^= bit;
            j ^= bit;
            if (i < j)
                std::swap(a[i], a[j]);
        }
        static std::vector<cf> w;
        if ((int)w.size() != n / 2)
        {
            w.resize(n / 2);
            for (int i = 0; i < n / 2; i++)
                w[i] = std::polar(1.f, (float)(-2 * M_PI * i / n));
        }
        for (int len = 2; len <= n; len <<= 1)
            for (int i = 0; i < n; i += len)
                for (int k = 0; k < len / 2; k++)
                {
                    cf u = a[i + k], v = a[i + k + len / 2] * w[k * (n / len)];
                    a[i + k] = u + v;
                    a[i + k + len / 2] = u - v;
                }
    }

    Receiver::Receiver() : fft_buf(N), window(N), soft(5200)
    {
        for (int i = 0; i < N; i++)
            window[i] = .5f - .5f * cosf(2 * M_PI * i / N);
        // Root raised cosine, roll-off 0.35, eight symbols long.
        const double a = .35;
        for (int i = -4 * SPS; i <= 4 * SPS; i++)
        {
            double t = (double)i / SPS, v;
            if (i == 0)
                v = 1 + a * (4 / M_PI - 1);
            else if (fabs(fabs(4 * a * t) - 1) < 1e-9)
                v = a / sqrt(2) * ((1 + 2 / M_PI) * sin(M_PI / 4 / a) + (1 - 2 / M_PI) * cos(M_PI / 4 / a));
            else
                v = (sin(M_PI * t * (1 - a)) + 4 * a * t * cos(M_PI * t * (1 + a))) / (M_PI * t * (1 - 16 * a * a * t * t));
            taps.push_back(v / SPS);
        }
        history.resize(taps.size() * 2);
    }

    void Receiver::push(const cf *in, int n)
    {
        buf.insert(buf.end(), in, in + n);
        size_t used = 0;
        while (buf.size() - used >= N)
        {
            for (int i = 0; i < N; i++)
                fft_buf[i] = buf[used + i];
            prev_carrier = carrier;
            bool was = locked;
            estimate();
            if (locked)
                for (int i = 0; i < HOP; i++) // the hop ending at the middle of this window
                    derotate(buf[used + i], was ? prev_carrier + (carrier - prev_carrier) * i / HOP : carrier);
            used += HOP;
        }
        buf.erase(buf.begin(), buf.begin() + used);
    }

    // Squaring removes the data from BPSK and leaves a line at twice the carrier frequency.
    void Receiver::estimate()
    {
        std::vector<cf> x(fft_buf);
        for (int i = 0; i < N; i++)
        {
            fft_buf[i] = x[i] * x[i] * window[i];
            x[i] *= window[i];
        }
        fft(fft_buf);
        std::vector<float> p(N);
        for (int i = 0; i < N; i++)
            p[i] = std::norm(fft_buf[i]);
        std::vector<float> sorted(p);
        std::nth_element(sorted.begin(), sorted.begin() + N / 2, sorted.end());
        float median = sorted[N / 2] + 1e-30f;
        const double bin = (double)RATE / N / 2; // carrier Hz per bin
        auto peak = [&](int k) // refined position, in bins
        {
            float l = p[(k - 1 + N) % N], c = p[k], r = p[(k + 1) % N], d = l - 2 * c + r;
            return k + (d < 0 ? .5 * (l - r) / d : 0);
        };

        if (locked)
        {
            double want = carrier + rate;
            int mid = (int)lround(want / bin), best = -1;
            for (int k = mid - 14; k <= mid + 14; k++)
            {
                int i = (k % N + N) % N;
                if (best < 0 || p[i] > p[best])
                    best = i;
            }
            if (p[best] > 7 * median)
            {
                double err = remainder(peak(best) * bin - want, RATE / 2.);
                carrier = want + .5 * err;
                rate = ImClamp(rate + .08 * err, -12., 12.);
                misses = 0;
                return;
            }
            carrier = want;
            if (++misses < 25)
                return;
            locked = false;
        }

        fft(x);
        std::vector<float> e(N);
        for (int i = 0; i < N; i++)
            e[i] = std::norm(x[i]);
        for (int attempt = 0; attempt < 6; attempt++)
        {
            int best = std::max_element(p.begin(), p.end()) - p.begin();
            if (p[best] < 25 * median)
                return;
            double f = remainder(peak(best) * bin, RATE / 2.);
            // The line is the same for f and f plus half the sample rate; the signal's power tells which.
            auto power = [&](double at, double half) {
                float s = 0;
                for (int k = lround((at - half) * N / RATE); k <= lround((at + half) * N / RATE); k++)
                    s += e[(k % N + N) % N];
                return s;
            };
            double other = f > 0 ? f - RATE / 2. : f + RATE / 2.;
            if (power(other, 500) > power(f, 500))
                f = other;
            if (power(f, 15) < .5f * power(f, 500)) // a plain carrier has nearly all its power in one spot
            {
                carrier = f;
                rate = freq = phase = 0;
                misses = 0;
                clock = 0;
                locked = true;
                return;
            }
            for (int k = best - 20; k <= best + 20; k++)
                p[(k + N) % N] = 0;
        }
    }

    void Receiver::derotate(cf x, double f)
    {
        nco = fmod(nco + f / RATE, 1.);
        int T = taps.size();
        hist_at = (hist_at + 1) % T;
        history[hist_at] = history[hist_at + T] = x * std::polar(1.f, (float)(-2 * M_PI * nco));
        cf y = 0;
        for (int i = 0; i < T; i++)
            y += history[hist_at + 1 + i] * taps[i];

        // The power of the filtered signal peaks once per symbol; follow where.
        clock = clock * (1 - 1. / (SPS * 300)) + (double)std::norm(y) * std::polar(1., -2 * M_PI * (count % SPS) / SPS);
        while (next <= count)
        {
            float t = 1 - (float)(count - next);
            symbol(last + (y - last) * t);
            double want = -std::arg(clock) / (2 * M_PI) * SPS;
            next += SPS + .05 * remainder(want - next, SPS);
        }
        last = y;
        count++;
    }

    void Receiver::symbol(cf z)
    {
        level += .01f * (std::abs(z) - level);
        z *= std::polar(1 / std::max(level, 1e-6f), (float)-phase);
        float err = ImClamp(z.real() * z.imag(), -1.f, 1.f);
        freq = ImClamp(freq + .002 * err, -.1, .1);
        phase = remainder(phase + freq + .08 * err, 2 * M_PI);
        if (on_symbol)
            on_symbol(z);
        // Bits are sent as "phase changed or not", so a wrong absolute phase does no harm.
        float s = z.real(), d = std::min(fabsf(s), fabsf(prev_soft)) * (s * prev_soft < 0 ? -1 : 1);
        prev_soft = s;
        soft[soft_at] = d;
        soft_at = (soft_at + 1) % 5200;
        int match = 0;
        for (int i = 0; i < 65; i++)
            match += (soft[(soft_at + 80 * i) % 5200] > 0) == (SYNC[i] == '1');
        if (match < 53 && match > 12)
            return;
        float sign = match > 32 ? 1 : -1, block[5200];
        for (int i = 0; i < 5200; i++)
            block[i] = soft[(soft_at + i) % 5200] * sign;
        uint8_t frame[256];
        int fixed;
        if (decode_block(block, frame, fixed))
        {
            best_sync = std::max(match, 65 - match);
            if (on_frame)
                on_frame(frame, fixed);
        }
    }

    // ------------------------------------------------------------ telemetry

    Packet parse(const uint8_t *f)
    {
        Packet k;
        memcpy(k.raw, f, 256);
        int at = 0;
        auto bits = [&](int n) { unsigned v = 0; while (n--) v = v << 1 | (f[at / 8] >> (7 - at % 8) & 1), at++; return v; };
        const char *group = "";
        auto add = [&](std::string name, const char *format, auto value) {
            char b[64];
            snprintf(b, sizeof b, format, value);
            k.fields.push_back({group, name, b});
        };
        auto yes = [&](std::string name) { k.fields.push_back({group, name, bits(1) ? "yes" : "no"}); };
        int id = bits(2), type = bits(6), ext = 0;
        if (id == 3)
            ext = bits(8);
        const char *names[] = {"FUNcube-1 engineering model", "UKube-1", "AO-73 (FUNcube-1)"};
        k.satellite = id < 3 ? names[id] : ext == 8 ? "EO-88 (Nayif-1)" : ext == 16 ? "JO-97 (JY1Sat)" : "FUNcube family, id " + std::to_string(ext);
        static const char *classic[] = {"HR1", "FM1", "FM2", "FM3", "HR2", "FM4", "FM5", "FM6", "HR3", "FM7", "FM8", "FM9"};
        std::string t = type < 12 ? "WO" + std::to_string(type + 1) : type > 23 ? "?" : id < 3 ? classic[type - 12] : type < 17 ? "HR" + std::to_string(type - 11) : "FM" + std::to_string(type - 16);
        std::string number = t.substr(std::min<size_t>(2, t.size()));
        k.type = t[0] == 'W' ? "Whole orbit " + number + "/12" : t[0] == 'H' ? "High resolution " + number : t[0] == 'F' ? "Fitter message " + number : "Unknown frame";

        bool fc1 = id == 0 || id == 2, nayif = id == 3 && ext == 8;
        const char *panel[] = {"X", "Y", "Z"};
        if (fc1 || nayif)
        {
            group = "Power";
            for (auto p : panel)
                add(std::string("Solar voltage ") + p, "%u mV", bits(fc1 ? 16 : 14));
            if (fc1)
            {
                add("Solar current", "%u mA", bits(16));
                add("Battery", "%u mV", bits(16));
                add("System current", "%u mA", bits(16));
                add("Reboots", "%u", bits(16));
                add("Software errors", "%u", bits(16));
            }
            else
            {
                add("Battery", "%u mV", bits(14));
                for (auto p : panel)
                    add(std::string("Solar current ") + p, "%u mA", bits(10));
                add("Solar current total", "%u mA", bits(10));
                add("System current", "%u mA", bits(10));
                add("Reboots", "%u", bits(8));
            }
            for (int i = 1; i <= 3; i++)
                add("Converter temp " + std::to_string(i), "%d \u00b0C", (int)(int8_t)bits(8));
            add("Battery temp", "%d \u00b0C", (int)(int8_t)bits(8));
            add("Latch-ups 5 V", "%u", bits(8));
            add(fc1 ? "Latch-ups 3.3 V" : "5 V channel current", "%u", bits(8));
            add("Reset cause", "%u", bits(fc1 ? 8 : 4));
            add("Solar tracking mode", "%u", bits(fc1 ? 8 : 4));
            if (nayif)
            {
                group = "Attitude control";
                static const char *modes[] = {"idle", "self test", "detumble", "?"};
                k.fields.push_back({group, "Mode", modes[bits(2)]});
                add("Error code", "%u", bits(3));
                add("Configuration set", "%u", bits(1));
                add("Controller temp", "%d \u00b0C", (int)(int8_t)bits(8));
            }
            group = "Sun and structure";
            for (int i = 1; i <= (fc1 ? 3 : 6); i++)
                add("Sun sensor " + std::to_string(i), "%u", bits(10));
            if (fc1)
            {
                add("Panel temp X+", "%.1f \u00b0C", -.2073 * bits(10) + 158.239);
                add("Panel temp X-", "%.1f \u00b0C", -.2083 * bits(10) + 159.227);
                add("Panel temp Y+", "%.1f \u00b0C", -.2076 * bits(10) + 158.656);
                add("Panel temp Y-", "%.1f \u00b0C", -.2087 * bits(10) + 159.045);
            }
            add("3.3 V rail", "%u mV", bits(10) * 4);
            add(fc1 ? "3.3 V current" : "Controller uptime", fc1 ? "%u mA" : "%u s", bits(fc1 ? 10 : 20));
            add("5 V rail", "%u mV", bits(10) * 6);
            group = "Radio";
            add("Receiver doppler", "%u", bits(8));
            add("Receiver signal", "%u", bits(8));
            add("Radio temp", "%.1f \u00b0C", -.857 * bits(8) + 193.672);
            add("Receiver current", "%.1f mA", .636 * bits(8));
            add("Transmitter 3.3 V", "%.1f mA", .636 * bits(8));
            add("Transmitter 5 V", "%.1f mA", 1.272 * bits(8));
            add("Reflected power", "%.1f mW", 5e-3 * pow(bits(8), 2.0629));
            add("Forward power", "%.1f mW", 5e-3 * pow(bits(8), 2.0629));
            add("Amplifier temp (raw)", "%u", bits(8));
            add("Amplifier current", "%.1f mA", .5496 * bits(8) + 2.5435);
            group = "Antennas";
            add("Temp A (raw)", "%u", bits(8));
            add("Temp B (raw)", "%u", bits(8));
            for (int i = 1; i <= 4; i++)
                yes("Antenna " + std::to_string(i) + " open");
            group = "Software";
            k.sequence = bits(24);
            add("Sequence number", "%ld", k.sequence);
            add("Commands received", "%u", bits(6));
            add("Last command", "%u", bits(5));
            yes("Last command worked");
            at += 7; // validity of each subsystem's data
            yes("In eclipse");
            yes("Safe mode");
            yes("Hardware ABF");
            yes("Software ABF");
            yes("Waiting to deploy");
        }
        if (t[0] == 'F')
            for (int i = 56; i < 256 && f[i]; i++)
                k.message += f[i] >= 32 && f[i] < 127 ? (char)f[i] : ' ';
        return k;
    }

    // ------------------------------------------------------------ SatDump module

    static std::mutex latest_mtx;
    static Packet latest;
    static std::map<std::string, std::string> messages; // fitter texts seen so far, by slot
    static std::atomic<int> receivers{0}, frames{0};

    class Module : public demod::BaseDemodModule
    {
        Receiver rx;
        std::vector<complex_t> symbols;

    public:
        Module(std::string in, std::string out, nlohmann::json p) : BaseDemodModule(in, out, p)
        {
            name = "FUNcube Demodulator";
            show_freq = true;
            d_symbolrate = 1200;
            MIN_SPS = MAX_SPS = Receiver::SPS;
        }
        void init() override { initb(); }
        std::vector<ModuleDataType> getOutputTypes() override { return {DATA_FILE}; }

        void process() override
        {
            filesize = input_data_type == DATA_FILE ? file_source->getFilesize() : 0;
            std::string frm = d_output_file_hint + ".frm", txt = d_output_file_hint + "_telemetry.txt";
            data_out.open(frm, std::ios::binary);
            std::ofstream report(txt);
            d_output_files.push_back(frm);
            {
                std::lock_guard<std::mutex> g(latest_mtx);
                latest = {};
                messages.clear();
            }
            frames = 0;
            receivers++;
            rx.on_symbol = [&](std::complex<float> z) { symbols.push_back(complex_t(z.real(), z.imag())); };
            rx.on_frame = [&](const uint8_t *f, int fixed)
            {
                data_out.write((const char *)f, 256);
                data_out.flush();
                Packet p = parse(f);
                p.corrected = fixed;
                frames++;
                report << "== " << p.satellite << ", " << p.type << "\n";
                for (auto &x : p.fields)
                    report << x.group << " / " << x.name << ": " << x.value << "\n";
                if (!p.message.empty())
                    report << "Message: " << p.message << "\n";
                report << std::endl;
                logger->info("FUNcube frame %d: %s, %s, %d bytes corrected", frames.load(), p.satellite.c_str(), p.type.c_str(), fixed);
                std::lock_guard<std::mutex> g(latest_mtx);
                if (!p.message.empty())
                    messages[p.type] = p.message;
                latest = p;
            };
            start();
            auto take = [&](const complex_t *d, int n)
            {
                symbols.clear();
                rx.push((const std::complex<float> *)d, n);
                display_freq = rx.carrier;
                if (symbols.size())
                {
                    constellation.pushComplex(symbols.data(), symbols.size());
                    snr_estimator.update(symbols.data(), symbols.size());
                }
                snr = rx.locked ? snr_estimator.snr() : 0;
                peak_snr = std::max(snr, peak_snr);
                module_stats["snr"] = snr;
                module_stats["peak_snr"] = peak_snr;
                module_stats["freq"] = display_freq;
                module_stats["frames"] = frames.load();
            };
            while (demod_should_run())
            {
                int n = agc->output_stream->read();
                if (n > 0)
                    take(agc->output_stream->readBuf, n);
                agc->output_stream->flush();
                if (input_data_type == DATA_FILE)
                    progress = file_source->getPosition();
            }
            std::vector<complex_t> tail(Receiver::RATE / 2, complex_t(0, 0)); // push the last frame through the filters
            take(tail.data(), tail.size());
            receivers--;
            logger->info("FUNcube: %d frames decoded", frames.load());
            data_out.close();
            if (input_data_type == DATA_FILE)
                stop();
        }
        void stop() override
        {
            BaseDemodModule::stop();
            agc->output_stream->stopReader();
        }

        void drawUI(bool window) override
        {
            ImGui::Begin(name.c_str(), NULL, window ? 0 : NOWINDOW_FLAGS);
            ImGui::BeginGroup();
            constellation.draw();
            ImGui::EndGroup();
            ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::Button("Signal", {200 * ui_scale, 20 * ui_scale});
            ImGui::Text("Carrier : ");
            ImGui::SameLine();
            if (rx.locked)
                ImGui::TextColored(style::theme.orange, "%+.1f Hz", rx.carrier);
            else
                ImGui::TextColored(style::theme.red, "searching");
            snr_plot.draw(snr, peak_snr);
            ImGui::EndGroup();
            ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::Button("Frames", {200 * ui_scale, 20 * ui_scale});
            ImGui::Text("Decoded   : ");
            ImGui::SameLine();
            ImGui::TextColored(frames ? style::theme.green : style::theme.red, "%d", frames.load());
            {
                std::lock_guard<std::mutex> g(latest_mtx);
                if (frames)
                {
                    ImGui::Text("Corrected : %d bytes", latest.corrected);
                    ImGui::Text("Sync      : %d / 65", rx.best_sync);
                    ImGui::TextUnformatted(latest.type.c_str());
                }
                else
                    ImGui::TextDisabled("One every 5 seconds");
            }
            ImGui::EndGroup();
            if (!streamingInput)
                ImGui::ProgressBar((double)progress / std::max<double>(filesize, 1), ImVec2(ImGui::GetContentRegionAvail().x, 20 * ui_scale));
            drawStopButton();
            ImGui::End();
        }

        static std::string getID() { return "funcube_demod"; }
        std::string getIDM() override { return getID(); }
        static std::vector<std::string> getParameters() { return BaseDemodModule::getParameters(); }
        static std::shared_ptr<ProcessingModule> getInstance(std::string in, std::string out, nlohmann::json p) { return std::make_shared<Module>(in, out, p); }
    };

    void register_module()
    {
        satdump::eventBus->register_handler<RegisterModulesEvent>([](const RegisterModulesEvent &e) { REGISTER_MODULE_EXTERNAL(e.modules_registry, Module); });
    }

    void register_pipeline()
    {
        auto j = nlohmann::ordered_json::parse(R"J({
            "name": "FUNcube (AO-73, EO-88, JO-97, UKube-1)",
            "live": true,
            "live_cfg": [[1, 0]],
            "frequencies": [["AO-73 FUNcube-1", 145935000], ["EO-88 Nayif-1", 145940000], ["JO-97 JY1Sat", 145840000], ["UKube-1", 145840000]],
            "parameters": {},
            "work": {"baseband": {}, "frm": {"funcube_demod": {}}}
        })J");
        satdump::pipelines_system_json["funcube_telemetry"] = j;
        if (!satdump::pipelines_json.contains("funcube_telemetry"))
            satdump::pipelines_json["funcube_telemetry"] = j;
        satdump::parsePipelines();
    }

    bool running() { return receivers > 0; }
    bool active() { return running() || frames > 0; }
    void dismiss() { frames = 0; }
    std::string note()
    {
        std::lock_guard<std::mutex> g(latest_mtx);
        return frames ? latest.satellite : running() ? "listening" : "";
    }

    void draw()
    {
        std::lock_guard<std::mutex> g(latest_mtx);
        if (!frames)
        {
            kit::art_satellite(ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail(), "Listening for a frame", "Each one takes about five seconds");
            return;
        }
        ImGui::TextColored(ImColor(kit::LIME), "%s", latest.type.c_str());
        ImGui::BeginChild("##fields");
        for (auto &m : messages)
        {
            kit::gap();
            ImGui::TextColored(ImColor(kit::PINK), "%s", m.first.c_str());
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(m.second.c_str());
            ImGui::PopTextWrapPos();
        }
        if (latest.fields.empty())
        {
            kit::gap();
            ImGui::TextDisabled("This satellite's value layout is not public.");
            ImGui::TextDisabled("The frames are saved to disk.");
        }
        const char *group = "";
        static const ImU32 tint[] = {kit::SKY, kit::ORANGE, kit::VIOLET, kit::PINK, kit::LIME};
        int color = 0;
        for (auto &x : latest.fields)
        {
            if (strcmp(group, x.group))
            {
                kit::gap();
                ImGui::TextColored(ImColor(tint[color++ % 5]), "%s", group = x.group);
            }
            ImGui::TextColored(ImColor(kit::DIM), "%s", x.name.c_str());
            ImGui::SameLine(26 * UW);
            ImGui::TextUnformatted(x.value.c_str());
        }
        ImGui::EndChild();
    }
}
