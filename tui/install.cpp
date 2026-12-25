// The menu of the Aludel installer, in the way of FreeBSD's: one question a page, nothing is written before the last one.
// What it asks goes to aludel-install.sh, which does the work and can be used without it.
#include "screen.hpp"

#include <fcntl.h>
#include <functional>
#include <sys/ioctl.h>

using namespace rp;
using namespace rp::tui;
namespace {
struct Look {
    const char *desk, *box, *line, *title, *chosen, *name, *note, *shadow, *off;
};
const Look bsd = {"\033[0;1;37;44m", "\033[0;30;47m", "\033[0;1;37;47m", "\033[0;34;47m", "\033[0;1;37;44m", "\033[0;31;47m", "\033[0;31;47m", "\033[0;37;40m", "\033[0;1;30;47m"};
const Look black = {"\033[0;37;40m", "\033[0;37;40m", "\033[0;1;30;40m", "\033[0;1;37;40m", "\033[0;30;47m", "\033[0;1;37;40m", "\033[0;1;31;40m", nullptr, "\033[0;1;30;40m"};

std::string engine() { return dir_name(real_path("/proc/self/exe")) + "/aludel-install.sh"; }
std::string output(std::vector<std::string> argv) {
    Spawn s;
    s.argv = std::move(argv);
    return capture(s).out;
}
std::vector<std::string> zones() {
    std::vector<std::string> r{"UTC"};
    each_line(read_file("/usr/share/zoneinfo/zone1970.tab").value_or(read_file("/usr/share/zoneinfo/zone.tab").value_or("")), [&](sv l) {
        if (l.empty() || l[0] == '#') return;
        size_t a = l.find('\t'), b = l.find('\t', a + 1), e = l.find('\t', b + 1);
        if (b != sv::npos) r.emplace_back(l.substr(b + 1, e - b - 1));
    });
    each_line(read_file("/usr/share/zoneinfo/tzdata.zi").value_or(""), [&](sv l) { // links: Europe/Oslo and so on
        auto w = words(l);
        if (w.size() == 3 && w[0] == "L" && w[2].find('/') != sv::npos && !w[2].starts_with("Etc/") && !w[2].starts_with("US/")) r.emplace_back(w[2]);
    });
    std::sort(r.begin(), r.end());
    r.erase(std::unique(r.begin(), r.end()), r.end());
    return r;
}
std::vector<std::string> locales() {
    std::vector<std::string> r{"C.UTF-8"};
    each_line(read_file("/usr/share/i18n/SUPPORTED").value_or(""), [&](sv l) {
        auto w = words(l);
        if (w.size() == 2 && w[1] == "UTF-8" && w[0].ends_with(".UTF-8") && w[0] != "C.UTF-8") r.emplace_back(w[0]);
    });
    return r;
}
std::vector<std::string> keymaps() {
    std::vector<std::string> r;
    each_line(output({"sh", "-c", "find /usr/share/keymaps/i386 -name '*.map*' ! -path '*/include/*' | sed 's,.*/,,; s,[.]map.*,,' | sort -u"}), [&](sv l) { r.emplace_back(l); });
    return r.empty() ? std::vector<std::string>{"us"} : r;
}
std::vector<std::string> split(sv l, char by) {
    std::vector<std::string> r;
    for (size_t at = 0;;) {
        size_t e = l.find(by, at);
        r.emplace_back(l.substr(at, e == sv::npos ? e : e - at));
        if (e == sv::npos) return r;
        at = e + 1;
    }
}
std::string size_of(const std::string& bytes) {
    char t[32];
    double g = std::atof(bytes.c_str()) / 1e9;
    std::snprintf(t, sizeof t, g < 10 ? "%.1f GB" : "%.0f GB", g);
    return t;
}

struct Item {
    std::string value, name, about, note;
    bool on = false, off = false; // off: shown, but not to be chosen
};
enum class Kind { Menu, One, Many };
constexpr int back = -1; // instead of the number of an item

class Installer {
public:
    explicit Installer(const Look& look) : look_(look) {}
    int run() {
        put("Looking at the disks ...", "", {}, {}, 0, 0, Kind::Menu);
        look_at_disks();
        for (;;) {
            int n = choose("Welcome", {"This makes a system on a disk, from its description."},
                           {{"", "Install", "step by step; nothing is written yet"}, {"", "Shell", "do it by hand; install.txt has the steps"}, {"", "Network", "a wireless network"}},
                           Kind::Menu, 0, [](size_t) { return "Up, Down: choose    Enter: go on    Esc: back"; }, "Exit");
            if (n == back || n == 1) return term_.leave(), std::puts("less install.txt    has the steps by hand.   aludel-install    comes back here."), 0;
            if (n == 2) network();
            else if (n == 0)
                if (int r = install(); r >= 0) return r;
        }
    }

private:
    Terminal term_;
    const Look& look_;
    std::vector<std::vector<std::string>> disks_, parts_, esps_, beside_;
    std::map<std::string, std::string> a_{{"fs", "btrfs"}, {"boot", "dybbuk"}, {"init", "s6"}, {"what", "base"}, {"first", "yes"}, {"name", "aludel"}, {"timezone", "UTC"}, {"locale", "C.UTF-8"}, {"keymap", "us"}};
    std::string where_, password_, again_;

    void look_at_disks() {
        disks_.clear(), parts_.clear(), esps_.clear(), beside_.clear();
        each_line(output({"bash", engine(), "--look"}), [&](sv l) {
            auto w = split(l, '\t');
            w.resize(6);
            (w[0] == "disk" ? disks_ : w[0] == "part" ? parts_ : w[0] == "esp" ? esps_ : beside_).push_back(w);
        });
    }

    // ---- the screen
    // One box in the middle. LINES are plain text, ITEMS what can be chosen; BUTTONS go below, the one with the number BUTTON is lit.
    void put(const std::string& foot, const std::string& title, const std::vector<std::string>& lines, const std::vector<Item>& items, size_t at, int button, Kind kind,
             const std::vector<std::string>& buttons = {}) {
        winsize w = {};
        ioctl(1, TIOCGWINSZ, &w);
        int cols = std::max<int>(w.ws_col ? w.ws_col : 80, 60), rows = std::max<int>(w.ws_row ? w.ws_row : 25, 20);
        std::string o = std::string(look_.desk) + "\033[H\033[2J";
        auto go = [&](int y, int x) { o += "\033[" + std::to_string(y + 1) + ";" + std::to_string(x + 1) + "H"; };
        auto repeat = [](const char* s, int n) {
            std::string r;
            while (n-- > 0) r += s;
            return r;
        };
        for (int y = 0; y < rows; ++y) go(y, 0), o += std::string(look_.desk) + "\033[K"; // where a cleared screen takes no colour
        go(0, 1), o += "Aludel Installer", go(1, 1), o += repeat("─", cols - 2);
        go(rows - 1, 1), o += fit(foot, cols - 2);
        if (!title.empty()) {
            int box = std::min(cols - 4, 74), room = std::max(3, rows - 11 - int(lines.size())), shown = std::min<int>(int(items.size()), room);
            int h = int(lines.size()) + shown + (items.empty() ? 4 : 6), y = std::max(2, (rows - h) / 2), x = (cols - box) / 2;
            int from = std::clamp(int(at) - shown / 2, 0, std::max(0, int(items.size()) - shown));
            if (look_.shadow)
                for (int i = 0; i < h; ++i) go(y + 1 + i, x + 2), o += look_.shadow + std::string(size_t(box), ' ');
            auto line = [&](int i, const std::string& inside) { go(y + i, x), o += std::string(look_.line) + "│" + inside + look_.line + "│"; };
            auto empty = [&](int i) { line(i, look_.box + std::string(size_t(box - 2), ' ')); };
            int side = (box - 2 - int(fit(title, 60).find_last_not_of(' ') + 1) - 2) / 2, name = int(title.size());
            go(y, x), o += std::string(look_.line) + "┌" + repeat("─", side) + look_.title + " " + title + " " + look_.line + repeat("─", box - 4 - side - name) + "┐";
            int i = 1;
            for (auto& l : lines) line(i++, look_.box + (" " + fit(l, box - 4) + " "));
            if (!items.empty()) empty(i++);
            size_t wide = 10;
            for (auto& it : items) wide = std::max(wide, it.name.size() + 2);
            if (kind == Kind::Menu && std::all_of(items.begin(), items.end(), [](auto& it) { return it.about.empty(); })) wide = size_t(box - 8);
            for (int n = from; n < from + shown; ++n) {
                auto& it = items[size_t(n)];
                bool lit = size_t(n) == at;
                std::string mark = kind == Kind::Menu ? "" : kind == Kind::One ? (it.on ? "(*) " : "( ) ") : it.on ? "[*] " : "[ ] ";
                int left = box - 8 - int(mark.size()) - int(wide) - (it.note.empty() ? 0 : int(it.note.size()) + 1);
                if (it.off) {
                    line(i++, std::string(look_.box) + "  " + look_.off + " " + mark + fit(it.name, int(wide)) + fit(it.about, std::max(0, left)) + (it.note.empty() ? "" : " " + it.note) + "  " + look_.box + " ");
                    continue;
                }
                std::string t = std::string(look_.box) + "  " + (lit ? look_.chosen : look_.box) + " " + mark + (lit ? look_.chosen : look_.name) + fit(it.name, int(wide)) + (lit ? look_.chosen : look_.box) + fit(it.about, std::max(0, left));
                if (!it.note.empty()) t += std::string(lit ? look_.chosen : look_.note) + " " + it.note;
                line(i++, t + (lit ? look_.chosen : look_.box) + "  " + look_.box + " ");
            }
            if (!items.empty()) empty(i++);
            go(y + i, x), o += std::string(look_.line) + "├" + repeat("─", box - 2) + "┤", ++i;
            int all = 0;
            for (auto& b : buttons) all += int(b.size()) + 7;
            std::string t(size_t(std::max(0, (box - 2 - all + 3) / 2)), ' ');
            int used = int(t.size());
            t = look_.box + t;
            for (size_t b = 0; b < buttons.size(); ++b) t += std::string(int(b) == button ? look_.chosen : look_.box) + "[ " + buttons[b] + " ]" + look_.box + "   ", used += int(buttons[b].size()) + 7;
            line(i++, t + std::string(size_t(std::max(0, box - 2 - used)), ' '));
            go(y + i, x), o += std::string(look_.line) + "└" + repeat("─", box - 2) + "┘";
        }
        Terminal::put(o + "\033[0m");
    }
    static void rub(std::string& s) {
        while (!s.empty() && (s.back() & 0xc0) == 0x80) s.pop_back();
        if (!s.empty()) s.pop_back();
    }
    [[noreturn]] void out() {
        term_.leave();
        std::exit(130);
    }
    // The number of what was chosen, or back. With Kind::Many the marks are in ITEMS afterwards.
    int choose(const std::string& title, const std::vector<std::string>& lines, std::vector<Item> items, Kind kind, size_t at, const std::function<std::string(size_t)>& foot, const char* second = "Back") {
        return choose_in(title, lines, items, kind, at, foot, second);
    }
    int choose_in(const std::string& title, const std::vector<std::string>& lines, std::vector<Item>& items, Kind kind, size_t at, const std::function<std::string(size_t)>& foot, const char* second = "Back") {
        int button = 0;
        std::string search;
        if (items.empty()) return back;
        at = std::min(at, items.size() - 1);
        for (;;) {
            for (size_t n = items.size(); items[at].off && n; --n) at = (at + 1) % items.size();
            if (kind == Kind::One)
                for (size_t i = 0; i < items.size(); ++i) items[i].on = i == at;
            put(search.empty() ? foot(at) : "Search: " + search, title, lines, items, at, button, kind, {kind == Kind::Menu && at < items.size() && items.size() < 4 ? "Select" : "OK", second});
            std::string k = Terminal::key();
            if (k == "q!" || k == "\003") out();
            if (k == "esc") return back;
            if (k == "\r") return button ? back : int(at);
            if (k == "up") {
                do at = at ? at - 1 : items.size() - 1;
                while (items[at].off);
                search.clear();
            }
            else if (k == "down") at = (at + 1) % items.size(), search.clear();
            else if (k == "pgup") at = at > 10 ? at - 10 : 0, search.clear();
            else if (k == "pgdn") at = std::min(at + 10, items.size() - 1), search.clear();
            else if (k == "home") at = 0;
            else if (k == "end") at = items.size() - 1;
            else if (k == "\t" || k == "left" || k == "right" || k == "backtab") button = !button;
            else if (k == " " && kind == Kind::Many) {
                if (items[at].note != "always") items[at].on = !items[at].on;
            } else if (k == "\177" || k == "\b") rub(search);
            else if (is_text(k) && k != " " && k != "?") {
                std::string s = search + low(k);
                bool found = false;
                for (int how : {0, 1}) // first what begins with it, or with it after a slash
                    for (size_t i = 0; i < items.size() && !found; ++i) {
                        std::string l = low(items[i].name);
                        size_t p = l.find(s);
                        if (p != std::string::npos && !items[i].off && (how || p == 0 || l[p - 1] == '/')) at = i, search = s, found = true;
                    }
            }
        }
    }
    bool pick(const std::string& title, const std::string& text, const std::vector<std::string>& all, std::string& value) {
        std::vector<Item> v;
        for (auto& s : all) v.push_back({s, s, "", ""});
        size_t at = size_t(std::find(all.begin(), all.end(), value) - all.begin());
        int n = choose(title, {text}, v, Kind::Menu, at < all.size() ? at : 0, [](size_t) { return "Type to search."; });
        if (n >= 0) value = all[size_t(n)];
        return n >= 0;
    }
    void tell(const std::string& title, const std::vector<std::string>& lines) {
        for (;;) {
            put("", title, lines, {}, 0, 0, Kind::Menu, {"OK"});
            std::string k = Terminal::key();
            if (k == "q!" || k == "\003") out();
            if (k == "\r" || k == "esc" || k == " ") return;
        }
    }
    void program(std::vector<std::string> argv, const char* before) {
        term_.leave();
        std::puts(before);
        std::fflush(stdout);
        Spawn s;
        s.argv = std::move(argv), s.in = 0;
        rp::run(s);
        term_.enter();
    }
    void network() {
        program({"iwctl"}, "\n   station list                       the names of the devices, wlan0 for example\n   station wlan0 scan\n   station wlan0 get-networks\n   station wlan0 connect NAME\n   exit\n");
        bool up = output({"timeout", "10", "bash", "-c", "exec 3<> /dev/tcp/distfiles.gentoo.org/443 && echo yes"}).starts_with("yes");
        tell("Network", {up ? "The network works." : "There is no way to distfiles.gentoo.org yet."});
    }

    // ---- the questions; each returns false for "one page back"
    bool where() {
        std::vector<std::string> lines{"Where will the system be?"};
        std::string found;
        for (auto& b : beside_) found += (found.empty() ? "" : "; ") + b[4] + " on " + base_name(b[1]);
        for (auto& e : esps_)
            if (!e[3].empty()) found += (found.empty() ? "" : "; ") + e[3];
        if (!found.empty()) lines.insert(lines.begin(), {"Found here: " + found + ".", ""});
        std::vector<Item> v;
        if (!beside_.empty()) v.push_back({"beside", "Beside", "on that btrfs; all of it stays", "recommended"});
        v.push_back({"disk", "Whole disk", "EFI and btrfs; what is there is lost", beside_.empty() && found.empty() ? "recommended" : ""});
        v.push_back({"parts", "Partitions", "two of your choice", ""}), v.push_back({"cfdisk", "Divide", "cfdisk, then two of your choice", ""}), v.push_back({"mounted", "Mounted", "what you put at /mnt/aludel yourself", ""});
        size_t at = 0;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].value == where_) at = i;
        for (;;) {
            int n = choose("Where to", lines, v, Kind::Menu, at, [&](size_t i) -> std::string {
                if (v[i].value == "beside") return "New subvolumes beside the others. " + size_of(beside_[0][2]) + " are free there.";
                if (v[i].value == "mounted") return "btrfs at /mnt/aludel, the EFI partition at /mnt/aludel/efi. See install.txt.";
                return v[i].value == "disk" ? "The last page asks for the name of the disk before anything is written." : "";
            });
            if (n < 0) return false;
            at = size_t(n), where_ = v[at].value;
            for (const char* k : {"disk", "root", "efi", "beside", "mounted"}) a_.erase(k);
            if (where_ == "mounted") return a_["mounted"] = "yes", true;
            if (where_ == "disk") {
                if (disks_.empty()) tell("Where to", {"There is no disk of at least 16 GiB."});
                else if (device("Disk", "Everything on it is lost.", disks_, "disk")) return true;
            } else if (where_ == "beside") {
                std::vector<Item> b;
                for (auto& x : beside_) b.push_back({x[1], x[1], x[4] + ", " + size_of(x[2]) + " free", ""});
                int i = b.size() == 1 ? 0 : choose("Beside", {"Beside which systems?"}, b, Kind::Menu, 0, [](size_t) { return ""; });
                if (i < 0) continue;
                a_["beside"] = beside_[size_t(i)][1], a_["efi"] = beside_[size_t(i)][3];
                if (!a_["efi"].empty()) return true;
                tell("Beside", {"There is no EFI partition here, so that computer starts the old way.", "Aludel needs UEFI."});
            } else {
                if (where_ == "cfdisk") {
                    if (!device("Divide", "Which disk goes to cfdisk?", disks_, "disk")) continue;
                    program({"cfdisk", a_["disk"]}, ""), a_.erase("disk"), output({"udevadm", "settle"}), look_at_disks();
                }
                if (parts_.empty() || esps_.empty()) tell("Partitions", {"It takes one of at least 16 GiB for the system, and one of the type", "\"EFI System\". Both are not here yet."});
                else if (device("The system", "Everything on this partition is lost.", parts_, "root") && device("EFI partition", "What it has stays, when it has a FAT.", esps_, "efi")) return true;
            }
        }
    }
    bool device(const std::string& title, const std::string& text, const std::vector<std::vector<std::string>>& from, const std::string& key) {
        std::vector<Item> v;
        for (auto& d : from) {
            std::string more;
            for (size_t i = 3; i < 5; ++i)
                if (!d[i].empty()) more += "  " + d[i];
            v.push_back({d[1], d[1], fit(size_of(d[2]), 9, true) + more, ""});
        }
        int n = choose(title, {text}, v, Kind::Menu, 0, [](size_t) { return ""; });
        if (n >= 0) a_[key] = v[size_t(n)].value;
        return n >= 0;
    }
    bool one(const std::string& key, const std::string& title, const std::string& text, const std::vector<Item>& v, const std::function<std::string(size_t)>& foot) {
        size_t at = 0;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].value == a_[key]) at = i;
        int n = choose(title, {text}, v, Kind::One, at, foot);
        if (n >= 0) a_[key] = v[size_t(n)].value;
        return n >= 0;
    }
    bool new_file_system() const { return where_ == "disk" || where_ == "parts" || where_ == "cfdisk"; }
    bool file_system() {
        return one("fs", "File system", "What is the system kept on?",
                   {{"btrfs", "btrfs", "a snapshot before every change", "recommended"}, {"ext4", "ext4", "old and proven; no snapshots", ""}, {"xfs", "xfs", "fast with large files; no snapshots", ""}},
                   [](size_t i) { return i ? "Without btrfs there is no DYBBUK, and no way back to a snapshot." : "alm goes back to any earlier state, and DYBBUK can start it."; });
    }
    bool on_btrfs() {
        if (where_ == "mounted") return output({"findmnt", "-no", "FSTYPE", "-M", "/mnt/aludel"}).starts_with("btrfs");
        return !new_file_system() || a_["fs"] == "btrfs";
    }
    bool boot() {
        const bool can = on_btrfs();
        if (!can && a_["boot"] == "dybbuk") a_["boot"] = "limine";
        return one("boot", "Boot menu", "What starts the system?",
                   {{"dybbuk", "DYBBUK", "finds systems and snapshots", can ? "recommended" : "needs btrfs", false, !can}, {"limine", "Limine", can ? "small; kernels lie on the EFI partition" : "small; kernels on the EFI partition", can ? "" : "recommended"}, {"grub", "GRUB", can ? "the usual one; snapshots in its menu" : "the usual one", ""}, {"none", "none", "I take care of it myself", ""}},
                   [](size_t i) { return i == 0 ? "DYBBUK starts what is on btrfs. It is ours, and young." : i == 3 ? "" : "The boot loaders of other systems stay where they are."; });
    }
    bool others() const { return where_ != "disk"; }
    bool first() {
        return one("first", "Order", "What does the computer start by itself?",
                   {{"yes", "Aludel", "its boot menu comes first", ""}, {"no", "As before", "Aludel once, at the next start; then the old way", ""}},
                   [](size_t) { return "The other one stays in the menu of the firmware (often F12, F9 or Esc)."; });
    }
    bool init() {
        return one("init", "Services", "What looks after the services?", {{"s6", "s6 + OpenRC", "s6 is process 1", "recommended"}, {"sysvinit", "sysvinit + OpenRC", "as Gentoo has it", ""}}, [](size_t) { return ""; });
    }
    bool desktop() {
        std::vector<Item> v{{"base", "none", "a console; a desktop can come later", ""}, {"zoria", "ZORIA", "ours, on Wayfire", "recommended"}, {"kde", "KDE Plasma", "everything, with many settings", ""},
                            {"gnome", "GNOME", "simple and big", ""}, {"cinnamon", "Cinnamon", "the usual one: menu, bar, windows", ""}, {"budgie", "Budgie", "plain and modern", ""},
                            {"xfce", "XFCE", "light, for older computers too", ""}, {"mate", "MATE", "as GNOME 2 was", ""}, {"lxqt", "LXQt", "small, with Qt", ""}};
        // Counted in December 2026, beside a system without a desktop.
        static const std::map<std::string, std::pair<int, int>> count{{"zoria", {370, 260}}, {"kde", {610, 370}}, {"gnome", {560, 390}}, {"cinnamon", {510, 370}}, {"budgie", {480, 340}}, {"xfce", {410, 300}}, {"mate", {480, 360}}, {"lxqt", {480, 320}}};
        std::erase_if(v, [](auto& i) { return i.value != "base" && !exists("/usr/share/aludel/desktops/" + i.value + ".conf"); });
        return one("what", "Desktop", "What do you want to see after the start?", v, [&](size_t i) -> std::string {
            auto c = count.find(v[i].value);
            if (c == count.end()) return "About a quarter of an hour, when the network is fast.";
            return "About " + std::to_string(c->second.first) + " packages more; " + std::to_string(c->second.second) + " come ready, the others are compiled here.";
        });
    }
    bool software() {
        std::string r = "," + a_["repos"] + ",";
        std::vector<Item> v{{"", "gentoo", "the repository of Gentoo", "always", true}, {"guru", "guru", "recipes of Gentoo's users", "", r.find(",guru,") != std::string::npos}, {"arbor", "arbor", "recipes of Exherbo", "", r.find(",arbor,") != std::string::npos},
                            {"", "tools", "ASSAY: packages, HUSK: kernels", "always", true}, {"sshd", "sshd", "to get in from outside", "", a_["sshd"] == "yes"}};
        if (choose_in("Software", {"What belongs to it from the start? Space marks."}, v, Kind::Many, 1, [](size_t) { return "All of it is in /etc/alembique/system.conf later, and can be changed there."; }) < 0) return false;
        a_["repos"] = std::string(v[1].on ? "guru" : "") + (v[1].on && v[2].on ? "," : "") + (v[2].on ? "arbor" : ""), a_["sshd"] = v[4].on ? "yes" : "no";
        return true;
    }
    bool names() {
        struct Field {
            const char *name, *about;
            std::string* value;
            bool secret;
        };
        std::vector<Field> f{{"computer", "What the computer is called. Small letters, digits and -.", &a_["name"], false},
                             {"user", "Small letters. This user may become root.", &a_["user"], false},
                             {"password", "For this user, and for root where there is no sudo.", &password_, true},
                             {"again", "The same password once more.", &again_, true}};
        size_t at = 0;
        std::string wrong;
        auto good = [](const std::string& s, sv more) { return !s.empty() && s[0] != '-' && std::all_of(s.begin(), s.end(), [&](char c) { return std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || more.find(c) != sv::npos; }); };
        for (;;) {
            std::vector<Item> v;
            for (size_t i = 0; i < f.size(); ++i) {
                std::string t = *f[i].value;
                if (f[i].secret) t.assign(size_t(std::count_if(t.begin(), t.end(), [](char c) { return (c & 0xc0) != 0x80; })), '*');
                v.push_back({"", f[i].name, t + (i == at ? "_" : ""), ""});
            }
            put(wrong.empty() ? f[at].about : wrong, "Names", {"Who is this for?"}, v, at, 0, Kind::Menu, {"OK", "Back"});
            std::string k = Terminal::key();
            if (k == "q!" || k == "\003") out();
            if (k.empty()) continue;
            wrong.clear();
            if (k == "esc") return false;
            if (k == "up" || k == "backtab") at = at ? at - 1 : f.size() - 1;
            else if (k == "down" || k == "\t" || (k == "\r" && at + 1 < f.size())) at = (at + 1) % f.size();
            else if (k == "\177" || k == "\b") rub(*f[at].value);
            else if (k == "\r") {
                if (!good(a_["name"], "-")) wrong = "The computer needs a name of small letters, digits and -.", at = 0;
                else if (!good(a_["user"], "_-") || std::isdigit(static_cast<unsigned char>(a_["user"][0])) || a_["user"] == "root") wrong = "The user needs a name of small letters, digits, _ and -, and not root.", at = 1;
                else if (password_.empty()) wrong = "A password is needed.", at = 2;
                else if (password_ != again_) wrong = "The two passwords are not the same.", again_.clear(), at = 3;
                else return true;
            } else if (is_text(k)) *f[at].value += k;
        }
    }
    std::string answers() {
        std::string s = read_file("/run/aludel-extra").value_or(""); // for tests: binhost=...
        for (auto& [k, v] : a_)
            if (!v.empty()) s += k + "=" + v + "\n";
        return s;
    }
    // Shown a page at a time; the file is what the system will be made from.
    void description(const std::string& file) {
        std::vector<std::string> text;
        each_line(output({"bash", engine(), "--describe", file}), [&](sv l) { text.emplace_back(l); });
        size_t from = 0;
        for (;;) {
            winsize w = {};
            ioctl(1, TIOCGWINSZ, &w);
            size_t room = size_t(std::max<int>(w.ws_row ? w.ws_row : 25, 20) - 7);
            from = std::min(from, text.size() > room ? text.size() - room : 0);
            put("Up, Down, PgUp, PgDn    Enter: back", "/etc/alembique/system.conf", {text.begin() + long(from), text.begin() + long(std::min(text.size(), from + room))}, {}, 0, 0, Kind::Menu, {"OK"});
            std::string k = Terminal::key();
            if (k == "q!" || k == "\003") out();
            if (k == "\r" || k == "esc") return;
            if (k == "up" && from) --from;
            else if (k == "down") ++from;
            else if (k == "pgup") from = from > room ? from - room : 0;
            else if (k == "pgdn" || k == " ") from += room;
        }
    }
    int last(const std::string& file) { // 1: do it, 0: a page back
        int button = 0;
        std::string typed, sure, wrong;
        std::vector<std::string> l;
        if (where_ == "beside") l = {"On " + a_["beside"] + " there will be @" + a_["name"] + ", with -home and -snapshots,", "beside the systems it has. Nothing of them is changed or erased."};
        else if (where_ == "mounted") l = {"The system goes to what is mounted at /mnt/aludel."};
        else sure = base_name(a_[where_ == "disk" ? "disk" : "root"]), l = {"Everything on /dev/" + sure + " will be gone" + (where_ == "disk" ? ", every system on it, too." : ".")};
        auto row = [&](const std::string& n, const std::string& t) { l.push_back("  " + fit(n, 12) + t); };
        l.push_back("");
        row("start", (a_["boot"] == "dybbuk" ? "DYBBUK" : a_["boot"] == "limine" ? "Limine" : a_["boot"] == "grub" ? "GRUB" : "no boot menu") + std::string(", then ") + (a_["init"] == "s6" ? "s6" : "sysvinit") + " and OpenRC");
        if (others() && a_["boot"] != "none") row("order", a_["first"] == "yes" ? "Aludel is what the computer starts" : "Aludel once, then as before");
        if (new_file_system()) row("files", a_["fs"] + (a_["fs"] == "btrfs" ? ": @, @home, @snapshots" : ""));
        row("desktop", a_["what"] == "base" ? "none" : a_["what"]);
        row("packages", std::string("gentoo") + (a_["repos"].find("guru") != std::string::npos ? ", guru" : "") + (a_["repos"].find("arbor") != std::string::npos ? ", arbor" : "") + ", testing (~amd64); ASSAY, HUSK" + (a_["sshd"] == "yes" ? "; sshd" : ""));
        row("computer", a_["name"] + ", " + a_["timezone"] + ", " + a_["locale"] + ", keyboard " + a_["keymap"]);
        row("user", a_["user"]);
        if (!sure.empty()) l.insert(l.end(), {"", ""});
        for (;;) {
            if (!sure.empty()) l.back() = "Type " + sure + " to go on: " + typed + "_";
            put(wrong.empty() ? "Left, Right: another button. Nothing was written until now." : wrong, "Last question", l, {}, 0, button, Kind::Menu, {"Install", "Back", "Description"});
            std::string k = Terminal::key();
            if (k == "q!" || k == "\003") out();
            if (k.empty()) continue;
            wrong.clear();
            if (k == "esc") return 0;
            if (k == "right" || k == "\t") button = (button + 1) % 3;
            else if (k == "left" || k == "backtab") button = (button + 2) % 3;
            else if (k == "\177" || k == "\b") rub(typed);
            else if (k == "\r") {
                if (button == 1) return 0;
                if (button == 2) description(file);
                else if (typed != sure) wrong = "That is not its name. Nothing was changed.", typed.clear();
                else return 1;
            } else if (is_text(k) && !sure.empty()) typed += k;
        }
    }
    int install() { // back: to the first page
        const auto zone = zones(), locale = locales(), keys = keymaps();
        std::vector<std::function<bool()>> pages{
            [&] {
                if (!pick("Keyboard", "Which keyboard is this?", keys, a_["keymap"])) return false;
                output({"loadkeys", a_["keymap"]}); // passwords are typed with it
                return true;
            },
            [&] { return where(); },
            [&] { return file_system(); },
            [&] { return boot(); },
            [&] { return first(); },
            [&] { return init(); },
            [&] { return desktop(); },
            [&] { return software(); },
            [&] { return pick("Time zone", "Where is the computer?", zone, a_["timezone"]); },
            [&] { return pick("Language", "Which language and formats?", locale, a_["locale"]); },
            [&] { return names(); },
        };
        for (size_t i = 0;;) {
            bool on = true;
            for (; i < pages.size(); on ? ++i : --i) {
                if (i == 2 && !new_file_system()) {
                    a_["fs"] = "btrfs";
                    continue;
                }
                if (i == 4 && (!others() || a_["boot"] == "none")) {
                    a_["first"] = "yes";
                    continue;
                }
                on = pages[i]();
                if (!on && i == 0) return back;
            }
            char file[] = "/run/aludel-answers-XXXXXX";
            int fd = mkstemp(file), p[2];
            if (fd < 0 || pipe2(p, O_CLOEXEC)) return term_.leave(), std::puts("cannot write to /run"), 1;
            close(fd);
            write_file(file, answers(), 0600);
            if (!last(file)) {
                unlink(file), close(p[0]), close(p[1]), i = pages.size() - 1;
                continue;
            }
            term_.leave();
            Spawn x;
            x.argv = {"bash", engine(), file};
            x.in = p[0];
            std::string pw = password_ + "\n";
            if (write(p[1], pw.data(), pw.size()) != ssize_t(pw.size())) return 1;
            close(p[1]);
            int r = rp::run(x);
            unlink(file);
            return r;
        }
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && sv(argv[1]) != "--black")
        return std::puts("aludel-install [--black]   the menu that installs Aludel; nothing is written before its last question\naludel-install.sh          the same without a menu, from a file with the answers"), 0;
    if (geteuid()) return std::puts("only root can do this"), 1;
    if (!isatty(0) || !isatty(1)) return std::puts("this needs a terminal; aludel-install.sh works without one"), 1;
    prepare_signals();
    try {
        return Installer(argc > 1 ? black : bsd).run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
