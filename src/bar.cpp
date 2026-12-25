// Bars at the bottom of the terminal; everything else that is printed goes above them.
#include "extras.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace rp {
namespace {
std::atomic<Screen*> current{nullptr};
thread_local int my_row = -1;
using clock_ = std::chrono::steady_clock;
double since(clock_::time_point t) { return std::chrono::duration<double>(clock_::now() - t).count(); }
void put(int fd, sv s) {
    while (!s.empty()) {
        ssize_t n = write(fd, s.data(), s.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) {
            struct pollfd p = {fd, POLLOUT, 0};
            poll(&p, 1, 100);
            continue;
        }
        if (n <= 0) return;
        s.remove_prefix(size_t(n));
    }
}
std::string cut(const std::string& s, size_t n) { return s.size() <= n ? s + std::string(n - s.size(), ' ') : n < 2 ? s.substr(0, n) : s.substr(0, n - 2) + ".."; }
} // namespace

Screen::Style Screen::style(sv n) {
    if (n.empty() || n == "candy" || n == "y" || n == "yes" || n == "auto") return Candy;
    if (n == "blocks") return Blocks;
    if (n == "plain") return Plain;
    if (n == "n" || n == "no" || n == "none") return None;
    fail("--bars: candy, blocks, plain or no, not \"" + std::string(n) + "\"");
}
std::string Screen::bar(double part, int width, Style s, bool colour, int tick) {
    if (width < 4) return {};
    const char *yellow = colour ? "\033[1;33m" : "", *dim = colour ? "\033[2m" : "", *green = colour ? "\033[32m" : "", *off = colour ? "\033[0m" : "";
    bool known = part >= 0;
    part = std::clamp(part, 0.0, 1.0);
    std::string r;
    if (s == Blocks) {
        static const char* const eighths[] = {"", "▏", "▎", "▍", "▌", "▋", "▊", "▉"};
        r = green;
        if (!known) { // a piece that wanders
            int span = std::max(2, width / 5), at = tick % (2 * (width - span) + 1);
            if (at > width - span) at = 2 * (width - span) - at;
            r += dim;
            for (int i = 0; i < width; ++i) r += i >= at && i < at + span ? "█" : "░";
            return r + off;
        }
        int e = int(std::lround(part * width * 8));
        for (int i = 0; i < e / 8; ++i) r += "█";
        r += eighths[e % 8];
        r += dim;
        for (int i = e / 8 + (e % 8 > 0); i < width; ++i) r += "░";
        return r + off;
    }
    int in = width - 2, at = int(part * in);
    if (!known) at = tick % (in + 1);
    r = "[";
    if (s == Candy) {
        // It eats its way along; the dots are three apart and stay where they are.
        if (known) r += std::string(size_t(std::max(0, at)), '-');
        else r += std::string(size_t(std::max(0, at)), ' ');
        if (at < in) r += std::string(yellow) + (tick % 2 ? "C" : "c") + off + dim;
        for (int i = at + 1; i < in; ++i) r += (in - i) % 3 == 1 ? 'o' : ' ';
        r += at < in ? off : "";
    } else {
        for (int i = 0; i < in; ++i) r += (known ? i < at : i == at) ? '#' : '-';
    }
    return r + "]";
}
// ninja and meson count steps, CMake's makefiles give a percentage.
double Screen::from_log(sv s) {
    for (size_t e = s.size(); (e = s.rfind(']', e ? e - 1 : 0)) != sv::npos && e;) {
        size_t b = s.rfind('[', e);
        if (b == sv::npos) return -1;
        if (b && s[b - 1] != '\n' && s[b - 1] != '\r') continue;
        std::string in(trim(s.substr(b + 1, e - b - 1)));
        char* end = nullptr;
        double x = std::strtod(in.c_str(), &end);
        if (end == in.c_str()) continue;
        if (*end == '%' && !end[1] && x <= 100) return x / 100;
        if (*end == '/') {
            char* last = nullptr;
            double y = std::strtod(end + 1, &last);
            if (last != end + 1 && !*last && y >= x && y > 0) return x / y;
        }
    }
    return -1;
}

Screen* Screen::now() { return current; }
Screen::Screen(size_t total, Style s, std::vector<double> guesses) : rows_(total), guess_(std::move(guesses)), style_(s), colour_(colours(1)), begun_(clock_::now()) {
    guess_.resize(total);
    std::fflush(stdout), std::fflush(stderr);
    int p[2];
    if (pipe2(p, O_CLOEXEC)) return;
    out_ = fcntl(1, F_DUPFD_CLOEXEC, 10), err_ = fcntl(2, F_DUPFD_CLOEXEC, 10);
    pipe_ = p[0];
    dup2(p[1], 1), dup2(p[1], 2);
    close(p[1]);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    current = this;
    reader_ = std::jthread([this](std::stop_token t) {
        char b[16384];
        struct pollfd f = {pipe_, POLLIN, 0};
        for (;;) {
            int r = poll(&f, 1, 100);
            if (r <= 0) {
                if (t.stop_requested()) return;
                continue;
            }
            ssize_t n = read(pipe_, b, sizeof b);
            if (n <= 0) return;
            std::unique_lock g(m_);
            waiting_.append(b, size_t(n));
            if (waiting_.size() > 1 << 20) draw(); // do not let it pile up
        }
    });
    thread_ = std::jthread([this](std::stop_token t) { loop(t); });
}
Screen::~Screen() {
    current = nullptr;
    if (pipe_ < 0) return;
    thread_.request_stop();
    thread_.join();
    std::fflush(stdout), std::fflush(stderr);
    dup2(out_, 1), dup2(err_, 2);
    reader_.request_stop(); // it ends when nothing has come for a moment
    reader_.join();
    clear();
    put(out_, partial_ + waiting_);
    if (!partial_.empty() || (!waiting_.empty() && waiting_.back() != '\n')) put(out_, "\n");
    close(out_), close(err_), close(pipe_);
}
void Screen::start(size_t i, const std::string& cpv) {
    std::lock_guard g(m_);
    my_row = int(i);
    rows_[i].cpv = cpv, rows_[i].on = true, rows_[i].since = rows_[i].phase = clock_::now();
}
void Screen::finish(size_t i, bool ok) {
    std::lock_guard g(m_);
    my_row = -1;
    auto& r = rows_[i];
    r.on = false, r.over = true;
    ++(ok ? done_ : failed_);
}
void Screen::log(const std::string& f) {
    if (Screen* s = current; s && my_row >= 0) {
        std::lock_guard g(s->m_);
        s->rows_[my_row].log = f;
    }
}
void Screen::state(const std::string& t) {
    if (Screen* s = current; s && my_row >= 0) {
        std::lock_guard g(s->m_);
        s->rows_[my_row].text = t, s->rows_[my_row].phase = clock_::now();
    }
}
void Screen::download(const std::string& f, uint64_t size) {
    if (Screen* s = current; s && my_row >= 0) {
        std::lock_guard g(s->m_);
        auto& r = s->rows_[my_row];
        r.file = f, r.size = size, r.phase = clock_::now();
        if (f.empty()) r.since = clock_::now(), r.shown = 0; // building begins now
    }
}
void Screen::note(const std::string& s) {
    std::lock_guard g(m_);
    note_ = s;
}
void Screen::clear() {
    if (lines_) put(out_, "\033[" + std::to_string(lines_) + "A\r\033[J");
    lines_ = 0;
}
// What was printed meanwhile, then the bars again, in one piece so that nothing flickers.
void Screen::draw() {
    struct winsize w = {};
    int cols = ioctl(out_, TIOCGWINSZ, &w) || w.ws_col < 20 ? 80 : w.ws_col, high = w.ws_row ? w.ws_row : 24;
    std::string o;
    partial_ += std::exchange(waiting_, {});
    if (size_t e = partial_.rfind('\n'); e != std::string::npos) o += partial_.substr(0, e + 1), partial_.erase(0, e + 1);
    if (partial_.size() > 4096) o += std::exchange(partial_, {}) + "\n";
    int width = std::clamp(cols / 3, 10, 50), n = 0;
    std::string count = std::to_string(rows_.size());
    double all = 0, sum = 0, left = 0;
    bool every = true;
    double typical = 0;
    int known = 0;
    for (double g : guess_)
        if (g > 0) typical += g, ++known;
    typical = known ? typical / known : 60;
    for (size_t i = 0; i < rows_.size(); ++i) {
        auto& r = rows_[i];
        double weight = guess_[i] > 0 ? guess_[i] : typical;
        sum += weight;
        if (r.over) {
            all += weight;
            continue;
        }
        if (!r.on) {
            left += weight, every = every && guess_[i] > 0;
            continue;
        }
        double part = -1;
        std::string right;
        if (!r.file.empty()) {
            struct stat st;
            uint64_t have = stat(r.file.c_str(), &st) ? 0 : uint64_t(st.st_size);
            if (r.size) part = std::min(1.0, double(have) / double(r.size));
            right = human(have) + (r.size ? " of " + human(r.size) : "");
        } else {
            right = r.text + (r.text.empty() ? "" : " ") + duration(since(r.since));
            if (r.text == "compile" && !r.log.empty()) {
                if (int fd = open(r.log.c_str(), O_RDONLY | O_CLOEXEC); fd >= 0) {
                    char b[4096];
                    off_t e = lseek(fd, 0, SEEK_END);
                    ssize_t k = pread(fd, b, sizeof b, std::max<off_t>(0, e - off_t(sizeof b)));
                    close(fd);
                    if (k > 0) part = from_log(sv(b, size_t(k)));
                }
            }
            if (part < 0 && guess_[i] > 0) { // by the clock, and never quite full: it may take longer this time
                double x = since(r.since) / guess_[i];
                part = x < 0.9 ? x : 1 - 0.1 * std::exp(-(x - 0.9) * 3);
            }
            if (part >= 0) part = r.shown = std::max(part, r.shown);
        }
        all += weight * std::max(0.0, r.file.empty() ? part : 0.0);
        left += guess_[i] > 0 ? std::max(1.0, guess_[i] - since(r.since)) : 0;
        every = every && guess_[i] > 0;
        if (n + 2 >= high) continue;
        std::string no = std::to_string(i + 1);
        std::string head = "(" + std::string(count.size() - no.size(), ' ') + no + "/" + count + ") ";
        int room = cols - 1 - width - 7 - int(head.size()), info = std::min(22, std::max(0, room - 16));
        char pct[8] = "      ";
        if (part >= 0) std::snprintf(pct, sizeof pct, " %4.0f%%", std::floor(part * 100));
        o += head + cut(r.cpv, size_t(std::max(4, room - info - 1))) + " " + cut(right, size_t(info)) + " " + bar(part, width, style_, colour_, tick_ + int(i)) + pct + "\n";
        ++n;
    }
    double part = sum > 0 ? all / sum : 0;
    std::string t = "Total " + std::to_string(done_) + " of " + count + (failed_ ? ", " + std::to_string(failed_) + " failed" : "");
    if (!note_.empty()) t += ", " + note_;
    else if (every && left > 0) t += ", about " + duration(left / double(std::max<size_t>(1, size_t(std::count_if(rows_.begin(), rows_.end(), [](auto& r) { return r.on; }))))) + " left";
    char pct[8];
    std::snprintf(pct, sizeof pct, " %4.0f%%", std::floor(part * 100));
    o += (colour_ ? "\033[1m" : "") + cut(t, size_t(std::max(4, cols - 1 - width - 7))) + (colour_ ? "\033[0m" : "") + " " + bar(part, width, style_, colour_, tick_) + pct + "\n";
    ++n;
    // Text and bars in one piece: up, clear, write.
    put(out_, (lines_ ? "\033[" + std::to_string(lines_) + "A\r\033[J" : "") + o);
    lines_ = n;
}
void Screen::loop(std::stop_token t) {
    while (!t.stop_requested()) {
        {
            std::lock_guard g(m_);
            draw();
            ++tick_;
        }
        for (int i = 0; i < 4 && !t.stop_requested(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}
} // namespace rp
