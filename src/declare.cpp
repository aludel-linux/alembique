// Declarative administration: "alm system" brings the computer to the state that one file describes,
// remembers every state it reached, and can go back.
#include "declare.hpp"
#include "extras.hpp"

#include "base.hpp"
#include "binpkg.hpp"
#include "commands.hpp"
#include "etc.hpp"
#include "merge.hpp"
#include "resolver.hpp"
#include "sync.hpp"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <fnmatch.h>
#include <functional>
#include <iterator>
#include <optional>
#include <set>
#include <sys/utsname.h>
#include <unistd.h>
#include <utility>

namespace rp {
namespace {
const char* const system_usage = R"(alm system COMMAND     the system as /etc/alembique/system.conf describes it
  init [--full]        write a short description of the system as it is now; --full: with every setting there is
  diff                 what differs from the description; changes nothing
  apply [options]      make the system fit the description
      -p, --pretend    only show what would be done     -y, --yes      do not ask
      -u, --update     newer versions, too              --locked       exactly what system.lock says
      --no-packages    only services, users, files and the like; needs no repositories
      --settings       only what goes to /etc/portage: for making another system from this one
      --no-clean       do not remove what is not needed any more
  lock                 write down the exact versions, flags and repositories: /etc/alembique/system.lock
  history              the states this system was in
  rollback [N]         back to state N, or to the one before the current: packages, settings, and everything the
                       description is about. What else is different in /etc by now is shown and asked about at the end
      --etc, --no-etc  put that back without asking, or leave it (--yes alone leaves it)
  etc [N]              what is different in /etc since the present state was made, or since state N
      etc log          the history of /etc: one entry for each state, and those saved by hand
      etc save [WHY]   keep /etc as it is now
      etc back N [FILE...]    all of /etc as it was when state N was left, or only these files
                              instead of N an entry of the log can stand, by its first word
The description:
  [system]     profile default/linux/amd64/23.0/desktop
               repo guru                         another one: repo NAME https://ADDRESS [priority=50]
               binhost gentoo https://ADDRESS [priority=1] [verify-signature=true]      binary packages
               MAKEOPTS="-j12"                   anything that make.conf can hold, but no USE
  [env NAME]   CC=gcc CXX=g++                    a file for env:NAME
  [base]       keeps the system itself apart: only these repositories may provide it, other packages leave it alone
               repos gentoo                      and what belongs to it besides the profile's @system: btrfs-progs
  [use]        flags for everything              wayland -gnome
  [packages]   what is wanted                    nano jq firefox
               one with settings, on its own     ffmpeg +x264 -vaapi ~amd64 license:NAME env:FILE VIDEO_CARDS: intel
  [settings]   the same for what only comes along; seldom needed, alm chooses what the wanted packages ask for
  [mask] [unmask]   atoms                        [sets]   @names
Everything besides packages; a section that is not there leaves that part of the system alone:
  [host]       name aludel       timezone Europe/Warsaw       locale pl_PL.UTF-8 en_US.UTF-8       keymap pl
  [services]   default NetworkManager sshd       runlevel, then services; one in two runlevels is named twice, one that is
                                             taken out is switched off
               off netmount                      in no runlevel, though a package put it there
  [users]      anna wheel video shell:/bin/zsh   user, then groups; also home: uid: comment:"..."; the password is for passwd
  [files]      /etc/issue "Hello\n"              or: /etc/issue from FILE; also mode:0600. What was there before comes back
  [boot]       args quiet loglevel=3             timeout 2      (GRUB; without it the arguments go to /etc/kernel/cmdline)
  [kernel]     +BPF_LSM -FLOPPY HZ=1000          options for kernels that are compiled here
  include FILE      another file                 [packages @HOST]   a section for one computer, also [system @HOST]
)";
const std::string conf_file = "/etc/alembique/system.conf", lock_file = "/etc/alembique/system.lock", state_dir = "/var/lib/alembique";
const char* const begin_mark = "# >>> alm system: written from /etc/alembique/system.conf, changes here are lost";
const char* const end_mark = "# <<< alm system";
const char* const chosen_mark = "# chosen by alm for what only comes along";
const char* const not_all = ", but not all of services, users and files";
const std::vector<std::string> portage_files{"package.use", "package.accept_keywords", "package.license", "package.env", "package.mask", "package.unmask"};

std::string host_name() {
    utsname u;
    return uname(&u) ? std::string() : std::string(u.nodename);
}
bool yes_no(const std::string& q) {
    std::printf("\n%s [yes/no] ", q.c_str());
    std::fflush(stdout);
    std::string l;
    for (int c; (c = std::getchar()) != EOF && c != '\n';) l += char(std::tolower(c));
    return l == "y" || l == "yes";
}
std::string without_comment(sv l) {
    for (size_t h = l.find('#'); h != sv::npos; h = l.find('#', h + 1))
        if (h == 0 || l[h - 1] == ' ' || l[h - 1] == '\t') return std::string(trim(l.substr(0, h)));
    return std::string(trim(l));
}

void read_into(Description& d, const std::string& file, const std::string& host, int depth) {
    auto t = read_file(file);
    if (!t) {
        d.errors.push_back("cannot read " + file);
        return;
    }
    std::string section, env;
    bool here = true;
    int n = 0;
    each_line(*t, [&](sv raw) {
        ++n;
        std::string l = without_comment(raw);
        auto bad = [&](const std::string& why) { d.errors.push_back(file + ":" + std::to_string(n) + ": " + why); };
        if (l.empty()) return;
        if (l[0] == '[') {
            if (l.back() != ']') return bad("a section looks like [packages]");
            auto w = words(sv(l).substr(1, l.size() - 2));
            section = w.empty() ? "" : std::string(w[0]);
            static const std::set<std::string> known{"system", "env", "base", "use", "packages", "settings", "mask", "unmask", "sets"};
            if (!known.contains(section) && !Host::section(section)) bad("no such section: [" + section + "]");
            size_t from = 1;
            env.clear();
            if (section == "env") {
                if (w.size() < 2 || w[1][0] == '@' || w[1][0] == '.' || w[1].find('/') != sv::npos) return section.clear(), bad("the section of a file is written as [env NAME]");
                env = w[1], from = 2;
            }
            here = w.size() <= from;
            for (size_t i = from; i < w.size(); ++i) {
                if (w[i][0] != '@') bad("a computer is written as @NAME");
                else d.hosts.emplace(w[i].substr(1)), here = here || w[i].substr(1) == host;
            }
            if (here && section == "env") d.machine.env[env].clear();
            if (here && section == "system") d.machine.given = true;
            if (here && section == "base") d.base = true;
            if (here && Host::section(section)) d.host.given.insert(section);
            return;
        }
        auto w = words(l);
        if (w[0] == "include") {
            if (w.size() != 2) return bad("include needs one file");
            if (depth > 8) return bad("too many files include each other");
            std::string f(w[1]);
            read_into(d, f[0] == '/' ? f : dir_name(file) + "/" + f, host, depth + 1);
            return;
        }
        if (section.empty()) return bad("this line is in no section");
        if (section == "system") { // the line as it is: # may be part of a value
            Machine other;
            std::string wrong = (here ? d.machine : other).read(w[0] == "profile" || w[0] == "repo" || w[0] == "binhost" ? sv(l) : trim(raw));
            return wrong.empty() ? void() : bad(wrong);
        }
        if (Host::section(section)) { // quotes may hold a #, too
            Host other;
            std::string wrong = (here ? d.host : other).read(section, trim(raw), dir_name(file));
            return wrong.empty() ? void() : bad(wrong);
        }
        if (section == "env") {
            auto v = assignments(trim(raw));
            if (!v) return bad("here belong lines like CC=gcc CXX=\"g++\"");
            if (here) d.machine.env[env].insert(d.machine.env[env].end(), v->begin(), v->end());
            return;
        }
        if (section == "use") {
            if (here)
                for (sv x : w) d.use.emplace_back(x[0] == '+' ? x.substr(1) : x);
            return;
        }
        if (section == "sets") {
            if (w.size() != 1 || w[0][0] != '@') return bad("a set is written as @NAME");
            if (here) d.sets.emplace_back(w[0]);
            return;
        }
        auto valid = [&](sv x) {
            auto a = x.find('/') == sv::npos ? parse_atom([&] { // a name alone; its category is looked up later
                size_t at = x.find_first_not_of("<>=~");
                return at == sv::npos ? std::string() : std::string(x.substr(0, at)) + "x/" + std::string(x.substr(at));
            }(), section != "packages") : parse_atom(x, section != "packages");
            return a && !a->blocker;
        };
        if (section == "base") {
            bool names = w[0] == "repos";
            if (names && w.size() < 2) return bad("repos needs the names of repositories");
            for (size_t i = names; i < w.size(); ++i) {
                if (!names && !valid(w[i])) return bad("not a valid package: " + std::string(w[i]));
                auto& to = names ? d.base_repos : d.base_atoms;
                if (here && std::find(to.begin(), to.end(), w[i]) == to.end()) to.emplace_back(w[i]);
            }
            return;
        }
        if (!valid(w[0])) return bad("not a valid package: " + std::string(w[0]));
        if (section == "mask" || section == "unmask") {
            if (w.size() > 1) return bad("only one package on a line here");
            if (here) (section == "mask" ? d.mask : d.unmask).emplace_back(w[0]);
            return;
        }
        Description::Line x;
        x.atom = w[0];
        bool expand = false; // after VAR: the values need no sign
        std::vector<Description::Line> more; // "nano jq firefox"
        for (size_t i = 1; i < w.size(); ++i) {
            sv v = w[i];
            if (v.starts_with("license:")) x.licenses.emplace_back(v.substr(8));
            else if (v.starts_with("env:")) x.env.emplace_back(v.substr(4));
            else if (v.size() > 1 && v.back() == ':') x.use.emplace_back(v), expand = true;
            else if (v[0] == '~' || v == "**" || v == "*") x.keywords.emplace_back(v);
            else if (v[0] == '+' && v.size() > 1) x.use.emplace_back(v.substr(1));
            else if ((v[0] == '-' && v.size() > 1) || expand) x.use.emplace_back(v);
            else if (section == "packages" && x.plain() && valid(v) && (v.find('/') != sv::npos) == (w[0].find('/') != sv::npos)) more.push_back({std::string(v), {}, {}, {}, {}});
            else return bad("what is " + std::string(v) + "? Flags are written +flag or -flag, keywords ~amd64");
        }
        if (!more.empty() && !x.plain()) return bad("a package with settings needs a line of its own");
        if (!here) return;
        (section == "packages" ? d.packages : d.settings).push_back(std::move(x));
        for (auto& m : more) d.packages.push_back(std::move(m));
    });
}

std::string line_text(const Description::Line& l) {
    std::string s = l.atom, pad = " ";
    if (!l.plain() && s.size() < 40) s.resize(40, ' ');
    bool expand = false;
    for (auto& k : l.keywords) s += pad + k;
    for (auto& k : l.licenses) s += pad + "license:" + k;
    for (auto& k : l.env) s += pad + "env:" + k;
    for (auto& u : l.use) {
        expand = expand || u.back() == ':';
        s += pad + (expand || u[0] == '-' ? "" : "+") + u;
    }
    return s + "\n";
}
} // namespace

Description parse_description(const std::string& file, const std::string& host) {
    Description d;
    read_into(d, file, host, 0);
    return d;
}

namespace {
bool describing = true; // not while "alm system" itself brings the world file in line with the description

std::string without_category(const std::string& a) {
    size_t at = a.find_first_not_of("<>=~"), slash = a.find('/');
    return slash == std::string::npos || at == std::string::npos ? a : a.substr(0, at) + a.substr(slash + 1);
}
struct Editor {
    const std::string& host;
    std::vector<std::string> added, removed; // what is still to be done, what is to go
    std::vector<std::pair<std::string, std::string>> renamed;
    std::map<std::string, std::pair<std::string, std::string>> texts; // file: before, after
    std::vector<std::string> said;

    static bool means(sv written, const std::string& atom) { return written == atom || (written.find('/') == sv::npos && written == without_category(atom)); }

    void read(const std::string& file, int depth) {
        auto t = read_file(file);
        if (!t || depth > 9) return;
        std::string section, out;
        bool here = true;
        for (size_t from = 0; from < t->size();) {
            size_t end = t->find('\n', from);
            std::string raw = t->substr(from, end == std::string::npos ? end : end - from + 1), l = without_comment(raw);
            from += raw.size();
            auto w = words(l);
            if (!l.empty() && l[0] == '[') {
                w = words(sv(l).substr(1, l.size() - 2));
                section = w.empty() ? "" : std::string(w[0]);
                here = w.size() <= 1;
                for (size_t i = 1; i < w.size(); ++i) here = here || (w[i][0] == '@' && w[i].substr(1) == host);
            } else if (w.size() == 2 && w[0] == "include") {
                std::string f(w[1]);
                read(f[0] == '/' ? f : dir_name(file) + "/" + f, depth + 1);
            } else if (here && !w.empty() && (section == "packages" || section == "sets")) {
                line(raw, l, w);
            }
            out += raw;
        }
        if (out != *t) texts[file] = {*t, out};
    }
    void line(std::string& raw, const std::string& l, const std::vector<sv>& w) {
        // Either names only, or one name and its settings.
        bool settings = std::any_of(w.begin() + 1, w.end(), [](sv v) { return sv("+-~*").find(v[0]) != sv::npos || v.find(": ") != sv::npos || v.back() == ':' || v.starts_with("license:") || v.starts_with("env:"); });
        size_t start = raw.find(l), left = settings ? 1 : w.size();
        for (size_t i = left; i-- > 0;) {
            size_t at = start + size_t(w[i].data() - l.data());
            std::string name(w[i]);
            std::erase_if(added, [&](auto& a) { return means(name, a); });
            for (auto& [was, is] : renamed)
                if (means(name, was)) {
                    std::string to = name.find('/') == std::string::npos ? without_category(is) : is;
                    if (to != name) raw.replace(at, name.size(), to), said.push_back(name + " is " + to + " now");
                    break;
                }
            if (std::none_of(removed.begin(), removed.end(), [&](auto& a) { return means(name, a); })) continue;
            said.push_back("- " + (settings ? l : name));
            size_t to = at + name.size();
            if (i) while (at > start && (raw[at - 1] == ' ' || raw[at - 1] == '\t')) --at;
            else while (to < raw.size() && (raw[to] == ' ' || raw[to] == '\t')) ++to;
            raw.erase(at, to - at);
            if (!--left) raw.clear();
        }
    }
    // At the end of the first section for every computer, before the empty lines and comments that lead to the next one.
    static void insert(std::string& text, const std::string& section, const std::vector<std::string>& lines) {
        if (lines.empty()) return;
        if (!text.empty() && text.back() != '\n') text += '\n';
        size_t at = std::string::npos;
        bool in = false;
        for (size_t from = 0; from < text.size();) {
            size_t next = text.find('\n', from) + 1;
            std::string l = without_comment(sv(text).substr(from, next - from));
            if (!l.empty() && l[0] == '[') {
                if (in) break;
                in = words(l) == std::vector<sv>{"[" + section + "]"} || l == "[" + section + "]";
            }
            if (in && !l.empty()) at = next;
            from = next;
        }
        std::string more;
        for (auto& x : lines) more += x + "\n";
        if (at == std::string::npos) text += "\n[" + section + "]\n" + more;
        else text.insert(at, more);
    }
};
} // namespace

std::vector<std::string> describe(const Wanted& w, const std::string& file, const std::string& host) {
    if (auto d = parse_description(file, host); !d.errors.empty()) fail(file + " has a mistake, so it was left alone: " + d.errors[0]);
    Editor e{host, w.added, w.removed, w.renamed, {}, {}};
    e.read(file, 0);
    std::vector<std::string> packages, sets;
    for (auto& a : e.added) (a[0] == '@' ? sets : packages).push_back(a), e.said.push_back("+ " + a);
    if (!e.added.empty()) {
        auto& t = e.texts[file];
        if (t.first.empty()) t.first = t.second = read_file(file).value_or("");
        Editor::insert(t.second, "packages", packages);
        Editor::insert(t.second, "sets", sets);
    }
    auto write = [&](bool back) {
        for (auto& [f, t] : e.texts) {
            std::string to = real_path(f); // it may be a link into somebody's collection of settings
            struct stat st;
            mode_t mode = stat(to.c_str(), &st) ? 0644 : st.st_mode & 07777;
            write_file(to, back ? t.first : t.second, mode);
        }
    };
    write(false);
    auto d = parse_description(file, host);
    auto has = [&](const std::string& a) {
        return a[0] == '@' ? std::find(d.sets.begin(), d.sets.end(), a) != d.sets.end()
                           : std::any_of(d.packages.begin(), d.packages.end(), [&](auto& l) { return Editor::means(l.atom, a); });
    };
    if (!d.errors.empty() || !std::all_of(w.added.begin(), w.added.end(), has) || std::any_of(w.removed.begin(), w.removed.end(), has)) {
        write(true);
        fail(file + " could not be changed by itself, so it is as before");
    }
    return e.said;
}

std::string Description::text() const {
    std::string s;
    auto list = [&](const char* name, const std::vector<std::string>& v) {
        if (v.empty()) return;
        s += std::string("\n[") + name + "]\n";
        for (auto& x : v) s += x + "\n";
    };
    if (machine.given) s += machine.text();
    if (base) s += "\n[base]\n" + base_text();
    if (!use.empty()) s += "\n[use]\n" + join(use) + "\n";
    s += "\n[packages]\n";
    std::string own;
    for (auto& p : packages) (here.contains(p.atom) ? own : s) += line_text(p);
    if (!own.empty()) s += "\n[packages @" + machine.host + "]\n" + own;
    list("sets", sets);
    if (!settings.empty()) s += "\n[settings]\n";
    for (auto& p : settings) s += line_text(p);
    list("mask", mask);
    list("unmask", unmask);
    return s + host.text();
}

std::string Description::base_text() const {
    std::string s = base_repos.empty() ? "" : "repos " + join(base_repos) + "\n";
    for (auto& a : base_atoms) s += a + "\n";
    return s;
}
std::map<std::string, std::string> Description::portage() const {
    std::map<std::string, std::string> f;
    if (!use.empty()) f["package.use"] = "*/* " + join(use) + "\n";
    for (auto* v : {&settings, &packages})
        for (auto& l : *v) {
            if (!l.use.empty()) f["package.use"] += l.atom + " " + join(l.use) + "\n";
            if (!l.keywords.empty()) f["package.accept_keywords"] += l.atom + " " + join(l.keywords) + "\n";
            if (!l.licenses.empty()) f["package.license"] += l.atom + " " + join(l.licenses) + "\n";
            if (l.env.empty()) continue;
            f["package.env"] += l.atom;
            for (auto& e : l.env) f["package.env"] += " " + machine.env_name(e);
            f["package.env"] += "\n";
        }
    for (auto& x : mask) f["package.mask"] += x + "\n";
    for (auto& x : unmask) f["package.unmask"] += x + "\n";
    std::set<std::string> begun;
    for (auto& c : chosen) f[c.file] += (begun.insert(c.file).second ? std::string(chosen_mark) + "\n" : "") + c.line + "\n";
    return f;
}

namespace {
// Files as they are and as they should be. A directory gets a file of its own; a plain file gets a marked part at its end.
struct Change {
    std::string path;
    std::optional<std::string> was, will; // nothing: no such file
    bool link = false; // the texts are where a symbolic link points
    bool differs() const { return was != will; }
};
std::string ours(const std::string& text) {
    size_t b = text.find(begin_mark);
    if (b == std::string::npos) return "";
    size_t from = text.find('\n', b), e = text.find(end_mark, b);
    return from == std::string::npos ? "" : text.substr(from + 1, (e == std::string::npos ? text.size() : e) - from - 1);
}
std::string others(const std::string& text) {
    size_t b = text.find(begin_mark);
    if (b == std::string::npos) return text;
    size_t e = text.find(end_mark, b), n = e == std::string::npos ? e : text.find('\n', e);
    return text.substr(0, b) + (n == std::string::npos ? "" : text.substr(n + 1));
}
std::vector<Change> portage_changes(const std::map<std::string, std::string>& want) {
    std::vector<Change> r;
    for (auto& name : portage_files) {
        std::string at = "/etc/portage/" + name, text;
        if (auto it = want.find(name); it != want.end()) text = std::string(begin_mark) + "\n" + it->second + end_mark + "\n";
        Change c;
        if (exists(at) && !is_dir(at)) {
            c.path = at;
            c.was = read_file(at);
            std::string rest = others(c.was.value_or(""));
            if (!text.empty() && !rest.empty() && rest.back() != '\n') rest += '\n';
            c.will = rest + text;
        } else {
            c.path = at + "/zz-alm-system"; // read last
            c.was = read_file(c.path);
            if (!text.empty()) c.will = text;
        }
        r.push_back(std::move(c));
    }
    return r;
}
// Profile, repositories, make.conf and the files for package.env.
std::vector<Change> machine_changes(const Description& d, const Config& cfg) {
    std::vector<Change> r;
    auto part = [&](const std::string& at, bool dir, const std::string& name, const std::string& body) {
        std::string text = body.empty() ? "" : std::string(begin_mark) + "\n" + body + end_mark + "\n";
        Change c;
        if (is_dir(at) || (dir && !exists(at))) {
            c.path = at + "/" + name;
            c.was = read_file(c.path);
            if (!text.empty()) c.will = text;
        } else {
            c.path = at;
            c.was = read_file(at);
            std::string rest = others(c.was.value_or(""));
            if (!text.empty() && !rest.empty() && rest.back() != '\n') rest += '\n';
            if (c.was || !text.empty()) c.will = rest + text;
        }
        r.push_back(std::move(c));
    };
    auto& m = d.machine;
    part("/etc/portage/make.conf", false, "zz-alm-system", shell_text(m.vars));
    part("/etc/portage/repos.conf", true, "zz-alm-system.conf", repos_text(m));
    part("/etc/portage/binrepos.conf", true, "zz-alm-system.conf", binhosts_text(m));
    const std::string env_dir = "/etc/portage/env/alm-system";
    std::set<std::string> files;
    if (is_dir(env_dir))
        for (auto& n : list_dir(env_dir)) files.insert(n);
    for (auto& [n, v] : m.env) files.insert(n);
    for (auto& n : files) {
        Change c;
        c.path = env_dir + "/" + n;
        c.was = read_file(c.path);
        if (m.env.contains(n) && !m.own_env.contains(n)) c.will = "# Written by alm system.\n" + shell_text(m.env.at(n));
        r.push_back(std::move(c));
    }
    if (!m.profile.empty()) {
        Change c;
        c.path = "/etc/portage/make.profile", c.link = true;
        if (exists(c.path)) c.was = link_target(c.path);
        std::string to = profile_target(m, cfg);
        // Written another way it may be the same directory.
        bool same = c.was && !to.empty() && real_path(c.path) == real_path("/etc/portage/" + to) && !real_path(c.path).empty();
        c.will = same || to.empty() ? c.was : std::optional(to);
        r.push_back(std::move(c));
    }
    return r;
}
const char* const base_file = "/etc/alembique/base.conf";
// A file that the user wrote stays and counts; only what it does not say is added. More than once: `more` is what it alone says.
Change base_change(const Description& d, std::vector<std::string>* more = nullptr) {
    Change c;
    c.path = base_file;
    c.was = read_file(c.path);
    std::string rest = others(c.was.value_or(""));
    std::vector<std::string> repos, atoms;
    each_line(rest, [&](sv l) {
        auto w = words(l = trim(l.substr(0, l.find('#'))));
        if (w.empty()) return;
        if (w[0] == "repos") repos.insert(repos.end(), w.begin() + 1, w.end());
        else atoms.emplace_back(l);
    });
    Description add;
    auto lacks = [](const std::vector<std::string>& v, const std::string& x) { return std::find(v.begin(), v.end(), x) == v.end(); };
    if (d.base) {
        for (auto& x : d.base_repos)
            if (lacks(repos, x)) add.base_repos.push_back(x);
        for (auto& x : d.base_atoms)
            if (lacks(atoms, x)) add.base_atoms.push_back(x);
        if (more) {
            for (auto& x : repos)
                if (lacks(d.base_repos, x)) more->push_back("repos " + x);
            for (auto& x : atoms)
                if (lacks(d.base_atoms, x)) more->push_back(x);
        }
    }
    std::string body = add.base_text(), text = std::string(begin_mark) + "\n" + body + end_mark + "\n";
    if (d.base && (rest.empty() || !body.empty())) c.will = rest + (rest.empty() || rest.back() == '\n' ? "" : "\n") + text;
    else if (!rest.empty()) c.will = rest;
    return c;
}
std::string sorted_lines(std::vector<std::string> v) {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    std::string s;
    for (auto& x : v) s += x + "\n";
    return s;
}
std::vector<Change> world_changes(const Description& d) {
    std::vector<std::string> v;
    for (auto& p : d.packages) v.push_back(p.atom);
    std::vector<Change> r{{"/var/lib/portage/world", read_file("/var/lib/portage/world"), sorted_lines(v)}};
    auto sets = read_file("/var/lib/portage/world_sets");
    if (std::string want = sorted_lines(d.sets); sets.value_or("") != want) r.push_back({"/var/lib/portage/world_sets", sets, want});
    return r;
}
std::string without_chosen(const std::string& s) { return s.substr(0, s.find(chosen_mark)); }
std::set<std::string> line_set(const std::string& s) {
    std::set<std::string> r;
    each_line(s, [&](sv l) {
        if (l = trim(l); !l.empty() && l[0] != '#') r.emplace(l);
    });
    return r;
}
// Shows what a change does, line by line; true when it does anything.
bool show_change(const Change& c, const std::string& title) {
    auto a = line_set(title.empty() ? c.was.value_or("") : without_chosen(ours(c.was.value_or("")))), b = line_set(title.empty() ? c.will.value_or("") : without_chosen(ours(c.will.value_or(""))));
    if (a == b) return false;
    size_t same = 0;
    if (!title.empty()) { // the user's own files; saying the same twice changes nothing
        std::set<std::string> own;
        std::function<void(const std::string&)> look = [&](const std::string& path) {
            if (is_dir(path)) {
                for (auto& n : list_dir(path))
                    if (n != "zz-alm-system") look(path + "/" + n);
            } else each_line(others(read_file(path).value_or("")), [&](sv l) { own.insert(squeeze(l)); });
        };
        look(title);
        same = std::erase_if(b, [&](auto& x) { return !a.contains(x) && own.contains(x); });
    }
    std::printf("\n%s\n", title.empty() ? c.path.c_str() : title.c_str());
    if (same) std::printf("  = %zu lines that your own files have, too\n", same);
    for (auto& x : a)
        if (!b.contains(x)) std::printf("  - %s\n", x.c_str());
    for (auto& x : b)
        if (!a.contains(x)) std::printf("  + %s\n", x.c_str());
    return true;
}
void put(const std::string& path, const std::optional<std::string>& text) {
    if (!text) {
        if (exists(path) && unlink(path.c_str())) fail_errno("cannot remove " + path);
        return;
    }
    make_dirs(dir_name(path));
    write_file(path, *text, 0644);
}
void put(const Change& c, const std::optional<std::string>& text) {
    if (!c.link) return put(c.path, text);
    if (exists(c.path) && unlink(c.path.c_str())) fail_errno("cannot remove " + c.path);
    if (text && symlink(text->c_str(), c.path.c_str())) fail_errno("cannot make the link " + c.path);
}
struct Pretended { // until the end of the block every reader sees the new texts, while nothing is written
    explicit Pretended(const std::vector<Change>& v) : before(Config::pretended) {
        for (auto& c : v)
            if (c.differs()) Config::pretended[c.path] = c.will ? *c.will : c.link ? "" : Config::no_file;
    }
    ~Pretended() { Config::pretended = before; }
    std::map<std::string, std::string> before;
};

// ---- the exact state ---------------------------------------------------------------
struct Locked {
    std::string cpv, slot, repo;
    std::vector<std::string> use; // on: flag, off: -flag
    std::string text() const { return cpv + ":" + slot + "::" + (repo.empty() ? "unknown" : repo) + (use.empty() ? "" : " " + join(use)); }
};
std::string repo_state(const Repo& r) {
    if (exists(r.path + "/.git")) {
        Spawn s;
        s.argv = {"git", "-c", "safe.directory=*", "-C", r.path, "rev-parse", "HEAD"};
        if (auto c = capture(s); !c.status) return "git " + std::string(trim(c.out));
    }
    if (auto t = read_file(r.path + "/metadata/timestamp.x")) {
        auto w = words(*t);
        if (!w.empty()) return "time " + std::string(w[0]);
    }
    return "local";
}
std::map<std::string, Locked> installed_state(const Config& cfg, const Installed& inst) {
    std::map<std::string, Locked> r;
    for (Pkg* p : inst.all) {
        if (p->dir.empty()) continue;
        Locked l{p->cpv(), std::string(p->slot), std::string(cfg.repo_name(*p)), {}};
        for (auto& f : p->flags) l.use.push_back((f.on ? "" : "-") + std::string(f.name));
        r[l.cpv] = std::move(l);
    }
    return r;
}
std::string lock_text(const Config& cfg, const std::map<std::string, Locked>& state, const std::vector<Description::Chosen>& chosen) {
    std::string s = "# The exact state of a system, written by alm. Use it with: alm system apply --locked\n";
    for (auto& r : cfg.repos) s += "repo " + r.name + " " + repo_state(r) + "\n";
    for (auto& c : chosen) s += "chosen " + c.file + " " + c.line + "\n";
    for (auto& [k, l] : state) s += l.text() + "\n";
    return s;
}
// What is in force now.
std::vector<Description::Chosen> chosen_now() {
    std::vector<Description::Chosen> v;
    for (auto& name : portage_files) {
        std::string at = "/etc/portage/" + name, t = ours(read_file(is_dir(at) ? at + "/zz-alm-system" : at).value_or(""));
        if (size_t b = t.find(chosen_mark); b != std::string::npos)
            each_line(t.substr(b), [&](sv l) {
                if (l = trim(l); !l.empty() && l[0] != '#') v.push_back({name, std::string(l), ""});
            });
    }
    return v;
}
std::map<std::string, Locked> read_lock(const std::string& text, std::map<std::string, std::string>* repos = nullptr, std::vector<Description::Chosen>* chosen = nullptr) {
    std::map<std::string, Locked> r;
    each_line(text, [&](sv l) {
        auto w = words(l);
        if (w.empty() || w[0][0] == '#') return;
        if (w[0] == "repo") {
            if (repos && w.size() > 2) (*repos)[std::string(w[1])] = std::string(w[2]) + (w.size() > 3 ? " " + std::string(w[3]) : "");
            return;
        }
        if (w[0] == "chosen") {
            if (chosen && w.size() > 2) chosen->push_back({std::string(w[1]), join(std::vector<std::string>(w.begin() + 2, w.end())), ""});
            return;
        }
        Locked x;
        size_t c = w[0].find(':'), q = w[0].find("::");
        if (c == sv::npos || q == sv::npos || q < c) fail("the lock has a line that makes no sense: " + std::string(l));
        x.cpv = w[0].substr(0, c), x.slot = w[0].substr(c + 1, q - c - 1), x.repo = w[0].substr(q + 2);
        if (x.repo == "unknown") x.repo.clear();
        for (size_t i = 1; i < w.size(); ++i) x.use.emplace_back(w[i]);
        r[x.cpv] = x;
    });
    return r;
}

// ---- states of the past ----------------------------------------------------------------
std::vector<int> generations() {
    std::vector<int> v;
    for (auto& n : list_dir(state_dir + "/generations"))
        if (int k = std::atoi(n.c_str()); k > 0 && std::to_string(k) == n) v.push_back(k);
    std::sort(v.begin(), v.end());
    return v;
}
std::string generation_file(int n, const char* what) { return state_dir + "/generations/" + std::to_string(n) + "/" + what; }
// The description itself. When not everybody may read what it held or what it holds now, that stays so.
void put_conf(const std::string& path, const std::optional<std::string>& text, const std::string& like) {
    mode_t mode = 0644;
    struct stat st;
    for (auto* f : {&like, &conf_file})
        if (!stat(f->c_str(), &st)) mode &= st.st_mode;
    put(path, text);
    if (text) chmod(path.c_str(), mode);
}
int current_generation() {
    auto t = read_file(state_dir + "/current");
    return t ? std::atoi(t->c_str()) : 0;
}
int remember(const std::string& conf, const std::string& lock, const std::string& why, bool secret = false) {
    auto all = generations();
    if (int now = current_generation(); now && read_file(generation_file(now, "system.conf")) == conf && read_file(generation_file(now, "system.lock")) == lock) {
        // The same again; only when something was left open the last time, that is settled now.
        if (auto i = read_file(generation_file(now, "info")).value_or(""); i.find(not_all) != std::string::npos && why.find(not_all) == std::string::npos) write_file(generation_file(now, "info"), i.erase(i.find(not_all), std::strlen(not_all)), 0644);
        return now;
    }
    int n = all.empty() ? 1 : all.back() + 1;
    make_dirs(state_dir + "/generations/" + std::to_string(n));
    char when[64];
    std::time_t t = std::time(nullptr);
    std::tm tm;
    localtime_r(&t, &tm);
    std::strftime(when, sizeof when, "%Y-%m-%d %H:%M", &tm);
    write_file(generation_file(n, "system.conf"), conf, secret ? 0600 : 0644);
    write_file(generation_file(n, "system.lock"), lock, 0644);
    write_file(generation_file(n, "info"), std::string(when) + "  " + why + "\n", 0644);
    write_file(state_dir + "/current", std::to_string(n) + "\n", 0644);
    return n;
}

// ---- the history of /etc
// Packages, services and users change /etc anyway, so a state is only whole with it. It must never keep a system from being changed.
void keep_etc(int state, const std::string& why) {
    if (state <= 0) return;
    try {
        Etc().save(state, why);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "!!! /etc was not added to its history: %s\n", e.what());
    }
}
struct EtcPlan {
    std::vector<Etc::Change> changes;
    std::vector<std::vector<std::string>> commands;
    std::vector<std::string> notes;
    bool any() const { return !changes.empty() || !commands.empty(); }
};
EtcPlan plan_etc(const Etc::Tree& now, const Etc::Tree& then) {
    EtcPlan p;
    p.changes = Etc::differences(now, then);
    p.commands = Etc::memberships(now, then, p.notes);
    // A file that a package brought is no leftover, though it was missing then.
    if (std::any_of(p.changes.begin(), p.changes.end(), [](auto& c) { return !c.will; })) {
        Config cfg("");
        Installed inst(cfg);
        std::set<std::string> theirs;
        for (Pkg* k : inst.all)
            for (auto& [path, x] : read_contents(k->dir + "CONTENTS"))
                if (path.starts_with("/etc/")) theirs.insert(path);
        std::erase_if(p.changes, [&](auto& c) { return !c.will && !c.path.starts_with("/etc/runlevels/") && theirs.contains(c.path); });
    }
    std::vector<std::string> closed;
    for (auto& [f, x] : now.closed)
        if (auto it = then.closed.find(f); it == then.closed.end() || it->second != x) closed.push_back(f);
    for (auto& [f, x] : then.closed)
        if (!now.closed.contains(f)) closed.push_back(f);
    if (!closed.empty()) p.notes.push_back("not everybody may read these, so there is no copy of them, but they are different by now: " + join(closed, ", "));
    return p;
}
void show_etc(const EtcPlan& p, bool contents) {
    Etc::show(p.changes, contents);
    for (auto& c : p.commands) std::printf("  %s\n", join(c).c_str());
    for (auto& n : p.notes) std::printf(" * %s\n", n.c_str());
}
void put_etc_back(const EtcPlan& p) {
    for (auto& c : p.commands)
        if (run(c)) std::fprintf(stderr, "!!! %s failed\n", join(c).c_str());
    Etc().put_back(p.changes);
    if (std::any_of(p.changes.begin(), p.changes.end(), [](auto& c) { return c.path.starts_with("/etc/runlevels/"); }))
        std::puts(" * Services change with the next start of the computer; openrc does it now.");
    if (std::any_of(p.changes.begin(), p.changes.end(), [](auto& c) { return c.path.starts_with("/etc/env.d/"); }) && in_path("env-update")) run({"env-update"});
}
// alm system etc ...
int etc_command(const std::vector<std::string>& a) {
    auto number = [](const std::string& x) { return !x.empty() && x.size() < 7 && x.find_first_not_of("0123456789") == std::string::npos ? std::atoi(x.c_str()) : 0; };
    if (geteuid()) fail("only root can do this");
    std::string c = a.empty() ? "" : a[0];
    Etc etc;
    if (c == "log" && a.size() == 1) {
        auto l = etc.log();
        for (auto& x : l) std::puts(x.c_str());
        if (l.empty()) std::puts("Nothing was kept yet.");
        return 0;
    }
    int now = current_generation();
    if (c == "save") {
        if (!now) fail("there is no state yet; alm system apply makes the first one");
        bool kept = etc.save(now, a.size() > 1 ? join({a.begin() + 1, a.end()}) : "saved by hand");
        std::puts(kept ? ("Kept with state " + std::to_string(now) + ".").c_str() : "Nothing is different since the last time.");
        return 0;
    }
    bool back = c == "back", some = back && a.size() > 2;
    std::string which = back ? (a.size() > 1 ? a[1] : "") : a.empty() ? std::to_string(now) : c;
    if (which.empty() || which.find_first_not_of("0123456789abcdef") != std::string::npos || (!back && a.size() > 1))
        return std::fputs("alm system etc [N] | log | save [WHY] | back N [FILE...]\n", stderr), 2;
    int n = number(which);
    auto then = n ? etc.then(n) : etc.entry(which);
    which = (n ? "state " : "entry ") + which;
    if (!then) fail("there is no copy of /etc for " + which);
    auto p = plan_etc(etc.now(), *then);
    if (some) {
        std::set<std::string> only(a.begin() + 2, a.end());
        for (auto& f : only)
            if (std::none_of(p.changes.begin(), p.changes.end(), [&](auto& x) { return x.path == f; })) std::printf(" * %s: no difference that could be put back\n", f.c_str());
        std::erase_if(p.changes, [&](auto& x) { return !only.contains(x.path); });
        p.commands.clear(), p.notes.clear();
    }
    show_etc(p, true);
    if (!p.any()) return std::printf(back ? "There is nothing to put back from %s.\n" : "/etc is as in %s.\n", which.c_str()), 0;
    if (!back) return 0;
    if (!yes_no("Shall I put this back?")) return std::puts("Nothing was changed."), 130;
    keep_etc(now, "before going back to " + which);
    put_etc_back(p);
    keep_etc(now, some ? "from " + which + ": " + join({a.begin() + 2, a.end()}) : "as in " + which);
    return 0;
}

struct Wishes {
    int etc = 0; // what a rollback does with the rest of /etc: 1 puts it back, -1 leaves it, 0 asks
    bool pretend = false, yes = false, update = false, locked = false, clean = true, packages = true, settings = false;
};

// What the text of a description says once includes are taken in, so that a state of the past stands on its own.
std::string flat(const Description& d) { return "# A system as alm should keep it. alm system --help explains the sections.\n" + d.text(); }

// ---- names without category --------------------------------------------------------------
std::vector<std::string> categories_of(Tree& tree, const Installed& inst, sv pn) {
    auto v = tree.find_name(pn);
    for (Pkg* p : inst.all)
        if (p->pn() == pn && std::find(v.begin(), v.end(), p->cp) == v.end()) v.emplace_back(p->cp);
    if (v.size() > 1) { // the program is meant, not the user or the stand-in named after it
        std::vector<std::string> real;
        for (auto& x : v)
            if (!x.starts_with("virtual/") && !x.starts_with("acct-")) real.push_back(x);
        if (real.size() == 1) v = real;
    }
    return v;
}
std::vector<std::string> full_names(Description& d) {
    std::vector<std::string> errors;
    std::optional<Config> cfg;
    std::optional<Tree> tree;
    std::optional<Installed> inst;
    auto full = [&](std::string& a) {
        if (a.find('/') != std::string::npos) return;
        if (!cfg) cfg.emplace(""), tree.emplace(*cfg), inst.emplace(*cfg);
        size_t at = a.find_first_not_of("<>=~");
        auto x = parse_atom(a.substr(0, at) + "x/" + a.substr(at), true);
        auto v = categories_of(*tree, *inst, sv(x->cp).substr(2));
        if (v.size() == 1) a = a.substr(0, at) + v[0].substr(0, v[0].find('/') + 1) + a.substr(at);
        else errors.push_back(v.empty() ? "there is no package called " + a : a + " is not clear, write one of: " + join(v));
    };
    for (auto* v : {&d.packages, &d.settings})
        for (auto& l : *v) full(l.atom);
    for (auto* v : {&d.mask, &d.unmask})
        for (auto& a : *v) full(a);
    for (auto& a : d.base_atoms) full(a);
    std::set<std::string> seen;
    for (auto& p : d.packages)
        if (!seen.insert(p.atom).second) errors.push_back(p.atom + " is listed twice in [packages]");
    return errors;
}

// ---- settings nobody has to write down ----------------------------------------------------
struct Outcome { // what a plan leads to, whether it is installed already or not
    std::map<std::string, std::pair<std::string, std::set<std::string>>> packages; // by name and slot: version, flags that are on
    std::vector<ConfigChange> changes;
    std::vector<std::string> errors;
};
enum class When { Now, Updated, Fresh }; // Fresh: on a computer where nothing is installed yet
Outcome solve(When when) {
    Outcome o;
    Config cfg("");
    Context ctx(cfg);
    Config there = cfg;
    if (when == When::Fresh) there.root = "/nonexistent";
    Installed inst(there);
    Tree tree(cfg);
    tree.generate = [&](const std::string& e, int r) { return ctx.metadata(e, r); };
    Options opt;
    opt.deep = opt.newuse = opt.with_bdeps = true;
    opt.update = when != When::Now;
    opt.allow_use = opt.allow_license = opt.allow_keywords = true;
    auto r = solve_world(cfg, tree, inst, opt);
    auto add = [&](const Pkg& p) {
        auto& x = o.packages[p.slot_key()];
        x.first = p.ver;
        for (auto& f : p.flags)
            if (f.on) x.second.emplace(f.name);
    };
    for (Pkg* p : r.kept) add(*p);
    for (auto& m : r.merges) add(*m.pkg);
    o.changes = r.changes, o.errors = r.errors;
    o.errors.insert(o.errors.end(), r.blocks.begin(), r.blocks.end());
    return o;
}
Outcome plan(const Description& d, When when, bool only_description) {
    auto files = portage_changes(d.portage());
    auto world = world_changes(d);
    if (d.machine.given || !only_description) {
        Config cfg("");
        auto m = machine_changes(d, cfg);
        files.insert(files.end(), m.begin(), m.end());
    }
    files.insert(files.end(), world.begin(), world.end());
    if (auto c = base_change(d); c.differs()) files.push_back(c);
    std::map<std::string, std::string> before = Config::pretended;
    if (only_description) { // as if the user's own files were gone
        std::function<void(const std::string&)> empty = [&](const std::string& path) {
            if (is_dir(path))
                for (auto& n : list_dir(path)) empty(path + "/" + n);
            else if (exists(path)) Config::pretended[path] = "";
        };
        for (auto& n : portage_files) empty("/etc/portage/" + n);
        empty("/etc/portage/package.keywords");
        if (d.machine.given) empty("/etc/portage/make.conf"), empty("/etc/make.conf"), empty("/etc/portage/repos.conf"), empty("/etc/portage/env");
    }
    for (auto& c : files) {
        std::string t = c.will ? *c.will : c.link ? "" : Config::no_file;
        Config::pretended[c.path] = only_description && !c.link && c.path.starts_with("/etc/portage/") && t.find(begin_mark) != std::string::npos ? ours(t) : t;
    }
    Outcome o;
    try {
        o = solve(when);
    } catch (...) {
        Config::pretended = before;
        throw;
    }
    Config::pretended = before;
    return o;
}
std::string name_of(sv atom) {
    auto x = parse_atom(atom, true);
    return x ? std::string(x->cp) : std::string(atom);
}
std::string who_needs(const ConfigChange& c) {
    for (auto& x : c.remarks)
        if (x.starts_with("# required by ")) return x.substr(14);
    return "";
}
// Finds the settings that dependencies need. What only a human may decide is returned as text:
// licences, testing versions of packages that are wanted themselves, and flags the description says the opposite of.
std::vector<std::string> choose(Description& d, When when, bool only_description, Outcome* last = nullptr) {
    std::vector<std::string> left;
    d.chosen.clear();
    for (int round = 0; round < 6; ++round) {
        auto o = plan(d, when, only_description);
        size_t had = d.chosen.size();
        left.clear();
        for (auto& c : o.changes) {
            auto w = words(c.line);
            std::string cp = name_of(w[0]), values, by = who_needs(c);
            for (size_t i = 1; i < w.size(); ++i) values += (i > 1 ? " " : "") + std::string(w[i]);
            if (!by.empty()) by = " (for " + by + ")";
            auto wanted = std::find_if(d.packages.begin(), d.packages.end(), [&](auto& l) { return name_of(l.atom) == cp; });
            if (c.file == "package.license") {
                left.push_back(cp + " has a licence you have to accept: add license:" + values + " to its line" + by);
                continue;
            }
            if (c.file == "package.accept_keywords" && wanted != d.packages.end()) {
                left.push_back(cp + " only fits as a testing version: add " + values + " to its line" + by);
                continue;
            }
            if (c.file == "package.use") {
                std::string against;
                for (auto* v : {&d.packages, &d.settings})
                    for (auto& l : *v)
                        if (name_of(l.atom) == cp)
                            for (size_t i = 1; i < w.size(); ++i)
                                if (std::string no = w[i][0] == '-' ? std::string(w[i].substr(1)) : "-" + std::string(w[i]); std::find(l.use.begin(), l.use.end(), no) != l.use.end()) against = no;
                if (!against.empty()) {
                    left.push_back(cp + ": the description says " + (against[0] == '-' ? "" : "+") + against + ", but the opposite is needed" + by);
                    continue;
                }
            }
            if (c.file != "package.use" && c.file != "package.accept_keywords") {
                left.push_back("needs a line in " + c.file + ": " + c.line + by);
                continue;
            }
            if (std::none_of(d.chosen.begin(), d.chosen.end(), [&](auto& x) { return x.file == c.file && x.line == c.line; })) d.chosen.push_back({c.file, c.line, who_needs(c)});
        }
        if (d.chosen.size() != had) continue;
        if (last) *last = std::move(o);
        break;
    }
    return left;
}
void choose_or_fail(Description& d, bool update) {
    auto left = choose(d, update ? When::Updated : When::Now, false);
    if (left.empty()) return;
    for (auto& x : left) std::fprintf(stderr, "%s\n", x.c_str());
    fail("the description leaves something open, nothing was done");
}

// One thing a line says, and which flags it is about: "x264", "-x264", or "VIDEO_CARDS: intel".
struct Item {
    std::vector<std::string> words;
    std::string flag; // ends with _ when it stands for a whole variable
};
std::vector<Item> items_of(const std::vector<std::string>& use) {
    std::vector<Item> v;
    bool expand = false;
    for (auto& u : use) {
        if (u.back() == ':') {
            std::string f = u.substr(0, u.size() - 1) + "_";
            for (char& c : f) c = char(std::tolower(c));
            v.push_back({{u}, f}), expand = true;
        } else if (expand) v.back().words.push_back(u);
        else v.push_back({{u}, u[0] == '-' ? u.substr(1) : u});
    }
    return v;
}
bool about(const std::string& atom, const std::string& cp) {
    auto x = parse_atom(atom, true);
    if (!x) return false;
    std::string n(x->cp);
    return n == cp || (n.find('*') != std::string::npos && !fnmatch(n.c_str(), cp.c_str(), 0));
}

// The shortest description with the same result: starts without any setting and puts back only those
// that make a difference once alm chooses the rest itself.
bool shorten(Description& d, size_t& dropped) {
    auto count = [](const Description& x) {
        size_t n = 0;
        for (auto* v : {&x.packages, &x.settings})
            for (auto& l : *v) n += items_of(l.use).size() + l.keywords.size() + l.licenses.size() + l.env.size();
        return n;
    };
    // As the system is, after an update, and on another computer: what only a newer version or a first installation
    // asks for has to stay the same as well.
    const When times[3] = {When::Updated, When::Now, When::Fresh};
    auto aside = [&](Description x, When when) { // what cannot be had elsewhere says nothing about a new computer
        if (when == When::Fresh) std::erase_if(x.packages, [&](auto& l) { return x.here.contains(l.atom); });
        return x;
    };
    Outcome goals[3];
    std::set<std::string> known; // trouble the system has anyway
    for (int i = 0; i < 3; ++i) {
        auto x = aside(d, times[i]);
        for (auto& e : choose(x, times[i], true, &goals[i])) known.insert(e);
        known.insert(goals[i].errors.begin(), goals[i].errors.end());
    }
    auto worse = [&](const std::vector<std::string>& v) { return std::any_of(v.begin(), v.end(), [&](auto& e) { return !known.contains(e); }); };
    Description s = d;
    std::vector<Description::Line*> now, full;
    for (auto [a, b] : {std::pair{&s.packages, &d.packages}, {&s.settings, &d.settings}})
        for (size_t i = 0; i < a->size(); ++i) {
            auto &x = (*a)[i], &y = (*b)[i];
            now.push_back(&x), full.push_back(&y);
            x.use.clear(), x.keywords.clear();
            bool here = std::any_of(goals[2].packages.begin(), goals[2].packages.end(), [&](auto& p) { return about(y.atom, p.first.substr(0, p.first.find(':'))); });
            if (!here) x.licenses.clear(), x.env.clear();
        }
    std::vector<std::set<size_t>> back(now.size()); // which items of a line are needed after all
    for (int round = 0, good = 0; round < 90; ++round) {
        const Outcome& goal = goals[round % 3];
        Description t = aside(s, times[round % 3]);
        Outcome o;
        auto open = choose(t, times[round % 3], true, &o);
        std::erase_if(open, [&](auto& x) { return known.contains(x); });
        bool more = false;
        auto differs = [&](const std::string& key, bool whole) {
            auto a = goal.packages.find(key);
            auto b = std::as_const(o.packages).find(key);
            std::string cp = key.substr(0, key.find(':'));
            bool version = a == goal.packages.end() || b == o.packages.end() || a->second.first != b->second.first;
            std::set<std::string> flags;
            if (a != goal.packages.end() && b != o.packages.end())
                std::set_symmetric_difference(a->second.second.begin(), a->second.second.end(), b->second.second.begin(), b->second.second.end(), std::inserter(flags, flags.end()));
            if (!version && flags.empty() && !whole) return;
            for (size_t i = 0; i < now.size(); ++i) {
                if (!about(full[i]->atom, cp)) continue;
                if ((version || whole) && now[i]->keywords != full[i]->keywords) now[i]->keywords = full[i]->keywords, more = true;
                auto v = items_of(full[i]->use);
                for (size_t k = 0; k < v.size(); ++k) {
                    bool hit = whole || v[k].flag == "*" || (v[k].flag.ends_with("_") ? std::any_of(flags.begin(), flags.end(), [&](auto& f) { return f.starts_with(v[k].flag); }) : flags.contains(v[k].flag));
                    if (hit && back[i].insert(k).second) more = true;
                }
                now[i]->use.clear();
                for (size_t k : back[i]) now[i]->use.insert(now[i]->use.end(), v[k].words.begin(), v[k].words.end());
            }
        };
        std::set<std::string> keys;
        for (auto& [k, x] : goal.packages) keys.insert(k);
        for (auto& [k, x] : o.packages) keys.insert(k);
        for (auto& k : keys) differs(k, false);
        if (!more) { // nothing to grasp by a flag: everything about whatever still differs or is still open
            for (auto& k : keys) {
                auto a = goal.packages.find(k);
            auto b = std::as_const(o.packages).find(k);
                std::string cp = k.substr(0, k.find(':'));
                bool named = std::any_of(open.begin(), open.end(), [&](auto& x) { return x.starts_with(cp + " ") || x.starts_with(cp + ":"); });
                if (named || a == goal.packages.end() || b == o.packages.end() || a->second != b->second) differs(k, true);
            }
        }
        if (more) {
            good = 0;
            continue;
        }
        if (!open.empty() || worse(o.errors) || o.packages != goal.packages) return false;
        if (++good < 3) continue;
        // Two lines may have come back for the same reason: try each one without, lines for one version first.
        std::vector<size_t> turn(now.size());
        for (size_t i = 0; i < turn.size(); ++i) turn[i] = i;
        auto rank = [&](size_t i) { return std::string("<>=~").find(full[i]->atom[0]) != std::string::npos ? 0 : full[i]->atom.find('*') != std::string::npos ? 2 : 1; };
        std::stable_sort(turn.begin(), turn.end(), [&](size_t a, size_t b) { return rank(a) < rank(b); });
        auto same = [&] {
            for (int i : {2, 0, 1}) { // where most is asked for comes first
                Description t = aside(s, times[i]);
                Outcome o;
                if (worse(choose(t, times[i], true, &o)) || worse(o.errors) || o.packages != goals[i].packages) return false;
            }
            return true;
        };
        for (size_t i : turn) {
            if (!now[i]->keywords.empty()) {
                auto was = std::exchange(now[i]->keywords, {});
                if (!same()) now[i]->keywords = was;
            }
            if (!now[i]->licenses.empty()) { // make.conf may accept it already
                auto was = std::exchange(now[i]->licenses, {});
                if (!same()) now[i]->licenses = was;
            }
            for (auto k = back[i].begin(); k != back[i].end();) {
                auto v = items_of(full[i]->use);
                auto was = now[i]->use;
                now[i]->use.clear();
                for (size_t x : back[i])
                    if (x != *k) now[i]->use.insert(now[i]->use.end(), v[x].words.begin(), v[x].words.end());
                if (same()) k = back[i].erase(k);
                else now[i]->use = was, ++k;
            }
        }
        std::erase_if(s.settings, [](auto& l) { return l.plain(); });
        dropped = count(d) - count(s);
        d = std::move(s);
        return true;
    }
    return false;
}

// For people: names without category where that is clear, and packages without settings side by side.
std::string short_text(Description d) {
    Config cfg("");
    Tree tree(cfg);
    Installed inst(cfg);
    for (auto* v : {&d.packages, &d.settings})
        for (auto& l : *v) {
            auto x = parse_atom(l.atom, true);
            if (!x || l.atom.find('*') != std::string::npos) continue;
            auto c = categories_of(tree, inst, sv(x->cp).substr(x->cp.find('/') + 1));
            size_t at = l.atom.find_first_not_of("<>=~");
            if (c.size() != 1 || c[0] != x->cp) continue;
            bool own = d.here.erase(l.atom);
            l.atom = l.atom.substr(0, at) + l.atom.substr(l.atom.find('/') + 1);
            if (own) d.here.insert(l.atom);
        }
    std::string plain[2], line[2];
    for (auto& l : d.packages) {
        if (!l.plain() || d.here.contains(l.atom)) continue;
        int k = l.atom.find('/') != std::string::npos; // the ones with a category on lines of their own
        if (!line[k].empty() && line[k].size() + l.atom.size() > 98) plain[k] += line[k] + "\n", line[k].clear();
        line[k] += (line[k].empty() ? "" : " ") + l.atom;
    }
    for (int k : {0, 1})
        if (!line[k].empty()) plain[k] += line[k] + "\n";
    std::erase_if(d.packages, [&](auto& l) { return l.plain() && !d.here.contains(l.atom); });
    std::string s = d.text(), mark = "[packages]\n";
    s.insert(s.find(mark) + mark.size(), plain[0] + plain[1]);
    return "# What this computer should have. alm system --help explains the sections.\n" + s;
}

int init(bool full) {
    if (exists(conf_file)) fail(conf_file + " is there already");
    Config cfg("");
    Description d;
    std::map<std::string, size_t> at;
    for (auto& l : cfg.lines("/var/lib/portage/world")) at[l] = d.packages.size(), d.packages.push_back({l, {}, {}, {}, {}});
    d.sets = cfg.lines("/var/lib/portage/world_sets");
    // Settings from /etc/portage; a line for something in the world file goes to that package.
    std::map<std::string, size_t> known;
    std::vector<std::string> odd;
    auto take = [&](const std::string& file, std::vector<std::string> Description::Line::*to) {
        for (auto& l : cfg.lines("/etc/portage/" + file)) {
            auto w = words(l);
            std::string atom(w[0]);
            if (!parse_atom(atom, true)) {
                odd.push_back(file + ": " + l);
                continue;
            }
            Description::Line* x;
            if (auto it = at.find(atom); it != at.end()) x = &d.packages[it->second];
            else {
                auto [k, fresh] = known.try_emplace(atom, d.settings.size());
                if (fresh) d.settings.push_back({atom, {}, {}, {}, {}});
                x = &d.settings[k->second];
            }
            auto& v = x->*to;
            if (std::string k = "~" + cfg.arch; file.ends_with("keywords") && w.size() == 1 && std::find(v.begin(), v.end(), k) == v.end()) v.push_back(k);
            for (size_t i = 1; i < w.size(); ++i)
                if (std::string s(w[i]); std::find(v.begin(), v.end(), s) == v.end() || s.back() == ':' || (!v.empty() && std::any_of(v.begin(), v.end(), [](auto& y) { return y.back() == ':'; }))) v.push_back(s);
        }
    };
    take("package.use", &Description::Line::use);
    take("package.keywords", &Description::Line::keywords);
    take("package.accept_keywords", &Description::Line::keywords);
    take("package.license", &Description::Line::licenses);
    take("package.env", &Description::Line::env);
    for (auto& l : d.packages) std::erase_if(l.keywords, [&](auto& k) { return k == cfg.arch; });
    for (auto& l : d.settings) std::erase_if(l.keywords, [&](auto& k) { return k == cfg.arch; });
    std::erase_if(d.settings, [](auto& l) { return l.plain(); });
    d.mask = cfg.lines("/etc/portage/package.mask");
    d.unmask = cfg.lines("/etc/portage/package.unmask");
    d.host = host_now();
    // "*/* flag" is what [use] is for.
    std::erase_if(d.settings, [&](auto& l) {
        if (l.atom != "*/*" || !l.keywords.empty() || !l.licenses.empty() || !l.env.empty()) return false;
        if (std::any_of(l.use.begin(), l.use.end(), [](auto& u) { return u.back() == ':'; })) return false;
        d.use.insert(d.use.end(), l.use.begin(), l.use.end());
        return true;
    });
    std::vector<std::string> gone, left;
    {
        std::set<std::string> files;
        for (auto* v : {&d.packages, &d.settings})
            for (auto& l : *v) files.insert(l.env.begin(), l.env.end());
        std::string use;
        d.machine = machine_now(cfg, files, use, left);
        std::vector<std::string> all;
        for (sv x : words(use)) all.emplace_back(x);
        d.use.insert(d.use.begin(), all.begin(), all.end());
        // USE of make.conf and "*/*" of package.use may name the same flag; the last word counts, and only that is written.
        std::set<std::string> later;
        for (size_t i = d.use.size(); i--;)
            if (sv f = d.use[i]; !later.emplace(f.substr(f[0] == '-' || f[0] == '+')).second) d.use.erase(d.use.begin() + ptrdiff_t(i));
        d.machine.host = host_name();
        for (auto& [n, v] : d.machine.vars)
            if (only_here(n, v)) d.machine.here.insert(n);
        for (auto& b : d.machine.binhosts) // built for newer processors only
            if (b.uri.find("x86-64-v") != std::string::npos) d.machine.here.insert("binhost " + b.name);
        if (Base b = Base::read(cfg); b.on) {
            d.base = true;
            for (auto& l : cfg.lines(base_file)) {
                auto w = words(l);
                if (w[0] == "repos") d.base_repos.insert(d.base_repos.end(), w.begin() + 1, w.end());
                else d.base_atoms.push_back(l);
            }
        }
    }
    {
        Tree tree(cfg);
        Installed inst(cfg);
        std::erase_if(d.packages, [&](auto& l) {
            auto x = parse_atom(l.atom);
            if (!x) return false;
            for (auto* v : {&tree.versions(x->cp), &inst.versions(x->cp)})
                for (Pkg* p : *v)
                    if (matches(cfg, *p, *x, nullptr, false)) return p->installed ? d.here.insert(l.atom), false : false;
            gone.push_back(l.atom);
            return true;
        });
    }
    size_t dropped = 0;
    if (!full) std::fputs("Looking for the settings that make a difference ...\n", stderr);
    std::vector<std::string> hard; // what would not work on an empty computer, with these settings or the ones there are now
    std::vector<std::string> other; // packages that would come out differently from this file alone
    for (When when : {When::Now, When::Updated, When::Fresh}) {
        Description x = d;
        auto files = Config::pretended;
        if (when == When::Fresh) {
            std::erase_if(x.packages, [&](auto& l) { return x.here.contains(l.atom); });
            Config::pretended["/var/lib/portage/world"] = *world_changes(x)[0].will;
        }
        const Outcome now = solve(when), then = plan(x, when, true);
        Config::pretended = files;
        if (when == When::Fresh)
            for (auto& e : then.errors) // not the loops among build tools: a new computer starts with a compiler
                if (!e.starts_with("circular")) hard.push_back(e.substr(0, e.find('\n')));
        for (auto& [k, x] : now.packages)
            if (auto it = then.packages.find(k); it == then.packages.end() || it->second != x) other.push_back(k);
        for (auto& [k, x] : then.packages)
            if (!now.packages.contains(k)) other.push_back(k);
    }
    std::sort(other.begin(), other.end());
    other.erase(std::unique(other.begin(), other.end()), other.end());
    bool is_short = !full && shorten(d, dropped);
    std::string text = short_text(d);
    if (geteuid()) return std::fputs(text.c_str(), stdout), std::fputs("(only root can write it to /etc/alembique/system.conf)\n", stderr), 0;
    make_dirs(dir_name(conf_file));
    write_file(conf_file, text, 0644);
    std::printf("%s: %zu packages, %zu sets, settings for %zu others.\n", conf_file.c_str(), d.packages.size(), d.sets.size(), d.settings.size());
    for (auto& x : odd) std::printf("  left out, not understood: %s\n", x.c_str());
    for (auto& x : gone) std::printf("  left out, neither installed nor in a repository: %s\n", x.c_str());
    if (is_short) std::printf("  left out, %zu settings that change nothing or that alm finds by itself (--full keeps them)\n", dropped);
    else if (!full) std::puts("  every setting is in it: with fewer the result would not have been the same");
    if (!left.empty()) std::puts("  not in it, copy these yourself when you move to another computer:");
    for (auto& x : left) std::printf("    %s\n", x.c_str());
    if (!hard.empty()) std::puts("  on an empty computer these would stop it, whatever the settings are written in:");
    for (auto& x : hard) std::printf("    %s\n", x.c_str());
    if (!d.here.empty()) std::printf("  installed, but no repository has them any more, so only in [packages @%s]: %s\n", d.machine.host.c_str(), join({d.here.begin(), d.here.end()}).c_str());
    if (!d.machine.here.empty()) std::printf("  only for this computer, in [system @%s]: %s\n", d.machine.host.c_str(), join({d.machine.here.begin(), d.machine.here.end()}).c_str());
    if (other.empty()) std::puts("  checked: from this file alone the plan is the same: now, after an update, and on an empty computer");
    else std::printf("  from this file alone %zu packages would come out differently: %s%s\n", other.size(), join({other.begin(), other.begin() + std::min<size_t>(other.size(), 8)}).c_str(), other.size() > 8 ? " ..." : "");
    std::puts("Your own files below /etc/portage stay and still count. What is in the description now can be deleted there.");
    return 0;
}

enum class Fetch { No, Ask, Yes };
// Takes back what was written on the way, unless everything went well.
struct Undo {
    std::vector<Change> changes;
    bool keep = false;
    Undo() = default;
    Undo(Undo&& o) noexcept : changes(std::exchange(o.changes, {})), keep(o.keep) {}
    Undo& operator=(Undo&& o) noexcept { return std::swap(changes, o.changes), std::swap(keep, o.keep), *this; }
    ~Undo() {
        if (keep) return;
        for (auto& c : changes) try {
                put(c, c.was);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "%s\n", e.what());
            }
    }
};
// Repositories the description names and that are not on this computer. Without them there is no plan.
Undo fetch_missing(const Machine& m, Fetch how) {
    std::vector<const Machine::Source*> need;
    std::vector<std::string> names, alone;
    for (auto& r : m.repos) {
        if (is_dir(r.place()) && !list_dir(r.place()).empty()) continue;
        if (r.local()) alone.push_back(r.name + " (" + r.uri + ")");
        else need.push_back(&r), names.push_back(r.name);
    }
    if (!alone.empty()) fail("these repositories have no address and are not here, copy them first: " + join(alone, ", "));
    Undo u;
    if (need.empty()) return u;
    std::puts("\nRepositories that are not here yet");
    for (auto* r : need) std::printf("  + %s  from %s\n", r->name.c_str(), r->address().c_str());
    if (how == Fetch::No) fail("alm system apply fetches them; there is no plan without them");
    if (geteuid()) fail("only root can do this");
    if (how == Fetch::Ask && !yes_no("Shall I fetch them, to see what the plan is?")) fail("nothing was changed");
    Description d;
    d.machine.repos = m.repos;
    {
        Config cfg("");
        for (auto& c : machine_changes(d, cfg))
            if (c.path.starts_with("/etc/portage/repos.conf") && c.differs()) put(c, c.will), u.changes.push_back(c);
    }
    Config cfg("");
    Context ctx(cfg);
    int bad = sync_repos(ctx, names);
    for (auto* r : need) bad = bad || list_dir(r->place()).empty();
    if (bad) fail("not every repository could be fetched; nothing was changed");
    return u;
}

Description read_or_fail(Fetch how, Undo& fetched) {
    if (!exists(conf_file)) fail("there is no " + conf_file + "; alm system init writes one");
    auto d = parse_description(conf_file, host_name());
    if (!d.errors.empty()) {
        for (auto& e : d.errors) std::fprintf(stderr, "%s\n", e.c_str());
        fail("the description has mistakes, nothing was done");
    }
    auto& m = d.machine;
    for (auto& [n, v] : m.env) { // the user's own file does as well when it says the same
        auto t = read_file("/etc/portage/env/" + n);
        if (!t) continue;
        Vars e1, e2, a, b;
        parse_shell_vars(*t, e1, a), parse_shell_vars(shell_text(v), e2, b);
        if (std::equal(a.begin(), a.end(), b.begin(), b.end())) m.own_env.insert(n);
    }
    std::vector<std::string> open;
    for (auto* v : {&d.packages, &d.settings})
        for (auto& l : *v)
            for (auto& e : l.env)
                if (!m.env.contains(e) && !exists("/etc/portage/env/" + e)) open.push_back(l.atom + ": there is no file for env:" + e + "; write what it holds below [env " + e + "]");
    if (!open.empty()) {
        for (auto& x : open) std::fprintf(stderr, "%s\n", x.c_str());
        fail("the description leaves something open, nothing was done");
    }
    if (!d.hosts.empty() && !d.hosts.contains(host_name()))
        std::fprintf(stderr, " * This computer is called %s; the description has sections for %s, but none for it.\n", host_name().c_str(), join({d.hosts.begin(), d.hosts.end()}, ", ").c_str());
    if (m.given) fetched = fetch_missing(m, how);
    std::optional<Pretended> p;
    {
        Config cfg("");
        if (!m.profile.empty()) {
            std::string to = profile_target(m, cfg);
            if (to.empty() || !is_dir("/etc/portage/" + to)) fail("there is no profile " + m.profile + " here; eselect profile list shows what there is");
        }
        p.emplace(machine_changes(d, cfg));
    }
    auto wrong = full_names(d);
    {
        Config cfg("");
        for (auto& r : d.base_repos)
            if (cfg.repo_index(r) < 0) wrong.push_back("[base]: there is no repository " + r + "; it can be added with repo " + r + " in [system]");
        // A file of the user's may have a binhost of the same name. Nobody should have to guess which options count then.
        auto now = binhosts_now(cfg);
        for (auto& b : m.binhosts) {
            auto want = binhost_meaning(b.name, binhost_options(b)), got = binhost_meaning(b.name, now[b.name]);
            for (auto* v : {&want, &got})
                for (auto& [k, x] : *v) {
                    auto &w = want[k], &g = got[k];
                    if (w == g) continue;
                    wrong.push_back("binhost " + b.name + ": a file of your own in /etc/portage/binrepos.conf says " + k + "=" + (g.empty() ? "nothing" : g) + ", the description " + (w.empty() ? "nothing" : w) + "; make them agree, or take it out of that file");
                    g = w;
                }
        }
        const std::string features = cfg.get("FEATURES");
        auto f = words(features);
        bool wants = std::any_of(f.begin(), f.end(), [](sv x) { return x == "getbinpkg"; });
        bool any = !words(cfg.get("PORTAGE_BINHOST")).empty() || std::any_of(now.begin(), now.end(), [](auto& x) { return x.second.contains("sync-uri"); });
        if (wants && !any) std::fputs(" * FEATURES has getbinpkg, but no source of binary packages is known: add binhost NAME ADDRESS to [system].\n", stderr);
    }
    if (!wrong.empty()) {
        for (auto& x : wrong) std::fprintf(stderr, "%s\n", x.c_str());
        fail("the description has mistakes, nothing was done");
    }
    if (d.packages.empty() && d.sets.empty() && !d.base) fail("the description wants no packages at all; that cannot be meant");
    return d;
}

// Shows what becomes different with another profile, make.conf and so on; what the user's files say already is only counted.
bool show_machine(const Description& d, const std::vector<Change>& v) {
    bool any = false;
    auto& m = d.machine;
    auto title = [first = true](const char* t) mutable { if (std::exchange(first, false)) std::printf("\n%s\n", t); };
    auto make_conf = [] {
        std::string s;
        std::function<void(const std::string&)> add = [&](const std::string& p) {
            if (auto n = Config::names_in(p)) {
                for (auto& x : *n) add(p + "/" + x);
            } else s += Config::text_of(p).value_or("") + "\n";
        };
        add("/etc/make.conf"), add("/etc/portage/make.conf");
        Vars env, out;
        parse_shell_vars(s, env, out);
        for (auto& [k, x] : out) x = squeeze(x);
        return out;
    };
    auto repos = [] {
        std::map<std::string, std::string> r;
        Config cfg("");
        for (auto* l : {&cfg.repos, &cfg.absent})
            for (auto& x : *l) {
                std::string& s = r[x.section];
                s = x.sys_path;
                for (const char* k : {"sync-uri", "priority"})
                    if (auto it = x.opts.find(k); it != x.opts.end()) s += "  " + (k == sv("priority") ? "priority=" + it->second : it->second);
            }
        return r;
    };
    auto binhosts = [] {
        std::map<std::string, std::string> r;
        for (auto& [n, o] : binhosts_now(Config(""))) {
            auto x = binhost_meaning(n, o);
            std::string& s = r[n];
            s = std::exchange(x["sync-uri"], "");
            for (auto& [k, y] : x)
                if (!y.empty()) s += " " + k + "=" + y;
        }
        return r;
    };
    Vars a = make_conf(), b;
    auto ra = repos(), rb = ra, ha = binhosts(), hb = ha;
    {
        Pretended p(v);
        b = make_conf(), rb = repos(), hb = binhosts();
    }
    for (auto& c : v)
        if (c.link && c.differs()) any = true, title("System"), std::printf("  profile: %s\n    before: %s\n", m.profile.c_str(), c.was.value_or("none").c_str());
    for (auto& [k, x] : rb)
        if (auto it = ra.find(k); it == ra.end() || it->second != x) any = true, title("System"), std::printf("  + repository %s: %s\n", k.c_str(), x.c_str());
    for (auto& [k, x] : ra)
        if (!rb.contains(k)) any = true, title("System"), std::printf("  - repository %s (its directory stays)\n", k.c_str());
    for (auto& [k, x] : hb)
        if (auto it = ha.find(k); it == ha.end() || it->second != x)
            any = true, title("System"), std::printf("  %s binhost %s: %s%s\n", it == ha.end() ? "+" : "~", k.c_str(), x.c_str(), it == ha.end() ? "" : ("   before: " + it->second).c_str());
    for (auto& [k, x] : ha)
        if (!hb.contains(k)) any = true, title("System"), std::printf("  - binhost %s\n", k.c_str());
    size_t same = 0;
    std::set<std::string> keys;
    for (auto& [k, x] : a) keys.insert(std::string(k));
    for (auto& [k, x] : b) keys.insert(std::string(k));
    for (auto& k : keys) {
        auto x = a.find(k), y = b.find(k);
        if (x != a.end() && y != b.end() && x->second == y->second) same += std::any_of(m.vars.begin(), m.vars.end(), [&](auto& z) { return z.first == k; });
        else if (y == b.end()) any = true, title("System"), std::printf("  - %s=\"%s\"\n", k.c_str(), x->second.c_str());
        else any = true, title("System"), std::printf("  %s %s=\"%s\"%s\n", x == a.end() ? "+" : "~", k.c_str(), y->second.c_str(), x == a.end() ? "" : ("   before: \"" + x->second + "\"").c_str());
    }
    for (auto& c : v)
        if (c.path.starts_with("/etc/portage/env/") && c.differs()) any = true, title("System"), std::printf("  %s env:%s\n", !c.will ? "-" : c.was ? "~" : "+", base_name(c.path).c_str());
    bool files = std::any_of(v.begin(), v.end(), [](auto& c) { return c.differs(); });
    if (!any && files) title("System"), std::printf("  = %zu variables and %zu repositories as in your own files\n", same, m.repos.size());
    return any || files;
}

void show_overruled(const Description& d) {
    bool first = true;
    std::function<void(const std::string&)> look = [&](const std::string& p) {
        if (auto n = Config::names_in(p)) {
            for (auto& x : *n)
                if (x != "zz-alm-system") look(p + "/" + x);
            return;
        }
        for (auto& [line, counts] : overruled(others(Config::text_of(p).value_or("")), d.machine.vars, d.use)) {
            if (std::exchange(first, false)) std::puts("\nLines of yours without effect, because the description says otherwise");
            std::printf("  %s:%s   what counts: %s\n", p.c_str(), line.c_str(), counts.c_str());
        }
    };
    look("/etc/make.conf"), look("/etc/portage/make.conf");
}

// The differences in settings and in the list of wanted packages.
std::vector<Change> compare(const Description& d, bool& any) {
    std::vector<Change> machine;
    {
        Config cfg("");
        machine = machine_changes(d, cfg); // also without [system]: what an earlier description wrote goes away
    }
    auto v = portage_changes(d.portage());
    any = show_machine(d, machine);
    show_overruled(d);
    for (auto& c : v) any |= show_change(c, "/etc/portage/" + (c.path.ends_with("/zz-alm-system") ? base_name(dir_name(c.path)) : base_name(c.path)));
    std::vector<std::string> more;
    auto base = base_change(d, &more);
    if (base.differs()) {
        any = true;
        std::printf("\n%s%s\n", base_file, !base.was ? "  (the base is kept apart from now on)" : !base.will ? "  (the base is not kept apart any more)" : "");
        auto a = line_set(base.was.value_or("")), b = line_set(base.will.value_or(""));
        for (auto& x : a)
            if (!b.contains(x)) std::printf("  - %s\n", x.c_str());
        for (auto& x : b)
            if (!a.contains(x)) std::printf("  + %s\n", x.c_str());
    }
    for (auto& x : more) std::printf("%s  your own part of the file also says: %s\n", &x == &more[0] ? "\n[base]\n" : "", x.c_str());
    auto w = world_changes(d);
    auto have = line_set(w[0].was.value_or("")), want = line_set(*w[0].will);
    if (have != want) {
        any = true;
        std::puts("\nWanted packages");
        for (auto& x : have)
            if (!want.contains(x)) std::printf("  - %s\n", x.c_str());
        for (auto& x : want)
            if (!have.contains(x)) std::printf("  + %s\n", x.c_str());
    }
    if (w.size() > 1) any |= show_change(w[1], "");
    std::set<std::string> before;
    for (auto& c : v)
        if (std::string t = ours(c.was.value_or("")); t.find(chosen_mark) != std::string::npos) before.merge(line_set(t.substr(t.find(chosen_mark))));
    bool title = false;
    for (auto& c : d.chosen) {
        if (before.erase(c.line)) continue;
        if (!std::exchange(title, true)) std::puts("\nChosen for what only comes along (a line of yours in the description goes first)");
        std::printf("  + %s%s\n", c.line.c_str(), c.reason.empty() ? "" : ("   for " + c.reason).c_str());
    }
    if (!before.empty()) std::puts("\nNot needed any more");
    for (auto& x : before) std::printf("  - %s\n", x.c_str());
    any = any || title || !before.empty();
    auto host = plan_host(d.host);
    show_host(host, true);
    any = any || host.any();
    v.insert(v.end(), w.begin(), w.end());
    v.insert(v.end(), machine.begin(), machine.end());
    v.push_back(base);
    return v;
}

// What the lock wants and is not here like that; `extra`: here, but not in the lock.
std::vector<const Locked*> missing(const std::map<std::string, Locked>& want, const std::map<std::string, Locked>& have, std::vector<std::string>& extra) {
    std::vector<const Locked*> r;
    for (auto& [k, l] : want) {
        auto it = have.find(k);
        if (it == have.end() || it->second.use != l.use || it->second.slot != l.slot) r.push_back(&l);
    }
    for (auto& [k, l] : have)
        if (!want.contains(k)) extra.push_back(k);
    return r;
}

bool has_flags(const Pkg& p, const std::vector<std::string>& use) {
    std::string on;
    each_line(p.data, [&](sv l) {
        if (l.starts_with("USE=")) on = " " + squeeze(l.substr(4)) + " ";
    });
    return std::all_of(use.begin(), use.end(), [&](auto& f) { return (f[0] != '-') == (on.find(" " + f.substr(f[0] == '-') + " ") != std::string::npos); });
}

// Services, users, files and so on alone, as an installer without a network needs it.
int apply_host(const Wishes& w) {
    auto d = parse_description(conf_file, host_name());
    for (auto& e : d.errors) std::fprintf(stderr, "%s\n", e.c_str());
    if (!d.errors.empty()) fail("the description has mistakes, nothing was done");
    auto p = plan_host(d.host);
    show_host(p, false);
    if (!p.any()) std::puts("Services, users and files are as described.");
    else if (w.pretend) return 0;
    else if (!w.yes && !yes_no("Shall I do that?")) return std::puts("Nothing was changed."), 130;
    if (!w.pretend) carry_out(p);
    return !p.missing.empty();
}

int apply(const Wishes& w, const std::string& why) {
    if (geteuid() && !w.pretend) fail("only root can do this; -p shows what would be done");
    if (!w.packages) return apply_host(w);
    Undo fetched;
    auto d = read_or_fail(w.pretend ? Fetch::No : w.yes ? Fetch::Yes : Fetch::Ask, fetched);
    if (w.locked) read_lock(read_file(lock_file).value_or(""), nullptr, &d.chosen);
    else choose_or_fail(d, w.update);
    bool any = false;
    auto changes = compare(d, any);
    if (w.settings) {
        std::erase_if(changes, [](auto& c) { return c.path.starts_with("/var/lib/portage/world"); });
        if (w.pretend) return 0;
        if (!w.yes && !yes_no("Shall I write these settings?")) return std::puts("Nothing was changed."), 130;
        for (auto& c : changes)
            if (c.differs()) put(c, c.will);
        fetched.keep = true;
        return 0;
    }
    std::vector<std::string> goal, args;
    std::map<std::string, Locked> lock;
    if (w.locked) {
        auto t = read_file(lock_file);
        if (!t) fail("there is no " + lock_file);
        std::map<std::string, std::string> repos;
        lock = read_lock(*t, &repos);
        Config cfg("");
        for (auto& [n, was] : repos) {
            int k = cfg.repo_index(n);
            if (k < 0) std::printf("\n * the lock was made with a repository that is missing here: %s\n", n.c_str());
            else if (std::string now = repo_state(cfg.repos[k]); now != was && was != "local")
                std::printf("\n * repository %s is at %s, the lock was made at %s\n", n.c_str(), now.c_str(), was.c_str());
        }
        Installed inst(cfg);
        std::vector<std::string> extra;
        auto need = missing(lock, installed_state(cfg, inst), extra);
        // Only for this run: exactly these versions with exactly these flags are allowed.
        std::string use, kw, lic, un;
        for (auto* l : need) {
            std::string a = "=" + l->cpv;
            goal.push_back(a + (l->repo.empty() || cfg.repo_index(l->repo) < 0 ? "" : "::" + l->repo));
            if (!l->use.empty()) use += a + " " + join(l->use) + "\n";
            kw += a + " **\n", lic += a + " *\n", un += a + "\n";
        }
        Config::pretended["/etc/portage/package.use/zzz-alm-locked"] = use;
        Config::pretended["/etc/portage/package.accept_keywords/zzz-alm-locked"] = kw;
        Config::pretended["/etc/portage/package.license/zzz-alm-locked"] = lic;
        Config::pretended["/etc/portage/package.unmask/zzz-alm-locked"] = un;
        // Packages whose ebuild is gone can still come out of the binary packages kept for this.
        Context ctx(cfg);
        BinStore bins(ctx);
        bins.load_local();
        bool all = !need.empty();
        for (auto* l : need) {
            auto x = parse_atom("=" + l->cpv);
            bool got = false;
            BinStore::preferred[l->cpv] = l->use;
            for (auto& p : bins.all_of(x->cp)) got = got || (p.ver == x->version && has_flags(p, l->use));
            all = all && got;
        }
        args = {"--oneshot", all ? "--usepkgonly" : "--usepkg", "--with-bdeps=y"};
        for (auto& x : extra) std::printf("%s  not in the lock: %s\n", &x == &extra[0] ? "\n" : "", x.c_str());
    } else {
        goal = {"@world"};
        args = {"--deep", "--newuse"}; // with build dependencies only where things are built, as emerge does by itself
        if (w.update) args.push_back("--update");
    }
    auto locked = Config::pretended;
    auto run_merge = [&](std::vector<std::string> extra) {
        if (goal.empty()) return std::puts("\nEvery package is as it should be."), 0;
        auto v = args;
        v.push_back("--base"); // the whole system is meant
        v.insert(v.end(), extra.begin(), extra.end());
        v.insert(v.end(), goal.begin(), goal.end());
        return emerge_command(v, false);
    };
    std::puts("");
    int r;
    {
        Pretended p(changes);
        r = run_merge({"--pretend"});
    }
    Config::pretended = locked;
    if (r) return std::puts("\nThis description cannot be carried out as it is; nothing was changed."), Config::pretended.clear(), r;
    if (w.pretend) return Config::pretended.clear(), 0;
    if (!w.yes && !yes_no("Shall I make the system like this?")) return Config::pretended.clear(), std::puts("Nothing was changed."), 130;

    // The first time, the state before is worth keeping as well.
    {
        Config cfg("");
        Installed inst(cfg);
        if (generations().empty()) {
            Description before;
            for (auto& l : cfg.lines("/var/lib/portage/world")) before.packages.push_back({l, {}, {}, {}, {}});
            before.sets = cfg.lines("/var/lib/portage/world_sets");
            before.host = host_now();
            remember(flat(before), lock_text(cfg, installed_state(cfg, inst), chosen_now()), "before the first apply");
        }
    }
    const int came_from = current_generation();
    size_t since = 0; // packages that were installed or changed by hand after that state
    {
        Config there("");
        Installed have(there);
        std::vector<std::string> extra;
        since = missing(read_lock(read_file(generation_file(came_from, "system.lock")).value_or("")), installed_state(there, have), extra).size();
        since += extra.size();
    }
    keep_etc(came_from, "before: " + why);
    // Before the settings, too, not only before the packages: else going back would bring the new ones along.
    std::vector<std::string> quiet;
    if (std::any_of(changes.begin(), changes.end(), [](auto& c) { return c.differs(); })) {
        Config::pretended.clear();
        if (!snapshot_before(Config(""), "before alm system apply, at state " + std::to_string(came_from), w.update || w.locked)) return 1;
        Config::pretended = locked;
        quiet = {"--no-snapshot"};
    }
    for (auto& c : changes)
        if (c.differs()) put(c, c.will);
    // Everything that is built or replaced stays as a binary package, for the way back.
    std::string f = getenv("FEATURES") ? getenv("FEATURES") : "";
    setenv("FEATURES", (f + " buildpkg unmerge-backup").c_str(), 1);
    setenv("QUICKPKG_DEFAULT_OPTS", "--include-unmodified-config=y", 0);
    try {
        r = run_merge(quiet);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        r = 1;
    }
    if (r) {
        for (auto& c : changes)
            if (c.differs()) put(c, c.was);
        Config::pretended.clear();
        std::puts("\nNot everything could be built. The settings and the list of wanted packages are as they were;\n"
                  "packages that were finished before the failure stay installed. alm system apply goes on from there.");
        std::printf("\nOr back to how it was:\n  alm system rollback %d    the packages and settings of state %d, at once", came_from, came_from);
        if (since) std::printf(" (%zu changed since then without alm system)", since);
        std::puts("");
        if (!latest_snapshot.empty()) std::printf("  alm snapshots back %s     every file of the system, from the next start on\n", latest_snapshot.c_str());
        return r;
    }
    Config::pretended.clear();
    fetched.keep = true;
    // Services, groups and shells come with packages, so this has to wait until those are there.
    bool lacks = false;
    try {
        auto host = plan_host(d.host);
        if (host.any()) std::puts("\nThe rest of the computer");
        carry_out(host);
        for (auto& f : host.files)
            if (f.differs()) std::printf(">>> %s\n", f.path.c_str());
        for (auto& m : host.missing) lacks = true, std::fprintf(stderr, "!!! there is no %s; no package of the description brings it\n", m.c_str());
        for (auto& x : host.notes) std::printf(" * %s\n", x.c_str());
        if (std::any_of(host.files.begin(), host.files.end(), [](auto& f) { return f.differs() && f.path.starts_with("/etc/runlevels/"); }))
            std::puts(" * Services change with the next start of the computer; openrc does it now.");
        if (host.kernel) std::puts(" * The options count for the next kernel that is compiled here (gentoo-kernel, or alm kernel build).");
    } catch (const std::exception& e) {
        lacks = true;
        std::fprintf(stderr, "!!! %s\n!!! The packages are as described; services, files and the like are as they were.\n", e.what());
    }
    if (w.clean) {
        // Only what the lock does not have can go then, so tools for building that came later need no protection.
        std::vector<std::string> v{"--depclean", w.locked ? "--with-bdeps=n" : "--with-bdeps=y"}, extra;
        bool any = true;
        if (w.locked) { // what is in the lock stays, whether something needs it or not
            Config there("");
            Installed have(there);
            missing(lock, installed_state(there, have), extra);
            std::set<std::string> locked_names, wanted;
            for (auto& [k, l] : lock)
                if (auto x = parse_atom("=" + l.cpv)) locked_names.insert(x->cp);
            for (auto& l : there.lines("/var/lib/portage/world"))
                if (auto x = parse_atom(l, true)) wanted.insert(x->cp);
            v.push_back("--base");
            size_t had = v.size();
            for (auto& k : extra)
                // What the description wants and the lock does not know yet is no waste either.
                if (auto x = parse_atom("=" + k); x && (!wanted.contains(x->cp) || locked_names.contains(x->cp))) v.push_back("=" + k);
            any = v.size() > had;
        }
        if (!w.yes) v.push_back("--ask");
        else setenv("CLEAN_DELAY", "0", 1);
        if (any) {
            std::puts(w.locked ? "\nWhat is not in the lock and nothing needs:" : "\nWhat nothing needs any more:");
            std::fflush(stdout);
            r = emerge_command(v, false);
        }
        if (r == 130) r = 0; // "no" is an answer, too
    }
    Config cfg("");
    Installed inst(cfg);
    auto now = installed_state(cfg, inst);
    if (w.locked) {
        std::vector<std::string> extra;
        auto left = missing(lock, now, extra);
        for (auto* l : left) std::printf(" * still differs from the lock: %s\n", l->cpv.c_str());
        if (!left.empty()) r = r ? r : 1;
        else std::printf("\nAll %zu packages of the lock are here%s.\n", lock.size(), extra.empty() ? ", and nothing else" : (", and " + std::to_string(extra.size()) + " others").c_str());
    }
    int n = remember(flat(d), lock_text(cfg, now, d.chosen), why + (lacks ? not_all : ""), d.host.secret());
    write_file(generation_file(n, "as-written.conf"), read_file(conf_file).value_or(""), d.host.secret() ? 0600 : 0644); // with the comments, for alm system rollback
    keep_etc(n, why);
    std::printf("\nThis is state %d now.\n", n);
    return r ? r : lacks;
}

// Going back works with what a state said in full. The file itself comes back as the user wrote it, comments, order and
// includes, as long as it still says the same.
void as_written(const std::string& own) {
    auto full = read_file(conf_file);
    if (!full || own == *full || own.empty()) return;
    put_conf(conf_file, own, conf_file);
    bool same = false;
    try {
        Undo u;
        Description d = read_or_fail(Fetch::No, u);
        same = flat(d) == *full;
    } catch (const std::exception&) {
    }
    if (same) put_conf(generation_file(current_generation(), "as-written.conf"), own, conf_file);
    else put_conf(conf_file, full, conf_file), std::printf("%s holds what that state said; as you wrote it then, it would say something else today.\n", conf_file.c_str());
}

// The last step of going back: what the description is not about, but was different in /etc then.
void rest_of_etc(const Wishes& w, int number, const std::optional<Etc::Tree>& then) {
    const std::string n = std::to_string(number);
    if (!then) return void(std::printf("\n * There is no copy of /etc for state %s; what the description does not mention stays as it is.\n", n.c_str()));
    Etc etc;
    auto p = plan_etc(etc.now(), *then);
    if (p.any() || !p.notes.empty()) std::printf("\nWhat else is different in /etc since state %s%s\n", n.c_str(), w.pretend ? ", as far as it can be said before" : "");
    show_etc(p, true);
    if (p.any() && !w.pretend) {
        if (w.etc > 0 || (!w.etc && !w.yes && yes_no("Shall I put this back, too?"))) {
            put_etc_back(p);
            keep_etc(current_generation(), "the rest of /etc as in state " + n);
            std::puts("/etc is as it was; alm system etc log has what it was before.");
        } else std::printf(" * That stays as it is. alm system etc back %s does it later, for single files, too.\n", n.c_str());
    }
    if (!w.pretend) std::puts(" * /home and the data of programs are as they were a moment ago; those are in snapshots (alm snapshots).");
}
int history() {
    int now = current_generation();
    std::map<std::string, Locked> last;
    bool first = true;
    for (int n : generations()) {
        auto l = read_lock(read_file(generation_file(n, "system.lock")).value_or(""));
        int came = 0, went = 0;
        for (auto& [k, x] : l) came += !last.contains(k);
        for (auto& [k, x] : last) went += !l.contains(k);
        std::string info(trim(read_file(generation_file(n, "info")).value_or("")));
        std::printf("%c %3d  %s, %zu packages", n == now ? '*' : ' ', n, info.c_str(), l.size());
        if (!first) std::printf(" (+%d -%d)", came, went);
        std::puts("");
        last = std::move(l), first = false;
    }
    if (first) std::puts("Nothing was applied yet.");
    return 0;
}
} // namespace

void describe(const Wanted& w, const std::string& root) {
    if (!describing || !root.empty() || !exists(conf_file) || (w.added.empty() && w.removed.empty() && w.renamed.empty())) return;
    // The settings of a package that goes are in /etc/portage, too. Files that were as described before are so afterwards.
    auto settings = [] {
        auto d = parse_description(conf_file, host_name());
        full_names(d);
        d.chosen = chosen_now();
        return portage_changes(d.portage());
    };
    try {
        std::vector<Change> before;
        auto old = parse_description(conf_file, host_name());
        if (!w.removed.empty() && std::any_of(old.packages.begin(), old.packages.end(), [&](auto& l) {
                return !l.plain() && std::any_of(w.removed.begin(), w.removed.end(), [&](auto& a) { return Editor::means(l.atom, a); });
            }))
            before = settings();
        for (auto& s : describe(w, conf_file, host_name())) std::fprintf(stderr, ">>> %s: %s\n", conf_file.c_str(), s.c_str());
        if (before.empty()) return;
        auto after = settings();
        for (size_t i = 0; i < after.size(); ++i)
            if (!before[i].differs() && after[i].differs()) put(after[i], after[i].will);
    } catch (const std::exception& e) { // the package itself is installed or gone, that cannot fail any more
        std::fprintf(stderr, " * %s\n * alm system diff shows what it does not say.\n", e.what());
    }
}

std::vector<std::pair<std::string, std::string>> overruled(const std::string& own, const Machine::Values& vars, const std::vector<std::string>& use) {
    std::vector<std::pair<std::string, std::string>> r;
    Vars e1, e2, mine, all;
    parse_shell_vars(own, e1, mine), parse_shell_vars(own + "\n" + shell_text(vars), e2, all);
    auto at = [&](sv name) { // the last line that sets it
        size_t n = 0, found = 0;
        for (sv rest = own; !rest.empty();) {
            size_t e = rest.find('\n');
            sv t = trim(rest.substr(0, e));
            rest = e == sv::npos ? sv() : rest.substr(e + 1), ++n;
            if (t.starts_with("export ")) t = trim(t.substr(7));
            if (t.starts_with(name) && t.size() > name.size() && (t[name.size()] == '=' || t[name.size()] == '+')) found = n;
        }
        return found ? std::to_string(found) : std::string("?");
    };
    std::set<std::string> seen;
    for (auto& [k, v] : vars) {
        auto x = mine.find(k), y = all.find(k);
        if (x == mine.end() || y == all.end() || x->second == y->second || !seen.insert(k).second) continue;
        r.emplace_back(at(k) + "  " + k + "=\"" + x->second + "\"", k + "=\"" + y->second + "\"");
    }
    if (auto x = mine.find("USE"); x != mine.end()) {
        std::map<std::string, bool> said, wrote; // the last word counts in both
        auto put = [](auto& m, sv f) { m[std::string(f.substr(f[0] == '-' || f[0] == '+'))] = f[0] != '-'; };
        for (auto& f : use) put(said, f);
        for (sv f : words(x->second)) put(wrote, f);
        for (auto& [f, on] : wrote)
            if (auto s = said.find(f); s != said.end() && s->second != on) r.emplace_back(at("USE") + "  USE=\"" + (on ? "" : "-") + f + "\"", "[use] " + std::string(s->second ? "" : "-") + f);
    }
    return r;
}
int system_command(const std::vector<std::string>& a) {
    describing = false;
    std::string c = a.empty() ? "" : a[0];
    if (c == "--help" || c == "-h" || c == "help") return std::fputs(system_usage, stdout), 0;
    if (c == "etc") return etc_command({a.begin() + 1, a.end()});
    Wishes w;
    int number = 0;
    bool full = false;
    for (size_t i = 1; i < a.size(); ++i) {
        auto& x = a[i];
        bool ap = c == "apply", ro = c == "rollback";
        if (c == "init" && x == "--full") full = true;
        else if ((ap || ro) && (x == "-p" || x == "--pretend")) w.pretend = true;
        else if ((ap || ro) && (x == "-y" || x == "--yes")) w.yes = true;
        else if ((ap || ro) && x == "--no-clean") w.clean = false;
        else if (ro && (x == "--etc" || x == "--no-etc")) w.etc = x == "--etc" ? 1 : -1;
        else if (ap && (x == "-u" || x == "--update")) w.update = true;
        else if (ap && x == "--locked") w.locked = true;
        else if (ap && x == "--no-packages") w.packages = false;
        else if (ap && x == "--settings") w.settings = true;
        else if (ro && !number && !x.empty() && x.find_first_not_of("0123456789") == std::string::npos) number = std::atoi(x.c_str());
        else return std::fprintf(stderr, "alm system %s: %s is not understood\n", c.c_str(), x.c_str()), 2;
    }
    if (!w.packages && (w.locked || w.update || w.settings)) fail("--no-packages leaves the packages alone; --locked, --update and --settings are about them");
    if (w.locked && w.update) fail("--locked and --update contradict each other");
    if (c == "init") return init(full);
    if (c == "history") return history();
    if (c == "diff") {
        bool any = false;
        Undo none;
        auto d = read_or_fail(Fetch::No, none);
        choose_or_fail(d, false);
        compare(d, any);
        if (!any) std::puts("The settings and the list of wanted packages are as described.");
        std::puts(any ? "\nalm system apply -p shows the packages, too." : "alm system apply -p shows whether packages have to be built.");
        return any;
    }
    if (c == "apply") return apply(w, w.locked ? "applied from the lock" : w.update ? "applied with updates" : "applied");
    if (c == "lock") {
        Config cfg("");
        Installed inst(cfg);
        auto s = installed_state(cfg, inst);
        std::string t = lock_text(cfg, s, chosen_now());
        if (geteuid()) return std::fputs(t.c_str(), stdout), 0;
        make_dirs(dir_name(lock_file));
        write_file(lock_file, t, 0644);
        std::printf("%s: %zu packages\n", lock_file.c_str(), s.size());
        return 0;
    }
    if (c == "rollback") {
        auto all = generations();
        int now = current_generation();
        if (!number)
            for (int n : all)
                if (n < now) number = n;
        if (std::find(all.begin(), all.end(), number) == all.end()) fail("there is no such state; alm system history lists them");
        if (geteuid()) fail("only root can do this");
        std::optional<Etc::Tree> then; // read before anything is kept anew
        try {
            then = Etc().then(number);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "!!! %s\n", e.what());
        }
        // The files of that state take the place of the present ones until it is clear that it works.
        auto conf = read_file(conf_file), lock = read_file(lock_file);
        auto own = read_file(generation_file(number, "as-written.conf")); // before apply() writes it anew: this can be the present state
        put_conf(conf_file, read_file(generation_file(number, "system.conf")), generation_file(number, "system.conf"));
        put(lock_file, read_file(generation_file(number, "system.lock")));
        w.locked = true;
        std::printf("Back to state %d: %s", number, read_file(generation_file(number, "info")).value_or("\n").c_str());
        int r = 1;
        try {
            r = apply(w, "back to state " + std::to_string(number));
        } catch (...) {
            put_conf(conf_file, conf, conf_file), put(lock_file, lock);
            throw;
        }
        if (r || w.pretend) put_conf(conf_file, conf, conf_file);
        else {
            if (conf) put_conf(conf_file + ".before-rollback", conf, conf_file);
            if (own) as_written(*own);
        }
        put(lock_file, lock);
        if (r == 130 || (r && current_generation() == now)) return r; // nothing became of it
        return rest_of_etc(w, number, then), r;
    }
    return std::fputs(system_usage, stderr), 2;
}
} // namespace rp
