#pragma once

#include "dlcore/category.hpp"
#include "dlcore/task.hpp"
#include "resource_ids.hpp"
#include "win32_raii.hpp"

#include <dwmapi.h>

namespace dl::ui::theme {

inline constexpr COLORREF kBgWindow = RGB(0xF5, 0xF7, 0xFA);
inline constexpr COLORREF kBgSurface = RGB(0xFF, 0xFF, 0xFF);
inline constexpr COLORREF kBgSidebar = RGB(0xF0, 0xF3, 0xF7);
inline constexpr COLORREF kBgSelected = RGB(0xE3, 0xF0, 0xFC);
inline constexpr COLORREF kBgHover = RGB(0xEA, 0xEF, 0xF5);
inline constexpr COLORREF kBgPressed = RGB(0xDA, 0xE5, 0xF2);
inline constexpr COLORREF kBgTrack = RGB(0xE2, 0xE8, 0xF0);
inline constexpr COLORREF kBorder = RGB(0xDC, 0xE2, 0xEA);
inline constexpr COLORREF kBorderFocus = RGB(0x15, 0x65, 0xC0);

inline constexpr COLORREF kTextPrimary = RGB(0x1A, 0x20, 0x2C);
inline constexpr COLORREF kTextSecondary = RGB(0x5A, 0x65, 0x77);
inline constexpr COLORREF kTextDisabled = RGB(0x9C, 0xA6, 0xB5);

inline constexpr COLORREF kAccent = RGB(0x15, 0x65, 0xC0);
inline constexpr COLORREF kAccentCyan = RGB(0x0E, 0xA5, 0xE9);
inline constexpr COLORREF kAccentHover = RGB(0x19, 0x76, 0xD2);
inline constexpr COLORREF kSuccess = RGB(0x1E, 0x8E, 0x3E);
inline constexpr COLORREF kWarning = RGB(0xE6, 0x7E, 0x22);
inline constexpr COLORREF kDanger = RGB(0xD3, 0x2F, 0x2F);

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

inline void draw_rounded_rect(
    HDC hdc,
    RECT rc,
    int radius,
    COLORREF fill,
    COLORREF border,
    int border_width = 1) noexcept {
    if (!hdc || rc.right <= rc.left || rc.bottom <= rc.top) return;

    const int ellipse = std::max(0, radius * 2);
    UniqueBrush brush(CreateSolidBrush(fill));
    UniquePen pen(
        border_width > 0 ? CreatePen(PS_SOLID, border_width, border)
                         : static_cast<HPEN>(nullptr));

    HGDIOBJ old_brush = SelectObject(hdc, brush.get());
    HGDIOBJ old_pen = SelectObject(
        hdc, pen ? static_cast<HGDIOBJ>(pen.get()) : GetStockObject(NULL_PEN));

    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, ellipse, ellipse);

    SelectObject(hdc, old_pen);
    SelectObject(hdc, old_brush);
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
