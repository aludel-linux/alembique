#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rp {
using sv = std::string_view;

struct SvHash {
    using is_transparent = void;
    size_t operator()(sv s) const { return std::hash<sv>{}(s); }
};
template <class V> using StrMap = std::unordered_map<std::string, V, SvHash, std::equal_to<>>;
using StrSet = std::unordered_set<std::string, SvHash, std::equal_to<>>;

// Splits on any whitespace, skipping empty fields.
template <class F> void each_word(sv s, F&& f) {
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
        size_t b = i;
        while (i < s.size() && !(s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
        if (i > b) f(s.substr(b, i - b));
    }
}
inline std::vector<sv> words(sv s) {
    std::vector<sv> r;
    each_word(s, [&](sv w) { r.push_back(w); });
    return r;
}
template <class F> void each_line(sv s, F&& f) {
    while (!s.empty()) {
        size_t n = s.find('\n');
        f(s.substr(0, n));
        if (n == sv::npos) break;
        s.remove_prefix(n + 1);
    }
}
inline sv trim(sv s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == sv::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::optional<std::string> read_file(const std::string& path);
// Names in a directory, sorted; dotfiles are left out.
std::vector<std::string> list_dir(const std::string& path);
bool is_dir(const std::string& path);
const char* exheres_script(); // the text of sh/exheres.bash
} // namespace rp
