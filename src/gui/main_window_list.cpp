// The download list: the RowView display cache, refresh_ui, sorting, minimal
// invalidation, custom draw and the list view's notifications.

#include "main_window.hpp"

#include "dlcore/util.hpp"
#include "rounded.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <limits>
#include <optional>

namespace dl::ui {

using namespace main_window;

namespace {

struct ColumnSpec {
    StrKey key;
    int base_width;  // 0 = stretch (Name)
    bool right;
};

// Widths include the 10px spacing between Slint cells.
constexpr std::array<ColumnSpec, COL_COUNT> kColumnSpecs = {{
    {StrKey::ColName, 0, false},
    {StrKey::ColSize, 90, false},
    {StrKey::ColProgress, 180, false},
    {StrKey::ColSpeed, 96, false},
    {StrKey::ColEta, 80, false},
    {StrKey::ColStatus, 100, false},
    {StrKey::ColIntegrity, 122, false},
}};
constexpr int kNameMinW = 180;

// human_size() output is plain ASCII, so widening needs no UTF-8 decoding.
[[nodiscard]] std::wstring widen_ascii(std::string_view s) {
    return std::wstring(s.begin(), s.end());
}

[[nodiscard]] std::wstring human_size_w(std::uint64_t bytes) {
    return widen_ascii(dlcore::human_size(bytes));
}

// -1 = no verification, otherwise the VerifyState value.
[[nodiscard]] std::wstring_view verify_rank_label(int verify_rank) noexcept {
    if (verify_rank < 0) return L"—";
    return verify_state_label(static_cast<dlcore::VerifyState>(verify_rank));
}

[[nodiscard]] int verify_sort_rank(const std::optional<dlcore::Verification>& v) noexcept {
    if (!v) return -1;
    return static_cast<int>(v->state);
}

// The value human_size() displays for `bytes` (same unit steps and rounding), so that a
// sort by a live column only reorders rows when the numbers the user sees reorder.
[[nodiscard]] double displayed_size_value(std::uint64_t bytes) noexcept {
    double value = static_cast<double>(bytes);
    double unit = 1.0;
    int idx = 0;
    while (value >= 1024.0 && idx < 4) {
        value /= 1024.0;
        unit *= 1024.0;
        ++idx;
    }
    if (idx == 0) return value;
    const double scale = value >= 100.0 ? 1.0 : (value >= 10.0 ? 10.0 : 100.0);
    return std::round(value * scale) / scale * unit;
}

// human_eta() shows seconds below one hour and whole minutes above.
[[nodiscard]] std::uint64_t displayed_eta_value(std::uint64_t secs) noexcept {
    return secs >= 3600 ? secs / 60 * 60 : secs;
}

[[nodiscard]] double displayed_speed_value(double speed) noexcept {
    return speed > 1.0 ? displayed_size_value(static_cast<std::uint64_t>(speed)) : 0.0;
}

[[nodiscard]] std::wstring format_percent(double pct) {
    wchar_t buf[16]{};
    std::swprintf(buf, ARRAYSIZE(buf), L"%.*f%%", (pct >= 99.95 || pct <= 0.05) ? 0 : 1, pct);
    return buf;
}

[[nodiscard]] std::wstring format_progress_label(const ProgressInputs& p) {
    if (p.status == dlcore::Status::Completed) return L"100%";
    if (p.status == dlcore::Status::Verifying) {
        return format_percent(std::clamp(static_cast<double>(p.verify_progress) * 100.0, 0.0, 100.0));
    }
    if (p.total && *p.total > 0) {
        return format_percent(std::clamp(
            static_cast<double>(p.downloaded) * 100.0 / static_cast<double>(*p.total), 0.0, 100.0));
    }
    return human_size_w(p.downloaded);
}

}  // namespace

void MainWindow::apply_list_row_height() {
    if (!list_view_) return;
    list_row_iml_.reset(
        ImageList_Create(1, scale_px(kListRowH, dpi_), ILC_COLOR32, 1, 1));
    if (list_row_iml_) {
        ListView_SetImageList(list_view_, list_row_iml_.get(), LVSIL_SMALL);
    }
}

void MainWindow::setup_columns() {
    while (ListView_DeleteColumn(list_view_, 0)) {}
    for (int i = 0; i < COL_COUNT; ++i) {
        const auto& spec = kColumnSpecs[static_cast<std::size_t>(i)];
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM | LVCF_FMT;
        col.fmt = spec.right ? LVCFMT_RIGHT : LVCFMT_LEFT;
        col.cx = scale_px(spec.base_width > 0 ? spec.base_width : kNameMinW, dpi_);
        col.pszText = const_cast<LPWSTR>(I18n::tr(spec.key).data());
        col.iSubItem = i;
        ListView_InsertColumn(list_view_, i, &col);
    }
    update_sort_header_arrows();
    fit_columns();
}

// Name stretches to fill the list, like the Slint header (horizontal-stretch: 1).
void MainWindow::fit_columns() const {
    if (!list_view_) return;
    RECT rc{};
    GetClientRect(list_view_, &rc);
    int fixed = 0;
    for (int i = 1; i < COL_COUNT; ++i) {
        fixed += scale_px(kColumnSpecs[static_cast<std::size_t>(i)].base_width, dpi_);
        ListView_SetColumnWidth(
            list_view_, i, scale_px(kColumnSpecs[static_cast<std::size_t>(i)].base_width, dpi_));
    }
    const int name_w = std::max(scale_px(kNameMinW, dpi_), static_cast<int>(rc.right - rc.left) - fixed);
    ListView_SetColumnWidth(list_view_, COL_NAME, name_w);
}

void MainWindow::update_sort_header_arrows() const {
    if (!list_view_) return;
    HWND hdr = ListView_GetHeader(list_view_);
    if (!hdr) return;
    for (int i = 0; i < COL_COUNT; ++i) {
        HDITEMW item{};
        item.mask = HDI_FORMAT;
        if (Header_GetItem(hdr, i, &item)) {
            item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
            if (i == sort_col_) {
                item.fmt |= sort_asc_ ? HDF_SORTUP : HDF_SORTDOWN;
            }
            Header_SetItem(hdr, i, &item);
        }
    }
}

// ---- list model ----------------------------------------------------------------
//
// all_snaps_ is the manager's latest snapshot list. visible_ lists, in display order,
// the snapshots that pass the filter and search, each paired with its task's RowView:
// a display cache that lives across refreshes. A cell's text is formatted only when
// the snapshot fields it shows change (and only once it is on screen), and a refresh
// repaints only the on-screen cells whose displayed value changed. The whole list is
// invalidated only when the row set or order changes.

// Copies the displayed fields of `s` into `v`. Text cells whose inputs changed are
// added to v.stale (their new text is compared when formatted); the returned mask
// holds the cells whose look changed without depending on cached text (category bar,
// progress bar, status/integrity labels and colours).
std::uint8_t MainWindow::sync_row_view(RowView& v, const dlcore::Snapshot& s) {
    std::uint8_t visual = 0;
    if (!v.initialized) {
        v.initialized = true;
        v.stale = kCellAll;
        visual = kCellAll;
    }
    if (v.name_src != s.name) {
        v.name_src = s.name;
        v.stale |= kCellName;
        v.lower_valid = false;
    }
    if (v.url_src != s.url) {
        v.url_src = s.url;
        v.lower_valid = false;
    }
    if (v.category != s.category) {
        v.category = s.category;
        visual |= kCellName;
    }
    const ProgressInputs pin = progress_inputs(s);
    if (!(v.progress_in == pin)) {
        if (v.progress_in.total != pin.total) v.stale |= kCellSize;
        if (v.progress_in.status != pin.status) visual |= kCellProgress | kCellStatus;
        v.progress_in = pin;
        v.stale |= kCellProgress;
        const float f = progress_fraction(pin);
        if (f != v.fraction) {
            v.fraction = f;
            visual |= kCellProgress;
        }
    }
    if (v.speed != s.speed) {
        v.speed = s.speed;
        v.stale |= kCellSpeed;
    }
    if (v.eta != s.eta) {
        v.eta = s.eta;
        v.stale |= kCellEta;
    }
    const int rank = verify_sort_rank(s.verification);
    if (v.verify_rank != rank) {
        v.verify_rank = rank;
        visual |= kCellIntegrity;
    }
    return visual;
}

// Rebuilds the stale cached strings; returns the cells whose text actually changed.
std::uint8_t MainWindow::format_row_view(RowView& v) {
    if (v.stale == 0) return 0;
    std::uint8_t changed = 0;
    auto put = [&changed](std::wstring& dst, std::wstring next, std::uint8_t bit) {
        if (dst != next) {
            dst = std::move(next);
            changed |= bit;
        }
    };
    if (v.stale & kCellName) put(v.name, utf8_to_wide(v.name_src), kCellName);
    if (v.stale & kCellSize) {
        put(v.size, v.progress_in.total ? human_size_w(*v.progress_in.total) : std::wstring(L"—"), kCellSize);
    }
    if (v.stale & kCellProgress) put(v.progress, format_progress_label(v.progress_in), kCellProgress);
    if (v.stale & kCellSpeed) {
        put(v.speed_text,
            v.speed > 1.0 ? human_size_w(static_cast<std::uint64_t>(v.speed)) + L"/s" : std::wstring(L"—"),
            kCellSpeed);
    }
    if (v.stale & kCellEta) {
        put(v.eta_text, v.eta ? widen_ascii(dlcore::human_eta(*v.eta)) : std::wstring(L"—"), kCellEta);
    }
    v.stale = 0;
    return changed;
}

void MainWindow::ensure_lower(RowView& v) {
    if (v.lower_valid) return;
    v.name_lower = dlcore::to_lower_ascii(v.name_src);
    v.url_lower = dlcore::to_lower_ascii(v.url_src);
    v.lower_valid = true;
}

// The manager keeps its tasks in a stable order, so the view used for position `i`
// last time is almost always the right one; fall back to the id map otherwise.
MainWindow::RowView& MainWindow::row_view_for(std::size_t i, const dlcore::Snapshot& s) {
    if (i < snap_views_.size() && snap_views_[i] && snap_views_[i]->id == s.id) {
        return *snap_views_[i];
    }
    auto [it, inserted] = row_views_.try_emplace(s.id);
    if (inserted) it->second.id = s.id;
    return it->second;
}

void MainWindow::sort_visible() {
    if (sort_col_ < 0 || sort_col_ >= COL_COUNT) return;
    // Keys are the values the cells display, so a live column (speed, progress, ETA)
    // only reorders rows when the numbers on screen reorder.
    for (auto& r : visible_) {
        const auto& s = all_snaps_[r.snap];
        switch (sort_col_) {
            case COL_NAME: ensure_lower(*r.view); break;
            case COL_SIZE: r.key = static_cast<double>(s.total.value_or(s.downloaded)); break;
            case COL_PROGRESS: r.key = std::round(static_cast<double>(r.view->fraction) * 1000.0); break;
            case COL_SPEED: r.key = displayed_speed_value(s.speed); break;
            case COL_ETA:
                r.key = s.eta ? static_cast<double>(displayed_eta_value(*s.eta))
                              : std::numeric_limits<double>::infinity();
                break;
            case COL_STATUS: r.key = static_cast<double>(static_cast<int>(s.status)); break;
            case COL_INTEGRITY: r.key = static_cast<double>(r.view->verify_rank); break;
        }
    }
    const bool by_name = (sort_col_ == COL_NAME);
    const bool asc = sort_asc_;
    std::sort(visible_.begin(), visible_.end(), [by_name, asc](const VisibleRow& a, const VisibleRow& b) {
        int cmp = 0;
        if (by_name) {
            cmp = a.view->name_lower.compare(b.view->name_lower);
        } else if (a.key < b.key) {
            cmp = -1;
        } else if (a.key > b.key) {
            cmp = 1;
        }
        if (cmp != 0) return asc ? (cmp < 0) : (cmp > 0);
        // Ties keep their current on-screen order, so rows whose values are equal or
        // jitter below the displayed precision never swap places between refreshes.
        if (a.prev != b.prev) return a.prev < b.prev;
        return asc ? (a.view->id < b.view->id) : (a.view->id > b.view->id);
    });
}

// Throttled entry point for periodic and event-driven refreshes: at most one refresh
// per kMinRefreshGapMs; a request inside the gap is deferred, not dropped.
void MainWindow::schedule_refresh() {
    const ULONGLONG since = GetTickCount64() - last_refresh_ms_;
    if (since >= kMinRefreshGapMs) {
        refresh_ui();
        return;
    }
    if (!refresh_deferred_) {
        refresh_deferred_ = true;
        SetTimer(hwnd_, kTimerRefreshDefer, static_cast<UINT>(kMinRefreshGapMs - since), nullptr);
    }
}

void MainWindow::refresh_ui() {
    refresh_pending_.store(false, std::memory_order_release);
    last_refresh_ms_ = GetTickCount64();
    if (refresh_deferred_) {
        KillTimer(hwnd_, kTimerRefreshDefer);
        refresh_deferred_ = false;
    }

    std::optional<std::uint64_t> prev_sel_id;
    const int prev_sel_row = ListView_GetNextItem(list_view_, -1, LVNI_SELECTED);
    if (prev_sel_row >= 0 && static_cast<std::size_t>(prev_sel_row) < visible_.size()) {
        prev_sel_id = visible_[static_cast<std::size_t>(prev_sel_row)].view->id;
    }

    all_snaps_ = manager_.snapshots();
    const std::uint32_t gen = ++refresh_gen_;

    std::array<std::size_t, FILTER_COUNT> next_counts{};
    next_counts[FILTER_ALL] = all_snaps_.size();
    const bool use_query = !query_lower_.empty();

    visible_.clear();
    snap_views_next_.assign(all_snaps_.size(), nullptr);
    double total_speed = 0.0;
    std::size_t active_count = 0;
    bool any_startable = false;
    bool any_completed = false;

    for (std::size_t i = 0; i < all_snaps_.size(); ++i) {
        const auto& s = all_snaps_[i];
        total_speed += s.speed;
        const bool is_active = dlcore::status_is_active(s.status);
        if (is_active) {
            ++active_count;
            ++next_counts[FILTER_ACTIVE];
        } else if (s.status == dlcore::Status::Completed) {
            ++next_counts[FILTER_COMPLETED];
            any_completed = true;
        } else {
            any_startable = true;  // Paused or Error
        }
        const int cat_idx = dlcore::category_index(s.category);
        if (cat_idx >= 0 && FILTER_VIDEO + cat_idx < FILTER_COUNT) {
            ++next_counts[static_cast<std::size_t>(FILTER_VIDEO + cat_idx)];
        }

        RowView& v = row_view_for(i, s);
        v.seen_gen = gen;
        snap_views_next_[i] = &v;
        v.visual_dirty = sync_row_view(v, s);

        bool match_filter = true;
        if (active_filter_ == FILTER_ACTIVE) {
            match_filter = is_active;
        } else if (active_filter_ == FILTER_COMPLETED) {
            match_filter = (s.status == dlcore::Status::Completed);
        } else if (active_filter_ >= FILTER_VIDEO) {
            match_filter = (cat_idx == (active_filter_ - FILTER_VIDEO));
        }
        if (!match_filter) continue;

        if (use_query) {
            ensure_lower(v);
            if (v.name_lower.find(query_lower_) == std::string::npos &&
                v.url_lower.find(query_lower_) == std::string::npos) {
                continue;
            }
        }
        visible_.push_back(VisibleRow{i, &v, 0.0, v.pos_gen + 1 == gen ? v.pos : kNoPos});
    }
    snap_views_.swap(snap_views_next_);
    if (row_views_.size() > all_snaps_.size()) {
        std::erase_if(row_views_, [gen](const auto& kv) { return kv.second.seen_gen != gen; });
    }
    any_startable_ = any_startable;
    any_pausable_ = active_count > 0;
    any_completed_ = any_completed;
    last_active_count_ = active_count;
    last_total_speed_ = total_speed;

    sort_visible();

    for (std::size_t i = 0; i < visible_.size(); ++i) {
        visible_[i].view->pos = i;
        visible_[i].view->pos_gen = gen;
    }

    if (next_counts != filter_counts_) {
        filter_counts_ = next_counts;
        InvalidateRect(sidebar_, nullptr, FALSE);
    }

    suppress_sel_notify_ = true;
    const int count = static_cast<int>(visible_.size());
    // Re-sending an unchanged count still invalidates (and erases) the space below the
    // last row, so only tell the list when the count really changed.
    if (count != ListView_GetItemCount(list_view_)) {
        ListView_SetItemCountEx(list_view_, count, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
    }

    int new_sel_row = -1;
    if (prev_sel_id) {
        for (std::size_t i = 0; i < visible_.size(); ++i) {
            if (visible_[i].view->id == *prev_sel_id) {
                new_sel_row = static_cast<int>(i);
                break;
            }
        }
    }
    if (new_sel_row != prev_sel_row) {
        if (prev_sel_row >= 0 && static_cast<std::size_t>(prev_sel_row) < visible_.size()) {
            ListView_SetItemState(list_view_, prev_sel_row, 0, LVIS_SELECTED | LVIS_FOCUSED);
        }
        if (new_sel_row >= 0) {
            ListView_SetItemState(
                list_view_, new_sel_row, LVIS_SELECTED | LVIS_FOCUSED,
                LVIS_SELECTED | LVIS_FOCUSED);
        }
    }
    suppress_sel_notify_ = false;

    const bool empty_first = all_snaps_.empty();
    if (visible_.size() != shown_ids_.size() || force_list_redraw_ ||
        (visible_.empty() && empty_first != list_empty_first_)) {
        InvalidateRect(list_view_, nullptr, FALSE);
        force_list_redraw_ = false;
    } else {
        invalidate_changed_rows();
    }
    list_empty_first_ = empty_first;
    shown_ids_.resize(visible_.size());
    for (std::size_t i = 0; i < visible_.size(); ++i) shown_ids_[i] = visible_[i].view->id;

    update_detail_panel();
    update_button_states();
    update_status_bar(active_count, total_speed);

    if (compact_window_.is_visible()) {
        compact_window_.update_from_snapshots(all_snaps_);
    }
}

// Invalidates (without erase) only what changed on screen, given that the row count did
// not change: a whole row where a different task now sits (a live sort reordered it),
// otherwise just the cells whose displayed value changed. Off-screen rows keep their
// stale text and are formatted when they are painted. shown_ids_ still holds the ids
// the list showed before this refresh.
void MainWindow::invalidate_changed_rows() {
    const int count = static_cast<int>(visible_.size());
    if (count == 0) return;
    const int top = std::max(0, ListView_GetTopIndex(list_view_));
    // +1 covers the partly visible row at the bottom.
    const int last = std::min(count - 1, top + ListView_GetCountPerPage(list_view_));
    for (int row = top; row <= last; ++row) {
        RowView& v = *visible_[static_cast<std::size_t>(row)].view;
        if (shown_ids_[static_cast<std::size_t>(row)] != v.id) {
            invalidate_list_row(row);
            continue;
        }
        const unsigned dirty = static_cast<unsigned>(v.visual_dirty | format_row_view(v));
        if (dirty == 0) continue;
        for (int col = 0; col < COL_COUNT; ++col) {
            if (dirty & (1u << col)) invalidate_list_cell(row, col);
        }
    }
}

void MainWindow::invalidate_list_cell(int row, int col) const {
    RECT rc{};
    if (!ListView_GetSubItemRect(list_view_, row, col, LVIR_BOUNDS, &rc)) return;
    // Sub-item 0's bounds are the whole row; the Name cell is the first column only.
    if (col == COL_NAME) rc.right = rc.left + ListView_GetColumnWidth(list_view_, COL_NAME);
    InvalidateRect(list_view_, &rc, FALSE);
}

void MainWindow::invalidate_list_row(int row) const {
    RECT rc{};
    if (row < 0 || !ListView_GetItemRect(list_view_, row, &rc, LVIR_BOUNDS)) return;
    RECT client{};
    GetClientRect(list_view_, &client);
    rc.left = client.left;
    rc.right = std::max(rc.right, client.right);
    InvalidateRect(list_view_, &rc, FALSE);
}

const dlcore::Snapshot* MainWindow::selected_snapshot() const noexcept {
    if (!list_view_) return nullptr;
    const int idx = ListView_GetNextItem(list_view_, -1, LVNI_SELECTED);
    if (idx >= 0 && static_cast<std::size_t>(idx) < visible_.size()) {
        return &all_snaps_[visible_[static_cast<std::size_t>(idx)].snap];
    }
    return nullptr;
}

// A click or an arrow key makes the list deselect the old row, then scroll the new
// one into view (an animation of about 150 ms when smooth scrolling is on) and only
// then select it. Updating the details on the deselect hid the card and grew the list
// over it, so every selection change showed the list at full height - its scroll bars
// drawn over the details card - before it shrank back. Act on the net change instead,
// once the list has finished: the posted message runs after that input is handled.
void MainWindow::schedule_selection_update() {
    if (selection_update_posted_) return;
    selection_update_posted_ = PostMessageW(hwnd_, WM_APP_SELECTION_CHANGED, 0, 0) != FALSE;
    if (!selection_update_posted_) on_selection_changed();
}

void MainWindow::on_selection_changed() {
    selection_update_posted_ = false;
    update_detail_panel();
    update_button_states();
    update_status_bar(last_active_count_, last_total_speed_);
}

// Row background (alternating, hover, selected) drawn once per item; rounded highlight.
void MainWindow::draw_listview_row_bg(NMLVCUSTOMDRAW* lvcd) {
    const int row = static_cast<int>(lvcd->nmcd.dwItemSpec);
    RECT rc{};
    if (!ListView_GetItemRect(list_view_, row, &rc, LVIR_BOUNDS)) return;
    RECT client{};
    GetClientRect(list_view_, &client);
    rc.left = client.left;
    rc.right = std::max(rc.right, client.right);
    HDC hdc = lvcd->nmcd.hdc;
    const bool selected =
        (ListView_GetItemState(list_view_, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
    const bool hovered = (!selected && row == hovered_list_row_);
    FillRect(hdc, &rc, (row % 2 == 1) ? bg_row_alt_brush_.get() : bg_surface_brush_.get());
    if (selected || hovered) {
        RECT hi = rc;
        InflateRect(&hi, -scale_px(4, dpi_), -scale_px(2, dpi_));
        rounded::fill(hdc, hi, scale_px(6, dpi_), selected ? theme::kBgSelected : theme::kBgRowHover);
    }
}

void MainWindow::draw_list_empty_state(HDC hdc) {
    RECT rc{};
    GetClientRect(list_view_, &rc);
    if (HWND hdr = ListView_GetHeader(list_view_)) {
        RECT hr{};
        GetWindowRect(hdr, &hr);
        rc.top += hr.bottom - hr.top;
    }
    const bool first = all_snaps_.empty();
    const std::wstring_view title = I18n::tr(first ? StrKey::EmptyTitleFirst : StrKey::EmptyTitleFiltered);
    const std::wstring_view body = I18n::tr(first ? StrKey::EmptyBodyFirst : StrKey::EmptyBodyFiltered);
    const int mid = (rc.top + rc.bottom) / 2;
    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ old = SelectObject(hdc, font_speed_.get());
    SetTextColor(hdc, theme::kTextPrimary);
    RECT t{rc.left + scale_px(24, dpi_), mid - scale_px(30, dpi_), rc.right - scale_px(24, dpi_), mid};
    DrawTextW(hdc, title.data(), static_cast<int>(title.size()), &t,
              DT_CENTER | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(hdc, font_.get());
    SetTextColor(hdc, theme::kTextSecondary);
    RECT b{t.left, mid + scale_px(8, dpi_), t.right, mid + scale_px(60, dpi_)};
    DrawTextW(hdc, body.data(), static_cast<int>(body.size()), &b,
              DT_CENTER | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(hdc, old);
}

// Cell content only; the row background is painted at CDDS_ITEMPREPAINT.
LRESULT MainWindow::draw_listview_subitem(NMLVCUSTOMDRAW* lvcd) {
    const int row = static_cast<int>(lvcd->nmcd.dwItemSpec);
    if (row < 0 || static_cast<std::size_t>(row) >= visible_.size()) {
        return CDRF_DODEFAULT;
    }
    RowView& v = *visible_[static_cast<std::size_t>(row)].view;
    format_row_view(v);  // no-op unless this row changed while it was off screen

    RECT rc{};
    ListView_GetSubItemRect(list_view_, row, lvcd->iSubItem, LVIR_BOUNDS, &rc);
    if (lvcd->iSubItem == COL_NAME) {
        rc.right = rc.left + ListView_GetColumnWidth(list_view_, COL_NAME);
    }
    if (rc.right <= rc.left || rc.bottom <= rc.top) {
        return CDRF_SKIPDEFAULT;
    }

    HDC hdc = lvcd->nmcd.hdc;
    const int saved = SaveDC(hdc);
    IntersectClipRect(hdc, rc.left, rc.top, rc.right, rc.bottom);
    SetBkMode(hdc, TRANSPARENT);
    const int row_h = rc.bottom - rc.top;
    const int pad = scale_px(kCellPad, dpi_);
    RECT trc{rc.left + pad, rc.top, rc.right - pad / 2, rc.bottom};
    auto draw_text = [&](std::wstring_view text, COLORREF color, HFONT font, UINT align) {
        SelectObject(hdc, font);
        SetTextColor(hdc, color);
        DrawTextW(hdc, text.data(), static_cast<int>(text.size()), &trc,
                  align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    };
    const dlcore::Status status = v.progress_in.status;

    switch (lvcd->iSubItem) {
        case COL_NAME: {
            const int bar_w = scale_px(6, dpi_);
            const int bar_h = scale_px(22, dpi_);
            const RECT bar{rc.left + pad, rc.top + (row_h - bar_h) / 2,
                           rc.left + pad + bar_w, rc.top + (row_h - bar_h) / 2 + bar_h};
            rounded::fill(hdc, bar, scale_px(3, dpi_), theme::category_color(v.category));
            trc.left = bar.right + scale_px(8, dpi_);
            draw_text(v.name, RGB(0x1D, 0x1D, 0x1D), font_.get(), DT_LEFT);
            break;
        }
        case COL_SIZE:
            draw_text(v.size, theme::kTextCell, font_.get(), DT_LEFT);
            break;
        case COL_PROGRESS: {
            const int text_w = scale_px(44, dpi_);
            const int bar_h = scale_px(14, dpi_);
            const RECT bar{rc.left + pad, rc.top + (row_h - bar_h) / 2,
                           rc.right - pad / 2 - text_w - scale_px(6, dpi_),
                           rc.top + (row_h - bar_h) / 2 + bar_h};
            rounded::progress(hdc, bar, v.fraction, theme::kBgTrack, theme::progress_color(status));
            trc.left = bar.right;
            draw_text(v.progress, theme::kTextCell, font_small_.get(), DT_RIGHT);
            break;
        }
        case COL_SPEED:
            draw_text(v.speed_text, v.speed > 1.0 ? theme::kAccent : theme::kTextFaint, font_.get(), DT_LEFT);
            break;
        case COL_ETA:
            draw_text(v.eta_text, theme::kTextCell, font_.get(), DT_LEFT);
            break;
        case COL_STATUS:
            draw_text(status_label(status), theme::status_text_color(status), font_.get(), DT_LEFT);
            break;
        case COL_INTEGRITY: {
            COLORREF color = theme::kTextMuted;
            if (v.verify_rank == static_cast<int>(dlcore::VerifyState::Verified)) color = theme::kSuccess;
            if (v.verify_rank == static_cast<int>(dlcore::VerifyState::Failed)) color = theme::kDanger;
            draw_text(verify_rank_label(v.verify_rank), color, font_small_.get(), DT_LEFT);
            break;
        }
    }

    RestoreDC(hdc, saved);
    return CDRF_SKIPDEFAULT;
}

LRESULT MainWindow::handle_notify(NMHDR* hdr) {
    if (!hdr || hdr->idFrom != IDC_DOWNLOAD_LIST) return 0;

    if (hdr->code == LVN_GETDISPINFOW) {
        auto* di = reinterpret_cast<NMLVDISPINFOW*>(hdr);
        const auto row = static_cast<std::size_t>(di->item.iItem);
        if (row >= visible_.size()) return 0;
        if (!(di->item.mask & LVIF_TEXT) || !di->item.pszText || di->item.cchTextMax <= 0) return 0;
        RowView& v = *visible_[row].view;
        format_row_view(v);
        std::wstring_view text;
        switch (di->item.iSubItem) {
            case COL_NAME: text = v.name; break;
            case COL_SIZE: text = v.size; break;
            case COL_PROGRESS: text = v.progress; break;
            case COL_SPEED: text = v.speed_text; break;
            case COL_ETA: text = v.eta_text; break;
            case COL_STATUS: text = status_label(v.progress_in.status); break;
            case COL_INTEGRITY: text = verify_rank_label(v.verify_rank); break;
        }
        const std::size_t n = std::min(text.size(), static_cast<std::size_t>(di->item.cchTextMax - 1));
        std::copy_n(text.data(), n, di->item.pszText);
        di->item.pszText[n] = L'\0';
        return 0;
    }

    if (hdr->code == NM_CUSTOMDRAW) {
        auto* lvcd = reinterpret_cast<NMLVCUSTOMDRAW*>(hdr);
        // After keyboard focus moves to a row with a truncated name, the list's label-tip
        // timer runs custom draw for that row on a plain window DC, outside WM_PAINT, to
        // measure the label. Painting the row background there blanked every cell of the
        // focused row except the name, directly on screen, until the cells were next
        // repainted. Only paint when the list is actually rendering.
        if (!list_rendering_) return CDRF_DODEFAULT;
        switch (lvcd->nmcd.dwDrawStage) {
            case CDDS_PREPAINT:
                return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
            case CDDS_POSTPAINT:
                if (visible_.empty()) draw_list_empty_state(lvcd->nmcd.hdc);
                return CDRF_DODEFAULT;
            case CDDS_ITEMPREPAINT:
                draw_listview_row_bg(lvcd);
                // We paint selection/focus ourselves; stop the theme drawing its own.
                lvcd->nmcd.uItemState &= ~static_cast<UINT>(CDIS_SELECTED | CDIS_FOCUS | CDIS_HOT);
                return CDRF_NOTIFYSUBITEMDRAW;
            case CDDS_ITEMPREPAINT | CDDS_SUBITEM:
                return draw_listview_subitem(lvcd);
            default:
                return CDRF_DODEFAULT;
        }
    }

    if (hdr->code == LVN_COLUMNCLICK) {
        const auto* nmlv = reinterpret_cast<NMLISTVIEW*>(hdr);
        if (sort_col_ == nmlv->iSubItem) {
            sort_asc_ = !sort_asc_;
        } else {
            sort_col_ = nmlv->iSubItem;
            sort_asc_ = true;
        }
        update_sort_header_arrows();
        refresh_ui();
        return 0;
    }

    if (hdr->code == LVN_ITEMCHANGED) {
        const auto* nm = reinterpret_cast<const NMLISTVIEW*>(hdr);
        const bool selection_changed = (nm->uChanged & LVIF_STATE) != 0 &&
                                       ((nm->uOldState ^ nm->uNewState) & LVIS_SELECTED) != 0;
        if (selection_changed && !suppress_sel_notify_) schedule_selection_update();
        return 0;
    }

    if (hdr->code == NM_DBLCLK) {
        if (const auto* s = selected_snapshot()) {
            if (s->status == dlcore::Status::Completed) {
                (void)reveal_in_explorer(s->path);
            } else {
                handle_command(IDM_TASK_PROPERTIES);
            }
        }
        return 0;
    }

    if (hdr->code == NM_RETURN) {
        if (const auto* s = selected_snapshot()) {
            if (s->status == dlcore::Status::Completed) {
                handle_command(IDM_OPEN_FILE);
            } else {
                handle_command(IDM_TASK_PROPERTIES);
            }
        }
        return 0;
    }

    if (hdr->code == LVN_KEYDOWN) {
        const auto* kd = reinterpret_cast<NMLVKEYDOWN*>(hdr);
        if (kd->wVKey == VK_SPACE) {
            handle_command(IDM_TOGGLE_START);
            return 0;
        }
        if (kd->wVKey == VK_DELETE) {
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            handle_command(shift ? IDM_DELETE_WITH_FILE : IDM_DELETE);
            return 0;
        }
        return 0;
    }

    return 0;
}

LRESULT CALLBACK MainWindow::listview_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
    auto* self = reinterpret_cast<MainWindow*>(ref);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &MainWindow::listview_subclass_proc, uid);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (self) {
        if (msg == WM_ERASEBKGND) {
            // Never erase on screen. With LVS_EX_DOUBLEBUFFER the list's WM_PAINT renders
            // every pixel of the update region (rows and the empty space below them, in
            // the list's background colour) off screen and copies it out in one blit.
            // Filling here drew straight onto the screen first, so every row - text
            // included - blinked to blank before the buffered paint covered it again.
            // That happened on each refresh: re-sending the item count invalidates the
            // space below the last row with erase, and the erase flag is per window, so
            // the whole pending update region was cleared.
            return 1;
        }
        if (msg == WM_PAINT || msg == WM_PRINTCLIENT || msg == WM_PRINT) {
            const bool outer = self->list_rendering_;
            self->list_rendering_ = true;
            const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            self->list_rendering_ = outer;
            return r;
        }
        if (msg == WM_MOUSEMOVE) {
            LVHITTESTINFO ht{};
            ht.pt.x = static_cast<int>(static_cast<short>(LOWORD(lp)));
            ht.pt.y = static_cast<int>(static_cast<short>(HIWORD(lp)));
            ListView_HitTest(hwnd, &ht);
            const int next_row = (ht.iItem >= 0) ? ht.iItem : -1;
            if (next_row != self->hovered_list_row_) {
                const int old_row = self->hovered_list_row_;
                self->hovered_list_row_ = next_row;
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                // Not ListView_RedrawItems: it invalidates with erase.
                self->invalidate_list_row(old_row);
                self->invalidate_list_row(next_row);
            }
        } else if (msg == WM_MOUSELEAVE && self->hovered_list_row_ != -1) {
            const int old_row = self->hovered_list_row_;
            self->hovered_list_row_ = -1;
            self->invalidate_list_row(old_row);
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

}  // namespace dl::ui
