#pragma once

#include "dlcore/manager.hpp"
#include "svg_icons.hpp"

#include <cstdint>

namespace dl::ui {

[[nodiscard]] bool show_task_properties_dialog(
    HWND parent,
    HINSTANCE hinst,
    SvgIconRegistry& icons,
    dlcore::Manager& manager,
    std::uint64_t task_id);

}  // namespace dl::ui
