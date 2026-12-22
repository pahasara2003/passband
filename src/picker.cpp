// SatDump opens files by running "zenity". Passband puts itself first in PATH under that name and
// answers from inside the terminal, so every Open and Save button works without a desktop window.
#include "kit.h"
#include "imgui/imgui_stdlib.h"
#include "logger.h"
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
    struct Request
    {
        int fd = -1;
        bool save = false, folder = false, confirm = false;
        std::string title;
        fs::path dir;
        std::string name;
    };
    std::mutex mtx;
    std::vector<Request> queue;
    Request cur;
    bool have = false;
    std::atomic<int> server{-1};
    std::thread listener;
    std::string run_dir;

    void answer(int fd, const std::string &s)
    {
        (void)!::send(fd, s.data(), s.size(), MSG_NOSIGNAL);
        close(fd);
    }

    void serve(int fd)
    {
        std::string s;
        char b[4096];
        ssize_t n;
        while ((n = read(fd, b, sizeof b)) > 0)
            s.append(b, n);
        Request r;
        r.fd = fd;
        std::string file;
        bool picking = false;
        for (size_t i = 0; i < s.size();)
        {
            std::string a = s.c_str() + i;
            i += a.size() + 1;
            auto val = [&](const char *k) { return a.compare(0, strlen(k), k) == 0 ? a.substr(strlen(k)) : std::string(); };
            if (a == "--file-selection")
                picking = true;
            else if (a == "--save")
                r.save = true;
            else if (a == "--directory")
                r.folder = true;
            else if (a == "--confirm-overwrite")
                r.confirm = true;
            else if (a == "--title")
                r.title = i < s.size() ? s.c_str() + i : "";
            else if (auto v = val("--title="); !v.empty())
                r.title = v;
            else if (auto v = val("--filename="); !v.empty())
                file = v;
            else if (auto v = val("--text="); !v.empty())
                logger->warn("%s", v.c_str());
        }
        if (!picking)
        {
            answer(fd, "");
            return;
        }
        std::error_code ec;
        fs::path p = file.empty() || file == "." || file == "./" ? fs::path(getenv("HOME")) : fs::absolute(file, ec);
        r.dir = r.save ? p.parent_path() : fs::is_directory(p, ec) ? p : p.parent_path();
        if (!fs::is_directory(r.dir, ec))
            r.dir = getenv("HOME");
        if (r.save)
            r.name = p.filename();
        std::lock_guard<std::mutex> g(mtx);
        queue.push_back(r);
    }
}

namespace picker
{
    int client(int argc, char **argv)
    {
        const char *path = getenv("PASSBAND_SOCKET");
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        strncpy(a.sun_path, path ? path : "", sizeof a.sun_path - 1);
        if (!path || connect(fd, (sockaddr *)&a, sizeof a))
            return 1;
        for (int i = 1; i < argc; i++)
            (void)!write(fd, argv[i], strlen(argv[i]) + 1);
        shutdown(fd, SHUT_WR);
        std::string r;
        char b[4096];
        ssize_t n;
        while ((n = read(fd, b, sizeof b)) > 0)
            r.append(b, n);
        if (r.empty())
            return 1;
        puts(r.c_str());
        return 0;
    }

    void start(const char *self)
    {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        run_dir = std::string(rt ? rt : "/tmp") + "/passband-gui-" + std::to_string(getpid());
        std::error_code ec;
        fs::create_directories(run_dir, ec);
        fs::permissions(run_dir, fs::perms::owner_all, ec);
        fs::create_symlink(self, run_dir + "/zenity", ec);
        std::string sock = run_dir + "/socket";
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        strncpy(a.sun_path, sock.c_str(), sizeof a.sun_path - 1);
        server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (::bind(server, (sockaddr *)&a, sizeof a) || listen(server, 4))
            return;
        setenv("PASSBAND_SOCKET", sock.c_str(), 1);
        setenv("PATH", (run_dir + ":" + (getenv("PATH") ? getenv("PATH") : "")).c_str(), 1);
        setenv("XDG_SESSION_DESKTOP", "gnome", 1); // otherwise kdialog wins on KDE
        listener = std::thread([] {
            int c;
            while ((c = accept4(server, nullptr, nullptr, SOCK_CLOEXEC)) >= 0)
                serve(c);
        });
    }

    void stop()
    {
        if (server >= 0)
        {
            shutdown(server, SHUT_RDWR);
            close(server);
        }
        if (listener.joinable())
            listener.join();
        std::error_code ec;
        for (auto n : {"/zenity", "/socket"})
            fs::remove(run_dir + n, ec);
        fs::remove(run_dir, ec);
    }

    void draw()
    {
        struct Entry
        {
            std::string name;
            bool dir;
            uintmax_t size;
        };
        static std::vector<Entry> list;
        static std::string filter, typed, chosen;
        static bool reload = false, overwrite = false, hidden = false;
        static double stamp = 0;
        if (!have)
        {
            std::lock_guard<std::mutex> g(mtx);
            if (queue.empty())
                return;
            cur = queue.front();
            queue.erase(queue.begin());
            have = reload = true;
            overwrite = false;
            filter.clear();
            chosen.clear();
            ImGui::OpenPopup("###picker");
        }
        auto finish = [&](const std::string &r)
        {
            answer(cur.fd, r);
            have = false;
            ImGui::CloseCurrentPopup();
        };
        auto go = [&](fs::path d)
        {
            cur.dir = d;
            reload = true;
            filter.clear();
            chosen.clear();
        };
        if (reload || ImGui::GetTime() - stamp > 3)
        {
            stamp = ImGui::GetTime();
            if (reload)
                typed = cur.dir;
            reload = false;
            list.clear();
            std::error_code ec;
            for (fs::directory_iterator it(cur.dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
            {
                std::error_code e2;
                bool d = it->is_directory(e2);
                std::string n = it->path().filename();
                if ((n[0] == '.' && !hidden) || (cur.folder && !d))
                    continue;
                list.push_back({n, d, d ? 0 : it->file_size(e2)});
            }
            std::sort(list.begin(), list.end(), [](auto &a, auto &b) { return a.dir != b.dir ? a.dir : strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
        }
        ImVec2 scr = ImGui::GetIO().DisplaySize;
        ImVec2 size(floorf(std::min(scr.x - 4 * UW, 96 * UW) / UW) * UW, floorf(std::min(scr.y - 4 * UH, 30 * UH) / UH) * UH);
        ImGui::SetNextWindowSize(size);
        ImGui::SetNextWindowPos(ImVec2(floorf((scr.x - size.x) / 2 / UW) * UW, floorf((scr.y - size.y) / 2 / UH) * UH));
        std::string title = (cur.title.empty() ? (cur.save ? "Save as" : cur.folder ? "Choose a folder" : "Choose a file") : cur.title) + "###picker";
        if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings))
        {
            if (have) // something else closed it
            {
                answer(cur.fd, "");
                have = false;
            }
            return;
        }
        if (ImGui::Button("\u2191 Up"))
            go(cur.dir.parent_path());
        ImGui::SameLine();
        if (ImGui::Button("Home"))
            go(getenv("HOME"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##path", &typed, ImGuiInputTextFlags_EnterReturnsTrue))
        {
            std::error_code ec;
            if (fs::is_directory(typed, ec))
                go(typed);
            else if (!cur.folder && fs::exists(typed, ec))
                finish(typed);
        }
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-13 * UW);
        ImGui::InputTextWithHint("##filter", "Type to filter, or paste a path", &filter);
        bool enter = ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
        std::string pick;
        if (enter && filter[0] == '/')
        {
            std::error_code ec;
            if (fs::is_directory(filter, ec))
                go(std::string(filter));
            else if (!cur.folder && fs::exists(filter, ec))
                finish(filter);
            enter = false;
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Hidden", &hidden))
            reload = true;
        kit::gap();
        ImGui::BeginChild("##files", ImVec2(0, ImGui::GetContentRegionAvail().y - (cur.save ? 3 : 2) * UH));
        for (auto &e : list)
        {
            auto has = [](const std::string &h, const std::string &n) { return std::search(h.begin(), h.end(), n.begin(), n.end(), [](char a, char b) { return tolower(a) == tolower(b); }) != h.end(); };
            if (!filter.empty() && !has(e.name, filter))
                continue;
            if (enter && pick.empty())
                pick = chosen = e.name;
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(e.dir ? ImGuiCol_CheckMark : ImGuiCol_Text));
            if (ImGui::Selectable(((e.dir ? "\uf07b " : "  ") + e.name + "##" + e.name).c_str(), chosen == e.name, ImGuiSelectableFlags_DontClosePopups | ImGuiSelectableFlags_AllowOverlap))
                pick = e.name;
            ImGui::PopStyleColor();
            if (!e.dir)
            {
                char s[24];
                snprintf(s, sizeof s, e.size > 1e9 ? "%.2f GB" : e.size > 1e6 ? "%.1f MB" : "%.0f kB", e.size / (e.size > 1e9 ? 1e9 : e.size > 1e6 ? 1e6 : 1e3));
                ImGui::SameLine(ImGui::GetWindowWidth() - 12 * UW);
                ImGui::TextDisabled("%10s", s);
            }
        }
        if (list.empty())
            ImGui::TextDisabled("Nothing here");
        ImGui::EndChild();
        if (!pick.empty())
        {
            if (std::error_code ec; fs::is_directory(cur.dir / pick, ec))
                go(cur.dir / pick);
            else if (cur.save)
                cur.name = pick;
            else if (chosen == pick) // second click or Enter opens it
                finish(cur.dir / pick);
            else
                chosen = pick;
        }
        if (cur.save)
        {
            ImGui::SetNextItemWidth(-7 * UW);
            if (ImGui::InputText("Name", &cur.name))
                overwrite = false;
        }
        ImGui::Separator();
        std::error_code ec;
        bool ready = cur.folder || (cur.save ? !cur.name.empty() : !chosen.empty());
        bool exists = cur.save && !cur.name.empty() && fs::exists(cur.dir / cur.name, ec);
        ImGui::BeginDisabled(!ready);
        if (ImGui::Button(cur.save ? (overwrite ? "Replace the existing file" : "Save") : cur.folder ? "Use this folder" : "Open"))
        {
            if (exists && cur.confirm && !overwrite)
                overwrite = true;
            else
                finish(cur.folder ? cur.dir : cur.dir / (cur.save ? cur.name : chosen));
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            finish("");
        if (overwrite && exists)
        {
            ImGui::SameLine();
            ImGui::TextUnformatted("That name is already used.");
        }
        ImGui::EndPopup();
    }
}
