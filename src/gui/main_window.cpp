// MainWindow lifetime and message dispatch: window creation and teardown, wnd_proc,
// timers, IPC from other instances, the tray icon and keeping the clipboard listener
// and the Remote Control server in step with settings.

#include "main_window.hpp"

#include "dlcore/checksum.hpp"

#include <algorithm>
#include <deque>
#include <mutex>
#include <utility>

namespace dl::ui {

using namespace main_window;

namespace {

constexpr wchar_t kMainWndClass[] = L"DownloaderCppMainWnd";

}  // namespace

MainWindow::MainWindow(HINSTANCE hinst, std::filesystem::path state_dir)
    : hinst_(hinst),
      state_dir_(std::move(state_dir)),
      manager_(state_dir_),
      ipc_(state_dir_, [this](const dlcore::IpcCommand& cmd) { on_ipc(cmd); }),
      icons_(hinst),
      compact_window_(hinst, icons_, make_compact_callbacks()) {}

MainWindow::~MainWindow() noexcept {
    compact_window_.destroy();
    remove_tray();
    remote_.reset();
    ipc_.stop();
    manager_.shutdown();
}

bool MainWindow::create() {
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

CompactCallbacks MainWindow::make_compact_callbacks() {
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

void MainWindow::request_refresh() {
    if (!refresh_pending_.exchange(true, std::memory_order_acq_rel) && hwnd_) {
        PostMessageW(hwnd_, WM_APP_REFRESH, 0, 0);
    }
}

void MainWindow::on_ipc(const dlcore::IpcCommand& cmd) {
    {
        std::lock_guard lock(ipc_mu_);
        ipc_queue_.push_back(cmd);
    }
    if (hwnd_) PostMessageW(hwnd_, WM_APP_IPC_COMMAND, 0, 0);
}

void MainWindow::process_ipc() {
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

void MainWindow::restore_from_compact_or_tray() {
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

void MainWindow::add_tray() {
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

void MainWindow::update_tray() {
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

void MainWindow::remove_tray() noexcept {
    if (!tray_added_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    tray_added_ = false;
}

void MainWindow::update_language_texts() {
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

void MainWindow::sync_clipboard_listener(bool seed_existing) {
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

// Starts, restarts or stops the Remote Control HTTP API to match settings.
// `interactive` reports a start failure to the user (after a settings save).
void MainWindow::sync_remote_server(bool interactive) {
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

void MainWindow::show_tray_context_menu() {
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

LRESULT CALLBACK MainWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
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

        case WM_APP_SELECTION_CHANGED:
            self->on_selection_changed();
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

}  // namespace dl::ui
