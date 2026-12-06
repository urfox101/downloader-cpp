#include "add_dialog.hpp"

#include "dlcore/checksum.hpp"
#include "dlcore/util.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "rounded.hpp"
#include "theme.hpp"
#include "win32_raii.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace dl::ui {

namespace {

constexpr wchar_t kAddDlgClass[] = L"DownloaderCppAddDialog";
constexpr int kIdBrowseDir = 3301;

[[nodiscard]] std::wstring normalize_crlf(std::wstring_view in) {
    std::wstring out;
    out.reserve(in.size() + 16);
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == L'\r') {
            out += L"\r\n";
            if (i + 1 < in.size() && in[i + 1] == L'\n') ++i;
        } else if (in[i] == L'\n') {
            out += L"\r\n";
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

[[nodiscard]] std::wstring get_window_text(HWND hwnd) {
    if (!hwnd) return {};
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
    const int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
    buf.resize(copied > 0 ? static_cast<std::size_t>(copied) : 0U);
    return buf;
}

[[nodiscard]] std::optional<std::uint32_t> parse_uint_range(
    std::string_view raw, std::uint32_t min_v, std::uint32_t max_v) noexcept {
    const std::string trimmed = dlcore::trim_ascii(raw);
    if (trimmed.empty()) return std::nullopt;
    std::uint32_t val = 0;
    const auto* begin = trimmed.data();
    const auto* end = trimmed.data() + trimmed.size();
    const auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc() || ptr != end) return std::nullopt;
    if (val < min_v || val > max_v) return std::nullopt;
    return val;
}

[[nodiscard]] std::vector<std::string> split_nonempty_lines(std::string_view text) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const auto line_raw = (nl == std::string_view::npos)
                                  ? text.substr(pos)
                                  : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        std::string trimmed = dlcore::trim_ascii(line_raw);
        if (!trimmed.empty()) {
            out.push_back(std::move(trimmed));
        }
    }
    return out;
}

[[nodiscard]] RECT compute_dlg_rect(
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

struct AddDialogState {
    HINSTANCE hinst{nullptr};
    SvgIconRegistry& icons;
    const dlcore::Settings& settings;
    std::wstring prefill_urls;

    HWND hwnd{nullptr};
    HWND lbl_urls{nullptr};
    HWND edit_urls{nullptr};
    HWND lbl_dir{nullptr};
    HWND edit_dir{nullptr};
    HWND btn_browse{nullptr};
    HWND lbl_conns{nullptr};
    HWND edit_conns{nullptr};
    HWND lbl_speed{nullptr};
    HWND edit_speed{nullptr};
    HWND lbl_priority{nullptr};
    HWND combo_priority{nullptr};
    HWND lbl_conflict{nullptr};
    HWND combo_conflict{nullptr};
    HWND lbl_checksum{nullptr};
    HWND edit_checksum{nullptr};
    HWND chk_start{nullptr};
    HWND grp_adv{nullptr};
    HWND lbl_referer{nullptr};
    HWND edit_referer{nullptr};
    HWND lbl_ua{nullptr};
    HWND edit_ua{nullptr};
    HWND lbl_cookie{nullptr};
    HWND edit_cookie{nullptr};
    HWND lbl_mirrors{nullptr};
    HWND edit_mirrors{nullptr};
    HWND btn_ok{nullptr};
    HWND btn_cancel{nullptr};

    UINT dpi{96};
    UniqueFont font_ui;
    UniqueFont font_bold;
    UniqueBrush br_window;
    UniqueBrush br_surface;
    UniqueIcon icon_small;

    bool done{false};
    std::optional<AddDownloadBatch> result;

    AddDialogState(
        HINSTANCE inst,
        SvgIconRegistry& reg,
        const dlcore::Settings& cfg,
        std::wstring prefill)
        : hinst(inst), icons(reg), settings(cfg), prefill_urls(std::move(prefill)) {}

    void rebuild_resources(UINT new_dpi) {
        dpi = new_dpi;
        font_ui = create_ui_font(dpi, 9, FW_NORMAL);
        font_bold = create_ui_font(dpi, 9, FW_SEMIBOLD);
        if (!br_window) br_window.reset(CreateSolidBrush(theme::kBgWindow));
        if (!br_surface) br_surface.reset(CreateSolidBrush(theme::kBgSurface));
        icon_small = icons.render_icon(IconId::Add, scale_px(16, dpi));
        if (hwnd && icon_small) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small.get()));
        }
    }

    void apply_fonts() const noexcept {
        auto set_f = [](HWND w, HFONT f) noexcept {
            if (w && f) SendMessageW(w, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
        };
        const std::array<HWND, 24> controls{
            lbl_urls,     edit_urls,   lbl_dir,       edit_dir,     btn_browse,    lbl_conns,
            edit_conns,   lbl_speed,   edit_speed,    lbl_priority, combo_priority, lbl_conflict,
            combo_conflict, lbl_checksum, edit_checksum, chk_start,    grp_adv,       lbl_referer,
            edit_referer, lbl_ua,      edit_ua,       lbl_cookie,   edit_cookie,   lbl_mirrors,
        };
        for (HWND w : controls) set_f(w, font_ui.get());
        set_f(edit_mirrors, font_ui.get());
        set_f(btn_ok, font_bold.get());
        set_f(btn_cancel, font_ui.get());
    }

    void layout() const noexcept {
        if (!hwnd) return;
        const int m = scale_px(16, dpi);
        const int cw = scale_px(560, dpi);
        const int w = cw - m * 2;
        const int gap = scale_px(12, dpi);
        const int half_w = (w - gap) / 2;
        const int col2_x = m + half_w + gap;

        int y = scale_px(14, dpi);
        MoveWindow(lbl_urls, m, y, w, scale_px(20, dpi), TRUE);
        y += scale_px(22, dpi);
        MoveWindow(edit_urls, m, y, w, scale_px(82, dpi), TRUE);
        y += scale_px(92, dpi);

        MoveWindow(lbl_dir, m, y, w, scale_px(20, dpi), TRUE);
        y += scale_px(22, dpi);
        const int browse_w = scale_px(100, dpi);
        const int dir_w = w - browse_w - scale_px(8, dpi);
        MoveWindow(edit_dir, m, y, dir_w, scale_px(26, dpi), TRUE);
        MoveWindow(btn_browse, m + dir_w + scale_px(8, dpi), y, browse_w, scale_px(26, dpi), TRUE);
        y += scale_px(36, dpi);

        MoveWindow(lbl_conns, m, y, half_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_speed, col2_x, y, half_w, scale_px(20, dpi), TRUE);
        y += scale_px(22, dpi);
        MoveWindow(edit_conns, m, y, half_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_speed, col2_x, y, half_w, scale_px(26, dpi), TRUE);
        y += scale_px(36, dpi);

        MoveWindow(lbl_priority, m, y, half_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_conflict, col2_x, y, half_w, scale_px(20, dpi), TRUE);
        y += scale_px(22, dpi);
        MoveWindow(combo_priority, m, y, half_w, scale_px(160, dpi), TRUE);
        MoveWindow(combo_conflict, col2_x, y, half_w, scale_px(160, dpi), TRUE);
        y += scale_px(36, dpi);

        MoveWindow(lbl_checksum, m, y, w, scale_px(20, dpi), TRUE);
        y += scale_px(22, dpi);
        MoveWindow(edit_checksum, m, y, w, scale_px(26, dpi), TRUE);
        y += scale_px(34, dpi);

        MoveWindow(chk_start, m, y, w, scale_px(22, dpi), TRUE);
        y += scale_px(30, dpi);

        const int grp_h = scale_px(178, dpi);
        MoveWindow(grp_adv, m, y, w, grp_h, TRUE);

        const int gx = m + scale_px(14, dpi);
        const int lbl_w = scale_px(132, dpi);
        const int edit_x = gx + lbl_w + scale_px(8, dpi);
        const int edit_w = (m + w - scale_px(14, dpi)) - edit_x;
        int gy = y + scale_px(24, dpi);

        MoveWindow(lbl_referer, gx, gy + scale_px(2, dpi), lbl_w, scale_px(20, dpi), TRUE);
        MoveWindow(edit_referer, edit_x, gy, edit_w, scale_px(24, dpi), TRUE);
        gy += scale_px(30, dpi);

        MoveWindow(lbl_ua, gx, gy + scale_px(2, dpi), lbl_w, scale_px(20, dpi), TRUE);
        MoveWindow(edit_ua, edit_x, gy, edit_w, scale_px(24, dpi), TRUE);
        gy += scale_px(30, dpi);

        MoveWindow(lbl_cookie, gx, gy + scale_px(2, dpi), lbl_w, scale_px(20, dpi), TRUE);
        MoveWindow(edit_cookie, edit_x, gy, edit_w, scale_px(24, dpi), TRUE);
        gy += scale_px(30, dpi);

        MoveWindow(lbl_mirrors, gx, gy + scale_px(2, dpi), lbl_w, scale_px(44, dpi), TRUE);
        MoveWindow(edit_mirrors, edit_x, gy, edit_w, scale_px(50, dpi), TRUE);

        const int btn_y = y + grp_h + scale_px(14, dpi);
        const int btn_h = scale_px(30, dpi);
        const int ok_w = scale_px(116, dpi);
        const int cancel_w = scale_px(100, dpi);
        MoveWindow(btn_cancel, cw - m - cancel_w, btn_y, cancel_w, btn_h, TRUE);
        MoveWindow(btn_ok, cw - m - cancel_w - scale_px(10, dpi) - ok_w, btn_y, ok_w, btn_h, TRUE);
    }

    void create_children() {
        rebuild_resources(query_dpi(hwnd));

        auto make_label = [&](StrKey key) -> HWND {
            return CreateWindowExW(
                0, L"STATIC", I18n::tr(key).data(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                0, 0, 100, 20, hwnd, nullptr, hinst, nullptr);
        };
        auto make_edit = [&](DWORD extra_style, std::wstring_view text) -> HWND {
            return CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", text.data(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | extra_style, 0, 0, 100, 24, hwnd, nullptr,
                hinst, nullptr);
        };

        lbl_urls = make_label(StrKey::AddUrlsLabel);
        const std::wstring prefill_norm = normalize_crlf(prefill_urls);
        edit_urls = make_edit(
            ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL, prefill_norm);

        lbl_dir = make_label(StrKey::AddDirLabel);
        const std::filesystem::path init_dir =
            settings.download_dir.empty() ? dlcore::default_download_dir() : settings.download_dir;
        edit_dir = make_edit(ES_AUTOHSCROLL, init_dir.wstring());
        btn_browse = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::AddBrowse).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBrowseDir)), hinst, nullptr);

        lbl_conns = make_label(StrKey::AddConnsLabel);
        const std::wstring conns_str =
            std::to_wstring(std::clamp(settings.max_connections, 1U, 32U));
        edit_conns = make_edit(ES_AUTOHSCROLL | ES_NUMBER, conns_str);

        lbl_speed = make_label(StrKey::AddSpeedLimitLabel);
        edit_speed = make_edit(ES_AUTOHSCROLL | ES_NUMBER, format_speed_kbs(settings.per_download_limit));

        lbl_priority = make_label(StrKey::AddPriorityLabel);
        combo_priority = CreateWindowExW(
            0, WC_COMBOBOXW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
            0, 0, 140, 140, hwnd, nullptr, hinst, nullptr);
        SendMessageW(
            combo_priority, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::PriorityLow).data()));
        SendMessageW(
            combo_priority, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::PriorityNormal).data()));
        SendMessageW(
            combo_priority, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::PriorityHigh).data()));
        SendMessageW(combo_priority, CB_SETCURSEL, 1, 0);

        lbl_conflict = make_label(StrKey::AddConflictLabel);
        combo_conflict = CreateWindowExW(
            0, WC_COMBOBOXW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
            0, 0, 140, 140, hwnd, nullptr, hinst, nullptr);
        SendMessageW(
            combo_conflict, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::ConflictRename).data()));
        SendMessageW(
            combo_conflict, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::ConflictOverwrite).data()));
        SendMessageW(
            combo_conflict, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::ConflictSkip).data()));
        SendMessageW(
            combo_conflict, CB_SETCURSEL, static_cast<WPARAM>(settings.conflict), 0);

        lbl_checksum = make_label(StrKey::AddChecksumLabel);
        edit_checksum = make_edit(ES_AUTOHSCROLL, L"");

        chk_start = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::AddStartNow).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 200, 22, hwnd, nullptr,
            hinst, nullptr);
        SendMessageW(chk_start, BM_SETCHECK, BST_CHECKED, 0);

        grp_adv = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::AddAdvancedHeader).data(),
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 300, 160, hwnd, nullptr, hinst, nullptr);

        lbl_referer = make_label(StrKey::AddRefererLabel);
        edit_referer = make_edit(ES_AUTOHSCROLL, L"");
        lbl_ua = make_label(StrKey::AddUserAgentLabel);
        edit_ua = make_edit(ES_AUTOHSCROLL, L"");
        lbl_cookie = make_label(StrKey::AddCookieLabel);
        edit_cookie = make_edit(ES_AUTOHSCROLL, L"");
        lbl_mirrors = make_label(StrKey::AddMirrorsLabel);
        edit_mirrors =
            make_edit(ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL, L"");

        btn_ok = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::AddOk).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 110, 30, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), hinst, nullptr);
        btn_cancel = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::AddCancel).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 30, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), hinst, nullptr);

        apply_fonts();
        rounded::style_children(hwnd, theme::kBgWindow);
        layout();
    }

    void show_validation_error(StrKey key, HWND focus_target, const std::wstring& extra = {}) const {
        std::wstring msg(I18n::tr(key));
        if (!extra.empty()) {
            msg += L"\n\n";
            msg += extra;
        }
        MessageBoxW(hwnd, msg.c_str(), I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONWARNING);
        if (focus_target) SetFocus(focus_target);
    }

    bool try_accept() {
        const auto urls = split_nonempty_lines(wide_to_utf8(get_window_text(edit_urls)));
        if (urls.empty()) {
            show_validation_error(StrKey::AddErrEmptyUrl, edit_urls);
            return false;
        }
        for (const auto& u : urls) {
            if (auto vr = dlcore::validate_source(u); !vr) {
                show_validation_error(
                    StrKey::AddErrInvalidUrl, edit_urls, utf8_to_wide(u + "\n" + vr.error()));
                return false;
            }
        }

        const std::wstring dir_w =
            utf8_to_wide(dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_dir))));
        if (dir_w.empty()) {
            show_validation_error(StrKey::AddErrInvalidDir, edit_dir);
            return false;
        }
        const std::filesystem::path chosen_dir(dir_w);

        const auto conns = parse_uint_range(wide_to_utf8(get_window_text(edit_conns)), 1, 32);
        if (!conns) {
            show_validation_error(StrKey::AddErrInvalidConns, edit_conns);
            return false;
        }

        const auto speed_bps = parse_speed_kbs(get_window_text(edit_speed));
        if (!speed_bps) {
            show_validation_error(StrKey::AddErrInvalidSpeed, edit_speed);
            return false;
        }

        std::optional<dlcore::Checksum> checksum;
        const std::string cs_str = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_checksum)));
        if (!cs_str.empty()) {
            checksum = dlcore::Checksum::guess(cs_str);
            if (!checksum) {
                show_validation_error(StrKey::AddErrInvalidChecksum, edit_checksum);
                return false;
            }
        }

        const auto mirrors = split_nonempty_lines(wide_to_utf8(get_window_text(edit_mirrors)));
        for (const auto& m : mirrors) {
            if (auto vr = dlcore::validate_source(m); !vr) {
                show_validation_error(
                    StrKey::AddErrInvalidMirror, edit_mirrors, utf8_to_wide(m + "\n" + vr.error()));
                return false;
            }
        }

        const int prio_sel = static_cast<int>(SendMessageW(combo_priority, CB_GETCURSEL, 0, 0));
        std::int32_t priority = 0;
        if (prio_sel == 0) priority = -1;
        else if (prio_sel == 2) priority = 1;

        const int conf_sel = static_cast<int>(SendMessageW(combo_conflict, CB_GETCURSEL, 0, 0));
        dlcore::ConflictPolicy conflict = settings.conflict;
        if (conf_sel >= 0 && conf_sel <= 2) {
            conflict = static_cast<dlcore::ConflictPolicy>(conf_sel);
        }

        const bool start_now = (SendMessageW(chk_start, BM_GETCHECK, 0, 0) == BST_CHECKED);
        const std::string referer = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_referer)));
        const std::string user_agent = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_ua)));
        const std::string cookie = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_cookie)));

        const std::filesystem::path default_base =
            settings.download_dir.empty() ? dlcore::default_download_dir() : settings.download_dir;
        const bool preserve_auto_folder =
            settings.category_folders && (chosen_dir == default_base);

        AddDownloadBatch batch;
        batch.items.reserve(urls.size());
        for (const auto& u : urls) {
            dlcore::NewDownload nd;
            nd.url = u;
            if (!preserve_auto_folder) {
                nd.dir = chosen_dir;
            }
            nd.connections = *conns;
            nd.speed_limit = *speed_bps;
            nd.priority = priority;
            nd.conflict = conflict;
            nd.checksum = checksum;
            nd.start = start_now;
            if (!referer.empty()) nd.referer = referer;
            if (!user_agent.empty()) nd.user_agent = user_agent;
            if (!cookie.empty()) nd.cookie = cookie;
            nd.mirrors = mirrors;
            batch.items.push_back(std::move(nd));
        }

        result = std::move(batch);
        done = true;
        return true;
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(
                hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefDlgProcW(hwnd, msg, wp, lp);
        }

        auto* self = reinterpret_cast<AddDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefDlgProcW(hwnd, msg, wp, lp);

        switch (msg) {
            case WM_CREATE:
                self->hwnd = hwnd;
                theme::enable_modern_window_chrome(hwnd);
                self->create_children();
                return 0;

            case WM_ERASEBKGND: {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(reinterpret_cast<HDC>(wp), &rc, self->br_window.get());
                return 1;
            }

            case WM_CTLCOLORDLG:
                return reinterpret_cast<LRESULT>(self->br_window.get());

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme::kBgWindow);
                SetTextColor(hdc, theme::kTextPrimary);
                return reinterpret_cast<LRESULT>(self->br_window.get());
            }

            case WM_CTLCOLOREDIT: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme::kBgSurface);
                SetTextColor(hdc, theme::kTextPrimary);
                return reinterpret_cast<LRESULT>(self->br_surface.get());
            }

            case WM_COMMAND: {
                const WORD cmd = LOWORD(wp);
                if (cmd == kIdBrowseDir) {
                    const std::filesystem::path init(get_window_text(self->edit_dir));
                    if (auto picked =
                            pick_folder_dialog(hwnd, I18n::tr(StrKey::AddDirLabel), init)) {
                        SetWindowTextW(self->edit_dir, picked->wstring().c_str());
                    }
                    return 0;
                }
                if (cmd == IDOK) {
                    (void)self->try_accept();
                    return 0;
                }
                if (cmd == IDCANCEL) {
                    self->done = true;
                    return 0;
                }
                break;
            }

            case WM_DPICHANGED: {
                self->rebuild_resources(HIWORD(wp));
                const auto* suggested = reinterpret_cast<const RECT*>(lp);
                SetWindowPos(
                    hwnd, nullptr, suggested->left, suggested->top,
                    suggested->right - suggested->left, suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
                self->apply_fonts();
                rounded::style_children(self->hwnd, theme::kBgWindow);
                self->layout();
                InvalidateRect(hwnd, nullptr, TRUE);
                return 0;
            }

            case WM_CLOSE:
                self->done = true;
                return 0;

            default:
                break;
        }
        return DefDlgProcW(hwnd, msg, wp, lp);
    }
};

void ensure_add_class(HINSTANCE hinst) noexcept {
    WNDCLASSEXW existing{};
    if (GetClassInfoExW(hinst, kAddDlgClass, &existing)) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.cbWndExtra = DLGWINDOWEXTRA;
    wc.lpfnWndProc = &AddDialogState::wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kAddDlgClass;
    RegisterClassExW(&wc);
}

}  // namespace

std::optional<AddDownloadBatch> show_add_download_dialog(
    HWND parent,
    HINSTANCE hinst,
    SvgIconRegistry& icons,
    const dlcore::Settings& current_settings,
    const std::wstring& prefill_urls) {
    ensure_add_class(hinst);
    AddDialogState state(hinst, icons, current_settings, prefill_urls);

    const UINT dpi = query_dpi(parent);
    constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    constexpr DWORD kExStyle = WS_EX_DLGMODALFRAME;
    const RECT wrc = compute_dlg_rect(
        scale_px(560, dpi), scale_px(622, dpi), kStyle, kExStyle, dpi);

    HWND dlg = CreateWindowExW(
        kExStyle, kAddDlgClass, I18n::tr(StrKey::AddTitle).data(), kStyle, CW_USEDEFAULT,
        CW_USEDEFAULT, wrc.right - wrc.left, wrc.bottom - wrc.top, parent, nullptr, hinst, &state);
    if (!dlg) return std::nullopt;

    center_window_on_parent(dlg, parent);
    if (parent && IsWindow(parent)) EnableWindow(parent, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);
    SetFocus(state.edit_urls);

    MSG msg{};
    while (!state.done && IsWindow(dlg)) {
        const BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm <= 0) {
            if (gm == 0) PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (parent && IsWindow(parent)) {
        EnableWindow(parent, TRUE);
        SetActiveWindow(parent);
    }
    if (IsWindow(dlg)) {
        DestroyWindow(dlg);
    }
    return std::move(state.result);
}

}  // namespace dl::ui
