// User commands: the menu bar and context menus, add/import/export, drag and drop,
// clipboard capture, deletion and the WM_COMMAND switch.

#include "main_window.hpp"

#include "about_dialog.hpp"
#include "add_dialog.hpp"
#include "dlcore/util.hpp"
#include "settings_dialog.hpp"
#include "task_dialog.hpp"

#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace dl::ui {

using namespace main_window;

namespace {

[[nodiscard]] std::wstring format_single_string(
    std::wstring_view fmt, std::wstring_view value) {
    std::wstring out(fmt);
    if (const auto pos = out.find(L"%s"); pos != std::wstring::npos) {
        out.replace(pos, 2, value);
    }
    return out;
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

}  // namespace

UniqueMenu MainWindow::build_menu_bar() const {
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

void MainWindow::rebuild_menu_bar() {
    UniqueMenu next = build_menu_bar();
    SetMenu(hwnd_, next.get());
    menu_bar_ = std::move(next);
    DrawMenuBar(hwnd_);
}

void MainWindow::update_menu_states(HMENU menu) const {
    if (!menu) return;
    const auto* sel = selected_snapshot();
    const bool has_sel = (sel != nullptr);
    const bool can_start = has_sel && dlcore::status_is_startable(sel->status);
    const bool can_pause = has_sel && dlcore::status_is_active(sel->status);
    const bool can_toggle = can_start || can_pause;
    std::error_code ec;
    const bool can_open_file = has_sel &&
                               sel->status == dlcore::Status::Completed &&
                               std::filesystem::exists(sel->path, ec);

    bool any_startable = false;
    bool any_pausable = false;
    bool any_completed = false;
    for (const auto& s : all_snaps_) {
        if (dlcore::status_is_startable(s.status)) {
            any_startable = true;
        }
        if (dlcore::status_is_active(s.status)) {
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

void MainWindow::open_add_dialog(const std::wstring& prefill, HWND owner_override) {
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

void MainWindow::import_queue_from_path(const std::filesystem::path& path) {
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

void MainWindow::handle_import_queue() {
    const auto chosen = pick_open_file_dialog(
        hwnd_, I18n::tr(StrKey::ImportQueueTitle), I18n::tr(StrKey::QueueFileFilter),
        manager_.settings().download_dir);
    if (!chosen) return;
    import_queue_from_path(*chosen);
}

void MainWindow::handle_export_queue() {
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

void MainWindow::handle_dropped_files(const std::vector<std::filesystem::path>& paths) {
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

void MainWindow::handle_clipboard_update() {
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

void MainWindow::toggle_compact_window() {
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

void MainWindow::set_traffic_mode(dlcore::TrafficMode mode) {
    auto s = manager_.settings();
    s.traffic_mode = mode;
    (void)manager_.set_settings(std::move(s));
    refresh_ui();
}

void MainWindow::delete_selected(bool delete_file) {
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

void MainWindow::handle_command(WORD id) {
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
                if (dlcore::status_is_active(s->status)) {
                    manager_.pause(s->id);
                } else if (dlcore::status_is_startable(s->status)) {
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

void MainWindow::show_tools_menu() {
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

void MainWindow::show_list_context_menu(POINT pt) {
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

}  // namespace dl::ui
