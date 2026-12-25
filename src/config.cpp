#include "config.hpp"

#include "hash.hpp"
#include "sys.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <stdexcept>
#include <functional>
#include <set>
#include <unistd.h>

namespace rp {
// ---- files -----------------------------------------------------------------
std::optional<std::string> read_file(const std::string& path) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        return {};
    }
    std::string s;
    s.resize(st.st_size + 1);
    size_t n = 0;
    for (;;) {
        if (n == s.size()) s.resize(s.size() * 2);
        ssize_t r = read(fd, s.data() + n, s.size() - n);
        if (r <= 0) break;
        n += r;
    }
    close(fd);
    s.resize(n);
    return s;
}
std::vector<std::string> list_dir(const std::string& path) {
    std::vector<std::string> r;
    if (DIR* d = opendir(path.c_str())) {
        while (auto* e = readdir(d))
            if (e->d_name[0] != '.') r.emplace_back(e->d_name);
        closedir(d);
    }
    std::sort(r.begin(), r.end());
    return r;
}
bool is_dir(const std::string& path) {
    struct stat st;
    return !stat(path.c_str(), &st) && S_ISDIR(st.st_mode);
}

const Flag* Pkg::flag(sv name) const {
    auto it = std::lower_bound(flags.begin(), flags.end(), name, [](const Flag& f, sv n) { return f.name < n; });
    return it != flags.end() && it->name == name ? &*it : nullptr;
}

sv Pkg::meta(sv key) const {
    sv r;
    each_line(data, [&](sv l) {
        if (l.size() > key.size() && l[key.size()] == '=' && l.starts_with(key)) r = l.substr(key.size() + 1);
    });
    return r;
}

// ---- make.conf syntax ------------------------------------------------------
void parse_shell_vars(sv s, Vars& env, Vars& out, const std::string& root, bool expand) {
    size_t i = 0;
    auto name_char = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };
    // Two steps, like Portage does it: first the quotes go, then variables are filled in, single quotes or not.
    auto raw = [&] {
        std::string val;
        while (i < s.size()) {
            char c = s[i];
            if (c == '"') {
                for (++i; i < s.size() && s[i] != '"'; ++i) {
                    if (s[i] == '\\' && i + 1 < s.size() && (s[i + 1] == '"' || s[i + 1] == '\\')) ++i;
                    else if (s[i] == '\\' && i + 1 < s.size()) val += s[i++];
                    val += s[i];
                }
                ++i;
            } else if (c == '\'') {
                for (++i; i < s.size() && s[i] != '\'';) val += s[i++];
                ++i;
            } else if (c == '\\' && i + 1 < s.size()) {
                val += s[i + 1];
                i += 2;
            } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ';' || c == '#') {
                break;
            } else {
                val += c;
                ++i;
            }
        }
        return val;
    };
    auto value = [&] {
        std::string v = raw(), val;
        if (!expand) return v;
        bool one = false, two = false; // inside quotes that are part of the value
        for (size_t k = 0; k < v.size();) {
            char c = v[k];
            if (c == '\'' || c == '"') {
                if (c == '\'' ? !two : !one) (c == '"' ? two : one) ^= true;
                val += c, ++k;
            } else if (one) val += c, ++k;
            else if (c == '\n') val += ' ', ++k;
            else if (c == '\\' && k + 1 < v.size()) {
                char n = v[k + 1];
                k += 2;
                if (n == '$') val += n;
                else if (n == '\\') {
                    val += n;
                    if (k < v.size() && (v[k] == '\'' || v[k] == '"' || v[k] == '$')) val += v[k++];
                } else if (n != '\n') val += c, val += n;
            } else if (c == '$' && k + 1 < v.size()) {
                bool brace = v[k + 1] == '{';
                size_t b = k + 1 + brace, e = b;
                while (e < v.size() && name_char(v[e])) ++e;
                if (e == b || (brace && (e == v.size() || v[e] != '}'))) return std::string(); // bad substitution
                if (auto it = env.find(sv(v).substr(b, e - b)); it != env.end()) val += it->second;
                k = e + brace;
            } else val += c, ++k;
        }
        return val;
    };
    while (i < s.size()) {
        char c = s[i];
        if (c == '#') {
            while (i < s.size() && s[i] != '\n') ++i;
            continue;
        }
        if (!name_char(c)) {
            ++i;
            continue;
        }
        size_t b = i;
        while (i < s.size() && name_char(s[i])) ++i;
        std::string name(s.substr(b, i - b));
        if (i < s.size() && s[i] == '=') {
            ++i;
            std::string v = value();
            env[name] = v;
            out[name] = std::move(v);
        } else if (name == "source") {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
            if (auto t = read_file(root + value())) parse_shell_vars(*t, env, out, root, expand);
        } else if (name != "export") {
            while (i < s.size() && s[i] != '\n') ++i;
        }
    }
}

// ---- small tables ----------------------------------------------------------
void AtomTable::add(Atom a, std::vector<std::string> tokens) {
    uint32_t n = rows.size();
    if (a.wildcard) wild.push_back(n);
    else by_cp[a.cp].push_back(n);
    rows.push_back({std::move(a), std::move(tokens)});
}
static int specificity(const Atom& a) {
    // Same order Portage uses for matching: = > ~ > =* > slot > ranges > bare > wildcard.
    int s = 0;
    switch (a.op) {
    case Atom::Eq: s = 6; break;
    case Atom::Tilde: s = 5; break;
    case Atom::EqGlob: s = 4; break;
    case Atom::Any: s = 1; break;
    default: s = 2;
    }
    if (!a.slot.empty() && s < 3) s = 3;
    if (a.wildcard) s = a.cp == "*/*" ? -3 : a.cp.starts_with("*/") ? -1 : -2;
    return s;
}
std::vector<const AtomTable::Row*> AtomTable::match(const Pkg& p, sv repo_name) const {
    std::vector<const Row*> r;
    auto test = [&](uint32_t i) {
        const Atom& a = rows[i].atom;
        if (a.wildcard && !a.matches_cp(p.cp)) return;
        if (!a.matches_version(p.ver) || !a.matches_slot(p.slot, p.subslot)) return;
        if (!a.repo.empty() && a.repo != repo_name) return;
        r.push_back(&rows[i]);
    };
    for (uint32_t i : wild) test(i);
    if (auto it = by_cp.find(p.cp); it != by_cp.end())
        for (uint32_t i : it->second) test(i);
    std::stable_sort(r.begin(), r.end(),
                     [](auto* a, auto* b) { return specificity(a->atom) < specificity(b->atom); });
    return r;
}

void UseLayer::apply(sv t) {
    bool on = true;
    if (t.starts_with("-")) on = false, t.remove_prefix(1);
    else if (t.starts_with("+")) t.remove_prefix(1);
    if (t.empty()) return;
    if (t == "*") {
        if (on) return;
        flags.clear();
        prefixes.clear();
        cleared = true;
    } else if (t.ends_with("_*")) {
        t.remove_suffix(1);
        std::erase_if(flags, [&](auto& kv) { return sv(kv.first).starts_with(t); });
        prefixes.emplace_back(t, on);
    } else {
        flags[std::string(t)] = on;
    }
}
std::optional<bool> UseLayer::get(sv f) const {
    if (auto it = flags.find(f); it != flags.end()) return it->second;
    for (size_t i = prefixes.size(); i-- > 0;)
        if (f.starts_with(prefixes[i].first)) return prefixes[i].second;
    if (cleared) return false;
    return {};
}
static std::optional<bool> last_token(const std::vector<const AtomTable::Row*>& rows, sv flag) {
    for (size_t i = rows.size(); i-- > 0;) {
        auto& t = rows[i]->tokens;
        for (size_t j = t.size(); j-- > 0;) {
            sv x = t[j];
            bool on = true;
            if (x.starts_with("-")) on = false, x.remove_prefix(1);
            if (x == flag || (x.ends_with("_*") && flag.starts_with(x.substr(0, x.size() - 1)))) return on;
            if (x == "*" && !on) return false;
        }
    }
    return {};
}
static void stack(std::vector<std::string>& v, sv token) {
    if (token == "-*") {
        v.clear();
    } else if (token.starts_with("-")) {
        std::erase(v, token.substr(1));
    } else if (std::find(v.begin(), v.end(), token) == v.end()) {
        v.emplace_back(token);
    }
}
static std::string lower(sv s) {
    std::string r(s);
    for (char& c : r)
        if (c >= 'A' && c <= 'Z') c += 32;
    return r;
}

// ---- loading ---------------------------------------------------------------
std::string Config::host(sv sys) const { return root + std::string(sys); }

std::map<std::string, std::string> Config::pretended;
const std::string Config::no_file("\0", 1);
std::optional<std::string> Config::text_of(const std::string& path) {
    if (auto it = pretended.find(path); it != pretended.end()) return it->second == no_file ? std::nullopt : std::optional(it->second);
    return read_file(path);
}

std::optional<std::vector<std::string>> Config::names_in(const std::string& path) {
    bool dir = is_dir(path);
    std::vector<std::string> names;
    if (dir) names = list_dir(path);
    for (auto it = pretended.lower_bound(path + "/"); it != pretended.end() && it->first.starts_with(path + "/"); ++it) {
        std::string n = it->first.substr(path.size() + 1);
        names.push_back(n.substr(0, n.find('/')));
        dir = dir || !exists(path);
    }
    if (!dir) return {};
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

std::vector<std::string> Config::lines(const std::string& path) const {
    std::vector<std::string> r;
    std::vector<std::string> names;
    bool dir = is_dir(path);
    if (dir) names = list_dir(path);
    for (auto& [f, t] : pretended)
        if (f.size() > path.size() && f.starts_with(path) && f[path.size()] == '/') names.push_back(f.substr(path.size() + 1)), dir = dir || !read_file(path);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    if (!dir)
        for (auto& n : names) { // a plain file, and more to be read after it
            auto sub = lines(path + "/" + n);
            r.insert(r.end(), sub.begin(), sub.end());
        }
    if (dir) {
        for (auto& n : names) {
            if (n.ends_with("~")) continue;
            auto sub = lines(path + "/" + n);
            r.insert(r.end(), std::make_move_iterator(sub.begin()), std::make_move_iterator(sub.end()));
        }
    } else if (auto t = text_of(path)) {
        auto more = std::move(r);
        r.clear();
        each_line(*t, [&](sv l) {
            if (size_t h = l.find('#'); h != sv::npos && (h == 0 || l[h - 1] == ' ' || l[h - 1] == '\t'))
                l = l.substr(0, h);
            l = trim(l);
            if (!l.empty()) r.emplace_back(l);
        });
        r.insert(r.end(), more.begin(), more.end());
    }
    return r;
}

void Config::load_table(const std::string& path, AtomTable& t, bool expand_syntax) {
    for (auto& l : lines(path)) {
        auto w = words(l);
        auto a = parse_atom(w[0], true);
        if (!a) {
            warnings.push_back(path + ": bad atom " + std::string(w[0]));
            continue;
        }
        std::vector<std::string> tokens;
        std::string prefix;
        for (size_t i = 1; i < w.size(); ++i) {
            sv x = w[i];
            if (expand_syntax && x.ends_with(":")) { // PYTHON_TARGETS: python3_13
                prefix = lower(x.substr(0, x.size() - 1)) + "_";
                continue;
            }
            bool minus = x.starts_with("-");
            if (minus) x.remove_prefix(1);
            tokens.push_back((minus ? "-" : "") + prefix + std::string(x));
        }
        t.add(std::move(*a), std::move(tokens));
    }
}

void Config::load_masks(const std::string& path, std::vector<std::string>& st) {
    for (auto& l : lines(path)) stack(st, l);
}

int Config::repo_index(sv name) const {
    for (size_t i = 0; i < repos.size(); ++i)
        if (repos[i].name == name) return i;
    return -1;
}

void Config::load_repos() {
    std::string main = "gentoo";
    std::map<std::string, std::string> found;
    std::map<std::string, std::map<std::string, std::string>> opts;
    auto ini = [&](auto&& self, const std::string& path) -> void {
        if (auto names = names_in(path)) {
            for (auto& n : *names)
                if (!n.ends_with("~")) self(self, path + "/" + n);
            return;
        }
        auto t = text_of(path);
        if (!t) return;
        std::string section;
        each_line(*t, [&](sv l) {
            l = trim(l);
            if (l.empty() || l[0] == '#' || l[0] == ';') return;
            if (l[0] == '[' && l.back() == ']') {
                section = l.substr(1, l.size() - 2);
                return;
            }
            size_t e = l.find('=');
            if (e == sv::npos) return;
            sv k = trim(l.substr(0, e)), v = trim(l.substr(e + 1));
            if (section == "DEFAULT" && k == "main-repo") main = v;
            else if (k == "location") found[section] = v;
            opts[section][std::string(k)] = v;
        });
    };
    ini(ini, host("/usr/share/portage/config/repos.conf"));
    ini(ini, host("/etc/portage/repos.conf"));
    if (found.empty()) found["gentoo"] = "/var/db/repos/gentoo";
    for (auto& [section, loc] : found) {
        Repo r;
        bool gone = false;
        r.sys_path = loc;
        r.path = host(loc);
        if (!is_dir(r.path)) {
            warnings.push_back("repository " + section + ": no directory " + r.path);
            gone = true;
        }
        r.name = r.section = section;
        if (auto n = read_file(r.path + "/profiles/repo_name")) r.name = trim(*n);
        r.has_cache = is_dir(r.path + "/metadata/md5-cache");
        r.opts = opts[section];
        for (auto& [k, v] : opts["DEFAULT"]) r.opts.try_emplace(k, v);
        r.priority = section == main ? -1000 : 0;
        if (auto it = r.opts.find("priority"); it != r.opts.end()) r.priority = std::atoi(it->second.c_str());
        (gone ? absent : repos).push_back(std::move(r));
    }
    repo_defaults = opts["DEFAULT"];
    repo_defaults["main-repo"] = main;
    main_repo = repo_index(main);
    for (auto& r : repos) {
        bool given = false;
        for (auto& l : lines(r.path + "/metadata/layout.conf")) {
            size_t e = l.find('=');
            if (e == std::string::npos) continue;
            r.layout[std::string(trim(sv(l).substr(0, e)))] = trim(sv(l).substr(e + 1));
            if (trim(sv(l).substr(0, e)) != "masters") continue;
            given = true;
            each_word(sv(l).substr(e + 1), [&](sv m) {
                if (int i = repo_index(m); i >= 0) r.masters.push_back(i);
            });
        }
        r.exheres = r.layout_value("layout") == "exheres" || (r.opts.contains("format") && r.opts["format"] == "exherbo");
        if (r.exheres) r.layout["use-manifests"] = "false", r.has_cache = false;
        if (!given && !r.exheres && main_repo >= 0 && &r != &repos[main_repo]) r.masters.push_back(main_repo);
    }
}

void Config::add_node(const std::string& path, int repo, bool user, int depth) {
    if (depth > 64) return;
    if (!user)
        for (auto& l : lines(path + "/parent")) {
            size_t c = l.find(':');
            if (c != std::string::npos) {
                int r = c == 0 ? repo : repo_index(sv(l).substr(0, c));
                if (r < 0) {
                    warnings.push_back("profile parent in an unknown repository: " + l);
                    continue;
                }
                add_node(repos[r].path + "/profiles/" + l.substr(c + 1), r, false, depth + 1);
            } else {
                add_node(l[0] == '/' ? host(l) : path + "/" + l, repo, false, depth + 1);
            }
        }
    nodes_.push_back({path, repo, user});
}

void Config::load_rules(const std::string& dir, UseRules::Level& m, UseRules::Level& f) {
    auto flat = [&](const char* n, UseLayer& l) {
        for (auto& x : lines(dir + "/" + n)) l.apply(x);
    };
    flat("use.mask", m.all);
    flat("use.stable.mask", m.stable);
    flat("use.force", f.all);
    flat("use.stable.force", f.stable);
    load_table(dir + "/package.use.mask", m.pkg);
    load_table(dir + "/package.use.stable.mask", m.pkg_stable);
    load_table(dir + "/package.use.force", f.pkg);
    load_table(dir + "/package.use.stable.force", f.pkg_stable);
}

bool Config::may_lack_repository = false;
void Config::load_profile() {
    std::string link = host("/etc/portage/make.profile");
    char buf[PATH_MAX];
    ssize_t n = readlink(link.c_str(), buf, sizeof buf - 1);
    std::string dir = link, t;
    if (auto it = pretended.find(link); it != pretended.end()) t = it->second;
    else if (n > 0) t.assign(buf, n);
    if (!t.empty()) {
        dir = t[0] == '/' ? host(t) : host("/etc/portage/") + t;
    }
    if (!is_dir(dir)) {
        if (may_lack_repository) return;
        bool empty = main_repo < 0 || !is_dir(repos[main_repo].path + "/profiles");
        throw std::runtime_error("no profile at " + link + (empty && !t.empty() ? "; the repository it is in has to be fetched first: alm webrsync" : ""));
    }
    if (char* rp = realpath(dir.c_str(), buf)) dir = rp;
    int repo = main_repo;
    for (size_t i = 0; i < repos.size(); ++i)
        if (char* rp = realpath(repos[i].path.c_str(), buf); rp && sv(dir).starts_with(std::string(rp) + "/")) repo = i;
    add_node(dir, repo, false, 0);
    if (is_dir(host("/etc/portage/profile"))) nodes_.push_back({host("/etc/portage/profile"), -1, true});
}

Config::Config(std::string r) : root(std::move(r)) {
    while (root.ends_with("/")) root.pop_back();
    conf_root = root;
    load_repos();
    if (main_repo < 0 && !may_lack_repository)
        throw std::runtime_error("no main repository found below " + (root.empty() ? "/" : root) + (absent.empty() ? "" : "; to fetch it: alm webrsync"));
    load_profile();

    // Variables: make.globals, every profile's make.defaults, then make.conf.
    Vars env, envd, globals, outer;
    if (auto t = read_file(host("/etc/profile.env"))) {
        Vars scratch;
        parse_shell_vars(profile_env_ = *t, scratch, envd, {}, false);
        for (auto& [k, v] : envd) env[k] = v;
    }
    // The caller's environment counts only when this is the system we run on.
    if (root.empty())
        for (char** e = environ; *e; ++e)
            if (const char* q = std::strchr(*e, '=')) outer[std::string(static_cast<const char*>(*e), q)] = q + 1;
    if (auto t = read_file(host("/usr/share/portage/config/make.globals"))) parse_shell_vars(*t, env, globals);
    std::vector<Vars> node_vars(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i)
        if (auto t = read_file(nodes_[i].path + "/make.defaults")) parse_shell_vars(*t, env, node_vars[i]);
    Vars conf;
    auto load_conf = [&](auto&& self, const std::string& p) -> void {
        if (auto names = names_in(p)) {
            for (auto& n : *names)
                if (!n.ends_with("~")) self(self, p + "/" + n);
        } else if (auto t = text_of(p)) {
            parse_shell_vars(*t, env, conf, root);
        }
    };
    load_conf(load_conf, host("/etc/make.conf"));
    load_conf(load_conf, host("/etc/portage/make.conf"));

    auto stacked = [&](const char* name) {
        std::vector<std::string> v;
        auto add = [&](const Vars& m) {
            if (auto it = m.find(sv(name)); it != m.end()) each_word(it->second, [&](sv w) { stack(v, w); });
        };
        add(envd);
        add(globals);
        for (auto& m : node_vars) add(m);
        add(conf);
        add(outer);
        return v;
    };
    auto merge = [&](const Vars& m) {
        for (auto& [k, v] : m) vars[k] = v;
    };
    merge(envd);
    merge(globals);
    for (auto& m : node_vars) merge(m);
    merge(conf);
    // What make.conf(5) lets the user set and nothing has to have set before.
    static const std::set<std::string> settings{
        "EMERGE_DEFAULT_OPTS", "QUICKPKG_DEFAULT_OPTS", "MAKEOPTS", "NINJAOPTS", "INSTALL_MASK", "PKG_INSTALL_MASK", "UNINSTALL_IGNORE",
        "COLLISION_IGNORE", "PORT_LOGDIR", "PORTAGE_BINHOST", "PORTAGE_COMPRESS", "PORTAGE_COMPRESS_FLAGS", "PORTAGE_NICENESS",
        "PORTAGE_IONICE_COMMAND", "PORTAGE_SCHEDULING_POLICY", "PORTAGE_SCHEDULING_PRIORITY", "PORTAGE_RO_DISTDIRS", "PORTAGE_LOG_FILTER_FILE_CMD", "BINPKG_COMPRESS_FLAGS",
        "BINPKG_GPG_SIGNING_KEY", "BINPKG_GPG_SIGNING_GPG_HOME", "EXTRA_ECONF", "EXTRA_EMAKE", "EXTRA_EINSTALL", "L10N", "LINGUAS",
        "VIDEO_CARDS", "INPUT_DEVICES", "GRUB_PLATFORMS", "CCACHE_DIR", "CCACHE_SIZE", "DISTCC_DIR", "EMERGE_WARNING_DELAY", "CLEAN_DELAY"};
    for (auto& [k, v] : outer)
        if (auto it = vars.find(k); it != vars.end() && k != "PATH") it->second = v;
        else if (k.starts_with("ALM_") || settings.contains(k)) vars[k] = v; // no make.globals lists these
    for (auto& [k, v] : vars)
        if (is_incremental(k) && k != "USE") {
            v.clear();
            auto all = stacked(k.c_str());
            std::sort(all.begin(), all.end());
            for (auto& w : all) v += (v.empty() ? "" : " ") + w;
        }
    // What decides above /etc/profile.env, for renew(). A shell that only passes on what the file said decides nothing.
    env_d_ = envd;
    auto over = [&](const Vars& m) {
        for (auto& [k, v] : m)
            if (is_incremental(k)) above_[k] += (above_[k].empty() ? "" : " ") + v;
            else above_[k] = v;
    };
    over(globals);
    for (auto& m : node_vars) over(m);
    over(conf);
    std::erase_if(outer, [&](auto& x) { return x.first == "PATH"; });
    Vars said = outer;
    std::erase_if(said, [&](auto& x) { auto it = envd.find(x.first); return it != envd.end() && it->second == x.second; });
    over(said);
    use_expand = stacked("USE_EXPAND");
    use_expand_hidden = stacked("USE_EXPAND_HIDDEN");
    accept_keywords_ = stacked("ACCEPT_KEYWORDS");
    accept_license_ = stacked("ACCEPT_LICENSE");
    for (auto& m : node_vars)
        if (auto it = m.find(sv("ARCH")); it != m.end()) arch = it->second;

    // IUSE_EFFECTIVE beyond IUSE itself.
    for (auto& w : stacked("IUSE_IMPLICIT")) implicit_.insert(w);
    implicit_.insert(arch);
    auto unprefixed = stacked("USE_EXPAND_UNPREFIXED");
    auto values = [&](const std::string& var) {
        std::string v;
        for (auto& m : node_vars)
            if (auto it = m.find("USE_EXPAND_VALUES_" + var); it != m.end()) v = it->second;
        return v;
    };
    for (auto& var : stacked("USE_EXPAND_IMPLICIT")) {
        bool bare = std::find(unprefixed.begin(), unprefixed.end(), var) != unprefixed.end();
        auto vals = values(var);
        each_word(vals, [&](sv x) { implicit_.insert(bare ? std::string(x) : lower(var) + "_" + std::string(x)); });
    }

    // USE per layer.
    node_use_.resize(nodes_.size());
    node_pkg_use_.resize(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i) {
        auto& m = node_vars[i];
        for (auto& var : unprefixed)
            if (auto it = m.find(var); it != m.end()) each_word(it->second, [&](sv x) { node_use_[i].apply(x); });
        for (auto& var : use_expand)
            if (auto it = m.find(var); it != m.end())
                each_word(it->second, [&](sv x) {
                    bool minus = x.starts_with("-");
                    if (minus) x.remove_prefix(1);
                    node_use_[i].apply((minus ? "-" : "") + lower(var) + "_" + std::string(x));
                });
        if (auto it = m.find(sv("USE")); it != m.end()) each_word(it->second, [&](sv x) { node_use_[i].apply(x); });
        load_table(nodes_[i].path + "/package.use", node_pkg_use_[i], true);
    }
    if (auto it = conf.find(sv("USE")); it != conf.end()) each_word(it->second, [&](sv x) { conf_use_.apply(x); });
    for (auto& var : use_expand)
        if (auto it = conf.find(var); it != conf.end()) {
            // Set in make.conf, a USE_EXPAND variable replaces the profile's value.
            conf_use_.apply("-" + lower(var) + "_*");
            each_word(it->second, [&](sv x) { conf_use_.apply(lower(var) + "_" + std::string(x)); });
        }
    for (auto& var : use_expand)
        if (auto it = outer.find(var); it != outer.end()) {
            env_use_.apply("-" + lower(var) + "_*");
            each_word(it->second, [&](sv x) { env_use_.apply(lower(var) + "_" + std::string(x)); });
        }
    if (auto it = outer.find(sv("USE")); it != outer.end()) each_word(it->second, [&](sv x) { env_use_.apply(x); });
    load_table(host("/etc/portage/package.use"), user_pkg_use_, true);
    load_table(host("/etc/portage/package.env"), pkg_env_);
    repo_use_.resize(repos.size());
    repo_pkg_use_.resize(repos.size());
    for (size_t i = 0; i < repos.size(); ++i) {
        std::string dir = repos[i].path + "/profiles";
        load_table(dir + "/package.use", repo_pkg_use_[i], true);
        if (auto t = read_file(dir + "/make.defaults")) {
            Vars scratch, own;
            parse_shell_vars(*t, scratch, own);
            each_word(own[std::string("USE")], [&](sv x) { repo_use_[i].apply(x); });
        }
    }

    // Masks and forces.
    mask_.levels.resize(nodes_.size());
    force_.levels.resize(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i) load_rules(nodes_[i].path, mask_.levels[i], force_.levels[i]);
    mask_.repo_levels.resize(repos.size());
    force_.repo_levels.resize(repos.size());
    for (size_t i = 0; i < repos.size(); ++i)
        load_rules(repos[i].path + "/profiles", mask_.repo_levels[i], force_.repo_levels[i]);

    auto to_table = [&](const std::vector<std::string>& v, AtomTable& t) {
        for (auto& l : v)
            if (auto a = parse_atom(words(l)[0], true)) t.add(std::move(*a), {});
    };
    // A repository's mask covers its own packages, unless the line names another repository.
    auto repo_table = [&](const char* file, AtomTable& t) {
        for (size_t i = 0; i < repos.size(); ++i) {
            std::vector<std::string> v;
            for (int m : repos[i].masters) load_masks(repos[m].path + "/profiles/" + file, v);
            load_masks(repos[i].path + "/profiles/" + file, v);
            for (auto& l : v)
                if (auto a = parse_atom(words(l)[0], true)) {
                    if (a->repo.empty()) a->repo = repos[i].name;
                    t.add(std::move(*a), {});
                }
        }
    };
    repo_table("package.mask", repo_mask_);
    repo_table("package.unmask", unmask_);
    std::vector<std::string> pm, un, sys;
    for (auto& nd : nodes_) {
        load_masks(nd.path + "/package.mask", pm);
        load_masks(nd.path + "/package.unmask", un);
        load_masks(nd.path + "/packages", sys);
        load_masks(nd.path + "/package.provided", provided);
    }
    to_table(pm, profile_mask_);
    load_masks(host("/etc/portage/package.unmask"), un);
    to_table(un, unmask_);
    std::vector<std::string> um;
    load_masks(host("/etc/portage/package.mask"), um);
    to_table(um, user_mask_);
    for (auto& l : sys)
        if (l[0] == '*')
            if (auto a = parse_atom(sv(l).substr(1))) system_set.push_back(std::move(*a));
    load_table(host("/etc/portage/package.keywords"), accept_kw_);
    load_table(host("/etc/portage/package.accept_keywords"), accept_kw_);
    load_table(host("/etc/portage/package.license"), pkg_license_);
    load_exheres();
    for (auto& rp : repos)
        for (auto& l : lines(rp.path + "/profiles/license_groups")) {
            auto w = words(l);
            auto& g = license_groups_[std::string(w[0])];
            for (size_t i = 1; i < w.size(); ++i) g.emplace_back(w[i]);
        }
}

// ---- USE -------------------------------------------------------------------
// The same steps as compute_flags, but with an answer to "who said so?".
std::string Config::flag_reason(const Pkg& p, sv flag) const {
    sv rn = repo_name(p);
    bool stable = is_stable(p);
    if (flag == arch) return "the architecture";
    if (rule(mask_, p, flag, stable).value_or(false)) return "masked by the profile (use.mask)";
    if (rule(force_, p, flag, stable).value_or(false)) return "forced by the profile (use.force)";
    if (env_use_.get(flag)) return "USE in the environment";
    if (last_token(user_pkg_use_.match(p, rn), flag)) return "/etc/portage/package.use";
    auto env = pkg_env_.match(p, rn);
    for (size_t i = env.size(); i-- > 0;)
        for (size_t j = env[i]->tokens.size(); j-- > 0;)
            if (env_file(env[i]->tokens[j]).second.get(flag)) return "/etc/portage/env/" + env[i]->tokens[j] + " (package.env)";
    if (conf_use_.get(flag)) return "/etc/portage/make.conf";
    for (size_t i = nodes_.size(); i-- > 0;) {
        bool one = !node_pkg_use_[i].empty() && last_token(node_pkg_use_[i].match(p, rn), flag);
        if (!one && !node_use_[i].get(flag)) continue;
        std::string w = nodes_[i].path;
        if (nodes_[i].user) return "/etc/portage/profile";
        if (size_t at = w.find("/profiles/"); at != std::string::npos) w.erase(0, at + 10);
        return "the profile " + w + (one ? ", for this package" : "");
    }
    if (flag == "test" && (" " + get("FEATURES") + " ").find(" test ") != std::string::npos) return "FEATURES=test";
    if (p.repo >= 0 && (last_token(repo_pkg_use_[p.repo].match(p, rn), flag) || repo_use_[p.repo].get(flag))) return "the repository " + std::string(rn);
    return "the default of the ebuild";
}
std::optional<bool> Config::rule(const UseRules& r, const Pkg& p, sv flag, bool stable) const {
    sv rn = repo_name(p);
    auto level = [&](const UseRules::Level& l) -> std::optional<bool> {
        if (stable && !l.pkg_stable.empty())
            if (auto v = last_token(l.pkg_stable.match(p, rn), flag)) return v;
        if (!l.pkg.empty())
            if (auto v = last_token(l.pkg.match(p, rn), flag)) return v;
        if (stable)
            if (auto v = l.stable.get(flag)) return v;
        return l.all.get(flag);
    };
    for (size_t i = r.levels.size(); i-- > 0;)
        if (auto v = level(r.levels[i])) return v;
    if (p.repo >= 0) {
        if (auto v = level(r.repo_levels[p.repo])) return v;
        for (size_t i = repos[p.repo].masters.size(); i-- > 0;)
            if (auto v = level(r.repo_levels[repos[p.repo].masters[i]])) return v;
    }
    return {};
}

void Config::compute_flags(Pkg& p) const {
    if (p.flags_ready) return;
    p.flags_ready = true;
    each_word(p.iuse, [&](sv w) {
        Flag f;
        if (w[0] == '+') f.dflt = true, w.remove_prefix(1);
        else if (w[0] == '-') w.remove_prefix(1);
        f.name = w;
        p.flags.push_back(f);
    });
    std::sort(p.flags.begin(), p.flags.end(), [](auto& a, auto& b) { return a.name < b.name; });
    p.flags.erase(std::unique(p.flags.begin(), p.flags.end(), [](auto& a, auto& b) { return a.name == b.name; }),
                  p.flags.end());
    if (p.flags.empty()) return;
    sv rn = repo_name(p);
    auto user = user_pkg_use_.match(p, rn);
    std::vector<std::vector<const AtomTable::Row*>> prof(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i)
        if (!node_pkg_use_[i].empty()) prof[i] = node_pkg_use_[i].match(p, rn);
    std::vector<const AtomTable::Row*> env;
    if (!pkg_env_.empty()) env = pkg_env_.match(p, rn);
    bool test = (" " + get("FEATURES") + " ").find(" test ") != std::string::npos;
    bool stable = is_stable(p);
    for (auto& f : p.flags) {
        std::optional<bool> v = env_use_.get(f.name);
        if (!v) v = last_token(user, f.name);
        for (size_t i = env.size(); !v && i-- > 0;)
            for (size_t j = env[i]->tokens.size(); !v && j-- > 0;) v = env_file(env[i]->tokens[j]).second.get(f.name);
        if (!v) v = conf_use_.get(f.name);
        for (size_t i = nodes_.size(); !v && i-- > 0;) {
            v = last_token(prof[i], f.name);
            if (!v) v = node_use_[i].get(f.name);
        }
        if (!v && test && f.name == "test") v = true;
        if (!v && p.repo >= 0) {
            v = last_token(repo_pkg_use_[p.repo].match(p, rn), f.name);
            if (!v) v = repo_use_[p.repo].get(f.name);
        }
        f.on = v.value_or(f.dflt);
        if (rule(force_, p, f.name, stable).value_or(false)) f.on = f.fixed = true;
        if (rule(mask_, p, f.name, stable).value_or(false)) f.on = false, f.fixed = true;
        if (f.name == arch) f.on = f.fixed = true;
    }
}

std::optional<bool> Config::implicit_flag(sv flag) const {
    if (auto it = implicit_cache_.find(flag); it != implicit_cache_.end()) return it->second;
    std::optional<bool> r;
    if (implicit_.contains(flag)) {
        std::optional<bool> v = env_use_.get(flag);
        if (!v) v = conf_use_.get(flag);
        for (size_t i = nodes_.size(); !v && i-- > 0;) v = node_use_[i].get(flag);
        bool on = v.value_or(false);
        Pkg none;
        if (rule(force_, none, flag, false).value_or(false)) on = true;
        if (rule(mask_, none, flag, false).value_or(false)) on = false;
        r = on || flag == arch;
    }
    implicit_cache_.emplace(flag, r);
    return r;
}

std::string Config::global_use() const {
    std::set<std::string> names, on;
    for (auto& l : node_use_)
        for (auto& [f, v] : l.flags) names.insert(f);
    for (auto* l : {&conf_use_, &env_use_})
        for (auto& [f, v] : l->flags) names.insert(f);
    std::vector<std::string> expand;
    each_word(get("USE_EXPAND"), [&](sv w) {
        std::string x(w);
        for (char& c : x) c = std::tolower(static_cast<unsigned char>(c));
        expand.push_back(x + "_");
    });
    names.insert(arch);
    Pkg none;
    for (auto& f : names) {
        std::optional<bool> v = env_use_.get(f);
        if (!v) v = conf_use_.get(f);
        for (size_t i = nodes_.size(); !v && i-- > 0;) v = node_use_[i].get(f);
        if (rule(force_, none, f, false).value_or(false) || f == arch) v = true;
        if (rule(mask_, none, f, false).value_or(false)) v = false;
        if (v.value_or(false) && std::none_of(expand.begin(), expand.end(), [&](auto& x) { return f.starts_with(x); })) on.insert(f);
    }
    std::string all;
    for (auto& f : on) all += (all.empty() ? "" : " ") + f;
    return all;
}

// ---- settings of one package -----------------------------------------------
bool Config::is_incremental(sv n) {
    static const StrSet all{"ACCEPT_KEYWORDS", "ACCEPT_LICENSE", "ACCEPT_PROPERTIES", "ACCEPT_RESTRICT", "CONFIG_PROTECT",
                            "CONFIG_PROTECT_MASK", "ENV_UNSET", "FEATURES", "IUSE_IMPLICIT", "PROFILE_ONLY_VARIABLES", "USE",
                            "USE_EXPAND", "USE_EXPAND_HIDDEN", "USE_EXPAND_IMPLICIT", "USE_EXPAND_UNPREFIXED"};
    return all.contains(n);
}
std::string Config::get(sv n, sv other) const {
    if (n == "CONFIG_PROTECT" || n == "CONFIG_PROTECT_MASK") { // what was merged a moment ago counts for the next one
        Vars now{{std::string(n), {}}};
        if (auto it = vars.find(n); it != vars.end()) now[std::string(n)] = it->second;
        renew(now);
        return now[std::string(n)];
    }
    auto it = vars.find(n);
    return it == vars.end() ? std::string(other) : it->second;
}
const std::pair<Vars, UseLayer>& Config::env_file(const std::string& name) const {
    auto [it, fresh] = env_files_.try_emplace(name);
    if (fresh) {
        if (auto t = text_of(conf("/etc/portage/env/") + name)) {
            Vars env = vars;
            // Incremental values are stacked later, so a reference to the old value adds nothing here.
            for (auto& [k, v] : env)
                if (is_incremental(k)) v.clear();
            parse_shell_vars(*t, env, it->second.first, conf_root);
            if (auto u = it->second.first.find(sv("USE")); u != it->second.first.end())
                each_word(u->second, [&](sv x) { it->second.second.apply(x); });
        }
    }
    return it->second;
}
// Packages that were merged meanwhile may have changed /etc/profile.env: a compiler's directory in PATH, protected files.
void Config::renew(Vars& to) const {
    auto t = read_file(host("/etc/profile.env"));
    if (!t || *t == profile_env_) return;
    Vars scratch, now;
    parse_shell_vars(*t, scratch, now, {}, false);
    for (auto& [k, v] : env_d_)
        if (!now.contains(k)) now[k] = "";
    for (auto& [k, v] : now) {
        auto top = above_.find(k);
        if (k == "USE") continue; // the plan was made with the old ones
        if (is_incremental(k)) {
            std::vector<std::string> all;
            each_word(v, [&](sv w) { stack(all, w); });
            if (top != above_.end()) each_word(top->second, [&](sv w) { stack(all, w); });
            std::sort(all.begin(), all.end());
            to[k].clear();
            for (auto& w : all) to[k] += (to[k].empty() ? "" : " ") + w;
        } else if (top == above_.end()) {
            if (v.empty()) to.erase(k);
            else to[k] = v;
        }
    }
}
Vars Config::package_vars(const Pkg& p) const {
    Vars r = vars;
    renew(r);
    if (pkg_env_.empty()) return r;
    for (auto* row : pkg_env_.match(p, repo_name(p)))
        for (auto& f : row->tokens)
            for (auto& [k, v] : env_file(f).first) {
                if (k == "USE") continue;
                if (!is_incremental(k)) {
                    r[k] = v;
                    continue;
                }
                std::vector<std::string> all;
                each_word(r[k], [&](sv w) { stack(all, w); });
                each_word(v, [&](sv w) { stack(all, w); });
                std::string s;
                for (auto& w : all) s += (s.empty() ? "" : " ") + w;
                r[k] = s;
            }
    return r;
}
std::vector<std::string> Config::package_use(const Pkg& p) const {
    std::vector<std::string> r;
    for (auto* row : user_pkg_use_.match(p, repo_name(p)))
        r.insert(r.end(), row->tokens.begin(), row->tokens.end());
    return r;
}
std::vector<std::string> Config::bashrcs(const Pkg& p) const {
    std::vector<std::string> r;
    auto add = [&](const std::string& f) {
        if (!access(f.c_str(), R_OK) && !is_dir(f)) r.push_back(f);
    };
    for (auto& n : nodes_) add(n.path + "/profile.bashrc");
    add(conf("/etc/portage/bashrc"));
    std::string base = conf("/etc/portage/env/") + std::string(p.category()) + "/";
    if (is_dir(base))
        for (auto& n : {std::string(p.pn()), std::string(p.pn()) + ":" + std::string(p.slot),
                        std::string(p.pn()) + "-" + std::string(strip_revision(p.ver)), p.pf()})
            add(base + n);
    return r;
}
std::vector<std::string> Config::eclass_dirs(int repo) const {
    if (repos[repo].exheres) {
        std::vector<std::string> r;
        for (int m : repos[repo].masters) r.push_back(repos[m].path + "/exlibs");
        r.push_back(repos[repo].path + "/exlibs");
        return r;
    }
    std::vector<std::string> r{repos[repo].path + "/eclass"};
    for (size_t i = repos[repo].masters.size(); i-- > 0;) r.push_back(repos[repos[repo].masters[i]].path + "/eclass");
    return r;
}
std::vector<std::string> Config::exlib_dirs(int repo, const std::string& recipe) const {
    auto r = eclass_dirs(repo);
    std::string own = dir_name(recipe), cat = dir_name(own);
    for (auto& d : {cat + "/exlibs", own, own + "/exlibs"})
        if (is_dir(d)) r.push_back(d);
    return r;
}
bool Config::is_foreign(const Pkg& p) const {
    if (p.repo < 0 || !repos[p.repo].exheres || !repos[p.repo].target.gentoo) return false;
    if (auto it = repos[p.repo].opts.find("prefer"); it != repos[p.repo].opts.end() && it->second == "yes") return false;
    std::string cp(p.cp);
    if (foreign_wanted_.contains(cp + "::" + repos[p.repo].name)) return false;
    for (auto& r : repos)
        if (!r.exheres && is_dir(r.path + "/" + cp)) return true;
    return false;
}
void Config::load_exheres() {
    bool gentoo = std::any_of(repos.begin(), repos.end(), [](auto& r) { return !r.exheres; });
    for (auto& r : repos) {
        if (!r.exheres) continue;
        auto& t = r.target;
        t.chost = get("CHOST");
        t.arch = arch;
        t.gentoo = gentoo;
        auto opt = [&](const char* k) {
            auto it = r.opts.find(k);
            return it == r.opts.end() ? std::string() : it->second;
        };
        r.cross = opt("paths") == "cross" || (!gentoo && opt("paths") != "gentoo");
        std::string all = exheres::name_table();
        if (auto own = read_file(conf("/etc/portage/exherbo-names"))) all += "\n" + *own;
        exheres::add_names(t, all);
        std::vector<int> from = r.masters;
        from.push_back(int(&r - repos.data()));
        for (int m : from)
            for (auto& f : {std::string("/profiles/options.conf"), "/profiles/" + arch + "/options.conf"})
                if (auto text = read_file(repos[m].path + f)) exheres::add_options(t, *text), all += *text;
        for (auto& m : exheres::masks(read_file(r.path + "/metadata/repository_mask.conf").value_or(""), t))
            if (auto a = parse_atom(m, true)) {
                if (a->repo.empty()) a->repo = r.name;
                repo_mask_.add(std::move(*a), {});
            }
        t.tag = digest(all + "|" + t.chost + "|" + (gentoo ? "gentoo" : "own") + "|" + exheres_script(), MD5).md5;
    }
}
std::string Config::ebuild_path(const Pkg& p) const {
    if (!p.recipe.empty()) return p.recipe;
    return p.repo < 0 ? std::string() : repos[p.repo].path + "/" + std::string(p.cp) + "/" + p.pf() + ".ebuild";
}

// ---- visibility ------------------------------------------------------------
bool keyword_match(sv keywords, const std::vector<std::string>& accept, bool force_unstable) {
    bool any = false, any_stable = false, any_testing = false;
    for (auto& a : accept) {
        if (a == "**") any = true;
        else if (a == "*") any_stable = true;
        else if (a == "~*") any_testing = true;
    }
    if (any) return true;
    bool ok = false;
    std::string tmp;
    each_word(keywords, [&](sv k) {
        if (ok || k[0] == '-') return;
        if (force_unstable && k[0] != '~') {
            tmp = "~" + std::string(k);
            k = tmp;
        }
        bool testing = k[0] == '~';
        ok = testing ? any_testing : any_stable;
        for (auto& a : accept)
            if (a == k) ok = true;
    });
    return ok;
}

std::vector<std::string> Config::keywords_for(const Pkg& p) const {
    auto acc = accept_keywords_;
    if (accept_kw_.empty()) return acc;
    for (auto* row : accept_kw_.match(p, repo_name(p))) {
        if (row->tokens.empty()) { // a bare atom means "testing of every accepted arch"
            for (size_t i = 0, n = acc.size(); i < n; ++i)
                if (acc[i][0] != '~' && acc[i][0] != '*') stack(acc, "~" + acc[i]);
        }
        for (auto& t : row->tokens) stack(acc, t);
    }
    return acc;
}

bool Config::is_stable(const Pkg& p) const {
    auto acc = keywords_for(p);
    return keyword_match(p.keywords, acc) && !keyword_match(p.keywords, acc, true);
}

StrSet Config::expand_licenses(const std::vector<std::string>& tokens) const {
    StrSet s;
    auto put = [&](auto&& self, sv t, bool on, int depth) -> void {
        if (t.starts_with("@")) {
            if (auto it = license_groups_.find(t.substr(1)); it != license_groups_.end() && depth < 16)
                for (auto& x : it->second) self(self, x, on, depth + 1);
        } else if (t == "*") {
            s.clear();
            if (on) s.emplace("*");
        } else if (on) {
            s.erase("-" + std::string(t));
            s.emplace(t);
        } else {
            s.erase(std::string(t));
            s.emplace("-" + std::string(t));
        }
    };
    for (auto& t : tokens) {
        bool on = !t.starts_with("-");
        put(put, on ? sv(t) : sv(t).substr(1), on, 0);
    }
    return s;
}

bool Config::license_ok(Pkg& p, std::vector<std::string>* missing) const {
    auto tokens = accept_license_;
    bool special = false;
    if (!pkg_license_.empty())
        for (auto* row : pkg_license_.match(p, repo_name(p)))
            for (auto& t : row->tokens) tokens.push_back(t), special = true;
    static thread_local std::optional<StrSet> common;
    static thread_local const Config* owner = nullptr;
    if (owner != this) common.reset(), owner = this;
    if (!common) common = expand_licenses(accept_license_);
    StrSet own;
    if (special) own = expand_licenses(tokens);
    const StrSet& acc = special ? own : *common;
    Dep d = parse_words(p.license);
    auto ok = [&](auto&& self, uint32_t i) -> bool {
        auto& n = d.nodes[i];
        if (n.kind == DepNode::Leaf)
        {
            bool y = acc.contains(n.text) || (acc.contains("*") && !acc.contains("-" + n.text));
            if (!y && missing) missing->push_back(n.text);
            return y;
        }
        if (n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse) {
            compute_flags(p);
            auto* f = p.flag(n.text);
            if ((f && f->on) != (n.kind == DepNode::IfUse)) return true;
        }
        bool all = true, any = false;
        children(d, i, [&](uint32_t c) {
            if (self(self, c)) any = true;
            else all = false;
        });
        return n.kind == DepNode::AnyOf ? any : all;
    };
    return ok(ok, 0);
}

bool Config::is_visible(Pkg& p) const {
    if (p.visible >= 0) return p.visible;
    p.visible = 0;
    static constexpr sv eapis[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    std::string why;
    auto because = [&](Mask m, const std::string& s) {
        p.mask |= m;
        why += (why.empty() ? "" : ", ") + s;
    };
    if (std::find(std::begin(eapis), std::end(eapis), p.eapi) == std::end(eapis)) {
        because(MaskEapi, "EAPI " + std::string(p.eapi));
        p.mask_reason = why;
        return false;
    }
    sv rn = repo_name(p);
    if (p.repo >= 0) {
        bool m = !repo_mask_.match(p, rn).empty() || !profile_mask_.match(p, rn).empty() ||
                 !user_mask_.match(p, rn).empty();
        if (m && unmask_.match(p, rn).empty()) because(MaskPackage, "package.mask");
        else if (is_foreign(p) && unmask_.match(p, rn).empty()) because(MaskPackage, "the main repositories have it; ask for ::" + std::string(rn));
    }
    if (!keyword_match(p.keywords, keywords_for(p))) {
        std::string h = keyword_hint(p);
        because(h == "**" ? MaskMissing : MaskUnstable, h == "**" ? "missing keyword" : h + " keyword");
    }
    if (!license_ok(p)) because(MaskLicense, "license: " + std::string(p.license));
    p.mask_reason = why;
    p.visible = p.mask == 0;
    return p.visible;
}

uint8_t Config::strict_mask(const Pkg& p) const {
    sv rn = repo_name(p);
    uint8_t m = 0;
    if (!repo_mask_.match(p, rn).empty() || !profile_mask_.match(p, rn).empty() || !user_mask_.match(p, rn).empty()) m = MaskPackage;
    if (!keyword_match(p.keywords, accept_keywords_)) m |= keyword_hint(p) == "**" ? MaskMissing : MaskUnstable;
    return m;
}
std::string Config::keyword_hint(const Pkg& p) const {
    std::string found;
    each_word(p.keywords, [&](sv k) {
        if (k[0] != '~') return;
        for (auto& a : accept_keywords_)
            if (found.empty() && (a == k.substr(1) || a == k)) found = k;
    });
    return found.empty() ? "**" : found;
}
std::vector<std::string> Config::missing_licenses(Pkg& p) const {
    std::vector<std::string> v;
    license_ok(p, &v);
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}
std::vector<std::string> Config::mask_remark(const Pkg& p) const {
    std::vector<std::string> files;
    for (auto& r : repos) files.push_back(r.path + "/profiles/package.mask");
    for (auto& n : nodes_) files.push_back(n.path + "/package.mask");
    files.push_back(conf("/etc/portage/package.mask"));
    std::vector<std::string> found;
    for (size_t k = 0; k < files.size(); ++k) {
        if (k < repos.size() && int(k) != p.repo) continue;
        std::function<void(const std::string&)> look = [&](const std::string& f) {
            if (is_dir(f)) {
                for (auto& x : list_dir(f)) look(f + "/" + x);
                return;
            }
            auto t = read_file(f);
            if (!t) return;
            std::vector<std::string> note;
            bool used = false;
            each_line(*t, [&](sv l) {
                l = trim(l);
                if (l.empty()) note.clear(), used = false;
                else if (l[0] == '#') {
                    if (used) note.clear(), used = false;
                    note.emplace_back(l);
                } else {
                    used = true;
                    auto a = parse_atom(l, true);
                    if (!a || !(a->wildcard ? a->matches_cp(p.cp) : a->cp == p.cp) || !a->matches_version(p.ver) || !a->matches_slot(p.slot, p.subslot) || (!a->repo.empty() && a->repo != repo_name(p))) return;
                    found = note;
                    found.insert(found.begin(), "# " + f + ":");
                }
            });
        };
        look(files[k]);
    }
    return found;
}
} // namespace rp
