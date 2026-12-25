// "alm aur": writes an ebuild from a recipe of the Arch User Repository. The recipe is only read, never run:
// what it says about itself comes from .SRCINFO, and its functions are carried over as text.
#include "aur.hpp"

#include "commands.hpp"
#include "fetch.hpp"
#include "json.hpp"
#include "repo.hpp"
#include "resolver.hpp"
#include "shell.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <unistd.h>

namespace rp {
const char* aur_name_table();
namespace {
const char* const aur_usage = R"(alm aur NAME|DIRECTORY     an ebuild from a recipe of the AUR; installs nothing
  -f, --force        even if the package is in a repository, and over an ebuild that is there
  -c, --category C   where to put it (else it is guessed)
      --repo NAME    the overlay to write to; without it "local", which is made when there is none
  -o, --output DIR   a package directory below DIR instead of an overlay
      --no-fetch     do not download the sources, write no Manifest
Lines that a human has to look at are marked "# REVIEW" in the ebuild.
)";
using Strings = std::vector<std::string>;
bool has(const Strings& v, sv x) { return std::find(v.begin(), v.end(), x) != v.end(); }
void add(Strings& v, const std::string& x) {
    if (!x.empty() && !has(v, x)) v.push_back(x);
}
std::string replace_all(std::string s, sv a, sv b) {
    for (size_t i = 0; !a.empty() && (i = s.find(a, i)) != std::string::npos; i += b.size()) s.replace(i, a.size(), b);
    return s;
}
bool contains(sv s, sv x) { return s.find(x) != sv::npos; }
bool name_char(char c) { return std::isalnum((unsigned char)c) || c == '_'; }
std::string low(sv s) {
    std::string r(s);
    for (char& c : r) c = char(std::tolower((unsigned char)c));
    return r;
}

// ---- .SRCINFO -------------------------------------------------------------------------
struct Recipe {
    using Values = std::vector<std::pair<std::string, std::string>>;
    std::string base;
    Values common;
    std::vector<std::pair<std::string, Values>> parts; // one for each pkgname
    Strings get(const std::string& key, const std::string& part = {}) const {
        for (auto& [n, v] : parts)
            if (n == part) {
                bool any = false;
                Strings r;
                for (auto& [k, x] : v)
                    if (k == key) any = true, x.empty() ? void() : r.push_back(x);
                if (any) return r;
            }
        Strings r;
        for (auto& [k, x] : common)
            if (k == key && !x.empty()) r.push_back(x);
        return r;
    }
    std::string one(const std::string& key, const std::string& part = {}) const {
        auto v = get(key, part);
        return v.empty() ? "" : v[0];
    }
};
Recipe read_srcinfo(const std::string& text) {
    Recipe r;
    Recipe::Values* to = &r.common;
    each_line(text, [&](sv l) {
        l = trim(l);
        size_t e = l.find('=');
        if (l.empty() || l[0] == '#' || e == sv::npos) return;
        std::string k(trim(l.substr(0, e))), v(trim(l.substr(e + 1)));
        if (k == "pkgbase") r.base = v;
        else if (k == "pkgname") r.parts.push_back({v, {}}), to = &r.parts.back().second;
        else to->push_back({k, v});
    });
    return r;
}

// ---- function bodies --------------------------------------------------------------------
// Splits at a level of the script: `cut` sees every place that is not inside quotes or brackets.
template <class F> void at_level(sv t, F&& cut) {
    ShellScan s(t);
    while (!s.done()) {
        if (size_t n = cut(s); n) {
            s.i += n, s.start = true;
            continue;
        }
        s.step();
    }
}
sv first_word(sv t) {
    ShellScan s(t);
    while (!s.done() && !std::isspace((unsigned char)t[s.i]) && !sv(";|&<>").contains(t[s.i])) s.step();
    return t.substr(0, s.i);
}
bool is_assignment(sv w) {
    size_t e = 0;
    while (e < w.size() && name_char(w[e])) ++e;
    return e && !std::isdigit((unsigned char)w[0]) && e < w.size() && (w[e] == '=' || w.substr(e).starts_with("+=") || w[e] == '[');
}

// A single command, no ; && || | in it.
std::string convert_command(std::string c, Strings& flags) {
    size_t at = 0;
    while (at < c.size() && std::isspace((unsigned char)c[at])) ++at;
    for (;;) { // VAR=value in front of the command
        sv w = first_word(sv(c).substr(at));
        if (w.empty() || !is_assignment(w)) break;
        at += w.size();
        while (at < c.size() && std::isspace((unsigned char)c[at])) ++at;
    }
    sv rest = sv(c).substr(at), w = first_word(rest), tail = rest.substr(w.size());
    std::string head = c.substr(0, at), args(tail);
    auto with = [&](const std::string& x) { return head + x + args; };
    auto jobs = [&](const std::string& s) {
        if (contains(s, " -j") || contains(s, "--parallel")) return s;
        add(flags, "multiprocessing");
        return s + " -j$(makeopts_jobs)";
    };
    if (w == "make" || w == "gmake") return with("emake");
    if (w == "ninja" || w == "samu") return add(flags, "ninja-utils"), with("eninja");
    if (w == "./configure") return with("econf");
    if (w == "arch-meson") return with("meson setup --prefix=/usr --libdir=$(get_libdir) --buildtype=plain --wrap-mode=nodownload");
    if (w == "cmake" && contains(args, " --build ")) return jobs(c);
    if (w == "meson" && contains(args, " compile")) return jobs(c);
    if (w == "msg" || w == "msg2" || w == "plain") return with("einfo");
    if (w == "warning") return with("ewarn");
    if (w == "error") return with("eerror");
    if (w == "cargo" || w == "go" || w == "npm" || w == "yarn" || w == "pnpm" || w == "bun" || w == "pip" || w == "gradle" || w == "./gradlew" || w == "mvn" || w == "dotnet" || w == "deno" || w == "curl" || w == "wget" || w == "electron-builder" || w == "npx")
        if (!(w == "cargo" && contains(args, "install") && contains(args, "--offline"))) add(flags, "network:" + std::string(w));
    if (w == "bsdtar") add(flags, "bsdtar");
    return c;
}
bool dies_itself(sv w) {
    static const std::set<std::string, std::less<>> v{"emake", "econf", "eninja", "einfo", "ewarn", "eerror", "elog", "die", "return", "break", "continue", "echo", "printf", "true", ":", "local", "declare", "typeset", "readonly", "unset", "shift", "set", "shopt", "trap", "exit", "export", "wait", "exec", "fi", "done", "esac", "}", "eapply_user", "default"};
    return v.contains(w);
}
// One list: commands joined with && || and |. Gets "|| die" unless that would change what it means.
std::string convert_list(sv s, Strings& flags) {
    size_t lead = 0;
    while (lead < s.size() && std::isspace((unsigned char)s[lead])) ++lead;
    std::string out(s.substr(0, lead));
    s.remove_prefix(lead);
    size_t trail = s.size();
    while (trail && std::isspace((unsigned char)s[trail - 1])) --trail;
    std::string after(s.substr(trail));
    s = s.substr(0, trail);
    if (s.empty()) return out + after;
    for (sv k : {"then", "do", "else", "{"}) // the command starts after these
        if (s.starts_with(k) && s.size() > k.size() && std::isspace((unsigned char)s[k.size()])) return out + std::string(k) + " " + convert_list(trim(s.substr(k.size())), flags) + after;
    sv w = first_word(s);
    for (sv k : {"if", "elif", "while", "until", "for", "case", "select", "then", "do", "else", "{", "in", "function"})
        if (w == k) return out + std::string(s) + after;
    if (w == "fi" || w == "done" || w == "esac" || w == "}") return out + std::string(s) + after;
    if (s[0] == '(' && !s.starts_with("((")) { // a subshell: its commands, too
        ShellScan p(s);
        p.step();
        std::string inner(s.substr(1, p.i - 2));
        std::string conv = contains(inner, "\n") ? "\n" + convert_body(inner, 2, flags) + "\t" : " " + std::string(trim(convert_body(inner, 0, flags))) + " ";
        return out + "(" + conv + ")" + std::string(s.substr(p.i)) + (contains(s.substr(p.i), "||") ? "" : " || die") + after;
    }
    std::vector<std::pair<std::string, std::string>> parts{{"", ""}}; // what joins it, command
    size_t from = 0;
    at_level(s, [&](ShellScan& p) -> size_t {
        sv r = s.substr(p.i);
        size_t n = r.starts_with("&&") || r.starts_with("||") ? 2 : r.starts_with("|&") ? 2 : r[0] == '|' && !(p.i && s[p.i - 1] == '>') ? 1 : 0;
        if (!n) return 0;
        parts.back().second = s.substr(from, p.i - from);
        parts.push_back({std::string(r.substr(0, n)), ""});
        from = p.i + n;
        return n;
    });
    parts.back().second = s.substr(from);
    bool alt = false, test = false, negated = false;
    std::string conv, last;
    for (size_t i = 0; i < parts.size(); ++i) {
        auto& [j, c] = parts[i];
        std::string word(first_word(trim(c)));
        if (j == "||") {
            alt = true;
            if (word == "return" || word == "exit" || word == "false") c = " die";
        }
        if (word == "!" ) negated = true;
        if (i + 1 < parts.size() && parts[i + 1].first == "&&" && (word == "[" || word == "[[" || word == "test" || word == "((" || word == "command" || word == "!" || contains(c, "--exists") || word == "grep" || word == "type" || word == "which")) test = true;
        std::string x = convert_command(c, flags);
        conv += j + x;
        last = x;
    }
    out += conv;
    sv lt = trim(last);
    std::string lw(first_word(lt));
    bool plain = parts.size() == 1 && is_assignment(lw) && lw.size() == lt.size() && !contains(lw, "$(") && !contains(lw, "`");
    if (parts.size() == 1 && is_assignment(lw) && lw.size() != lt.size()) { // VAR=x command
        sv r = lt;
        while (is_assignment(first_word(r))) r = trim(r.substr(first_word(r).size()));
        lw = first_word(r);
    }
    bool background = trim(s).ends_with("&");
    if ((lw == "echo" || lw == "printf") && !alt && !test) { // these fail when the file cannot be written
        ShellScan p(lt);
        bool file = false;
        for (; !p.done(); p.step()) file = file || (lt[p.i] == '>' && !lt.substr(p.i).starts_with(">&"));
        if (file) return out + " || die" + after;
    }
    if (!alt && !test && !negated && !plain && !background && !dies_itself(lw) && !lw.empty()) out += " || die";
    else if (parts.size() == 1 && lw == "exit" && trim(s) != "exit 0") return std::string(out.substr(0, lead)) + "die" + after;
    return out + after;
}
} // namespace

std::string convert_body(sv t, int indent, Strings& flags) {
    // Lines of the recipe, each with all that belongs to it.
    struct Line {
        std::string text, comment, rest; // rest: here-documents
    };
    std::vector<Line> lines;
    ShellScan s(t);
    size_t b = 0, unit = 0;
    size_t hash = std::string::npos;
    auto flush = [&](size_t end, size_t next) {
        Line l;
        size_t stop = hash != std::string::npos ? hash : end;
        l.text = t.substr(b, stop - b);
        if (hash != std::string::npos) l.comment = t.substr(hash, end - hash);
        if (next > end + 1) l.rest = t.substr(end + 1, next - end - 1);
        lines.push_back(std::move(l));
        b = next, hash = std::string::npos;
    };
    while (!s.done()) {
        if (t[s.i] == '#' && s.start && hash == std::string::npos) {
            hash = s.i;
            s.step();
            continue;
        }
        if (t[s.i] == '\n') {
            size_t end = s.i;
            sv x = trim(t.substr(b, (hash != std::string::npos ? hash : end) - b));
            s.step();
            if (hash == std::string::npos && (x.ends_with("&&") || x.ends_with("||") || (x.ends_with("|") && !x.ends_with("||")))) continue;
            flush(end, s.i);
            continue;
        }
        s.step();
    }
    if (b < t.size()) flush(t.size(), t.size());
    size_t least = std::string::npos;
    for (auto& l : lines) {
        sv x = l.text.empty() || trim(l.text).empty() ? sv(l.text) : sv(l.text);
        if (trim(l.text).empty() && l.comment.empty()) continue;
        size_t n = 0;
        while (n < x.size() && x[n] == ' ') ++n;
        if (n < x.size() && x[n] == '\t') continue;
        least = std::min(least, n);
    }
    if (least == std::string::npos) least = 0;
    for (auto& l : lines) {
        size_t n = 0;
        while (n < l.text.size() && l.text[n] == ' ') ++n;
        if (n > least && !(trim(l.text).empty() && l.comment.empty()) && (!unit || n - least < unit)) unit = n - least;
    }
    if (!unit) unit = 4;
    std::string out;
    int blank_lines = 1;
    for (auto& l : lines) {
        std::string body(trim(l.text));
        if (body.empty() && l.comment.empty()) {
            if (!blank_lines++) out += "\n";
            continue;
        }
        blank_lines = 0;
        size_t n = 0, tabs = 0;
        for (char c : l.text)
            if (c == '\t') ++tabs;
            else if (c == ' ') ++n;
            else break;
        int deep = indent + (tabs ? int(tabs) - (indent ? 1 : 0) : n > least ? int((n - least + unit / 2) / unit) : 0);
        std::string pad(size_t(std::max(deep, 0)), '\t');
        // Commands on this line, one after another.
        std::string conv;
        size_t from = 0;
        auto piece = [&](size_t to) { conv += convert_list(sv(body).substr(from, to - from), flags); };
        at_level(body, [&](ShellScan& p) -> size_t {
            sv r = sv(body).substr(p.i);
            if (r[0] == ')') { // pattern of a case
                conv += body.substr(from, p.i + 1 - from);
                from = p.i + 1;
                return 1;
            }
            size_t k = r.starts_with(";;") ? (r.starts_with(";;&") ? 3 : 2) : r.starts_with(";&") ? 2 : r[0] == ';' ? 1 : 0;
            if (!k) return 0;
            piece(p.i);
            conv += body.substr(p.i, k);
            from = p.i + k;
            return k;
        });
        piece(body.size());
        for (ShellScan c(conv); !c.done();) { // lines that go on
            size_t k = c.i;
            c.step();
            if (conv[k] != '\\' || k + 1 >= conv.size() || conv[k + 1] != '\n') continue;
            size_t q = k + 2;
            while (q < conv.size() && (conv[q] == ' ' || conv[q] == '\t')) ++q;
            conv.replace(k + 2, q - k - 2, pad + "\t");
            c = ShellScan(conv, k + 3 + pad.size());
        }
        out += pad + conv + (l.comment.empty() ? "" : (conv.empty() ? "" : "  ") + l.comment) + "\n" + l.rest;
        if (!l.rest.empty() && l.rest.back() != '\n') out += "\n";
    }
    while (out.ends_with("\n\n")) out.pop_back();
    return out;
}

std::string convert_version(sv v) {
    if (valid_version(v)) return std::string(v);
    std::string s = low(v);
    if (s.starts_with("v") && s.size() > 1 && std::isdigit((unsigned char)s[1])) s.erase(0, 1);
    // Pieces of digits or letters with what separates them.
    std::string out, suffix;
    size_t i = 0;
    bool numbers = true;
    auto digits = [&](size_t k) {
        size_t e = k;
        while (e < s.size() && std::isdigit((unsigned char)s[e])) ++e;
        return e;
    };
    if (s.size() > 1 && s[0] == 'r' && std::isdigit((unsigned char)s[1])) out = "0", numbers = false; // r123.abcdef
    while (i < s.size()) {
        char sep = 0;
        if (!std::isalnum((unsigned char)s[i])) sep = s[i++];
        if (i >= s.size()) break;
        size_t e = i;
        while (e < s.size() && std::isalnum((unsigned char)s[e])) ++e;
        std::string w = s.substr(i, e - i);
        i = e;
        size_t d = 0;
        while (d < w.size() && std::isdigit((unsigned char)w[d])) ++d;
        if (d == w.size()) {
            if (numbers && (sep == '.' || !sep)) out += (out.empty() ? "" : ".") + w;
            else numbers = false, suffix += "_p" + w;
            continue;
        }
        if (d && numbers && (sep == '.' || !sep)) { // 1.2beta3
            out += (out.empty() ? "" : ".") + w.substr(0, d);
            w = w.substr(d);
            if (w.size() == 1 && i >= s.size()) return out + w;
        }
        numbers = false;
        size_t l = 0;
        while (l < w.size() && std::isalpha((unsigned char)w[l])) ++l;
        std::string word = w.substr(0, l), num = w.substr(l);
        if (num.empty() && i < s.size() && digits(i + (std::isalnum((unsigned char)s[i]) ? 0 : 1)) > i + 1) { // beta.3
            size_t k = i + 1, q = digits(k);
            if (q == s.size() || !std::isalnum((unsigned char)s[q])) num = s.substr(k, q - k), i = q;
        }
        if (!num.empty() && digits(0) == 0 && !std::all_of(num.begin(), num.end(), [](char c) { return std::isdigit((unsigned char)c); })) continue;
        if (!std::all_of(num.begin(), num.end(), [](char c) { return std::isdigit((unsigned char)c); })) continue; // a commit
        if (word == "a" || word == "alpha") suffix += "_alpha" + num;
        else if (word == "b" || word == "beta") suffix += "_beta" + num;
        else if (word == "rc" || word == "c") suffix += "_rc" + num;
        else if (word == "pre" || word == "dev" || word == "preview") suffix += "_pre" + num;
        else if ((word == "r" || word == "p" || word == "pl" || word == "patch" || word == "post") && !num.empty()) suffix += "_p" + num;
    }
    out += suffix;
    return valid_version(out) ? out : "";
}

namespace {
// ---- names ------------------------------------------------------------------------------
class Names {
public:
    Names(const Config& cfg, Tree& tree, const Installed& inst) : cfg_(cfg), tree_(tree), inst_(inst) {
        each_line(aur_name_table(), [&](sv l) {
            if (l.empty() || l[0] == '#') return;
            size_t s = l.find(' ');
            table_[std::string(l.substr(0, s))] = l.substr(s + 1);
        });
        for (auto& c : tree.categories())
            for (auto& n : tree.names(c)) all_[low(n)].push_back(c + "/" + n);
    }
    // Gentoo packages for an Arch name, without versions. nullopt: unknown.
    std::optional<Strings> find(const std::string& name) {
        if (auto it = table_.find(name); it != table_.end()) {
            Strings r;
            if (it->second != "-") each_word(it->second, [&](sv w) { r.emplace_back(w); });
            return r;
        }
        if (size_t so = name.find(".so"); so != std::string::npos) return library(name.substr(0, so + 3));
        if (name.starts_with("lib32-")) { // the same package, built for both
            auto r = find(name.substr(6));
            if (r)
                for (auto& a : *r)
                    if (a[0] != '%') a = a.ends_with("]") ? a.substr(0, a.size() - 1) + ",abi_x86_32(-)]" : a + "[abi_x86_32(-)]";
            return r;
        }
        std::string n = name;
        auto in = [&](const std::string& k, auto&& ok) {
            Strings r;
            if (auto it = all_.find(low(k)); it != all_.end())
                for (auto& x : it->second)
                    if (ok(x)) r.push_back(x);
            return r;
        };
        auto one = [](const Strings& v) { return v.size() == 1 ? std::optional(v) : std::nullopt; };
        for (auto [pre, cat] : {std::pair{"python-", "dev-python/"}, {"perl-", "dev-perl/"}, {"ruby-", "dev-ruby/"}, {"lua-", "dev-lua/"}, {"haskell-", "dev-haskell/"}})
            if (n.starts_with(pre)) {
                for (auto k : {n.substr(std::string(pre).size()), n})
                    for (auto& t : {k, replace_all(k, "_", "-"), replace_all(k, "-", "_"), replace_all(k, ".", "-")})
                        if (auto r = one(in(t, [&](auto& x) { return x.starts_with(cat); }))) return r;
                return {};
            }
        if (n.starts_with("xorg-"))
            return one(in(n.substr(5), [](auto& x) { return x.starts_with("x11-"); }));
        auto common = in(n, [](auto& x) {
            for (sv c : {"dev-ml/", "dev-haskell/", "dev-ruby/", "dev-perl/", "dev-python/", "app-xemacs/", "app-emacs/", "dev-java/", "dev-lua/", "dev-php/", "dev-R/", "dev-tcltk/", "acct-", "virtual/", "sec-",
                         "games-", "dev-dotnet/", "app-vim/", "app-doc/", "dev-erlang/", "gnustep-", "app-alternatives/"})
                if (x.starts_with(c)) return false;
            return true;
        });
        if (common.size() == 1) return common;
        if (common.empty()) {
            if (auto r = one(in(n, [](auto& x) { return !x.starts_with("acct-") && !x.starts_with("sec-") && !x.starts_with("virtual/"); }))) return r;
            for (sv pre : {"ttf-", "otf-", "ttc-"})
                if (n.starts_with(pre))
                    if (auto r = one(in(n.substr(4), [](auto& x) { return x.starts_with("media-fonts/"); }))) return r;
            for (sv suf : {"-git", "-bin"}) // "foo-git" in a dependency means foo
                if (n.ends_with(suf)) return find(n.substr(0, n.size() - 4));
        }
        return {};
    }
    // The whole dependency, "foo>=1.2" and the like. `note` says what was left out.
    std::optional<Strings> dependency(const std::string& dep, std::string& note) {
        size_t e = dep.find_first_of("<>=");
        std::string name = dep.substr(0, e), op, ver;
        if (e != std::string::npos) {
            size_t v = dep.find_first_not_of("<>=", e);
            op = dep.substr(e, v - e), ver = v == std::string::npos ? "" : dep.substr(v);
        }
        auto r = find(name);
        if (!r || r->empty() || ver.empty() || contains(name, ".so")) return r;
        if (size_t c = ver.find(':'); c != std::string::npos) ver = ver.substr(c + 1); // epoch
        if (size_t c = ver.find('-'); c != std::string::npos) ver = ver.substr(0, c);  // release
        std::string pv = convert_version(ver);
        for (auto& a : *r) {
            if (a[0] == '%') continue;
            size_t cut = a.find_first_of(":[");
            std::string cp = a.substr(0, cut), rest = cut == std::string::npos ? "" : a.substr(cut);
            std::string with = op == "=" ? "=" + cp + "-" + pv + "*" + rest : op + cp + "-" + pv + rest;
            auto x = pv.empty() ? std::nullopt : parse_atom(with);
            bool any = false;
            if (x)
                for (Pkg* p : tree_.versions(cp)) any = any || matches(cfg_, *p, *x, nullptr, true);
            if (any) a = with;
            else note = "wants " + dep + ", the repositories have no such version of " + cp;
        }
        return r;
    }
    bool own_subslot(const std::string& atom) {
        auto x = parse_atom(atom);
        if (!x) return false;
        for (Pkg* p : tree_.versions(x->cp))
            if (matches(cfg_, *p, *x, nullptr, true)) return p->subslot != p->slot && !p->subslot.empty();
        return false;
    }
    Strings same_name(const std::string& n) {
        auto it = all_.find(low(n));
        Strings r;
        if (it != all_.end())
            for (auto& x : it->second)
                if (!x.starts_with("acct-") && !x.starts_with("sec-") && !x.starts_with("virtual/")) r.push_back(x);
        return r;
    }
    bool in_table(const std::string& n) const { return table_.contains(n); }

private:
    const Config& cfg_;
    Tree& tree_;
    const Installed& inst_;
    std::map<std::string, std::string> table_;
    std::map<std::string, Strings> all_, libs_;
    std::optional<Strings> library(const std::string& so) {
        if (libs_.empty())
            for (Pkg* p : inst_.all)
                each_word(read_file(p->dir + "PROVIDES").value_or(""), [&](sv w) {
                    if (size_t k = w.find(".so"); k != sv::npos) add(libs_[std::string(w.substr(0, k + 3))], std::string(p->cp));
                });
        auto it = libs_.find(so);
        if (it == libs_.end() || it->second.size() != 1) return {};
        if (it->second[0] == "sys-devel/gcc" || it->second[0] == "sys-libs/glibc") return Strings{}; // everybody has these
        return it->second;
    }
};

// ---- sources ------------------------------------------------------------------------------
struct Source {
    std::string raw, name, url, vcs, kind, ref; // name: as the recipe calls it; kind and ref: #commit=...
    std::string dist;                          // the name of the file here
    bool local = false, unpack = false, signature = false;
    std::map<std::string, std::string> sums;
};
bool archive(sv n) {
    static const char* const ends[] = {".tar", ".tar.gz", ".tgz", ".tar.bz2", ".tbz2", ".tbz", ".tar.xz", ".txz", ".tar.lzma", ".zip", ".gz", ".bz2", ".xz"};
    return std::any_of(std::begin(ends), std::end(ends), [&](sv e) { return n.ends_with(e); });
}
bool other_archive(sv n) { // makepkg opens these with bsdtar, "unpack" does not or does it differently
    static const char* const ends[] = {".tar.zst", ".tzst", ".7z", ".rar", ".rpm", ".deb", ".cpio", ".tar.lz4", ".tar.lz"};
    return std::any_of(std::begin(ends), std::end(ends), [&](sv e) { return n.ends_with(e); });
}
Source read_source(const std::string& raw) {
    Source s;
    s.raw = raw;
    std::string u = raw;
    size_t c = raw.find("::");
    if (c != std::string::npos) s.name = raw.substr(0, c), u = raw.substr(c + 2);
    if (!contains(u, "://")) {
        s.local = true;
        s.name = base_name(u);
        return s;
    }
    std::string proto = u.substr(0, u.find("://"));
    size_t plus = proto.find('+');
    std::string v = plus == std::string::npos ? proto : proto.substr(0, plus);
    if (v == "git" || v == "hg" || v == "svn" || v == "bzr" || v == "fossil") {
        s.vcs = v;
        if (plus != std::string::npos) u = u.substr(plus + 1);
        if (size_t h = u.find('#'); h != std::string::npos) {
            std::string f = u.substr(h + 1);
            u = u.substr(0, h);
            size_t e = f.find('=');
            if (size_t q = f.find('?'); q != std::string::npos) f = f.substr(0, q), e = std::min(e, q); // ?signed
            s.kind = f.substr(0, e), s.ref = e == std::string::npos ? "" : f.substr(e + 1);
        }
        if (size_t q = u.find("?signed"); q != std::string::npos) u = u.substr(0, q);
        while (u.ends_with("/")) u.pop_back();
        s.url = u;
        if (s.name.empty()) s.name = base_name(u);
        if (s.name.ends_with(".git")) s.name.resize(s.name.size() - 4);
        return s;
    }
    s.url = u;
    if (s.name.empty()) s.name = base_name(u);
    s.signature = s.name.ends_with(".sig") || s.name.ends_with(".asc") || s.name.ends_with(".sign");
    return s;
}

std::string quote(sv s) { // for a value in double quotes
    std::string r;
    for (char c : s) {
        if (c == '"' || c == '\\' || c == '$' || c == '`') r += '\\';
        r += c;
    }
    return r;
}

// $pkgdir and its friends under their names here. Text in single quotes stays, unless `heredoc`.
std::string rename_vars(sv t, const std::map<std::string, std::string>& names, bool heredoc = false) {
    std::string out;
    bool dq = false;
    bool word = true;
    std::vector<ShellScan::Here> here;
    for (size_t i = 0; i < t.size();) {
        char c = t[i];
        if (!heredoc && !dq) {
            if (c == '\'' ) {
                size_t e = t.find('\'', i + 1);
                e = e == sv::npos ? t.size() : e + 1;
                out += t.substr(i, e - i), i = e, word = false;
                continue;
            }
            if (c == '#' && word) {
                size_t e = std::min(t.find('\n', i), t.size());
                out += t.substr(i, e - i), i = e;
                continue;
            }
            if (t.substr(i).starts_with("<<") && !t.substr(i).starts_with("<<<")) {
                ShellScan s(t, i);
                s.step();
                out += t.substr(i, s.i - i), i = s.i;
                here.insert(here.end(), s.here.begin(), s.here.end());
                continue;
            }
            if (c == '\n' && !here.empty()) {
                ShellScan s(t, i);
                s.here = here;
                s.step();
                sv body = t.substr(i, s.i - i);
                out += here[0].quoted ? std::string(body) : rename_vars(body, names, true);
                i = s.i, here.clear(), word = true;
                continue;
            }
        }
        if (c == '\\' && i + 1 < t.size()) {
            out += t.substr(i, 2), i += 2, word = false;
            continue;
        }
        if (c == '"' && !heredoc) dq = !dq;
        if (c == '$' && i + 1 < t.size() && (name_char(t[i + 1]) || t[i + 1] == '{')) {
            size_t b = i + 1, pre = b;
            bool br = t[b] == '{';
            if (br) {
                ++b, pre = b;
                while (b < t.size() && (t[b] == '#' || t[b] == '!')) ++b;
            }
            size_t e = b;
            while (e < t.size() && name_char(t[e])) ++e;
            if (auto it = names.find(std::string(t.substr(b, e - b))); it != names.end()) {
                size_t end = e;
                if (br && t.substr(e).starts_with("[0]")) end = e + 3;
                if (br && t.substr(e).starts_with("[@]")) end = e + 3;
                out += "${" + (br ? std::string(t.substr(pre, b - pre)) : "") + it->second + (br ? "" : "}");
                i = end, word = false;
                continue;
            }
        }
        word = std::isspace((unsigned char)c) || c == ';' || c == '(' || c == '|' || c == '&';
        out += c, ++i;
    }
    return out;
}

// /usr/lib is for 64-bit libraries on Arch; here they live in lib64, while a few directories stay in lib.
std::string fix_libdir(sv t, bool& changed) {
    static const char* const stays[] = {"systemd", "udev", "sysusers.d", "tmpfiles.d", "modules", "modprobe.d", "firmware", "python", "environment.d", "binfmt.d", "sysctl.d", "dracut", "initcpio", "kernel", "NetworkManager",
                                        "node_modules", "debug", "mozilla", "jvm", "cups", "locale", "os-release", "gcc", "rustlib", "depmod.d", "helper-scripts", "credstore", "pam.d", "ocf"};
    std::string out;
    for (size_t i = 0; i < t.size();) {
        if (!t.substr(i).starts_with("usr/lib") || (i && (name_char(t[i - 1]) || t[i - 1] == '.'))) {
            out += t[i++];
            continue;
        }
        sv r = t.substr(i + 7);
        bool end = r.empty() || sv("\"' \t\n;:),}|").contains(r[0]);
        bool keep = !end && r[0] != '/';
        if (!keep && !end)
            for (sv d : stays) keep = keep || r.substr(1).starts_with(d);
        out += keep ? "usr/lib" : "usr/$(get_libdir)";
        changed = changed || !keep;
        i += 7;
    }
    out = replace_all(out, "INSTALL_LIBDIR=lib ", "INSTALL_LIBDIR=$(get_libdir) ");
    out = replace_all(out, "INSTALL_LIBDIR=lib\n", "INSTALL_LIBDIR=$(get_libdir)\n");
    out = replace_all(out, "INSTALL_LIBDIR='lib'", "INSTALL_LIBDIR=$(get_libdir)");
    out = replace_all(out, "=lib/qt6", "=$(get_libdir)/qt6");
    return replace_all(out, "INSTALL_LIBDIR=\"lib\"", "INSTALL_LIBDIR=$(get_libdir)");
}

std::string license(const std::string& main_repo, const Strings& from, Strings& unknown) {
    std::map<std::string, std::string> m{{"GPL", "GPL-2+"}, {"GPL2", "GPL-2"}, {"GPL3", "GPL-3"}, {"LGPL", "LGPL-2.1+"}, {"LGPL2.1", "LGPL-2.1"}, {"LGPL3", "LGPL-3"}, {"AGPL", "AGPL-3"}, {"AGPL3", "AGPL-3"}, {"APACHE", "Apache-2.0"},
                                         {"BSD", "BSD"}, {"BSD2", "BSD-2"}, {"BSD3", "BSD"}, {"MIT", "MIT"}, {"ISC", "ISC"}, {"MPL", "MPL-2.0"}, {"MPL2", "MPL-2.0"}, {"ZLIB", "ZLIB"}, {"PSF", "PYTHON"}, {"WTFPL", "WTFPL-2"}, {"UNLICENSE", "Unlicense"},
                                         {"PERL", "Artistic"}, {"BOOST", "Boost-1.0"}, {"CC0", "CC0-1.0"}, {"OFL", "OFL-1.1"}, {"PUBLICDOMAIN", "public-domain"}};
    auto key = [](sv s) {
        std::string r;
        for (char c : s)
            if (c != '-' && c != '_' && c != ' ') r += char(std::toupper((unsigned char)c));
        return r;
    };
    if (auto t = read_file(main_repo + "/metadata/license-mapping.conf"))
        each_line(*t, [&](sv l) {
            size_t e = l.find('=');
            if (l.empty() || l[0] == '#' || l[0] == '[' || e == sv::npos) return;
            std::string spdx(trim(l.substr(0, e))), g(trim(l.substr(e + 1)));
            if (!contains(spdx, " ")) m.try_emplace(key(spdx), g);
        });
    Strings out;
    for (auto& f : from) {
        std::string x = f;
        for (sv p : {"custom:", "custom: ", "LicenseRef-"})
            if (x.starts_with(p)) x = trim(sv(x).substr(p.size()));
        Strings some;
        bool either = contains(x, " OR ");
        for (sv w : words(replace_all(replace_all(x, "(", " "), ")", " "))) {
            if (w == "OR" || w == "AND" || w == "WITH") continue;
            if (w.ends_with("-exception")) continue;
            std::string g;
            if (exists(main_repo + "/licenses/" + std::string(w))) g = w;
            else if (auto it = m.find(key(w)); it != m.end()) g = it->second;
            else unknown.push_back(std::string(w));
            add(some, g.empty() ? "all-rights-reserved" : g);
        }
        if (some.empty()) some = {"all-rights-reserved"};
        if (either && some.size() > 1) add(out, "|| ( " + join(some) + " )");
        else
            for (auto& s : some) add(out, s);
    }
    return out.empty() ? "all-rights-reserved" : join(out);
}

std::string package_name(std::string n, bool live) {
    if (live)
        for (sv s : {"-git", "-hg", "-svn", "-bzr"})
            if (n.ends_with(s)) n.resize(n.size() - s.size());
    std::string r;
    for (char c : n) r += std::isalnum((unsigned char)c) || c == '+' || c == '_' || c == '-' ? c : c == '@' ? '\0' : '-';
    std::erase(r, '\0');
    while (r.starts_with("-") || r.starts_with("+")) r.erase(0, 1);
    // "foo-2" would read as a version
    if (size_t d = r.rfind('-'); d != std::string::npos && valid_version(sv(r).substr(d + 1))) r[d] = '_';
    return r;
}
std::string guess_category(const Recipe& r, const std::string& n) {
    auto dep = [&](sv x) {
        for (auto k : {"depends", "makedepends"})
            for (auto& d : r.get(k, n))
                if (sv(d).substr(0, d.find_first_of("<>=")) == x) return true;
        return false;
    };
    if (n.starts_with("ttf-") || n.starts_with("otf-") || contains(n, "-fonts") || contains(n, "nerd-font")) return "media-fonts";
    if (n.starts_with("python-")) return "dev-python";
    if (n.starts_with("perl-")) return "dev-perl";
    if (contains(n, "-theme") || contains(n, "-icons") || contains(n, "cursor")) return "x11-themes";
    if (n.starts_with("plasma") || n.starts_with("kwin")) return "kde-misc";
    if (contains(n, "dkms") || dep("dkms")) return "sys-kernel";
    if (n.starts_with("lib")) return "dev-libs";
    std::string d = low(r.one("pkgdesc", n));
    for (auto [w, c] : {std::pair{" game", "games-misc"}, {"browser", "www-client"}, {"music", "media-sound"}, {"audio", "media-sound"}, {"video", "media-video"}, {"image", "media-gfx"}, {"photo", "media-gfx"}, {"editor", "app-editors"},
                        {"header-only", "dev-cpp"}, {"terminal emulator", "x11-terms"}, {"laptop", "app-laptop"}, {"messag", "net-im"}, {"chat", "net-im"}, {"compress", "app-arch"}})
        if (contains(d, w)) return c;
    return "app-misc";
}

// The words that an assignment of the recipe gives, as far as plain variables lead; nullopt when only bash could tell.
class Plain {
public:
    explicit Plain(const std::map<std::string, std::string>& vars) : vars_(vars) {}
    std::optional<Strings> value(const std::string& name, int depth = 0) const {
        auto it = vars_.find(name);
        if (it == vars_.end() || depth > 8 || contains(it->second, "+=")) return {};
        sv t = sv(it->second).substr(name.size());
        if (!t.starts_with("=") || contains(t, "\n" + name + "=")) return {};
        t.remove_prefix(1);
        if (t.starts_with("(")) t = t.substr(1, t.rfind(')') - 1);
        Strings r;
        std::string w;
        bool any = false;
        char q = 0;
        for (size_t i = 0; i <= t.size(); ++i) {
            char c = i < t.size() ? t[i] : ' ';
            if (!q && std::isspace((unsigned char)c)) {
                if (any) r.push_back(w);
                w.clear(), any = false;
            } else if (!q && c == '#' && !any) i = std::min(t.find('\n', i), t.size()) - 1;
            else if (q != '\'' && c == '\\') any = true, w += ++i < t.size() ? std::string(1, t[i]) : "";
            else if ((c == '"' || c == '\'') && (!q || q == c)) q = q ? 0 : c, any = true;
            else if (q != '\'' && c == '$') {
                bool b = i + 1 < t.size() && t[i + 1] == '{';
                size_t k = i + 1 + b, e = k;
                while (e < t.size() && name_char(t[e])) ++e;
                if (e == k || (b && (e >= t.size() || t[e] != '}'))) return {};
                std::string n(t.substr(k, e - k));
                auto v = n == "pkgbase" && !vars_.contains(n) ? value("pkgname", depth + 1) : n == "CARCH" ? Strings{"x86_64"} : value(n, depth + 1);
                if (!v || v->empty()) return {};
                w += (*v)[0], any = true, i = b ? e : e - 1;
            } else if (!q && (c == '{' || c == '`' || c == '(' || c == '*')) return {};
            else w += c, any = true;
        }
        return r;
    }

private:
    const std::map<std::string, std::string>& vars_;
};

struct Wish {
    std::string what, category, repo, output;
    bool force = false, fetch = true;
};

std::string cache_dir() {
    if (!geteuid()) return "/var/cache/alembique/aur";
    if (const char* x = getenv("XDG_CACHE_HOME"); x && *x) return std::string(x) + "/alm/aur";
    const char* h = getenv("HOME");
    return std::string(h ? h : "/tmp") + "/.cache/alm/aur";
}
bool good_name(sv n) {
    return !n.empty() && n[0] != '-' && n[0] != '.' && std::all_of(n.begin(), n.end(), [](char c) { return std::isalnum((unsigned char)c) || sv("@._+-").contains(c); });
}
// What the AUR knows about these packages, all in one question.
std::vector<Json> ask_aur(const Fetcher& f, const Strings& names) {
    std::string to = cache_dir() + "/.info-" + std::to_string(getpid());
    make_dirs(cache_dir());
    std::string url = "https://aur.archlinux.org/rpc/v5/info";
    for (auto& n : names) url += (&n == &names[0] ? "?arg%5B%5D=" : "&arg%5B%5D=") + replace_all(n, "+", "%2B");
    bool ok = f.download(url, to, cache_dir() + "/.log");
    auto t = read_file(to);
    unlink(to.c_str());
    if (!ok || !t) fail("the AUR does not answer (" + cache_dir() + "/.log says why)");
    auto j = Json::parse(*t);
    return j ? j->members["results"].items : std::vector<Json>{};
}
std::string plain_file(const std::string& path) { // never follows a link: the recipe is a stranger's
    struct stat st;
    if (lstat(path.c_str(), &st) || !S_ISREG(st.st_mode)) return "";
    return read_file(path).value_or("");
}

int convert(const Wish& w) {
    Config cfg("");
    Context ctx(cfg);
    Installed inst(cfg);
    Tree tree(cfg);
    Fetcher fetcher(ctx);
    Names names(cfg, tree, inst);
    if (cfg.main_repo < 0) fail("there is no main repository");

    // ---- the recipe -----------------------------------------------------------------
    std::string dir = w.what, wanted, commit;
    if (is_dir(dir) && exists(dir + "/PKGBUILD")) {
        dir = real_path(dir);
    } else {
        wanted = base_name(w.what);
        if (!good_name(w.what)) fail(w.what + " is neither a directory with a PKGBUILD nor a name");
        if (!w.force)
            for (auto& n : {wanted, wanted.size() > 4 && (wanted.ends_with("-git") || wanted.ends_with("-bin")) ? wanted.substr(0, wanted.size() - 4) : wanted}) {
                auto found = names.in_table(n) ? names.find(n).value_or(Strings{}) : names.same_name(n);
                std::erase_if(found, [](auto& x) { return x[0] == '%'; });
                if (found.empty()) continue;
                std::printf("There is a package already, made for Gentoo:\n");
                for (auto& x : found) {
                    auto a = parse_atom(x);
                    auto& v = a ? tree.versions(a->cp) : tree.versions(x);
                    std::string s;
                    for (Pkg* p : v)
                        if (!contains(s, p->ver) && s.size() < 60) s += (s.empty() ? "" : ", ") + p->ver + "::" + std::string(cfg.repo_name(*p));
                    std::printf("  %s  (%s)\n", x.c_str(), s.c_str());
                }
                std::printf("If you want the recipe of the AUR all the same: alm aur --force %s\n", wanted.c_str());
                return 1;
            }
        auto answer = ask_aur(fetcher, {wanted});
        Json* info = answer.empty() ? nullptr : &answer[0];
        if (!info) fail("the AUR has no package " + wanted);
        auto text = [&](const char* k) { return info->members.contains(k) ? info->members[k].text : ""; };
        std::string base = text("PackageBase");
        if (!good_name(base)) fail("the AUR gave a name that makes no sense");
        std::printf("%s %s, %s votes, maintainer: %s\n", wanted.c_str(), text("Version").c_str(), text("NumVotes").c_str(), info->members["Maintainer"].kind == Json::String ? text("Maintainer").c_str() : "nobody (orphaned)");
        if (info->members["OutOfDate"].kind == Json::Number) std::puts(" * marked as out of date");
        dir = cache_dir() + "/" + base;
        remove_tree(dir);
        Spawn g;
        g.argv = {"git", "-c", "core.symlinks=false", "clone", "--quiet", "--depth", "1", "https://aur.archlinux.org/" + base + ".git", dir};
        if (run(g)) fail("cannot fetch the recipe of " + base);
        Spawn h;
        h.argv = {"git", "-C", dir, "rev-parse", "--short=12", "HEAD"};
        commit = trim(capture(h).out);
    }
    std::string build = plain_file(dir + "/PKGBUILD"), info = plain_file(dir + "/.SRCINFO");
    if (build.empty()) fail("there is no PKGBUILD in " + dir);
    if (info.empty()) fail("there is no .SRCINFO in " + dir + "; on Arch, makepkg --printsrcinfo writes it");
    Recipe rec = read_srcinfo(info);
    if (rec.parts.empty() || rec.one("pkgver").empty()) fail("the .SRCINFO in " + dir + " is not complete");
    std::string part = rec.parts[0].first;
    Strings siblings;
    for (auto& [n, v] : rec.parts)
        if (n == wanted) part = n;
    for (auto& [n, v] : rec.parts)
        if (n != part) siblings.push_back(n);

    std::map<std::string, std::string> fns, vars;
    Strings var_order;
    Strings outside;
    for (auto& i : shell_items(build)) {
        if (i.kind == ShellItem::Function) fns[i.name] = i.text;
        else if (i.kind == ShellItem::Assign) {
            if (vars.contains(i.name)) vars[i.name] += "\n" + i.text;
            else vars[i.name] = i.text, var_order.push_back(i.name);
        } else outside.push_back(i.text);
    }

    // .SRCINFO is made by hand from the PKGBUILD and can be out of date. Where the PKGBUILD can be read plainly, it counts.
    Strings notes; // for the reader, not tied to a line
    {
        Plain plain(vars);
        Strings stale;
        for (std::string k : {"pkgver", "pkgrel", "url", "source", "source_x86_64", "b2sums", "sha512sums", "sha384sums", "sha256sums", "sha224sums", "sha1sums", "md5sums", "sha256sums_x86_64", "sha512sums_x86_64", "b2sums_x86_64"}) {
            if (rec.parts.size() > 1 && k == "url") continue;
            auto v = plain.value(k);
            if (!v || v->empty() || *v == rec.get(k, part)) continue;
            stale.push_back(k);
            std::erase_if(rec.common, [&](auto& x) { return x.first == k; });
            for (auto& x : *v) rec.common.push_back({k, x});
        }
        if (!stale.empty()) notes.push_back("the .SRCINFO of the recipe is out of date (" + join(stale, ", ") + "); the PKGBUILD counts");
    }

    // ---- names and versions ----------------------------------------------------------
    std::vector<Source> sources;
    Strings unsupported;
    Strings algos{"b2", "sha512", "sha384", "sha256", "sha224", "sha1", "md5"};
    auto arches = rec.get("arch", part);
    for (std::string suffix : {"", "_x86_64"}) {
        auto v = rec.get("source" + suffix, part);
        std::map<std::string, Strings> sums;
        for (auto& a : algos) sums[a] = rec.get(a + "sums" + suffix, part);
        for (size_t i = 0; i < v.size(); ++i) {
            Source s = read_source(v[i]);
            for (auto& [a, l] : sums)
                if (i < l.size() && l[i] != "SKIP") s.sums[a] = l[i];
            sources.push_back(std::move(s));
        }
    }
    auto noextract = rec.get("noextract", part);
    std::string pkgver = rec.one("pkgver");
    bool git = false, live = false, moving = false;
    for (auto& s : sources) {
        if (!s.vcs.empty() && s.vcs != "git") unsupported.push_back(s.vcs + " source " + s.url);
        if (s.vcs == "git") git = live = true, moving = moving || (s.kind != "commit" && s.kind != "tag");
    }
    moving = moving && fns.contains("pkgver");
    std::string pn = package_name(part, moving), pv = moving ? "9999" : convert_version(pkgver);
    if (pv.empty()) pv = "0_pre", notes.push_back("the version " + pkgver + " has no Gentoo form, 0_pre stands for it");
    int rel = std::atoi(rec.one("pkgrel").c_str());
    std::string pf = pn + "-" + pv + (rel > 1 && !moving ? "-r" + std::to_string(rel) : "");
    std::string category = w.category.empty() ? guess_category(rec, part) : w.category;

    std::map<std::string, std::string> ren{{"pkgdir", "D"}, {"srcdir", "WORKDIR"}, {"startdir", "FILESDIR"}, {"url", "HOMEPAGE"}, {"pkgdesc", "DESCRIPTION"}, {"SRCDEST", "DISTDIR"}, {"MAKEFLAGS", "MAKEOPTS"}};
    std::string globals;
    ren["pkgname"] = pn == part ? "PN" : "MY_PN";
    ren["pkgver"] = pv == pkgver ? "PV" : "MY_PV";
    ren["pkgbase"] = rec.base == pn ? "PN" : rec.base == part ? "MY_PN" : "MY_BASE";
    ren["CARCH"] = "MY_ARCH", ren["pkgrel"] = "MY_REL", ren["epoch"] = "MY_EPOCH";
    // In a split package pkgname is an array, but inside package_x() it is that name.
    std::string pkgfn = fns.contains("package_" + part) ? "package_" + part : "package";
    if (!fns.contains(pkgfn)) fail("the recipe has no function package()");

    // ---- the functions ------------------------------------------------------------------
    Strings flags, eclasses;
    std::map<std::string, std::string> body;
    Strings helpers;
    std::function<void(const std::string&)> needs = [&](const std::string& text) {
        for (auto& [n, t] : fns) {
            if (n == "prepare" || n == "build" || n == "check" || n == "pkgver" || n == "package" || n.starts_with("package_") || has(helpers, n)) continue;
            size_t k = 0;
            while ((k = text.find(n, k)) != std::string::npos) {
                bool l = !k || !(name_char(text[k - 1]) || sv("-./$").contains(text[k - 1])), r = k + n.size() >= text.size() || !(name_char(text[k + n.size()]) || sv("-./=").contains(text[k + n.size()]));
                if (l && r) {
                    helpers.push_back(n);
                    needs(t);
                    break;
                }
                k += n.size();
            }
        }
    };
    for (std::string n : {std::string("prepare"), std::string("build"), std::string("check"), pkgfn})
        if (fns.contains(n)) body[n] = fns[n], needs(fns[n]);
    std::string all_text;
    for (auto& [n, t] : body) all_text += t + "\n";
    for (auto& h : helpers) all_text += fns[h] + "\n";

    // Variables of the recipe that the functions need, and those that these need.
    static const std::set<std::string> standard{"pkgname", "pkgbase", "pkgver", "pkgrel", "epoch", "pkgdesc", "arch", "url", "license", "groups", "depends", "makedepends", "checkdepends", "optdepends", "provides", "conflicts", "replaces", "backup",
                                                "options", "install", "changelog", "source", "noextract", "validpgpkeys", "md5sums", "sha1sums", "sha224sums", "sha256sums", "sha384sums", "sha512sums", "b2sums", "cksums"};
    Strings used;
    std::function<void(const std::string&)> follow = [&](const std::string& t) {
        for (auto& n : shell_names(t)) {
            if (has(used, n)) continue;
            used.push_back(n);
            if (vars.contains(n) && !standard.contains(n)) follow(vars[n]);
        }
    };
    follow(all_text);
    std::string inside; // set in every function, because they name directories of the build
    for (auto& n : var_order) {
        if (standard.contains(n) || !has(used, n)) continue;
        std::string t = rename_vars(vars[n], ren);
        for (auto& u : shell_names(vars[n]))
            if (standard.contains(u) && !ren.contains(u)) globals += "# REVIEW: the next line uses $" + u + " of the recipe, which does not exist here\n";
        if (contains(t, "$(") || contains(t, "`")) {
            globals += "# REVIEW: the recipe runs a command here; write down what it gives\n#" + replace_all(t, "\n", "\n#") + "\n";
            continue;
        }
        bool build_dirs = false;
        for (auto& u : shell_names(t)) build_dirs = build_dirs || u == "D" || u == "WORKDIR" || u == "FILESDIR" || u == "DISTDIR" || u == "S";
        for (auto& u : shell_names(vars[n])) build_dirs = build_dirs || contains(inside, "\t" + u + "=");
        (build_dirs ? inside : globals) += (build_dirs ? "\t" : "") + t + "\n";
    }
    for (auto& n : {"source", "arch", "license", "noextract", "depends", "provides"})
        if (has(used, n)) {
            globals += "# From the recipe, its functions read it.\n" + std::string(n) + "=(";
            for (auto& x : rec.get(n, part)) globals += " \"" + quote(x) + "\"";
            globals += " )\n";
        }
    std::string head;
    auto use_var = [&](const std::string& v, const std::string& value) {
        if (has(used, v)) head += ren[v] + "=\"" + quote(value) + "\"\n";
    };
    if (ren["pkgname"] == "MY_PN") use_var("pkgname", part);
    if (ren["pkgbase"] == "MY_BASE" || (ren["pkgbase"] == "MY_PN" && !contains(head, "MY_PN="))) use_var("pkgbase", rec.base);
    if (ren["pkgver"] == "MY_PV") use_var("pkgver", pkgver);
    use_var("CARCH", "x86_64"), use_var("pkgrel", rec.one("pkgrel")), use_var("epoch", rec.one("epoch"));

    // Ready-made programs know their own directories, and those are in the archive: /usr/lib stays there.
    bool prebuilt = part.ends_with("-bin") || (!fns.contains("build") && std::any_of(sources.begin(), sources.end(), [](auto& s) { return s.vcs.empty() && (s.name.ends_with(".deb") || s.name.ends_with(".rpm") || s.name.ends_with(".AppImage")); }));
    // "any" is sometimes said of programs that are compiled all the same.
    bool any_arch = has(arches, "any");
    for (sv t : {"make", "gcc", "meson", "cargo ", "go build", "ninja"}) any_arch = any_arch && !contains(all_text, t);
    bool lib = false;
    auto options = rec.get("options", part);
    auto port = [&](const std::string& t) {
        std::string x = rename_vars(t, ren);
        if (!prebuilt) x = fix_libdir(x, lib);
        x = convert_body(x, 1, flags);
        if (prebuilt || any_arch) return x;
        // A Makefile that says CC=gcc would get flags that are meant for another compiler.
        std::string out;
        each_line(x, [&](sv l) {
            sv w = trim(l);
            bool plain = w.starts_with("emake") && (w.size() == 5 || w[5] == ' ') && !contains(w, "CC=") && !contains(w, " modules");
            out += plain ? std::string(l.substr(0, l.find("emake"))) + "emake CC=\"$(tc-getCC)\" CXX=\"$(tc-getCXX)\"" + std::string(w.substr(5)) : std::string(l);
            out += "\n";
        });
        return out;
    };
    std::map<std::string, std::string> done;
    for (auto& [n, t] : body) done[n] = port(t);
    std::string helper_text;
    for (auto& h : helpers) helper_text += "\n" + h + "() {\n" + port(fns[h]) + "}\n";
    if (git)
        for (auto& [n, t] : done) { // git-r3 brings submodules itself
            std::string r;
            each_line(t, [&](sv l) {
                sv x = trim(l);
                if (x.starts_with("git") && contains(x, "submodule") && !contains(x, "\\")) r += std::string(l.substr(0, l.find_first_not_of('\t'))) + "# git-r3 did this: " + std::string(x) + "\n";
                else r += std::string(l) + "\n";
            });
            t = r;
        }

    // ---- sources --------------------------------------------------------------------------
    std::string p_name = pn + "-" + pv;
    Strings src_uri, unpack, by_bsdtar, copies, files, no_sum;
    auto with_version = [&](std::string s) { return pkgver.size() > 2 && !moving ? replace_all(s, pkgver, "${" + ren["pkgver"] + "}") : s; };
    bool needs_unpack = git;
    std::vector<Source*> remote;
    for (auto& s : sources) {
        if (s.signature) {
            notes.push_back("the signature " + s.name + " is not checked here, only the checksums are");
            continue;
        }
        if (s.local) {
            add(files, s.name);
            needs_unpack = true;
            continue;
        }
        if (!s.vcs.empty()) continue;
        std::string proto = s.url.substr(0, s.url.find("://"));
        if (proto != "http" && proto != "https" && proto != "ftp") {
            unsupported.push_back("source " + s.url);
            continue;
        }
        std::string own = base_name(s.url);
        s.dist = s.name;
        if (!contains(s.dist, pkgver) && !contains(s.dist, pv)) s.dist = p_name + "-" + s.dist;
        for (char& c : s.dist)
            if (!std::isalnum((unsigned char)c) && !sv("._+-").contains(c)) c = '_';
        std::string line = with_version(s.url);
        if (s.dist != own) {
            std::string d = s.dist;
            if (d.starts_with(p_name)) d = "${P}" + d.substr(p_name.size());
            line += " -> " + with_version(d);
        }
        src_uri.push_back(line);
        if (s.sums.empty()) no_sum.push_back(s.name);
        remote.push_back(&s);
        bool arc = (archive(s.name) || other_archive(s.name)) && !has(noextract, s.name);
        s.unpack = arc;
        bool named = false; // does a function touch the file itself?
        if (size_t dot = s.name.rfind('.'); dot != std::string::npos) named = contains(all_text, s.name.substr(dot)) && !archive(s.name);
        if (arc && archive(s.name)) unpack.push_back(s.dist);
        else if (arc) by_bsdtar.push_back(s.dist), needs_unpack = true;
        if (!arc || named) copies.push_back(s.dist + "\n" + s.name), needs_unpack = true;
        // "foo.gz" alone unpacks to a file named after the archive.
        bool single = arc && archive(s.name) && !contains(s.name, ".tar") && !s.name.ends_with(".zip") && !s.name.ends_with(".tgz") && !s.name.ends_with(".txz") && !s.name.ends_with(".tbz2") && !s.name.ends_with(".tbz");
        if (single && s.dist != s.name) copies.push_back("=" + s.dist.substr(0, s.dist.rfind('.')) + "\n" + s.name.substr(0, s.name.rfind('.'))), needs_unpack = true;
    }
    auto dist_text = [&](std::string d) {
        if (d.starts_with(p_name)) d = "${P}" + d.substr(p_name.size());
        return with_version(d);
    };
    std::string unpack_fn, git_vars;
    std::vector<const Source*> gits;
    for (auto& s : sources)
        if (s.vcs == "git") gits.push_back(&s);
    auto ref_of = [](const Source& s) { return s.kind == "branch" ? "refs/heads/" + s.ref : s.kind == "tag" ? "refs/tags/" + s.ref : s.ref; };
    if (gits.size() == 1) {
        auto& s = *gits[0];
        git_vars = "EGIT_REPO_URI=\"" + quote(s.url) + "\"\n";
        if (s.kind == "branch") git_vars += "EGIT_BRANCH=\"" + quote(s.ref) + "\"\n";
        else if (!s.ref.empty()) git_vars += "EGIT_COMMIT=\"" + (s.kind == "tag" ? with_version(ref_of(s)) : quote(s.ref)) + "\"\n";
        unpack_fn += "\tEGIT_CHECKOUT_DIR=\"${WORKDIR}/" + quote(s.name) + "\" git-r3_src_unpack\n";
    } else
        for (auto* s : gits) {
            unpack_fn += "\tgit-r3_fetch \"" + quote(s->url) + "\"" + (s->ref.empty() ? "" : " \"" + with_version(ref_of(*s)) + "\"") + "\n";
            unpack_fn += "\tgit-r3_checkout \"" + quote(s->url) + "\" \"${WORKDIR}/" + quote(s->name) + "\"\n";
        }
    if (needs_unpack) {
        for (auto& f : unpack) unpack_fn += "\tunpack \"" + dist_text(f) + "\"\n";
        for (auto& f : by_bsdtar) unpack_fn += "\tbsdtar -xf \"${DISTDIR}/" + dist_text(f) + "\" -C \"${WORKDIR}\" || die\n";
        for (auto& c : copies) {
            std::string a = c.substr(0, c.find('\n')), b = c.substr(c.find('\n') + 1);
            if (a[0] == '=') unpack_fn += "\tmv \"" + dist_text(a.substr(1)) + "\" \"" + quote(b) + "\" || die\n";
            else unpack_fn += "\tcp \"${DISTDIR}/" + dist_text(a) + "\" \"${WORKDIR}/" + with_version(quote(b)) + "\" || die\n";
        }
        for (auto& f : files) unpack_fn += "\tcp \"${FILESDIR}/" + quote(f) + "\" \"${WORKDIR}/\" || die\n";
    }
    if (!by_bsdtar.empty()) add(flags, "bsdtar");
    if (git) add(eclasses, "git-r3");

    // Where the recipe's own files name /usr/lib, they mean a directory that is elsewhere here.
    std::string lib_fix;
    std::map<std::string, std::string> file_text;
    for (auto& f : files) {
        std::string t = plain_file(dir + "/" + f);
        if (t.empty() && !exists(dir + "/" + f)) {
            notes.push_back("the file " + f + " is not in the recipe");
            continue;
        }
        file_text[f] = t;
        bool c = false;
        if (t.find('\0') == std::string::npos && !f.ends_with(".patch") && !f.ends_with(".diff") && lib) fix_libdir(t, c);
        if (c) lib_fix += "\tsed -i \"s|/usr/lib/|/usr/$(get_libdir)/|g\" \"${WORKDIR}/" + quote(f) + "\" || die  # REVIEW: right for all of them?\n";
    }

    // ---- dependencies ---------------------------------------------------------------------
    Strings aur_too;
    bool python = false;
    auto deps = [&](Strings keys, bool plain) {
        std::vector<std::pair<std::string, std::string>> r; // atom, remark
        std::set<std::string> seen;
        for (auto& k : keys)
            for (std::string suffix : {"", "_x86_64"})
                for (auto& d : rec.get(k + suffix, part)) {
                    std::string note, name = d.substr(0, d.find_first_of("<>=:"));
                    if (git && name == "git") continue;
                    if (name == "python" ) python = true;
                    auto f = names.dependency(d, note);
                    if (!f && has(siblings, name)) {
                        r.push_back({"", "REVIEW: " + d + " comes from the same recipe: alm aur " + name});
                        continue;
                    }
                    if (!f && name.starts_with("lib") && contains(name, ".so")) { // a library next to the package it is from
                        std::string stem = low(name.substr(3, name.find(".so") - 3));
                        bool there = false;
                        for (auto& o : rec.get(k + suffix, part)) there = there || (!contains(o, ".so") && contains(low(o), stem));
                        if (there) continue;
                    }
                    if (!f) {
                        if (seen.insert(d).second) r.push_back({"", "REVIEW: no package found for " + d}), add(aur_too, name);
                        continue;
                    }
                    for (auto a : *f) {
                        if (a == "%rust") {
                            add(eclasses, "rust");
                            continue;
                        }
                        if (!plain && !any_arch && !prebuilt && (k == "depends") && !contains(a, "[") && !contains(a, "*") && names.own_subslot(a)) a += contains(a, ":") ? "=" : ":=";
                        if (!seen.insert(a).second) continue;
                        r.push_back({a, note.empty() ? "" : "REVIEW: " + note});
                        note.clear();
                    }
                }
        std::sort(r.begin(), r.end(), [](auto& a, auto& b) {
            auto key = [](auto& x) { return std::pair(x.first.empty(), x.first.substr(std::min(x.first.find_first_not_of("<>=~!"), x.first.size()))); };
            return key(a) < key(b);
        });
        return r;
    };
    using DepList = std::vector<std::pair<std::string, std::string>>;
    auto runtime = deps({"depends"}, false), make = deps({"makedepends"}, true), check = deps({"checkdepends"}, true);
    DepList tools, libs;
    static const std::set<std::string> lib_cats{"dev-libs", "dev-cpp", "dev-qt", "x11-libs", "gui-libs", "media-libs", "net-libs", "sys-libs", "kde-frameworks", "dev-util/vulkan-headers", "dev-db", "sci-libs", "x11-base", "virtual"};
    for (auto& [a, n] : make) {
        std::string bare = a.substr(std::min(a.find_first_not_of("<>=~!"), a.size()));
        bool l = lib_cats.contains(bare.substr(0, bare.find('/'))) && !bare.starts_with("virtual/pkgconfig") && !bare.starts_with("virtual/jdk") && !bare.starts_with("net-libs/nodejs");
        if (std::any_of(runtime.begin(), runtime.end(), [&, bare = bare](auto& r) { return !a.empty() && replace_all(replace_all(r.first, ":=", ""), "=", "") == replace_all(bare, "=", ""); })) continue;
        (l ? libs : tools).push_back({a, n});
    }
    auto have_tool = [&](const std::string& a) { return std::any_of(tools.begin(), tools.end(), [&](auto& t) { return t.first.starts_with(a); }); };
    if (has(flags, "bsdtar") && !have_tool("app-arch/libarchive")) tools.push_back({"app-arch/libarchive", ""});
    for (auto& f : unpack)
        if (f.ends_with(".zip") && !have_tool("app-arch/unzip")) tools.push_back({"app-arch/unzip", ""});
    std::string shell_text = all_text;
    if ((contains(shell_text, "meson ") || contains(shell_text, "ninja")) && !have_tool("app-alternatives/ninja") && !has(flags, "ninja-utils") && !prebuilt) tools.push_back({"app-alternatives/ninja", ""});
    if (contains(shell_text, "cmake ") && !have_tool("dev-build/cmake")) tools.push_back({"dev-build/cmake", ""});

    // ---- a Python library is built by Gentoo's own means --------------------------------------
    std::string backend;
    if (contains(done["build"], " -m build") && contains(done[pkgfn], " -m installer")) {
        for (auto [k, b] : {std::pair{"python-hatchling", "hatchling"}, {"python-poetry-core", "poetry"}, {"python-flit-core", "flit"}, {"python-flit_core", "flit"}, {"python-maturin", "maturin"}, {"maturin", "maturin"}, {"python-pdm-backend", "pdm-backend"},
                            {"meson-python", "meson-python"}, {"python-uv-build", "uv-build"}, {"python-scikit-build-core", "scikit-build-core"}, {"python-setuptools", "setuptools"}})
            if (backend.empty())
                for (auto& d : rec.get("makedepends", part))
                    if (sv(d).substr(0, d.find_first_of("<>=")) == k) backend = b;
    }
    if (contains(done["build"], "setup.py build") && contains(done[pkgfn], "setup.py install")) backend = "setuptools";
    if (!backend.empty()) {
        add(eclasses, "distutils-r1");
        auto drop = [&](DepList& v) {
            std::erase_if(v, [](auto& x) {
                sv a = x.first;
                for (sv k : {"dev-python/build", "dev-python/installer", "dev-python/wheel", "dev-python/setuptools", "dev-python/hatchling", "dev-python/poetry-core", "dev-python/flit-core", "dev-lang/python", "dev-python/gpep517", "dev-util/maturin", "dev-python/uv-build"})
                    if (a.substr(std::min(a.find_first_not_of("<>=~!"), a.size())) == k) return true;
                return false;
            });
            for (auto& [a, n] : v)
                if (contains(a, "dev-python/") && !contains(a, "[")) a += "[${PYTHON_USEDEP}]";
        };
        drop(runtime), drop(tools), drop(libs), drop(check);
    }

    // ---- .install ----------------------------------------------------------------------------
    std::string install = rec.one("install", part), said, install_text;
    bool update_caches = false;
    if (!install.empty()) {
        install_text = plain_file(dir + "/" + base_name(install));
        for (auto& i : shell_items(install_text)) {
            if (i.kind != ShellItem::Function) continue;
            bool after = i.name == "post_install";
            std::string rest;
            each_line(i.text, [&](sv l) {
                sv x = trim(l);
                if (x.empty() || x[0] == '#') return;
                if (contains(x, "update-desktop-database") || contains(x, "gtk-update-icon-cache") || contains(x, "update-mime-database") || contains(x, "glib-compile-schemas")) {
                    update_caches = true;
                    return;
                }
                bool simple = x.starts_with("echo ") && !contains(x, "$(") && !contains(x, "`") && !contains(x, ">") && !contains(x, "$") && !contains(x, ";") && !contains(x, "|") && !contains(x, "&");
                sv msg = simple ? trim(x.substr(5)) : sv{};
                if (msg.starts_with("-e ") || msg.starts_with("-n ")) msg = trim(msg.substr(3));
                if (simple && after && std::count(msg.begin(), msg.end(), msg.empty() ? ' ' : msg[0]) == 2 && (msg[0] == '"' || msg[0] == '\'') && msg.back() == msg[0]) {
                    if (msg.size() > 2) said += "\telog " + std::string(msg) + "\n";
                    return;
                }
                rest += "#\t" + std::string(l) + "\n";
            });
            if (!rest.empty() && (i.name.starts_with("post_") || i.name.starts_with("pre_")))
                helper_text += "\n# REVIEW: " + base_name(install) + " runs this as root, " + i.name + "(). Take over what is needed:\n" + rest;
        }
    }
    bool gui = update_caches || contains(all_text, "/applications") || contains(all_text, ".desktop") || contains(all_text, "/icons/") || contains(all_text, "mime/packages");
    for (auto& d : rec.get("depends", part)) gui = gui || d == "hicolor-icon-theme" || d == "desktop-file-utils" || d == "shared-mime-info";
    if (gui) add(eclasses, "xdg");
    for (std::string f : {"multiprocessing", "ninja-utils"})
        if (has(flags, f)) add(eclasses, f);
    std::string net;
    for (auto& f : flags)
        if (f.starts_with("network:")) net += (net.empty() ? "" : ", ") + f.substr(8);
    if (has(options, "!lto") || has(options, "!buildflags")) add(eclasses, "flag-o-matic");

    // ---- optional dependencies ---------------------------------------------------------------
    std::string features, unknown_opt;
    for (std::string suffix : {"", "_x86_64"})
        for (auto& o : rec.get("optdepends" + suffix, part)) {
            size_t c = o.find(": ");
            std::string d = o.substr(0, c), what = c == std::string::npos ? "more features" : o.substr(c + 2), note;
            while (d.ends_with(":") || d.ends_with(" ")) d.pop_back();
            auto f = names.find(d.substr(0, d.find_first_of("<>=")));
            if (f && f->empty()) continue;
            if (f && (*f)[0][0] != '%') features += "\toptfeature \"" + quote(what) + "\" \"" + join(*f) + "\"\n";
            else unknown_opt += "#   " + o + "\n";
        }
    if (!features.empty()) add(eclasses, "optfeature");

    // ---- conflicts -----------------------------------------------------------------------------
    Strings blockers;
    for (auto& c : rec.get("conflicts", part)) {
        auto n = c.substr(0, c.find_first_of("<>="));
        auto found = names.same_name(n);
        for (auto& x : found)
            if (x != category + "/" + pn && (found.size() == 1 || inst.versions(x).size())) add(blockers, "!" + x);
    }

    // ---- writing it down -------------------------------------------------------------------------
    std::string e = "# Written by \"alm aur\" from the recipe " + rec.base + (commit.empty() ? "" : " of the AUR, commit " + commit) + ".\n"
                    "# Nobody has checked it yet: read it, above all the lines marked REVIEW, before you install it.\n\n";
    Strings unknown_lic;
    std::string main_repo = cfg.repos[cfg.main_repo].path, lic = license(main_repo, rec.get("license", part), unknown_lic);
    e += "EAPI=8\n\n";
    if (!head.empty()) e += head + "\n";
    if (!backend.empty()) {
        e += "DISTUTILS_USE_PEP517=" + backend + "\nPYTHON_COMPAT=( " + python_versions(cfg) + " )\n";
        if (backend == "maturin") e += "DISTUTILS_EXT=1\n";
    }
    bool compiled = !prebuilt && !any_arch;
    if (compiled && backend.empty()) add(eclasses, "toolchain-funcs");
    std::sort(eclasses.begin(), eclasses.end());
    if (!eclasses.empty()) e += "inherit " + join(eclasses) + "\n\n";
    std::string desc = rec.one("pkgdesc", part);
    if (desc.empty()) desc = part;
    e += "DESCRIPTION=\"" + quote(desc) + "\"\nHOMEPAGE=\"" + quote(rec.one("url", part)) + "\"\n";
    if (!src_uri.empty()) {
        e += "SRC_URI=\"";
        if (src_uri.size() == 1) e += src_uri[0];
        else
            for (auto& s : src_uri) e += "\n\t" + s;
        e += src_uri.size() == 1 ? "\"\n" : "\n\"\n";
    }
    e += git_vars;
    std::string sdir = "${WORKDIR}";
    if (!backend.empty()) { // the directory that build() goes into
        size_t c = done["build"].find("cd ");
        if (c != std::string::npos) {
            std::string to(first_word(sv(done["build"]).substr(c + 3)));
            std::erase(to, '"');
            sdir = to.starts_with("${WORKDIR}") ? to : "${WORKDIR}/" + to;
        }
    }
    if (!globals.empty()) e += "\n" + globals + "\n"; // S may use them
    e += "S=\"" + sdir + "\"\n\n";
    if (!unknown_lic.empty()) e += "# REVIEW: the recipe says " + join(unknown_lic, ", ") + "\n";
    e += "LICENSE=\"" + lic + "\"\nSLOT=\"0\"\n";
    std::string kw;
    if (moving) kw = "";
    else {
        kw = prebuilt ? "-* ~amd64" : "~amd64";
        if (has(arches, "aarch64") && rec.get("source_x86_64", part).empty()) kw += " ~arm64";
        if (cfg.arch != "amd64" && any_arch) kw += " ~" + cfg.arch;
    }
    if (!kw.empty()) e += "KEYWORDS=\"" + kw + "\"\n";
    if (!moving && live) e += "PROPERTIES=\"live\"\n";
    if (!moving && !any_arch && !has(arches, "x86_64")) notes.push_back("the recipe is for " + join(arches) + " only");
    Strings restrict{"mirror"};
    if (contains(lic, "all-rights-reserved")) restrict.push_back("bindist");
    if (has(options, "!strip") || prebuilt) restrict.push_back("strip");
    bool tests = body.contains("check");
    if (!net.empty() && backend.empty()) {
        e += "# REVIEW: " + net + " may download while building, as is usual in the AUR; that is allowed here.\n";
        restrict.push_back("network-sandbox");
    }
    if (tests) e += "IUSE=\"test\"\n", restrict.push_back("!test? ( test )");
    e += "RESTRICT=\"" + join(restrict) + "\"\n";
    auto dep_block = [&](const std::string& var, const DepList& v, const std::string& first = {}, const Strings& more = {}) {
        Strings lines, remarks;
        for (auto& [a, n] : v) {
            if (!n.empty()) remarks.push_back("# " + n + "\n");
            if (a.empty()) continue;
            // At run time a ready-made foo-bin does as well as foo, and other packages may insist on one of them.
            size_t slash = a.find('/');
            Strings ready = var == "RDEPEND" && slash != std::string::npos && a.find_first_of("<>=~!:[*") == std::string::npos ? names.same_name(a.substr(slash + 1) + "-bin") : Strings{};
            lines.push_back(has(ready, a + "-bin") ? "|| ( " + a + " " + a + "-bin )" : a);
        }
        for (auto& m : more) lines.push_back(m);
        for (auto& r : remarks) e += r;
        if (lines.empty() && first.empty()) return;
        e += var + "=\"";
        if (lines.empty()) e += first;
        else {
            if (!first.empty()) e += first;
            for (auto& l : lines) e += "\n\t" + l;
            e += "\n";
        }
        e += "\"\n";
    };
    e += "\n";
    dep_block("RDEPEND", runtime, "", blockers);
    if (contains(e, "\nRDEPEND=\"") && compiled) dep_block("DEPEND", libs, "${RDEPEND}");
    else dep_block("DEPEND", libs);
    if (!check.empty()) {
        std::string t = "test? (";
        for (auto& [a, n] : check)
            if (!a.empty()) t += " " + a;
        for (auto& [a, n] : check)
            if (!n.empty()) tools.push_back({"", n});
        if (t != "test? (") tools.push_back({t + " )", ""});
    }
    if (compiled && contains(shell_text, "pkg-config") && !have_tool("virtual/pkgconfig")) tools.push_back({"virtual/pkgconfig", ""});
    dep_block("BDEPEND", tools);
    if (!unknown_opt.empty()) e += "# Optional in the recipe, without a package here:\n" + unknown_opt;
    if (prebuilt) e += "\nQA_PREBUILT=\"*\"\nQA_MULTILIB_PATHS=\"usr/lib/.*\"\n";
    if (!outside.empty()) {
        e += "\n# REVIEW: the recipe has this outside of its functions:\n";
        for (auto& o : outside) e += "#" + replace_all(o, "\n", "\n#") + "\n";
    }
    for (auto& u : unsupported) e += "# REVIEW: not supported, do it by hand: " + u + "\n";

    auto start = [&](const std::string& f) { // each function of a recipe begins in $srcdir
        std::string r;
        std::string t = done[f];
        if (!inside.empty())
            each_line(inside, [&](sv l) {
                std::string n(trim(l).substr(0, trim(l).find_first_of("=+")));
                if (shell_uses(t, n) || contains(inside, "${" + n) || contains(inside, "$" + n)) r += "\tlocal " + std::string(trim(l)) + "\n";
            });
        return r;
    };
    if (needs_unpack && !unpack_fn.empty()) e += "\nsrc_unpack() {\n" + unpack_fn + "}\n";
    std::string env;
    if (has(options, "!lto")) env += "\tfilter-lto\n";
    if (has(options, "!buildflags")) env += "\tstrip-flags\n";
    if (has(options, "!makeflags")) env += "\texport MAKEOPTS=-j1\n";
    if (contains(done["build"], "RUSTUP_TOOLCHAIN")) env += "\tunset RUSTUP_TOOLCHAIN\n";
    if (!done["prepare"].empty() || !lib_fix.empty()) e += "\nsrc_prepare() {\n" + start("prepare") + lib_fix + done["prepare"] + (trim(done["prepare"]).empty() ? "" : "\n\tcd \"${S}\" || die\n") + "\tdefault\n}\n";
    if (backend.empty()) {
        std::string conf = compiled ? "\ttc-export AR CC CXX LD NM OBJCOPY PKG_CONFIG RANLIB\n" : "";
        if (body.contains("build")) e += "\nsrc_configure() {\n" + conf + "\t:  # the recipe does it in build()\n}\n\nsrc_compile() {\n" + env + start("build") + done["build"] + "}\n";
        else e += (conf.empty() ? "\nsrc_configure() { :; }\n" : "\nsrc_configure() {\n" + conf + "}\n\n") + std::string("src_compile() { :; }\n");
        if (tests) e += "\nsrc_test() {\n" + start("check") + done["check"] + "}\n";
        e += "\nsrc_install() {\n" + start(pkgfn) + done[pkgfn] + (contains(all_text, "libalpm/hooks") ? "\n\trm -r \"${D}/usr/share/libalpm\" || die  # for pacman\n" : "") + "}\n";
    } else {
        // What the recipe does besides installing the wheel.
        std::string rest;
        each_line(done[pkgfn], [&](sv l) {
            sv x = trim(l);
            if (contains(x, " -m installer") || contains(x, "setup.py") || x.starts_with("cd ") || x.empty()) return;
            rest += std::string(l) + "\n";
        });
        if (tests) e += "\n# REVIEW: the recipe tests with this, see distutils_enable_tests in the eclass:\n#" + replace_all(std::string(trim(done["check"])), "\n", "\n#") + "\n";
        if (!rest.empty()) e += "\npython_install_all() {\n" + start(pkgfn) + rest + "\n\tdistutils-r1_python_install_all\n}\n";
    }
    e += helper_text;
    if (!said.empty() || !features.empty()) e += "\npkg_postinst() {\n" + std::string(gui ? "\txdg_pkg_postinst\n" : "") + said + features + "}\n";

    // ---- where to ----------------------------------------------------------------------------------
    std::string pdir;
    std::string repo = w.repo.empty() ? "local" : w.repo;
    if (!w.output.empty()) pdir = w.output + "/" + category + "/" + pn;
    else {
        pdir = local_repository(cfg, repo, w.force);
        pdir += "/" + category + "/" + pn;
    }
    std::string file = pdir + "/" + pf + ".ebuild";
    if (exists(file) && !w.force) fail(file + " is there already; --force writes it again");
    make_dirs(pdir);
    while (contains(e, "\n\n\n")) e = replace_all(e, "\n\n\n", "\n\n");
    write_file(file, e);
    for (auto& [f, t] : file_text) make_dirs(pdir + "/files"), write_file(pdir + "/files/" + f, t);
    if (!exists(pdir + "/metadata.xml"))
        write_file(pdir + "/metadata.xml", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE pkgmetadata SYSTEM \"https://www.gentoo.org/dtd/metadata.dtd\">\n<pkgmetadata>\n\t<!-- maintainer-needed -->\n</pkgmetadata>\n");
    std::printf("%s\n", file.c_str());

    // ---- what to look at ------------------------------------------------------------------------------
    int n = 0, marks = 0;
    each_line(e, [&](sv l) {
        ++n;
        if (size_t k = l.find("REVIEW:"); k != sv::npos) std::printf("%s  %4d: %s\n", marks++ ? "" : "\nLook at these lines:\n", n, std::string(trim(l.substr(k + 7))).c_str());
    });
    for (auto& x : notes) std::printf(" * %s\n", x.c_str());
    for (auto& x : no_sum) std::printf(" * the recipe has no checksum for %s\n", x.c_str());
    if (!siblings.empty()) std::printf(" * the same recipe makes other packages, too: %s\n", join(siblings, ", ").c_str());
    if (!install.empty()) std::printf(" * the recipe has an install script; nothing of it runs here except its messages\n");
    int odd = 0;
    auto look = [&](const std::string& name, const std::string& text) {
        int k = 0;
        each_line(text, [&](sv l) {
            ++k;
            sv x = trim(l);
            if (x.empty() || x[0] == '#') return;
            for (sv s : {"base64 -d", "base64 --decode", "/dev/tcp", "eval ", "| sh", "| bash", "|sh", "|bash", "sudo ", "chmod 4", "chmod u+s", "npm install", "bun install", "bun add", "npm i ", "pip install", "systemctl enable", "curl ", "wget ", "/etc/passwd", ".ssh", "crontab"})
                if (contains(x, s)) {
                    if (odd++ < 12) std::printf("%s  %s:%d: %s\n", odd == 1 ? "\nIn the recipe itself, worth a second look:\n" : "", name.c_str(), k, std::string(x.substr(0, 110)).c_str());
                    break;
                }
        });
    };
    look("PKGBUILD", build);
    if (!install_text.empty()) look(base_name(install), install_text);
    for (auto& [f, t] : file_text)
        if (t.find('\0') == std::string::npos && !f.ends_with(".patch")) look(f, t);
    if (!aur_too.empty() && !wanted.empty()) {
        Strings there;
        std::erase_if(aur_too, [](auto& x) { return !good_name(x); });
        try {
            if (!aur_too.empty())
                for (auto& x : ask_aur(fetcher, aur_too)) there.push_back(x.members["Name"].text);
        } catch (const std::exception&) {} // only a hint
        if (!there.empty()) std::printf("\nThe AUR has these missing dependencies: alm aur %s\n", join(there, "; alm aur ").c_str());
    }
    std::fflush(stdout);

    // ---- sources and Manifest ------------------------------------------------------------------------------
    int r = 0;
    if (w.fetch && w.output.empty() && (!remote.empty() || !files.empty())) {
        r = ebuild_command({file, "manifest"});
        if (r) std::puts("\nThe sources could not be fetched; later: alm ebuild FILE manifest");
        std::string at = cfg.get("DISTDIR", "/var/cache/distfiles");
        for (auto* s : remote) {
            if (r || s->sums.empty()) continue;
            for (auto& [a, sum] : s->sums) {
                Spawn c;
                c.argv = {a + "sum", at + "/" + s->dist};
                auto got = capture(c);
                auto x = words(got.out);
                if (got.status || x.empty()) {
                    std::printf(" * could not check %s with %ssum\n", s->dist.c_str(), a.c_str());
                    continue;
                }
                sv g = x[0];
                if (g.starts_with("\\")) g.remove_prefix(1);
                if (g == low(sum)) continue;
                std::printf("\n!!! %s is not the file that the recipe means (%ssum differs). No Manifest is kept.\n", s->dist.c_str(), a.c_str());
                unlink((pdir + "/Manifest").c_str());
                r = 1;
                break;
            }
        }
        if (!r && !remote.empty()) std::puts("The sources have the checksums of the recipe.");
    }
    if (w.output.empty()) {
        std::string cp = category + "/" + pn;
        if (const char* note = getenv("ALM_AUR_WROTE")) {
            bool accepted = contains(" " + cfg.get("ACCEPT_KEYWORDS") + " ", " ~" + cfg.arch + " ");
            write_file(note, cp + "::" + repo + "\n" + (moving ? "**" : accepted ? "" : "~" + cfg.arch) + "\n" + file + "\n");
            return r;
        }
        std::printf("\nNothing was installed. Read the ebuild, then:\n");
        if (moving) std::printf("  echo '=%s-9999 **' >> /etc/portage/package.accept_keywords/%s\n", cp.c_str(), pn.c_str());
        else if (!contains(" " + cfg.get("ACCEPT_KEYWORDS") + " ", " ~" + cfg.arch + " ")) std::printf("  echo '%s ~%s' >> /etc/portage/package.accept_keywords/%s\n", cp.c_str(), cfg.arch.c_str(), pn.c_str());
        std::printf("  alm --ask %s::%s\n", cp.c_str(), repo.c_str());
    }
    return r;
}
} // namespace

std::string python_versions(const Config& cfg) { // all that this tree knows
    int lo = 99, hi = 0;
    if (auto t = read_file(cfg.repos[cfg.main_repo].path + "/eclass/python-utils-r1.eclass")) {
        size_t b = t->find("_PYTHON_ALL_IMPLS=("), e = t->find("\n)", b);
        for (size_t k = b; b != std::string::npos && (k = t->find("python3_", k)) < e; ++k)
            for (size_t q = k + 8; q < e && (*t)[q] != '\n'; ++q)
                if (std::isdigit((unsigned char)(*t)[q])) {
                    int v = std::atoi(t->c_str() + q);
                    if (v > 2) lo = std::min(lo, v), hi = std::max(hi, v);
                    while (std::isdigit((unsigned char)(*t)[q])) ++q;
                }
    }
    return hi ? "python3_{" + std::to_string(lo) + ".." + std::to_string(hi) + "}" : "python3_{12..14}";
}
std::string local_repository(const Config& cfg, const std::string& repo, bool force) {
    int k = cfg.repo_index(repo);
    std::string at = k < 0 ? "/var/db/repos/" + repo : cfg.repos[k].path;
    if (k < 0) {
        if (geteuid()) fail("there is no repository " + repo + ", and only root can make one");
        make_dirs(at + "/metadata"), make_dirs(at + "/profiles"), make_dirs("/etc/portage/repos.conf");
        if (!exists(at + "/metadata/layout.conf")) write_file(at + "/metadata/layout.conf", "masters = " + cfg.repos[cfg.main_repo].name + "\nthin-manifests = true\nauto-sync = false\n");
        if (!exists(at + "/profiles/repo_name")) write_file(at + "/profiles/repo_name", repo + "\n");
        if (!is_dir("/etc/portage/repos.conf")) fail("/etc/portage/repos.conf is a file; add the repository " + repo + " there first");
        write_file("/etc/portage/repos.conf/" + repo + ".conf", "[" + repo + "]\nlocation = " + at + "\nauto-sync = no\n");
        std::printf("Made a new repository: %s, set up in /etc/portage/repos.conf/%s.conf\n", at.c_str(), repo.c_str());
    } else {
        auto it = cfg.repos[k].opts.find("sync-uri");
        if (it != cfg.repos[k].opts.end() && !it->second.empty() && !force) fail("the repository " + repo + " is synchronised from elsewhere, what I write there would be lost");
    }
    if (access(at.c_str(), W_OK)) fail("cannot write to " + at + "; -o DIR writes somewhere else");
    return at;
}
int aur_command(const std::vector<std::string>& a) {
    Wish w;
    for (size_t i = 0; i < a.size(); ++i) {
        auto& x = a[i];
        auto value = [&] {
            if (i + 1 >= a.size()) fail(x + " needs a value");
            return a[++i];
        };
        if (x == "-h" || x == "--help") return std::fputs(aur_usage, stdout), 0;
        else if (x == "-f" || x == "--force") w.force = true;
        else if (x == "--no-fetch") w.fetch = false;
        else if (x == "-c" || x == "--category") w.category = value();
        else if (x == "--repo") w.repo = value();
        else if (x == "-o" || x == "--output") w.output = value();
        else if (x[0] == '-') return std::fprintf(stderr, "alm aur: %s is not understood\n", x.c_str()), 2;
        else if (w.what.empty()) w.what = x;
        else fail("one recipe at a time");
    }
    if (w.what.empty()) return std::fputs(aur_usage, stderr), 2;
    if (!w.category.empty() && (!good_name(w.category) || contains(w.category, "@"))) fail("that is no category: " + w.category);
    if (!w.repo.empty() && !good_name(w.repo)) fail("that is no name for a repository: " + w.repo);
    return convert(w);
}
} // namespace rp
