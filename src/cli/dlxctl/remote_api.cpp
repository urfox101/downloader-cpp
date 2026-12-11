// dlxctl client of the remote control API.
#include "dlxctl.hpp"

#include "dlcore/http_client.hpp"

#include <utility>

namespace dlxctl {

using namespace std::chrono_literals;

CliResult<std::string> parse_endpoint(std::string_view text) {
    const auto url = dlcore::parse_url(dlcore::trim_ascii(text));
    const auto bad = [] {
        return CliResult<std::string>::err(
            {"invalid", "endpoint must be HTTP(S) without embedded credentials"});
    };
    if (!url || url->host.empty()) return bad();
    const std::string scheme = dlcore::to_lower_ascii(url->scheme);
    if ((scheme != "http" && scheme != "https") || !url->userinfo.empty()) return bad();
    const auto port = url->effective_port();
    if (!port) return bad();
    std::string base = scheme + "://";
    if (url->host.find(':') != std::string::npos && url->host.front() != '[') {
        base += "[" + url->host + "]";
    } else {
        base += url->host;
    }
    base += ":" + std::to_string(*port);
    return CliResult<std::string>::ok(std::move(base));
}

CliResult<Remote> remote_for(const Globals& g) {
    if (!g.token || g.token->empty()) {
        return CliResult<Remote>::err({"auth", "provide --token or DOWNLOADER_REMOTE_TOKEN"});
    }
    auto base = parse_endpoint(g.endpoint);
    if (!base) return CliResult<Remote>::err(base.error());
    return CliResult<Remote>::ok(Remote{std::move(base).value(), *g.token});
}

namespace {

std::string_view reason_phrase(int status) noexcept {
    switch (status) {
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        default: return "";
    }
}

// Server errors keep their text ("HTTP <status>: <body>"). The class comes from the
// body's "code" when the server sends one, otherwise from the status.
CliError http_error(int status, const std::string& body) {
    std::string code;
    if (const auto parsed = json::parse(body); parsed && parsed.value->is_object()) {
        if (const auto* c = parsed.value->get("code"); c != nullptr && c->as_string()) {
            code = std::string(*c->as_string());
        }
    }
    if (code.empty()) {
        switch (status) {
            case 401: case 403: code = "auth"; break;
            case 400: case 422: code = "invalid"; break;
            case 408: code = "network"; break;
            case 409: code = "conflict"; break;
            default: code = "error"; break;
        }
    }
    std::string message = "HTTP " + std::to_string(status);
    if (const auto phrase = reason_phrase(status); !phrase.empty()) {
        message += " " + std::string(phrase);
    }
    message += ": " + body;
    return CliError{std::move(code), std::move(message)};
}

constexpr std::size_t kMaxResponseBytes = 64U * 1024U * 1024U;

}  // namespace

CliResult<RawResponse> http_exchange(std::string_view method, const std::string& url,
                                     const std::optional<std::string>& bearer,
                                     std::optional<std::string> body,
                                     std::chrono::milliseconds timeout, bool follow_redirects) {
    dlcore::HttpRequest req;
    req.method = std::string(method);
    req.url = url;
    if (bearer) req.authorization = "Bearer " + *bearer;
    if (body) {
        req.content_type = "application/json";
        req.body = std::move(body);
    } else if (method == "POST" || method == "DELETE") {
        req.body = std::string();  // explicit Content-Length: 0
    }
    req.follow_redirects = follow_redirects;
    req.connect_timeout = timeout;
    req.read_timeout = timeout;
    const auto client = dlcore::make_native_http_client();
    auto resp = client->send(req, {});
    if (!resp) return CliResult<RawResponse>::err({"network", resp.error()});
    RawResponse out;
    out.status = resp.value().status_code;
    if (resp.value().body) {
        auto text = dlcore::read_body_limited(*resp.value().body, kMaxResponseBytes, {});
        if (!text) return CliResult<RawResponse>::err({"network", text.error()});
        out.body = std::move(text).value();
    }
    return CliResult<RawResponse>::ok(std::move(out));
}

CliResult<std::string> call(const Remote& r, std::string_view method, const std::string& path,
                            std::optional<std::string> body) {
    auto resp = http_exchange(method, r.base + path, r.token, std::move(body), 10s, false);
    if (!resp) return CliResult<std::string>::err(resp.error());
    if (resp.value().status < 200 || resp.value().status >= 300) {
        return CliResult<std::string>::err(http_error(resp.value().status, resp.value().body));
    }
    return CliResult<std::string>::ok(std::move(resp.value().body));
}

json::Value parse_body(const std::string& text) {
    if (auto parsed = json::parse(text)) return std::move(*parsed.value);
    return json::Value(text);
}

CliResult<Output> remote_simple(const Remote& r, std::string_view method, const std::string& path,
                                std::optional<std::string> body) {
    auto text = call(r, method, path, std::move(body));
    if (!text) return CliResult<Output>::err(text.error());
    // The body is both the data and the human text: parse it first, then move it rather than
    // copy it (an export or a long list can be megabytes).
    json::Value data = parse_body(text.value());
    return CliResult<Output>::ok(make_output(std::move(data), std::move(text).value()));
}

CliResult<Output> remote_simple(const Globals& g, std::string_view method, const std::string& path,
                                std::optional<std::string> body) {
    auto r = remote_for(g);
    if (!r) return CliResult<Output>::err(r.error());
    return remote_simple(r.value(), method, path, std::move(body));
}

}  // namespace dlxctl
