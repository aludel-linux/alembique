// What goes beyond the settings a kernel has by itself: patches that are known to bring a feature,
// drivers built into the image, and settings that go well together.
#include "hash.hpp"
#include "kernels.hpp"
#include "sys.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace rp::kernel {
// ---- known patches ---------------------------------------------------------------------------------
// Each is one exact state, with a checksum, since branches move. The work of others, taken from where they publish it:
// https://github.com/CachyOS/linux, https://github.com/CachyOS/kernel-patches, https://github.com/firelzrd/bore-scheduler; the authors are named in the patches.
#define CACHY_RANGE(count, commit) "https://github.com/CachyOS/linux/compare/" commit "~" #count "..." commit ".diff"
#define CACHY_FILE(path) "https://raw.githubusercontent.com/CachyOS/kernel-patches/54512f714f1a14813933fa7d3974fa47d09783ca/" path
#define BORE_FILE(version) "https://raw.githubusercontent.com/firelzrd/bore-scheduler/09d41733c49af7eaa1709e4cff32166b8097af29/patches/stable/0001-linux" version "-bore-7.0.6.patch"
// A later correction of the kernel put a line of its own next to one that this adds. Only what is around it changes.
#define BESIDE_COLLAPSE \
    " \ttp->rx_opt.dsack = 0;\n \ttp->rx_opt.num_sacks = 0;\n \ttp->rcv_ooopack = 0;\n+\ttp->fast_ack_mode = 0;\n", \
        " \ttp->rx_opt.num_sacks = 0;\n \ttp->rcv_ooopack = 0;\n \ttp->rcv_collapse_credit = 0;\n+\ttp->fast_ack_mode = 0;\n"
static const Known built_in[] = {
    {"bbr3", "6.18", "52bb328b8b42b414cb58dea39ffded206c4b92f1762e5d8995d5c88cf4b6f0f5", CACHY_RANGE(2, "e09e7cdbac6d29c8930e2a1641139449f0248781"), BESIDE_COLLAPSE},
    {"bbr3", "7.3", "7712d7008e3e68ed8a8d194a8f5525cd446f24afe7947e41426e6f4bb489266e", CACHY_RANGE(2, "a52f724cc56d9bbd996d87eee693cc21c2520777"), BESIDE_COLLAPSE},
    {"bbr3", "7.4", "f0853a8376a619d3648a3ea1b6ff80c519e72fa6e14b130777817baa1513c439", CACHY_RANGE(2, "52d4c20f28047c077b17ab2288a8b07da1ac477c")},
    {"bore", "6.18", "a0f1df882b4a7c8c9231c7d2bbb7e1bfea4865e0c1e9e5446a37f425dd5aff66", BORE_FILE("6.18.62")},
    {"bore", "7.3", "02934e80c1f31f0c05768534f091a8e2544b10160aa298d29139b8ca5ac2d932", BORE_FILE("7.3.10")},
    {"bore", "7.4", "54c6dc0b1c0acd6e433a7b66dd19773df40fe42862903daa14229e1802ed3d6d", BORE_FILE("7.4-rc7")},
    {"bore", "7.4", "a9c6c70a191350020aded3eda85c2c8e1aec516da248a4c32cdcb2b3c00ebfa4", "https://raw.githubusercontent.com/CachyOS/kernel-patches/54512f714f1a14813933fa7d3974fa47d09783ca/7.4/sched/0001-bore-cachy.patch", "", "", "", "cachyos-sources"}, // theirs differ where BORE changes them
    {"poc", "6.18", "2ec537fa55d61c407cd581953efe4a64e97798b53d089b83c5d685ad2f8c075d", CACHY_FILE("6.18/misc/poc-selector.patch")},
    {"nap", "6.18", "b8f0db722def6afe571c063329b726c2f86913390b494cb00d9e734db78531cf", CACHY_FILE("6.18/misc/nap-governor.patch")},
    {"reflex", "6.18", "383faa7cfe6210918971cac23af2b376729c07986fb3f840a1a9380bca064574", CACHY_FILE("6.18/misc/reflex-governor.patch")},
    {"sched", "7.4", "edc13410341aa1f4c719ce0a01930584ebe9e81659fd18f304760ec9b7a3bf52", CACHY_RANGE(8, "2b611113eba538d5548344b9e59bf246bc3142ab")},
};
std::string known_about(sv name) {
    static const std::pair<const char*, const char*> v[] = {
        {"bbr3", "BBRv3, congestion control for TCP (tcp=bbr3)"},   {"bore", "BORE scheduler (sched=bore)"},
        {"poc", "finds an idle processor faster (poc=yes)"},
        {"nap", "learns how long processors sleep (idle=nap)"},     {"reflex", "frequency governor (governor=reflex)"},
        {"sched", "corrections of the scheduler for later kernels"}};
    for (auto& [n, a] : v)
        if (name == n) return a;
    return "";
}
std::vector<Known> known_patches(const Config& c) {
    std::vector<Known> v;
    // Your own come first: NAME SERIES SHA256 ADDRESS, with - for a checksum that is not wanted.
    each_line(read_file(c.conf("/etc/alembique/kernel-patches")).value_or(""), [&](sv l) {
        auto w = words(l.substr(0, l.starts_with("#") ? 0 : sv::npos));
        if (w.size() == 4) v.push_back({std::string(w[0]), std::string(w[1]), w[2] == "-" ? "" : std::string(w[2]), std::string(w[3])});
    });
    for (auto& k : built_in)
        if (std::none_of(v.begin(), v.end(), [&](auto& x) { return x.name == k.name && x.series == k.series && !x.only.empty() == !k.only.empty(); })) v.push_back(k);
    return v;
}
std::string series_of(sv version) { // 6.18.68-r1 -> 6.18
    size_t a = version.find('.'), b = a == sv::npos ? a : version.find_first_not_of("0123456789", a + 1);
    return std::string(a == sv::npos ? sv{} : version.substr(0, b));
}
std::string patch_digest(sv text) {
    std::string t;
    t.reserve(text.size());
    // "index 1a2b..3c4d": the server may shorten these otherwise tomorrow.
    each_line(text, [&](sv l) {
        if (!l.starts_with("index ") || l.find("..") == sv::npos) t += l, t += '\n';
    });
    return digest(t, SHA256).sha256;
}
std::vector<Need> needs(const Settings& s) {
    std::vector<Need> v;
    std::string sched = s.of("sched");
    if (s.of("tcp") == "bbr3") v.push_back({"tcp=bbr3", "bbr3", "TCP_CONG_BBR3"});
    if (sched == "bore") v.push_back({"sched=bore", "bore", "SCHED_BORE"});
    if (sched == "bmq" || sched == "pds") v.push_back({"sched=" + sched, "prjc", "SCHED_ALT"});
    if (s.of("poc") == "yes") v.push_back({"poc=yes", "poc", "SCHED_POC_SELECTOR"});
    if (s.of("idle") == "nap") v.push_back({"idle=nap", "nap", "CPU_IDLE_GOV_NAP"});
    if (s.of("governor") == "reflex") v.push_back({"governor=reflex", "reflex", "CPU_FREQ_GOV_REFLEX"});
    return v;
}

// ---- the sources ------------------------------------------------------------------------------------
namespace {
template <class F> void walk(const std::string& top, const std::string& rel, F&& f) {
    for (auto& n : list_dir(top + (rel.empty() ? "" : "/" + rel))) {
        if (n[0] == '.') continue;
        std::string r = rel.empty() ? n : rel + "/" + n;
        struct stat st;
        if (lstat((top + "/" + r).c_str(), &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            if (r == "Documentation" || r == "tools" || r == "samples" || r == "scripts" || r == "include" || (rel == "arch" && n != "x86")) continue;
            walk(top, r, f);
        } else if (S_ISREG(st.st_mode)) f(rel, n);
    }
}
bool word_char(char x) { return std::isalnum(static_cast<unsigned char>(x)) || x == '_'; }
// Settings a Kconfig text defines
void defines(sv text, StrSet& out) {
    each_line(text, [&](sv l) {
        for (sv k : {sv("config "), sv("menuconfig ")})
            if (l.starts_with(k)) out.emplace(trim(l.substr(k.size())));
    });
}
bool wants_firmware(const std::string& text) {
    for (const char* w : {"MODULE_FIRMWARE(", "request_firmware", "firmware_request_", "request_partial_firmware"})
        if (text.find(w) != std::string::npos) return true;
    return false;
}
} // namespace
bool has_symbol(const std::string& tree, sv symbol) {
    StrSet s;
    for (const char* f : {"init/Kconfig", "net/ipv4/Kconfig", "drivers/cpufreq/Kconfig", "drivers/cpuidle/Kconfig", "kernel/Kconfig.preempt", "arch/x86/Kconfig"}) defines(read_file(tree + "/" + f).value_or(""), s);
    return s.contains(symbol);
}
namespace {
struct Object { // what one setting builds
    std::string dir, target; // "nvme.o" or "host/"
};
struct Makefiles {
    std::string top;
    std::map<std::string, std::vector<Object>, std::less<>> of;       // setting -> what it builds
    std::map<std::string, std::vector<std::string>, std::less<>> by;  // module, with _ for - -> settings
    std::map<std::string, std::map<std::string, std::vector<std::string>>> parts; // directory -> x.o -> members
    std::map<std::string, std::vector<std::string>> always; // directory -> what it builds without a setting of its own
    explicit Makefiles(const std::string& tree) : top(tree) {
        walk(top, "", [&](const std::string& d, const std::string& n) {
            if (n == "Makefile" || n == "Kbuild") read(d, read_file(top + "/" + (d.empty() ? "" : d + "/") + n).value_or(""));
        });
    }
    void read(const std::string& d, const std::string& text) {
        std::string line;
        each_line(text, [&](sv l) {
            if (size_t h = l.find('#'); h != sv::npos) l = l.substr(0, h);
            bool more = !l.empty() && l.back() == '\\';
            line += std::string(more ? l.substr(0, l.size() - 1) : l) + " ";
            if (more) return;
            one(d, line), line.clear();
        });
    }
    void one(const std::string& d, sv l) {
        size_t eq = l.find('=');
        if (eq == sv::npos) return;
        sv left = trim(l.substr(0, eq));
        while (!left.empty() && (left.back() == '+' || left.back() == ':')) left = trim(left.substr(0, left.size() - 1));
        auto right = words(l.substr(eq + 1));
        sv config;
        if (size_t a = left.find("-$(CONFIG_"); a != sv::npos && left.back() == ')') config = left.substr(a + 10, left.size() - a - 11), left = left.substr(0, a);
        else if (left.ends_with("-y")) left.remove_suffix(2);
        else if (left.ends_with("-objs")) left.remove_suffix(5);
        else return;
        if (left == "obj" && config.empty()) {
            for (sv w : right) always[d].push_back(std::string(w));
        } else if (left == "obj") {
            if (!std::all_of(config.begin(), config.end(), word_char)) return;
            for (sv w : right)
                if (w.find('$') == sv::npos && (w.ends_with(".o") || w.ends_with("/"))) {
                    of[std::string(config)].push_back({d, std::string(w)});
                    if (w.ends_with(".o")) by[module_name(w.substr(0, w.size() - 2))].push_back(std::string(config));
                }
        } else
            for (sv w : right) parts[d][std::string(left) + ".o"].push_back(std::string(w));
    }
    static std::string module_name(sv n) {
        std::string s(n.substr(n.rfind('/') == sv::npos ? 0 : n.rfind('/') + 1));
        std::replace(s.begin(), s.end(), '-', '_');
        return s;
    }
    bool file_wants(const std::string& d, const std::string& target) const {
        if (target.find('$') != std::string::npos) return false;
        std::string at = d + "/" + target;
        if (target.ends_with("/")) { // what has a setting of its own there answers for itself
            at.pop_back();
            auto it = always.find(at);
            return it != always.end() && std::any_of(it->second.begin(), it->second.end(), [&](auto& t) { return file_wants(at, t); });
        }
        if (!target.ends_with(".o")) return false;
        if (auto t = read_file(top + "/" + at.substr(0, at.size() - 2) + ".c"); t && wants_firmware(*t)) return true;
        auto p = parts.find(d);
        if (p == parts.end()) return false;
        auto m = p->second.find(target);
        return m != p->second.end() && std::any_of(m->second.begin(), m->second.end(), [&](auto& t) { return t != target && file_wants(d, t); });
    }
    // Firmware is a file on the disk, which is not there yet when a driver in the image starts.
    bool firmware(const std::string& symbol) const {
        auto it = of.find(symbol);
        return it != of.end() && std::any_of(it->second.begin(), it->second.end(), [&](auto& o) { return file_wants(o.dir, o.target); });
    }
};
// Parts of the kernel that are the same on every computer and need nothing from the disk.
bool general(const std::string& d) {
    static const char* const below[] = {"fs", "crypto", "lib", "block", "mm", "security", "net/ipv4", "net/ipv6", "net/sched", "net/netfilter", "net/core", "net/bridge", "net/802", "net/8021q",
                                        "net/unix", "net/packet", "net/tls", "net/xfrm", "net/key", "net/mptcp", "net/llc", "net/dns_resolver", "net/vmw_vsock", "drivers/nvme", "drivers/ata",
                                        "drivers/md", "drivers/block", "drivers/virtio", "drivers/hid", "drivers/input/mouse", "drivers/input/serio", "drivers/cdrom", "drivers/dax", "drivers/char/tpm", "drivers/usb/host",
                                        "drivers/usb/storage", "drivers/mmc", "arch/x86/crypto"};
    if (d == "drivers/scsi" || d == "drivers/usb/core" || d == "drivers/input") return true;
    return std::any_of(std::begin(below), std::end(below), [&](sv b) { return d == b || (d.size() > b.size() && d.starts_with(b) && d[b.size()] == '/'); });
}
// Out of the drawers of rare parts, what many computers do use.
bool wanted(sv s) { return s == "NTSYNC" || s == "INPUT_UINPUT" || s == "JOYSTICK_XPAD" || s == "NET_SCH_DEFAULT" || s == "TUN" || s == "VETH" || s == "MACVLAN" || s == "WIREGUARD" || s == "VIRTIO_NET" || s == "VIRTIO_CONSOLE"; }
// Would do something by merely being there: make devices, probe for hardware by guessing, or test the kernel at every start.
bool intrusive(sv s) {
    for (sv w : {"TEST", "KUNIT", "TORTURE", "SAMPLE", "BENCH", "DEBUG", "INJECT", "LEGACY", "PARPORT", "PARKBD", "ISAPNP", "_ISA", "OBSOLETE"})
        if (s.find(w) != sv::npos) return true;
    static const StrSet v{"BLK_DEV_RAM", "BLK_DEV_NULL_BLK", "BLK_DEV_FD", "BLK_DEV_NBD", "BLK_DEV_UBLK", "ZRAM", "DUMMY", "IFB", "BONDING", "NET_TEAM", "NET_IPIP", "NET_IPGRE", "NET_IPGRE_DEMUX", "NET_IPVTI", "NET_FOU",
                           "IPV6_SIT", "IPV6_TUNNEL", "IPV6_GRE", "IPV6_VTI", "NET_SCH_TEQL", "BRIDGE_NETFILTER", "NETDEVSIM", "NET_PKTGEN", "INPUT_PCSPKR", "INPUT_APMPOWER", "LKDTM", "PVPANIC", "MOUSE_SERIAL", "SCSI_PPA", "SCSI_IMM"};
    return v.contains(s);
}
bool driver_apart(const std::string& d) { // starts better from the initramfs, or has a rival from another package
    return d.starts_with("drivers/gpu") || d.starts_with("drivers/video") || d.starts_with("drivers/watchdog") || d.starts_with("drivers/net/wireless");
}
} // namespace

Built build_in(const std::string& tree, sv config, const std::vector<std::string>& used, bool most, std::set<std::string> leave, const std::vector<std::string>& set_up) {
    Built r;
    auto is = read_kconfig(config);
    Makefiles m(tree);
    for (auto& n : set_up)
        if (auto it = m.by.find(Makefiles::module_name(n)); it != m.by.end())
            for (auto& s : it->second)
                if (auto x = is.find("CONFIG_" + s); x != is.end() && x->second == "m") leave.insert("CONFIG_" + s), r.set_up.push_back(s);
    auto module = [&](const std::string& s) {
        auto it = is.find("CONFIG_" + s);
        return it != is.end() && it->second == "m" && !leave.contains("CONFIG_" + s);
    };
    auto consider = [&](const std::string& s, bool needed) {
        if (!module(s) || std::find(r.in.begin(), r.in.end(), s) != r.in.end()) return;
        auto& o = m.of.at(s);
        if (intrusive(s) || std::any_of(o.begin(), o.end(), [&](auto& x) { return driver_apart(x.dir); })) return;
        if (!needed && !wanted(s) && !std::all_of(o.begin(), o.end(), [&](auto& x) { return general(x.dir); })) return;
        if (m.firmware(s)) return void(r.firmware.push_back(s));
        r.in.push_back(s);
    };
    for (auto& u : used)
        if (auto it = m.by.find(Makefiles::module_name(u)); it != m.by.end())
            for (auto& s : it->second) consider(s, true);
    if (most)
        for (auto& [s, o] : m.of) consider(s, false);
    std::sort(r.in.begin(), r.in.end()), std::sort(r.firmware.begin(), r.firmware.end());
    r.firmware.erase(std::unique(r.firmware.begin(), r.firmware.end()), r.firmware.end());
    return r;
}
std::vector<std::string> modules_set_up(const Config& c) { // named in modprobe.d, which does not count for what is in the image
    std::vector<std::string> v;
    for (const char* d : {"/etc/modprobe.d", "/run/modprobe.d", "/usr/lib/modprobe.d", "/lib/modprobe.d"})
        for (auto& f : list_dir(c.conf(d)))
            if (f.ends_with(".conf"))
                each_line(read_file(c.conf(d) + "/" + f).value_or(""), [&](sv l) {
                    if (auto w = words(l); w.size() > 1 && (w[0] == "options" || w[0] == "blacklist" || w[0] == "install" || w[0] == "remove" || w[0] == "softdep")) v.emplace_back(w[1]);
                });
    return v;
}
std::vector<std::string> module_names(sv list) { // /proc/modules, lsmod or the list of modprobed-db: the name comes first
    std::vector<std::string> v;
    each_line(list, [&](sv l) {
        if (auto w = words(l); !w.empty() && w[0] != "Module" && w[0][0] != '#') v.emplace_back(w[0]);
    });
    return v;
}

// ---- settings that go together -------------------------------------------------------------------------
const std::vector<Preset>& presets() {
    static const std::vector<Preset> v{
        {"desktop", "quick answers under load, BORE, BBRv3, most of it built in, and schedulers that can be exchanged",
         {"hz=1000", "preempt=full", "tick=idle", "sched=bore", "scx=yes", "debug=btf", "tcp=bbr3", "qdisc=fq", "io=all", "builtin=most", "governor=schedutil", "idle=teo", "mglru=yes", "hugepages=madvise", "ntsync=yes",
          "zswap=yes", "compress=zstd"}},
        {"server", "work done over quick answers: fewer interruptions, BBRv3, and the same built in",
         {"hz=250", "preempt=none", "tick=idle", "tcp=bbr3", "qdisc=fq", "io=all", "builtin=most", "governor=performance", "mglru=yes", "hugepages=madvise", "compress=zstd"}},
        {"small", "only what this computer uses, all of it in the image that can be", {"modules=used", "builtin=used", "debug=none", "compress=zstd"}},
    };
    return v;
}
} // namespace rp::kernel
