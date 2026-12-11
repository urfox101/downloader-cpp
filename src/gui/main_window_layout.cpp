// Child-control creation, fonts and DPI, the window layout and the main window's own
// painting (toolbar strip, cards, search box and status bar backgrounds).

#include "main_window.hpp"

#include "rounded.hpp"

#include <algorithm>
#include <array>

namespace dl::ui {

using namespace main_window;

namespace {

constexpr UINT_PTR kToolbarBtnSubclassId = 1;
constexpr UINT_PTR kSidebarSubclassId = 2;
constexpr UINT_PTR kListViewSubclassId = 3;
constexpr UINT_PTR kBufferedStaticSubclassId = 4;

constexpr std::array<ButtonSpec, 9> kToolbarSpecs = {{
    {IDC_BTN_ADD, IconId::Add, StrKey::TbAdd, StrKey::TipAdd, RGB(0x21, 0xA3, 0x66), 0},
    {IDC_BTN_START, IconId::Start, StrKey::TbStart, StrKey::TipStart, RGB(0x1E, 0x88, 0xE5), 0},
    {IDC_BTN_PAUSE, IconId::Pause, StrKey::TbPause, StrKey::TipPause, RGB(0xF3, 0x9C, 0x12), 0},
    {IDC_BTN_DELETE, IconId::Delete, StrKey::TbDelete, StrKey::TipDelete, RGB(0xE5, 0x48, 0x4D), 0},
    {IDC_BTN_CLEAR, IconId::Clear, StrKey::TbClearCompleted, StrKey::TipClearCompleted, RGB(0x00, 0x89, 0x7B), 0},
    {IDC_BTN_START_ALL, IconId::StartAll, StrKey::TbStartAll, StrKey::TipStartAll, RGB(0x15, 0x65, 0xC0), 1},
    {IDC_BTN_PAUSE_ALL, IconId::PauseAll, StrKey::TbPauseAll, StrKey::TipPauseAll, RGB(0xD3, 0x54, 0x00), 1},
    {IDC_BTN_SETTINGS, IconId::Settings, StrKey::TbSettings, StrKey::TipSettings, RGB(0x60, 0x7D, 0x8B), 2},
    {kIdcBtnTools, IconId::Folder, StrKey::TbTools, StrKey::TipTools, RGB(0xF5, 0xB9, 0x42), 2},
}};

// Details panel buttons (upstream: Preview / Copy URL / Open folder, plus our log dialog).
constexpr std::array<TextButtonSpec, 4> kDetailButtonSpecs = {{
    {kIdcBtnDetailPreview, StrKey::DetailPreviewBtn},
    {IDC_BTN_DETAIL_COPY_URL, StrKey::DetailCopyUrlBtn},
    {IDC_BTN_DETAIL_FOLDER, StrKey::DetailFolderBtn},
    {IDC_BTN_DETAIL_PROPS, StrKey::DetailPropsBtn},
}};

constexpr std::array<TextButtonSpec, 3> kStatusButtonSpecs = {{
    {IDC_BTN_COMPACT, StrKey::StatusBtnCompact},
    {kIdcBtnStatusTray, StrKey::StatusBtnTray},
    {kIdcBtnStatusExit, StrKey::StatusBtnExit},
}};

[[nodiscard]] UniqueFont create_px_font(UINT dpi, int px, int weight = FW_NORMAL) noexcept {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(px, static_cast<int>(dpi), 96);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lstrcpynW(lf.lfFaceName, L"Segoe UI", LF_FACESIZE);
    return UniqueFont(CreateFontIndirectW(&lf));
}

}  // namespace

void MainWindow::init_brushes_and_fonts(UINT dpi) {
    dpi_ = dpi;
    font_ = create_px_font(dpi_, 13);
    font_bold_ = create_px_font(dpi_, 13, FW_SEMIBOLD);
    font_small_ = create_px_font(dpi_, 12);
    font_tiny_ = create_px_font(dpi_, 11);
    font_title_ = create_px_font(dpi_, 15, FW_SEMIBOLD);
    font_speed_ = create_px_font(dpi_, 18, FW_SEMIBOLD);

    if (!bg_window_brush_) bg_window_brush_.reset(CreateSolidBrush(theme::kBgWindow));
    if (!bg_surface_brush_) bg_surface_brush_.reset(CreateSolidBrush(theme::kBgSurface));
    if (!bg_row_alt_brush_) bg_row_alt_brush_.reset(CreateSolidBrush(theme::kBgRowAlt));
    if (!bg_sidebar_brush_) bg_sidebar_brush_.reset(CreateSolidBrush(theme::kBgSidebar));
    if (!bg_details_brush_) bg_details_brush_.reset(CreateSolidBrush(theme::kBgDetails));
    if (!bg_status_brush_) bg_status_brush_.reset(CreateSolidBrush(theme::kBgStatusBar));
}

void MainWindow::apply_font(HWND child, HFONT font) const noexcept {
    if (child && font) {
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    }
}

HWND MainWindow::make_static(int id, DWORD extra) const {
    HWND w = CreateWindowExW(
        0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX | extra,
        0, 0, 10, 10, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
    if (w) SetWindowSubclass(w, &MainWindow::buffered_static_proc, kBufferedStaticSubclassId, 0);
    return w;
}

// Statics paint their background and then their text straight onto the screen, so a
// value that changes every refresh (speed, sizes) visibly blinks. Render the control
// into a memory DC (WM_PRINTCLIENT) and copy it out in one blit instead.
LRESULT CALLBACK MainWindow::buffered_static_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR) {
    switch (msg) {
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &MainWindow::buffered_static_proc, uid);
            break;
        case WM_ERASEBKGND:
            return 1;  // WM_PAINT covers the whole client area
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int w = rc.right - rc.left;
            const int h = rc.bottom - rc.top;
            if (w > 0 && h > 0) {
                UniqueDc mem(CreateCompatibleDC(dc));
                UniqueBitmap bmp(CreateCompatibleBitmap(dc, w, h));
                if (mem && bmp) {
                    HGDIOBJ old = SelectObject(mem.get(), bmp.get());
                    // Background as the parent colours this static, then the control's
                    // own rendering on top (it fills with the same brush itself).
                    HWND parent = GetParent(hwnd);
                    const auto br = reinterpret_cast<HBRUSH>(SendMessageW(
                        parent, WM_CTLCOLORSTATIC, reinterpret_cast<WPARAM>(mem.get()),
                        reinterpret_cast<LPARAM>(hwnd)));
                    if (br) FillRect(mem.get(), &rc, br);
                    DefSubclassProc(hwnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(mem.get()), PRF_CLIENT);
                    BitBlt(dc, 0, 0, w, h, mem.get(), 0, 0, SRCCOPY);
                    SelectObject(mem.get(), old);
                } else {
                    DefSubclassProc(hwnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
                }
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        default:
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

HWND MainWindow::make_text_button(const TextButtonSpec& spec, COLORREF outer) const {
    HWND b = CreateWindowExW(
        0, L"BUTTON", I18n::tr(spec.label).data(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 80, 28, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(spec.id)), hinst_, nullptr);
    apply_font(b, font_small_.get());
    rounded::make_button(b, rounded::ButtonKind::Secondary, outer);
    return b;
}

void MainWindow::create_children() {
    init_brushes_and_fonts(query_dpi(hwnd_));
    rebuild_menu_bar();

    tooltip_ = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        hwnd_, nullptr, hinst_, nullptr);
    if (tooltip_) {
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, scale_px(320, dpi_));
    }

    for (const auto& spec : kToolbarSpecs) {
        HWND b = CreateWindowExW(
            0, L"BUTTON", I18n::tr(spec.label).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 80, 58, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(spec.id)), hinst_, nullptr);
        apply_font(b, font_small_.get());
        SetWindowSubclass(b, &MainWindow::btn_subclass_proc, kToolbarBtnSubclassId,
                          reinterpret_cast<DWORD_PTR>(this));
        add_tooltip(b, spec.tip);
        buttons_.push_back(ButtonEntry{b, spec});
    }

    speed_label_ = make_static(IDC_TOTAL_SPEED, SS_RIGHT | SS_CENTERIMAGE);
    apply_font(speed_label_, font_speed_.get());

    sidebar_ = CreateWindowExW(
        0, L"LISTBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LBS_NOTIFY | LBS_OWNERDRAWVARIABLE |
            LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT,
        0, 0, 196, 400, hwnd_, reinterpret_cast<HMENU>(IDC_SIDEBAR_LIST), hinst_, nullptr);
    apply_font(sidebar_, font_.get());
    SetWindowSubclass(
        sidebar_, &MainWindow::sidebar_subclass_proc, kSidebarSubclassId,
        reinterpret_cast<DWORD_PTR>(this));
    populate_sidebar();

    search_edit_ = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        0, 0, 220, 22, hwnd_, reinterpret_cast<HMENU>(IDC_SEARCH_EDIT), hinst_, nullptr);
    apply_font(search_edit_, font_.get());
    SendMessageW(
        search_edit_, EM_SETCUEBANNER, TRUE,
        reinterpret_cast<LPARAM>(I18n::tr(StrKey::SearchPlaceholder).data()));

    list_view_ = CreateWindowExW(
        0, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
            LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
        0, 0, 800, 400, hwnd_, reinterpret_cast<HMENU>(IDC_DOWNLOAD_LIST), hinst_, nullptr);
    apply_font(list_view_, font_.get());
    // No "Explorer" theme: its hot-track overlay would tint our own rounded row highlight.
    ListView_SetExtendedListViewStyle(
        list_view_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetBkColor(list_view_, theme::kBgSurface);
    ListView_SetTextBkColor(list_view_, theme::kBgSurface);
    ListView_SetTextColor(list_view_, theme::kTextPrimary);
    apply_list_row_height();
    SetWindowSubclass(
        list_view_, &MainWindow::listview_subclass_proc, kListViewSubclassId,
        reinterpret_cast<DWORD_PTR>(this));
    setup_columns();
    if (HWND hdr = ListView_GetHeader(list_view_)) apply_font(hdr, font_small_.get());
    SendMessageW(list_view_, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
    rounded::make_field(list_view_, theme::kBgWindow);
    rounded::make_flat_header(list_view_, kListHeaderH, kCellPad);

    detail_name_ = make_static(IDC_DETAIL_NAME, SS_ENDELLIPSIS | SS_CENTERIMAGE);
    apply_font(detail_name_, font_title_.get());
    detail_url_ = make_static(IDC_DETAIL_URL, SS_ENDELLIPSIS);
    apply_font(detail_url_, font_small_.get());
    detail_path_ = make_static(kIdcDetailPath, SS_PATHELLIPSIS);
    apply_font(detail_path_, font_small_.get());
    detail_size_ = make_static(kIdcDetailSize, SS_RIGHT);
    apply_font(detail_size_, font_small_.get());
    detail_meta_ = make_static(IDC_DETAIL_META, SS_ENDELLIPSIS);
    apply_font(detail_meta_, font_small_.get());
    detail_error_ = make_static(kIdcDetailError, SS_ENDELLIPSIS);
    apply_font(detail_error_, font_small_.get());
    detail_verify_ = make_static(kIdcDetailVerify, SS_ENDELLIPSIS);
    apply_font(detail_verify_, font_small_.get());
    detail_seg_label_ = make_static(kIdcDetailSegLabel);
    apply_font(detail_seg_label_, font_tiny_.get());
    set_text_if_changed(detail_seg_label_, I18n::tr(StrKey::DetailSegments));

    for (const auto& spec : kDetailButtonSpecs) {
        detail_buttons_.push_back(TextButtonEntry{make_text_button(spec, theme::kBgDetails), spec});
    }

    HWND seg_hwnd = CreateWindowExW(
        0, SegmentBarControl::kClassName, L"",
        WS_CHILD | WS_VISIBLE,
        0, 0, 400, 18, hwnd_, reinterpret_cast<HMENU>(IDC_DETAIL_SEGBAR), hinst_, nullptr);
    seg_bar_.attach(seg_hwnd);
    seg_bar_hwnd_ = seg_hwnd;
    apply_font(seg_bar_hwnd_, font_tiny_.get());

    status_text_ = make_static(kIdcStatusText, SS_CENTERIMAGE | SS_ENDELLIPSIS);
    apply_font(status_text_, font_small_.get());
    status_hint_ = make_static(kIdcStatusHint, SS_RIGHT | SS_CENTERIMAGE | SS_ENDELLIPSIS);
    apply_font(status_hint_, font_tiny_.get());
    for (const auto& spec : kStatusButtonSpecs) {
        status_buttons_.push_back(TextButtonEntry{make_text_button(spec, theme::kBgStatusBar), spec});
    }
}

void MainWindow::rebuild_dpi_resources(UINT new_dpi, const RECT* suggested_rect) {
    if (new_dpi == 0) return;
    init_brushes_and_fonts(new_dpi);

    icon_small_ = load_app_icon_sized(hinst_, scale_px(16, dpi_));
    icon_big_ = load_app_icon_sized(hinst_, scale_px(48, dpi_));
    if (!icon_big_) icon_big_ = load_app_icon_sized(hinst_, scale_px(32, dpi_));
    if (icon_small_) {
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small_.get()));
    }
    if (icon_big_) {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big_.get()));
    }
    update_tray();

    for (const auto& btn : buttons_) apply_font(btn.hwnd, font_small_.get());
    for (const auto* group : {&detail_buttons_, &status_buttons_}) {
        for (const auto& btn : *group) apply_font(btn.hwnd, font_small_.get());
    }
    apply_font(speed_label_, font_speed_.get());
    apply_font(search_edit_, font_.get());
    apply_font(sidebar_, font_.get());
    apply_font(list_view_, font_.get());
    if (HWND hdr = ListView_GetHeader(list_view_)) apply_font(hdr, font_small_.get());
    apply_font(detail_name_, font_title_.get());
    for (HWND w : {detail_url_, detail_path_, detail_size_, detail_meta_, detail_error_,
                   detail_verify_, status_text_}) {
        apply_font(w, font_small_.get());
    }
    apply_font(detail_seg_label_, font_tiny_.get());
    apply_font(status_hint_, font_tiny_.get());
    apply_font(seg_bar_hwnd_, font_tiny_.get());

    populate_sidebar();
    apply_list_row_height();
    if (tooltip_) {
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, scale_px(320, dpi_));
    }

    if (suggested_rect) {
        SetWindowPos(
            hwnd_, nullptr, suggested_rect->left, suggested_rect->top,
            suggested_rect->right - suggested_rect->left,
            suggested_rect->bottom - suggested_rect->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
    }
    // Frames and the flat header recompute their DPI-scaled insets.
    SetWindowPos(list_view_, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    layout();
    InvalidateRect(hwnd_, nullptr, TRUE);
    InvalidateRect(list_view_, nullptr, FALSE);  // new fonts; refreshes only repaint changes
}

int MainWindow::toolbar_button_width(HDC dc, const ButtonEntry& btn) const noexcept {
    const int text_w = measure_text_width(dc, font_small_.get(), I18n::tr(btn.spec.label));
    return std::max(scale_px(kToolBtnMinW, dpi_), text_w + scale_px(16, dpi_));
}

int MainWindow::text_button_width(HDC dc, const TextButtonEntry& btn) const noexcept {
    const int text_w = measure_text_width(dc, font_small_.get(), I18n::tr(btn.spec.label));
    return std::max(scale_px(64, dpi_), text_w + scale_px(28, dpi_));
}

void MainWindow::move_hwnd(HWND w, int x, int y, int cw, int ch) const noexcept {
    if (w) MoveWindow(w, x, y, std::max(0, cw), std::max(0, ch), TRUE);
}

void MainWindow::layout() {
    if (!hwnd_ || !list_view_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    auto sp = [this](int v) { return scale_px(v, dpi_); };

    HDC dc = GetDC(hwnd_);

    // ---- toolbar
    toolbar_rc_ = RECT{0, 0, w, sp(kToolbarH)};
    toolbar_seps_.clear();
    int x = sp(10);
    int prev_group = 0;
    for (const auto& btn : buttons_) {
        if (btn.spec.group != prev_group) {
            toolbar_seps_.push_back(x);
            x += sp(1) + sp(2);
            prev_group = btn.spec.group;
        }
        const int bw = toolbar_button_width(dc, btn);
        move_hwnd(btn.hwnd, x, sp(4), bw, sp(kToolBtnH));
        x += bw + sp(2);
    }
    const int speed_w = std::max(sp(140), w - x - sp(16) - sp(8));
    move_hwnd(speed_label_, w - sp(16) - speed_w, sp(4), speed_w, sp(kToolBtnH));

    // ---- status bar
    const int sb_h = sp(kStatusBarH);
    status_rc_ = RECT{0, h - sb_h, w, h};
    int bx = w - sp(6);
    for (auto it = status_buttons_.rbegin(); it != status_buttons_.rend(); ++it) {
        const int bw = text_button_width(dc, *it);
        bx -= bw;
        move_hwnd(it->hwnd, bx, status_rc_.top + sp(3), bw, sb_h - sp(6));
        bx -= sp(8);
    }
    status_buttons_left_ = bx;
    place_status_text(dc);

    // ---- body
    const int m = sp(kMargin);
    const int body_top = toolbar_rc_.bottom + m;
    const int body_bottom = status_rc_.top - m;

    sidebar_card_rc_ = RECT{m, body_top, m + sp(kSidebarW), body_bottom};
    move_hwnd(sidebar_, sidebar_card_rc_.left + sp(6), sidebar_card_rc_.top + sp(8),
              sp(kSidebarW) - sp(12), (body_bottom - body_top) - sp(16));

    const int right_x = sidebar_card_rc_.right + m;
    const int right_w = std::max(sp(240), w - right_x - m);
    search_box_rc_ = RECT{right_x, body_top, right_x + right_w, body_top + sp(kSearchH)};
    const int icon_sz = sp(16);
    search_icon_rc_ = RECT{
        search_box_rc_.left + sp(10),
        search_box_rc_.top + (sp(kSearchH) - icon_sz) / 2,
        search_box_rc_.left + sp(10) + icon_sz,
        search_box_rc_.top + (sp(kSearchH) - icon_sz) / 2 + icon_sz,
    };
    int edit_h = sp(18);
    if (dc) {
        HGDIOBJ old_font = SelectObject(dc, font_.get());
        TEXTMETRICW tm{};
        if (GetTextMetricsW(dc, &tm)) edit_h = static_cast<int>(tm.tmHeight) + sp(2);
        SelectObject(dc, old_font);
    }
    const int edit_x = search_icon_rc_.right + sp(8);
    move_hwnd(search_edit_, edit_x, search_box_rc_.top + (sp(kSearchH) - edit_h) / 2,
              search_box_rc_.right - edit_x - sp(10), edit_h);

    const int det_h = detail_visible_ ? sp(kDetailsH - (detail_has_verify_ ? 0 : 23)) : 0;
    const int list_top = search_box_rc_.bottom + m;
    const int list_bottom = detail_visible_ ? body_bottom - det_h - m : body_bottom;
    move_hwnd(list_view_, right_x, list_top, right_w, std::max(sp(80), list_bottom - list_top));
    fit_columns();

    // ---- details card (upstream: padding 12, spacing 6)
    detail_card_rc_ = detail_visible_ ? RECT{right_x, body_bottom - det_h, right_x + right_w, body_bottom}
                                      : RECT{};
    const int in_pad = sp(12);
    const int cx = detail_card_rc_.left + in_pad;
    const int cw = right_w - in_pad * 2;
    int y = detail_card_rc_.top + in_pad;
    int btn_right = detail_card_rc_.right - in_pad;
    for (auto it = detail_buttons_.rbegin(); it != detail_buttons_.rend(); ++it) {
        const int bw = text_button_width(dc, *it);
        btn_right -= bw;
        move_hwnd(it->hwnd, btn_right, y, bw, sp(28));
        btn_right -= sp(8);
    }
    move_hwnd(detail_name_, cx, y, btn_right - cx - sp(4), sp(28));
    y += sp(28) + sp(6);
    const int line_h = sp(17);
    move_hwnd(detail_url_, cx, y, cw, line_h);
    y += line_h + sp(6);
    const int size_w = sp(200);
    move_hwnd(detail_path_, cx, y, cw - size_w - sp(18), line_h);
    move_hwnd(detail_size_, cx + cw - size_w, y, size_w, line_h);
    y += line_h + sp(6);
    detail_meta_row_ = RECT{cx, y, cx + cw, y + line_h};
    place_detail_meta(dc);
    y += line_h + sp(6);
    move_hwnd(detail_verify_, cx, y, cw, line_h);
    if (detail_has_verify_) y += line_h + sp(6);
    move_hwnd(detail_seg_label_, cx, y, cw, sp(15));
    y += sp(15) + sp(5);
    move_hwnd(seg_bar_hwnd_, cx, y, cw, sp(18));

    for (HWND d : {detail_name_, detail_url_, detail_path_, detail_size_, detail_meta_, detail_error_,
                   detail_seg_label_, seg_bar_hwnd_}) {
        ShowWindow(d, detail_visible_ ? SW_SHOWNA : SW_HIDE);
    }
    ShowWindow(detail_verify_, detail_visible_ && detail_has_verify_ ? SW_SHOWNA : SW_HIDE);
    for (const auto& b : detail_buttons_) ShowWindow(b.hwnd, detail_visible_ ? SW_SHOWNA : SW_HIDE);

    if (dc) ReleaseDC(hwnd_, dc);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Status line: the text static is as wide as its text, the hint takes the rest.
// Called by layout() and whenever the status text changes. `dc` may be null.
void MainWindow::place_status_text(HDC dc) {
    if (!status_text_ || IsRectEmpty(&status_rc_)) return;
    const bool own_dc = (dc == nullptr);
    if (own_dc) dc = GetDC(hwnd_);
    auto sp = [this](int v) { return scale_px(v, dpi_); };
    const int sb_h = status_rc_.bottom - status_rc_.top;
    const int bx = status_buttons_left_;
    const int status_w = std::min(
        measure_text_width(dc, font_small_.get(), cached_text(status_text_)) + sp(4),
        std::max(0, bx - sp(12) - sp(40)));
    move_hwnd(status_text_, sp(12), status_rc_.top + sp(1), status_w, sb_h - sp(2));
    const int hint_x = sp(12) + status_w + sp(8);
    move_hwnd(status_hint_, hint_x, status_rc_.top + sp(1), bx - hint_x, sb_h - sp(2));
    if (own_dc && dc) ReleaseDC(hwnd_, dc);
}

// Detail meta line: the meta static is as wide as its text, the error text takes the
// rest. Called by layout() and whenever the meta text changes. `dc` may be null.
void MainWindow::place_detail_meta(HDC dc) {
    if (!detail_meta_ || IsRectEmpty(&detail_meta_row_)) return;
    const bool own_dc = (dc == nullptr);
    if (own_dc) dc = GetDC(hwnd_);
    auto sp = [this](int v) { return scale_px(v, dpi_); };
    const RECT r = detail_meta_row_;
    const int cw = r.right - r.left;
    const int line_h = r.bottom - r.top;
    const int meta_w = std::min(cw, measure_text_width(dc, font_small_.get(), cached_text(detail_meta_)) + sp(4));
    move_hwnd(detail_meta_, r.left, r.top, meta_w, line_h);
    move_hwnd(detail_error_, r.left + meta_w + sp(18), r.top, cw - meta_w - sp(18), line_h);
    if (own_dc && dc) ReleaseDC(hwnd_, dc);
}

void MainWindow::paint_window(HDC hdc, const RECT& client) {
    FillRect(hdc, &client, bg_window_brush_.get());
    auto sp = [this](int v) { return scale_px(v, dpi_); };

    // Toolbar: white strip, 1px separators between groups, 1px bottom border.
    FillRect(hdc, &toolbar_rc_, bg_surface_brush_.get());
    {
        UniqueBrush sep(CreateSolidBrush(theme::kSeparator));
        RECT bottom{toolbar_rc_.left, toolbar_rc_.bottom - 1, toolbar_rc_.right, toolbar_rc_.bottom};
        FillRect(hdc, &bottom, sep.get());
        for (const int x : toolbar_seps_) {
            RECT line{x, sp(4), x + std::max(1, sp(1)), toolbar_rc_.bottom - sp(4)};
            FillRect(hdc, &line, sep.get());
        }
    }

    rounded::fill_frame(hdc, sidebar_card_rc_, sp(theme::kRadiusCard), theme::kBgSidebar, theme::kSeparator);

    rounded::fill_frame(
        hdc, search_box_rc_, sp(theme::kRadiusField), theme::kBgSurface,
        search_focused_ ? theme::kBorderFocus : theme::kBorder, search_focused_ ? 1.5f : 1.0f);
    icons_.draw(hdc, IconId::Search, search_icon_rc_, theme::kTextFaint);

    if (detail_visible_) {
        rounded::fill_frame(hdc, detail_card_rc_, sp(theme::kRadiusCard), theme::kBgDetails,
                            theme::kSeparator);
    }

    FillRect(hdc, &status_rc_, bg_status_brush_.get());
    {
        UniqueBrush sep(CreateSolidBrush(theme::kSeparator));
        RECT top{status_rc_.left, status_rc_.top, status_rc_.right, status_rc_.top + 1};
        FillRect(hdc, &top, sep.get());
    }
}

}  // namespace dl::ui
