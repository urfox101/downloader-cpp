#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace dlcore {

enum class Category : std::int32_t {
    Video = 0,
    Audio = 1,
    Archive = 2,
    Document = 3,
    Program = 4,
    Image = 5,
    Other = 6,
};

inline constexpr std::array<Category, 7> kAllCategories{
    Category::Video,
    Category::Audio,
    Category::Archive,
    Category::Document,
    Category::Program,
    Category::Image,
    Category::Other,
};

[[nodiscard]] constexpr std::int32_t category_index(Category c) noexcept {
    return static_cast<std::int32_t>(c);
}

[[nodiscard]] constexpr std::string_view category_folder(Category c) noexcept {
    switch (c) {
        case Category::Video: return "Video";
        case Category::Audio: return "Music";
        case Category::Archive: return "Archives";
        case Category::Document: return "Documents";
        case Category::Program: return "Programs";
        case Category::Image: return "Images";
        case Category::Other: return "Other";
    }
    return "Other";
}

[[nodiscard]] Category category_from_name(std::string_view file_name);

}  // namespace dlcore
