#if __has_include("svg_parser.hpp")
#include "svg_parser.hpp"
#else
#include "../../src/gui/svg_parser.hpp"
#endif

#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << '\n';
        ++g_failures;
    }
}

#define EXPECT(x) expect((x), #x, __LINE__)

bool near_f(float a, float b, float eps = 1e-3f) noexcept {
    return std::abs(a - b) <= eps;
}

std::pair<float, float> eval_cubic(
    float x0, float y0, const dl::ui::SvgPathCmd& c, float t) noexcept {
    const float u = 1.0f - t;
    const float b0 = u * u * u;
    const float b1 = 3.0f * u * u * t;
    const float b2 = 3.0f * u * t * t;
    const float b3 = t * t * t;
    return {
        b0 * x0 + b1 * c.x1 + b2 * c.x2 + b3 * c.x,
        b0 * y0 + b1 * c.y1 + b2 * c.y2 + b3 * c.y,
    };
}

void test_colors() {
    using namespace dl::ui;
    const auto c3 = parse_svg_color("#f80");
    EXPECT(c3.has_value());
    if (c3) {
        EXPECT(c3->r == 255 && c3->g == 136 && c3->b == 0 && c3->a == 255);
    }

    const auto c6 = parse_svg_color("  #1565C0 ");
    EXPECT(c6.has_value());
    if (c6) {
        EXPECT(c6->r == 0x15 && c6->g == 0x65 && c6->b == 0xC0 && c6->a == 255);
    }

    const auto c8 = parse_svg_color("#0ea5e980");
    EXPECT(c8.has_value());
    if (c8) {
        EXPECT(c8->r == 0x0E && c8->g == 0xA5 && c8->b == 0xE9 && c8->a == 0x80);
    }

    const auto crgb = parse_svg_color("rgb(21, 101, 192)");
    EXPECT(crgb.has_value());
    if (crgb) {
        EXPECT(crgb->r == 21 && crgb->g == 101 && crgb->b == 192 && crgb->a == 255);
    }

    const auto crgb_pct = parse_svg_color("rgba(100%, 50%, 0%, 0.5)");
    EXPECT(crgb_pct.has_value());
    if (crgb_pct) {
        EXPECT(crgb_pct->r == 255 && crgb_pct->g == 128 && crgb_pct->b == 0 && crgb_pct->a == 128);
    }

    EXPECT(!parse_svg_color("#12345").has_value());
    EXPECT(!parse_svg_color("not-a-color").has_value());
}

void test_transforms() {
    using namespace dl::ui;
    const auto xf = parse_svg_transform("translate(10, 20) scale(2, 3)");
    const auto [x1, y1] = xf.apply(4.0f, 5.0f);
    EXPECT(near_f(x1, 18.0f) && near_f(y1, 35.0f));

    const auto rot = parse_svg_transform("rotate(90, 10, 10)");
    const auto [x2, y2] = rot.apply(15.0f, 10.0f);
    EXPECT(near_f(x2, 10.0f) && near_f(y2, 15.0f));

    const auto mat = parse_svg_transform("matrix(1 0 0 1 -3 7)");
    const auto [x3, y3] = mat.apply(5.0f, 2.0f);
    EXPECT(near_f(x3, 2.0f) && near_f(y3, 9.0f));
}

void test_path_commands_and_arcs() {
    using namespace dl::ui;

    // Implicit line-to after M/m, relative H/V, compact negative numbers, close Z
    const auto poly_cmds = parse_svg_path_data("M2 3 10 3v5h-4l-4-2z");
    EXPECT(poly_cmds.size() == 6);
    if (poly_cmds.size() == 6) {
        EXPECT(poly_cmds[0].type == SvgPathCmd::Type::MoveTo && near_f(poly_cmds[0].x, 2) &&
               near_f(poly_cmds[0].y, 3));
        EXPECT(poly_cmds[1].type == SvgPathCmd::Type::LineTo && near_f(poly_cmds[1].x, 10) &&
               near_f(poly_cmds[1].y, 3));
        EXPECT(poly_cmds[2].type == SvgPathCmd::Type::LineTo && near_f(poly_cmds[2].x, 10) &&
               near_f(poly_cmds[2].y, 8));
        EXPECT(poly_cmds[3].type == SvgPathCmd::Type::LineTo && near_f(poly_cmds[3].x, 6) &&
               near_f(poly_cmds[3].y, 8));
        EXPECT(poly_cmds[4].type == SvgPathCmd::Type::LineTo && near_f(poly_cmds[4].x, 2) &&
               near_f(poly_cmds[4].y, 6));
        EXPECT(poly_cmds[5].type == SvgPathCmd::Type::Close);
    }

    // Cubic C + smooth S reflection
    const auto cubic_cmds = parse_svg_path_data("M0 0 C2 4 6 4 8 0 S14 -4 16 0");
    EXPECT(cubic_cmds.size() == 3);
    if (cubic_cmds.size() == 3) {
        EXPECT(cubic_cmds[2].type == SvgPathCmd::Type::CubicTo);
        EXPECT(near_f(cubic_cmds[2].x1, 10.0f) && near_f(cubic_cmds[2].y1, -4.0f));
        EXPECT(near_f(cubic_cmds[2].x, 16.0f) && near_f(cubic_cmds[2].y, 0.0f));
    }

    // Quadratic Q + smooth T reflection elevated to cubics
    const auto quad_cmds = parse_svg_path_data("M0 0 Q4 8 8 0 T16 0");
    EXPECT(quad_cmds.size() == 3);
    if (quad_cmds.size() == 3) {
        EXPECT(quad_cmds[1].type == SvgPathCmd::Type::CubicTo);
        EXPECT(quad_cmds[2].type == SvgPathCmd::Type::CubicTo);
        const auto [mx1, my1] = eval_cubic(0.0f, 0.0f, quad_cmds[1], 0.5f);
        const auto [mx2, my2] = eval_cubic(8.0f, 0.0f, quad_cmds[2], 0.5f);
        EXPECT(near_f(mx1, 4.0f) && near_f(my1, 4.0f));
        EXPECT(near_f(mx2, 12.0f) && near_f(my2, -4.0f));
    }

    // Elliptical arc with compact flags '01' on circle radius 10 centered at (10, 10)
    const auto arc_cmds = parse_svg_path_data("M20 10 A10 10 0 0110 20");
    EXPECT(arc_cmds.size() >= 2);
    if (arc_cmds.size() >= 2) {
        const auto& last = arc_cmds.back();
        EXPECT(last.type == SvgPathCmd::Type::CubicTo);
        EXPECT(near_f(last.x, 10.0f) && near_f(last.y, 20.0f));
        const auto [mx, my] = eval_cubic(20.0f, 10.0f, last, 0.5f);
        const float dist = std::hypot(mx - 10.0f, my - 10.0f);
        EXPECT(near_f(dist, 10.0f, 0.02f));
    }

    // Degenerate zero-radius arc falls back to LineTo
    const auto deg_arc = parse_svg_path_data("M0 0 a0 5 0 0 1 10 10");
    EXPECT(deg_arc.size() == 2);
    if (deg_arc.size() == 2) {
        EXPECT(deg_arc[1].type == SvgPathCmd::Type::LineTo);
        EXPECT(near_f(deg_arc[1].x, 10.0f) && near_f(deg_arc[1].y, 10.0f));
    }
}

void test_svg_document_and_groups() {
    using namespace dl::ui;
    constexpr std::string_view kDoc = R"svg(<?xml version="1.0" encoding="UTF-8"?>
<!-- test icon -->
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
  <g opacity="0.5" transform="translate(2, 4)" fill="#1565C0" stroke="none">
    <rect x="1" y="2" width="10" height="8" rx="3"/>
    <g transform="scale(2)" stroke="#FFFFFF" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" opacity="0.5">
      <circle cx="5" cy="5" r="3"/>
      <ellipse cx="6" cy="6" rx="4" ry="2"/>
      <line x1="0" y1="0" x2="10" y2="10" fill="none"/>
      <polyline points="1,2 3,4 5,2" fill="none"/>
      <polygon points="0,0 4,0 2,4" fill-rule="evenodd"/>
    </g>
    <path d="M0 0 L8 8 Z" style="fill:none;stroke:#0EA5E9;stroke-opacity:0.75"/>
  </g>
</svg>)svg";

    const auto parsed = parse_svg(kDoc);
    EXPECT(static_cast<bool>(parsed));
    if (!parsed) return;

    const auto& doc = *parsed.document;
    EXPECT(near_f(doc.view_box.width, 32.0f) && near_f(doc.view_box.height, 32.0f));
    EXPECT(doc.elements.size() == 7);
    if (doc.elements.size() != 7) return;

    // 0: rect inherits rx->ry=3, opacity=0.5, translate(2,4)
    const auto* r = std::get_if<SvgRectShape>(&doc.elements[0].shape);
    EXPECT(r != nullptr);
    if (r) {
        EXPECT(near_f(r->rx, 3.0f) && near_f(r->ry, 3.0f));
    }
    EXPECT(near_f(doc.elements[0].style.opacity, 0.5f));
    const auto [rx0, ry0] = doc.elements[0].transform.apply(0.0f, 0.0f);
    EXPECT(near_f(rx0, 2.0f) && near_f(ry0, 4.0f));

    // 1..5: nested group has translate(2,4)*scale(2) and opacity=0.25
    EXPECT(std::holds_alternative<SvgCircleShape>(doc.elements[1].shape));
    EXPECT(near_f(doc.elements[1].style.opacity, 0.25f));
    EXPECT(doc.elements[1].style.line_cap == SvgLineCap::Round);
    EXPECT(doc.elements[1].style.line_join == SvgLineJoin::Round);
    const auto [cx, cy] = doc.elements[1].transform.apply(5.0f, 5.0f);
    EXPECT(near_f(cx, 12.0f) && near_f(cy, 14.0f));

    EXPECT(std::holds_alternative<SvgEllipseShape>(doc.elements[2].shape));
    EXPECT(std::holds_alternative<SvgLineShape>(doc.elements[3].shape));

    const auto* pl = std::get_if<SvgPolyShape>(&doc.elements[4].shape);
    EXPECT(pl != nullptr && !pl->closed && pl->points.size() == 3);

    const auto* pg = std::get_if<SvgPolyShape>(&doc.elements[5].shape);
    EXPECT(pg != nullptr && pg->closed && pg->points.size() == 3);
    EXPECT(doc.elements[5].style.fill_rule == SvgFillRule::EvenOdd);

    // 6: path after nested </g> popped back to outer group opacity=0.5 and inline style override
    EXPECT(std::holds_alternative<SvgPathShape>(doc.elements[6].shape));
    EXPECT(near_f(doc.elements[6].style.opacity, 0.5f));
    EXPECT(doc.elements[6].style.fill.is_none);
    EXPECT(!doc.elements[6].style.stroke.is_none);
    EXPECT(near_f(doc.elements[6].style.stroke_opacity, 0.75f));

    // Error cases
    EXPECT(!parse_svg("<not_svg/>"));
    EXPECT(!parse_svg("<svg viewBox=\"0 0 -5 10\"></svg>"));
}

void test_icon_pack_directory(const std::filesystem::path& icons_dir) {
    namespace fs = std::filesystem;
    EXPECT(fs::exists(icons_dir) && fs::is_directory(icons_dir));
    if (!fs::exists(icons_dir)) return;

    struct ExpectedIcon {
        const char* filename;
        float expected_size;
    };
    static constexpr std::array<ExpectedIcon, 35> kExpected = {{
        {"app.svg", 64.0f},
        {"add.svg", 24.0f},
        {"start.svg", 24.0f},
        {"pause.svg", 24.0f},
        {"start_all.svg", 24.0f},
        {"pause_all.svg", 24.0f},
        {"delete.svg", 24.0f},
        {"clear.svg", 24.0f},
        {"settings.svg", 24.0f},
        {"compact.svg", 24.0f},
        {"language.svg", 24.0f},
        {"import_queue.svg", 24.0f},
        {"export_queue.svg", 24.0f},
        {"folder.svg", 24.0f},
        {"info.svg", 24.0f},
        {"search.svg", 24.0f},
        {"speed.svg", 24.0f},
        {"cat_all.svg", 24.0f},
        {"cat_active.svg", 24.0f},
        {"cat_completed.svg", 24.0f},
        {"cat_video.svg", 24.0f},
        {"cat_music.svg", 24.0f},
        {"cat_archives.svg", 24.0f},
        {"cat_documents.svg", 24.0f},
        {"cat_programs.svg", 24.0f},
        {"cat_images.svg", 24.0f},
        {"cat_other.svg", 24.0f},
        {"status_queued.svg", 24.0f},
        {"status_downloading.svg", 24.0f},
        {"status_paused.svg", 24.0f},
        {"status_verifying.svg", 24.0f},
        {"status_completed.svg", 24.0f},
        {"status_error.svg", 24.0f},
        {"shield_check.svg", 24.0f},
        {"shield_fail.svg", 24.0f},
    }};

    for (const auto& item : kExpected) {
        const fs::path p = icons_dir / item.filename;
        if (!fs::exists(p)) {
            std::cerr << "Missing icon file: " << p << '\n';
            ++g_failures;
            continue;
        }
        std::ifstream in(p, std::ios::binary);
        EXPECT(static_cast<bool>(in));
        std::ostringstream oss;
        oss << in.rdbuf();
        const auto parsed = dl::ui::parse_svg(oss.str());
        if (!parsed) {
            std::cerr << "Failed parsing " << p << ": " << parsed.error << '\n';
            ++g_failures;
            continue;
        }
        const auto& doc = *parsed.document;
        EXPECT(near_f(doc.view_box.width, item.expected_size));
        EXPECT(near_f(doc.view_box.height, item.expected_size));
        EXPECT(!doc.elements.empty());
        for (const auto& elem : doc.elements) {
            EXPECT(std::isfinite(elem.style.stroke_width) && elem.style.stroke_width >= 0.0f);
            EXPECT(std::isfinite(elem.style.opacity) && elem.style.opacity >= 0.0f &&
                   elem.style.opacity <= 1.0f);
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    test_colors();
    test_transforms();
    test_path_commands_and_arcs();
    test_svg_document_and_groups();

    if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
        test_icon_pack_directory(argv[1]);
    } else {
        const std::filesystem::path fallback = "assets/icons";
        if (std::filesystem::exists(fallback)) {
            test_icon_pack_directory(fallback);
        }
    }

    if (g_failures != 0) {
        std::cerr << "SVG parser tests failed: " << g_failures << " assertion(s)\n";
        return 1;
    }
    std::cout << "All SVG parser tests passed.\n";
    return 0;
}
