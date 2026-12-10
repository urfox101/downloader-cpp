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
#include "dlcore/checksum.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/remote.hpp"
#include "dlcore/util.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "rounded.hpp"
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
#include <cwchar>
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
#include <unordered_map>
#include <utility>
#include <vector>

namespace dl::ui {

namespace {

constexpr wchar_t kMainWndClass[] = L"DownloaderCppMainWnd";
constexpr UINT_PTR kToolbarBtnSubclassId = 1;
constexpr UINT_PTR kSidebarSubclassId = 2;
constexpr UINT_PTR kListViewSubclassId = 3;
constexpr UINT_PTR kBufferedStaticSubclassId = 4;

// One-shot timer that runs a refresh deferred by the throttle (TIMER_UI_TICK is 1).
constexpr UINT_PTR kTimerRefreshDefer = 2;
// Event-driven refreshes run at most this often (10 per second).
constexpr ULONGLONG kMinRefreshGapMs = 100;

// Controls added by the Rust-style layout (not used by app.rc, so kept local).
constexpr int kIdcBtnTools = 1111;
constexpr int kIdcBtnStatusTray = 1112;
constexpr int kIdcBtnStatusExit = 1113;
constexpr int kIdcBtnDetailPreview = 1058;
constexpr int kIdcDetailPath = 1060;
constexpr int kIdcDetailSize = 1061;
constexpr int kIdcDetailError = 1062;
constexpr int kIdcDetailVerify = 1063;
constexpr int kIdcDetailSegLabel = 1064;
constexpr int kIdcStatusText = 1071;
constexpr int kIdcStatusHint = 1072;

// Geometry at 96 DPI, taken from the upstream Slint UI (gui/ui/app.slint, widgets.slint).
constexpr int kToolbarH = 66;
constexpr int kToolBtnH = 58;
constexpr int kToolBtnMinW = 64;
constexpr int kToolIcon = 28;
constexpr int kSidebarW = 196;
constexpr int kSideRowH = 34;          // 32px item + 2px spacing
constexpr int kSideHeaderH = 30;       // "Categories" caption above the first category
constexpr int kListRowH = 40;
constexpr int kListHeaderH = 30;
constexpr int kStatusBarH = 34;
constexpr int kDetailsH = 188;
constexpr int kMargin = 8;
constexpr int kSearchH = 34;
constexpr int kCellPad = 10;

struct ColumnSpec {
    StrKey key;
    int base_width;  // 0 = stretch (Name)
    bool right;
};

// Widths include the 10px spacing between Slint cells.
constexpr std::array<ColumnSpec, COL_COUNT> kColumnSpecs = {{
    {StrKey::ColName, 0, false},
    {StrKey::ColSize, 90, false},
    {StrKey::ColProgress, 180, false},
    {StrKey::ColSpeed, 96, false},
    {StrKey::ColEta, 80, false},
    {StrKey::ColStatus, 100, false},
    {StrKey::ColIntegrity, 122, false},
}};
constexpr int kNameMinW = 180;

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

struct ButtonSpec {
    int id;
    IconId icon;
    StrKey label;
    StrKey tip;
    COLORREF circle;  // filled disc behind the white glyph (upstream icon style)
    int group;        // toolbar groups are separated by a 1px line
};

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

struct TextButtonSpec {
    int id;
    StrKey label;
};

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

[[nodiscard]] std::wstring_view status_label(dlcore::Status st) noexcept {
    switch (st) {
        case dlcore::Status::Queued: return I18n::tr(StrKey::StatusQueued);
        case dlcore::Status::Downloading: return I18n::tr(StrKey::StatusDownloading);
        case dlcore::Status::Paused: return I18n::tr(StrKey::StatusPaused);
        case dlcore::Status::Verifying: return I18n::tr(StrKey::StatusVerifying);
        case dlcore::Status::Completed: return I18n::tr(StrKey::StatusCompleted);
        case dlcore::Status::Error: return I18n::tr(StrKey::StatusError);
    }
    return {};
}

// -1 = no verification, otherwise the VerifyState value.
[[nodiscard]] std::wstring_view verify_label(int verify_rank) noexcept {
    if (verify_rank < 0) return L"—";
    switch (static_cast<dlcore::VerifyState>(verify_rank)) {
        case dlcore::VerifyState::Verifying: return I18n::tr(StrKey::VerifyRunning);
        case dlcore::VerifyState::Verified: return I18n::tr(StrKey::VerifyVerified);
        case dlcore::VerifyState::Failed: return I18n::tr(StrKey::VerifyFailed);
        case dlcore::VerifyState::NoChecksum: return I18n::tr(StrKey::VerifyNone);
        case dlcore::VerifyState::Unverified: return I18n::tr(StrKey::VerifyUnverified);
    }
    return L"—";
}

[[nodiscard]] int verify_sort_rank(const std::optional<dlcore::Verification>& v) noexcept {
    if (!v) return -1;
    return static_cast<int>(v->state);
}

[[nodiscard]] std::wstring_view verify_label(const std::optional<dlcore::Verification>& v) noexcept {
    return verify_label(verify_sort_rank(v));
}

// human_size() output is plain ASCII, so widening needs no UTF-8 decoding.
[[nodiscard]] std::wstring widen_ascii(std::string_view s) {
    return std::wstring(s.begin(), s.end());
}

[[nodiscard]] std::wstring human_size_w(std::uint64_t bytes) {
    return widen_ascii(dlcore::human_size(bytes));
}

// The value human_size() displays for `bytes` (same unit steps and rounding), so that a
// sort by a live column only reorders rows when the numbers the user sees reorder.
[[nodiscard]] double displayed_size_value(std::uint64_t bytes) noexcept {
    double value = static_cast<double>(bytes);
    double unit = 1.0;
    int idx = 0;
    while (value >= 1024.0 && idx < 4) {
        value /= 1024.0;
        unit *= 1024.0;
        ++idx;
    }
    if (idx == 0) return value;
    const double scale = value >= 100.0 ? 1.0 : (value >= 10.0 ? 10.0 : 100.0);
    return std::round(value * scale) / scale * unit;
}

// human_eta() shows seconds below one hour and whole minutes above.
[[nodiscard]] std::uint64_t displayed_eta_value(std::uint64_t secs) noexcept {
    return secs >= 3600 ? secs / 60 * 60 : secs;
}

[[nodiscard]] double displayed_speed_value(double speed) noexcept {
    return speed > 1.0 ? displayed_size_value(static_cast<std::uint64_t>(speed)) : 0.0;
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

// The snapshot fields the Progress column is drawn from.
struct ProgressInputs {
    dlcore::Status status{dlcore::Status::Queued};
    std::optional<std::uint64_t> total;
    std::uint64_t downloaded{0};
    float verify_progress{0.0f};

    friend bool operator==(const ProgressInputs&, const ProgressInputs&) = default;
};

[[nodiscard]] ProgressInputs progress_inputs(const dlcore::Snapshot& s) noexcept {
    return ProgressInputs{s.status, s.total, s.downloaded, s.verify_progress};
}

[[nodiscard]] float progress_fraction(const ProgressInputs& p) noexcept {
    if (p.status == dlcore::Status::Completed) return 1.0f;
    if (p.status == dlcore::Status::Verifying) {
        return std::clamp(p.verify_progress, 0.0f, 1.0f);
    }
    if (p.total && *p.total > 0) {
        return std::clamp(
            static_cast<float>(static_cast<double>(p.downloaded) / static_cast<double>(*p.total)),
            0.0f, 1.0f);
    }
    return 0.0f;
}

[[nodiscard]] float progress_fraction(const dlcore::Snapshot& s) noexcept {
    return progress_fraction(progress_inputs(s));
}

[[nodiscard]] std::wstring format_percent(double pct) {
    wchar_t buf[16]{};
    std::swprintf(buf, ARRAYSIZE(buf), L"%.*f%%", (pct >= 99.95 || pct <= 0.05) ? 0 : 1, pct);
    return buf;
}

[[nodiscard]] std::wstring format_progress_label(const ProgressInputs& p) {
    if (p.status == dlcore::Status::Completed) return L"100%";
    if (p.status == dlcore::Status::Verifying) {
        return format_percent(std::clamp(static_cast<double>(p.verify_progress) * 100.0, 0.0, 100.0));
    }
    if (p.total && *p.total > 0) {
        return format_percent(std::clamp(
            static_cast<double>(p.downloaded) * 100.0 / static_cast<double>(*p.total), 0.0, 100.0));
    }
    return human_size_w(p.downloaded);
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

    struct TextButtonEntry {
        HWND hwnd{nullptr};
        TextButtonSpec spec{};
    };

    // One bit per list column.
    enum CellBit : std::uint8_t {
        kCellName = 1u << COL_NAME,
        kCellSize = 1u << COL_SIZE,
        kCellProgress = 1u << COL_PROGRESS,
        kCellSpeed = 1u << COL_SPEED,
        kCellEta = 1u << COL_ETA,
        kCellStatus = 1u << COL_STATUS,
        kCellIntegrity = 1u << COL_INTEGRITY,
        kCellAll = (1u << COL_COUNT) - 1,
    };

    static constexpr std::size_t kNoPos = std::numeric_limits<std::size_t>::max();

    // Per-task display cache, kept across refreshes (see "list model" below).
    struct RowView {
        std::uint64_t id{0};
        std::uint32_t seen_gen{0};  // last refresh the task was present in
        std::uint32_t pos_gen{0};   // refresh that `pos` belongs to
        std::size_t pos{kNoPos};    // display position at refresh `pos_gen`
        std::uint8_t stale{kCellAll};  // cells whose cached text must be rebuilt
        std::uint8_t visual_dirty{0};  // non-text changes found by the latest refresh
        bool initialized{false};
        bool lower_valid{false};
        // Snapshot fields as last seen.
        std::string name_src;
        std::string url_src;
        ProgressInputs progress_in;
        double speed{0.0};
        std::optional<std::uint64_t> eta;
        dlcore::Category category{dlcore::Category::Other};
        int verify_rank{-1};
        // Display values derived from them.
        float fraction{0.0f};
        std::wstring name;
        std::wstring size;
        std::wstring progress;
        std::wstring speed_text;
        std::wstring eta_text;
        std::string name_lower;  // for search and name sort, built on demand
        std::string url_lower;
    };

    struct VisibleRow {
        std::size_t snap{0};  // index into all_snaps_
        RowView* view{nullptr};
        double key{0.0};           // sort key, rounded like the displayed value
        std::size_t prev{kNoPos};  // display position at the previous refresh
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

    [[nodiscard]] HWND make_static(int id, DWORD extra = 0) const {
        HWND w = CreateWindowExW(
            0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX | extra,
            0, 0, 10, 10, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
        if (w) SetWindowSubclass(w, &MainWindow::buffered_static_proc, kBufferedStaticSubclassId, 0);
        return w;
    }

    // Statics paint their background and then their text straight onto the screen, so a
    // value that changes every refresh (speed, sizes) visibly blinks. Render the control
    // into a memory DC (WM_PRINTCLIENT) and copy it out in one blit instead.
    static LRESULT CALLBACK buffered_static_proc(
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

    [[nodiscard]] HWND make_text_button(const TextButtonSpec& spec, COLORREF outer) const {
        HWND b = CreateWindowExW(
            0, L"BUTTON", I18n::tr(spec.label).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 80, 28, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(spec.id)), hinst_, nullptr);
        apply_font(b, font_small_.get());
        rounded::make_button(b, rounded::ButtonKind::Secondary, outer);
        return b;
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

    void apply_list_row_height() {
        if (!list_view_) return;
        list_row_iml_.reset(
            ImageList_Create(1, scale_px(kListRowH, dpi_), ILC_COLOR32, 1, 1));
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
        for (int i = 0; i < FILTER_COUNT; ++i) {
            SendMessageW(sidebar_, LB_SETITEMHEIGHT, static_cast<WPARAM>(i), sidebar_item_height(i));
        }
        SendMessageW(sidebar_, LB_SETCURSEL, active_filter_, 0);
    }

    [[nodiscard]] int sidebar_item_height(int idx) const noexcept {
        return scale_px(kSideRowH + (idx == FILTER_VIDEO ? kSideHeaderH : 0), dpi_);
    }

    void setup_columns() {
        while (ListView_DeleteColumn(list_view_, 0)) {}
        for (int i = 0; i < COL_COUNT; ++i) {
            const auto& spec = kColumnSpecs[static_cast<std::size_t>(i)];
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM | LVCF_FMT;
            col.fmt = spec.right ? LVCFMT_RIGHT : LVCFMT_LEFT;
            col.cx = scale_px(spec.base_width > 0 ? spec.base_width : kNameMinW, dpi_);
            col.pszText = const_cast<LPWSTR>(I18n::tr(spec.key).data());
            col.iSubItem = i;
            ListView_InsertColumn(list_view_, i, &col);
        }
        update_sort_header_arrows();
        fit_columns();
    }

    // Name stretches to fill the list, like the Slint header (horizontal-stretch: 1).
    void fit_columns() const {
        if (!list_view_) return;
        RECT rc{};
        GetClientRect(list_view_, &rc);
        int fixed = 0;
        for (int i = 1; i < COL_COUNT; ++i) {
            fixed += scale_px(kColumnSpecs[static_cast<std::size_t>(i)].base_width, dpi_);
            ListView_SetColumnWidth(
                list_view_, i, scale_px(kColumnSpecs[static_cast<std::size_t>(i)].base_width, dpi_));
        }
        const int name_w = std::max(scale_px(kNameMinW, dpi_), static_cast<int>(rc.right - rc.left) - fixed);
        ListView_SetColumnWidth(list_view_, COL_NAME, name_w);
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
        for (const auto* group : {&detail_buttons_, &status_buttons_}) {
            for (const auto& btn : *group) {
                SetWindowTextW(btn.hwnd, I18n::tr(btn.spec.label).data());
                InvalidateRect(btn.hwnd, nullptr, FALSE);
            }
        }
        update_tooltips();
        set_text_if_changed(detail_seg_label_, I18n::tr(StrKey::DetailSegments));
        set_text_if_changed(status_hint_, I18n::tr(StrKey::StatusDblClickHint));
        force_list_redraw_ = true;  // status/integrity labels and the empty state are translated

        SendMessageW(
            search_edit_, EM_SETCUEBANNER, TRUE,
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

    [[nodiscard]] int toolbar_button_width(HDC dc, const ButtonEntry& btn) const noexcept {
        const int text_w = measure_text_width(dc, font_small_.get(), I18n::tr(btn.spec.label));
        return std::max(scale_px(kToolBtnMinW, dpi_), text_w + scale_px(16, dpi_));
    }

    [[nodiscard]] int text_button_width(HDC dc, const TextButtonEntry& btn) const noexcept {
        const int text_w = measure_text_width(dc, font_small_.get(), I18n::tr(btn.spec.label));
        return std::max(scale_px(64, dpi_), text_w + scale_px(28, dpi_));
    }

    void move_hwnd(HWND w, int x, int y, int cw, int ch) const noexcept {
        if (w) MoveWindow(w, x, y, std::max(0, cw), std::max(0, ch), TRUE);
    }

    void layout() {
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
    void place_status_text(HDC dc = nullptr) {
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
    void place_detail_meta(HDC dc = nullptr) {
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

    // ---- list model ----------------------------------------------------------------
    //
    // all_snaps_ is the manager's latest snapshot list. visible_ lists, in display order,
    // the snapshots that pass the filter and search, each paired with its task's RowView:
    // a display cache that lives across refreshes. A cell's text is formatted only when
    // the snapshot fields it shows change (and only once it is on screen), and a refresh
    // repaints only the on-screen cells whose displayed value changed. The whole list is
    // invalidated only when the row set or order changes.

    // Copies the displayed fields of `s` into `v`. Text cells whose inputs changed are
    // added to v.stale (their new text is compared when formatted); the returned mask
    // holds the cells whose look changed without depending on cached text (category bar,
    // progress bar, status/integrity labels and colours).
    static std::uint8_t sync_row_view(RowView& v, const dlcore::Snapshot& s) {
        std::uint8_t visual = 0;
        if (!v.initialized) {
            v.initialized = true;
            v.stale = kCellAll;
            visual = kCellAll;
        }
        if (v.name_src != s.name) {
            v.name_src = s.name;
            v.stale |= kCellName;
            v.lower_valid = false;
        }
        if (v.url_src != s.url) {
            v.url_src = s.url;
            v.lower_valid = false;
        }
        if (v.category != s.category) {
            v.category = s.category;
            visual |= kCellName;
        }
        const ProgressInputs pin = progress_inputs(s);
        if (!(v.progress_in == pin)) {
            if (v.progress_in.total != pin.total) v.stale |= kCellSize;
            if (v.progress_in.status != pin.status) visual |= kCellProgress | kCellStatus;
            v.progress_in = pin;
            v.stale |= kCellProgress;
            const float f = progress_fraction(pin);
            if (f != v.fraction) {
                v.fraction = f;
                visual |= kCellProgress;
            }
        }
        if (v.speed != s.speed) {
            v.speed = s.speed;
            v.stale |= kCellSpeed;
        }
        if (v.eta != s.eta) {
            v.eta = s.eta;
            v.stale |= kCellEta;
        }
        const int rank = verify_sort_rank(s.verification);
        if (v.verify_rank != rank) {
            v.verify_rank = rank;
            visual |= kCellIntegrity;
        }
        return visual;
    }

    // Rebuilds the stale cached strings; returns the cells whose text actually changed.
    static std::uint8_t format_row_view(RowView& v) {
        if (v.stale == 0) return 0;
        std::uint8_t changed = 0;
        auto put = [&changed](std::wstring& dst, std::wstring next, std::uint8_t bit) {
            if (dst != next) {
                dst = std::move(next);
                changed |= bit;
            }
        };
        if (v.stale & kCellName) put(v.name, utf8_to_wide(v.name_src), kCellName);
        if (v.stale & kCellSize) {
            put(v.size, v.progress_in.total ? human_size_w(*v.progress_in.total) : std::wstring(L"—"), kCellSize);
        }
        if (v.stale & kCellProgress) put(v.progress, format_progress_label(v.progress_in), kCellProgress);
        if (v.stale & kCellSpeed) {
            put(v.speed_text,
                v.speed > 1.0 ? human_size_w(static_cast<std::uint64_t>(v.speed)) + L"/s" : std::wstring(L"—"),
                kCellSpeed);
        }
        if (v.stale & kCellEta) {
            put(v.eta_text, v.eta ? widen_ascii(dlcore::human_eta(*v.eta)) : std::wstring(L"—"), kCellEta);
        }
        v.stale = 0;
        return changed;
    }

    static void ensure_lower(RowView& v) {
        if (v.lower_valid) return;
        v.name_lower = dlcore::to_lower_ascii(v.name_src);
        v.url_lower = dlcore::to_lower_ascii(v.url_src);
        v.lower_valid = true;
    }

    // The manager keeps its tasks in a stable order, so the view used for position `i`
    // last time is almost always the right one; fall back to the id map otherwise.
    RowView& row_view_for(std::size_t i, const dlcore::Snapshot& s) {
        if (i < snap_views_.size() && snap_views_[i] && snap_views_[i]->id == s.id) {
            return *snap_views_[i];
        }
        auto [it, inserted] = row_views_.try_emplace(s.id);
        if (inserted) it->second.id = s.id;
        return it->second;
    }

    void sort_visible() {
        if (sort_col_ < 0 || sort_col_ >= COL_COUNT) return;
        // Keys are the values the cells display, so a live column (speed, progress, ETA)
        // only reorders rows when the numbers on screen reorder.
        for (auto& r : visible_) {
            const auto& s = all_snaps_[r.snap];
            switch (sort_col_) {
                case COL_NAME: ensure_lower(*r.view); break;
                case COL_SIZE: r.key = static_cast<double>(s.total.value_or(s.downloaded)); break;
                case COL_PROGRESS: r.key = std::round(static_cast<double>(r.view->fraction) * 1000.0); break;
                case COL_SPEED: r.key = displayed_speed_value(s.speed); break;
                case COL_ETA:
                    r.key = s.eta ? static_cast<double>(displayed_eta_value(*s.eta))
                                  : std::numeric_limits<double>::infinity();
                    break;
                case COL_STATUS: r.key = static_cast<double>(static_cast<int>(s.status)); break;
                case COL_INTEGRITY: r.key = static_cast<double>(r.view->verify_rank); break;
            }
        }
        const bool by_name = (sort_col_ == COL_NAME);
        const bool asc = sort_asc_;
        std::sort(visible_.begin(), visible_.end(), [by_name, asc](const VisibleRow& a, const VisibleRow& b) {
            int cmp = 0;
            if (by_name) {
                cmp = a.view->name_lower.compare(b.view->name_lower);
            } else if (a.key < b.key) {
                cmp = -1;
            } else if (a.key > b.key) {
                cmp = 1;
            }
            if (cmp != 0) return asc ? (cmp < 0) : (cmp > 0);
            // Ties keep their current on-screen order, so rows whose values are equal or
            // jitter below the displayed precision never swap places between refreshes.
            if (a.prev != b.prev) return a.prev < b.prev;
            return asc ? (a.view->id < b.view->id) : (a.view->id > b.view->id);
        });
    }

    // Throttled entry point for periodic and event-driven refreshes: at most one refresh
    // per kMinRefreshGapMs; a request inside the gap is deferred, not dropped.
    void schedule_refresh() {
        const ULONGLONG since = GetTickCount64() - last_refresh_ms_;
        if (since >= kMinRefreshGapMs) {
            refresh_ui();
            return;
        }
        if (!refresh_deferred_) {
            refresh_deferred_ = true;
            SetTimer(hwnd_, kTimerRefreshDefer, static_cast<UINT>(kMinRefreshGapMs - since), nullptr);
        }
    }

    void refresh_ui() {
        refresh_pending_.store(false, std::memory_order_release);
        last_refresh_ms_ = GetTickCount64();
        if (refresh_deferred_) {
            KillTimer(hwnd_, kTimerRefreshDefer);
            refresh_deferred_ = false;
        }

        std::optional<std::uint64_t> prev_sel_id;
        const int prev_sel_row = ListView_GetNextItem(list_view_, -1, LVNI_SELECTED);
        if (prev_sel_row >= 0 && static_cast<std::size_t>(prev_sel_row) < visible_.size()) {
            prev_sel_id = visible_[static_cast<std::size_t>(prev_sel_row)].view->id;
        }

        all_snaps_ = manager_.snapshots();
        const std::uint32_t gen = ++refresh_gen_;

        std::array<std::size_t, FILTER_COUNT> next_counts{};
        next_counts[FILTER_ALL] = all_snaps_.size();
        const bool use_query = !query_lower_.empty();

        visible_.clear();
        snap_views_next_.assign(all_snaps_.size(), nullptr);
        double total_speed = 0.0;
        std::size_t active_count = 0;
        bool any_startable = false;
        bool any_completed = false;

        for (std::size_t i = 0; i < all_snaps_.size(); ++i) {
            const auto& s = all_snaps_[i];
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
                any_completed = true;
            } else {
                any_startable = true;  // Paused or Error
            }
            const int cat_idx = dlcore::category_index(s.category);
            if (cat_idx >= 0 && FILTER_VIDEO + cat_idx < FILTER_COUNT) {
                ++next_counts[static_cast<std::size_t>(FILTER_VIDEO + cat_idx)];
            }

            RowView& v = row_view_for(i, s);
            v.seen_gen = gen;
            snap_views_next_[i] = &v;
            v.visual_dirty = sync_row_view(v, s);

            bool match_filter = true;
            if (active_filter_ == FILTER_ACTIVE) {
                match_filter = is_active;
            } else if (active_filter_ == FILTER_COMPLETED) {
                match_filter = (s.status == dlcore::Status::Completed);
            } else if (active_filter_ >= FILTER_VIDEO) {
                match_filter = (cat_idx == (active_filter_ - FILTER_VIDEO));
            }
            if (!match_filter) continue;

            if (use_query) {
                ensure_lower(v);
                if (v.name_lower.find(query_lower_) == std::string::npos &&
                    v.url_lower.find(query_lower_) == std::string::npos) {
                    continue;
                }
            }
            visible_.push_back(VisibleRow{i, &v, 0.0, v.pos_gen + 1 == gen ? v.pos : kNoPos});
        }
        snap_views_.swap(snap_views_next_);
        if (row_views_.size() > all_snaps_.size()) {
            std::erase_if(row_views_, [gen](const auto& kv) { return kv.second.seen_gen != gen; });
        }
        any_startable_ = any_startable;
        any_pausable_ = active_count > 0;
        any_completed_ = any_completed;
        last_active_count_ = active_count;
        last_total_speed_ = total_speed;

        sort_visible();

        for (std::size_t i = 0; i < visible_.size(); ++i) {
            visible_[i].view->pos = i;
            visible_[i].view->pos_gen = gen;
        }

        if (next_counts != filter_counts_) {
            filter_counts_ = next_counts;
            InvalidateRect(sidebar_, nullptr, FALSE);
        }

        suppress_sel_notify_ = true;
        const int count = static_cast<int>(visible_.size());
        // Re-sending an unchanged count still invalidates (and erases) the space below the
        // last row, so only tell the list when the count really changed.
        if (count != ListView_GetItemCount(list_view_)) {
            ListView_SetItemCountEx(list_view_, count, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
        }

        int new_sel_row = -1;
        if (prev_sel_id) {
            for (std::size_t i = 0; i < visible_.size(); ++i) {
                if (visible_[i].view->id == *prev_sel_id) {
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

        const bool empty_first = all_snaps_.empty();
        if (visible_.size() != shown_ids_.size() || force_list_redraw_ ||
            (visible_.empty() && empty_first != list_empty_first_)) {
            InvalidateRect(list_view_, nullptr, FALSE);
            force_list_redraw_ = false;
        } else {
            invalidate_changed_rows();
        }
        list_empty_first_ = empty_first;
        shown_ids_.resize(visible_.size());
        for (std::size_t i = 0; i < visible_.size(); ++i) shown_ids_[i] = visible_[i].view->id;

        update_detail_panel();
        update_button_states();
        update_status_bar(active_count, total_speed);

        if (compact_window_.is_visible()) {
            compact_window_.update_from_snapshots(all_snaps_);
        }
    }

    // Invalidates (without erase) only what changed on screen, given that the row count did
    // not change: a whole row where a different task now sits (a live sort reordered it),
    // otherwise just the cells whose displayed value changed. Off-screen rows keep their
    // stale text and are formatted when they are painted. shown_ids_ still holds the ids
    // the list showed before this refresh.
    void invalidate_changed_rows() {
        const int count = static_cast<int>(visible_.size());
        if (count == 0) return;
        const int top = std::max(0, ListView_GetTopIndex(list_view_));
        // +1 covers the partly visible row at the bottom.
        const int last = std::min(count - 1, top + ListView_GetCountPerPage(list_view_));
        for (int row = top; row <= last; ++row) {
            RowView& v = *visible_[static_cast<std::size_t>(row)].view;
            if (shown_ids_[static_cast<std::size_t>(row)] != v.id) {
                invalidate_list_row(row);
                continue;
            }
            const unsigned dirty = static_cast<unsigned>(v.visual_dirty | format_row_view(v));
            if (dirty == 0) continue;
            for (int col = 0; col < COL_COUNT; ++col) {
                if (dirty & (1u << col)) invalidate_list_cell(row, col);
            }
        }
    }

    void invalidate_list_cell(int row, int col) const {
        RECT rc{};
        if (!ListView_GetSubItemRect(list_view_, row, col, LVIR_BOUNDS, &rc)) return;
        // Sub-item 0's bounds are the whole row; the Name cell is the first column only.
        if (col == COL_NAME) rc.right = rc.left + ListView_GetColumnWidth(list_view_, COL_NAME);
        InvalidateRect(list_view_, &rc, FALSE);
    }

    void invalidate_list_row(int row) const {
        RECT rc{};
        if (row < 0 || !ListView_GetItemRect(list_view_, row, &rc, LVIR_BOUNDS)) return;
        RECT client{};
        GetClientRect(list_view_, &client);
        rc.left = client.left;
        rc.right = std::max(rc.right, client.right);
        InvalidateRect(list_view_, &rc, FALSE);
    }

    [[nodiscard]] const dlcore::Snapshot* selected_snapshot() const noexcept {
        if (!list_view_) return nullptr;
        const int idx = ListView_GetNextItem(list_view_, -1, LVNI_SELECTED);
        if (idx >= 0 && static_cast<std::size_t>(idx) < visible_.size()) {
            return &all_snaps_[visible_[static_cast<std::size_t>(idx)].snap];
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

    // Text of the statics we own, as last set, so a refresh neither round-trips
    // GetWindowText nor re-sets (and repaints) an unchanged control.
    [[nodiscard]] std::wstring_view cached_text(HWND w) const {
        const auto it = text_cache_.find(w);
        return it == text_cache_.end() ? std::wstring_view{} : std::wstring_view(it->second);
    }

    bool set_text_if_changed(HWND w, std::wstring_view text) {
        if (!w) return false;
        auto [it, inserted] = text_cache_.try_emplace(w);
        if (!inserted && it->second == text) return false;
        it->second.assign(text);
        SetWindowTextW(w, it->second.c_str());
        return true;
    }

    void update_detail_panel() {
        const auto* s = selected_snapshot();
        const bool want_visible = (s != nullptr);
        if (want_visible != detail_visible_) {
            detail_visible_ = want_visible;
            layout();
        }
        if (!s) {
            detail_has_error_ = false;
            seg_bar_.set_data({}, theme::kSegmentFill, {});
            return;
        }

        set_text_if_changed(detail_name_, utf8_to_wide(s->name));
        set_text_if_changed(detail_url_, utf8_to_wide(s->url));
        set_text_if_changed(
            detail_path_, std::wstring(I18n::tr(StrKey::DetailSavedTo)) + L": " + s->path.wstring());

        std::wstring size_text = human_size_w(s->downloaded);
        if (s->total) size_text += L" / " + human_size_w(*s->total);
        if (s->speed > 1.0) {
            size_text += L"  ↓ " + human_size_w(static_cast<std::uint64_t>(s->speed)) + L"/s";
        }
        set_text_if_changed(detail_size_, size_text);

        std::wstring meta_text;
        meta_text.reserve(128);
        meta_text += I18n::tr(StrKey::DetailConnsLabel);
        meta_text += L": " + std::to_wstring(s->active_connections) + L"/" + std::to_wstring(s->connections);
        meta_text += L"      ";
        meta_text += I18n::tr(StrKey::DetailResumeLabel);
        meta_text += L": ";
        meta_text += I18n::tr(s->resumable ? StrKey::DetailYes : StrKey::DetailNo);
        meta_text += L"      ";
        meta_text += I18n::tr(StrKey::DetailPriorityLabel);
        meta_text += L": ";
        meta_text += priority_label(s->priority);
        meta_text += L"      ";
        meta_text += I18n::tr(StrKey::DetailLimitLabel);
        meta_text += L": ";
        if (s->speed_limit > 0) {
            meta_text += human_size_w(s->speed_limit) + L"/s";
        } else {
            meta_text += I18n::tr(StrKey::DetailUnlimited);
        }
        // The meta static is as wide as its text; re-place just that line, not the window.
        if (set_text_if_changed(detail_meta_, meta_text)) place_detail_meta();
        detail_has_error_ = s->error.has_value() && !s->error->empty();
        set_text_if_changed(detail_error_, detail_has_error_ ? utf8_to_wide(*s->error) : std::wstring());

        if (s->verification.has_value() != detail_has_verify_) {
            detail_has_verify_ = s->verification.has_value();
            layout();
        }
        std::wstring verify_text(verify_label(s->verification));
        if (s->verification && s->verification->algo) {
            verify_text += L"      " + utf8_to_wide(std::string(dlcore::algo_name(*s->verification->algo)));
        }
        if (s->verification && !s->verification->source.empty()) {
            verify_text += L"      " + utf8_to_wide(s->verification->source);
        }
        const COLORREF prev_verify_color = detail_verify_color_;
        detail_verify_color_ = s->verification ? theme::verify_color(s->verification->state)
                                               : theme::kTextBody;
        if (s->verification && s->verification->state != dlcore::VerifyState::Verified &&
            s->verification->state != dlcore::VerifyState::Failed) {
            detail_verify_color_ = theme::kTextBody;
        }
        if (!set_text_if_changed(detail_verify_, verify_text) && prev_verify_color != detail_verify_color_) {
            InvalidateRect(detail_verify_, nullptr, FALSE);
        }

        std::vector<SegmentSlice> slices;
        if (s->status == dlcore::Status::Verifying) {
            slices.push_back(SegmentSlice{0.0f, 1.0f, std::clamp(s->verify_progress, 0.0f, 1.0f)});
        } else if (s->total && *s->total > 0) {
            if (!s->segments.empty()) {
                slices.reserve(s->segments.size());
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
        seg_bar_.set_data(std::move(slices), theme::kSegmentFill, {});
    }

    void update_status_bar(std::size_t active_count, double total_speed_bps) {
        std::wstring line = format_two_counts(
            I18n::tr(StrKey::StatusCountsFmt), all_snaps_.size(), active_count);
        line += L"  ·  ";
        line += I18n::tr(StrKey::StatusTrafficMode);
        line += traffic_mode_label(manager_.settings().traffic_mode);
        // The status text is as wide as its text; re-place just the status line.
        if (set_text_if_changed(status_text_, line)) place_status_text();
        set_text_if_changed(status_hint_, I18n::tr(StrKey::StatusDblClickHint));

        set_text_if_changed(
            speed_label_,
            L"↓ " + human_size_w(static_cast<std::uint64_t>(std::max(0.0, total_speed_bps))) + L"/s");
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
            case kIdcBtnDetailPreview:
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
            case kIdcBtnTools:
                show_tools_menu();
                break;
            case kIdcBtnStatusTray:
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
            case kIdcBtnStatusExit:
            case IDM_EXIT:
                DestroyWindow(hwnd_);
                break;
            default:
                break;
        }
    }

    void show_tools_menu() {
        UniqueMenu menu(CreatePopupMenu());
        AppendMenuW(menu.get(), MF_STRING, IDM_IMPORT_QUEUE, I18n::tr(StrKey::MenuImportQueue).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_EXPORT_QUEUE, I18n::tr(StrKey::MenuExportQueue).data());
        AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu.get(), MF_STRING, IDM_REGISTER_BROWSER, I18n::tr(StrKey::MenuRegisterBrowser).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_UNREGISTER_BROWSER, I18n::tr(StrKey::MenuUnregisterBrowser).data());
        AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu.get(), MF_STRING, IDM_TOGGLE_LANG, I18n::tr(StrKey::MenuToggleLang).data());
        AppendMenuW(menu.get(), MF_STRING, IDM_ABOUT, I18n::tr(StrKey::MenuAbout).data());
        HWND btn = GetDlgItem(hwnd_, kIdcBtnTools);
        RECT brc{};
        GetWindowRect(btn, &brc);
        TPMPARAMS tpm{};
        tpm.cbSize = sizeof(tpm);
        tpm.rcExclude = brc;
        TrackPopupMenuEx(menu.get(), TPM_LEFTALIGN | TPM_TOPALIGN | TPM_VERTICAL, brc.left, brc.bottom,
                         hwnd_, &tpm);
    }

    // Upstream ToolButton: 28px icon above a 12px label; hover #eaf4fd, pressed #d6e9fb,
    // disabled at 35% opacity. The icon is a filled disc in the action colour with the
    // existing SVG glyph rendered white on top (the upstream icon style).
    void draw_icon_button(const DRAWITEMSTRUCT& dis, const ButtonEntry& btn) {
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

    // Upstream SideItem: 32px rounded row, 9px colour dot, label, grey count on the right.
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

    // Row background (alternating, hover, selected) drawn once per item; rounded highlight.
    void draw_listview_row_bg(NMLVCUSTOMDRAW* lvcd) {
        const int row = static_cast<int>(lvcd->nmcd.dwItemSpec);
        RECT rc{};
        if (!ListView_GetItemRect(list_view_, row, &rc, LVIR_BOUNDS)) return;
        RECT client{};
        GetClientRect(list_view_, &client);
        rc.left = client.left;
        rc.right = std::max(rc.right, client.right);
        HDC hdc = lvcd->nmcd.hdc;
        const bool selected =
            (ListView_GetItemState(list_view_, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
        const bool hovered = (!selected && row == hovered_list_row_);
        FillRect(hdc, &rc, (row % 2 == 1) ? bg_row_alt_brush_.get() : bg_surface_brush_.get());
        if (selected || hovered) {
            RECT hi = rc;
            InflateRect(&hi, -scale_px(4, dpi_), -scale_px(2, dpi_));
            rounded::fill(hdc, hi, scale_px(6, dpi_), selected ? theme::kBgSelected : theme::kBgRowHover);
        }
    }

    void draw_list_empty_state(HDC hdc) {
        RECT rc{};
        GetClientRect(list_view_, &rc);
        if (HWND hdr = ListView_GetHeader(list_view_)) {
            RECT hr{};
            GetWindowRect(hdr, &hr);
            rc.top += hr.bottom - hr.top;
        }
        const bool first = all_snaps_.empty();
        const std::wstring_view title = I18n::tr(first ? StrKey::EmptyTitleFirst : StrKey::EmptyTitleFiltered);
        const std::wstring_view body = I18n::tr(first ? StrKey::EmptyBodyFirst : StrKey::EmptyBodyFiltered);
        const int mid = (rc.top + rc.bottom) / 2;
        SetBkMode(hdc, TRANSPARENT);
        HGDIOBJ old = SelectObject(hdc, font_speed_.get());
        SetTextColor(hdc, theme::kTextPrimary);
        RECT t{rc.left + scale_px(24, dpi_), mid - scale_px(30, dpi_), rc.right - scale_px(24, dpi_), mid};
        DrawTextW(hdc, title.data(), static_cast<int>(title.size()), &t,
                  DT_CENTER | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(hdc, font_.get());
        SetTextColor(hdc, theme::kTextSecondary);
        RECT b{t.left, mid + scale_px(8, dpi_), t.right, mid + scale_px(60, dpi_)};
        DrawTextW(hdc, body.data(), static_cast<int>(body.size()), &b,
                  DT_CENTER | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(hdc, old);
    }

    // Cell content only; the row background is painted at CDDS_ITEMPREPAINT.
    LRESULT draw_listview_subitem(NMLVCUSTOMDRAW* lvcd) {
        const int row = static_cast<int>(lvcd->nmcd.dwItemSpec);
        if (row < 0 || static_cast<std::size_t>(row) >= visible_.size()) {
            return CDRF_DODEFAULT;
        }
        RowView& v = *visible_[static_cast<std::size_t>(row)].view;
        format_row_view(v);  // no-op unless this row changed while it was off screen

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
        IntersectClipRect(hdc, rc.left, rc.top, rc.right, rc.bottom);
        SetBkMode(hdc, TRANSPARENT);
        const int row_h = rc.bottom - rc.top;
        const int pad = scale_px(kCellPad, dpi_);
        RECT trc{rc.left + pad, rc.top, rc.right - pad / 2, rc.bottom};
        auto draw_text = [&](std::wstring_view text, COLORREF color, HFONT font, UINT align) {
            SelectObject(hdc, font);
            SetTextColor(hdc, color);
            DrawTextW(hdc, text.data(), static_cast<int>(text.size()), &trc,
                      align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        };
        const dlcore::Status status = v.progress_in.status;

        switch (lvcd->iSubItem) {
            case COL_NAME: {
                const int bar_w = scale_px(6, dpi_);
                const int bar_h = scale_px(22, dpi_);
                const RECT bar{rc.left + pad, rc.top + (row_h - bar_h) / 2,
                               rc.left + pad + bar_w, rc.top + (row_h - bar_h) / 2 + bar_h};
                rounded::fill(hdc, bar, scale_px(3, dpi_), theme::category_color(v.category));
                trc.left = bar.right + scale_px(8, dpi_);
                draw_text(v.name, RGB(0x1D, 0x1D, 0x1D), font_.get(), DT_LEFT);
                break;
            }
            case COL_SIZE:
                draw_text(v.size, theme::kTextCell, font_.get(), DT_LEFT);
                break;
            case COL_PROGRESS: {
                const int text_w = scale_px(44, dpi_);
                const int bar_h = scale_px(14, dpi_);
                const RECT bar{rc.left + pad, rc.top + (row_h - bar_h) / 2,
                               rc.right - pad / 2 - text_w - scale_px(6, dpi_),
                               rc.top + (row_h - bar_h) / 2 + bar_h};
                rounded::progress(hdc, bar, v.fraction, theme::kBgTrack, theme::progress_color(status));
                trc.left = bar.right;
                draw_text(v.progress, theme::kTextCell, font_small_.get(), DT_RIGHT);
                break;
            }
            case COL_SPEED:
                draw_text(v.speed_text, v.speed > 1.0 ? theme::kAccent : theme::kTextFaint, font_.get(), DT_LEFT);
                break;
            case COL_ETA:
                draw_text(v.eta_text, theme::kTextCell, font_.get(), DT_LEFT);
                break;
            case COL_STATUS:
                draw_text(status_label(status), theme::status_text_color(status), font_.get(), DT_LEFT);
                break;
            case COL_INTEGRITY: {
                COLORREF color = theme::kTextMuted;
                if (v.verify_rank == static_cast<int>(dlcore::VerifyState::Verified)) color = theme::kSuccess;
                if (v.verify_rank == static_cast<int>(dlcore::VerifyState::Failed)) color = theme::kDanger;
                draw_text(verify_label(v.verify_rank), color, font_small_.get(), DT_LEFT);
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
            if (!(di->item.mask & LVIF_TEXT) || !di->item.pszText || di->item.cchTextMax <= 0) return 0;
            RowView& v = *visible_[row].view;
            format_row_view(v);
            std::wstring_view text;
            switch (di->item.iSubItem) {
                case COL_NAME: text = v.name; break;
                case COL_SIZE: text = v.size; break;
                case COL_PROGRESS: text = v.progress; break;
                case COL_SPEED: text = v.speed_text; break;
                case COL_ETA: text = v.eta_text; break;
                case COL_STATUS: text = status_label(v.progress_in.status); break;
                case COL_INTEGRITY: text = verify_label(v.verify_rank); break;
            }
            const std::size_t n = std::min(text.size(), static_cast<std::size_t>(di->item.cchTextMax - 1));
            std::copy_n(text.data(), n, di->item.pszText);
            di->item.pszText[n] = L'\0';
            return 0;
        }

        if (hdr->code == NM_CUSTOMDRAW) {
            auto* lvcd = reinterpret_cast<NMLVCUSTOMDRAW*>(hdr);
            // After keyboard focus moves to a row with a truncated name, the list's label-tip
            // timer runs custom draw for that row on a plain window DC, outside WM_PAINT, to
            // measure the label. Painting the row background there blanked every cell of the
            // focused row except the name, directly on screen, until the cells were next
            // repainted. Only paint when the list is actually rendering.
            if (!list_rendering_) return CDRF_DODEFAULT;
            switch (lvcd->nmcd.dwDrawStage) {
                case CDDS_PREPAINT:
                    return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
                case CDDS_POSTPAINT:
                    if (visible_.empty()) draw_list_empty_state(lvcd->nmcd.hdc);
                    return CDRF_DODEFAULT;
                case CDDS_ITEMPREPAINT:
                    draw_listview_row_bg(lvcd);
                    // We paint selection/focus ourselves; stop the theme drawing its own.
                    lvcd->nmcd.uItemState &= ~static_cast<UINT>(CDIS_SELECTED | CDIS_FOCUS | CDIS_HOT);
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
                update_status_bar(last_active_count_, last_total_speed_);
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

    void paint_window(HDC hdc, const RECT& client) {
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
            if (msg == WM_ERASEBKGND) {
                // Never erase on screen. With LVS_EX_DOUBLEBUFFER the list's WM_PAINT renders
                // every pixel of the update region (rows and the empty space below them, in
                // the list's background colour) off screen and copies it out in one blit.
                // Filling here drew straight onto the screen first, so every row - text
                // included - blinked to blank before the buffered paint covered it again.
                // That happened on each refresh: re-sending the item count invalidates the
                // space below the last row with erase, and the erase flag is per window, so
                // the whole pending update region was cleared.
                return 1;
            }
            if (msg == WM_PAINT || msg == WM_PRINTCLIENT || msg == WM_PRINT) {
                const bool outer = self->list_rendering_;
                self->list_rendering_ = true;
                const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
                self->list_rendering_ = outer;
                return r;
            }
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
                    // Not ListView_RedrawItems: it invalidates with erase.
                    self->invalidate_list_row(old_row);
                    self->invalidate_list_row(next_row);
                }
            } else if (msg == WM_MOUSELEAVE && self->hovered_list_row_ != -1) {
                const int old_row = self->hovered_list_row_;
                self->hovered_list_row_ = -1;
                self->invalidate_list_row(old_row);
            }
        }
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            // DefWindowProc stores the window text; returning TRUE here left the title empty.
            return DefWindowProcW(hwnd, msg, wp, lp);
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
                RECT client{};
                GetClientRect(hwnd, &client);
                const int cw = client.right - client.left;
                const int ch = client.bottom - client.top;
                UniqueDc mem(CreateCompatibleDC(dc));
                UniqueBitmap bmp(CreateCompatibleBitmap(dc, std::max(1, cw), std::max(1, ch)));
                if (mem && bmp) {
                    HGDIOBJ old = SelectObject(mem.get(), bmp.get());
                    self->paint_window(mem.get(), client);
                    BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left,
                           ps.rcPaint.bottom - ps.rcPaint.top, mem.get(), ps.rcPaint.left,
                           ps.rcPaint.top, SRCCOPY);
                    SelectObject(mem.get(), old);
                } else {
                    self->paint_window(dc, client);
                }
                EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_GETMINMAXINFO: {
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
                mmi->ptMinTrackSize.x = scale_px(900, self->dpi_);
                mmi->ptMinTrackSize.y = scale_px(560, self->dpi_);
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
                    mis->itemHeight = static_cast<UINT>(self->sidebar_item_height(static_cast<int>(mis->itemID)));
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
                SetBkMode(hdc, OPAQUE);
                if (ctl == self->speed_label_) {
                    SetBkColor(hdc, theme::kBgSurface);
                    SetTextColor(hdc, theme::kAccent);
                    return reinterpret_cast<LRESULT>(self->bg_surface_brush_.get());
                }
                if (ctl == self->status_text_ || ctl == self->status_hint_) {
                    SetBkColor(hdc, theme::kBgStatusBar);
                    SetTextColor(hdc, ctl == self->status_text_ ? theme::kTextCell : theme::kTextSecondary);
                    return reinterpret_cast<LRESULT>(self->bg_status_brush_.get());
                }
                SetBkColor(hdc, theme::kBgDetails);
                COLORREF color = theme::kTextBody;
                if (ctl == self->detail_name_) {
                    color = theme::kTextPrimary;
                } else if (ctl == self->detail_url_) {
                    color = theme::kTextUrl;
                } else if (ctl == self->detail_error_) {
                    color = theme::kDanger;
                } else if (ctl == self->detail_verify_) {
                    color = self->detail_verify_color_;
                } else if (ctl == self->detail_seg_label_) {
                    color = theme::kTextFaint;
                }
                SetTextColor(hdc, color);
                return reinterpret_cast<LRESULT>(self->bg_details_brush_.get());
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
                if (wp == TIMER_UI_TICK) {
                    self->schedule_refresh();
                } else if (wp == kTimerRefreshDefer) {
                    self->refresh_ui();  // kills the one-shot timer
                }
                return 0;

            case WM_APP_REFRESH:
                self->schedule_refresh();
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
                        wchar_t qbuf[256]{};
                        GetWindowTextW(self->search_edit_, qbuf, ARRAYSIZE(qbuf));
                        self->query_lower_ = dlcore::to_lower_ascii(wide_to_utf8(qbuf));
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
                KillTimer(hwnd, kTimerRefreshDefer);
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
    HWND detail_path_{nullptr};
    HWND detail_size_{nullptr};
    HWND detail_error_{nullptr};
    HWND detail_verify_{nullptr};
    HWND detail_seg_label_{nullptr};
    HWND seg_bar_hwnd_{nullptr};
    HWND speed_label_{nullptr};
    HWND status_text_{nullptr};
    HWND status_hint_{nullptr};
    HWND hovered_btn_{nullptr};

    std::vector<ButtonEntry> buttons_;
    std::vector<TextButtonEntry> detail_buttons_;
    std::vector<TextButtonEntry> status_buttons_;
    std::vector<int> toolbar_seps_;
    SegmentBarControl seg_bar_;

    UniqueMenu menu_bar_;
    UniqueFont font_;
    UniqueFont font_bold_;
    UniqueFont font_small_;
    UniqueFont font_tiny_;
    UniqueFont font_title_;
    UniqueFont font_speed_;
    UniqueBrush bg_details_brush_;
    UniqueBrush bg_status_brush_;
    UniqueBrush bg_window_brush_;
    UniqueBrush bg_surface_brush_;
    UniqueBrush bg_row_alt_brush_;
    UniqueBrush bg_sidebar_brush_;
    UniqueIcon icon_small_;
    UniqueIcon icon_big_;
    UniqueImageList list_row_iml_;

    RECT search_box_rc_{};
    RECT search_icon_rc_{};
    RECT detail_card_rc_{};
    RECT toolbar_rc_{};
    RECT status_rc_{};
    RECT sidebar_card_rc_{};
    COLORREF detail_verify_color_{theme::kTextBody};
    bool detail_visible_{false};
    bool detail_has_verify_{false};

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
    // True while the list itself renders (WM_PAINT / WM_PRINTCLIENT); custom draw outside
    // that is comctl32 measuring a label on a screen DC and must not paint.
    bool list_rendering_{false};
    int sort_col_{-1};
    bool sort_asc_{true};

    std::string last_clipboard_url_;
    std::array<std::size_t, FILTER_COUNT> filter_counts_{};
    std::vector<dlcore::Snapshot> all_snaps_;

    // List model (see refresh_ui).
    std::unordered_map<std::uint64_t, RowView> row_views_;
    std::vector<RowView*> snap_views_;       // row_views_ entry for each all_snaps_ index
    std::vector<RowView*> snap_views_next_;  // scratch for the next refresh
    std::vector<VisibleRow> visible_;
    std::vector<std::uint64_t> shown_ids_;   // ids in the order the list last showed them
    std::uint32_t refresh_gen_{0};
    std::string query_lower_;
    bool force_list_redraw_{false};
    bool list_empty_first_{true};
    std::size_t last_active_count_{0};
    double last_total_speed_{0.0};
    bool any_startable_{false};
    bool any_pausable_{false};
    bool any_completed_{false};
    ULONGLONG last_refresh_ms_{0};
    bool refresh_deferred_{false};
    std::uint64_t preview_check_id_{0};
    ULONGLONG preview_check_ms_{0};
    bool preview_check_valid_{false};
    bool preview_exists_{false};
    std::unordered_map<HWND, std::wstring> text_cache_;
    RECT detail_meta_row_{};  // line holding the detail meta and error statics
    int status_buttons_left_{0};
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
