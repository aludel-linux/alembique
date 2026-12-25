#include "atom.hpp"

#include "version.hpp"

namespace rp {
bool glob_match(sv p, sv s) {
    size_t i = 0, j = 0, star = sv::npos, mark = 0;
    while (j < s.size()) {
        if (i < p.size() && p[i] == '*') {
            star = i++;
            mark = j;
        } else if (i < p.size() && p[i] == s[j]) {
            ++i, ++j;
        } else if (star != sv::npos) {
            i = star + 1;
            j = ++mark;
        } else {
            return false;
        }
    }
    while (i < p.size() && p[i] == '*') ++i;
    return i == p.size();
}

std::optional<Atom> parse_atom(sv s, bool config) {
    Atom a;
    if (s.starts_with("!!")) {
        a.blocker = 2;
        s.remove_prefix(2);
    } else if (s.starts_with("!")) {
        a.blocker = 1;
        s.remove_prefix(1);
    }
    auto op = [&](sv t, Atom::Op o) {
        if (a.op != Atom::Any || !s.starts_with(t)) return;
        a.op = o;
        s.remove_prefix(t.size());
    };
    op(">=", Atom::Ge);
    op("<=", Atom::Le);
    op(">", Atom::Gt);
    op("<", Atom::Lt);
    op("=", Atom::Eq);
    op("~", Atom::Tilde);

    if (size_t b = s.find('['); b != sv::npos) {
        if (s.back() != ']') return {};
        sv u = s.substr(b + 1, s.size() - b - 2);
        s = s.substr(0, b);
        while (!u.empty()) {
            size_t c = u.find(',');
            sv t = u.substr(0, c);
            u = c == sv::npos ? sv{} : u.substr(c + 1);
            UseDep d;
            bool neg = false, minus = false;
            if (t.starts_with("!")) neg = true, t.remove_prefix(1);
            else if (t.starts_with("-")) minus = true, t.remove_prefix(1);
            char tail = 0;
            if (t.ends_with("?") || t.ends_with("=")) tail = t.back(), t.remove_suffix(1);
            if (t.ends_with("(+)") || t.ends_with("(-)")) d.dflt = t[t.size() - 2], t.remove_suffix(3);
            if (t.empty() || (minus && tail) || (neg && !tail)) return {};
            d.kind = tail == '?'   ? (neg ? UseDep::IfOff : UseDep::IfOn)
                     : tail == '=' ? (neg ? UseDep::Opposite : UseDep::Same)
                     : minus       ? UseDep::Off
                                   : UseDep::On;
            d.flag = t;
            a.use.push_back(std::move(d));
        }
    }
    if (size_t r = s.find("::"); r != sv::npos) {
        a.repo = s.substr(r + 2);
        s = s.substr(0, r);
        if (a.repo.empty()) return {};
    }
    if (size_t c = s.find(':'); c != sv::npos) {
        sv t = s.substr(c + 1);
        s = s.substr(0, c);
        if (t.empty()) return {};
        if (t.back() == '=' || t == "*") a.slot_op = t.back(), t.remove_suffix(1);
        size_t sl = t.find('/');
        a.slot = t.substr(0, sl);
        if (sl != sv::npos) a.subslot = t.substr(sl + 1);
    }
    if (a.op != Atom::Any) {
        if (s.ends_with("*")) {
            if (a.op != Atom::Eq) return {};
            a.op = Atom::EqGlob;
            s.remove_suffix(1);
        }
        auto pv = split_pf(s);
        if (!pv && a.op == Atom::EqGlob && s.ends_with(".")) pv = split_pf(s.substr(0, s.size() - 1));
        if (!pv) return {};
        a.version = pv->second;
        s = pv->first;
    }
    size_t slash = s.find('/');
    if (slash == sv::npos || slash == 0 || slash + 1 == s.size()) return {};
    for (char c : s) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                  c == '_' || c == '+' || c == '.' || c == '/' || (config && c == '*');
        if (!ok) return {};
        if (c == '*') a.wildcard = true;
    }
    if (s.find('/', slash + 1) != sv::npos) return {};
    a.cp = s;
    return a;
}

std::string Atom::str() const {
    static constexpr sv ops[] = {"", "=", "=", "~", "<", "<=", ">", ">="};
    std::string r(blocker, '!');
    r += ops[op];
    r += cp;
    if (op != Any) r += "-" + version;
    if (op == EqGlob) r += '*';
    if (!slot.empty() || slot_op) {
        r += ":" + slot;
        if (!subslot.empty()) r += "/" + subslot;
        if (slot_op) r += slot_op;
    }
    if (!repo.empty()) r += "::" + repo;
    if (!use.empty()) {
        r += '[';
        for (size_t i = 0; i < use.size(); ++i) {
            auto& u = use[i];
            if (i) r += ',';
            if (u.kind == UseDep::Off) r += '-';
            if (u.kind == UseDep::IfOff || u.kind == UseDep::Opposite) r += '!';
            r += u.flag;
            if (u.dflt) r += std::string("(") + u.dflt + ")";
            if (u.kind == UseDep::IfOn || u.kind == UseDep::IfOff) r += '?';
            if (u.kind == UseDep::Same || u.kind == UseDep::Opposite) r += '=';
        }
        r += ']';
    }
    return r;
}

bool Atom::matches_cp(sv o) const {
    if (!wildcard) return cp == o;
    size_t a = cp.find('/'), b = o.find('/');
    return glob_match(sv(cp).substr(0, a), o.substr(0, b)) && glob_match(sv(cp).substr(a + 1), o.substr(b + 1));
}

bool Atom::matches_version(sv v) const {
    switch (op) {
    case Any: return true;
    case Eq: return vercmp(v, version) == 0;
    case Tilde: return vercmp(strip_revision(v), strip_revision(version)) == 0;
    case Lt: return vercmp(v, version) < 0;
    case Le: return vercmp(v, version) <= 0;
    case Gt: return vercmp(v, version) > 0;
    case Ge: return vercmp(v, version) >= 0;
    case EqGlob: {
        // =1.2* takes 1.2, 1.2.3 and 1.2_p1, but not 1.20.
        if (!v.starts_with(version)) return false;
        if (v.size() == version.size()) return true;
        char l = version.back(), n = v[version.size()];
        bool ld = l >= '0' && l <= '9', nd = n >= '0' && n <= '9';
        return ld != nd;
    }
    }
    return false;
}

bool Atom::matches_slot(sv s, sv sub) const {
    if (!slot.empty() && slot != s) return false;
    return subslot.empty() || subslot == sub;
}
} // namespace rp
