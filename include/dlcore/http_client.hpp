#pragma once

#include "dlcore/checksum.hpp"
#include "dlcore/util.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace dlcore {

struct ParsedUrl {
    std::string scheme;
    std::string userinfo;
    std::string host;
    std::optional<std::uint16_t> port;
    std::string path;
    std::optional<std::string> query;
    std::optional<std::string> fragment;

    [[nodiscard]] std::optional<std::uint16_t> effective_port() const noexcept;
    [[nodiscard]] std::optional<std::string> origin_ascii() const;
    [[nodiscard]] std::string to_string() const;
};

[[nodiscard]] std::optional<ParsedUrl> parse_url(std::string_view input);
[[nodiscard]] bool same_origin(const ParsedUrl& a, const ParsedUrl& b) noexcept;
[[nodiscard]] std::optional<ParsedUrl> resolve_relative_url(
    const ParsedUrl& base, std::string_view ref);

struct ContentRange {
    std::uint64_t start{0};
    std::uint64_t end{0};
    std::optional<std::uint64_t> total;
};

[[nodiscard]] std::optional<ContentRange> parse_content_range(std::string_view header);

struct HttpRequest {
    std::string method{"GET"};
    std::string url;
    HeaderList headers;
    std::optional<std::string> user_agent;
    std::optional<std::string> referer;
    std::optional<std::string> cookie;
    std::optional<std::string> authorization;
    std::optional<std::string> range;
    std::optional<std::string> if_range;
    std::optional<std::string> content_type;
    std::optional<std::string> body;
    std::optional<std::string> proxy;
    bool follow_redirects{true};
    std::uint32_t max_redirects{10};
    std::chrono::milliseconds connect_timeout{std::chrono::seconds(15)};
    std::chrono::milliseconds read_timeout{std::chrono::seconds(30)};
};

class IHttpStream {
public:
    virtual ~IHttpStream() = default;
    IHttpStream(const IHttpStream&) = delete;
    IHttpStream& operator=(const IHttpStream&) = delete;
    IHttpStream(IHttpStream&&) = delete;
    IHttpStream& operator=(IHttpStream&&) = delete;

    [[nodiscard]] virtual Result<std::size_t> read(
        std::span<std::uint8_t> buf, std::stop_token stop) = 0;

protected:
    IHttpStream() = default;
};

struct HttpResponse {
    std::uint16_t status_code{0};
    std::string reason_phrase;
    std::string final_url;
    HeaderList headers;
    std::optional<std::uint64_t> content_length;
    std::unique_ptr<IHttpStream> body;

    [[nodiscard]] bool is_success() const noexcept {
        return status_code >= 200 && status_code < 300;
    }
    [[nodiscard]] bool is_redirection() const noexcept {
        return status_code >= 300 && status_code < 400;
    }
    [[nodiscard]] std::optional<std::string_view> first_header(
        std::string_view name_lower) const noexcept;
    [[nodiscard]] std::vector<std::string_view> all_headers(
        std::string_view name_lower) const;
};

class IHttpClient {
public:
    virtual ~IHttpClient() = default;
    IHttpClient(const IHttpClient&) = delete;
    IHttpClient& operator=(const IHttpClient&) = delete;
    IHttpClient(IHttpClient&&) = delete;
    IHttpClient& operator=(IHttpClient&&) = delete;

    [[nodiscard]] virtual Result<HttpResponse> send(
        const HttpRequest& req, std::stop_token stop) = 0;

protected:
    IHttpClient() = default;
};

[[nodiscard]] std::unique_ptr<IHttpClient> make_native_http_client();
[[nodiscard]] Result<std::string> read_body_limited(
    IHttpStream& stream, std::size_t max_bytes, std::stop_token stop);

namespace google_drive {
[[nodiscard]] bool is_drive(const ParsedUrl& url) noexcept;
[[nodiscard]] bool is_sign_in(const ParsedUrl& url) noexcept;
[[nodiscard]] Result<ParsedUrl> download_url(std::string_view input);
[[nodiscard]] bool is_html_page(const HttpResponse& response) noexcept;
[[nodiscard]] Result<void> validate_file_response(
    const HttpResponse& response, bool drive_download);
[[nodiscard]] std::optional<ParsedUrl> parse_confirmation(
    const ParsedUrl& base, std::string_view html);
}  // namespace google_drive

}  // namespace dlcore
