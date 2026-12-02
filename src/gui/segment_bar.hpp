#pragma once

#include <windows.h>
#include <algorithm>
#include <vector>

namespace dl::ui {

struct SegmentSlice {
    float x{0.0f};
    float w{0.0f};
    float done{0.0f};
};

class SegmentBarControl {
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

    void set_data(std::vector<SegmentSlice> slices, COLORREF fill_color) {
        slices_ = std::move(slices);
        fill_color_ = fill_color;
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void attach(HWND hwnd) noexcept {
        hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    }

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<SegmentBarControl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int w = rc.right - rc.left;
            const int h = rc.bottom - rc.top;
            if (w > 0 && h > 0) {
                HDC mem_dc = CreateCompatibleDC(dc);
                HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
                HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);

                HBRUSH bg = CreateSolidBrush(RGB(0xE6, 0xE9, 0xEE));
                FillRect(mem_dc, &rc, bg);
                DeleteObject(bg);

                if (self && !self->slices_.empty()) {
                    HBRUSH fill = CreateSolidBrush(self->fill_color_);
                    HBRUSH sep = CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF));
                    for (std::size_t i = 0; i < self->slices_.size(); ++i) {
                        const auto& s = self->slices_[i];
                        const int sx = static_cast<int>(s.x * static_cast<float>(w));
                        const int sw = std::max(1, static_cast<int>(s.w * static_cast<float>(w)));
                        const int dw = static_cast<int>(static_cast<float>(sw) * std::clamp(s.done, 0.0f, 1.0f));
                        if (dw > 0) {
                            RECT fr{sx, 0, std::min(w, sx + dw), h};
                            FillRect(mem_dc, &fr, fill);
                        }
                        if (i > 0) {
                            RECT lr{sx, 0, std::min(w, sx + 1), h};
                            FillRect(mem_dc, &lr, sep);
                        }
                    }
                    DeleteObject(fill);
                    DeleteObject(sep);
                }

                BitBlt(dc, 0, 0, w, h, mem_dc, 0, 0, SRCCOPY);
                SelectObject(mem_dc, old_bmp);
                DeleteObject(bmp);
                DeleteDC(mem_dc);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    HWND hwnd_{nullptr};
    std::vector<SegmentSlice> slices_;
    COLORREF fill_color_{RGB(0x42, 0xA5, 0xF5)};
};

}  // namespace dl::ui
