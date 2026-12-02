#include "svg_icons.hpp"

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objidl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus

#include <gdiplus.h>

namespace dl::ui {

namespace {

static_assert(sizeof(std::uintptr_t) == sizeof(ULONG_PTR));

std::mutex g_gdip_mu;
ULONG_PTR g_gdip_token = 0;
std::size_t g_gdip_refs = 0;

bool acquire_gdiplus() noexcept {
    std::lock_guard lock(g_gdip_mu);
    if (g_gdip_refs == 0) {
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&g_gdip_token, &input, nullptr) != Gdiplus::Ok) {
            g_gdip_token = 0;
            return false;
        }
    }
    ++g_gdip_refs;
    return true;
}

void release_gdiplus() noexcept {
    std::lock_guard lock(g_gdip_mu);
    if (g_gdip_refs == 0) return;
    --g_gdip_refs;
    if (g_gdip_refs == 0 && g_gdip_token != 0) {
        Gdiplus::GdiplusShutdown(g_gdip_token);
        g_gdip_token = 0;
    }
}

struct CacheKey {
    std::uint16_t id{0};
    int px{24};
    bool has_tint{false};
    COLORREF tint{0};

    bool operator==(const CacheKey& other) const noexcept = default;
};

struct CacheKeyHash {
    std::size_t operator()(const CacheKey& k) const noexcept {
        std::size_t h = std::hash<std::uint16_t>{}(k.id);
        h ^= std::hash<int>{}(k.px) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
        h ^= std::hash<bool>{}(k.has_tint) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
        h ^= std::hash<COLORREF>{}(k.tint) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
        return h;
    }
};

[[nodiscard]] Gdiplus::Color resolve_paint_color(
    const SvgPaint& paint,
    float combined_opacity,
    std::optional<COLORREF> tint) noexcept {
    const float alpha_f = std::clamp(
        (static_cast<float>(paint.color.a) / 255.0f) * combined_opacity, 0.0f, 1.0f);
    const auto a = static_cast<BYTE>(std::lround(alpha_f * 255.0f));
    if (tint) {
        return Gdiplus::Color(a, GetRValue(*tint), GetGValue(*tint), GetBValue(*tint));
    }
    return Gdiplus::Color(a, paint.color.r, paint.color.g, paint.color.b);
}

[[nodiscard]] Gdiplus::LineCap to_gdip_cap(SvgLineCap cap) noexcept {
    switch (cap) {
        case SvgLineCap::Butt: return Gdiplus::LineCapFlat;
        case SvgLineCap::Round: return Gdiplus::LineCapRound;
        case SvgLineCap::Square: return Gdiplus::LineCapSquare;
    }
    return Gdiplus::LineCapFlat;
}

[[nodiscard]] Gdiplus::LineJoin to_gdip_join(SvgLineJoin join) noexcept {
    switch (join) {
        case SvgLineJoin::Miter: return Gdiplus::LineJoinMiterClipped;
        case SvgLineJoin::Round: return Gdiplus::LineJoinRound;
        case SvgLineJoin::Bevel: return Gdiplus::LineJoinBevel;
    }
    return Gdiplus::LineJoinMiterClipped;
}

void add_rounded_rect_to_path(Gdiplus::GraphicsPath& path, const SvgRectShape& r) {
    if (r.rx <= 1e-4f || r.ry <= 1e-4f) {
        path.AddRectangle(Gdiplus::RectF(r.x, r.y, r.width, r.height));
        return;
    }
    const float dx = std::min(r.rx * 2.0f, r.width);
    const float dy = std::min(r.ry * 2.0f, r.height);
    const float right = r.x + r.width;
    const float bottom = r.y + r.height;

    path.StartFigure();
    path.AddArc(r.x, r.y, dx, dy, 180.0f, 90.0f);
    path.AddArc(right - dx, r.y, dx, dy, 270.0f, 90.0f);
    path.AddArc(right - dx, bottom - dy, dx, dy, 0.0f, 90.0f);
    path.AddArc(r.x, bottom - dy, dx, dy, 90.0f, 90.0f);
    path.CloseFigure();
}

void build_element_path(const SvgElement& elem, Gdiplus::GraphicsPath& path) {
    path.SetFillMode(
        elem.style.fill_rule == SvgFillRule::EvenOdd ? Gdiplus::FillModeAlternate
                                                     : Gdiplus::FillModeWinding);

    std::visit(
        [&](const auto& shape) {
            using T = std::decay_t<decltype(shape)>;
            if constexpr (std::is_same_v<T, SvgPathShape>) {
                float cx = 0.0f;
                float cy = 0.0f;
                float sx = 0.0f;
                float sy = 0.0f;
                for (const auto& cmd : shape.commands) {
                    switch (cmd.type) {
                        case SvgPathCmd::Type::MoveTo:
                            path.StartFigure();
                            cx = cmd.x;
                            cy = cmd.y;
                            sx = cx;
                            sy = cy;
                            break;
                        case SvgPathCmd::Type::LineTo:
                            path.AddLine(cx, cy, cmd.x, cmd.y);
                            cx = cmd.x;
                            cy = cmd.y;
                            break;
                        case SvgPathCmd::Type::CubicTo:
                            path.AddBezier(cx, cy, cmd.x1, cmd.y1, cmd.x2, cmd.y2, cmd.x, cmd.y);
                            cx = cmd.x;
                            cy = cmd.y;
                            break;
                        case SvgPathCmd::Type::Close:
                            path.CloseFigure();
                            cx = sx;
                            cy = sy;
                            break;
                    }
                }
            } else if constexpr (std::is_same_v<T, SvgRectShape>) {
                add_rounded_rect_to_path(path, shape);
            } else if constexpr (std::is_same_v<T, SvgCircleShape>) {
                path.AddEllipse(
                    shape.cx - shape.r, shape.cy - shape.r, shape.r * 2.0f, shape.r * 2.0f);
            } else if constexpr (std::is_same_v<T, SvgEllipseShape>) {
                path.AddEllipse(
                    shape.cx - shape.rx, shape.cy - shape.ry, shape.rx * 2.0f, shape.ry * 2.0f);
            } else if constexpr (std::is_same_v<T, SvgLineShape>) {
                path.AddLine(shape.x1, shape.y1, shape.x2, shape.y2);
            } else if constexpr (std::is_same_v<T, SvgPolyShape>) {
                if (shape.points.size() >= 2) {
                    std::vector<Gdiplus::PointF> pts;
                    pts.reserve(shape.points.size());
                    for (const auto& [px_pt, py_pt] : shape.points) {
                        pts.emplace_back(px_pt, py_pt);
                    }
                    path.AddLines(pts.data(), static_cast<INT>(pts.size()));
                    if (shape.closed) path.CloseFigure();
                }
            }
        },
        elem.shape);
}

[[nodiscard]] std::unique_ptr<Gdiplus::Bitmap> rasterize_svg(
    const SvgDocument& doc, int px, std::optional<COLORREF> tint) {
    const int size = std::max(1, px);
    auto bmp = std::make_unique<Gdiplus::Bitmap>(size, size, PixelFormat32bppPARGB);
    if (!bmp || bmp->GetLastStatus() != Gdiplus::Ok) return nullptr;

    Gdiplus::Graphics g(bmp.get());
    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));

    const float vw = std::max(1e-4f, doc.view_box.width);
    const float vh = std::max(1e-4f, doc.view_box.height);
    const float fit_scale = std::min(static_cast<float>(size) / vw, static_cast<float>(size) / vh);
    const float off_x =
        (static_cast<float>(size) - vw * fit_scale) * 0.5f - doc.view_box.x * fit_scale;
    const float off_y =
        (static_cast<float>(size) - vh * fit_scale) * 0.5f - doc.view_box.y * fit_scale;

    Gdiplus::Matrix base_xf;
    base_xf.Translate(off_x, off_y);
    base_xf.Scale(fit_scale, fit_scale);

    for (const auto& elem : doc.elements) {
        Gdiplus::GraphicsPath path;
        build_element_path(elem, path);

        Gdiplus::Matrix elem_xf(
            elem.transform.m11, elem.transform.m12, elem.transform.m21, elem.transform.m22,
            elem.transform.dx, elem.transform.dy);

        Gdiplus::Matrix world_xf;
        world_xf.Multiply(&base_xf, Gdiplus::MatrixOrderAppend);
        world_xf.Multiply(&elem_xf, Gdiplus::MatrixOrderPrepend);
        g.SetTransform(&world_xf);

        if (!elem.style.fill.is_none) {
            const float alpha = elem.style.opacity * elem.style.fill_opacity;
            if (alpha > 0.0f) {
                Gdiplus::SolidBrush brush(resolve_paint_color(elem.style.fill, alpha, tint));
                g.FillPath(&brush, &path);
            }
        }
        if (!elem.style.stroke.is_none && elem.style.stroke_width > 0.0f) {
            const float alpha = elem.style.opacity * elem.style.stroke_opacity;
            if (alpha > 0.0f) {
                Gdiplus::Pen pen(
                    resolve_paint_color(elem.style.stroke, alpha, tint), elem.style.stroke_width);
                const auto cap = to_gdip_cap(elem.style.line_cap);
                pen.SetStartCap(cap);
                pen.SetEndCap(cap);
                pen.SetLineJoin(to_gdip_join(elem.style.line_join));
                g.DrawPath(&pen, &path);
            }
        }
    }

    return bmp;
}

[[nodiscard]] UniqueBitmap gdip_bitmap_to_dib(Gdiplus::Bitmap& bmp) {
    const int w = static_cast<int>(bmp.GetWidth());
    const int h = static_cast<int>(bmp.GetHeight());
    if (w <= 0 || h <= 0) return {};

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;  // top-down 32-bit DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    UniqueBitmap dib(CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    ReleaseDC(nullptr, screen);
    if (!dib || !bits) return {};

    Gdiplus::Rect rect(0, 0, w, h);
    Gdiplus::BitmapData data{};
    if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &data) !=
        Gdiplus::Ok) {
        return {};
    }

    const std::size_t row_bytes = static_cast<std::size_t>(w) * 4U;
    auto* dst = static_cast<std::uint8_t*>(bits);
    const auto* src = static_cast<const std::uint8_t*>(data.Scan0);
    for (int y = 0; y < h; ++y) {
        std::memcpy(dst + static_cast<std::size_t>(y) * row_bytes, src + y * data.Stride, row_bytes);
    }
    bmp.UnlockBits(&data);
    return dib;
}

}  // namespace

GdiplusScope::GdiplusScope() noexcept {
    if (acquire_gdiplus()) {
        token_ = static_cast<std::uintptr_t>(g_gdip_token);
        initialized_ = true;
    }
}

GdiplusScope::~GdiplusScope() noexcept {
    if (initialized_) {
        release_gdiplus();
        token_ = 0;
        initialized_ = false;
    }
}

GdiplusScope::GdiplusScope(GdiplusScope&& other) noexcept
    : token_(other.token_), initialized_(other.initialized_) {
    other.token_ = 0;
    other.initialized_ = false;
}

GdiplusScope& GdiplusScope::operator=(GdiplusScope&& other) noexcept {
    if (this != &other) {
        if (initialized_) {
            release_gdiplus();
        }
        token_ = other.token_;
        initialized_ = other.initialized_;
        other.token_ = 0;
        other.initialized_ = false;
    }
    return *this;
}

struct SvgIconRegistry::Impl {
    explicit Impl(HINSTANCE instance) noexcept : hinst(instance), gdip_guard() {}

    HINSTANCE hinst{nullptr};
    GdiplusScope gdip_guard;
    std::mutex mu;
    std::unordered_map<std::uint16_t, SvgDocument> docs;
    std::unordered_map<CacheKey, std::unique_ptr<Gdiplus::Bitmap>, CacheKeyHash> gdip_cache;
    std::unordered_map<CacheKey, UniqueBitmap, CacheKeyHash> bmp_cache;
    std::unordered_map<CacheKey, UniqueIcon, CacheKeyHash> icon_cache;

    const SvgDocument* load_doc_locked(IconId id) {
        const auto raw_id = static_cast<std::uint16_t>(id);
        if (const auto it = docs.find(raw_id); it != docs.end()) {
            return &it->second;
        }
        HINSTANCE mod = hinst ? hinst : GetModuleHandleW(nullptr);
        HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(raw_id), RT_RCDATA);
        if (!res) return nullptr;
        HGLOBAL loaded = LoadResource(mod, res);
        if (!loaded) return nullptr;
        const DWORD sz = SizeofResource(mod, res);
        const void* ptr = LockResource(loaded);
        if (!ptr || sz == 0) return nullptr;

        const std::string_view xml(static_cast<const char*>(ptr), sz);
        auto parsed = parse_svg(xml);
        if (!parsed) return nullptr;
        auto [it, inserted] = docs.emplace(raw_id, std::move(*parsed.document));
        (void)inserted;
        return &it->second;
    }

    Gdiplus::Bitmap* get_gdip_locked(IconId id, int px, std::optional<COLORREF> tint) {
        const int sz = std::max(1, px);
        const CacheKey key{static_cast<std::uint16_t>(id), sz, tint.has_value(), tint.value_or(0)};
        if (const auto it = gdip_cache.find(key); it != gdip_cache.end()) {
            return it->second.get();
        }
        const SvgDocument* doc = load_doc_locked(id);
        if (!doc) return nullptr;
        auto bmp = rasterize_svg(*doc, sz, tint);
        if (!bmp) return nullptr;
        Gdiplus::Bitmap* raw = bmp.get();
        gdip_cache.emplace(key, std::move(bmp));
        return raw;
    }
};

SvgIconRegistry::SvgIconRegistry(HINSTANCE hinst)
    : impl_(std::make_unique<Impl>(hinst)) {}

SvgIconRegistry::~SvgIconRegistry() = default;
SvgIconRegistry::SvgIconRegistry(SvgIconRegistry&&) noexcept = default;
SvgIconRegistry& SvgIconRegistry::operator=(SvgIconRegistry&&) noexcept = default;

const SvgDocument* SvgIconRegistry::get_document(IconId id) {
    if (!impl_) return nullptr;
    std::lock_guard lock(impl_->mu);
    return impl_->load_doc_locked(id);
}

bool SvgIconRegistry::draw(
    HDC hdc, IconId id, RECT rc, std::optional<COLORREF> tint, std::uint8_t alpha) {
    if (!impl_ || !hdc || alpha == 0) return false;
    const int rw = rc.right - rc.left;
    const int rh = rc.bottom - rc.top;
    if (rw <= 0 || rh <= 0) return false;
    const int px = std::min(rw, rh);

    std::lock_guard lock(impl_->mu);
    Gdiplus::Bitmap* bmp = impl_->get_gdip_locked(id, px, tint);
    if (!bmp) return false;

    Gdiplus::Graphics g(hdc);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

    const int dx = rc.left + (rw - px) / 2;
    const int dy = rc.top + (rh - px) / 2;
    const Gdiplus::Rect dest(dx, dy, px, px);

    if (alpha < 255) {
        Gdiplus::ImageAttributes attrs;
        const float a = static_cast<float>(alpha) / 255.0f;
        const Gdiplus::ColorMatrix cm = {{
            {1.0f, 0.0f, 0.0f, 0.0f, 0.0f},
            {0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
            {0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
            {0.0f, 0.0f, 0.0f, a, 0.0f},
            {0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        }};
        attrs.SetColorMatrix(&cm, Gdiplus::ColorMatrixFlagsDefault, Gdiplus::ColorAdjustTypeBitmap);
        return g.DrawImage(
                   bmp, dest, 0, 0, static_cast<INT>(bmp->GetWidth()),
                   static_cast<INT>(bmp->GetHeight()), Gdiplus::UnitPixel, &attrs) == Gdiplus::Ok;
    }
    return g.DrawImage(bmp, dest) == Gdiplus::Ok;
}

UniqueBitmap SvgIconRegistry::render_bitmap(
    IconId id, int px, std::optional<COLORREF> tint) {
    if (!impl_) return {};
    std::lock_guard lock(impl_->mu);
    const SvgDocument* doc = impl_->load_doc_locked(id);
    if (!doc) return {};
    auto bmp = rasterize_svg(*doc, px, tint);
    if (!bmp) return {};
    return gdip_bitmap_to_dib(*bmp);
}

UniqueIcon SvgIconRegistry::render_icon(
    IconId id, int px, std::optional<COLORREF> tint) {
    if (!impl_) return {};
    std::lock_guard lock(impl_->mu);
    const SvgDocument* doc = impl_->load_doc_locked(id);
    if (!doc) return {};
    auto bmp = rasterize_svg(*doc, px, tint);
    if (!bmp) return {};
    HICON hicon = nullptr;
    if (bmp->GetHICON(&hicon) != Gdiplus::Ok || !hicon) return {};
    return UniqueIcon(hicon);
}

HBITMAP SvgIconRegistry::cached_bitmap(IconId id, int px, std::optional<COLORREF> tint) {
    if (!impl_) return nullptr;
    const int sz = std::max(1, px);
    const CacheKey key{static_cast<std::uint16_t>(id), sz, tint.has_value(), tint.value_or(0)};
    std::lock_guard lock(impl_->mu);
    if (const auto it = impl_->bmp_cache.find(key); it != impl_->bmp_cache.end()) {
        return it->second.get();
    }
    Gdiplus::Bitmap* bmp = impl_->get_gdip_locked(id, sz, tint);
    if (!bmp) return nullptr;
    UniqueBitmap dib = gdip_bitmap_to_dib(*bmp);
    if (!dib) return nullptr;
    HBITMAP raw = dib.get();
    impl_->bmp_cache.emplace(key, std::move(dib));
    return raw;
}

HICON SvgIconRegistry::cached_icon(IconId id, int px, std::optional<COLORREF> tint) {
    if (!impl_) return nullptr;
    const int sz = std::max(1, px);
    const CacheKey key{static_cast<std::uint16_t>(id), sz, tint.has_value(), tint.value_or(0)};
    std::lock_guard lock(impl_->mu);
    if (const auto it = impl_->icon_cache.find(key); it != impl_->icon_cache.end()) {
        return it->second.get();
    }
    Gdiplus::Bitmap* bmp = impl_->get_gdip_locked(id, sz, tint);
    if (!bmp) return nullptr;
    HICON hicon = nullptr;
    if (bmp->GetHICON(&hicon) != Gdiplus::Ok || !hicon) return nullptr;
    UniqueIcon owned(hicon);
    HICON raw = owned.get();
    impl_->icon_cache.emplace(key, std::move(owned));
    return raw;
}

void SvgIconRegistry::clear_cache() noexcept {
    if (!impl_) return;
    std::lock_guard lock(impl_->mu);
    impl_->gdip_cache.clear();
    impl_->bmp_cache.clear();
    impl_->icon_cache.clear();
}

}  // namespace dl::ui
