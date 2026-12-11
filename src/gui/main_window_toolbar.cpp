// Toolbar buttons: tooltips, enabled states, owner drawing and hover tracking.

#include "main_window.hpp"

#include "rounded.hpp"

#include <filesystem>

namespace dl::ui {

using namespace main_window;

void MainWindow::add_tooltip(HWND target, StrKey tip_key) const {
    if (!tooltip_ || !target) return;
    TTTOOLINFOW ti{};
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = hwnd_;
    ti.uId = reinterpret_cast<UINT_PTR>(target);
    ti.lpszText = const_cast<LPWSTR>(I18n::tr(tip_key).data());
    SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
}

void MainWindow::update_tooltips() const {
    if (!tooltip_) return;
    for (const auto& btn : buttons_) {
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND;
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(btn.hwnd);
        ti.lpszText = const_cast<LPWSTR>(I18n::tr(btn.spec.tip).data());
        SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    }
}

void MainWindow::update_button_states() {
    const auto* sel = selected_snapshot();
    const bool has_sel = (sel != nullptr);
    const bool can_start = has_sel && dlcore::status_is_startable(sel->status);
    const bool can_pause = has_sel && dlcore::status_is_active(sel->status);

    // A disk probe per refresh is wasted work: re-check when the selection changes and
    // otherwise at most once a second (the file can be moved or deleted outside).
    bool can_preview = false;
    if (has_sel && sel->status == dlcore::Status::Completed) {
        const ULONGLONG now = GetTickCount64();
        if (!preview_check_valid_ || preview_check_id_ != sel->id || now - preview_check_ms_ >= 1000) {
            std::error_code ec;
            preview_exists_ = std::filesystem::exists(sel->path, ec);
            preview_check_id_ = sel->id;
            preview_check_ms_ = now;
            preview_check_valid_ = true;
        }
        can_preview = preview_exists_;
    } else {
        preview_check_valid_ = false;
    }

    auto enable = [](HWND w, bool enabled) {
        if (static_cast<bool>(IsWindowEnabled(w)) != enabled) {
            EnableWindow(w, enabled ? TRUE : FALSE);
            InvalidateRect(w, nullptr, FALSE);
        }
    };
    for (const auto& btn : buttons_) {
        bool enabled = true;
        switch (btn.spec.id) {
            case IDC_BTN_START: enabled = can_start; break;
            case IDC_BTN_PAUSE: enabled = can_pause; break;
            case IDC_BTN_START_ALL: enabled = any_startable_; break;
            case IDC_BTN_PAUSE_ALL: enabled = any_pausable_; break;
            case IDC_BTN_DELETE: enabled = has_sel; break;
            case IDC_BTN_CLEAR: enabled = any_completed_; break;
            default: enabled = true; break;
        }
        enable(btn.hwnd, enabled);
    }
    for (const auto& btn : detail_buttons_) {
        enable(btn.hwnd, btn.spec.id == kIdcBtnDetailPreview ? can_preview : has_sel);
    }
}

// Upstream ToolButton: 28px icon above a 12px label; hover #eaf4fd, pressed #d6e9fb,
// disabled at 35% opacity. The icon is a filled disc in the action colour with the
// existing SVG glyph rendered white on top (the upstream icon style).
void MainWindow::draw_icon_button(const DRAWITEMSTRUCT& dis, const ButtonEntry& btn) {
    const RECT rc = dis.rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    UniqueDc mem_dc(CreateCompatibleDC(dis.hDC));
    UniqueBitmap mem_bmp(CreateCompatibleBitmap(dis.hDC, w, h));
    if (!mem_dc || !mem_bmp) return;
    HGDIOBJ old_bmp = SelectObject(mem_dc.get(), mem_bmp.get());
    HDC dc = mem_dc.get();

    const RECT local_rc{0, 0, w, h};
    FillRect(dc, &local_rc, bg_surface_brush_.get());

    const bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis.itemState & ODS_SELECTED) != 0;
    const bool hovered = (!disabled && dis.hwndItem == hovered_btn_);
    const bool focused = (dis.itemState & ODS_FOCUS) != 0 && (dis.itemState & ODS_NOFOCUSRECT) == 0;
    const int rad = scale_px(6, dpi_);
    if (!disabled && (hovered || pressed)) {
        rounded::fill(dc, local_rc, rad, pressed ? theme::kBgPressed : theme::kBgHover);
    }
    if (focused) rounded::frame(dc, local_rc, rad, theme::kAccent, 2.0f);

    const int icon_sz = scale_px(kToolIcon, dpi_);
    const int label_h = scale_px(16, dpi_);
    const int gap = scale_px(3, dpi_);
    const int top = (h - (icon_sz + gap + label_h)) / 2;
    const RECT icon_rc{(w - icon_sz) / 2, top, (w - icon_sz) / 2 + icon_sz, top + icon_sz};
    const std::uint8_t alpha = disabled ? 89 : 255;  // 35% opacity
    // Disc = 26/32 of the icon box, as in the upstream 32px SVGs (r=13).
    const int disc = icon_sz * 26 / 32;
    const RECT disc_rc{
        icon_rc.left + (icon_sz - disc) / 2, icon_rc.top + (icon_sz - disc) / 2,
        icon_rc.left + (icon_sz - disc) / 2 + disc, icon_rc.top + (icon_sz - disc) / 2 + disc};
    rounded::fill_ellipse(dc, disc_rc, btn.spec.circle, alpha);
    const int glyph = disc * 17 / 26;
    const RECT glyph_rc{
        disc_rc.left + (disc - glyph) / 2, disc_rc.top + (disc - glyph) / 2,
        disc_rc.left + (disc - glyph) / 2 + glyph, disc_rc.top + (disc - glyph) / 2 + glyph};
    icons_.draw(dc, btn.spec.icon, glyph_rc, RGB(0xFF, 0xFF, 0xFF), alpha);

    const std::wstring_view label = I18n::tr(btn.spec.label);
    RECT text_rc{scale_px(2, dpi_), icon_rc.bottom + gap, w - scale_px(2, dpi_), icon_rc.bottom + gap + label_h};
    HGDIOBJ old_font = SelectObject(dc, font_small_.get());
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, disabled ? theme::kTextDisabled : RGB(0x2B, 0x2B, 0x2B));
    DrawTextW(dc, label.data(), static_cast<int>(label.size()), &text_rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old_font);

    BitBlt(dis.hDC, rc.left, rc.top, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bmp);
}

LRESULT CALLBACK MainWindow::btn_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* self = reinterpret_cast<MainWindow*>(ref);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &MainWindow::btn_subclass_proc, uid);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (self) {
        if (msg == WM_ERASEBKGND) {
            return 1;
        }
        if (msg == WM_MOUSEMOVE && self->hovered_btn_ != hwnd) {
            self->hovered_btn_ = hwnd;
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (msg == WM_MOUSELEAVE && self->hovered_btn_ == hwnd) {
            self->hovered_btn_ = nullptr;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

}  // namespace dl::ui
