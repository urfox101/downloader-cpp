#include "compact_window.hpp"

#include "dlcore/util.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "theme.hpp"

#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>

namespace dl::ui {

namespace {

constexpr wchar_t kCompactWndClass[] = L"DownloaderCppCompactFloatingWnd";

constexpr int kBtnAdd = 3201;
constexpr int kBtnStartAll = 3202;
constexpr int kBtnPauseAll = 3203;
constexpr int kBtnRestore = 3204;

[[nodiscard]] std::wstring format_three_counts(
    std::wstring_view fmt, std::size_t a, std::size_t b, std::size_t c) {
    std::wstring out(fmt);
    const std::array<std::wstring, 3> vals{
        std::to_wstring(a),
        std::to_wstring(b),
        std::to_wstring(c),
    };
    for (const auto& v : vals) {
        if (const auto pos = out.find(L"%zu"); pos != std::wstring::npos) {
            out.replace(pos, 3, v);
        }
    }
    return out;
}

[[nodiscard]] RECT compute_compact_rect(
    int client_w, int client_h, DWORD style, DWORD ex_style, UINT dpi) noexcept {
    RECT rc{0, 0, client_w, client_h};
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using AdjustFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
        if (const FARPROC proc = GetProcAddress(user32, "AdjustWindowRectExForDpi")) {
            const auto fn = std::bit_cast<AdjustFn>(proc);
            if (fn(&rc, style, FALSE, ex_style, dpi)) return rc;
        }
    }
    AdjustWindowRectEx(&rc, style, FALSE, ex_style);
    return rc;
}

}  // namespace

void CompactWindow::ensure_class(HINSTANCE hinst) noexcept {
    WNDCLASSEXW existing{};
    if (GetClassInfoExW(hinst, kCompactWndClass, &existing)) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &CompactWindow::wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kCompactWndClass;
    RegisterClassExW(&wc);
}

CompactWindow::CompactWindow(
    HINSTANCE hinst, SvgIconRegistry& icons, CompactCallbacks callbacks)
    : hinst_(hinst), icons_(icons), callbacks_(std::move(callbacks)) {}

CompactWindow::~CompactWindow() noexcept {
    destroy();
}

bool CompactWindow::create(HWND owner) {
    if (hwnd_ && IsWindow(hwnd_)) return true;

    ensure_class(hinst_);

    const UINT init_dpi = query_dpi(owner);
    constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    constexpr DWORD kExStyle = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_ACCEPTFILES;
    const RECT wrc = compute_compact_rect(
        scale_px(352, init_dpi), scale_px(174, init_dpi), kStyle, kExStyle, init_dpi);

    hwnd_ = CreateWindowExW(
        kExStyle, kCompactWndClass, I18n::tr(StrKey::CompactTitle).data(), kStyle, CW_USEDEFAULT,
        CW_USEDEFAULT, wrc.right - wrc.left, wrc.bottom - wrc.top, owner, nullptr, hinst_, this);
    return hwnd_ != nullptr;
}

void CompactWindow::destroy() noexcept {
    if (tooltip_ && IsWindow(tooltip_)) {
        DestroyWindow(tooltip_);
        tooltip_ = nullptr;
    }
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    btn_add_ = nullptr;
    btn_start_all_ = nullptr;
    btn_pause_all_ = nullptr;
    btn_restore_ = nullptr;
    hovered_btn_ = nullptr;
}

void CompactWindow::show() {
    if (!hwnd_ || !IsWindow(hwnd_)) {
        if (!create(nullptr)) return;
    }
    if (!positioned_) {
        RECT wrc{};
        GetWindowRect(hwnd_, &wrc);
        const int ww = wrc.right - wrc.left;
        const int wh = wrc.bottom - wrc.top;
        HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        RECT work{};
        if (GetMonitorInfoW(mon, &mi)) {
            work = mi.rcWork;
        } else {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        }
        const int margin = scale_px(20, dpi_);
        const int x = std::max(work.left, work.right - ww - margin);
        const int y = std::max(work.top, work.bottom - wh - margin);
        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        positioned_ = true;
    }
    ShowWindow(hwnd_, SW_SHOW);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CompactWindow::hide() {
    if (hwnd_ && IsWindow(hwnd_)) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

bool CompactWindow::is_visible() const noexcept {
    return hwnd_ && IsWindow(hwnd_) && IsWindowVisible(hwnd_);
}

void CompactWindow::update_stats(const CompactStats& stats) {
    stats_ = stats;
    if (hwnd_ && IsWindow(hwnd_) && IsWindowVisible(hwnd_)) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void CompactWindow::update_from_snapshots(const std::vector<dlcore::Snapshot>& snapshots) {
    CompactStats next{};
    next.total_count = snapshots.size();
    std::uint64_t known_total = 0;
    std::uint64_t known_done = 0;

    for (const auto& s : snapshots) {
        next.total_speed_bps += s.speed;
        if (s.status == dlcore::Status::Queued || s.status == dlcore::Status::Downloading ||
            s.status == dlcore::Status::Verifying) {
            ++next.active_count;
        } else if (s.status == dlcore::Status::Completed) {
            ++next.completed_count;
        }
        if (s.total && *s.total > 0) {
            known_total += *s.total;
            known_done += std::min(s.downloaded, *s.total);
        }
    }
    if (known_total > 0) {
        next.aggregate_progress = std::clamp(
            static_cast<float>(static_cast<double>(known_done) / static_cast<double>(known_total)),
            0.0f, 1.0f);
    } else if (next.total_count > 0 && next.completed_count == next.total_count) {
        next.aggregate_progress = 1.0f;
    }

    update_stats(next);
}

void CompactWindow::refresh_language() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    SetWindowTextW(hwnd_, I18n::tr(StrKey::CompactTitle).data());
    update_tooltips();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CompactWindow::rebuild_resources(UINT new_dpi) {
    dpi_ = new_dpi;
    font_title_ = create_ui_font(dpi_, 9, FW_SEMIBOLD);
    font_speed_ = create_ui_font(dpi_, 14, FW_BOLD);
    font_body_ = create_ui_font(dpi_, 9, FW_NORMAL);
    font_small_ = create_ui_font(dpi_, 8, FW_SEMIBOLD);
    icon_small_ = icons_.render_icon(IconId::App, scale_px(16, dpi_));
    if (hwnd_ && icon_small_) {
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small_.get()));
    }
}

void CompactWindow::on_create() {
    theme::enable_modern_window_chrome(hwnd_);
    DragAcceptFiles(hwnd_, TRUE);
    rebuild_resources(query_dpi(hwnd_));

    auto make_btn = [&](int id) -> HWND {
        HWND b = CreateWindowExW(
            0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 36, 28,
            hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
        if (b) {
            SetWindowSubclass(
                b, &CompactWindow::btn_subclass_proc, static_cast<UINT_PTR>(id),
                reinterpret_cast<DWORD_PTR>(this));
        }
        return b;
    };

    btn_add_ = make_btn(kBtnAdd);
    btn_start_all_ = make_btn(kBtnStartAll);
    btn_pause_all_ = make_btn(kBtnPauseAll);
    btn_restore_ = make_btn(kBtnRestore);

    tooltip_ = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr, hinst_, nullptr);
    if (tooltip_) {
        SetWindowPos(tooltip_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        auto add_tip = [&](HWND target, StrKey key) {
            if (!target) return;
            TOOLINFOW ti{};
            ti.cbSize = sizeof(ti);
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = hwnd_;
            ti.uId = reinterpret_cast<UINT_PTR>(target);
            ti.lpszText = const_cast<LPWSTR>(I18n::tr(key).data());
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        };
        add_tip(btn_add_, StrKey::CompactTipAdd);
        add_tip(btn_start_all_, StrKey::CompactTipStartAll);
        add_tip(btn_pause_all_, StrKey::CompactTipPauseAll);
        add_tip(btn_restore_, StrKey::CompactTipRestore);
    }

    layout();
}

void CompactWindow::update_tooltips() const noexcept {
    if (!tooltip_) return;
    auto upd = [&](HWND target, StrKey key) {
        if (!target) return;
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(target);
        ti.lpszText = const_cast<LPWSTR>(I18n::tr(key).data());
        SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    };
    upd(btn_add_, StrKey::CompactTipAdd);
    upd(btn_start_all_, StrKey::CompactTipStartAll);
    upd(btn_pause_all_, StrKey::CompactTipPauseAll);
    upd(btn_restore_, StrKey::CompactTipRestore);
}

void CompactWindow::layout() const noexcept {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const int outer = scale_px(10, dpi_);
    const int inner = scale_px(12, dpi_);
    const int gap = scale_px(8, dpi_);
    const int btn_h = scale_px(30, dpi_);
    const int btn_y = std::max(outer, h - outer - inner - btn_h);
    const int avail_w = std::max(scale_px(160, dpi_), w - (outer + inner) * 2);
    const int btn_w = std::max(scale_px(32, dpi_), (avail_w - gap * 3) / 4);

    int x = outer + inner;
    const std::array<HWND, 4> btns{btn_add_, btn_start_all_, btn_pause_all_, btn_restore_};
    for (HWND b : btns) {
        if (b) MoveWindow(b, x, btn_y, btn_w, btn_h, TRUE);
        x += btn_w + gap;
    }
}

void CompactWindow::paint(HDC target_dc) const noexcept {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    UniqueDc mem_dc(CreateCompatibleDC(target_dc));
    UniqueBitmap mem_bmp(CreateCompatibleBitmap(target_dc, w, h));
    if (!mem_dc || !mem_bmp) return;
    HGDIOBJ old_bmp = SelectObject(mem_dc.get(), mem_bmp.get());

    {
        UniqueBrush bg(CreateSolidBrush(theme::kBgWindow));
        FillRect(mem_dc.get(), &rc, bg.get());
    }

    const int outer = scale_px(10, dpi_);
    const RECT card{outer, outer, std::max(outer + 1, w - outer), std::max(outer + 1, h - outer)};
    theme::draw_rounded_rect(
        mem_dc.get(), card, scale_px(8, dpi_), theme::kBgSurface, theme::kBorder, 1);

    const int pad = scale_px(12, dpi_);
    const int content_x = card.left + pad;
    const int content_r = card.right - pad;
    const int icon_px = scale_px(26, dpi_);
    const int top_y = card.top + pad;

    const RECT icon_rc{content_x, top_y, content_x + icon_px, top_y + icon_px};
    icons_.draw(mem_dc.get(), IconId::App, icon_rc);

    SetBkMode(mem_dc.get(), TRANSPARENT);

    // Speed readout on top-right
    const std::string speed_utf8 =
        dlcore::human_size(static_cast<std::uint64_t>(std::max(0.0, stats_.total_speed_bps))) +
        "/s";
    const std::wstring speed_w = utf8_to_wide(speed_utf8);
    RECT speed_rc{content_x + icon_px + scale_px(10, dpi_), top_y - scale_px(2, dpi_), content_r,
                 top_y + scale_px(26, dpi_)};
    HGDIOBJ old_font = SelectObject(mem_dc.get(), font_speed_.get());
    SetTextColor(
        mem_dc.get(), stats_.total_speed_bps > 1.0 ? theme::kAccent : theme::kTextPrimary);
    DrawTextW(
        mem_dc.get(), speed_w.c_str(), static_cast<int>(speed_w.size()), &speed_rc,
        DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Title & subtitle on top-left next to icon
    RECT title_rc{
        content_x + icon_px + scale_px(10, dpi_), top_y,
        std::max(content_x + icon_px + scale_px(90, dpi_), content_r - scale_px(125, dpi_)),
        top_y + scale_px(18, dpi_)};
    SelectObject(mem_dc.get(), font_title_.get());
    SetTextColor(mem_dc.get(), theme::kTextPrimary);
    const auto title_sv = I18n::tr(StrKey::CompactTitle);
    DrawTextW(
        mem_dc.get(), title_sv.data(), static_cast<int>(title_sv.size()), &title_rc,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    RECT sub_rc{
        title_rc.left, top_y + scale_px(18, dpi_), content_r, top_y + scale_px(34, dpi_)};
    SelectObject(mem_dc.get(), font_small_.get());
    SetTextColor(mem_dc.get(), theme::kTextSecondary);
    const auto speed_lbl = I18n::tr(StrKey::CompactSpeedLabel);
    DrawTextW(
        mem_dc.get(), speed_lbl.data(), static_cast<int>(speed_lbl.size()), &sub_rc,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Counts line
    const int counts_y = top_y + scale_px(40, dpi_);
    const std::wstring counts_w = format_three_counts(
        I18n::tr(StrKey::CompactItemsFormat), stats_.active_count, stats_.completed_count,
        stats_.total_count);
    RECT counts_rc{content_x, counts_y, content_r, counts_y + scale_px(20, dpi_)};
    SelectObject(mem_dc.get(), font_body_.get());
    SetTextColor(mem_dc.get(), theme::kTextSecondary);
    DrawTextW(
        mem_dc.get(), counts_w.c_str(), static_cast<int>(counts_w.size()), &counts_rc,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    // Aggregate rounded progress bar
    const int bar_y = counts_y + scale_px(24, dpi_);
    const int bar_h = scale_px(20, dpi_);
    const RECT bar_rc{content_x, bar_y, content_r, bar_y + bar_h};
    const int rad = std::max(3, scale_px(5, dpi_));

    theme::fill_rounded_rect(mem_dc.get(), bar_rc, rad, theme::kBgTrack);
    const float clamped_prog = std::clamp(stats_.aggregate_progress, 0.0f, 1.0f);
    if (clamped_prog > 0.0f) {
        const int bar_w = bar_rc.right - bar_rc.left;
        const int fill_w = std::max(rad * 2, static_cast<int>(std::lround(bar_w * clamped_prog)));
        const RECT fill_rc{
            bar_rc.left, bar_rc.top, std::min(bar_rc.right, bar_rc.left + fill_w), bar_rc.bottom};
        UniqueRegion clip_rgn(CreateRoundRectRgn(
            bar_rc.left, bar_rc.top, bar_rc.right + 1, bar_rc.bottom + 1, rad * 2, rad * 2));
        SelectClipRgn(mem_dc.get(), clip_rgn.get());
        const COLORREF fill_col =
            (clamped_prog >= 0.999f && stats_.active_count == 0 && stats_.total_count > 0)
                ? theme::kSuccess
                : theme::kAccent;
        theme::fill_rounded_rect(mem_dc.get(), fill_rc, rad, fill_col);
        SelectClipRgn(mem_dc.get(), nullptr);
    }

    {
        UniquePen border_pen(CreatePen(PS_SOLID, 1, theme::kBorder));
        HGDIOBJ old_p = SelectObject(mem_dc.get(), border_pen.get());
        HGDIOBJ old_b = SelectObject(mem_dc.get(), GetStockObject(NULL_BRUSH));
        RoundRect(
            mem_dc.get(), bar_rc.left, bar_rc.top, bar_rc.right, bar_rc.bottom, rad * 2, rad * 2);
        SelectObject(mem_dc.get(), old_b);
        SelectObject(mem_dc.get(), old_p);
    }

    std::wostringstream pct_oss;
    const double pct = static_cast<double>(clamped_prog) * 100.0;
    pct_oss << std::fixed << std::setprecision((pct >= 99.95 || pct <= 0.05) ? 0 : 1) << pct
            << L"%";
    const std::wstring pct_w = pct_oss.str();
    SelectObject(mem_dc.get(), font_small_.get());
    RECT halo_rc = bar_rc;
    OffsetRect(&halo_rc, 0, 1);
    SetTextColor(mem_dc.get(), RGB(0xFF, 0xFF, 0xFF));
    DrawTextW(
        mem_dc.get(), pct_w.c_str(), static_cast<int>(pct_w.size()), &halo_rc,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SetTextColor(mem_dc.get(), theme::kTextPrimary);
    DrawTextW(
        mem_dc.get(), pct_w.c_str(), static_cast<int>(pct_w.size()), const_cast<RECT*>(&bar_rc),
        DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(mem_dc.get(), old_font);
    BitBlt(target_dc, 0, 0, w, h, mem_dc.get(), 0, 0, SRCCOPY);
    SelectObject(mem_dc.get(), old_bmp);
}

void CompactWindow::draw_icon_button(const DRAWITEMSTRUCT& dis) const noexcept {
    const int w = dis.rcItem.right - dis.rcItem.left;
    const int h = dis.rcItem.bottom - dis.rcItem.top;
    if (w <= 0 || h <= 0) return;

    UniqueDc mem_dc(CreateCompatibleDC(dis.hDC));
    UniqueBitmap mem_bmp(CreateCompatibleBitmap(dis.hDC, w, h));
    if (!mem_dc || !mem_bmp) return;
    HGDIOBJ old_bmp = SelectObject(mem_dc.get(), mem_bmp.get());

    const RECT local{0, 0, w, h};
    {
        UniqueBrush parent_bg(CreateSolidBrush(theme::kBgSurface));
        FillRect(mem_dc.get(), &local, parent_bg.get());
    }

    const bool pressed = (dis.itemState & ODS_SELECTED) != 0;
    const bool focused = (dis.itemState & ODS_FOCUS) != 0;
    const bool hovered = (dis.hwndItem == hovered_btn_);

    COLORREF bg_col = theme::kBgWindow;
    COLORREF border_col = theme::kBorder;
    if (pressed) {
        bg_col = theme::kBgPressed;
        border_col = theme::kAccent;
    } else if (hovered) {
        bg_col = theme::kBgHover;
        border_col = theme::kBorderFocus;
    } else if (focused) {
        border_col = theme::kBorderFocus;
    }

    theme::draw_rounded_rect(mem_dc.get(), local, scale_px(6, dpi_), bg_col, border_col, 1);

    IconId icon_id = IconId::App;
    switch (dis.CtlID) {
        case kBtnAdd: icon_id = IconId::Add; break;
        case kBtnStartAll: icon_id = IconId::StartAll; break;
        case kBtnPauseAll: icon_id = IconId::PauseAll; break;
        case kBtnRestore: icon_id = IconId::Compact; break;
        default: break;
    }

    const int icon_px = std::max(14, std::min(w, h) - scale_px(10, dpi_));
    const RECT icon_rc{
        (w - icon_px) / 2,
        (h - icon_px) / 2,
        (w - icon_px) / 2 + icon_px,
        (h - icon_px) / 2 + icon_px,
    };
    icons_.draw(mem_dc.get(), icon_id, icon_rc);

    BitBlt(dis.hDC, dis.rcItem.left, dis.rcItem.top, w, h, mem_dc.get(), 0, 0, SRCCOPY);
    SelectObject(mem_dc.get(), old_bmp);
}

LRESULT CALLBACK CompactWindow::btn_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* self = reinterpret_cast<CompactWindow*>(ref);
    if (self) {
        if (msg == WM_MOUSEMOVE) {
            if (self->hovered_btn_ != hwnd) {
                self->hovered_btn_ = hwnd;
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (msg == WM_MOUSELEAVE) {
            if (self->hovered_btn_ == hwnd) {
                self->hovered_btn_ = nullptr;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (msg == WM_NCDESTROY) {
            RemoveWindowSubclass(hwnd, &CompactWindow::btn_subclass_proc, uid);
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK CompactWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    auto* self = reinterpret_cast<CompactWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_CREATE:
            self->hwnd_ = hwnd;
            self->on_create();
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            self->paint(dc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_DRAWITEM: {
            const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
            if (dis && dis->CtlType == ODT_BUTTON) {
                self->draw_icon_button(*dis);
                return TRUE;
            }
            break;
        }

        case WM_SIZE:
            self->layout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_DPICHANGED: {
            self->rebuild_resources(HIWORD(wp));
            const auto* suggested = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(
                hwnd, nullptr, suggested->left, suggested->top,
                suggested->right - suggested->left, suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            self->layout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_COMMAND: {
            switch (LOWORD(wp)) {
                case kBtnAdd:
                    if (self->callbacks_.on_add) self->callbacks_.on_add();
                    return 0;
                case kBtnStartAll:
                    if (self->callbacks_.on_start_all) self->callbacks_.on_start_all();
                    return 0;
                case kBtnPauseAll:
                    if (self->callbacks_.on_pause_all) self->callbacks_.on_pause_all();
                    return 0;
                case kBtnRestore:
                    self->hide();
                    if (self->callbacks_.on_restore_main) self->callbacks_.on_restore_main();
                    return 0;
                default:
                    break;
            }
            break;
        }

        case WM_DROPFILES: {
            HDROP hdrop = reinterpret_cast<HDROP>(wp);
            const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFU, nullptr, 0);
            std::vector<std::filesystem::path> paths;
            paths.reserve(count);
            for (UINT i = 0; i < count; ++i) {
                const UINT len = DragQueryFileW(hdrop, i, nullptr, 0);
                if (len > 0) {
                    std::wstring buf(len + 1, L'\0');
                    DragQueryFileW(hdrop, i, buf.data(), len + 1);
                    buf.resize(len);
                    paths.emplace_back(std::move(buf));
                }
            }
            DragFinish(hdrop);
            if (!paths.empty() && self->callbacks_.on_drop_files) {
                self->callbacks_.on_drop_files(std::move(paths));
            }
            return 0;
        }

        case WM_CLOSE:
            self->hide();
            if (self->callbacks_.on_restore_main) self->callbacks_.on_restore_main();
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace dl::ui
