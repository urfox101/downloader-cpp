#pragma once

#include "dlcore/category.hpp"
#include "dlcore/task.hpp"
#include "resource_ids.hpp"
#include "rounded.hpp"
#include "win32_raii.hpp"

#include <dwmapi.h>

namespace dl::ui::theme {

// Palette mirrors the upstream Slint UI (gui/ui/widgets.slint + app.slint).
inline constexpr COLORREF kBgWindow = RGB(0xF6, 0xF8, 0xFB);
inline constexpr COLORREF kBgSurface = RGB(0xFF, 0xFF, 0xFF);
inline constexpr COLORREF kBgSidebar = RGB(0xF0, 0xF3, 0xF7);
inline constexpr COLORREF kBgSelected = RGB(0xDC, 0xEB, 0xFB);
inline constexpr COLORREF kBgHover = RGB(0xEA, 0xF4, 0xFD);
inline constexpr COLORREF kBgPressed = RGB(0xD6, 0xE9, 0xFB);
inline constexpr COLORREF kBgTrack = RGB(0xE6, 0xE9, 0xEE);
inline constexpr COLORREF kBgRowAlt = RGB(0xFB, 0xFC, 0xFE);
inline constexpr COLORREF kBgRowHover = RGB(0xF3, 0xF8, 0xFD);
inline constexpr COLORREF kBgSideHover = RGB(0xED, 0xF3, 0xFA);
inline constexpr COLORREF kBgDetails = RGB(0xFB, 0xFC, 0xFD);
inline constexpr COLORREF kBgStatusBar = RGB(0xEE, 0xF1, 0xF5);
inline constexpr COLORREF kBgDisabledField = RGB(0xF3, 0xF5, 0xF8);
inline constexpr COLORREF kBorder = RGB(0xDC, 0xE3, 0xEB);
inline constexpr COLORREF kBorderHover = RGB(0xB9, 0xC7, 0xD6);
inline constexpr COLORREF kSeparator = RGB(0xE3, 0xE6, 0xEA);
inline constexpr COLORREF kBorderFocus = RGB(0x15, 0x65, 0xC0);

inline constexpr COLORREF kTextPrimary = RGB(0x20, 0x2D, 0x3B);
inline constexpr COLORREF kTextSecondary = RGB(0x55, 0x65, 0x75);
inline constexpr COLORREF kTextMuted = RGB(0x6B, 0x77, 0x85);
inline constexpr COLORREF kTextFaint = RGB(0x8A, 0x96, 0xA3);
inline constexpr COLORREF kTextBody = RGB(0x44, 0x44, 0x44);
inline constexpr COLORREF kTextCell = RGB(0x55, 0x55, 0x55);
inline constexpr COLORREF kTextUrl = RGB(0x60, 0x70, 0x80);
inline constexpr COLORREF kTextDisabled = RGB(0x9A, 0x9A, 0x9A);

inline constexpr COLORREF kAccent = RGB(0x15, 0x65, 0xC0);
inline constexpr COLORREF kAccentStrong = RGB(0x0B, 0x5C, 0xAD);
inline constexpr COLORREF kAccentCyan = RGB(0x0E, 0xA5, 0xE9);
inline constexpr COLORREF kAccentHover = RGB(0x19, 0x76, 0xD2);
inline constexpr COLORREF kAccentPressed = RGB(0x0D, 0x4E, 0x9A);
inline constexpr COLORREF kSuccess = RGB(0x2E, 0x7D, 0x32);
inline constexpr COLORREF kWarning = RGB(0xE6, 0x7E, 0x22);
inline constexpr COLORREF kDanger = RGB(0xD3, 0x2F, 0x2F);

// Progress bar fills (upstream widgets.slint Bar) and the segment map.
inline constexpr COLORREF kBarDone = RGB(0x2E, 0xAA, 0x5C);
inline constexpr COLORREF kBarError = RGB(0xE5, 0x48, 0x4D);
inline constexpr COLORREF kBarPaused = RGB(0xF0, 0xA8, 0x30);
inline constexpr COLORREF kBarActive = RGB(0x1E, 0x88, 0xE5);
inline constexpr COLORREF kSegmentFill = RGB(0x42, 0xA5, 0xF5);

// Radii at 96 DPI; scale with scale_px().
inline constexpr int kRadiusCard = 8;
inline constexpr int kRadiusField = 6;

[[nodiscard]] constexpr COLORREF status_color(dlcore::Status s) noexcept {
    switch (s) {
        case dlcore::Status::Queued: return kTextSecondary;
        case dlcore::Status::Downloading: return kAccent;
        case dlcore::Status::Paused: return kWarning;
        case dlcore::Status::Verifying: return kAccentCyan;
        case dlcore::Status::Completed: return kSuccess;
        case dlcore::Status::Error: return kDanger;
    }
    return kTextSecondary;
}

[[nodiscard]] constexpr COLORREF verify_color(dlcore::VerifyState v) noexcept {
    switch (v) {
        case dlcore::VerifyState::Verifying: return kAccentCyan;
        case dlcore::VerifyState::Verified: return kSuccess;
        case dlcore::VerifyState::Failed: return kDanger;
        case dlcore::VerifyState::NoChecksum: return kTextSecondary;
        case dlcore::VerifyState::Unverified: return kWarning;
    }
    return kTextSecondary;
}

[[nodiscard]] constexpr IconId status_icon(dlcore::Status s) noexcept {
    switch (s) {
        case dlcore::Status::Queued: return IconId::StatusQueued;
        case dlcore::Status::Downloading: return IconId::StatusDownloading;
        case dlcore::Status::Paused: return IconId::StatusPaused;
        case dlcore::Status::Verifying: return IconId::StatusVerifying;
        case dlcore::Status::Completed: return IconId::StatusCompleted;
        case dlcore::Status::Error: return IconId::StatusError;
    }
    return IconId::StatusQueued;
}

[[nodiscard]] constexpr IconId category_icon(dlcore::Category c) noexcept {
    switch (c) {
        case dlcore::Category::Video: return IconId::CatVideo;
        case dlcore::Category::Audio: return IconId::CatMusic;
        case dlcore::Category::Archive: return IconId::CatArchives;
        case dlcore::Category::Document: return IconId::CatDocuments;
        case dlcore::Category::Program: return IconId::CatPrograms;
        case dlcore::Category::Image: return IconId::CatImages;
        case dlcore::Category::Other: return IconId::CatOther;
    }
    return IconId::CatOther;
}

// Category dot / name-bar colours (upstream app.slint), indexed like dlcore::Category.
[[nodiscard]] constexpr COLORREF category_color(dlcore::Category c) noexcept {
    switch (c) {
        case dlcore::Category::Video: return RGB(0x8E, 0x44, 0xAD);
        case dlcore::Category::Audio: return RGB(0xE6, 0x7E, 0x22);
        case dlcore::Category::Archive: return RGB(0xC0, 0x39, 0x2B);
        case dlcore::Category::Document: return RGB(0x29, 0x80, 0xB9);
        case dlcore::Category::Program: return RGB(0x16, 0xA0, 0x85);
        case dlcore::Category::Image: return RGB(0xD3, 0x54, 0x00);
        case dlcore::Category::Other: return RGB(0x7F, 0x8C, 0x8D);
    }
    return RGB(0x7F, 0x8C, 0x8D);
}

[[nodiscard]] constexpr COLORREF progress_color(dlcore::Status s) noexcept {
    switch (s) {
        case dlcore::Status::Completed: return kBarDone;
        case dlcore::Status::Error: return kBarError;
        case dlcore::Status::Paused: return kBarPaused;
        default: return kBarActive;
    }
}

[[nodiscard]] constexpr COLORREF status_text_color(dlcore::Status s) noexcept {
    switch (s) {
        case dlcore::Status::Completed: return kSuccess;
        case dlcore::Status::Error: return kDanger;
        default: return kTextBody;
    }
}

// Anti-aliased (GDI+) rounded rectangle; see rounded.hpp.
inline void draw_rounded_rect(
    HDC hdc,
    RECT rc,
    int radius,
    COLORREF fill,
    COLORREF border,
    int border_width = 1) noexcept {
    if (!hdc || rc.right <= rc.left || rc.bottom <= rc.top) return;
    if (border_width > 0) {
        rounded::fill_frame(hdc, rc, radius, fill, border, static_cast<float>(border_width));
    } else {
        rounded::fill(hdc, rc, radius, fill);
    }
}

inline void fill_rounded_rect(HDC hdc, RECT rc, int radius, COLORREF fill) noexcept {
    draw_rounded_rect(hdc, rc, radius, fill, fill, 0);
}

inline void enable_modern_window_chrome(HWND hwnd) noexcept {
    if (!hwnd) return;
    const BOOL dark_mode = FALSE;
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    DwmSetWindowAttribute(
        hwnd, static_cast<DWMWINDOWATTRIBUTE>(kDwmwaUseImmersiveDarkMode), &dark_mode,
        sizeof(dark_mode));

    constexpr DWORD kDwmwaWindowCornerPreference = 33;
    constexpr DWORD kDwmwcpRound = 2;
    DwmSetWindowAttribute(
        hwnd, static_cast<DWMWINDOWATTRIBUTE>(kDwmwaWindowCornerPreference), &kDwmwcpRound,
        sizeof(kDwmwcpRound));
}

}  // namespace dl::ui::theme
