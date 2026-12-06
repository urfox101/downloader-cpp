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
#include <shellapi.h>
#include <shlobj.h>
#include <uxtheme.h>

#include "about_dialog.hpp"
#include "add_dialog.hpp"
#include "compact_window.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/remote.hpp"
#include "dlcore/util.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "segment_bar.hpp"
#include "settings_dialog.hpp"
#include "svg_icons.hpp"
#include "task_dialog.hpp"
#include "theme.hpp"
#include "win32_raii.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dl::ui {

namespace {

constexpr wchar_t kMainWndClass[] = L"DownloaderCppMainWnd";
constexpr UINT_PTR kToolbarBtnSubclassId = 1;
constexpr UINT_PTR kSidebarSubclassId = 2;
constexpr UINT_PTR kListViewSubclassId = 3;

struct ColumnSpec {
    StrKey key;
    int base_width;
};

constexpr std::array<ColumnSpec, COL_COUNT> kColumnSpecs = {{
    {StrKey::ColName, 264},
    {StrKey::ColSize, 88},
    {StrKey::ColProgress, 140},
    {StrKey::ColSpeed, 95},
    {StrKey::ColEta, 82},
    {StrKey::ColStatus, 124},
    {StrKey::ColIntegrity, 112},
}};

struct SidebarSpec {
    StrKey key;
    IconId icon;
};

constexpr std::array<SidebarSpec, FILTER_COUNT> kSidebarSpecs = {{
    {StrKey::FilterAll, IconId::CatAll},
    {StrKey::FilterActive, IconId::CatActive},
    {StrKey::FilterCompleted, IconId::CatCompleted},
    {StrKey::CatVideo, IconId::CatVideo},
    {StrKey::CatMusic, IconId::CatMusic},
    {StrKey::CatArchives, IconId::CatArchives},
    {StrKey::CatDocuments, IconId::CatDocuments},
    {StrKey::CatPrograms, IconId::CatPrograms},
    {StrKey::CatImages, IconId::CatImages},
    {StrKey::CatOther, IconId::CatOther},
}};

struct ButtonSpec {
    int id;
    WORD cmd;
    IconId icon;
    StrKey label;
    StrKey tip;
    bool is_toolbar;
};

constexpr std::array<ButtonSpec, 10> kToolbarSpecs = {{
    {IDC_BTN_ADD, IDM_ADD, IconId::Add, StrKey::TbAdd, StrKey::TipAdd, true},
    {IDC_BTN_START, IDM_START, IconId::Start, StrKey::TbStart, StrKey::TipStart, true},
    {IDC_BTN_PAUSE, IDM_PAUSE, IconId::Pause, StrKey::TbPause, StrKey::TipPause, true},
    {IDC_BTN_START_ALL, IDM_START_ALL, IconId::StartAll, StrKey::TbStartAll, StrKey::TipStartAll, true},
    {IDC_BTN_PAUSE_ALL, IDM_PAUSE_ALL, IconId::PauseAll, StrKey::TbPauseAll, StrKey::TipPauseAll, true},
    {IDC_BTN_DELETE, IDM_DELETE, IconId::Delete, StrKey::TbDelete, StrKey::TipDelete, true},
    {IDC_BTN_CLEAR, IDM_CLEAR_COMPLETED, IconId::Clear, StrKey::TbClearCompleted, StrKey::TipClearCompleted, true},
    {IDC_BTN_SETTINGS, IDM_SETTINGS, IconId::Settings, StrKey::TbSettings, StrKey::TipSettings, true},
    {IDC_BTN_COMPACT, IDM_COMPACT, IconId::Compact, StrKey::TbCompact, StrKey::TipCompact, true},
    {IDC_BTN_LANG, IDM_TOGGLE_LANG, IconId::Language, StrKey::TbLang, StrKey::TipLang, true},
}};

constexpr std::array<ButtonSpec, 3> kDetailButtonSpecs = {{
    {IDC_BTN_DETAIL_PROPS, IDM_TASK_PROPERTIES, IconId::Info, StrKey::DetailPropsBtn, StrKey::DetailPropsBtn, false},
    {IDC_BTN_DETAIL_FOLDER, IDM_OPEN_FOLDER, IconId::Folder, StrKey::DetailFolderBtn, StrKey::DetailFolderBtn, false},
    {IDC_BTN_DETAIL_COPY_URL, IDM_COPY_URL, IconId::CatDocuments, StrKey::DetailCopyUrlBtn, StrKey::DetailCopyUrlBtn, false},
}};

[[nodiscard]] std::wstring status_label(dlcore::Status st) {
    switch (st) {
        case dlcore::Status::Queued: return std::wstring(I18n::tr(StrKey::StatusQueued));
        case dlcore::Status::Downloading: return std::wstring(I18n::tr(StrKey::StatusDownloading));
        case dlcore::Status::Paused: return std::wstring(I18n::tr(StrKey::StatusPaused));
        case dlcore::Status::Verifying: return std::wstring(I18n::tr(StrKey::StatusVerifying));
        case dlcore::Status::Completed: return std::wstring(I18n::tr(StrKey::StatusCompleted));
        case dlcore::Status::Error: return std::wstring(I18n::tr(StrKey::StatusError));
    }
    return {};
}

[[nodiscard]] std::wstring verify_label(const std::optional<dlcore::Verification>& v) {
    if (!v) return L"—";
    switch (v->state) {
        case dlcore::VerifyState::Verifying: return std::wstring(I18n::tr(StrKey::VerifyRunning));
        case dlcore::VerifyState::Verified: return std::wstring(I18n::tr(StrKey::VerifyVerified));
        case dlcore::VerifyState::Failed: return std::wstring(I18n::tr(StrKey::VerifyFailed));
        case dlcore::VerifyState::NoChecksum: return std::wstring(I18n::tr(StrKey::VerifyNone));
        case dlcore::VerifyState::Unverified: return std::wstring(I18n::tr(StrKey::VerifyUnverified));
    }
    return L"—";
}

[[nodiscard]] int verify_sort_rank(const std::optional<dlcore::Verification>& v) noexcept {
    if (!v) return -1;
    return static_cast<int>(v->state);
}

[[nodiscard]] std::wstring_view priority_label(std::int32_t priority) noexcept {
    if (priority < 0) return I18n::tr(StrKey::PriorityLow);
    if (priority > 0) return I18n::tr(StrKey::PriorityHigh);
    return I18n::tr(StrKey::PriorityNormal);
}

[[nodiscard]] std::wstring_view traffic_mode_label(dlcore::TrafficMode mode) noexcept {
    switch (mode) {
        case dlcore::TrafficMode::Custom: return I18n::tr(StrKey::TrafficCustom);
        case dlcore::TrafficMode::Low: return I18n::tr(StrKey::TrafficLow);
        case dlcore::TrafficMode::Medium: return I18n::tr(StrKey::TrafficMedium);
        case dlcore::TrafficMode::High: return I18n::tr(StrKey::TrafficHigh);
    }
    return I18n::tr(StrKey::TrafficCustom);
}

[[nodiscard]] std::wstring format_two_counts(
    std::wstring_view fmt, std::size_t first, std::size_t second) {
    std::wstring out(fmt);
    for (const std::size_t val : {first, second}) {
        if (const auto pos = out.find(L"%zu"); pos != std::wstring::npos) {
            out.replace(pos, 3, std::to_wstring(val));
        }
    }
    return out;
}

[[nodiscard]] std::wstring format_single_string(
    std::wstring_view fmt, std::wstring_view value) {
    std::wstring out(fmt);
    if (const auto pos = out.find(L"%s"); pos != std::wstring::npos) {
        out.replace(pos, 2, value);
    }
    return out;
}

[[nodiscard]] float progress_fraction(const dlcore::Snapshot& s) noexcept {
    if (s.status == dlcore::Status::Completed) return 1.0f;
    if (s.status == dlcore::Status::Verifying) {
        return std::clamp(s.verify_progress, 0.0f, 1.0f);
    }
    if (s.total && *s.total > 0) {
        return std::clamp(
            static_cast<float>(static_cast<double>(s.downloaded) / static_cast<double>(*s.total)),
            0.0f, 1.0f);
    }
    return 0.0f;
}

[[nodiscard]] std::wstring format_progress_label(const dlcore::Snapshot& s) {
    if (s.status == dlcore::Status::Completed) return L"100%";
    if (s.status == dlcore::Status::Verifying) {
        const double pct = std::clamp(static_cast<double>(s.verify_progress) * 100.0, 0.0, 100.0);
        std::wostringstream oss;
        oss << std::fixed << std::setprecision(pct >= 99.95 || pct <= 0.05 ? 0 : 1) << pct << L"%";
        return oss.str();
    }
    if (s.total && *s.total > 0) {
        const double pct = std::clamp(
            static_cast<double>(s.downloaded) * 100.0 / static_cast<double>(*s.total), 0.0, 100.0);
        std::wostringstream oss;
        oss << std::fixed << std::setprecision(pct >= 99.95 || pct <= 0.05 ? 0 : 1) << pct << L"%";
        return oss.str();
    }
    return utf8_to_wide(dlcore::human_size(s.downloaded));
}

[[nodiscard]] UniqueIcon load_app_icon_sized(HINSTANCE hinst, int px) noexcept {
    HICON h = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, px, px, LR_DEFAULTCOLOR));
    return UniqueIcon(h);
}

[[nodiscard]] int measure_text_width(HDC dc, HFONT font, std::wstring_view text) noexcept {
    if (!dc || text.empty()) return 0;
    HGDIOBJ old_font = font ? SelectObject(dc, font) : nullptr;
    SIZE sz{};
    GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &sz);
    if (old_font) SelectObject(dc, old_font);
    return static_cast<int>(sz.cx);
}

[[nodiscard]] std::optional<std::string> read_text_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream oss;
    oss << in.rdbuf();
    return oss.str();
}

[[nodiscard]] bool write_text_file(const std::filesystem::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    return static_cast<bool>(out);
}

[[nodiscard]] std::vector<std::string> extract_urls_from_txt(std::string_view content) {
    std::vector<std::string> urls;
    std::istringstream iss{std::string(content)};
    std::string line;
    while (std::getline(iss, line)) {
        const std::string trimmed = dlcore::trim_ascii(line);
        if (dlcore::looks_like_url(trimmed)) {
            urls.push_back(trimmed);
        }
    }
    return urls;
}

[[nodiscard]] std::optional<std::string> extract_url_from_ini(std::string_view content) {
    std::istringstream iss{std::string(content)};
    std::string line;
    while (std::getline(iss, line)) {
        const std::string trimmed = dlcore::trim_ascii(line);
        const std::string lower = dlcore::to_lower_ascii(trimmed);
        if (lower.starts_with("url=")) {
            const std::string candidate = dlcore::trim_ascii(trimmed.substr(4));
            if (dlcore::looks_like_url(candidate)) {
                return candidate;
            }
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::string lowercase_extension(const std::filesystem::path& path) {
    return dlcore::to_lower_ascii(wide_to_utf8(path.extension().wstring()));
}

class MainWindow final {
public:
    MainWindow(HINSTANCE hinst, std::filesystem::path state_dir)
        : hinst_(hinst),
          state_dir_(std::move(state_dir)),
          manager_(state_dir_),
          ipc_(state_dir_, [this](const dlcore::IpcCommand& cmd) { on_ipc(cmd); }),
          icons_(hinst),
          compact_window_(hinst, icons_, make_compact_callbacks()) {}

    ~MainWindow() noexcept {
        compact_window_.destroy();
        remove_tray();
        remote_.reset();
        ipc_.stop();
        manager_.shutdown();
    }

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool create() {
        const auto startup_settings = manager_.settings();
        I18n::set_language(I18n::from_code(startup_settings.language));

        SegmentBarControl::register_class(hinst_);

        const UINT init_dpi = query_dpi(nullptr);
        dpi_ = init_dpi;
        icon_small_ = load_app_icon_sized(hinst_, scale_px(16, dpi_));
        icon_big_ = load_app_icon_sized(hinst_, scale_px(48, dpi_));
        if (!icon_big_) icon_big_ = load_app_icon_sized(hinst_, scale_px(32, dpi_));
        if (!icon_small_) icon_small_ = icons_.render_icon(IconId::App, scale_px(16, dpi_));
        if (!icon_big_) icon_big_ = icons_.render_icon(IconId::App, scale_px(32, dpi_));

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &MainWindow::wnd_proc;
        wc.hInstance = hinst_;
        wc.hIcon = icon_big_.get();
        wc.hIconSm = icon_small_.get();
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kMainWndClass;
        RegisterClassExW(&wc);

        const int init_w = scale_px(1160, dpi_);
        const int init_h = scale_px(700, dpi_);

        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        int x = CW_USEDEFAULT;
        int y = CW_USEDEFAULT;
        int win_w = init_w;
        int win_h = init_h;
        if (GetMonitorInfoW(mon, &mi)) {
            const int work_w = mi.rcWork.right - mi.rcWork.left;
            const int work_h = mi.rcWork.bottom - mi.rcWork.top;
            win_w = std::min(init_w, std::max(scale_px(900, dpi_), work_w - scale_px(40, dpi_)));
            win_h = std::min(init_h, std::max(scale_px(580, dpi_), work_h - scale_px(40, dpi_)));
            x = mi.rcWork.left + (work_w - win_w) / 2;
            y = mi.rcWork.top + (work_h - win_h) / 2;
        }

        hwnd_ = CreateWindowExW(
            0, kMainWndClass, I18n::tr(StrKey::AppTitle).data(),
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, win_w, win_h,
            nullptr, nullptr, hinst_, this);
        if (!hwnd_) return false;

        theme::enable_modern_window_chrome(hwnd_);
        if (icon_small_) {
            SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small_.get()));
        }
        if (icon_big_) {
            SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big_.get()));
        }

        DragAcceptFiles(hwnd_, TRUE);
        add_tray();
        sync_clipboard_listener(true);
        (void)ipc_.start();
        sync_remote_server(false);
        manager_.set_on_change([this]() { request_refresh(); });
        SetTimer(hwnd_, TIMER_UI_TICK, 500, nullptr);

        layout();
        refresh_ui();
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
        SetFocus(list_view_);
        return true;
    }

    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    [[nodiscard]] HWND search_edit() const noexcept { return search_edit_; }

private:
    struct ButtonEntry {
        HWND hwnd{nullptr};
        ButtonSpec spec{};
    };

    [[nodiscard]] CompactCallbacks make_compact_callbacks() {
        CompactCallbacks cb;
        cb.on_add = [this]() {
            HWND owner = compact_window_.is_visible() ? compact_window_.hwnd() : hwnd_;
            open_add_dialog({}, owner);
        };
        cb.on_start_all = [this]() {
            manager_.start_all();
            refresh_ui();
        };
        cb.on_pause_all = [this]() {
            manager_.pause_all();
            refresh_ui();
        };
        cb.on_restore_main = [this]() { restore_from_compact_or_tray(); };
        cb.on_drop_files = [this](std::vector<std::filesystem::path> paths) {
            handle_dropped_files(paths);
        };
        return cb;
    }

    void request_refresh() {
        if (!refresh_pending_.exchange(true, std::memory_order_acq_rel) && hwnd_) {
            PostMessageW(hwnd_, WM_APP_REFRESH, 0, 0);
        }
    }

    void on_ipc(const dlcore::IpcCommand& cmd) {
        {
            std::lock_guard lock(ipc_mu_);
            ipc_queue_.push_back(cmd);
        }
        if (hwnd_) PostMessageW(hwnd_, WM_APP_IPC_COMMAND, 0, 0);
    }

    void process_ipc() {
        std::deque<dlcore::IpcCommand> batch;
        {
            std::lock_guard lock(ipc_mu_);
            batch.swap(ipc_queue_);
        }
        for (const auto& cmd : batch) {
            if (cmd.cmd == "show") {
                restore_from_compact_or_tray();
            } else if (cmd.cmd == "add") {
                for (const auto& item : cmd.downloads) {
                    dlcore::NewDownload nd{};
                    nd.url = item.url;
                    if (item.referrer) nd.referer = *item.referrer;
                    if (item.filename) nd.suggested_name = *item.filename;
                    if (item.cookie) nd.cookie = *item.cookie;
                    nd.checksum_urls = item.checksum_urls;
                    if (item.checksum) nd.checksum = dlcore::Checksum::guess(*item.checksum);
                    (void)manager_.try_add(std::move(nd));
                }
                restore_from_compact_or_tray();
            }
        }
        refresh_ui();
    }

    void restore_from_compact_or_tray() {
        compact_window_.hide();
        if (hwnd_) {
            if (!IsWindowVisible(hwnd_)) {
                ShowWindow(hwnd_, SW_SHOW);
            }
            if (IsIconic(hwnd_)) {
                ShowWindow(hwnd_, SW_RESTORE);
            }
            SetForegroundWindow(hwnd_);
        }
    }

    void add_tray() {
        if (!hwnd_ || tray_added_) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY_CALLBACK;
        nid.hIcon = icon_small_ ? icon_small_.get() : icon_big_.get();
        lstrcpynW(nid.szTip, I18n::tr(StrKey::AppTitle).data(), ARRAYSIZE(nid.szTip));
        if (Shell_NotifyIconW(NIM_ADD, &nid)) {
            tray_added_ = true;
        }
    }

    void update_tray() {
        if (!tray_added_ || !hwnd_) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_TIP;
        nid.hIcon = icon_small_ ? icon_small_.get() : icon_big_.get();
        lstrcpynW(nid.szTip, I18n::tr(StrKey::AppTitle).data(), ARRAYSIZE(nid.szTip));
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void remove_tray() noexcept {
        if (!tray_added_ || !hwnd_) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        tray_added_ = false;
    }

    void init_brushes_and_fonts(UINT dpi) {
        dpi_ = dpi;
        font_ = create_ui_font(dpi_, 9);
        font_bold_ = create_ui_font(dpi_, 9, FW_SEMIBOLD);
        font_small_ = create_ui_font(dpi_, 8);

        if (!bg_window_brush_) bg_window_brush_.reset(CreateSolidBrush(theme::kBgWindow));
        if (!bg_surface_brush_) bg_surface_brush_.reset(CreateSolidBrush(theme::kBgSurface));
        if (!bg_sidebar_brush_) bg_sidebar_brush_.reset(CreateSolidBrush(theme::kBgSidebar));
    }

    void apply_font(HWND child, HFONT font) const noexcept {
        if (child && font) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        }
    }

    [[nodiscard]] UniqueMenu build_menu_bar() const {
        UniqueMenu bar(CreateMenu());
        UniqueMenu file_menu(CreatePopupMenu());
        UniqueMenu task_menu(CreatePopupMenu());
        UniqueMenu queue_menu(CreatePopupMenu());
        UniqueMenu speed_menu(CreatePopupMenu());
        UniqueMenu view_menu(CreatePopupMenu());
        UniqueMenu tools_menu(CreatePopupMenu());
        UniqueMenu help_menu(CreatePopupMenu());

        AppendMenuW(file_menu.get(), MF_STRING, IDM_ADD, I18n::tr(StrKey::MenuAdd).data());
        AppendMenuW(file_menu.get(), MF_STRING, IDM_PASTE_ADD, I18n::tr(StrKey::MenuPasteAdd).data());
        AppendMenuW(file_menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file_menu.get(), MF_STRING, IDM_IMPORT_QUEUE, I18n::tr(StrKey::MenuImportQueue).data());
        AppendMenuW(file_menu.get(), MF_STRING, IDM_EXPORT_QUEUE, I18n::tr(StrKey::MenuExportQueue).data());
        AppendMenuW(file_menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file_menu.get(), MF_STRING, IDM_MINIMIZE_TRAY, I18n::tr(StrKey::MenuMinimizeTray).data());
        AppendMenuW(file_menu.get(), MF_STRING, IDM_EXIT, I18n::tr(StrKey::MenuExit).data());

        AppendMenuW(task_menu.get(), MF_STRING, IDM_START, I18n::tr(StrKey::MenuStart).data());
        AppendMenuW(task_menu.get(), MF_STRING, IDM_PAUSE, I18n::tr(StrKey::MenuPause).data());
        AppendMenuW(task_menu.get(), MF_STRING, IDM_TOGGLE_START, I18n::tr(StrKey::MenuToggle).data());
        AppendMenuW(task_menu.get(), MF_STRING, IDM_TASK_PROPERTIES, I18n::tr(StrKey::MenuTaskProperties).data());
        AppendMenuW(task_menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(task_menu.get(), MF_STRING, IDM_OPEN_FILE, I18n::tr(StrKey::MenuOpenFile).data());
        AppendMenuW(task_menu.get(), MF_STRING, IDM_OPEN_FOLDER, I18n::tr(StrKey::MenuOpenFolder).data());
        AppendMenuW(task_menu.get(), MF_STRING, IDM_COPY_URL, I18n::tr(StrKey::MenuCopyUrl).data());
        AppendMenuW(task_menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(task_menu.get(), MF_STRING, IDM_DELETE, I18n::tr(StrKey::MenuDelete).data());
        AppendMenuW(task_menu.get(), MF_STRING, IDM_DELETE_WITH_FILE, I18n::tr(StrKey::MenuDeleteWithFile).data());

        AppendMenuW(speed_menu.get(), MF_STRING, IDM_TRAFFIC_CUSTOM, I18n::tr(StrKey::TrafficCustom).data());
        AppendMenuW(speed_menu.get(), MF_STRING, IDM_TRAFFIC_LOW, I18n::tr(StrKey::TrafficLow).data());
        AppendMenuW(speed_menu.get(), MF_STRING, IDM_TRAFFIC_MEDIUM, I18n::tr(StrKey::TrafficMedium).data());
        AppendMenuW(speed_menu.get(), MF_STRING, IDM_TRAFFIC_HIGH, I18n::tr(StrKey::TrafficHigh).data());

        AppendMenuW(queue_menu.get(), MF_STRING, IDM_START_ALL, I18n::tr(StrKey::MenuStartAll).data());
        AppendMenuW(queue_menu.get(), MF_STRING, IDM_PAUSE_ALL, I18n::tr(StrKey::MenuPauseAll).data());
        AppendMenuW(queue_menu.get(), MF_STRING, IDM_CLEAR_COMPLETED, I18n::tr(StrKey::MenuClearCompleted).data());
        AppendMenuW(queue_menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(
            queue_menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(speed_menu.release()),
            I18n::tr(StrKey::MenuSpeedMode).data());

        AppendMenuW(view_menu.get(), MF_STRING, IDM_COMPACT, I18n::tr(StrKey::MenuCompact).data());
        AppendMenuW(view_menu.get(), MF_STRING, IDM_TOGGLE_LANG, I18n::tr(StrKey::MenuToggleLang).data());

        AppendMenuW(tools_menu.get(), MF_STRING, IDM_SETTINGS, I18n::tr(StrKey::MenuSettings).data());
        AppendMenuW(tools_menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(tools_menu.get(), MF_STRING, IDM_REGISTER_BROWSER, I18n::tr(StrKey::MenuRegisterBrowser).data());
        AppendMenuW(tools_menu.get(), MF_STRING, IDM_UNREGISTER_BROWSER, I18n::tr(StrKey::MenuUnregisterBrowser).data());

        AppendMenuW(help_menu.get(), MF_STRING, IDM_ABOUT, I18n::tr(StrKey::MenuAbout).data());

        AppendMenuW(bar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(file_menu.release()), I18n::tr(StrKey::MenuFile).data());
        AppendMenuW(bar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(task_menu.release()), I18n::tr(StrKey::MenuTask).data());
        AppendMenuW(bar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(queue_menu.release()), I18n::tr(StrKey::MenuQueue).data());
        AppendMenuW(bar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(view_menu.release()), I18n::tr(StrKey::MenuView).data());
        AppendMenuW(bar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(tools_menu.release()), I18n::tr(StrKey::MenuTools).data());
        AppendMenuW(bar.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(help_menu.release()), I18n::tr(StrKey::MenuHelp).data());
        return bar;
    }

    void rebuild_menu_bar() {
        UniqueMenu next = build_menu_bar();
        SetMenu(hwnd_, next.get());
        menu_bar_ = std::move(next);
        DrawMenuBar(hwnd_);
    }

    void update_menu_states(HMENU menu) const {
        if (!menu) return;
        const auto* sel = selected_snapshot();
        const bool has_sel = (sel != nullptr);
        const bool can_start = has_sel &&
                               (sel->status == dlcore::Status::Paused ||
                                sel->status == dlcore::Status::Error);
        const bool can_pause = has_sel &&
                               (sel->status == dlcore::Status::Queued ||
                                sel->status == dlcore::Status::Downloading ||
                                sel->status == dlcore::Status::Verifying);
        const bool can_toggle = can_start || can_pause;
        std::error_code ec;
        const bool can_open_file = has_sel &&
                                   sel->status == dlcore::Status::Completed &&
                                   std::filesystem::exists(sel->path, ec);

        bool any_startable = false;
        bool any_pausable = false;
        bool any_completed = false;
        for (const auto& s : all_snaps_) {
            if (s.status == dlcore::Status::Paused || s.status == dlcore::Status::Error) {
                any_startable = true;
            }
            if (s.status == dlcore::Status::Queued || s.status == dlcore::Status::Downloading ||
                s.status == dlcore::Status::Verifying) {
                any_pausable = true;
            }
            if (s.status == dlcore::Status::Completed) {
                any_completed = true;
            }
        }

        auto set_enabled = [menu](UINT id, bool on) {
            EnableMenuItem(menu, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED));
        };
        set_enabled(IDM_START, can_start);
        set_enabled(IDM_PAUSE, can_pause);
        set_enabled(IDM_TOGGLE_START, can_toggle);
        set_enabled(IDM_TASK_PROPERTIES, has_sel);
        set_enabled(IDM_OPEN_FILE, can_open_file);
        set_enabled(IDM_OPEN_FOLDER, has_sel);
        set_enabled(IDM_COPY_URL, has_sel);
        set_enabled(IDM_DELETE, has_sel);
        set_enabled(IDM_DELETE_WITH_FILE, has_sel);
        set_enabled(IDM_START_ALL, any_startable);
        set_enabled(IDM_PAUSE_ALL, any_pausable);
        set_enabled(IDM_CLEAR_COMPLETED, any_completed);

        const dlcore::TrafficMode mode = manager_.settings().traffic_mode;
        UINT checked_id = IDM_TRAFFIC_CUSTOM;
        switch (mode) {
            case dlcore::TrafficMode::Custom: checked_id = IDM_TRAFFIC_CUSTOM; break;
            case dlcore::TrafficMode::Low: checked_id = IDM_TRAFFIC_LOW; break;
            case dlcore::TrafficMode::Medium: checked_id = IDM_TRAFFIC_MEDIUM; break;
            case dlcore::TrafficMode::High: checked_id = IDM_TRAFFIC_HIGH; break;
        }
        CheckMenuRadioItem(menu, IDM_TRAFFIC_CUSTOM, IDM_TRAFFIC_HIGH, checked_id, MF_BYCOMMAND);
    }

    void add_tooltip(HWND target, StrKey tip_key) const {
        if (!tooltip_ || !target) return;
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(target);
        ti.lpszText = const_cast<LPWSTR>(I18n::tr(tip_key).data());
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }

    void update_tooltips() const {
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

    void create_children() {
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

        auto create_icon_btn = [this](const ButtonSpec& spec) {
            HWND b = CreateWindowExW(
                0, L"BUTTON", I18n::tr(spec.label).data(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                0, 0, 80, 30, hwnd_,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(spec.id)), hinst_, nullptr);
            apply_font(b, font_.get());
            SetWindowSubclass(b, &MainWindow::btn_subclass_proc, kToolbarBtnSubclassId,
                              reinterpret_cast<DWORD_PTR>(this));
            add_tooltip(b, spec.tip);
            buttons_.push_back(ButtonEntry{b, spec});
        };

        for (const auto& spec : kToolbarSpecs) {
            create_icon_btn(spec);
        }

        search_edit_ = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            0, 0, 220, 22, hwnd_, reinterpret_cast<HMENU>(IDC_SEARCH_EDIT), hinst_, nullptr);
        apply_font(search_edit_, font_.get());
        SendMessageW(
            search_edit_, EM_SETCUEBANNER, FALSE,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::SearchPlaceholder).data()));

        sidebar_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
                LBS_HASSTRINGS | WS_VSCROLL,
            0, 0, 196, 400, hwnd_, reinterpret_cast<HMENU>(IDC_SIDEBAR_LIST), hinst_, nullptr);
        apply_font(sidebar_, font_.get());
        SendMessageW(sidebar_, LB_SETITEMHEIGHT, 0, scale_px(32, dpi_));
        SetWindowSubclass(
            sidebar_, &MainWindow::sidebar_subclass_proc, kSidebarSubclassId,
            reinterpret_cast<DWORD_PTR>(this));
        populate_sidebar();

        list_view_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
            0, 0, 800, 400, hwnd_, reinterpret_cast<HMENU>(IDC_DOWNLOAD_LIST), hinst_, nullptr);
        apply_font(list_view_, font_.get());
        SetWindowTheme(list_view_, L"Explorer", nullptr);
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

        detail_name_ = CreateWindowExW(
            0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS | SS_NOPREFIX,
            0, 0, 400, 20, hwnd_, reinterpret_cast<HMENU>(IDC_DETAIL_NAME), hinst_, nullptr);
        apply_font(detail_name_, font_bold_.get());

        detail_url_ = CreateWindowExW(
            0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS | SS_NOPREFIX,
            0, 0, 400, 18, hwnd_, reinterpret_cast<HMENU>(IDC_DETAIL_URL), hinst_, nullptr);
        apply_font(detail_url_, font_small_.get());

        detail_meta_ = CreateWindowExW(
            0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS | SS_NOPREFIX,
            0, 0, 400, 18, hwnd_, reinterpret_cast<HMENU>(IDC_DETAIL_META), hinst_, nullptr);
        apply_font(detail_meta_, font_small_.get());

        for (const auto& spec : kDetailButtonSpecs) {
            create_icon_btn(spec);
        }

        HWND seg_hwnd = CreateWindowExW(
            0, SegmentBarControl::kClassName, L"",
            WS_CHILD | WS_VISIBLE,
            0, 0, 400, 20, hwnd_, reinterpret_cast<HMENU>(IDC_DETAIL_SEGBAR), hinst_, nullptr);
        seg_bar_.attach(seg_hwnd);
        seg_bar_hwnd_ = seg_hwnd;
        apply_font(seg_bar_hwnd_, font_small_.get());

        status_bar_ = CreateWindowExW(
            0, STATUSCLASSNAMEW, I18n::tr(StrKey::StatusHint).data(),
            WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_STATUS_BAR), hinst_, nullptr);
        apply_font(status_bar_, font_small_.get());
    }

    void apply_list_row_height() {
        if (!list_view_) return;
        list_row_iml_.reset(
            ImageList_Create(1, scale_px(28, dpi_), ILC_COLOR32, 1, 1));
        if (list_row_iml_) {
            ListView_SetImageList(list_view_, list_row_iml_.get(), LVSIL_SMALL);
        }
    }

    void populate_sidebar() {
        SendMessageW(sidebar_, LB_RESETCONTENT, 0, 0);
        for (int i = 0; i < FILTER_COUNT; ++i) {
            const auto& spec = kSidebarSpecs[static_cast<std::size_t>(i)];
            SendMessageW(
                sidebar_, LB_ADDSTRING, 0,
                reinterpret_cast<LPARAM>(I18n::tr(spec.key).data()));
        }
        SendMessageW(sidebar_, LB_SETCURSEL, active_filter_, 0);
    }

    void setup_columns() {
        while (ListView_DeleteColumn(list_view_, 0)) {}
        for (int i = 0; i < COL_COUNT; ++i) {
            const auto& spec = kColumnSpecs[static_cast<std::size_t>(i)];
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.cx = scale_px(spec.base_width, dpi_);
            col.pszText = const_cast<LPWSTR>(I18n::tr(spec.key).data());
            col.iSubItem = i;
            ListView_InsertColumn(list_view_, i, &col);
        }
        update_sort_header_arrows();
    }

    void update_sort_header_arrows() const {
        if (!list_view_) return;
        HWND hdr = ListView_GetHeader(list_view_);
        if (!hdr) return;
        for (int i = 0; i < COL_COUNT; ++i) {
            HDITEMW item{};
            item.mask = HDI_FORMAT;
            if (Header_GetItem(hdr, i, &item)) {
                item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
                if (i == sort_col_) {
                    item.fmt |= sort_asc_ ? HDF_SORTUP : HDF_SORTDOWN;
                }
                Header_SetItem(hdr, i, &item);
            }
        }
    }

    void update_language_texts() {
        SetWindowTextW(hwnd_, I18n::tr(StrKey::AppTitle).data());
        rebuild_menu_bar();

        for (const auto& btn : buttons_) {
            SetWindowTextW(btn.hwnd, I18n::tr(btn.spec.label).data());
            InvalidateRect(btn.hwnd, nullptr, FALSE);
        }
        update_tooltips();

        SendMessageW(
            search_edit_, EM_SETCUEBANNER, FALSE,
            reinterpret_cast<LPARAM>(I18n::tr(StrKey::SearchPlaceholder).data()));
        populate_sidebar();
        setup_columns();
        update_tray();
        compact_window_.refresh_language();
        layout();
        refresh_ui();
    }

    void rebuild_dpi_resources(UINT new_dpi, const RECT* suggested_rect) {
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

        for (const auto& btn : buttons_) {
            apply_font(btn.hwnd, font_.get());
        }
        apply_font(search_edit_, font_.get());
        apply_font(sidebar_, font_.get());
        apply_font(list_view_, font_.get());
        apply_font(detail_name_, font_bold_.get());
        apply_font(detail_url_, font_small_.get());
        apply_font(detail_meta_, font_small_.get());
        apply_font(seg_bar_hwnd_, font_small_.get());
        apply_font(status_bar_, font_small_.get());

        SendMessageW(sidebar_, LB_SETITEMHEIGHT, 0, scale_px(32, dpi_));
        apply_list_row_height();
        for (int i = 0; i < COL_COUNT; ++i) {
            ListView_SetColumnWidth(
                list_view_, i, scale_px(kColumnSpecs[static_cast<std::size_t>(i)].base_width, dpi_));
        }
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
        layout();
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    [[nodiscard]] int compute_button_width(HDC dc, const ButtonEntry& btn, bool toolbar) const noexcept {
        const std::wstring_view text = I18n::tr(btn.spec.label);
        const int text_w = measure_text_width(dc, font_.get(), text);
        const int icon_sz = toolbar ? scale_px(16, dpi_) : scale_px(14, dpi_);
        const int pad_x = toolbar ? scale_px(18, dpi_) : scale_px(14, dpi_);
        const int gap = scale_px(5, dpi_);
        const int min_w = toolbar ? scale_px(56, dpi_) : scale_px(76, dpi_);
        return std::max(min_w, pad_x + icon_sz + gap + text_w);
    }

    void layout() {
        if (!hwnd_ || !list_view_) return;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (w <= 0 || h <= 0) return;

        const int pad = scale_px(10, dpi_);
        const int tb_h = scale_px(32, dpi_);
        const int btn_gap = scale_px(5, dpi_);

        HDC dc = GetDC(hwnd_);
        int x = pad;
        for (const auto& btn : buttons_) {
            if (!btn.spec.is_toolbar) continue;
            const int bw = compute_button_width(dc, btn, true);
            MoveWindow(btn.hwnd, x, pad, bw, tb_h, TRUE);
            x += bw + btn_gap;
        }

        const int search_x = x + scale_px(4, dpi_);
        const int search_w = std::max(scale_px(140, dpi_), w - search_x - pad);
        search_box_rc_ = RECT{search_x, pad, search_x + search_w, pad + tb_h};
        const int icon_sz = scale_px(16, dpi_);
        search_icon_rc_ = RECT{
            search_box_rc_.left + scale_px(9, dpi_),
            search_box_rc_.top + (tb_h - icon_sz) / 2,
            search_box_rc_.left + scale_px(9, dpi_) + icon_sz,
            search_box_rc_.top + (tb_h - icon_sz) / 2 + icon_sz,
        };

        int edit_h = scale_px(18, dpi_);
        if (dc) {
            HGDIOBJ old_font = SelectObject(dc, font_.get());
            TEXTMETRICW tm{};
            if (GetTextMetricsW(dc, &tm)) {
                edit_h = std::clamp(
                    static_cast<int>(tm.tmHeight + scale_px(2, dpi_)),
                    scale_px(16, dpi_), tb_h - scale_px(6, dpi_));
            }
            SelectObject(dc, old_font);
        }
        const int edit_x = search_icon_rc_.right + scale_px(6, dpi_);
        const int edit_w = std::max(
            40, static_cast<int>(search_box_rc_.right) - edit_x - scale_px(8, dpi_));
        MoveWindow(
            search_edit_, edit_x, search_box_rc_.top + (tb_h - edit_h) / 2,
            edit_w, edit_h, TRUE);

        SendMessageW(status_bar_, WM_SIZE, 0, 0);
        RECT sb_rc{};
        GetWindowRect(status_bar_, &sb_rc);
        const int sb_h = std::max(scale_px(22, dpi_), static_cast<int>(sb_rc.bottom - sb_rc.top));
        update_status_bar_parts(w);

        const int detail_h = scale_px(98, dpi_);
        const int side_w = scale_px(196, dpi_);
        const int body_y = pad + tb_h + pad;
        const int body_h = std::max(scale_px(160, dpi_), h - body_y - sb_h - detail_h - pad * 2);

        MoveWindow(sidebar_, pad, body_y, side_w, body_h + pad + detail_h, TRUE);

        const int right_x = pad + side_w + pad;
        const int right_w = std::max(scale_px(200, dpi_), w - right_x - pad);
        MoveWindow(list_view_, right_x, body_y, right_w, body_h, TRUE);

        const int dy = body_y + body_h + pad;
        detail_card_rc_ = RECT{right_x, dy, right_x + right_w, dy + detail_h};
        const int in_pad = scale_px(12, dpi_);

        std::vector<int> detail_btn_widths;
        int total_detail_btns_w = 0;
        for (const auto& btn : buttons_) {
            if (btn.spec.is_toolbar) continue;
            const int bw = compute_button_width(dc, btn, false);
            detail_btn_widths.push_back(bw);
            total_detail_btns_w += bw;
        }
        if (dc) ReleaseDC(hwnd_, dc);

        if (detail_btn_widths.size() > 1) {
            total_detail_btns_w += static_cast<int>(detail_btn_widths.size() - 1) * scale_px(6, dpi_);
        }

        const int detail_btn_h = scale_px(26, dpi_);
        int bx = detail_card_rc_.right - in_pad - total_detail_btns_w;
        const int by = detail_card_rc_.top + scale_px(9, dpi_);
        std::size_t db_idx = 0;
        for (const auto& btn : buttons_) {
            if (btn.spec.is_toolbar) continue;
            const int bw = detail_btn_widths[db_idx++];
            MoveWindow(btn.hwnd, bx, by, bw, detail_btn_h, TRUE);
            bx += bw + scale_px(6, dpi_);
        }

        const int info_w = std::max(
            scale_px(120, dpi_),
            static_cast<int>(detail_card_rc_.right - detail_card_rc_.left) -
                in_pad * 2 - total_detail_btns_w - scale_px(12, dpi_));
        MoveWindow(detail_name_, detail_card_rc_.left + in_pad, dy + scale_px(8, dpi_), info_w, scale_px(20, dpi_), TRUE);
        MoveWindow(detail_url_, detail_card_rc_.left + in_pad, dy + scale_px(29, dpi_), info_w, scale_px(18, dpi_), TRUE);
        MoveWindow(detail_meta_, detail_card_rc_.left + in_pad, dy + scale_px(49, dpi_), right_w - in_pad * 2, scale_px(18, dpi_), TRUE);
        MoveWindow(seg_bar_hwnd_, detail_card_rc_.left + in_pad, dy + scale_px(70, dpi_), right_w - in_pad * 2, scale_px(20, dpi_), TRUE);

        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void update_status_bar_parts(int client_w) const {
        if (!status_bar_ || client_w <= 0) return;
        const int p3_w = scale_px(160, dpi_);
        const int p2_w = scale_px(170, dpi_);
        const int p1_w = scale_px(160, dpi_);
        const int edge3 = std::max(scale_px(120, dpi_), client_w - p3_w);
        const int edge2 = std::max(scale_px(120, dpi_), edge3 - p2_w);
        const int edge1 = std::max(scale_px(120, dpi_), edge2 - p1_w);
        int parts[4] = {edge1, edge2, edge3, -1};
        SendMessageW(status_bar_, SB_SETPARTS, 4, reinterpret_cast<LPARAM>(parts));
    }

    void sort_visible() {
        if (sort_col_ < 0 || sort_col_ >= COL_COUNT) return;
        std::sort(visible_.begin(), visible_.end(), [this](const dlcore::Snapshot& a, const dlcore::Snapshot& b) {
            int cmp = 0;
            switch (sort_col_) {
                case COL_NAME: {
                    const std::string la = dlcore::to_lower_ascii(a.name);
                    const std::string lb = dlcore::to_lower_ascii(b.name);
                    if (la < lb) cmp = -1;
                    else if (la > lb) cmp = 1;
                    break;
                }
                case COL_SIZE: {
                    const std::uint64_t sa = a.total.value_or(a.downloaded);
                    const std::uint64_t sb = b.total.value_or(b.downloaded);
                    if (sa < sb) cmp = -1;
                    else if (sa > sb) cmp = 1;
                    break;
                }
                case COL_PROGRESS: {
                    const float pa = progress_fraction(a);
                    const float pb = progress_fraction(b);
                    if (pa < pb) cmp = -1;
                    else if (pa > pb) cmp = 1;
                    break;
                }
                case COL_SPEED: {
                    if (a.speed < b.speed) cmp = -1;
                    else if (a.speed > b.speed) cmp = 1;
                    break;
                }
                case COL_ETA: {
                    const std::uint64_t ea = a.eta.value_or(std::numeric_limits<std::uint64_t>::max());
                    const std::uint64_t eb = b.eta.value_or(std::numeric_limits<std::uint64_t>::max());
                    if (ea < eb) cmp = -1;
                    else if (ea > eb) cmp = 1;
                    break;
                }
                case COL_STATUS: {
                    const int sa = static_cast<int>(a.status);
                    const int sb = static_cast<int>(b.status);
                    if (sa < sb) cmp = -1;
                    else if (sa > sb) cmp = 1;
                    break;
                }
                case COL_INTEGRITY: {
                    const int va = verify_sort_rank(a.verification);
                    const int vb = verify_sort_rank(b.verification);
                    if (va < vb) cmp = -1;
                    else if (va > vb) cmp = 1;
                    break;
                }
            }
            if (cmp == 0) {
                if (a.id < b.id) cmp = -1;
                else if (a.id > b.id) cmp = 1;
            }
            return sort_asc_ ? (cmp < 0) : (cmp > 0);
        });
    }

    void refresh_ui() {
        refresh_pending_.store(false, std::memory_order_release);

        std::optional<std::uint64_t> prev_sel_id;
        const int prev_sel_row = ListView_GetNextItem(list_view_, -1, LVNI_SELECTED);
        if (prev_sel_row >= 0 && static_cast<std::size_t>(prev_sel_row) < visible_.size()) {
            prev_sel_id = visible_[static_cast<std::size_t>(prev_sel_row)].id;
        }

        all_snaps_ = manager_.snapshots();

        std::array<std::size_t, FILTER_COUNT> next_counts{};
        next_counts[FILTER_ALL] = all_snaps_.size();

        wchar_t qbuf[256]{};
        GetWindowTextW(search_edit_, qbuf, ARRAYSIZE(qbuf));
        const std::string query = dlcore::to_lower_ascii(wide_to_utf8(qbuf));

        visible_.clear();
        double total_speed = 0.0;
        std::size_t active_count = 0;

        for (const auto& s : all_snaps_) {
            total_speed += s.speed;
            const bool is_active =
                (s.status == dlcore::Status::Queued ||
                 s.status == dlcore::Status::Downloading ||
                 s.status == dlcore::Status::Verifying);
            if (is_active) {
                ++active_count;
                ++next_counts[FILTER_ACTIVE];
            } else if (s.status == dlcore::Status::Completed) {
                ++next_counts[FILTER_COMPLETED];
            }
            const int cat_idx = dlcore::category_index(s.category);
            if (cat_idx >= 0 && FILTER_VIDEO + cat_idx < FILTER_COUNT) {
                ++next_counts[static_cast<std::size_t>(FILTER_VIDEO + cat_idx)];
            }

            bool match_filter = true;
            if (active_filter_ == FILTER_ACTIVE) {
                match_filter = is_active;
            } else if (active_filter_ == FILTER_COMPLETED) {
                match_filter = (s.status == dlcore::Status::Completed);
            } else if (active_filter_ >= FILTER_VIDEO) {
                match_filter = (cat_idx == (active_filter_ - FILTER_VIDEO));
            }
            if (!match_filter) continue;

            if (!query.empty()) {
                const std::string nl = dlcore::to_lower_ascii(s.name);
                const std::string ul = dlcore::to_lower_ascii(s.url);
                if (nl.find(query) == std::string::npos && ul.find(query) == std::string::npos) {
                    continue;
                }
            }
            visible_.push_back(s);
        }

        sort_visible();

        if (next_counts != filter_counts_) {
            filter_counts_ = next_counts;
            InvalidateRect(sidebar_, nullptr, FALSE);
        }

        suppress_sel_notify_ = true;
        ListView_SetItemCountEx(
            list_view_, static_cast<int>(visible_.size()),
            LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);

        int new_sel_row = -1;
        if (prev_sel_id) {
            for (std::size_t i = 0; i < visible_.size(); ++i) {
                if (visible_[i].id == *prev_sel_id) {
                    new_sel_row = static_cast<int>(i);
                    break;
                }
            }
        }
        if (new_sel_row != prev_sel_row) {
            if (prev_sel_row >= 0 && static_cast<std::size_t>(prev_sel_row) < visible_.size()) {
                ListView_SetItemState(list_view_, prev_sel_row, 0, LVIS_SELECTED | LVIS_FOCUSED);
            }
            if (new_sel_row >= 0) {
                ListView_SetItemState(
                    list_view_, new_sel_row, LVIS_SELECTED | LVIS_FOCUSED,
                    LVIS_SELECTED | LVIS_FOCUSED);
            }
        }
        suppress_sel_notify_ = false;

        InvalidateRect(list_view_, nullptr, FALSE);
        update_detail_panel();
        update_button_states();
        update_status_bar(active_count, total_speed);

        if (compact_window_.is_visible()) {
            compact_window_.update_from_snapshots(all_snaps_);
        }
    }

    [[nodiscard]] const dlcore::Snapshot* selected_snapshot() const noexcept {
        if (!list_view_) return nullptr;
        const int idx = ListView_GetNextItem(list_view_, -1, LVNI_SELECTED);
        if (idx >= 0 && static_cast<std::size_t>(idx) < visible_.size()) {
            return &visible_[static_cast<std::size_t>(idx)];
        }
        return nullptr;
    }

    void update_button_states() {
        const auto* sel = selected_snapshot();
        const bool has_sel = (sel != nullptr);
        const bool can_start = has_sel &&
                               (sel->status == dlcore::Status::Paused ||
                                sel->status == dlcore::Status::Error);
        const bool can_pause = has_sel &&
                               (sel->status == dlcore::Status::Queued ||
                                sel->status == dlcore::Status::Downloading ||
                                sel->status == dlcore::Status::Verifying);

        bool any_startable = false;
        bool any_pausable = false;
        bool any_completed = false;
        for (const auto& s : all_snaps_) {
            if (s.status == dlcore::Status::Paused || s.status == dlcore::Status::Error) {
                any_startable = true;
            }
            if (s.status == dlcore::Status::Queued || s.status == dlcore::Status::Downloading ||
                s.status == dlcore::Status::Verifying) {
                any_pausable = true;
            }
            if (s.status == dlcore::Status::Completed) {
                any_completed = true;
            }
        }

        for (const auto& btn : buttons_) {
            bool enabled = true;
            switch (btn.spec.id) {
                case IDC_BTN_START: enabled = can_start; break;
                case IDC_BTN_PAUSE: enabled = can_pause; break;
                case IDC_BTN_START_ALL: enabled = any_startable; break;
                case IDC_BTN_PAUSE_ALL: enabled = any_pausable; break;
                case IDC_BTN_DELETE: enabled = has_sel; break;
                case IDC_BTN_CLEAR: enabled = any_completed; break;
                case IDC_BTN_DETAIL_PROPS:
                case IDC_BTN_DETAIL_FOLDER:
                case IDC_BTN_DETAIL_COPY_URL:
                    enabled = has_sel;
                    break;
                default:
                    enabled = true;
                    break;
            }
            if (static_cast<bool>(IsWindowEnabled(btn.hwnd)) != enabled) {
                EnableWindow(btn.hwnd, enabled ? TRUE : FALSE);
                InvalidateRect(btn.hwnd, nullptr, FALSE);
            }
        }
    }

    void update_detail_panel() {
        const auto* s = selected_snapshot();
        if (!s) {
            detail_has_error_ = false;
            SetWindowTextW(detail_name_, I18n::tr(StrKey::DetailEmpty).data());
            SetWindowTextW(detail_url_, L"");
            SetWindowTextW(detail_meta_, L"");
            seg_bar_.set_data({}, theme::kAccent, {});
            return;
        }

        SetWindowTextW(detail_name_, utf8_to_wide(s->name).c_str());
        SetWindowTextW(detail_url_, utf8_to_wide(s->url).c_str());

        std::wostringstream meta;
        meta << utf8_to_wide(dlcore::human_size(s->downloaded));
        if (s->total) {
            meta << L" / " << utf8_to_wide(dlcore::human_size(*s->total));
        }
        if (s->speed > 1.0) {
            meta << L" · " << utf8_to_wide(dlcore::human_size(static_cast<std::uint64_t>(s->speed)) + "/s");
        }
        meta << L" · " << I18n::tr(StrKey::DetailConnsLabel) << L": "
             << s->active_connections << L"/" << s->connections;
        meta << L" · " << I18n::tr(StrKey::DetailPriorityLabel) << L": "
             << priority_label(s->priority);
        meta << L" · " << I18n::tr(StrKey::DetailLimitLabel) << L": ";
        if (s->speed_limit > 0) {
            meta << utf8_to_wide(dlcore::human_size(s->speed_limit)) << L"/s";
        } else {
            meta << I18n::tr(StrKey::DetailUnlimited);
        }
        detail_has_error_ = s->error.has_value() && !s->error->empty();
        if (detail_has_error_) {
            meta << L" · " << utf8_to_wide(*s->error);
        }
        SetWindowTextW(detail_meta_, meta.str().c_str());

        std::vector<SegmentSlice> slices;
        if (s->status == dlcore::Status::Verifying) {
            slices.push_back(SegmentSlice{0.0f, 1.0f, std::clamp(s->verify_progress, 0.0f, 1.0f)});
        } else if (s->total && *s->total > 0) {
            if (!s->segments.empty()) {
                const float tot = static_cast<float>(*s->total);
                for (const auto& [st, pos, end] : s->segments) {
                    const float x = static_cast<float>(st) / tot;
                    const float w = static_cast<float>(end > st ? (end - st) : 0) / tot;
                    const float d = (end > st)
                                        ? static_cast<float>(pos > st ? (pos - st) : 0) /
                                              static_cast<float>(end - st)
                                        : 0.0f;
                    slices.push_back(SegmentSlice{x, w, d});
                }
            } else {
                slices.push_back(SegmentSlice{0.0f, 1.0f, progress_fraction(*s)});
            }
        } else if (s->status == dlcore::Status::Completed) {
            slices.push_back(SegmentSlice{0.0f, 1.0f, 1.0f});
        }

        const std::wstring overlay = format_progress_label(*s) + L" · " + status_label(s->status);
        seg_bar_.set_data(std::move(slices), theme::status_color(s->status), overlay);
    }

    void update_status_bar(std::size_t active_count, double total_speed_bps) {
        if (!status_bar_) return;
        std::wstring part0;
        if (const auto* s = selected_snapshot()) {
            part0 = utf8_to_wide(s->name) + L" · " + status_label(s->status);
            if (s->verification) {
                part0 += L" · " + verify_label(s->verification);
            }
        } else {
            part0 = std::wstring(I18n::tr(StrKey::StatusHint));
        }

        const std::wstring part1 = format_two_counts(
            I18n::tr(StrKey::StatusActiveTotal), active_count, all_snaps_.size());

        const std::wstring part2 =
            std::wstring(I18n::tr(StrKey::StatusTrafficMode)) +
            std::wstring(traffic_mode_label(manager_.settings().traffic_mode));

        const std::wstring part3 =
            std::wstring(I18n::tr(StrKey::StatusTotalSpeed)) +
            utf8_to_wide(dlcore::human_size(static_cast<std::uint64_t>(std::max(0.0, total_speed_bps)))) +
            L"/s";

        SendMessageW(status_bar_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(part0.c_str()));
        SendMessageW(status_bar_, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(part1.c_str()));
        SendMessageW(status_bar_, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(part2.c_str()));
        SendMessageW(status_bar_, SB_SETTEXTW, 3, reinterpret_cast<LPARAM>(part3.c_str()));
    }

    void open_add_dialog(const std::wstring& prefill = {}, HWND owner_override = nullptr) {
        HWND dlg_owner = owner_override ? owner_override : hwnd_;
        auto batch = show_add_download_dialog(dlg_owner, hinst_, icons_, manager_.settings(), prefill);
        if (!batch) return;

        std::vector<std::string> errors;
        for (auto& item : batch->items) {
            auto res = manager_.try_add(std::move(item));
            if (!res) {
                errors.push_back(res.error());
            }
        }
        refresh_ui();

        if (!errors.empty()) {
            std::wstring msg(I18n::tr(StrKey::AddErrAddFailed));
            msg += L"\n\n";
            for (std::size_t i = 0; i < std::min<std::size_t>(errors.size(), 5); ++i) {
                msg += L"• " + utf8_to_wide(errors[i]) + L"\n";
            }
            MessageBoxW(dlg_owner, msg.c_str(), I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONWARNING);
        }
    }

    void import_queue_from_path(const std::filesystem::path& path) {
        const auto text = read_text_file(path);
        if (!text) {
            MessageBoxW(
                hwnd_, I18n::tr(StrKey::ImportErrorTitle).data(),
                I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONERROR);
            return;
        }
        auto res = manager_.import_queue(*text, true);
        if (!res) {
            MessageBoxW(
                hwnd_, utf8_to_wide(res.error()).c_str(),
                I18n::tr(StrKey::ImportErrorTitle).data(), MB_OK | MB_ICONERROR);
            return;
        }
        const std::wstring msg = format_two_counts(
            I18n::tr(StrKey::ImportSuccessFmt),
            res.value().added.size(), res.value().skipped.size());
        refresh_ui();
        MessageBoxW(hwnd_, msg.c_str(), I18n::tr(StrKey::InfoTitle).data(), MB_OK | MB_ICONINFORMATION);
    }

    void handle_import_queue() {
        const auto chosen = pick_open_file_dialog(
            hwnd_, I18n::tr(StrKey::ImportQueueTitle), I18n::tr(StrKey::QueueFileFilter),
            manager_.settings().download_dir);
        if (!chosen) return;
        import_queue_from_path(*chosen);
    }

    void handle_export_queue() {
        const auto chosen = pick_save_file_dialog(
            hwnd_, I18n::tr(StrKey::ExportQueueTitle), I18n::tr(StrKey::QueueFileFilter),
            L"json", L"queue.json", manager_.settings().download_dir);
        if (!chosen) return;

        const std::string payload = manager_.export_queue();
        if (write_text_file(*chosen, payload)) {
            MessageBoxW(
                hwnd_, I18n::tr(StrKey::ExportSuccessMsg).data(),
                I18n::tr(StrKey::InfoTitle).data(), MB_OK | MB_ICONINFORMATION);
        } else {
            MessageBoxW(
                hwnd_, I18n::tr(StrKey::ExportErrorMsg).data(),
                I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONERROR);
        }
    }

    void handle_dropped_files(const std::vector<std::filesystem::path>& paths) {
        if (paths.empty()) return;

        std::vector<std::filesystem::path> json_files;
        std::vector<std::wstring> prefill_lines;

        for (const auto& p : paths) {
            const std::string ext = lowercase_extension(p);
            if (ext == ".json") {
                json_files.push_back(p);
            } else if (ext == ".txt") {
                if (const auto content = read_text_file(p)) {
                    for (const auto& u : extract_urls_from_txt(*content)) {
                        prefill_lines.push_back(utf8_to_wide(u));
                    }
                }
            } else if (ext == ".url") {
                if (const auto content = read_text_file(p)) {
                    if (const auto u = extract_url_from_ini(*content)) {
                        prefill_lines.push_back(utf8_to_wide(*u));
                    }
                }
            } else {
                prefill_lines.push_back(p.wstring());
            }
        }

        if (!json_files.empty()) {
            const int choice = MessageBoxW(
                hwnd_, I18n::tr(StrKey::DropImportConfirm).data(),
                I18n::tr(StrKey::ImportQueueTitle).data(), MB_YESNO | MB_ICONQUESTION);
            if (choice == IDYES) {
                for (const auto& jf : json_files) {
                    import_queue_from_path(jf);
                }
            }
        }

        if (!prefill_lines.empty()) {
            std::wstring combined;
            for (std::size_t i = 0; i < prefill_lines.size(); ++i) {
                if (i > 0) combined += L"\r\n";
                combined += prefill_lines[i];
            }
            HWND owner = compact_window_.is_visible() ? compact_window_.hwnd() : hwnd_;
            open_add_dialog(combined, owner);
        }
    }

    void sync_clipboard_listener(bool seed_existing = false) {
        if (!hwnd_) return;
        const bool want = manager_.settings().watch_clipboard;
        if (want && !clipboard_listening_) {
            if (seed_existing) {
                const std::string current = dlcore::trim_ascii(wide_to_utf8(read_clipboard_text(hwnd_)));
                if (dlcore::looks_like_url(current)) {
                    last_clipboard_url_ = current;
                }
            }
            if (AddClipboardFormatListener(hwnd_)) {
                clipboard_listening_ = true;
            }
        } else if (!want && clipboard_listening_) {
            RemoveClipboardFormatListener(hwnd_);
            clipboard_listening_ = false;
        }
    }

    void handle_clipboard_update() {
        const auto cfg = manager_.settings();
        if (!cfg.watch_clipboard || clipboard_prompt_open_) return;

        const std::string candidate = dlcore::trim_ascii(wide_to_utf8(read_clipboard_text(hwnd_)));
        if (candidate.empty() || !dlcore::looks_like_url(candidate) ||
            !dlcore::validate_source(candidate).is_ok()) {
            return;
        }
        if (candidate == last_clipboard_url_) return;
        last_clipboard_url_ = candidate;

        if (cfg.clipboard_auto_download) {
            dlcore::NewDownload nd;
            nd.url = candidate;
            nd.unique = true;
            nd.start = true;
            (void)manager_.try_add(std::move(nd));
            refresh_ui();
            return;
        }

        clipboard_prompt_open_ = true;
        const std::wstring body = format_single_string(
            I18n::tr(StrKey::ClipboardPromptBody), utf8_to_wide(candidate));
        const int res = MessageBoxW(
            hwnd_, body.c_str(), I18n::tr(StrKey::ClipboardPromptTitle).data(),
            MB_YESNO | MB_ICONQUESTION);
        clipboard_prompt_open_ = false;

        if (res == IDYES) {
            dlcore::NewDownload nd;
            nd.url = candidate;
            nd.unique = true;
            nd.start = true;
            auto added = manager_.try_add(std::move(nd));
            refresh_ui();
            if (!added) {
                MessageBoxW(
                    hwnd_, utf8_to_wide(added.error()).c_str(),
                    I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONWARNING);
            }
        }
    }

    void toggle_compact_window() {
        if (compact_window_.is_visible()) {
            compact_window_.hide();
            ShowWindow(hwnd_, SW_SHOW);
            if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
            SetForegroundWindow(hwnd_);
        } else {
            ShowWindow(hwnd_, SW_HIDE);
            compact_window_.update_from_snapshots(all_snaps_);
            compact_window_.show();
        }
    }

    // Starts, restarts or stops the Remote Control HTTP API to match settings.
    // `interactive` reports a start failure to the user (after a settings save).
    void sync_remote_server(bool interactive) {
        const dlcore::RemoteSettings wanted = manager_.settings().remote;
        if (!wanted.enabled) {
            remote_.reset();
            remote_active_.reset();
            return;
        }
        if (remote_ && remote_active_ && remote_active_->bind == wanted.bind &&
            remote_active_->token == wanted.token) {
            return;
        }
        remote_.reset();
        remote_active_.reset();
        auto started = dlcore::RemoteServer::start(manager_, wanted);
        if (!started) {
            if (interactive) {
                const std::wstring msg = std::wstring(I18n::tr(StrKey::RemoteStartFailed)) +
                                         utf8_to_wide(started.error());
                MessageBoxW(hwnd_, msg.c_str(), I18n::tr(StrKey::ErrTitle).data(),
                            MB_OK | MB_ICONWARNING);
            }
            return;
        }
        remote_ = std::move(started.value());
        remote_active_ = wanted;
    }

    void set_traffic_mode(dlcore::TrafficMode mode) {
        auto s = manager_.settings();
        s.traffic_mode = mode;
        (void)manager_.set_settings(std::move(s));
        refresh_ui();
    }

    void delete_selected(bool delete_file) {
        const auto* s = selected_snapshot();
        if (!s) return;
        const std::uint64_t target_id = s->id;
        const StrKey msg_key = delete_file ? StrKey::ConfirmDeleteWithFile : StrKey::ConfirmDeleteTask;
        const UINT icon = delete_file ? MB_ICONWARNING : MB_ICONQUESTION;
        if (MessageBoxW(
                hwnd_, I18n::tr(msg_key).data(),
                I18n::tr(StrKey::ConfirmTitle).data(), MB_YESNO | icon) == IDYES) {
            manager_.remove(target_id, delete_file);
            refresh_ui();
        }
    }

    void handle_command(WORD id) {
        switch (id) {
            case IDC_BTN_ADD:
            case IDM_ADD:
                open_add_dialog();
                break;
            case IDM_PASTE_ADD:
                open_add_dialog(read_clipboard_text(hwnd_));
                break;
            case IDM_IMPORT_QUEUE:
                handle_import_queue();
                break;
            case IDM_EXPORT_QUEUE:
                handle_export_queue();
                break;
            case IDC_BTN_START:
            case IDM_START:
                if (const auto* s = selected_snapshot()) {
                    manager_.start(s->id);
                    refresh_ui();
                }
                break;
            case IDC_BTN_PAUSE:
            case IDM_PAUSE:
                if (const auto* s = selected_snapshot()) {
                    manager_.pause(s->id);
                    refresh_ui();
                }
                break;
            case IDM_TOGGLE_START:
                if (const auto* s = selected_snapshot()) {
                    if (s->status == dlcore::Status::Downloading ||
                        s->status == dlcore::Status::Queued ||
                        s->status == dlcore::Status::Verifying) {
                        manager_.pause(s->id);
                    } else if (s->status == dlcore::Status::Paused ||
                               s->status == dlcore::Status::Error) {
                        manager_.start(s->id);
                    }
                    refresh_ui();
                }
                break;
            case IDC_BTN_START_ALL:
            case IDM_START_ALL:
                manager_.start_all();
                refresh_ui();
                break;
            case IDC_BTN_PAUSE_ALL:
            case IDM_PAUSE_ALL:
                manager_.pause_all();
                refresh_ui();
                break;
            case IDC_BTN_DELETE:
            case IDM_DELETE:
                delete_selected(false);
                break;
            case IDM_DELETE_WITH_FILE:
                delete_selected(true);
                break;
            case IDC_BTN_CLEAR:
            case IDM_CLEAR_COMPLETED:
                manager_.clear_completed();
                refresh_ui();
                break;
            case IDC_BTN_SETTINGS:
            case IDM_SETTINGS:
                if (show_settings_dialog(hwnd_, hinst_, icons_, manager_, state_dir_)) {
                    sync_clipboard_listener(true);
                    sync_remote_server(true);
                    update_language_texts();
                }
                break;
            case IDC_BTN_DETAIL_PROPS:
            case IDM_TASK_PROPERTIES:
                if (const auto* s = selected_snapshot()) {
                    if (show_task_properties_dialog(hwnd_, hinst_, icons_, manager_, s->id)) {
                        refresh_ui();
                    }
                }
                break;
            case IDM_OPEN_FILE:
                if (const auto* s = selected_snapshot()) {
                    if (!open_file_shell(s->path)) {
                        (void)reveal_in_explorer(s->path);
                    }
                }
                break;
            case IDC_BTN_DETAIL_FOLDER:
            case IDM_OPEN_FOLDER:
                if (const auto* s = selected_snapshot()) {
                    (void)reveal_in_explorer(s->path);
                }
                break;
            case IDC_BTN_DETAIL_COPY_URL:
            case IDM_COPY_URL:
                if (const auto* s = selected_snapshot()) {
                    last_clipboard_url_ = s->url;
                    (void)copy_text_to_clipboard(hwnd_, utf8_to_wide(s->url));
                }
                break;
            case IDM_TRAFFIC_CUSTOM:
                set_traffic_mode(dlcore::TrafficMode::Custom);
                break;
            case IDM_TRAFFIC_LOW:
                set_traffic_mode(dlcore::TrafficMode::Low);
                break;
            case IDM_TRAFFIC_MEDIUM:
                set_traffic_mode(dlcore::TrafficMode::Medium);
                break;
            case IDM_TRAFFIC_HIGH:
                set_traffic_mode(dlcore::TrafficMode::High);
                break;
            case IDM_REGISTER_BROWSER: {
                wchar_t exe_path[MAX_PATH]{};
                GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
                const auto host_path =
                    std::filesystem::path(exe_path).parent_path() / "downloader-host.exe";
                auto res = dlcore::browser::register_native_host(state_dir_, host_path);
                if (res) {
                    MessageBoxW(
                        hwnd_, I18n::tr(StrKey::SettingsRegisterSuccess).data(),
                        I18n::tr(StrKey::InfoTitle).data(), MB_OK | MB_ICONINFORMATION);
                } else {
                    const std::wstring err =
                        std::wstring(I18n::tr(StrKey::SettingsRegisterFail)) +
                        utf8_to_wide(res.error());
                    MessageBoxW(
                        hwnd_, err.c_str(), I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONERROR);
                }
                break;
            }
            case IDM_UNREGISTER_BROWSER: {
                auto res = dlcore::browser::unregister_native_host(state_dir_);
                if (res) {
                    MessageBoxW(
                        hwnd_, I18n::tr(StrKey::SettingsUnregisterSuccess).data(),
                        I18n::tr(StrKey::InfoTitle).data(), MB_OK | MB_ICONINFORMATION);
                } else {
                    const std::wstring err =
                        std::wstring(I18n::tr(StrKey::SettingsUnregisterFail)) +
                        utf8_to_wide(res.error());
                    MessageBoxW(
                        hwnd_, err.c_str(), I18n::tr(StrKey::ErrTitle).data(), MB_OK | MB_ICONERROR);
                }
                break;
            }
            case IDC_BTN_COMPACT:
            case IDM_COMPACT:
            case IDM_TRAY_COMPACT:
                toggle_compact_window();
                break;
            case IDC_BTN_LANG:
            case IDM_TOGGLE_LANG: {
                I18n::toggle();
                auto s = manager_.settings();
                s.language = std::string(I18n::to_code(I18n::current()));
                (void)manager_.set_settings(std::move(s));
                update_language_texts();
                break;
            }
            case IDM_FOCUS_SEARCH:
                SetFocus(search_edit_);
                SendMessageW(search_edit_, EM_SETSEL, 0, -1);
                break;
            case IDM_MINIMIZE_TRAY:
                ShowWindow(hwnd_, SW_HIDE);
                break;
            case IDM_TRAY_RESTORE:
                restore_from_compact_or_tray();
                break;
            case IDM_ABOUT:
                show_about_dialog(hwnd_, hinst_, icons_);
                break;
            case IDM_TRAY_EXIT:
            case IDM_EXIT:
                DestroyWindow(hwnd_);
                break;
            default:
                break;
        }
    }

    void draw_icon_button(const DRAWITEMSTRUCT& dis, const ButtonEntry& btn) {
        const RECT rc = dis.rcItem;
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (w <= 0 || h <= 0) return;

        UniqueDc mem_dc(CreateCompatibleDC(dis.hDC));
        UniqueBitmap mem_bmp(CreateCompatibleBitmap(dis.hDC, w, h));
        if (!mem_dc || !mem_bmp) return;
        HGDIOBJ old_bmp = SelectObject(mem_dc.get(), mem_bmp.get());

        const RECT local_rc{0, 0, w, h};
        const COLORREF outer_bg = btn.spec.is_toolbar ? theme::kBgWindow : theme::kBgSurface;
        {
            UniqueBrush outer_br(CreateSolidBrush(outer_bg));
            FillRect(mem_dc.get(), &local_rc, outer_br.get());
        }

        const bool disabled = (dis.itemState & ODS_DISABLED) != 0;
        const bool pressed = (dis.itemState & ODS_SELECTED) != 0;
        const bool hovered = (!disabled && dis.hwndItem == hovered_btn_);
        const bool focused = (dis.itemState & ODS_FOCUS) != 0;

        COLORREF fill = theme::kBgSurface;
        COLORREF border = theme::kBorder;
        if (disabled) {
            fill = btn.spec.is_toolbar ? theme::kBgWindow : theme::kBgSurface;
            border = theme::kBorder;
        } else if (pressed) {
            fill = theme::kBgPressed;
            border = theme::kBorderFocus;
        } else if (hovered) {
            fill = theme::kBgHover;
            border = theme::kBorderFocus;
        } else if (focused) {
            border = theme::kBorderFocus;
        }

        const int rad = scale_px(6, dpi_);
        theme::draw_rounded_rect(mem_dc.get(), local_rc, rad, fill, border, 1);

        const int pad_x = btn.spec.is_toolbar ? scale_px(9, dpi_) : scale_px(7, dpi_);
        const int icon_sz = btn.spec.is_toolbar ? scale_px(16, dpi_) : scale_px(14, dpi_);
        const RECT icon_rc{
            pad_x,
            (h - icon_sz) / 2,
            pad_x + icon_sz,
            (h - icon_sz) / 2 + icon_sz,
        };
        const std::optional<COLORREF> tint =
            disabled ? std::optional<COLORREF>(theme::kTextDisabled) : std::nullopt;
        const std::uint8_t alpha = disabled ? 150 : 255;
        icons_.draw(mem_dc.get(), btn.spec.icon, icon_rc, tint, alpha);

        const std::wstring_view label = I18n::tr(btn.spec.label);
        RECT text_rc{
            icon_rc.right + scale_px(5, dpi_),
            0,
            w - scale_px(6, dpi_),
            h,
        };
        HGDIOBJ old_font = font_ ? SelectObject(mem_dc.get(), font_.get()) : nullptr;
        SetBkMode(mem_dc.get(), TRANSPARENT);
        SetTextColor(mem_dc.get(), disabled ? theme::kTextDisabled : theme::kTextPrimary);
        DrawTextW(
            mem_dc.get(), label.data(), static_cast<int>(label.size()), &text_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (old_font) SelectObject(mem_dc.get(), old_font);

        BitBlt(dis.hDC, rc.left, rc.top, w, h, mem_dc.get(), 0, 0, SRCCOPY);
        SelectObject(mem_dc.get(), old_bmp);
    }

    void draw_sidebar_item(const DRAWITEMSTRUCT& dis) {
        if (dis.itemID == static_cast<UINT>(-1) || dis.itemID >= FILTER_COUNT) return;
        const RECT rc = dis.rcItem;
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        if (w <= 0 || h <= 0) return;

        UniqueDc mem_dc(CreateCompatibleDC(dis.hDC));
        UniqueBitmap mem_bmp(CreateCompatibleBitmap(dis.hDC, w, h));
        if (!mem_dc || !mem_bmp) return;
        HGDIOBJ old_bmp = SelectObject(mem_dc.get(), mem_bmp.get());

        const int idx = static_cast<int>(dis.itemID);
        const bool selected = (dis.itemState & ODS_SELECTED) != 0;
        const bool hovered = (idx == hovered_sidebar_idx_);

        const COLORREF row_bg = selected ? theme::kBgSelected
                                         : (hovered ? theme::kBgHover : theme::kBgSidebar);
        const RECT local_rc{0, 0, w, h};
        {
            UniqueBrush bg_br(CreateSolidBrush(row_bg));
            FillRect(mem_dc.get(), &local_rc, bg_br.get());
        }

        if (selected) {
            const RECT bar_rc{0, scale_px(5, dpi_), scale_px(3, dpi_), h - scale_px(5, dpi_)};
            theme::fill_rounded_rect(mem_dc.get(), bar_rc, scale_px(2, dpi_), theme::kAccent);
        }

        if (idx == FILTER_COMPLETED) {
            UniquePen sep_pen(CreatePen(PS_SOLID, 1, theme::kBorder));
            HGDIOBJ old_pen = SelectObject(mem_dc.get(), sep_pen.get());
            MoveToEx(mem_dc.get(), scale_px(10, dpi_), h - 1, nullptr);
            LineTo(mem_dc.get(), w - scale_px(10, dpi_), h - 1);
            SelectObject(mem_dc.get(), old_pen);
        }

        const auto& spec = kSidebarSpecs[static_cast<std::size_t>(idx)];
        const int icon_sz = scale_px(17, dpi_);
        const RECT icon_rc{
            scale_px(12, dpi_),
            (h - icon_sz) / 2,
            scale_px(12, dpi_) + icon_sz,
            (h - icon_sz) / 2 + icon_sz,
        };
        icons_.draw(mem_dc.get(), spec.icon, icon_rc);

        const std::wstring pill_text =
            L"(" + std::to_wstring(filter_counts_[static_cast<std::size_t>(idx)]) + L")";
        const int pill_text_w = measure_text_width(mem_dc.get(), font_small_.get(), pill_text);
        const int pill_pad_x = scale_px(7, dpi_);
        const int pill_w = pill_text_w + pill_pad_x * 2;
        const int pill_h = scale_px(18, dpi_);
        const RECT pill_rc{
            w - scale_px(10, dpi_) - pill_w,
            (h - pill_h) / 2,
            w - scale_px(10, dpi_),
            (h - pill_h) / 2 + pill_h,
        };
        const COLORREF pill_bg = selected ? theme::kBgSurface : theme::kBgTrack;
        theme::fill_rounded_rect(mem_dc.get(), pill_rc, pill_h / 2, pill_bg);

        HGDIOBJ old_font = SelectObject(mem_dc.get(), font_small_.get());
        SetBkMode(mem_dc.get(), TRANSPARENT);
        SetTextColor(mem_dc.get(), selected ? theme::kAccent : theme::kTextSecondary);
        RECT pill_text_rc = pill_rc;
        DrawTextW(
            mem_dc.get(), pill_text.c_str(), static_cast<int>(pill_text.size()), &pill_text_rc,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        SelectObject(mem_dc.get(), selected ? font_bold_.get() : font_.get());
        SetTextColor(mem_dc.get(), selected ? theme::kAccent : theme::kTextPrimary);
        RECT label_rc{
            icon_rc.right + scale_px(9, dpi_),
            0,
            pill_rc.left - scale_px(6, dpi_),
            h,
        };
        const std::wstring_view label = I18n::tr(spec.key);
        DrawTextW(
            mem_dc.get(), label.data(), static_cast<int>(label.size()), &label_rc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(mem_dc.get(), old_font);

        BitBlt(dis.hDC, rc.left, rc.top, w, h, mem_dc.get(), 0, 0, SRCCOPY);
        SelectObject(mem_dc.get(), old_bmp);
    }

    LRESULT draw_listview_subitem(NMLVCUSTOMDRAW* lvcd) {
        const int row = static_cast<int>(lvcd->nmcd.dwItemSpec);
        if (row < 0 || static_cast<std::size_t>(row) >= visible_.size()) {
            return CDRF_DODEFAULT;
        }
        const auto& s = visible_[static_cast<std::size_t>(row)];

        RECT rc{};
        ListView_GetSubItemRect(list_view_, row, lvcd->iSubItem, LVIR_BOUNDS, &rc);
        if (lvcd->iSubItem == COL_NAME) {
            rc.right = rc.left + ListView_GetColumnWidth(list_view_, COL_NAME);
        }
        if (rc.right <= rc.left || rc.bottom <= rc.top) {
            return CDRF_SKIPDEFAULT;
        }

        HDC hdc = lvcd->nmcd.hdc;
        const int saved = SaveDC(hdc);

        const bool selected =
            (ListView_GetItemState(list_view_, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
        const bool hovered = (!selected && row == hovered_list_row_);
        const COLORREF row_bg = selected
                                    ? theme::kBgSelected
                                    : (hovered ? theme::kBgHover
                                               : ((row % 2 == 1) ? RGB(0xFA, 0xFB, 0xFD)
                                                                 : theme::kBgSurface));
        {
            UniqueBrush bg_br(CreateSolidBrush(row_bg));
            FillRect(hdc, &rc, bg_br.get());
        }
        {
            UniquePen line_pen(CreatePen(PS_SOLID, 1, RGB(0xEE, 0xF2, 0xF6)));
            HGDIOBJ old_pen = SelectObject(hdc, line_pen.get());
            MoveToEx(hdc, rc.left, rc.bottom - 1, nullptr);
            LineTo(hdc, rc.right, rc.bottom - 1);
            SelectObject(hdc, old_pen);
        }

        SetBkMode(hdc, TRANSPARENT);
        const int row_h = rc.bottom - rc.top;
        const int cell_pad = scale_px(8, dpi_);

        switch (lvcd->iSubItem) {
            case COL_NAME: {
                const int icon_sz = scale_px(17, dpi_);
                const RECT icon_rc{
                    rc.left + cell_pad,
                    rc.top + (row_h - icon_sz) / 2,
                    rc.left + cell_pad + icon_sz,
                    rc.top + (row_h - icon_sz) / 2 + icon_sz,
                };
                icons_.draw(hdc, theme::category_icon(s.category), icon_rc);

                RECT trc{icon_rc.right + scale_px(7, dpi_), rc.top, rc.right - cell_pad, rc.bottom};
                SelectObject(hdc, font_.get());
                SetTextColor(hdc, theme::kTextPrimary);
                const std::wstring wname = utf8_to_wide(s.name);
                DrawTextW(
                    hdc, wname.c_str(), static_cast<int>(wname.size()), &trc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                break;
            }
            case COL_SIZE: {
                RECT trc{rc.left + cell_pad, rc.top, rc.right - cell_pad, rc.bottom};
                SelectObject(hdc, font_.get());
                SetTextColor(hdc, theme::kTextSecondary);
                const std::wstring text =
                    s.total ? utf8_to_wide(dlcore::human_size(*s.total)) : L"—";
                DrawTextW(
                    hdc, text.c_str(), static_cast<int>(text.size()), &trc,
                    DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                break;
            }
            case COL_PROGRESS: {
                const int px = scale_px(10, dpi_);
                const int py = scale_px(6, dpi_);
                RECT bar{rc.left + px, rc.top + py, rc.right - px, rc.bottom - py};
                if (bar.right > bar.left + 8 && bar.bottom > bar.top + 4) {
                    const float pct = progress_fraction(s);
                    const int rad = std::clamp(
                        scale_px(4, dpi_), 2, static_cast<int>(bar.bottom - bar.top) / 2);
                    theme::fill_rounded_rect(hdc, bar, rad, theme::kBgTrack);

                    const int bar_w = bar.right - bar.left;
                    const int fill_w = static_cast<int>(std::lround(static_cast<double>(bar_w) * pct));
                    if (fill_w > 0) {
                        const int clip_saved = SaveDC(hdc);
                        UniqueRegion rgn(CreateRoundRectRgn(
                            bar.left, bar.top, bar.right + 1, bar.bottom + 1, rad * 2, rad * 2));
                        ExtSelectClipRgn(hdc, rgn.get(), RGN_AND);
                        RECT fill_rc{bar.left, bar.top, bar.left + fill_w, bar.bottom};
                        UniqueBrush fill_br(CreateSolidBrush(theme::status_color(s.status)));
                        FillRect(hdc, &fill_rc, fill_br.get());
                        RestoreDC(hdc, clip_saved);
                    }

                    {
                        UniquePen border_pen(CreatePen(PS_SOLID, 1, theme::kBorder));
                        HGDIOBJ old_pen = SelectObject(hdc, border_pen.get());
                        HGDIOBJ old_br = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                        RoundRect(hdc, bar.left, bar.top, bar.right, bar.bottom, rad * 2, rad * 2);
                        SelectObject(hdc, old_br);
                        SelectObject(hdc, old_pen);
                    }

                    const std::wstring pct_text = format_progress_label(s);
                    SelectObject(hdc, font_small_.get());

                    if (fill_w > 0) {
                        const int t1 = SaveDC(hdc);
                        IntersectClipRect(hdc, bar.left, bar.top, bar.left + fill_w, bar.bottom);
                        SetTextColor(hdc, RGB(0xFF, 0xFF, 0xFF));
                        DrawTextW(
                            hdc, pct_text.c_str(), static_cast<int>(pct_text.size()), &bar,
                            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                        RestoreDC(hdc, t1);
                    }
                    if (fill_w < bar_w) {
                        const int t2 = SaveDC(hdc);
                        IntersectClipRect(hdc, bar.left + fill_w, bar.top, bar.right, bar.bottom);
                        SetTextColor(hdc, theme::kTextPrimary);
                        DrawTextW(
                            hdc, pct_text.c_str(), static_cast<int>(pct_text.size()), &bar,
                            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                        RestoreDC(hdc, t2);
                    }
                }
                break;
            }
            case COL_SPEED: {
                RECT trc{rc.left + cell_pad, rc.top, rc.right - cell_pad, rc.bottom};
                SelectObject(hdc, font_.get());
                SetTextColor(hdc, s.speed > 1.0 ? theme::kAccent : theme::kTextSecondary);
                const std::wstring text =
                    s.speed > 1.0
                        ? utf8_to_wide(dlcore::human_size(static_cast<std::uint64_t>(s.speed)) + "/s")
                        : L"—";
                DrawTextW(
                    hdc, text.c_str(), static_cast<int>(text.size()), &trc,
                    DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                break;
            }
            case COL_ETA: {
                RECT trc{rc.left + cell_pad, rc.top, rc.right - cell_pad, rc.bottom};
                SelectObject(hdc, font_.get());
                SetTextColor(hdc, theme::kTextSecondary);
                const std::wstring text =
                    s.eta ? utf8_to_wide(dlcore::human_eta(*s.eta)) : L"—";
                DrawTextW(
                    hdc, text.c_str(), static_cast<int>(text.size()), &trc,
                    DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                break;
            }
            case COL_STATUS: {
                const int icon_sz = scale_px(15, dpi_);
                const RECT icon_rc{
                    rc.left + cell_pad,
                    rc.top + (row_h - icon_sz) / 2,
                    rc.left + cell_pad + icon_sz,
                    rc.top + (row_h - icon_sz) / 2 + icon_sz,
                };
                icons_.draw(hdc, theme::status_icon(s.status), icon_rc);

                RECT trc{icon_rc.right + scale_px(6, dpi_), rc.top, rc.right - cell_pad, rc.bottom};
                SelectObject(hdc, font_.get());
                SetTextColor(hdc, theme::status_color(s.status));
                const std::wstring text = status_label(s.status);
                DrawTextW(
                    hdc, text.c_str(), static_cast<int>(text.size()), &trc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                break;
            }
            case COL_INTEGRITY: {
                int text_left = rc.left + cell_pad;
                COLORREF color = theme::kTextSecondary;
                if (s.verification) {
                    color = theme::verify_color(s.verification->state);
                    std::optional<IconId> vicon;
                    if (s.verification->state == dlcore::VerifyState::Verified) {
                        vicon = IconId::ShieldCheck;
                    } else if (s.verification->state == dlcore::VerifyState::Failed) {
                        vicon = IconId::ShieldFail;
                    } else if (s.verification->state == dlcore::VerifyState::Verifying) {
                        vicon = IconId::StatusVerifying;
                    }
                    if (vicon) {
                        const int icon_sz = scale_px(15, dpi_);
                        const RECT icon_rc{
                            rc.left + cell_pad,
                            rc.top + (row_h - icon_sz) / 2,
                            rc.left + cell_pad + icon_sz,
                            rc.top + (row_h - icon_sz) / 2 + icon_sz,
                        };
                        icons_.draw(hdc, *vicon, icon_rc);
                        text_left = icon_rc.right + scale_px(6, dpi_);
                    }
                }
                RECT trc{text_left, rc.top, rc.right - cell_pad, rc.bottom};
                SelectObject(hdc, font_.get());
                SetTextColor(hdc, color);
                const std::wstring text = verify_label(s.verification);
                DrawTextW(
                    hdc, text.c_str(), static_cast<int>(text.size()), &trc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                break;
            }
        }

        RestoreDC(hdc, saved);
        return CDRF_SKIPDEFAULT;
    }

    LRESULT handle_notify(NMHDR* hdr) {
        if (!hdr || hdr->idFrom != IDC_DOWNLOAD_LIST) return 0;

        if (hdr->code == LVN_GETDISPINFOW) {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
            const auto row = static_cast<std::size_t>(di->item.iItem);
            if (row >= visible_.size()) return 0;
            const auto& s = visible_[row];
            std::wstring text;
            switch (di->item.iSubItem) {
                case COL_NAME: text = utf8_to_wide(s.name); break;
                case COL_SIZE: text = s.total ? utf8_to_wide(dlcore::human_size(*s.total)) : L"—"; break;
                case COL_PROGRESS: text = format_progress_label(s); break;
                case COL_SPEED:
                    text = s.speed > 1.0
                               ? utf8_to_wide(dlcore::human_size(static_cast<std::uint64_t>(s.speed)) + "/s")
                               : L"—";
                    break;
                case COL_ETA: text = s.eta ? utf8_to_wide(dlcore::human_eta(*s.eta)) : L"—"; break;
                case COL_STATUS: text = status_label(s.status); break;
                case COL_INTEGRITY: text = verify_label(s.verification); break;
            }
            if ((di->item.mask & LVIF_TEXT) && di->item.pszText && di->item.cchTextMax > 0) {
                lstrcpynW(di->item.pszText, text.c_str(), di->item.cchTextMax);
            }
            return 0;
        }

        if (hdr->code == NM_CUSTOMDRAW) {
            auto* lvcd = reinterpret_cast<NMLVCUSTOMDRAW*>(hdr);
            switch (lvcd->nmcd.dwDrawStage) {
                case CDDS_PREPAINT:
                    return CDRF_NOTIFYITEMDRAW;
                case CDDS_ITEMPREPAINT:
                    return CDRF_NOTIFYSUBITEMDRAW;
                case CDDS_ITEMPREPAINT | CDDS_SUBITEM:
                    return draw_listview_subitem(lvcd);
                default:
                    return CDRF_DODEFAULT;
            }
        }

        if (hdr->code == LVN_COLUMNCLICK) {
            const auto* nmlv = reinterpret_cast<NMLISTVIEW*>(hdr);
            if (sort_col_ == nmlv->iSubItem) {
                sort_asc_ = !sort_asc_;
            } else {
                sort_col_ = nmlv->iSubItem;
                sort_asc_ = true;
            }
            update_sort_header_arrows();
            refresh_ui();
            return 0;
        }

        if (hdr->code == LVN_ITEMCHANGED) {
            if (!suppress_sel_notify_) {
                update_detail_panel();
                update_button_states();
                std::size_t active_count = 0;
                double total_speed = 0.0;
                for (const auto& s : all_snaps_) {
                    total_speed += s.speed;
                    if (s.status == dlcore::Status::Queued ||
                        s.status == dlcore::Status::Downloading ||
                        s.status == dlcore::Status::Verifying) {
                        ++active_count;
                    }
                }
                update_status_bar(active_count, total_speed);
            }
            return 0;
        }

        if (hdr->code == NM_DBLCLK) {
            if (const auto* s = selected_snapshot()) {
                if (s->status == dlcore::Status::Completed) {
                    (void)reveal_in_explorer(s->path);
                } else {
                    handle_command(IDM_TASK_PROPERTIES);
                }
            }
            return 0;
        }

        if (hdr->code == NM_RETURN) {
            if (const auto* s = selected_snapshot()) {
                if (s->status == dlcore::Status::Completed) {
                    handle_command(IDM_OPEN_FILE);
                } else {
                    handle_command(IDM_TASK_PROPERTIES);
                }
            }
            return 0;
        }

        if (hdr->code == LVN_KEYDOWN) {
            const auto* kd = reinterpret_cast<NMLVKEYDOWN*>(hdr);
            if (kd->wVKey == VK_SPACE) {
                handle_command(IDM_TOGGLE_START);
                return 0;
            }
            if (kd->wVKey == VK_DELETE) {
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                handle_command(shift ? IDM_DELETE_WITH_FILE : IDM_DELETE);
                return 0;
            }
            return 0;
        }

        return 0;
    }

    void show_list_context_menu(POINT pt) {
        if (pt.x == -1 && pt.y == -1) {
            const int sel = ListView_GetNextItem(list_view_, -1, LVNI_SELECTED);
            RECT irc{};
            if (sel >= 0 && ListView_GetItemRect(list_view_, sel, &irc, LVIR_BOUNDS)) {
                pt = POINT{(irc.left + irc.right) / 2, (irc.top + irc.bottom) / 2};
            } else {
                RECT lrc{};
                GetClientRect(list_view_, &lrc);
                pt = POINT{(lrc.left + lrc.right) / 2, (lrc.top + lrc.bottom) / 2};
            }
            ClientToScreen(list_view_, &pt);
        }

        UniqueMenu menu(CreatePopupMenu());
        AppendMenuW(menu.get(), MF_STRING, IDM_START, I18n::tr(StrKey::MenuStart).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_PAUSE, I18n::tr(StrKey::MenuPause).data());
        AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu.get(), MF_STRING, IDM_TASK_PROPERTIES, I18n::tr(StrKey::MenuTaskProperties).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_OPEN_FILE, I18n::tr(StrKey::MenuOpenFile).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_OPEN_FOLDER, I18n::tr(StrKey::MenuOpenFolder).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_COPY_URL, I18n::tr(StrKey::MenuCopyUrl).data());
        AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu.get(), MF_STRING, IDM_DELETE, I18n::tr(StrKey::MenuDelete).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_DELETE_WITH_FILE, I18n::tr(StrKey::MenuDeleteWithFile).data());

        update_menu_states(menu.get());
        SetForegroundWindow(hwnd_);
        TrackPopupMenu(menu.get(), TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    }

    void show_tray_context_menu() {
        POINT pt{};
        GetCursorPos(&pt);
        UniqueMenu menu(CreatePopupMenu());
        AppendMenuW(menu.get(), MF_STRING, IDM_TRAY_RESTORE, I18n::tr(StrKey::TrayRestore).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_TRAY_COMPACT, I18n::tr(StrKey::TrayCompact).data());
        AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu.get(), MF_STRING, IDM_TRAY_EXIT, I18n::tr(StrKey::TrayExit).data());
        SetForegroundWindow(hwnd_);
        TrackPopupMenu(menu.get(), TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    }

    void paint_window(HDC hdc, const RECT& paint_rc) {
        if (bg_window_brush_) {
            FillRect(hdc, &paint_rc, bg_window_brush_.get());
        }
        if (search_box_rc_.right > search_box_rc_.left && search_box_rc_.bottom > search_box_rc_.top) {
            theme::draw_rounded_rect(
                hdc, search_box_rc_, scale_px(6, dpi_), theme::kBgSurface,
                search_focused_ ? theme::kBorderFocus : theme::kBorder, 1);
            icons_.draw(hdc, IconId::Search, search_icon_rc_, theme::kTextSecondary);
        }
        if (detail_card_rc_.right > detail_card_rc_.left &&
            detail_card_rc_.bottom > detail_card_rc_.top) {
            theme::draw_rounded_rect(
                hdc, detail_card_rc_, scale_px(8, dpi_), theme::kBgSurface, theme::kBorder, 1);
        }
    }

    static LRESULT CALLBACK btn_subclass_proc(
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

    static LRESULT CALLBACK sidebar_subclass_proc(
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

    static LRESULT CALLBACK listview_subclass_proc(
        HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
        auto* self = reinterpret_cast<MainWindow*>(ref);
        if (msg == WM_NCDESTROY) {
            RemoveWindowSubclass(hwnd, &MainWindow::listview_subclass_proc, uid);
            return DefSubclassProc(hwnd, msg, wp, lp);
        }
        if (self) {
            if (msg == WM_MOUSEMOVE) {
                LVHITTESTINFO ht{};
                ht.pt.x = static_cast<int>(static_cast<short>(LOWORD(lp)));
                ht.pt.y = static_cast<int>(static_cast<short>(HIWORD(lp)));
                ListView_HitTest(hwnd, &ht);
                const int next_row = (ht.iItem >= 0) ? ht.iItem : -1;
                if (next_row != self->hovered_list_row_) {
                    const int old_row = self->hovered_list_row_;
                    self->hovered_list_row_ = next_row;
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                    TrackMouseEvent(&tme);
                    if (old_row >= 0) ListView_RedrawItems(hwnd, old_row, old_row);
                    if (next_row >= 0) ListView_RedrawItems(hwnd, next_row, next_row);
                }
            } else if (msg == WM_MOUSELEAVE && self->hovered_list_row_ != -1) {
                const int old_row = self->hovered_list_row_;
                self->hovered_list_row_ = -1;
                ListView_RedrawItems(hwnd, old_row, old_row);
            }
        }
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

        switch (msg) {
            case WM_CREATE:
                self->hwnd_ = hwnd;
                self->create_children();
                return 0;

            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC dc = BeginPaint(hwnd, &ps);
                self->paint_window(dc, ps.rcPaint);
                EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_GETMINMAXINFO: {
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
                mmi->ptMinTrackSize.x = scale_px(980, self->dpi_);
                mmi->ptMinTrackSize.y = scale_px(580, self->dpi_);
                return 0;
            }

            case WM_DPICHANGED:
                self->rebuild_dpi_resources(HIWORD(wp), reinterpret_cast<const RECT*>(lp));
                return 0;

            case WM_SIZE:
                self->layout();
                return 0;

            case WM_MEASUREITEM: {
                auto* mis = reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
                if (mis && mis->CtlID == IDC_SIDEBAR_LIST) {
                    mis->itemHeight = static_cast<UINT>(scale_px(32, self->dpi_));
                    return TRUE;
                }
                break;
            }

            case WM_DRAWITEM: {
                const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
                if (!dis) break;
                if (dis->CtlID == IDC_SIDEBAR_LIST) {
                    self->draw_sidebar_item(*dis);
                    return TRUE;
                }
                for (const auto& btn : self->buttons_) {
                    if (dis->CtlID == static_cast<UINT>(btn.spec.id)) {
                        self->draw_icon_button(*dis, btn);
                        return TRUE;
                    }
                }
                break;
            }

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                HWND ctl = reinterpret_cast<HWND>(lp);
                if (ctl == self->detail_name_ || ctl == self->detail_url_ || ctl == self->detail_meta_) {
                    SetBkMode(hdc, OPAQUE);
                    SetBkColor(hdc, theme::kBgSurface);
                    if (ctl == self->detail_name_) {
                        SetTextColor(hdc, theme::kTextPrimary);
                    } else if (ctl == self->detail_meta_ && self->detail_has_error_) {
                        SetTextColor(hdc, theme::kDanger);
                    } else {
                        SetTextColor(hdc, theme::kTextSecondary);
                    }
                    return reinterpret_cast<LRESULT>(self->bg_surface_brush_.get());
                }
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme::kBgWindow);
                SetTextColor(hdc, theme::kTextPrimary);
                return reinterpret_cast<LRESULT>(self->bg_window_brush_.get());
            }

            case WM_CTLCOLOREDIT: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme::kBgSurface);
                SetTextColor(hdc, theme::kTextPrimary);
                return reinterpret_cast<LRESULT>(self->bg_surface_brush_.get());
            }

            case WM_CTLCOLORLISTBOX: {
                if (reinterpret_cast<HWND>(lp) == self->sidebar_) {
                    HDC hdc = reinterpret_cast<HDC>(wp);
                    SetBkColor(hdc, theme::kBgSidebar);
                    return reinterpret_cast<LRESULT>(self->bg_sidebar_brush_.get());
                }
                break;
            }

            case WM_INITMENUPOPUP:
                self->update_menu_states(reinterpret_cast<HMENU>(wp));
                return 0;

            case WM_TIMER:
                if (wp == TIMER_UI_TICK) self->refresh_ui();
                return 0;

            case WM_APP_REFRESH:
                self->refresh_ui();
                return 0;

            case WM_APP_IPC_COMMAND:
                self->process_ipc();
                return 0;

            case WM_CLIPBOARDUPDATE:
                self->handle_clipboard_update();
                return 0;

            case WM_APP_TRAY_CALLBACK:
                if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                    self->restore_from_compact_or_tray();
                } else if (lp == WM_RBUTTONUP) {
                    self->show_tray_context_menu();
                }
                return 0;

            case WM_CONTEXTMENU:
                if (reinterpret_cast<HWND>(wp) == self->list_view_) {
                    const POINT pt{
                        static_cast<int>(static_cast<short>(LOWORD(lp))),
                        static_cast<int>(static_cast<short>(HIWORD(lp))),
                    };
                    self->show_list_context_menu(pt);
                    return 0;
                }
                break;

            case WM_KEYDOWN: {
                const HWND focus = GetFocus();
                if (focus != self->search_edit_) {
                    if (wp == VK_SPACE) {
                        self->handle_command(IDM_TOGGLE_START);
                        return 0;
                    }
                    if (wp == VK_DELETE) {
                        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                        self->handle_command(shift ? IDM_DELETE_WITH_FILE : IDM_DELETE);
                        return 0;
                    }
                }
                break;
            }

            case WM_COMMAND:
                if (LOWORD(wp) == IDC_SIDEBAR_LIST && HIWORD(wp) == LBN_SELCHANGE) {
                    const LRESULT sel = SendMessageW(self->sidebar_, LB_GETCURSEL, 0, 0);
                    if (sel != LB_ERR) {
                        self->active_filter_ = static_cast<int>(sel);
                        self->refresh_ui();
                    }
                    return 0;
                }
                if (LOWORD(wp) == IDC_SEARCH_EDIT) {
                    if (HIWORD(wp) == EN_CHANGE) {
                        self->refresh_ui();
                        return 0;
                    }
                    if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS) {
                        self->search_focused_ = (HIWORD(wp) == EN_SETFOCUS);
                        InvalidateRect(hwnd, &self->search_box_rc_, FALSE);
                        return 0;
                    }
                }
                self->handle_command(LOWORD(wp));
                return 0;

            case WM_NOTIFY:
                return self->handle_notify(reinterpret_cast<NMHDR*>(lp));

            case WM_DROPFILES: {
                HDROP hdrop = reinterpret_cast<HDROP>(wp);
                const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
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
                self->handle_dropped_files(paths);
                return 0;
            }

            case WM_DESTROY:
                KillTimer(hwnd, TIMER_UI_TICK);
                if (self->clipboard_listening_) {
                    RemoveClipboardFormatListener(hwnd);
                    self->clipboard_listening_ = false;
                }
                self->compact_window_.destroy();
                self->remove_tray();
                if (self->tooltip_ && IsWindow(self->tooltip_)) {
                    DestroyWindow(self->tooltip_);
                    self->tooltip_ = nullptr;
                }
                SetMenu(hwnd, nullptr);
                self->menu_bar_.reset();
                PostQuitMessage(0);
                return 0;

            default:
                return DefWindowProcW(hwnd, msg, wp, lp);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    HINSTANCE hinst_;
    std::filesystem::path state_dir_;
    dlcore::Manager manager_;
    dlcore::IpcServer ipc_;
    std::unique_ptr<dlcore::RemoteServer> remote_;
    std::optional<dlcore::RemoteSettings> remote_active_;
    std::mutex ipc_mu_;
    std::deque<dlcore::IpcCommand> ipc_queue_;
    std::atomic<bool> refresh_pending_{false};

    SvgIconRegistry icons_;
    CompactWindow compact_window_;

    HWND hwnd_{nullptr};
    HWND tooltip_{nullptr};
    HWND search_edit_{nullptr};
    HWND sidebar_{nullptr};
    HWND list_view_{nullptr};
    HWND detail_name_{nullptr};
    HWND detail_url_{nullptr};
    HWND detail_meta_{nullptr};
    HWND seg_bar_hwnd_{nullptr};
    HWND status_bar_{nullptr};
    HWND hovered_btn_{nullptr};

    std::vector<ButtonEntry> buttons_;
    SegmentBarControl seg_bar_;

    UniqueMenu menu_bar_;
    UniqueFont font_;
    UniqueFont font_bold_;
    UniqueFont font_small_;
    UniqueBrush bg_window_brush_;
    UniqueBrush bg_surface_brush_;
    UniqueBrush bg_sidebar_brush_;
    UniqueIcon icon_small_;
    UniqueIcon icon_big_;
    UniqueImageList list_row_iml_;

    RECT search_box_rc_{};
    RECT search_icon_rc_{};
    RECT detail_card_rc_{};

    UINT dpi_{96};
    bool tray_added_{false};
    bool search_focused_{false};
    bool detail_has_error_{false};
    bool clipboard_listening_{false};
    bool clipboard_prompt_open_{false};
    bool suppress_sel_notify_{false};

    int active_filter_{FILTER_ALL};
    int hovered_sidebar_idx_{-1};
    int hovered_list_row_{-1};
    int sort_col_{-1};
    bool sort_asc_{true};

    std::string last_clipboard_url_;
    std::array<std::size_t, FILTER_COUNT> filter_counts_{};
    std::vector<dlcore::Snapshot> all_snaps_;
    std::vector<dlcore::Snapshot> visible_;
};

}  // namespace

}  // namespace dl::ui

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int) {
    dl::ui::enable_per_monitor_dpi();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES |
                ICC_TAB_CLASSES;
    InitCommonControlsEx(&icc);

    dl::ui::GdiplusScope gdip;
    dl::ui::MainWindow win(hinst, dlcore::default_state_dir());
    if (!win.create()) {
        CoUninitialize();
        return 1;
    }

    ACCEL accels[] = {
        {FCONTROL | FVIRTKEY, 'N', dl::ui::IDM_ADD},
        {FCONTROL | FSHIFT | FVIRTKEY, 'V', dl::ui::IDM_PASTE_ADD},
        {FCONTROL | FVIRTKEY, 'F', dl::ui::IDM_FOCUS_SEARCH},
        {FCONTROL | FVIRTKEY, VK_OEM_COMMA, dl::ui::IDM_SETTINGS},
        {FALT | FVIRTKEY, VK_RETURN, dl::ui::IDM_TASK_PROPERTIES},
    };
    HACCEL hacc = CreateAcceleratorTableW(accels, ARRAYSIZE(accels));

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!hacc || !TranslateAcceleratorW(win.hwnd(), hacc, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (hacc) DestroyAcceleratorTable(hacc);
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
