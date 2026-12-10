#include "dlcore/json.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>

namespace dlcore::json {

namespace {

class Parser {
public:
    Parser(std::string_view input, std::size_t max_depth)
        : in_(input), max_depth_(max_depth) {}

    ParseResult parse_root() {
        skip_ws();
        auto val = parse_value(0);
        if (!val) return val;
        skip_ws();
        if (pos_ != in_.size()) {
            return ParseResult{std::nullopt, "trailing characters after JSON root"};
        }
        return val;
    }

private:
    void skip_ws() noexcept {
        while (pos_ < in_.size() &&
               (in_[pos_] == ' ' || in_[pos_] == '\t' || in_[pos_] == '\r' || in_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool consume(char expected) noexcept {
        if (pos_ < in_.size() && in_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    ParseResult parse_value(std::size_t depth) {
        if (depth > max_depth_) {
            return ParseResult{std::nullopt, "JSON nesting depth exceeded"};
        }
        skip_ws();
        if (pos_ >= in_.size()) {
            return ParseResult{std::nullopt, "unexpected end of JSON"};
        }
        switch (in_[pos_]) {
            case 'n': return parse_literal("null", Value(nullptr));
            case 't': return parse_literal("true", Value(true));
            case 'f': return parse_literal("false", Value(false));
            case '"': return parse_string();
            case '[': return parse_array(depth + 1);
            case '{': return parse_object(depth + 1);
            default:
                if (in_[pos_] == '-' || std::isdigit(static_cast<unsigned char>(in_[pos_]))) {
                    return parse_number();
                }
                return ParseResult{std::nullopt, "unexpected character in JSON"};
        }
    }

    ParseResult parse_literal(std::string_view lit, Value val) {
        if (in_.substr(pos_, lit.size()) == lit) {
            pos_ += lit.size();
            return ParseResult{std::move(val), {}};
        }
        return ParseResult{std::nullopt, "invalid JSON literal"};
    }

    static void append_utf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    std::optional<std::uint16_t> parse_hex4() noexcept {
        if (pos_ + 4 > in_.size()) return std::nullopt;
        std::uint16_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = in_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<std::uint16_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint16_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint16_t>(10 + c - 'A');
            else return std::nullopt;
        }
        return v;
    }

    ParseResult parse_string() {
        if (!consume('"')) return ParseResult{std::nullopt, "expected '\"'"};
        std::string out;
        while (pos_ < in_.size()) {
            // Take the run of plain characters up to the next quote, backslash or
            // control character in one append instead of one push_back per byte.
            std::size_t run = pos_;
            while (run < in_.size()) {
                const unsigned char rc = static_cast<unsigned char>(in_[run]);
                if (rc == '"' || rc == '\\' || rc < 0x20) break;
                ++run;
            }
            if (run > pos_) {
                out.append(in_.data() + pos_, run - pos_);
                pos_ = run;
                if (pos_ >= in_.size()) break;
            }
            const unsigned char c = static_cast<unsigned char>(in_[pos_++]);
            if (c == '"') {
                return ParseResult{Value(std::move(out)), {}};
            }
            if (c < 0x20) {
                return ParseResult{std::nullopt, "unescaped control character in JSON string"};
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= in_.size()) {
                return ParseResult{std::nullopt, "unterminated escape in JSON string"};
            }
            const char esc = in_[pos_++];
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
                    const auto u1 = parse_hex4();
                    if (!u1) return ParseResult{std::nullopt, "invalid \\u escape"};
                    std::uint32_t cp = *u1;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (pos_ + 2 <= in_.size() && in_[pos_] == '\\' && in_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            const auto u2 = parse_hex4();
                            if (!u2 || *u2 < 0xDC00 || *u2 > 0xDFFF) {
                                return ParseResult{std::nullopt, "invalid surrogate pair"};
                            }
                            cp = 0x10000U + (((cp - 0xD800U) << 10) | (*u2 - 0xDC00U));
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    return ParseResult{std::nullopt, "invalid escape sequence"};
            }
        }
        return ParseResult{std::nullopt, "unterminated JSON string"};
    }

    ParseResult parse_number() {
        const std::size_t start = pos_;
        bool is_float = false;
        bool is_neg = false;
        if (consume('-')) is_neg = true;
        while (pos_ < in_.size() && std::isdigit(static_cast<unsigned char>(in_[pos_]))) ++pos_;
        if (pos_ < in_.size() && in_[pos_] == '.') {
            is_float = true;
            ++pos_;
            while (pos_ < in_.size() && std::isdigit(static_cast<unsigned char>(in_[pos_]))) ++pos_;
        }
        if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) ++pos_;
            while (pos_ < in_.size() && std::isdigit(static_cast<unsigned char>(in_[pos_]))) ++pos_;
        }
        const std::string_view token = in_.substr(start, pos_ - start);
        if (is_float) {
            try {
                return ParseResult{Value(std::stod(std::string(token))), {}};
            } catch (...) {
                return ParseResult{std::nullopt, "invalid float number"};
            }
        }
        if (is_neg) {
            std::int64_t v = 0;
            const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), v);
            if (ec == std::errc() && ptr == token.data() + token.size()) {
                return ParseResult{Value(v), {}};
            }
        } else {
            std::uint64_t v = 0;
            const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), v);
            if (ec == std::errc() && ptr == token.data() + token.size()) {
                return ParseResult{Value(v), {}};
            }
        }
        return ParseResult{std::nullopt, "invalid integer number"};
    }

    ParseResult parse_array(std::size_t depth) {
        consume('[');
        Array arr;
        skip_ws();
        if (consume(']')) return ParseResult{Value(std::move(arr)), {}};
        while (true) {
            auto elem = parse_value(depth);
            if (!elem) return elem;
            arr.push_back(std::move(*elem.value));
            skip_ws();
            if (consume(']')) break;
            if (!consume(',')) return ParseResult{std::nullopt, "expected ',' or ']' in array"};
        }
        return ParseResult{Value(std::move(arr)), {}};
    }

    ParseResult parse_object(std::size_t depth) {
        consume('{');
        Object obj;
        skip_ws();
        if (consume('}')) return ParseResult{Value(std::move(obj)), {}};
        while (true) {
            skip_ws();
            auto key = parse_string();
            if (!key) return key;
            skip_ws();
            if (!consume(':')) return ParseResult{std::nullopt, "expected ':' in object"};
            auto val = parse_value(depth);
            if (!val) return val;
            obj.insert_or_assign(
                std::get<std::string>(std::move(key.value->data)),
                std::move(*val.value));
            skip_ws();
            if (consume('}')) break;
            if (!consume(',')) return ParseResult{std::nullopt, "expected ',' or '}' in object"};
        }
        return ParseResult{Value(std::move(obj)), {}};
    }

    std::string_view in_;
    std::size_t pos_{0};
    std::size_t max_depth_{64};
};

constexpr bool needs_escape(unsigned char c) noexcept {
    return c < 0x20 || c == '"' || c == '\\';
}

void escape_string(std::string& out, std::string_view s) {
    out.push_back('"');
    std::size_t i = 0;
    while (i < s.size()) {
        // Copy the run of characters that need no escaping in one append.
        std::size_t j = i;
        while (j < s.size() && !needs_escape(static_cast<unsigned char>(s[j]))) ++j;
        out.append(s.data() + i, j - i);
        if (j == s.size()) break;
        const unsigned char c = static_cast<unsigned char>(s[j]);
        i = j + 1;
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
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

template <typename Int>
void append_integer(std::string& out, Int v) {
    char buf[24];
    const auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), v);
    (void)ec;  // 24 bytes hold any 64-bit integer
    out.append(buf, static_cast<std::size_t>(end - buf));
}

void dump_impl(std::string& out, const Value& v, int indent, int level) {
    if (std::holds_alternative<std::nullptr_t>(v.data)) {
        out += "null";
    } else if (const auto* b = std::get_if<bool>(&v.data)) {
        out += (*b ? "true" : "false");
    } else if (const auto* i = std::get_if<std::int64_t>(&v.data)) {
        append_integer(out, *i);
    } else if (const auto* u = std::get_if<std::uint64_t>(&v.data)) {
        append_integer(out, *u);
    } else if (const auto* d = std::get_if<double>(&v.data)) {
        if (!std::isfinite(*d)) {
            out += "null";
        } else {
            std::ostringstream oss;
            oss << std::setprecision(15) << *d;
            out += oss.str();
        }
    } else if (const auto* s = std::get_if<std::string>(&v.data)) {
        escape_string(out, *s);
    } else if (const auto* arr = std::get_if<Array>(&v.data)) {
        out.push_back('[');
        if (!arr->empty()) {
            for (std::size_t idx = 0; idx < arr->size(); ++idx) {
                if (idx > 0) out.push_back(',');
                if (indent > 0) {
                    out.push_back('\n');
                    out.append(static_cast<std::size_t>((level + 1) * indent), ' ');
                }
                dump_impl(out, (*arr)[idx], indent, level + 1);
            }
            if (indent > 0) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>(level * indent), ' ');
            }
        }
        out.push_back(']');
    } else if (const auto* obj = std::get_if<Object>(&v.data)) {
        out.push_back('{');
        if (!obj->empty()) {
            std::size_t idx = 0;
            for (const auto& [k, val] : *obj) {
                if (idx++ > 0) out.push_back(',');
                if (indent > 0) {
                    out.push_back('\n');
                    out.append(static_cast<std::size_t>((level + 1) * indent), ' ');
                }
                escape_string(out, k);
                out.push_back(':');
                if (indent > 0) out.push_back(' ');
                dump_impl(out, val, indent, level + 1);
            }
            if (indent > 0) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>(level * indent), ' ');
            }
        }
        out.push_back('}');
    }
}

}  // namespace

ParseResult parse(std::string_view input, std::size_t max_depth) {
    Parser p(input, max_depth);
    return p.parse_root();
}

std::string dump_compact(const Value& v) {
    std::string out;
    dump_impl(out, v, 0, 0);
    return out;
}

std::string dump_pretty(const Value& v, int indent) {
    std::string out;
    dump_impl(out, v, indent > 0 ? indent : 2, 0);
    return out;
}

void append_quoted(std::string& out, std::string_view s) {
    escape_string(out, s);
}

}  // namespace dlcore::json
