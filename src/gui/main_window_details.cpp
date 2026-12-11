// Details card and status bar text, and the cache of the statics' last-set text.

#include "main_window.hpp"

#include "dlcore/checksum.hpp"
#include "dlcore/util.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dl::ui {

using namespace main_window;

namespace {

// human_size() and algo_name() output is plain ASCII, so widening needs no UTF-8 decoding.
void append_ascii(std::wstring& out, std::string_view s) {
    out.append(s.begin(), s.end());
}

void append_human_size(std::wstring& out, std::uint64_t bytes) {
    append_ascii(out, dlcore::human_size(bytes));
}

[[nodiscard]] std::wstring_view priority_label(std::int32_t priority) noexcept {
    if (priority < 0) return I18n::tr(StrKey::PriorityLow);
    if (priority > 0) return I18n::tr(StrKey::PriorityHigh);
    return I18n::tr(StrKey::PriorityNormal);
}

[[nodiscard]] std::wstring_view traffic_mode_label(dlcore::TrafficMode mode) noexcept {
    switch (mode) {
        case dlcore::TrafficMode::Custom: return I18n::tr(StrKey::TrafficCustom);
        case dlcore::TrafficMode::Low: return I18n::tr(StrKey::TrafficLow);
        case dlcore::TrafficMode::Medium: return I18n::tr(StrKey::TrafficMedium);
        case dlcore::TrafficMode::High: return I18n::tr(StrKey::TrafficHigh);
    }
    return I18n::tr(StrKey::TrafficCustom);
}

}  // namespace

// Text of the statics we own, as last set, so a refresh neither round-trips
// GetWindowText nor re-sets (and repaints) an unchanged control.
std::wstring_view MainWindow::cached_text(HWND w) const {
    const auto it = text_cache_.find(w);
    return it == text_cache_.end() ? std::wstring_view{} : std::wstring_view(it->second);
}

bool MainWindow::set_text_if_changed(HWND w, std::wstring_view text) {
    if (!w) return false;
    auto [it, inserted] = text_cache_.try_emplace(w);
    if (!inserted && it->second == text) return false;
    it->second.assign(text);
    SetWindowTextW(w, it->second.c_str());
    return true;
}

void MainWindow::update_detail_panel() {
    const auto* s = selected_snapshot();
    const bool want_visible = (s != nullptr);
    // Both flags size the details card. Applying them together lays the window out once
    // when a selection shows the card for a task with a verify line, instead of twice.
    const bool want_verify = s ? s->verification.has_value() : detail_has_verify_;
    if (want_visible != detail_visible_ || want_verify != detail_has_verify_) {
        detail_visible_ = want_visible;
        detail_has_verify_ = want_verify;
        layout();
    }
    if (!s) {
        detail_has_error_ = false;
        seg_bar_.set_data({}, theme::kSegmentFill, {});
        return;
    }

    set_text_if_changed(detail_name_, utf8_to_wide(s->name));
    set_text_if_changed(detail_url_, utf8_to_wide(s->url));

    // The other lines are rebuilt every refresh but rarely change. Build them in one
    // buffer that keeps its capacity, instead of a chain of temporaries per line.
    std::wstring& text = text_scratch_;
    text.assign(I18n::tr(StrKey::DetailSavedTo));
    text += L": ";
    text += s->path.native();
    set_text_if_changed(detail_path_, text);

    text.clear();
    append_human_size(text, s->downloaded);
    if (s->total) {
        text += L" / ";
        append_human_size(text, *s->total);
    }
    if (s->speed > 1.0) {
        text += L"  ↓ ";
        append_human_size(text, static_cast<std::uint64_t>(s->speed));
        text += L"/s";
    }
    set_text_if_changed(detail_size_, text);

    text.assign(I18n::tr(StrKey::DetailConnsLabel));
    text += L": ";
    text += std::to_wstring(s->active_connections);
    text += L"/";
    text += std::to_wstring(s->connections);
    text += L"      ";
    text += I18n::tr(StrKey::DetailResumeLabel);
    text += L": ";
    text += I18n::tr(s->resumable ? StrKey::DetailYes : StrKey::DetailNo);
    text += L"      ";
    text += I18n::tr(StrKey::DetailPriorityLabel);
    text += L": ";
    text += priority_label(s->priority);
    text += L"      ";
    text += I18n::tr(StrKey::DetailLimitLabel);
    text += L": ";
    if (s->speed_limit > 0) {
        append_human_size(text, s->speed_limit);
        text += L"/s";
    } else {
        text += I18n::tr(StrKey::DetailUnlimited);
    }
    // The meta static is as wide as its text; re-place just that line, not the window.
    if (set_text_if_changed(detail_meta_, text)) place_detail_meta();
    detail_has_error_ = s->error.has_value() && !s->error->empty();
    set_text_if_changed(detail_error_, detail_has_error_ ? utf8_to_wide(*s->error) : std::wstring());

    text.assign(verify_label(s->verification));
    if (s->verification && s->verification->algo) {
        text += L"      ";
        append_ascii(text, dlcore::algo_name(*s->verification->algo));
    }
    if (s->verification && !s->verification->source.empty()) {
        text += L"      ";
        text += utf8_to_wide(s->verification->source);
    }
    const COLORREF prev_verify_color = detail_verify_color_;
    detail_verify_color_ = s->verification ? theme::verify_color(s->verification->state)
                                           : theme::kTextBody;
    if (s->verification && s->verification->state != dlcore::VerifyState::Verified &&
        s->verification->state != dlcore::VerifyState::Failed) {
        detail_verify_color_ = theme::kTextBody;
    }
    if (!set_text_if_changed(detail_verify_, text) && prev_verify_color != detail_verify_color_) {
        InvalidateRect(detail_verify_, nullptr, FALSE);
    }

    std::vector<SegmentSlice> slices;
    if (s->status == dlcore::Status::Verifying) {
        slices.push_back(SegmentSlice{0.0f, 1.0f, std::clamp(s->verify_progress, 0.0f, 1.0f)});
    } else if (s->total && *s->total > 0) {
        if (!s->segments.empty()) {
            slices.reserve(s->segments.size());
            const float tot = static_cast<float>(*s->total);
            for (const auto& [st, pos, end] : s->segments) {
                const float x = static_cast<float>(st) / tot;
                const float w = static_cast<float>(end > st ? (end - st) : 0) / tot;
                const float d = (end > st)
                                    ? static_cast<float>(pos > st ? (pos - st) : 0) /
                                          static_cast<float>(end - st)
                                    : 0.0f;
                slices.push_back(SegmentSlice{x, w, d});
            }
        } else {
            slices.push_back(SegmentSlice{0.0f, 1.0f, progress_fraction(*s)});
        }
    } else if (s->status == dlcore::Status::Completed) {
        slices.push_back(SegmentSlice{0.0f, 1.0f, 1.0f});
    }
    seg_bar_.set_data(std::move(slices), theme::kSegmentFill, {});
}

void MainWindow::update_status_bar(std::size_t active_count, double total_speed_bps) {
    std::wstring line = format_two_counts(
        I18n::tr(StrKey::StatusCountsFmt), all_snaps_.size(), active_count);
    line += L"  ·  ";
    line += I18n::tr(StrKey::StatusTrafficMode);
    line += traffic_mode_label(manager_.settings().traffic_mode);
    // The status text is as wide as its text; re-place just the status line.
    if (set_text_if_changed(status_text_, line)) place_status_text();
    set_text_if_changed(status_hint_, I18n::tr(StrKey::StatusDblClickHint));

    std::wstring& text = text_scratch_;
    text.assign(L"↓ ");
    append_human_size(text, static_cast<std::uint64_t>(std::max(0.0, total_speed_bps)));
    text += L"/s";
    set_text_if_changed(speed_label_, text);
}

}  // namespace dl::ui
