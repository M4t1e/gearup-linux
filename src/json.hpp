#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace gearup {

class JsonValue {
public:
    using Object = std::map<std::string, JsonValue, std::less<>>;
    using Array = std::vector<JsonValue>;
    using Storage = std::variant<std::nullptr_t, bool, int64_t, double, std::string, Array, Object>;

    JsonValue() : value_(nullptr) {}
    JsonValue(std::nullptr_t) : value_(nullptr) {}
    JsonValue(bool b) : value_(b) {}
    JsonValue(int v) : value_(static_cast<int64_t>(v)) {}
    JsonValue(int64_t v) : value_(v) {}
    JsonValue(uint32_t v) : value_(static_cast<int64_t>(v)) {}
    JsonValue(double v) : value_(v) {}
    JsonValue(const char* s) : value_(std::string(s ? s : "")) {}
    JsonValue(std::string s) : value_(std::move(s)) {}
    JsonValue(std::string_view s) : value_(std::string(s)) {}
    JsonValue(Array a) : value_(std::move(a)) {}
    JsonValue(Object o) : value_(std::move(o)) {}

    static JsonValue object() { return JsonValue(Object{}); }
    static JsonValue array() { return JsonValue(Array{}); }

    bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(value_); }
    bool is_bool() const noexcept { return std::holds_alternative<bool>(value_); }
    bool is_int() const noexcept { return std::holds_alternative<int64_t>(value_); }
    bool is_double() const noexcept { return std::holds_alternative<double>(value_); }
    bool is_number() const noexcept { return is_int() || is_double(); }
    bool is_string() const noexcept { return std::holds_alternative<std::string>(value_); }
    bool is_array() const noexcept { return std::holds_alternative<Array>(value_); }
    bool is_object() const noexcept { return std::holds_alternative<Object>(value_); }

    bool as_bool(bool fallback = false) const noexcept;
    int64_t as_int(int64_t fallback = 0) const noexcept;
    double as_double(double fallback = 0.0) const noexcept;
    std::string as_string(std::string fallback = "") const;

    const Array& as_array() const;
    Array& as_array();
    const Object& as_object() const;
    Object& as_object();

    bool contains(std::string_view key) const noexcept;
    const JsonValue* find(std::string_view key) const noexcept;
    JsonValue& operator[](const std::string& key);

    std::string dump(int indent = -1) const;

    static std::optional<JsonValue> parse(std::string_view text, std::string* err = nullptr);

private:
    Storage value_;
};

}  // namespace gearup
