#pragma once

#include "dlcore/manager.hpp"
#include "dlcore/settings.hpp"
#include "svg_icons.hpp"

#include <optional>
#include <string>
#include <vector>

namespace dl::ui {

struct AddDownloadBatch {
    std::vector<dlcore::NewDownload> items;
};

[[nodiscard]] std::optional<AddDownloadBatch> show_add_download_dialog(
    HWND parent,
    HINSTANCE hinst,
    SvgIconRegistry& icons,
    const dlcore::Settings& current_settings,
    const std::wstring& prefill_urls = {});

}  // namespace dl::ui
