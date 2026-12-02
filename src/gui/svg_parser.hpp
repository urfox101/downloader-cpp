#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace dl::ui {

struct SvgViewBox {
    float x{0.0f};
    float y{0.0f};
    float width{24.0f};
    float height{24.0f};
};

struct SvgColor {
    std::uint8_t r{0};
    std::uint8_t g{0};
    std::uint8_t b{0};
    std::uint8_t a{255};
};

struct SvgPaint {
    bool is_none{true};
    SvgColor color{};

    [[nodiscard]] static constexpr SvgPaint none() noexcept { return {true, {}}; }
    [[nodiscard]] static constexpr SvgPaint solid(SvgColor c) noexcept { return {false, c}; }
};

enum class SvgLineCap : std::uint8_t {
    Butt = 0,
    Round = 1,
    Square = 2,
};

enum class SvgLineJoin : std::uint8_t {
    Miter = 0,
    Round = 1,
    Bevel = 2,
};

enum class SvgFillRule : std::uint8_t {
    NonZero = 0,
    EvenOdd = 1,
};

struct SvgStyle {
    SvgPaint fill{SvgPaint::solid({0, 0, 0, 255})};
    SvgPaint stroke{SvgPaint::none()};
    float stroke_width{1.0f};
    SvgLineCap line_cap{SvgLineCap::Butt};
    SvgLineJoin line_join{SvgLineJoin::Miter};
    SvgFillRule fill_rule{SvgFillRule::NonZero};
    float opacity{1.0f};
    float fill_opacity{1.0f};
    float stroke_opacity{1.0f};
};

struct SvgTransform {
    float m11{1.0f};
    float m12{0.0f};
    float m21{0.0f};
    float m22{1.0f};
    float dx{0.0f};
    float dy{0.0f};

    [[nodiscard]] static constexpr SvgTransform identity() noexcept { return {}; }
    [[nodiscard]] static constexpr SvgTransform translate(float tx, float ty) noexcept {
        return {1.0f, 0.0f, 0.0f, 1.0f, tx, ty};
    }
    [[nodiscard]] static constexpr SvgTransform scale(float sx, float sy) noexcept {
        return {sx, 0.0f, 0.0f, sy, 0.0f, 0.0f};
    }
    [[nodiscard]] static SvgTransform rotate(float degrees, float cx = 0.0f, float cy = 0.0f) noexcept;

    [[nodiscard]] constexpr SvgTransform multiply(const SvgTransform& rhs) const noexcept {
        return {
            m11 * rhs.m11 + m21 * rhs.m12,
            m12 * rhs.m11 + m22 * rhs.m12,
            m11 * rhs.m21 + m21 * rhs.m22,
            m12 * rhs.m21 + m22 * rhs.m22,
            m11 * rhs.dx + m21 * rhs.dy + dx,
            m12 * rhs.dx + m22 * rhs.dy + dy,
        };
    }

    [[nodiscard]] constexpr std::pair<float, float> apply(float x, float y) const noexcept {
        return {m11 * x + m21 * y + dx, m12 * x + m22 * y + dy};
    }

    [[nodiscard]] constexpr bool is_identity() const noexcept {
        return m11 == 1.0f && m12 == 0.0f && m21 == 0.0f && m22 == 1.0f && dx == 0.0f &&
               dy == 0.0f;
    }
};

struct SvgPathCmd {
    enum class Type : std::uint8_t {
        MoveTo = 0,
        LineTo = 1,
        CubicTo = 2,
        Close = 3,
    };

    Type type{Type::MoveTo};
    float x1{0.0f};
    float y1{0.0f};
    float x2{0.0f};
    float y2{0.0f};
    float x{0.0f};
    float y{0.0f};
};

struct SvgPathShape {
    std::vector<SvgPathCmd> commands;
};

struct SvgRectShape {
    float x{0.0f};
    float y{0.0f};
    float width{0.0f};
    float height{0.0f};
    float rx{0.0f};
    float ry{0.0f};
};

struct SvgCircleShape {
    float cx{0.0f};
    float cy{0.0f};
    float r{0.0f};
};

struct SvgEllipseShape {
    float cx{0.0f};
    float cy{0.0f};
    float rx{0.0f};
    float ry{0.0f};
};

struct SvgLineShape {
    float x1{0.0f};
    float y1{0.0f};
    float x2{0.0f};
    float y2{0.0f};
};

struct SvgPolyShape {
    std::vector<std::pair<float, float>> points;
    bool closed{false};
};

using SvgShapeVariant = std::variant<
    SvgPathShape,
    SvgRectShape,
    SvgCircleShape,
    SvgEllipseShape,
    SvgLineShape,
    SvgPolyShape>;

struct SvgElement {
    SvgStyle style{};
    SvgTransform transform{};
    SvgShapeVariant shape;
};

struct SvgDocument {
    SvgViewBox view_box{};
    std::vector<SvgElement> elements;
};

struct SvgParseResult {
    std::optional<SvgDocument> document;
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return document.has_value(); }
};

[[nodiscard]] SvgParseResult parse_svg(std::string_view xml_text);
[[nodiscard]] std::optional<SvgColor> parse_svg_color(std::string_view value);
[[nodiscard]] std::vector<SvgPathCmd> parse_svg_path_data(std::string_view d);
[[nodiscard]] SvgTransform parse_svg_transform(std::string_view value);

}  // namespace dl::ui
