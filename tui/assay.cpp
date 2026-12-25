// Looking through the installed packages: what is large, what nothing needs, what could be newer. This program only
// looks; to change something it runs alm, which shows its plan and asks.
#include "screen.hpp"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

using namespace rp;
using namespace rp::tui;
namespace {
struct Row {
    std::string name, version, about; // about: the description
    std::string note;                 // "you", "@system", "dependency", "not needed", or what an update does
    Pkg* pkg = nullptr;
    uint64_t size = 0;
    int64_t built = 0;
    double seconds = 0;
    int users = 0;
    bool marked = false;
};
enum View { Here, Unneeded, Updates, All, Views };
const char* const view_names[] = {"Installed", "Not needed", "Updates", "All packages"};
enum Sort { Size, Name, Date, Time, UsersOf, Sorts };
const char* const sort_names[] = {"size", "name", "date", "build time", "needed by"};

std::string day(int64_t t) {
    if (!t) return "";
    char b[16];
    std::time_t x = t;
    std::tm tm;
    localtime_r(&x, &tm);
    std::strftime(b, sizeof b, "%Y-%m-%d", &tm);
    return b;
}
class Browser {
public:
    Browser() { load(); }
    int run() {
        Terminal term;
        for (;;) {
            draw();
            std::string k = Terminal::key();
            if (k == "q!") return 0;
            if (k.empty() || k == "?") {
                if (k == "?") help_ = !help_;
                continue;
            }
            message_.clear();
            if (typing_) {
                if (k == "\r" || k == "down" || k == "up") typing_ = false;
                else if (k == "esc" || k == "\003") typing_ = false, filter_.clear();
                else if (k == "\177" || k == "\b") {
                    while (!filter_.empty() && (filter_.back() & 0xc0) == 0x80) filter_.pop_back();
                    if (!filter_.empty()) filter_.pop_back();
                } else if (is_text(k)) filter_ += k;
                pick();
                continue;
            }
            if (k == "q" || k == "\003") return 0;
            if (k == "up" || k == "k") move(-1);
            else if (k == "down" || k == "j") move(1);
            else if (k == "pgup") move(-page_);
            else if (k == "pgdn") move(page_);
            else if (k == "home" || k == "g") move(-1 << 30);
            else if (k == "end" || k == "G") move(1 << 30);
            else if (k == "\t" || k == "right") go(View((view_ + 1) % Views));
            else if (k == "backtab" || k == "left") go(View((view_ + Views - 1) % Views));
            else if (k.size() == 1 && k[0] >= '1' && k[0] < '1' + Views) go(View(k[0] - '1'));
            else if (k == "/") typing_ = true, filter_.clear(), pick();
            else if (k == "esc") filter_.clear(), help_ = false, pick();
            else if (k == "s") sort_ = Sort((sort_ + 1) % Sorts), pick(true);
            else if (k == "r") back_ = !back_, pick(true);
            else if (k == "\r") detail_ = !detail_;
            else if (k == " ") {
                if (auto* r = at()) {
                    if (view_ == Updates) message_ = "Updates are done together: u";
                    else r->marked = !r->marked, move(1);
                }
            } else if (k == "x") act(term, "remove");
            else if (k == "i") act(term, "install");
            else if (k == "t") act(term, "try");
            else if (k == "w") act(term, "why");
            else if (k == "u") act(term, "update");
            else if (k == "S") act(term, "snapshots");
        }
    }

private:
    std::optional<Config> cfg_;
    std::optional<Installed> inst_;
    std::optional<Tree> tree_;
    Users users_;
    std::vector<Atom> system_, wanted_;
    std::array<std::vector<Row>, Views> rows_;
    std::array<bool, Views> ready_{};
    std::vector<size_t> shown_;
    View view_ = Here;
    Sort sort_ = Size;
    bool back_ = false, typing_ = false, detail_ = true, help_ = false;
    std::string filter_, message_;
    int cur_ = 0, top_ = 0, page_ = 10;

    bool in(const Pkg& p, const std::vector<Atom>& v) const {
        return std::any_of(v.begin(), v.end(), [&](auto& a) { return a.cp == p.cp && matches(*cfg_, p, a, nullptr, false, true); });
    }
    static std::string field(const Pkg& p, const char* f) { return std::string(trim(read_file(p.dir + "/" + f).value_or(""))); }
    void load() {
        ready_ = {};
        for (auto& r : rows_) r.clear();
        users_.clear();
        tree_.reset(), inst_.reset(), cfg_.reset();
        cfg_.emplace("");
        inst_.emplace(*cfg_);
        tree_.emplace(*cfg_);
        users_ = users_of(*cfg_, *inst_);
        system_ = cfg_->system_set;
        wanted_.clear();
        read_set(cfg_->host("/var/lib/portage/world"));
        for (auto& n : cfg_->lines(cfg_->host("/var/lib/portage/world_sets")))
            if (n[0] == '@') {
                std::string f = cfg_->conf("/etc/portage/sets/") + n.substr(1);
                for (auto& r : cfg_->repos)
                    if (!exists(f)) f = r.path + "/sets/" + n.substr(1);
                read_set(f);
            }
        BuildTimes times(*cfg_);
        auto held = needed({});
        for (Pkg* p : inst_->all) {
            if (p->dir.empty()) continue;
            Row r;
            r.name = p->cp, r.version = p->ver, r.pkg = p;
            r.about = field(*p, "DESCRIPTION");
            if (r.about.empty()) // not every record has it; the ebuild of today does
                for (Pkg* q : tree_->versions(p->cp))
                    if (r.about.empty()) r.about = q->meta("DESCRIPTION");
            r.size = std::strtoull(field(*p, "SIZE").c_str(), nullptr, 10);
            r.built = std::strtoll(field(*p, "BUILD_TIME").c_str(), nullptr, 10);
            r.seconds = times.of(p->cp).seconds;
            std::set<const Pkg*> who;
            if (auto u = users_.find(p); u != users_.end())
                for (auto& e : u->second) who.insert(e.from);
            r.users = int(who.size());
            r.note = in(*p, wanted_) ? "you" : in(*p, system_) ? "@system" : held.contains(p) ? "dependency" : "not needed";
            if (!held.contains(p)) rows_[Unneeded].push_back(r);
            rows_[Here].push_back(std::move(r));
        }
        ready_[Here] = ready_[Unneeded] = true;
        pick();
    }
    void read_set(const std::string& f) {
        for (auto& l : cfg_->lines(f))
            if (auto a = parse_atom(l)) wanted_.push_back(*a);
    }
    // Everything that something wanted needs when `without` are gone.
    std::unordered_set<const Pkg*> needed(const std::unordered_set<const Pkg*>& without) const {
        std::unordered_map<const Pkg*, std::vector<const Pkg*>> needs;
        for (auto& [p, v] : users_)
            for (auto& e : v) needs[e.from].push_back(p);
        std::unordered_set<const Pkg*> r;
        std::vector<const Pkg*> todo;
        for (Pkg* p : inst_->all)
            if (!without.contains(p) && (in(*p, wanted_) || in(*p, system_))) todo.push_back(p), r.insert(p);
        while (!todo.empty()) {
            const Pkg* p = todo.back();
            todo.pop_back();
            for (auto* q : needs[p])
                if (!without.contains(q) && r.insert(q).second) todo.push_back(q);
        }
        return r;
    }
    void go(View v) {
        view_ = v, cur_ = top_ = 0, filter_.clear();
        if (!ready_[v]) {
            Terminal::put("\033[H\033[7m" + fit(" One moment ...", 40) + "\033[0m");
            if (v == Updates) find_updates();
            else find_all();
            ready_[v] = true;
        }
        pick();
    }
    void find_updates() {
        std::vector<Atom> world = wanted_;
        world.insert(world.end(), system_.begin(), system_.end());
        Options o;
        o.update = o.deep = o.newuse = true;
        Result r = Resolver(*cfg_, *tree_, *inst_, o).solve({}, world, world);
        BuildTimes times(*cfg_);
        for (auto& m : r.merges) {
            Row x;
            x.name = m.pkg->cp, x.pkg = m.old ? m.old : nullptr;
            x.version = (m.old && m.old->ver != m.pkg->ver ? m.old->ver + " > " : "") + m.pkg->ver;
            x.about = m.pkg->meta("DESCRIPTION");
            x.note = !m.old ? "new" : m.old->ver == m.pkg->ver ? "again" : "update";
            auto g = times.of(m.pkg->cp);
            x.seconds = g.seconds, x.size = m.old ? std::strtoull(field(*m.old, "SIZE").c_str(), nullptr, 10) : g.installed;
            rows_[Updates].push_back(std::move(x));
        }
        if (!r.errors.empty()) message_ = "The plan has errors; alm -puDN @world shows them";
    }
    void find_all() {
        BuildTimes times(*cfg_);
        for (auto& cat : tree_->categories())
            for (auto& pn : tree_->names(cat)) {
                Row x;
                x.name = cat + "/" + pn;
                auto& v = tree_->versions(x.name);
                for (Pkg* p : v) // the newest that may be installed
                    if (x.version.empty() && cfg_->is_visible(*p)) x.version = p->ver, x.about = p->meta("DESCRIPTION");
                if (v.empty()) continue;
                if (x.version.empty()) x.version = v[0]->ver, x.about = v[0]->meta("DESCRIPTION"), x.note = "masked";
                auto& i = inst_->versions(x.name);
                if (!i.empty()) x.pkg = i[0], x.note = "installed", x.size = std::strtoull(field(*i[0], "SIZE").c_str(), nullptr, 10);
                x.seconds = times.of(x.name).seconds;
                rows_[All].push_back(std::move(x));
            }
    }
    Row* at() { return shown_.empty() ? nullptr : &rows_[view_][shown_[size_t(cur_)]]; }
    void move(int by) {
        int n = int(shown_.size());
        cur_ = std::clamp(by < -n ? 0 : by > n ? n - 1 : cur_ + by, 0, std::max(0, n - 1));
    }
    void pick(bool stay = false) {
        std::string was = stay && at() ? at()->name + at()->version : "";
        auto& all = rows_[view_];
        shown_.clear();
        auto w = words(filter_);
        std::vector<std::string> parts;
        for (auto x : w) parts.push_back(low(x));
        for (size_t i = 0; i < all.size(); ++i) {
            std::string text = parts.empty() ? "" : low(all[i].name) + " " + low(all[i].about) + " " + all[i].note;
            if (std::all_of(parts.begin(), parts.end(), [&](auto& p) { return text.find(p) != std::string::npos; })) shown_.push_back(i);
        }
        std::stable_sort(shown_.begin(), shown_.end(), [&](size_t x, size_t y) {
            return back_ ? less(all[y], all[x]) : less(all[x], all[y]);
        });
        cur_ = std::clamp(cur_, 0, std::max(0, int(shown_.size()) - 1));
        if (!was.empty())
            for (size_t i = 0; i < shown_.size(); ++i)
                if (all[shown_[i]].name + all[shown_[i]].version == was) cur_ = int(i);
    }
    bool less(const Row& a, const Row& b) const {
        switch (sort_) {
        case Size: if (a.size != b.size) return a.size > b.size; break;
        case Date: if (a.built != b.built) return a.built > b.built; break;
        case Time: if (a.seconds != b.seconds) return a.seconds > b.seconds; break;
        case UsersOf: if (a.users != b.users) return a.users > b.users; break;
        default: break;
        }
        return a.name < b.name;
    }

    // ---- doing something -------------------------------------------------------------
    void act(Terminal& term, const std::string& what) {
        std::vector<std::string> names;
        for (auto& r : rows_[view_])
            if (r.marked) names.push_back(view_ == All || !r.pkg ? r.name : what == "remove" || what == "why" ? "=" + r.pkg->cpv() : r.name + ":" + std::string(r.pkg->slot));
        if (names.empty())
            if (auto* r = at()) names.push_back(view_ == All || !r->pkg ? r->name : what == "remove" || what == "why" ? "=" + r->pkg->cpv() : r->name + ":" + std::string(r->pkg->slot));
        std::vector<std::string> c;
        if (what == "update") c.insert(c.end(), {"--ask", "--update", "--deep", "--newuse", "@world"});
        else if (what == "snapshots") c.push_back("snapshots");
        else {
            if (names.empty()) return;
            if (what == "remove") {
                if (view_ == All && at() && !at()->pkg) {
                    message_ = "That is not installed.";
                    return;
                }
                c.insert(c.end(), {"--ask", "--depclean"}); // not --unmerge: nothing that is needed goes
            } else if (what == "install") c.push_back("--ask");
            else c.push_back(what);
            c.insert(c.end(), names.begin(), names.end());
        }
        if (!run_rp(term, c, what != "why", message_)) return;
        if (what == "why" || what == "snapshots" || what == "try") return;
        Terminal::put("\033[H Reading ...");
        View v = view_;
        load();
        go(v);
    }

    // ---- drawing --------------------------------------------------------------------------
    std::vector<std::string> details(const Row& r, int width) {
        std::vector<std::string> out;
        auto say = [&](const std::string& s) { each_line(s, [&](sv l) { out.emplace_back(l); }); };
        auto head = [&](const std::string& s) { out.push_back(""), out.push_back("\033[1m" + fit(s, width) + "\033[0m"); };
        out.push_back("\033[1m" + fit(r.name + "-" + r.version, width) + "\033[0m");
        say(wrap(r.about, width, ""));
        if (!r.pkg) return out;
        const Pkg& p = *r.pkg;
        if (auto h = field(p, "HOMEPAGE"); !h.empty()) out.emplace_back(h.substr(0, h.find(' ')));
        out.push_back("");
        out.push_back("From " + field(p, "repository") + ", slot " + std::string(p.slot) + ", " + human(std::strtoull(field(p, "SIZE").c_str(), nullptr, 10)));
        if (r.seconds > 0) out.push_back("Built in about " + duration(r.seconds));
        if (view_ == Here && r.note != "not needed") {
            std::unordered_set<const Pkg*> gone{&p};
            auto left = needed(gone), now = needed({});
            uint64_t bytes = 0;
            int n = 0;
            for (auto& x : rows_[Here])
                if (x.pkg != &p && now.contains(x.pkg) && !left.contains(x.pkg)) bytes += x.size, ++n;
            if (r.note == "you" && n) say(wrap("Only it needs " + std::to_string(n) + " more packages, " + human(bytes), width, ""));
        }
        if (auto u = users_.find(&p); u != users_.end() && !u->second.empty()) {
            std::set<std::string> who;
            for (auto& e : u->second) who.insert(e.from->cpv());
            head("Needed by " + std::to_string(who.size()));
            size_t n = 0;
            for (auto& w : who) {
                if (++n > 8) {
                    out.push_back("  and " + std::to_string(who.size() - 8) + " more");
                    break;
                }
                out.push_back("  " + w);
            }
        }
        std::vector<std::string> on, off;
        for (auto& f : p.flags) (f.on ? on : off).emplace_back(f.name);
        if (!on.empty() || !off.empty()) {
            head("Flags");
            if (!on.empty()) each_line(trim(wrap(join(on), width, "  ")), [&](sv l) { out.push_back("  \033[32m" + std::string(trim(l)) + "\033[0m"); });
            if (!off.empty()) say(wrap("-" + join(off, " -"), width, "  "));
        }
        static std::string big_of; // looking at every file takes a moment, so remember the last one
        static std::vector<std::pair<uint64_t, std::string>> big;
        if (big_of != p.cpv()) {
            big_of = p.cpv(), big.clear();
            for (auto& [f, e] : read_contents(p.dir + "/CONTENTS")) {
                struct stat st;
                if (e.type == Entry::Obj && !lstat((cfg_->root + f).c_str(), &st)) big.emplace_back(st.st_size, f);
            }
            std::sort(big.rbegin(), big.rend());
        }
        if (!big.empty()) head("Largest of " + std::to_string(big.size()) + " files");
        for (size_t i = 0; i < big.size() && i < 6; ++i) out.push_back(fit(human(big[i].first), 9, true) + " " + big[i].second);
        return out;
    }
    void draw() {
        struct winsize w = {};
        if (ioctl(1, TIOCGWINSZ, &w) || !w.ws_col) w.ws_col = 80, w.ws_row = 24;
        int cols = std::max<int>(40, w.ws_col), high = std::max<int>(8, w.ws_row);
        page_ = high - 5;
        if (cur_ < top_) top_ = cur_;
        if (cur_ >= top_ + page_) top_ = cur_ - page_ + 1;
        top_ = std::clamp(top_, 0, std::max(0, int(shown_.size()) - page_));
        bool side = detail_ && cols >= 100;
        int left = side ? cols - std::min(54, cols * 2 / 5) - 3 : cols, right = cols - left - 3;
        std::string o = "\033[H";
        // The views, like tabs.
        std::string tabs;
        int used = 0;
        for (int v = 0; v < Views; ++v) {
            std::string t = " " + std::to_string(v + 1) + " " + view_names[v] + (ready_[v] ? " " + std::to_string(rows_[v].size()) : "") + " ";
            tabs += (v == view_ ? "\033[1;30;46m" : "\033[2m") + t + "\033[0m ", used += int(t.size()) + 1;
        }
        o += tabs + std::string(size_t(std::max(0, cols - used)), ' ') + "\033[K\r\n";
        // Columns that fit; the name takes what is left.
        int c_size = 9, c_bar = left >= 90 ? 10 : 0, c_date = left >= 78 && view_ == Here ? 11 : 0, c_time = left >= 100 ? 12 : 0, c_users = left >= 66 && view_ != All && view_ != Updates ? 7 : 0, c_note = 11;
        int c_version = view_ == Updates ? std::min(36, left / 3) : std::min(18, left / 5);
        int c_name = left - 2 - c_version - 1 - c_size - (c_bar ? c_bar + 1 : 0) - c_date - c_time - c_users - 1 - c_note;
        auto title = [&](const char* s, Sort k, int n, bool r) { return (sort_ == k ? "\033[1;4m" : "") + fit(s + std::string(sort_ == k ? back_ ? "^" : "v" : ""), n, r) + (sort_ == k ? "\033[0;2m" : ""); };
        o += "\033[2m  " + title("name", Name, c_name, false) + fit("version", c_version) + " " + title("size", Size, c_size, true) + (c_bar ? std::string(size_t(c_bar) + 1, ' ') : "") +
             (c_date ? " " + title("built", Date, c_date - 1, true) : "") + (c_time ? title("takes", Time, c_time, true) : "") + (c_users ? title("users", UsersOf, c_users, true) : "") + " " + fit("why", c_note) +
             "\033[0m" + (side ? " \033[2m│\033[0m " + std::string(size_t(right), ' ') : "") + "\033[K\r\n";
        uint64_t most = 1;
        for (size_t i : shown_) most = std::max(most, rows_[view_][i].size);
        auto info = side && at() ? details(*at(), right) : std::vector<std::string>{};
        if (help_) info = {"\033[1mKeys\033[0m", "", "Tab, 1-4    the views", "up, down    also j and k, PgUp, PgDn, g, G", "/           only what has these words", "Esc         everything again", "s, r        order: next column, reversed",
                           "Enter       the side with the details", "", "Space       mark", "x           remove; what is needed stays", "i           install, or build again", "t           try without installing", "w           why is it here",
                           "u           update everything", "S           snapshots of the system", "", "q           end"};
        for (int k = 0; k < page_; ++k) {
            size_t i = size_t(top_ + k);
            std::string l;
            if (i < shown_.size()) {
                auto& r = rows_[view_][shown_[i]];
                bool here = int(i) == cur_;
                std::string on = here ? "\033[7m" : "", colour = r.note == "not needed" || r.note == "masked" ? "\033[33m" : r.note == "you" || r.note == "installed" ? "\033[36m" : r.note == "update" || r.note == "new" ? "\033[32m" : "\033[2m";
                std::string bar;
                if (c_bar) {
                    static const char* const eighths[] = {"", "▏", "▎", "▍", "▌", "▋", "▊", "▉"};
                    int e = r.size ? std::max(1, int(std::lround(double(r.size) / double(most) * c_bar * 8))) : 0;
                    for (int x = 0; x < e / 8; ++x) bar += "█";
                    bar += eighths[e % 8];
                    bar = " \033[34m" + fit(bar, c_bar) + "\033[0m" + on;
                }
                l = on + (r.marked ? "\033[1;31m*\033[0m" + on + " " : "  ") + fit(r.name, c_name - 1) + " " + fit(r.version, c_version) + " " + fit(r.size ? human(r.size) : "", c_size, true) + bar +
                    (c_date ? " " + fit(day(r.built), c_date - 1, true) : "") + (c_time ? fit(r.seconds > 0 ? duration(r.seconds) : "", c_time, true) : "") +
                    (c_users ? fit(r.users ? std::to_string(r.users) : "", c_users, true) : "") + " " + colour + fit(r.note, c_note) + "\033[0m";
            } else {
                l = std::string(size_t(left), ' ');
            }
            bool over = help_ && !side; // no room beside the list
            if (over && k < int(info.size())) l = " " + (info[size_t(k)].starts_with("\033") ? info[size_t(k)] : fit(info[size_t(k)], left - 1));
            if (side) {
                std::string d = k < int(info.size()) ? info[size_t(k)] : "";
                l += " \033[2m│\033[0m " + (d.find('\033') != std::string::npos ? d : fit(d, right));
            }
            o += l + "\033[0m\033[K\r\n";
        }
        // Sums.
        uint64_t sum = 0, marked = 0, extra = 0;
        int n = 0, also = 0;
        std::unordered_set<const Pkg*> out;
        double secs = 0;
        for (size_t i : shown_) sum += rows_[view_][i].size, secs += rows_[view_][i].seconds;
        for (auto& r : rows_[view_])
            if (r.marked) marked += r.size, ++n, out.insert(r.pkg);
        if (n && view_ == Here) {
            auto left_ = needed(out), now = needed({});
            for (auto& r : rows_[Here])
                if (!out.contains(r.pkg) && now.contains(r.pkg) && !left_.contains(r.pkg)) extra += r.size, ++also;
        }
        std::string t = " " + std::to_string(shown_.size()) + " packages, " + human(sum) + (view_ == Updates && secs > 0 ? ", about " + duration(secs) + " to build" : "");
        if (n) t += "   marked: " + std::to_string(n) + ", " + human(marked) + (also ? ", and " + std::to_string(also) + " that only they need, " + human(extra) : "");
        if (!message_.empty()) t = " " + message_;
        o += "\033[7m" + fit(t, cols) + "\033[0m\r\n";
        if (typing_ || !filter_.empty()) o += fit(" /" + filter_ + (typing_ ? "_" : "   (Esc: everything)"), cols);
        else o += "\033[2m" + fit(std::string(" ?:keys  q:end  /search  s:order (") + sort_names[sort_] + ")  space:mark  x:remove  i:install  t:try  w:why  u:update", cols) + "\033[0m";
        o += "\r\n\033[J";
        o.erase(o.rfind("\r\n"), 2); // the last line must not scroll
        Terminal::put(o);
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        bool help = std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h";
        std::fputs("ASSAY, A Size Survey of All Your packages: the installed packages to look through, by size, date or need. ? shows the keys.\nIt has no options.\n", help ? stdout : stderr);
        return help ? 0 : 2;
    }
    if (!isatty(0) || !isatty(1)) return std::fputs("assay needs a terminal\n", stderr), 2;
    prepare_signals();
    try {
        return Browser().run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "assay: %s\n", e.what());
        return 2;
    }
}
