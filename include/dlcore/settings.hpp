#pragma once

#include "dlcore/category.hpp"
#include "dlcore/json.hpp"
#include "dlcore/util.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dlcore {

enum class TrafficMode : std::uint8_t {
    Custom = 0,
    Low = 1,
    Medium = 2,
    High = 3,
};

struct FolderRule {
    std::vector<std::string> extensions;
    std::filesystem::path folder;
};

struct SiteRule {
    std::string host;
    std::string username;
    std::uint32_t max_concurrent{2};
    std::uint32_t connections{4};
};

struct RemoteSettings {
    bool enabled{false};
    std::string bind{"127.0.0.1:8765"};
    std::string token;

    [[nodiscard]] std::optional<std::string> validate() const;
};

// External module choices (docs/modules.md). Approvals change only through
// modules::approve / modules::revoke (app button or dlxctl), never through the
// remote API, a settings form or an import file.
struct ModuleSettings {
    bool enabled{false};
    // Module id -> lowercase hex SHA-256 of the approved module.json.
    std::map<std::string, std::string, std::less<>> approved;

    [[nodiscard]] std::optional<std::string> validate() const;
    bool operator==(const ModuleSettings&) const = default;
};

struct Schedule {
    bool enabled{false};
    std::string start{"02:00"};
    std::string stop{"07:00"};

    [[nodiscard]] static std::optional<std::uint32_t> parse_hm(std::string_view hhmm) noexcept;
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool allows(std::uint32_t minute_of_day) const noexcept;
    [[nodiscard]] bool allows_now() const;
};

struct Settings {
    std::string language{"zh-TW"};
    std::filesystem::path download_dir;
    bool category_folders{false};
    std::uint32_t max_concurrent{3};
    std::uint32_t max_connections{8};
    std::uint64_t global_limit{0};
    std::uint64_t per_download_limit{0};
    std::uint32_t retries{5};
    std::string proxy;
    Schedule schedule;
    bool watch_clipboard{false};
    bool clipboard_auto_download{false};
    bool launch_at_login{false};
    bool auto_verify{true};
    TrafficMode traffic_mode{TrafficMode::Custom};
    std::array<std::uint64_t, 3> traffic_presets{64ULL * 1024ULL, 512ULL * 1024ULL, 0ULL};
    std::vector<SiteRule> site_rules;
    std::vector<FolderRule> folder_rules;
    RemoteSettings remote;
    ConflictPolicy conflict{ConflictPolicy::Rename};
    ModuleSettings modules;

    [[nodiscard]] static Settings defaults();
    [[nodiscard]] std::optional<std::string> validate() const;
    [[nodiscard]] std::uint64_t effective_global_limit() const noexcept;
    [[nodiscard]] std::filesystem::path folder_for_name(
        std::string_view name, Category cat) const;

    [[nodiscard]] json::Value to_json() const;
    [[nodiscard]] static Settings from_json(const json::Value& v);
    [[nodiscard]] static Settings load(const std::filesystem::path& path);
    [[nodiscard]] Result<void> save(const std::filesystem::path& path) const;
};

}  // namespace dlcore
