#pragma once

// The main downloader window. Private to downloader-gui; its members are defined across
// main_window*.cpp by responsibility (each section below names its unit).

#include <windows.h>
#include <commctrl.h>

#include "compact_window.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/remote.hpp"
#include "i18n.hpp"
#include "main_window_internal.hpp"
#include "resource_ids.hpp"
#include "segment_bar.hpp"
#include "svg_icons.hpp"
#include "theme.hpp"
#include "win32_raii.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dl::ui {

class MainWindow final {
public:
    MainWindow(HINSTANCE hinst, std::filesystem::path state_dir);
    ~MainWindow() noexcept;

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool create();

    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    [[nodiscard]] HWND search_edit() const noexcept { return search_edit_; }

private:
    struct ButtonEntry {
        HWND hwnd{nullptr};
        main_window::ButtonSpec spec{};
    };

    struct TextButtonEntry {
        HWND hwnd{nullptr};
        main_window::TextButtonSpec spec{};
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

    // Per-task display cache, kept across refreshes (see "list model" in main_window_list.cpp).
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
        main_window::ProgressInputs progress_in;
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

    // main_window.cpp
    [[nodiscard]] CompactCallbacks make_compact_callbacks();
    void request_refresh();
    void on_ipc(const dlcore::IpcCommand& cmd);
    void process_ipc();
    void restore_from_compact_or_tray();
    void add_tray();
    void update_tray();
    void remove_tray() noexcept;
    void update_language_texts();
    void sync_clipboard_listener(bool seed_existing = false);
    void sync_remote_server(bool interactive);
    void show_tray_context_menu();
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    // main_window_layout.cpp
    void init_brushes_and_fonts(UINT dpi);
    void apply_font(HWND child, HFONT font) const noexcept;
    [[nodiscard]] HWND make_static(int id, DWORD extra = 0) const;
    static LRESULT CALLBACK buffered_static_proc(
        HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR);
    [[nodiscard]] HWND make_text_button(
        const main_window::TextButtonSpec& spec, COLORREF outer) const;
    void create_children();
    void rebuild_dpi_resources(UINT new_dpi, const RECT* suggested_rect);
    [[nodiscard]] int toolbar_button_width(HDC dc, const ButtonEntry& btn) const noexcept;
    [[nodiscard]] int text_button_width(HDC dc, const TextButtonEntry& btn) const noexcept;
    void move_hwnd(HWND w, int x, int y, int cw, int ch) const noexcept;
    void layout();
    void place_status_text(HDC dc = nullptr);
    void place_detail_meta(HDC dc = nullptr);
    void paint_window(HDC hdc, const RECT& client);

    // main_window_list.cpp
    void apply_list_row_height();
    void setup_columns();
    void fit_columns() const;
    void update_sort_header_arrows() const;
    static std::uint8_t sync_row_view(RowView& v, const dlcore::Snapshot& s);
    static std::uint8_t format_row_view(RowView& v);
    static void ensure_lower(RowView& v);
    RowView& row_view_for(std::size_t i, const dlcore::Snapshot& s);
    void sort_visible();
    void schedule_refresh();
    void refresh_ui();
    void invalidate_changed_rows();
    void invalidate_list_cell(int row, int col) const;
    void invalidate_list_row(int row) const;
    [[nodiscard]] const dlcore::Snapshot* selected_snapshot() const noexcept;
    void schedule_selection_update();
    void on_selection_changed();
    void draw_listview_row_bg(NMLVCUSTOMDRAW* lvcd);
    void draw_list_empty_state(HDC hdc);
    LRESULT draw_listview_subitem(NMLVCUSTOMDRAW* lvcd);
    LRESULT handle_notify(NMHDR* hdr);
    static LRESULT CALLBACK listview_subclass_proc(
        HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref);

    // main_window_toolbar.cpp
    void add_tooltip(HWND target, StrKey tip_key) const;
    void update_tooltips() const;
    void update_button_states();
    void draw_icon_button(const DRAWITEMSTRUCT& dis, const ButtonEntry& btn);
    static LRESULT CALLBACK btn_subclass_proc(
        HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref);

    // main_window_sidebar.cpp
    void populate_sidebar();
    [[nodiscard]] int sidebar_item_height(int idx) const noexcept;
    void draw_sidebar_item(const DRAWITEMSTRUCT& dis);
    static LRESULT CALLBACK sidebar_subclass_proc(
        HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref);

    // main_window_details.cpp
    [[nodiscard]] std::wstring_view cached_text(HWND w) const;
    bool set_text_if_changed(HWND w, std::wstring_view text);
    void update_detail_panel();
    void update_status_bar(std::size_t active_count, double total_speed_bps);

    // main_window_actions.cpp
    [[nodiscard]] UniqueMenu build_menu_bar() const;
    void rebuild_menu_bar();
    void update_menu_states(HMENU menu) const;
    void open_add_dialog(const std::wstring& prefill = {}, HWND owner_override = nullptr);
    void import_queue_from_path(const std::filesystem::path& path);
    void handle_import_queue();
    void handle_export_queue();
    void handle_dropped_files(const std::vector<std::filesystem::path>& paths);
    void handle_clipboard_update();
    void toggle_compact_window();
    void set_traffic_mode(dlcore::TrafficMode mode);
    void delete_selected(bool delete_file);
    void handle_command(WORD id);
    void show_tools_menu();
    void show_list_context_menu(POINT pt);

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
    UniqueBrush separator_brush_;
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
    bool selection_update_posted_{false};  // WM_APP_SELECTION_CHANGED is in the queue
    std::uint64_t preview_check_id_{0};
    ULONGLONG preview_check_ms_{0};
    bool preview_check_valid_{false};
    bool preview_exists_{false};
    std::unordered_map<HWND, std::wstring> text_cache_;
    std::wstring text_scratch_;  // reused by the per-refresh text builders (details, status)
    RECT detail_meta_row_{};  // line holding the detail meta and error statics
    int status_buttons_left_{0};
};

}  // namespace dl::ui
