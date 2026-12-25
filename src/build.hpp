#pragma once
#include "elf.hpp"
#include "repo.hpp"
#include "sys.hpp"

#include <mutex>

namespace rp {
// What every build of one run shares.
struct Message { // from elog, ewarn and the like
    std::string type, phase, text;
};

class Context {
public:
    explicit Context(const Config& c);
    ~Context();
    const Config& cfg;
    std::string self;      // this program
    uid_t uid = 0;         // the portage user
    gid_t gid = 0;
    std::vector<gid_t> groups;
    bool root;             // running as root
    bool quiet = false;    // build output only goes to the log
    std::string tmp;       // PORTAGE_TMPDIR/portage
    std::vector<std::string> ro_distdirs;

    // The directory with the ebuild script and the helpers, made on first use.
    const std::string& runtime() const;
    // Metadata of an ebuild, by sourcing it. The text is what a cache file would hold.
    std::optional<std::string> metadata(const std::string& ebuild, int repo, bool keep = true) const;
    mutable std::recursive_mutex config_lock;
    std::string distdir() const { return cfg.host(cfg.get("DISTDIR", "/var/cache/distfiles")); }

private:
    mutable std::string runtime_;
    mutable std::mutex lock_;
};

struct SourceFile {
    std::string name;
    std::vector<std::string> urls;
    bool fetch_ok = true, mirror_ok = true; // from RESTRICT and the fetch+/mirror+ prefixes
};

// One package while something is done to it: a build, an installed package, or a binary one.
class Job {
public:
    enum Kind { Source, Binary, InstalledPkg };
    Job(const Context& x, Pkg& p, Kind k);

    const Context& ctx;
    const Config& cfg;
    Pkg& pkg;
    Kind kind;
    Vars vars;           // settings of this package
    StrSet features, restrict, properties;
    std::string tmp;     // PORTAGE_TMPDIR/portage, which package.env can set for one package
    std::string dir, work, temp, image, info, home, log;
    uint64_t ram_need = 0;      // prepare_dirs() puts the directory into memory when so much fits there
    bool ram_measured = false;  // that is what it took before, not a guess
    bool in_ram = false;
    std::string use;     // enabled flags as the package will record them
    std::vector<SourceFile> sources;
    std::string a;       // $A
    std::string replacing, replaced_by;
    std::string ebuild;
    std::string env_out; // where a phase also leaves the environment as a package keeps it
    std::function<void(const std::string&)> say = [](const std::string& s) { std::fprintf(stderr, "%s\n", s.c_str()); };

    bool has(sv feature) const { return features.contains(feature); }
    void prepare_dirs();   // an empty build directory
    void clean();          // removes it
    // Runs one phase; false when it failed. Messages are in the log.
    bool phase(const std::string& name);
    bool defines(sv phase) const;
    // src_install and the finishing of the image: compression, stripping, metadata.
    bool install();
    // All of the src_ phases and the finishing of the image.
    bool build();
    // Where the saved environment came from, for packages that are not being built.
    void use_environment(const std::string& bz2);
    // Everything elog and friends said, by kind.
    std::vector<Message> messages() const; // by phase

    // Evaluated for this package's flags, := filled in from what is installed.
    std::string reduced(sv text, bool atoms, const Installed* inst) const;
    const Installed* installed = nullptr; // for := and the C library dependency
    const Installed* tools = nullptr;     // where build dependencies come from, when that is another system
    std::string root;                     // the system it is for; empty: /

private:
    Vars environment(const std::string& phase, bool first, std::string& keep) const;
    int run_logged(Spawn s);
    void finish_image();
    void compress_docs();
    void scan_and_strip();
    void fix_la_files();
    void write_info();
    std::string pn_, pr_, pv_;
    std::string origin_;  // of an Exherbo recipe: "gentoo" or "cross", then its category, name and version there
    std::string elf_lines_, needed_lines_;
    std::string provides_, requires_;
    bool has_elf_ = false;
    uint64_t size_ = 0;
};
// Splits SRC_URI into files for the enabled flags.
std::vector<SourceFile> source_files(const Job& j, sv src_uri, bool all_flags = false);
const char* ebuild_script(); // the text of sh/ebuild.bash
} // namespace rp
