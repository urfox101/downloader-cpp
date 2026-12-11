#pragma once

// Constants, spec tables and pure helpers shared by the MainWindow translation units
// (main_window*.cpp). Helpers used by a single unit stay file-local there.

#include <windows.h>

#include "dlcore/manager.hpp"
#include "dlcore/util.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "svg_icons.hpp"
#include "win32_raii.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace dl::ui::main_window {

// One-shot timer that runs a refresh deferred by the throttle (TIMER_UI_TICK is 1).
inline constexpr UINT_PTR kTimerRefreshDefer = 2;
// Event-driven refreshes run at most this often (10 per second).
inline constexpr ULONGLONG kMinRefreshGapMs = 100;

// Controls added by the Rust-style layout (not used by app.rc, so kept local).
inline constexpr int kIdcBtnTools = 1111;
inline constexpr int kIdcBtnStatusTray = 1112;
inline constexpr int kIdcBtnStatusExit = 1113;
inline constexpr int kIdcBtnDetailPreview = 1058;
inline constexpr int kIdcDetailPath = 1060;
inline constexpr int kIdcDetailSize = 1061;
inline constexpr int kIdcDetailError = 1062;
inline constexpr int kIdcDetailVerify = 1063;
inline constexpr int kIdcDetailSegLabel = 1064;
inline constexpr int kIdcStatusText = 1071;
inline constexpr int kIdcStatusHint = 1072;

// Geometry at 96 DPI, taken from the upstream Slint UI (gui/ui/app.slint, widgets.slint).
inline constexpr int kToolbarH = 66;
inline constexpr int kToolBtnH = 58;
inline constexpr int kToolBtnMinW = 64;
inline constexpr int kToolIcon = 28;
inline constexpr int kSidebarW = 196;
inline constexpr int kSideRowH = 34;          // 32px item + 2px spacing
inline constexpr int kSideHeaderH = 30;       // "Categories" caption above the first category
inline constexpr int kListRowH = 40;
inline constexpr int kListHeaderH = 30;
inline constexpr int kStatusBarH = 34;
inline constexpr int kDetailsH = 188;
inline constexpr int kMargin = 8;
inline constexpr int kSearchH = 34;
inline constexpr int kCellPad = 10;

struct ButtonSpec {
    int id;
    IconId icon;
    StrKey label;
    StrKey tip;
    COLORREF circle;  // filled disc behind the white glyph (upstream icon style)
    int group;        // toolbar groups are separated by a 1px line
};

struct TextButtonSpec {
    int id;
    StrKey label;
};

// human_size() output is plain ASCII, so widening needs no UTF-8 decoding.
[[nodiscard]] inline std::wstring widen_ascii(std::string_view s) {
    return std::wstring(s.begin(), s.end());
}

[[nodiscard]] inline std::wstring human_size_w(std::uint64_t bytes) {
    return widen_ascii(dlcore::human_size(bytes));
}

[[nodiscard]] inline std::wstring format_two_counts(
    std::wstring_view fmt, std::size_t first, std::size_t second) {
    std::wstring out(fmt);
    for (const std::size_t val : {first, second}) {
        if (const auto pos = out.find(L"%zu"); pos != std::wstring::npos) {
            out.replace(pos, 3, std::to_wstring(val));
        }
    }
    return out;
}

// The snapshot fields the Progress column is drawn from.
struct ProgressInputs {
    dlcore::Status status{dlcore::Status::Queued};
    std::optional<std::uint64_t> total;
    std::uint64_t downloaded{0};
    float verify_progress{0.0f};

    friend bool operator==(const ProgressInputs&, const ProgressInputs&) = default;
};

[[nodiscard]] inline ProgressInputs progress_inputs(const dlcore::Snapshot& s) noexcept {
    return ProgressInputs{s.status, s.total, s.downloaded, s.verify_progress};
}

[[nodiscard]] inline float progress_fraction(const ProgressInputs& p) noexcept {
    if (p.status == dlcore::Status::Completed) return 1.0f;
    if (p.status == dlcore::Status::Verifying) {
        return std::clamp(p.verify_progress, 0.0f, 1.0f);
    }
    if (p.total && *p.total > 0) {
        return std::clamp(
            static_cast<float>(static_cast<double>(p.downloaded) / static_cast<double>(*p.total)),
            0.0f, 1.0f);
    }
    return 0.0f;
}

[[nodiscard]] inline float progress_fraction(const dlcore::Snapshot& s) noexcept {
    return progress_fraction(progress_inputs(s));
}

[[nodiscard]] inline UniqueIcon load_app_icon_sized(HINSTANCE hinst, int px) noexcept {
    HICON h = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, px, px, LR_DEFAULTCOLOR));
    return UniqueIcon(h);
}

[[nodiscard]] inline int measure_text_width(HDC dc, HFONT font, std::wstring_view text) noexcept {
    if (!dc || text.empty()) return 0;
    HGDIOBJ old_font = font ? SelectObject(dc, font) : nullptr;
    SIZE sz{};
    GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &sz);
    if (old_font) SelectObject(dc, old_font);
    return static_cast<int>(sz.cx);
}

}  // namespace dl::ui::main_window
