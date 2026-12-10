#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace dlcore::json {

struct Value;
using Array = std::vector<Value>;
using Object = std::map<std::string, Value, std::less<>>;

struct Value {
    using Storage = std::variant<
        std::nullptr_t,
        bool,
        std::int64_t,
        std::uint64_t,
        double,
        std::string,
        Array,
        Object>;

    Storage data{nullptr};

    Value() = default;
    Value(std::nullptr_t) : data(nullptr) {}
    Value(bool v) : data(v) {}
    Value(std::int64_t v) : data(v) {}
    Value(std::uint64_t v) : data(v) {}
    Value(int v) : data(static_cast<std::int64_t>(v)) {}
    Value(double v) : data(v) {}
    Value(std::string v) : data(std::move(v)) {}
    Value(std::string_view v) : data(std::string(v)) {}
    Value(const char* v) : data(std::string(v)) {}
    Value(Array v) : data(std::move(v)) {}
    Value(Object v) : data(std::move(v)) {}

    [[nodiscard]] bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(data); }
    [[nodiscard]] bool is_bool() const noexcept { return std::holds_alternative<bool>(data); }
    [[nodiscard]] bool is_string() const noexcept { return std::holds_alternative<std::string>(data); }
    [[nodiscard]] bool is_array() const noexcept { return std::holds_alternative<Array>(data); }
    [[nodiscard]] bool is_object() const noexcept { return std::holds_alternative<Object>(data); }

    [[nodiscard]] const Value* get(std::string_view key) const noexcept {
        if (const auto* obj = std::get_if<Object>(&data)) {
            if (const auto it = obj->find(key); it != obj->end()) {
                return &it->second;
            }
        }
        return nullptr;
    }

    [[nodiscard]] std::optional<std::string_view> as_string() const noexcept {
        if (const auto* s = std::get_if<std::string>(&data)) return std::string_view(*s);
        return std::nullopt;
    }

    [[nodiscard]] std::optional<bool> as_bool() const noexcept {
        if (const auto* b = std::get_if<bool>(&data)) return *b;
        return std::nullopt;
    }

    // The integer accessors return nullopt for a number outside the target type (and for
    // NaN): a double such as 1e30 cannot be converted (undefined behaviour), and a
    // uint64 above INT64_MAX must not wrap to a negative int64. A double in range is
    // truncated toward zero.
    [[nodiscard]] std::optional<std::int64_t> as_i64() const noexcept {
        if (const auto* v = std::get_if<std::int64_t>(&data)) return *v;
        if (const auto* v = std::get_if<std::uint64_t>(&data)) {
            if (*v > static_cast<std::uint64_t>(INT64_MAX)) return std::nullopt;
            return static_cast<std::int64_t>(*v);
        }
        if (const auto* v = std::get_if<double>(&data);
            v && *v >= -9223372036854775808.0 && *v < 9223372036854775808.0) {
            return static_cast<std::int64_t>(*v);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<std::uint64_t> as_u64() const noexcept {
        if (const auto* v = std::get_if<std::uint64_t>(&data)) return *v;
        if (const auto* v = std::get_if<std::int64_t>(&data); v && *v >= 0) {
            return static_cast<std::uint64_t>(*v);
        }
        if (const auto* v = std::get_if<double>(&data); v && *v >= 0.0 && *v < 18446744073709551616.0) {
            return static_cast<std::uint64_t>(*v);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<double> as_f64() const noexcept {
        if (const auto* v = std::get_if<double>(&data)) return *v;
        if (const auto* v = std::get_if<std::int64_t>(&data)) return static_cast<double>(*v);
        if (const auto* v = std::get_if<std::uint64_t>(&data)) return static_cast<double>(*v);
        return std::nullopt;
    }

    [[nodiscard]] const Array* as_array() const noexcept { return std::get_if<Array>(&data); }
    [[nodiscard]] const Object* as_object() const noexcept { return std::get_if<Object>(&data); }
};

struct ParseResult {
    std::optional<Value> value;
    std::string error;
    explicit operator bool() const noexcept { return value.has_value(); }
};

// UTF-8 policy: ill-formed text becomes U+FFFD, in both directions, and is never rejected.
// - parse(): a byte inside a string that is not part of a well-formed UTF-8 sequence, and
//   a lone surrogate escape ("\ud800" not followed by a low surrogate escape, or a lone
//   "\udc00"), each decode to U+FFFD. Every string in a parsed Value is valid UTF-8.
//   Raw bytes are repaired rather than rejected because older versions wrote them
//   unchanged into downloads.json.
// - dump_*() and append_quoted() always emit valid UTF-8: each byte of a std::string that
//   is not part of a well-formed UTF-8 sequence is written as U+FFFD. Such strings
//   therefore do not round-trip; valid UTF-8 strings do, byte for byte.
// Numbers: parse() accepts exactly the RFC 8259 grammar ("01", "1.", "-.5", "1e" are
// rejected); integers that do not fit 64 bits and doubles that overflow are rejected.
// dump_*() writes doubles in the shortest form that reads back as the same double.
[[nodiscard]] ParseResult parse(std::string_view input, std::size_t max_depth = 64);
[[nodiscard]] std::string dump_compact(const Value& v);
[[nodiscard]] std::string dump_pretty(const Value& v, int indent = 2);
// Appends `s` as a quoted, escaped JSON string: the same bytes dump_compact writes for it.
void append_quoted(std::string& out, std::string_view s);

}  // namespace dlcore::json
