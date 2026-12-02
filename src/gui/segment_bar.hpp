#pragma once

#include "theme.hpp"
#include "win32_raii.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace dl::ui {

struct SegmentSlice {
    float x{0.0f};
    float w{0.0f};
    float done{0.0f};
};

class SegmentBarControl final {
public:
    static inline constexpr const wchar_t* kClassName = L"DL_SegmentBar";

    static void register_class(HINSTANCE hinst) noexcept {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &SegmentBarControl::wnd_proc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
    }

    void set_data(
        std::vector<SegmentSlice> slices,
        COLORREF fill_color,
        std::wstring overlay_text = {}) {
        slices_ = std::move(slices);
        fill_color_ = fill_color;
        overlay_text_ = std::move(overlay_text);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void attach(HWND hwnd) noexcept {
        hwnd_ = hwnd;
        if (hwnd_) {
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        }
    }

    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }

private:
    [[nodiscard]] std::wstring resolve_label() const {
        if (!overlay_text_.empty()) return overlay_text_;
        if (slices_.empty()) return {};
        double total_w = 0.0;
        double done_w = 0.0;
        for (const auto& s : slices_) {
            const double sw = std::max(0.0, static_cast<double>(s.w));
            total_w += sw;
            done_w += sw * std::clamp(static_cast<double>(s.done), 0.0, 1.0);
        }
        if (total_w <= 0.0) return L"0%";
        const double pct = std::clamp((done_w / total_w) * 100.0, 0.0, 100.0);
        std::wostringstream oss;
        oss << std::fixed << std::setprecision(pct >= 99.95 || pct <= 0.05 ? 0 : 1) << pct << L"%";
        return oss.str();
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<SegmentBarControl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg) {
            case WM_ERASEBKGND:
                return 1;
            case WM_SETFONT:
                if (self) {
                    self->font_ = reinterpret_cast<HFONT>(wp);
                    if (LOWORD(lp)) InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC dc = BeginPaint(hwnd, &ps);
                RECT rc{};
                GetClientRect(hwnd, &rc);
                const int w = rc.right - rc.left;
                const int h = rc.bottom - rc.top;
                if (w > 0 && h > 0) {
                    paint_control(hwnd, dc, rc, self);
                }
                EndPaint(hwnd, &ps);
                return 0;
            }
            default:
                return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }

    static void paint_control(
        HWND hwnd, HDC target_dc, const RECT& rc, const SegmentBarControl* self) noexcept {
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        const UINT dpi = query_dpi(hwnd);
        const int radius = std::clamp(scale_px(5, dpi), 3, std::max(3, h / 2));

        // 2x supersampled offscreen canvas for crisp anti-aliased rounded geometry & dividers
        constexpr int kScale = 2;
        const int sw_px = w * kScale;
        const int sh_px = h * kScale;

        UniqueDc ss_dc(CreateCompatibleDC(target_dc));
        UniqueBitmap ss_bmp(CreateCompatibleBitmap(target_dc, sw_px, sh_px));
        UniqueDc out_dc(CreateCompatibleDC(target_dc));
        UniqueBitmap out_bmp(CreateCompatibleBitmap(target_dc, w, h));
        if (!ss_dc || !ss_bmp || !out_dc || !out_bmp) return;

        HGDIOBJ old_ss = SelectObject(ss_dc.get(), ss_bmp.get());
        HGDIOBJ old_out = SelectObject(out_dc.get(), out_bmp.get());

        // Clear outer margin with parent surface color
        {
            UniqueBrush outer_bg(CreateSolidBrush(theme::kBgWindow));
            RECT ss_rc{0, 0, sw_px, sh_px};
            FillRect(ss_dc.get(), &ss_rc, outer_bg.get());
        }

        const int ss_rad = radius * kScale;
        const RECT inner_ss{0, 0, sw_px, sh_px};

        // Track fill clipped to rounded interior
        UniqueRegion clip_rgn(CreateRoundRectRgn(0, 0, sw_px + 1, sh_px + 1, ss_rad * 2, ss_rad * 2));
        SelectClipRgn(ss_dc.get(), clip_rgn.get());
        {
            UniqueBrush track_bg(CreateSolidBrush(theme::kBgTrack));
            FillRect(ss_dc.get(), &inner_ss, track_bg.get());
        }

        if (self && !self->slices_.empty()) {
            const COLORREF base_fill = self->fill_color_;
            UniqueBrush fill_br(CreateSolidBrush(base_fill));
            UniqueBrush div_br(CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF)));

            for (std::size_t i = 0; i < self->slices_.size(); ++i) {
                const auto& s = self->slices_[i];
                const int sx = static_cast<int>(std::lround(
                    std::clamp(s.x, 0.0f, 1.0f) * static_cast<float>(sw_px)));
                const int seg_w = std::max(
                    kScale, static_cast<int>(std::lround(
                                std::clamp(s.w, 0.0f, 1.0f) * static_cast<float>(sw_px))));
                const float done = std::clamp(s.done, 0.0f, 1.0f);
                const int done_w = static_cast<int>(std::lround(static_cast<float>(seg_w) * done));
                if (done_w > 0) {
                    RECT fr{sx, 0, std::min(sw_px, sx + done_w), sh_px};
                    FillRect(ss_dc.get(), &fr, fill_br.get());
                }
                if (i > 0 && sx > 0 && sx < sw_px) {
                    RECT sep{sx, 0, std::min(sw_px, sx + kScale), sh_px};
                    FillRect(ss_dc.get(), &sep, div_br.get());
                }
            }
        }

        SelectClipRgn(ss_dc.get(), nullptr);

        // Crisp rounded border around the track
        {
            UniquePen border_pen(CreatePen(PS_SOLID, kScale, theme::kBorder));
            HGDIOBJ old_pen = SelectObject(ss_dc.get(), border_pen.get());
            HGDIOBJ old_br = SelectObject(ss_dc.get(), GetStockObject(NULL_BRUSH));
            RoundRect(ss_dc.get(), 0, 0, sw_px, sh_px, ss_rad * 2, ss_rad * 2);
            SelectObject(ss_dc.get(), old_br);
            SelectObject(ss_dc.get(), old_pen);
        }

        // Downsample 2x -> 1x with HALFTONE for anti-aliased edges
        SetStretchBltMode(out_dc.get(), HALFTONE);
        SetBrushOrgEx(out_dc.get(), 0, 0, nullptr);
        StretchBlt(out_dc.get(), 0, 0, w, h, ss_dc.get(), 0, 0, sw_px, sh_px, SRCCOPY);

        // Draw ClearType centered percentage / status label at native 1x resolution
        if (self) {
            const std::wstring label = self->resolve_label();
            if (!label.empty()) {
                UniqueFont fallback_font;
                HFONT use_font = self->font_;
                if (!use_font) {
                    fallback_font = create_ui_font(dpi, 8, FW_SEMIBOLD);
                    use_font = fallback_font.get();
                }
                HGDIOBJ old_font = use_font ? SelectObject(out_dc.get(), use_font) : nullptr;
                SetBkMode(out_dc.get(), TRANSPARENT);

                // Subtle white halo behind dark text for readability over partial fill boundary
                RECT text_rc{0, 0, w, h};
                RECT halo_rc = text_rc;
                OffsetRect(&halo_rc, 0, 1);
                SetTextColor(out_dc.get(), RGB(0xFF, 0xFF, 0xFF));
                DrawTextW(
                    out_dc.get(), label.c_str(), static_cast<int>(label.size()), &halo_rc,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

                SetTextColor(out_dc.get(), theme::kTextPrimary);
                DrawTextW(
                    out_dc.get(), label.c_str(), static_cast<int>(label.size()), &text_rc,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

                if (old_font) SelectObject(out_dc.get(), old_font);
            }
        }

        BitBlt(target_dc, 0, 0, w, h, out_dc.get(), 0, 0, SRCCOPY);

        SelectObject(out_dc.get(), old_out);
        SelectObject(ss_dc.get(), old_ss);
    }

    HWND hwnd_{nullptr};
    HFONT font_{nullptr};
    std::vector<SegmentSlice> slices_;
    COLORREF fill_color_{theme::kAccent};
    std::wstring overlay_text_;
};

}  // namespace dl::ui
