// Terminal side: raw mode, keyboard and mouse events, cell diffing and Kitty graphics.
#include "deck.h"
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include <zlib.h>

namespace term
{
    bool kitty = false;
    int cols = 80, rows = 24, cell_w = 8, cell_h = 16;
}

namespace
{
    int tty = -1;
    termios saved;
    bool active = false, pixel_mouse = false, shm_ok = true;
    volatile sig_atomic_t resized = 1;
    std::string inbuf;
    Frame shown;
    struct Slot
    {
        int c0, r0, c1, r1;
        uint64_t hash;
        int id;
        bool used;
    };
    std::vector<Slot> slots;
    int next_id = 7000;
    std::deque<std::string> shm_names;

    void put(const std::string &s)
    {
        for (size_t o = 0; o < s.size();)
        {
            ssize_t n = write(tty, s.data() + o, s.size() - o);
            if (n > 0)
                o += n;
            else if (errno == EAGAIN)
            {
                pollfd p{tty, POLLOUT, 0};
                poll(&p, 1, 1000);
            }
            else if (errno != EINTR)
                return;
        }
    }

    const char RESTORE[] = "\x1b_Ga=d,d=A,q=2\x1b\\\x1b[<u\x1b[?1016l\x1b[?1006l\x1b[?1003l\x1b[?1004l\x1b[?2004l\x1b[?2026l\x1b[0m\x1b[?25h\x1b[?1049l";

    void on_crash(int sig)
    {
        if (active)
        {
            (void)!write(tty, RESTORE, sizeof RESTORE - 1);
            tcsetattr(tty, TCSANOW, &saved);
            const char m[] = "Passband crashed. The log is in ~/.cache/passband/passband.log\r\n";
            (void)!write(tty, m, sizeof m - 1);
        }
        signal(sig, SIG_DFL);
        raise(sig);
    }

    std::string b64(const void *data, size_t n)
    {
        static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        auto *d = (const uint8_t *)data;
        std::string s;
        s.reserve((n + 2) / 3 * 4);
        for (size_t i = 0; i < n; i += 3)
        {
            uint32_t v = d[i] << 16 | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
            s += T[v >> 18];
            s += T[v >> 12 & 63];
            s += i + 1 < n ? T[v >> 6 & 63] : '=';
            s += i + 2 < n ? T[v & 63] : '=';
        }
        return s;
    }

    void utf8(std::string &s, uint32_t c)
    {
        if (c < 0x80)
            s += c;
        else if (c < 0x800)
            s += {(char)(0xc0 | c >> 6), (char)(0x80 | (c & 63))};
        else if (c < 0x10000)
            s += {(char)(0xe0 | c >> 12), (char)(0x80 | (c >> 6 & 63)), (char)(0x80 | (c & 63))};
        else
            s += {(char)(0xf0 | c >> 18), (char)(0x80 | (c >> 12 & 63)), (char)(0x80 | (c >> 6 & 63)), (char)(0x80 | (c & 63))};
    }

    bool resend = false;

    void send_image(std::string &o, const Region &g, int id)
    {
        std::vector<uint8_t> rgb(g.px.size() * 3);
        for (size_t i = 0; i < g.px.size(); i++)
        {
            rgb[i * 3] = g.px[i];
            rgb[i * 3 + 1] = g.px[i] >> 8;
            rgb[i * 3 + 2] = g.px[i] >> 16;
        }
        char head[200];
        // z below -2^30 puts the picture under cells that have a background, so popups cover it.
        snprintf(head, sizeof head, "\x1b[%d;%dH\x1b_Ga=T,q=2,C=1,f=24,i=%d,p=1,s=%d,v=%d,c=%d,r=%d,z=-1073741825", g.r0 + 1, g.c0 + 1, id, g.w, g.h, g.c1 - g.c0, g.r1 - g.r0);
        o += head;
        if (shm_ok)
        {
            static int n = 0;
            std::string name = "/passband-" + std::to_string(getpid()) + "-" + std::to_string(n++);
            int fd = shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
            if (fd >= 0 && posix_fallocate(fd, 0, rgb.size()) == 0)
            {
                void *m = mmap(nullptr, rgb.size(), PROT_WRITE, MAP_SHARED, fd, 0);
                if (m != MAP_FAILED)
                {
                    memcpy(m, rgb.data(), rgb.size());
                    munmap(m, rgb.size());
                    ::close(fd);
                    o += ",t=s,S=" + std::to_string(rgb.size()) + ";" + b64(name.data(), name.size()) + "\x1b\\";
                    // The terminal deletes each buffer after reading it. One that is still there means
                    // the terminal runs elsewhere (SSH, a container), so send pictures as text from now on.
                    shm_names.push_back(name);
                    if (shm_names.size() > 12)
                    {
                        if (shm_unlink(shm_names.front().c_str()) == 0)
                            shm_ok = false, resend = true;
                        shm_names.pop_front();
                    }
                    return;
                }
            }
            if (fd >= 0)
            {
                ::close(fd);
                shm_unlink(name.c_str());
            }
            shm_ok = false;
        }
        uLongf len = compressBound(rgb.size());
        std::vector<uint8_t> packed(len);
        compress2(packed.data(), &len, rgb.data(), rgb.size(), 1);
        o += ",o=z";
        std::string d = b64(packed.data(), len);
        for (size_t i = 0; i < d.size(); i += 4096)
        {
            if (i)
                o += "\x1b_Gq=2";
            o += i + 4096 < d.size() ? ",m=1;" : ",m=0;";
            o.append(d, i, 4096);
            o += "\x1b\\";
        }
    }


    void size_changed()
    {
        winsize w{};
        ioctl(tty, TIOCGWINSZ, &w);
        term::cols = std::max<int>(w.ws_col, 20);
        term::rows = std::max<int>(w.ws_row, 8);
        if (w.ws_xpixel && w.ws_ypixel)
        {
            term::cell_w = std::max(1, w.ws_xpixel / term::cols);
            term::cell_h = std::max(1, w.ws_ypixel / term::rows);
        }
        UH = roundf(UW * term::cell_h / term::cell_w);
        UH = ImClamp(UH, 12.f, 24.f);
        shown = {};
        slots.clear();
        put("\x1b_Ga=d,d=A,q=2\x1b\\\x1b[0m\x1b[2J");
    }

    // ---- input ----
    ImGuiKey map_key(int c)
    {
        if (c >= 'a' && c <= 'z')
            return ImGuiKey(ImGuiKey_A + c - 'a');
        if (c >= 'A' && c <= 'Z')
            return ImGuiKey(ImGuiKey_A + c - 'A');
        if (c >= '0' && c <= '9')
            return ImGuiKey(ImGuiKey_0 + c - '0');
        if (c >= 57399 && c <= 57408)
            return ImGuiKey(ImGuiKey_Keypad0 + c - 57399);
        switch (c)
        {
        case 9: return ImGuiKey_Tab;
        case 13: return ImGuiKey_Enter;
        case 27: return ImGuiKey_Escape;
        case 32: return ImGuiKey_Space;
        case 127: case 8: return ImGuiKey_Backspace;
        case '\'': return ImGuiKey_Apostrophe;
        case ',': return ImGuiKey_Comma;
        case '-': return ImGuiKey_Minus;
        case '.': return ImGuiKey_Period;
        case '/': return ImGuiKey_Slash;
        case ';': return ImGuiKey_Semicolon;
        case '=': return ImGuiKey_Equal;
        case '[': return ImGuiKey_LeftBracket;
        case ']': return ImGuiKey_RightBracket;
        case 57414: return ImGuiKey_KeypadEnter;
        case 57417: return ImGuiKey_LeftArrow;
        case 57418: return ImGuiKey_RightArrow;
        case 57419: return ImGuiKey_UpArrow;
        case 57420: return ImGuiKey_DownArrow;
        case 57441: return ImGuiKey_LeftShift;
        case 57442: return ImGuiKey_LeftCtrl;
        case 57443: return ImGuiKey_LeftAlt;
        case 57447: return ImGuiKey_RightShift;
        case 57448: return ImGuiKey_RightCtrl;
        case 57449: return ImGuiKey_RightAlt;
        }
        return ImGuiKey_None;
    }

    void key(ImGuiKey k, int mods, int event, uint32_t ch = 0) // event: 1 press, 2 repeat, 3 release, 0 tap
    {
        ImGuiIO &io = ImGui::GetIO();
        bool shift = mods & 1, alt = mods & 2, ctrl = mods & 4;
        if (event != 3)
        {
            if (ctrl && (k == ImGuiKey_Q || (k == ImGuiKey_C && !io.WantTextInput)))
            {
                deck::want_quit = true;
                return;
            }
            if (alt && k >= ImGuiKey_1 && k <= ImGuiKey_9)
            {
                deck::want_tab = k - ImGuiKey_1;
                return;
            }
            if (k == ImGuiKey_F1)
            {
                deck::want_help = true;
                return;
            }
            if (k == ImGuiKey_F2)
            {
                if (event != 2)
                    live::toggle();
                return;
            }
        }
        if (k == ImGuiKey_F3)
        {
            if (event == 1 || event == 0)
                deck::want_log = true;
            return;
        }
        io.AddKeyEvent(ImGuiMod_Shift, shift);
        io.AddKeyEvent(ImGuiMod_Ctrl, ctrl);
        io.AddKeyEvent(ImGuiMod_Alt, alt);
        // While typing, a printable character needs no key event; sending both would spread fast typing over many frames.
        bool typing = io.WantTextInput && ch >= 32 && ch != 127 && !ctrl && !alt;
        if (k != ImGuiKey_None && !typing)
        {
            if (event != 3) // a repeat means the key is still held
                io.AddKeyEvent(k, true);
            if (event == 3 || event == 0)
                io.AddKeyEvent(k, false);
        }
        if (ch >= 32 && ch != 127 && event != 3 && !ctrl && !alt)
            io.AddInputCharacter(ch);
        if (event == 0 && mods)
        {
            io.AddKeyEvent(ImGuiMod_Shift, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            io.AddKeyEvent(ImGuiMod_Alt, false);
        }
    }

    void csi(const std::string &body, char fin)
    {
        ImGuiIO &io = ImGui::GetIO();
        if (body.size() && body[0] == '<' && (fin == 'M' || fin == 'm'))
        {
            int b, x, y;
            if (sscanf(body.c_str() + 1, "%d;%d;%d", &b, &x, &y) != 3)
                return;
            if (pixel_mouse)
                io.AddMousePosEvent((x - .5f) * UW / term::cell_w, (y - .5f) * UH / term::cell_h);
            else
                io.AddMousePosEvent((x - .5f) * UW, (y - .5f) * UH);
            if (b & 64)
                io.AddMouseWheelEvent((b & 3) == 2 ? 1 : (b & 3) == 3 ? -1 : 0, (b & 3) == 0 ? 1 : (b & 3) == 1 ? -1 : 0);
            else if (!(b & 32) && (b & 3) < 3)
                io.AddMouseButtonEvent((b & 3) == 0 ? 0 : (b & 3) == 1 ? 2 : 1, fin == 'M');
            return;
        }
        // code[:alt] ; mods[:event] ; text
        int part[3][2] = {{0, 0}, {0, 0}, {0, 0}}, i = 0, j = 0;
        for (char c : body)
            if (c == ';')
                i++, j = 0;
            else if (c == ':')
                j++;
            else if (c >= '0' && c <= '9' && i < 3 && j < 2)
                part[i][j] = part[i][j] * 10 + c - '0';
        int code = part[0][0], mods = part[1][0] ? part[1][0] - 1 : 0, ev = part[1][1];
        ImGuiKey k = ImGuiKey_None;
        switch (fin)
        {
        case 'A': k = ImGuiKey_UpArrow; break;
        case 'B': k = ImGuiKey_DownArrow; break;
        case 'C': k = ImGuiKey_RightArrow; break;
        case 'D': k = ImGuiKey_LeftArrow; break;
        case 'H': k = ImGuiKey_Home; break;
        case 'F': k = ImGuiKey_End; break;
        case 'P': k = ImGuiKey_F1; break;
        case 'Q': k = ImGuiKey_F2; break;
        case 'R': k = ImGuiKey_F3; break;
        case 'Z': key(ImGuiKey_Tab, 1, 0); return;
        case 'I':
        case 'O': ImGui::GetIO().AddFocusEvent(fin == 'I'); return; // letting go of a key in another window is never reported
        case '~':
            k = code == 2 ? ImGuiKey_Insert : code == 3 ? ImGuiKey_Delete : code == 5 ? ImGuiKey_PageUp : code == 6 ? ImGuiKey_PageDown : code == 1 || code == 7 ? ImGuiKey_Home : code == 4 || code == 8 ? ImGuiKey_End : code == 11 ? ImGuiKey_F1 : code == 12 ? ImGuiKey_F2 : code == 13 ? ImGuiKey_F3 : ImGuiKey_None;
            break;
        case 'u':
            // This protocol reports real presses and releases; a missing event means a press.
            key(map_key(code), mods, ev ? ev : 1, part[2][0]);
            return;
        }
        if (k != ImGuiKey_None)
            key(k, mods, ev ? ev : term::kitty ? 1 : 0);
    }

    size_t parse(const std::string &s) // returns the bytes consumed, 0 when more are needed
    {
        uint8_t c = s[0];
        if (c == 27)
        {
            if (s.size() == 1)
                return 0;
            if (s.compare(0, 6, "\x1b[200~") == 0)
            {
                size_t e = s.find("\x1b[201~");
                if (e == std::string::npos)
                    return 0;
                ImGui::GetIO().AddInputCharactersUTF8(s.substr(6, e - 6).c_str());
                return e + 6;
            }
            if (s[1] == '[')
            {
                size_t e = 2;
                while (e < s.size() && !(s[e] >= 0x40 && s[e] <= 0x7e))
                    e++;
                if (e >= s.size())
                    return s.size() > 64 ? 1 : 0;
                csi(s.substr(2, e - 2), s[e]);
                return e + 1;
            }
            if (s[1] == 'O' && s.size() >= 3)
            {
                csi("", s[2]);
                return 3;
            }
            if (s[1] == '_' || s[1] == 'P' || s[1] == ']')
            {
                size_t e = s.find("\x1b\\", 2);
                return e == std::string::npos ? (s.size() > 4096 ? 1 : 0) : e + 2;
            }
            if ((uint8_t)s[1] >= 32)
            {
                key(map_key(s[1]), 2, 0);
                return 2;
            }
            key(ImGuiKey_Escape, 0, 0);
            return 1;
        }
        if (c < 32 && c != 13 && c != 9 && c != 8)
        {
            key(c == 10 ? ImGuiKey_Enter : map_key(c + 96), c == 10 ? 0 : 4, 0);
            return 1;
        }
        int n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        if ((int)s.size() < n)
            return 0;
        uint32_t u = n == 1 ? c : c & (0xff >> (n + 1));
        for (int i = 1; i < n; i++)
            u = u << 6 | (s[i] & 63);
        key(n == 1 ? map_key(c) : ImGuiKey_None, c >= 'A' && c <= 'Z' ? 1 : 0, 0, u);
        return n;
    }

    std::string ask(const std::string &q)
    {
        put(q);
        std::string r;
        pollfd p{tty, POLLIN, 0};
        while (r.size() < 4096 && poll(&p, 1, 500) > 0)
        {
            char b[256];
            ssize_t n = read(tty, b, sizeof b);
            if (n <= 0)
                break;
            r.append(b, n);
            size_t da = r.rfind("\x1b[?");
            if (r.back() == 'c' && da != std::string::npos)
                break; // the device report always comes last
        }
        return r;
    }
}

namespace term
{
    bool open()
    {
        tty = ::open("/dev/tty", O_RDWR | O_CLOEXEC);
        if (tty < 0 || tcgetattr(tty, &saved))
            return false;
        termios raw = saved;
        cfmakeraw(&raw);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(tty, TCSANOW, &raw);
        active = true;
        for (int s : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL})
            signal(s, on_crash);
        signal(SIGWINCH, [](int) { resized = 1; });
        std::string r = ask("\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\\x1b[?1016$p\x1b[c");
        const char *mode = getenv("PASSBAND_GRAPHICS");
        kitty = r.find("i=31;OK") != std::string::npos && !(mode && !strcmp(mode, "blocks"));
        shm_ok = !getenv("SSH_CONNECTION") && !getenv("SSH_TTY");
        winsize w{};
        ioctl(tty, TIOCGWINSZ, &w);
        pixel_mouse = w.ws_xpixel && (r.find("?1016;1$y") != std::string::npos || r.find("?1016;2$y") != std::string::npos);
        put(std::string("\x1b[?1049h\x1b[?25l\x1b[?2004h\x1b[?1004h\x1b[?1003h\x1b[?1006h") + (pixel_mouse ? "\x1b[?1016h" : "") + "\x1b[>27u");
        size_changed();
        resized = 0;
        return true;
    }

    void close()
    {
        if (!active)
            return;
        put(RESTORE);
        tcsetattr(tty, TCSANOW, &saved);
        active = false;
        for (auto &n : shm_names)
            shm_unlink(n.c_str());
    }

    bool read_input(int timeout_ms)
    {
        if (resized)
        {
            resized = 0;
            size_changed();
        }
        pollfd p{tty, POLLIN, 0};
        if (poll(&p, 1, timeout_ms) <= 0)
        {
            if (inbuf == "\x1b") // a lone Escape key
            {
                inbuf.clear();
                key(ImGuiKey_Escape, 0, 0);
                return true;
            }
            return false;
        }
        char b[4096];
        ssize_t n;
        while ((n = read(tty, b, sizeof b)) > 0)
            inbuf.append(b, n);
        if (p.revents & (POLLHUP | POLLERR))
            raise(SIGTERM); // the window was closed
        while (!inbuf.empty())
        {
            size_t used = parse(inbuf);
            if (!used)
                break;
            inbuf.erase(0, used);
        }
        return true;
    }

    void present(Frame &f)
    {
        if (resized || f.cols != cols || f.rows != rows)
            return;
        std::string o = "\x1b[?2026h";
        size_t head = o.size();
        bool all = shown.cells.size() != f.cells.size();
        if (kitty)
        {
            for (auto &s : slots)
            {
                s.used = false;
                if (resend)
                    s.hash = ~s.hash;
            }
            resend = false;
            for (auto &g : f.regions)
            {
                Slot *s = nullptr;
                for (auto &t : slots)
                    if (!t.used && t.c0 == g.c0 && t.r0 == g.r0 && t.c1 == g.c1 && t.r1 == g.r1)
                        s = &t;
                if (!s)
                {
                    slots.push_back({g.c0, g.r0, g.c1, g.r1, ~g.hash, next_id++, true});
                    s = &slots.back();
                }
                s->used = true;
                if (s->hash != g.hash)
                    send_image(o, g, s->id);
                s->hash = g.hash;
            }
            for (size_t i = 0; i < slots.size();)
                if (!slots[i].used)
                {
                    o += "\x1b_Ga=d,d=I,q=2,i=" + std::to_string(slots[i].id) + "\x1b\\";
                    slots.erase(slots.begin() + i);
                }
                else
                    i++;
        }
        uint32_t fg = ~0u, bg = ~0u;
        int bold = -1, cr = -1, cc = -1;
        char t[64];
        for (int r = 0; r < f.rows; r++)
            for (int c = 0; c < f.cols; c++)
            {
                const Cell &k = f.cells[(size_t)r * f.cols + c];
                if (!all && k == shown.cells[(size_t)r * f.cols + c])
                    continue;
                if (cr != r || cc != c)
                    o.append(t, snprintf(t, sizeof t, "\x1b[%d;%dH", r + 1, c + 1));
                if (bold != k.bold)
                    o += k.bold ? "\x1b[1m" : "\x1b[22m", bold = k.bold;
                if (fg != k.fg)
                    o.append(t, snprintf(t, sizeof t, "\x1b[38;2;%d;%d;%dm", k.fg & 255, k.fg >> 8 & 255, k.fg >> 16 & 255)), fg = k.fg;
                uint32_t want = k.clear ? 1u << 31 : k.bg;
                if (bg != want)
                {
                    if (k.clear)
                        o += "\x1b[49m";
                    else
                        o.append(t, snprintf(t, sizeof t, "\x1b[48;2;%d;%d;%dm", k.bg & 255, k.bg >> 8 & 255, k.bg >> 16 & 255));
                    bg = want;
                }
                utf8(o, k.ch < 32 ? ' ' : k.ch); // terminals skip control characters, which would shift the rest of the row
                cr = r;
                // Icons can be drawn two cells wide, so never trust the cursor after one.
                cc = k.ch >= 0xe000 ? -1 : c + 1;
            }
        if (o.size() > head)
            put(o + "\x1b[?2026l");
        shown.cols = f.cols;
        shown.rows = f.rows;
        shown.cells = f.cells;
    }

    void set_clipboard(const char *text) { put("\x1b]52;c;" + b64(text, strlen(text)) + "\x1b\\"); }
}
