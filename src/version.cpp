#include "version.hpp"

#include <algorithm>

namespace rp {
namespace {
bool dig(char c) { return c >= '0' && c <= '9'; }

sv take_digits(sv& s) {
    size_t n = 0;
    while (n < s.size() && dig(s[n])) ++n;
    sv r = s.substr(0, n);
    s.remove_prefix(n);
    return r;
}
int sign(int x) { return (x > 0) - (x < 0); }

int cmp_int(sv a, sv b) {
    while (!a.empty() && a[0] == '0') a.remove_prefix(1);
    while (!b.empty() && b[0] == '0') b.remove_prefix(1);
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return sign(a.compare(b));
}

// Any component but the first: with a leading zero it compares as a fraction.
int cmp_component(sv a, sv b) {
    if ((!a.empty() && a[0] == '0') || (!b.empty() && b[0] == '0')) {
        while (!a.empty() && a.back() == '0') a.remove_suffix(1);
        while (!b.empty() && b.back() == '0') b.remove_suffix(1);
        return sign(a.compare(b));
    }
    return cmp_int(a, b);
}

// alpha < beta < pre < rc < (nothing) < p
int take_suffix(sv& s, sv& num) {
    static constexpr std::pair<sv, int> names[] = {
        {"_alpha", 0}, {"_beta", 1}, {"_pre", 2}, {"_rc", 3}, {"_p", 5}};
    num = {};
    for (auto [n, rank] : names)
        if (s.starts_with(n)) {
            s.remove_prefix(n.size());
            num = take_digits(s);
            return rank;
        }
    return 4;
}
} // namespace

bool valid_version(sv s) {
    if (take_digits(s).empty()) return false;
    while (!s.empty() && s[0] == '.') {
        s.remove_prefix(1);
        if (take_digits(s).empty()) return false;
    }
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s.remove_prefix(1);
    sv num;
    while (!s.empty() && s[0] == '_')
        if (take_suffix(s, num) == 4) return false;
    if (s.starts_with("-r")) {
        s.remove_prefix(2);
        if (take_digits(s).empty()) return false;
    }
    return s.empty();
}

int vercmp(sv a, sv b) {
    if (a == b) return 0;
    if (int c = cmp_int(take_digits(a), take_digits(b))) return c;
    for (;;) {
        bool da = !a.empty() && a[0] == '.', db = !b.empty() && b[0] == '.';
        if (da != db) return da ? 1 : -1;
        if (!da) break;
        a.remove_prefix(1);
        b.remove_prefix(1);
        if (int c = cmp_component(take_digits(a), take_digits(b))) return c;
    }
    auto letter = [](sv& s) {
        char c = 0;
        if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') {
            c = s[0];
            s.remove_prefix(1);
        }
        return c;
    };
    char la = letter(a), lb = letter(b);
    if (la != lb) return la < lb ? -1 : 1;
    for (;;) {
        sv na, nb;
        int ra = take_suffix(a, na), rb = take_suffix(b, nb);
        if (ra != rb) return ra < rb ? -1 : 1;
        if (ra == 4) break;
        if (int c = cmp_int(na, nb)) return c;
    }
    auto rev = [](sv s) { return s.starts_with("-r") ? s.substr(2) : sv{}; };
    return cmp_int(rev(a), rev(b));
}

sv strip_revision(sv v) {
    size_t p = v.rfind("-r");
    return p == sv::npos ? v : v.substr(0, p);
}

std::optional<std::pair<sv, sv>> split_pf(sv pf) {
    // The version starts after the last hyphen, or the last but one with -rN.
    size_t p = pf.rfind('-');
    if (p == sv::npos || p == 0) return {};
    if (p + 2 < pf.size() && pf[p + 1] == 'r' && dig(pf[p + 2])) {
        size_t q = pf.rfind('-', p - 1);
        if (q != sv::npos && q > 0 && valid_version(pf.substr(q + 1)))
            return std::pair{pf.substr(0, q), pf.substr(q + 1)};
    }
    if (valid_version(pf.substr(p + 1))) return std::pair{pf.substr(0, p), pf.substr(p + 1)};
    return {};
}
} // namespace rp
