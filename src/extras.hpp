#pragma once
// What Portage does not do: explaining, warning before something breaks, going back, trying out, sharing builds.
#include "binpkg.hpp"
#include "resolver.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <thread>

namespace rp {
bool colours(int fd); // a terminal, and NO_COLOR is not set
std::string human(uint64_t bytes);
std::string duration(double seconds);

// ---- recipe.cpp: what changed in a recipe since it was built here ------------------
using Texts = std::map<std::string, std::string>; // name below the package directory -> content
Texts recipe_of(const std::string& ebuild);
std::string recipe_dir(const Config& c, const Pkg& p);
void keep_recipe(const Config& c, const Pkg& p, const std::string& ebuild);
std::string line_diff(sv old_text, sv new_text, int context = 2); // unified, without the header; empty: the same
// What a reader should look at first: other addresses, commands that download, changed install scripts.
std::vector<std::string> suspicious(const Texts& before, const Texts& now);
// The whole report for a merge, empty when nothing changed or there is nothing to compare with.
std::string recipe_changes(const Config& c, const Pkg& now, const Pkg* old, bool colour);

// ---- why.cpp -------------------------------------------------------------------------
struct Edge { // `from` needs something, for building or running
    Pkg* from;
    int cls;
    const Atom* atom;
};
// Who asks for each installed package.
using Users = std::unordered_map<const Pkg*, std::vector<Edge>>;
Users users_of(const Config& c, const Installed& inst);
int explain(const Config& c, Tree& tree, const Installed& inst, const std::vector<Atom>& what, const std::vector<Atom>& wanted, const std::vector<Atom>& system);

// ---- abi.cpp: symbols between libraries and what uses them ---------------------------
struct Symbols {
    std::string soname, category;
    std::vector<std::string> needed;
    std::set<std::string> defined;               // "name" and "name@VERSION"
    std::map<std::string, std::string> wanted;   // "name@VERSION" or "name" -> the library that is meant, when known; weak ones are left out
    std::set<std::string> versions;              // what the library offers
};
std::optional<Symbols> read_symbols(const std::string& path);
struct Breakage {
    std::string package, file; // who suffers; package empty: the one about to be installed
    std::string library;
    std::vector<std::string> symbols;
};
// What would stop working when this image replaces `old`.
std::vector<Breakage> check_abi(const Config& c, const Installed& inst, const std::string& image, const Pkg* old);
std::string describe(const std::vector<Breakage>& v);

// ---- pace.cpp: how long it takes, and when to wait -------------------------------------
// Which package is built next, when several are built at the same time.
//
// The compiler and the C library are used by every build, and hardly any ebuild says so. When they are replaced while
// something else is being compiled, their headers are newer than what is compiled already, and make and ninja start
// over. So they are installed only when nothing is compiled, and what is built beside them is what will be finished by
// then anyway.
struct Turns {
    std::vector<char> basic;     // everything is built with it, and it replaces the one in use
    std::vector<char> source;    // compiled here, not a binary package
    std::vector<char> first;     // basic, or needed by one that is
    std::vector<double> seconds; // how long it will take; below 0: nobody knows
    int jobs = 1;

    Turns(const Config& c, const std::vector<Merge>& plan, const class BuildTimes& times, int jobs, bool apart);
    Turns(const std::vector<Merge>& plan, std::vector<char> basic, std::vector<char> source, std::vector<double> seconds, int jobs);
    // ready: may start; running: started and not finished; left: seconds until it is built. basic.size(): nothing now.
    // `kept` is set when something is ready and only waits for one of the basic ones.
    size_t pick(const std::vector<char>& ready, const std::vector<char>& running, const std::vector<double>& left, bool* kept = nullptr) const;
};
class BuildTimes {
public:
    struct Guess {
        double seconds = 0;
        uint64_t disk = 0, installed = 0; // bytes; 0: not known
        int runs = 0;
    };
    explicit BuildTimes(const Config& c);
    Guess of(sv cp) const;
    static void record(const Config& c, const std::string& cpv, double seconds, uint64_t disk, uint64_t installed);
    // With so many jobs and nothing starting before what it needs is there.
    static double together(const std::vector<Merge>& plan, const std::vector<double>& seconds, const Turns& turns);
    std::vector<std::string> summary(const std::vector<Merge>& plan, const Turns& turns, const std::string& build_dir, const std::string& root) const;

private:
    StrMap<std::vector<Guess>> runs_;
};
uint64_t disk_usage(const std::string& dir);

struct Memory {
    uint64_t total = 0, available = 0; // bytes; of the container, when that has less
    static Memory now();
};
// A build directory in memory (ALM_TMPFS in make.conf: yes, no or how much all of them may take, like 8G).
struct InRam {
    struct Wish {
        bool on = true;
        uint64_t most = 0; // 0: half of the memory
    };
    static Wish parse(sv text);
    // What a build will need: what it took the last time, else a guess from its downloads. 0: too much or not to be told.
    static uint64_t expected(uint64_t measured, uint64_t downloads, bool unclear);
    // How big the tmpfs may become; 0: build on the disk. `promised`: what the others that run now will need.
    static uint64_t size(const Memory& m, uint64_t most, uint64_t need, bool measured, uint64_t promised);
    static bool enter(const Config& c, const std::string& dir, uint64_t need, bool measured); // false: on the disk
    static void leave(const std::string& dir);
    static bool full(const std::string& dir, const std::string& log); // whether a failure was for want of room
    static void to_disk(const std::string& dir, bool all); // keeps a failed build, or only its logs
};
void take_it_easy(const Config& c); // PORTAGE_NICENESS and the like, for this program and all it starts

class Pace {
public:
    struct Rules {
        bool battery = false;
        int busy = 0; // percent of the processor used by others; 0: does not matter
        explicit operator bool() const { return battery || busy; }
    };
    static Rules parse(sv text); // "battery busy=40"
    static double waited(); // seconds, all in all
    static bool on_battery(const std::string& sys = "/sys/class/power_supply");
    Pace(Rules r, std::function<void(const std::string&)> say);
    ~Pace();
    bool paused() const { return paused_; }
    // Only builds are stopped, no downloads: the process of a phase and everything below it.
    static void watch(pid_t p);
    static void forget(pid_t p);

private:
    void loop(std::stop_token t);
    void signal_all(int sig);
    int others(); // percent, since the last call
    Rules rules_;
    std::function<void(const std::string&)> say_;
    std::atomic<bool> paused_{false};
    uint64_t busy_ = 0, mine_ = 0;
    std::chrono::steady_clock::time_point then_;
    std::jthread thread_;
};

// ---- rollback.cpp: snapshots of the system on btrfs and ZFS -----------------------------
struct Mount {
    std::string dev, root, at, type, source, options;
};
std::vector<Mount> read_mounts(sv mountinfo);
// The mounts that hold the system, the root first; empty when they cannot be snapshots together, and why.
std::vector<Mount> system_parts(const std::vector<Mount>& all, std::string& why);
// The subvolumes in an fstab exchanged.
std::string edit_fstab(sv text, const std::map<std::string, std::string>& subvolumes);
struct Snapshot {
    std::string id, why;
    int64_t time = 0;
    bool automatic = false;
    std::map<std::string, std::string> parts; // btrfs: name in the snapshot -> subvolume; zfs: dataset -> ""
    std::vector<std::string> kernels; // versions it has modules for
    std::map<std::string, std::string> data;  // home directories and the like, which do not go back with the system: where it was -> the name as above
    std::string place; // btrfs: the directory that all of them are in, from the top of the file system
};
// btrfs: where they are kept: in the subvolume that is mounted at /.snapshots (@snapshots, usually), or else at the top.
std::string snapshot_store(const std::vector<Mount>& all, const Mount& root);
// What else is worth a snapshot: other mounts of the same file system below the wanted directories.
std::vector<Mount> data_parts(const std::vector<Mount>& all, const std::vector<Mount>& system, sv wanted);
// Before the system changes; says nothing when the file system cannot do it. False: it should have worked and did not.
// `update`: something installed is replaced by another version, so programs may change their settings afterwards.
bool snapshot_before(const Config& c, const std::string& why, bool update = false);
extern std::string latest_snapshot; // the one this run made; empty: none
// settings.cpp: copies what programs keep in the home directory `from`; returns those that keep too much for that.
std::vector<std::string> keep_settings(const std::string& from, const std::string& to);
int snapshot_command(const std::vector<std::string>& args);
// Boot menu entries that start a snapshot, made from the ones that start the system.
// The whole limine.conf with the snapshots at its end, or without any; fails when it must not be touched.
std::string limine_menu(sv conf, const std::string& subvol, const std::vector<Snapshot>& v);
std::string grub_entries(sv grub_cfg, const std::string& subvol, const std::vector<Snapshot>& v);
std::optional<std::string> loader_entry(sv conf, const std::string& subvol, const Snapshot& s);

// ---- trial.cpp ------------------------------------------------------------------------------
int try_command(const std::vector<std::string>& args);

// ---- shared.cpp: finished builds, found by everything that went into them ---------------------
class SharedCache {
public:
    explicit SharedCache(const Context& c);
    bool reading() const { return !from_.empty(); }
    bool writing() const { return !to_.empty(); }
    // Empty: a build that cannot be shared.
    std::string inputs(Job& j) const;
    static std::string key(const std::string& inputs);
    // The local file of a finished build, checked; empty when nobody has it.
    std::string find(const std::string& key, const std::string& cpv, Fetcher& f, const std::string& log, std::string& why_not) const;
    std::string add(const std::string& inputs, const std::string& cpv, const std::string& file) const; // returns what went wrong

private:
    const Context& ctx_;
    std::vector<std::string> from_, to_;
    std::string gpg_home() const;
};

// ---- bar.cpp: progress in a terminal ------------------------------------------------------------
class Screen {
public:
    enum Style { None, Candy, Blocks, Plain };
    struct Download {
        size_t files = 0, done_files = 0;
        uint64_t total = 0, done = 0, file_size = 0, file_have = 0;
        double progress() const;
        std::string label() const;
    };
    static Style style(sv name);
    Screen(size_t total, Style s, std::vector<double> guesses, bool fetch_only = false); // takes standard output and error over
    ~Screen();
    static Screen* now(); // the one that is up
    void start(size_t i, const std::string& cpv); // the calling thread works on this one from now on
    void finish(size_t i, bool ok);
    // About the package of the calling thread; nothing happens in a thread that has none, or without a screen.
    static void log(const std::string& file);
    static void state(const std::string& text); // unpack, compile, ...
    static void download_start(size_t files, uint64_t total_bytes);
    static void download(const std::string& file, uint64_t size); // empty: active file finished, package fetch still open
    static void download_done(uint64_t bytes);
    static void download_end(); // all downloads of this package finished; building begins now
    void note(const std::string& s); // shown beside the total, "waiting"
    static std::string bar(double part, int width, Style s, bool colour, int tick);
    static double from_log(sv tail); // "[12/40]" and "[ 30%]"; below 0: no telling

private:
    struct Row {
        std::string cpv, log, text, file;
        Download dl;
        uint64_t dl_sample_bytes = 0;
        double dl_bps = 0;
        double shown = 0;
        std::chrono::steady_clock::time_point since, phase, dl_sample_time;
        bool on = false, over = false, fetching = false, dl_sample_set = false;
    };
    void loop(std::stop_token t);
    void clear();
    void draw();
    std::vector<Row> rows_;
    std::vector<double> guess_;
    Style style_;
    bool colour_, fetch_only_;
    size_t done_ = 0, failed_ = 0;
    int lines_ = 0, tick_ = 0;
    int out_ = -1, err_ = -1, pipe_ = -1;
    std::string note_, partial_, waiting_; // text that is not shown yet
    std::jthread reader_;
    std::chrono::steady_clock::time_point begun_;
    std::mutex m_;
    std::jthread thread_;
};
} // namespace rp
