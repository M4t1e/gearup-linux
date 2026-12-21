#include "json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace gearup {

namespace {

constexpr int kMaxJsonDepth = 128;

class Parser {
public:
    explicit Parser(std::string_view src) : src_(src) {}

    std::optional<JsonValue> parse_root(std::string* err) {
        skip_ws();
        auto val = parse_value(0, err);
        if (!val) return std::nullopt;
        skip_ws();
        if (pos_ != src_.size()) {
            set_err(err, "trailing data after JSON value");
            return std::nullopt;
        }
        return val;
    }

private:
    std::string_view src_;
    std::size_t pos_ = 0;

    void set_err(std::string* err, const char* msg) {
        if (err) {
            *err = std::string(msg) + " at offset " + std::to_string(pos_);
        }
    }

    void skip_ws() noexcept {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool consume(std::string_view lit) noexcept {
        if (src_.substr(pos_, lit.size()) == lit) {
            pos_ += lit.size();
            return true;
        }
        return false;
    }

    std::optional<JsonValue> parse_value(int depth, std::string* err) {
        if (depth > kMaxJsonDepth) {
            set_err(err, "JSON nesting too deep");
            return std::nullopt;
        }
        skip_ws();
        if (pos_ >= src_.size()) {
            set_err(err, "unexpected end of input");
            return std::nullopt;
        }
        char c = src_[pos_];
        if (c == '{') return parse_object(depth + 1, err);
        if (c == '[') return parse_array(depth + 1, err);
        if (c == '"') {
            auto s = parse_string(err);
            if (!s) return std::nullopt;
            return JsonValue(std::move(*s));
        }
        if (c == 't') {
            if (consume("true")) return JsonValue(true);
            set_err(err, "invalid token");
            return std::nullopt;
        }
        if (c == 'f') {
            if (consume("false")) return JsonValue(false);
            set_err(err, "invalid token");
            return std::nullopt;
        }
        if (c == 'n') {
            if (consume("null")) return JsonValue(nullptr);
            set_err(err, "invalid token");
            return std::nullopt;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(err);
        }
        set_err(err, "unexpected character");
        return std::nullopt;
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parse_hex4(uint32_t& out) noexcept {
        if (pos_ + 4 > src_.size()) return false;
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        out = val;
        return true;
    }

    std::optional<std::string> parse_string(std::string* err) {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            set_err(err, "expected '\"'");
            return std::nullopt;
        }
        ++pos_;
        std::string out;
        while (pos_ < src_.size()) {
            unsigned char c = static_cast<unsigned char>(src_[pos_++]);
            if (c == '"') return out;
            if (c < 0x20) {
                set_err(err, "unescaped control character in string");
                return std::nullopt;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= src_.size()) {
                set_err(err, "unterminated escape");
                return std::nullopt;
            }
            char esc = src_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) {
                        set_err(err, "invalid \\uXXXX escape");
                        return std::nullopt;
                    }
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!parse_hex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                                set_err(err, "invalid UTF-16 surrogate pair");
                                return std::nullopt;
                            }
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    set_err(err, "unknown escape sequence");
                    return std::nullopt;
            }
        }
        set_err(err, "unterminated string");
        return std::nullopt;
    }

    std::optional<JsonValue> parse_number(std::string* err) {
        std::size_t start = pos_;
        bool is_float = false;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) {
            set_err(err, "invalid number");
            return std::nullopt;
        }
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            set_err(err, "invalid number");
            return std::nullopt;
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                set_err(err, "invalid fraction");
                return std::nullopt;
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                set_err(err, "invalid exponent");
                return std::nullopt;
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        const char* first = src_.data() + start;
        const char* last = src_.data() + pos_;
        if (!is_float) {
            int64_t val = 0;
            auto [ptr, ec] = std::from_chars(first, last, val);
            if (ec == std::errc{} && ptr == last) {
                return JsonValue(val);
            }
        }
        double d = 0.0;
        auto [ptr, ec] = std::from_chars(first, last, d);
        if (ec != std::errc{} || ptr != last || !std::isfinite(d)) {
            set_err(err, "number out of range");
            return std::nullopt;
        }
        return JsonValue(d);
    }

    std::optional<JsonValue> parse_array(int depth, std::string* err) {
        ++pos_;  // '['
        JsonValue::Array arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return JsonValue(std::move(arr));
        }
        while (true) {
            auto elem = parse_value(depth, err);
            if (!elem) return std::nullopt;
            arr.push_back(std::move(*elem));
            skip_ws();
            if (pos_ >= src_.size()) {
                set_err(err, "unterminated array");
                return std::nullopt;
            }
            if (src_[pos_] == ']') {
                ++pos_;
                return JsonValue(std::move(arr));
            }
            if (src_[pos_] != ',') {
                set_err(err, "expected ',' or ']' in array");
                return std::nullopt;
            }
            ++pos_;
        }
    }

    std::optional<JsonValue> parse_object(int depth, std::string* err) {
        ++pos_;  // '{'
        JsonValue::Object obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return JsonValue(std::move(obj));
        }
        while (true) {
            skip_ws();
            auto key = parse_string(err);
            if (!key) return std::nullopt;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                set_err(err, "expected ':' after object key");
                return std::nullopt;
            }
            ++pos_;
            auto val = parse_value(depth, err);
            if (!val) return std::nullopt;
            obj.insert_or_assign(std::move(*key), std::move(*val));
            skip_ws();
            if (pos_ >= src_.size()) {
                set_err(err, "unterminated object");
                return std::nullopt;
            }
            if (src_[pos_] == '}') {
                ++pos_;
                return JsonValue(std::move(obj));
            }
            if (src_[pos_] != ',') {
                set_err(err, "expected ',' or '}' in object");
                return std::nullopt;
            }
            ++pos_;
        }
    }
};

void escape_string(const std::string& s, std::string& out) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void dump_impl(const JsonValue& v, int indent, int level, std::string& out) {
    if (v.is_null()) {
        out += "null";
    } else if (v.is_bool()) {
        out += v.as_bool() ? "true" : "false";
    } else if (v.is_int()) {
        out += std::to_string(v.as_int());
    } else if (v.is_double()) {
        double d = v.as_double();
        if (!std::isfinite(d)) {
            out += "null";
        } else {
            char buf[64];
            auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), d);
            if (ec == std::errc{}) {
                out.append(buf, static_cast<std::size_t>(ptr - buf));
            } else {
                out += "null";
            }
        }
    } else if (v.is_string()) {
        escape_string(v.as_string(), out);
    } else if (v.is_array()) {
        const auto& arr = v.as_array();
        if (arr.empty()) {
            out += "[]";
            return;
        }
        out.push_back('[');
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (indent >= 0) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>((level + 1) * indent), ' ');
            }
            dump_impl(arr[i], indent, level + 1, out);
        }
        if (indent >= 0) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(level * indent), ' ');
        }
        out.push_back(']');
    } else if (v.is_object()) {
        const auto& obj = v.as_object();
        if (obj.empty()) {
            out += "{}";
            return;
        }
        out.push_back('{');
        bool first = true;
        for (const auto& [k, val] : obj) {
            if (!first) out.push_back(',');
            first = false;
            if (indent >= 0) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>((level + 1) * indent), ' ');
            }
            escape_string(k, out);
            out.push_back(':');
            if (indent >= 0) out.push_back(' ');
            dump_impl(val, indent, level + 1, out);
        }
        if (indent >= 0) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(level * indent), ' ');
        }
        out.push_back('}');
    }
}

}  // namespace

bool JsonValue::as_bool(bool fallback) const noexcept {
    if (auto* b = std::get_if<bool>(&value_)) return *b;
    if (auto* i = std::get_if<int64_t>(&value_)) return *i != 0;
    return fallback;
}

int64_t JsonValue::as_int(int64_t fallback) const noexcept {
    if (auto* i = std::get_if<int64_t>(&value_)) return *i;
    if (auto* d = std::get_if<double>(&value_)) return static_cast<int64_t>(*d);
    if (auto* b = std::get_if<bool>(&value_)) return *b ? 1 : 0;
    if (auto* s = std::get_if<std::string>(&value_)) {
        if (s->empty()) return fallback;
        int64_t v = 0;
        auto [ptr, ec] = std::from_chars(s->data(), s->data() + s->size(), v);
        if (ec == std::errc{} && ptr == s->data() + s->size()) return v;
    }
    return fallback;
}

double JsonValue::as_double(double fallback) const noexcept {
    if (auto* d = std::get_if<double>(&value_)) return *d;
    if (auto* i = std::get_if<int64_t>(&value_)) return static_cast<double>(*i);
    return fallback;
}

std::string JsonValue::as_string(std::string fallback) const {
    if (auto* s = std::get_if<std::string>(&value_)) return *s;
    if (auto* i = std::get_if<int64_t>(&value_)) return std::to_string(*i);
    if (auto* b = std::get_if<bool>(&value_)) return *b ? "true" : "false";
    return fallback;
}

const JsonValue::Array& JsonValue::as_array() const {
    if (auto* a = std::get_if<Array>(&value_)) return *a;
    throw std::runtime_error("JsonValue is not an array");
}

JsonValue::Array& JsonValue::as_array() {
    if (auto* a = std::get_if<Array>(&value_)) return *a;
    throw std::runtime_error("JsonValue is not an array");
}

const JsonValue::Object& JsonValue::as_object() const {
    if (auto* o = std::get_if<Object>(&value_)) return *o;
    throw std::runtime_error("JsonValue is not an object");
}

JsonValue::Object& JsonValue::as_object() {
    if (auto* o = std::get_if<Object>(&value_)) return *o;
    throw std::runtime_error("JsonValue is not an object");
}

bool JsonValue::contains(std::string_view key) const noexcept {
    return find(key) != nullptr;
}

const JsonValue* JsonValue::find(std::string_view key) const noexcept {
    auto* o = std::get_if<Object>(&value_);
    if (!o) return nullptr;
    auto it = o->find(key);
    if (it == o->end()) return nullptr;
    return &it->second;
}

JsonValue& JsonValue::operator[](const std::string& key) {
    if (!is_object()) {
        value_ = Object{};
    }
    return std::get<Object>(value_)[key];
}

std::string JsonValue::dump(int indent) const {
    std::string out;
    dump_impl(*this, indent, 0, out);
    return out;
}

std::optional<JsonValue> JsonValue::parse(std::string_view text, std::string* err) {
    Parser parser(text);
    return parser.parse_root(err);
}

}  // namespace gearup
