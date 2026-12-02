#pragma once

#include "dlcore/manager.hpp"
#include "svg_icons.hpp"

#include <filesystem>

namespace dl::ui {

[[nodiscard]] bool show_settings_dialog(
    HWND parent,
    HINSTANCE hinst,
    SvgIconRegistry& icons,
    dlcore::Manager& manager,
    const std::filesystem::path& state_dir);

}  // namespace dl::ui
