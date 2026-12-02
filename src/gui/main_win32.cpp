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

#include "dlcore/ipc.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/util.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "segment_bar.hpp"

#include <algorithm>
#include <cstring>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace dl::ui {

namespace {

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

void enable_per_monitor_dpi() noexcept {
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using SetCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        if (auto fn = reinterpret_cast<SetCtxFn>(
                GetProcAddress(user32, "SetProcessDpiAwarenessContext"))) {
            if (fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
        }
        using SetAwareFn = BOOL(WINAPI*)();
        if (auto fb = reinterpret_cast<SetAwareFn>(GetProcAddress(user32, "SetProcessDPIAware"))) {
            fb();
        }
    }
}

UINT query_dpi(HWND hwnd) noexcept {
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using GetDpiFn = UINT(WINAPI*)(HWND);
        if (auto fn = reinterpret_cast<GetDpiFn>(GetProcAddress(user32, "GetDpiForWindow"))) {
            if (const UINT d = fn(hwnd); d > 0) return d;
        }
    }
    return 96U;
}

int scale_px(int px, UINT dpi) noexcept {
    return MulDiv(px, static_cast<int>(dpi), 96);
}

HFONT create_ui_font(UINT dpi, int pt, int weight = FW_NORMAL) noexcept {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(pt, static_cast<int>(dpi), 72);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lstrcpynW(lf.lfFaceName, L"Segoe UI", LF_FACESIZE);
    return CreateFontIndirectW(&lf);
}

HICON create_app_icon() noexcept {
    constexpr int kSize = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = kSize;
    bi.bV5Height = -kSize;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    HBITMAP mask = CreateBitmap(kSize, kSize, 1, 1, nullptr);
    ReleaseDC(nullptr, hdc);
    if (!color || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    auto* px = static_cast<std::uint32_t*>(bits);
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            // Rounded blue square (#1565C0) with white downward arrow
            const bool in_stem = (x >= 13 && x <= 18 && y >= 6 && y <= 18);
            const bool in_head = (y >= 17 && y <= 24 && std::abs(x - 16) <= (24 - y));
            const bool in_bar = (y >= 26 && y <= 27 && x >= 8 && x <= 23);
            px[y * kSize + x] = (in_stem || in_head || in_bar) ? 0xFFFFFFFFU : 0xFF1565C0U;
        }
    }

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = color;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

void reveal_in_explorer(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHParseDisplayName(path.wstring().c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        CoTaskMemFree(pidl);
    }
}

void copy_text_to_clipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* ptr = GlobalLock(hmem)) {
            std::memcpy(ptr, text.c_str(), bytes);
            GlobalUnlock(hmem);
            SetClipboardData(CF_UNICODETEXT, hmem);
        }
    }
    CloseClipboard();
}

std::wstring read_clipboard_text(HWND hwnd) {
    if (!OpenClipboard(hwnd)) return {};
    std::wstring out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* ptr = static_cast<const wchar_t*>(GlobalLock(h))) {
            out = ptr;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

std::wstring status_label(dlcore::Status st) {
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

std::wstring verify_label(const std::optional<dlcore::Verification>& v) {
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

class MainWindow {
public:
    MainWindow(HINSTANCE hinst, std::filesystem::path state_dir)
        : hinst_(hinst),
          state_dir_(std::move(state_dir)),
          manager_(state_dir_),
          ipc_(state_dir_, [this](const dlcore::IpcCommand& cmd) { on_ipc(cmd); }) {}

    ~MainWindow() {
        remove_tray();
        ipc_.stop();
        manager_.shutdown();
        if (font_) DeleteObject(font_);
        if (icon_) DestroyIcon(icon_);
    }

    bool create() {
        SegmentBarControl::register_class(hinst_);
        icon_ = create_app_icon();

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &MainWindow::wnd_proc;
        wc.hInstance = hinst_;
        wc.hIcon = icon_;
        wc.hIconSm = icon_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = L"DownloaderCppMainWnd";
        RegisterClassExW(&wc);

        WNDCLASSEXW cwc{};
        cwc.cbSize = sizeof(cwc);
        cwc.lpfnWndProc = &MainWindow::compact_proc;
        cwc.hInstance = hinst_;
        cwc.hIcon = icon_;
        cwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cwc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        cwc.lpszClassName = L"DownloaderCppCompactWnd";
        RegisterClassExW(&cwc);

        hwnd_ = CreateWindowExW(
            0, L"DownloaderCppMainWnd", I18n::tr(StrKey::AppTitle).data(),
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1080, 680,
            nullptr, nullptr, hinst_, this);
        if (!hwnd_) return false;

        DragAcceptFiles(hwnd_, TRUE);
        add_tray();
        (void)ipc_.start();
        manager_.set_on_change([this]() { request_refresh(); });
        SetTimer(hwnd_, TIMER_UI_TICK, 500, nullptr);
        refresh_ui();
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
        return true;
    }

    HWND hwnd() const noexcept { return hwnd_; }

private:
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
                ShowWindow(hwnd_, SW_RESTORE);
                SetForegroundWindow(hwnd_);
            } else if (cmd.cmd == "add") {
                for (const auto& item : cmd.downloads) {
                    dlcore::NewDownload nd;
                    nd.url = item.url;
                    nd.referer = item.referrer;
                    nd.suggested_name = item.filename;
                    nd.cookie = item.cookie;
                    if (item.checksum) nd.checksum = dlcore::Checksum::guess(*item.checksum);
                    (void)manager_.try_add(std::move(nd));
                }
                ShowWindow(hwnd_, SW_RESTORE);
                SetForegroundWindow(hwnd_);
            }
        }
        refresh_ui();
    }

    void add_tray() {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY_CALLBACK;
        nid.hIcon = icon_;
        lstrcpynW(nid.szTip, L"Downloader C++20", ARRAYSIZE(nid.szTip));
        Shell_NotifyIconW(NIM_ADD, &nid);
        tray_added_ = true;
    }

    void remove_tray() {
        if (!tray_added_ || !hwnd_) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        tray_added_ = false;
    }

    void apply_font(HWND child) const {
        if (child && font_) SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    }

    void create_children() {
        dpi_ = query_dpi(hwnd_);
        font_ = create_ui_font(dpi_, 9);

        const std::pair<int, StrKey> buttons[] = {
            {IDC_BTN_ADD, StrKey::TbAdd},
            {IDC_BTN_START, StrKey::TbStart},
            {IDC_BTN_PAUSE, StrKey::TbPause},
            {IDC_BTN_START_ALL, StrKey::TbStartAll},
            {IDC_BTN_PAUSE_ALL, StrKey::TbPauseAll},
            {IDC_BTN_DELETE, StrKey::TbDelete},
            {IDC_BTN_CLEAR, StrKey::TbClearCompleted},
            {IDC_BTN_SETTINGS, StrKey::TbSettings},
            {IDC_BTN_COMPACT, StrKey::TbCompact},
            {IDC_BTN_LANG, StrKey::TbLang},
        };
        for (const auto& [id, key] : buttons) {
            HWND b = CreateWindowExW(
                0, L"BUTTON", I18n::tr(key).data(),
                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                0, 0, 80, 28, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
            apply_font(b);
            tb_buttons_.push_back(b);
        }

        search_edit_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            0, 0, 220, 26, hwnd_, reinterpret_cast<HMENU>(IDC_SEARCH_EDIT), hinst_, nullptr);
        apply_font(search_edit_);
        SendMessageW(search_edit_, EM_SETCUEBANNER, FALSE,
                     reinterpret_cast<LPARAM>(I18n::tr(StrKey::SearchPlaceholder).data()));

        sidebar_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | LBS_NOTIFY | WS_VSCROLL,
            0, 0, 170, 400, hwnd_, reinterpret_cast<HMENU>(IDC_SIDEBAR_LIST), hinst_, nullptr);
        apply_font(sidebar_);
        populate_sidebar();

        list_view_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            0, 0, 800, 400, hwnd_, reinterpret_cast<HMENU>(IDC_DOWNLOAD_LIST), hinst_, nullptr);
        apply_font(list_view_);
        ListView_SetExtendedListViewStyle(
            list_view_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
        setup_columns();

        detail_name_ = CreateWindowExW(
            0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS,
            0, 0, 400, 22, hwnd_, reinterpret_cast<HMENU>(IDC_DETAIL_NAME), hinst_, nullptr);
        apply_font(detail_name_);

        detail_meta_ = CreateWindowExW(
            0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS,
            0, 0, 400, 20, hwnd_, reinterpret_cast<HMENU>(IDC_DETAIL_META), hinst_, nullptr);
        apply_font(detail_meta_);

        HWND seg_hwnd = CreateWindowExW(
            WS_EX_STATICEDGE, SegmentBarControl::kClassName, L"",
            WS_CHILD | WS_VISIBLE,
            0, 0, 400, 18, hwnd_, reinterpret_cast<HMENU>(IDC_DETAIL_SEGBAR), hinst_, nullptr);
        seg_bar_.attach(seg_hwnd);
        seg_bar_hwnd_ = seg_hwnd;

        status_bar_ = CreateWindowExW(
            0, STATUSCLASSNAMEW, I18n::tr(StrKey::StatusHint).data(),
            WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_STATUS_BAR), hinst_, nullptr);
    }

    void populate_sidebar() {
        SendMessageW(sidebar_, LB_RESETCONTENT, 0, 0);
        const StrKey keys[FILTER_COUNT] = {
            StrKey::FilterAll, StrKey::FilterActive, StrKey::FilterCompleted,
            StrKey::CatVideo, StrKey::CatMusic, StrKey::CatArchives,
            StrKey::CatDocuments, StrKey::CatPrograms, StrKey::CatImages, StrKey::CatOther,
        };
        for (int i = 0; i < FILTER_COUNT; ++i) {
            SendMessageW(sidebar_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(I18n::tr(keys[i]).data()));
        }
        SendMessageW(sidebar_, LB_SETCURSEL, active_filter_, 0);
    }

    void setup_columns() {
        while (ListView_DeleteColumn(list_view_, 0)) {}
        const std::pair<StrKey, int> cols[COL_COUNT] = {
            {StrKey::ColName, 260},
            {StrKey::ColSize, 90},
            {StrKey::ColProgress, 120},
            {StrKey::ColSpeed, 95},
            {StrKey::ColEta, 80},
            {StrKey::ColStatus, 95},
            {StrKey::ColIntegrity, 105},
        };
        for (int i = 0; i < COL_COUNT; ++i) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.cx = scale_px(cols[i].second, dpi_);
            col.pszText = const_cast<LPWSTR>(I18n::tr(cols[i].first).data());
            col.iSubItem = i;
            ListView_InsertColumn(list_view_, i, &col);
        }
    }

    void update_language_texts() {
        SetWindowTextW(hwnd_, I18n::tr(StrKey::AppTitle).data());
        const StrKey keys[] = {
            StrKey::TbAdd, StrKey::TbStart, StrKey::TbPause, StrKey::TbStartAll, StrKey::TbPauseAll,
            StrKey::TbDelete, StrKey::TbClearCompleted, StrKey::TbSettings, StrKey::TbCompact, StrKey::TbLang,
        };
        for (std::size_t i = 0; i < tb_buttons_.size(); ++i) {
            SetWindowTextW(tb_buttons_[i], I18n::tr(keys[i]).data());
        }
        SendMessageW(search_edit_, EM_SETCUEBANNER, FALSE,
                     reinterpret_cast<LPARAM>(I18n::tr(StrKey::SearchPlaceholder).data()));
        populate_sidebar();
        setup_columns();
        SendMessageW(status_bar_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(I18n::tr(StrKey::StatusHint).data()));
        refresh_ui();
    }

    void layout() {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        const int pad = scale_px(8, dpi_);
        const int tb_h = scale_px(30, dpi_);
        const int sb_h = scale_px(24, dpi_);
        const int detail_h = scale_px(82, dpi_);
        const int side_w = scale_px(165, dpi_);

        int x = pad;
        for (HWND b : tb_buttons_) {
            const int bw = scale_px(76, dpi_);
            MoveWindow(b, x, pad, bw, tb_h, TRUE);
            x += bw + scale_px(4, dpi_);
        }
        const int search_w = std::max(scale_px(140, dpi_), w - x - pad);
        MoveWindow(search_edit_, x, pad + scale_px(2, dpi_), search_w, tb_h - scale_px(4, dpi_), TRUE);

        const int body_y = pad + tb_h + pad;
        const int body_h = std::max(100, h - body_y - sb_h - detail_h - pad * 2);
        MoveWindow(sidebar_, pad, body_y, side_w, body_h + detail_h + pad, TRUE);
        MoveWindow(list_view_, pad + side_w + pad, body_y,
                   std::max(100, w - side_w - pad * 3), body_h, TRUE);

        const int dx = pad + side_w + pad;
        const int dw = std::max(100, w - side_w - pad * 3);
        const int dy = body_y + body_h + pad;
        MoveWindow(detail_name_, dx, dy, dw, scale_px(22, dpi_), TRUE);
        MoveWindow(detail_meta_, dx, dy + scale_px(24, dpi_), dw, scale_px(20, dpi_), TRUE);
        MoveWindow(seg_bar_hwnd_, dx, dy + scale_px(48, dpi_), dw, scale_px(20, dpi_), TRUE);

        SendMessageW(status_bar_, WM_SIZE, 0, 0);
    }

    void refresh_ui() {
        refresh_pending_.store(false, std::memory_order_release);
        all_snaps_ = manager_.snapshots();

        wchar_t qbuf[256]{};
        GetWindowTextW(search_edit_, qbuf, ARRAYSIZE(qbuf));
        const std::string query = dlcore::to_lower_ascii(wide_to_utf8(qbuf));

        visible_.clear();
        double total_speed = 0.0;
        for (const auto& s : all_snaps_) {
            total_speed += s.speed;
            bool match_filter = true;
            if (active_filter_ == FILTER_ACTIVE) {
                match_filter = (s.status == dlcore::Status::Queued ||
                                s.status == dlcore::Status::Downloading ||
                                s.status == dlcore::Status::Verifying);
            } else if (active_filter_ == FILTER_COMPLETED) {
                match_filter = (s.status == dlcore::Status::Completed);
            } else if (active_filter_ >= FILTER_VIDEO) {
                match_filter = (dlcore::category_index(s.category) == (active_filter_ - FILTER_VIDEO));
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

        ListView_SetItemCountEx(
            list_view_, static_cast<int>(visible_.size()), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
        InvalidateRect(list_view_, nullptr, FALSE);
        update_detail_panel();

        if (compact_hwnd_ && IsWindowVisible(compact_hwnd_)) {
            std::wostringstream oss;
            oss << L"Downloader · " << utf8_to_wide(dlcore::human_size(static_cast<std::uint64_t>(total_speed)))
                << L"/s · " << visible_.size() << L" items";
            SetWindowTextW(compact_hwnd_, oss.str().c_str());
            InvalidateRect(compact_hwnd_, nullptr, TRUE);
        }
    }

    const dlcore::Snapshot* selected_snapshot() const {
        const int idx = ListView_GetNextItem(list_view_, -1, LVNI_SELECTED);
        if (idx >= 0 && static_cast<std::size_t>(idx) < visible_.size()) {
            return &visible_[static_cast<std::size_t>(idx)];
        }
        return nullptr;
    }

    void update_detail_panel() {
        const auto* s = selected_snapshot();
        if (!s) {
            SetWindowTextW(detail_name_, L"");
            SetWindowTextW(detail_meta_, L"");
            seg_bar_.set_data({}, RGB(0x42, 0xA5, 0xF5));
            return;
        }
        SetWindowTextW(detail_name_, utf8_to_wide(s->name + " — " + s->url).c_str());
        std::ostringstream meta;
        meta << dlcore::human_size(s->downloaded);
        if (s->total) meta << " / " << dlcore::human_size(*s->total);
        meta << " · " << s->active_connections << "/" << s->connections << " conn";
        if (s->error) meta << " · " << *s->error;
        SetWindowTextW(detail_meta_, utf8_to_wide(meta.str()).c_str());

        std::vector<SegmentSlice> slices;
        if (s->total && *s->total > 0 && !s->segments.empty()) {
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
        }
        COLORREF color = RGB(0x42, 0xA5, 0xF5);
        if (s->status == dlcore::Status::Completed) color = RGB(0x2E, 0xAA, 0x5C);
        else if (s->status == dlcore::Status::Error) color = RGB(0xD3, 0x2F, 0x2F);
        seg_bar_.set_data(std::move(slices), color);
    }

    void prompt_add_download(const std::wstring& prefill = {}) {
        // Simple modal input dialog built programmatically (zero external .dlg dependency)
        HWND dlg = CreateWindowExW(
            WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, L"#32770", I18n::tr(StrKey::AddTitle).data(),
            WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
            CW_USEDEFAULT, CW_USEDEFAULT, scale_px(480, dpi_), scale_px(260, dpi_),
            hwnd_, nullptr, hinst_, nullptr);
        if (!dlg) return;

        HWND lbl = CreateWindowExW(0, L"STATIC", I18n::tr(StrKey::AddUrlsLabel).data(),
                                   WS_CHILD | WS_VISIBLE, 14, 12, 430, 20, dlg, nullptr, hinst_, nullptr);
        HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", prefill.c_str(),
                                    WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                                    14, 36, 436, 130, dlg, reinterpret_cast<HMENU>(101), hinst_, nullptr);
        HWND ok = CreateWindowExW(0, L"BUTTON", I18n::tr(StrKey::AddOk).data(),
                                  WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                  270, 180, 88, 28, dlg, reinterpret_cast<HMENU>(IDOK), hinst_, nullptr);
        HWND cancel = CreateWindowExW(0, L"BUTTON", I18n::tr(StrKey::AddCancel).data(),
                                      WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                      364, 180, 86, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), hinst_, nullptr);
        apply_font(lbl); apply_font(edit); apply_font(ok); apply_font(cancel);
        SetFocus(edit);

        EnableWindow(hwnd_, FALSE);
        MSG msg{};
        bool accepted = false;
        while (IsWindow(dlg) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.hwnd == ok && msg.message == WM_LBUTTONUP) {
                accepted = true;
                break;
            }
            if (msg.hwnd == cancel && msg.message == WM_LBUTTONUP) {
                break;
            }
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (accepted && IsWindow(edit)) {
            const int len = GetWindowTextLengthW(edit);
            std::wstring text(static_cast<std::size_t>(len), L'\0');
            GetWindowTextW(edit, text.data(), len + 1);
            std::istringstream iss(wide_to_utf8(text));
            std::string line;
            while (std::getline(iss, line)) {
                const std::string u = dlcore::trim_ascii(line);
                if (dlcore::looks_like_url(u)) {
                    dlcore::NewDownload nd;
                    nd.url = u;
                    (void)manager_.try_add(std::move(nd));
                }
            }
            refresh_ui();
        }
        EnableWindow(hwnd_, TRUE);
        if (IsWindow(dlg)) DestroyWindow(dlg);
        SetForegroundWindow(hwnd_);
    }

    void toggle_compact_window() {
        if (!compact_hwnd_) {
            compact_hwnd_ = CreateWindowExW(
                WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"DownloaderCppCompactWnd", L"Downloader",
                WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
                CW_USEDEFAULT, CW_USEDEFAULT, scale_px(340, dpi_), scale_px(180, dpi_),
                nullptr, nullptr, hinst_, this);
        }
        if (IsWindowVisible(compact_hwnd_)) {
            ShowWindow(compact_hwnd_, SW_HIDE);
            ShowWindow(hwnd_, SW_SHOW);
            SetForegroundWindow(hwnd_);
        } else {
            ShowWindow(hwnd_, SW_HIDE);
            ShowWindow(compact_hwnd_, SW_SHOW);
            refresh_ui();
        }
    }

    void handle_command(WORD id) {
        switch (id) {
            case IDC_BTN_ADD:
            case IDM_ADD:
                prompt_add_download();
                break;
            case IDM_PASTE_ADD:
                prompt_add_download(read_clipboard_text(hwnd_));
                break;
            case IDC_BTN_START:
            case IDM_START:
                if (const auto* s = selected_snapshot()) manager_.start(s->id);
                break;
            case IDC_BTN_PAUSE:
            case IDM_PAUSE:
                if (const auto* s = selected_snapshot()) manager_.pause(s->id);
                break;
            case IDM_TOGGLE_START:
                if (const auto* s = selected_snapshot()) {
                    if (s->status == dlcore::Status::Downloading || s->status == dlcore::Status::Queued) {
                        manager_.pause(s->id);
                    } else {
                        manager_.start(s->id);
                    }
                }
                break;
            case IDC_BTN_START_ALL:
            case IDM_START_ALL:
                manager_.start_all();
                break;
            case IDC_BTN_PAUSE_ALL:
            case IDM_PAUSE_ALL:
                manager_.pause_all();
                break;
            case IDC_BTN_DELETE:
            case IDM_DELETE:
                if (const auto* s = selected_snapshot()) manager_.remove(s->id, false);
                break;
            case IDC_BTN_CLEAR:
            case IDM_CLEAR_COMPLETED:
                manager_.clear_completed();
                break;
            case IDC_BTN_SETTINGS:
            case IDM_REGISTER_BROWSER: {
                wchar_t exe_path[MAX_PATH]{};
                GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
                const auto host_path = std::filesystem::path(exe_path).parent_path() / "downloader-host.exe";
                auto res = dlcore::browser::register_native_host(state_dir_, host_path);
                MessageBoxW(
                    hwnd_,
                    res ? L"Native Messaging Host registered for Chrome / Brave / Edge."
                        : utf8_to_wide(res.error()).c_str(),
                    I18n::tr(StrKey::AppTitle).data(), MB_OK | MB_ICONINFORMATION);
                break;
            }
            case IDC_BTN_COMPACT:
            case IDM_COMPACT:
            case IDM_TRAY_COMPACT:
                toggle_compact_window();
                break;
            case IDC_BTN_LANG:
            case IDM_TOGGLE_LANG:
                I18n::toggle();
                update_language_texts();
                break;
            case IDM_FOCUS_SEARCH:
                SetFocus(search_edit_);
                break;
            case IDM_OPEN_FOLDER:
                if (const auto* s = selected_snapshot()) reveal_in_explorer(s->path);
                break;
            case IDM_COPY_URL:
                if (const auto* s = selected_snapshot()) copy_text_to_clipboard(hwnd_, utf8_to_wide(s->url));
                break;
            case IDM_TRAY_RESTORE:
                ShowWindow(hwnd_, SW_RESTORE);
                SetForegroundWindow(hwnd_);
                break;
            case IDM_TRAY_EXIT:
            case IDM_EXIT:
                DestroyWindow(hwnd_);
                break;
            default:
                break;
        }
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
                case COL_PROGRESS: {
                    if (s.total && *s.total > 0) {
                        const int pct = static_cast<int>((s.downloaded * 100ULL) / *s.total);
                        text = std::to_wstring(std::min(100, pct)) + L"%";
                    } else {
                        text = utf8_to_wide(dlcore::human_size(s.downloaded));
                    }
                    break;
                }
                case COL_SPEED:
                    text = s.speed > 1.0
                               ? utf8_to_wide(dlcore::human_size(static_cast<std::uint64_t>(s.speed)) + "/s")
                               : L"—";
                    break;
                case COL_ETA: text = s.eta ? utf8_to_wide(dlcore::human_eta(*s.eta)) : L"—"; break;
                case COL_STATUS: text = status_label(s.status); break;
                case COL_INTEGRITY: text = verify_label(s.verification); break;
            }
            lstrcpynW(di->item.pszText, text.c_str(), di->item.cchTextMax);
            return 0;
        }
        if (hdr->code == LVN_ITEMCHANGED) {
            update_detail_panel();
            return 0;
        }
        if (hdr->code == NM_DBLCLK) {
            if (const auto* s = selected_snapshot(); s && s->status == dlcore::Status::Completed) {
                reveal_in_explorer(s->path);
            }
            return 0;
        }
        return 0;
    }

    static LRESULT CALLBACK compact_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_CLOSE && self) {
            ShowWindow(hwnd, SW_HIDE);
            ShowWindow(self->hwnd_, SW_SHOW);
            SetForegroundWindow(self->hwnd_);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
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
            case WM_SIZE:
                self->layout();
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
            case WM_APP_TRAY_CALLBACK:
                if (lp == WM_LBUTTONUP) {
                    ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                } else if (lp == WM_RBUTTONUP) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    HMENU menu = CreatePopupMenu();
                    AppendMenuW(menu, MF_STRING, IDM_TRAY_RESTORE, I18n::tr(StrKey::TrayRestore).data());
                    AppendMenuW(menu, MF_STRING, IDM_TRAY_COMPACT, I18n::tr(StrKey::TrayCompact).data());
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, I18n::tr(StrKey::TrayExit).data());
                    SetForegroundWindow(hwnd);
                    TrackPopupMenu(menu, TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
                    DestroyMenu(menu);
                }
                return 0;
            case WM_CONTEXTMENU:
                if (reinterpret_cast<HWND>(wp) == self->list_view_) {
                    POINT pt{LOWORD(lp), HIWORD(lp)};
                    HMENU menu = CreatePopupMenu();
                    AppendMenuW(menu, MF_STRING, IDM_START, I18n::tr(StrKey::TbStart).data());
                    AppendMenuW(menu, MF_STRING, IDM_PAUSE, I18n::tr(StrKey::TbPause).data());
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING, IDM_OPEN_FOLDER, I18n::tr(StrKey::MenuOpenFolder).data());
                    AppendMenuW(menu, MF_STRING, IDM_COPY_URL, I18n::tr(StrKey::MenuCopyUrl).data());
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING, IDM_DELETE, I18n::tr(StrKey::TbDelete).data());
                    TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd, nullptr);
                    DestroyMenu(menu);
                }
                return 0;
            case WM_COMMAND:
                if (LOWORD(wp) == IDC_SIDEBAR_LIST && HIWORD(wp) == LBN_SELCHANGE) {
                    self->active_filter_ = static_cast<int>(SendMessageW(self->sidebar_, LB_GETCURSEL, 0, 0));
                    self->refresh_ui();
                    return 0;
                }
                if (LOWORD(wp) == IDC_SEARCH_EDIT && HIWORD(wp) == EN_CHANGE) {
                    self->refresh_ui();
                    return 0;
                }
                self->handle_command(LOWORD(wp));
                return 0;
            case WM_NOTIFY:
                return self->handle_notify(reinterpret_cast<NMHDR*>(lp));
            case WM_DROPFILES: {
                HDROP hdrop = reinterpret_cast<HDROP>(wp);
                const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
                std::wstring paths;
                for (UINT i = 0; i < count; ++i) {
                    wchar_t buf[MAX_PATH]{};
                    DragQueryFileW(hdrop, i, buf, MAX_PATH);
                    paths += buf;
                    paths += L"\r\n";
                }
                DragFinish(hdrop);
                self->prompt_add_download(paths);
                return 0;
            }
            case WM_DESTROY:
                KillTimer(hwnd, TIMER_UI_TICK);
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }

    HINSTANCE hinst_;
    std::filesystem::path state_dir_;
    dlcore::Manager manager_;
    dlcore::IpcServer ipc_;
    std::mutex ipc_mu_;
    std::deque<dlcore::IpcCommand> ipc_queue_;
    std::atomic<bool> refresh_pending_{false};

    HWND hwnd_{nullptr};
    HWND compact_hwnd_{nullptr};
    HWND search_edit_{nullptr};
    HWND sidebar_{nullptr};
    HWND list_view_{nullptr};
    HWND detail_name_{nullptr};
    HWND detail_meta_{nullptr};
    HWND seg_bar_hwnd_{nullptr};
    HWND status_bar_{nullptr};
    std::vector<HWND> tb_buttons_;
    SegmentBarControl seg_bar_;

    HFONT font_{nullptr};
    HICON icon_{nullptr};
    UINT dpi_{96};
    bool tray_added_{false};
    int active_filter_{FILTER_ALL};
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
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    dl::ui::MainWindow win(hinst, dlcore::default_state_dir());
    if (!win.create()) {
        CoUninitialize();
        return 1;
    }

    ACCEL accels[] = {
        {FCONTROL | FVIRTKEY, 'N', dl::ui::IDM_ADD},
        {FCONTROL | FVIRTKEY, 'F', dl::ui::IDM_FOCUS_SEARCH},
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
