#pragma once

#include "rounded.hpp"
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

    friend bool operator==(const SegmentSlice&, const SegmentSlice&) = default;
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
        // Refreshes re-send the same data most of the time; only repaint on a change.
        if (slices == slices_ && fill_color == fill_color_ && overlay_text == overlay_text_) return;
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

    // Upstream "Segments" map: #e6e9ee rounded track (radius 3), #42a5f5 done portion per
    // segment and a 1px white divider at each segment end. No label, no border.
    static void paint_control(
        HWND hwnd, HDC target_dc, const RECT& rc, const SegmentBarControl* self) noexcept {
        const int w = rc.right - rc.left;
        const int h = rc.bottom - rc.top;
        const UINT dpi = query_dpi(hwnd);
        const int radius = std::min(scale_px(3, dpi), h / 2);

        UniqueDc dc(CreateCompatibleDC(target_dc));
        UniqueBitmap bmp(CreateCompatibleBitmap(target_dc, w, h));
        if (!dc || !bmp) return;
        HGDIOBJ old = SelectObject(dc.get(), bmp.get());
        {
            UniqueBrush outer(CreateSolidBrush(self ? self->outer_color_ : theme::kBgDetails));
            FillRect(dc.get(), &rc, outer.get());
        }
        rounded::fill(dc.get(), rc, radius, theme::kBgTrack);

        if (self && !self->slices_.empty()) {
            UniqueRegion clip(CreateRoundRectRgn(0, 0, w + 1, h + 1, radius * 2, radius * 2));
            SelectClipRgn(dc.get(), clip.get());
            UniqueBrush fill_br(CreateSolidBrush(self->fill_color_));
            UniqueBrush div_br(CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF)));
            for (const auto& s : self->slices_) {
                const int sx = static_cast<int>(std::lround(std::clamp(s.x, 0.0f, 1.0f) * static_cast<float>(w)));
                const int sw = std::max(1, static_cast<int>(std::lround(
                                               std::clamp(s.w, 0.0f, 1.0f) * static_cast<float>(w))));
                const int dw = static_cast<int>(std::lround(static_cast<float>(sw) * std::clamp(s.done, 0.0f, 1.0f)));
                if (dw > 0) {
                    RECT fr{sx, 0, std::min(w, sx + dw), h};
                    FillRect(dc.get(), &fr, fill_br.get());
                }
                const int end = sx + sw;
                if (end > 0 && end < w) {
                    RECT sep{end - 1, 0, end, h};
                    FillRect(dc.get(), &sep, div_br.get());
                }
            }
            SelectClipRgn(dc.get(), nullptr);
        }

        BitBlt(target_dc, 0, 0, w, h, dc.get(), 0, 0, SRCCOPY);
        SelectObject(dc.get(), old);
    }

    HWND hwnd_{nullptr};
    HFONT font_{nullptr};
    std::vector<SegmentSlice> slices_;
    COLORREF fill_color_{theme::kSegmentFill};
    COLORREF outer_color_{theme::kBgDetails};
    std::wstring overlay_text_;
};

}  // namespace dl::ui
