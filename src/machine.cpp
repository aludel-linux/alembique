// The part of a description that says how packages are built and where they come from.
#include "machine.hpp"

#include "sys.hpp"

#include <algorithm>
#include <functional>
#include <unistd.h>

namespace rp {
namespace {
bool name_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
const std::string repo_base = "/var/db/repos/", mirror = "https://github.com/gentoo-mirror/";
bool has_password(sv s) { // "https://user:word@host"
    size_t a = s.find("://");
    if (a == sv::npos) return false;
    sv rest = s.substr(a + 3);
    size_t at = rest.substr(0, rest.find('/')).find('@');
    return at != sv::npos && rest.substr(0, at).find(':') != sv::npos;
}
bool good_repo_name(sv n) {
    return !n.empty() && n[0] != '-' && std::all_of(n.begin(), n.end(), [](char c) { return name_char(c) || c == '-'; });
}
// NAME [ADDRESS] [option=value]...; what is wrong with it, or nothing.
std::string read_source(const std::vector<sv>& w, Machine::Source& r) {
    r.name = w[1];
    for (size_t i = 2; i < w.size(); ++i) {
        size_t e = w[i].find('=');
        if (i == 2 && (w[i][0] == '/' || w[i].find("://") != sv::npos)) r.uri = w[i];
        else if (e != sv::npos && e > 0 && w[i].substr(0, e).find('/') == sv::npos) r.opts[std::string(w[i].substr(0, e))] = w[i].substr(e + 1);
        else return "what is " + std::string(w[i]) + "? An address looks like https://..., an option like priority=50";
    }
    if (auto it = r.opts.find("location"); it != r.opts.end() && it->second[0] != '/') return "location= needs a full path";
    return "";
}
std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string binhost_line(const Machine::Source& r) {
    std::string s = "binhost " + r.name + " " + r.uri;
    for (auto& [k, v] : r.opts) s += " " + k + "=" + v;
    return s;
}
} // namespace

std::string Machine::Source::place() const {
    if (local()) return uri;
    auto it = opts.find("location");
    return it == opts.end() ? repo_base + name : it->second;
}
std::string Machine::Source::address() const { return local() ? "" : uri.empty() ? mirror + name + ".git" : uri; }
std::string Machine::Source::text() const {
    std::string s = "repo " + name;
    if (!uri.empty() && uri != mirror + name + ".git" && uri != mirror + name) s += " " + uri;
    for (auto& [k, v] : opts) s += " " + k + "=" + v;
    return s;
}

std::optional<Machine::Values> assignments(sv s) {
    Machine::Values r;
    for (size_t i = 0;;) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        if (i == s.size() || s[i] == '#') return r;
        size_t b = i;
        while (i < s.size() && name_char(s[i])) ++i;
        if (i == b || i == s.size() || s[i] != '=' || std::isdigit(static_cast<unsigned char>(s[b]))) return {};
        size_t e = i + 1;
        for (char q = 0; e < s.size() && (q || (s[e] != ' ' && s[e] != '\t')); ++e) {
            if (s[e] == '\\' && q != '\'') ++e;
            else if (q ? s[e] == q : s[e] == '"' || s[e] == '\'') q = q ? 0 : s[e];
            if (e + 1 >= s.size() && q) return {}; // the quotes are not closed
        }
        e = std::min(e, s.size());
        Vars env, out;
        parse_shell_vars(s.substr(b, e - b), env, out, {}, false);
        std::string name(s.substr(b, i - b));
        r.emplace_back(name, out[name]);
        i = e;
    }
}
std::string assignment(const std::string& name, const std::string& value) {
    bool plain = !value.empty() && std::all_of(value.begin(), value.end(), [](char c) { return name_char(c) || sv("-+./:,@%").contains(c); });
    if (plain) return name + "=" + value;
    std::string s = name + "=\"";
    for (char c : value) s += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
    return s + "\"";
}
std::string shell_text(const Machine::Values& v) {
    std::string s;
    for (auto& [n, x] : v) s += assignment(n, x) + "\n";
    return s;
}

void Machine::set(const std::string& name, const std::string& value) {
    // The last word counts, also when a section for one computer says something else than the general one.
    std::erase_if(vars, [&](auto& x) { return x.first == name && value.find("$" + name) == std::string::npos && value.find("${" + name + "}") == std::string::npos; });
    vars.emplace_back(name, value);
}
std::string Machine::read(sv line) {
    given = true;
    auto w = words(line);
    if (w[0] == "profile") {
        if (w.size() != 2 || w[1][0] == '/' || w[1].find("..") != sv::npos) return "a profile is written as default/linux/amd64/23.0/desktop, or REPOSITORY:PATH";
        profile = w[1];
        return "";
    }
    if (w[0] == "repo") {
        if (w.size() < 2 || !good_repo_name(w[1])) return "a repository is written as: repo NAME [ADDRESS or /DIRECTORY] [option=value]";
        Source r;
        if (std::string wrong = read_source(w, r); !wrong.empty()) return wrong;
        std::erase_if(repos, [&](auto& x) { return x.name == r.name; });
        repos.push_back(std::move(r));
        return "";
    }
    if (w[0] == "binhost") {
        Source r;
        if (w.size() < 3 || !good_repo_name(w[1])) return "a source of binary packages is written as: binhost NAME ADDRESS [priority=1] [verify-signature=true]";
        if (std::string wrong = read_source(w, r); !wrong.empty()) return wrong;
        if (r.uri.empty()) return "binhost " + r.name + " needs an address before its options";
        if (auto it = r.opts.find("verify-signature"); it != r.opts.end()) // a slip here would switch the check off in silence
            if (std::string v = lower(it->second); v != "true" && v != "yes" && v != "false" && v != "no") return "verify-signature= is true or false";
        std::erase_if(binhosts, [&](auto& x) { return x.name == r.name; });
        binhosts.push_back(std::move(r));
        return "";
    }
    auto v = assignments(line);
    if (!v) return "here belong: profile NAME, repo NAME, binhost NAME ADDRESS, and variables of make.conf as NAME=\"value\"";
    for (auto& [n, x] : *v) {
        if (n == "USE") return "flags for everything belong into [use]";
        set(n, x);
    }
    return "";
}

std::string Machine::text() const {
    std::string s, own;
    if (!profile.empty()) s += "profile " + profile + "\n";
    for (auto& r : repos) s += r.text() + "\n";
    auto side_by_side = [](const Values& v) {
        std::string r, line;
        for (auto& [k, x] : v) {
            std::string a = assignment(k, x);
            bool wide = a.size() > 40;
            if (!line.empty() && (wide || line.size() + a.size() > 98)) r += line + "\n", line.clear();
            line += (line.empty() ? "" : " ") + a;
            if (wide) r += line + "\n", line.clear();
        }
        return line.empty() ? r : r + line + "\n";
    };
    Values all, one;
    for (auto& x : vars) (here.contains(x.first) ? one : all).push_back(x);
    for (auto& r : binhosts) (here.contains("binhost " + r.name) ? own : s) += binhost_line(r) + "\n";
    s += side_by_side(all), own += side_by_side(one);
    s = "\n[system]\n" + s;
    if (!own.empty()) s += "\n[system @" + host + "]\n" + own;
    for (auto& [n, v] : env) s += "\n[env " + n + "]\n" + side_by_side(v);
    return s;
}

std::string repos_text(const Machine& m) {
    std::string s;
    for (auto& r : m.repos) {
        s += "[" + r.name + "]\nlocation = " + r.place() + "\n";
        auto o = r.opts;
        o.erase("location");
        if (!r.local()) {
            std::string a = r.address();
            o.try_emplace("sync-type", a.starts_with("rsync://") ? "rsync" : "git");
            o.try_emplace("sync-uri", a);
        }
        for (auto& [k, v] : o) s += k + " = " + v + "\n";
    }
    return s;
}
std::map<std::string, std::string> binhost_options(const Machine::Source& r) {
    auto o = r.opts;
    o["sync-uri"] = r.uri;
    return o;
}
std::string binhosts_text(const Machine& m) {
    std::string s;
    for (auto& r : m.binhosts) {
        s += "[" + r.name + "]\n";
        for (auto& [k, v] : binhost_options(r)) s += k + " = " + v + "\n";
    }
    return s;
}
Binhosts binhosts_now(const Config& cfg) {
    Binhosts r;
    std::string name;
    for (auto& l : cfg.lines("/etc/portage/binrepos.conf")) {
        if (l[0] == '[') r[name = l.substr(1, l.find(']') - 1)];
        else if (size_t e = l.find('='); e != std::string::npos) r[name][std::string(trim(sv(l).substr(0, e)))] = trim(sv(l).substr(e + 1));
    }
    return r;
}
std::map<std::string, std::string> binhost_meaning(const std::string& name, std::map<std::string, std::string> o) {
    for (const char* k : {"verify-signature", "frozen"})
        if (auto it = o.find(k); it != o.end()) {
            it->second = lower(it->second);
            if (it->second == "true" || it->second == "yes") it->second = "true";
            else o.erase(it);
        }
    if (auto it = o.find("location"); it != o.end() && it->second == "/var/cache/binhost/" + name) o.erase(it);
    for (std::string& u = o["sync-uri"]; u.ends_with("/") && u.size() > 1;) u.pop_back();
    return o;
}
std::string profile_target(const Machine& m, const Config& cfg) {
    size_t c = m.profile.find(':');
    std::string repo = c == std::string::npos ? "" : m.profile.substr(0, c), path = m.profile.substr(c == std::string::npos ? 0 : c + 1);
    for (auto& r : cfg.repos)
        if (repo.empty() ? &r == &cfg.repos[cfg.main_repo] : r.name == repo) return "../.." + r.sys_path + "/profiles/" + path;
    return "";
}

bool only_here(const std::string& n, const std::string& v) {
    static const std::set<std::string> known{"MAKEOPTS", "EMERGE_DEFAULT_OPTS", "VIDEO_CARDS", "INPUT_DEVICES", "GRUB_PLATFORMS", "CCACHE_SIZE", "LCD_DEVICES", "PORTAGE_NICENESS", "ALM_TMPFS"};
    if (known.contains(n) || n.starts_with("CPU_FLAGS_") || v.starts_with("/")) return true;
    for (size_t i = v.find("-march="); i != std::string::npos; i = v.find("-march=", i + 7)) // "native" is right everywhere
        if (!sv(v).substr(i + 7).starts_with("native")) return true;
    return false;
}

Machine machine_now(const Config& cfg, const std::set<std::string>& env_files, std::string& use, std::vector<std::string>& left) {
    Machine m;
    m.given = true;
    // Profile.
    std::string p = real_path("/etc/portage/make.profile");
    for (size_t i = 0; i < cfg.repos.size(); ++i) {
        std::string top = real_path(cfg.repos[i].path) + "/profiles/";
        if (p.starts_with(top)) m.profile = (int(i) == cfg.main_repo ? "" : cfg.repos[i].name + ":") + p.substr(top.size());
    }
    if (m.profile.empty()) left.push_back("the profile is in no repository: " + p);
    // Repositories.
    std::set<std::string> named; // by the user, not only by the defaults of Portage
    for (auto& l : cfg.lines("/etc/portage/repos.conf"))
        if (l[0] == '[' && l.back() == ']') named.insert(l.substr(1, l.size() - 2));
    for (auto& r : cfg.absent)
        if (named.contains(r.section)) left.push_back("repository " + r.section + ", there is no " + r.sys_path);
    for (auto& r : cfg.repos) {
        if (!named.contains(r.section)) continue;
        Machine::Source s;
        s.name = r.section;
        std::string type;
        for (auto& [k, v] : r.opts) {
            if (cfg.repo_defaults.contains(k) && cfg.repo_defaults.at(k) == v) continue;
            if (k == "sync-uri") s.uri = v;
            else if (k == "sync-type") type = v;
            else if (k == "location") {
                if (v != repo_base + s.name) s.opts[k] = v;
            } else s.opts[k] = v;
        }
        if (s.uri.empty()) s.uri = r.sys_path, s.opts.erase("location"), s.opts.erase("auto-sync");
        else if (type != (s.uri.starts_with("rsync://") ? "rsync" : "git")) s.opts["sync-type"] = type;
        if (has_password(s.uri)) {
            left.push_back("repository " + s.name + ", its address has a password in it");
            continue;
        }
        if (s.uri == mirror + s.name + ".git" || s.uri == mirror + s.name) s.uri.clear();
        if (std::any_of(s.opts.begin(), s.opts.end(), [](auto& o) { return o.second.find(' ') != std::string::npos; })) {
            left.push_back("repository " + s.name + ", an option of it has spaces");
            continue;
        }
        m.repos.push_back(std::move(s));
    }
    // Sources of binary packages.
    for (auto& [n, o] : binhosts_now(cfg)) {
        Machine::Source s;
        s.name = n, s.opts = o;
        s.uri = o.contains("sync-uri") ? o.at("sync-uri") : "";
        s.opts.erase("sync-uri");
        if (auto it = s.opts.find("location"); it != s.opts.end() && it->second == "/var/cache/binhost/" + n) s.opts.erase(it);
        std::string why;
        Machine test;
        if (has_password(s.uri)) why = "its address has a password in it";
        else if (n == "DEFAULT") why = "it holds for the others";
        else if (s.uri.empty()) why = "it has no address";
        else if (!test.read(binhost_line(s)).empty() || test.binhosts[0].opts != s.opts || test.binhosts[0].uri != s.uri) why = "an option of it does not fit on a line";
        if (why.empty()) m.binhosts.push_back(std::move(s));
        else left.push_back("binhost " + n + " in binrepos.conf, " + why);
    }
    // make.conf: as it is written, unless that would not give the same values.
    std::string all;
    std::function<void(const std::string&)> collect = [&](const std::string& path) {
        if (is_dir(path)) {
            for (auto& n : list_dir(path))
                if (!n.ends_with("~")) collect(path + "/" + n);
        } else all += read_file(path).value_or("") + "\n";
    };
    collect("/etc/make.conf"), collect("/etc/portage/make.conf");
    auto meaning = [&](const std::string& text) {
        Vars env, out;
        parse_shell_vars(text, env, out);
        for (auto& [k, v] : out) v = squeeze(v);
        return out;
    };
    Vars none, raw, want = meaning(all);
    parse_shell_vars(all, none, raw, {}, false);
    std::vector<std::pair<size_t, std::string>> order; // where each was last set
    for (auto& [k, v] : raw) {
        size_t at = 0;
        for (size_t i = all.find(k + "="); i != std::string::npos; i = all.find(k + "=", i + 1))
            if (!i || !name_char(all[i - 1])) at = i;
        order.emplace_back(at, k);
    }
    std::sort(order.begin(), order.end());
    // What would be so without make.conf need not be said.
    Vars usual;
    {
        auto before = Config::pretended;
        std::function<void(const std::string&)> empty = [&](const std::string& path) {
            if (is_dir(path))
                for (auto& n : list_dir(path)) empty(path + "/" + n);
            else if (exists(path)) Config::pretended[path] = "";
        };
        empty("/etc/make.conf"), empty("/etc/portage/make.conf");
        try {
            usual = Config("").vars;
        } catch (const std::exception&) {}
        Config::pretended = before;
    }
    std::set<std::string> spelled; // these cannot be taken as they are written, "A=1" and later "A=$A 2" for example
    for (size_t round = 0; round <= order.size(); ++round) {
        m.vars.clear();
        for (auto& [at, k] : order) {
            if (k == "USE") {
                use = want[k];
                continue;
            }
            if (has_password(want[k])) {
                if (!round) left.push_back(k + " in make.conf, there is a password in it");
                continue;
            }
            auto it = usual.find(k);
            if (!Config::is_incremental(k) && it != usual.end() && squeeze(it->second) == want[k]) continue;
            std::string v = spelled.contains(k) ? want[k] : raw[k];
            for (size_t i; (i = v.find("\\\n")) != std::string::npos;) v.erase(i, 2);
            m.vars.emplace_back(k, squeeze(v));
        }
        auto got = meaning(shell_text(m.vars));
        auto wrong = std::find_if(m.vars.begin(), m.vars.end(), [&](auto& x) { return got[x.first] != want[x.first] && !spelled.contains(x.first); });
        if (wrong == m.vars.end()) break;
        spelled.insert(wrong->first);
    }
    // Files that lines in package.env name.
    for (auto& n : env_files) {
        auto t = read_file("/etc/portage/env/" + n);
        if (!t) continue;
        Machine::Values v;
        bool ok = n.find('/') == std::string::npos;
        each_line(*t, [&](sv l) {
            if (l = trim(l); l.empty() || l[0] == '#') return;
            auto a = assignments(l);
            if (a) v.insert(v.end(), a->begin(), a->end());
            else ok = false;
        });
        if (ok) m.env[n] = v;
        else left.push_back("/etc/portage/env/" + n + ", it is more than NAME=value lines");
    }
    // Things alm honours that no description holds.
    for (const char* n : {"patches", "savedconfig", "profile", "sets", "bashrc", "package.bashrc"}) {
        std::string at = std::string("/etc/portage/") + n;
        size_t files = 0;
        if (is_dir(at)) walk_tree(at, [&](auto&, const struct stat& st) { files += !S_ISDIR(st.st_mode); });
        else files = exists(at);
        if (files) left.push_back(at);
    }
    return m;
}
} // namespace rp
