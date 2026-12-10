#pragma once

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

#include "dlcore/util.hpp"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dl::ui {

template <typename HandleT, typename Traits>
class UniqueHandle final {
public:
    constexpr UniqueHandle() noexcept = default;
    constexpr explicit UniqueHandle(HandleT handle) noexcept : handle_(handle) {}

    ~UniqueHandle() noexcept { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept : handle_(other.release()) {}

    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    [[nodiscard]] HandleT get() const noexcept { return handle_; }
    [[nodiscard]] explicit operator bool() const noexcept { return handle_ != Traits::invalid(); }

    [[nodiscard]] HandleT release() noexcept {
        HandleT old = handle_;
        handle_ = Traits::invalid();
        return old;
    }

    void reset(HandleT next = Traits::invalid()) noexcept {
        if (handle_ != Traits::invalid()) {
            Traits::close(handle_);
        }
        handle_ = next;
    }

private:
    HandleT handle_{Traits::invalid()};
};

struct IconTraits {
    static constexpr HICON invalid() noexcept { return nullptr; }
    static void close(HICON h) noexcept { DestroyIcon(h); }
};

template <typename GdiT>
struct GdiObjTraits {
    static constexpr GdiT invalid() noexcept { return nullptr; }
    static void close(GdiT h) noexcept { DeleteObject(h); }
};

struct DcTraits {
    static constexpr HDC invalid() noexcept { return nullptr; }
    static void close(HDC h) noexcept { DeleteDC(h); }
};

struct MenuTraits {
    static constexpr HMENU invalid() noexcept { return nullptr; }
    static void close(HMENU h) noexcept { DestroyMenu(h); }
};

struct ImageListTraits {
    static constexpr HIMAGELIST invalid() noexcept { return nullptr; }
    static void close(HIMAGELIST h) noexcept { ImageList_Destroy(h); }
};

using UniqueIcon = UniqueHandle<HICON, IconTraits>;
using UniqueBitmap = UniqueHandle<HBITMAP, GdiObjTraits<HBITMAP>>;
using UniqueFont = UniqueHandle<HFONT, GdiObjTraits<HFONT>>;
using UniqueBrush = UniqueHandle<HBRUSH, GdiObjTraits<HBRUSH>>;
using UniqueRegion = UniqueHandle<HRGN, GdiObjTraits<HRGN>>;
using UniqueDc = UniqueHandle<HDC, DcTraits>;
using UniqueMenu = UniqueHandle<HMENU, MenuTraits>;
using UniqueImageList = UniqueHandle<HIMAGELIST, ImageListTraits>;

// RAII GDI+ startup/shutdown scope; implemented in svg_icons.cpp to keep <gdiplus.h> out of headers.
class GdiplusScope final {
public:
    GdiplusScope() noexcept;
    ~GdiplusScope() noexcept;

    GdiplusScope(const GdiplusScope&) = delete;
    GdiplusScope& operator=(const GdiplusScope&) = delete;
    GdiplusScope(GdiplusScope&& other) noexcept;
    GdiplusScope& operator=(GdiplusScope&& other) noexcept;

    [[nodiscard]] bool ok() const noexcept { return initialized_; }
    [[nodiscard]] explicit operator bool() const noexcept { return initialized_; }

private:
    std::uintptr_t token_{0};
    bool initialized_{false};
};

namespace detail {

template <typename T>
class ComPtr final {
public:
    ComPtr() noexcept = default;
    ~ComPtr() noexcept { reset(); }

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    ComPtr(ComPtr&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = std::exchange(other.ptr_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] T* get() const noexcept { return ptr_; }
    [[nodiscard]] T* operator->() const noexcept { return ptr_; }
    [[nodiscard]] T** put() noexcept {
        reset();
        return &ptr_;
    }
    [[nodiscard]] explicit operator bool() const noexcept { return ptr_ != nullptr; }

    void reset() noexcept {
        if (ptr_) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

private:
    T* ptr_{nullptr};
};

class ComScope final {
public:
    ComScope() noexcept {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        should_uninit_ = (hr == S_OK || hr == S_FALSE);
        usable_ = SUCCEEDED(hr) || (hr == RPC_E_CHANGED_MODE);
    }
    ~ComScope() noexcept {
        if (should_uninit_) CoUninitialize();
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
    [[nodiscard]] bool usable() const noexcept { return usable_; }

private:
    bool should_uninit_{false};
    bool usable_{false};
};

template <typename T>
class CoTaskMemPtr final {
public:
    CoTaskMemPtr() noexcept = default;
    ~CoTaskMemPtr() noexcept { reset(); }
    CoTaskMemPtr(const CoTaskMemPtr&) = delete;
    CoTaskMemPtr& operator=(const CoTaskMemPtr&) = delete;

    [[nodiscard]] T* get() const noexcept { return ptr_; }
    [[nodiscard]] T** put() noexcept {
        reset();
        return &ptr_;
    }
    [[nodiscard]] explicit operator bool() const noexcept { return ptr_ != nullptr; }

    void reset() noexcept {
        if (ptr_) {
            CoTaskMemFree(ptr_);
            ptr_ = nullptr;
        }
    }

private:
    T* ptr_{nullptr};
};

inline void parse_pipe_filters(
    std::wstring_view pipe_filter,
    std::vector<std::wstring>& owned_strings,
    std::vector<COMDLG_FILTERSPEC>& specs) {
    owned_strings.clear();
    specs.clear();
    if (pipe_filter.empty()) return;

    std::size_t pos = 0;
    while (pos < pipe_filter.size()) {
        const std::size_t sep1 = pipe_filter.find(L'|', pos);
        if (sep1 == std::wstring_view::npos) break;
        const std::size_t sep2 = pipe_filter.find(L'|', sep1 + 1);
        const std::wstring_view label = pipe_filter.substr(pos, sep1 - pos);
        const std::wstring_view pattern = (sep2 == std::wstring_view::npos)
                                              ? pipe_filter.substr(sep1 + 1)
                                              : pipe_filter.substr(sep1 + 1, sep2 - sep1 - 1);
        if (!label.empty() && !pattern.empty()) {
            owned_strings.emplace_back(label);
            owned_strings.emplace_back(pattern);
        }
        if (sep2 == std::wstring_view::npos) break;
        pos = sep2 + 1;
    }

    for (std::size_t i = 0; i + 1 < owned_strings.size(); i += 2) {
        specs.push_back(COMDLG_FILTERSPEC{owned_strings[i].c_str(), owned_strings[i + 1].c_str()});
    }
}

inline void configure_file_dialog(
    IFileDialog* dlg,
    std::wstring_view title,
    std::wstring_view pipe_filter,
    const std::filesystem::path& initial_dir,
    std::vector<std::wstring>& owned_strings,
    std::vector<COMDLG_FILTERSPEC>& specs) {
    if (!title.empty()) {
        const std::wstring t(title);
        dlg->SetTitle(t.c_str());
    }
    parse_pipe_filters(pipe_filter, owned_strings, specs);
    if (!specs.empty()) {
        dlg->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
        dlg->SetFileTypeIndex(1);
    }
    if (!initial_dir.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(initial_dir, ec)) {
            ComPtr<IShellItem> folder_item;
            if (SUCCEEDED(SHCreateItemFromParsingName(
                    initial_dir.wstring().c_str(), nullptr, IID_PPV_ARGS(folder_item.put()))) &&
                folder_item) {
                dlg->SetFolder(folder_item.get());
            }
        }
    }
}

}  // namespace detail

[[nodiscard]] inline std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

[[nodiscard]] inline std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int n = WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

inline void enable_per_monitor_dpi() noexcept {
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using SetCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        if (const FARPROC proc = GetProcAddress(user32, "SetProcessDpiAwarenessContext")) {
            const auto fn = std::bit_cast<SetCtxFn>(proc);
            if (fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
        }
        using SetAwareFn = BOOL(WINAPI*)();
        if (const FARPROC proc = GetProcAddress(user32, "SetProcessDPIAware")) {
            const auto fb = std::bit_cast<SetAwareFn>(proc);
            fb();
        }
    }
}

[[nodiscard]] inline UINT query_dpi(HWND hwnd) noexcept {
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using GetDpiFn = UINT(WINAPI*)(HWND);
        if (const FARPROC proc = GetProcAddress(user32, "GetDpiForWindow")) {
            const auto fn = std::bit_cast<GetDpiFn>(proc);
            if (hwnd) {
                if (const UINT d = fn(hwnd); d > 0) return d;
            }
        }
    }
    HDC hdc = GetDC(hwnd);
    UINT dpi = 96U;
    if (hdc) {
        const int log_y = GetDeviceCaps(hdc, LOGPIXELSY);
        if (log_y > 0) dpi = static_cast<UINT>(log_y);
        ReleaseDC(hwnd, hdc);
    }
    return dpi;
}

[[nodiscard]] inline int scale_px(int px, UINT dpi) noexcept {
    return MulDiv(px, static_cast<int>(dpi), 96);
}

[[nodiscard]] inline UniqueFont create_ui_font(
    UINT dpi, int pt, int weight = FW_NORMAL, const wchar_t* face = L"Segoe UI") noexcept {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(pt, static_cast<int>(dpi), 72);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lstrcpynW(lf.lfFaceName, face ? face : L"Segoe UI", LF_FACESIZE);
    return UniqueFont(CreateFontIndirectW(&lf));
}

[[nodiscard]] inline std::optional<std::filesystem::path> pick_folder_dialog(
    HWND owner,
    std::wstring_view title = {},
    const std::filesystem::path& initial_dir = {}) {
    detail::ComScope com;
    if (!com.usable()) return std::nullopt;

    detail::ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(
            CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dlg.put()))) ||
        !dlg) {
        return std::nullopt;
    }

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    std::vector<std::wstring> owned;
    std::vector<COMDLG_FILTERSPEC> specs;
    detail::configure_file_dialog(dlg.get(), title, {}, initial_dir, owned, specs);

    if (FAILED(dlg->Show(owner))) return std::nullopt;

    detail::ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(item.put())) || !item) return std::nullopt;

    detail::CoTaskMemPtr<wchar_t> path_w;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, path_w.put())) || !path_w) {
        return std::nullopt;
    }
    return std::filesystem::path(path_w.get());
}

[[nodiscard]] inline std::optional<std::filesystem::path> pick_open_file_dialog(
    HWND owner,
    std::wstring_view title = {},
    std::wstring_view pipe_filter = {},
    const std::filesystem::path& initial_dir = {}) {
    detail::ComScope com;
    if (!com.usable()) return std::nullopt;

    detail::ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(
            CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dlg.put()))) ||
        !dlg) {
        return std::nullopt;
    }

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM);
    }
    std::vector<std::wstring> owned;
    std::vector<COMDLG_FILTERSPEC> specs;
    detail::configure_file_dialog(dlg.get(), title, pipe_filter, initial_dir, owned, specs);

    if (FAILED(dlg->Show(owner))) return std::nullopt;

    detail::ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(item.put())) || !item) return std::nullopt;

    detail::CoTaskMemPtr<wchar_t> path_w;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, path_w.put())) || !path_w) {
        return std::nullopt;
    }
    return std::filesystem::path(path_w.get());
}

[[nodiscard]] inline std::optional<std::filesystem::path> pick_save_file_dialog(
    HWND owner,
    std::wstring_view title = {},
    std::wstring_view pipe_filter = {},
    std::wstring_view default_ext = {},
    std::wstring_view default_filename = {},
    const std::filesystem::path& initial_dir = {}) {
    detail::ComScope com;
    if (!com.usable()) return std::nullopt;

    detail::ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(
            CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dlg.put()))) ||
        !dlg) {
        return std::nullopt;
    }

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM);
    }
    std::vector<std::wstring> owned;
    std::vector<COMDLG_FILTERSPEC> specs;
    detail::configure_file_dialog(dlg.get(), title, pipe_filter, initial_dir, owned, specs);

    if (!default_ext.empty()) {
        const std::wstring ext(default_ext);
        dlg->SetDefaultExtension(ext.c_str());
    }
    if (!default_filename.empty()) {
        const std::wstring fname(default_filename);
        dlg->SetFileName(fname.c_str());
    }

    if (FAILED(dlg->Show(owner))) return std::nullopt;

    detail::ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(item.put())) || !item) return std::nullopt;

    detail::CoTaskMemPtr<wchar_t> path_w;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, path_w.put())) || !path_w) {
        return std::nullopt;
    }
    return std::filesystem::path(path_w.get());
}

inline bool copy_text_to_clipboard(HWND hwnd, std::wstring_view text) {
    if (!OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hmem) {
        CloseClipboard();
        return false;
    }
    if (void* ptr = GlobalLock(hmem)) {
        if (!text.empty()) {
            std::memcpy(ptr, text.data(), text.size() * sizeof(wchar_t));
        }
        static_cast<wchar_t*>(ptr)[text.size()] = L'\0';
        GlobalUnlock(hmem);
        if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
            GlobalFree(hmem);
            CloseClipboard();
            return false;
        }
    } else {
        GlobalFree(hmem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

[[nodiscard]] inline std::wstring read_clipboard_text(HWND hwnd) {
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

inline bool reveal_in_explorer(const std::filesystem::path& path) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::path target = path;
    if (!std::filesystem::exists(target, ec)) {
        auto part = target;
        part += L".part";
        if (std::filesystem::exists(part, ec)) {
            target = std::move(part);
        } else if (target.has_parent_path() && std::filesystem::exists(target.parent_path(), ec)) {
            const auto res = reinterpret_cast<INT_PTR>(ShellExecuteW(
                nullptr, L"open", target.parent_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL));
            return res > 32;
        } else {
            return false;
        }
    }

    detail::ComScope com;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHParseDisplayName(target.wstring().c_str(), nullptr, &pidl, 0, nullptr)) &&
        pidl) {
        const HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        CoTaskMemFree(pidl);
        return SUCCEEDED(hr);
    }
    return false;
}

inline bool open_file_shell(const std::filesystem::path& path) {
    if (path.empty()) return false;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return false;
    const auto res = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    return res > 32;
}

[[nodiscard]] inline std::wstring format_speed_kbs(std::uint64_t bytes_per_sec) {
    if (bytes_per_sec == 0) return L"0";
    const std::uint64_t kbs = std::max<std::uint64_t>(1ULL, bytes_per_sec / 1024ULL);
    return std::to_wstring(kbs);
}

[[nodiscard]] inline std::optional<std::uint64_t> parse_speed_kbs(std::wstring_view text) noexcept {
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t' ||
                             text.front() == L'\r' || text.front() == L'\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' ||
                             text.back() == L'\r' || text.back() == L'\n')) {
        text.remove_suffix(1);
    }
    if (text.empty()) return 0ULL;

    std::uint64_t val = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return std::nullopt;
        const auto digit = static_cast<std::uint64_t>(ch - L'0');
        constexpr std::uint64_t kMaxKbs = std::numeric_limits<std::uint64_t>::max() / 1024ULL;
        if (val > (kMaxKbs - digit) / 10ULL) return std::nullopt;
        val = val * 10ULL + digit;
    }
    return val * 1024ULL;
}

inline void center_window_on_parent(HWND hwnd, HWND parent) noexcept {
    if (!hwnd) return;
    RECT wrc{};
    if (!GetWindowRect(hwnd, &wrc)) return;
    const int w = wrc.right - wrc.left;
    const int h = wrc.bottom - wrc.top;

    RECT ref{};
    if (parent && IsWindow(parent) && IsWindowVisible(parent) && !IsIconic(parent)) {
        GetWindowRect(parent, &ref);
    } else {
        HMONITOR mon = MonitorFromWindow(parent ? parent : hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            ref = mi.rcWork;
        } else {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &ref, 0);
        }
    }

    int x = ref.left + ((ref.right - ref.left) - w) / 2;
    int y = ref.top + ((ref.bottom - ref.top) - h) / 2;

    HMONITOR mon = MonitorFromRect(&ref, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        const RECT& work = mi.rcWork;
        x = static_cast<int>(std::clamp<LONG>(
            static_cast<LONG>(x), work.left, std::max<LONG>(work.left, work.right - w)));
        y = static_cast<int>(std::clamp<LONG>(
            static_cast<LONG>(y), work.top, std::max<LONG>(work.top, work.bottom - h)));
    }

    SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

[[nodiscard]] inline std::wstring get_window_text(HWND hwnd) {
    if (!hwnd) return {};
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
    const int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
    buf.resize(copied > 0 ? static_cast<std::size_t>(copied) : 0U);
    return buf;
}

// Parses a base-10 unsigned integer (surrounding ASCII whitespace allowed) within [min_v, max_v].
[[nodiscard]] inline std::optional<std::uint32_t> parse_uint_range(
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

// Outer window rectangle that gives a client area of client_w x client_h at `dpi`.
[[nodiscard]] inline RECT window_rect_for_client(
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

// Registers a window class once per process. Classes whose proc ends in DefDlgProcW pass
// DLGWINDOWEXTRA as `extra_bytes`.
inline void ensure_window_class(
    HINSTANCE hinst, const wchar_t* name, WNDPROC proc, int extra_bytes = 0, UINT style = 0) noexcept {
    WNDCLASSEXW existing{};
    if (GetClassInfoExW(hinst, name, &existing)) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = style;
    wc.cbWndExtra = extra_bytes;
    wc.lpfnWndProc = proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = name;
    RegisterClassExW(&wc);
}

// Shows the created dialog `dlg` over `parent` (disabled meanwhile), pumps messages until the
// dialog sets `done` or goes away, then re-enables the parent and destroys the dialog.
inline void run_modal_dialog(HWND dlg, HWND parent, HWND initial_focus, const bool& done) {
    center_window_on_parent(dlg, parent);
    if (parent && IsWindow(parent)) EnableWindow(parent, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);
    SetFocus(initial_focus);

    MSG msg{};
    while (!done && IsWindow(dlg)) {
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
}

}  // namespace dl::ui
