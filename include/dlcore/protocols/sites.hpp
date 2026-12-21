#pragma once

#include "dlcore/http_client.hpp"
#include "dlcore/util.hpp"

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace dlcore::protocols::sites {

struct MediaStream {
    std::string url;
    std::optional<std::uint64_t> length;
    std::string mime;
    std::uint32_t itag{0};
    std::uint32_t height{0};
    std::uint64_t bitrate{0};
};

enum class YouTubeChoiceKind : std::uint8_t {
    Split = 0,
    Audio = 1,
    Progressive = 2,
    Hls = 3,
};

struct YouTubeResolved {
    std::string client_name;
    std::optional<std::string> title;
    std::string user_agent;
    YouTubeChoiceKind kind{YouTubeChoiceKind::Progressive};
    std::optional<MediaStream> video;
    std::optional<MediaStream> audio;
    std::optional<MediaStream> progressive;
    std::optional<std::string> hls_url;
};

struct FacebookResolved {
    std::string url;
    std::optional<std::string> sd_url;
    std::optional<std::string> title;
    std::string user_agent;
    bool is_hd{false};
};

// One downloadable rendition of an X video.
struct XVariant {
    std::string url;
    std::string label;  // "1080p" from the frame size in the URL, "HLS", or the bitrate
    std::uint64_t bitrate{0};  // 0: not given
    bool is_hls{false};
};

// `url`, `bitrate` and `is_hls` describe the best variant, variants.front().
struct XResolved {
    std::string url;
    std::optional<std::string> title;
    std::uint64_t bitrate{0};
    bool is_hls{false};
    // Every usable variant of the chosen video, best first: MP4 by bitrate (a variant
    // without a bitrate after those with one), then the HLS playlist.
    std::vector<XVariant> variants;
};

struct ThreadsResolved {
    std::string url;  // the largest progressive MP4 (video and sound in one file)
    std::optional<std::string> title;
    std::uint32_t height{0};       // 0: not given
    std::size_t video_count{0};    // videos in the post; `url` is the first
};

struct GitHubRepoRef {
    std::string owner;
    std::string repo;
    std::optional<std::string> ref;
    // A tree URL with a literal slash may carry the rest of the ref as well as a path.
    std::string tree_suffix;
    // Empty for an unqualified ref, otherwise its Git namespace.
    std::string_view ref_namespace;
};

struct GitHubRepoResolved {
    std::string url;
    std::string filename;
};

// Pure URL / token helpers (offline-testable)
[[nodiscard]] std::optional<std::string> youtube_video_id(std::string_view url);
[[nodiscard]] std::optional<std::string> x_status_id(std::string_view url);
[[nodiscard]] std::string x_syndication_token(std::string_view status_id);
[[nodiscard]] std::optional<std::string> facebook_reel_id(std::string_view url);
// The code of a Threads post link (/@user/post/<CODE>, /t/<CODE>) or share link (/share/<CODE>).
[[nodiscard]] std::optional<std::string> threads_link_code(std::string_view url);
[[nodiscard]] std::optional<GitHubRepoRef> github_repo_ref(std::string_view url);

// Online resolvers (injectable base URL for deterministic loopback tests). `proxy` is the
// configured proxy (empty: none); every request a resolver makes goes through it.
// `probe_streams`: fetch the last byte of each chosen stream and move on to the next
// InnerTube client when googlevideo refuses it (a stream that needs a PO token).
// Media requests must reuse YouTubeResolved::user_agent.
[[nodiscard]] Result<YouTubeResolved> resolve_youtube(
    IHttpClient& http,
    std::string_view url,
    bool audio_only = false,
    std::string_view api_base = "https://www.youtube.com/",
    std::stop_token stop = {},
    std::string_view proxy = {},
    bool probe_streams = false);

struct XEndpoints {
    std::string_view api = "https://api.x.com/";
    std::string_view syndication = "https://cdn.syndication.twimg.com/";
};

// X: the web client's GraphQL API with a guest token, or the syndication API's tweet-result
// when that fails. The first video is taken from the tweet's own media, then from the media
// of its unified card (ads and promoted posts), then the same way from the quoted tweet.
// Card media must be on https://*.twimg.com.
[[nodiscard]] Result<XResolved> resolve_x(
    IHttpClient& http,
    std::string_view url,
    const XEndpoints& endpoints = {},
    std::stop_token stop = {},
    std::string_view proxy = {});

[[nodiscard]] Result<FacebookResolved> resolve_facebook_reel(
    IHttpClient& http,
    std::string_view url,
    std::optional<std::string> cookie = std::nullopt,
    std::string_view fetch_url_override = {},
    std::stop_token stop = {},
    std::string_view proxy = {});

// Threads: the post's JSON embedded in its public page (no login needed). The first video is
// taken from the post itself (its carousel included), then from the post it quotes; related
// posts and replies on the same page are never used.
[[nodiscard]] Result<ThreadsResolved> resolve_threads(
    IHttpClient& http,
    std::string_view url,
    std::optional<std::string> cookie = std::nullopt,
    std::stop_token stop = {},
    std::string_view proxy = {});

[[nodiscard]] Result<GitHubRepoResolved> resolve_github_repo(
    IHttpClient& http,
    std::string_view url,
    std::string_view api_base = "https://api.github.com",
    std::stop_token stop = {},
    std::string_view proxy = {});

}  // namespace dlcore::protocols::sites
