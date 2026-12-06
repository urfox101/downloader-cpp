#pragma once

// Shared rounded-corner drawing and control styling for every GUI window.
//
// Drawing helpers use GDI+ with anti-aliasing so corners stay smooth at any DPI.
// The make_* functions subclass standard controls so they render as flat rounded
// fields/buttons while keeping their native keyboard, IME and UI Automation behaviour:
//   - make_field:  EDIT / LISTBOX / ListView. The frame and inner padding live in the
//                  non-client area (WM_NCCALCSIZE / WM_NCPAINT), so the control's own
//                  client painting and caret logic are untouched.
//   - make_combo:  CBS_DROPDOWNLIST combo boxes, fully painted in WM_PAINT.
//   - make_button: push buttons become BS_OWNERDRAW; the parent is subclassed once to
//                  route WM_DRAWITEM, and dialog default-button semantics are preserved.
//   - make_tabs:   a flat segmented tab strip with a rounded card under it.

#include "win32_raii.hpp"

#include <cstdint>

namespace dl::ui::rounded {

enum class ButtonKind : std::uint8_t {
    Primary,    // filled accent, white text (OK / Save / Add)
    Secondary,  // white with a 1px border
};

// ---- drawing (GDI+, anti-aliased) ----
void fill(HDC dc, const RECT& rc, int radius, COLORREF fill_color, std::uint8_t alpha = 255) noexcept;
void fill_frame(
    HDC dc, const RECT& rc, int radius, COLORREF fill_color, COLORREF border_color,
    float border_width = 1.0f) noexcept;
void frame(HDC dc, const RECT& rc, int radius, COLORREF border_color, float border_width = 1.0f) noexcept;
void fill_ellipse(HDC dc, const RECT& rc, COLORREF fill_color, std::uint8_t alpha = 255) noexcept;
// Rounded progress bar: track plus a fill clipped to the rounded track.
void progress(HDC dc, const RECT& rc, float fraction, COLORREF track, COLORREF fill_color) noexcept;
// Down-pointing chevron centred in rc.
void chevron(HDC dc, const RECT& rc, COLORREF color, float stroke) noexcept;

// ---- control styling ----
void make_field(HWND ctl, COLORREF outer_bg) noexcept;
void make_combo(HWND combo, COLORREF outer_bg, int field_height_px) noexcept;
void make_button(HWND button, ButtonKind kind, COLORREF outer_bg) noexcept;
void make_tabs(HWND tab, COLORREF outer_bg) noexcept;
// Flat header (no dividers / 3D) for a ListView's header control.
void make_flat_header(HWND list_view, int height_96dpi, int text_pad_96dpi) noexcept;
// Group box drawn as a rounded outline with its caption (interior stays transparent).
void make_group(HWND group, COLORREF outer_bg) noexcept;

// Styles the direct children of `parent` by window class: EDIT / ListBox / ListView ->
// field, drop-down combo -> combo, push button -> button (IDOK or default -> primary),
// group box -> rounded outline, tab control -> tabs. Checkboxes, radios and statics stay native.
void style_children(HWND parent, COLORREF parent_bg) noexcept;

// Field height used by style_children for combos (96-DPI pixels).
inline constexpr int kFieldHeight = 28;

}  // namespace dl::ui::rounded
