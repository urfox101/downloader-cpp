#include "svg_parser.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <numbers>
#include <unordered_map>

namespace dl::ui {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

[[nodiscard]] std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return s;
}

[[nodiscard]] std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

[[nodiscard]] std::optional<float> parse_float_exact(std::string_view s) noexcept {
    s = trim(s);
    if (s.empty()) return std::nullopt;
    float val = 0.0f;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), val);
    if (ec != std::errc() || ptr != s.data() + s.size() || !std::isfinite(val)) {
        return std::nullopt;
    }
    return val;
}

[[nodiscard]] float parse_length_attr(std::string_view s, float fallback = 0.0f) noexcept {
    s = trim(s);
    if (s.size() >= 2 && (s.ends_with("px") || s.ends_with("PX"))) {
        s.remove_suffix(2);
    }
    return parse_float_exact(s).value_or(fallback);
}

[[nodiscard]] std::optional<std::uint8_t> hex_digit(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return static_cast<std::uint8_t>(ch - '0');
    if (ch >= 'a' && ch <= 'f') return static_cast<std::uint8_t>(10 + (ch - 'a'));
    if (ch >= 'A' && ch <= 'F') return static_cast<std::uint8_t>(10 + (ch - 'A'));
    return std::nullopt;
}

[[nodiscard]] std::optional<std::uint8_t> hex_byte(char hi, char lo) noexcept {
    const auto a = hex_digit(hi);
    const auto b = hex_digit(lo);
    if (!a || !b) return std::nullopt;
    return static_cast<std::uint8_t>((*a << 4U) | *b);
}

[[nodiscard]] std::vector<float> parse_number_list(std::string_view s) {
    std::vector<float> out;
    std::size_t i = 0;
    const std::size_t n = s.size();
    while (i < n) {
        while (i < n && (std::isspace(static_cast<unsigned char>(s[i])) || s[i] == ',')) {
            ++i;
        }
        if (i >= n) break;
        const std::size_t start = i;
        if (s[i] == '+' || s[i] == '-') ++i;
        bool seen_digit = false;
        while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) {
            seen_digit = true;
            ++i;
        }
        if (i < n && s[i] == '.') {
            ++i;
            while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) {
                seen_digit = true;
                ++i;
            }
        }
        if (seen_digit && i < n && (s[i] == 'e' || s[i] == 'E')) {
            const std::size_t exp_pos = i;
            ++i;
            if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
            bool exp_digits = false;
            while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) {
                exp_digits = true;
                ++i;
            }
            if (!exp_digits) i = exp_pos;
        }
        if (!seen_digit) {
            ++i;
            continue;
        }
        if (const auto val = parse_float_exact(s.substr(start, i - start))) {
            out.push_back(*val);
        }
    }
    return out;
}

// Converts SVG elliptical arc endpoint parameterization to cubic Beziers (W3C SVG F.6.5/F.6.6).
void append_arc_as_cubics(
    std::vector<SvgPathCmd>& out,
    double x1,
    double y1,
    double rx_in,
    double ry_in,
    double phi_deg,
    bool large_arc,
    bool sweep,
    double x2,
    double y2) {
    if (std::abs(x1 - x2) < 1e-7 && std::abs(y1 - y2) < 1e-7) return;

    double rx = std::abs(rx_in);
    double ry = std::abs(ry_in);
    if (rx < 1e-7 || ry < 1e-7) {
        out.push_back(SvgPathCmd{SvgPathCmd::Type::LineTo, 0.0f, 0.0f, 0.0f, 0.0f,
                                 static_cast<float>(x2), static_cast<float>(y2)});
        return;
    }

    const double phi = phi_deg * (std::numbers::pi / 180.0);
    const double cos_phi = std::cos(phi);
    const double sin_phi = std::sin(phi);

    const double dx2 = (x1 - x2) * 0.5;
    const double dy2 = (y1 - y2) * 0.5;
    const double x1p = cos_phi * dx2 + sin_phi * dy2;
    const double y1p = -sin_phi * dx2 + cos_phi * dy2;

    double rx2 = rx * rx;
    double ry2 = ry * ry;
    const double x1p2 = x1p * x1p;
    const double y1p2 = y1p * y1p;

    const double lambda = x1p2 / rx2 + y1p2 / ry2;
    if (lambda > 1.0) {
        const double scale = std::sqrt(lambda);
        rx *= scale;
        ry *= scale;
        rx2 = rx * rx;
        ry2 = ry * ry;
    }

    const double num = std::max(0.0, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2);
    const double den = rx2 * y1p2 + ry2 * x1p2;
    const double factor = (den > 1e-14) ? std::sqrt(num / den) : 0.0;
    const double sign = (large_arc == sweep) ? -1.0 : 1.0;

    const double cxp = sign * factor * ((rx * y1p) / ry);
    const double cyp = sign * factor * (-(ry * x1p) / rx);

    const double cx = cos_phi * cxp - sin_phi * cyp + (x1 + x2) * 0.5;
    const double cy = sin_phi * cxp + cos_phi * cyp + (y1 + y2) * 0.5;

    auto vector_angle = [](double ux, double uy, double vx, double vy) -> double {
        const double dot = ux * vx + uy * vy;
        const double len = std::sqrt((ux * ux + uy * uy) * (vx * vx + vy * vy));
        if (len < 1e-14) return 0.0;
        const double cos_a = std::clamp(dot / len, -1.0, 1.0);
        const double ang = std::acos(cos_a);
        return (ux * vy - uy * vx < 0.0) ? -ang : ang;
    };

    const double vx1 = (x1p - cxp) / rx;
    const double vy1 = (y1p - cyp) / ry;
    const double vx2 = (-x1p - cxp) / rx;
    const double vy2 = (-y1p - cyp) / ry;

    const double theta1 = vector_angle(1.0, 0.0, vx1, vy1);
    double dtheta = vector_angle(vx1, vy1, vx2, vy2);
    if (!sweep && dtheta > 0.0) {
        dtheta -= 2.0 * std::numbers::pi;
    } else if (sweep && dtheta < 0.0) {
        dtheta += 2.0 * std::numbers::pi;
    }

    const int segments = std::max(1, static_cast<int>(std::ceil(std::abs(dtheta) / (std::numbers::pi * 0.5))));
    const double seg_delta = dtheta / static_cast<double>(segments);
    const double alpha = (4.0 / 3.0) * std::tan(seg_delta * 0.25);

    auto map_point = [&](double ux, double uy) -> std::pair<float, float> {
        const double px = cos_phi * (rx * ux) - sin_phi * (ry * uy) + cx;
        const double py = sin_phi * (rx * ux) + cos_phi * (ry * uy) + cy;
        return {static_cast<float>(px), static_cast<float>(py)};
    };

    double t1 = theta1;
    for (int i = 0; i < segments; ++i) {
        const double t2 = t1 + seg_delta;
        const double c1 = std::cos(t1);
        const double s1 = std::sin(t1);
        const double c2 = std::cos(t2);
        const double s2 = std::sin(t2);

        const auto [cp1x, cp1y] = map_point(c1 - alpha * s1, s1 + alpha * c1);
        const auto [cp2x, cp2y] = map_point(c2 + alpha * s2, s2 - alpha * c2);
        const auto [ex, ey] = map_point(c2, s2);

        out.push_back(SvgPathCmd{SvgPathCmd::Type::CubicTo, cp1x, cp1y, cp2x, cp2y, ex, ey});
        t1 = t2;
    }
}

class PathReader final {
public:
    explicit PathReader(std::string_view d) noexcept : d_(d) {}

    void skip_sep() noexcept {
        while (pos_ < d_.size() &&
               (std::isspace(static_cast<unsigned char>(d_[pos_])) || d_[pos_] == ',')) {
            ++pos_;
        }
    }

    [[nodiscard]] bool eof() noexcept {
        skip_sep();
        return pos_ >= d_.size();
    }

    [[nodiscard]] bool peek_is_command() noexcept {
        skip_sep();
        return pos_ < d_.size() && std::isalpha(static_cast<unsigned char>(d_[pos_]));
    }

    [[nodiscard]] char read_command() noexcept {
        skip_sep();
        if (pos_ >= d_.size()) return '\0';
        return d_[pos_++];
    }

    [[nodiscard]] std::optional<float> read_number() noexcept {
        skip_sep();
        if (pos_ >= d_.size()) return std::nullopt;
        const std::size_t start = pos_;
        if (d_[pos_] == '+' || d_[pos_] == '-') ++pos_;
        bool seen_digit = false;
        while (pos_ < d_.size() && std::isdigit(static_cast<unsigned char>(d_[pos_]))) {
            seen_digit = true;
            ++pos_;
        }
        if (pos_ < d_.size() && d_[pos_] == '.') {
            ++pos_;
            while (pos_ < d_.size() && std::isdigit(static_cast<unsigned char>(d_[pos_]))) {
                seen_digit = true;
                ++pos_;
            }
        }
        if (seen_digit && pos_ < d_.size() && (d_[pos_] == 'e' || d_[pos_] == 'E')) {
            const std::size_t exp_pos = pos_;
            ++pos_;
            if (pos_ < d_.size() && (d_[pos_] == '+' || d_[pos_] == '-')) ++pos_;
            bool exp_digits = false;
            while (pos_ < d_.size() && std::isdigit(static_cast<unsigned char>(d_[pos_]))) {
                exp_digits = true;
                ++pos_;
            }
            if (!exp_digits) pos_ = exp_pos;
        }
        if (!seen_digit) {
            pos_ = start;
            return std::nullopt;
        }
        return parse_float_exact(d_.substr(start, pos_ - start));
    }

    [[nodiscard]] std::optional<bool> read_flag() noexcept {
        skip_sep();
        if (pos_ >= d_.size()) return std::nullopt;
        const char ch = d_[pos_];
        if (ch == '0' || ch == '1') {
            ++pos_;
            return ch == '1';
        }
        return std::nullopt;
    }

private:
    std::string_view d_;
    std::size_t pos_{0};
};

[[nodiscard]] std::string decode_xml_entities(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '&') {
            const auto semi = text.find(';', i + 1);
            if (semi != std::string_view::npos && semi - i <= 8) {
                const std::string_view ent = text.substr(i + 1, semi - i - 1);
                if (ent == "quot") {
                    out.push_back('"');
                    i = semi;
                    continue;
                }
                if (ent == "apos") {
                    out.push_back('\'');
                    i = semi;
                    continue;
                }
                if (ent == "lt") {
                    out.push_back('<');
                    i = semi;
                    continue;
                }
                if (ent == "gt") {
                    out.push_back('>');
                    i = semi;
                    continue;
                }
                if (ent == "amp") {
                    out.push_back('&');
                    i = semi;
                    continue;
                }
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

using AttrMap = std::unordered_map<std::string, std::string>;

void apply_style_attr(SvgStyle& style, std::string_view key, std::string_view raw_val) {
    const std::string_view val = trim(raw_val);
    if (key == "fill") {
        const std::string low = to_lower_ascii(val);
        if (low == "none" || low == "transparent") {
            style.fill = SvgPaint::none();
        } else if (const auto c = parse_svg_color(val)) {
            style.fill = SvgPaint::solid(*c);
        }
    } else if (key == "stroke") {
        const std::string low = to_lower_ascii(val);
        if (low == "none" || low == "transparent") {
            style.stroke = SvgPaint::none();
        } else if (const auto c = parse_svg_color(val)) {
            style.stroke = SvgPaint::solid(*c);
        }
    } else if (key == "stroke-width") {
        const float w = parse_length_attr(val, style.stroke_width);
        if (w >= 0.0f) style.stroke_width = w;
    } else if (key == "stroke-linecap") {
        const std::string low = to_lower_ascii(val);
        if (low == "round") style.line_cap = SvgLineCap::Round;
        else if (low == "square") style.line_cap = SvgLineCap::Square;
        else if (low == "butt") style.line_cap = SvgLineCap::Butt;
    } else if (key == "stroke-linejoin") {
        const std::string low = to_lower_ascii(val);
        if (low == "round") style.line_join = SvgLineJoin::Round;
        else if (low == "bevel") style.line_join = SvgLineJoin::Bevel;
        else if (low == "miter") style.line_join = SvgLineJoin::Miter;
    } else if (key == "fill-rule") {
        const std::string low = to_lower_ascii(val);
        if (low == "evenodd") style.fill_rule = SvgFillRule::EvenOdd;
        else if (low == "nonzero") style.fill_rule = SvgFillRule::NonZero;
    } else if (key == "opacity") {
        if (const auto f = parse_float_exact(val)) {
            style.opacity = std::clamp(style.opacity * std::clamp(*f, 0.0f, 1.0f), 0.0f, 1.0f);
        }
    } else if (key == "fill-opacity") {
        if (const auto f = parse_float_exact(val)) {
            style.fill_opacity = std::clamp(*f, 0.0f, 1.0f);
        }
    } else if (key == "stroke-opacity") {
        if (const auto f = parse_float_exact(val)) {
            style.stroke_opacity = std::clamp(*f, 0.0f, 1.0f);
        }
    }
}

void apply_style_attributes(SvgStyle& style, const AttrMap& attrs) {
    static constexpr std::array<std::string_view, 9> kStyleKeys = {
        "fill",          "stroke",         "stroke-width", "stroke-linecap", "stroke-linejoin",
        "fill-rule",     "opacity",        "fill-opacity", "stroke-opacity",
    };
    for (const auto key : kStyleKeys) {
        if (const auto it = attrs.find(std::string(key)); it != attrs.end()) {
            apply_style_attr(style, key, it->second);
        }
    }
    if (const auto it = attrs.find("style"); it != attrs.end()) {
        std::string_view css = it->second;
        while (!css.empty()) {
            const auto semi = css.find(';');
            const auto decl = (semi == std::string_view::npos) ? css : css.substr(0, semi);
            if (const auto colon = decl.find(':'); colon != std::string_view::npos) {
                const auto prop = to_lower_ascii(trim(decl.substr(0, colon)));
                const auto val = trim(decl.substr(colon + 1));
                apply_style_attr(style, prop, val);
            }
            if (semi == std::string_view::npos) break;
            css.remove_prefix(semi + 1);
        }
    }
}

struct ContextState {
    SvgStyle style{};
    SvgTransform transform{SvgTransform::identity()};
};

class XmlSvgParser final {
public:
    explicit XmlSvgParser(std::string_view src) noexcept : src_(src) {}

    [[nodiscard]] SvgParseResult parse() {
        SvgDocument doc;
        std::vector<ContextState> stack;
        stack.push_back(ContextState{});
        bool seen_svg = false;
        int svg_depth = 0;

        while (pos_ < src_.size()) {
            skip_ws();
            if (pos_ >= src_.size()) break;
            if (src_[pos_] != '<') {
                const auto next_lt = src_.find('<', pos_);
                if (next_lt == std::string_view::npos) break;
                pos_ = next_lt;
                continue;
            }

            if (src_.substr(pos_).starts_with("<!--")) {
                const auto end = src_.find("-->", pos_ + 4);
                if (end == std::string_view::npos) {
                    return {{}, "unterminated XML comment"};
                }
                pos_ = end + 3;
                continue;
            }
            if (src_.substr(pos_).starts_with("<?")) {
                const auto end = src_.find("?>", pos_ + 2);
                if (end == std::string_view::npos) {
                    return {{}, "unterminated XML processing instruction"};
                }
                pos_ = end + 2;
                continue;
            }
            if (src_.substr(pos_).starts_with("<!")) {
                const auto end = src_.find('>', pos_ + 2);
                if (end == std::string_view::npos) {
                    return {{}, "unterminated XML declaration"};
                }
                pos_ = end + 1;
                continue;
            }

            ++pos_;  // skip '<'
            if (pos_ < src_.size() && src_[pos_] == '/') {
                ++pos_;
                const std::string tag = to_lower_ascii(read_name());
                const auto gt = src_.find('>', pos_);
                if (gt == std::string_view::npos) {
                    return {{}, "unterminated closing tag"};
                }
                pos_ = gt + 1;
                if (tag == "g" && stack.size() > 1) {
                    stack.pop_back();
                } else if (tag == "svg" && svg_depth > 0) {
                    --svg_depth;
                    if (stack.size() > 1) stack.pop_back();
                }
                continue;
            }

            const std::string tag = to_lower_ascii(read_name());
            if (tag.empty()) {
                return {{}, "empty XML tag name"};
            }

            AttrMap attrs;
            bool self_closing = false;
            if (!read_attributes(attrs, self_closing)) {
                return {{}, "malformed XML attributes in <" + tag + ">"};
            }

            if (tag == "svg") {
                if (!seen_svg) {
                    seen_svg = true;
                    if (!parse_svg_root_box(attrs, doc.view_box)) {
                        return {{}, "invalid <svg> viewBox or dimensions"};
                    }
                }
                ContextState next = stack.back();
                apply_style_attributes(next.style, attrs);
                if (const auto it = attrs.find("transform"); it != attrs.end()) {
                    next.transform = next.transform.multiply(parse_svg_transform(it->second));
                }
                if (!self_closing) {
                    stack.push_back(next);
                    ++svg_depth;
                }
                continue;
            }

            if (!seen_svg) continue;

            ContextState local = stack.back();
            apply_style_attributes(local.style, attrs);
            if (const auto it = attrs.find("transform"); it != attrs.end()) {
                local.transform = local.transform.multiply(parse_svg_transform(it->second));
            }

            if (tag == "g") {
                if (!self_closing) {
                    stack.push_back(std::move(local));
                }
                continue;
            }

            if (auto elem = build_shape_element(tag, attrs, local)) {
                doc.elements.push_back(std::move(*elem));
            }
        }

        if (!seen_svg) {
            return {{}, "no <svg> root element found"};
        }
        return {std::move(doc), {}};
    }

private:
    void skip_ws() noexcept {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    [[nodiscard]] std::string_view read_name() noexcept {
        skip_ws();
        const std::size_t start = pos_;
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ':') {
                ++pos_;
            } else {
                break;
            }
        }
        return src_.substr(start, pos_ - start);
    }

    [[nodiscard]] bool read_attributes(AttrMap& attrs, bool& self_closing) {
        self_closing = false;
        while (pos_ < src_.size()) {
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == '>') {
                ++pos_;
                return true;
            }
            if (src_[pos_] == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '>') {
                pos_ += 2;
                self_closing = true;
                return true;
            }

            const std::string attr_name = to_lower_ascii(read_name());
            if (attr_name.empty()) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != '=') return false;
            ++pos_;
            skip_ws();
            if (pos_ >= src_.size() || (src_[pos_] != '"' && src_[pos_] != '\'')) return false;
            const char quote = src_[pos_++];
            const std::size_t val_start = pos_;
            while (pos_ < src_.size() && src_[pos_] != quote) {
                ++pos_;
            }
            if (pos_ >= src_.size()) return false;
            const std::string_view raw_val = src_.substr(val_start, pos_ - val_start);
            ++pos_;
            attrs[attr_name] = decode_xml_entities(raw_val);
        }
        return false;
    }

    [[nodiscard]] static bool parse_svg_root_box(const AttrMap& attrs, SvgViewBox& out) {
        if (const auto it = attrs.find("viewbox"); it != attrs.end()) {
            const auto nums = parse_number_list(it->second);
            if (nums.size() != 4 || nums[2] <= 0.0f || nums[3] <= 0.0f) {
                return false;
            }
            out = {nums[0], nums[1], nums[2], nums[3]};
            return true;
        }
        const auto w_it = attrs.find("width");
        const auto h_it = attrs.find("height");
        if (w_it != attrs.end() && h_it != attrs.end()) {
            const float w = parse_length_attr(w_it->second, 0.0f);
            const float h = parse_length_attr(h_it->second, 0.0f);
            if (w <= 0.0f || h <= 0.0f) return false;
            out = {0.0f, 0.0f, w, h};
            return true;
        }
        out = {0.0f, 0.0f, 24.0f, 24.0f};
        return true;
    }

    [[nodiscard]] static float attr_num(
        const AttrMap& attrs, const char* key, float fallback = 0.0f) noexcept {
        if (const auto it = attrs.find(key); it != attrs.end()) {
            return parse_length_attr(it->second, fallback);
        }
        return fallback;
    }

    [[nodiscard]] static std::optional<SvgElement> build_shape_element(
        std::string_view tag, const AttrMap& attrs, const ContextState& state) {
        if (tag == "path") {
            const auto it = attrs.find("d");
            if (it == attrs.end()) return std::nullopt;
            SvgPathShape shape;
            shape.commands = parse_svg_path_data(it->second);
            if (shape.commands.empty()) return std::nullopt;
            return SvgElement{state.style, state.transform, std::move(shape)};
        }
        if (tag == "rect") {
            const float x = attr_num(attrs, "x", 0.0f);
            const float y = attr_num(attrs, "y", 0.0f);
            const float w = attr_num(attrs, "width", 0.0f);
            const float h = attr_num(attrs, "height", 0.0f);
            if (w <= 0.0f || h <= 0.0f) return std::nullopt;
            const bool has_rx = attrs.contains("rx");
            const bool has_ry = attrs.contains("ry");
            float rx = has_rx ? std::max(0.0f, attr_num(attrs, "rx", 0.0f)) : 0.0f;
            float ry = has_ry ? std::max(0.0f, attr_num(attrs, "ry", 0.0f)) : 0.0f;
            if (has_rx && !has_ry) ry = rx;
            if (has_ry && !has_rx) rx = ry;
            rx = std::min(rx, w * 0.5f);
            ry = std::min(ry, h * 0.5f);
            return SvgElement{state.style, state.transform, SvgRectShape{x, y, w, h, rx, ry}};
        }
        if (tag == "circle") {
            const float cx = attr_num(attrs, "cx", 0.0f);
            const float cy = attr_num(attrs, "cy", 0.0f);
            const float r = attr_num(attrs, "r", 0.0f);
            if (r <= 0.0f) return std::nullopt;
            return SvgElement{state.style, state.transform, SvgCircleShape{cx, cy, r}};
        }
        if (tag == "ellipse") {
            const float cx = attr_num(attrs, "cx", 0.0f);
            const float cy = attr_num(attrs, "cy", 0.0f);
            const float rx = attr_num(attrs, "rx", 0.0f);
            const float ry = attr_num(attrs, "ry", 0.0f);
            if (rx <= 0.0f || ry <= 0.0f) return std::nullopt;
            return SvgElement{state.style, state.transform, SvgEllipseShape{cx, cy, rx, ry}};
        }
        if (tag == "line") {
            const float x1 = attr_num(attrs, "x1", 0.0f);
            const float y1 = attr_num(attrs, "y1", 0.0f);
            const float x2 = attr_num(attrs, "x2", 0.0f);
            const float y2 = attr_num(attrs, "y2", 0.0f);
            return SvgElement{state.style, state.transform, SvgLineShape{x1, y1, x2, y2}};
        }
        if (tag == "polyline" || tag == "polygon") {
            const auto it = attrs.find("points");
            if (it == attrs.end()) return std::nullopt;
            const auto nums = parse_number_list(it->second);
            if (nums.size() < 4) return std::nullopt;
            SvgPolyShape poly;
            poly.closed = (tag == "polygon");
            poly.points.reserve(nums.size() / 2);
            for (std::size_t i = 0; i + 1 < nums.size(); i += 2) {
                poly.points.emplace_back(nums[i], nums[i + 1]);
            }
            return SvgElement{state.style, state.transform, std::move(poly)};
        }
        return std::nullopt;
    }

    std::string_view src_;
    std::size_t pos_{0};
};

}  // namespace

SvgTransform SvgTransform::rotate(float degrees, float cx, float cy) noexcept {
    const float rad = degrees * (kPi / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    if (cx == 0.0f && cy == 0.0f) {
        return {c, s, -s, c, 0.0f, 0.0f};
    }
    return translate(cx, cy)
        .multiply(SvgTransform{c, s, -s, c, 0.0f, 0.0f})
        .multiply(translate(-cx, -cy));
}

std::optional<SvgColor> parse_svg_color(std::string_view value) {
    value = trim(value);
    if (value.empty()) return std::nullopt;
    const std::string low = to_lower_ascii(value);

    if (low == "black") return SvgColor{0, 0, 0, 255};
    if (low == "white") return SvgColor{255, 255, 255, 255};
    if (low == "red") return SvgColor{255, 0, 0, 255};
    if (low == "green") return SvgColor{0, 128, 0, 255};
    if (low == "blue") return SvgColor{0, 0, 255, 255};
    if (low == "transparent") return SvgColor{0, 0, 0, 0};

    if (low.front() == '#') {
        const std::string_view hex = std::string_view(low).substr(1);
        if (hex.size() == 3 || hex.size() == 4) {
            const auto r = hex_digit(hex[0]);
            const auto g = hex_digit(hex[1]);
            const auto b = hex_digit(hex[2]);
            const auto a = (hex.size() == 4) ? hex_digit(hex[3]) : std::optional<std::uint8_t>(15);
            if (!r || !g || !b || !a) return std::nullopt;
            return SvgColor{
                static_cast<std::uint8_t>(*r * 17U),
                static_cast<std::uint8_t>(*g * 17U),
                static_cast<std::uint8_t>(*b * 17U),
                static_cast<std::uint8_t>(*a * 17U),
            };
        }
        if (hex.size() == 6 || hex.size() == 8) {
            const auto r = hex_byte(hex[0], hex[1]);
            const auto g = hex_byte(hex[2], hex[3]);
            const auto b = hex_byte(hex[4], hex[5]);
            const auto a =
                (hex.size() == 8) ? hex_byte(hex[6], hex[7]) : std::optional<std::uint8_t>(255);
            if (!r || !g || !b || !a) return std::nullopt;
            return SvgColor{*r, *g, *b, *a};
        }
        return std::nullopt;
    }

    const bool is_rgba = low.starts_with("rgba(") && low.ends_with(")");
    const bool is_rgb = !is_rgba && low.starts_with("rgb(") && low.ends_with(")");
    if (is_rgb || is_rgba) {
        const std::size_t open = low.find('(');
        const std::string_view inner = std::string_view(low).substr(open + 1, low.size() - open - 2);
        std::vector<std::string_view> parts;
        std::size_t start = 0;
        while (start <= inner.size()) {
            const auto comma = inner.find(',', start);
            if (comma == std::string_view::npos) {
                parts.push_back(trim(inner.substr(start)));
                break;
            }
            parts.push_back(trim(inner.substr(start, comma - start)));
            start = comma + 1;
        }
        if ((is_rgb && parts.size() != 3) || (is_rgba && parts.size() != 4)) return std::nullopt;

        auto parse_chan = [](std::string_view tok) -> std::optional<std::uint8_t> {
            if (tok.empty()) return std::nullopt;
            if (tok.ends_with("%")) {
                tok.remove_suffix(1);
                const auto f = parse_float_exact(tok);
                if (!f) return std::nullopt;
                return static_cast<std::uint8_t>(
                    std::lround(std::clamp(*f, 0.0f, 100.0f) * 2.55f));
            }
            const auto f = parse_float_exact(tok);
            if (!f) return std::nullopt;
            return static_cast<std::uint8_t>(std::lround(std::clamp(*f, 0.0f, 255.0f)));
        };

        const auto r = parse_chan(parts[0]);
        const auto g = parse_chan(parts[1]);
        const auto b = parse_chan(parts[2]);
        if (!r || !g || !b) return std::nullopt;

        std::uint8_t a = 255;
        if (is_rgba) {
            auto atok = parts[3];
            if (atok.ends_with("%")) {
                atok.remove_suffix(1);
                const auto f = parse_float_exact(atok);
                if (!f) return std::nullopt;
                a = static_cast<std::uint8_t>(std::lround(std::clamp(*f, 0.0f, 100.0f) * 2.55f));
            } else {
                const auto f = parse_float_exact(atok);
                if (!f) return std::nullopt;
                a = static_cast<std::uint8_t>(std::lround(std::clamp(*f, 0.0f, 1.0f) * 255.0f));
            }
        }
        return SvgColor{*r, *g, *b, a};
    }

    return std::nullopt;
}

SvgTransform parse_svg_transform(std::string_view value) {
    SvgTransform result = SvgTransform::identity();
    std::size_t pos = 0;
    while (pos < value.size()) {
        while (pos < value.size() &&
               (std::isspace(static_cast<unsigned char>(value[pos])) || value[pos] == ',')) {
            ++pos;
        }
        if (pos >= value.size()) break;
        const std::size_t name_start = pos;
        while (pos < value.size() && std::isalpha(static_cast<unsigned char>(value[pos]))) {
            ++pos;
        }
        const std::string fn = to_lower_ascii(value.substr(name_start, pos - name_start));
        while (pos < value.size() && std::isspace(static_cast<unsigned char>(value[pos]))) ++pos;
        if (pos >= value.size() || value[pos] != '(') break;
        const std::size_t close = value.find(')', pos + 1);
        if (close == std::string_view::npos) break;
        const auto args = parse_number_list(value.substr(pos + 1, close - pos - 1));
        pos = close + 1;

        if (fn == "translate" && !args.empty()) {
            const float tx = args[0];
            const float ty = args.size() >= 2 ? args[1] : 0.0f;
            result = result.multiply(SvgTransform::translate(tx, ty));
        } else if (fn == "scale" && !args.empty()) {
            const float sx = args[0];
            const float sy = args.size() >= 2 ? args[1] : sx;
            result = result.multiply(SvgTransform::scale(sx, sy));
        } else if (fn == "rotate" && !args.empty()) {
            const float deg = args[0];
            const float cx = args.size() >= 3 ? args[1] : 0.0f;
            const float cy = args.size() >= 3 ? args[2] : 0.0f;
            result = result.multiply(SvgTransform::rotate(deg, cx, cy));
        } else if (fn == "matrix" && args.size() >= 6) {
            result = result.multiply(
                SvgTransform{args[0], args[1], args[2], args[3], args[4], args[5]});
        }
    }
    return result;
}

std::vector<SvgPathCmd> parse_svg_path_data(std::string_view d) {
    std::vector<SvgPathCmd> out;
    PathReader reader(d);

    float cx = 0.0f;
    float cy = 0.0f;
    float sx = 0.0f;
    float sy = 0.0f;
    float last_cp_x = 0.0f;
    float last_cp_y = 0.0f;
    char cmd = '\0';
    char prev_cmd = '\0';

    while (!reader.eof()) {
        if (reader.peek_is_command()) {
            cmd = reader.read_command();
        } else if (cmd == '\0') {
            break;
        } else if (cmd == 'M') {
            cmd = 'L';
        } else if (cmd == 'm') {
            cmd = 'l';
        }

        const bool rel = (cmd >= 'a' && cmd <= 'z');
        switch (cmd) {
            case 'M':
            case 'm': {
                const auto x = reader.read_number();
                const auto y = reader.read_number();
                if (!x || !y) return out;
                cx = rel ? (cx + *x) : *x;
                cy = rel ? (cy + *y) : *y;
                sx = cx;
                sy = cy;
                out.push_back(SvgPathCmd{SvgPathCmd::Type::MoveTo, 0, 0, 0, 0, cx, cy});
                prev_cmd = cmd;
                // Subsequent pairs in M/m become implicit L/l
                cmd = rel ? 'l' : 'L';
                break;
            }
            case 'L':
            case 'l': {
                const auto x = reader.read_number();
                const auto y = reader.read_number();
                if (!x || !y) return out;
                cx = rel ? (cx + *x) : *x;
                cy = rel ? (cy + *y) : *y;
                out.push_back(SvgPathCmd{SvgPathCmd::Type::LineTo, 0, 0, 0, 0, cx, cy});
                prev_cmd = cmd;
                break;
            }
            case 'H':
            case 'h': {
                const auto x = reader.read_number();
                if (!x) return out;
                cx = rel ? (cx + *x) : *x;
                out.push_back(SvgPathCmd{SvgPathCmd::Type::LineTo, 0, 0, 0, 0, cx, cy});
                prev_cmd = cmd;
                break;
            }
            case 'V':
            case 'v': {
                const auto y = reader.read_number();
                if (!y) return out;
                cy = rel ? (cy + *y) : *y;
                out.push_back(SvgPathCmd{SvgPathCmd::Type::LineTo, 0, 0, 0, 0, cx, cy});
                prev_cmd = cmd;
                break;
            }
            case 'C':
            case 'c': {
                const auto x1 = reader.read_number();
                const auto y1 = reader.read_number();
                const auto x2 = reader.read_number();
                const auto y2 = reader.read_number();
                const auto x = reader.read_number();
                const auto y = reader.read_number();
                if (!x1 || !y1 || !x2 || !y2 || !x || !y) return out;
                const float ax1 = rel ? (cx + *x1) : *x1;
                const float ay1 = rel ? (cy + *y1) : *y1;
                const float ax2 = rel ? (cx + *x2) : *x2;
                const float ay2 = rel ? (cy + *y2) : *y2;
                cx = rel ? (cx + *x) : *x;
                cy = rel ? (cy + *y) : *y;
                out.push_back(SvgPathCmd{SvgPathCmd::Type::CubicTo, ax1, ay1, ax2, ay2, cx, cy});
                last_cp_x = ax2;
                last_cp_y = ay2;
                prev_cmd = cmd;
                break;
            }
            case 'S':
            case 's': {
                const auto x2 = reader.read_number();
                const auto y2 = reader.read_number();
                const auto x = reader.read_number();
                const auto y = reader.read_number();
                if (!x2 || !y2 || !x || !y) return out;
                const bool has_cubic_prev =
                    (prev_cmd == 'C' || prev_cmd == 'c' || prev_cmd == 'S' || prev_cmd == 's');
                const float ax1 = has_cubic_prev ? (2.0f * cx - last_cp_x) : cx;
                const float ay1 = has_cubic_prev ? (2.0f * cy - last_cp_y) : cy;
                const float ax2 = rel ? (cx + *x2) : *x2;
                const float ay2 = rel ? (cy + *y2) : *y2;
                cx = rel ? (cx + *x) : *x;
                cy = rel ? (cy + *y) : *y;
                out.push_back(SvgPathCmd{SvgPathCmd::Type::CubicTo, ax1, ay1, ax2, ay2, cx, cy});
                last_cp_x = ax2;
                last_cp_y = ay2;
                prev_cmd = cmd;
                break;
            }
            case 'Q':
            case 'q': {
                const auto qx = reader.read_number();
                const auto qy = reader.read_number();
                const auto x = reader.read_number();
                const auto y = reader.read_number();
                if (!qx || !qy || !x || !y) return out;
                const float aqx = rel ? (cx + *qx) : *qx;
                const float aqy = rel ? (cy + *qy) : *qy;
                const float ex = rel ? (cx + *x) : *x;
                const float ey = rel ? (cy + *y) : *y;
                const float cp1x = cx + (2.0f / 3.0f) * (aqx - cx);
                const float cp1y = cy + (2.0f / 3.0f) * (aqy - cy);
                const float cp2x = ex + (2.0f / 3.0f) * (aqx - ex);
                const float cp2y = ey + (2.0f / 3.0f) * (aqy - ey);
                out.push_back(
                    SvgPathCmd{SvgPathCmd::Type::CubicTo, cp1x, cp1y, cp2x, cp2y, ex, ey});
                cx = ex;
                cy = ey;
                last_cp_x = aqx;
                last_cp_y = aqy;
                prev_cmd = cmd;
                break;
            }
            case 'T':
            case 't': {
                const auto x = reader.read_number();
                const auto y = reader.read_number();
                if (!x || !y) return out;
                const bool has_quad_prev =
                    (prev_cmd == 'Q' || prev_cmd == 'q' || prev_cmd == 'T' || prev_cmd == 't');
                const float aqx = has_quad_prev ? (2.0f * cx - last_cp_x) : cx;
                const float aqy = has_quad_prev ? (2.0f * cy - last_cp_y) : cy;
                const float ex = rel ? (cx + *x) : *x;
                const float ey = rel ? (cy + *y) : *y;
                const float cp1x = cx + (2.0f / 3.0f) * (aqx - cx);
                const float cp1y = cy + (2.0f / 3.0f) * (aqy - cy);
                const float cp2x = ex + (2.0f / 3.0f) * (aqx - ex);
                const float cp2y = ey + (2.0f / 3.0f) * (aqy - ey);
                out.push_back(
                    SvgPathCmd{SvgPathCmd::Type::CubicTo, cp1x, cp1y, cp2x, cp2y, ex, ey});
                cx = ex;
                cy = ey;
                last_cp_x = aqx;
                last_cp_y = aqy;
                prev_cmd = cmd;
                break;
            }
            case 'A':
            case 'a': {
                const auto rx = reader.read_number();
                const auto ry = reader.read_number();
                const auto xrot = reader.read_number();
                const auto large_arc = reader.read_flag();
                const auto sweep = reader.read_flag();
                const auto x = reader.read_number();
                const auto y = reader.read_number();
                if (!rx || !ry || !xrot || !large_arc || !sweep || !x || !y) return out;
                const float ex = rel ? (cx + *x) : *x;
                const float ey = rel ? (cy + *y) : *y;
                append_arc_as_cubics(
                    out, cx, cy, *rx, *ry, *xrot, *large_arc, *sweep, ex, ey);
                cx = ex;
                cy = ey;
                prev_cmd = cmd;
                break;
            }
            case 'Z':
            case 'z': {
                out.push_back(SvgPathCmd{SvgPathCmd::Type::Close, 0, 0, 0, 0, sx, sy});
                cx = sx;
                cy = sy;
                prev_cmd = cmd;
                cmd = '\0';
                break;
            }
            default:
                return out;
        }
    }
    return out;
}

SvgParseResult parse_svg(std::string_view xml_text) {
    XmlSvgParser parser(xml_text);
    return parser.parse();
}

}  // namespace dl::ui
