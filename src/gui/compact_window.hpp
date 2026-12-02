#pragma once

#include "dlcore/manager.hpp"
#include "svg_icons.hpp"
#include "win32_raii.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <vector>

namespace dl::ui {

struct CompactStats {
    double total_speed_bps{0.0};
    std::size_t active_count{0};
    std::size_t completed_count{0};
    std::size_t total_count{0};
    float aggregate_progress{0.0f};
};

struct CompactCallbacks {
    std::function<void()> on_add;
    std::function<void()> on_start_all;
    std::function<void()> on_pause_all;
    std::function<void()> on_restore_main;
    std::function<void(std::vector<std::filesystem::path>)> on_drop_files;
};

class CompactWindow final {
public:
    CompactWindow(HINSTANCE hinst, SvgIconRegistry& icons, CompactCallbacks callbacks = {});
    ~CompactWindow() noexcept;

    CompactWindow(const CompactWindow&) = delete;
    CompactWindow& operator=(const CompactWindow&) = delete;

    bool create(HWND owner = nullptr);
    void destroy() noexcept;

    void show();
    void hide();
    [[nodiscard]] bool is_visible() const noexcept;
    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }

    void update_stats(const CompactStats& stats);
    void update_from_snapshots(const std::vector<dlcore::Snapshot>& snapshots);
    void refresh_language();

private:
    static void ensure_class(HINSTANCE hinst) noexcept;
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK btn_subclass_proc(
        HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref);

    void on_create();
    void rebuild_resources(UINT new_dpi);
    void layout() const noexcept;
    void update_tooltips() const noexcept;
    void paint(HDC target_dc) const noexcept;
    void draw_icon_button(const DRAWITEMSTRUCT& dis) const noexcept;

    HINSTANCE hinst_{nullptr};
    SvgIconRegistry& icons_;
    CompactCallbacks callbacks_;

    HWND hwnd_{nullptr};
    HWND tooltip_{nullptr};
    HWND btn_add_{nullptr};
    HWND btn_start_all_{nullptr};
    HWND btn_pause_all_{nullptr};
    HWND btn_restore_{nullptr};
    HWND hovered_btn_{nullptr};

    UINT dpi_{96};
    bool positioned_{false};
    CompactStats stats_{};

    UniqueFont font_title_;
    UniqueFont font_speed_;
    UniqueFont font_body_;
    UniqueFont font_small_;
    UniqueIcon icon_small_;
};

}  // namespace dl::ui
