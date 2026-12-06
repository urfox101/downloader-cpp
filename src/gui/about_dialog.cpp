#include "about_dialog.hpp"

#include "dlcore/ipc.hpp"
#include "i18n.hpp"
#include "resource_ids.hpp"
#include "rounded.hpp"
#include "theme.hpp"
#include "win32_raii.hpp"

#include <shellapi.h>

#include <algorithm>
#include <string>

namespace dl::ui {

namespace {

constexpr wchar_t kAboutDlgClass[] = L"DownloaderCppAboutDialog";

constexpr int kIdAboutGithub = 3101;
constexpr int kIdAboutCard = 3102;

struct AboutDialogState {
    HINSTANCE hinst{nullptr};
    SvgIconRegistry& icons;
    HWND hwnd{nullptr};
    HWND hwnd_title{nullptr};
    HWND hwnd_version{nullptr};
    HWND hwnd_desc{nullptr};
    HWND hwnd_lic_title{nullptr};
    HWND hwnd_lic_body{nullptr};
    HWND hwnd_github{nullptr};
    HWND hwnd_close{nullptr};

    UINT dpi{96};
    UniqueFont font_body;
    UniqueFont font_title;
    UniqueFont font_bold;
    UniqueBrush br_window;
    UniqueBrush br_surface;
    UniqueIcon icon_small;
    bool done{false};

    explicit AboutDialogState(HINSTANCE inst, SvgIconRegistry& reg)
        : hinst(inst), icons(reg) {}

    void rebuild_resources(UINT new_dpi) {
        dpi = new_dpi;
        font_body = create_ui_font(dpi, 9, FW_NORMAL);
        font_bold = create_ui_font(dpi, 9, FW_SEMIBOLD);
        font_title = create_ui_font(dpi, 14, FW_BOLD);
        if (!br_window) br_window.reset(CreateSolidBrush(theme::kBgWindow));
        if (!br_surface) br_surface.reset(CreateSolidBrush(theme::kBgSurface));
        icon_small = icons.render_icon(IconId::App, scale_px(16, dpi));
        if (hwnd && icon_small) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small.get()));
        }
    }

    [[nodiscard]] RECT card_rect() const noexcept {
        return RECT{
            scale_px(20, dpi),
            scale_px(170, dpi),
            scale_px(460, dpi),
            scale_px(278, dpi),
        };
    }

    void layout() const noexcept {
        if (!hwnd) return;
        const int pad = scale_px(20, dpi);
        const int client_w = scale_px(480, dpi);
        const int text_x = scale_px(102, dpi);
        const int text_w = client_w - text_x - pad;

        MoveWindow(hwnd_title, text_x, scale_px(24, dpi), text_w, scale_px(28, dpi), TRUE);
        MoveWindow(hwnd_version, text_x, scale_px(56, dpi), text_w, scale_px(20, dpi), TRUE);

        MoveWindow(
            hwnd_desc, pad, scale_px(100, dpi), client_w - pad * 2, scale_px(58, dpi), TRUE);

        const RECT card = card_rect();
        const int inner_pad = scale_px(14, dpi);
        const int card_w = (card.right - card.left) - inner_pad * 2;
        MoveWindow(
            hwnd_lic_title, card.left + inner_pad, card.top + scale_px(12, dpi), card_w,
            scale_px(20, dpi), TRUE);
        MoveWindow(
            hwnd_lic_body, card.left + inner_pad, card.top + scale_px(36, dpi), card_w,
            scale_px(60, dpi), TRUE);

        const int btn_y = scale_px(296, dpi);
        const int btn_h = scale_px(32, dpi);
        const int gh_w = scale_px(196, dpi);
        const int close_w = scale_px(100, dpi);
        MoveWindow(hwnd_github, pad, btn_y, gh_w, btn_h, TRUE);
        MoveWindow(hwnd_close, client_w - pad - close_w, btn_y, close_w, btn_h, TRUE);
    }

    void apply_fonts() const noexcept {
        auto set_f = [](HWND w, HFONT f) noexcept {
            if (w && f) SendMessageW(w, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
        };
        set_f(hwnd_title, font_title.get());
        set_f(hwnd_version, font_body.get());
        set_f(hwnd_desc, font_body.get());
        set_f(hwnd_lic_title, font_bold.get());
        set_f(hwnd_lic_body, font_body.get());
        set_f(hwnd_github, font_body.get());
        set_f(hwnd_close, font_body.get());
    }

    void create_children() {
        rebuild_resources(query_dpi(hwnd));

        hwnd_title = CreateWindowExW(
            0, L"STATIC", I18n::tr(StrKey::AppTitle).data(),
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0, 100, 24, hwnd, nullptr, hinst,
            nullptr);

        const std::wstring ver =
            std::wstring(I18n::tr(StrKey::AboutVersionPrefix)) + utf8_to_wide(dlcore::kAppVersion);
        hwnd_version = CreateWindowExW(
            0, L"STATIC", ver.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0, 100,
            20, hwnd, nullptr, hinst, nullptr);

        hwnd_desc = CreateWindowExW(
            0, L"STATIC", I18n::tr(StrKey::AboutDescription).data(),
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0, 100, 40, hwnd, nullptr, hinst,
            nullptr);

        hwnd_lic_title = CreateWindowExW(
            0, L"STATIC", I18n::tr(StrKey::AboutLicenseHeader).data(),
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0, 100, 20, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAboutCard)), hinst, nullptr);

        hwnd_lic_body = CreateWindowExW(
            0, L"STATIC", I18n::tr(StrKey::AboutLicenseBody).data(),
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0, 100, 56, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAboutCard + 1)), hinst, nullptr);

        hwnd_github = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::AboutOpenGithub).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 180, 30, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdAboutGithub)), hinst, nullptr);

        hwnd_close = CreateWindowExW(
            0, L"BUTTON", I18n::tr(StrKey::AboutClose).data(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 96, 30, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), hinst, nullptr);

        apply_fonts();
        rounded::style_children(hwnd, theme::kBgWindow);
        layout();
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(
                hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefDlgProcW(hwnd, msg, wp, lp);
        }

        auto* self = reinterpret_cast<AboutDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefDlgProcW(hwnd, msg, wp, lp);

        switch (msg) {
            case WM_CREATE:
                self->hwnd = hwnd;
                theme::enable_modern_window_chrome(hwnd);
                self->create_children();
                return 0;

            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC dc = BeginPaint(hwnd, &ps);
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(dc, &rc, self->br_window.get());

                const RECT card = self->card_rect();
                theme::draw_rounded_rect(
                    dc, card, scale_px(8, self->dpi), theme::kBgSurface, theme::kBorder, 1);

                const int icon_px = scale_px(64, self->dpi);
                const RECT icon_rc{
                    scale_px(20, self->dpi),
                    scale_px(20, self->dpi),
                    scale_px(20, self->dpi) + icon_px,
                    scale_px(20, self->dpi) + icon_px,
                };
                self->icons.draw(dc, IconId::App, icon_rc);

                EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_CTLCOLORDLG:
                return reinterpret_cast<LRESULT>(self->br_window.get());

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                HWND ctrl = reinterpret_cast<HWND>(lp);
                if (ctrl == self->hwnd_lic_title || ctrl == self->hwnd_lic_body) {
                    SetBkMode(hdc, OPAQUE);
                    SetBkColor(hdc, theme::kBgSurface);
                    SetTextColor(
                        hdc, ctrl == self->hwnd_lic_title ? theme::kAccent
                                                          : theme::kTextSecondary);
                    return reinterpret_cast<LRESULT>(self->br_surface.get());
                }
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, theme::kBgWindow);
                SetTextColor(
                    hdc, ctrl == self->hwnd_version ? theme::kTextSecondary : theme::kTextPrimary);
                return reinterpret_cast<LRESULT>(self->br_window.get());
            }

            case WM_COMMAND: {
                const WORD cmd = LOWORD(wp);
                if (cmd == kIdAboutGithub) {
                    ShellExecuteW(
                        hwnd, L"open", I18n::tr(StrKey::AboutGithubUrl).data(), nullptr, nullptr,
                        SW_SHOWNORMAL);
                    return 0;
                }
                if (cmd == IDOK || cmd == IDCANCEL) {
                    self->done = true;
                    return 0;
                }
                break;
            }

            case WM_DPICHANGED: {
                const UINT new_dpi = HIWORD(wp);
                self->rebuild_resources(new_dpi);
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

void ensure_about_class(HINSTANCE hinst) noexcept {
    WNDCLASSEXW existing{};
    if (GetClassInfoExW(hinst, kAboutDlgClass, &existing)) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.cbWndExtra = DLGWINDOWEXTRA;
    wc.lpfnWndProc = &AboutDialogState::wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kAboutDlgClass;
    RegisterClassExW(&wc);
}

[[nodiscard]] RECT compute_window_rect(int client_w, int client_h, DWORD style, DWORD ex_style, UINT dpi) noexcept {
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

}  // namespace

void show_about_dialog(HWND parent, HINSTANCE hinst, SvgIconRegistry& icons) {
    ensure_about_class(hinst);
    AboutDialogState state(hinst, icons);

    const UINT dpi = query_dpi(parent);
    constexpr DWORD kStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    constexpr DWORD kExStyle = WS_EX_DLGMODALFRAME;
    const RECT wrc = compute_window_rect(
        scale_px(480, dpi), scale_px(346, dpi), kStyle, kExStyle, dpi);

    HWND dlg = CreateWindowExW(
        kExStyle, kAboutDlgClass, I18n::tr(StrKey::AboutTitle).data(), kStyle, CW_USEDEFAULT,
        CW_USEDEFAULT, wrc.right - wrc.left, wrc.bottom - wrc.top, parent, nullptr, hinst, &state);
    if (!dlg) return;

    center_window_on_parent(dlg, parent);
    if (parent && IsWindow(parent)) EnableWindow(parent, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);
    SetFocus(state.hwnd_close);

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
}

}  // namespace dl::ui
