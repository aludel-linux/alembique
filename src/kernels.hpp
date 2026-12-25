#pragma once
// Kernels: which ones there are and what belongs to each, building with own settings and patches, removing
// without a trace, and the boot menu. "alm kernel" on the command line; tui/husk.cpp shows the same on a screen.
#include "extras.hpp"

namespace rp::kernel {
// Every path is one of the system, without Config::root in front.
struct File {
    std::string path;
    uint64_t size = 0;
};
struct Kernel {
    std::string release;       // "6.18.52-gentoo-mine", what uname says; empty: sources that were never built
    std::string package;       // category/name-version it came from; empty: nobody's
    std::string tree;          // /usr/src/linux-...
    std::string modules;       // /lib/modules/RELEASE
    std::string image, config; // the ones that count, below /boot
    std::vector<std::string> initramfs;
    std::vector<File> files;   // named after this release, they go with it
    std::vector<File> copies;  // the same kernel under a name that stays, like vmlinuz-current
    uint64_t modules_size = 0, tree_size = 0;
    int64_t built = 0;
    bool dist = false;         // a package that is a finished kernel, not sources
    bool running = false, bootable = false, monolithic = false, modules_ok = false, sources = false;
    uint64_t size() const;
    std::string name() const { return !release.empty() ? release : !package.empty() ? package : base_name(tree); }
    std::string state() const; // "running", "ready", "not built", "leftover", "no modules"
};
int compare_releases(sv a, sv b);
// The release inside an image: a bzImage says it in its header, a unified image in a section of its own.
std::string image_release(const std::string& file);
struct Named {
    enum What { Image, Initramfs, Map, Settings } what;
    std::string release, stem; // vmlinuz-6.1-x.old: "6.1-x"; the stem is what stays when the kind is taken away
    bool old = false, dash = false; // "-old" at the end, not ".old"
};
std::optional<Named> name_of(sv file); // of a file in /boot
std::vector<Kernel> inventory(const Config& c, const Installed& inst, bool sizes = true); // newest first
// Packages that are kernels: name -> finished ones true, sources false.
std::map<std::string, bool> kernel_packages(const Config& c, Tree& t);

// ---- kbuild.cpp: settings, patches, building ----------------------------------------------------
struct Option {
    const char *name, *about;
    std::vector<const char*> values; // empty: a number or a text
};
const std::vector<Option>& options();
// Lines for .config.
std::vector<std::string> config_lines(const std::string& name, const std::string& value);
struct Settings {
    std::map<std::string, std::string> chosen; // hz -> 1000
    std::vector<std::string> raw;              // CONFIG_FOO=y, as written by the user
    static Settings load(const Config& c);
    void save(const Config& c) const; // /etc/kernel/config.d/90-alm.config, which kernel packages read, too
    std::string set(const std::string& assignment); // "hz=1000", "hz=", "CONFIG_X=m"; what is wrong with it, or nothing
    std::string text() const;
    std::string of(const std::string& name) const { auto it = chosen.find(name); return it == chosen.end() ? "" : it->second; }
    std::vector<std::string> remarks() const; // choices that do not go together
};
using KConfig = std::map<std::string, std::string>; // CONFIG_X -> "y", "\"text\"", or "n"
KConfig read_kconfig(sv text);
std::string merge_kconfig(sv base, const std::vector<std::string>& fragments);
// What was asked for and did not come out of make olddefconfig.
std::vector<std::string> unmet(sv config, const std::vector<std::string>& fragments);
std::string config_of(const Config& c, const Kernel& k); // the text; empty when it is not known

struct Patch {
    std::string file, package, name, about; // package as below /etc/portage/patches: sys-kernel/gentoo-sources[-version][:slot]
    bool on = true;
    std::vector<std::string> touches;
};
std::vector<Patch> patches(const Config& c);
std::vector<Patch> patches_for(const std::vector<Patch>& all, const std::string& cpv, sv slot);
enum class Fit { Yes, Already, No, Unknown };
// One after the other, as they would be applied, on copies of the files they change.
std::vector<Fit> fits(const std::vector<Patch>& v, const std::string& tree, std::vector<std::string>& why);
std::vector<std::string> touched(sv patch); // files, without the first directory
int build_command(const Config& c, std::vector<std::string> args, bool ask);
int install_command(const Config& c, std::vector<std::string> args, bool ask, bool update);
int rename_command(const Config& c, const std::vector<std::string>& args, bool ask);
std::string named_makefile(const std::string& text, bool only_name); // what the sources add to the version, taken away or put back
int option_command(const Config& c, const std::vector<std::string>& args);
int patch_command(const Config& c, const std::vector<std::string>& args, bool ask);
int initramfs_command(const Config& c, const std::vector<std::string>& args);

// ---- kmore.cpp: known patches, drivers in the image, presets --------------------------------------
struct Known {
    std::string name, series, sha256, url; // series: 6.18; sha256 of the text without its "index" lines
    std::string expects = "", finds = "";  // what stands around a change in later versions of the series, for when it does not fit as it is
    std::string id = "";                   // of a newer one that was looked for: the commit, or git's name for the file
    std::string only = "";                 // fits just the sources of this name
};
std::vector<Known> known_patches(const Config& c); // yours from /etc/alembique/kernel-patches first
std::string known_about(sv name);
// ktrack.cpp: the newest state where the authors publish it, found with git; why: when there is none
std::optional<Known> newest_patch(const std::string& name, const std::string& series, std::string& why, bool cachy = false);
// The sources of CachyOS as they release them on GitHub: an ebuild in the overlay "local". Returns the version.
std::string cachyos_sources(const Config& c, const std::string& wanted, bool testing, bool ask);
std::string cachyos_tag(const std::vector<std::string>& tags, std::string wanted, bool testing); // "" when there is none
std::string cachyos_version(sv tag);                                                            // cachyos-7.4.0-3 -> 7.4.0-r3
std::string best_bore(const std::vector<std::string>& paths, const std::string& series);
std::string series_of(sv version);
std::string patch_digest(sv text);
struct Need {
    std::string setting, patch, symbol; // tcp=bbr3, bbr3, TCP_CONG_BBR3
};
std::vector<Need> needs(const Settings& s); // settings that stock sources do not have
bool has_symbol(const std::string& tree, sv symbol);
struct Built {
    std::vector<std::string> in, firmware, set_up; // to be built in; stay modules because they load a file, or are named in modprobe.d
};
// Which modules of a configuration can be part of the image: `used` ones, and with `most` everything general.
Built build_in(const std::string& tree, sv config, const std::vector<std::string>& used, bool most, std::set<std::string> leave, const std::vector<std::string>& set_up = {});
std::vector<std::string> modules_set_up(const Config& c);
std::vector<std::string> module_names(sv list);
struct Preset {
    const char *name, *about;
    std::vector<const char*> settings;
};
const std::vector<Preset>& presets();
int preset_command(const Config& c, const std::vector<std::string>& args);

// ---- bootmenu.cpp -------------------------------------------------------------------------------
struct Entry {
    std::string id, title, image, options, file; // id: what the loader calls it, "outer>inner" in a submenu
    std::vector<std::string> initrd;
    std::string release;
    bool first = false, next = false, recovery = false;
};
struct Boot {
    enum Kind { None, Grub, Loader } kind = None;
    std::string config; // grub.cfg, or the directory with loader.conf
    std::vector<Entry> entries;
    bool closed = false; // to us
    std::string timeout, args, args_file;
    std::vector<std::string> hooks; // scripts of the user that installkernel runs
};
std::vector<Entry> grub_menu(sv grub_cfg);
void grub_default(std::vector<Entry>& v, sv wanted, bool next);
Boot boot(const Config& c, const std::vector<Kernel>& kernels);
std::string set_variable(sv text, sv name, sv value); // in a file like /etc/default/grub
std::string change_args(sv args, const std::vector<std::string>& add, const std::vector<std::string>& remove);
struct Remark {
    bool bad; // it does not start, or may not; otherwise only good to know
    std::string text;
};
std::vector<Remark> check(const Config& c, const std::vector<Kernel>& kernels, const Boot& b, const Installed& inst);
// Writes the menu again after kernels came or went, when it is ours to write; says what it did.
std::string update_menu(const Config& c);
int boot_command(const Config& c, const std::vector<std::string>& args, bool ask);
struct Scheduler {
    bool can = false;
    std::string name, at_start, mode; // empty: the kernel's own; what scx_loader starts, and how
};
Scheduler scheduler_now();
std::vector<std::string> schedulers(); // those of sched-ext that are installed
std::string scheduler_about(sv name);
const std::vector<const char*>& scheduler_modes();
std::string loader_config(sv text, const std::string& name, const std::string& mode);
int scheduler_command(std::vector<std::string> args);

// ---- shared ---------------------------------------------------------------------------------------
const Kernel& pick(const std::vector<Kernel>& v, const std::string& what, bool sources = false); // by release, package, version or a part of them; `sources`: any of those made from the same
bool agree(const std::string& question, bool ask); // only a clear yes; without a terminal that is an error
void backup(const Config& c, const std::string& path); // to /var/lib/alembique/boot, before a file is written again
std::string self();
void only_here(const Config& c); // fails for the kernels of another root
// What fstab puts at /boot or below and is not mounted; files would go to, or be missed on, the wrong disk.
// `menu_here`: the menu is in /boot itself, so the partition of the firmware holds nothing that is needed.
std::string not_mounted(sv fstab, sv mountinfo, bool menu_here = false);
std::string not_mounted(const Config& c);
void need_boot(const Config& c, bool force = false);
} // namespace rp::kernel

namespace rp {
int kernel_command(const std::vector<std::string>& args);
void tell_about_kernels(const Config& c, const std::vector<Merge>& plan); // after a merge
}
