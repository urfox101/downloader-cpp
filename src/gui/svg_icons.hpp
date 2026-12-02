#pragma once

#include "resource_ids.hpp"
#include "svg_parser.hpp"
#include "win32_raii.hpp"

#include <cstdint>
#include <memory>
#include <optional>

namespace dl::ui {

class SvgIconRegistry final {
public:
    explicit SvgIconRegistry(HINSTANCE hinst = GetModuleHandleW(nullptr));
    ~SvgIconRegistry();

    SvgIconRegistry(const SvgIconRegistry&) = delete;
    SvgIconRegistry& operator=(const SvgIconRegistry&) = delete;
    SvgIconRegistry(SvgIconRegistry&&) noexcept;
    SvgIconRegistry& operator=(SvgIconRegistry&&) noexcept;

    [[nodiscard]] const SvgDocument* get_document(IconId id);

    // Draws the icon centered inside `rc` using GDI+ high-quality anti-aliasing.
    bool draw(
        HDC hdc,
        IconId id,
        RECT rc,
        std::optional<COLORREF> tint = std::nullopt,
        std::uint8_t alpha = 255);

    // Returns a new caller-owned 32-bit premultiplied ARGB bitmap or icon.
    [[nodiscard]] UniqueBitmap render_bitmap(
        IconId id, int px, std::optional<COLORREF> tint = std::nullopt);
    [[nodiscard]] UniqueIcon render_icon(
        IconId id, int px, std::optional<COLORREF> tint = std::nullopt);

    // Returns a cached registry-owned handle (do NOT destroy manually).
    [[nodiscard]] HBITMAP cached_bitmap(
        IconId id, int px, std::optional<COLORREF> tint = std::nullopt);
    [[nodiscard]] HICON cached_icon(
        IconId id, int px, std::optional<COLORREF> tint = std::nullopt);

    void clear_cache() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dl::ui
