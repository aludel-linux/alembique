// How long builds take and how much room they need, from the ones before; and waiting while the computer is wanted elsewhere.
#include "extras.hpp"

#include "version.hpp"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <dirent.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace rp {
namespace {
// "cat/pn-1.2" -> "cat/pn"
std::string name_of(sv cpv) {
    for (size_t i = cpv.size(); i-- > 0;)
        if (cpv[i] == '-' && i + 1 < cpv.size() && valid_version(cpv.substr(i + 1))) {
            sv rest = cpv.substr(0, i);
            // "-r1" alone is a revision, the version is still in front of it
            if (size_t d = rest.rfind('-'); cpv[i + 1] == 'r' && d != sv::npos) continue;
            return std::string(rest);
        }
    return std::string(cpv);
}
std::string log_file(const Config& c) { return c.conf("/var/lib/alembique/builds"); }
} // namespace

BuildTimes::BuildTimes(const Config& c) {
    // What this program wrote down itself knows more than emerge.log.
    std::set<std::pair<std::string, int64_t>> own;
    if (auto t = read_file(log_file(c))) each_line(*t, [&](sv l) {
        auto w = words(l);
        if (w.size() < 5) return;
        auto num = [&](size_t i) { return std::strtod(std::string(w[i]).c_str(), nullptr); };
        runs_[name_of(w[1])].push_back({num(2), uint64_t(num(3)) * 1024, uint64_t(num(4)) * 1024, 1});
        own.emplace(w[1], int64_t(num(0)) / 60);
    });
    StrMap<std::vector<Guess>> before;
    if (auto t = read_file(c.conf("/var/log/emerge.log"))) {
        StrMap<int64_t> open; // "(1 of 5) cat/pn-1" -> when building began
        each_line(*t, [&](sv l) {
            size_t c1 = l.find(':');
            if (c1 == sv::npos) return;
            int64_t when = std::strtoll(std::string(l.substr(0, c1)).c_str(), nullptr, 10);
            l = trim(l.substr(c1 + 1));
            if (l.starts_with("Started emerge")) open.clear();
            else if (l.starts_with("=== (")) {
                size_t e = l.find(')'), b = l.find("Compiling/Merging (");
                if (e == sv::npos || b == sv::npos) return;
                sv cpv = l.substr(b + 19);
                cpv = cpv.substr(0, cpv.find("::"));
                open[std::string(l.substr(4, e - 3)) + " " + std::string(cpv)] = when;
            } else if (l.starts_with("::: completed emerge (")) {
                sv rest = l.substr(21);
                rest = rest.substr(0, rest.rfind(" to "));
                auto it = open.find(rest);
                if (it == open.end()) return;
                std::string cpv(rest.substr(rest.rfind(' ') + 1));
                bool known = false;
                for (int d = -1; d <= 1; ++d) known = known || own.contains({cpv, when / 60 + d});
                if (!known) before[name_of(cpv)].push_back({double(when - it->second), 0, 0, 1});
                open.erase(it);
            }
        });
    }
    for (auto& [n, v] : before) {
        auto& to = runs_[n];
        to.insert(to.begin(), v.begin(), v.end());
    }
}
BuildTimes::Guess BuildTimes::of(sv cp) const {
    auto it = runs_.find(cp);
    if (it == runs_.end() || it->second.empty()) return {};
    auto& v = it->second;
    Guess g;
    g.runs = int(v.size());
    std::vector<double> last;
    for (size_t i = v.size(); i-- > 0 && last.size() < 5;) last.push_back(v[i].seconds);
    std::sort(last.begin(), last.end());
    g.seconds = last.size() % 2 ? last[last.size() / 2] : (last[last.size() / 2 - 1] + last[last.size() / 2]) / 2;
    for (size_t i = v.size(); i-- > 0 && (!g.disk || !g.installed);) {
        if (!g.disk) g.disk = v[i].disk;
        if (!g.installed) g.installed = v[i].installed;
    }
    return g;
}
void BuildTimes::record(const Config& c, const std::string& cpv, double seconds, uint64_t disk, uint64_t installed) {
    try {
        make_dirs(dir_name(log_file(c)));
        char b[64];
        std::snprintf(b, sizeof b, " %.1f %llu %llu\n", seconds, static_cast<unsigned long long>(disk / 1024), static_cast<unsigned long long>(installed / 1024));
        append_file(log_file(c), std::to_string(std::time(nullptr)) + " " + cpv + b);
    } catch (const std::exception&) {} // a build does not fail for the statistics
}
Turns::Turns(const Config& c, const std::vector<Merge>& plan, const BuildTimes& times, int jobs_, bool apart) : jobs(jobs_) {
    auto cc = words(c.get("CC"));
    const bool clang = !cc.empty() && cc[0].substr(cc[0].rfind('/') + 1).find("clang") != sv::npos;
    for (auto& m : plan) {
        const sv cp = m.pkg->cp;
        const bool tool = cp == "sys-devel/gcc" || cp == "sys-libs/glibc" || cp == "sys-libs/musl" || cp == "sys-kernel/linux-headers" || (clang && cp == "llvm-core/clang");
        // Another slot leaves the one in use alone, and so does what goes into another system.
        basic.push_back(tool && m.old && (m.host || !apart));
        source.push_back(m.pkg->binary.empty());
        auto g = source.back() ? times.of(cp) : BuildTimes::Guess{5, 0, 0, 1};
        seconds.push_back(g.runs ? g.seconds : -1);
    }
    *this = Turns(plan, std::move(basic), std::move(source), std::move(seconds), jobs);
}
Turns::Turns(const std::vector<Merge>& plan, std::vector<char> basic_, std::vector<char> source_, std::vector<double> seconds_, int jobs_)
    : basic(std::move(basic_)), source(std::move(source_)), first(basic), seconds(std::move(seconds_)), jobs(std::max(1, jobs_)) {
    std::vector<size_t> todo;
    for (size_t i = 0; i < plan.size(); ++i)
        if (first[i]) todo.push_back(i);
    while (!todo.empty()) {
        size_t i = todo.back();
        todo.pop_back();
        for (int d : plan[i].needs)
            if (!first[size_t(d)]) first[size_t(d)] = 1, todo.push_back(size_t(d));
    }
}
size_t Turns::pick(const std::vector<char>& ready, const std::vector<char>& running, const std::vector<double>& left, bool* kept) const {
    const size_t n = basic.size();
    bool held = false;
    double room = 0; // until everything that is compiled now will be done
    for (size_t i = 0; i < n; ++i)
        if (running[i]) held = held || basic[i], room = std::max(room, left[i]);
    size_t other = n;
    for (size_t i = 0; i < n; ++i) {
        if (!ready[i]) continue;
        if (held && (basic[i] || (source[i] && (seconds[i] < 0 || seconds[i] >= room)))) {
            if (kept) *kept = true;
            continue;
        }
        if (jobs == 1 || first[i]) return i; // one at a time: in the order of the plan
        if (other == n) other = i;
    }
    return other;
}
double BuildTimes::together(const std::vector<Merge>& plan, const std::vector<double>& seconds, const Turns& turns) {
    const size_t n = plan.size();
    enum { Waiting, Building, Built, Done };
    std::vector<int> state(n, Waiting);
    std::vector<double> end(n, 0), left(n, 0);
    double now = 0;
    for (size_t done = 0; done < n;) {
        for (;;) {
            std::vector<char> ready(n, 0), running(n, 0);
            int building = 0;
            for (size_t i = 0; i < n; ++i) {
                ready[i] = state[i] == Waiting && std::all_of(plan[i].needs.begin(), plan[i].needs.end(), [&](int d) { return state[size_t(d)] == Done; });
                running[i] = state[i] == Building || state[i] == Built;
                building += state[i] == Building;
                left[i] = state[i] == Building ? end[i] - now : 0;
            }
            size_t i = building < turns.jobs ? turns.pick(ready, running, left) : n;
            if (i == n) break;
            state[i] = Building, end[i] = now + seconds[i];
        }
        double next = INFINITY;
        for (size_t i = 0; i < n; ++i)
            if (state[i] == Building) next = std::min(next, end[i]);
        if (next == INFINITY) break; // a circle; cannot be told
        now = next;
        for (size_t i = 0; i < n; ++i)
            if (state[i] == Building && end[i] <= now) {
                if (turns.basic[i]) state[i] = Built;
                else state[i] = Done, ++done;
            }
        if (std::none_of(state.begin(), state.end(), [](int s) { return s == Building; }))
            for (auto& s : state)
                if (s == Built) s = Done, ++done;
    }
    return now;
}
std::vector<std::string> BuildTimes::summary(const std::vector<Merge>& plan, const Turns& turns, const std::string& build_dir, const std::string& root) const {
    std::vector<std::string> r;
    std::vector<double> secs;
    std::vector<uint64_t> disk;
    size_t unknown = 0;
    int64_t grows = 0;
    std::vector<std::string> names;
    for (auto& m : plan) {
        auto g = m.pkg->binary.empty() ? of(m.pkg->cp) : Guess{5, 0, 0, 1};
        if (!g.runs) ++unknown, names.push_back(std::string(m.pkg->cp));
        secs.push_back(g.seconds);
        disk.push_back(g.disk);
        if (g.installed) {
            auto was = m.old ? std::strtoull(read_file(m.old->dir + "/SIZE").value_or("0").c_str(), nullptr, 10) : 0;
            grows += int64_t(g.installed) - int64_t(was);
        }
    }
    if (plan.empty()) return r;
    std::string t = "Time: ";
    if (unknown == plan.size()) t += "not known, none of these was built here before";
    else {
        t += "about " + duration(together(plan, secs, turns));
        if (unknown) t += ", without " + (unknown > 3 ? std::to_string(unknown) + " packages that were never built here" : join(names, ", ") + " (never built here)");
    }
    r.push_back(t);
    std::sort(disk.rbegin(), disk.rend());
    uint64_t most = 0;
    for (size_t i = 0; i < disk.size() && i < size_t(turns.jobs); ++i) most += disk[i];
    auto room = [](std::string p) -> uint64_t {
        struct statvfs s;
        while (statvfs(p.c_str(), &s)) {
            if (p.size() < 2) return 0;
            p = dir_name(p);
            if (p.empty()) p = "/";
        }
        return uint64_t(s.f_bavail) * s.f_frsize;
    };
    if (most) r.push_back("Building needs up to " + human(most) + " in " + build_dir + ", " + human(room(build_dir)) + " is free");
    if (most && room(build_dir) < most + most / 10) r.push_back("! That is too little room for building.");
    if (std::abs(double(grows)) >= 1024 * 1024) r.push_back(std::string("The system will be ") + human(uint64_t(std::abs(double(grows)))) + (grows > 0 ? " larger" : " smaller"));
    if (grows > 0 && room(root) < uint64_t(grows) + (64u << 20)) r.push_back("! There is too little room in " + root + ".");
    return r;
}
uint64_t disk_usage(const std::string& dir) {
    uint64_t n = 0;
    try {
        walk_tree(dir, [&](const std::string&, const struct stat& st) { n += uint64_t(st.st_blocks) * 512; });
    } catch (const std::exception&) {} // it changes while a build goes on
    return n;
}

// ---- waiting --------------------------------------------------------------------------------
namespace {
std::mutex watched_lock;
std::set<pid_t> watched;

struct Proc {
    pid_t pid, parent;
    uint64_t ticks; // with those of children that ended
};
std::vector<Proc> processes() {
    std::vector<Proc> r;
    DIR* d = opendir("/proc");
    if (!d) return r;
    while (dirent* e = readdir(d)) {
        if (!std::isdigit(static_cast<unsigned char>(e->d_name[0]))) continue;
        auto t = read_file("/proc/" + std::string(e->d_name) + "/stat");
        if (!t) continue;
        size_t p = t->rfind(')');
        if (p == std::string::npos) continue;
        auto w = words(sv(*t).substr(p + 1));
        if (w.size() < 15) continue;
        auto num = [&](size_t i) { return std::strtoull(std::string(w[i]).c_str(), nullptr, 10); };
        r.push_back({pid_t(std::atoi(e->d_name)), pid_t(num(1)), num(11) + num(12) + num(13) + num(14)});
    }
    closedir(d);
    return r;
}
// The given processes and everything below them, parents first.
std::vector<Proc> family(const std::vector<Proc>& all, const std::set<pid_t>& tops) {
    std::map<pid_t, std::vector<const Proc*>> kids;
    std::vector<Proc> r;
    for (auto& p : all) {
        kids[p.parent].push_back(&p);
        if (tops.contains(p.pid)) r.push_back(p);
    }
    std::set<pid_t> seen(tops);
    for (size_t i = 0; i < r.size(); ++i)
        for (auto* k : kids[r[i].pid])
            if (seen.insert(k->pid).second) r.push_back(*k);
    return r;
}
} // namespace

static std::atomic<double> all_waiting{0};
double Pace::waited() { return all_waiting; }
void Pace::watch(pid_t p) {
    std::lock_guard g(watched_lock);
    watched.insert(p);
}
void Pace::forget(pid_t p) {
    std::lock_guard g(watched_lock);
    watched.erase(p);
}
Pace::Rules Pace::parse(sv text) {
    Rules r;
    std::string t(text);
    std::replace(t.begin(), t.end(), ',', ' ');
    each_word(t, [&](sv w) {
        std::string v(w.find('=') == sv::npos ? "" : w.substr(w.find('=') + 1));
        if (w == "y" || w == "yes") r.battery = true, r.busy = 40;
        else if (w == "battery") r.battery = true;
        else if (w == "busy") r.busy = 40;
        else if (w.starts_with("busy=") && std::atoi(v.c_str()) > 0) r.busy = std::min(99, std::atoi(v.c_str()));
        else if (w != "n" && w != "no") fail("--pause: \"battery\", \"busy\" or \"busy=PERCENT\", not \"" + std::string(w) + "\"");
    });
    return r;
}
bool Pace::on_battery(const std::string& sys) {
    bool mains = false, online = false, draining = false;
    for (auto& n : list_dir(sys)) {
        auto get = [&](const char* f) { return std::string(trim(read_file(sys + "/" + n + "/" + f).value_or(""))); };
        std::string type = get("type");
        if (type == "Battery") draining = draining || (get("scope") != "Device" && get("status") == "Discharging"); // a mouse has one, too
        else if (type == "Mains" || type.starts_with("USB")) mains = true, online = online || get("online") == "1";
    }
    return draining && !(mains && online);
}
int Pace::others() {
    const char* other = getenv("ALM_PROC_STAT"); // for tests
    auto t = read_file(other ? other : "/proc/stat");
    if (!t) return 0;
    auto w = words(sv(*t).substr(0, t->find('\n')));
    auto num = [&](size_t i) { return i < w.size() ? std::strtoull(std::string(w[i]).c_str(), nullptr, 10) : 0; };
    uint64_t busy = num(1) + num(2) + num(3) + num(6) + num(7), mine = 0;
    for (auto& p : family(processes(), {getpid()})) mine += p.ticks;
    auto now = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(now - then_).count();
    bool first = !busy_;
    double all = double(busy - busy_), ours = mine > mine_ ? double(mine - mine_) : 0;
    busy_ = busy, mine_ = mine, then_ = now;
    if (first || secs <= 0) return 0;
    double part = std::max(0.0, all - ours) / double(sysconf(_SC_CLK_TCK)) / secs / std::max(1u, std::thread::hardware_concurrency());
    return int(part * 100);
}
void Pace::signal_all(int sig) {
    std::set<pid_t> tops;
    {
        std::lock_guard g(watched_lock);
        tops = watched;
    }
    if (tops.empty()) return;
    // A process that is not stopped yet may start others, so look again until there is nothing new.
    std::set<pid_t> done;
    for (int i = 0; i < 10; ++i) {
        bool any = false;
        for (auto& p : family(processes(), tops))
            if (done.insert(p.pid).second) kill(p.pid, sig), any = true;
        if (!any || sig != SIGSTOP) break;
    }
}
Pace::Pace(Rules r, std::function<void(const std::string&)> say) : rules_(r), say_(std::move(say)) {
    if (rules_) thread_ = std::jthread([this](std::stop_token t) { loop(t); });
}
Pace::~Pace() {
    if (!thread_.joinable()) return;
    thread_.request_stop();
    thread_.join();
}
void Pace::loop(std::stop_token t) {
    using clock = std::chrono::steady_clock;
    auto secs = [](auto x) { return std::chrono::duration<double>(clock::now() - x).count(); };
    auto since = clock::now(), hot = clock::now(), calm = clock::now(), look = clock::now() - std::chrono::seconds(10);
    double after = 20, rest = 45; // how long others have to be busy, or quiet, before it counts
    if (const char* e = getenv("ALM_PAUSE_AFTER")) after = rest = std::atof(e); // for tests
    int load = 0;
    while (!t.stop_requested() && !interrupted()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (secs(look) < std::min(4.0, std::max(0.5, after / 2))) {
            if (paused_) signal_all(SIGSTOP); // a phase that began just now
            continue;
        }
        look = clock::now();
        bool battery = rules_.battery && on_battery();
        if (rules_.busy) load = others();
        if (!rules_.busy || load <= rules_.busy) hot = clock::now();
        if (rules_.busy && load > rules_.busy / 2) calm = clock::now();
        bool stop = battery || (rules_.busy && secs(hot) >= after);
        if (!paused_ && stop) {
            paused_ = true, since = clock::now();
            signal_all(SIGSTOP);
            say_(battery ? ">>> Waiting: the computer runs on its battery" : ">>> Waiting: others need the processor (" + std::to_string(load) + "%)");
            calm = clock::now();
        } else if (paused_ && !battery && (!rules_.busy || secs(calm) >= rest)) {
            paused_ = false, all_waiting += secs(since);
            signal_all(SIGCONT);
            say_(">>> Going on");
            hot = clock::now();
        }
    }
    if (paused_) paused_ = false, signal_all(SIGCONT); // also when it is all to end: a stopped process would not notice
}
} // namespace rp
