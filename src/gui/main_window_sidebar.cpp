// Category sidebar: items, owner drawing and hover tracking.

#include "main_window.hpp"

#include "rounded.hpp"

#include <array>
#include <string>

namespace dl::ui {

using namespace main_window;

namespace {

struct SidebarSpec {
    StrKey key;
    COLORREF dot;
};

constexpr std::array<SidebarSpec, FILTER_COUNT> kSidebarSpecs = {{
    {StrKey::FilterAll, RGB(0x54, 0x6E, 0x7A)},
    {StrKey::FilterActive, RGB(0x1E, 0x88, 0xE5)},
    {StrKey::FilterCompleted, RGB(0x2E, 0xAA, 0x5C)},
    {StrKey::CatVideo, RGB(0x8E, 0x44, 0xAD)},
    {StrKey::CatMusic, RGB(0xE6, 0x7E, 0x22)},
    {StrKey::CatArchives, RGB(0xC0, 0x39, 0x2B)},
    {StrKey::CatDocuments, RGB(0x29, 0x80, 0xB9)},
    {StrKey::CatPrograms, RGB(0x16, 0xA0, 0x85)},
    {StrKey::CatImages, RGB(0xD3, 0x54, 0x00)},
    {StrKey::CatOther, RGB(0x7F, 0x8C, 0x8D)},
}};

}  // namespace

void MainWindow::populate_sidebar() {
    SendMessageW(sidebar_, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < FILTER_COUNT; ++i) {
        const auto& spec = kSidebarSpecs[static_cast<std::size_t>(i)];
        SendMessageW(
            sidebar_, LB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(spec.key).data()));
    }
    for (int i = 0; i < FILTER_COUNT; ++i) {
        SendMessageW(sidebar_, LB_SETITEMHEIGHT, static_cast<WPARAM>(i), sidebar_item_height(i));
    }
    SendMessageW(sidebar_, LB_SETCURSEL, active_filter_, 0);
}

int MainWindow::sidebar_item_height(int idx) const noexcept {
    return scale_px(kSideRowH + (idx == FILTER_VIDEO ? kSideHeaderH : 0), dpi_);
}

// Upstream SideItem: 32px rounded row, 9px colour dot, label, grey count on the right.
void MainWindow::draw_sidebar_item(const DRAWITEMSTRUCT& dis) {
    if (dis.itemID == static_cast<UINT>(-1) || dis.itemID >= FILTER_COUNT) return;
    const RECT rc = dis.rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    UniqueDc mem_dc(CreateCompatibleDC(dis.hDC));
    UniqueBitmap mem_bmp(CreateCompatibleBitmap(dis.hDC, w, h));
    if (!mem_dc || !mem_bmp) return;
    HGDIOBJ old_bmp = SelectObject(mem_dc.get(), mem_bmp.get());
    HDC dc = mem_dc.get();

    const int idx = static_cast<int>(dis.itemID);
    const bool selected = (dis.itemState & ODS_SELECTED) != 0;
    const bool hovered = (idx == hovered_sidebar_idx_);
    const bool focused = (dis.itemState & ODS_FOCUS) != 0 && GetFocus() == sidebar_;
    const RECT local_rc{0, 0, w, h};
    FillRect(dc, &local_rc, bg_sidebar_brush_.get());
    SetBkMode(dc, TRANSPARENT);
    auto sp = [this](int v) { return scale_px(v, dpi_); };

    int top = 0;
    if (idx == FILTER_VIDEO) {
        top = sp(kSideHeaderH);
        RECT cap{sp(4), 0, w, top - sp(4)};
        HGDIOBJ of = SelectObject(dc, font_tiny_.get());
        SetTextColor(dc, theme::kTextFaint);
        const std::wstring_view cap_text = I18n::tr(StrKey::SidebarCategories);
        DrawTextW(dc, cap_text.data(), static_cast<int>(cap_text.size()), &cap,
                  DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);
    }
    const RECT pill{0, top + sp(1), w, top + sp(1) + sp(32)};
    if (selected) {
        rounded::fill(dc, pill, sp(6), theme::kBgSelected);
    } else if (hovered) {
        rounded::fill(dc, pill, sp(6), theme::kBgSideHover);
    }
    if (focused) rounded::frame(dc, pill, sp(6), theme::kAccent, 2.0f);

    const auto& spec = kSidebarSpecs[static_cast<std::size_t>(idx)];
    const int dot = sp(9);
    const int cy = (pill.top + pill.bottom) / 2;
    const RECT dot_rc{sp(10), cy - dot / 2, sp(10) + dot, cy - dot / 2 + dot};
    rounded::fill_ellipse(dc, dot_rc, spec.dot);

    const std::wstring count_text = std::to_wstring(filter_counts_[static_cast<std::size_t>(idx)]);
    HGDIOBJ old_font = SelectObject(dc, font_small_.get());
    SetTextColor(dc, RGB(0x88, 0x88, 0x88));
    RECT count_rc{w / 2, pill.top, w - sp(10), pill.bottom};
    DrawTextW(dc, count_text.c_str(), static_cast<int>(count_text.size()), &count_rc,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    const int count_w = measure_text_width(dc, font_small_.get(), count_text);

    SelectObject(dc, selected ? font_bold_.get() : font_.get());
    SetTextColor(dc, selected ? theme::kAccentStrong : RGB(0x33, 0x33, 0x33));
    RECT label_rc{dot_rc.right + sp(8), pill.top, w - sp(10) - count_w - sp(6), pill.bottom};
    const std::wstring_view label = I18n::tr(spec.key);
    DrawTextW(dc, label.data(), static_cast<int>(label.size()), &label_rc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, old_font);

    BitBlt(dis.hDC, rc.left, rc.top, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bmp);
}

LRESULT CALLBACK MainWindow::sidebar_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* self = reinterpret_cast<MainWindow*>(ref);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &MainWindow::sidebar_subclass_proc, uid);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (self) {
        if (msg == WM_MOUSEMOVE) {
            const LRESULT hit = SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, lp);
            const int idx = (HIWORD(hit) == 0 && static_cast<int>(LOWORD(hit)) < FILTER_COUNT)
                                ? static_cast<int>(LOWORD(hit))
                                : -1;
            if (idx != self->hovered_sidebar_idx_) {
                self->hovered_sidebar_idx_ = idx;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (msg == WM_MOUSELEAVE && self->hovered_sidebar_idx_ != -1) {
            self->hovered_sidebar_idx_ = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

}  // namespace dl::ui
