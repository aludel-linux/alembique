#include "shell.hpp"

#include <algorithm>

namespace rp {
namespace {
bool blank(char c) { return c == ' ' || c == '\t'; }
bool name_char(char c) { return std::isalnum((unsigned char)c) || c == '_'; }
size_t skip(sv t, size_t i); // one quoted or bracketed thing that begins at i

size_t double_quote(sv t, size_t i) {
    for (++i; i < t.size() && t[i] != '"';) {
        if (t[i] == '\\') i += 2;
        else if (t[i] == '`' || (t[i] == '$' && i + 1 < t.size() && (t[i + 1] == '(' || t[i + 1] == '{'))) i = skip(t, i);
        else ++i;
    }
    return std::min(i + 1, t.size());
}
size_t paren(sv t, size_t i) {
    if (i + 1 < t.size() && t[i + 1] == '(') { // arithmetic
        int d = 0;
        for (; i < t.size(); ++i) {
            if (t[i] == '(') ++d;
            if (t[i] == ')' && !--d) return i + 1;
        }
        return t.size();
    }
    ShellScan s(t, i + 1);
    while (!s.done() && s.t[s.i] != ')') s.step();
    return std::min(s.i + 1, t.size());
}
size_t brace(sv t, size_t i) {
    for (++i; i < t.size() && t[i] != '}';) {
        if (t[i] == '\\') i += 2;
        else if (t[i] == '"' || t[i] == '`' || (t[i] == '$' && i + 1 < t.size() && (t[i + 1] == '(' || t[i + 1] == '{'))) i = skip(t, i);
        else ++i;
    }
    return std::min(i + 1, t.size());
}
size_t skip(sv t, size_t i) {
    char c = t[i], n = i + 1 < t.size() ? t[i + 1] : 0;
    if (c == '\\') return std::min(i + 2, t.size());
    if (c == '\'') {
        size_t e = t.find('\'', i + 1);
        return e == sv::npos ? t.size() : e + 1;
    }
    if (c == '"') return double_quote(t, i);
    if (c == '`') {
        for (++i; i < t.size() && t[i] != '`'; ++i)
            if (t[i] == '\\') ++i;
        return std::min(i + 1, t.size());
    }
    if (c == '$' && n == '\'') {
        for (i += 2; i < t.size() && t[i] != '\''; ++i)
            if (t[i] == '\\') ++i;
        return std::min(i + 1, t.size());
    }
    if (c == '$' && n == '"') return double_quote(t, i + 1);
    if (c == '$' && n == '(') return paren(t, i + 1);
    if (c == '$' && n == '{') return brace(t, i + 1);
    if (c == '(') return paren(t, i);
    return i + 1;
}
} // namespace

void ShellScan::step() {
    char c = t[i];
    if (c == '\n') {
        ++i;
        for (auto& h : here)
            while (i < t.size()) {
                size_t e = std::min(t.find('\n', i), t.size());
                sv l = t.substr(i, e - i);
                i = std::min(e + 1, t.size());
                if (h.dash)
                    while (l.starts_with("\t")) l.remove_prefix(1);
                if (l == h.end) break;
            }
        here.clear();
        start = true;
        return;
    }
    if (c == '#' && start) {
        i = std::min(t.find('\n', i), t.size());
        return;
    }
    if (t.substr(i).starts_with("<<<")) {
        i += 3, start = true;
        return;
    }
    if (t.substr(i).starts_with("<<")) {
        i += 2;
        Here h;
        if (i < t.size() && t[i] == '-') h.dash = true, ++i;
        while (i < t.size() && blank(t[i])) ++i;
        for (; i < t.size() && !std::isspace((unsigned char)t[i]) && !sv(";|&<>)").contains(t[i]); ++i) {
            if (t[i] == '\'' || t[i] == '"' || t[i] == '\\') h.quoted = true;
            else h.end += t[i];
        }
        here.push_back(h);
        start = false;
        return;
    }
    i = skip(t, i);
    start = blank(c) || c == ';' || c == '|' || c == '&' || c == '(';
    if (c == '\\' && i <= t.size() && t[i - 1] == '\n') start = true;
}

std::vector<ShellItem> shell_items(sv t) {
    std::vector<ShellItem> r;
    size_t i = 0;
    auto word_at = [&](size_t k) {
        size_t e = k;
        while (e < t.size() && !std::isspace((unsigned char)t[e]) && !sv(";|&()<>").contains(t[e])) ++e;
        return t.substr(k, e - k);
    };
    while (i < t.size()) {
        if (std::isspace((unsigned char)t[i]) || t[i] == ';') {
            ++i;
            continue;
        }
        if (t[i] == '#') {
            i = std::min(t.find('\n', i), t.size());
            continue;
        }
        size_t b = i;
        if (word_at(i) == "function") {
            i += 8;
            while (i < t.size() && blank(t[i])) ++i;
        }
        size_t e = i;
        while (e < t.size() && (name_char(t[e]) || sv("-+.@").contains(t[e])) && !(t[e] == '+' && t.substr(e).starts_with("+="))) ++e;
        std::string name(t.substr(i, e - i));
        size_t p = e;
        while (p < t.size() && blank(t[p])) ++p;
        bool fn = i != b;
        if (p < t.size() && t[p] == '(') {
            size_t q = p + 1;
            while (q < t.size() && blank(t[q])) ++q;
            if (q < t.size() && t[q] == ')') fn = true, p = q + 1;
        }
        if (fn && !name.empty()) {
            while (p < t.size() && std::isspace((unsigned char)t[p])) ++p;
            if (p < t.size() && t[p] == '{') {
                ShellScan s(t, p + 1);
                int depth = 1;
                size_t end = t.size();
                while (!s.done()) {
                    char c = t[s.i], n = s.i + 1 < t.size() ? t[s.i + 1] : '\n';
                    if (s.start && c == '{' && std::isspace((unsigned char)n)) ++depth;
                    if (s.start && c == '}' && (std::isspace((unsigned char)n) || sv(";)&|>").contains(n)) && !--depth) {
                        end = s.i;
                        break;
                    }
                    s.step();
                }
                r.push_back({ShellItem::Function, name, std::string(t.substr(p + 1, end - p - 1))});
                i = std::min(end + 1, t.size());
                continue;
            }
        }
        i = b;
        sv after = t.substr(e);
        bool assign = b + name.size() == e && !name.empty() && !std::isdigit((unsigned char)name[0]) && std::all_of(name.begin(), name.end(), name_char) &&
                      (after.starts_with("=") || after.starts_with("+=") || after.starts_with("["));
        ShellScan s(t, i);
        int depth = 0;
        while (!s.done()) {
            char c = t[s.i];
            if (s.start && !assign) {
                sv w = word_at(s.i);
                if (w == "if" || w == "for" || w == "while" || w == "until" || w == "case" || w == "select") ++depth;
                if (w == "fi" || w == "done" || w == "esac") --depth;
            }
            if (depth <= 0 && (c == '\n' || (c == ';' && assign))) break;
            if (c == '#' && s.start && assign) break;
            s.step();
        }
        // The text of here-documents belongs to the command.
        size_t end = s.i;
        if (!s.here.empty() && !s.done()) s.step(), end = s.i;
        r.push_back({assign ? ShellItem::Assign : ShellItem::Other, name, std::string(trim(t.substr(b, end - b)))});
        i = std::max(end, b + 1);
    }
    return r;
}

std::vector<std::string> shell_names(sv t) {
    std::vector<std::string> r;
    for (size_t i = 0; i + 1 < t.size(); ++i) {
        if (t[i] == '\\') {
            ++i;
            continue;
        }
        if (t[i] != '$') continue;
        size_t b = i + 1;
        if (t[b] == '{') {
            ++b;
            while (b < t.size() && (t[b] == '#' || t[b] == '!')) ++b;
        }
        size_t e = b;
        while (e < t.size() && name_char(t[e])) ++e;
        if (e > b && !std::isdigit((unsigned char)t[b])) r.emplace_back(t.substr(b, e - b));
    }
    std::sort(r.begin(), r.end());
    r.erase(std::unique(r.begin(), r.end()), r.end());
    return r;
}
bool shell_uses(sv t, sv name) {
    auto v = shell_names(t);
    return std::binary_search(v.begin(), v.end(), std::string(name));
}
} // namespace rp
