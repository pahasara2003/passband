// Passband's own screens. SatDump supplies the engine, the controls and the data; where things go
// and how they look is decided here.
#include "kit.h"
#include "funcube.h"
#include "listen.h"
#include "adsb.h"
#include "pages.h"
#include <any>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <dlfcn.h>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include "core/config.h"
#include "init.h"
#include "core/opencl.h"
#include "core/style.h"
#include "resources.h"
#include "products/products.h"
// The screens' state is private in SatDump's classes and has no accessors.
#define private public
#define protected public
#include "common/dsp_source_sink/file_source.h"
#include "main_ui.h"
#include "status_logger_sink.h"
#undef private
#undef protected
#include "common/utils.h"
#include "common/widgets/frequency_input.h"
#include "common/widgets/json_editor.h"
#include "common/tracking/tle.h"
#include "imgui/imgui_stdlib.h"
#include "libs/ctpl/ctpl_stl.h"
#include "imgui_notify/imgui_notify.h"
#include "notify_logger_sink.h"
#include "processing.h"
#include "viewer/image_handler.h"
#include <algorithm>
#include <ctime>
#include <filesystem>

using namespace kit;

namespace satdump
{
    extern std::vector<std::shared_ptr<Application>> other_apps;
    extern std::shared_ptr<NotifyLoggerSink> notify_logger_sink;
    extern std::shared_ptr<StatusLoggerSink> status_logger_sink;
    namespace offline
    {
        extern std::unique_ptr<PipelineUISelector> pipeline_selector;
        extern widgets::TimedMessage error_message;
    }
    namespace settings
    {
        using Params = std::vector<std::pair<std::string, satdump::params::EditableParameter>>;
        extern Params settings_user_interface, settings_general, settings_output_directories;
        extern int opencl_devices_id, selected_theme;
        extern std::string opencl_devices_str, themes_str;
        extern std::vector<opencl::OCLDevice> opencl_devices_enum;
        extern std::vector<std::string> themes;
        extern bool tles_are_update, show_imgui_demo, advanced_mode;
        extern widgets::TimedMessage saved_message;
    }
}
using namespace satdump;

// ---------------------------------------------------------------- spectrum

namespace
{
    struct Trace
    {
        std::vector<float> peak;
        int used = 0;
    };
    std::map<void *, Trace> traces;

    std::string mhz(double hz, int digits = 3)
    {
        char b[40];
        snprintf(b, sizeof b, "%.*f", digits, hz / 1e6);
        return b;
    }
}

void widgets::FFTPlot::draw(ImVec2 size)
{
    std::lock_guard<std::mutex> g(work_mutex);
    ImDrawList *l = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos(), e = p + size;
    bool small = size.y < 6 * UH, scale = !small && enable_freq_scale && bandwidth != 0 && frequency != 0;
    float bottom = scale ? e.y - UH : e.y;
    int n = std::max(1, (int)(size.x / 1.5f));
    float inv = 1 / std::max(scale_max - scale_min, .001f);
    auto y_of = [&](float v) { return bottom - ImClamp((v - scale_min) * inv, 0.f, 1.f) * (bottom - p.y); };
    l->AddRectFilled(p, ImVec2(e.x, bottom), style::theme.plot_bg);

    std::vector<float> v(n);
    double per = (double)values_size / n;
    for (int i = 0; i < n; i++)
    {
        int a = i * per, b = std::min<int>(std::max<int>(a + 1, (i + 1) * per), values_size);
        v[i] = -INFINITY;
        for (int k = a; k < b; k++)
            v[i] = std::max(v[i], values[k]);
        if (!std::isfinite(v[i]))
            v[i] = scale_min;
    }
    float w = size.x / n;
    ImU32 line = ImGui::GetColorU32(ImGuiCol_PlotLines), strong = (line & 0xffffff) | 0x70000000, faint = (line & 0xffffff) | 0x06000000;
    for (int i = 0; i < n; i++)
        l->AddRectFilledMultiColor(ImVec2(p.x + i * w, y_of(v[i])), ImVec2(p.x + (i + 1) * w, bottom), strong, strong, faint, faint);
    int rows = small ? 0 : std::clamp((int)((bottom - p.y) / UH / 3), 2, 8);
    for (int i = 1; i <= rows; i++)
    {
        float y = p.y + floorf((bottom - p.y) * i / (rows + 1) / UH) * UH + UH / 2;
        l->AddRectFilled(ImVec2(p.x + 6 * UW, y), ImVec2(e.x, y + 1), IM_COL32(255, 255, 255, 22));
        char b[16];
        snprintf(b, sizeof b, "%4d", (int)roundf(scale_max - (y - p.y) / (bottom - p.y) * (scale_max - scale_min)));
        text(l, ImVec2(p.x, y - UH / 2), DIM, b);
    }
    if (!small)
    {
        Trace &t = traces[this];
        if ((int)t.peak.size() != n)
            t.peak = v;
        for (int i = 0; i < n; i++)
            t.peak[i] = std::max(v[i], t.peak[i] - ImGui::GetIO().DeltaTime * (scale_max - scale_min) * .2f);
        for (int i = 1; i < n; i++)
            l->AddLine(ImVec2(p.x + (i - .5f) * w, y_of(t.peak[i - 1])), ImVec2(p.x + (i + .5f) * w, y_of(t.peak[i])), IM_COL32(255, 64, 150, 110), 1);
    }
    for (int i = 1; i < n; i++)
        l->AddLine(ImVec2(p.x + (i - .5f) * w, y_of(v[i - 1])), ImVec2(p.x + (i + .5f) * w, y_of(v[i])), line, 1.3f);

    auto x_of = [&](double f) { return p.x + (float)((f - frequency) / bandwidth + .5) * size.x; };
    if (scale)
    {
        l->AddRectFilled(ImVec2(p.x, bottom), e, ImGui::GetColorU32(ImGuiCol_WindowBg));
        // The smallest round step whose labels still have room, with unlabelled ticks between them.
        double room = bandwidth / size.x * (ImGui::CalcTextSize(mhz(frequency + bandwidth / 2).c_str()).x + 3 * UW);
        double step = pow(10, floor(log10(room))), lead = step >= room ? 1 : step * 2 >= room ? 2 : step * 5 >= room ? 5 : 10;
        step *= lead;
        int parts = lead == 2 ? 4 : 5;
        for (double k = ceil((frequency - bandwidth / 2) / step * parts), end = (frequency + bandwidth / 2) / step * parts; k < end; k++)
        {
            bool major = fmod(k, parts) == 0;
            float x = x_of(k * step / parts);
            l->AddRectFilled(ImVec2(x, p.y), ImVec2(x + 1, bottom), IM_COL32(255, 255, 255, major ? 26 : 9));
            l->AddRectFilled(ImVec2(x, bottom - (major ? .5f : .25f) * UH), ImVec2(x + 1, bottom), IM_COL32(255, 255, 255, major ? 190 : 110));
        }
        for (double f = ceil((frequency - bandwidth / 2) / step) * step; f < frequency + bandwidth / 2; f += step)
        {
            float x = x_of(f);
            std::string s = mhz(f);
            float tw = ImGui::CalcTextSize(s.c_str()).x;
            if (x - tw / 2 >= p.x && x + tw / 2 <= e.x)
                text(l, ImVec2(x - tw / 2, bottom), DIM, s.c_str());
        }
        float x = x_of(frequency);
        l->AddRectFilled(ImVec2(x, p.y), ImVec2(x + 1.2f, bottom), IM_COL32(255, 128, 0, 150));
        if (actual_sdr_freq != -1)
            text(l, ImVec2(x + UW, p.y), DIM, ("radio at " + mhz(actual_sdr_freq)).c_str());
    }
    if (bandwidth != 0 && frequency != 0)
        for (auto &vfo : vfo_freqs)
        {
            float x = x_of(vfo.second);
            if (x < p.x || x > e.x)
                continue;
            l->AddRectFilled(ImVec2(x - 1, p.y), ImVec2(x + 1, bottom), IM_COL32(172, 84, 255, 220));
            text(l, ImVec2(std::min(x + UW, e.x - ImGui::CalcTextSize(vfo.first.c_str()).x), p.y), VIOLET, vfo.first.c_str());
        }
    deck::mark_graph(l, ImRect(p, ImVec2(e.x, bottom)));
    ImGui::Dummy(size);
}

// Without a picture yet, SatDump would lay overlays on nothing and warn about every map point.
void satdump::ImageViewerHandler::updateImage()
{
    static auto orig = (void (*)(ImageViewerHandler *))dlsym(RTLD_NEXT, "_ZN7satdump18ImageViewerHandler11updateImageEv");
    if (select_image_id != 0 || rgb_image.size())
        orig(this);
}

// SatDump's waterfall has fewer dots than the screen; this one has a dot for every pixel.
void widgets::WaterfallPlot::draw(ImVec2 size, bool active)
{
    {
        std::lock_guard<std::mutex> g(work_mtx);
        if (!texture_id)
        {
            texture_id = makeImageTexture();
            if ((int)palette.size() != resolution)
                set_palette(colormaps::loadMap(resources::getResourcePath("waterfall/classic.json")), false);
        }
        if (active || !raw_img_buffer)
        {
            curr_width = std::max(1.f, roundf(size.x / UW * (term::kitty ? term::cell_w : 1)));
            curr_height = std::max(1.f, roundf(size.y / UH * (term::kitty ? term::cell_h : 2)));
        }
        if (!raw_img_buffer || last_curr_width != curr_width || last_curr_height != curr_height)
        {
            if (last_curr_width != curr_width) // old lines no longer fit
            {
                free(raw_img_buffer);
                raw_img_buffer = nullptr;
                last_curr_width = last_curr_height = 0;
            }
            need_update = buffer_alloc((size_t)curr_width * curr_height * sizeof(uint32_t));
        }
        if (need_update && raw_img_buffer)
            updateImageTexture(texture_id, raw_img_buffer, curr_width, curr_height);
        need_update = false;
    }
    ImGui::Image((void *)(intptr_t)texture_id, size);
}

void widgets::WaterfallPlot::push_fft(float *values)
{
    std::lock_guard<std::mutex> g(work_mtx);
    if (!texture_id || !raw_img_buffer || waterfall_i++ % std::max(waterfall_i_mod, 1))
        return;
    memmove(raw_img_buffer + curr_width, raw_img_buffer, (size_t)curr_width * (curr_height - 1) * sizeof(uint32_t));
    double per = (double)fft_size / curr_width;
    float gain = resolution / std::max(fabsf(scale_max - scale_min), .001f);
    for (int i = 0; i < curr_width; i++)
    {
        float v;
        if (per <= 1) // fewer values than pixels
        {
            double at = ImClamp((i + .5) * per - .5, 0., fft_size - 1.);
            int k = at, n = std::min(k + 1, fft_size - 1);
            v = values[k] + (values[n] - values[k]) * (at - k);
        }
        else // the average smooths the noise; the peak keeps thin signals visible
        {
            int a = i * per, b = std::min(std::max(a + 1, (int)((i + 1) * per)), fft_size);
            float sum = 0, top = -INFINITY;
            for (int k = a; k < b; k++)
                sum += values[k], top = std::max(top, values[k]);
            v = std::max(sum / (b - a), top - 3);
        }
        float c = (v - scale_min) * gain;
        raw_img_buffer[i] = palette[c > 0 ? (int)std::min(c, resolution - 1.f) : 0]; // also takes care of NaN
    }
    need_update = true;
}

// ---------------------------------------------------------------- pieces shared by the screens

namespace
{
    int page = 1;
    enum
    {
        RADIO,
        LISTEN,
        DECODE,
        VIEW,
        RECORD,
        TRACK,
        VFOS
    };
    int side = DECODE;

    // Decoder modules bring their own window. Give each one a card and lay the cards out in a grid.
    void module_grid(std::vector<std::shared_ptr<ProcessingModule>> mods, ImVec2 pos, ImVec2 size)
    {
        static std::map<ProcessingModule *, std::string> names;
        int n = mods.size();
        if (!n)
            return;
        int fit = std::max(1, (int)(size.x / (50 * UW))), cols = std::min(n, fit), rows = (n + cols - 1) / cols;
        if (size.y / rows < 11 * UH) // too little height to stack them: show one, with tabs for the others
        {
            static int which = 0;
            which = std::min(which, n - 1);
            std::vector<std::string> ids;
            std::vector<const char *> labels;
            for (auto &m : mods)
                ids.push_back(names[m.get()].empty() ? m->getIDM() : names[m.get()]);
            for (auto &x : ids)
            {
                std::replace(x.begin(), x.end(), '_', ' ');
                labels.push_back(x.c_str());
            }
            ImGui::SetCursorScreenPos(pos + cells(1, 0));
            ImGui::BeginChild("##moduletabs", ImVec2(size.x - 2 * UW, 2 * UH));
            tabs("##modules", labels.data(), n, which, PINK);
            ImGui::EndChild();
            std::vector<std::shared_ptr<ProcessingModule>> one = {mods[which]};
            module_grid(one, pos + cells(0, 2), size - cells(0, 2));
            return;
        }
        static const ImU32 tint[] = {PINK, SKY, ORANGE, VIOLET};
        if (names.size() > 32)
            names.clear();
        for (int i = 0; i < n; i++)
        {
            int c = i % cols, r = i / cols, in_row = r == rows - 1 ? n - r * cols : cols;
            float x0 = floorf(size.x * c / in_row / UW) * UW, x1 = floorf(size.x * (c + 1) / in_row / UW) * UW;
            float y0 = floorf(size.y * r / rows / UH) * UH, y1 = floorf(size.y * (r + 1) / rows / UH) * UH;
            ImVec2 p = pos + ImVec2(x0, y0), s(x1 - x0, y1 - y0);
            std::string &name = names[mods[i].get()];
            frame(ImGui::GetWindowDrawList(), name.c_str(), p, s, tint[i % 4]);
            ImGui::SetNextWindowPos(p + cells(1, 1));
            ImGui::SetNextWindowSize(ImMax(s - cells(2, 2), cells(4, 1)));
            // Modules use inert buttons as section titles; calm those down.
            for (int k : {ImGuiCol_Button, ImGuiCol_ButtonHovered, ImGuiCol_ButtonActive})
                ImGui::PushStyleColor(k, IM_COL32(36, 36, 41, 255));
            deck::module_title = &name;
            mods[i]->drawUI(false);
            deck::module_title = nullptr;
            ImGui::PopStyleColor(3);
        }
    }

    bool matches(const std::string &hay, const std::string &needle)
    {
        return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [](char a, char b) { return tolower((unsigned char)a) == tolower((unsigned char)b); }) != hay.end();
    }

    void pipeline_list(PipelineUISelector &sel, float height, bool live_only)
    {
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##search", "\uf002  Search satellites and signals", &sel.pipeline_search_in);
        gap();
        ImGui::BeginChild("##pipelines", ImVec2(0, height - 2 * UH));
        auto &fav = config::main_cfg["user"]["favourite_pipelines"];
        if (!fav.is_array())
            fav = nlohmann::json::array();
        auto starred = [&](const std::string &n) { return std::find(fav.begin(), fav.end(), n) != fav.end(); };
        std::string pick, star;
        for (int pass = 0; pass < 2; pass++) // starred ones first
            for (auto &p : pipelines)
            {
                bool s = starred(p.name);
                if (s != (pass == 0) || (live_only && !p.live) || !matches(p.readable_name, sel.pipeline_search_in))
                    continue;
                bool on = sel.selected_pipeline.name == p.name;
                float w = ImGui::GetContentRegionAvail().x;
                ImGui::PushID(p.name.c_str());
                ImGui::PushStyleColor(ImGuiCol_Text, s ? ORANGE : IM_COL32(70, 70, 80, 255));
                for (int k : {ImGuiCol_Button, ImGuiCol_ButtonHovered, ImGuiCol_ButtonActive})
                    ImGui::PushStyleColor(k, IM_COL32(0, 0, 0, 0));
                if (ImGui::Button(s ? "\u2605" : "\u2606", cells(2, 1)))
                    star = p.name;
                ImGui::PopStyleColor(4);
                ImGui::SameLine(3 * UW);
                if (on)
                    ImGui::PushStyleColor(ImGuiCol_Header, LIME), ImGui::PushStyleColor(ImGuiCol_HeaderHovered, LIME);
                if (ImGui::Selectable(p.readable_name.c_str(), on, 0, ImVec2(w - 3 * UW, 0)))
                    pick = p.name;
                if (on)
                    ImGui::PopStyleColor(2);
                ImGui::PopID();
            }
        ImGui::EndChild();
        if (!pick.empty())
            sel.select_pipeline(pick);
        if (!star.empty())
        {
            if (starred(star))
                fav.erase(std::find(fav.begin(), fav.end(), star));
            else
                fav.push_back(star);
        }
    }

    void options(PipelineUISelector &sel)
    {
        Roomy r;
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
        ImGui::PushStyleColor(ImGuiCol_TableRowBgAlt, IM_COL32(0, 0, 0, 0));
        sel.renderParamTable();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }

    // What the running decoder produces: a picture, or telemetry for the FUNcube family.
    bool telemetry_shown() { return funcube::running() || (funcube::active() && !live::shown()); }
    bool results_shown() { return live::shown() || telemetry_shown(); }
    float results_width(float total)
    {
        if (!telemetry_shown())
            return live::panel_width(total);
        return total < 150 * UW ? 0 : ImClamp(floorf(total * .25f / UW), 46.f, 64.f) * UW;
    }
    void results_card(ImVec2 p, ImVec2 s)
    {
        bool fun = telemetry_shown();
        begin_card("##results", fun ? "Telemetry" : "Live image", p, s, PINK, (fun ? funcube::note() : live::note()).c_str(), fun);
        if (fun)
            funcube::draw();
        else
            live::draw();
        end_card();
    }

    std::string spin()
    {
        static const char *F[] = {"\u280b", "\u2819", "\u2839", "\u2838", "\u283c", "\u2834", "\u2826", "\u2827", "\u2807", "\u280f"};
        return F[(int)(ImGui::GetTime() * 12) % 10];
    }

    // ------------------------------------------------------------ receive

    void fit_levels(RecorderApplication &a)
    {
        std::vector<float> v(a.fft_plot->values, a.fft_plot->values + a.fft_plot->values_size);
        v.erase(std::remove_if(v.begin(), v.end(), [](float x) { return !std::isfinite(x) || x == 0; }), v.end());
        if (v.size() < 64)
            return;
        std::sort(v.begin(), v.end());
        float floor_db = v[v.size() / 4], top = v[v.size() - 1 - v.size() / 500];
        a.fft_plot->scale_min = roundf(floor_db - 8);
        a.fft_plot->scale_max = roundf(std::max(top + 12, floor_db + 30));
    }

    // A number with - and + buttons. What is typed takes effect when the field is left or Enter is pressed.
    void level_input(const char *id, float &val)
    {
        static std::map<ImGuiID, float> drafts;
        ImGuiID key = ImGui::GetID(id);
        auto it = drafts.find(key);
        float v = it != drafts.end() ? it->second : val;
        ImGui::SetNextItemWidth(12 * UW);
        if (ImGui::InputFloat(id, &v, 5, 20, "%.0f"))
            drafts[key] = v;
        bool typing = ImGui::IsItemActive() && ImGui::GetInputTextState(ImGui::GetActiveID());
        if (!typing && drafts.count(key))
        {
            val = ImClamp(v, -300.f, 300.f);
            drafts.erase(key);
        }
    }

    listen::Settings ear;

    void radio_card(RecorderApplication &a, ImVec2 p, ImVec2 s)
    {
        begin_card("##radio", "Radio", p, s, LIME, a.is_started ? "running" : "stopped");
        gap();
        if (widgets::FrequencyInput("Hz##mainfreq", &a.frequency_hz))
        {
            a.set_frequency(a.frequency_hz);
            ear.offset = 0; // you hear the frequency you set
        }
        gap();
        ImGui::BeginDisabled(a.is_started);
        ImGui::SetNextItemWidth(-4 * UW);
        if (ImGui::Combo("##source", &a.sdr_select_id, a.sdr_select_string.c_str()))
        {
            // If the chosen radio can't be opened, fall back to the first one that can.
            std::vector<int> order = {a.sdr_select_id};
            for (int i = 0; i < (int)a.sources.size(); i++)
                order.push_back(i);
            for (int i : order)
                try
                {
                    a.source_ptr.reset();
                    a.source_ptr = dsp::getSourceFromDescriptor(a.sources[i]);
                    a.source_ptr->open();
                    a.sdr_select_id = i;
                    break;
                }
                catch (std::runtime_error &e)
                {
                    logger->error("Could not open device! %s", e.what());
                }
            a.set_frequency(a.frequency_hz);
            a.try_load_sdr_settings();
        }
        ImGui::SameLine();
        if (ImGui::Button("\u21bb##refresh", cells(3, 1)))
        {
            a.sources = dsp::getAllAvailableSources();
            a.sdr_select_string.clear();
            for (auto &src : a.sources)
                a.sdr_select_string += src.name + '\0';
            a.sdr_select_id = ImClamp(a.sdr_select_id, 0, (int)a.sources.size() - 1);
            a.source_ptr = dsp::getSourceFromDescriptor(a.sources[a.sdr_select_id]);
            a.source_ptr->open();
            a.set_frequency(a.frequency_hz);
            a.try_load_sdr_settings();
        }
        ImGui::SetItemTooltip("Look for radios again");
        ImGui::EndDisabled();
        gap();
        if (chunky(a.is_started ? "\u25a0  Stop radio###power" : "\u25b6  Start radio###power", ImGui::GetContentRegionAvail().x, a.is_started ? ORANGE : LIME))
        {
            if (a.is_started)
                a.stop();
            else
                a.start();
        }
        ImGui::Dummy(ImVec2(0, 0));
        a.sdr_error.draw();
        end_card();
    }

    void page_radio(RecorderApplication &a)
    {
        Roomy r;
        ImGui::BeginDisabled(a.is_started);
        label("Decimation");
        ImGui::InputInt("##decimation", &a.current_decimation);
        a.current_decimation = std::max(a.current_decimation, 1);
        label("Converter (MHz)");
        if (ImGui::InputDouble("##converter", &a.xconverter_frequency))
            a.set_frequency(a.frequency_hz);
        ImGui::SetItemTooltip("Local oscillator of an up- or downconverter in front of the radio");
        ImGui::EndDisabled();
        gap();
        ImGui::TextColored(ImColor(SKY), "Device settings");
        // SatDump restores the last recording but leaves its path box empty, and starting reads the box.
        if (auto f = dynamic_cast<FileSource *>(a.source_ptr.get()); f && !f->is_ui && !f->file_path.empty())
            f->file_input.setPath(f->file_path);
        ImGui::PushItemWidth(floorf(ImGui::GetContentRegionAvail().x * .58f / UW) * UW);
        a.source_ptr->drawControlUI();
        ImGui::PopItemWidth();
    }

    constexpr ImU32 SUN = IM_COL32(255, 214, 0, 255);
    bool ear_on = false, ear_mute = false;
    float ear_volume = .6f;

    double ear_step()
    {
        static const double hz[listen::MODES] = {1000, 50000, 1000, 100, 100, 100, 10};
        return hz[ear.mode];
    }

    void load_listen()
    {
        auto &u = config::main_cfg["user"]["listen"];
        if (!u.is_object())
            return;
        ear.mode = ImClamp(u.value("mode", ear.mode), 0, listen::MODES - 1);
        ear.squelch = u.value("squelch", ear.squelch);
        ear.deemphasis = u.value("deemphasis", ear.deemphasis);
        ear.pitch = u.value("pitch", ear.pitch);
        ear_volume = u.value("volume", ear_volume);
        if (auto &w = u["width"]; w.is_array() && w.size() == listen::MODES)
            for (int i = 0; i < listen::MODES; i++)
                ear.width[i] = w[i].get<float>();
    }

    // Keeps the receiver in step with the radio and the controls, whichever page is open.
    void update_listen(RecorderApplication &a)
    {
        double rate = a.is_started ? a.get_samplerate() : 0;
        if (rate)
            ear.offset = ImClamp(ear.offset, -rate / 2, rate / 2);
        listen::set(ear);
        listen::set_volume(ear_mute ? 0 : ear_volume);
        bool want = ear_on && rate;
        if (listen::running() && (!want || listen::samplerate() != rate))
            listen::stop();
        if (want && !listen::running())
            listen::start(a.splitter, rate);
        config::main_cfg["user"]["listen"] = {{"mode", ear.mode}, {"squelch", ear.squelch}, {"deemphasis", ear.deemphasis}, {"pitch", ear.pitch}, {"volume", ear_volume}, {"width", ear.width}};
    }

    // ---- plane tracking takes the radio over and gives it back as it was
    struct
    {
        bool on = false, ran = false;
        uint64_t hz = 0, rate = 0;
        int decimation = 1;
        nlohmann::json source;
    } was;

    void give_back(RecorderApplication &a)
    {
        adsb::stop();
        was.on = false;
        a.stop(); // saves the settings it ran with, so put the old ones back after this
        try
        {
            if (!was.source.is_null())
                a.source_ptr->set_settings(was.source);
            if (was.rate && was.rate != a.source_ptr->get_samplerate())
                a.source_ptr->set_samplerate(was.rate);
        }
        catch (std::exception &e)
        {
            logger->error("Could not restore the radio's settings: %s", e.what());
        }
        a.current_decimation = was.decimation;
        a.set_frequency(was.hz);
        auto &all = config::main_cfg["user"]["recorder_sdr_settings"];
        auto &c = all[a.sources[a.sdr_select_id].name];
        c = a.source_ptr->get_settings();
        c["samplerate"] = a.source_ptr->get_samplerate(), c["frequency"] = was.hz, c["xconverter_frequency"] = a.xconverter_frequency, c["decimation"] = was.decimation;
        config::saveUserConfig();
        if (was.ran)
            a.start();
    }

    void update_planes(RecorderApplication &a)
    {
        if (!was.on)
            return;
        if (a.is_started && fabs((double)a.frequency_hz - adsb::FREQUENCY) < 1)
        {
            if (!adsb::running())
                adsb::start(a.splitter, a.get_samplerate());
        }
        else if (!a.is_started)
            was.ran = false, give_back(a); // stopped on the Receive page
        else // tuned to something else there: that is wanted now
            adsb::stop(), was.on = false;
    }

    void page_listen(RecorderApplication &a)
    {
        gap();
        uint64_t f = llround(a.frequency_hz + ear.offset);
        if (widgets::FrequencyInput("Hz##listenfreq", &f))
        {
            double off = (double)f - a.frequency_hz;
            if (fabs(off) > a.get_samplerate() * .48) // outside what the radio receives now, so move the radio
                a.set_frequency(std::max(0., f - ear.offset));
            else
                ear.offset = off;
        }
        gap();
        float full = ImGui::GetContentRegionAvail().x, x = 0;
        for (int i = 0; i < listen::MODES; i++)
        {
            float w = ImGui::CalcTextSize(listen::names[i]).x + 2 * UW;
            if (i && x + w <= full)
                ImGui::SameLine(x);
            else if (i)
                gap(), x = 0;
            bool on = ear.mode == i;
            if (on)
                for (int k : {ImGuiCol_Button, ImGuiCol_ButtonHovered, ImGuiCol_ButtonActive})
                    ImGui::PushStyleColor(k, SUN);
            if (ImGui::Button(listen::names[i], ImVec2(w, 0)))
                ear.mode = i;
            if (on)
                ImGui::PopStyleColor(3);
            x += w + UW;
        }
        gap();
        if (chunky(ear_on && a.is_started ? "\u25a0  Stop listening###ear" : "\u25b6  Listen###ear", full, ear_on && a.is_started ? ORANGE : SUN))
        {
            ear_on = !(ear_on && a.is_started);
            if (ear_on && !a.is_started)
                a.start();
        }
        gap();
        if (a.is_started && a.source_ptr) // SatDump starts an RTL-SDR with no gain at all, too little for most stations
        {
            nlohmann::json j = a.source_ptr->get_settings();
            if (j.contains("agc") && j.contains("gain") && j["agc"] == false && j["gain"] == 0)
            {
                ImGui::TextColored(ImColor(ORANGE), "The radio's gain is 0, so stations are faint.");
                if (ImGui::Button("Use automatic gain"))
                {
                    j["agc"] = true;
                    a.source_ptr->set_settings(j);
                }
                gap();
            }
        }
        Roomy r;
        label("Signal");
        bool live = listen::running();
        float level = live ? listen::level() : -150;
        ImVec2 at = ImGui::GetCursorScreenPos();
        float wide = floorf(ImGui::GetContentRegionAvail().x / UW) * UW - 8 * UW;
        meter((level + 120) / 120, wide, listen::hearing() ? LIME : DIM);
        if (ear.squelch > listen::SQUELCH_OFF)
            text(ImGui::GetWindowDrawList(), at + ImVec2(floorf((ear.squelch + 120) / 120 * wide / UW) * UW, 0), ORANGE, "\u2502");
        char t[24] = "  --";
        if (live)
            snprintf(t, sizeof t, "%4.0f dB", level);
        text(ImGui::GetWindowDrawList(), at + ImVec2(wide + UW, 0), live ? WHITE : DIM, t);
        label("Squelch");
        ImGui::SliderFloat("##squelch", &ear.squelch, listen::SQUELCH_OFF, 0, ear.squelch <= listen::SQUELCH_OFF ? "off" : "%.0f dB");
        ImGui::SetItemTooltip("Silence below this level");
        label("Volume");
        float percent = ear_volume * 100;
        if (ImGui::SliderFloat("##volume", &percent, 0, 100, "%.0f%%"))
            ear_volume = percent / 100, ear_mute = false;
        label("Mute");
        ImGui::Checkbox("##mute", &ear_mute);
        static const float narrow[listen::MODES] = {5, 50, 3, 1, .8f, .8f, .05f}, broad[listen::MODES] = {40, 400, 20, 20, 10, 10, 2};
        label("Bandwidth");
        float khz = ear.width[ear.mode] / 1000;
        float most = std::min<double>(broad[ear.mode], ImMax(a.get_samplerate() * .9e-3, narrow[ear.mode] * 2.)); // no wider than the radio receives
        if (ImGui::SliderFloat("##width", &khz, narrow[ear.mode], most, ear.mode == listen::CW ? "%.2f kHz" : "%.1f kHz"))
            ear.width[ear.mode] = ImClamp(khz, narrow[ear.mode], most) * 1000;
        if (ear.mode == listen::WFM)
        {
            label("De-emphasis");
            int k = ear.deemphasis == 50 ? 0 : ear.deemphasis == 75 ? 1 : 2;
            if (ImGui::Combo("##deemphasis", &k, "50 \u00b5s\0" "75 \u00b5s (Americas, Korea)\0" "Off\0"))
                ear.deemphasis = k == 0 ? 50 : k == 1 ? 75 : 0;
        }
        if (ear.mode == listen::CW)
        {
            label("Tone");
            ImGui::SliderFloat("##pitch", &ear.pitch, 300, 1200, "%.0f Hz");
        }
        ImGui::PushTextWrapPos(0);
        if (std::string e = listen::error(); !e.empty())
            ImGui::TextColored(ImColor(RED), "No sound output: %s", e.c_str());
        else
            ImGui::TextDisabled("Click or drag on the spectrum or waterfall to choose what you hear.");
        ImGui::PopTextWrapPos();
    }

    // While listening, shows the passband over a graph and lets the mouse move it.
    void listen_band(RecorderApplication &a, ImVec2 at, ImVec2 size, double bw)
    {
        if (!bw || (side != LISTEN && !ear_on))
            return;
        static ImGuiID dragging = 0;
        ImGuiID me = ImGui::GetCurrentWindowRead()->ID;
        ImRect box(at, at + size);
        if (ImGui::IsWindowHovered() && box.Contains(ImGui::GetMousePos()) && ImGui::IsMouseClicked(0))
            dragging = me;
        if (dragging == me && !ImGui::IsMouseDown(0))
            dragging = 0;
        if (dragging == me)
        {
            double f = a.frequency_hz + (ImClamp((ImGui::GetMousePos().x - at.x) / size.x, 0.f, 1.f) - .5) * bw;
            ear.offset = round(f / ear_step()) * ear_step() - a.frequency_hz;
        }
        float lo, hi;
        ear.passband(lo, hi);
        auto x_of = [&](double off) { return ImClamp(at.x + (float)(off / bw + .5) * size.x, at.x, at.x + size.x); };
        ImDrawList *l = ImGui::GetWindowDrawList();
        l->AddRectFilled(ImVec2(x_of(ear.offset + lo), at.y), ImVec2(std::max(x_of(ear.offset + hi), x_of(ear.offset + lo) + 2), at.y + size.y), IM_COL32(255, 214, 0, ear_on ? 60 : 30));
        l->AddRectFilled(ImVec2(x_of(ear.offset), at.y), ImVec2(x_of(ear.offset) + 1.5f, at.y + size.y), IM_COL32(255, 214, 0, 230));
    }

    void page_decode(RecorderApplication &a)
    {
        auto &sel = a.pipeline_selector;
        float h = ImGui::GetContentRegionAvail().y;
        bool busy = a.is_processing;
        int params = sel.parameters_ui.size() + sel.parameters_ui_pipeline.size();
        float opts = std::min(floorf(h * .5f / UH), params * 2.f) * UH;
        // gap, options, folder and its gap, frequency, gap, button, message
        float bottom = opts + (7 + 2 * !a.automated_live_output_dir) * UH;
        ImGui::BeginDisabled(busy);
        pipeline_list(sel, std::max(h - bottom, 4 * UH), true);
        gap();
        ImGui::BeginChild("##options", ImVec2(0, opts));
        options(sel);
        ImGui::EndChild();
        if (!a.automated_live_output_dir)
        {
            label("Save to");
            ImGui::SetNextItemWidth(-9 * UW);
            sel.outputdirselect.draw("Folder for the results");
            gap();
        }
        ImGui::EndDisabled();
        auto &freqs = sel.selected_pipeline.preset.frequencies;
        if (freqs.size())
        {
            a.pipeline_preset_id = ImClamp(a.pipeline_preset_id, 0, (int)freqs.size() - 1);
            int now = -1;
            for (int i = 0; i < (int)freqs.size(); i++)
                if (freqs[i].second == a.frequency_hz)
                    now = i;
            label("Frequency");
            auto name = [&](int i) { return freqs[i].first + (freqs[i].second ? "  " + mhz(freqs[i].second) + " MHz" : ""); };
            if (ImGui::BeginCombo("##preset", now >= 0 ? name(now).c_str() : "Choose a preset"))
            {
                for (int i = 0; i < (int)freqs.size(); i++)
                    if (ImGui::Selectable(name(i).c_str(), i == now))
                    {
                        a.pipeline_preset_id = i;
                        if (freqs[i].second != 0)
                            a.set_frequency(freqs[i].second);
                    }
                ImGui::EndCombo();
            }
        }
        else
            gap();
        gap();
        float w = ImGui::GetContentRegionAvail().x;
        if (a.is_stopping_processing)
            chunky((spin() + "  Finishing###decode").c_str(), w, VIOLET, false);
        else if (busy)
        {
            if (chunky("\u25a0  Stop decoding###decode", w, ORANGE))
                ui_thread_pool.push([&a](int) { a.stop_processing(); });
        }
        else if (chunky(a.is_started ? "\u25b6  Decode live###decode" : "Start the radio first###decode", w, PINK, a.is_started))
            a.start_processing();
        ImGui::Dummy(ImVec2(0, 0));
        a.error.draw();
    }

    void page_view(RecorderApplication &a)
    {
        Roomy r;
        auto apply = [&] {
            a.fft->set_fft_settings(a.fft_size, a.get_samplerate(), a.fft_rate);
            a.waterfall_plot->set_rate(a.fft_rate, a.waterfall_rate);
        };
        if (ImGui::Button("Fit levels to the signal", ImVec2(ImGui::GetContentRegionAvail().x, 0)))
            fit_levels(a);
        gap();
        label("FFT max (dB)");
        ImGui::SliderFloat("##max", &a.fft_plot->scale_max, -160, 150, "%.0f");
        label("FFT min (dB)");
        ImGui::SliderFloat("##min", &a.fft_plot->scale_min, -160, 150, "%.0f");
        label("Averaging");
        ImGui::SliderFloat("##avg", &a.fft->avg_num, 1, 500, "%.0f", ImGuiSliderFlags_Logarithmic);
        label("Palette");
        if (ImGui::Combo("##palette", &a.selected_waterfall_palette, a.waterfall_palettes_str.c_str()))
            a.waterfall_plot->set_palette(a.waterfall_palettes[a.selected_waterfall_palette]);
        gap();
        label("FFT size");
        if (ImGui::Combo("##fftsize", &a.selected_fft_size, "131072\0" "65536\0" "32768\0" "16384\0" "8192\0" "4096\0" "2048\0" "1024\0"))
        {
            a.fft_size = a.fft_sizes_lut[a.selected_fft_size];
            apply();
            a.fft_plot->set_size(a.fft_size);
            a.waterfall_plot->set_size(a.fft_size);
        }
        int rate = a.fft_rate;
        label("FFT rate");
        if (ImGui::InputInt("##fftrate", &rate) && rate > 0)
        {
            a.fft_rate = rate;
            a.waterfall_rate = std::min(a.waterfall_rate, rate);
            apply();
        }
        rate = a.waterfall_rate;
        label("Waterfall rate");
        if (ImGui::InputInt("##wfrate", &rate) && rate > 0)
        {
            a.waterfall_rate = rate;
            a.fft_rate = std::max(a.fft_rate, rate);
            apply();
        }
        gap();
        ImGui::Checkbox("Waterfall", &a.show_waterfall);
        ImGui::SameLine(floorf(ImGui::GetContentRegionAvail().x / 2 / UW) * UW);
        ImGui::Checkbox("Frequency scale", &a.fft_plot->enable_freq_scale);
        gap();
        ImGui::TextColored(ImColor(PINK), "Raw samples");
        if (!a.constellation_debug)
            a.constellation_debug = new widgets::ConstellationViewer();
        if (a.is_started)
            a.constellation_debug->pushComplex(a.source_ptr->output_stream->readBuf, 256);
        float space = ImGui::GetContentRegionAvail().x - 200;
        ImGui::SetCursorPosX(std::max(0.f, floorf(space / 2 / UW) * UW));
        a.constellation_debug->draw();
    }

    std::string bytes(double b)
    {
        char t[32];
        snprintf(t, sizeof t, b < 1e9 ? "%.1f MB" : "%.2f GB", b < 1e9 ? b / 1e6 : b / 1e9);
        return t;
    }

    void page_record(RecorderApplication &a)
    {
        Roomy r;
        ImGui::BeginDisabled(a.is_recording);
        label("Format");
        if (a.baseband_format.draw_record_combo("##recformat"))
            a.file_sink->set_output_sample_type(a.baseband_format);
        ImGui::EndDisabled();
        if (chunky(a.is_recording ? "\u25a0  Stop recording###rec" : a.is_started ? "\u25cf  Record###rec" : "Start the radio first###rec", ImGui::GetContentRegionAvail().x, a.is_recording ? ORANGE : RED, a.is_started || a.is_recording))
        {
            if (a.is_recording)
                a.stop_recording();
            else
                a.start_recording();
        }
        uint64_t done = a.file_sink->get_written(), room = done <= a.disk_available ? a.disk_available - done : 0;
        gap();
        auto row = [](const char *k, const std::string &v, ImU32 c = WHITE) { label(k); ImGui::TextColored(ImColor(c), "%s", v.c_str()); };
        row("Recorded", bytes(done), a.is_recording ? ORANGE : WHITE);
        row("Free space", bytes(room));
        int per = 0;
        switch ((dsp::BasebandTypeEnum)a.baseband_format)
        {
        case dsp::CF_32: case dsp::CS_32: per = 8; break;
        case dsp::CS_16: case dsp::WAV_16: per = 4; break;
        case dsp::CS_8: case dsp::CU_8: per = 2; break;
        default: break;
        }
        if (per && a.get_samplerate())
        {
            long left = room / (per * a.get_samplerate());
            if (a.is_recording && a.remaining_disk_space_time > left && !a.been_warned)
            {
                logger->warn("!!!!WARNING - LOW AMOUNT OF FREE DISK SPACE!!!!");
                a.been_warned = true;
            }
            char t[40];
            if (left >= 86400)
                snprintf(t, sizeof t, "%ld days %02ld:%02ld:%02ld", left / 86400, left % 86400 / 3600, left % 3600 / 60, left % 60);
            else
                snprintf(t, sizeof t, "%02ld:%02ld:%02ld", left / 3600, left % 3600 / 60, left % 60);
            row("Time left", t);
        }
        if (a.baseband_format == dsp::ZIQ)
            row("Before packing", bytes(a.file_sink->get_written_raw()));
        gap();
        ImGui::TextColored(ImColor(DIM), "File");
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(a.recorder_filename.empty() ? "Not recording" : a.recorder_filename.c_str());
        ImGui::PopTextWrapPos();
    }

    void page_vfos(RecorderApplication &a)
    {
        std::string gone;
        a.vfos_mtx.lock();
        for (auto &v : a.vfo_list)
        {
            ImGui::TextColored(ImColor(VIOLET), "%s", v.name.c_str());
            label("Frequency");
            ImGui::Text("%s MHz", mhz(v.freq).c_str());
            if (v.selected_pipeline.name != "")
            {
                label("Decoding");
                ImGui::TextUnformatted(v.selected_pipeline.readable_name.c_str());
                label("Folder");
                ImGui::TextUnformatted(v.output_dir.c_str());
            }
            else if (v.file_sink)
            {
                label("Recorded");
                ImGui::TextUnformatted(bytes(v.file_sink->get_written()).c_str());
            }
            if (ImGui::Button(("Stop##" + v.id).c_str(), ImVec2(ImGui::GetContentRegionAvail().x, 0)))
                gone = v.id;
            gap();
        }
        bool none = a.vfo_list.empty();
        a.vfos_mtx.unlock();
        if (!gone.empty())
            a.del_vfo(gone);
        if (none)
        {
            gap();
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted("No extra signals are being received.");
            gap();
            ImGui::TextDisabled("Extra signals start when a tracked satellite has several downlinks, or when automatic tracking runs in multi mode. Set that up under Track, Schedule and Config.");
            ImGui::PopTextWrapPos();
        }
    }

    void receive(ImVec2 p, ImVec2 s)
    {
        auto &a = *recorder_app;
        static bool was_started = false;
        static double started = 0;
        static bool fitted = false;
        if (a.is_started && !was_started)
            started = ImGui::GetTime(), fitted = false;
        was_started = a.is_started;
        // SatDump's default range is 300 dB tall, which flattens every signal.
        if (a.is_started && !fitted && ImGui::GetTime() - started > 1.5)
        {
            fitted = true; // once per start, so chosen values are left alone
            if (a.fft_plot->scale_max - a.fft_plot->scale_min > 200)
                fit_levels(a);
        }
        if (a.fft_plot->scale_max <= a.fft_plot->scale_min)
            a.fft_plot->scale_max = a.fft_plot->scale_min + 1;
        a.waterfall_plot->scale_min = a.fft_plot->scale_min;
        a.waterfall_plot->scale_max = a.fft_plot->scale_max;

        float left = ImClamp(floorf(s.x * .26f / UW), 46.f, 62.f) * UW, right = results_width(s.x);
        bool stacked = right == 0 && results_shown();
        float top = 12 * UH;
        radio_card(a, p, ImVec2(left, top));
        static const char *names[] = {"Radio", "Listen", "Decode", "View", "Record", "Track", "VFOs"};
        begin_card("##side", nullptr, p + ImVec2(0, top), ImVec2(left, s.y - top), SKY);
        static const ImU32 col[] = {LIME, SUN, PINK, SKY, RED, ORANGE, VIOLET};
        tabs("##sidetabs", names, 7, side, col[side]);
        ImGui::BeginChild(names[side]);
        switch (side)
        {
        case RADIO: page_radio(a); break;
        case LISTEN: page_listen(a); break;
        case DECODE: page_decode(a); break;
        case VIEW: page_view(a); break;
        case RECORD: page_record(a); break;
        case TRACK:
            a.try_init_tracking_widget();
            {
                Roomy r;
                a.tracking_widget->render();
            }
            break;
        case VFOS: page_vfos(a); break;
        }
        eventBus->fire_event<RecorderDrawPanelEvent>({});
        ImGui::EndChild();
        end_card();

        ImVec2 m = p + ImVec2(left, 0), ms(s.x - left - right, s.y);
        // Decoder cards along the bottom, while something is decoding.
        std::vector<std::pair<std::string, std::vector<std::shared_ptr<ProcessingModule>> *>> sets;
        a.vfos_mtx.lock();
        if (a.is_processing && a.live_pipeline)
            sets.push_back({"Main signal", &a.live_pipeline->modules});
        for (auto &v : a.vfo_list)
            if (v.live_pipeline)
                sets.push_back({v.name, &v.live_pipeline->modules});
        if (sets.size())
        {
            static int which = 0;
            which = ImMin(which, (int)sets.size() - 1);
            float h = ImMin((stacked || ms.x < 100 * UW ? 15 : 14) * UH, floorf(s.y * .42f / UH) * UH);
            ms.y -= h;
            ImVec2 at = m + ImVec2(0, ms.y);
            if (sets.size() > 1)
            {
                std::vector<const char *> n;
                for (auto &x : sets)
                    n.push_back(x.first.c_str());
                ImGui::SetCursorScreenPos(at + cells(1, -2));
                ms.y -= 2 * UH;
                ImGui::BeginChild("##sets", ImVec2(ms.x - 2 * UW, 2 * UH));
                tabs("##settabs", n.data(), n.size(), which, VIOLET);
                ImGui::EndChild();
            }
            module_grid(*sets[which].second, at, ImVec2(ms.x, h));
        }
        a.vfos_mtx.unlock();

        if (stacked)
        {
            float h = floorf(ms.y * .42f / UH) * UH;
            ms.y -= h;
            results_card(m + ImVec2(0, ms.y), ImVec2(ms.x, h));
        }
        a.waterfall_ratio = ImClamp(a.waterfall_ratio, .2f, .8f);
        bool fall = a.show_waterfall && a.is_started;
        float fh = fall ? floorf(ms.y * a.waterfall_ratio / UH) * UH : ms.y;
        double bw = a.is_started ? a.get_samplerate() : 0;
        begin_card("##spectrum", "Spectrum", m, ImVec2(ms.x, fh), LIME, bw && ms.x > 100 * UW ? (mhz(a.frequency_hz) + " MHz \u00b7 " + mhz(bw) + " MHz wide").c_str() : nullptr, 0);
        ImVec2 room = ImGui::GetContentRegionAvail(), at = ImGui::GetCursorScreenPos();
        if (a.is_started)
        {
            a.fft_plot->draw(room);
            listen_band(a, at, room - ImVec2(0, a.fft_plot->enable_freq_scale ? UH : 0), bw);
            if (ImGui::IsWindowHovered() && bw)
            {
                float x = ImGui::GetMousePos().x;
                double f = (double)a.frequency_hz + ((x - at.x) / room.x - .5) * bw;
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(x, at.y), ImVec2(x + 1, at.y + room.y - UH), IM_COL32(255, 255, 255, 130));
                double off = ((x - at.x) / room.x - .5) * bw;
                ImGui::SetTooltip("%s MHz\n%+.1f kHz from centre\nDouble-click to tune here", mhz(f, 4).c_str(), off / 1e3);
                if (ImGui::IsMouseDoubleClicked(0))
                {
                    a.set_frequency(a.frequency_hz + (int64_t)(roundf(off / 1000) * 1000));
                    ear.offset = 0;
                }
            }
        }
        else
            art_satellite(at, room, "The radio is off", "Pick a source on the left, then start it");
        end_card();
        if (a.is_started && ms.x > 54 * UW)
        {
            ImVec2 q = m + cells(13, 0);
            ImGui::GetWindowDrawList()->AddRectFilled(q, q + cells(39, 1), ImGui::GetColorU32(ImGuiCol_WindowBg));
            ImGui::SetCursorScreenPos(q + cells(1, 0));
            ImGui::TextDisabled("min");
            ImGui::SameLine();
            level_input("##fftmin", a.fft_plot->scale_min);
            ImGui::SameLine(0, 2 * UW);
            ImGui::TextDisabled("max");
            ImGui::SameLine();
            level_input("##fftmax", a.fft_plot->scale_max);
        }
        if (fall)
        {
            begin_card("##waterfall", "Waterfall", m + ImVec2(0, fh), ImVec2(ms.x, ms.y - fh), SKY, nullptr, 0);
            ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
            a.waterfall_plot->draw(room, true);
            listen_band(a, at, room, bw);
            end_card();
            // The edge between the two cards can be dragged.
            ImGui::SetCursorScreenPos(m + ImVec2(20 * UW, fh - UH / 2));
            ImGui::InvisibleButton("##split", ImVec2(ImMax(ms.x - 40 * UW, UW), UH));
            if (ImGui::IsItemActive())
                a.waterfall_ratio = (ImGui::GetMousePos().y - m.y) / ms.y;
            if (ImGui::IsItemHovered() || ImGui::IsItemActive())
                text(ImGui::GetWindowDrawList(), m + ImVec2(floorf(ms.x / 2 / UW) * UW - 3 * UW, fh), WHITE, "\u2501\u2501\u2501\u2501\u2501\u2501");
        }
        if (right > 0)
        {
            results_card(p + ImVec2(s.x - right, 0), ImVec2(right, s.y));
        }
        if (ImGui::IsKeyDown(ImGuiKey_ModShift) && ImGui::IsKeyDown(ImGuiKey_X))
        {
            a.fft_plot->scale_max += (ImGui::IsKeyDown(ImGuiKey_UpArrow) - ImGui::IsKeyDown(ImGuiKey_DownArrow)) * .5f;
            a.fft_plot->scale_min += (ImGui::IsKeyDown(ImGuiKey_RightArrow) - ImGui::IsKeyDown(ImGuiKey_LeftArrow)) * .5f;
        }
    }

    // ------------------------------------------------------------ decode a file

    void decode(ImVec2 p, ImVec2 s)
    {
        if (processing::is_processing)
        {
            float right = results_width(s.x);
            std::vector<std::shared_ptr<ProcessingModule>> mods;
            {
                std::lock_guard<std::mutex> g(*processing::ui_call_list_mutex);
                mods = *processing::ui_call_list;
            }
            if (right > 0 && mods.size() > 1 && !telemetry_shown()) // the decoders only need a column; the picture gets the rest
                right = s.x - 56 * UW;
            text(ImGui::GetWindowDrawList(), p + cells(2, 0), LIME, (spin() + "  Decoding. The pictures open when it finishes.").c_str());
            if (mods.size())
            {
                bool stacked = right == 0 && results_shown();
                float h = stacked ? floorf(s.y * .5f / UH) * UH : 0;
                module_grid(mods, p + ImVec2(0, UH), ImVec2(s.x - right, s.y - UH - h));
                if (stacked)
                {
                    results_card(p + ImVec2(0, s.y - h), ImVec2(s.x, h));
                }
            }
            else
                art_satellite(p + ImVec2(0, UH), ImVec2(s.x - right, s.y - UH), "Getting ready", "");
            if (right > 0)
            {
                results_card(p + ImVec2(s.x - right, UH), ImVec2(right, s.y - UH));
            }
            return;
        }
        auto &sel = *offline::pipeline_selector;
        float left = floorf(ImClamp(s.x * .42f, 40 * UW, 90 * UW) / UW) * UW;
        begin_card("##pick", "1  Signal", p, ImVec2(left, s.y), PINK, (std::to_string(pipelines.size()) + " types").c_str());
        pipeline_list(sel, ImGui::GetContentRegionAvail().y, false);
        end_card();
        ImVec2 q = p + ImVec2(left, 0);
        float w = s.x - left;
        begin_card("##files", "2  Files", q, ImVec2(w, 8 * UH), SKY);
        gap();
        {
        Roomy r;
        ImGui::PushItemWidth(-9 * UW);
        label("Recording", 14);
        ImGui::SetNextItemWidth(-9 * UW);
        if (sel.inputfileselect.draw("The file to decode"))
            sel.getParamsFromInput();
        label("Save to", 14);
        ImGui::SetNextItemWidth(-9 * UW);
        sel.outputdirselect.draw("Folder for the results");
        label("File contains", 14);
        ImGui::SetNextItemWidth(-9 * UW);
        ImGui::Combo("##level", &sel.pipelines_levels_select_id, sel.pipeline_levels_str.c_str());
        ImGui::PopItemWidth();
        }
        end_card();
        begin_card("##opts", "3  Options", q + ImVec2(0, 8 * UH), ImVec2(w, s.y - 13 * UH), ORANGE, sel.selected_pipeline.readable_name.c_str());
        gap();
        options(sel);
        end_card();
        bool ready = sel.inputfileselect.isValid() && sel.outputdirselect.isValid();
        ImGui::SetCursorScreenPos(q + cells(1, 0) + ImVec2(0, s.y - 4 * UH));
        if (chunky(ready ? "\u25b6  Start decoding###go" : !sel.inputfileselect.isValid() ? "Choose a recording first###go" : "Choose where to save first###go", w - 2 * UW, LIME, ready))
        {
            nlohmann::json params = sel.getParameters();
            ui_thread_pool.push([&sel, params](int) { processing::process(sel.selected_pipeline, sel.selected_pipeline.steps[sel.pipelines_levels_select_id].level_name, sel.inputfileselect.getPath(), sel.outputdirselect.getPath(), params); });
        }
    }

    // ------------------------------------------------------------ images

    void open_products(ViewerApplication &v)
    {
        auto &list = v.products_and_handlers;
        ImGui::SetNextItemWidth(-16 * UW);
        if (v.select_dataset_products_dialog.draw("dataset.json or product.cbor"))
            ui_thread_pool.push([&v](int) {
                try
                {
                    std::string path = v.select_dataset_products_dialog.getPath(), ext = std::filesystem::path(path).extension();
                    if (ext == ".json")
                        v.loadDatasetInViewer(path);
                    else if (ext == ".cbor")
                        v.loadProductsInViewer(path);
                    else
                        logger->error("Invalid file! Not products or dataset!");
                }
                catch (std::exception &e)
                {
                    logger->error("Error opening dataset/products - %s", e.what());
                }
            });
        eventBus->fire_event<ViewerApplication::RenderLoadMenuElementsEvent>({});
        auto rows = [&](const std::string &set)
        {
            for (int i = 0; i < (int)list.size(); i++)
            {
                auto &h = *list[i];
                if (h.dataset_name != set)
                    continue;
                std::string n = h.handler->instrument_cfg.contains("name") ? h.handler->instrument_cfg["name"].get<std::string>() : h.products->instrument_name;
                if (h.products->has_product_source())
                    n = h.products->get_product_source() + " " + n;
                if (h.products->has_product_timestamp())
                    n += " " + timestamp_to_string(h.products->get_product_timestamp());
                bool on = i == v.current_handler_id;
                ImGui::PushID(i);
                float w = ImGui::GetContentRegionAvail().x;
                if (on)
                    ImGui::PushStyleColor(ImGuiCol_Header, LIME), ImGui::PushStyleColor(ImGuiCol_HeaderHovered, LIME);
                if (ImGui::Selectable((" " + n).c_str(), on, 0, ImVec2(set.empty() ? w - 4 * UW : w, 0)))
                    v.current_handler_id = i, v.current_selected_tab = 0;
                if (on)
                    ImGui::PopStyleColor(2);
                if (set.empty())
                {
                    ImGui::SameLine(w - 3 * UW);
                    h.marked_for_close |= ImGui::Button("\u2715", cells(3, 1));
                }
                if (on)
                    h.handler->drawTreeMenu();
                ImGui::PopID();
            }
        };
        for (auto &d : v.opened_datasets)
        {
            if (!v.products_cnt_in_dataset(d))
                continue;
            gap();
            float w = ImGui::GetContentRegionAvail().x;
            ImGui::PushID(d.c_str());
            ImGui::TextColored(ImColor(SKY), "%s", d.c_str());
            ImGui::SameLine(w - 3 * UW);
            if (ImGui::Button("\u2715", cells(3, 1)))
                for (auto &h : list)
                    h->marked_for_close |= h->dataset_name == d;
            ImGui::SetItemTooltip("Close this dataset");
            rows(d);
            ImGui::PopID();
        }
        if (v.products_cnt_in_dataset(""))
            gap(), rows("");
        for (size_t i = 0; i < list.size(); i++)
            if (list[i]->marked_for_close)
            {
                std::lock_guard<std::mutex> g(v.product_handler_mutex);
                list.erase(list.begin() + i);
                if (v.current_handler_id >= (int)list.size())
                    v.current_handler_id = 0;
                break;
            }
    }

    // SatDump shows nothing after "Composite" is chosen until a preset is picked too; start with the first colour one.
    void first_composite(ViewerHandler *handler)
    {
        auto *h = dynamic_cast<ImageViewerHandler *>(handler);
        if (!h || h->select_image_id != 0 || h->rgb_image.size() || h->rgb_processing || h->select_rgb_presets != -1 || h->rgb_compo_cfg.equation.size() || h->rgb_presets.empty())
            return;
        auto colour = std::find_if(h->rgb_presets.begin(), h->rgb_presets.end(), [](auto &c) { return c.second.equation.find(',') != std::string::npos; });
        h->select_rgb_presets = colour == h->rgb_presets.end() ? 0 : colour - h->rgb_presets.begin();
        h->rgb_compo_cfg = h->rgb_presets[h->select_rgb_presets].second;
        h->updateRGB();
    }

    void images(ImVec2 p, ImVec2 s)
    {
        auto &v = *viewer_app;
        float left = ImClamp(floorf(s.x * .27f / UW), 46.f, 64.f) * UW;
        int open = 0;
        for (auto &d : v.opened_datasets)
            open += v.products_cnt_in_dataset(d) > 0;
        float top = ImMin((float)(open * 2 + v.products_and_handlers.size() + 6), floorf(s.y * .4f / UH)) * UH;
        begin_card("##open", "Open", p, ImVec2(left, top), LIME);
        open_products(v);
        end_card();
        begin_card("##tools", nullptr, p + ImVec2(0, top), ImVec2(left, s.y - top), PINK);
        static const char *modes[] = {"Picture tools", "Map projection"};
        tabs("##viewtabs", modes, 2, v.current_selected_tab, PINK);
        ImGui::BeginChild(modes[v.current_selected_tab]);
        ImGui::PushItemWidth(floorf((left - 4 * UW) * .6f / UW) * UW);
        std::optional<Roomy> r;
        r.emplace();
        if (v.current_selected_tab == 1)
            v.drawProjectionPanel();
        else if (v.products_and_handlers.size())
        {
            v.products_and_handlers[v.current_handler_id]->handler->drawMenu();
            first_composite(v.products_and_handlers[v.current_handler_id]->handler.get());
        }
        else
        {
            gap();
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("Channels, colour composites, enhancements and overlays appear here once a picture is open.");
            ImGui::PopTextWrapPos();
        }
        r.reset();
        ImGui::PopItemWidth();
        ImGui::EndChild();
        end_card();
        std::string name;
        bool some = v.products_and_handlers.size() > 0;
        if (v.current_selected_tab == 0 && some)
            name = v.products_and_handlers[v.current_handler_id]->products->instrument_name;
        begin_card("##picture", v.current_selected_tab ? "Projection" : "Picture", p + ImVec2(left, 0), ImVec2(s.x - left, s.y), SKY, name.c_str(), 0);
        ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
        if (v.current_selected_tab == 1)
        {
            if (v.projection_layers.empty())
                art_satellite(at, room, "Nothing to project yet", "Add a picture or a map layer on the left");
            else
                v.projection_image_widget.draw(room + ImVec2(0, 16));
        }
        else if (some)
            v.products_and_handlers[v.current_handler_id]->handler->drawContents(room + ImVec2(0, 16));
        else
            art_satellite(at, room, "No pictures open", "Decode a pass, or open a dataset on the left");
        end_card();
    }

    // ------------------------------------------------------------ settings

    void settings_page(ImVec2 p, ImVec2 s)
    {
        namespace st = satdump::settings;
        static int sel = 0;
        std::vector<std::string> names = {"Interface", "General", "Folders"};
        size_t plugins = names.size();
        for (auto &h : config::plugin_config_handlers)
            names.push_back(h.name);
        size_t adv = names.size();
        if (st::advanced_mode)
            for (auto n : {"Orbit data", "Advanced", "Instruments", "Pipelines"})
                names.push_back(n);
        sel = ImMin(sel, (int)names.size() - 1);
        float left = 34 * UW;
        begin_card("##sections", "Settings", p, ImVec2(left, s.y - 5 * UH), LIME);
        gap();
        for (int i = 0; i < (int)names.size(); i++)
        {
            if (i == (int)plugins && plugins < adv)
                gap(), ImGui::TextDisabled("Extensions");
            if (i == (int)adv)
                gap(), ImGui::TextDisabled("Expert");
            bool on = i == sel;
            if (on)
                ImGui::PushStyleColor(ImGuiCol_Header, LIME), ImGui::PushStyleColor(ImGuiCol_HeaderHovered, LIME);
            if (ImGui::Selectable((" " + names[i]).c_str(), on))
                sel = i;
            if (on)
                ImGui::PopStyleColor(2);
        }
        end_card();
        begin_card("##section", names[sel].c_str(), p + ImVec2(left, 0), ImVec2(s.x - left, s.y), SKY);
        gap();
        std::optional<Roomy> r;
        r.emplace();
        auto table = [](st::Params &list, const std::function<void()> &extra = {})
        {
            if (!ImGui::BeginTable("##settings", 2))
                return;
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 56 * UW);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
            ImGui::PushItemWidth(floorf((ImGui::GetContentRegionAvail().x - 58 * UW) / UW) * UW);
            if (extra)
                extra();
            for (auto &x : list)
                x.second.draw();
            ImGui::PopItemWidth();
            ImGui::EndTable();
        };
        auto row = [](const char *k, const char *tip)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(k);
            ImGui::SetItemTooltip("%s", tip);
            ImGui::TableSetColumnIndex(1);
        };
        if (sel == 0)
            table(st::settings_user_interface, [&] {
                row("Theme", "Dark uses Passband's colours; the others keep SatDump's");
                ImGui::Combo("##theme", &st::selected_theme, st::themes_str.c_str());
            });
        else if (sel == 1)
        {
            table(st::settings_general, [&] {
                row("OpenCL device", "Speeds up some image work, such as projections");
                ImGui::Combo("##opencl", &st::opencl_devices_id, st::opencl_devices_str.c_str());
            });
            gap();
            ImGui::BeginDisabled(st::tles_are_update);
            if (ImGui::Button("Update satellite orbits now"))
                orbits::update();
            ImGui::EndDisabled();
            time_t last = getValueOrDefault<time_t>(config::main_cfg["user"]["tles_last_updated"], 0);
            char t[60] = "never updated";
            if (last)
                strftime(t, sizeof t, "last updated %Y-%m-%d %H:%M UTC", gmtime(&last));
            ImGui::SameLine();
            ImGui::TextDisabled("%s", t);
            if (ImGui::Button("Clear saved map tiles"))
            {
                std::error_code ec;
                std::filesystem::remove_all(satdump::user_path + "/osm_tiles/", ec);
            }
        }
        else if (sel == 2)
            table(st::settings_output_directories);
        else if (sel < (int)adv)
            config::plugin_config_handlers[sel - plugins].render();
        else
        {
            auto &m = config::main_cfg, &d = config::master_cfg;
            int k = sel - adv;
            bool reset = ImGui::Button("Reset this section");
            gap();
            if (k == 0)
            {
                widgets::JSONTreeEditor(m["tle_settings"], "tle_settings", false);
                if (reset)
                    m["tle_settings"] = d["tle_settings"];
            }
            else if (k == 1)
            {
                widgets::JSONTreeEditor(m["advanced_settings"], "advanced_settings");
                if (reset)
                    m["advanced_settings"] = d["advanced_settings"];
            }
            else if (k == 2)
            {
                widgets::JSONTreeEditor(m["viewer"]["instruments"], "instrument_settings");
                if (reset)
                    m["viewer"]["instruments"] = d["viewer"]["instruments"];
            }
            else
            {
                widgets::JSONTreeEditor(pipelines_json, "pipelines");
                if (reset)
                    pipelines_json = pipelines_system_json;
            }
        }
        r.reset();
        end_card();
        ImGui::SetCursorScreenPos(p + ImVec2(UW, s.y - 4 * UH));
        if (chunky("Save settings", left - 2 * UW, LIME))
        {
            auto &m = config::main_cfg;
            auto &dev = st::opencl_devices_enum[st::opencl_devices_id];
            m["satdump_general"]["opencl_device"]["platform"] = dev.platform_id;
            m["satdump_general"]["opencl_device"]["device"] = dev.device_id;
            opencl::resetOCLContext();
            for (auto &x : st::settings_user_interface)
                m["user_interface"][x.first]["value"] = x.second.getValue();
            for (auto &x : st::settings_general)
                m["satdump_general"][x.first]["value"] = x.second.getValue();
            for (auto &x : st::settings_output_directories)
                m["satdump_directories"][x.first]["value"] = x.second.getValue();
            m["user_interface"]["theme"]["value"] = st::themes[st::selected_theme];
            for (auto &h : config::plugin_config_handlers)
                h.save();
            config::saveUserConfig();
            if (st::advanced_mode)
                savePipelines();
            st::advanced_mode = getValueOrDefault(m["user_interface"]["advanced_mode"]["value"], false);
            logger->info("Settings saved. Some take effect after a restart.");
            update_ui = true;
        }
    }

    void about(ImVec2 p, ImVec2 s)
    {
        begin_card("##about", "About", p, s, LIME, nullptr, 0);
        art_satellite(ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail(), "Thank you to everyone who contributes to SatDump", "Passband runs on their work  \u00b7  github.com/SatDump/SatDump");
        end_card();
    }

    // ------------------------------------------------------------ frame around the pages

    bool log_open = false;

    void header(float width, const std::vector<std::string> &names)
    {
        ImDrawList *l = ImGui::GetWindowDrawList();
        float t = ImGui::GetTime();
        logo(l, cells(1, 0), "PASSBAND", fmodf(t * 5, 40));
        auto &a = *recorder_app;
        std::vector<const char *> n;
        for (auto &s : names)
            n.push_back(s.c_str());
        ImGui::SetCursorScreenPos(cells(20, 0));
        float used = 0;
        for (auto &s : names)
            used += ImGui::CalcTextSize(s.c_str()).x + 4 * UW;
        ImGui::BeginChild("##nav", ImVec2(used, 2 * UH));
        int was = page;
        tabs("##pages", n.data(), n.size(), page, LIME);
        if (deck::want_tab >= 0)
        {
            page = ImMin(deck::want_tab, (int)n.size() - 1);
            deck::want_tab = -1;
        }
        if (page != was)
            transition();
        ImGui::EndChild();

        // Right side: a small live equaliser fed by the spectrum, what is running, and the time.
        char clock[32];
        time_t now = time(nullptr);
        strftime(clock, sizeof clock, "%H:%M:%S UTC", gmtime(&now));
        float x = width - (strlen(clock) + 1) * UW, limit = 20 * UW + used;
        if (x > limit)
            text(l, ImVec2(x, 0), WHITE, clock);
        auto chip = [&](const std::string &s, ImU32 c)
        {
            float w = ImGui::CalcTextSize(s.c_str()).x;
            if (x - w - 3 * UW < limit)
                return;
            x -= w + 3 * UW;
            text(l, ImVec2(x, 0), c, s.c_str());
        };
        float pulse = .5f + .5f * sinf(t * 5);
        if (a.is_recording)
            chip("\u25cf Recording", blend(RED, INK, pulse * .6f));
        if (listen::running())
            chip("\u266a " + std::string(listen::names[ear.mode]) + " " + mhz(a.frequency_hz + ear.offset, 4), listen::hearing() ? SUN : DIM);
        if (adsb::running())
        {
            std::lock_guard<std::mutex> g(adsb::mutex());
            chip(std::to_string(adsb::tracker().planes.size()) + " planes", SKY);
        }
        if (a.is_processing || processing::is_processing)
            chip(spin() + " Decoding", PINK);
        chip(a.is_started ? "\u25cf " + mhz(a.frequency_hz) + " MHz" : "\u25cb Radio off", a.is_started ? blend(LIME, INK, pulse * .4f) : DIM);
        if (a.is_started && x - 18 * UW > limit)
        {
            static float level[14];
            static const char *bar[] = {" ", "\u2581", "\u2582", "\u2583", "\u2584", "\u2585", "\u2586", "\u2587", "\u2588"};
            auto &f = *a.fft_plot;
            for (int i = 0; i < 14; i++)
            {
                float v = -INFINITY;
                for (int k = f.values_size * i / 14; k < f.values_size * (i + 1) / 14; k += 3)
                    v = std::max(v, f.values[k]);
                v = ImClamp((v - f.scale_min) / (f.scale_max - f.scale_min), 0.f, 1.f);
                level[i] += ((std::isfinite(v) ? v : 0) - level[i]) * .35f;
                text(l, ImVec2(x - (16 - i) * UW, 0), rainbow(i / 16.f), bar[ImClamp((int)(level[i] * 8.99f), 0, 8)]);
            }
        }
        std::string rule;
        for (int i = (int)(limit / UW); i < width / UW - 1; i++)
            rule += "\u2500";
        text(l, ImVec2(limit, UH), EDGE, rule.c_str());
    }

    void footer(ImVec2 p, float width)
    {
        ImDrawList *l = ImGui::GetWindowDrawList();
        l->AddRectFilled(p, p + ImVec2(width, UH), IM_COL32(21, 21, 24, 255));
        auto &s = *status_logger_sink;
        std::string lvl = s.lvl, msg = s.str;
        ImU32 c = lvl == "Warning" ? ORANGE : lvl == "Error" || lvl == "Critical" ? RED : SKY;
        const char *hint = "F1 keys   F2 live image   F3 log   Ctrl+Q quit ";
        float hw = ImGui::CalcTextSize(hint).x;
        text(l, p + ImVec2(UW, 0), c, "\u25cf");
        l->PushClipRect(p, p + ImVec2(width - hw - 3 * UW, UH), true);
        text(l, p + ImVec2(3 * UW, 0), IM_COL32(200, 200, 208, 255), msg.c_str());
        l->PopClipRect();
        text(l, p + ImVec2(width - hw, 0), DIM, hint);
        ImGui::SetCursorScreenPos(p);
        if (ImGui::InvisibleButton("##openlog", ImVec2(width - hw, UH)))
            log_open = !log_open;
    }

    // Warnings and errors, newest at the bottom, clear of the footer and the card edges.
    void toasts()
    {
        std::lock_guard<std::mutex> g(notify_logger_sink->notify_mutex);
        auto &all = ImGui::notifications;
        all.erase(std::remove_if(all.begin(), all.end(), [](auto &t) { return t.get_phase() == ImGuiToastPhase_Expired; }), all.end());
        ImVec2 s = ImGui::GetIO().DisplaySize;
        float w = std::min(floorf(s.x / UW) - 6, 54.f), y = s.y - 3 * UH;
        ImGui::PushStyleColor(ImGuiCol_WindowBg, (ImVec4)style::theme.notification_bg);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        for (int i = (int)all.size() - 1; i >= 0; i--)
        {
            auto &t = all[i];
            ImVec2 size(w * UW, ceilf(ImGui::CalcTextSize(t.content.c_str(), nullptr, false, (w - 6) * UW).y / UH - .01f) * UH + 4 * UH);
            y -= size.y;
            if (y < s.y / 4)
                break;
            ImVec2 p(s.x - size.x - 3 * UW, y);
            ImGui::SetNextWindowPos(p);
            ImGui::SetNextWindowSize(size);
            ImGui::Begin(("##toast" + std::to_string(i)).c_str(), nullptr, (NOTIFY_TOAST_FLAGS & ~ImGuiWindowFlags_AlwaysAutoResize) | ImGuiWindowFlags_NoFocusOnAppearing);
            ImGuiUtils_BringCurrentWindowToFront();
            ImU32 col = t.type == ImGuiToastType_Error ? RED : t.type == ImGuiToastType_Warning ? ORANGE : t.type == ImGuiToastType_Success ? LIME : SKY;
            const char *icon = t.get_icon();
            begin_card("##text", ((icon ? std::string(icon) + "  " : "") + t.title).c_str(), p, size, col, nullptr, 2);
            gap();
            ImGui::PushTextWrapPos(0);
            ImGui::TextUnformatted(t.content.c_str());
            ImGui::PopTextWrapPos();
            end_card();
            ImGui::End();
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    void log_window()
    {
        ImVec2 s = ImGui::GetIO().DisplaySize;
        float h = floorf(s.y * .4f / UH) * UH;
        ImGui::SetNextWindowPos(ImVec2(0, s.y - h - UH));
        ImGui::SetNextWindowSize(ImVec2(s.x, h));
        ImGui::SetNextWindowFocus();
        ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(16, 16, 19, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("##log", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        ImGui::PopStyleVar();
        begin_card("##loglines", "Log", ImVec2(0, s.y - h - UH), ImVec2(s.x, h), SKY, "F3 closes");
        status_logger_sink->LoggerSinkWidget::draw();
        end_card();
        ImGui::End();
        ImGui::PopStyleColor();
    }
}

namespace radio
{
    bool tracking_planes() { return was.on; }
    bool started() { return recorder_app->is_started; }
    double tuned() { return recorder_app->frequency_hz; }
    void tune(double hz)
    {
        recorder_app->set_frequency(hz);
        ear.offset = 0;
    }

    std::string track_planes(bool on)
    {
        auto &a = *recorder_app;
        if (on == was.on)
            return "";
        if (!on)
            return give_back(a), "";
        if (a.is_processing || a.is_recording || a.vfo_list.size())
            return "The radio is decoding or recording. Stop that on the Receive page first.";
        if (!a.source_ptr)
            return "Choose a radio on the Receive page first.";
        was = {true, a.is_started, a.frequency_hz, a.source_ptr->get_samplerate(), a.current_decimation, nullptr};
        ear_on = false;
        bool file = dynamic_cast<FileSource *>(a.source_ptr.get()); // plays at the rate it was recorded
        if (a.is_started)
            a.stop();
        a.current_decimation = 1;
        if (!file)
        {
            was.source = a.source_ptr->get_settings();
            for (uint64_t rate : {2400000, 2500000, 3000000, 4000000, 5000000, 6000000, 8000000, 10000000})
                try
                {
                    a.source_ptr->set_samplerate(rate);
                    break;
                }
                catch (std::exception &)
                {
                }
            nlohmann::json j = was.source;
            if (j.contains("agc") && j.contains("ppm_correction")) // RTL-SDR: these short pulses need all its gain
            {
                j["agc"] = false, j["gain"] = 49.6;
                a.source_ptr->set_settings(j);
            }
        }
        a.set_frequency(adsb::FREQUENCY);
        a.start();
        std::string wrong;
        if (!a.is_started)
            wrong = "The radio did not start. Is it plugged in, and not in use by another program?";
        else if (a.get_samplerate() < adsb::MIN_RATE)
            wrong = "This needs a radio that receives 2.4 MHz at once.";
        if (wrong.size())
        {
            was.ran &= a.is_started;
            give_back(a);
        }
        return wrong;
    }
}

namespace station
{
    void moved(const orbits::Station &s)
    {
        if (auto *t = recorder_app ? recorder_app->tracking_widget : nullptr)
        {
            t->qth_lat = s.lat, t->qth_lon = s.lon, t->qth_alt = s.alt;
            t->object_tracker.setQTH(s.lon, s.lat, s.alt);
            t->auto_scheduler.setQTH(s.lon, s.lat, s.alt);
        }
    }
}

namespace orbits
{
    bool updating() { return settings::tles_are_update; }
    double updated() { return getValueOrDefault<time_t>(config::main_cfg["user"]["tles_last_updated"], 0); }
    void update()
    {
        ui_thread_pool.push([](int) {
            settings::tles_are_update = true;
            updateTLEFile(satdump::user_path + "/satdump_tles.txt");
            settings::tles_are_update = false;
        });
    }
}

namespace ui
{
    void init()
    {
        load_listen();
        page = config::main_cfg.contains("cli") && config::main_cfg["cli"].contains("start_recorder_device") ? 0 : processing::is_processing ? 1 : 0;
        // The footer replaces SatDump's status bar, which only listens when that bar is enabled.
        if (!status_logger_sink->is_shown())
            logger->add_sink(status_logger_sink);
        logger->info("Ready. %d signal types, %d radios and sources.", (int)pipelines.size(), (int)recorder_app->sources.size());
        transition();
    }

    void draw()
    {
        update_planes(*recorder_app);
        update_listen(*recorder_app);
        if (update_ui)
        {
            style::setStyle();
            style::setFonts(1);
            update_ui = false;
        }
        if (deck::want_log)
        {
            log_open = !log_open;
            deck::want_log = false;
        }
        ImVec2 s = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(s);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("##passband", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        std::vector<std::string> names = {"Receive", "Decode", "Images", "Planes", "SatTrack"};
        for (auto &x : other_apps)
            names.push_back(x->get_name());
        names.push_back("Settings");
        names.push_back("About");
        header(s.x, names);
        ImVec2 p(0, 2 * UH), body(s.x, s.y - 3 * UH);
        int extra = other_apps.size();
        ImGui::PushID(page);
        if (page == 0)
            receive(p, body);
        else if (page == 1)
            decode(p, body);
        else if (page == 2)
            images(p, body);
        else if (page == 3)
            planes::draw(p, body);
        else if (page == 4)
            sattrack::draw(p, body);
        else if (page < 5 + extra)
        {
            begin_card("##app", names[page].c_str(), p, body, VIOLET, nullptr, 0);
            other_apps[page - 5]->draw();
            end_card();
        }
        else if (page == 5 + extra)
            settings_page(p, body);
        else
            about(p, body);
        ImGui::PopID();
        footer(ImVec2(0, s.y - UH), s.x);
        ImGui::End();
        if (log_open)
            log_window();
        station::dialog();
        toasts();
    }
}
