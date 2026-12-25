// What changed in a recipe since it was last built here.
#include "extras.hpp"

#include "hash.hpp"

#include <algorithm>
#include <cmath>
#include <unistd.h>

namespace rp {
bool colours(int fd) { return isatty(fd) && !getenv("NO_COLOR"); }
std::string human(uint64_t n) {
    static const char* const units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double v = double(n);
    int u = 0;
    while (v >= 1000 && u < 4) v /= 1024, ++u;
    char b[32];
    std::snprintf(b, sizeof b, v < 10 && u ? "%.1f %s" : "%.0f %s", v, units[u]);
    return b;
}
std::string duration(double s) {
    char b[48];
    long n = std::lround(s);
    if (n < 60) std::snprintf(b, sizeof b, "%ld s", n);
    else if (n < 600) std::snprintf(b, sizeof b, "%ld min %02ld s", n / 60, n % 60);
    else if (n < 3600) std::snprintf(b, sizeof b, "%ld min", (n + 30) / 60);
    else std::snprintf(b, sizeof b, "%ld h %02ld min", n / 3600, n % 3600 / 60);
    return b;
}

// ---- collecting ---------------------------------------------------------------------------
Texts recipe_of(const std::string& ebuild) {
    Texts r;
    if (auto t = read_file(ebuild)) r["recipe"] = *t;
    std::string dir = dir_name(ebuild);
    if (base_name(dir_name(dir)) == "pkg") return r; // the record of an installed package holds the ebuild only
    for (const char* sub : {"/files", ""})
        for (auto& n : list_dir(dir + sub)) {
            if (!*sub && !n.ends_with(".exlib") && !n.ends_with(".install") && n != "PKGBUILD") continue;
            std::string f = dir + sub + "/" + n;
            struct stat st;
            if (is_dir(f) || stat(f.c_str(), &st)) continue;
            auto t = st.st_size > 256 * 1024 ? std::nullopt : read_file(f);
            bool text = t && t->find('\0') == std::string::npos;
            r[std::string(*sub ? "files/" : "") + n] = text ? *t : "(" + std::to_string(st.st_size) + " bytes, md5 " + md5_file(f) + ")\n";
        }
    return r;
}
std::string recipe_dir(const Config& c, const Pkg& p) {
    return c.root + "/var/lib/alembique/recipes/" + std::string(p.cp) + ":" + std::string(p.slot);
}
void keep_recipe(const Config& c, const Pkg& p, const std::string& ebuild) {
    auto now = recipe_of(ebuild);
    if (!now.contains("recipe")) return;
    std::string dir = recipe_dir(c, p);
    remove_tree(dir);
    make_dirs(dir);
    write_file(dir + "/version", p.ver + "\n");
    for (auto& [n, t] : now) {
        if (n.starts_with("files/")) make_dirs(dir + "/files");
        write_file(dir + "/" + n, t);
    }
}

// ---- comparing ----------------------------------------------------------------------------
namespace {
std::vector<sv> split_lines(sv s) {
    std::vector<sv> r;
    each_line(s, [&](sv l) { r.push_back(l); });
    if (!r.empty() && r.back().empty()) r.pop_back();
    return r;
}
struct Step {
    char kind; // ' ', '-', '+'
    sv line;
    size_t a, b;
};
std::vector<Step> steps(const std::vector<sv>& a, const std::vector<sv>& b) {
    size_t p = 0, ea = a.size(), eb = b.size();
    while (p < ea && p < eb && a[p] == b[p]) ++p;
    while (ea > p && eb > p && a[ea - 1] == b[eb - 1]) --ea, --eb;
    size_t n = ea - p, m = eb - p;
    std::vector<Step> r;
    for (size_t i = 0; i < p; ++i) r.push_back({' ', a[i], i, i});
    if (n * m > 25'000'000) { // too big to look for what stayed
        for (size_t i = 0; i < n; ++i) r.push_back({'-', a[p + i], p + i, p});
        for (size_t j = 0; j < m; ++j) r.push_back({'+', b[p + j], p + n, p + j});
    } else {
        std::vector<uint32_t> len((n + 1) * (m + 1));
        auto at = [&](size_t i, size_t j) -> uint32_t& { return len[i * (m + 1) + j]; };
        for (size_t i = n; i-- > 0;)
            for (size_t j = m; j-- > 0;) at(i, j) = a[p + i] == b[p + j] ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
        size_t i = 0, j = 0;
        while (i < n || j < m) {
            if (i < n && j < m && a[p + i] == b[p + j]) r.push_back({' ', a[p + i], p + i, p + j}), ++i, ++j;
            else if (i < n && (j == m || at(i + 1, j) >= at(i, j + 1))) r.push_back({'-', a[p + i], p + i, p + j}), ++i;
            else r.push_back({'+', b[p + j], p + i, p + j}), ++j;
        }
    }
    for (size_t i = ea; i < a.size(); ++i) r.push_back({' ', a[i], i, i - ea + eb});
    return r;
}
std::set<std::string> hosts(sv text) {
    std::set<std::string> r;
    for (size_t i = 0; (i = text.find("://", i)) != sv::npos;) {
        i += 3;
        size_t e = i;
        while (e < text.size() && (std::isalnum(static_cast<unsigned char>(text[e])) || text[e] == '.' || text[e] == '-' || text[e] == '@')) ++e;
        std::string h(text.substr(i, e - i));
        if (size_t at = h.find('@'); at != std::string::npos) h.erase(0, at + 1);
        while (h.ends_with(".")) h.pop_back();
        if (h.find('.') != std::string::npos) r.insert(h);
    }
    return r;
}
// The body of a shell function, comments left out.
std::string body(sv text, const std::string& name) {
    size_t p = 0;
    for (;;) {
        p = text.find(name + "()", p);
        if (p == sv::npos) return {};
        if (p == 0 || text[p - 1] == '\n') break;
        ++p;
    }
    size_t e = text.find("\n}", p);
    std::string r;
    each_line(text.substr(p, e == sv::npos ? e : e - p), [&](sv l) {
        l = trim(l);
        if (!l.empty() && l[0] != '#') r += std::string(l) + "\n";
    });
    return r;
}
} // namespace

std::string line_diff(sv old_text, sv new_text, int context) {
    auto v = steps(split_lines(old_text), split_lines(new_text));
    std::string r;
    size_t c = size_t(context);
    for (size_t i = 0; i < v.size();) {
        if (v[i].kind == ' ') {
            ++i;
            continue;
        }
        size_t b = i > c ? i - c : 0, last = i;
        for (size_t k = i; k < v.size() && k <= last + 2 * c + 1; ++k)
            if (v[k].kind != ' ') last = k;
        size_t e = std::min(v.size(), last + c + 1), na = 0, nb = 0;
        for (size_t k = b; k < e; ++k) na += v[k].kind != '+', nb += v[k].kind != '-';
        r += "@@ -" + std::to_string(v[b].a + (na > 0)) + "," + std::to_string(na) + " +" + std::to_string(v[b].b + (nb > 0)) + "," + std::to_string(nb) + " @@\n";
        for (size_t k = b; k < e; ++k) r += v[k].kind + std::string(v[k].line) + "\n";
        i = e;
    }
    return r;
}

std::vector<std::string> suspicious(const Texts& before, const Texts& now) {
    std::vector<std::string> r;
    auto say = [&](const std::string& s) {
        if (std::find(r.begin(), r.end(), s) == r.end()) r.push_back(s);
    };
    std::set<std::string> known;
    for (auto& [n, t] : before) known.merge(hosts(t));
    static const char* const scripts[] = {"pkg_setup", "pkg_preinst", "pkg_postinst", "pkg_prerm", "pkg_postrm", "pkg_config",
                                          "pre_install", "post_install", "pre_upgrade", "post_upgrade", "pre_remove", "post_remove"};
    // Names of programs that fetch or run something from elsewhere, where a recipe has no business doing so.
    static const char* const words_[] = {"curl", "wget", "base64", "eval", "nc", "ncat", "socat", "ssh", "sudo", "su", "chattr", "crontab", "xxd", "openssl",
                                         "npm", "npx", "bun", "pip", "bash", "sh"};
    for (auto& [n, t] : now) {
        std::string where = n == "recipe" ? "" : " (" + n + ")";
        for (auto& h : hosts(t))
            if (!known.contains(h)) say("a new address: " + h + where);
        auto it = before.find(n);
        std::string old = it == before.end() ? "" : it->second;
        if (it == before.end() && n.ends_with(".install")) say("a new install script" + where);
        for (auto* s : scripts) {
            std::string x = body(old, s), y = body(t, s);
            if (x != y) say(std::string(s) + (x.empty() ? " is new" : y.empty() ? " is gone" : " changed") + where + "; it runs as root");
        }
        for (auto& s : steps(split_lines(old), split_lines(t))) {
            sv l = trim(s.line);
            if (s.kind != '+' || l.empty() || l[0] == '#') continue;
            if (n.starts_with("files/") && (n.ends_with(".patch") || n.ends_with(".diff"))) break;
            for (size_t i = 0; i < l.size();) {
                size_t e = i;
                while (e < l.size() && (std::isalnum(static_cast<unsigned char>(l[e])) || l[e] == '_' || l[e] == '-' || l[e] == '.')) ++e;
                sv w = l.substr(i, e - i);
                bool start = i == 0 || sv(" \t;|&(`").find(l[i - 1]) != sv::npos;
                // As a command: at the start of one, not as an argument or the name of a package.
                size_t b = l.find_last_not_of(" \t", i ? i - 1 : 0);
                bool command = i == 0 || (start && (b == sv::npos || sv(";|&(`{!").find(l[b]) != sv::npos));
                if (start && !command) { // or after a word that a command follows
                    size_t w0 = l.find_last_of(" \t;|&(`{", b);
                    sv before_ = l.substr(w0 == sv::npos ? 0 : w0 + 1, b - (w0 == sv::npos ? 0 : w0 + 1) + 1);
                    for (sv x : {"then", "do", "else", "if", "elif", "while", "until", "exec", "nohup", "env", "command", "xargs"}) command = command || before_ == x;
                }
                if (!w.empty() && command)
                    for (auto* x : words_)
                        if (w == x && (e == l.size() || l[e] == ' ' || l[e] == '\t')) say("runs " + std::string(w) + where + ": " + std::string(l.substr(0, 100)));
                i = std::max(e, i + 1);
            }
        }
    }
    return r;
}

std::string recipe_changes(const Config& c, const Pkg& now, const Pkg* old, bool colour) {
    if (!old || old->dir.empty() || !now.binary.empty()) return {};
    Texts next = recipe_of(c.ebuild_path(now)), before;
    if (!next.contains("recipe")) return {};
    std::string kept = recipe_dir(c, *old);
    bool whole = trim(read_file(kept + "/version").value_or("")) == old->ver && exists(kept + "/recipe");
    if (whole) {
        before["recipe"] = read_file(kept + "/recipe").value_or("");
        for (const char* sub : {"/files", ""})
            for (auto& n : list_dir(kept + sub))
                if (!is_dir(kept + sub + "/" + n) && n != "version" && n != "recipe") before[(*sub ? "files/" : "") + n] = read_file(kept + sub + "/" + n).value_or("");
    } else {
        auto t = read_file(old->dir + "/" + old->pf() + ".ebuild");
        if (!t) return {};
        before["recipe"] = *t;
        std::erase_if(next, [](auto& x) { return x.first != "recipe"; }); // nothing is known about the rest
    }
    if (before == next) return {};
    const char *red = colour ? "\033[31m" : "", *green = colour ? "\033[32m" : "", *dim = colour ? "\033[36m" : "", *bold = colour ? "\033[1m" : "",
               *yellow = colour ? "\033[1;33m" : "", *off = colour ? "\033[0m" : "";
    std::string r = std::string(bold) + now.cpv() + "::" + std::string(c.repo_name(now)) + off + ", the recipe since " + old->ver + ":\n";
    for (auto& s : suspicious(before, next)) r += std::string(yellow) + "  ! " + s + off + "\n";
    std::set<std::string> names;
    for (auto* t : {&before, &next})
        for (auto& [n, x] : *t) names.insert(n);
    for (auto& n : names) {
        bool was = before.contains(n), is = next.contains(n);
        std::string d = line_diff(was ? before[n] : "", is ? next[n] : "");
        if (d.empty()) continue;
        r += std::string(bold) + "  " + n + (was ? is ? "" : " (gone)" : " (new)") + off + "\n";
        if (!was && n.starts_with("files/") && split_lines(next[n]).size() > 60) {
            r += "    " + std::to_string(split_lines(next[n]).size()) + " lines\n";
            continue;
        }
        each_line(d, [&](sv l) {
            if (l.empty()) return;
            r += "    " + std::string(l[0] == '-' ? red : l[0] == '+' ? green : l[0] == '@' ? dim : "") + std::string(l) + (l[0] == ' ' ? "" : off) + "\n";
        });
    }
    return r;
}
} // namespace rp
