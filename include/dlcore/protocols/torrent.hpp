#pragma once

#include "dlcore/http_client.hpp"
#include "dlcore/limiter.hpp"
#include "dlcore/util.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dlcore::protocols::torrent {

// Pure C++20 Bencode value
struct BValue {
    using List = std::vector<BValue>;
    using Dict = std::map<std::string, BValue, std::less<>>;
    using Storage = std::variant<std::int64_t, std::string, List, Dict>;

    Storage data{std::int64_t{0}};

    [[nodiscard]] const std::int64_t* as_int() const noexcept { return std::get_if<std::int64_t>(&data); }
    [[nodiscard]] const std::string* as_bytes() const noexcept { return std::get_if<std::string>(&data); }
    [[nodiscard]] const List* as_list() const noexcept { return std::get_if<List>(&data); }
    [[nodiscard]] const Dict* as_dict() const noexcept { return std::get_if<Dict>(&data); }
    [[nodiscard]] const BValue* get(std::string_view key) const noexcept {
        if (const auto* d = as_dict()) {
            if (const auto it = d->find(key); it != d->end()) return &it->second;
        }
        return nullptr;
    }
};

struct BencodeParseResult {
    std::optional<BValue> value;
    std::size_t consumed{0};
    std::string error;
    explicit operator bool() const noexcept { return value.has_value(); }
};

[[nodiscard]] BencodeParseResult bencode_parse(std::string_view input, std::size_t max_depth = 64);
[[nodiscard]] std::string bencode_encode(const BValue& v);

struct TorrentFileEntry {
    std::filesystem::path relative_path;
    std::uint64_t length{0};
};

struct TorrentMeta {
    std::array<std::uint8_t, 20> info_hash{};
    std::string info_hash_hex;
    std::string name;
    std::uint64_t piece_length{0};
    std::uint64_t total_length{0};
    std::vector<std::array<std::uint8_t, 20>> piece_hashes;
    std::vector<TorrentFileEntry> files;
    std::vector<std::string> trackers;
};

struct PeerEndpoint {
    std::string ip;
    std::uint16_t port{0};
};

struct MagnetLink {
    std::array<std::uint8_t, 20> info_hash{};
    std::string info_hash_hex;
    std::optional<std::string> display_name;
    std::vector<std::string> trackers;
    std::vector<PeerEndpoint> initial_peers;
};

[[nodiscard]] Result<TorrentMeta> parse_torrent_bytes(std::span<const std::uint8_t> bytes);
[[nodiscard]] Result<TorrentMeta> parse_torrent_file(const std::filesystem::path& path);
[[nodiscard]] Result<MagnetLink> parse_magnet_uri(std::string_view uri);

// HTTP tracker announce (supports compact 6-byte IPv4 & dict peer lists)
[[nodiscard]] Result<std::vector<PeerEndpoint>> announce_http_tracker(
    IHttpClient& http,
    std::string_view tracker_url,
    const std::array<std::uint8_t, 20>& info_hash,
    std::string_view peer_id,
    std::uint64_t left_bytes,
    std::stop_token stop = {});

// BEP-3 Peer Wire Protocol downloader (connects to peers, verifies SHA-1 per piece, writes files)
[[nodiscard]] Result<std::uint64_t> download_from_peers(
    const TorrentMeta& meta,
    const std::vector<PeerEndpoint>& peers,
    const std::filesystem::path& output_dir,
    RateLimiter* limiter = nullptr,
    std::stop_token stop = {});

}  // namespace dlcore::protocols::torrent
