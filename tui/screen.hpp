#pragma once
// What the programs with a screen share: the terminal, text of a fixed width, and calling alm.
#include "extras.hpp"

#include <algorithm>
#include <csignal>
#include <map>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

namespace rp::tui {
inline std::string low(sv s) {
    std::string r(s);
    for (char& c : r) c = char(std::tolower(static_cast<unsigned char>(c)));
    return r;
}
// Cut or filled to exactly n columns; everything that is printed counts one column for a character.
inline std::string fit(sv s, int n, bool right = false) {
    std::string r;
    int w = 0, len = 0;
    for (char c : s) len += (c & 0xc0) != 0x80;
    for (size_t i = 0; i < s.size();) {
        size_t e = i + 1;
        while (e < s.size() && (s[e] & 0xc0) == 0x80) ++e;
        if (w + 1 > n || (w + 1 == n && len > n)) break;
        r += static_cast<unsigned char>(s[i]) < 32 ? " " : std::string(s.substr(i, e - i));
        ++w, i = e;
    }
    if (len > n && n > 0) r += "…", ++w;
    std::string fill(size_t(std::max(0, n - w)), ' ');
    return right ? fill + r : r + fill;
}
inline std::string wrap(sv text, int width, const std::string& indent) {
    std::string r, line;
    each_word(text, [&](sv w) {
        if (!line.empty() && int(line.size() + w.size()) + 1 > width - int(indent.size())) r += indent + line + "\n", line.clear();
        line += (line.empty() ? "" : " ") + std::string(w);
    });
    return line.empty() ? r : r + indent + line + "\n";
}
inline volatile std::sig_atomic_t asked_to_end = 0;

class Terminal {
public:
    Terminal() { enter(); }
    ~Terminal() { leave(); }
    void enter() {
        tcgetattr(0, &old_);
        termios t = old_;
        cfmakeraw(&t);
        t.c_oflag |= OPOST;
        tcsetattr(0, TCSAFLUSH, &t);
        put("\033[?1049h\033[?25l\033[2J");
        up_ = true;
    }
    void leave() {
        if (!up_) return;
        put("\033[0m\033[?25h\033[?1049l");
        tcsetattr(0, TCSAFLUSH, &old_);
        up_ = false;
    }
    static void put(sv s) {
        while (!s.empty()) {
            ssize_t n = write(1, s.data(), s.size());
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return;
            s.remove_prefix(size_t(n));
        }
    }
    // A character, or "up", "down", "pgup", ...; empty when the window changed.
    static std::string key() {
        struct pollfd p = {0, POLLIN, 0};
        if (poll(&p, 1, 1000) <= 0) return asked_to_end ? "q!" : "";
        unsigned char c;
        if (read(0, &c, 1) != 1) return "q!";
        if (c != 27) {
            std::string s(1, char(c));
            for (int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0; more-- > 0;)
                if (read(0, &c, 1) == 1) s += char(c);
            return s;
        }
        std::string s;
        while (poll(&p, 1, 25) > 0 && read(0, &c, 1) == 1) {
            s += char(c);
            if (s.size() > 1 && c >= 0x40 && c <= 0x7e) break;
            if (s.size() > 16) break;
        }
        static const std::map<std::string, std::string> names{{"", "esc"}, {"[A", "up"}, {"[B", "down"}, {"[C", "right"}, {"[D", "left"}, {"OA", "up"}, {"OB", "down"}, {"OC", "right"}, {"OD", "left"},
            {"[5~", "pgup"}, {"[6~", "pgdn"}, {"[H", "home"}, {"[F", "end"}, {"[1~", "home"}, {"[4~", "end"}, {"OH", "home"}, {"OF", "end"}, {"[Z", "backtab"}};
        auto it = names.find(s);
        return it == names.end() ? "?" : it->second;
    }

private:
    termios old_ = {};
    bool up_ = false;
};

inline void prepare_signals() {
    signal(SIGTERM, [](int) { asked_to_end = 1; });
    signal(SIGHUP, [](int) { asked_to_end = 1; });
    signal(SIGWINCH, [](int) {});
}
// One character that was typed, not the name of a key.
inline bool is_text(const std::string& k) { return !k.empty() && (k.size() == 1 ? static_cast<unsigned char>(k[0]) >= 32 && k[0] != 127 : (k[0] & 0x80) != 0); }
// Leaves the screen, runs alm from the same directory, as root when that is needed, and comes back. False: it did not run.
inline bool run_rp(Terminal& term, std::vector<std::string> args, bool root, std::string& message) {
    std::vector<std::string> c;
    std::string self = dir_name(real_path("/proc/self/exe")) + "/alm";
    if (!exists(self)) self = "alm";
    if (geteuid() && root) {
        if (in_path("sudo")) c = {"sudo"};
        else if (in_path("doas")) c = {"doas"};
        else return message = "Only root can do that, and there is neither sudo nor doas.", false;
    }
    c.push_back(self);
    c.insert(c.end(), args.begin(), args.end());
    term.leave();
    std::printf("\n%s\n", join(c).c_str());
    std::fflush(stdout);
    Spawn s;
    s.argv = c, s.in = 0;
    signal(SIGINT, SIG_IGN);
    int r = rp::run(s);
    signal(SIGINT, SIG_DFL);
    std::printf("\n%sPress Enter to go back.", r == 130 || r == 0 ? "" : "It ended with an error. ");
    std::fflush(stdout);
    for (int ch; (ch = std::getchar()) != EOF && ch != '\n';) {}
    std::clearerr(stdin);
    term.enter();
    return true;
}
} // namespace rp::tui
