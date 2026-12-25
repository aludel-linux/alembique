#include "exheres.hpp"

#include "atom.hpp"
#include "hash.hpp"
#include "version.hpp"

#include <algorithm>
#include <functional>
#include <set>
#include <stdexcept>

namespace rp::exheres {
namespace {
using Strings = std::vector<std::string>;

std::string join(const Strings& v, const char* sep = " ") {
    std::string r;
    for (auto& s : v) r += (r.empty() ? "" : sep) + s;
    return r;
}

class Reader {
public:
    explicit Reader(sv s) : s_(s) {}
    std::vector<Item> all() {
        auto r = group(false);
        if (!r.first.empty()) throw std::runtime_error("')' without '('");
        return std::move(r.second);
    }

private:
    sv s_;
    sv next() {
        for (;;) {
            while (!s_.empty() && std::isspace(static_cast<unsigned char>(s_[0]))) s_.remove_prefix(1);
            if (!s_.starts_with("#")) break;
            s_.remove_prefix(std::min(s_.find('\n'), s_.size()));
        }
        size_t n = 0;
        while (n < s_.size() && !std::isspace(static_cast<unsigned char>(s_[n]))) ++n;
        sv t = s_.substr(0, n);
        s_.remove_prefix(n);
        return t;
    }
    sv peek() {
        sv keep = s_, t = next();
        s_ = keep;
        return t;
    }
    std::map<std::string, Strings> notes() {
        std::map<std::string, Strings> r;
        for (;;) {
            sv k = next();
            if (k.empty()) throw std::runtime_error("'[[' is never closed");
            if (k == "]]") return r;
            if (next() != "=") throw std::runtime_error("'" + std::string(k) + "' in an annotation has no value");
            auto& v = r[std::string(k)];
            sv t = next();
            if (t != "[") {
                v.emplace_back(t);
                continue;
            }
            for (int depth = 1;;) {
                t = next();
                if (t.empty()) throw std::runtime_error("'[' in an annotation is never closed");
                if (t == "[") ++depth;
                else if (t == "]" && !--depth) break;
                v.emplace_back(t);
            }
        }
    }
    // The items up to the closing parenthesis; first: ")" when there was one too many.
    std::pair<std::string, std::vector<Item>> group(bool inner, std::map<std::string, Strings> dflt = {}) {
        std::vector<Item> out;
        auto open = [&](Item& i) {
            if (next() != "(") throw std::runtime_error("'(' expected after '" + i.text + "'");
            i.kids = group(true, dflt).second;
        };
        for (;;) {
            sv t = next();
            if (t.empty()) {
                if (inner) throw std::runtime_error("'(' is never closed");
                return {"", std::move(out)};
            }
            if (t == ")") return {inner ? "" : ")", std::move(out)};
            if (t == "[[") {
                for (auto& [k, v] : notes()) {
                    if (k.starts_with("*")) { // for everything that follows in this group
                        dflt[k.substr(1)] = v;
                        for (auto& i : out) i.notes.try_emplace(k.substr(1), v);
                    } else if (out.empty()) dflt[k] = v;
                    else out.back().notes[k] = v;
                }
                continue;
            }
            Item i;
            i.notes = dflt;
            if (t == "(") {
                i.kind = Item::Group;
                i.kids = group(true, dflt).second;
            } else if (t == "||") {
                i.kind = Item::Any;
                open(i);
            } else if (t.ends_with("?") && t.find('/') == sv::npos) {
                i.kind = Item::If;
                i.text = t.substr(0, t.size() - 1);
                if (peek() == "(") open(i);
                else {
                    Item w;
                    w.text = next();
                    w.notes = dflt;
                    i.kids.push_back(w);
                }
            } else if (t.ends_with(":") && t.size() > 1 && t.find('/') == sv::npos) {
                i.kind = Item::Label;
                i.text = t.substr(0, t.size() - 1);
            } else {
                i.text = t;
            }
            out.push_back(std::move(i));
        }
    }
};

struct GroupName {
    sv option, flag;
    char dot;      // what a dot in the value becomes; 0: it goes away
    bool of_gentoo; // Gentoo's profiles decide which are on
};
constexpr GroupName groups[] = {
    {"python_abis", "python_targets_python", '_', true},
    {"lua_abis", "lua_targets_lua", '-', true},
    {"ruby_abis", "ruby_targets_ruby", 0, true},
    {"php_abis", "php_targets_php", '-', true},
    {"llvm_abis", "llvm_slot_", '_', true},
    {"postgresql_servers", "postgres_targets_postgres", '_', true},
    {"linguas", "l10n_", '_', true},
    {"video_drivers", "video_cards_", '_', true},
    {"input_drivers", "input_devices_", '_', true},
    {"x86_cpu_features", "cpu_flags_x86_", '_', true},
    {"amd64_cpu_features", "cpu_flags_x86_", '_', true},
    {"arm_cpu_features", "cpu_flags_arm_", '_', true},
    {"libc", "elibc_", '_', true},
};
const GroupName* group_of(sv option) {
    sv g = option.substr(0, option.find(':'));
    for (auto& x : groups)
        if (x.option == g && option.find(':') != sv::npos) return &x;
    return nullptr;
}
std::string arch_name(sv a) { return std::string(a == "armv7" ? "arm" : a == "armv8" ? "arm64" : a); }

// Options that say something this system knows already.
std::optional<bool> settled(sv option, const Target& t) {
    if (option.starts_with("parts:")) return true;
    if (option.starts_with("targets:")) return option.substr(8) == t.chost;
    return {};
}

struct Spec { // one dependency, taken apart
    bool blocker = false;
    std::string cp, slot, repo;               // slot with its colon: ":2", ":=", ":2="
    std::vector<std::pair<std::string, std::string>> versions; // operator, version
    bool any_version = false;                 // joined by | instead of &
    Strings options;
};
Spec take_apart(sv s) {
    Spec r;
    while (s.starts_with("!")) r.blocker = true, s.remove_prefix(1);
    size_t b = std::min(s.find('['), s.size());
    sv head = s.substr(0, b), rest = s.substr(b);
    if (size_t x = head.find("::"); x != sv::npos) r.repo = head.substr(x + 2), head = head.substr(0, x);
    if (size_t x = head.find(':'); x != sv::npos) r.slot = head.substr(x), head = head.substr(0, x);
    if (head.find('/') == sv::npos) throw std::runtime_error("'" + std::string(s) + "' names no package");
    r.cp = head;
    while (!rest.empty()) {
        size_t e = rest.find(']');
        if (rest[0] != '[' || e == sv::npos) throw std::runtime_error("'" + std::string(s) + "' cannot be read");
        sv in = rest.substr(1, e - 1);
        rest.remove_prefix(e + 1);
        if (in.empty()) continue;
        if (in.starts_with(".")) continue; // [.key=value]: a question about metadata
        if (sv("<>=~").find(in[0]) == sv::npos) {
            r.options.emplace_back(in);
            continue;
        }
        while (!in.empty()) {
            size_t c = std::min(in.find_first_of("&|"), in.size());
            sv one = in.substr(0, c);
            if (c < in.size()) r.any_version = in[c] == '|';
            in.remove_prefix(std::min(c + 1, in.size()));
            size_t o = std::min(one.find_first_not_of("<>=~"), one.size());
            r.versions.emplace_back(one.substr(0, o), one.substr(o));
        }
    }
    return r;
}

class Translator {
public:
    Translator(const Origin& o, const Target& t, Strings* notes) : o_(o), t_(t), notes_(notes) {}

    // ---- MYOPTIONS
    void options(const std::vector<Item>& items) {
        collect(items, "", false, false);
        require(items, "", required);
    }
    std::string flag_of(sv option) const {
        auto it = flags_.find(option);
        return it != flags_.end() ? it->second : flag(option, false);
    }
    std::vector<std::pair<std::string, std::string>> list; // option, flag; in order
    Strings required;

    // ---- DEPENDENCIES
    enum Class { Build, Target_, Run, Install, Post, Hint };
    Strings deps(const std::vector<Item>& items, Class c) {
        Strings labels{"build", "run"}, out;
        bool satisfied = false;
        dep_group(items, c, labels, false, out, satisfied);
        return out;
    }
    bool tests = false;

    // Words with conditions around them: licences and downloads.
    Strings plain(const std::vector<Item>& items, const std::function<std::string(const std::string&)>& f) {
        Strings out;
        for (auto& i : items) {
            if (i.kind == Item::Label) continue;
            if (i.kind == Item::Word) {
                if (auto s = f(i.text); !s.empty()) out.push_back(s);
                continue;
            }
            auto in = plain(i.kids, f);
            if (in.empty()) continue;
            if (i.kind == Item::Group) out.insert(out.end(), in.begin(), in.end());
            else if (i.kind == Item::Any) out.push_back("|| ( " + join(in) + " )");
            else wrap(i.text, in, out);
        }
        return out;
    }

private:
    const Origin& o_;
    const Target& t_;
    Strings* notes_;
    StrMap<std::string> flags_;
    std::set<std::string> loose_; // groups of which several can be on somewhere
    StrMap<Strings> of_group_;

    void say(const std::string& s) {
        if (notes_) notes_->push_back(o_.category + "/" + o_.pn + "-" + o_.ver + ": " + s);
    }
    // Puts `in` behind a condition.
    void wrap(sv option, const Strings& in, Strings& out) const {
        bool neg = option.starts_with("!");
        if (neg) option.remove_prefix(1);
        if (auto s = settled(option, t_)) {
            if (*s != neg) out.insert(out.end(), in.begin(), in.end());
            return;
        }
        out.push_back((neg ? "!" : "") + flag_of(option) + "? ( " + join(in) + " )");
    }

    static std::string full(const std::string& prefix, const std::string& w) { return prefix.empty() ? w : prefix + ":" + w; }
    static bool one_only(const Item& i) {
        auto& n = i.note("number-selected");
        return n == "exactly-one" || n == "at-most-one";
    }
    void collect(const std::vector<Item>& items, std::string prefix, bool one, bool counted) {
        for (auto& i : items) {
            if (i.kind == Item::Label) prefix = i.text;
            else if (i.kind == Item::Word) {
                std::string raw = full(prefix, i.text);
                if (raw.starts_with("(") || raw.starts_with("-")) raw = raw.substr(1);
                if (!counted || !one) loose_.insert(prefix);
                if (!flags_.contains(raw)) {
                    flags_[raw] = "";
                    list.emplace_back(raw, "");
                    of_group_[prefix].push_back(raw.substr(prefix.empty() ? 0 : prefix.size() + 1));
                }
            } else {
                bool c = !i.note("number-selected").empty();
                collect(i.kids, prefix, c ? one_only(i) : one, c || counted);
            }
        }
        if (!prefix.empty() || !list.empty())
            for (auto& [raw, f] : list) {
                size_t c = raw.find(':');
                f = flags_[raw] = flag(raw, c != std::string::npos && !loose_.contains(raw.substr(0, c)));
            }
    }
    // The flags directly in a group, conditions left aside.
    void leaves(const std::vector<Item>& items, std::string prefix, Strings& out) const {
        for (auto& i : items) {
            if (i.kind == Item::Label) prefix = i.text;
            else if (i.kind == Item::Word) {
                std::string raw = full(prefix, i.text);
                if (!settled(raw, t_)) out.push_back(flag_of(raw));
            } else leaves(i.kids, prefix, out);
        }
    }
    void require(const std::vector<Item>& items, std::string prefix, Strings& out) {
        for (auto& i : items) {
            if (i.kind == Item::Label) {
                prefix = i.text;
                continue;
            }
            auto needs = i.notes.find("requires");
            if (i.kind == Item::Word) {
                std::string raw = full(prefix, i.text);
                if (needs == i.notes.end() || settled(raw, t_)) continue;
                Strings in;
                std::string group; // [ providers: a b ]
                for (auto& w : needs->second) {
                    if (w == "(" || w == ")") continue;
                    if (w.ends_with(":")) {
                        group = w.substr(0, w.size() - 1);
                        continue;
                    }
                    bool off = w.starts_with("-") || w.starts_with("!");
                    std::string r = full(w.find(':') == std::string::npos ? group : "", w.substr(off));
                    if (!settled(r, t_)) in.push_back((off ? "!" : "") + flag_of(r));
                }
                if (!in.empty()) wrap(raw, in, out);
                continue;
            }
            Strings in;
            if (auto& n = i.note("number-selected"); !n.empty()) {
                Strings f;
                leaves(i.kids, prefix, f);
                if (!f.empty()) in.push_back((n == "exactly-one" ? "^^ ( " : n == "at-most-one" ? "?? ( " : "|| ( ") + join(f) + " )");
            }
            // Notes on a group are on each of its items as well; the count is the group's alone.
            require(i.kids, prefix, in);
            if (in.empty()) continue;
            if (i.kind == Item::If) wrap(i.text, in, out);
            else out.insert(out.end(), in.begin(), in.end());
        }
    }

    static bool wanted(const Strings& labels, Class c) {
        auto has = [&](const char* l) { return std::find(labels.begin(), labels.end(), l) != labels.end(); };
        switch (c) {
        case Build: return has("test") || has("fetch") || (has("build") && !has("run"));
        case Target_: return has("built-against") || (has("build") && has("run"));
        case Run: return has("run");
        case Install: return has("install");
        case Post: return has("post");
        case Hint: return has("suggestion") || has("recommendation");
        }
        return false;
    }
    static bool only_tests(const Strings& labels) {
        return std::all_of(labels.begin(), labels.end(), [](auto& l) { return l == "test" || l == "test-expensive"; });
    }
    // satisfied: something in there is a dependency every system meets.
    void dep_group(const std::vector<Item>& items, Class c, Strings labels, bool any, Strings& out, bool& satisfied) {
        for (auto& i : items) {
            if (i.kind == Item::Label) {
                labels.clear();
                for (size_t b = 0; b <= i.text.size();) {
                    size_t e = std::min(i.text.find_first_of("+,", b), i.text.size());
                    labels.push_back(i.text.substr(b, e - b));
                    b = e + 1;
                }
                continue;
            }
            Strings in;
            if (i.kind == Item::Word) {
                if (!wanted(labels, c)) continue;
                try {
                    if (!spec(i, any, in)) satisfied = true;
                } catch (const std::exception& e) {
                    say(e.what());
                }
            } else {
                bool sat = false;
                dep_group(i.kids, c, labels, i.kind == Item::Any, in, sat);
                if (i.kind == Item::Any) {
                    if (sat) in.clear();
                    if (in.size() > 1) in = {"|| ( " + join(in) + " )"};
                } else if (i.kind == Item::Group) {
                    if (any && in.empty() && sat) satisfied = true;
                    if (any && in.size() > 1) in = {"( " + join(in) + " )"};
                } else {
                    Strings w;
                    if (!in.empty()) wrap(i.text, in, w);
                    in = w;
                }
            }
            // Conditions of a group may hide a label change inside, so tests are told apart at the words.
            if (c == Build && i.kind == Item::Word && !in.empty() && only_tests(labels)) {
                tests = true;
                in = {"test? ( " + join(in) + " )"};
            }
            for (auto& s : in)
                if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
        }
    }

    // Writes one dependency; false when none is needed.
    bool spec(const Item& item, bool any, Strings& out) {
        Spec s = take_apart(item.text);
        std::string pre;
        if (s.blocker) {
            auto& r = item.note("resolution");
            pre = r == "uninstall-blocked-after" ? "!" : "!!";
        }
        auto alternatives = expand(s, t_, pre);
        if (!alternatives) return false;
        // What the options ask for: some parts depend on this package's own flags.
        std::string always;
        std::vector<std::pair<std::string, std::string>> sometimes; // condition, [use]
        auto more = [&](const std::string& u) { always += (always.empty() ? "" : ",") + u; };
        for (auto& o : s.options) use(o, more, sometimes);
        if (s.blocker && !sometimes.empty()) say("'" + item.text + "': conditions on a blocker are left out"), sometimes.clear();
        auto with = [](const std::string& atom, const std::string& u) { return u.empty() ? atom : atom + "[" + u + "]"; };
        std::vector<std::string> alts;
        for (auto& all : *alternatives) {
            Strings v;
            for (size_t k = 0; k < all.size(); ++k) {
                v.push_back(with(all[k], always));
                if (k == 0)
                    for (auto& [cond, u] : sometimes) v.push_back(cond + "? ( " + with(all[k], u) + " )");
            }
            if (alternatives->size() == 1 && !any) {
                out.insert(out.end(), v.begin(), v.end());
                return true;
            }
            alts.push_back(v.size() == 1 ? v[0] : "( " + join(v) + " )");
        }
        if (s.blocker) out.insert(out.end(), alts.begin(), alts.end()); // none of them
        else if (alts.size() == 1 || any) out.insert(out.end(), alts.begin(), alts.end());
        else out.push_back("|| ( " + join(alts) + " )");
        return true;
    }

    template <class F> void use(sv o, F&& always, std::vector<std::pair<std::string, std::string>>& sometimes) {
        bool neg = false, off = false;
        if (o.starts_with("!")) neg = true, o.remove_prefix(1);
        if (o.starts_with("-")) off = true, o.remove_prefix(1);
        char kind = 0, dflt = 0;
        if (o.ends_with("?") || o.ends_with("=")) kind = o.back(), o.remove_suffix(1);
        if (o.ends_with("(+)") || o.ends_with("(-)")) dflt = o[o.size() - 2], o.remove_suffix(3);
        if (o.ends_with("?") || o.ends_with("=")) kind = o.back(), o.remove_suffix(1);
        std::string raw(o);
        if (raw.ends_with(":*")) {
            std::string g = raw.substr(0, raw.size() - 2);
            auto it = of_group_.find(g);
            if (it == of_group_.end()) return;
            for (auto& v : Strings(it->second)) use((neg ? "!" : "") + std::string(off ? "-" : "") + g + ":" + v + (dflt ? std::string("(") + dflt + ")" : "") + (kind ? std::string(1, kind) : ""), always, sometimes);
            return;
        }
        if (settled(raw, t_)) return;
        std::string theirs = flag(raw), mine = flag_of(raw);
        // A package may come from Gentoo and not know the option; then it is taken as it is, unless the recipe says otherwise.
        auto on = [&] { return theirs + (dflt == '-' ? "(-)" : "(+)"); };
        auto not_on = [&] { return "-" + theirs + (dflt == '+' ? "(+)" : "(-)"); };
        if (!kind) return always(off ? not_on() : on());
        if (kind == '?') {
            if (mine == theirs && !off) always(neg ? "!" + theirs + (dflt == '+' ? "(+)" : "(-)") + "?" : on() + "?");
            else sometimes.emplace_back((neg ? "!" : "") + mine, off ? not_on() : on());
            return;
        }
        sometimes.emplace_back((neg ? "!" : "") + mine, on());
        sometimes.emplace_back((neg ? "" : "!") + mine, not_on());
    }

public:
    static std::optional<std::vector<Strings>> expand(const Spec& s, const Target& t, const std::string& pre) {
        std::string cp = s.cp, slot = s.slot;
        auto it = slot.size() > 1 ? t.names.find(cp + slot.substr(0, slot.find_last_not_of("=*") + 1)) : t.names.end();
        if (it == t.names.end()) it = t.names.find(cp);
        if (it == t.names.end()) {
            cp = t.name(cp);
        } else if (t.gentoo) {
            if (it->second == "-") return {};
            cp = it->second;
            if (size_t c = cp.find(':'); c != std::string::npos) { // the slots are others there
                slot = cp.substr(c) == ":" ? "" : cp.substr(c);
                cp.resize(c);
            }
        }
        if (!s.repo.empty()) slot += (slot.empty() ? "::" : "::") + s.repo;
        std::vector<Strings> out;
        Strings all;
        for (auto& [op, v] : s.versions) {
            bool glob = v.ends_with("*");
            std::string w = version(glob ? sv(v).substr(0, v.size() - 1) : sv(v));
            Strings one;
            if (!valid_version(w)) throw std::runtime_error("'" + v + "' is no version");
            if (op == "~>") { // from there up to the next of the part before the last
                std::string up(strip_revision(w));
                up = up.substr(0, up.find('_'));
                size_t dot = up.rfind('.');
                one.push_back(pre + ">=" + cp + "-" + w + slot);
                if (dot != std::string::npos) {
                    up.resize(dot);
                    size_t b = up.rfind('.');
                    b = b == std::string::npos ? 0 : b + 1;
                    up = up.substr(0, b) + std::to_string(std::atoll(up.c_str() + b) + 1);
                    one.push_back(pre + "<" + cp + "-" + up + slot);
                }
            } else {
                one.push_back(pre + op + cp + "-" + w + (glob ? "*" : "") + slot);
            }
            if (s.any_version) out.push_back(one);
            else all.insert(all.end(), one.begin(), one.end());
        }
        if (s.versions.empty()) all.push_back(pre + cp + slot);
        if (!all.empty()) out.push_back(all);
        return out;
    }
};
} // namespace

const std::string& Item::note(const std::string& k) const {
    static const std::string none;
    auto it = notes.find(k);
    return it == notes.end() || it->second.empty() ? none : it->second[0];
}
std::vector<Item> parse(sv text) { return Reader(text).all(); }

std::string version(sv v) {
    std::string r(v), rev;
    if (size_t p = r.rfind("-r"); p != std::string::npos && p + 2 < r.size() && r.find_first_not_of("0123456789", p + 2) == std::string::npos)
        rev = r.substr(p), r.resize(p);
    if (r == "scm") return "9999" + rev;
    if (r.starts_with("scm.")) r = "9999" + r.substr(3);
    if (r.ends_with("-scm")) r.replace(r.size() - 4, 4, ".9999");
    for (const char* s : {"alpha", "beta", "pre", "rc", "p"}) {
        size_t p = r.find(s); // 1.0-beta2 and 1.0beta2 are 1.0_beta2 here
        if (p == std::string::npos || p == 0 || (*s == 'p' && !s[1] && r.compare(p, 3, "pre") == 0) || (s[0] == 'p' && !s[1] && p && std::isalpha(static_cast<unsigned char>(r[p - 1])))) continue;
        if (r[p - 1] == '-') r[p - 1] = '_';
        else if (std::isdigit(static_cast<unsigned char>(r[p - 1])) && (s[1] || (p + 1 < r.size() && std::isdigit(static_cast<unsigned char>(r[p + 1]))))) r.insert(p, "_");
    }
    return r + rev;
}

std::string flag(sv option, bool single) {
    size_t c = option.find(':');
    if (option.starts_with("platform:")) return arch_name(option.substr(9));
    std::string r;
    char dot = '_';
    if (auto* g = group_of(option)) {
        r = g->flag;
        dot = g->dot;
        if (single && g->option == "python_abis") r = "python_single_target_python";
        if (single && g->option == "lua_abis") r = "lua_single_target_lua";
        option.remove_prefix(c + 1);
        if (g->option == "linguas") {
            for (char x : option) r += x == '_' ? '-' : x;
            return r;
        }
        if (g->option == "python_abis" && option == "2.7") return r + "2_7";
    }
    for (char x : option) {
        if (x == '.') {
            if (dot) r += dot;
        } else if (std::isalnum(static_cast<unsigned char>(x)) || x == '+' || x == '-' || x == '@') r += x;
        else r += '_';
    }
    return r;
}

std::string Target::name(sv cp) const {
    if (gentoo)
        if (auto it = names.find(cp); it != names.end() && it->second != "-") return it->second.substr(0, it->second.find(':'));
    if (gentoo && (cp.starts_with("user/") || cp.starts_with("group/"))) return "acct-" + std::string(cp);
    return std::string(cp);
}
void add_names(Target& t, sv table) {
    each_line(table, [&](sv l) {
        auto w = words(l.substr(0, l.find('#')));
        if (w.size() == 2) t.names[std::string(w[0])] = w[1];
        else if (w.size() == 3 && w[0] == "licence") t.licences[std::string(w[1])] = w[2];
    });
}
void add_options(Target& t, sv text) {
    std::string joined;
    auto line = [&] {
        auto w = words(joined);
        if (w.size() > 1 && w[0].find('/') != sv::npos) {
            Target::Default d;
            d.cp = w[0].substr(0, w[0].find_first_of(":["));
            std::string group;
            for (size_t i = 1; i < w.size(); ++i) {
                sv x = w[i];
                if (x.starts_with("(") && x.ends_with(")")) x = x.substr(1, x.size() - 2); // cannot be changed there; here it can
                if (x.ends_with(":")) {
                    group.clear();
                    for (char c : x.substr(0, x.size() - 1)) group += char(std::tolower(static_cast<unsigned char>(c)));
                    continue;
                }
                bool off = x.starts_with("-");
                if (off) x.remove_prefix(1);
                d.options.push_back((off ? "-" : "") + (group.empty() ? "" : group + ":") + std::string(x));
            }
            t.defaults.push_back(std::move(d));
        }
        joined.clear();
    };
    each_line(text, [&](sv l) {
        l = trim(l);
        if (l.starts_with("#")) l = {};
        bool more = l.ends_with("\\");
        if (more) l.remove_suffix(1);
        joined += std::string(l) + " ";
        if (!more) line();
    });
    line();
}

std::optional<Origin> origin(sv path) {
    constexpr sv end = ".exheres-0";
    if (!path.ends_with(end)) return {};
    path.remove_suffix(end.size());
    size_t a = path.rfind('/');
    if (a == sv::npos || a == 0) return {};
    sv file = path.substr(a + 1), dir = path.substr(0, a);
    size_t b = dir.rfind('/');
    if (b == sv::npos || b == 0) return {};
    sv pn = dir.substr(b + 1);
    dir = dir.substr(0, b);
    if (!file.starts_with(pn) || file.size() < pn.size() + 2 || file[pn.size()] != '-') return {};
    return Origin{std::string(dir.substr(dir.rfind('/') + 1)), std::string(pn), std::string(file.substr(pn.size() + 1))};
}

std::vector<std::vector<std::string>> atoms(sv text, const Target& t) {
    Spec s = take_apart(text);
    auto r = Translator::expand(s, t, "");
    if (!r) return {};
    std::string u;
    for (sv o : s.options) {
        bool off = o.starts_with("-");
        if (off) o.remove_prefix(1);
        std::string d;
        if (o.ends_with("(+)") || o.ends_with("(-)")) d = o.substr(o.size() - 3), o.remove_suffix(3);
        if (settled(o, t)) continue;
        u += (u.empty() ? "" : ",") + std::string(off ? "-" : "") + flag(o) + (d.empty() ? "(-)" : d);
    }
    if (!u.empty())
        for (auto& all : *r)
            for (auto& a : all) a += "[" + u + "]";
    return *r;
}

std::string translate(const std::map<std::string, std::string>& raw, const Origin& o, const Target& t, std::vector<std::string>* notes) {
    auto get = [&](const char* k) {
        auto it = raw.find(k);
        return it == raw.end() ? std::string() : it->second;
    };
    Translator tr(o, t, notes);
    tr.options(parse(get("MYOPTIONS")));
    auto dep_items = parse(get("DEPENDENCIES"));
    std::map<std::string, std::string> out;
    auto dep = [&](Translator::Class c) { return join(tr.deps(dep_items, c)); };
    out["BDEPEND"] = dep(Translator::Build);
    out["DEPEND"] = dep(Translator::Target_);
    out["RDEPEND"] = dep(Translator::Run);
    out["IDEPEND"] = dep(Translator::Install);
    out["PDEPEND"] = dep(Translator::Post);
    out["SUGGESTED"] = dep(Translator::Hint);

    // Which flags are on unless somebody says otherwise. Gentoo's profiles know better about everything they have a word for.
    std::string cp = o.category + "/" + o.pn, iuse, opts;
    StrMap<bool> on;
    for (auto& d : t.defaults) {
        bool own = d.cp == cp, all = d.cp == "*/*" || d.cp == o.category + "/*";
        if (!own && !all) continue;
        for (sv x : d.options) {
            bool off = x.starts_with("-");
            if (off) x.remove_prefix(1);
            if (t.gentoo && !own && !x.starts_with("providers:")) continue;
            if (x.ends_with("*")) {
                sv g = x.substr(0, x.size() - 1);
                for (auto& [r, f] : tr.list)
                    if (r.starts_with(g) && (!g.empty() || r.find(':') == std::string::npos)) on[r] = !off;
            } else on[std::string(x)] = !off;
        }
    }
    std::set<std::string> seen;
    for (auto& [r, f] : tr.list) {
        if (auto s = settled(r, t)) {
            opts += (opts.empty() ? "" : " ") + r + (*s ? "=+" : "=-");
            continue;
        }
        opts += (opts.empty() ? "" : " ") + r + "=" + f;
        if (r.starts_with("platform:") || r.starts_with("libc:") || !seen.insert(f).second) continue;
        auto it = on.find(r);
        auto* g = group_of(r);
        bool dflt = it != on.end() && it->second && !(t.gentoo && g && g->of_gentoo);
        iuse += (iuse.empty() ? "" : " ") + std::string(dflt ? "+" : "") + f;
    }
    std::string restrict;
    if (tr.tests) {
        if (seen.insert("test").second) iuse += (iuse.empty() ? "" : " ") + std::string("test");
        restrict = "!test? ( test )";
    }
    out["IUSE"] = iuse;
    out["REQUIRED_USE"] = join(tr.required);

    bool manual = false;
    for (auto& i : parse(get("DOWNLOADS"))) manual = manual || (i.kind == Item::Label && i.text == "manual");
    out["SRC_URI"] = join(tr.plain(parse(get("DOWNLOADS")), [](const std::string& s) { return s; }));
    out["LICENSE"] = join(tr.plain(parse(get("LICENCES")), [&](const std::string& s) {
        auto it = t.licences.find(s);
        return it == t.licences.end() ? s : it->second;
    }));
    for (sv w : words(get("RESTRICT")))
        if (w == "test" || w == "strip" || w == "fetch" || w == "userpriv" || w == "sandbox" || w == "mirror")
            restrict += (restrict.empty() ? "" : " ") + std::string(w);
    if (manual) restrict += (restrict.empty() ? "" : " ") + std::string("fetch");
    out["RESTRICT"] = restrict;
    std::string v = version(o.ver);
    if (raw.contains("FETCH_EXTRA")) out["PROPERTIES"] = "live";
    std::string kw;
    for (sv w : words(get("PLATFORMS"))) {
        size_t s = w.find_first_not_of("~-(");
        if (s == sv::npos || w == "-*") continue;
        std::string k = (w[0] == '~' || w[0] == '-' ? std::string(1, w[0]) : "") + arch_name(w.substr(s, w.find(')') - s));
        if ((" " + kw + " ").find(" " + k + " ") == std::string::npos) kw += (kw.empty() ? "" : " ") + k;
    }
    out["KEYWORDS"] = kw;
    std::string slot(trim(get("SLOT")));
    out["SLOT"] = slot.empty() ? "0" : slot;
    out["DESCRIPTION"] = get("SUMMARY");
    out["HOMEPAGE"] = get("HOMEPAGE");
    std::string phases(trim(get("DEFINED_PHASES")));
    out["DEFINED_PHASES"] = phases.empty() ? "-" : phases;
    out["EAPI"] = "8";
    out["MYOPTIONS"] = opts;
    out["EXHERES"] = o.category + " " + o.pn + " " + o.ver;
    out["_exheres_"] = t.tag;
    std::string text;
    for (auto& [k, val] : out) {
        auto w = words(val);
        if (w.empty()) continue;
        text += k + "=";
        for (size_t i = 0; i < w.size(); ++i) text += (i ? " " : "") + std::string(w[i]);
        text += "\n";
    }
    return text;
}
std::vector<std::string> masks(sv text, const Target& t) {
    Target own; // the packages keep their slots, only the names are changed
    own.gentoo = t.gentoo;
    for (auto& [k, v] : t.names)
        if (v != "-" && k.find(':') == std::string::npos) own.names[k] = v.substr(0, v.find(':'));
    std::vector<std::string> r;
    auto walk = [&](auto&& self, const std::vector<Item>& items) -> void {
        for (auto& i : items) {
            self(self, i.kids);
            if (i.kind != Item::Word || i.text.find('/') == std::string::npos) continue;
            try {
                for (auto& all : atoms(i.text, own))
                    if (all.size() == 1) r.push_back(all[0]);
            } catch (const std::exception&) {} // one bad line does not unmask the others
        }
    };
    walk(walk, parse(text));
    return r;
}
} // namespace rp::exheres
