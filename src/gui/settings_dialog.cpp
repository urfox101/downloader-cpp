#include "settings_dialog.hpp"

#include "dlcore/ipc.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/modules.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/util.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "rounded.hpp"
#include "theme.hpp"
#include "win32_raii.hpp"

#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dl::ui {

namespace {

constexpr wchar_t kSettingsDlgClass[] = L"DownloaderCppSettingsDialog";
constexpr wchar_t kSettingsPageClass[] = L"DownloaderCppSettingsTabPage";

constexpr int kIdTabCtrl = 3401;
constexpr int kIdBrowseDir = 3402;
constexpr int kIdScheduleChk = 3403;
constexpr int kIdRemoteChk = 3404;
constexpr int kIdRegisterBrowser = 3405;
constexpr int kIdUnregisterBrowser = 3406;
constexpr int kIdModulesApprove = 3407;
constexpr int kIdModulesRevoke = 3408;
constexpr int kIdModulesFolder = 3409;

struct RegKeyGuard final {
    HKEY key{nullptr};
    ~RegKeyGuard() noexcept {
        if (key) RegCloseKey(key);
    }
    RegKeyGuard() noexcept = default;
    RegKeyGuard(const RegKeyGuard&) = delete;
    RegKeyGuard& operator=(const RegKeyGuard&) = delete;
};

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

[[nodiscard]] std::filesystem::path current_exe_path() {
    std::vector<wchar_t> buf(512, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size() - 1) {
            return std::filesystem::path(std::wstring_view(buf.data(), n));
        }
        if (buf.size() >= 32768) return {};
        buf.resize(buf.size() * 2);
    }
}

void update_launch_at_login_registry(bool enabled) {
    RegKeyGuard guard;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr,
            0, KEY_SET_VALUE, nullptr, &guard.key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    constexpr wchar_t kValueName[] = L"DownloaderCpp";
    if (enabled) {
        const auto exe = current_exe_path();
        if (!exe.empty()) {
            const std::wstring cmd = L"\"" + exe.wstring() + L"\"";
            RegSetValueExW(
                guard.key, kValueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(guard.key, kValueName);
    }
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

struct SettingsDialogState {
    HINSTANCE hinst{nullptr};
    SvgIconRegistry& icons;
    dlcore::Manager& manager;
    std::filesystem::path state_dir;
    dlcore::Settings orig;

    HWND hwnd{nullptr};
    HWND tab{nullptr};
    std::array<HWND, 4> pages{};
    HWND btn_save{nullptr};
    HWND btn_cancel{nullptr};

    // Tab 0: General & Storage
    HWND lbl_lang{nullptr};
    HWND combo_lang{nullptr};
    HWND lbl_dir{nullptr};
    HWND edit_dir{nullptr};
    HWND btn_browse{nullptr};
    HWND chk_cat_folders{nullptr};
    HWND lbl_conflict{nullptr};
    HWND combo_conflict{nullptr};
    HWND lbl_concurrent{nullptr};
    HWND edit_concurrent{nullptr};
    HWND lbl_conns{nullptr};
    HWND edit_conns{nullptr};
    HWND lbl_retries{nullptr};
    HWND edit_retries{nullptr};
    HWND chk_auto_verify{nullptr};
    HWND chk_launch_login{nullptr};

    // Tab 1: Bandwidth, Proxy & Schedule
    HWND lbl_traffic{nullptr};
    HWND combo_traffic{nullptr};
    HWND lbl_low_preset{nullptr};
    HWND edit_low_preset{nullptr};
    HWND lbl_med_preset{nullptr};
    HWND edit_med_preset{nullptr};
    HWND lbl_high_preset{nullptr};
    HWND edit_high_preset{nullptr};
    HWND lbl_global_limit{nullptr};
    HWND edit_global_limit{nullptr};
    HWND lbl_per_dl_limit{nullptr};
    HWND edit_per_dl_limit{nullptr};
    HWND lbl_speed_hint{nullptr};
    HWND lbl_proxy{nullptr};
    HWND edit_proxy{nullptr};
    HWND chk_schedule{nullptr};
    HWND lbl_sched_start{nullptr};
    HWND edit_sched_start{nullptr};
    HWND lbl_sched_stop{nullptr};
    HWND edit_sched_stop{nullptr};

    // Tab 2: Automation & Browser
    HWND chk_watch_clip{nullptr};
    HWND chk_auto_clip{nullptr};
    HWND chk_remote{nullptr};
    HWND lbl_remote_bind{nullptr};
    HWND edit_remote_bind{nullptr};
    HWND lbl_remote_token{nullptr};
    HWND edit_remote_token{nullptr};
    HWND grp_browser{nullptr};
    std::array<HWND, 3> lbl_browser_status{};
    std::array<bool, 3> browser_registered{};
    HWND btn_register{nullptr};
    HWND btn_unregister{nullptr};

    // Tab 3: Modules (approve / revoke apply at once, like upstream; the switch on Save)
    HWND chk_modules{nullptr};
    HWND list_modules{nullptr};
    HWND btn_mod_approve{nullptr};
    HWND btn_mod_revoke{nullptr};
    HWND btn_mod_folder{nullptr};
    HWND lbl_mod_hint{nullptr};
    std::vector<dlcore::modules::ModuleInfo> module_rows;

    int active_tab{0};
    UINT dpi{96};
    UniqueFont font_ui;
    UniqueFont font_bold;
    UniqueBrush br_window;
    UniqueBrush br_surface;
    UniqueIcon icon_small;

    bool done{false};
    bool accepted{false};

    SettingsDialogState(
        HINSTANCE inst,
        SvgIconRegistry& reg,
        dlcore::Manager& mgr,
        std::filesystem::path dir)
        : hinst(inst),
          icons(reg),
          manager(mgr),
          state_dir(std::move(dir)),
          orig(mgr.settings()) {}

    void rebuild_resources(UINT new_dpi) {
        dpi = new_dpi;
        font_ui = create_ui_font(dpi, 9, FW_NORMAL);
        font_bold = create_ui_font(dpi, 9, FW_SEMIBOLD);
        if (!br_window) br_window.reset(CreateSolidBrush(theme::kBgWindow));
        if (!br_surface) br_surface.reset(CreateSolidBrush(theme::kBgSurface));
        icon_small = icons.render_icon(IconId::Settings, scale_px(16, dpi));
        if (hwnd && icon_small) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small.get()));
        }
    }

    void apply_fonts() const noexcept {
        auto set_f = [](HWND w, HFONT f) noexcept {
            if (w && f) SendMessageW(w, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
        };
        set_f(tab, font_ui.get());
        set_f(btn_save, font_bold.get());
        set_f(btn_cancel, font_ui.get());

        const std::array<HWND, 38> ui_ctrls{
            lbl_lang,         combo_lang,       lbl_dir,          edit_dir,
            btn_browse,       chk_cat_folders,  lbl_conflict,     combo_conflict,
            lbl_concurrent,   edit_concurrent,  lbl_conns,        edit_conns,
            lbl_retries,      edit_retries,     chk_auto_verify,  chk_launch_login,
            lbl_traffic,      combo_traffic,    lbl_low_preset,   edit_low_preset,
            lbl_med_preset,   edit_med_preset,  lbl_high_preset,  edit_high_preset,
            lbl_global_limit, edit_global_limit, lbl_per_dl_limit, edit_per_dl_limit,
            lbl_speed_hint,   lbl_proxy,        edit_proxy,       chk_schedule,
            lbl_sched_start,  edit_sched_start, lbl_sched_stop,   edit_sched_stop,
            chk_watch_clip,   chk_auto_clip,
        };
        for (HWND w : ui_ctrls) set_f(w, font_ui.get());

        const std::array<HWND, 11> tab2_ctrls{
            chk_remote,       lbl_remote_bind,  edit_remote_bind, lbl_remote_token,
            edit_remote_token, grp_browser,     lbl_browser_status[0],
            lbl_browser_status[1], lbl_browser_status[2], btn_register, btn_unregister,
        };
        for (HWND w : tab2_ctrls) set_f(w, font_ui.get());

        const std::array<HWND, 6> tab3_ctrls{
            chk_modules, list_modules, btn_mod_approve, btn_mod_revoke, btn_mod_folder, lbl_mod_hint,
        };
        for (HWND w : tab3_ctrls) set_f(w, font_ui.get());
    }

    [[nodiscard]] int browser_group_y() const noexcept {
        return scale_px(172, dpi);
    }

    [[nodiscard]] RECT browser_icon_rect(std::size_t idx) const noexcept {
        const int px = scale_px(18, dpi);
        const int x = scale_px(32, dpi);
        const int y = browser_group_y() + scale_px(28, dpi) +
                      static_cast<int>(idx) * scale_px(26, dpi);
        return RECT{x, y, x + px, y + px};
    }

    void layout() const noexcept {
        if (!hwnd) return;
        const int cw = scale_px(656, dpi);
        const int ch = scale_px(534, dpi);
        const int m = scale_px(14, dpi);
        const int btn_h = scale_px(30, dpi);
        const int tab_h = ch - m * 3 - btn_h;

        MoveWindow(tab, m, m, cw - m * 2, tab_h, TRUE);

        RECT page_rc{m, m, cw - m, m + tab_h};
        TabCtrl_AdjustRect(tab, FALSE, &page_rc);
        // Keep pages inside the rounded card the tab control paints under its strip.
        page_rc.left += scale_px(4, dpi);
        page_rc.top += scale_px(10, dpi);
        page_rc.right -= scale_px(4, dpi);
        page_rc.bottom -= scale_px(4, dpi);

        const int pw = std::max(100, static_cast<int>(page_rc.right - page_rc.left));
        const int ph = std::max(100, static_cast<int>(page_rc.bottom - page_rc.top));
        for (HWND p : pages) {
            if (p) {
                SetWindowPos(
                    p, HWND_TOP, page_rc.left, page_rc.top, pw, ph, SWP_NOACTIVATE);
            }
        }

        const int btn_y = ch - m - btn_h;
        const int save_w = scale_px(110, dpi);
        const int cancel_w = scale_px(96, dpi);
        MoveWindow(btn_cancel, cw - m - cancel_w, btn_y, cancel_w, btn_h, TRUE);
        MoveWindow(btn_save, cw - m - cancel_w - scale_px(10, dpi) - save_w, btn_y, save_w, btn_h, TRUE);

        // Layout Tab 0
        const int pm = scale_px(18, dpi);
        const int inner_w = pw - pm * 2;
        const int gap = scale_px(12, dpi);
        const int half_w = (inner_w - gap) / 2;
        const int col2_x = pm + half_w + gap;

        int y0 = scale_px(16, dpi);
        MoveWindow(lbl_lang, pm, y0, half_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_conflict, col2_x, y0, half_w, scale_px(20, dpi), TRUE);
        y0 += scale_px(22, dpi);
        MoveWindow(combo_lang, pm, y0, half_w, scale_px(140, dpi), TRUE);
        MoveWindow(combo_conflict, col2_x, y0, half_w, scale_px(140, dpi), TRUE);
        y0 += scale_px(38, dpi);

        MoveWindow(lbl_dir, pm, y0, inner_w, scale_px(20, dpi), TRUE);
        y0 += scale_px(22, dpi);
        const int browse_w = scale_px(100, dpi);
        const int dir_w = inner_w - browse_w - scale_px(8, dpi);
        MoveWindow(edit_dir, pm, y0, dir_w, scale_px(26, dpi), TRUE);
        MoveWindow(btn_browse, pm + dir_w + scale_px(8, dpi), y0, browse_w, scale_px(26, dpi), TRUE);
        y0 += scale_px(36, dpi);

        MoveWindow(chk_cat_folders, pm, y0, inner_w, scale_px(24, dpi), TRUE);
        y0 += scale_px(36, dpi);

        const int third_w = (inner_w - gap * 2) / 3;
        MoveWindow(lbl_concurrent, pm, y0, third_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_conns, pm + third_w + gap, y0, third_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_retries, pm + (third_w + gap) * 2, y0, third_w, scale_px(20, dpi), TRUE);
        y0 += scale_px(24, dpi);
        MoveWindow(edit_concurrent, pm, y0, third_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_conns, pm + third_w + gap, y0, third_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_retries, pm + (third_w + gap) * 2, y0, third_w, scale_px(26, dpi), TRUE);
        y0 += scale_px(40, dpi);

        MoveWindow(chk_auto_verify, pm, y0, inner_w, scale_px(24, dpi), TRUE);
        y0 += scale_px(30, dpi);
        MoveWindow(chk_launch_login, pm, y0, inner_w, scale_px(24, dpi), TRUE);

        // Layout Tab 1
        int y1 = scale_px(16, dpi);
        MoveWindow(lbl_traffic, pm, y1, inner_w, scale_px(20, dpi), TRUE);
        y1 += scale_px(22, dpi);
        MoveWindow(combo_traffic, pm, y1, half_w, scale_px(160, dpi), TRUE);
        y1 += scale_px(36, dpi);

        MoveWindow(lbl_low_preset, pm, y1, third_w, scale_px(34, dpi), TRUE);
        MoveWindow(lbl_med_preset, pm + third_w + gap, y1, third_w, scale_px(34, dpi), TRUE);
        MoveWindow(lbl_high_preset, pm + (third_w + gap) * 2, y1, third_w, scale_px(34, dpi), TRUE);
        y1 += scale_px(36, dpi);
        MoveWindow(edit_low_preset, pm, y1, third_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_med_preset, pm + third_w + gap, y1, third_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_high_preset, pm + (third_w + gap) * 2, y1, third_w, scale_px(26, dpi), TRUE);
        y1 += scale_px(36, dpi);

        MoveWindow(lbl_global_limit, pm, y1, half_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_per_dl_limit, col2_x, y1, half_w, scale_px(20, dpi), TRUE);
        y1 += scale_px(22, dpi);
        MoveWindow(edit_global_limit, pm, y1, half_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_per_dl_limit, col2_x, y1, half_w, scale_px(26, dpi), TRUE);
        y1 += scale_px(32, dpi);

        MoveWindow(lbl_speed_hint, pm, y1, inner_w, scale_px(22, dpi), TRUE);
        y1 += scale_px(28, dpi);

        MoveWindow(lbl_proxy, pm, y1, inner_w, scale_px(20, dpi), TRUE);
        y1 += scale_px(22, dpi);
        MoveWindow(edit_proxy, pm, y1, inner_w, scale_px(26, dpi), TRUE);
        y1 += scale_px(36, dpi);

        MoveWindow(chk_schedule, pm, y1, inner_w, scale_px(24, dpi), TRUE);
        y1 += scale_px(28, dpi);
        MoveWindow(lbl_sched_start, pm, y1, half_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_sched_stop, col2_x, y1, half_w, scale_px(20, dpi), TRUE);
        y1 += scale_px(22, dpi);
        MoveWindow(edit_sched_start, pm, y1, half_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_sched_stop, col2_x, y1, half_w, scale_px(26, dpi), TRUE);

        // Layout Tab 2
        int y2 = scale_px(16, dpi);
        MoveWindow(chk_watch_clip, pm, y2, inner_w, scale_px(24, dpi), TRUE);
        y2 += scale_px(28, dpi);
        MoveWindow(chk_auto_clip, pm, y2, inner_w, scale_px(24, dpi), TRUE);
        y2 += scale_px(30, dpi);

        MoveWindow(chk_remote, pm, y2, inner_w, scale_px(24, dpi), TRUE);
        y2 += scale_px(26, dpi);

        MoveWindow(lbl_remote_bind, pm, y2, half_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_remote_token, col2_x, y2, half_w, scale_px(20, dpi), TRUE);
        y2 += scale_px(22, dpi);
        MoveWindow(edit_remote_bind, pm, y2, half_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_remote_token, col2_x, y2, half_w, scale_px(26, dpi), TRUE);

        const int grp_y = browser_group_y();
        const int grp_h = scale_px(164, dpi);
        MoveWindow(grp_browser, pm, grp_y, inner_w, grp_h, TRUE);

        const int status_x = scale_px(56, dpi);
        const int status_w = inner_w - scale_px(52, dpi);
        for (std::size_t i = 0; i < lbl_browser_status.size(); ++i) {
            const int sy = grp_y + scale_px(27, dpi) + static_cast<int>(i) * scale_px(26, dpi);
            MoveWindow(lbl_browser_status[i], status_x, sy, status_w, scale_px(20, dpi), TRUE);
        }

        const int reg_y = grp_y + grp_h - scale_px(44, dpi);
        const int reg_w = scale_px(204, dpi);
        const int unreg_w = scale_px(130, dpi);
        MoveWindow(btn_register, pm + scale_px(14, dpi), reg_y, reg_w, scale_px(30, dpi), TRUE);
        MoveWindow(
            btn_unregister, pm + scale_px(22, dpi) + reg_w, reg_y, unreg_w, scale_px(30, dpi),
            TRUE);

        // Layout Tab 3
        int y3 = scale_px(16, dpi);
        MoveWindow(chk_modules, pm, y3, inner_w, scale_px(24, dpi), TRUE);
        y3 += scale_px(30, dpi);
        const int hint_h = scale_px(40, dpi);
        const int row_h = scale_px(30, dpi);
        const int list_h = std::max(scale_px(80, dpi), ph - y3 - hint_h - row_h - scale_px(36, dpi));
        MoveWindow(list_modules, pm, y3, inner_w, list_h, TRUE);
        y3 += list_h + scale_px(10, dpi);
        const int b1 = scale_px(110, dpi);
        const int b3 = scale_px(170, dpi);
        MoveWindow(btn_mod_approve, pm, y3, b1, row_h, TRUE);
        MoveWindow(btn_mod_revoke, pm + b1 + scale_px(8, dpi), y3, b1, row_h, TRUE);
        MoveWindow(btn_mod_folder, pm + inner_w - b3, y3, b3, row_h, TRUE);
        y3 += row_h + scale_px(10, dpi);
        MoveWindow(lbl_mod_hint, pm, y3, inner_w, hint_h, TRUE);
        if (list_modules) {
            const int w = inner_w - scale_px(24, dpi);
            ListView_SetColumnWidth(list_modules, 0, w * 26 / 100);
            ListView_SetColumnWidth(list_modules, 1, w * 12 / 100);
            ListView_SetColumnWidth(list_modules, 2, w * 30 / 100);
            ListView_SetColumnWidth(list_modules, 3, w * 32 / 100);
        }
    }

    void refresh_modules() {
        if (!list_modules) return;
        module_rows = manager.modules();
        ListView_DeleteAllItems(list_modules);
        for (std::size_t i = 0; i < module_rows.size(); ++i) {
            const auto& m = module_rows[i];
            std::wstring id = utf8_to_wide(m.id);
            std::wstring ver = utf8_to_wide(m.version);
            std::wstring status;
            if (m.builtin) status = I18n::tr(StrKey::ModulesBuiltin);
            else if (m.problem) status = std::wstring(I18n::tr(StrKey::ModulesProblem)) + utf8_to_wide(*m.problem);
            else status = I18n::tr(m.approved ? StrKey::ModulesApproved : StrKey::ModulesNotApproved);
            std::wstring sha = utf8_to_wide(m.sha256);
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(i);
            item.pszText = id.data();
            const int row = static_cast<int>(SendMessageW(list_modules, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item)));
            if (row < 0) continue;
            ListView_SetItemText(list_modules, row, 1, ver.data());
            ListView_SetItemText(list_modules, row, 2, status.data());
            ListView_SetItemText(list_modules, row, 3, sha.data());
        }
    }

    // External module of the selected row, or nullptr (built-ins cannot be approved).
    [[nodiscard]] const dlcore::modules::ModuleInfo* selected_module() const {
        if (!list_modules) return nullptr;
        const int sel = ListView_GetNextItem(list_modules, -1, LVNI_SELECTED);
        if (sel < 0 || static_cast<std::size_t>(sel) >= module_rows.size()) return nullptr;
        const auto& m = module_rows[static_cast<std::size_t>(sel)];
        return m.builtin ? nullptr : &m;
    }

    void show_module_error(const std::string& err) const {
        MessageBoxW(hwnd, utf8_to_wide(err).c_str(), I18n::tr(StrKey::ErrTitle).data(),
                    MB_OK | MB_ICONWARNING);
    }

    void approve_selected_module() {
        const auto* m = selected_module();
        if (!m) {
            show_module_error(wide_to_utf8(std::wstring(I18n::tr(StrKey::ModulesSelectFirst))));
            return;
        }
        const std::string id = m->id;
        // Show exactly what will run and pin the approval to the bytes the user saw.
        auto summary = dlcore::modules::inspect_manifest(manager.modules_dir(), id);
        if (!summary) {
            show_module_error(summary.error());
            return;
        }
        const auto& sm = summary.value();
        std::wstring cmdline;
        for (const auto& part : sm.command) cmdline += (cmdline.empty() ? L"" : L" ") + utf8_to_wide(part);
        const std::wstring msg = std::wstring(I18n::tr(StrKey::ModulesApproveConfirm)) +
                                 utf8_to_wide(sm.name) + L" " + utf8_to_wide(sm.version) + L"\n" +
                                 sm.program.wstring() + L"\n" + cmdline + L"\n\nSHA-256 " +
                                 utf8_to_wide(sm.sha256);
        if (MessageBoxW(hwnd, msg.c_str(), I18n::tr(StrKey::SettingsTabModules).data(),
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
            return;
        }
        if (auto r = manager.approve_module(id, std::string_view(sm.sha256)); !r) show_module_error(r.error());
        refresh_modules();
    }

    void revoke_selected_module() {
        const auto* m = selected_module();
        if (!m) {
            show_module_error(wide_to_utf8(std::wstring(I18n::tr(StrKey::ModulesSelectFirst))));
            return;
        }
        if (auto r = manager.revoke_module(m->id); !r) show_module_error(r.error());
        refresh_modules();
    }

    void open_modules_folder() const {
        const auto dir = manager.modules_dir();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        ShellExecuteW(hwnd, L"open", dir.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    void refresh_browser_status() {
        constexpr std::array<std::pair<dlcore::browser::BrowserKind, const wchar_t*>, 3> kBrowsers{{
            {dlcore::browser::BrowserKind::Chrome, L"Chrome"},
            {dlcore::browser::BrowserKind::Brave, L"Brave"},
            {dlcore::browser::BrowserKind::Edge, L"Edge"},
        }};
        for (std::size_t i = 0; i < kBrowsers.size(); ++i) {
            const auto st = dlcore::browser::check_registration(state_dir, kBrowsers[i].first);
            browser_registered[i] = st.registered;
            std::wstring text = kBrowsers[i].second;
            text += L": ";
            if (st.registered) {
                text += I18n::tr(StrKey::SettingsBrowserRegistered);
                if (!st.host_path.empty()) {
                    text += L" (" + utf8_to_wide(st.host_path) + L")";
                }
            } else {
                text += I18n::tr(StrKey::SettingsBrowserNotRegistered);
            }
            if (lbl_browser_status[i]) {
                SetWindowTextW(lbl_browser_status[i], text.c_str());
            }
        }
        if (pages[2]) InvalidateRect(pages[2], nullptr, TRUE);
    }

    void update_dynamic_enable_states() const noexcept {
        const bool sched_on = (SendMessageW(chk_schedule, BM_GETCHECK, 0, 0) == BST_CHECKED);
        EnableWindow(edit_sched_start, sched_on ? TRUE : FALSE);
        EnableWindow(edit_sched_stop, sched_on ? TRUE : FALSE);

        const bool remote_on = (SendMessageW(chk_remote, BM_GETCHECK, 0, 0) == BST_CHECKED);
        EnableWindow(edit_remote_bind, remote_on ? TRUE : FALSE);
        EnableWindow(edit_remote_token, remote_on ? TRUE : FALSE);
    }

    void switch_tab(int idx) noexcept {
        if (idx < 0 || idx >= static_cast<int>(pages.size())) return;
        active_tab = idx;
        for (int i = 0; i < static_cast<int>(pages.size()); ++i) {
            HWND page = pages[static_cast<std::size_t>(i)];
            if (i != idx && page) {
                ShowWindow(page, SW_HIDE);
            }
        }
        HWND active_page = pages[static_cast<std::size_t>(idx)];
        if (active_page) {
            ShowWindow(active_page, SW_SHOW);
            RedrawWindow(
                active_page, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            UpdateWindow(active_page);
        }
        if (TabCtrl_GetCurSel(tab) != idx) {
            TabCtrl_SetCurSel(tab, idx);
        }
    }

    void create_children() {
        rebuild_resources(query_dpi(hwnd));

        tab = CreateWindowExW(
            0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | TCS_TABS, 0, 0, 500, 400,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTabCtrl)), hinst, nullptr);

        const std::array<StrKey, 4> tab_titles{
            StrKey::SettingsTabGeneral,
            StrKey::SettingsTabBandwidth,
            StrKey::SettingsTabAutomation,
            StrKey::SettingsTabModules,
        };
        for (int i = 0; i < static_cast<int>(tab_titles.size()); ++i) {
            TCITEMW item{};
            item.mask = TCIF_TEXT;
            item.pszText = const_cast<LPWSTR>(I18n::tr(tab_titles[static_cast<std::size_t>(i)]).data());
            TabCtrl_InsertItem(tab, i, &item);

            pages[static_cast<std::size_t>(i)] = CreateWindowExW(
                WS_EX_CONTROLPARENT, kSettingsPageClass, L"",
                WS_CHILD | (i == 0 ? WS_VISIBLE : 0), 0, 0, 400, 300, hwnd,
                nullptr, hinst, this);
        }

        auto make_lbl = [&](HWND parent_page, StrKey key) -> HWND {
            return CreateWindowExW(
                0, L"STATIC", I18n::tr(key).data(),
                WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0, 100, 20,
                parent_page, nullptr, hinst, nullptr);
        };
        auto make_edit = [&](HWND parent_page, DWORD extra_style, std::wstring_view text) -> HWND {
            return CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", text.data(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | extra_style, 0, 0, 100, 24,
                parent_page, nullptr, hinst, nullptr);
        };
        auto make_chk = [&](HWND parent_page, StrKey key, bool checked, int id = 0) -> HWND {
            HWND c = CreateWindowExW(
                0, L"BUTTON", I18n::tr(key).data(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 200, 22, parent_page,
                id ? reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)) : nullptr, hinst, nullptr);
            SendMessageW(c, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
            return c;
        };

        // Tab 0
        HWND p0 = pages[0];
        lbl_lang = make_lbl(p0, StrKey::SettingsLangLabel);
        combo_lang = CreateWindowExW(
            0, WC_COMBOBOXW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
            0, 0, 140, 140, p0, nullptr, hinst, nullptr);
        SendMessageW(
            combo_lang, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::LangZhTw).data()));
        SendMessageW(
            combo_lang, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::LangEn).data()));
        SendMessageW(
            combo_lang, CB_SETCURSEL, (I18n::from_code(orig.language) == Lang::En) ? 1 : 0, 0);

        lbl_conflict = make_lbl(p0, StrKey::SettingsConflictLabel);
        combo_conflict = CreateWindowExW(
            0, WC_COMBOBOXW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
            0, 0, 140, 140, p0, nullptr, hinst, nullptr);
        SendMessageW(
            combo_conflict, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::ConflictRename).data()));
        SendMessageW(
            combo_conflict, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::ConflictOverwrite).data()));
        SendMessageW(
            combo_conflict, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::ConflictSkip).data()));
        SendMessageW(combo_conflict, CB_SETCURSEL, static_cast<WPARAM>(orig.conflict), 0);

        lbl_dir = make_lbl(p0, StrKey::SettingsDownloadDirLabel);
        const std::filesystem::path init_dir =
            orig.download_dir.empty() ? dlcore::default_download_dir() : orig.download_dir;
        edit_dir = make_edit(p0, 0, init_dir.wstring());
        btn_browse = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::Browse).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, p0,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBrowseDir)), hinst, nullptr);

        chk_cat_folders = make_chk(p0, StrKey::SettingsCategoryFolders, orig.category_folders);
        lbl_concurrent = make_lbl(p0, StrKey::SettingsMaxConcurrentLabel);
        edit_concurrent = make_edit(
            p0, ES_NUMBER, std::to_wstring(std::clamp(orig.max_concurrent, 1U, 16U)));
        lbl_conns = make_lbl(p0, StrKey::SettingsMaxConnsLabel);
        edit_conns =
            make_edit(p0, ES_NUMBER, std::to_wstring(std::clamp(orig.max_connections, 1U, 32U)));
        lbl_retries = make_lbl(p0, StrKey::SettingsRetriesLabel);
        edit_retries = make_edit(p0, ES_NUMBER, std::to_wstring(orig.retries));
        chk_auto_verify = make_chk(p0, StrKey::SettingsAutoVerify, orig.auto_verify);
        chk_launch_login = make_chk(p0, StrKey::SettingsLaunchAtLogin, orig.launch_at_login);

        // Tab 1
        HWND p1 = pages[1];
        lbl_traffic = make_lbl(p1, StrKey::SettingsTrafficModeLabel);
        combo_traffic = CreateWindowExW(
            0, WC_COMBOBOXW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
            0, 0, 160, 160, p1, nullptr, hinst, nullptr);
        SendMessageW(
            combo_traffic, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::TrafficCustom).data()));
        SendMessageW(
            combo_traffic, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::TrafficLow).data()));
        SendMessageW(
            combo_traffic, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::TrafficMedium).data()));
        SendMessageW(
            combo_traffic, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::TrafficHigh).data()));
        SendMessageW(combo_traffic, CB_SETCURSEL, static_cast<WPARAM>(orig.traffic_mode), 0);

        lbl_low_preset = make_lbl(p1, StrKey::SettingsLowPresetLabel);
        edit_low_preset = make_edit(p1, ES_NUMBER, format_speed_kbs(orig.traffic_presets[0]));
        lbl_med_preset = make_lbl(p1, StrKey::SettingsMedPresetLabel);
        edit_med_preset = make_edit(p1, ES_NUMBER, format_speed_kbs(orig.traffic_presets[1]));
        lbl_high_preset = make_lbl(p1, StrKey::SettingsHighPresetLabel);
        edit_high_preset = make_edit(p1, ES_NUMBER, format_speed_kbs(orig.traffic_presets[2]));

        lbl_global_limit = make_lbl(p1, StrKey::SettingsGlobalLimitLabel);
        edit_global_limit = make_edit(p1, ES_NUMBER, format_speed_kbs(orig.global_limit));
        lbl_per_dl_limit = make_lbl(p1, StrKey::SettingsPerDlLimitLabel);
        edit_per_dl_limit = make_edit(p1, ES_NUMBER, format_speed_kbs(orig.per_download_limit));

        lbl_speed_hint = make_lbl(p1, StrKey::SettingsSpeedHintKbs);
        lbl_proxy = make_lbl(p1, StrKey::SettingsProxyLabel);
        edit_proxy = make_edit(p1, 0, utf8_to_wide(orig.proxy));

        chk_schedule =
            make_chk(p1, StrKey::SettingsScheduleEnabled, orig.schedule.enabled, kIdScheduleChk);
        lbl_sched_start = make_lbl(p1, StrKey::SettingsScheduleStart);
        edit_sched_start = make_edit(p1, 0, utf8_to_wide(orig.schedule.start));
        lbl_sched_stop = make_lbl(p1, StrKey::SettingsScheduleStop);
        edit_sched_stop = make_edit(p1, 0, utf8_to_wide(orig.schedule.stop));

        // Tab 2
        HWND p2 = pages[2];
        chk_watch_clip = make_chk(p2, StrKey::SettingsWatchClipboard, orig.watch_clipboard);
        chk_auto_clip =
            make_chk(p2, StrKey::SettingsAutoDownloadClipboard, orig.clipboard_auto_download);
        chk_remote = make_chk(p2, StrKey::SettingsRemoteEnabled, orig.remote.enabled, kIdRemoteChk);
        lbl_remote_bind = make_lbl(p2, StrKey::SettingsRemoteBind);
        edit_remote_bind = make_edit(p2, 0, utf8_to_wide(orig.remote.bind));
        lbl_remote_token = make_lbl(p2, StrKey::SettingsRemoteToken);
        edit_remote_token = make_edit(p2, 0, utf8_to_wide(orig.remote.token));

        grp_browser = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::SettingsBrowserSection).data(),
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 300, 150, p2, nullptr, hinst, nullptr);
        for (std::size_t i = 0; i < lbl_browser_status.size(); ++i) {
            lbl_browser_status[i] = CreateWindowExW(
                0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS,
                0, 0, 300, 20, p2, nullptr, hinst, nullptr);
        }
        btn_register = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::SettingsRegisterBtn).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 190, 30, p2,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRegisterBrowser)), hinst, nullptr);
        btn_unregister = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::SettingsUnregisterBtn).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 120, 30, p2,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdUnregisterBrowser)), hinst, nullptr);

        btn_save = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::SettingsSave).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 110, 30, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), hinst, nullptr);
        // Tab 3
        HWND p3 = pages[3];
        chk_modules = make_chk(p3, StrKey::ModulesEnable, orig.modules.enabled);
        list_modules = CreateWindowExW(
            WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            0, 0, 300, 200, p3, nullptr, hinst, nullptr);
        ListView_SetExtendedListViewStyle(list_modules, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        const std::array<StrKey, 4> mod_cols{
            StrKey::ModulesColId, StrKey::ModulesColVersion, StrKey::ModulesColStatus, StrKey::ModulesColSha};
        for (int c = 0; c < static_cast<int>(mod_cols.size()); ++c) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.cx = 100;
            col.pszText = const_cast<LPWSTR>(I18n::tr(mod_cols[static_cast<std::size_t>(c)]).data());
            SendMessageW(list_modules, LVM_INSERTCOLUMNW, static_cast<WPARAM>(c), reinterpret_cast<LPARAM>(&col));
        }
        auto make_btn = [&](HWND parent_page, StrKey key, int id) -> HWND {
            return CreateWindowExW(
                0, L"BUTTON", I18n::tr(key).data(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                0, 0, 100, 30, parent_page, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
        };
        btn_mod_approve = make_btn(p3, StrKey::ModulesApprove, kIdModulesApprove);
        btn_mod_revoke = make_btn(p3, StrKey::ModulesRevoke, kIdModulesRevoke);
        btn_mod_folder = make_btn(p3, StrKey::ModulesOpenFolder, kIdModulesFolder);
        lbl_mod_hint = make_lbl(p3, StrKey::ModulesHint);

        btn_cancel = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::SettingsCancel).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 30, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), hinst, nullptr);

        apply_fonts();
        rounded::style_children(hwnd, theme::kBgWindow);
        for (HWND p : pages) rounded::style_children(p, theme::kBgSurface);
        layout();
        refresh_browser_status();
        refresh_modules();
        update_dynamic_enable_states();
        switch_tab(0);
    }

    void show_error_on_tab(
        int tab_idx, StrKey key, HWND focus_ctrl, const std::wstring& extra = {}) {
        switch_tab(tab_idx);
        std::wstring msg(I18n::tr(key));
        if (!extra.empty()) {
            msg += L"\n\n";
            msg += extra;
        }
        MessageBoxW(
            hwnd, msg.c_str(), I18n::tr(StrKey::SettingsValidationTitle).data(),
            MB_OK | MB_ICONWARNING);
        if (focus_ctrl) SetFocus(focus_ctrl);
    }

    bool try_save() {
        dlcore::Settings next = orig;

        const int lang_sel = static_cast<int>(SendMessageW(combo_lang, CB_GETCURSEL, 0, 0));
        next.language = (lang_sel == 1) ? "en" : "zh-TW";

        const int conf_sel = static_cast<int>(SendMessageW(combo_conflict, CB_GETCURSEL, 0, 0));
        if (conf_sel >= 0 && conf_sel <= 2) {
            next.conflict = static_cast<dlcore::ConflictPolicy>(conf_sel);
        }

        const std::wstring dir_w =
            utf8_to_wide(dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_dir))));
        if (dir_w.empty()) {
            show_error_on_tab(0, StrKey::SettingsErrInvalidDir, edit_dir);
            return false;
        }
        next.download_dir = std::filesystem::path(dir_w);
        next.category_folders = (SendMessageW(chk_cat_folders, BM_GETCHECK, 0, 0) == BST_CHECKED);

        const auto max_conc =
            parse_uint_range(wide_to_utf8(get_window_text(edit_concurrent)), 1, 16);
        if (!max_conc) {
            show_error_on_tab(0, StrKey::SettingsErrInvalidConcurrent, edit_concurrent);
            return false;
        }
        next.max_concurrent = *max_conc;

        const auto max_conn = parse_uint_range(wide_to_utf8(get_window_text(edit_conns)), 1, 32);
        if (!max_conn) {
            show_error_on_tab(0, StrKey::AddErrInvalidConns, edit_conns);
            return false;
        }
        next.max_connections = *max_conn;

        const auto retries = parse_uint_range(wide_to_utf8(get_window_text(edit_retries)), 0, 10000);
        if (!retries) {
            show_error_on_tab(0, StrKey::SettingsErrInvalidRetries, edit_retries);
            return false;
        }
        next.retries = *retries;

        next.auto_verify = (SendMessageW(chk_auto_verify, BM_GETCHECK, 0, 0) == BST_CHECKED);
        next.launch_at_login = (SendMessageW(chk_launch_login, BM_GETCHECK, 0, 0) == BST_CHECKED);

        // Tab 1
        const int tm_sel = static_cast<int>(SendMessageW(combo_traffic, CB_GETCURSEL, 0, 0));
        if (tm_sel >= 0 && tm_sel <= 3) {
            next.traffic_mode = static_cast<dlcore::TrafficMode>(tm_sel);
        }

        const auto low_p = parse_speed_kbs(get_window_text(edit_low_preset));
        if (!low_p) {
            show_error_on_tab(1, StrKey::AddErrInvalidSpeed, edit_low_preset);
            return false;
        }
        const auto med_p = parse_speed_kbs(get_window_text(edit_med_preset));
        if (!med_p) {
            show_error_on_tab(1, StrKey::AddErrInvalidSpeed, edit_med_preset);
            return false;
        }
        const auto high_p = parse_speed_kbs(get_window_text(edit_high_preset));
        if (!high_p) {
            show_error_on_tab(1, StrKey::AddErrInvalidSpeed, edit_high_preset);
            return false;
        }
        next.traffic_presets = {*low_p, *med_p, *high_p};

        const auto global_lim = parse_speed_kbs(get_window_text(edit_global_limit));
        if (!global_lim) {
            show_error_on_tab(1, StrKey::AddErrInvalidSpeed, edit_global_limit);
            return false;
        }
        next.global_limit = *global_lim;

        const auto per_dl_lim = parse_speed_kbs(get_window_text(edit_per_dl_limit));
        if (!per_dl_lim) {
            show_error_on_tab(1, StrKey::AddErrInvalidSpeed, edit_per_dl_limit);
            return false;
        }
        next.per_download_limit = *per_dl_lim;

        next.proxy = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_proxy)));

        next.schedule.enabled = (SendMessageW(chk_schedule, BM_GETCHECK, 0, 0) == BST_CHECKED);
        next.schedule.start = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_sched_start)));
        next.schedule.stop = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_sched_stop)));
        if (next.schedule.enabled && !next.schedule.valid()) {
            show_error_on_tab(1, StrKey::SettingsErrInvalidSchedule, edit_sched_start);
            return false;
        }

        // Tab 2
        next.watch_clipboard = (SendMessageW(chk_watch_clip, BM_GETCHECK, 0, 0) == BST_CHECKED);
        next.clipboard_auto_download =
            (SendMessageW(chk_auto_clip, BM_GETCHECK, 0, 0) == BST_CHECKED);
        next.remote.enabled = (SendMessageW(chk_remote, BM_GETCHECK, 0, 0) == BST_CHECKED);
        next.remote.bind = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_remote_bind)));
        next.remote.token = dlcore::trim_ascii(wide_to_utf8(get_window_text(edit_remote_token)));

        // Tab 3: only the switch; approvals are applied by Approve / Revoke directly.
        next.modules.enabled = (SendMessageW(chk_modules, BM_GETCHECK, 0, 0) == BST_CHECKED);

        if (next.remote.enabled) {
            if (next.remote.bind.empty() || next.remote.bind.find(':') == std::string::npos) {
                show_error_on_tab(2, StrKey::SettingsErrInvalidRemoteBind, edit_remote_bind);
                return false;
            }
            bool token_ok = (next.remote.token.size() >= 16 && next.remote.token.size() <= 512);
            if (token_ok) {
                for (unsigned char c : next.remote.token) {
                    if (c < 0x21 || c > 0x7E) {
                        token_ok = false;
                        break;
                    }
                }
            }
            if (!token_ok) {
                show_error_on_tab(2, StrKey::SettingsErrInvalidRemoteToken, edit_remote_token);
                return false;
            }
        }

        if (const auto err = next.validate()) {
            MessageBoxW(
                hwnd, utf8_to_wide(*err).c_str(), I18n::tr(StrKey::SettingsValidationTitle).data(),
                MB_OK | MB_ICONWARNING);
            return false;
        }

        const bool login_changed = (next.launch_at_login != orig.launch_at_login);
        const bool login_val = next.launch_at_login;
        const std::string saved_lang = next.language;

        if (const auto err = manager.set_settings(std::move(next))) {
            MessageBoxW(
                hwnd, utf8_to_wide(*err).c_str(), I18n::tr(StrKey::SettingsValidationTitle).data(),
                MB_OK | MB_ICONWARNING);
            return false;
        }

        if (login_changed) {
            update_launch_at_login_registry(login_val);
        }
        I18n::set_language(I18n::from_code(saved_lang));

        accepted = true;
        done = true;
        return true;
    }

    static LRESULT CALLBACK page_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(
                hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefWindowProcW(hwnd, msg, wp, lp);
        }

        auto* self = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

        switch (msg) {
            case WM_ERASEBKGND: {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(reinterpret_cast<HDC>(wp), &rc, self->br_surface.get());
                return 1;
            }

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC dc = BeginPaint(hwnd, &ps);
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(dc, &rc, self->br_surface.get());
                if (hwnd == self->pages[2]) {
                    for (std::size_t i = 0; i < self->browser_registered.size(); ++i) {
                        const RECT irc = self->browser_icon_rect(i);
                        if (self->browser_registered[i]) {
                            self->icons.draw(dc, IconId::ShieldCheck, irc, theme::kSuccess);
                        } else {
                            self->icons.draw(dc, IconId::StatusQueued, irc, theme::kTextSecondary);
                        }
                    }
                }
                EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                HWND ctrl = reinterpret_cast<HWND>(lp);
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme::kBgSurface);
                if (ctrl == self->lbl_speed_hint) {
                    SetTextColor(hdc, theme::kTextSecondary);
                } else {
                    SetTextColor(hdc, theme::kTextPrimary);
                }
                return reinterpret_cast<LRESULT>(self->br_surface.get());
            }

            case WM_CTLCOLOREDIT: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme::kBgSurface);
                SetTextColor(hdc, theme::kTextPrimary);
                return reinterpret_cast<LRESULT>(self->br_surface.get());
            }

            case WM_COMMAND:
                return SendMessageW(self->hwnd, WM_COMMAND, wp, lp);

            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(
                hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefDlgProcW(hwnd, msg, wp, lp);
        }

        auto* self = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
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

            case WM_NOTIFY: {
                const auto* hdr = reinterpret_cast<const NMHDR*>(lp);
                if (hdr && hdr->idFrom == kIdTabCtrl && hdr->code == TCN_SELCHANGE) {
                    const int sel = TabCtrl_GetCurSel(self->tab);
                    self->switch_tab(sel);
                    return 0;
                }
                break;
            }

            case WM_COMMAND: {
                const WORD cmd = LOWORD(wp);
                if (cmd == kIdBrowseDir) {
                    const std::filesystem::path init(get_window_text(self->edit_dir));
                    if (auto picked = pick_folder_dialog(
                            hwnd, I18n::tr(StrKey::SettingsDownloadDirLabel), init)) {
                        SetWindowTextW(self->edit_dir, picked->wstring().c_str());
                    }
                    return 0;
                }
                if (cmd == kIdScheduleChk || cmd == kIdRemoteChk) {
                    self->update_dynamic_enable_states();
                    return 0;
                }
                if (cmd == kIdRegisterBrowser) {
                    const auto host_path = current_exe_path().parent_path() / "downloader-host.exe";
                    const auto res = dlcore::browser::register_native_host(self->state_dir, host_path);
                    self->refresh_browser_status();
                    if (res) {
                        MessageBoxW(
                            hwnd, I18n::tr(StrKey::SettingsRegisterSuccess).data(),
                            I18n::tr(StrKey::InfoTitle).data(), MB_OK | MB_ICONINFORMATION);
                    } else {
                        const std::wstring msg_txt =
                            std::wstring(I18n::tr(StrKey::SettingsRegisterFail)) +
                            utf8_to_wide(res.error());
                        MessageBoxW(
                            hwnd, msg_txt.c_str(), I18n::tr(StrKey::ErrTitle).data(),
                            MB_OK | MB_ICONERROR);
                    }
                    return 0;
                }
                if (cmd == kIdUnregisterBrowser) {
                    const auto res = dlcore::browser::unregister_native_host(self->state_dir);
                    self->refresh_browser_status();
                    if (res) {
                        MessageBoxW(
                            hwnd, I18n::tr(StrKey::SettingsUnregisterSuccess).data(),
                            I18n::tr(StrKey::InfoTitle).data(), MB_OK | MB_ICONINFORMATION);
                    } else {
                        const std::wstring msg_txt =
                            std::wstring(I18n::tr(StrKey::SettingsUnregisterFail)) +
                            utf8_to_wide(res.error());
                        MessageBoxW(
                            hwnd, msg_txt.c_str(), I18n::tr(StrKey::ErrTitle).data(),
                            MB_OK | MB_ICONERROR);
                    }
                    return 0;
                }
                if (cmd == kIdModulesApprove) {
                    self->approve_selected_module();
                    return 0;
                }
                if (cmd == kIdModulesRevoke) {
                    self->revoke_selected_module();
                    return 0;
                }
                if (cmd == kIdModulesFolder) {
                    self->open_modules_folder();
                    return 0;
                }
                if (cmd == IDOK) {
                    (void)self->try_save();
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
                for (HWND p : self->pages) rounded::style_children(p, theme::kBgSurface);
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

void ensure_settings_classes(HINSTANCE hinst) noexcept {
    WNDCLASSEXW existing{};
    if (!GetClassInfoExW(hinst, kSettingsPageClass, &existing)) {
        WNDCLASSEXW pwc{};
        pwc.cbSize = sizeof(pwc);
        pwc.lpfnWndProc = &SettingsDialogState::page_proc;
        pwc.hInstance = hinst;
        pwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        pwc.hbrBackground = nullptr;
        pwc.lpszClassName = kSettingsPageClass;
        RegisterClassExW(&pwc);
    }
    if (!GetClassInfoExW(hinst, kSettingsDlgClass, &existing)) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.cbWndExtra = DLGWINDOWEXTRA;
        wc.lpfnWndProc = &SettingsDialogState::wnd_proc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kSettingsDlgClass;
        RegisterClassExW(&wc);
    }
}

}  // namespace

bool show_settings_dialog(
    HWND parent,
    HINSTANCE hinst,
    SvgIconRegistry& icons,
    dlcore::Manager& manager,
    const std::filesystem::path& state_dir) {
    ensure_settings_classes(hinst);
    SettingsDialogState state(hinst, icons, manager, state_dir);

    const UINT dpi = query_dpi(parent);
    constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    constexpr DWORD kExStyle = WS_EX_DLGMODALFRAME;
    const RECT wrc = compute_dlg_rect(
        scale_px(656, dpi), scale_px(534, dpi), kStyle, kExStyle, dpi);

    HWND dlg = CreateWindowExW(
        kExStyle, kSettingsDlgClass, I18n::tr(StrKey::SettingsTitle).data(), kStyle, CW_USEDEFAULT,
        CW_USEDEFAULT, wrc.right - wrc.left, wrc.bottom - wrc.top, parent, nullptr, hinst, &state);
    if (!dlg) return false;

    center_window_on_parent(dlg, parent);
    if (parent && IsWindow(parent)) EnableWindow(parent, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);
    SetFocus(state.tab);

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
    return state.accepted;
}

}  // namespace dl::ui
