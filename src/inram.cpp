// Building in memory: a tmpfs of its own on the build directory of one package, where the paths stay the same and the memory is free
// again as soon as the package is done. What is too big, or fails for want of room, is built on the disk.
#include "extras.hpp"

#include <algorithm>
#include <map>
#include <mutex>
#include <sched.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>
#include <utility>

namespace rp {
namespace {
constexpr uint64_t MiB = 1 << 20, GiB = 1 << 30;
constexpr long tmpfs_magic = 0x01021994;
std::mutex promises_lock;
std::map<std::string, uint64_t> promises; // directory -> what its build is expected to need

uint64_t number(sv s) { return std::strtoull(std::string(s).c_str(), nullptr, 10); }
bool is_tmpfs(const std::string& p) {
    struct statfs s;
    return !statfs(p.c_str(), &s) && s.f_type == tmpfs_magic;
}
bool mounted(const std::string& dir) {
    struct stat a, b;
    return !lstat(dir.c_str(), &a) && !stat(dir_name(dir).c_str(), &b) && S_ISDIR(a.st_mode) && a.st_dev != b.st_dev && is_tmpfs(dir);
}
} // namespace

Memory Memory::now() {
    Memory m;
    each_line(read_file("/proc/meminfo").value_or(""), [&](sv l) {
        auto w = words(l);
        if (w.size() < 2) return;
        if (w[0] == "MemTotal:") m.total = number(w[1]) * 1024;
        if (w[0] == "MemAvailable:") m.available = number(w[1]) * 1024;
    });
    // A container may have less than the computer.
    std::string group;
    each_line(read_file("/proc/self/cgroup").value_or(""), [&](sv l) {
        if (l.starts_with("0::")) group = l.substr(3);
    });
    for (std::string at = group;; at = dir_name(at)) {
        const std::string d = "/sys/fs/cgroup" + (at == "/" ? "" : at);
        if (auto most = number(trim(read_file(d + "/memory.max").value_or("")))) { // "max" is 0 here
            uint64_t used = number(trim(read_file(d + "/memory.current").value_or(""))), cache = 0;
            each_line(read_file(d + "/memory.stat").value_or(""), [&](sv l) {
                if (l.starts_with("inactive_file ")) cache = number(l.substr(14));
            });
            used -= std::min(used, cache);
            m.total = std::min(m.total, most), m.available = std::min(m.available, most - std::min(most, used));
        }
        if (at.size() < 2) break;
    }
    return m;
}

InRam::Wish InRam::parse(sv text) {
    std::string t = squeeze(text);
    std::erase(t, ' ');
    for (char& c : t) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (t.empty() || t == "yes" || t == "y" || t == "auto") return {true, 0};
    if (t == "no" || t == "n" || t == "0") return {false, 0};
    size_t n = t.find_first_not_of("0123456789");
    uint64_t v = std::strtoull(t.c_str(), nullptr, 10);
    std::string unit = n == std::string::npos ? "" : t.substr(n);
    if (v && (unit == "g" || unit == "gb" || unit == "gib")) return {true, v * GiB};
    if (v && (unit == "m" || unit == "mb" || unit == "mib")) return {true, v * MiB};
    fail("ALM_TMPFS=\"" + t + "\" is none of: yes, no, a size like 8G");
}

uint64_t InRam::expected(uint64_t measured, uint64_t downloads, bool unclear) {
    if (measured) return measured;
    if (unclear) return 0;
    uint64_t n = 64 * MiB + downloads * 20; // unpacked, compiled and installed once
    return n > GiB ? 0 : n;
}

uint64_t InRam::size(const Memory& m, uint64_t most, uint64_t need, bool measured, uint64_t promised) {
    const uint64_t budget = most ? most : m.total / 2;
    if (!need || promised + need > budget) return 0;
    if (m.available < need + promised + m.total / 4) return 0; // the compilers want some, and so does whoever sits at the computer
    return std::min(measured ? need + need / 2 + 512 * MiB : need * 4 + GiB, budget - promised);
}

bool InRam::enter(const Config& c, const std::string& dir, uint64_t need, bool measured) {
    auto wish = parse(c.get("ALM_TMPFS"));
    if (!wish.on || geteuid() || !need) return false;
    if (is_tmpfs(dir_name(dir))) return false; // the user has seen to it already
    std::lock_guard g(promises_lock);
    uint64_t sum = 0;
    for (auto& [d, n] : promises) sum += n;
    uint64_t most = size(Memory::now(), wish.most, need, measured, sum);
    if (!most) return false;
    make_dirs(dir);
    if (mount("alm", dir.c_str(), "tmpfs", 0, ("mode=0755,size=" + std::to_string(most)).c_str())) return false; // not allowed here, then not
    promises[dir] = need;
    return true;
}

void InRam::leave(const std::string& dir) {
    for (int i = 0; i < 9 && mounted(dir); ++i) // also what a run left behind that was killed
        if (umount2(dir.c_str(), MNT_DETACH)) break;
    std::lock_guard g(promises_lock);
    promises.erase(dir);
}

bool InRam::full(const std::string& dir, const std::string& log) {
    struct statfs s;
    if (!statfs(dir.c_str(), &s) && uint64_t(s.f_bavail) * uint64_t(s.f_bsize) < 8 * MiB) return true;
    return read_file(log).value_or("").find("No space left on device") != std::string::npos;
}

void InRam::to_disk(const std::string& dir, bool all) {
    const std::string to = dir_name(dir) + "/." + base_name(dir) + ".kept";
    remove_tree(to), make_dirs(to, 0755);
    if (run({"cp", "-a", all ? dir + "/." : dir + "/temp", to + "/"})) {
        remove_tree(to);
        fail("what is in " + dir + " cannot be moved to the disk; it stays in memory until the next build or start");
    }
    leave(dir);
    remove_tree(dir);
    if (rename(to.c_str(), dir.c_str())) fail_errno("cannot keep " + dir);
}

void take_it_easy(const Config& c) {
    static bool once = false; // nice adds up
    if (std::exchange(once, true)) return;
    if (auto n = c.get("PORTAGE_NICENESS"); !n.empty()) {
        errno = 0;
        if (nice(std::atoi(n.c_str())) == -1 && errno) std::fprintf(stderr, " * PORTAGE_NICENESS=\"%s\" could not be set\n", n.c_str());
    }
    if (auto p = squeeze(c.get("PORTAGE_SCHEDULING_POLICY")); !p.empty()) {
        static const std::map<std::string, int> known{{"other", SCHED_OTHER}, {"batch", SCHED_BATCH}, {"idle", SCHED_IDLE}, {"fifo", SCHED_FIFO}, {"round-robin", SCHED_RR}};
        auto k = known.find(p);
        sched_param sp{};
        if (k != known.end()) sp.sched_priority = std::max(sched_get_priority_min(k->second), std::atoi(c.get("PORTAGE_SCHEDULING_PRIORITY", "0").c_str()));
        if (k == known.end() || sched_setscheduler(0, k->second, &sp)) std::fprintf(stderr, " * PORTAGE_SCHEDULING_POLICY=\"%s\" could not be set\n", p.c_str());
    }
    if (auto cmd = c.get("PORTAGE_IONICE_COMMAND"); !cmd.empty()) {
        std::vector<std::string> v;
        for (sv word : words(cmd)) {
            std::string w(word);
            for (sv pid : {sv("${PID}"), sv("\\$PID"), sv("$PID")})
                if (size_t i = w.find(pid); i != std::string::npos) w.replace(i, pid.size(), std::to_string(getpid()));
            v.push_back(w);
        }
        Spawn s;
        s.argv = v;
        if (run(s)) std::fprintf(stderr, " * PORTAGE_IONICE_COMMAND failed: %s\n", join(v).c_str());
    }
}
} // namespace rp
