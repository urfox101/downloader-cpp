#include "task_dialog.hpp"

#include "dlcore/checksum.hpp"
#include "dlcore/util.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "rounded.hpp"
#include "theme.hpp"
#include "win32_raii.hpp"

#include <commctrl.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdint>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace dl::ui {

namespace {

constexpr wchar_t kTaskDlgClass[] = L"DownloaderCppTaskPropsDialog";

constexpr int kIdCopyUrl = 3501;
constexpr int kIdRevealFile = 3502;
constexpr int kIdCopyLog = 3503;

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

[[nodiscard]] std::wstring_view status_text(dlcore::Status st) noexcept {
    switch (st) {
        case dlcore::Status::Queued: return I18n::tr(StrKey::StatusQueued);
        case dlcore::Status::Downloading: return I18n::tr(StrKey::StatusDownloading);
        case dlcore::Status::Paused: return I18n::tr(StrKey::StatusPaused);
        case dlcore::Status::Verifying: return I18n::tr(StrKey::StatusVerifying);
        case dlcore::Status::Completed: return I18n::tr(StrKey::StatusCompleted);
        case dlcore::Status::Error: return I18n::tr(StrKey::StatusError);
    }
    return L"—";
}

[[nodiscard]] std::wstring_view category_text(dlcore::Category cat) noexcept {
    switch (cat) {
        case dlcore::Category::Video: return I18n::tr(StrKey::CatVideo);
        case dlcore::Category::Audio: return I18n::tr(StrKey::CatMusic);
        case dlcore::Category::Archive: return I18n::tr(StrKey::CatArchives);
        case dlcore::Category::Document: return I18n::tr(StrKey::CatDocuments);
        case dlcore::Category::Program: return I18n::tr(StrKey::CatPrograms);
        case dlcore::Category::Image: return I18n::tr(StrKey::CatImages);
        case dlcore::Category::Other: return I18n::tr(StrKey::CatOther);
    }
    return I18n::tr(StrKey::CatOther);
}

[[nodiscard]] std::wstring_view verify_text(
    const std::optional<dlcore::Verification>& v) noexcept {
    if (!v) return L"—";
    switch (v->state) {
        case dlcore::VerifyState::Verifying: return I18n::tr(StrKey::VerifyRunning);
        case dlcore::VerifyState::Verified: return I18n::tr(StrKey::VerifyVerified);
        case dlcore::VerifyState::Failed: return I18n::tr(StrKey::VerifyFailed);
        case dlcore::VerifyState::NoChecksum: return I18n::tr(StrKey::VerifyNone);
        case dlcore::VerifyState::Unverified: return I18n::tr(StrKey::VerifyUnverified);
    }
    return L"—";
}

[[nodiscard]] std::wstring format_progress_text(const dlcore::Snapshot& s) {
    std::wostringstream oss;
    oss << utf8_to_wide(dlcore::human_size(s.downloaded));
    if (s.total && *s.total > 0) {
        const double pct = std::clamp(
            (static_cast<double>(s.downloaded) / static_cast<double>(*s.total)) * 100.0, 0.0,
            100.0);
        oss << L" / " << utf8_to_wide(dlcore::human_size(*s.total)) << L" (" << std::fixed
            << std::setprecision(1) << pct << L"%)";
    }
    return oss.str();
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

struct TaskDialogState {
    HINSTANCE hinst{nullptr};
    SvgIconRegistry& icons;
    dlcore::Manager& manager;
    std::uint64_t task_id{0};
    dlcore::Snapshot snap;
    int initial_prio_band{1};

    HWND hwnd{nullptr};
    HWND lbl_name{nullptr};
    HWND edit_name{nullptr};
    HWND lbl_url{nullptr};
    HWND edit_url{nullptr};
    HWND btn_copy_url{nullptr};
    HWND lbl_path{nullptr};
    HWND edit_path{nullptr};
    HWND btn_reveal{nullptr};

    HWND lbl_status{nullptr};
    HWND val_status{nullptr};
    HWND lbl_cat{nullptr};
    HWND val_cat{nullptr};
    HWND lbl_resumable{nullptr};
    HWND val_resumable{nullptr};
    HWND lbl_progress{nullptr};
    HWND val_progress{nullptr};

    HWND lbl_integrity{nullptr};
    HWND val_integrity{nullptr};
    HWND lbl_algo{nullptr};
    HWND val_algo{nullptr};
    HWND lbl_source{nullptr};
    HWND val_source{nullptr};
    HWND lbl_note{nullptr};
    HWND val_note{nullptr};
    HWND lbl_expected{nullptr};
    HWND edit_expected{nullptr};
    HWND lbl_actual{nullptr};
    HWND edit_actual{nullptr};

    HWND lbl_error{nullptr};
    HWND edit_error{nullptr};

    HWND lbl_priority{nullptr};
    HWND combo_priority{nullptr};
    HWND lbl_conns{nullptr};
    HWND edit_conns{nullptr};
    HWND lbl_speed{nullptr};
    HWND edit_speed{nullptr};

    HWND lbl_log{nullptr};
    HWND btn_copy_log{nullptr};
    HWND edit_log{nullptr};

    HWND btn_apply{nullptr};
    HWND btn_close{nullptr};

    UINT dpi{96};
    UniqueFont font_ui;
    UniqueFont font_bold;
    UniqueFont font_mono;
    UniqueBrush br_window;
    UniqueBrush br_surface;
    UniqueBrush br_readonly;
    UniqueIcon icon_small;

    bool done{false};
    bool applied{false};

    TaskDialogState(
        HINSTANCE inst,
        SvgIconRegistry& reg,
        dlcore::Manager& mgr,
        std::uint64_t id,
        dlcore::Snapshot initial)
        : hinst(inst),
          icons(reg),
          manager(mgr),
          task_id(id),
          snap(std::move(initial)) {
        if (snap.priority < 0) initial_prio_band = 0;
        else if (snap.priority > 0) initial_prio_band = 2;
        else initial_prio_band = 1;
    }

    [[nodiscard]] bool is_readonly_edit(HWND ctrl) const noexcept {
        return ctrl == edit_name || ctrl == edit_url || ctrl == edit_path ||
               ctrl == edit_expected || ctrl == edit_actual || ctrl == edit_error ||
               ctrl == edit_log;
    }

    void rebuild_resources(UINT new_dpi) {
        dpi = new_dpi;
        font_ui = create_ui_font(dpi, 9, FW_NORMAL);
        font_bold = create_ui_font(dpi, 9, FW_SEMIBOLD);
        font_mono = create_ui_font(dpi, 9, FW_NORMAL, L"Consolas");
        if (!br_window) br_window.reset(CreateSolidBrush(theme::kBgWindow));
        if (!br_surface) br_surface.reset(CreateSolidBrush(theme::kBgSurface));
        if (!br_readonly) br_readonly.reset(CreateSolidBrush(theme::kBgSidebar));
        icon_small = icons.render_icon(IconId::Info, scale_px(16, dpi));
        if (hwnd && icon_small) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small.get()));
        }
    }

    void apply_fonts() const noexcept {
        auto set_f = [](HWND w, HFONT f) noexcept {
            if (w && f) SendMessageW(w, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
        };
        const std::array<HWND, 33> ctrls{
            lbl_name,   edit_name,     lbl_url,      edit_url,     btn_copy_url, lbl_path,
            edit_path,  btn_reveal,    lbl_status,   lbl_cat,      lbl_resumable, val_resumable,
            lbl_progress, val_progress, lbl_integrity, lbl_algo,   val_algo,     lbl_source,
            val_source, lbl_note,      val_note,     lbl_expected, edit_expected, lbl_actual,
            edit_actual, lbl_error,    edit_error,   lbl_priority, combo_priority, lbl_conns,
            edit_conns, lbl_speed,     edit_speed,
        };
        for (HWND w : ctrls) set_f(w, font_ui.get());
        set_f(val_cat, font_ui.get());
        set_f(lbl_log, font_ui.get());
        set_f(btn_copy_log, font_ui.get());
        set_f(btn_close, font_ui.get());

        set_f(val_status, font_bold.get());
        set_f(val_integrity, font_bold.get());
        set_f(btn_apply, font_bold.get());
        set_f(edit_log, font_mono ? font_mono.get() : font_ui.get());
    }

    void layout() const noexcept {
        if (!hwnd) return;
        const int cw = scale_px(676, dpi);
        const int m = scale_px(16, dpi);
        const int w = cw - m * 2;
        const int lw = scale_px(112, dpi);
        const int vx = m + lw + scale_px(8, dpi);
        const int btn_w = scale_px(112, dpi);
        const int vw_full = cw - m - vx;
        const int vw_with_btn = vw_full - btn_w - scale_px(8, dpi);
        const int btn_x = cw - m - btn_w;

        int y = scale_px(14, dpi);
        MoveWindow(lbl_name, m, y + scale_px(3, dpi), lw, scale_px(20, dpi), TRUE);
        MoveWindow(edit_name, vx, y, vw_full, scale_px(24, dpi), TRUE);
        y += scale_px(32, dpi);

        MoveWindow(lbl_url, m, y + scale_px(3, dpi), lw, scale_px(20, dpi), TRUE);
        MoveWindow(edit_url, vx, y, vw_with_btn, scale_px(24, dpi), TRUE);
        MoveWindow(btn_copy_url, btn_x, y, btn_w, scale_px(24, dpi), TRUE);
        y += scale_px(32, dpi);

        MoveWindow(lbl_path, m, y + scale_px(3, dpi), lw, scale_px(20, dpi), TRUE);
        MoveWindow(edit_path, vx, y, vw_with_btn, scale_px(24, dpi), TRUE);
        MoveWindow(btn_reveal, btn_x, y, btn_w, scale_px(24, dpi), TRUE);
        y += scale_px(34, dpi);

        // 2-column summary grid
        const int half_w = (w - scale_px(16, dpi)) / 2;
        const int c2_x = m + half_w + scale_px(16, dpi);
        const int glw = scale_px(102, dpi);
        const int val_w = half_w - glw - scale_px(6, dpi);

        MoveWindow(lbl_status, m, y, glw, scale_px(20, dpi), TRUE);
        MoveWindow(val_status, m + glw + scale_px(6, dpi), y, val_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_cat, c2_x, y, glw, scale_px(20, dpi), TRUE);
        MoveWindow(val_cat, c2_x + glw + scale_px(6, dpi), y, val_w, scale_px(20, dpi), TRUE);
        y += scale_px(24, dpi);

        MoveWindow(lbl_resumable, m, y, glw, scale_px(20, dpi), TRUE);
        MoveWindow(val_resumable, m + glw + scale_px(6, dpi), y, val_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_progress, c2_x, y, glw, scale_px(20, dpi), TRUE);
        MoveWindow(val_progress, c2_x + glw + scale_px(6, dpi), y, val_w, scale_px(20, dpi), TRUE);
        y += scale_px(30, dpi);

        // Integrity section
        MoveWindow(lbl_integrity, m, y, glw, scale_px(20, dpi), TRUE);
        MoveWindow(val_integrity, m + glw + scale_px(6, dpi), y, val_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_algo, c2_x, y, glw, scale_px(20, dpi), TRUE);
        MoveWindow(val_algo, c2_x + glw + scale_px(6, dpi), y, val_w, scale_px(20, dpi), TRUE);
        y += scale_px(24, dpi);

        MoveWindow(lbl_source, m, y, glw, scale_px(20, dpi), TRUE);
        MoveWindow(val_source, m + glw + scale_px(6, dpi), y, val_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_note, c2_x, y, glw, scale_px(20, dpi), TRUE);
        MoveWindow(val_note, c2_x + glw + scale_px(6, dpi), y, val_w, scale_px(20, dpi), TRUE);
        y += scale_px(26, dpi);

        MoveWindow(lbl_expected, m, y + scale_px(3, dpi), lw, scale_px(20, dpi), TRUE);
        MoveWindow(edit_expected, vx, y, vw_full, scale_px(24, dpi), TRUE);
        y += scale_px(30, dpi);

        MoveWindow(lbl_actual, m, y + scale_px(3, dpi), lw, scale_px(20, dpi), TRUE);
        MoveWindow(edit_actual, vx, y, vw_full, scale_px(24, dpi), TRUE);
        y += scale_px(30, dpi);

        MoveWindow(lbl_error, m, y + scale_px(3, dpi), lw, scale_px(20, dpi), TRUE);
        MoveWindow(edit_error, vx, y, vw_full, scale_px(24, dpi), TRUE);
        y += scale_px(36, dpi);

        // Editable controls (3 columns)
        const int gap = scale_px(12, dpi);
        const int third_w = (w - gap * 2) / 3;
        MoveWindow(lbl_priority, m, y, third_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_conns, m + third_w + gap, y, third_w, scale_px(20, dpi), TRUE);
        MoveWindow(lbl_speed, m + (third_w + gap) * 2, y, third_w, scale_px(20, dpi), TRUE);
        y += scale_px(22, dpi);

        MoveWindow(combo_priority, m, y, third_w, scale_px(140, dpi), TRUE);
        MoveWindow(edit_conns, m + third_w + gap, y, third_w, scale_px(26, dpi), TRUE);
        MoveWindow(edit_speed, m + (third_w + gap) * 2, y, third_w, scale_px(26, dpi), TRUE);
        y += scale_px(36, dpi);

        // Activity log
        MoveWindow(lbl_log, m, y + scale_px(2, dpi), w - btn_w - scale_px(8, dpi), scale_px(20, dpi), TRUE);
        MoveWindow(btn_copy_log, btn_x, y, btn_w, scale_px(24, dpi), TRUE);
        y += scale_px(28, dpi);

        const int log_h = scale_px(136, dpi);
        MoveWindow(edit_log, m, y, w, log_h, TRUE);
        y += log_h + scale_px(14, dpi);

        const int ok_w = scale_px(136, dpi);
        const int close_w = scale_px(100, dpi);
        const int btn_h = scale_px(30, dpi);
        MoveWindow(btn_close, cw - m - close_w, y, close_w, btn_h, TRUE);
        MoveWindow(btn_apply, cw - m - close_w - scale_px(10, dpi) - ok_w, y, ok_w, btn_h, TRUE);
    }

    void create_children() {
        rebuild_resources(query_dpi(hwnd));

        auto make_lbl = [&](StrKey key) -> HWND {
            return CreateWindowExW(
                0, L"STATIC", I18n::tr(key).data(),
                WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0, 0, 100, 20,
                hwnd, nullptr, hinst, nullptr);
        };
        auto make_val = [&](std::wstring_view text) -> HWND {
            return CreateWindowExW(
                0, L"STATIC", text.data(),
                WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0, 0, 100, 20,
                hwnd, nullptr, hinst, nullptr);
        };
        auto make_ro_edit = [&](std::wstring_view text) -> HWND {
            return CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", text.data(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL, 0, 0, 100, 24,
                hwnd, nullptr, hinst, nullptr);
        };
        auto make_btn = [&](StrKey key, int id, DWORD style = BS_PUSHBUTTON) -> HWND {
            return CreateWindowExW(
                0, L"BUTTON", I18n::tr(key).data(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0, 100, 26, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
        };

        lbl_name = make_lbl(StrKey::TaskLblName);
        edit_name = make_ro_edit(utf8_to_wide(snap.name));

        lbl_url = make_lbl(StrKey::TaskLblUrl);
        edit_url = make_ro_edit(utf8_to_wide(snap.url));
        btn_copy_url = make_btn(StrKey::TaskBtnCopyUrl, kIdCopyUrl);

        lbl_path = make_lbl(StrKey::TaskLblSavePath);
        edit_path = make_ro_edit(snap.path.wstring());
        btn_reveal = make_btn(StrKey::TaskBtnReveal, kIdRevealFile);

        lbl_status = make_lbl(StrKey::TaskLblStatus);
        val_status = make_val(status_text(snap.status));

        lbl_cat = make_lbl(StrKey::TaskLblCategory);
        val_cat = make_val(category_text(snap.category));

        lbl_resumable = make_lbl(StrKey::TaskLblResumable);
        val_resumable = make_val(I18n::tr(snap.resumable ? StrKey::TaskYes : StrKey::TaskNo));

        lbl_progress = make_lbl(StrKey::TaskLblProgress);
        val_progress = make_val(format_progress_text(snap));

        lbl_integrity = make_lbl(StrKey::TaskLblIntegrity);
        val_integrity = make_val(verify_text(snap.verification));

        lbl_algo = make_lbl(StrKey::TaskLblAlgo);
        const std::wstring algo_w =
            (snap.verification && snap.verification->algo)
                ? utf8_to_wide(dlcore::algo_name(*snap.verification->algo))
                : L"—";
        val_algo = make_val(algo_w);

        lbl_source = make_lbl(StrKey::TaskLblSource);
        const std::wstring src_w =
            (snap.verification && !snap.verification->source.empty())
                ? utf8_to_wide(snap.verification->source)
                : L"—";
        val_source = make_val(src_w);

        lbl_note = make_lbl(StrKey::TaskLblNote);
        const std::wstring note_w =
            (snap.verification && !snap.verification->note.empty())
                ? utf8_to_wide(snap.verification->note)
                : L"—";
        val_note = make_val(note_w);

        lbl_expected = make_lbl(StrKey::TaskLblExpectedHash);
        const std::wstring exp_w =
            (snap.verification && !snap.verification->expected.empty())
                ? utf8_to_wide(snap.verification->expected)
                : L"—";
        edit_expected = make_ro_edit(exp_w);

        lbl_actual = make_lbl(StrKey::TaskLblActualHash);
        const std::wstring act_w =
            (snap.verification && !snap.verification->actual.empty())
                ? utf8_to_wide(snap.verification->actual)
                : L"—";
        edit_actual = make_ro_edit(act_w);

        lbl_error = make_lbl(StrKey::TaskLblError);
        const std::wstring err_w =
            (snap.error && !snap.error->empty()) ? utf8_to_wide(*snap.error) : L"—";
        edit_error = make_ro_edit(err_w);

        lbl_priority = make_lbl(StrKey::TaskLblPriority);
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
        SendMessageW(combo_priority, CB_SETCURSEL, initial_prio_band, 0);

        lbl_conns = make_lbl(StrKey::TaskLblConns);
        edit_conns = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT",
            std::to_wstring(std::clamp(snap.connections, 1U, 32U)).c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER, 0, 0, 100, 26, hwnd,
            nullptr, hinst, nullptr);

        lbl_speed = make_lbl(StrKey::TaskLblSpeedLimit);
        edit_speed = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", format_speed_kbs(snap.speed_limit).c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER, 0, 0, 100, 26, hwnd,
            nullptr, hinst, nullptr);

        lbl_log = make_lbl(StrKey::TaskLblLog);
        btn_copy_log = make_btn(StrKey::TaskBtnCopyLog, kIdCopyLog);

        std::wstring log_text;
        for (std::size_t i = 0; i < snap.log.size(); ++i) {
            if (i > 0) log_text += L"\r\n";
            log_text += utf8_to_wide(snap.log[i]);
        }
        edit_log = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", log_text.c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE |
                ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
            0, 0, 400, 120, hwnd, nullptr, hinst, nullptr);

        btn_apply = make_btn(StrKey::TaskBtnApplyClose, IDOK, BS_DEFPUSHBUTTON);
        btn_close = make_btn(StrKey::TaskBtnClose, IDCANCEL);

        apply_fonts();
        rounded::style_children(hwnd, theme::kBgWindow);
        layout();
    }

    bool try_apply() {
        const auto conns = parse_uint_range(wide_to_utf8(get_window_text(edit_conns)), 1, 32);
        if (!conns) {
            MessageBoxW(
                hwnd, I18n::tr(StrKey::TaskErrInvalidConns).data(),
                I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONWARNING);
            SetFocus(edit_conns);
            return false;
        }

        const auto speed_bps = parse_speed_kbs(get_window_text(edit_speed));
        if (!speed_bps) {
            MessageBoxW(
                hwnd, I18n::tr(StrKey::TaskErrInvalidLimit).data(),
                I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONWARNING);
            SetFocus(edit_speed);
            return false;
        }

        const int prio_sel = static_cast<int>(SendMessageW(combo_priority, CB_GETCURSEL, 0, 0));
        if (prio_sel >= 0 && prio_sel <= 2 && prio_sel != initial_prio_band) {
            std::int32_t prio = 0;
            if (prio_sel == 0) prio = -1;
            else if (prio_sel == 2) prio = 1;
            manager.set_priority(task_id, prio);
        }
        manager.set_connections(task_id, *conns);
        manager.set_speed_limit(task_id, *speed_bps);

        applied = true;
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

        auto* self = reinterpret_cast<TaskDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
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
                HWND ctrl = reinterpret_cast<HWND>(lp);
                if (self->is_readonly_edit(ctrl)) {
                    SetBkMode(hdc, OPAQUE);
                    SetBkColor(hdc, theme::kBgSidebar);
                    if (ctrl == self->edit_error && self->snap.error && !self->snap.error->empty()) {
                        SetTextColor(hdc, theme::kDanger);
                    } else {
                        SetTextColor(hdc, theme::kTextPrimary);
                    }
                    return reinterpret_cast<LRESULT>(self->br_readonly.get());
                }
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme::kBgWindow);
                if (ctrl == self->val_status) {
                    SetTextColor(hdc, theme::status_color(self->snap.status));
                } else if (ctrl == self->val_integrity && self->snap.verification) {
                    SetTextColor(hdc, theme::verify_color(self->snap.verification->state));
                } else if (ctrl == self->lbl_name || ctrl == self->lbl_url ||
                           ctrl == self->lbl_path || ctrl == self->lbl_status ||
                           ctrl == self->lbl_cat || ctrl == self->lbl_resumable ||
                           ctrl == self->lbl_progress || ctrl == self->lbl_integrity ||
                           ctrl == self->lbl_algo || ctrl == self->lbl_source ||
                           ctrl == self->lbl_note || ctrl == self->lbl_expected ||
                           ctrl == self->lbl_actual || ctrl == self->lbl_error ||
                           ctrl == self->lbl_priority || ctrl == self->lbl_conns ||
                           ctrl == self->lbl_speed || ctrl == self->lbl_log) {
                    SetTextColor(hdc, theme::kTextSecondary);
                } else {
                    SetTextColor(hdc, theme::kTextPrimary);
                }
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
                if (cmd == kIdCopyUrl) {
                    if (copy_text_to_clipboard(hwnd, utf8_to_wide(self->snap.url))) {
                        MessageBoxW(
                            hwnd, I18n::tr(StrKey::TaskCopiedMsg).data(),
                            I18n::tr(StrKey::InfoTitle).data(), MB_OK | MB_ICONINFORMATION);
                    }
                    return 0;
                }
                if (cmd == kIdRevealFile) {
                    (void)reveal_in_explorer(self->snap.path);
                    return 0;
                }
                if (cmd == kIdCopyLog) {
                    if (copy_text_to_clipboard(hwnd, get_window_text(self->edit_log))) {
                        MessageBoxW(
                            hwnd, I18n::tr(StrKey::TaskCopiedMsg).data(),
                            I18n::tr(StrKey::InfoTitle).data(), MB_OK | MB_ICONINFORMATION);
                    }
                    return 0;
                }
                if (cmd == IDOK) {
                    (void)self->try_apply();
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

void ensure_task_class(HINSTANCE hinst) noexcept {
    WNDCLASSEXW existing{};
    if (GetClassInfoExW(hinst, kTaskDlgClass, &existing)) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.cbWndExtra = DLGWINDOWEXTRA;
    wc.lpfnWndProc = &TaskDialogState::wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kTaskDlgClass;
    RegisterClassExW(&wc);
}

}  // namespace

bool show_task_properties_dialog(
    HWND parent,
    HINSTANCE hinst,
    SvgIconRegistry& icons,
    dlcore::Manager& manager,
    std::uint64_t task_id) {
    auto snap = manager.snapshot(task_id);
    if (!snap) return false;

    ensure_task_class(hinst);
    TaskDialogState state(hinst, icons, manager, task_id, std::move(*snap));

    const UINT dpi = query_dpi(parent);
    constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    constexpr DWORD kExStyle = WS_EX_DLGMODALFRAME;
    const RECT wrc = compute_dlg_rect(
        scale_px(676, dpi), scale_px(594, dpi), kStyle, kExStyle, dpi);

    HWND dlg = CreateWindowExW(
        kExStyle, kTaskDlgClass, I18n::tr(StrKey::TaskDlgTitle).data(), kStyle, CW_USEDEFAULT,
        CW_USEDEFAULT, wrc.right - wrc.left, wrc.bottom - wrc.top, parent, nullptr, hinst, &state);
    if (!dlg) return false;

    center_window_on_parent(dlg, parent);
    if (parent && IsWindow(parent)) EnableWindow(parent, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);
    SetFocus(state.btn_apply);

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
    return state.applied;
}

}  // namespace dl::ui
