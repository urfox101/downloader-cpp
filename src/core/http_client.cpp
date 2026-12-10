#include "dlcore/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace dlcore {

std::optional<std::uint16_t> ParsedUrl::effective_port() const noexcept {
    if (port) return port;
    if (scheme == "http") return 80;
    if (scheme == "https") return 443;
    if (scheme == "ftp") return 21;
    return std::nullopt;
}

std::optional<std::string> ParsedUrl::origin_ascii() const {
    const auto p = effective_port();
    if (scheme.empty() || host.empty() || !p) return std::nullopt;
    std::string out = scheme + "://" + to_lower_ascii(host);
    const bool is_default = (scheme == "http" && *p == 80) ||
                            (scheme == "https" && *p == 443) ||
                            (scheme == "ftp" && *p == 21);
    if (!is_default) {
        out += ":" + std::to_string(*p);
    }
    return out;
}

std::string ParsedUrl::to_string() const {
    std::string out = scheme + "://";
    if (!userinfo.empty()) out += userinfo + "@";
    if (host.find(':') != std::string::npos && host.front() != '[') {
        out += "[" + host + "]";
    } else {
        out += host;
    }
    if (port) out += ":" + std::to_string(*port);
    out += path.empty() ? "/" : path;
    if (query) out += "?" + *query;
    if (fragment) out += "#" + *fragment;
    return out;
}

std::optional<ParsedUrl> parse_url(std::string_view input) {
    const auto scheme_end = input.find("://");
    if (scheme_end == std::string_view::npos || scheme_end == 0) return std::nullopt;

    ParsedUrl u;
    u.scheme = to_lower_ascii(input.substr(0, scheme_end));
    std::string_view rest = input.substr(scheme_end + 3);

    if (const auto hash = rest.find('#'); hash != std::string_view::npos) {
        u.fragment = std::string(rest.substr(hash + 1));
        rest = rest.substr(0, hash);
    }
    if (const auto q = rest.find('?'); q != std::string_view::npos) {
        u.query = std::string(rest.substr(q + 1));
        rest = rest.substr(0, q);
    }
    std::string_view authority = rest;
    if (const auto slash = rest.find('/'); slash != std::string_view::npos) {
        authority = rest.substr(0, slash);
        u.path = std::string(rest.substr(slash));
    } else {
        u.path = "/";
    }
    if (authority.empty()) return std::nullopt;

    if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
        u.userinfo = std::string(authority.substr(0, at));
        authority = authority.substr(at + 1);
    }
    if (authority.empty()) return std::nullopt;

    if (authority.front() == '[') {
        const auto rb = authority.find(']');
        if (rb == std::string_view::npos) return std::nullopt;
        u.host = to_lower_ascii(authority.substr(1, rb - 1));
        if (rb + 1 < authority.size()) {
            if (authority[rb + 1] != ':') return std::nullopt;
            const auto pstr = authority.substr(rb + 2);
            std::uint16_t p = 0;
            const auto [ptr, ec] = std::from_chars(pstr.data(), pstr.data() + pstr.size(), p);
            if (ec != std::errc() || ptr != pstr.data() + pstr.size() || p == 0) return std::nullopt;
            u.port = p;
        }
    } else {
        if (const auto colon = authority.rfind(':'); colon != std::string_view::npos) {
            u.host = to_lower_ascii(authority.substr(0, colon));
            const auto pstr = authority.substr(colon + 1);
            std::uint16_t p = 0;
            const auto [ptr, ec] = std::from_chars(pstr.data(), pstr.data() + pstr.size(), p);
            if (ec != std::errc() || ptr != pstr.data() + pstr.size() || p == 0) return std::nullopt;
            u.port = p;
        } else {
            u.host = to_lower_ascii(authority);
        }
    }
    if (u.host.empty()) return std::nullopt;
    return u;
}

bool same_origin(const ParsedUrl& a, const ParsedUrl& b) noexcept {
    return a.scheme == b.scheme && a.host == b.host && a.effective_port() == b.effective_port();
}

std::optional<ParsedUrl> resolve_relative_url(const ParsedUrl& base, std::string_view ref) {
    const std::string s = trim_ascii(ref);
    if (s.empty()) return base;
    if (s.find("://") != std::string::npos) {
        return parse_url(s);
    }
    if (s.starts_with("//")) {
        return parse_url(base.scheme + ":" + s);
    }
    ParsedUrl out = base;
    out.query.reset();
    out.fragment.reset();
    std::string_view sv = s;
    if (const auto hash = sv.find('#'); hash != std::string_view::npos) {
        out.fragment = std::string(sv.substr(hash + 1));
        sv = sv.substr(0, hash);
    }
    if (const auto q = sv.find('?'); q != std::string_view::npos) {
        out.query = std::string(sv.substr(q + 1));
        sv = sv.substr(0, q);
    }
    if (sv.empty()) {
        return out;
    }
    if (sv.front() == '/') {
        out.path = std::string(sv);
    } else {
        const auto slash = base.path.rfind('/');
        const std::string dir = (slash == std::string::npos) ? "/" : base.path.substr(0, slash + 1);
        out.path = dir + std::string(sv);
    }
    return out;
}

std::optional<ContentRange> parse_content_range(std::string_view header) {
    const std::string s = trim_ascii(header);
    if (!to_lower_ascii(s).starts_with("bytes ")) return std::nullopt;
    std::string_view rest = std::string_view(s).substr(6);
    const auto slash = rest.find('/');
    if (slash == std::string_view::npos) return std::nullopt;
    const auto range_part = rest.substr(0, slash);
    const auto total_part = rest.substr(slash + 1);
    const auto dash = range_part.find('-');
    if (dash == std::string_view::npos) return std::nullopt;

    ContentRange cr;
    auto parse_u64 = [](std::string_view sv, std::uint64_t& out) {
        if (sv.empty()) return false;
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
        return ec == std::errc() && ptr == sv.data() + sv.size();
    };
    if (!parse_u64(range_part.substr(0, dash), cr.start)) return std::nullopt;
    if (!parse_u64(range_part.substr(dash + 1), cr.end)) return std::nullopt;
    if (cr.start > cr.end) return std::nullopt;
    if (total_part != "*") {
        std::uint64_t t = 0;
        if (!parse_u64(total_part, t)) return std::nullopt;
        // RFC 9110 14.4: last-pos < complete-length ("bytes 5-9/7" is invalid).
        if (cr.end >= t) return std::nullopt;
        cr.total = t;
    }
    return cr;
}

std::optional<std::string_view> HttpResponse::first_header(
    std::string_view name_lower) const noexcept {
    for (const auto& [k, v] : headers) {
        if (to_lower_ascii(k) == name_lower) return std::string_view(v);
    }
    return std::nullopt;
}

std::vector<std::string_view> HttpResponse::all_headers(std::string_view name_lower) const {
    std::vector<std::string_view> out;
    for (const auto& [k, v] : headers) {
        if (to_lower_ascii(k) == name_lower) out.emplace_back(v);
    }
    return out;
}

Result<std::string> read_body_limited(
    IHttpStream& stream, std::size_t max_bytes, std::stop_token stop) {
    std::string out;
    std::array<std::uint8_t, 8192> buf{};
    while (true) {
        if (stop.stop_requested()) {
            return Result<std::string>::err("cancelled");
        }
        auto r = stream.read(buf, stop);
        if (!r) return Result<std::string>::err(r.error());
        if (r.value() == 0) break;
        if (out.size() + r.value() > max_bytes) {
            return Result<std::string>::err("response body exceeded limit");
        }
        out.append(reinterpret_cast<const char*>(buf.data()), r.value());
    }
    return Result<std::string>::ok(std::move(out));
}

// ================= Google Drive helpers =================
namespace google_drive {

bool is_drive(const ParsedUrl& url) noexcept {
    return url.host == "drive.google.com" || url.host == "drive.usercontent.google.com" ||
           url.host == "docs.google.com";
}

bool is_sign_in(const ParsedUrl& url) noexcept {
    return url.host == "accounts.google.com";
}

Result<ParsedUrl> download_url(std::string_view input) {
    const auto parsed = parse_url(input);
    if (!parsed) return Result<ParsedUrl>::err("Google Drive: invalid url");
    if (!is_drive(*parsed)) return Result<ParsedUrl>::ok(*parsed);

    // Reject folder URLs
    if (parsed->path.find("/folders/") != std::string::npos) {
        return Result<ParsedUrl>::err(
            "Google Drive: folder links are not supported; select individual files in your browser");
    }
    // /file/d/<ID>/...
    std::string id;
    if (const auto pos = parsed->path.find("/file/d/"); pos != std::string::npos) {
        const auto start = pos + 8;
        const auto end = parsed->path.find('/', start);
        id = parsed->path.substr(start, end == std::string::npos ? std::string::npos : end - start);
    } else if (parsed->query) {
        // ?id=<ID>
        std::string_view q = *parsed->query;
        while (!q.empty()) {
            const auto amp = q.find('&');
            const auto part = (amp == std::string_view::npos) ? q : q.substr(0, amp);
            if (part.starts_with("id=")) {
                id = std::string(part.substr(3));
                break;
            }
            if (amp == std::string_view::npos) break;
            q = q.substr(amp + 1);
        }
    }
    if (id.empty()) return Result<ParsedUrl>::ok(*parsed);
    const std::string direct =
        "https://drive.usercontent.google.com/download?id=" + id + "&export=download&confirm=t";
    auto out = parse_url(direct);
    if (!out) return Result<ParsedUrl>::err("Google Drive: failed to build download url");
    return Result<ParsedUrl>::ok(*out);
}

bool is_html_page(const HttpResponse& response) noexcept {
    if (const auto ct = response.first_header("content-type")) {
        const std::string lower = to_lower_ascii(*ct);
        return lower.find("text/html") != std::string::npos ||
               lower.find("application/xhtml+xml") != std::string::npos;
    }
    return false;
}

Result<void> validate_file_response(const HttpResponse& response, bool drive_download) {
    if (const auto u = parse_url(response.final_url); u && is_sign_in(*u)) {
        return Result<void>::err("Google Drive: login required (redirected to accounts.google.com)");
    }
    if (drive_download && is_html_page(response)) {
        return Result<void>::err("Google Drive: server returned an HTML page instead of file content");
    }
    return Result<void>::ok();
}

std::optional<ParsedUrl> parse_confirmation(const ParsedUrl& base, std::string_view html) {
    // Look for download-form action="..." or confirm=... link
    const auto form_pos = html.find("id=\"download-form\"");
    if (form_pos != std::string_view::npos) {
        const auto action_pos = html.find("action=\"", form_pos);
        if (action_pos != std::string_view::npos) {
            const auto end = html.find('"', action_pos + 8);
            if (end != std::string_view::npos) {
                std::string action(html.substr(action_pos + 8, end - (action_pos + 8)));
                // Decode &amp;
                for (std::size_t p = 0; (p = action.find("&amp;", p)) != std::string::npos;) {
                    action.replace(p, 5, "&");
                }
                return resolve_relative_url(base, action);
            }
        }
    }
    return std::nullopt;
}

}  // namespace google_drive

// ================= Platform Native HTTP Client =================
namespace {

// Header values are written as "Name: value\r\n" lines, so a CR, LF or NUL in one would
// end the line and inject request headers; such a request is refused outright.
std::optional<std::string> header_injection_error(const HttpRequest& req) {
    auto bad = [](std::string_view v) { return v.find_first_of(std::string_view("\r\n\0", 3)) != std::string_view::npos; };
    for (const auto& [name, value] : {std::pair{"User-Agent", &req.user_agent}, std::pair{"Referer", &req.referer},
                                      std::pair{"Cookie", &req.cookie}, std::pair{"Authorization", &req.authorization},
                                      std::pair{"Range", &req.range}, std::pair{"If-Range", &req.if_range},
                                      std::pair{"Content-Type", &req.content_type}}) {
        if (value->has_value() && bad(**value)) return std::string("invalid header value: control character in ") + name;
    }
    for (const auto& [k, v] : req.headers) {
        if (bad(k) || bad(v) || k.find(':') != std::string::npos) {
            return "invalid header value: control character in " + k;
        }
    }
    return std::nullopt;
}

#ifdef _WIN32

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

struct WinHttpDeleter {
    void operator()(HINTERNET h) const noexcept {
        if (h) WinHttpCloseHandle(h);
    }
};
using UniqueHInternet = std::unique_ptr<void, WinHttpDeleter>;

class WinHttpStream final : public IHttpStream {
public:
    WinHttpStream(UniqueHInternet session, UniqueHInternet connect, UniqueHInternet request)
        : session_(std::move(session)),
          connect_(std::move(connect)),
          request_(std::move(request)) {}

    Result<std::size_t> read(std::span<std::uint8_t> buf, std::stop_token stop) override {
        if (stop.stop_requested()) return Result<std::size_t>::err("cancelled");
        if (buf.empty()) return Result<std::size_t>::ok(0);
        DWORD read_bytes = 0;
        const BOOL ok = WinHttpReadData(
            request_.get(), buf.data(), static_cast<DWORD>(buf.size()), &read_bytes);
        if (!ok) {
            if (stop.stop_requested()) return Result<std::size_t>::err("cancelled");
            return Result<std::size_t>::err(
                "network error: WinHttpReadData failed (" + std::to_string(GetLastError()) + ")");
        }
        return Result<std::size_t>::ok(static_cast<std::size_t>(read_bytes));
    }

private:
    UniqueHInternet session_;
    UniqueHInternet connect_;
    UniqueHInternet request_;
};

class WinHttpClient final : public IHttpClient {
public:
    Result<HttpResponse> send(const HttpRequest& req, std::stop_token stop) override {
        if (auto bad = header_injection_error(req)) return Result<HttpResponse>::err(std::move(*bad));
        auto cur_url = parse_url(req.url);
        if (!cur_url) return Result<HttpResponse>::err("invalid url: " + req.url);
        const ParsedUrl initial_url = *cur_url;

        for (std::uint32_t hop = 0; hop <= req.max_redirects; ++hop) {
            if (stop.stop_requested()) return Result<HttpResponse>::err("cancelled");
            const std::wstring ua = utf8_to_wide(
                req.user_agent.value_or("Downloader-Cpp/0.11.1"));
            DWORD access_type = WINHTTP_ACCESS_TYPE_DEFAULT_PROXY;
            std::wstring wproxy;
            if (req.proxy && !req.proxy->empty()) {
                access_type = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
                wproxy = utf8_to_wide(*req.proxy);
            }
            UniqueHInternet session(WinHttpOpen(
                ua.c_str(),
                access_type,
                wproxy.empty() ? WINHTTP_NO_PROXY_NAME : wproxy.c_str(),
                WINHTTP_NO_PROXY_BYPASS,
                0));
            if (!session) {
                return Result<HttpResponse>::err("network error: WinHttpOpen failed");
            }
            if (cur_url->scheme == "https") {
                // WinHTTP defaults on Windows 10 can still include older TLS versions.
                DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
                if (!WinHttpSetOption(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS,
                                      &protocols, sizeof(protocols))) {
                    // Windows releases without TLS 1.3 support should still use TLS 1.2.
                    protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
                    if (!WinHttpSetOption(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS,
                                          &protocols, sizeof(protocols))) {
                        return Result<HttpResponse>::err(
                            "network error: unable to configure WinHTTP TLS protocols (" +
                            std::to_string(GetLastError()) + ")");
                    }
                }
            }
            WinHttpSetTimeouts(
                session.get(),
                static_cast<int>(req.connect_timeout.count()),
                static_cast<int>(req.connect_timeout.count()),
                static_cast<int>(req.read_timeout.count()),
                static_cast<int>(req.read_timeout.count()));

            const std::wstring whost = utf8_to_wide(cur_url->host);
            const auto port = cur_url->effective_port().value_or(80);
            UniqueHInternet connect(WinHttpConnect(
                session.get(), whost.c_str(), static_cast<INTERNET_PORT>(port), 0));
            if (!connect) {
                return Result<HttpResponse>::err("network error: WinHttpConnect failed");
            }

            std::string target = cur_url->path.empty() ? "/" : cur_url->path;
            if (cur_url->query) target += "?" + *cur_url->query;
            const std::wstring wmethod = utf8_to_wide(req.method);
            const std::wstring wtarget = utf8_to_wide(target);
            const DWORD flags = (cur_url->scheme == "https") ? WINHTTP_FLAG_SECURE : 0;

            UniqueHInternet request(WinHttpOpenRequest(
                connect.get(), wmethod.c_str(), wtarget.c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
            if (!request) {
                return Result<HttpResponse>::err("network error: WinHttpOpenRequest failed");
            }

            DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
            WinHttpSetOption(
                request.get(), WINHTTP_OPTION_REDIRECT_POLICY,
                &redir_policy, sizeof(redir_policy));

            const bool is_same_origin = same_origin(initial_url, *cur_url);
            std::string hdrs;
            if (req.range) hdrs += "Range: " + *req.range + "\r\n";
            if (req.if_range) hdrs += "If-Range: " + *req.if_range + "\r\n";
            if (req.content_type) hdrs += "Content-Type: " + *req.content_type + "\r\n";
            if (is_same_origin) {
                if (req.referer) hdrs += "Referer: " + *req.referer + "\r\n";
                if (req.cookie) hdrs += "Cookie: " + *req.cookie + "\r\n";
                if (req.authorization) hdrs += "Authorization: " + *req.authorization + "\r\n";
                for (const auto& [k, v] : req.headers) {
                    hdrs += k + ": " + v + "\r\n";
                }
            }
            if (!hdrs.empty()) {
                const std::wstring whdrs = utf8_to_wide(hdrs);
                WinHttpAddRequestHeaders(
                    request.get(), whdrs.c_str(), static_cast<DWORD>(whdrs.size()),
                    WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            }

            LPVOID body_ptr = req.body ? const_cast<char*>(req.body->data()) : WINHTTP_NO_REQUEST_DATA;
            const DWORD body_len = req.body ? static_cast<DWORD>(req.body->size()) : 0;
            if (!WinHttpSendRequest(
                    request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                    body_ptr, body_len, body_len, 0) ||
                !WinHttpReceiveResponse(request.get(), nullptr)) {
                return Result<HttpResponse>::err(
                    "network error: WinHttp request failed (" + std::to_string(GetLastError()) + ")");
            }

            DWORD status = 0;
            DWORD status_sz = sizeof(status);
            WinHttpQueryHeaders(
                request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX);

            DWORD raw_len = 0;
            WinHttpQueryHeaders(
                request.get(), WINHTTP_QUERY_RAW_HEADERS_CRLF,
                WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &raw_len,
                WINHTTP_NO_HEADER_INDEX);
            std::wstring raw_w(raw_len / sizeof(wchar_t), L'\0');
            if (raw_len > 0) {
                WinHttpQueryHeaders(
                    request.get(), WINHTTP_QUERY_RAW_HEADERS_CRLF,
                    WINHTTP_HEADER_NAME_BY_INDEX, raw_w.data(), &raw_len,
                    WINHTTP_NO_HEADER_INDEX);
            }

            HttpResponse resp;
            resp.status_code = static_cast<std::uint16_t>(status);
            resp.final_url = cur_url->to_string();

            const std::string raw_hdrs = wide_to_utf8(raw_w);
            std::istringstream iss(raw_hdrs);
            std::string line;
            std::getline(iss, line);  // status line
            while (std::getline(iss, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const auto colon = line.find(':');
                if (colon == std::string::npos) continue;
                std::string k = trim_ascii(std::string_view(line).substr(0, colon));
                std::string v = trim_ascii(std::string_view(line).substr(colon + 1));
                if (to_lower_ascii(k) == "content-length") {
                    std::uint64_t cl = 0;
                    const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), cl);
                    if (ec == std::errc() && ptr == v.data() + v.size()) {
                        resp.content_length = cl;
                    }
                }
                resp.headers.emplace_back(std::move(k), std::move(v));
            }

            if (req.follow_redirects && resp.is_redirection()) {
                if (const auto loc = resp.first_header("location")) {
                    const auto next = resolve_relative_url(*cur_url, *loc);
                    if (!next) return Result<HttpResponse>::err("invalid redirect location");
                    // Prevent HTTPS -> HTTP downgrade on same host
                    if (cur_url->scheme == "https" && next->scheme == "http" &&
                        cur_url->host == next->host) {
                        return Result<HttpResponse>::err("refused HTTPS to HTTP downgrade redirect");
                    }
                    cur_url = *next;
                    continue;
                }
            }

            resp.body = std::make_unique<WinHttpStream>(
                std::move(session), std::move(connect), std::move(request));
            return Result<HttpResponse>::ok(std::move(resp));
        }
        return Result<HttpResponse>::err("network error: too many redirects");
    }
};

#else  // Linux POSIX Sockets + OpenSSL

class UniqueFd {
public:
    explicit UniqueFd(int fd = -1) noexcept : fd_(fd) {}
    ~UniqueFd() noexcept { reset(); }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            reset();
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }
    [[nodiscard]] int get() const noexcept { return fd_; }
    void reset(int new_fd = -1) noexcept {
        if (fd_ >= 0) ::close(fd_);
        fd_ = new_fd;
    }

private:
    int fd_{-1};
};

struct SslDeleter {
    void operator()(SSL* s) const noexcept {
        if (s) {
            SSL_shutdown(s);
            SSL_free(s);
        }
    }
};
struct SslCtxDeleter {
    void operator()(SSL_CTX* c) const noexcept {
        if (c) SSL_CTX_free(c);
    }
};
using UniqueSsl = std::unique_ptr<SSL, SslDeleter>;
using UniqueSslCtx = std::unique_ptr<SSL_CTX, SslCtxDeleter>;

class PosixHttpStream final : public IHttpStream {
public:
    PosixHttpStream(
        UniqueFd fd,
        UniqueSslCtx ctx,
        UniqueSsl ssl,
        std::string leftover,
        std::optional<std::uint64_t> content_length,
        bool chunked,
        std::chrono::milliseconds read_timeout)
        : fd_(std::move(fd)),
          ctx_(std::move(ctx)),
          ssl_(std::move(ssl)),
          buf_(std::move(leftover)),
          content_length_(content_length),
          chunked_(chunked),
          read_timeout_(read_timeout) {}

    Result<std::size_t> read(std::span<std::uint8_t> out, std::stop_token stop) override {
        if (stop.stop_requested()) return Result<std::size_t>::err("cancelled");
        if (eof_ || out.empty()) return Result<std::size_t>::ok(0);
        if (chunked_) {
            return read_chunked(out, stop);
        }
        if (content_length_ && bytes_read_ >= *content_length_) {
            eof_ = true;
            return Result<std::size_t>::ok(0);
        }
        std::size_t max_take = out.size();
        if (content_length_) {
            const std::uint64_t rem = *content_length_ - bytes_read_;
            if (rem < max_take) max_take = static_cast<std::size_t>(rem);
        }
        if (buf_pos_ < buf_.size()) {
            const std::size_t avail = buf_.size() - buf_pos_;
            const std::size_t n = std::min(avail, max_take);
            std::memcpy(out.data(), buf_.data() + buf_pos_, n);
            buf_pos_ += n;
            bytes_read_ += n;
            return Result<std::size_t>::ok(n);
        }
        auto r = raw_read(out.subspan(0, max_take), stop);
        if (!r) return r;
        if (r.value() == 0) eof_ = true;
        bytes_read_ += r.value();
        return r;
    }

private:
    Result<std::size_t> raw_read(std::span<std::uint8_t> dst, std::stop_token stop) {
        if (stop.stop_requested()) return Result<std::size_t>::err("cancelled");
        if (ssl_) {
            if (SSL_pending(ssl_.get()) == 0) {
                if (!wait_readable(stop)) return Result<std::size_t>::err("network timeout");
            }
            const int n = SSL_read(ssl_.get(), dst.data(), static_cast<int>(dst.size()));
            if (n > 0) return Result<std::size_t>::ok(static_cast<std::size_t>(n));
            const int err = SSL_get_error(ssl_.get(), n);
            if (err == SSL_ERROR_ZERO_RETURN || n == 0) return Result<std::size_t>::ok(0);
            return Result<std::size_t>::err("network error: TLS read failed");
        }
        if (!wait_readable(stop)) return Result<std::size_t>::err("network timeout");
        const ssize_t n = ::recv(fd_.get(), dst.data(), dst.size(), 0);
        if (n < 0) return Result<std::size_t>::err("network error: recv failed");
        return Result<std::size_t>::ok(static_cast<std::size_t>(n));
    }

    bool wait_readable(std::stop_token stop) {
        auto remaining_ms = read_timeout_.count();
        while (remaining_ms > 0) {
            if (stop.stop_requested()) return false;
            const int slice = static_cast<int>(std::min<long long>(remaining_ms, 200));
            pollfd pfd{fd_.get(), POLLIN, 0};
            const int rc = ::poll(&pfd, 1, slice);
            if (rc > 0) return true;
            if (rc < 0 && errno != EINTR) return false;
            remaining_ms -= slice;
        }
        return false;
    }

    Result<void> fill_buf(std::stop_token stop) {
        if (buf_pos_ > 0) {
            buf_.erase(0, buf_pos_);
            buf_pos_ = 0;
        }
        std::array<std::uint8_t, 8192> tmp{};
        auto r = raw_read(tmp, stop);
        if (!r) return Result<void>::err(r.error());
        if (r.value() == 0) return Result<void>::err("unexpected EOF in chunked stream");
        buf_.append(reinterpret_cast<const char*>(tmp.data()), r.value());
        return Result<void>::ok();
    }

    Result<std::size_t> read_chunked(std::span<std::uint8_t> out, std::stop_token stop) {
        while (true) {
            if (chunk_rem_ > 0) {
                while (buf_pos_ >= buf_.size()) {
                    auto f = fill_buf(stop);
                    if (!f) return Result<std::size_t>::err(f.error());
                }
                const std::size_t avail = buf_.size() - buf_pos_;
                const std::size_t n = std::min({avail, out.size(), static_cast<std::size_t>(chunk_rem_)});
                std::memcpy(out.data(), buf_.data() + buf_pos_, n);
                buf_pos_ += n;
                chunk_rem_ -= n;
                if (chunk_rem_ == 0) {
                    need_chunk_crlf_ = true;
                }
                return Result<std::size_t>::ok(n);
            }
            if (need_chunk_crlf_) {
                while (buf_.size() - buf_pos_ < 2) {
                    auto f = fill_buf(stop);
                    if (!f) return Result<std::size_t>::err(f.error());
                }
                buf_pos_ += 2;
                need_chunk_crlf_ = false;
            }
            // Read chunk size line
            std::size_t crlf = std::string::npos;
            while ((crlf = buf_.find("\r\n", buf_pos_)) == std::string::npos) {
                auto f = fill_buf(stop);
                if (!f) return Result<std::size_t>::err(f.error());
            }
            std::string line = buf_.substr(buf_pos_, crlf - buf_pos_);
            buf_pos_ = crlf + 2;
            if (const auto semi = line.find(';'); semi != std::string::npos) {
                line.resize(semi);
            }
            line = trim_ascii(line);
            std::uint64_t sz = 0;
            const auto [ptr, ec] = std::from_chars(line.data(), line.data() + line.size(), sz, 16);
            if (ec != std::errc() || ptr != line.data() + line.size()) {
                return Result<std::size_t>::err("network error: invalid chunk size");
            }
            if (sz == 0) {
                eof_ = true;
                return Result<std::size_t>::ok(0);
            }
            chunk_rem_ = sz;
        }
    }

    UniqueFd fd_;
    UniqueSslCtx ctx_;
    UniqueSsl ssl_;
    std::string buf_;
    std::size_t buf_pos_{0};
    std::optional<std::uint64_t> content_length_;
    std::uint64_t bytes_read_{0};
    bool chunked_{false};
    std::uint64_t chunk_rem_{0};
    bool need_chunk_crlf_{false};
    bool eof_{false};
    std::chrono::milliseconds read_timeout_;
};

class PosixOpenSslHttpClient final : public IHttpClient {
public:
    Result<HttpResponse> send(const HttpRequest& req, std::stop_token stop) override {
        if (auto bad = header_injection_error(req)) return Result<HttpResponse>::err(std::move(*bad));
        auto cur_url = parse_url(req.url);
        if (!cur_url) return Result<HttpResponse>::err("invalid url: " + req.url);
        const ParsedUrl initial_url = *cur_url;

        for (std::uint32_t hop = 0; hop <= req.max_redirects; ++hop) {
            if (stop.stop_requested()) return Result<HttpResponse>::err("cancelled");
            const auto port = cur_url->effective_port();
            if (!port) return Result<HttpResponse>::err("invalid url port");

            addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* res = nullptr;
            const std::string port_str = std::to_string(*port);
            if (::getaddrinfo(cur_url->host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
                return Result<HttpResponse>::err("network error: DNS resolve failed for " + cur_url->host);
            }
            struct AddrInfoGuard {
                addrinfo* ptr;
                ~AddrInfoGuard() { if (ptr) ::freeaddrinfo(ptr); }
            } guard{res};

            UniqueFd sock;
            for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
                const int fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
                if (fd < 0) continue;
                timeval tv{};
                tv.tv_sec = static_cast<time_t>(req.connect_timeout.count() / 1000);
                tv.tv_usec = static_cast<suseconds_t>((req.connect_timeout.count() % 1000) * 1000);
                ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                if (::connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
                    sock.reset(fd);
                    break;
                }
                ::close(fd);
            }
            if (sock.get() < 0) {
                return Result<HttpResponse>::err("network error: connect failed to " + cur_url->host);
            }

            UniqueSslCtx ssl_ctx;
            UniqueSsl ssl;
            if (cur_url->scheme == "https") {
                ssl_ctx.reset(SSL_CTX_new(TLS_client_method()));
                if (!ssl_ctx) return Result<HttpResponse>::err("network error: SSL_CTX_new failed");
                if (SSL_CTX_set_default_verify_paths(ssl_ctx.get()) != 1) {
                    return Result<HttpResponse>::err("network error: cannot load TLS trust paths");
                }
                SSL_CTX_set_verify(ssl_ctx.get(), SSL_VERIFY_PEER, nullptr);
                ssl.reset(SSL_new(ssl_ctx.get()));
                if (!ssl) return Result<HttpResponse>::err("network error: SSL_new failed");
                const char* host = cur_url->host.c_str();
                in_addr ipv4{};
                in6_addr ipv6{};
                const bool ip_literal = ::inet_pton(AF_INET, host, &ipv4) == 1 ||
                                        ::inet_pton(AF_INET6, host, &ipv6) == 1;
                const bool verify_identity = ip_literal
                    ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl.get()), host) == 1
                    : SSL_set1_host(ssl.get(), host) == 1 &&
                          SSL_set_tlsext_host_name(ssl.get(), host) == 1;
                if (!verify_identity || SSL_set_fd(ssl.get(), sock.get()) != 1) {
                    return Result<HttpResponse>::err("network error: cannot configure TLS peer verification");
                }
                if (SSL_connect(ssl.get()) != 1) {
                    return Result<HttpResponse>::err("network error: TLS handshake failed");
                }
            }

            std::string target = cur_url->path.empty() ? "/" : cur_url->path;
            if (cur_url->query) target += "?" + *cur_url->query;
            std::string raw_req = req.method + " " + target + " HTTP/1.1\r\n";
            raw_req += "Host: " + cur_url->host;
            const bool def_port = (cur_url->scheme == "http" && *port == 80) ||
                                  (cur_url->scheme == "https" && *port == 443);
            if (!def_port) raw_req += ":" + port_str;
            raw_req += "\r\n";
            raw_req += "User-Agent: " + req.user_agent.value_or("Downloader-Cpp/0.11.1") + "\r\n";
            raw_req += "Accept: */*\r\n";
            raw_req += "Connection: close\r\n";
            if (req.range) raw_req += "Range: " + *req.range + "\r\n";
            if (req.if_range) raw_req += "If-Range: " + *req.if_range + "\r\n";

            const bool is_same_origin = same_origin(initial_url, *cur_url);
            if (is_same_origin) {
                if (req.referer) raw_req += "Referer: " + *req.referer + "\r\n";
                if (req.cookie) raw_req += "Cookie: " + *req.cookie + "\r\n";
                if (req.authorization) raw_req += "Authorization: " + *req.authorization + "\r\n";
                for (const auto& [k, v] : req.headers) {
                    raw_req += k + ": " + v + "\r\n";
                }
            }
            if (req.content_type) raw_req += "Content-Type: " + *req.content_type + "\r\n";
            if (req.body) raw_req += "Content-Length: " + std::to_string(req.body->size()) + "\r\n";
            raw_req += "\r\n";
            if (req.body) raw_req += *req.body;

            // Send full request
            std::size_t sent = 0;
            while (sent < raw_req.size()) {
                const ssize_t n = ssl
                    ? SSL_write(ssl.get(), raw_req.data() + sent, static_cast<int>(raw_req.size() - sent))
                    : ::send(sock.get(), raw_req.data() + sent, raw_req.size() - sent, MSG_NOSIGNAL);
                if (n <= 0) {
                    return Result<HttpResponse>::err("network error: failed to send HTTP request");
                }
                sent += static_cast<std::size_t>(n);
            }

            // Read response headers (capped at 64 KiB)
            std::string header_buf;
            std::size_t hdr_end = std::string::npos;
            std::array<char, 4096> tmp{};
            while ((hdr_end = header_buf.find("\r\n\r\n")) == std::string::npos) {
                if (header_buf.size() > 65536) {
                    return Result<HttpResponse>::err("http error: response headers too large");
                }
                const ssize_t n = ssl
                    ? SSL_read(ssl.get(), tmp.data(), static_cast<int>(tmp.size()))
                    : ::recv(sock.get(), tmp.data(), tmp.size(), 0);
                if (n <= 0) {
                    return Result<HttpResponse>::err("network error: connection closed before headers");
                }
                header_buf.append(tmp.data(), static_cast<std::size_t>(n));
            }

            const std::string hdr_block = header_buf.substr(0, hdr_end);
            std::string leftover = header_buf.substr(hdr_end + 4);

            std::istringstream iss(hdr_block);
            std::string status_line;
            if (!std::getline(iss, status_line)) {
                return Result<HttpResponse>::err("http error: empty status line");
            }
            if (!status_line.empty() && status_line.back() == '\r') status_line.pop_back();
            const auto sp1 = status_line.find(' ');
            if (sp1 == std::string::npos) {
                return Result<HttpResponse>::err("http error: malformed status line");
            }
            const auto sp2 = status_line.find(' ', sp1 + 1);
            const std::string code_str = status_line.substr(
                sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
            std::uint16_t status_code = 0;
            const auto [cptr, cec] =
                std::from_chars(code_str.data(), code_str.data() + code_str.size(), status_code);
            if (cec != std::errc() || cptr != code_str.data() + code_str.size()) {
                return Result<HttpResponse>::err("http error: invalid status code");
            }

            HttpResponse resp;
            resp.status_code = status_code;
            resp.reason_phrase = (sp2 == std::string::npos) ? "" : status_line.substr(sp2 + 1);
            resp.final_url = cur_url->to_string();

            bool chunked = false;
            std::string line;
            while (std::getline(iss, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const auto colon = line.find(':');
                if (colon == std::string::npos) continue;
                std::string k = trim_ascii(std::string_view(line).substr(0, colon));
                std::string v = trim_ascii(std::string_view(line).substr(colon + 1));
                const std::string kl = to_lower_ascii(k);
                if (kl == "content-length") {
                    std::uint64_t cl = 0;
                    const auto [p2, ec2] = std::from_chars(v.data(), v.data() + v.size(), cl);
                    if (ec2 == std::errc() && p2 == v.data() + v.size()) {
                        resp.content_length = cl;
                    }
                } else if (kl == "transfer-encoding" &&
                           to_lower_ascii(v).find("chunked") != std::string::npos) {
                    chunked = true;
                }
                resp.headers.emplace_back(std::move(k), std::move(v));
            }

            if (req.follow_redirects && resp.is_redirection()) {
                if (const auto loc = resp.first_header("location")) {
                    const auto next = resolve_relative_url(*cur_url, *loc);
                    if (!next) return Result<HttpResponse>::err("invalid redirect location");
                    if (cur_url->scheme == "https" && next->scheme == "http" &&
                        cur_url->host == next->host) {
                        return Result<HttpResponse>::err("refused HTTPS to HTTP downgrade redirect");
                    }
                    cur_url = *next;
                    continue;
                }
            }

            resp.body = std::make_unique<PosixHttpStream>(
                std::move(sock), std::move(ssl_ctx), std::move(ssl),
                std::move(leftover), resp.content_length, chunked, req.read_timeout);
            return Result<HttpResponse>::ok(std::move(resp));
        }
        return Result<HttpResponse>::err("network error: too many redirects");
    }
};

#endif

}  // namespace

std::unique_ptr<IHttpClient> make_native_http_client() {
#ifdef _WIN32
    return std::make_unique<WinHttpClient>();
#else
    return std::make_unique<PosixOpenSslHttpClient>();
#endif
}

}  // namespace dlcore
