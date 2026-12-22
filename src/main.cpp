// Passband: SatDump's complete GUI inside a terminal.
#include "kit.h"
#include "funcube.h"
#include "listen.h"
#include "pages.h"
#include "common/cli_utils.h"
#include "common/detect_header.h"
#include "core/backend.h"
#include "core/config.h"
#include "core/pipeline.h"
#include "core/style.h"
#include "init.h"
#include "libs/ctpl/ctpl_stl.h"
#include "logger.h"
#include "common/tracking/tle.h"
#include <csignal>
#include <fcntl.h>
#include <filesystem>
#include <unistd.h>

// SatDump's GUI library has no installed headers; these are the entry points it exports.
namespace satdump
{
    extern bool update_ui;
    extern ctpl::thread_pool ui_thread_pool;
    void initMainUI();
    void exitMainUI();
    namespace processing
    {
        extern bool is_processing;
        void process(std::string pipeline, std::string level, std::string input, std::string output, nlohmann::json parameters);
    }
}

static volatile sig_atomic_t signalled = 0;
static bool leave = false;
static Frame screen;

static void help_window()
{
    static bool open = false;
    if (deck::want_help)
    {
        open = !open;
        deck::want_help = false;
    }
    if (!open)
        return;
    static const char *rows[][2] = {
        {"Alt+1 to Alt+9", "Switch the page"}, {"Arrows", "Move between controls"}, {"Space or Enter", "Press a button, flip a switch, open a list"}, {"Tab", "Next field"}, {"Escape", "Close a list or leave a field"},
        {"F1", "Show or hide this window"}, {"F2", "Show or hide the live image"}, {"F3", "Show or hide the log"}, {"Ctrl+Q", "Quit"}, {"", ""},
        {"Frequency digit", "Click it, then press or hold up or down, or type"}, {"", "Left and right choose the digit, Enter types it in MHz"}, {"", "Scroll to change, right-click to zero it and the rest"}, {"Slider", "Ctrl+click to type a value"},
        {"Spectrum", "Double-click to tune there"}, {"", "Drag its lower edge to resize"}, {"", "While listening, click or drag to choose what you hear"}, {"Shift+X and arrows", "Move FFT max (up, down) or min (left, right)"},
        {"Map", "Scroll to zoom, drag to move, click a plane to choose it"}, {"SatTrack panel title", "Drag it onto another panel to swap the two"},
        {"Picture", "Scroll to zoom, drag to move, double right-click to fit"}, {"Footer message", "Click it to open the log"}};
    ImVec2 s = ImGui::GetIO().DisplaySize, z = ImMin(ImVec2(84 * UW, (IM_ARRAYSIZE(rows) + 4) * UH), s);
    ImVec2 p(floorf((s.x - z.x) / 2 / UW) * UW, floorf((s.y - z.y) / 2 / UH) * UH);
    ImGui::SetNextWindowPos(p);
    ImGui::SetNextWindowSize(z);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##help", &open, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    kit::begin_card("##keys", "Keys and mouse", p, z, kit::LIME, "Esc closes");
    kit::gap();
    for (auto &r : rows)
    {
        ImGui::TextColored(ImColor(kit::SKY), "%s", r[0]);
        ImGui::SameLine(22 * UW);
        ImGui::TextUnformatted(r[1]);
    }
    kit::end_card();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        open = false;
    ImGui::End();
}

static void quit_window()
{
    if (deck::want_quit)
    {
        deck::want_quit = false;
        ImGui::OpenPopup("Quit Passband?");
    }
    ImVec2 s = ImGui::GetIO().DisplaySize, z(54 * UW, 9 * UH), p(floorf((s.x - z.x) / 2 / UW) * UW, floorf((s.y - z.y) / 2 / UH) * UH);
    ImGui::SetNextWindowPos(p);
    ImGui::SetNextWindowSize(z);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool shown = ImGui::BeginPopupModal("Quit Passband?", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
    ImGui::PopStyleVar();
    if (!shown)
        return;
    kit::begin_card("##quit", "Quit Passband?", p, z, kit::ORANGE);
    kit::gap();
    ImGui::TextUnformatted("Any reception, recording or decoding will stop.");
    kit::gap();
    float w = floorf((ImGui::GetContentRegionAvail().x / UW - 2) / 2) * UW;
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    bool quit = kit::chunky("Quit", w, kit::ORANGE);
    ImGui::SameLine(w + 2 * UW);
    bool stay = kit::chunky("Stay", w, kit::LIME) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    if (quit || (enter && !stay && !ImGui::IsItemFocused())) // Enter quits, unless Tab moved to Stay
        leave = true;
    kit::end_card();
    if (stay)
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

static void begin_frame()
{
    static float last_uh = 0;
    static double last = 0;
    ImGuiIO &io = ImGui::GetIO();
    if (last_uh != UH) // the terminal font changed shape
    {
        last_uh = UH;
        style::setStyle();
        style::setFonts(1);
    }
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    double now = t.tv_sec + t.tv_nsec / 1e9;
    io.DeltaTime = last ? std::max(1e-4, now - last) : .05;
    last = now;
    io.DisplaySize = ImVec2(term::cols * UW, term::rows * UH);
    deck::graphs.clear();
    deck::nav_list = nullptr;
    ImGui::NewFrame();
}

static void end_frame()
{
    if (deck::config_ready)
    {
        picker::draw();
        help_window();
        quit_window();
    }
    ImGui::Render();
    render::frame(ImGui::GetDrawData(), screen);
    kit::effects(screen);
    term::present(screen);
}

// Collects SatDump's start-up messages for the start screen.
struct BootLog : slog::LoggerSink
{
    std::mutex mtx;
    std::vector<std::string> lines;
    void receive(slog::LogMsg m) override
    {
        std::lock_guard<std::mutex> g(mtx);
        lines.push_back(m.str);
    }
};

int main(int argc, char *argv[])
{
    if (std::filesystem::path(argv[0]).filename() == "zenity")
        return picker::client(argc, argv);
    if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")))
    {
        puts("Passband: SatDump in your terminal\n\n"
             "  passband                                              open the interface\n"
             "  passband --source rtlsdr --start_recorder_device      open it with a radio running\n"
             "  passband PIPELINE LEVEL INPUT OUTPUT [--option value]  decode a file and show it\n\n"
             "Press F1 inside for keys. Set PASSBAND_GRAPHICS=blocks to draw graphs with text blocks.\n"
             "Settings are shared with SatDump in ~/.config/satdump.");
        return 0;
    }
    if (!isatty(0) || !isatty(1))
    {
        fputs("Passband needs a terminal.\n", stderr);
        return 1;
    }
    std::error_code ec;
    std::string self = std::filesystem::read_symlink("/proc/self/exe", ec);
    std::string cache = std::string(getenv("XDG_CACHE_HOME") ? getenv("XDG_CACHE_HOME") : std::string(getenv("HOME")) + "/.cache") + "/passband";
    std::filesystem::create_directories(cache, ec);
    puts("Starting SatDump...");
    fflush(stdout);
    int keep = dup(1);
    // SatDump prints its log to the terminal, which would scribble over the interface.
    int log = open((cache + "/passband.log").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(log, 1);
    dup2(log, 2);
    close(log);
    picker::start(self.c_str());

    initLogger();
    bool run = argc >= 5 && argv[1][0] != '-';
    satdump::processing::is_processing = run;
    nlohmann::json params;
    if (run)
        params = parse_common_flags(argc - 5, &argv[5]);

    backend::device_scale = 1;
    backend::rebuildFonts = [] {};
    backend::setMousePos = [](int x, int y) { ImGui::GetIO().AddMousePosEvent(x, y); };
    backend::setIcon = [](uint8_t *, int, int) {};
    render::setup_textures();
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.SetClipboardTextFn = [](void *, const char *t) { term::set_clipboard(t); };

    if (!term::open())
    {
        dprintf(keep, "Passband could not set up this terminal.\n");
        return 1;
    }
    style::setStyle();
    style::setFonts(1);

    // SatDump loads its plugins and orbits in the background while the start screen plays.
    auto boot = std::make_shared<BootLog>();
    logger->add_sink(boot);
    std::atomic<bool> loaded{false};
    std::thread loader([&] {
        satdump::tle_do_update_on_init = false;
        funcube::register_module();
        satdump::initSatdump(true);
        funcube::register_pipeline();
        loaded = true;
    });
    float shown = 0;
    while (!loaded || shown < 1.7f)
    {
        begin_frame();
        shown += ImGui::GetIO().DeltaTime;
        {
            std::lock_guard<std::mutex> g(boot->mtx);
            kit::splash(shown, loaded, boot->lines);
        }
        end_frame();
        term::read_input(33);
        if (deck::want_quit && !loaded)
            deck::want_quit = false;
        if (loaded && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            break;
    }
    loader.join();
    logger->del_sink(boot);
    deck::config_ready = true;
    if (run && !satdump::getPipelineFromName(argv[1]).has_value())
        run = satdump::processing::is_processing = false;
    // SatDump asks www.celestrak.org, which now redirects (not followed) and answers in CSV unless told otherwise.
    for (auto *cfg : {&satdump::config::master_cfg, &satdump::config::main_cfg})
        if (auto &u = (*cfg)["tle_settings"]["url_template"]; u == "http://www.celestrak.org/NORAD/elements/gp.php?CATNR=%NORAD%")
            u = "https://celestrak.org/NORAD/elements/gp.php?CATNR=%NORAD%&FORMAT=tle";
    satdump::config::main_cfg["cli"] = {};
    if (argc > 1 && !run)
        satdump::config::main_cfg["cli"] = parse_common_flags(argc - 1, &argv[1], {{"source_id", typeid(std::string)}});
    style::setStyle();
    style::setFonts(1);
    satdump::initMainUI();
    ui::init();
    live::start();
    if (run)
    {
        std::vector<std::string> a(argv + 1, argv + 5);
        try_get_params_from_input_file(params, a[2]);
        satdump::ui_thread_pool.push([a, params](int) { satdump::processing::process(a[0], a[1], a[2], a[3], params); });
    }
    satdump::ui_thread_pool.push([](int) { satdump::autoUpdateTLE(satdump::user_path + "/satdump_tles.txt"); });
    for (int s : {SIGINT, SIGTERM, SIGHUP})
        signal(s, [](int) { signalled = 1; });

    double busy_until = 0;
    while (!leave && !signalled)
    {
        // 20 frames a second while something moves, 8 when it doesn't.
        size_t before = screen.regions.size();
        uint64_t sum = 0;
        for (auto &r : screen.regions)
            sum += r.hash;
        begin_frame();
        ui::draw();
        end_frame();
        uint64_t after = 0;
        for (auto &r : screen.regions)
            after += r.hash;
        if (after != sum || before != screen.regions.size())
            busy_until = ImGui::GetTime() + 2;
        if (term::read_input(GImGui->InputEventsQueue.Size ? 1 : ImGui::GetTime() < busy_until ? 45 : 120))
            busy_until = ImGui::GetTime() + 2;
    }

    live::stop();
    radio::track_planes(false); // so its settings are not what the radio starts with next time
    listen::stop();
    satdump::exitMainUI();
    term::close();
    picker::stop();
    dprintf(keep, "\r\x1b[K");
    // SatDump's worker threads may still be busy; its own GUI leaves the same way.
    quick_exit(0);
}
