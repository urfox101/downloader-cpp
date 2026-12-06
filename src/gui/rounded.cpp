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
#include <commctrl.h>
#include <objidl.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus

#include <gdiplus.h>

#include "rounded.hpp"
#include "theme.hpp"

namespace dl::ui::rounded {

namespace {

constexpr UINT_PTR kFieldSubclassId = 0x524E4401;
constexpr UINT_PTR kComboSubclassId = 0x524E4402;
constexpr UINT_PTR kButtonSubclassId = 0x524E4403;
constexpr UINT_PTR kParentSubclassId = 0x524E4404;
constexpr UINT_PTR kTabSubclassId = 0x524E4405;
constexpr UINT_PTR kHeaderSubclassId = 0x524E4406;
constexpr UINT_PTR kGroupSubclassId = 0x524E4407;
constexpr wchar_t kButtonProp[] = L"dl.rounded.button";
constexpr wchar_t kComboProp[] = L"dl.rounded.combo";

[[nodiscard]] Gdiplus::Color to_color(COLORREF c, std::uint8_t alpha = 255) noexcept {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

void add_round_rect(Gdiplus::GraphicsPath& path, Gdiplus::RectF r, float radius) {
    radius = std::min(radius, std::min(r.Width, r.Height) / 2.0f);
    if (radius <= 0.5f) {
        path.AddRectangle(r);
        return;
    }
    const float d = radius * 2.0f;
    path.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0.0f, 90.0f);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void prepare(Gdiplus::Graphics& g) {
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
}

[[nodiscard]] Gdiplus::RectF to_rectf(const RECT& rc, float inset = 0.0f) noexcept {
    return Gdiplus::RectF(
        static_cast<float>(rc.left) + inset, static_cast<float>(rc.top) + inset,
        static_cast<float>(rc.right - rc.left) - inset * 2.0f,
        static_cast<float>(rc.bottom - rc.top) - inset * 2.0f);
}

[[nodiscard]] bool empty_rect(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

[[nodiscard]] std::wstring class_name_of(HWND hwnd) {
    wchar_t buf[64]{};
    GetClassNameW(hwnd, buf, ARRAYSIZE(buf));
    return buf;
}

[[nodiscard]] std::wstring window_text_of(HWND hwnd) {
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring text(static_cast<std::size_t>(len) + 1, L'\0');
    const int got = GetWindowTextW(hwnd, text.data(), len + 1);
    text.resize(static_cast<std::size_t>(std::max(0, got)));
    return text;
}

[[nodiscard]] int font_height(HWND hwnd) noexcept {
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
    HDC dc = GetDC(hwnd);
    if (!dc) return 16;
    HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    if (old) SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    return tm.tmHeight > 0 ? static_cast<int>(tm.tmHeight) : 16;
}

// Offscreen buffer the size of `rc`, blitted to the target on destruction.
class Buffer final {
public:
    Buffer(HDC target, int w, int h) noexcept
        : target_(target), w_(w), h_(h),
          dc_(CreateCompatibleDC(target)),
          bmp_(CreateCompatibleBitmap(target, std::max(1, w), std::max(1, h))) {
        if (dc_ && bmp_) old_ = SelectObject(dc_.get(), bmp_.get());
    }
    ~Buffer() {
        if (dc_ && bmp_) {
            BitBlt(target_, x_, y_, w_, h_, dc_.get(), 0, 0, SRCCOPY);
            SelectObject(dc_.get(), old_);
        }
    }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    void set_origin(int x, int y) noexcept {
        x_ = x;
        y_ = y;
    }
    [[nodiscard]] HDC dc() const noexcept { return dc_.get(); }
    [[nodiscard]] bool ok() const noexcept { return dc_ && bmp_; }

private:
    HDC target_;
    int w_;
    int h_;
    int x_{0};
    int y_{0};
    UniqueDc dc_;
    UniqueBitmap bmp_;
    HGDIOBJ old_{nullptr};
};

void fill_solid(HDC dc, const RECT& rc, COLORREF c) noexcept {
    UniqueBrush br(CreateSolidBrush(c));
    FillRect(dc, &rc, br.get());
}

// ---------------------------------------------------------------- fields

enum class FieldKind : std::uint8_t { EditSingle, EditMulti, List };

struct FieldState {
    COLORREF outer{theme::kBgWindow};
    FieldKind kind{FieldKind::EditSingle};
    RECT insets{};
    bool hot{false};
};

[[nodiscard]] COLORREF query_field_fill(HWND ctl, FieldKind kind) noexcept {
    const std::wstring cls = class_name_of(ctl);
    if (_wcsicmp(cls.c_str(), WC_LISTVIEWW) == 0) {
        const COLORREF c = static_cast<COLORREF>(SendMessageW(ctl, LVM_GETBKCOLOR, 0, 0));
        return c == CLR_NONE ? theme::kBgSurface : c;
    }
    HWND parent = GetParent(ctl);
    if (!parent) return theme::kBgSurface;
    UINT msg = WM_CTLCOLOREDIT;
    if (kind == FieldKind::List) {
        msg = WM_CTLCOLORLISTBOX;
    } else {
        const LONG_PTR style = GetWindowLongPtrW(ctl, GWL_STYLE);
        if ((style & ES_READONLY) != 0 || !IsWindowEnabled(ctl)) msg = WM_CTLCOLORSTATIC;
    }
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return theme::kBgSurface;
    SetBkColor(dc, GetSysColor(COLOR_WINDOW));
    const auto br = reinterpret_cast<HBRUSH>(
        SendMessageW(parent, msg, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(ctl)));
    COLORREF c = GetBkColor(dc);
    if (br) {
        LOGBRUSH lb{};
        if (GetObjectW(br, sizeof(lb), &lb) == sizeof(lb) && lb.lbStyle == BS_SOLID) c = lb.lbColor;
    }
    DeleteDC(dc);
    return c;
}

[[nodiscard]] RECT compute_insets(HWND ctl, const FieldState& st, int win_h) noexcept {
    const UINT dpi = query_dpi(ctl);
    switch (st.kind) {
        case FieldKind::EditSingle: {
            const int px = scale_px(8, dpi);
            const int fh = font_height(ctl);
            const int top = std::max(scale_px(2, dpi), (win_h - fh) / 2);
            const int bottom = std::max(scale_px(2, dpi), win_h - top - fh);
            return RECT{px, top, px, bottom};
        }
        case FieldKind::EditMulti: {
            const int px = scale_px(8, dpi);
            const int py = scale_px(6, dpi);
            return RECT{px, py, scale_px(3, dpi), py};
        }
        case FieldKind::List: {
            const int r = scale_px(theme::kRadiusCard, dpi);
            const int p = static_cast<int>(std::ceil(0.3 * r + 1.0));
            return RECT{p, p, p, p};
        }
    }
    return RECT{};
}

void paint_field_frame(HWND hwnd, const FieldState& st) noexcept {
    RECT wr{};
    GetWindowRect(hwnd, &wr);
    const int w = wr.right - wr.left;
    const int h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0) return;
    HDC wdc = GetWindowDC(hwnd);
    if (!wdc) return;

    const RECT inner{st.insets.left, st.insets.top, w - st.insets.right, h - st.insets.bottom};
    ExcludeClipRect(wdc, inner.left, inner.top, inner.right, inner.bottom);
    {
        Buffer buf(wdc, w, h);
        if (buf.ok()) {
            const RECT all{0, 0, w, h};
            fill_solid(buf.dc(), all, st.outer);
            const UINT dpi = query_dpi(hwnd);
            const bool enabled = IsWindowEnabled(hwnd) != FALSE;
            const bool focused = (GetFocus() == hwnd) && st.kind != FieldKind::List;
            const COLORREF fill_c = query_field_fill(hwnd, st.kind);
            COLORREF border = theme::kBorder;
            if (focused) {
                border = theme::kBorderFocus;
            } else if (st.hot && enabled && st.kind != FieldKind::List) {
                border = theme::kBorderHover;
            }
            const int radius = scale_px(
                st.kind == FieldKind::List ? theme::kRadiusCard : theme::kRadiusField, dpi);
            fill_frame(buf.dc(), all, radius, fill_c, border, focused ? 1.5f : 1.0f);
        }
    }
    ReleaseDC(hwnd, wdc);
}

LRESULT CALLBACK field_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* st = reinterpret_cast<FieldState*>(ref);
    switch (msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &field_proc, uid);
            delete st;
            return DefSubclassProc(hwnd, msg, wp, lp);

        case WM_NCCALCSIZE: {
            RECT* r = wp ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0]
                         : reinterpret_cast<RECT*>(lp);
            st->insets = compute_insets(hwnd, *st, r->bottom - r->top);
            r->left += st->insets.left;
            r->top += st->insets.top;
            r->right -= st->insets.right;
            r->bottom -= st->insets.bottom;
            if (r->right < r->left) r->right = r->left;
            if (r->bottom < r->top) r->bottom = r->top;
            return DefSubclassProc(hwnd, msg, wp, lp);
        }

        case WM_NCPAINT: {
            const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            if ((style & (WS_VSCROLL | WS_HSCROLL)) != 0) {
                DefSubclassProc(hwnd, msg, wp, lp);
            }
            paint_field_frame(hwnd, *st);
            return 0;
        }

        case WM_NCHITTEST: {
            const LRESULT hit = DefSubclassProc(hwnd, msg, wp, lp);
            if (hit == HTNOWHERE || hit == HTBORDER) return HTCLIENT;
            return hit;
        }

        case WM_SETFONT: {
            const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            return r;
        }

        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ENABLE:
        case EM_SETREADONLY: {
            const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            paint_field_frame(hwnd, *st);
            return r;
        }

        case WM_MOUSEMOVE:
            if (!st->hot) {
                st->hot = true;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                paint_field_frame(hwnd, *st);
            }
            break;

        case WM_MOUSELEAVE:
            if (st->hot) {
                st->hot = false;
                paint_field_frame(hwnd, *st);
            }
            break;

        default:
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- combo

struct ComboState {
    COLORREF outer{theme::kBgWindow};
    int item_h{0};  // selection-field height to keep (the control resets it on resize)
    bool hot{false};
    bool reasserting{false};
};

void paint_combo(HWND hwnd, HDC target, const ComboState& st) noexcept {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    Buffer buf(target, w, h);
    if (!buf.ok()) return;
    HDC dc = buf.dc();
    fill_solid(dc, rc, st.outer);

    const UINT dpi = query_dpi(hwnd);
    const bool enabled = IsWindowEnabled(hwnd) != FALSE;
    const bool dropped = SendMessageW(hwnd, CB_GETDROPPEDSTATE, 0, 0) != 0;
    const bool focused = GetFocus() == hwnd || dropped;
    COLORREF border = theme::kBorder;
    if (focused) {
        border = theme::kBorderFocus;
    } else if (st.hot && enabled) {
        border = theme::kBorderHover;
    }
    fill_frame(dc, rc, scale_px(theme::kRadiusField, dpi),
               enabled ? theme::kBgSurface : theme::kBgDisabledField, border,
               focused ? 1.5f : 1.0f);

    std::wstring text;
    const auto sel = SendMessageW(hwnd, CB_GETCURSEL, 0, 0);
    if (sel != CB_ERR) {
        const auto len = SendMessageW(hwnd, CB_GETLBTEXTLEN, static_cast<WPARAM>(sel), 0);
        if (len > 0 && len != CB_ERR) {
            text.assign(static_cast<std::size_t>(len) + 1, L'\0');
            SendMessageW(hwnd, CB_GETLBTEXT, static_cast<WPARAM>(sel), reinterpret_cast<LPARAM>(text.data()));
            text.resize(static_cast<std::size_t>(len));
        }
    }
    const int chev_w = scale_px(10, dpi);
    const int pad = scale_px(10, dpi);
    const RECT chev{w - pad - chev_w, 0, w - pad, h};
    chevron(dc, chev, enabled ? theme::kTextSecondary : theme::kTextDisabled, 1.6f * static_cast<float>(dpi) / 96.0f);

    HFONT font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
    HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, enabled ? theme::kTextPrimary : theme::kTextDisabled);
    RECT trc{pad, 0, chev.left - scale_px(6, dpi), h};
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &trc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (old) SelectObject(dc, old);
}

LRESULT CALLBACK combo_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* st = reinterpret_cast<ComboState*>(ref);
    switch (msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &combo_proc, uid);
            RemovePropW(hwnd, kComboProp);
            delete st;
            return DefSubclassProc(hwnd, msg, wp, lp);
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            paint_combo(hwnd, dc, *st);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_PRINTCLIENT:
            paint_combo(hwnd, reinterpret_cast<HDC>(wp), *st);
            return 0;
        case WM_WINDOWPOSCHANGED:
        case WM_SETFONT: {
            const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            if (st->item_h > 0 && !st->reasserting &&
                SendMessageW(hwnd, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0) != st->item_h) {
                st->reasserting = true;
                SendMessageW(hwnd, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), st->item_h);
                st->reasserting = false;
            }
            return r;
        }
        case WM_MOUSEMOVE:
            if (!st->hot) {
                st->hot = true;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            st->hot = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ENABLE:
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_CHAR:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_MOUSEWHEEL:
        case WM_COMMAND:
        case WM_CAPTURECHANGED:
        case WM_SETTEXT:
        case CB_SETCURSEL:
        case CB_SELECTSTRING:
        case CB_SHOWDROPDOWN:
        case CB_RESETCONTENT: {
            const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            InvalidateRect(hwnd, nullptr, FALSE);
            return r;
        }
        default:
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- buttons

struct ButtonState {
    COLORREF outer{theme::kBgWindow};
    ButtonKind kind{ButtonKind::Secondary};
    bool is_default{false};
    bool hot{false};
};

void draw_button(const DRAWITEMSTRUCT& dis, const ButtonState& st) noexcept {
    const RECT rc = dis.rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    Buffer buf(dis.hDC, w, h);
    if (!buf.ok()) return;
    buf.set_origin(rc.left, rc.top);
    HDC dc = buf.dc();
    const RECT local{0, 0, w, h};
    fill_solid(dc, local, st.outer);

    const UINT dpi = query_dpi(dis.hwndItem);
    const bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis.itemState & ODS_SELECTED) != 0;
    const bool focus = (dis.itemState & ODS_FOCUS) != 0 && (dis.itemState & ODS_NOFOCUSRECT) == 0;
    const bool hot = st.hot && !disabled;
    const int radius = scale_px(theme::kRadiusField, dpi);

    COLORREF text_c = theme::kTextPrimary;
    if (st.kind == ButtonKind::Primary) {
        COLORREF f = theme::kAccent;
        if (disabled) {
            f = RGB(0xA9, 0xC4, 0xE4);
        } else if (pressed) {
            f = theme::kAccentPressed;
        } else if (hot) {
            f = theme::kAccentHover;
        }
        fill(dc, local, radius, f);
        if (focus) {
            RECT ring = local;
            InflateRect(&ring, -scale_px(2, dpi), -scale_px(2, dpi));
            frame(dc, ring, std::max(1, radius - scale_px(2, dpi)), RGB(0xFF, 0xFF, 0xFF), 1.5f);
        }
        text_c = RGB(0xFF, 0xFF, 0xFF);
    } else {
        COLORREF f = theme::kBgSurface;
        COLORREF b = theme::kBorder;
        if (disabled) {
            f = theme::kBgDisabledField;
            text_c = theme::kTextDisabled;
        } else if (pressed) {
            f = theme::kBgPressed;
            b = RGB(0x9C, 0xC3, 0xEA);
        } else if (hot) {
            f = theme::kBgHover;
            b = RGB(0x9C, 0xC3, 0xEA);
        }
        if (st.is_default && !disabled) b = theme::kBorderFocus;
        fill_frame(dc, local, radius, f, b, 1.0f);
        if (focus) frame(dc, local, radius, theme::kBorderFocus, 2.0f);
    }

    const std::wstring label = window_text_of(dis.hwndItem);
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(dis.hwndItem, WM_GETFONT, 0, 0));
    HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text_c);
    RECT trc{scale_px(8, dpi), 0, w - scale_px(8, dpi), h};
    UINT fmt = DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;
    if ((dis.itemState & ODS_NOACCEL) != 0) fmt |= DT_HIDEPREFIX;
    DrawTextW(dc, label.c_str(), static_cast<int>(label.size()), &trc, fmt);
    if (old) SelectObject(dc, old);
}

LRESULT CALLBACK button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* st = reinterpret_cast<ButtonState*>(ref);
    switch (msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &button_proc, uid);
            RemovePropW(hwnd, kButtonProp);
            delete st;
            return DefSubclassProc(hwnd, msg, wp, lp);
        case WM_ERASEBKGND:
            return 1;
        case WM_GETDLGCODE: {
            LRESULT code = DefSubclassProc(hwnd, msg, wp, lp);
            code &= ~static_cast<LRESULT>(DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON);
            code |= st->is_default ? DLGC_DEFPUSHBUTTON : DLGC_UNDEFPUSHBUTTON;
            return code | DLGC_BUTTON;
        }
        case BM_SETSTYLE: {
            // The dialog manager toggles BS_DEFPUSHBUTTON as focus moves; keep owner-draw.
            st->is_default = (wp & BS_TYPEMASK) == BS_DEFPUSHBUTTON;
            const WPARAM style = (wp & ~static_cast<WPARAM>(BS_TYPEMASK)) | BS_OWNERDRAW;
            const LRESULT r = DefSubclassProc(hwnd, msg, style, lp);
            InvalidateRect(hwnd, nullptr, FALSE);
            return r;
        }
        case WM_MOUSEMOVE:
            if (!st->hot) {
                st->hot = true;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            st->hot = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        default:
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK parent_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR) {
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &parent_proc, uid);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (msg == WM_DRAWITEM) {
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        if (dis && dis->CtlType == ODT_BUTTON) {
            if (const auto* st = static_cast<const ButtonState*>(GetPropW(dis->hwndItem, kButtonProp))) {
                draw_button(*dis, *st);
                return TRUE;
            }
        }
    } else if (msg == WM_COMMAND && lp != 0) {
        const HWND ctl = reinterpret_cast<HWND>(lp);
        if (GetPropW(ctl, kComboProp)) {
            const WORD code = HIWORD(wp);
            if (code == CBN_SELCHANGE || code == CBN_CLOSEUP || code == CBN_DROPDOWN ||
                code == CBN_SETFOCUS || code == CBN_KILLFOCUS) {
                InvalidateRect(ctl, nullptr, FALSE);
            }
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void ensure_parent_hook(HWND child) noexcept {
    if (HWND parent = GetParent(child)) {
        SetWindowSubclass(parent, &parent_proc, kParentSubclassId, 0);
    }
}

// ---------------------------------------------------------------- tabs

struct TabState {
    COLORREF outer{theme::kBgWindow};
    int hot{-1};
};

void paint_tabs(HWND hwnd, HDC target, const TabState& st) noexcept {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    // Never paint over visible sibling windows that overlap (the tab pages).
    if (HWND parent = GetParent(hwnd)) {
        for (HWND s = GetWindow(parent, GW_CHILD); s; s = GetWindow(s, GW_HWNDNEXT)) {
            if (s == hwnd || !IsWindowVisible(s)) continue;
            RECT sr{};
            GetWindowRect(s, &sr);
            MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&sr), 2);
            ExcludeClipRect(target, sr.left, sr.top, sr.right, sr.bottom);
        }
    }

    Buffer buf(target, w, h);
    if (!buf.ok()) return;
    HDC dc = buf.dc();
    fill_solid(dc, rc, st.outer);
    const UINT dpi = query_dpi(hwnd);

    const int count = TabCtrl_GetItemCount(hwnd);
    int strip_bottom = 0;
    if (count > 0) {
        RECT first{};
        RECT last{};
        TabCtrl_GetItemRect(hwnd, 0, &first);
        TabCtrl_GetItemRect(hwnd, count - 1, &last);
        const RECT strip{first.left, first.top, last.right, first.bottom};
        strip_bottom = strip.bottom;
        fill(dc, strip, scale_px(theme::kRadiusCard, dpi), RGB(0xE9, 0xEE, 0xF4));

        const RECT card{0, strip_bottom + scale_px(6, dpi), w, h};
        fill_frame(dc, card, scale_px(theme::kRadiusCard, dpi), theme::kBgSurface, theme::kBorder);

        HFONT font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
        HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
        SetBkMode(dc, TRANSPARENT);
        const int sel = TabCtrl_GetCurSel(hwnd);
        const bool focused = GetFocus() == hwnd;
        for (int i = 0; i < count; ++i) {
            RECT ir{};
            TabCtrl_GetItemRect(hwnd, i, &ir);
            RECT pill = ir;
            InflateRect(&pill, -scale_px(3, dpi), -scale_px(2, dpi));
            const int pr = scale_px(theme::kRadiusField, dpi);
            if (i == sel) {
                fill_frame(dc, pill, pr, theme::kBgSurface, theme::kBorder);
                if (focused) frame(dc, pill, pr, theme::kBorderFocus, 1.5f);
            } else if (i == st.hot) {
                fill(dc, pill, pr, RGB(0xF4, 0xF7, 0xFB));
            }
            wchar_t text[128]{};
            TCITEMW item{};
            item.mask = TCIF_TEXT;
            item.pszText = text;
            item.cchTextMax = ARRAYSIZE(text);
            TabCtrl_GetItem(hwnd, i, &item);
            SetTextColor(dc, i == sel ? theme::kAccentStrong : theme::kTextSecondary);
            DrawTextW(dc, text, -1, &pill, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        if (old) SelectObject(dc, old);
    }
}

LRESULT CALLBACK tab_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* st = reinterpret_cast<TabState*>(ref);
    switch (msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &tab_proc, uid);
            delete st;
            return DefSubclassProc(hwnd, msg, wp, lp);
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            paint_tabs(hwnd, dc, *st);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            TCHITTESTINFO ht{};
            ht.pt = POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const int idx = TabCtrl_HitTest(hwnd, &ht);
            if (idx != st->hot) {
                st->hot = idx;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case WM_MOUSELEAVE:
            st->hot = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_LBUTTONDOWN:
        case WM_KEYDOWN:
        case TCM_SETCURSEL: {
            const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            InvalidateRect(hwnd, nullptr, FALSE);
            return r;
        }
        default:
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- header

struct HeaderState {
    int height_96{30};
    int pad_96{6};
};

void paint_header(HWND hwnd, HDC target, const HeaderState& st) noexcept {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    Buffer buf(target, w, h);
    if (!buf.ok()) return;
    HDC dc = buf.dc();
    fill_solid(dc, rc, theme::kBgDetails);
    const RECT line{0, h - 1, w, h};
    fill_solid(dc, line, theme::kSeparator);

    const UINT dpi = query_dpi(hwnd);
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
    HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, theme::kTextCell);
    const int count = Header_GetItemCount(hwnd);
    const int pad = scale_px(st.pad_96, dpi);
    for (int i = 0; i < count; ++i) {
        RECT ir{};
        Header_GetItemRect(hwnd, i, &ir);
        wchar_t text[128]{};
        HDITEMW item{};
        item.mask = HDI_TEXT | HDI_FORMAT;
        item.pszText = text;
        item.cchTextMax = ARRAYSIZE(text);
        Header_GetItem(hwnd, i, &item);
        RECT trc{ir.left + pad, ir.top, ir.right - pad, ir.bottom - 1};
        const bool sorted = (item.fmt & (HDF_SORTUP | HDF_SORTDOWN)) != 0;
        const int arrow_w = scale_px(8, dpi);
        UINT fmt = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
        fmt |= (item.fmt & HDF_RIGHT) ? DT_RIGHT : DT_LEFT;
        RECT measure = trc;
        DrawTextW(dc, text, -1, &measure, fmt | DT_CALCRECT);
        if (sorted) trc.right -= arrow_w + scale_px(4, dpi);
        DrawTextW(dc, text, -1, &trc, fmt);
        if (sorted) {
            const int text_w = measure.right - measure.left;
            const int ax = std::min<int>(trc.left + text_w + scale_px(5, dpi), ir.right - pad - arrow_w);
            const float cy = static_cast<float>(ir.top + ir.bottom) / 2.0f;
            Gdiplus::Graphics g(dc);
            prepare(g);
            Gdiplus::SolidBrush br(to_color(theme::kTextFaint));
            const float aw = static_cast<float>(arrow_w);
            const float ah = aw * 0.55f;
            Gdiplus::PointF pts[3];
            if (item.fmt & HDF_SORTUP) {
                pts[0] = Gdiplus::PointF(static_cast<float>(ax), cy + ah / 2);
                pts[1] = Gdiplus::PointF(static_cast<float>(ax) + aw, cy + ah / 2);
                pts[2] = Gdiplus::PointF(static_cast<float>(ax) + aw / 2, cy - ah / 2);
            } else {
                pts[0] = Gdiplus::PointF(static_cast<float>(ax), cy - ah / 2);
                pts[1] = Gdiplus::PointF(static_cast<float>(ax) + aw, cy - ah / 2);
                pts[2] = Gdiplus::PointF(static_cast<float>(ax) + aw / 2, cy + ah / 2);
            }
            g.FillPolygon(&br, pts, 3);
        }
    }
    if (old) SelectObject(dc, old);
}

LRESULT CALLBACK header_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* st = reinterpret_cast<HeaderState*>(ref);
    switch (msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &header_proc, uid);
            delete st;
            return DefSubclassProc(hwnd, msg, wp, lp);
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            paint_header(hwnd, dc, *st);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case HDM_LAYOUT: {
            const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            auto* layout = reinterpret_cast<HDLAYOUT*>(lp);
            if (r && layout && layout->prc && layout->pwpos) {
                const int hh = scale_px(st->height_96, query_dpi(hwnd));
                layout->pwpos->cy = hh;
                layout->prc->top = layout->pwpos->y + hh;
            }
            return r;
        }
        default:
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- group box

struct GroupState {
    COLORREF outer{theme::kBgWindow};
};

// Group boxes are transparent: draw only the rounded outline and the caption, never the
// interior, so sibling controls and parent-drawn content inside stay untouched.
void paint_group(HWND hwnd, HDC dc, const GroupState& st) noexcept {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const UINT dpi = query_dpi(hwnd);
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
    HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    const std::wstring text = window_text_of(hwnd);
    RECT box = rc;
    box.top += static_cast<int>(tm.tmHeight) / 2;
    frame(dc, box, scale_px(theme::kRadiusCard, dpi), theme::kBorder, 1.0f);
    if (!text.empty()) {
        RECT trc{scale_px(10, dpi), 0, rc.right - scale_px(10, dpi), static_cast<int>(tm.tmHeight)};
        RECT measure = trc;
        DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &measure, DT_SINGLELINE | DT_CALCRECT | DT_NOPREFIX);
        RECT bg{trc.left - scale_px(4, dpi), 0, std::min(trc.right, measure.right) + scale_px(4, dpi),
                static_cast<int>(tm.tmHeight)};
        fill_solid(dc, bg, st.outer);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, IsWindowEnabled(hwnd) ? theme::kTextSecondary : theme::kTextDisabled);
        DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &trc,
                  DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    if (old) SelectObject(dc, old);
}

LRESULT CALLBACK group_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* st = reinterpret_cast<GroupState*>(ref);
    switch (msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &group_proc, uid);
            delete st;
            return DefSubclassProc(hwnd, msg, wp, lp);
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            paint_group(hwnd, dc, *st);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETTEXT:
        case WM_ENABLE: {
            const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            InvalidateRect(hwnd, nullptr, FALSE);
            return r;
        }
        default:
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void strip_edges(HWND ctl) noexcept {
    const LONG_PTR ex = GetWindowLongPtrW(ctl, GWL_EXSTYLE);
    SetWindowLongPtrW(ctl, GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE));
    const LONG_PTR style = GetWindowLongPtrW(ctl, GWL_STYLE);
    SetWindowLongPtrW(ctl, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_BORDER));
}

}  // namespace

// ---------------------------------------------------------------- drawing API

void fill(HDC dc, const RECT& rc, int radius, COLORREF fill_color, std::uint8_t alpha) noexcept {
    if (!dc || empty_rect(rc)) return;
    Gdiplus::Graphics g(dc);
    prepare(g);
    Gdiplus::GraphicsPath path;
    add_round_rect(path, to_rectf(rc), static_cast<float>(radius));
    Gdiplus::SolidBrush br(to_color(fill_color, alpha));
    g.FillPath(&br, &path);
}

void fill_frame(HDC dc, const RECT& rc, int radius, COLORREF fill_color, COLORREF border_color,
                float border_width) noexcept {
    if (!dc || empty_rect(rc)) return;
    Gdiplus::Graphics g(dc);
    prepare(g);
    {
        Gdiplus::GraphicsPath outer;
        add_round_rect(outer, to_rectf(rc), static_cast<float>(radius));
        Gdiplus::SolidBrush br(to_color(border_color));
        g.FillPath(&br, &outer);
    }
    Gdiplus::GraphicsPath inner;
    add_round_rect(inner, to_rectf(rc, border_width),
                   std::max(0.0f, static_cast<float>(radius) - border_width));
    Gdiplus::SolidBrush br(to_color(fill_color));
    g.FillPath(&br, &inner);
}

void frame(HDC dc, const RECT& rc, int radius, COLORREF border_color, float border_width) noexcept {
    if (!dc || empty_rect(rc)) return;
    Gdiplus::Graphics g(dc);
    prepare(g);
    Gdiplus::GraphicsPath path;
    const float half = border_width / 2.0f;
    add_round_rect(path, to_rectf(rc, half), std::max(0.0f, static_cast<float>(radius) - half));
    Gdiplus::Pen pen(to_color(border_color), border_width);
    g.DrawPath(&pen, &path);
}

void fill_ellipse(HDC dc, const RECT& rc, COLORREF fill_color, std::uint8_t alpha) noexcept {
    if (!dc || empty_rect(rc)) return;
    Gdiplus::Graphics g(dc);
    prepare(g);
    Gdiplus::SolidBrush br(to_color(fill_color, alpha));
    g.FillEllipse(&br, to_rectf(rc));
}

void progress(HDC dc, const RECT& rc, float fraction, COLORREF track, COLORREF fill_color) noexcept {
    if (!dc || empty_rect(rc)) return;
    const float radius = static_cast<float>(rc.bottom - rc.top) / 2.0f;
    Gdiplus::Graphics g(dc);
    prepare(g);
    Gdiplus::GraphicsPath path;
    add_round_rect(path, to_rectf(rc), radius);
    {
        Gdiplus::SolidBrush br(to_color(track));
        g.FillPath(&br, &path);
    }
    const float f = std::clamp(fraction, 0.0f, 1.0f);
    if (f <= 0.0f) return;
    // Rounded fill of its own width (like the Slint Bar), clipped to the track.
    Gdiplus::RectF fr = to_rectf(rc);
    fr.Width = std::max(1.0f, fr.Width * f);
    Gdiplus::GraphicsPath fill_path;
    add_round_rect(fill_path, fr, radius);
    g.SetClip(&path);
    Gdiplus::SolidBrush br(to_color(fill_color));
    g.FillPath(&br, &fill_path);
}

void chevron(HDC dc, const RECT& rc, COLORREF color, float stroke) noexcept {
    if (!dc || empty_rect(rc)) return;
    Gdiplus::Graphics g(dc);
    prepare(g);
    const float w = static_cast<float>(rc.right - rc.left);
    const float cx = static_cast<float>(rc.left) + w / 2.0f;
    const float cy = static_cast<float>(rc.top + rc.bottom) / 2.0f;
    const float hw = w / 2.0f;
    const float hh = w / 4.0f;
    Gdiplus::Pen pen(to_color(color), stroke);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const Gdiplus::PointF pts[3] = {
        Gdiplus::PointF(cx - hw, cy - hh / 1.2f),
        Gdiplus::PointF(cx, cy + hh),
        Gdiplus::PointF(cx + hw, cy - hh / 1.2f),
    };
    g.DrawLines(&pen, pts, 3);
}

// ---------------------------------------------------------------- styling API

void make_field(HWND ctl, COLORREF outer_bg) noexcept {
    if (!ctl) return;
    DWORD_PTR existing = 0;
    if (GetWindowSubclass(ctl, &field_proc, kFieldSubclassId, &existing)) {
        reinterpret_cast<FieldState*>(existing)->outer = outer_bg;
        return;
    }
    auto* st = new FieldState{};
    st->outer = outer_bg;
    const std::wstring cls = class_name_of(ctl);
    if (_wcsicmp(cls.c_str(), L"Edit") == 0) {
        const LONG_PTR style = GetWindowLongPtrW(ctl, GWL_STYLE);
        st->kind = (style & ES_MULTILINE) ? FieldKind::EditMulti : FieldKind::EditSingle;
    } else {
        st->kind = FieldKind::List;
    }
    strip_edges(ctl);
    SetWindowSubclass(ctl, &field_proc, kFieldSubclassId, reinterpret_cast<DWORD_PTR>(st));
    SetWindowPos(ctl, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void make_combo(HWND combo, COLORREF outer_bg, int field_height_px) noexcept {
    if (!combo) return;
    DWORD_PTR existing = 0;
    if (!GetWindowSubclass(combo, &combo_proc, kComboSubclassId, &existing)) {
        auto* st = new ComboState{};
        st->outer = outer_bg;
        SetPropW(combo, kComboProp, reinterpret_cast<HANDLE>(st));
        SetWindowSubclass(combo, &combo_proc, kComboSubclassId, reinterpret_cast<DWORD_PTR>(st));
        ensure_parent_hook(combo);
    } else {
        reinterpret_cast<ComboState*>(existing)->outer = outer_bg;
    }
    // Selection-field height; the combo adds its own frame (~6px) around it.
    const int item_h = std::max(8, field_height_px - scale_px(6, query_dpi(combo)));
    if (auto* st = static_cast<ComboState*>(GetPropW(combo, kComboProp))) st->item_h = item_h;
    SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), item_h);
    InvalidateRect(combo, nullptr, FALSE);
}

void make_button(HWND button, ButtonKind kind, COLORREF outer_bg) noexcept {
    if (!button) return;
    DWORD_PTR existing = 0;
    if (GetWindowSubclass(button, &button_proc, kButtonSubclassId, &existing)) {
        auto* st = reinterpret_cast<ButtonState*>(existing);
        st->outer = outer_bg;
        st->kind = kind;
        InvalidateRect(button, nullptr, FALSE);
        return;
    }
    auto* st = new ButtonState{};
    st->outer = outer_bg;
    st->kind = kind;
    const LONG_PTR style = GetWindowLongPtrW(button, GWL_STYLE);
    st->is_default = (style & BS_TYPEMASK) == BS_DEFPUSHBUTTON;
    SetWindowLongPtrW(button, GWL_STYLE,
                      (style & ~static_cast<LONG_PTR>(BS_TYPEMASK)) | BS_OWNERDRAW);
    SetPropW(button, kButtonProp, reinterpret_cast<HANDLE>(st));
    SetWindowSubclass(button, &button_proc, kButtonSubclassId, reinterpret_cast<DWORD_PTR>(st));
    ensure_parent_hook(button);
    InvalidateRect(button, nullptr, FALSE);
}

void make_tabs(HWND tab, COLORREF outer_bg) noexcept {
    if (!tab) return;
    DWORD_PTR existing = 0;
    if (GetWindowSubclass(tab, &tab_proc, kTabSubclassId, &existing)) {
        reinterpret_cast<TabState*>(existing)->outer = outer_bg;
    } else {
        auto* st = new TabState{};
        st->outer = outer_bg;
        SetWindowSubclass(tab, &tab_proc, kTabSubclassId, reinterpret_cast<DWORD_PTR>(st));
    }
    const UINT dpi = query_dpi(tab);
    TabCtrl_SetPadding(tab, scale_px(16, dpi), scale_px(8, dpi));
    // Item sizes are only recomputed when the font is (re)applied.
    SendMessageW(tab, WM_SETFONT, static_cast<WPARAM>(SendMessageW(tab, WM_GETFONT, 0, 0)), TRUE);
    InvalidateRect(tab, nullptr, FALSE);
}

void make_flat_header(HWND list_view, int height_96dpi, int text_pad_96dpi) noexcept {
    HWND hdr = list_view ? ListView_GetHeader(list_view) : nullptr;
    if (!hdr) return;
    DWORD_PTR existing = 0;
    if (GetWindowSubclass(hdr, &header_proc, kHeaderSubclassId, &existing)) {
        reinterpret_cast<HeaderState*>(existing)->height_96 = height_96dpi;
        reinterpret_cast<HeaderState*>(existing)->pad_96 = text_pad_96dpi;
    } else {
        auto* st = new HeaderState{};
        st->height_96 = height_96dpi;
        st->pad_96 = text_pad_96dpi;
        SetWindowSubclass(hdr, &header_proc, kHeaderSubclassId, reinterpret_cast<DWORD_PTR>(st));
    }
    // Re-run the list's header layout so the new height applies.
    SetWindowPos(list_view, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    InvalidateRect(hdr, nullptr, FALSE);
}

void make_group(HWND group, COLORREF outer_bg) noexcept {
    if (!group) return;
    DWORD_PTR existing = 0;
    if (GetWindowSubclass(group, &group_proc, kGroupSubclassId, &existing)) {
        reinterpret_cast<GroupState*>(existing)->outer = outer_bg;
    } else {
        auto* st = new GroupState{};
        st->outer = outer_bg;
        SetWindowSubclass(group, &group_proc, kGroupSubclassId, reinterpret_cast<DWORD_PTR>(st));
    }
    InvalidateRect(group, nullptr, FALSE);
}

void style_children(HWND parent, COLORREF parent_bg) noexcept {
    if (!parent) return;
    const int field_h = scale_px(kFieldHeight, query_dpi(parent));
    for (HWND c = GetWindow(parent, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        const std::wstring cls = class_name_of(c);
        const LONG_PTR style = GetWindowLongPtrW(c, GWL_STYLE);
        if (_wcsicmp(cls.c_str(), L"Edit") == 0 || _wcsicmp(cls.c_str(), L"ListBox") == 0) {
            make_field(c, parent_bg);
        } else if (_wcsicmp(cls.c_str(), WC_LISTVIEWW) == 0) {
            make_field(c, parent_bg);
            make_flat_header(c, 30, 6);
        } else if (_wcsicmp(cls.c_str(), WC_COMBOBOXW) == 0) {
            if ((style & 0x3) == CBS_DROPDOWNLIST) make_combo(c, parent_bg, field_h);
        } else if (_wcsicmp(cls.c_str(), L"Button") == 0) {
            const LONG_PTR type = style & BS_TYPEMASK;
            if (type == BS_GROUPBOX) make_group(c, parent_bg);
            if (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON) {
                const bool primary = type == BS_DEFPUSHBUTTON || GetDlgCtrlID(c) == IDOK;
                make_button(c, primary ? ButtonKind::Primary : ButtonKind::Secondary, parent_bg);
            }
        } else if (_wcsicmp(cls.c_str(), WC_TABCONTROLW) == 0) {
            make_tabs(c, parent_bg);
        }
    }
}

}  // namespace dl::ui::rounded
