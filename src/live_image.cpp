// Draws Meteor pictures strip by strip while the frames are still arriving. SatDump itself only
// builds them after the pass, so this follows the frame file it is writing.
#include "kit.h"
#include "funcube.h"
#include "common/ccsds/ccsds_aos/demuxer.h"
#include "common/ccsds/ccsds_aos/vcdu.h"
#include "core/style.h"
#include "imgui/imgui_image.h"
#include "logger.h"
#include "lrpt_msumr_reader.h"
#include <algorithm>
#include <atomic>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace
{
    constexpr int W = 1568, MAX_SCANS = 1400;
    struct Mode
    {
        const char *name;
        int ch[3];
    };
    const Mode MODES[] = {{"Colour 2-2-1", {1, 1, 0}}, {"Colour 3-2-1", {2, 1, 0}}, {"Channel 1", {0, 0, 0}}, {"Channel 2", {1, 1, 1}}, {"Channel 3", {2, 2, 2}}, {"Channel 4 (infrared)", {3, 3, 3}}, {"Channel 5 (infrared)", {4, 4, 4}}, {"Channel 6 (infrared)", {5, 5, 5}}};

    std::mutex mtx; // guards everything the decoder thread shares with the panel
    std::vector<uint8_t> gray[6];
    int lines = 0;
    uint64_t version = 0;
    bool present[6];
    std::string source;
    bool writing = false;

    std::thread worker;
    std::atomic<bool> running{false};
    int visible = -1; // -1: show as soon as a picture is being received
    int mode = -1;    // -1: pick from the channels that are on the air
    bool flip = false;

    std::string open_frame_file() // the LRPT frame file this process is writing, if any
    {
        std::string found;
        DIR *d = opendir("/proc/self/fd");
        if (!d)
            return found;
        while (dirent *e = readdir(d))
        {
            char path[4096];
            ssize_t n = readlinkat(dirfd(d), e->d_name, path, sizeof path - 1);
            if (n < 5)
                continue;
            path[n] = 0;
            std::string p(path);
            if (p.size() < 5 || p.compare(p.size() - 5, 5, ".cadu") || p.find("lrpt") == std::string::npos)
                continue;
            int flags = fcntl(atoi(e->d_name), F_GETFL);
            if (flags >= 0 && (flags & O_ACCMODE) != O_RDONLY)
                found = p;
        }
        closedir(d);
        return found;
    }

    void work()
    {
        using namespace meteor::msumr::lrpt;
        std::unique_ptr<MSUMRReader> reader;
        std::unique_ptr<ccsds::ccsds_aos::Demuxer> demux;
        std::ifstream in;
        std::string file;
        int done = 0, base = -1, common = -1;
        while (running)
        {
            std::string now = open_frame_file();
            {
                std::lock_guard<std::mutex> g(mtx);
                writing = !now.empty();
            }
            if (!now.empty() && now != file)
            {
                file = now;
                in = std::ifstream(file, std::ios::binary);
                reader = std::make_unique<MSUMRReader>(true);
                demux = std::make_unique<ccsds::ccsds_aos::Demuxer>(882, true);
                done = 0;
                base = common = -1;
                std::lock_guard<std::mutex> g(mtx);
                for (auto &p : gray)
                    p.clear();
                lines = 0;
                std::fill_n(present, 6, false);
                source = file;
                version++;
            }
            bool got = false;
            uint8_t cadu[1024];
            while (running && reader)
            {
                auto at = in.tellg();
                if (!in.read((char *)cadu, sizeof cadu)) // half a frame so far: come back for it
                {
                    in.clear();
                    in.seekg(at);
                    break;
                }
                if (ccsds::ccsds_aos::parseVCDU(cadu).vcid != 5)
                    continue;
                for (auto &pkt : demux->work(cadu))
                    reader->work(pkt);
                got = true;
            }
            if (got)
            {
                int first[6], last[6], off[6], c = 0;
                bool on[6];
                for (int i = 0; i < 6; i++)
                {
                    auto r = reader->correlateChannels(i, i);
                    first[i] = r[0], last[i] = r[1], off[i] = r[2];
                    on[i] = off[i] > 0 && first[i] <= last[i] && last[i] < MAX_SCANS;
                    if (on[i])
                        c = std::max(c, off[i]);
                }
                int b = INT32_MAX, e = 0;
                for (int i = 0; i < 6; i++)
                    if (on[i])
                    {
                        b = std::min(b, first[i] - (c - off[i]));
                        e = std::max(e, last[i] - (c - off[i]));
                    }
                b = std::max(b, 0);
                if (b < e)
                {
                    if (b != base || c != common) // a channel started earlier than thought: lay out again
                        done = 0, base = b, common = c;
                    int from = std::max(0, done - 2), n = e - b;
                    std::vector<uint8_t> part[6];
                    for (int i = 0; i < 6; i++)
                        if (on[i] && from < n)
                        {
                            auto img = reader->getChannel(i, 0, b + from, e, c);
                            part[i].assign((uint8_t *)img.raw_data(), (uint8_t *)img.raw_data() + img.width() * img.height());
                        }
                    std::lock_guard<std::mutex> g(mtx);
                    for (int i = 0; i < 6; i++)
                        if (on[i])
                        {
                            present[i] = true;
                            gray[i].resize((size_t)n * 8 * W);
                            size_t o = (size_t)from * 8 * W;
                            if (o < gray[i].size())
                                std::copy_n(part[i].begin(), std::min(part[i].size(), gray[i].size() - o), gray[i].begin() + o);
                        }
                    done = n;
                    lines = n * 8;
                    version++;
                }
            }
            for (int i = 0; i < 5 && running; i++)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    struct Stretch
    {
        uint8_t map[256];
    };
    Stretch stretch(const std::vector<uint8_t> &p) // spreads the used brightness range over 0..255
    {
        size_t h[256] = {}, n = 0;
        for (size_t i = 0; i < p.size(); i += 7)
            if (p[i])
                h[p[i]]++, n++;
        int lo = 1, hi = 255;
        size_t a = 0;
        for (; lo < 254 && (a += h[lo]) < n / 100; lo++)
            ;
        a = 0;
        for (; hi > lo + 1 && (a += h[hi]) < n / 200; hi--)
            ;
        Stretch s;
        for (int v = 0; v < 256; v++)
            s.map[v] = v == 0 ? 0 : (uint8_t)std::clamp((v - lo) * 255 / std::max(hi - lo, 24), 0, 255);
        return s;
    }
}

namespace live
{
    void start()
    {
        running = true;
        worker = std::thread(work);
    }
    void stop()
    {
        running = false;
        if (worker.joinable())
            worker.join();
    }
    bool shown()
    {
        std::lock_guard<std::mutex> g(mtx);
        return visible == 1 || (visible == -1 && !source.empty());
    }
    void toggle()
    {
        if (funcube::active() && !funcube::running() && !shown())
            funcube::dismiss(); // finished telemetry sits in the same place
        else
            visible = shown() ? 0 : 1;
    }
    float panel_width(float total)
    {
        if (!shown() || total < 150 * UW)
            return 0;
        return floorf(std::clamp(total * .27f, 36 * UW, 80 * UW) / UW) * UW;
    }

    std::string note()
    {
        std::lock_guard<std::mutex> g(mtx);
        return writing ? "receiving" : lines ? "finished" : "waiting";
    }

    void draw()
    {
        static unsigned tex = 0;
        static uint64_t drawn = 0;
        static int drawn_mode = -1, tex_lines = 0;
        static float reveal = 0;
        static std::string last_source;
        static bool on[6], active;
        static int used = 0;
        {
            std::lock_guard<std::mutex> g(mtx);
            active = writing;
            std::copy_n(present, 6, on);
            used = mode >= 0 ? mode : on[1] && on[0] ? (on[2] ? 1 : 0) : on[0] ? 2 : on[1] ? 3 : on[2] ? 4 : on[4] ? 6 : on[3] ? 5 : 7;
            if (last_source != source)
            {
                last_source = source;
                reveal = 0;
                tex_lines = 0;
            }
            if (lines && (drawn != version || drawn_mode != used))
            {
                if (!tex)
                    tex = makeImageTexture();
                std::vector<uint32_t> px((size_t)W * lines, 0xff000000);
                for (int k = 0; k < 3; k++)
                {
                    auto &src = gray[MODES[used].ch[k]];
                    Stretch s = stretch(src);
                    size_t n = std::min(src.size(), px.size());
                    for (size_t i = 0; i < n; i++)
                        px[i] |= (uint32_t)s.map[src[i]] << (8 * k);
                }
                updateMMImageTexture(tex, px.data(), W, lines);
                tex_lines = lines;
                drawn = version;
                drawn_mode = used;
            }
        }
        // Lines come in groups of eight; uncover them one after another.
        float dt = std::min(ImGui::GetIO().DeltaTime, .2f);
        reveal = std::min<float>(tex_lines, reveal + std::max(dt * 9.f, (tex_lines - reveal) * std::min(1.f, dt * 1.6f)));

        {
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 18 * UW);
            if (ImGui::BeginCombo("##livemode", (std::string(mode < 0 ? "Auto: " : "") + MODES[used].name).c_str()))
            {
                if (ImGui::Selectable("Automatic", mode < 0))
                    mode = -1;
                for (int i = 0; i < 8; i++)
                {
                    bool ok = on[MODES[i].ch[0]] && on[MODES[i].ch[1]] && on[MODES[i].ch[2]];
                    if (ImGui::Selectable(MODES[i].name, mode == i, ok ? 0 : ImGuiSelectableFlags_Disabled))
                        mode = i;
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::Checkbox("Flip", &flip);
            ImGui::SameLine();
            ImGui::TextDisabled("%5d", (int)reveal);

            ImVec2 p = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
            room.y = floorf(room.y / UH) * UH;
            ImDrawList *l = ImGui::GetWindowDrawList();
            if (reveal < 1 || !tex)
            {
                kit::art_satellite(p, room, active ? "Locking on to the signal" : "No picture yet", active ? "Lines appear as soon as frames decode" : "Start decoding a Meteor satellite");
            }
            else if (room.y > 0)
            {
                float per = room.x / W, fit = room.y / per; // image lines that fit the panel
                float from = std::max(0.f, reveal - fit), h = (reveal - from) * per;
                ImVec2 a(0, from / tex_lines), b(1, reveal / tex_lines);
                deck::mark_graph(l, ImRect(p, p + room));
                if (flip) // an upward pass is received upside down: grow from the bottom instead
                    l->AddImage((void *)(intptr_t)tex, ImVec2(p.x, p.y + room.y - h), p + room, ImVec2(1, b.y), ImVec2(0, a.y));
                else
                    l->AddImage((void *)(intptr_t)tex, p, p + ImVec2(room.x, h), a, b);
                if (active)
                {
                    float y = flip ? p.y + room.y - h : p.y + h;
                    l->AddRectFilled(ImVec2(p.x, y - 1), ImVec2(p.x + room.x, y + 1), style::theme.green);
                }
            }
        }
    }
}
