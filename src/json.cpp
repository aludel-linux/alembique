#include "json.hpp"

namespace rp {
Json Json::str(std::string s) {
    Json j;
    j.kind = String, j.text = std::move(s);
    return j;
}
Json Json::array(std::vector<Json> v) {
    Json j;
    j.kind = Array, j.items = std::move(v);
    return j;
}
namespace {
struct Reader {
    sv s;
    size_t i = 0;
    bool ok = true;
    void space() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }
    bool eat(char c) {
        space();
        if (i < s.size() && s[i] == c) return ++i, true;
        return false;
    }
    std::string string() {
        std::string r;
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c != '\\' || i >= s.size()) {
                r += c;
                continue;
            }
            c = s[i++];
            if (c == 'u' && i + 4 <= s.size()) {
                auto unit = [&] {
                    unsigned v = std::stoul("0" + std::string(s.substr(i, 4)), nullptr, 16);
                    i += 4;
                    return v;
                };
                unsigned v = unit();
                if (v >= 0xD800 && v < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                    i += 2;
                    v = 0x10000 + ((v - 0xD800) << 10) + (unit() - 0xDC00);
                }
                if (v < 0x80) r += char(v);
                else if (v < 0x800) r += char(0xC0 | v >> 6), r += char(0x80 | (v & 63));
                else if (v < 0x10000) r += char(0xE0 | v >> 12), r += char(0x80 | (v >> 6 & 63)), r += char(0x80 | (v & 63));
                else r += char(0xF0 | v >> 18), r += char(0x80 | (v >> 12 & 63)), r += char(0x80 | (v >> 6 & 63)), r += char(0x80 | (v & 63));
            } else {
                r += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
            }
        }
        if (i >= s.size()) ok = false;
        else ++i;
        return r;
    }
    Json value(int depth = 0) {
        Json j;
        if (depth > 64) return ok = false, j;
        space();
        if (eat('{')) {
            j.kind = Json::Object;
            if (eat('}')) return j;
            do {
                if (!eat('"')) return ok = false, j;
                std::string k = string();
                if (!eat(':')) return ok = false, j;
                j.members[k] = value(depth + 1);
            } while (ok && eat(','));
            if (!eat('}')) ok = false;
        } else if (eat('[')) {
            j.kind = Json::Array;
            if (eat(']')) return j;
            do j.items.push_back(value(depth + 1));
            while (ok && eat(','));
            if (!eat(']')) ok = false;
        } else if (eat('"')) {
            j.kind = Json::String, j.text = string();
        } else {
            size_t b = i;
            while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '-' || s[i] == '+' || s[i] == '.')) ++i;
            j.text = s.substr(b, i - b);
            j.kind = j.text == "null" ? Json::Null : j.text == "true" || j.text == "false" ? Json::Bool : Json::Number;
            if (j.text.empty()) ok = false;
        }
        return j;
    }
};
std::string quoted(const std::string& s) {
    std::string r = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') r += '\\', r += char(c);
        else if (c == '\n') r += "\\n";
        else if (c == '\t') r += "\\t";
        else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            r += b;
        } else r += char(c);
    }
    return r + '"';
}
} // namespace
std::optional<Json> Json::parse(sv s) {
    Reader r{s};
    Json j = r.value();
    r.space();
    if (!r.ok || r.i != s.size()) return {};
    return j;
}
std::string Json::dump() const {
    std::string r;
    switch (kind) {
    case Null: return "null";
    case Bool:
    case Number: return text;
    case String: return quoted(text);
    case Array:
        for (auto& v : items) r += (r.empty() ? "" : ", ") + v.dump();
        return "[" + r + "]";
    case Object:
        for (auto& [k, v] : members) r += (r.empty() ? "" : ", ") + quoted(k) + ": " + v.dump();
        return "{" + r + "}";
    }
    return r;
}
} // namespace rp
