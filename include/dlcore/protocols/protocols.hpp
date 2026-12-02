#pragma once

#include "dlcore/http_client.hpp"
#include "dlcore/limiter.hpp"
#include "dlcore/util.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace dlcore::protocols {

struct Capability {
    std::string name;
    bool available{true};
    std::string note;
};

[[nodiscard]] std::vector<Capability> capabilities();

// Native FTP client (PASV/EPSV/SIZE/MDTM/RETR/NLST)
struct FtpEntry {
    std::string name;
    bool is_dir{false};
};

[[nodiscard]] Result<std::vector<std::string>> list_ftp(
    std::string_view ftp_url, std::stop_token stop = {});

[[nodiscard]] Result<std::uint64_t> download_ftp(
    std::string_view ftp_url,
    const std::filesystem::path& dest_path,
    RateLimiter* limiter = nullptr,
    std::stop_token stop = {});

// Metalink v3 / v4 XML descriptor parser
struct MetalinkUrl {
    std::string url;
    std::uint32_t priority{999999};
};

struct MetalinkHash {
    std::string type;
    std::string value;
};

struct MetalinkFile {
    std::string name;
    std::optional<std::uint64_t> size;
    std::vector<MetalinkUrl> urls;
    std::vector<MetalinkHash> hashes;
};

[[nodiscard]] Result<std::vector<MetalinkFile>> parse_metalink(std::string_view xml);

// HLS (.m3u8) master & media playlist parser
struct HlsVariant {
    std::string uri;
    std::uint64_t bandwidth{0};
    std::string resolution;
};

struct HlsSegment {
    std::string uri;
    double duration{0.0};
    std::uint64_t sequence{0};
    std::optional<std::string> key_method;
    std::optional<std::string> key_uri;
    std::optional<std::string> key_iv;
};

struct HlsPlaylist {
    bool is_master{false};
    bool end_list{false};
    double target_duration{0.0};
    std::uint64_t media_sequence{0};
    std::vector<HlsVariant> variants;
    std::vector<HlsSegment> segments;
};

[[nodiscard]] Result<HlsPlaylist> parse_hls_playlist(
    std::string_view m3u8_text, std::string_view base_url);

// Webpage HTML link grabber (bounded same-origin BFS)
[[nodiscard]] std::vector<std::string> extract_html_links(
    std::string_view html, const ParsedUrl& base_url);

[[nodiscard]] Result<std::vector<std::string>> crawl_links(
    IHttpClient& http,
    std::string_view start_url,
    std::uint32_t max_depth = 1,
    std::uint32_t max_pages = 16,
    std::stop_token stop = {});

}  // namespace dlcore::protocols
