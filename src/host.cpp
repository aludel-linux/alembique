// What a description says about the computer besides its packages: services, users, files, boot menu, kernel options.
// alm remembers what it did in /var/lib/alembique/host, and keeps the files it replaced in /var/lib/alembique/originals.
#include "host.hpp"

#include "hash.hpp"
#include "kernels.hpp"
#include "sys.hpp"

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <unistd.h>
#include <utility>

namespace rp {
const char* const kernel_config_file = "/etc/kernel/config.d/80-alm-system.config";
namespace {
const char* const record_file = "/var/lib/alembique/host";
const char* const originals = "/var/lib/alembique/originals";

std::string sum_of(const std::string& t) { return digest(t, MD5).md5; }
struct Piece {
    std::string text;
    bool quoted = false; // all of it, or the part after "="
};
// Words; "..." holds blanks and \n \t \" \\. A # at the beginning of a word starts a comment.
std::optional<std::vector<Piece>> pieces(sv l) {
    std::vector<Piece> r;
    size_t i = 0;
    while (true) {
        while (i < l.size() && (l[i] == ' ' || l[i] == '\t' || l[i] == '\r')) ++i;
        if (i >= l.size() || l[i] == '#') return r;
        Piece p;
        bool q = false;
        for (; i < l.size() && (q || (l[i] != ' ' && l[i] != '\t' && l[i] != '\r')); ++i) {
            if (l[i] == '"') q = !q, p.quoted = true;
            else if (q && l[i] == '\\' && i + 1 < l.size()) {
                char c = l[++i];
                if (c != 'n' && c != 't' && c != '"' && c != '\\') return std::nullopt;
                p.text += c == 'n' ? '\n' : c == 't' ? '\t' : c;
            } else p.text += l[i];
        }
        if (q) return std::nullopt;
        r.push_back(std::move(p));
    }
}
std::string quoted(sv s) {
    std::string r = "\"";
    for (char c : s) r += c == '\n' ? "\\n" : c == '\t' ? "\\t" : c == '"' ? "\\\"" : c == '\\' ? "\\\\" : std::string(1, c);
    return r + "\"";
}
bool made_of(sv s, sv more) {
    return !s.empty() && s[0] != '-' && std::all_of(s.begin(), s.end(), [&](char c) { return std::isalnum(static_cast<unsigned char>(c)) || more.find(c) != sv::npos; });
}
bool number(sv s) { return !s.empty() && s.size() < 10 && s.find_first_not_of("0123456789") == sv::npos; }
bool clean_path(sv p) { return p.size() > 1 && p[0] == '/' && !p.ends_with("/") && p.find("//") == sv::npos && (std::string(p) + "/").find("/../") == std::string::npos && (std::string(p) + "/").find("/./") == std::string::npos; }
bool has(const std::vector<std::string>& v, const std::string& x) { return std::find(v.begin(), v.end(), x) != v.end(); }
template <class V, class F> void put_last(V& v, typename V::value_type x, F same) { // the last word counts
    std::erase_if(v, same);
    v.push_back(std::move(x));
}
std::string value_of(const std::string& text, sv name) { // of a variable in a file for a shell; the last one counts
    std::string r;
    each_line(text, [&](sv l) {
        l = trim(l);
        if (l.size() <= name.size() || !l.starts_with(name) || l[name.size()] != '=') return;
        l.remove_prefix(name.size() + 1);
        if (l.size() > 1 && (l[0] == '"' || l[0] == '\'')) r = l.substr(1, l.find(l[0], 1) - 1);
        else r = l.substr(0, l.find_first_of(" \t#"));
    });
    return r;
}
std::string plain_locale(sv s) { // C.UTF-8 and C.utf8 are the same
    std::string r;
    for (char c : s)
        if (c != '-') r += char(std::tolower(static_cast<unsigned char>(c)));
    return r;
}
struct Account {
    std::string uid, gid, comment, home, shell;
};
std::vector<std::string> fields(sv l) {
    std::vector<std::string> r(1);
    for (char c : l)
        if (c == ':') r.emplace_back();
        else r.back() += c;
    return r;
}
std::map<std::string, Account> accounts(const std::string& root) {
    std::map<std::string, Account> r;
    each_line(read_file(root + "/etc/passwd").value_or(""), [&](sv l) {
        if (auto f = fields(l); f.size() >= 7) r[f[0]] = {f[2], f[3], f[4], f[5], f[6]};
    });
    return r;
}
std::map<std::string, std::set<std::string>> group_members(const std::string& root) {
    std::map<std::string, std::set<std::string>> r;
    each_line(read_file(root + "/etc/group").value_or(""), [&](sv l) {
        auto f = fields(l);
        if (f.size() < 4) return;
        auto& g = r[f[0]];
        std::string who = f[3];
        std::replace(who.begin(), who.end(), ',', ' ');
        for (sv x : words(who)) g.emplace(x);
    });
    return r;
}
const std::vector<std::string> levels{"sysinit", "boot", "default", "nonetwork", "shutdown"};

struct Record { // what alm did
    std::vector<std::vector<std::string>> lines;
    explicit Record(const std::string& root) {
        each_line(read_file(root + record_file).value_or(""), [&](sv l) {
            std::vector<std::string> v;
            for (sv w : words(l)) v.emplace_back(w);
            if (v.size() > 1) lines.push_back(std::move(v));
        });
    }
    std::vector<std::vector<std::string>> of(sv kind) const {
        std::vector<std::vector<std::string>> r;
        for (auto& l : lines)
            if (l[0] == kind) r.push_back(l);
        return r;
    }
};
void look(HostPlan::File& f, const std::string& root) {
    struct stat st;
    if (lstat((root + f.path).c_str(), &st)) return;
    f.was_link = S_ISLNK(st.st_mode);
    f.old_mode = st.st_mode & 07777;
    if (f.was_link) f.was = link_target(root + f.path);
    else if (S_ISREG(st.st_mode)) {
        f.was = read_file(root + f.path);
        if (!f.was) fail("cannot read " + f.path);
    } else fail(f.path + " is no file, the description cannot replace it");
}
} // namespace

bool Host::section(sv n) { return n == "host" || n == "services" || n == "users" || n == "files" || n == "boot" || n == "kernel"; }
bool Host::secret() const {
    return std::any_of(files.begin(), files.end(), [](auto& f) { return f.secret(); });
}

std::string Host::read(const std::string& section, sv line, const std::string& dir) {
    auto all = pieces(line);
    if (!all) return "a quote is open, or a \\ is followed by something else than n, t, \" or \\";
    auto& w = *all;
    if (w.empty()) return "";
    const std::string first = w[0].text;
    if (section == "host") {
        if (first == "locale") {
            if (w.size() < 2) return "locale needs a name like pl_PL.UTF-8";
            std::vector<std::string> v;
            for (size_t i = 1; i < w.size(); ++i) {
                if (!made_of(w[i].text, "_.-@") || w[i].text.find('.') == std::string::npos) return "a locale is written as pl_PL.UTF-8";
                v.push_back(w[i].text);
            }
            return locales = v, "";
        }
        if (w.size() != 2) return "here belong lines like: name aludel";
        const std::string& v = w[1].text;
        if (first == "name") return made_of(v, "-.") && v.size() < 64 ? (name = v, "") : "not a name for a computer: " + v;
        if (first == "timezone") return made_of(v, "/_+-") ? (timezone = v, "") : "a time zone is written as Europe/Warsaw";
        if (first == "keymap") return made_of(v, "-_.") ? (keymap = v, "") : "not a keymap: " + v;
        return "[host] knows name, timezone, locale and keymap, not " + first;
    }
    if (section == "services") {
        if (first != "off" && std::find(levels.begin(), levels.end(), first) == levels.end()) return "a line begins with a runlevel (" + join(levels, ", ") + ") or with off: default sshd";
        if (w.size() < 2) return first + " needs the names of services";
        for (size_t i = 1; i < w.size(); ++i) {
            if (!made_of(w[i].text, "-_.+@")) return "not a service: " + w[i].text;
            put_last(services, {w[i].text, first}, [&](auto& x) { return x.first == w[i].text && (first == "off" || x.second == "off" || x.second == first); });
        }
        return "";
    }
    if (section == "users") {
        auto good = [](sv n) { return made_of(n, "_-") && n.size() < 33 && !std::isdigit(static_cast<unsigned char>(n[0])); };
        if (!good(first)) return "not a name for a user: " + first;
        User u;
        u.name = first;
        for (size_t i = 1; i < w.size(); ++i) {
            const std::string& t = w[i].text;
            size_t c = t.find(':');
            std::string k = t.substr(0, c), v = c == std::string::npos ? "" : t.substr(c + 1);
            if (c == std::string::npos) {
                if (!good(t)) return "not a group: " + t;
                if (!has(u.groups, t)) u.groups.push_back(t);
            } else if (k == "shell" || k == "home") {
                if (!clean_path(v)) return k + ": needs a whole path";
                (k == "shell" ? u.shell : u.home) = v;
            } else if (k == "uid") {
                if (!number(v)) return "uid: needs a number";
                u.uid = v;
            } else if (k == "comment") {
                if (v.find_first_of(":\n") != std::string::npos) return "comment: cannot hold a colon";
                u.comment = v;
            } else if (k == "password") return "a password does not belong into this file; passwd " + first + " sets it";
            else return "what is " + t + "? A user has groups, shell:, home:, uid: and comment:";
        }
        put_last(users, std::move(u), [&](auto& x) { return x.name == first; });
        return "";
    }
    if (section == "files") {
        File f;
        f.path = first;
        if (!clean_path(first) || first.find_first_of(" \t\n") != std::string::npos || !(first.starts_with("/etc/") || first.starts_with("/usr/local/"))) return "a file is one below /etc or /usr/local, with its whole path";
        for (const char* no : {"/etc/portage/", "/etc/alembique/", "/etc/runlevels/", "/etc/init.d/"})
            if (first.starts_with(no)) return std::string(no) + " is written by alm and by packages; other sections are for that";
        for (const char* no : {"/etc/passwd", "/etc/shadow", "/etc/group", "/etc/gshadow", "/etc/hostname", "/etc/localtime"})
            if (first == no) return first + " is what [users] and [host] are for";
        int from = 0;
        for (size_t i = 1; i < w.size(); ++i) {
            const std::string& t = w[i].text;
            if (w[i].quoted) f.text = t, ++from;
            else if (t.starts_with("mode:")) {
                sv m = sv(t).substr(5);
                if (m.empty() || m.size() > 4 || m.find_first_not_of("01234567") != sv::npos) return "a mode is written as mode:0644";
                f.mode = mode_t(std::strtoul(std::string(m).c_str(), nullptr, 8));
            } else if (t == "from" && i + 1 < w.size()) {
                std::string p = w[++i].text;
                if (p[0] != '/') p = dir + "/" + p;
                auto x = read_file(p);
                if (!x) return "cannot read " + p;
                f.text = *x, ++from;
            } else return "what is " + t + "? A file is written as: /etc/issue \"text\\n\", or: /etc/issue from FILE, and may have mode:0600";
        }
        if (from != 1) return "a file needs its text: /etc/issue \"text\\n\", or: /etc/issue from FILE";
        if (f.text.size() > 1 << 20 || f.text.find('\0') != std::string::npos || f.text.find('\r') != std::string::npos) return first + ": only text up to 1 MiB, with line ends as Linux has them";
        put_last(files, std::move(f), [&](auto& x) { return x.path == first; });
        return "";
    }
    if (section == "boot") {
        if (first == "args") {
            std::vector<std::string> v;
            for (size_t i = 1; i < w.size(); ++i) v.push_back(w[i].text.find(' ') == std::string::npos ? w[i].text : "\"" + w[i].text + "\"");
            return args = join(v), "";
        }
        if (first == "timeout" && w.size() == 2 && (number(w[1].text) || w[1].text == "-1")) return timeout = w[1].text, "";
        return "[boot] knows: args quiet loglevel=3, and: timeout 2";
    }
    if (section == "kernel") {
        for (auto& p : w) {
            std::string t = p.text, v = "y";
            if (t[0] == '-') v = "n", t.erase(0, 1);
            else if (t[0] == '+') t.erase(0, 1);
            else if (size_t e = t.find('='); e != std::string::npos) {
                v = p.quoted ? quoted(sv(t).substr(e + 1)) : t.substr(e + 1), t.resize(e);
                if (!p.quoted && v != "y" && v != "m" && v != "n" && (v.empty() || v.find_first_not_of("0123456789abcdefABCDEFx-") != std::string::npos)) return "a text needs quotes: " + t + "=\"" + v + "\"";
            } else return "an option is written +NAME, -NAME, NAME=m or NAME=\"text\"";
            if (t.starts_with("CONFIG_")) t.erase(0, 7);
            if (!made_of(t, "_")) return "not an option of the kernel: " + p.text;
            put_last(kernel, {t, v}, [&](auto& x) { return x.first == t; });
        }
        return "";
    }
    return "no such section";
}

std::string Host::text() const {
    std::string s;
    auto begin = [&](const char* n) { return given.contains(n) ? (s += std::string("\n[") + n + "]\n", true) : false; };
    if (begin("host")) {
        if (!name.empty()) s += "name " + name + "\n";
        if (!timezone.empty()) s += "timezone " + timezone + "\n";
        if (!locales.empty()) s += "locale " + join(locales) + "\n";
        if (!keymap.empty()) s += "keymap " + keymap + "\n";
    }
    if (begin("services")) {
        auto order = levels;
        order.push_back("off");
        for (auto& l : order) {
            std::vector<std::string> v;
            for (auto& [n, at] : services)
                if (at == l) v.push_back(n);
            if (!v.empty()) s += l + " " + join(v) + "\n";
        }
    }
    if (begin("users"))
        for (auto& u : users) {
            s += u.name + (u.groups.empty() ? "" : " " + join(u.groups));
            if (!u.shell.empty()) s += " shell:" + u.shell;
            if (!u.home.empty()) s += " home:" + u.home;
            if (!u.uid.empty()) s += " uid:" + u.uid;
            if (!u.comment.empty()) s += " comment:" + quoted(u.comment);
            s += "\n";
        }
    if (begin("files"))
        for (auto& f : files) {
            char m[8];
            std::snprintf(m, sizeof m, "%04o", unsigned(f.mode));
            s += f.path + (f.mode == 0644 ? "" : std::string(" mode:") + m) + " " + quoted(f.text) + "\n";
        }
    if (begin("boot")) {
        if (args) s += "args" + (args->empty() ? "" : " " + *args) + "\n";
        if (!timeout.empty()) s += "timeout " + timeout + "\n";
    }
    if (begin("kernel"))
        for (auto& [n, v] : kernel) s += (v == "y" ? "+" + n : v == "n" ? "-" + n : n + "=" + v) + "\n";
    return s;
}

bool HostPlan::any() const {
    return !commands.empty() || std::any_of(files.begin(), files.end(), [](auto& f) { return f.differs(); });
}

HostPlan plan_host(const Host& h, const std::string& root) {
    HostPlan p;
    Record rec(root);
    std::map<std::string, std::string> held; // our files: md5 of what we wrote; "had" in front: there was one before
    std::set<std::string> had;
    for (auto& l : rec.of("file"))
        if (l.size() > 3) {
            held[l[1]] = l[3];
            if (l[2] == "had") had.insert(l[1]);
        }
    auto want = [&](const std::string& path, const std::string& text, mode_t mode, bool link = false) -> HostPlan::File& {
        HostPlan::File f;
        f.path = path;
        look(f, root);
        f.will = text, f.link = link, f.mode = mode;
        p.files.push_back(std::move(f));
        return p.files.back();
    };
    // A variable in a file that has other things in it, too; its mode stays.
    auto variable = [&](const std::string& path, const char* name, const std::string& value) {
        auto t = read_file(root + path);
        if (t && value_of(*t, name) == value) return false;
        struct stat st;
        mode_t mode = !stat((root + path).c_str(), &st) ? st.st_mode & 07777 : 0644;
        for (auto& f : p.files)
            if (f.path == path) return f.will = kernel::set_variable(*f.will, name, value), true;
        want(path, kernel::set_variable(t.value_or(""), name, value), mode);
        return true;
    };

    if (h.given.contains("host")) {
        if (!h.name.empty()) {
            if (trim(read_file(root + "/etc/hostname").value_or("")) != h.name) want("/etc/hostname", h.name + "\n", 0644);
            variable("/etc/conf.d/hostname", "hostname", h.name);
        }
        if (!h.timezone.empty()) {
            std::string zone = "/usr/share/zoneinfo/" + h.timezone;
            if (!exists(root + zone) || is_dir(root + zone)) p.missing.push_back("time zone " + h.timezone);
            else {
                std::string now = link_target(root + "/etc/localtime");
                if (!now.ends_with("zoneinfo/" + h.timezone)) want("/etc/localtime", ".." + zone, 0777, true);
                if (exists(root + "/etc/timezone") && trim(read_file(root + "/etc/timezone").value_or("")) != h.timezone) want("/etc/timezone", h.timezone + "\n", 0644);
            }
        }
        if (!h.locales.empty()) {
            std::string gen = read_file(root + "/etc/locale.gen").value_or(""), add;
            std::set<std::string> there;
            each_line(gen, [&](sv l) {
                if (auto w = words(l); !w.empty() && w[0][0] != '#') there.insert(plain_locale(w[0]));
            });
            for (auto& l : h.locales)
                if (there.insert(plain_locale(l)).second) {
                    std::string set = l.substr(l.find('.') + 1);
                    if (plain_locale(set) == "utf8") set = "UTF-8";
                    add += l.substr(0, l.find('.') + 1) + set + " " + set.substr(0, set.find('@')) + "\n";
                }
            if (!add.empty()) want("/etc/locale.gen", gen + (gen.empty() || gen.back() == '\n' ? "" : "\n") + add, 0644), p.locales = true;
            if (plain_locale(value_of(read_file(root + "/etc/env.d/02locale").value_or(""), "LANG")) != plain_locale(h.locales[0])) variable("/etc/env.d/02locale", "LANG", h.locales[0]), p.locales = true;
        }
        if (!h.keymap.empty()) variable("/etc/conf.d/keymaps", "keymap", h.keymap);
    }

    std::string record;
    if (h.given.contains("services")) {
        // A service may be in several runlevels, like elogind in boot and default. One that is named is in those and no others.
        std::map<std::string, std::set<std::string>> now;
        for (auto& [n, level] : h.services) now[n].insert(level);
        auto link = [&](const std::string& level, const std::string& n, bool on) {
            std::string at = "/etc/runlevels/" + level + "/" + n;
            HostPlan::File f;
            f.path = at;
            look(f, root);
            f.link = true;
            if (on) f.will = "/etc/init.d/" + n, f.mode = 0777;
            // Another way to write the same link is fine.
            if (on && f.was_link && base_name(*f.was) == n && dir_name(*f.was).ends_with("init.d")) return;
            if (on || f.was) p.files.push_back(std::move(f));
        };
        for (auto& [n, level] : h.services) {
            if (level == "off") {
                std::vector<std::string> from;
                for (auto& l : rec.of("off"))
                    if (l[1] == n) from.assign(l.begin() + 2, l.end());
                for (auto& l : levels)
                    if (exists(root + "/etc/runlevels/" + l + "/" + n)) {
                        link(l, n, false);
                        if (!has(from, l)) from.push_back(l);
                    }
                record += "off " + n + (from.empty() ? "" : " " + join(from)) + "\n";
                continue;
            }
            if (!exists(root + "/etc/init.d/" + n)) {
                if (!has(p.missing, "service " + n)) p.missing.push_back("service " + n);
                continue;
            }
            for (auto& l : levels)
                if (!now[n].contains(l) && now[n].size() && level == *now[n].begin() && exists(root + "/etc/runlevels/" + l + "/" + n)) link(l, n, false);
            link(level, n, true);
            record += "service " + n + " " + level + "\n";
        }
        for (auto& l : rec.of("service")) // not wanted any more
            if (l.size() > 2 && !now.contains(l[1])) link(l[2], l[1], false);
        for (auto& l : rec.of("off")) // no longer switched off
            if (!now.contains(l[1]) && exists(root + "/etc/init.d/" + l[1]))
                for (size_t i = 2; i < l.size(); ++i) link(l[i], l[1], true);
    } else
        for (const char* k : {"service", "off"})
            for (auto& l : rec.of(k)) record += join(l) + "\n";

    if (h.given.contains("users")) {
        auto who = accounts(root);
        auto groups = group_members(root);
        std::set<std::string> known;
        for (auto& u : h.users) {
            known.insert(u.name);
            std::vector<std::string> in, add;
            for (auto& g : u.groups) {
                if (!groups.contains(g)) {
                    p.missing.push_back("group " + g + " (for " + u.name + ")");
                    continue;
                }
                in.push_back(g);
                record += "group " + u.name + " " + g + "\n";
            }
            std::string shell = u.shell;
            if (!shell.empty() && access((root + shell).c_str(), X_OK)) p.missing.push_back("shell " + shell + " (for " + u.name + ")"), shell.clear();
            auto it = who.find(u.name);
            if (it == who.end()) {
                std::vector<std::string> c{"useradd", "-m", "-s", shell.empty() ? "/bin/bash" : shell};
                if (!in.empty()) c.insert(c.end(), {"-G", join(in, ",")});
                if (!u.uid.empty()) c.insert(c.end(), {"-u", u.uid});
                if (!u.home.empty()) c.insert(c.end(), {"-d", u.home});
                if (!u.comment.empty()) c.insert(c.end(), {"-c", u.comment});
                c.push_back(u.name);
                p.commands.push_back(std::move(c));
                p.notes.push_back(u.name + " cannot log in before it has a password: passwd " + u.name);
                continue;
            }
            for (auto& g : in)
                if (!groups[g].contains(u.name)) add.push_back(g);
            std::vector<std::string> c{"usermod"};
            if (!add.empty()) c.insert(c.end(), {"-a", "-G", join(add, ",")});
            if (!shell.empty() && shell != it->second.shell) c.insert(c.end(), {"-s", shell});
            if (!u.comment.empty() && u.comment != it->second.comment) c.insert(c.end(), {"-c", u.comment});
            if (c.size() > 1) c.push_back(u.name), p.commands.push_back(std::move(c));
            if (!u.uid.empty() && u.uid != it->second.uid) p.notes.push_back(u.name + " has the number " + it->second.uid + ", not " + u.uid + "; alm does not change that, because of the files that belong to it");
            if (!u.home.empty() && u.home != it->second.home) p.notes.push_back(u.name + " lives in " + it->second.home + ", not in " + u.home + "; alm does not move it");
        }
        for (auto& l : rec.of("group")) {
            if (l.size() < 3) continue;
            auto u = std::find_if(h.users.begin(), h.users.end(), [&](auto& x) { return x.name == l[1]; });
            if (u != h.users.end() && has(u->groups, l[2])) continue;
            if (who.contains(l[1]) && groups.contains(l[2]) && groups[l[2]].contains(l[1])) p.commands.push_back({"gpasswd", "-d", l[1], l[2]});
        }
        for (auto& l : rec.of("user"))
            if (!known.contains(l[1]) && who.contains(l[1])) p.notes.push_back(l[1] + " is not in the description any more. It stays, with its files; userdel " + l[1] + " removes it");
        for (auto& n : known) record += "user " + n + "\n";
    } else
        for (const char* k : {"user", "group"})
            for (auto& l : rec.of(k)) record += join(l) + "\n";

    std::set<std::string> mine;
    for (auto& f : h.files) {
        mine.insert(f.path);
        auto& x = want(f.path, f.text, f.mode);
        x.secret = f.secret() || !(x.old_mode & 04);
        x.keep = x.was && !held.contains(f.path);
        record += "file " + f.path + (x.keep || had.contains(f.path) ? " had " : " new ") + sum_of(f.text) + "\n";
    }
    for (auto& [path, sum] : held) {
        if (mine.contains(path)) continue;
        HostPlan::File f;
        f.path = path;
        look(f, root);
        if (!f.was || f.was_link || sum_of(*f.was) != sum) { // somebody has made it their own
            if (f.was) p.notes.push_back(path + " is not in the description any more, but was changed since; it stays as it is");
            continue;
        }
        f.back = true, f.secret = !(f.old_mode & 04);
        if (had.contains(path)) {
            HostPlan::File o;
            o.path = originals + path;
            look(o, root);
            if (!o.was) {
                p.notes.push_back(path + " is not in the description any more, but what was there before is gone; it stays as it is");
                continue;
            }
            f.will = o.was, f.link = o.was_link, f.mode = o.old_mode, f.secret = f.secret || !(o.old_mode & 04);
        }
        p.files.push_back(std::move(f));
    }

    if (h.given.contains("boot") && (h.args || !h.timeout.empty())) {
        if (!exists(root + "/etc/default/grub")) { // DYBBUK and the like read the arguments from here
            if (h.args && trim(read_file(root + "/etc/kernel/cmdline").value_or("")) != *h.args) want("/etc/kernel/cmdline", *h.args + "\n", 0644), p.menu = true;
            if (!h.timeout.empty()) p.missing.push_back("GRUB, for the timeout in [boot]");
        } else {
            if (h.args) p.menu |= variable("/etc/default/grub", "GRUB_CMDLINE_LINUX_DEFAULT", *h.args);
            if (!h.timeout.empty()) p.menu |= variable("/etc/default/grub", "GRUB_TIMEOUT", h.timeout);
        }
    }

    {
        HostPlan::File f;
        f.path = kernel_config_file;
        look(f, root);
        if (!h.kernel.empty()) {
            std::string t = "# Written by alm system from [kernel].\n";
            for (auto& [n, v] : h.kernel) t += v == "n" ? "# CONFIG_" + n + " is not set\n" : "CONFIG_" + n + "=" + v + "\n";
            f.will = t;
        }
        if (f.differs()) p.kernel = true, p.files.push_back(std::move(f));
    }
    p.record = record;
    return p;
}

void show_host(const HostPlan& p, bool installing) {
    auto title = [first = true](const char* t) mutable { if (std::exchange(first, false)) std::printf("\n%s\n", t); };
    for (auto& c : p.commands) title("Computer"), std::printf("  %s\n", join(c).c_str());
    for (auto& f : p.files) {
        if (!f.differs()) continue;
        title("Computer");
        if (f.path.starts_with("/etc/runlevels/")) {
            std::printf("  %s service %s in %s\n", f.will ? "+" : "-", base_name(f.path).c_str(), base_name(dir_name(f.path)).c_str());
            continue;
        }
        std::printf("  %s %s%s%s\n", !f.will ? "-" : f.was ? "~" : "+", f.path.c_str(), f.link && f.will ? (" -> " + *f.will).c_str() : "", f.back && f.will ? "  (as it was before)" : "");
        if (f.secret) std::puts("      (not everybody may read it, so it is not shown)");
        if (f.secret || f.link || f.was_link) continue;
        std::vector<std::string> a, b;
        each_line(f.was.value_or(""), [&](sv l) { a.emplace_back(l); });
        each_line(f.will.value_or(""), [&](sv l) { b.emplace_back(l); });
        size_t top = 0, end = 0;
        while (top < a.size() && top < b.size() && a[top] == b[top]) ++top;
        while (end + top < a.size() && end + top < b.size() && a[a.size() - 1 - end] == b[b.size() - 1 - end]) ++end;
        size_t shown = 0, all = a.size() + b.size() - 2 * (top + end);
        for (size_t i = top; i + end < a.size() && shown < 12; ++i, ++shown) std::printf("      - %s\n", a[i].c_str());
        for (size_t i = top; i + end < b.size() && shown < 24; ++i, ++shown) std::printf("      + %s\n", b[i].c_str());
        if (all > shown) std::printf("      ... %zu more lines\n", all - shown);
        if (f.was && f.will && f.old_mode != f.mode) std::printf("      mode %04o, before %04o\n", unsigned(f.mode), unsigned(f.old_mode));
    }
    for (auto& n : p.notes) std::printf(" * %s\n", n.c_str());
    for (auto& m : p.missing) std::printf(" * %s: %s\n", m.c_str(), installing ? "not here yet, it has to come with a package" : "there is none here");
}

void carry_out(const HostPlan& p, const std::string& root) {
    if (root.empty())
        for (auto& c : p.commands)
            if (int r = run(c)) fail(join(c) + " failed with " + std::to_string(r));
    auto put = [&](const std::string& path, const std::optional<std::string>& text, bool link, mode_t mode) {
        std::string at = root + path;
        struct stat st;
        bool there = !lstat(at.c_str(), &st);
        if (!text) {
            if (there && unlink(at.c_str())) fail_errno("cannot remove " + at);
            return;
        }
        make_dirs(dir_name(at));
        if (!link) { // write_file keeps the owner; of a link it must not take that of the target
            if (there && S_ISLNK(st.st_mode) && unlink(at.c_str())) fail_errno("cannot replace " + at);
            return write_file(at, *text, mode);
        }
        std::string fresh = at + ".alm-new";
        unlink(fresh.c_str());
        if (symlink(text->c_str(), fresh.c_str()) || rename(fresh.c_str(), at.c_str())) fail_errno("cannot make the link " + at);
    };
    std::vector<const HostPlan::File*> done;
    auto old_record = read_file(root + record_file);
    try {
        for (auto& f : p.files) {
            if (f.keep) {
                struct stat st;
                std::string from = root + f.path, to = root + originals + f.path;
                if (lstat(from.c_str(), &st)) fail_errno(from);
                make_dirs(root + originals, 0700);
                make_dirs(dir_name(to));
                unlink(to.c_str());
                if (f.was_link) {
                    if (symlink(f.was->c_str(), to.c_str())) fail_errno(to);
                } else clone_file(from, to, st);
            }
            if (!f.differs()) continue;
            done.push_back(&f);
            put(f.path, f.will, f.link, f.mode);
        }
        make_dirs(dir_name(root + record_file));
        write_file(root + record_file, p.record, 0644);
        if (root.empty() && p.locales) {
            if (in_path("locale-gen")) {
                if (run({"locale-gen"})) fail("locale-gen failed");
            } else std::puts(" * there is no locale-gen; the locales were not made");
        }
        if (root.empty() && p.menu) {
            Config cfg("");
            if (std::string s = kernel::update_menu(cfg); !s.empty()) std::printf(">>> %s\n", s.c_str());
        }
    } catch (...) {
        for (auto it = done.rbegin(); it != done.rend(); ++it) try {
                put((*it)->path, (*it)->was, (*it)->was_link, (*it)->old_mode);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "%s\n", e.what());
            }
        if (old_record) write_file(root + record_file, *old_record, 0644);
        else unlink((root + record_file).c_str());
        throw;
    }
}

Host host_now(const std::string& root) {
    Host h;
    h.given = {"host", "services", "users"};
    h.name = trim(read_file(root + "/etc/hostname").value_or(""));
    if (!made_of(h.name, "-.")) h.name = value_of(read_file(root + "/etc/conf.d/hostname").value_or(""), "hostname");
    if (!made_of(h.name, "-.")) h.name.clear();
    std::string zone = link_target(root + "/etc/localtime");
    if (size_t at = zone.find("zoneinfo/"); at != std::string::npos) h.timezone = zone.substr(at + 9);
    if (std::string l = value_of(read_file(root + "/etc/env.d/02locale").value_or(""), "LANG"); made_of(l, "_.-@") && l.find('.') != std::string::npos) h.locales.push_back(l);
    each_line(read_file(root + "/etc/locale.gen").value_or(""), [&](sv l) {
        auto w = words(l);
        if (w.empty() || w[0][0] == '#' || w[0].find('.') == sv::npos || !made_of(w[0], "_.-@")) return;
        if (std::none_of(h.locales.begin(), h.locales.end(), [&](auto& x) { return plain_locale(x) == plain_locale(w[0]); })) h.locales.emplace_back(w[0]);
    });
    h.keymap = value_of(read_file(root + "/etc/conf.d/keymaps").value_or(""), "keymap");
    // What OpenRC brings itself goes without saying; when it is off, that is worth a word.
    for (auto& l : levels) {
        std::set<std::string> usual;
        for (auto& n : list_dir(root + "/usr/share/openrc/runlevels/" + l)) usual.insert(n);
        for (auto& n : list_dir(root + "/etc/runlevels/" + l))
            if (!usual.contains(n) && !is_dir(root + "/etc/runlevels/" + l + "/" + n) && made_of(n, "-_.+@")) h.services.emplace_back(n, l);
        for (auto& n : usual)
            if (exists(root + "/etc/init.d/" + n) && std::none_of(levels.begin(), levels.end(), [&](auto& x) { return exists(root + "/etc/runlevels/" + x + "/" + n); })) h.services.emplace_back(n, "off");
    }
    auto groups = group_members(root);
    for (auto& [n, a] : accounts(root)) {
        long id = std::atol(a.uid.c_str());
        if (id < 1000 || id >= 60000 || !made_of(n, "_-")) continue;
        Host::User u;
        u.name = n, u.shell = clean_path(a.shell) ? a.shell : "", u.uid = a.uid, u.comment = a.comment;
        if (a.home != "/home/" + n && clean_path(a.home)) u.home = a.home;
        for (auto& [g, who] : groups)
            if (who.contains(n)) u.groups.push_back(g);
        h.users.push_back(std::move(u));
    }
    return h;
}
} // namespace rp
