#include "fetch.hpp"
#include "hash.hpp"
#include "kernels.hpp"
#include "sys.hpp"
#include "version.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace rp::kernel {
namespace {
const char* const settings_file = "/etc/kernel/config.d/90-alm.config";
const char* const patch_dir = "/etc/portage/patches";
bool numeric(sv s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); }); }
} // namespace

// ---- settings ---------------------------------------------------------------------------------
const std::vector<Option>& options() {
    static const std::vector<Option> v{
        {"hz", "how often the clock interrupts; more is smoother, less saves power", {"100", "250", "300", "1000"}},
        {"preempt", "how soon something urgent may interrupt the kernel", {"none", "voluntary", "lazy", "full", "rt"}},
        {"tick", "the clock on idle processors, or also while one program runs alone", {"periodic", "idle", "full"}},
        {"optimize", "how the compiler works; 3 is for sources only", {"2", "3", "size"}},
        {"cpu", "for which processors; native runs on ones like this only", {"generic", "v2", "v3", "v4", "native"}},
        {"compiler", "what builds it", {"gcc", "clang"}},
        {"lto", "optimize across files, with clang; full takes very long and much memory", {"none", "thin", "full"}},
        {"cpus", "the largest number of processors", {}},
        {"modules", "all, or only those used here so far (modprobed-db, or what is loaded now)", {"all", "used"}},
        {"compress", "compression of modules", {"none", "gzip", "xz", "zstd"}},
        {"sign", "sign modules with a key made for the build", {"yes", "no"}},
        {"debug", "debugging data; btf is little, and sched-ext needs it", {"none", "btf", "full"}},
        {"scx", "sched-ext: schedulers that can be exchanged while the system runs", {"yes", "no"}},
        {"sched", "who runs next: the kernel's own, or BORE, BMQ, PDS, which bring a patch", {"eevdf", "bore", "bmq", "pds"}},
        {"poc", "finds an idle processor faster; brings a patch", {"yes", "no"}},
        {"governor", "who picks the frequency at the start; reflex brings a patch", {"schedutil", "performance", "powersave", "ondemand", "conservative", "reflex"}},
        {"idle", "how deep idle processors sleep; nap learns it and brings a patch", {"menu", "teo", "nap"}},
        {"io", "schedulers for disks: all has BFQ and Kyber, too", {"basic", "all"}},
        {"hugepages", "large memory pages: for all programs, those that ask (madvise), or none", {"always", "madvise", "never"}},
        {"mglru", "keeps better track of which memory is in use", {"yes", "no"}},
        {"zswap", "compresses memory before it goes to the swap", {"yes", "no"}},
        {"tcp", "congestion control; bbr3 brings a patch", {"cubic", "bbr", "bbr3"}},
        {"qdisc", "how packets queue; fq goes well with bbr", {"fq", "fq_codel", "fq_pie", "pfifo_fast"}},
        {"builtin", "drivers in the image instead of modules: those used here, or most", {"no", "used", "most"}},
        {"ntsync", "what Wine uses for Windows' locks", {"yes", "no"}},
        {"mitigations", "protection against flaws of the processor; no is faster and unsafe", {"yes", "no"}},
        {"only_name", "your name alone, without that of the sources: 7.4.0-mine, not 7.4.0-gentoo-mine", {"yes", "no"}},
        {"track", "looks at each build for newer patches than the checked ones; nobody has checked those", {"yes", "no"}},
        {"name", "added to the version, to tell your kernels apart", {}},
    };
    return v;
}
std::vector<std::string> config_lines(const std::string& n, const std::string& v) {
    std::vector<std::string> r;
    auto on = [&](const std::string& s, const char* what = "y") { r.push_back("CONFIG_" + s + "=" + what); };
    auto off = [&](const std::string& s) { r.push_back("# CONFIG_" + s + " is not set"); };
    auto one = [&](std::initializer_list<std::pair<const char*, const char*>> all) { // of a choice
        for (auto& [value, symbol] : all)
            if (v != value) off(symbol);
        for (auto& [value, symbol] : all)
            if (v == value) on(symbol);
    };
    auto yes = [&](const std::string& s) { v == "yes" ? on(s) : off(s); };
    if (n == "hz") one({{"100", "HZ_100"}, {"250", "HZ_250"}, {"300", "HZ_300"}, {"1000", "HZ_1000"}}), r.push_back("CONFIG_HZ=" + v);
    else if (n == "preempt") {
        one({{"none", "PREEMPT_NONE"}, {"voluntary", "PREEMPT_VOLUNTARY"}, {"lazy", "PREEMPT_LAZY"}, {"full", "PREEMPT"}, {"rt", "PREEMPT_RT"}});
        if (v == "rt") on("EXPERT"), std::erase(r, "# CONFIG_PREEMPT is not set"), on("PREEMPT"); // the model of preemption is a question of its own there
    } else if (n == "tick") one({{"periodic", "HZ_PERIODIC"}, {"idle", "NO_HZ_IDLE"}, {"full", "NO_HZ_FULL"}});
    else if (n == "optimize") {
        if (v == "size") off("CC_OPTIMIZE_FOR_PERFORMANCE"), on("CC_OPTIMIZE_FOR_SIZE");
        else off("CC_OPTIMIZE_FOR_SIZE"), on("CC_OPTIMIZE_FOR_PERFORMANCE");
    } else if (n == "cpu") v == "native" ? on("X86_NATIVE_CPU") : off("X86_NATIVE_CPU");
    else if (n == "lto") one({{"none", "LTO_NONE"}, {"thin", "LTO_CLANG_THIN"}, {"full", "LTO_CLANG_FULL"}});
    else if (n == "cpus") off("MAXSMP"), r.push_back("CONFIG_NR_CPUS=" + v);
    else if (n == "compress") {
        if (v == "none") off("MODULE_COMPRESS");
        else on("MODULE_COMPRESS"), one({{"gzip", "MODULE_COMPRESS_GZIP"}, {"xz", "MODULE_COMPRESS_XZ"}, {"zstd", "MODULE_COMPRESS_ZSTD"}}), on("MODULE_COMPRESS_ALL");
    } else if (n == "sign") yes("MODULE_SIG"), yes("MODULE_SIG_ALL");
    else if (n == "debug") {
        if (v == "none") off("DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT"), off("DEBUG_INFO_DWARF4"), off("DEBUG_INFO_DWARF5"), on("DEBUG_INFO_NONE");
        else {
            off("DEBUG_INFO_NONE"), off("DEBUG_INFO_REDUCED"), off("DEBUG_INFO_SPLIT"), on("DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT");
            on("DEBUG_INFO_BTF");
            if (v == "full") on("GDB_SCRIPTS");
        }
    } else if (n == "scx") {
        if (v == "yes") on("BPF"), on("BPF_SYSCALL"), on("BPF_JIT"), on("BPF_JIT_ALWAYS_ON"), off("DEBUG_INFO_REDUCED"), off("DEBUG_INFO_SPLIT"), on("DEBUG_INFO_BTF"), on("DEBUG_KERNEL"), on("KALLSYMS"), on("KALLSYMS_ALL"); // the schedulers look for variables by name, too
        yes("SCHED_CLASS_EXT");
    } else if (n == "sched") {
        v == "bore" ? on("SCHED_BORE") : off("SCHED_BORE");
        if (v == "bmq" || v == "pds") on("SCHED_ALT"), one({{"bmq", "SCHED_BMQ"}, {"pds", "SCHED_PDS"}});
        else off("SCHED_ALT");
    } else if (n == "poc") yes("SCHED_POC_SELECTOR");
    else if (n == "governor") {
        std::string up;
        for (char x : v) up += char(std::toupper(static_cast<unsigned char>(x)));
        if (v == "reflex") on("CPU_FREQ_GOV_SCHEDUTIL"); // it is made of parts of that one
        on("CPU_FREQ_GOV_" + up);
        one({{"performance", "CPU_FREQ_DEFAULT_GOV_PERFORMANCE"}, {"powersave", "CPU_FREQ_DEFAULT_GOV_POWERSAVE"}, {"ondemand", "CPU_FREQ_DEFAULT_GOV_ONDEMAND"}, {"conservative", "CPU_FREQ_DEFAULT_GOV_CONSERVATIVE"},
             {"schedutil", "CPU_FREQ_DEFAULT_GOV_SCHEDUTIL"}});
    } else if (n == "idle") {
        v == "nap" ? on("CPU_IDLE_GOV_NAP") : off("CPU_IDLE_GOV_NAP");
        v == "teo" ? off("CPU_IDLE_GOV_MENU") : on("CPU_IDLE_GOV_MENU"); // the one that is rated highest wins
        v == "menu" ? off("CPU_IDLE_GOV_TEO") : on("CPU_IDLE_GOV_TEO");
    } else if (n == "io") {
        on("MQ_IOSCHED_DEADLINE");
        if (v == "all") on("MQ_IOSCHED_KYBER"), on("IOSCHED_BFQ"), on("BFQ_GROUP_IOSCHED");
        else off("MQ_IOSCHED_KYBER"), off("IOSCHED_BFQ");
    } else if (n == "mglru") yes("LRU_GEN"), yes("LRU_GEN_ENABLED");
    else if (n == "zswap") {
        if (v == "yes") on("SWAP"), on("ZSWAP"), on("CRYPTO_ZSTD");
        yes("ZSWAP_DEFAULT_ON");
    } else if (n == "qdisc") {
        on("NET_SCHED"), on("NET_SCH_DEFAULT");
        if (v != "pfifo_fast") on(v == "fq" ? "NET_SCH_FQ" : v == "fq_pie" ? "NET_SCH_FQ_PIE" : "NET_SCH_FQ_CODEL");
        if (v == "fq_pie") on("NET_SCH_PIE");
        one({{"fq", "DEFAULT_FQ"}, {"fq_codel", "DEFAULT_FQ_CODEL"}, {"fq_pie", "DEFAULT_FQ_PIE"}, {"pfifo_fast", "DEFAULT_PFIFO_FAST"}});
    }
    else if (n == "hugepages") {
        on("TRANSPARENT_HUGEPAGE"); // for "never", too: it is only what counts at the start, and can be changed while the system runs
        one({{"always", "TRANSPARENT_HUGEPAGE_ALWAYS"}, {"madvise", "TRANSPARENT_HUGEPAGE_MADVISE"}, {"never", "TRANSPARENT_HUGEPAGE_NEVER"}});
    } else if (n == "tcp") {
        on("TCP_CONG_ADVANCED"), on(v == "bbr3" ? "TCP_CONG_BBR3" : v == "bbr" ? "TCP_CONG_BBR" : "TCP_CONG_CUBIC"), one({{"cubic", "DEFAULT_CUBIC"}, {"bbr", "DEFAULT_BBR"}, {"bbr3", "DEFAULT_BBR3"}});
        // Their functions have the same names, and with BTF an image with both cannot be linked.
        if (v == "bbr3") off("TCP_CONG_BBR");
        if (v != "cubic") on("NET_SCHED"), on("NET_SCH_FQ");
        r.push_back("CONFIG_DEFAULT_TCP_CONG=\"" + v + "\"");
    } else if (n == "ntsync") v == "yes" ? on("NTSYNC", "m") : off("NTSYNC");
    else if (n == "mitigations") yes("CPU_MITIGATIONS");
    else if (n == "name") r.push_back("CONFIG_LOCALVERSION=\"" + v + "\""), off("LOCALVERSION_AUTO");
    return r;
}

Settings Settings::load(const Config& c) {
    Settings s;
    each_line(read_file(c.conf(settings_file)).value_or(""), [&](sv l) {
        if (l.starts_with("#: ")) s.set(std::string(trim(l.substr(3))));
    });
    return s;
}
std::string Settings::set(const std::string& a) {
    size_t eq = a.find('=');
    if (eq == std::string::npos || !eq) return "\"" + a + "\" is not NAME=VALUE";
    std::string n = a.substr(0, eq), v = a.substr(eq + 1);
    if (n.starts_with("CONFIG_")) {
        if (n.size() == 7 || !std::all_of(n.begin(), n.end(), [](unsigned char x) { return std::isalnum(x) || x == '_'; })) return "\"" + n + "\" is not the name of a setting";
        std::erase_if(raw, [&](auto& x) { return x.starts_with(n + "="); });
        if (v.empty()) return "";
        bool text = v.size() > 1 && v.front() == '"' && v.back() == '"';
        if (text ? v.substr(1, v.size() - 2).find_first_of("\"\n\\") != std::string::npos
                 : v != "y" && v != "m" && v != "n" && !numeric(v[0] == '-' ? sv(v).substr(1) : sv(v)) && !(v.starts_with("0x") && v.find_first_not_of("0123456789abcdefABCDEF", 2) == std::string::npos)) {
            if (v.find_first_of("\"\n\\ ") != std::string::npos) return n + " can be y, m, n, a number, or a \"text\"";
            v = "\"" + v + "\""; // the shell took the quotes away
        }
        raw.push_back(n + "=" + v);
        return "";
    }
    if (n == "bore") { // as it was called before there were others
        if (v == "yes") return set("sched=bore");
        return chosen.contains("sched") && of("sched") == "bore" ? (chosen.erase("sched"), "") : "";
    }
    auto& all = options();
    auto it = std::find_if(all.begin(), all.end(), [&](auto& o) { return n == o.name; });
    if (it == all.end()) return "there is no option \"" + n + "\"";
    if (v.empty()) return chosen.erase(n), "";
    if (!it->values.empty()) {
        if (std::none_of(it->values.begin(), it->values.end(), [&](auto* x) { return v == x; })) {
            std::string s = n + " can be";
            for (auto* x : it->values) s += std::string(" ") + x;
            return s;
        }
    } else if (n == "cpus") {
        if (!numeric(v) || v.size() > 4 || v[0] == '0') return "cpus wants a number from 1 to 8192";
        if (std::atoi(v.c_str()) > 8192) return "cpus wants a number from 1 to 8192";
    } else {
        if (v[0] != '-') v = "-" + v;
        if (v.size() > 40 || !std::all_of(v.begin(), v.end(), [](unsigned char x) { return std::isalnum(x) || x == '-' || x == '_' || x == '.' || x == '+'; })) return "a name can have up to 39 letters, digits, and any of - _ . +";
    }
    chosen[n] = v;
    return "";
}
std::string Settings::text() const {
    std::string s = "# Written by \"alm kernel options\", which reads the lines with a colon and makes the rest from them.\n"
                    "# Other files here are yours: *.config, applied in the order of their names.\n";
    for (auto& [n, v] : chosen) s += "#: " + n + "=" + v + "\n";
    for (auto& r : raw) s += "#: " + r + "\n";
    std::string body;
    for (auto& o : options()) // debug before scx, whatever the order in the map is
        if (auto it = chosen.find(o.name); it != chosen.end())
            for (auto& l : config_lines(it->first, it->second)) body += l + "\n";
        else if (o.name == sv("debug") && of("scx") == "yes") // without debugging data there is no BTF, and without that no sched-ext
            for (auto& l : config_lines("debug", "btf")) body += l + "\n";
    for (auto& r : raw) body += r.ends_with("=n") ? "# " + r.substr(0, r.size() - 2) + " is not set\n" : r + "\n";
    // A later line has the last word; one line for each symbol, since not everything that reads this knows that.
    return s + merge_kconfig("", {body});
}
void Settings::save(const Config& c) const {
    std::string f = c.conf(settings_file);
    if (chosen.empty() && raw.empty()) {
        if (exists(f)) unlink(f.c_str());
        return;
    }
    make_dirs(dir_name(f));
    write_file(f, text());
}
std::vector<std::string> Settings::remarks() const {
    std::vector<std::string> r;
    if (of("scx") == "yes" && of("debug") == "none") r.push_back("scx needs debug=btf at least; with debug=none it will be left out");
    if ((of("lto") == "thin" || of("lto") == "full") && of("compiler") == "gcc") r.push_back("lto works with clang only; clang is taken, whatever compiler says");
    if (of("mitigations") == "no") r.push_back("mitigations=no lets programs, web pages included, read memory of others on processors with such flaws");
    if (of("modules") == "used") r.push_back("modules=used leaves out drivers for whatever was never plugged in here");
    if (of("scx") == "yes" && (of("sched") == "bmq" || of("sched") == "pds")) r.push_back("BMQ and PDS take the place of all others; scx will be left out");
    if (of("builtin") == "most" && of("modules") == "used") r.push_back("modules=used comes first: most of it is gone then, and builtin=most is the same as builtin=used");
    if (of("idle") == "nap" || of("governor") == "reflex" || of("poc") == "yes") r.push_back("nap, reflex and poc are experiments of one author, not used by many yet");
    if (of("track") == "yes") r.push_back("track=yes takes patches that nobody has checked: whoever gets into their authors' accounts gets into your kernel");
    if (of("cpu") == "native") r.push_back("cpu=native: this disk will not start in a computer with an older processor");
    return r;
}

namespace {
// CONFIG_X=..., # CONFIG_X is not set; empty for any other line
std::pair<sv, std::string> kconfig_line(sv l) {
    l = trim(l);
    if (l.starts_with("# CONFIG_") && l.ends_with(" is not set")) return {l.substr(2, l.size() - 13), "n"};
    size_t eq = l.find('=');
    if (!l.starts_with("CONFIG_") || eq == sv::npos) return {};
    return {l.substr(0, eq), std::string(l.substr(eq + 1))};
}
} // namespace
KConfig read_kconfig(sv text) {
    KConfig r;
    each_line(text, [&](sv l) {
        if (auto [n, v] = kconfig_line(l); !n.empty()) r[std::string(n)] = v;
    });
    return r;
}
std::string merge_kconfig(sv base, const std::vector<std::string>& fragments) {
    std::vector<std::pair<std::string, std::string>> add; // in order
    std::map<std::string, size_t> at;
    for (auto& f : fragments)
        each_line(f, [&](sv l) {
            auto [n, v] = kconfig_line(l);
            if (n.empty()) return;
            auto [it, fresh] = at.emplace(n, add.size());
            if (fresh) add.emplace_back(n, v);
            else add[it->second].second = v;
        });
    std::string r;
    each_line(base, [&](sv l) {
        if (auto n = kconfig_line(l).first; n.empty() || !at.contains(std::string(n))) r += std::string(l) + "\n";
    });
    for (auto& [n, v] : add) r += v == "n" ? "# " + n + " is not set\n" : n + "=" + v + "\n";
    return r;
}
std::vector<std::string> unmet(sv config, const std::vector<std::string>& fragments) {
    auto is = read_kconfig(config);
    std::vector<std::string> r;
    for (auto& [n, v] : read_kconfig(merge_kconfig("", fragments))) {
        auto it = is.find(n);
        std::string have = it == is.end() ? "n" : it->second;
        if (have == v || (v == "m" && have == "y") || (v == "\"\"" && have == "n")) continue;
        r.push_back(n + ": " + v + " was asked for, it is " + have + (it == is.end() && v != "n" ? " (this kernel does not have it, or something it needs is off)" : ""));
    }
    return r;
}
std::string config_of(const Config& c, const Kernel& k) {
    std::vector<std::string> v;
    if (!k.config.empty()) v.push_back(k.config);
    if (!k.release.empty()) {
        v.push_back("/lib/modules/" + k.release + "/config");
        if (!k.tree.empty() && trim(read_file(c.root + k.tree + "/include/config/kernel.release").value_or("")) == k.release) v.push_back(k.tree + "/.config");
    }
    for (auto& f : v)
        if (auto t = read_file(c.root + f); t && !t->empty()) return *t;
    if (k.running && exists("/proc/config.gz") && in_path("gzip")) {
        Spawn s;
        s.argv = {"gzip", "-dc", "/proc/config.gz"};
        if (auto r = capture(s); !r.status) return r.out;
    }
    return {};
}

std::string named_makefile(const std::string& text, bool only_name) {
    const std::string key = "\nEXTRAVERSION =", mark = "# without the name of the sources:";
    size_t a = text.find(key);
    if (a == std::string::npos) return text;
    size_t b = a + key.size(), e = text.find('\n', b), m = text.find(mark, b);
    if (e == std::string::npos) return text;
    bool done = m != std::string::npos && m < e;
    std::string was(trim(done ? sv(text).substr(m + mark.size(), e - m - mark.size()) : sv(text).substr(b, e - b)));
    if (done == only_name) return text;
    std::string rc; // 7.5-rc1 is not 7.5
    if (was.starts_with("-rc"))
        if (size_t n = was.find_first_not_of("0123456789", 3); true) rc = was.substr(0, n);
    return text.substr(0, b) + " " + (only_name ? rc + (rc.empty() ? "" : " ") + mark + " " + was : was) + text.substr(e);
}
int rename_command(const Config& c, const std::vector<std::string>& args, bool ask) {
    if (args.size() != 2) fail("alm kernel rename KERNEL NAME");
    only_here(c);
    if (access(c.conf("/etc").c_str(), W_OK)) fail("only root can change this");
    std::string old, tree, config;
    bool running;
    Settings s = Settings::load(c);
    {
        Installed inst(c);
        auto v = inventory(c, inst, false);
        auto& k = pick(v, args[0], true);
        if (k.dist) fail(k.name() + " is a finished kernel of a package, which says what it is called; one from sources can have any name");
        if (k.release.empty()) fail(k.name() + " was never built; alm kernel options name=" + args[1] + " only_name=yes, then build it");
        if (k.tree.empty() || !exists(k.tree + "/Makefile")) fail("the sources of " + k.name() + " are gone, and the name is inside of the kernel and its modules");
        old = k.release, tree = base_name(k.tree), running = k.running, config = config_of(c, k);
    }
    for (auto& a : {"name=" + args[1], std::string("only_name=yes")})
        if (auto wrong = s.set(a); !wrong.empty()) fail(wrong);
    if (args[1].empty()) fail("a name is needed");
    std::string now = old.substr(0, old.find('-')) + s.of("name");
    if (old.find("-rc") == old.find('-') && old.find('-') != std::string::npos)
        if (size_t n = old.find_first_not_of("0123456789", old.find('-') + 3); true) now = old.substr(0, n) + s.of("name");
    if (now == old) return std::printf("%s is called that already\n", old.c_str()), 0;
    std::printf("%s becomes %s.\nThe name is inside of the image and the modules, so it is built again, with its own configuration and the settings of now.\n%s\nThe name stays in the settings for the next builds.\n", old.c_str(), now.c_str(),
                running ? "The old one is running, so it stays until you remove it." : "When that went well, the old one is removed.");
    if (!agree("Rename it?", ask)) return 130;
    s.save(c);
    std::vector<std::string> v{tree};
    char t[] = "/tmp/alm-config.XXXXXX";
    int fd = config.empty() ? -1 : mkstemp(t);
    if (fd >= 0) close(fd), write_file(t, config), v.insert(v.end(), {"--config", t});
    int r;
    try {
        r = build_command(c, v, false);
    } catch (...) {
        if (fd >= 0) unlink(t);
        throw;
    }
    if (fd >= 0) unlink(t);
    if (r) return std::printf("%s is as it was; the new one could not be made\n", old.c_str()), r;
    Installed inst(c);
    auto all = inventory(c, inst, false);
    if (std::none_of(all.begin(), all.end(), [&](auto& k) { return k.release == now && k.bootable; })) fail("there is no " + now + " after the build; " + old + " stays");
    if (running) return std::printf("Once %s runs: alm kernel remove %s --keep-sources\n", now.c_str(), old.c_str()), 0;
    return kernel_command({"remove", old, "--keep-sources", "--yes"});
}
int option_command(const Config& c, const std::vector<std::string>& args) {
    Settings s = Settings::load(c);
    if (!args.empty()) {
        for (auto& a : args)
            if (auto wrong = s.set(a); !wrong.empty()) fail(wrong);
        if (access((c.conf("/etc")).c_str(), W_OK)) fail("only root can change this");
        s.save(c);
    }
    for (auto& o : options()) {
        std::string can, v = s.of(o.name);
        for (auto* x : o.values) can += std::string(can.empty() ? "" : " ") + x;
        if (o.values.empty()) can = std::string(o.name) == "name" ? "text" : "number";
        std::printf("%c %-12s %-10s %-34s %s\n", v.empty() ? ' ' : '*', o.name, v.empty() ? "-" : v.c_str(), can.c_str(), o.about);
    }
    for (auto& r : s.raw) std::printf("* %s\n", r.c_str());
    for (auto& f : list_dir(c.conf("/etc/kernel/config.d")))
        if (f.ends_with(".config") && f != "90-alm.config") std::printf("+ %s\n", ("/etc/kernel/config.d/" + f).c_str());
    for (auto& r : s.remarks()) std::printf(" ! %s\n", r.c_str());
    if (!args.empty()) std::puts("They count from the next build on: alm kernel build");
    return 0;
}

int preset_command(const Config& c, const std::vector<std::string>& args) {
    if (args.empty()) {
        for (auto& p : presets()) {
            std::printf("%-10s %s\n          ", p.name, p.about);
            for (auto* x : p.settings) std::printf(" %s", x);
            std::puts("");
        }
        std::puts("\nalm kernel preset NAME sets these and leaves your other settings alone; alm kernel options changes single ones.");
        return 0;
    }
    for (auto& p : presets())
        if (args.size() == 1 && args[0] == p.name) return option_command(c, {p.settings.begin(), p.settings.end()});
    fail("there is no preset \"" + join(args) + "\"; \"alm kernel preset\" lists them");
}

// ---- patches --------------------------------------------------------------------------------------
std::vector<std::string> touched(sv patch) {
    std::vector<std::string> r;
    auto add = [&](sv p) {
        p = p.substr(0, p.find('\t'));
        p = trim(p);
        size_t s = p.find('/');
        if (p == "/dev/null" || s == sv::npos || !s) return;
        std::string f(p.substr(s + 1));
        if (!f.empty() && std::find(r.begin(), r.end(), f) == r.end()) r.push_back(f);
    };
    sv before;
    each_line(patch, [&](sv l) { // "--- a/x" only together with "+++ b/x": a line taken away can begin the same
        if (l.starts_with("+++ ") && before.starts_with("--- ")) add(before.substr(4)), add(l.substr(4));
        if (l.starts_with("rename from ") || l.starts_with("rename to ")) add("a/" + std::string(l.substr(l.find(' ', 7) + 1)));
        before = l;
    });
    return r;
}
namespace {
bool is_patch(sv n) { return n.ends_with(".patch") || n.ends_with(".diff"); }
std::string about_patch(sv text) {
    std::string r;
    each_line(text, [&](sv l) {
        if (r.empty() && l.starts_with("Subject: ")) {
            r = trim(l.substr(9));
            if (r.starts_with("[") && r.find("] ") != std::string::npos) r = r.substr(r.find("] ") + 2);
        }
    });
    return r;
}
} // namespace
std::vector<Patch> patches(const Config& c) {
    std::vector<Patch> v;
    std::string top = c.conf(patch_dir);
    for (auto& d : list_dir(top + "/sys-kernel"))
        for (auto& f : list_dir(top + "/sys-kernel/" + d)) {
            sv n = f;
            bool on = !n.ends_with(".off");
            if (!on) n.remove_suffix(4);
            if (!is_patch(n)) continue;
            Patch p;
            p.file = top + "/sys-kernel/" + d + "/" + f, p.package = "sys-kernel/" + d, p.name = n, p.on = on;
            std::string t = read_file(p.file).value_or("");
            p.about = about_patch(t), p.touches = touched(t);
            v.push_back(std::move(p));
        }
    std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.package != b.package ? a.package < b.package : a.name < b.name; });
    return v;
}
std::vector<Patch> patches_for(const std::vector<Patch>& all, const std::string& cpv, sv slot) {
    std::map<std::string, Patch> by;
    auto p = parse_atom("=" + cpv);
    if (!p) return {};
    std::string v = cpv.substr(p->cp.size() + 1), plain = v, s(slot.substr(0, slot.find('/')));
    if (size_t i = v.rfind("-r"); i != std::string::npos && numeric(sv(v).substr(i + 2))) plain = v.substr(0, i);
    // The more exact directory wins where two have a patch of the same name, as eapply_user does it.
    for (auto& d : {p->cp, p->cp + "-" + plain, p->cp + "-" + plain + "-r0", p->cp + "-" + v})
        for (auto& e : {std::string(d), d + ":" + s})
            for (auto& x : all)
                if (x.on && x.package == e && (d.ends_with("-r0") ? v == plain : true)) by[x.name] = x;
    std::vector<Patch> r;
    for (auto& [n, x] : by)
        if (struct stat st; !stat(x.file.c_str(), &st) && st.st_size) r.push_back(x);
    return r;
}
std::vector<Fit> fits(const std::vector<Patch>& v, const std::string& tree, std::vector<std::string>& why) {
    why.assign(v.size(), "");
    std::vector<Fit> r(v.size(), Fit::Unknown);
    if (!in_path("patch")) return why.assign(v.size(), "there is no program \"patch\""), r;
    char t[] = "/tmp/alm-patches.XXXXXX";
    if (!mkdtemp(t)) fail_errno("a temporary directory");
    std::string d = t;
    struct Gone {
        std::string d;
        ~Gone() { remove_tree(d); }
    } gone{d};
    for (auto& p : v)
        for (auto& f : p.touches) {
            if (f.starts_with("/") || ("/" + f + "/").find("/../") != std::string::npos) continue;
            struct stat st;
            if (exists(d + "/" + f) || stat((tree + "/" + f).c_str(), &st) || !S_ISREG(st.st_mode)) continue;
            make_dirs(dir_name(d + "/" + f));
            write_file(d + "/" + f, read_file(tree + "/" + f).value_or(""));
        }
    auto attempt = [&](const Patch& p, bool reverse, bool dry, std::string* out = nullptr) {
        Spawn s;
        s.argv = {"patch", "-p1", "-f", "-s", "-g0", "--no-backup-if-mismatch", "-r", "-", "-d", d, "-i", p.file};
        if (reverse) s.argv.push_back("-R");
        if (dry) s.argv.push_back("--dry-run");
        auto x = capture(s);
        if (out) *out = x.out;
        return !x.status;
    };
    for (size_t i = 0; i < v.size(); ++i) {
        std::string out;
        if (attempt(v[i], false, true, &out)) r[i] = Fit::Yes, attempt(v[i], false, false);
        else if (attempt(v[i], true, true)) r[i] = Fit::Already;
        else {
            r[i] = Fit::No;
            std::set<std::string> bad;
            each_line(out, [&](sv l) {
                if (l.find("FAILED") != sv::npos || l.find("can't find") != sv::npos || l.find("malformed") != sv::npos || l.find("Only garbage") != sv::npos) bad.emplace(trim(l));
            });
            for (auto& b : bad)
                if (std::count(why[i].begin(), why[i].end(), '\n') < 6) why[i] += (why[i].empty() ? "" : "\n") + b;
            if (why[i].empty()) why[i] = std::string(trim(sv(out).substr(0, 300)));
            for (auto& f : v[i].touches)
                if (!exists(tree + "/" + f) && why[i].find(f) == std::string::npos && out.find("find file") != std::string::npos) {
                    why[i] += "\n" + f + " is not in this kernel";
                    break;
                }
        }
    }
    return r;
}

namespace {
// The recorded checksums of what a package was patched with, by name; nothing when there is no record.
std::optional<std::map<std::string, std::string>> patched_with(const Pkg& p) {
    auto t = read_file(p.dir + "/user_patch.digests");
    if (!t) return std::nullopt;
    std::map<std::string, std::string> r;
    sv s = *t;
    while (true) {
        size_t a = s.find('\0');
        if (a == sv::npos) break;
        size_t b = s.find('\0', a + 1);
        if (b == sv::npos) break;
        r[std::string(s.substr(a + 1, b - a - 1))] = s.substr(0, a);
        s.remove_prefix(b + 1);
    }
    return r;
}
std::map<std::string, std::string> digests(const std::vector<Patch>& v) {
    std::map<std::string, std::string> r;
    for (auto& p : v) if (auto x = digest_file(p.file, SHA256)) r[p.name] = x->sha256;
    return r;
}
std::string download(const std::string& url) {
    char t[] = "/tmp/alm-patch.XXXXXX";
    int fd = mkstemp(t);
    if (fd < 0) fail_errno("a temporary file");
    close(fd);
    Spawn s;
    s.argv = in_path("curl") ? std::vector<std::string>{"curl", "-fsSL", "--proto", "=https,http", "--max-time", "120", "--max-filesize", "67108864", "-o", t, "--", url}
                             : std::vector<std::string>{"wget", "-q", "-T", "60", "-O", t, "--", url};
    int st = run(s);
    std::string text = read_file(t).value_or("");
    unlink(t);
    if (st) fail("could not download " + url);
    return text;
}
bool applies(const std::string& tree, const std::string& text) {
    char t[] = "/tmp/alm-patch.XXXXXX";
    int fd = mkstemp(t);
    if (fd < 0) fail_errno("a temporary file");
    close(fd), write_file(t, text);
    Spawn s;
    s.argv = {"patch", "-p1", "-f", "-s", "-g0", "--dry-run", "-d", tree, "-i", t};
    bool good = !capture(s).status;
    unlink(t);
    return good;
}
// The first line of a patch that was found by looking for newer ones; "patch" passes over it.
constexpr const char* tracked_mark = "Found-by-alm: ";
std::string tracked_id(sv text) {
    if (!text.starts_with(tracked_mark)) return {};
    auto w = words(text.substr(0, text.find('\n')));
    return w.size() > 1 ? std::string(w[1]) : std::string();
}
std::string blob_id(const std::string& file) {
    Spawn s;
    s.argv = {"git", "hash-object", "--no-filters", "--", file};
    auto x = capture(s);
    return x.status ? "" : std::string(trim(x.out));
}
// Do these fit one after the other, once those that are in the sources now were taken out? Nothing when it cannot be told.
std::optional<bool> fit_instead(const std::string& tree, const std::vector<std::string>& in, const std::vector<std::string>& wanted) {
    char t[] = "/tmp/alm-patches.XXXXXX";
    if (!mkdtemp(t)) fail_errno("a temporary directory");
    std::string d = t;
    struct Gone {
        std::string d;
        ~Gone() { remove_tree(d); }
    } gone{d};
    make_dirs(d + "/tree");
    for (auto* v : {&in, &wanted})
        for (auto& p : *v)
            for (auto& f : touched(p)) {
                struct stat st;
                std::string to = d + "/tree/" + f;
                if (f.starts_with("/") || ("/" + f + "/").find("/../") != std::string::npos || exists(to) || stat((tree + "/" + f).c_str(), &st) || !S_ISREG(st.st_mode)) continue;
                make_dirs(dir_name(to)), write_file(to, read_file(tree + "/" + f).value_or(""));
            }
    auto put = [&](const std::string& text, bool reverse) {
        write_file(d + "/p", text);
        Spawn s;
        s.argv = {"patch", "-p1", "-f", "-s", "-g0", "--no-backup-if-mismatch", "-r", "-", "-d", d + "/tree", "-i", d + "/p"};
        if (reverse) s.argv.push_back("-R");
        return !capture(s).status;
    };
    for (size_t i = in.size(); i--;)
        if (!put(in[i], true)) return std::nullopt;
    for (auto& p : wanted)
        if (!put(p, false)) return false;
    return true;
}
std::string fetch_known(const Known& k, const std::string& tree) {
    std::string text = download(k.url);
    if (!k.sha256.empty() && patch_digest(text) != k.sha256) fail(k.url + " is not what it was when it was added to alm (another checksum); nothing was changed");
    auto files = touched(text);
    if (files.empty()) fail(k.url + " is not a patch");
    for (auto& f : files)
        if (f.starts_with("/") || ("/" + f + "/").find("/../") != std::string::npos) fail(k.url + " wants to change files outside the sources: " + f);
    if (size_t at = k.expects.empty() || tree.empty() ? std::string::npos : text.find(k.expects); at != std::string::npos && !applies(tree, text)) {
        std::string other = text;
        other.replace(at, k.expects.size(), k.finds);
        if (applies(tree, other)) return other;
    }
    return text;
}
const Pkg* installed_as(const Installed& inst, const std::string& cpv) {
    for (Pkg* p : inst.all)
        if (!p->dir.empty() && p->cpv() == cpv) return p;
    return nullptr;
}
const Kernel* in_use(const std::vector<Kernel>& v, const Boot& b) {
    for (auto& k : v)
        if (k.running) return &k;
    for (auto& k : v)
        for (auto& e : b.entries)
            if (e.first && e.release == k.release && !k.release.empty()) return &k;
    for (auto& k : v)
        if (!k.copies.empty() && k.bootable) return &k;
    for (auto& k : v)
        if (k.bootable) return &k;
    return nullptr;
}
std::string cp_of(const std::string& cpv) {
    auto a = parse_atom("=" + cpv);
    return a ? a->cp : std::string();
}
// "zen", "zen-sources", "sys-kernel/zen-sources-7.1", "=..."
struct Wanted {
    std::string cp, version;
};
Wanted resolve(const std::map<std::string, bool>& known, std::string n) {
    if (n.starts_with("=")) n.erase(0, 1);
    if (n.starts_with("sys-kernel/")) n.erase(0, 11);
    Wanted w;
    for (size_t i = 1; i + 1 < n.size(); ++i)
        if (n[i] == '-' && std::isdigit(static_cast<unsigned char>(n[i + 1]))) {
            w.version = n.substr(i + 1), n.resize(i);
            break;
        }
    for (auto& s : {n, n + "-sources", n + "-kernel"})
        if (w.cp.empty() && known.contains("sys-kernel/" + s)) w.cp = "sys-kernel/" + s;
    if (w.cp.empty()) fail("no repository has a kernel called \"" + n + "\"; \"alm kernel available\" lists them");
    return w;
}
} // namespace

int patch_command(const Config& c, const std::vector<std::string>& given, bool ask) {
    std::vector<std::string> args;
    std::string target, order;
    for (size_t i = 0; i < given.size(); ++i) {
        if ((given[i] == "--for" || given[i] == "--order") && i + 1 < given.size()) (given[i] == "--for" ? target : order) = given[i + 1], ++i;
        else args.push_back(given[i]);
    }
    std::string what = args.empty() ? "list" : args[0];
    auto all = patches(c);
    Installed inst(c);
    auto kernels = inventory(c, inst, false);
    auto show = [&] {
        if (all.empty()) return void(std::puts("No patches. alm kernel patches add FILE|URL"));
        std::string last;
        for (size_t i = 0; i < all.size(); ++i) {
            auto& p = all[i];
            if (p.package != last) std::printf("%s\n", (last = p.package).c_str());
            std::printf(" %3zu %s %-36s %3zu file%s  %s\n", i + 1, p.on ? "on " : "off", p.name.c_str(), p.touches.size(), p.touches.size() == 1 ? " " : "s", p.about.c_str());
        }
    };
    if (what == "list") return show(), 0;
    auto number = [&]() -> Patch& {
        if (args.size() < 2) fail("which one? \"alm kernel patches\" numbers them");
        size_t n = numeric(args[1]) && args[1].size() < 5 ? size_t(std::atoi(args[1].c_str())) : 0;
        if (!n)
            for (size_t i = 0; i < all.size(); ++i)
                if (all[i].name == args[1]) n = n ? all.size() + 1 : i + 1; // twice: only a number will do
        if (!n || n > all.size()) fail("there is no patch \"" + args[1] + "\"");
        return all[n - 1];
    };
    // Those that a kernel would get, tried on its sources.
    auto try_all = [&](const std::string& only) {
        int bad = 0, seen = 0;
        for (auto& k : kernels) {
            if (k.tree.empty() || k.package.empty() || k.dist || !exists(c.root + k.tree + "/Makefile")) continue;
            auto* p = installed_as(inst, k.package);
            if (!p) continue;
            auto v = patches_for(all, k.package, p->slot);
            if (std::none_of(v.begin(), v.end(), [&](auto& x) { return only.empty() || x.file == only; })) continue;
            std::vector<std::string> why;
            auto f = fits(v, c.root + k.tree, why);
            ++seen;
            std::printf("%s\n", k.package.c_str());
            for (size_t i = 0; i < v.size(); ++i) {
                static const char* const names[] = {"fits", "is in", "DOES NOT FIT", "not checked"};
                std::printf("  %-12s %s\n", names[int(f[i])], v[i].name.c_str());
                each_line(why[i], [](sv l) { std::printf("               %.*s\n", int(l.size()), l.data()); });
                bad += f[i] == Fit::No;
            }
        }
        if (!seen) std::puts("There are no sources here to try it on; it is tried when a package is built.");
        return bad ? 1 : 0;
    };
    if (what == "check") return try_all(args.size() > 1 ? number().file : "");
    if (what == "known") {
        std::map<std::string, std::string> v;
        for (auto& k : known_patches(c)) v[k.name] += (v[k.name].empty() ? "" : " ") + k.series;
        for (auto& [n, series] : v) std::printf("%-8s %-16s %s\n", n.c_str(), series.c_str(), known_about(n).c_str());
        std::puts("\nThey are the work of others, from github.com/CachyOS and github.com/firelzrd; alm knows an exact state of each by its checksum.\nalm kernel options track=yes looks for newer ones at each build, and for other series; nobody has checked those.\nalm kernel patches add NAME; more can be listed in /etc/alembique/kernel-patches: NAME SERIES SHA256|- ADDRESS");
        return 0;
    }
    if (access(c.conf("/etc").c_str(), W_OK)) fail("only root can change this");
    if (what == "on" || what == "off") {
        auto& p = number();
        std::string to = p.on && what == "off" ? p.file + ".off" : !p.on && what == "on" ? p.file.substr(0, p.file.size() - 4) : "";
        if (!to.empty()) {
            if (exists(to)) fail("there is a " + to + " already");
            if (rename(p.file.c_str(), to.c_str())) fail_errno(p.file);
        }
        all = patches(c);
        show();
        return 0;
    }
    if (what == "remove") {
        auto p = number();
        std::printf("%s, for %s\n", p.name.c_str(), p.package.c_str());
        if (!agree("Delete this patch?", ask)) return 130;
        if (unlink(p.file.c_str())) fail_errno(p.file);
        rmdir(dir_name(p.file).c_str());
        std::puts("Kernels that have it keep it until they are built again.");
        return 0;
    }
    if (what != "add" || args.size() < 2) fail("alm kernel patches [known | add FILE|URL|NAME [--for NAME[-VERSION]] [--order NN] | on|off|remove|check NUMBER]");
    // For whom?
    Tree tree(c);
    std::unique_ptr<Context> ctx; // for recipes that no cache knows
    if (c.root.empty()) ctx = std::make_unique<Context>(c), tree.generate = [&](const std::string& e, int r) { return ctx->metadata(e, r); };
    std::string dir;
    if (!target.empty()) {
        auto w = resolve(kernel_packages(c, tree), target);
        dir = w.cp + (w.version.empty() ? "" : "-" + w.version);
    } else {
        Boot b = boot(c, kernels);
        std::set<std::string> cps;
        for (auto& k : kernels)
            if (!k.package.empty() && !k.package.ends_with("-bin") && cp_of(k.package).find("-bin") == std::string::npos) cps.insert(cp_of(k.package));
        if (auto* k = in_use(kernels, b); k && cps.contains(cp_of(k->package))) dir = cp_of(k->package);
        else if (cps.size() == 1) dir = *cps.begin();
        else fail("for which kernel? Add --for NAME");
    }
    if (dir.find("-bin") != std::string::npos) fail(dir + " comes built already; a patch can only go into one that is built here");
    int added = 0;
    std::string plain = dir;
    for (size_t i = 1; i < args.size(); ++i) {
        std::string from = args[i], text, name = base_name(from);
        dir = plain;
        auto known = known_patches(c);
        if (!exists(from) && std::any_of(known.begin(), known.end(), [&](auto& k) { return k.name == from; })) {
            // One of these fits one series only, so it goes to the exact version.
            std::string cp = dir, version;
            if (auto a = parse_atom("=" + dir)) cp = a->cp, version = dir.substr(cp.size() + 1);
            for (auto& k : kernels)
                if (version.empty() && cp_of(k.package) == cp && !k.tree.empty()) version = k.package.substr(cp.size() + 1);
            if (version.empty()) fail("which version? Add --for NAME-VERSION");
            const Known* k = nullptr;
            for (auto& x : known)
                if (!k && x.name == from && x.series == series_of(version)) k = &x;
            if (!k) fail("no patch \"" + from + "\" is known for " + series_of(version) + "; \"alm kernel patches known\" lists them");
            std::printf("%s\n", k->url.c_str());
            std::string tree;
            for (auto& x : kernels)
                if (x.package == cp + "-" + version) tree = x.tree;
            text = fetch_known(*k, tree), name = "50-" + from + ".patch", dir = cp + "-" + version;
        } else if (from.starts_with("https://") || from.starts_with("http://")) {
            std::string url = from.substr(0, from.find('#'));
            bool hub = url.starts_with("https://github.com/") || url.starts_with("https://gitlab.com/") || url.starts_with("https://codeberg.org/");
            if (hub && !is_patch(url) && (url.find("/commit/") != std::string::npos || url.find("/pull/") != std::string::npos || url.find("/merge_requests/") != std::string::npos)) url += ".patch";
            name = base_name(url.substr(0, url.find('?')));
            std::printf("%s\n", url.c_str());
            text = download(url);
        } else {
            auto x = read_file(from);
            if (!x) fail("there is no file " + from);
            text = *x;
        }
        for (auto& [end, program] : {std::pair{".gz", "gzip"}, {".xz", "xz"}, {".zst", "zstd"}, {".bz2", "bzip2"}})
            if (name.ends_with(end)) {
                char t[] = "/tmp/alm-patch.XXXXXX";
                int fd = mkstemp(t);
                if (fd < 0) fail_errno("a temporary file");
                close(fd);
                write_file(t, text, 0600);
                Spawn s;
                s.argv = {program, "-dc"};
                s.in = open(t, O_RDONLY | O_CLOEXEC);
                auto r = capture(s);
                close(s.in);
                unlink(t);
                if (r.status) fail("cannot unpack " + from);
                text = r.out, name.resize(name.size() - std::strlen(end));
            }
        auto files = touched(text);
        if (files.empty()) fail(from + " is not a patch");
        for (auto& f : files)
            if (f.starts_with("/") || ("/" + f + "/").find("/../") != std::string::npos) fail(from + " wants to change files outside the sources: " + f);
        for (char& x : name)
            if (!std::isalnum(static_cast<unsigned char>(x)) && x != '-' && x != '_' && x != '.' && x != '+') x = '-';
        while (!name.empty() && (name[0] == '.' || name[0] == '-')) name.erase(0, 1);
        if (!is_patch(name)) name += ".patch";
        if (!order.empty()) {
            if (!numeric(order) || order.size() > 4) fail("--order wants a number; patches are applied by name");
            name = order + "-" + name;
        }
        int plus = 0, minus = 0;
        each_line(text, [&](sv l) { plus += l.starts_with("+") && !l.starts_with("+++ "), minus += l.starts_with("-") && !l.starts_with("--- "); });
        auto about = about_patch(text);
        std::printf("%s for %s: +%d -%d lines in %zu files%s\n", name.c_str(), dir.c_str(), plus, minus, files.size(), about.empty() ? "" : ("\n  " + about).c_str());
        for (size_t j = 0; j < files.size() && j < 12; ++j) std::printf("  %s\n", files[j].c_str());
        if (files.size() > 12) std::printf("  and %zu more\n", files.size() - 12);
        std::string to = c.conf(patch_dir) + "/" + dir + "/" + name;
        if (exists(to) || exists(to + ".off")) std::puts("It takes the place of the one with this name.");
        if (!agree("Its code will run in the kernel. Add it?", ask)) continue;
        make_dirs(dir_name(to));
        write_file(to, text);
        if (exists(to + ".off")) unlink((to + ".off").c_str());
        ++added;
        all = patches(c);
        try_all(to);
    }
    if (added) std::puts("It counts from the next build on: alm kernel build");
    return added ? 0 : 130;
}

// ---- building ----------------------------------------------------------------------------------------
namespace {
struct Make {
    std::string tree;
    std::vector<std::string> base; // make, where, and which compiler
    std::vector<std::string> jobs;
    Env env;
    Spawn spawn(std::vector<std::string> targets, bool parallel = false) const {
        Spawn s;
        s.argv = base;
        if (parallel) s.argv.insert(s.argv.end(), jobs.begin(), jobs.end());
        s.argv.insert(s.argv.end(), targets.begin(), targets.end());
        s.env = &env;
        return s;
    }
};
// Runs it with everything it says in a log, and one line about how far it is.
bool logged(const Spawn& given, const std::string& log, const std::string& label, size_t expected, size_t& lines) {
    int p[2], to = open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (to < 0 || pipe2(p, O_CLOEXEC)) fail_errno(log);
    Spawn s = given;
    s.out = s.err = p[1];
    pid_t c = spawn(s);
    close(p[1]);
    bool tty = isatty(1);
    auto begun = std::chrono::steady_clock::now(), shown = begun - std::chrono::seconds(1);
    std::string rest, last;
    std::vector<std::string> tail;
    lines = 0;
    int tick = 0;
    char buf[65536];
    if (!tty) std::printf("%s\n", label.c_str()), std::fflush(stdout);
    for (;;) {
        struct pollfd f = {p[0], POLLIN, 0};
        int n = poll(&f, 1, 200);
        if (n < 0 && errno != EINTR) break;
        if (n > 0) {
            ssize_t got = read(p[0], buf, sizeof buf);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) break;
            for (ssize_t off = 0; off < got;) {
                ssize_t w = write(to, buf + off, size_t(got - off));
                if (w <= 0) break;
                off += w;
            }
            rest.append(buf, size_t(got));
            for (size_t e; (e = rest.find('\n')) != std::string::npos; rest.erase(0, e + 1)) {
                ++lines, last = rest.substr(0, e);
                tail.push_back(last);
                if (tail.size() > 400) tail.erase(tail.begin(), tail.begin() + 200);
            }
        }
        auto now = std::chrono::steady_clock::now();
        if (!tty || now - shown < std::chrono::milliseconds(150)) continue;
        shown = now;
        double part = expected ? std::min(0.99, double(lines) / double(expected)) : -1;
        std::string what = squeeze(last).substr(0, 44);
        for (char& x : what)
            if (static_cast<unsigned char>(x) < 32 || x == 127) x = ' ';
        std::string b = part < 0 ? std::to_string(lines) + " steps" : Screen::bar(part, 24, Screen::Blocks, colours(1), tick++) + " " + std::to_string(int(part * 100)) + "%";
        std::printf("\r\033[K%s  %s  %s  %s", label.c_str(), b.c_str(), duration(std::chrono::duration<double>(now - begun).count()).c_str(), what.c_str());
        std::fflush(stdout);
    }
    close(p[0]), close(to);
    int st = wait_for(c);
    std::string took = duration(std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count());
    if (tty) std::printf("\r\033[K%s  %s in %s\n", label.c_str(), st ? "failed" : "done", took.c_str());
    if (!st) return true;
    if (interrupted()) return std::fputs("\nStopped.\n", stderr), false;
    std::vector<std::string> errors;
    // make only says which step it was; what a tool had to say comes in lines before that, unlike "  CC      file.o"
    auto step = [](const std::string& l) { return l.starts_with("  ") && l.size() > 10 && l[2] >= 'A' && l[2] <= 'Z'; };
    for (size_t i = 0; i < tail.size(); ++i) {
        auto& l = tail[i];
        if (errors.empty() && l.find("***") != std::string::npos) {
            size_t a = i;
            while (a && i - a < 8 && !step(tail[a - 1])) --a;
            errors.assign(tail.begin() + long(a), tail.begin() + long(i));
        }
        if (l.find("error:") != std::string::npos || l.find("Error ") != std::string::npos || l.find("undefined ") != std::string::npos) errors.push_back(l);
    }
    std::fputs("\n", stderr);
    if (errors.empty()) errors.assign(tail.size() > 15 ? tail.end() - 15 : tail.begin(), tail.end());
    for (size_t i = 0; i < errors.size() && i < 20; ++i) std::fprintf(stderr, "  %s\n", errors[i].c_str());
    std::fprintf(stderr, "All of it is in %s\n", log.c_str());
    return false;
}
std::vector<std::pair<std::string, std::string>> fragments_of(const Config& c) {
    std::vector<std::pair<std::string, std::string>> v;
    for (auto& f : list_dir(c.conf("/etc/kernel/config.d")))
        if (f.ends_with(".config"))
            if (auto t = read_file(c.conf("/etc/kernel/config.d/" + f))) v.emplace_back(f, *t);
    return v;
}
uint64_t room(const std::string& d) {
    struct statvfs s;
    return statvfs(d.c_str(), &s) ? UINT64_MAX : uint64_t(s.f_bavail) * s.f_frsize;
}
int rp_with(std::vector<std::string> v) {
    v.insert(v.begin(), self());
    setenv("ALM_KERNEL", "1", 1);
    Spawn s;
    s.argv = std::move(v), s.in = 0;
    return run(s);
}
std::string used_modules() { // what "make localmodconfig" shall read; empty: what is loaded now
    std::vector<std::string> homes;
    if (const char* u = getenv("SUDO_USER"))
        each_line(read_file("/etc/passwd").value_or(""), [&](sv l) {
            if (l.starts_with(std::string(u) + ":")) {
                for (int i = 0; i < 5; ++i) l.remove_prefix(std::min(l.size(), l.find(':') + 1));
                homes.emplace_back(l.substr(0, l.find(':')));
            }
        });
    homes.push_back("/root");
    for (auto& d : list_dir("/home")) homes.push_back("/home/" + d);
    for (auto& h : homes)
        for (const char* f : {"/.config/modprobed.db", "/.config/modprobed-db/modprobed.db"})
            if (exists(h + f)) return h + f;
    return {};
}
std::string dracut(const std::string& release, const std::string& file) {
    std::string fresh = file + ".new";
    if (run(std::vector<std::string>{"dracut", "--force", "--quiet", "--kver", release, fresh}) || !exists(fresh)) return unlink(fresh.c_str()), "dracut failed";
    if (rename(fresh.c_str(), file.c_str())) return "cannot write " + file;
    return {};
}
} // namespace

namespace {
// A configuration as it was before our settings went in, so that one that is forgotten goes back to what it was.
// One that was changed by hand since counts as it is.
std::string without_ours(const std::string& tree, const std::string& config) {
    if (tree.empty() || config.empty() || read_file(tree + "/.alm-result") != config) return config;
    auto t = read_file(tree + "/.alm-base");
    return t && !t->empty() ? *t : config;
}
} // namespace

int initramfs_command(const Config& c, const std::vector<std::string>& args) {
    only_here(c);
    need_boot(c);
    Installed inst(c);
    auto v = inventory(c, inst, false);
    Boot b = boot(c, v);
    const Kernel* k = args.empty() ? in_use(v, b) : &pick(v, args[0]);
    if (!k || k->release.empty() || k->modules.empty()) fail("that kernel has no modules to make one from");
    if (!in_path("dracut")) fail("there is no dracut here (sys-kernel/dracut)");
    std::string f = k->initramfs.empty() ? "/boot/initramfs-" + k->release + ".img" : k->initramfs[0];
    if (f.ends_with(".efi")) fail(f + " is one file with the kernel; reinstall the kernel to make it again");
    std::printf(">>> %s\n", f.c_str());
    std::fflush(stdout);
    if (auto e = dracut(k->release, f); !e.empty()) fail(e);
    for (auto& x : k->copies)
        if (auto n = name_of(base_name(x.path)); n && n->what == Named::Initramfs && !n->old) {
            write_file(x.path + ".new", *read_file(f), 0600);
            if (rename((x.path + ".new").c_str(), x.path.c_str())) fail_errno(x.path);
            std::printf(">>> %s is the same\n", x.path.c_str());
        }
    struct stat st;
    if (!stat(f.c_str(), &st)) std::printf("%s\n", human(uint64_t(st.st_size)).c_str());
    return 0;
}

namespace {
// Settings that stock sources do not have bring their patch along, and take it away with them. False: the answer was no.
bool settle_patches(const Config& c, const Settings& set, const Kernel& k, const Pkg& pkg, bool ask) {
    std::string cp = cp_of(k.package), version = k.package.substr(cp.size() + 1), dir = c.conf(patch_dir) + "/" + k.package + "/";
    const std::string ours = "50-alm-", series = series_of(version);
    auto want = needs(set);
    for (auto& f : list_dir(dir)) {
        if (!f.starts_with(ours)) continue;
        if (std::any_of(want.begin(), want.end(), [&](auto& n) { return f == ours + n.patch + ".patch" || f == ours + n.patch + ".patch.off"; })) continue;
        if (unlink((dir + f).c_str())) fail_errno(dir + f);
        std::printf("Patch          %s is not needed by any setting now, and was taken away\n", f.c_str());
    }
    rmdir(dir.c_str());
    if (want.empty()) return true;
    const bool track = set.of("track") == "yes";
    auto known = known_patches(c);
    struct Get {
        std::string name, file;
        std::vector<Known> from; // the first that fits: a newer one, then the known one
        std::string old;         // what is there now
    };
    std::vector<Get> get;
    bool fresh = false;
    for (auto& n : want) {
        std::string file = dir + ours + n.patch + ".patch";
        if (exists(file + ".off")) continue;
        const bool have = exists(file);
        if (have && !track) continue;
        auto mine = patches_for(patches(c), k.package, pkg.slot);
        if (std::any_of(mine.begin(), mine.end(), [&](auto& p) { return p.file != file && (p.name == "50-" + n.patch + ".patch" || read_file(p.file).value_or("").find("config " + n.symbol + "\n") != std::string::npos); })) continue;
        if (!have && has_symbol(k.tree, n.symbol)) {
            auto was = patched_with(pkg);
            if (!was || std::none_of(was->begin(), was->end(), [&](auto& x) { return x.first == ours + n.patch + ".patch"; })) continue; // these sources have it by themselves
        }
        const Known* f = nullptr;
        for (auto& x : known) // the one for exactly these sources before one for all
            if (x.name == n.patch && x.series == series && (x.only.empty() || cp == "sys-kernel/" + x.only) && (!f || (f->only.empty() && !x.only.empty()))) f = &x;
        auto iuse = pkg.meta("IUSE"), use = pkg.meta("USE");
        if (n.patch == "prjc" && (" " + std::string(iuse) + " ").find(" experimental ") != std::string::npos && (" " + std::string(use) + " ").find(" experimental ") == std::string::npos) {
            std::printf(" ! %s: Gentoo's own patches for %s may have it. Put \"%s experimental\" into /etc/portage/package.use, install the sources again, then build\n", n.setting.c_str(), k.package.c_str(), cp.c_str());
            continue;
        }
        Get g{n.patch, file, {}, have ? read_file(file).value_or("") : ""};
        if (track) {
            std::string why;
            if (auto x = newest_patch(n.patch, series, why, cp == "sys-kernel/cachyos-sources")) {
                bool same = f && f->url.find(x->id) != std::string::npos;
                if (have && (tracked_id(g.old) == x->id || blob_id(file) == x->id || (same && tracked_id(g.old).empty()))) {
                    std::printf("Patch          %s: the newest is there\n", n.setting.c_str());
                    continue;
                }
                if (!same) {
                    if (f) x->expects = f->expects, x->finds = f->finds;
                    g.from.push_back(*x), fresh = true;
                }
            } else std::printf(" ! No newer patch for %s: %s\n", n.setting.c_str(), why.c_str());
        }
        if (have && g.from.empty()) continue;
        if (f && !have) g.from.push_back(*f);
        if (g.from.empty()) {
            std::printf(" ! %s needs a patch, and none is known for %s, so it is left out; \"alm kernel patches add ADDRESS\" if you have one%s\n", n.setting.c_str(), series.c_str(), track ? "" : ", track=yes looks for one");
            continue;
        }
        std::printf(have ? "Patch          %s has a newer one: %s\n" : "Patch          %s needs one: %s\n", n.setting.c_str(), g.from[0].url.c_str());
        if (!g.from[0].id.empty()) std::printf("               not checked by anybody; %s %s\n", g.from[0].url.find("/compare/") != std::string::npos ? "commit" : "file", g.from[0].id.c_str());
        get.push_back(std::move(g));
    }
    if (get.empty()) return true;
    if (!agree(std::string(get.size() == 1 ? "Download it? Its code will run in the kernel" : "Download these? Their code will run in the kernel") + (fresh ? ", and what is new was not checked by anybody." : "."), ask)) return false;
    // What the sources have in them now, to take it out for the trial. Unknown when one of those files is gone or another by now.
    auto was = patched_with(pkg);
    std::optional<std::vector<std::string>> in;
    {
        auto mine = patches_for(patches(c), k.package, pkg.slot);
        auto now = digests(mine);
        if (!was || was->empty()) in.emplace();
        else if (std::all_of(was->begin(), was->end(), [&](auto& x) { return now.count(x.first) && now[x.first] == x.second; })) {
            in.emplace();
            for (auto& p : mine)
                if (was->count(p.name)) in->push_back(read_file(p.file).value_or(""));
        }
    }
    // All of them are fetched first: one that is not what it should be changes nothing.
    std::vector<std::vector<std::string>> texts;
    for (auto& g : get) {
        texts.emplace_back();
        for (size_t i = 0; i < g.from.size(); ++i) {
            auto& f = g.from[i];
            if (f.id.empty()) {
                texts.back().push_back(fetch_known(f, k.tree));
                continue;
            }
            try {
                std::string t = fetch_known(f, k.tree);
                texts.back().push_back(tracked_mark + f.id + " " + f.url + "\n" + t);
            } catch (const std::exception& e) {
                std::printf(" ! %s\n", e.what());
                texts.back().push_back("");
            }
        }
    }
    make_dirs(dir);
    for (size_t j = 0; j < get.size(); ++j) {
        auto& g = get[j];
        bool done = false;
        for (size_t i = 0; i < g.from.size() && !done; ++i) {
            if (texts[j][i].empty()) continue;
            write_file(g.file, texts[j][i]);
            auto mine = patches_for(patches(c), k.package, pkg.slot);
            // Made for one state of a series; a later correction of the same lines is enough for it not to fit.
            std::vector<std::string> wanted;
            for (auto& p : mine) wanted.push_back(read_file(p.file).value_or(""));
            auto good = in ? fit_instead(k.tree, *in, wanted) : std::optional<bool>();
            if (!good && !g.from[i].id.empty()) std::printf(" ! Whether the newer patch \"%s\" fits cannot be told before the sources are new\n", g.name.c_str());
            if (good.value_or(true)) {
                done = true;
                break;
            }
            std::printf(" ! The %spatch \"%s\" does not fit %s, so it is left out:\n", g.from[i].id.empty() ? "" : "newer ", g.name.c_str(), k.package.c_str());
            std::vector<std::string> why;
            auto f = fits(mine, k.tree, why);
            for (size_t m = 0; m < f.size(); ++m)
                if (mine[m].file == g.file && f[m] == Fit::No) each_line(why[m], [](sv l) { std::printf("   %.*s\n", int(l.size()), l.data()); });
        }
        if (done) continue;
        if (g.old.empty()) unlink(g.file.c_str());
        else write_file(g.file, g.old), std::printf("Patch          %s stays as it was\n", g.name.c_str());
    }
    rmdir(dir.c_str());
    return true;
}
} // namespace

int build_command(const Config& c, std::vector<std::string> args, bool ask) {
    std::string from, what;
    bool menu = false, clean = false, place = true;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--config" && i + 1 < args.size()) from = args[++i];
        else if (args[i].starts_with("--config=")) from = args[i].substr(9);
        else if (args[i] == "--menu") menu = true;
        else if (args[i] == "--clean") clean = true;
        else if (args[i] == "--no-install") place = false;
        else if (args[i].starts_with("-")) fail("unknown option " + args[i]);
        else if (what.empty()) what = args[i];
        else fail("one kernel at a time");
    }
    only_here(c);
    if (place) need_boot(c);
    auto inst = std::make_unique<Installed>(c);
    auto all = inventory(c, *inst, false);
    const Kernel* found = nullptr;
    if (!what.empty()) found = &pick(all, what, true);
    else {
        std::string l = real_path("/usr/src/linux");
        for (auto& k : all)
            if (!found && !k.tree.empty() && k.tree == l && exists(k.tree + "/Makefile")) found = &k;
        for (auto& k : all)
            if (!found && !k.tree.empty() && !k.dist && exists(k.tree + "/Makefile")) found = &k;
        if (!found) fail("there are no kernel sources here; alm kernel install NAME");
    }
    Kernel k = *found;
    Settings set = Settings::load(c);
    if (c.root.empty() && !k.package.empty() && !cp_of(k.package).ends_with("-bin") && !k.tree.empty())
        if (auto* p = installed_as(*inst, k.package); p && !settle_patches(c, set, k, *p, ask)) return std::puts("Nothing was changed."), 130;
    if (k.dist) { // a package like any other; its recipe reads the same settings and patches
        if (cp_of(k.package).ends_with("-bin")) fail(k.package + " comes built already; your settings and patches need one that is built here, like sys-kernel/gentoo-kernel");
        std::vector<std::string> v{"--oneshot"};
        if (ask) v.insert(v.begin(), "--ask");
        v.push_back("=" + k.package);
        if (!set.of("builtin").empty()) std::puts(" ! builtin counts for kernels built from sources here; the recipe of this one does not know it");
        return rp_with(v);
    }
    if (k.tree.empty() || !exists(k.tree + "/Makefile")) fail(k.name() + " has no sources (any more)" + (k.package.empty() ? "" : "; alm --oneshot =" + k.package + " brings them back"));
    if (!c.root.empty()) fail("not with --root");
    const Pkg* pkg = k.package.empty() ? nullptr : installed_as(*inst, k.package);
    auto mine = pkg ? patches_for(patches(c), k.package, pkg->slot) : std::vector<Patch>();
    bool again = false; // the sources have other patches than wanted
    std::string note;
    if (pkg) {
        auto was = patched_with(*pkg);
        if (was) again = *was != digests(mine);
        else if (!mine.empty()) {
            std::vector<std::string> why;
            for (auto x : fits(mine, k.tree, why)) again = again || x != Fit::Already;
        }
        if (again) {
            std::vector<std::string> why;
            auto f = fits(mine, k.tree, why);
            // Against sources that have other patches only a hint; the recipe has the last word.
            if (!was || was->empty())
                for (size_t i = 0; i < f.size(); ++i)
                    if (f[i] == Fit::No) fail(mine[i].name + " does not fit " + k.package + ":\n" + why[i] + "\nalm kernel patches off " + mine[i].name + " leaves it out");
        }
    }
    // Which configuration to start from.
    std::string base, base_name_;
    if (from == "running" || (from.empty() && !exists(k.tree + "/.config"))) {
        Boot b = boot(c, all);
        const Kernel* u = in_use(all, b);
        if (u) base = without_ours(u->tree, config_of(c, *u)), base_name_ = "that of " + u->release;
        if (base.empty() && exists("/proc/config.gz")) { // in a container, or when nothing is installed yet
            Spawn s;
            s.argv = {"gzip", "-dc", "/proc/config.gz"};
            if (auto r = capture(s); !r.status) base = r.out, base_name_ = "that of the running kernel";
        }
        if (base.empty() && from == "running") fail("the configuration of the running kernel is not known");
        if (base.empty()) base_name_ = "the default one of the kernel";
    } else if (from.empty()) base = without_ours(k.tree, read_file(k.tree + "/.config").value_or("")), base_name_ = k.tree + "/.config";
    else if (from == "default") base_name_ = "the default one of the kernel";
    else {
        auto t = read_file(from);
        if (!t || read_kconfig(*t).size() < 20) fail(from + " is not a kernel configuration");
        base = *t, base_name_ = from;
    }
    // Tools.
    Make m;
    m.tree = k.tree;
    for (char** e = environ; *e; ++e)
        if (const char* eq = std::strchr(*e, '=')) {
            std::string n(static_cast<const char*>(*e), eq);
            static const char* const none[] = {"ARCH", "KBUILD_OUTPUT", "CROSS_COMPILE", "MAKEFLAGS", "MFLAGS", "CFLAGS", "LDFLAGS", "O", "V", "W", "LLVM", "KCFLAGS", "INSTALL_PATH", "INSTALL_MOD_PATH", "KCONFIG_CONFIG", "LOCALVERSION"};
            if (std::none_of(std::begin(none), std::end(none), [&](auto* x) { return n == x; })) m.env[n] = eq + 1;
        }
    m.env["LC_ALL"] = "C";
    std::string lto = set.of("lto"), cc = set.of("compiler");
    bool lto_on = lto == "thin" || lto == "full";
    auto kc = read_kconfig(base);
    bool clang = lto_on || cc == "clang" || (cc.empty() && kc.contains("CONFIG_CC_IS_CLANG"));
    m.base = {"make", "-C", k.tree, "--no-print-directory"};
    if (clang) {
        std::string dir;
        if (!in_path("clang") || !in_path("ld.lld")) {
            std::vector<std::string> v;
            for (auto& d : list_dir("/usr/lib/llvm"))
                if (exists("/usr/lib/llvm/" + d + "/bin/clang") && exists("/usr/lib/llvm/" + d + "/bin/ld.lld")) v.push_back(d);
            std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return compare_releases(a, b) < 0; });
            if (v.empty() && (lto_on || cc == "clang")) fail("clang and lld are needed for this (llvm-core/clang, llvm-core/lld)");
            if (v.empty()) clang = false;
            else dir = "/usr/lib/llvm/" + v.back() + "/bin/";
        }
        if (clang) m.base.push_back("LLVM=" + (dir.empty() ? std::string("1") : dir));
    }
    if (!clang && !in_path("gcc")) fail("there is no gcc here");
    std::string flags;
    if (set.of("optimize") == "3") flags += " -O3";
    if (auto cpu = set.of("cpu"); cpu.starts_with("v")) flags += " -march=x86-64-" + cpu;
    else if (cpu == "native" && read_file(k.tree + "/arch/x86/Kconfig.cpu").value_or("").find("config X86_NATIVE_CPU") == std::string::npos) flags += " -march=native";
    if (!flags.empty()) m.base.push_back("KCFLAGS=" + flags.substr(1));
    each_word(c.get("MAKEOPTS"), [&](sv w) { m.jobs.emplace_back(w); });
    if (std::none_of(m.jobs.begin(), m.jobs.end(), [](auto& j) { return j.starts_with("-j") || j.starts_with("--jobs"); })) m.jobs.push_back("-j" + std::to_string(std::max(1u, std::thread::hardware_concurrency())));
    std::string lack;
    for (auto& [prog, package] : std::map<std::string, std::string>{{"make", "dev-build/make"}, {"bc", "sys-devel/bc"}, {"flex", "sys-devel/flex"}, {"bison", "sys-devel/bison"}, {"perl", "dev-lang/perl"}})
        if (!in_path(prog)) lack += " " + package;
    auto fragments = fragments_of(c);
    std::vector<std::string> texts;
    for (auto& [n, t] : fragments) texts.push_back(t);
    auto wanted = read_kconfig(merge_kconfig(base, texts));
    if (auto it = wanted.find("CONFIG_DEBUG_INFO_BTF"); it != wanted.end() && it->second == "y" && !in_path("pahole")) lack += " dev-util/pahole";
    if (!lack.empty()) fail("needed for building this:" + lack);

    std::printf("Sources        %s%s\n", k.tree.c_str(), k.package.empty() ? "" : (", " + k.package).c_str());
    std::printf("Configuration  %s\n", base_name_.c_str());
    for (auto& [n, v] : set.chosen) std::printf("               %s=%s\n", n.c_str(), v.c_str());
    for (auto& r : set.raw) std::printf("               %s\n", r.c_str());
    for (auto& [n, t] : fragments)
        if (n != "90-alm.config") std::printf("               /etc/kernel/config.d/%s\n", n.c_str());
    for (auto& p : mine) std::printf("Patch          %s\n", p.name.c_str());
    if (again) std::printf("               %s is installed again first, since it was patched differently\n", k.package.c_str());
    std::printf("Compiler       %s%s, %s\n", clang ? "clang" : "gcc", flags.c_str(), join(m.jobs).c_str());
    for (auto& r : set.remarks()) std::printf(" ! %s\n", r.c_str());
    if (uint64_t free = room(k.tree); free < (6ull << 30)) std::printf(" ! Only %s are free there; a large configuration needs more\n", human(free).c_str());
    if (!agree(place ? "Build and install it?" : "Build it?", ask)) return std::puts("Nothing was changed."), 130;

    handle_signals();
    if (again) {
        if (rp_with({"--oneshot", "--usepkg=n", "=" + k.package})) return 1;
        inst = std::make_unique<Installed>(c), pkg = installed_as(*inst, k.package);
        if (!pkg) fail(k.package + " is gone");
    }
    // Objects older than a change of the sources cannot be told by their dates: a patch that is taken out leaves old dates.
    std::string stamp_file = k.tree + "/.alm-built", stamp = pkg ? std::string(trim(read_file(pkg->dir + "/BUILD_TIME").value_or(""))) + "\n" : "own\n";
    for (auto& [n, d] : digests(mine)) stamp += d + " " + n + "\n";
    stamp += join(std::vector<std::string>(m.base.begin() + 4, m.base.end())) + "\n";
    std::string log = "/var/log/alm-kernel/" + base_name(k.tree) + ".log";
    make_dirs(dir_name(log));
    write_file(log, "");
    size_t lines = 0;
    bool built_before = exists(k.tree + "/vmlinux") || exists(k.tree + "/vmlinux.o") || exists(k.tree + "/include/config/auto.conf");
    std::string was = read_file(stamp_file).value_or("");
    if (built_before && (clean || (was.empty() ? again : was != stamp)))
        if (!logged(m.spawn({"clean"}), log, "Cleaning  ", 0, lines)) return 1;
    bool from_nothing = !exists(k.tree + "/vmlinux.o") && !exists(k.tree + "/built-in.a");
    if (base.empty()) {
        if (!logged(m.spawn({"defconfig"}), log, "Defaults  ", 0, lines)) return 1;
        base = read_file(k.tree + "/.config").value_or("");
    } else if (exists(k.tree + "/.config") && !from.empty()) write_file(k.tree + "/.config.before-alm", *read_file(k.tree + "/.config"), 0644);
    write_file(k.tree + "/.config", merge_kconfig(base, texts));
    if (!logged(m.spawn({"olddefconfig"}), log, "Settings  ", 0, lines)) return 1;
    if (set.of("modules") == "used") {
        std::string db = used_modules();
        std::printf("Only modules used so far: %s\n", db.empty() ? "those that are loaded now" : db.c_str());
        Spawn s = m.spawn({"localmodconfig"});
        if (!db.empty()) s.argv.push_back("LSMOD=" + db);
        // It may ask about what depends on the ones left out; the defaults are right.
        s.argv.insert(s.argv.begin(), {"bash", "-c", "yes '' 2>/dev/null | \"$@\"", "alm"});
        if (!logged(s, log, "Modules   ", 0, lines) || !logged(m.spawn({"olddefconfig"}), log, "Settings  ", 0, lines)) return 1;
    }
    if (auto in = set.of("builtin"); in == "used" || in == "most") {
        std::string db = used_modules(), now = read_file(k.tree + "/.config").value_or(""), all_y;
        std::set<std::string> yours; // a setting of your own has the last word
        for (auto& [n, v] : read_kconfig(merge_kconfig("", texts))) yours.insert(n);
        if (set.of("ntsync") == "yes") yours.erase("CONFIG_NTSYNC"); // "yes" is a module only as long as nobody asks for more
        auto used = module_names(read_file(db.empty() ? "/proc/modules" : db).value_or(""));
        for (auto& x : module_names(read_file("/proc/modules").value_or(""))) used.push_back(x);
        auto b = build_in(k.tree, now, used, in == "most", yours, modules_set_up(c));
        for (auto& x : b.in) all_y += "CONFIG_" + x + "=y\n";
        write_file(k.tree + "/.config", merge_kconfig(now, {all_y}));
        if (!logged(m.spawn({"olddefconfig"}), log, "Settings  ", 0, lines)) return 1;
        auto then = read_kconfig(read_file(k.tree + "/.config").value_or(""));
        size_t done = 0, modules = 0;
        for (auto& x : b.in) done += then["CONFIG_" + x] == "y";
        for (auto& [n, v] : then) modules += v == "m";
        std::printf("Built in       %zu drivers and parts that were modules; %zu stay modules\n", done, modules);
        if (!b.firmware.empty()) std::printf("               %zu of those load a file from the disk, so they have to\n", b.firmware.size());
        if (!b.set_up.empty()) std::printf("               %zu stay modules because modprobe.d names them: %s\n", b.set_up.size(), join(b.set_up).c_str());
    }
    write_file(k.tree + "/.alm-base", base), write_file(k.tree + "/.alm-result", read_file(k.tree + "/.config").value_or(""));
    if (menu) {
        Spawn s = m.spawn({"nconfig"});
        s.in = 0;
        if (run(s)) {
            s = m.spawn({"menuconfig"}), s.in = 0;
            if (run(s)) fail("the menu needs sys-libs/ncurses");
        }
    } else
        for (auto& u : unmet(read_file(k.tree + "/.config").value_or(""), texts)) std::printf(" ! %s\n", u.c_str());
    if (std::string f = k.tree + "/Makefile", now = read_file(f).value_or(""), then = named_makefile(now, set.of("only_name") == "yes" && !set.of("name").empty()); then != now) {
        struct stat st; // with the time of before, it is still the package's file
        bool good = !stat(f.c_str(), &st);
        write_file(f, then, 0644);
        struct timespec t[2] = {st.st_atim, st.st_mtim};
        if (good) utimensat(AT_FDCWD, f.c_str(), t, 0);
    }
    // kernelrelease answers from include/config/auto.conf, which is of the last build until something renews it.
    if (!logged(m.spawn({"syncconfig"}), log, "Settings  ", 0, lines)) return interrupted() ? 130 : 1;
    std::string release;
    auto ask_release = [&] {
        auto rel = capture(m.spawn({"-s", "kernelrelease"}));
        release = trim(rel.out);
        if (rel.status || release.empty() || release.find_first_of("/ \n") != std::string::npos) fail("make kernelrelease said \"" + release + "\"");
    };
    ask_release();
    for (auto& x : all)
        if (x.release == release && !x.tree.empty() && x.tree != k.tree) fail(release + " is there already, built from " + x.tree + "; choose another name: alm kernel options name=...");
    std::printf(">>> Building %s\n", release.c_str());
    std::fflush(stdout);
    size_t expected = std::strtoull(std::string(trim(read_file("/var/lib/alembique/kernel-steps").value_or(""))).c_str(), nullptr, 10);
    if (interrupted()) return 130;
    write_file(stamp_file, stamp);
    if (!logged(m.spawn({}, true), log, "Building  ", from_nothing ? expected : 0, lines)) return interrupted() ? 130 : 1;
    if (from_nothing) make_dirs("/var/lib/alembique"), write_file("/var/lib/alembique/kernel-steps", std::to_string(lines) + "\n");
    auto img = capture(m.spawn({"-s", "image_name"}));
    std::string image = k.tree + "/" + std::string(trim(img.out));
    if (img.status || !exists(image)) fail("there is no image after the build");
    ask_release();
    // Under a wrong name it would take the place of another kernel.
    if (auto inside = image_release(image); !inside.empty() && inside != release) fail("the image says it is " + inside + ", make says " + release + "; nothing was installed");
    if (!place) return std::printf(">>> Built, not installed: %s\n", image.c_str()), 0;

    // ---- into the system ----
    struct stat st;
    uint64_t need = stat(image.c_str(), &st) ? 0 : uint64_t(st.st_size), largest = 0;
    for (auto& x : all)
        for (auto& f : x.initramfs)
            if (!stat(f.c_str(), &st)) largest = std::max(largest, uint64_t(st.st_size));
    need += largest + (16u << 20);
    if (room("/boot") < need) fail("/boot has " + human(room("/boot")) + " free, about " + human(need) + " are needed. It is built; make room (alm kernel clean) and do this again");
    if (k.running && k.release == release) std::puts(" ! This one is running. Modules that are not loaded yet will not fit it until the next start.");
    if (!snapshot_before(c, "installing kernel " + release)) return 1;
    std::vector<std::string> strip{"modules_install"};
    if (set.of("debug") != "full") strip.push_back("INSTALL_MOD_STRIP=1");
    bool has_modules = read_kconfig(read_file(k.tree + "/.config").value_or(""))["CONFIG_MODULES"] == "y";
    if (has_modules && !logged(m.spawn(strip, true), log, "Modules   ", 0, lines)) return 1;
    // Modules of other packages are built against /usr/src/linux.
    std::string link = "/usr/src/linux", now = link_target(link);
    if (struct stat ls; lstat(link.c_str(), &ls) || S_ISLNK(ls.st_mode)) {
        if (now != base_name(k.tree)) {
            unlink(link.c_str());
            if (symlink(base_name(k.tree).c_str(), link.c_str())) fail_errno(link);
            std::printf(">>> /usr/src/linux is %s\n", base_name(k.tree).c_str());
        }
    }
    int trouble = 0;
    if (has_modules) {
        if (in_path("dkms") && !list_dir("/var/lib/dkms").empty()) {
            Spawn s;
            s.argv = {"dkms", "autoinstall", "-k", release};
            if (!logged(s, log, "Dkms      ", 0, lines)) ++trouble;
        }
        Tree tree(c);
        std::vector<std::string> v;
        for (Pkg* p : inst->all) {
            if (p->dir.empty()) continue;
            bool mod = false, dkms = false;
            each_word(read_file(p->dir + "/INHERITED").value_or(""), [&](sv w) { mod = mod || w == "linux-mod-r1" || w == "linux-mod"; });
            if (!mod) continue;
            auto files = read_file(p->dir + "/CONTENTS").value_or("");
            dkms = files.find("/dkms.conf ") != std::string::npos;
            if (!dkms && files.find("/lib/modules/") != std::string::npos) {
                // The version that is here, unless no repository has it any more.
                auto& there = tree.versions(p->cp);
                bool same = std::any_of(there.begin(), there.end(), [&](Pkg* q) { return q->ver == p->ver; });
                v.push_back(same ? "=" + p->cpv() : std::string(p->cp) + ":" + std::string(p->slot.substr(0, p->slot.find('/'))));
            }
        }
        if (!v.empty()) {
            std::printf(">>> Modules of other packages: %s\n", join(v).c_str());
            v.insert(v.begin(), {"--oneshot", "--usepkg=n"});
            setenv("ALM_SNAPSHOTS", "no", 1);
            if (rp_with(v)) ++trouble, std::puts(" ! Not all of them were built for this kernel.");
        }
        run({"depmod", release});
    }
    std::vector<std::string> v{"installkernel", release, image, k.tree + "/System.map", "/boot"};
    make_dirs("/boot");
    if (in_path("installkernel")) {
        Spawn s;
        s.argv = v, s.cwd = k.tree;
        // One of its scripts can fail after the kernel is in place; what is there is looked at below.
        if (!logged(s, log, "To /boot  ", 0, lines)) {
            if (interrupted()) return 130;
            ++trouble, std::puts(" ! installkernel or one of its scripts failed.");
        }
    } else {
        for (auto& [f, t] : std::vector<std::pair<std::string, std::string>>{{image, "vmlinuz-"}, {k.tree + "/System.map", "System.map-"}, {k.tree + "/.config", "config-"}}) {
            std::string to = "/boot/" + t + release;
            if (exists(to)) rename(to.c_str(), (to + ".old").c_str());
            write_file(to, *read_file(f), 0644);
        }
    }
    // Not every installation of installkernel makes one.
    inst = std::make_unique<Installed>(c), all = inventory(c, *inst, false);
    auto it = std::find_if(all.begin(), all.end(), [&](auto& x) { return x.release == release; });
    if (it == all.end() || it->image.empty()) fail("installkernel left no image of " + release + " in /boot; see " + log);
    if (has_modules && it->initramfs.empty() && in_path("dracut")) {
        std::puts(">>> An initramfs"), std::fflush(stdout);
        if (auto e = dracut(release, "/boot/initramfs-" + release + ".img"); !e.empty()) ++trouble, std::printf(" ! %s\n", e.c_str());
    }
    if (auto s = update_menu(c); !s.empty()) std::printf(">>> %s\n", s.c_str());
    all = inventory(c, *inst, false);
    Boot b = boot(c, all);
    for (auto& r : check(c, all, b, *inst))
        if (r.bad && r.text.find(release) != std::string::npos) ++trouble, std::printf(" ! %s\n", r.text.c_str());
    std::printf(">>> %s is installed%s\n", release.c_str(), trouble ? ", but see above before you start it" : "");
    return trouble != 0;
}

namespace {
// Lets one version in that is marked as testing. False: something else is in its way.
bool accept_testing(const Config& c, Tree& tree, const std::string& cp, const std::string& ver) {
    std::string f = c.conf("/etc/portage/package.accept_keywords");
    if (is_dir(f) || !exists(f)) make_dirs(f), f += "/alm-kernel";
    std::string old = read_file(f).value_or(""), hint;
    for (Pkg* p : tree.versions(cp))
        if (p->ver == ver) hint = c.keyword_hint(*p);
    if (hint.empty() || hint == "**") return false;
    write_file(f, old + (old.empty() || old.ends_with("\n") ? "" : "\n") + "=" + cp + "-" + ver + " " + hint + "\n");
    Config now(c.root);
    Tree t(now);
    Context ctx(now);
    t.generate = [&](const std::string& e, int r) { return ctx.metadata(e, r); };
    for (Pkg* p : t.versions(cp))
        if (p->ver == ver && now.is_visible(*p)) return std::printf(">>> =%s-%s %s, in %s\n", cp.c_str(), ver.c_str(), hint.c_str(), f.c_str()), true;
    old.empty() ? void(unlink(f.c_str())) : write_file(f, old);
    return false;
}
} // namespace

int install_command(const Config& c, std::vector<std::string> args, bool ask, bool update) {
    std::string name;
    bool testing = std::erase(args, "--testing") > 0;
    std::vector<std::string> pass;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--config" && i + 1 < args.size()) pass.push_back(args[i]), pass.push_back(args[++i]);
        else if (args[i].starts_with("-")) pass.push_back(args[i]);
        else if (name.empty()) name = args[i];
        else fail("one kernel at a time");
    }
    only_here(c);
    need_boot(c);
    if (update && name.empty()) {
        Installed inst(c);
        auto v = inventory(c, inst, false);
        if (auto* k = in_use(v, boot(c, v)); k && cp_of(k->package) == "sys-kernel/cachyos-sources") name = "cachyos-sources";
    }
    // No repository has these: they come from where CachyOS releases them.
    if (std::string n = name.substr(name.starts_with("=") ? 1 : 0); true) {
        if (n.starts_with("sys-kernel/")) n.erase(0, 11);
        if (n == "cachyos" || n == "cachyos-sources" || n.starts_with("cachyos-sources-") || (n.starts_with("cachyos-") && std::isdigit(static_cast<unsigned char>(n[8])))) {
            std::string v = n == "cachyos" || n == "cachyos-sources" ? "" : n.substr(n.starts_with("cachyos-sources-") ? 16 : 8);
            int at = c.repo_index("local");
            if (v.empty() || at < 0 || !exists(c.repos[at].path + "/sys-kernel/cachyos-sources/cachyos-sources-" + v + ".ebuild")) {
                std::string got = cachyos_sources(c, v, testing, ask);
                if (got.empty()) return std::puts("Nothing was installed."), 130;
                if (testing) pass.push_back("--testing");
                pass.push_back("cachyos-sources-" + got);
                return install_command(Config(""), pass, ask, update);
            }
        }
    }
    Tree tree(c);
    std::unique_ptr<Context> ctx; // for recipes that no cache knows
    if (c.root.empty()) ctx = std::make_unique<Context>(c), tree.generate = [&](const std::string& e, int r) { return ctx->metadata(e, r); };
    auto known = kernel_packages(c, tree);
    Wanted w;
    if (name.empty()) {
        if (!update) fail("which one? \"alm kernel available\" lists them");
        Installed inst(c);
        auto v = inventory(c, inst, false);
        const Kernel* k = in_use(v, boot(c, v));
        std::string cp = k ? cp_of(k->package) : "";
        if (cp.empty())
            for (auto& x : v)
                if (cp.empty() && !x.package.empty()) cp = cp_of(x.package);
        if (cp.empty()) fail("no installed kernel comes from a package; alm kernel install NAME");
        w.cp = cp;
    } else w = resolve(known, name);
    bool dist = known.contains(w.cp) && known[w.cp];
    std::string atom = w.version.empty() ? w.cp : "=" + w.cp + "-" + w.version;
    // What would come? Nothing new is no reason to build again.
    std::string best;
    for (Pkg* p : tree.versions(w.cp))
        if (best.empty() && (!w.version.empty() ? std::string(p->ver) == w.version : c.is_visible(*p) || (testing && p->ver.find("9999") == std::string::npos && c.keyword_hint(*p) != "**"))) best = p->ver;
    if (best.empty()) fail(w.version.empty() ? "every version of " + w.cp + " is masked; --testing takes the newest that is only marked as testing" : "there is no " + atom.substr(1));
    for (Pkg* p : tree.versions(w.cp)) {
        if (p->ver != best || c.is_visible(*p)) continue;
        std::string n = w.cp + "-" + best;
        if (c.keyword_hint(*p) == "**") fail(n + " has no keyword for this kind of processor, so nobody says that it works; \"alm -p =" + n + "\" says why");
        if (!testing && !ask) fail(n + " is marked as testing; --testing accepts it");
        if (!testing && !agree(n + " is marked as testing. Accept this version?", ask)) return 130;
        if (!accept_testing(c, tree, w.cp, best)) fail(n + " stays masked for another reason; \"alm -p =" + n + "\" says why");
        if (w.version.empty()) atom = "=" + n;
        break;
    }
    bool here = false;
    {
        Installed inst(c);
        for (Pkg* p : inst.versions(w.cp)) here = here || p->ver == best;
    }
    if (here && update && dist) return std::printf("%s-%s is installed already; nothing newer is there.\n", w.cp.c_str(), best.c_str()), 0;
    if (!here || dist) {
        std::vector<std::string> v;
        if (ask) v.push_back("--ask");
        if (update) v.insert(v.end(), {"--update"});
        if (w.cp.ends_with("-bin") && (!Settings::load(c).chosen.empty() || !patches(c).empty())) std::puts(" ! This one comes built already: your settings and patches do not get into it.");
        v.push_back(atom);
        if (int r = rp_with(v)) return r;
    }
    Installed inst(c);
    auto v = inventory(c, inst, false);
    const Kernel* k = nullptr;
    for (auto& x : v)
        if (x.package == w.cp + "-" + best && (!k || !x.release.empty())) k = &x;
    if (!k) return std::puts("Nothing was installed."), 1; // the answer was no
    if (dist) {
        if (auto s = update_menu(c); !s.empty()) std::printf(">>> %s\n", s.c_str());
        int bad = 0;
        for (auto& r : check(c, v, boot(c, v), inst))
            if (r.bad && !k->release.empty() && r.text.find(k->release) != std::string::npos) ++bad, std::printf(" ! %s\n", r.text.c_str());
        return bad != 0;
    }
    if (here && update && !k->release.empty() && k->bootable) return std::printf("%s is built from the newest sources already. \"alm kernel build\" does it again.\n", k->release.c_str()), 0;
    pass.push_back(base_name(k->tree));
    return build_command(c, pass, ask);
}
} // namespace rp::kernel
