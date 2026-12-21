#include "dlcore/protocols/sites.hpp"
#include "dlcore/json.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <limits>
#include <vector>

namespace dlcore::protocols::sites {

namespace {

struct InnerTubeClient {
    const char* name;
    std::uint32_t id;
    const char* version;
    const char* user_agent;
    const char* device_make;
    const char* device_model;
    const char* os_name;
    const char* os_version;
    std::optional<std::uint32_t> android_sdk;
};

// Clients whose streams need neither a proof-of-origin (PO) token nor the player
// JavaScript, most preferred first (after yt-dlp, 2026.12). ANDROID and IOS were dropped:
// without a PO token googlevideo answers only about the first minute of their adaptive
// streams and then 403s every later range. VISIONOS sometimes meets a bot check that
// IOS_PRODUCER passes; IOS_PRODUCER only offers H.264 and AAC, which is all we pick.
inline constexpr std::array<InnerTubeClient, 3> kClients{{
    {
        "VISIONOS",
        101,
        "1.02",
        "Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15",
        "Apple",
        "RealityDevice17,1",
        "visionOS",
        "26.5.23O471",
        std::nullopt,
    },
    {
        "IOS_PRODUCER",
        92,
        "0.147.945",
        "com.google.ios.youtubeproducer/0.147.945 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)",
        "Apple",
        "iPhone16,2",
        "iPhone",
        "18.3.2.22D82",
        std::nullopt,
    },
    {
        "ANDROID_VR",
        28,
        "1.62.27",
        "com.google.android.apps.youtube.vr.oculus/1.62.27 (Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip",
        "Oculus",
        "Quest 3",
        "Android",
        "12L",
        32U,
    },
}};

inline constexpr std::size_t kMaxApiBody = 4 * 1024 * 1024;
inline constexpr std::uint32_t kMaxVideoHeight = 1080;
// Facebook and Threads serve their full page only to a browser.
inline constexpr const char* kBrowserUa =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

bool is_valid_yt_id(std::string_view id) noexcept {
    if (id.size() != 11) return false;
    for (unsigned char c : id) {
        if (!std::isalnum(c) && c != '-' && c != '_') return false;
    }
    return true;
}

std::vector<std::string_view> split_path(std::string_view path) {
    std::vector<std::string_view> segs;
    std::size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        if (i >= path.size()) break;
        const std::size_t j = path.find('/', i);
        segs.push_back(path.substr(i, j == std::string_view::npos ? std::string_view::npos : j - i));
        if (j == std::string_view::npos) break;
        i = j + 1;
    }
    return segs;
}

bool valid_github_component(std::string_view name) {
    return !name.empty() && name != "." && name != ".." &&
           std::ranges::all_of(name, [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
           });
}

bool is_github_site_route(std::string_view owner) {
    static constexpr std::string_view kSiteRoutes[] = {
        "about", "account", "apps", "codespaces", "collections", "contact", "copilot",
        "customer-stories",
        "enterprise", "events", "explore", "features", "git-guides", "issues", "join", "login",
        "marketplace", "new", "notifications", "organizations", "orgs", "pricing",
        "pulls", "repositories", "search", "security", "settings", "site", "sponsors", "topics",
        "users",
    };
    return std::ranges::find(kSiteRoutes, to_lower_ascii(owner)) != std::end(kSiteRoutes);
}

bool valid_github_ref(std::string_view ref) {
    if (ref.empty() || ref == "@" || ref.starts_with('/') || ref.ends_with('/') ||
        ref.ends_with('.') || ref.find("//") != std::string_view::npos ||
        ref.find("..") != std::string_view::npos || ref.find("@{") != std::string_view::npos ||
        ref.find_first_of("~^:?*[\\") != std::string_view::npos ||
        std::ranges::any_of(ref, [](unsigned char c) { return c <= 0x20 || c == 0x7f; })) {
        return false;
    }
    for (const auto part : split_path(ref)) {
        if (part.starts_with('.') || part.ends_with(".lock")) return false;
    }
    return true;
}

std::optional<std::string> decode_github_ref(std::string_view encoded) {
    for (std::size_t i = encoded.find('%'); i != std::string_view::npos;
         i = encoded.find('%', i + 3)) {
        constexpr std::string_view kHex = "0123456789abcdefABCDEF";
        if (i + 2 >= encoded.size() || kHex.find(encoded[i + 1]) == std::string_view::npos ||
            kHex.find(encoded[i + 2]) == std::string_view::npos) {
            return std::nullopt;
        }
    }
    auto ref = percent_decode(encoded);
    if (!valid_github_ref(ref)) return std::nullopt;
    return ref;
}

std::optional<json::Value> github_api_json(
    IHttpClient& http, std::string url, std::stop_token stop, std::string_view proxy) {
    if (stop.stop_requested()) return std::nullopt;

    HttpRequest req;
    req.url = std::move(url);
    req.user_agent = "Downloader-Cpp";
    if (!proxy.empty()) req.proxy = proxy;
    req.headers.emplace_back("Accept", "application/vnd.github+json");
    req.connect_timeout = std::chrono::seconds(5);
    req.read_timeout = std::chrono::seconds(8);
    auto response = http.send(req, stop);
    if (!response || !response.value().is_success() || !response.value().body) return std::nullopt;

    constexpr std::size_t kMaxMetadata = 1024 * 1024;
    auto body = read_body_limited(*response.value().body, kMaxMetadata, stop);
    if (!body) return std::nullopt;
    return json::parse(body.value()).value;
}

bool is_all_digits(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (!std::isdigit(c)) return false;
    }
    return true;
}

std::optional<std::uint64_t> parse_u64_field(const json::Value* v) {
    if (!v) return std::nullopt;
    if (const auto u = v->as_u64()) return u;
    if (const auto s = v->as_string()) {
        std::uint64_t out = 0;
        const auto [ptr, ec] = std::from_chars(s->data(), s->data() + s->size(), out);
        if (ec == std::errc() && ptr == s->data() + s->size()) return out;
    }
    return std::nullopt;
}

// googlevideo serves a stream that lacks a required PO token only for about its first
// minute and answers 403 after that, so the last byte shows whether the whole stream
// can be fetched. A stream of unknown length is assumed to be fine.
Result<void> probe_stream_end(
    IHttpClient& http, const MediaStream& stream, const std::string& user_agent,
    std::stop_token stop, std::string_view proxy) {
    if (!stream.length || *stream.length == 0) return Result<void>::ok();
    HttpRequest req;
    req.method = "GET";
    req.url = stream.url;
    req.user_agent = user_agent;
    const std::string last = std::to_string(*stream.length - 1);
    req.range = "bytes=" + last + "-" + last;
    req.connect_timeout = std::chrono::seconds(10);
    req.read_timeout = std::chrono::seconds(15);
    if (!proxy.empty()) req.proxy = proxy;
    auto resp = http.send(req, stop);
    if (!resp) return Result<void>::err(resp.error());
    if (!resp.value().is_success()) {
        return Result<void>::err("http " + std::to_string(resp.value().status_code));
    }
    return Result<void>::ok();
}

std::optional<MediaStream> parse_yt_format(const json::Value& fmt) {
    if (!fmt.is_object()) return std::nullopt;
    // Skip signatureCipher / cipher streams requiring JS decryption
    if (fmt.get("signatureCipher") || fmt.get("cipher")) return std::nullopt;
    const auto* u = fmt.get("url");
    if (!u || !u->as_string() || u->as_string()->empty()) return std::nullopt;

    MediaStream ms;
    ms.url = std::string(*u->as_string());
    ms.length = parse_u64_field(fmt.get("contentLength"));
    if (const auto* m = fmt.get("mimeType"); m && m->as_string()) {
        ms.mime = std::string(*m->as_string());
    }
    if (const auto itag = parse_u64_field(fmt.get("itag"))) {
        ms.itag = static_cast<std::uint32_t>(*itag);
    }
    if (const auto h = parse_u64_field(fmt.get("height"))) {
        ms.height = static_cast<std::uint32_t>(*h);
    }
    if (const auto br = parse_u64_field(fmt.get("bitrate"))) {
        ms.bitrate = *br;
    }
    return ms;
}

// V8-compatible base-36 float formatting for X syndication token
std::string radix36_double(double value) {
    static constexpr char kDigits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    constexpr double kRadix = 36.0;
    double integer = std::floor(value);
    double fraction = value - integer;
    double delta = std::max(
        0.5 * (std::nextafter(value, std::numeric_limits<double>::infinity()) - value),
        std::nextafter(0.0, std::numeric_limits<double>::infinity()));

    std::string frac;
    if (fraction >= delta) {
        for (int guard = 0; guard < 64; ++guard) {
            fraction *= kRadix;
            delta *= kRadix;
            const auto digit = static_cast<int>(fraction);
            frac.push_back(kDigits[std::clamp(digit, 0, 35)]);
            fraction -= static_cast<double>(digit);
            if ((fraction > 0.5 || (fraction == 0.5 && (digit % 2 == 1))) && fraction + delta > 1.0) {
                bool carry = true;
                for (auto it = frac.rbegin(); it != frac.rend() && carry; ++it) {
                    const char* p = std::find(std::begin(kDigits), std::end(kDigits) - 1, *it);
                    const int idx = static_cast<int>(p - kDigits) + 1;
                    if (idx < 36) {
                        *it = kDigits[idx];
                        carry = false;
                    } else {
                        *it = '0';
                    }
                }
                if (carry) integer += 1.0;
                break;
            }
            if (fraction < delta) break;
        }
    }

    std::string int_part;
    double tmp = integer;
    do {
        const auto rem = static_cast<int>(std::fmod(tmp, kRadix));
        int_part.push_back(kDigits[std::clamp(rem, 0, 35)]);
        tmp = std::floor(tmp / kRadix);
    } while (tmp > 0.0);
    std::reverse(int_part.begin(), int_part.end());

    if (frac.empty()) return int_part;
    return int_part + "." + frac;
}

}  // namespace

std::optional<GitHubRepoRef> github_repo_ref(std::string_view url) {
    const auto parsed = parse_url(url);
    if (!parsed || parsed->scheme != "https" || parsed->host != "github.com" ||
        parsed->effective_port() != 443) {
        return std::nullopt;
    }
    // The generic URL parser also accepts empty userinfo and bracketed authorities.
    const auto after_scheme = url.substr(std::string_view("https://").size());
    const auto authority = after_scheme.substr(0, after_scheme.find_first_of("/?#"));
    if (authority.find_first_of("@[]") != std::string_view::npos) return std::nullopt;

    std::string_view path = parsed->path;
    if (!path.starts_with('/') || path.find("//") != std::string_view::npos) return std::nullopt;
    path.remove_prefix(1);
    if (path.ends_with('/')) path.remove_suffix(1);
    const auto owner_end = path.find('/');
    if (owner_end == std::string_view::npos) return std::nullopt;
    const auto owner = path.substr(0, owner_end);
    path.remove_prefix(owner_end + 1);
    const auto repo_end = path.find('/');
    auto repo = path.substr(0, repo_end);
    if (repo.ends_with(".git")) repo.remove_suffix(4);
    if (!valid_github_component(owner) || !valid_github_component(repo) ||
        is_github_site_route(owner)) {
        return std::nullopt;
    }

    GitHubRepoRef result{std::string(owner), std::string(repo), {}, {}, {}};
    if (repo_end == std::string_view::npos) return result;
    const auto route = path.substr(repo_end + 1);

    if (route.starts_with("tree/")) {
        auto tree = route.substr(std::string_view("tree/").size());
        for (const std::string_view ns : {"refs/heads/", "refs/tags/"}) {
            if (tree.starts_with(ns)) {
                result.ref_namespace = ns;
                tree.remove_prefix(ns.size());
                break;
            }
        }
        const auto slash = tree.find('/');
        result.ref = decode_github_ref(tree.substr(0, slash));
        if (result.ref && result.ref->find('/') == std::string::npos && slash != std::string_view::npos) {
            result.tree_suffix = tree.substr(slash + 1);
        }
    } else if (route.starts_with("releases/tag/")) {
        result.ref = decode_github_ref(route.substr(std::string_view("releases/tag/").size()));
        result.ref_namespace = "refs/tags/";
    }
    if (!result.ref) return std::nullopt;
    return result;
}

Result<GitHubRepoResolved> resolve_github_repo(
    IHttpClient& http, std::string_view url, std::string_view api_base,
    std::stop_token stop, std::string_view proxy) {
    using Resolution = Result<GitHubRepoResolved>;
    if (stop.stop_requested()) return Resolution::err("cancelled");

    const auto repo = github_repo_ref(url);
    if (!repo) return Resolution::err("invalid GitHub repository URL");
    const std::string repo_path = repo->owner + "/" + repo->repo;
    auto ref = repo->ref;
    std::string_view qualifier = repo->ref_namespace;
    if (!ref || !repo->tree_suffix.empty()) {
        std::string api_url(api_base);
        if (!api_url.ends_with('/')) api_url += '/';
        api_url += "repos/" + repo_path;

        if (!ref) {
            const auto metadata = github_api_json(http, api_url, stop, proxy);
            const auto* branch = metadata ? metadata->get("default_branch") : nullptr;
            const auto name = branch ? branch->as_string() : std::nullopt;
            if (name && valid_github_ref(*name)) {
                ref = std::string(*name);
                qualifier = "refs/heads/";
            }
        } else {
            // Only literal slashes are ambiguous. Look up longer refs with the same prefix
            // and require a path boundary so e.g. "topic/x" cannot match "topic/xyz".
            const std::string path = *ref + "/" + percent_decode(repo->tree_suffix);
            const std::string prefix = percent_encode_filename(*ref + "/");
            for (const std::string_view ns : {"refs/heads/", "refs/tags/"}) {
                if (!repo->ref_namespace.empty() && ns != repo->ref_namespace) continue;
                const auto matches = github_api_json(
                    http, api_url + "/git/matching-refs/" + std::string(ns.substr(5)) + prefix,
                    stop, proxy);
                if (stop.stop_requested()) return Resolution::err("cancelled");
                const auto* refs = matches ? matches->as_array() : nullptr;
                if (!refs) {
                    return Resolution::err(
                        "GitHub ref lookup failed. Use a tree URL with just the branch or tag, "
                        "encoding any slashes in the ref as %2F.");
                }
                for (const auto& entry : *refs) {
                    const auto* field = entry.get("ref");
                    const auto full = field ? field->as_string() : std::nullopt;
                    if (!full || !full->starts_with(ns)) continue;
                    const auto candidate = full->substr(ns.size());
                    if (candidate.size() > ref->size() && path.starts_with(candidate) &&
                        (path.size() == candidate.size() || path[candidate.size()] == '/') &&
                        valid_github_ref(candidate)) {
                        ref = std::string(candidate);
                        qualifier = ns;
                    }
                }
            }
        }
    }

    if (stop.stop_requested()) return Resolution::err("cancelled");
    if (!ref) {
        return Resolution::ok(
            {"https://github.com/" + repo_path + "/archive/HEAD.zip", repo->repo + ".zip"});
    }

    std::string name = *ref;
    std::replace(name.begin(), name.end(), '/', '-');
    return Resolution::ok(
        {"https://codeload.github.com/" + repo_path + "/zip/" + std::string(qualifier) +
             percent_encode_filename(*ref),
         repo->repo + "-" + name + ".zip"});
}

std::optional<std::string> youtube_video_id(std::string_view url) {
    const auto parsed = parse_url(url);
    if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https")) {
        return std::nullopt;
    }
    std::string host = parsed->host;
    if (!host.empty() && host.back() == '.') host.pop_back();
    const auto segs = split_path(parsed->path);

    std::optional<std::string> candidate;
    if (host == "youtu.be") {
        if (segs.size() == 1) candidate = std::string(segs[0]);
    } else if (host == "youtube.com" || host == "www.youtube.com" ||
               host == "m.youtube.com" || host == "music.youtube.com") {
        if (segs.size() == 1 && segs[0] == "watch" && parsed->query) {
            std::string_view q = *parsed->query;
            while (!q.empty()) {
                const auto amp = q.find('&');
                const auto part = (amp == std::string_view::npos) ? q : q.substr(0, amp);
                if (part.starts_with("v=")) {
                    candidate = std::string(part.substr(2));
                    break;
                }
                if (amp == std::string_view::npos) break;
                q = q.substr(amp + 1);
            }
        } else if (segs.size() == 2 &&
                   (segs[0] == "shorts" || segs[0] == "embed" || segs[0] == "live")) {
            candidate = std::string(segs[1]);
        }
    }
    if (candidate && is_valid_yt_id(*candidate)) return candidate;
    return std::nullopt;
}

std::optional<std::string> x_status_id(std::string_view url) {
    const auto parsed = parse_url(url);
    if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https")) {
        return std::nullopt;
    }
    static constexpr std::array<std::string_view, 6> kHosts{
        "x.com", "twitter.com", "mobile.x.com", "mobile.twitter.com",
        "www.x.com", "www.twitter.com",
    };
    if (std::find(kHosts.begin(), kHosts.end(), parsed->host) == kHosts.end()) {
        return std::nullopt;
    }
    const auto segs = split_path(parsed->path);
    std::string_view id;
    std::size_t tail_start = 0;
    if (segs.size() >= 4 && segs[0] == "i" && segs[1] == "web" && segs[2] == "status") {
        id = segs[3];
        tail_start = 4;
    } else if (segs.size() >= 3 && segs[0] == "i" && segs[1] == "status") {
        id = segs[2];
        tail_start = 3;
    } else if (segs.size() >= 3 && !segs[0].empty() && segs[1] == "status") {
        id = segs[2];
        tail_start = 3;
    } else {
        return std::nullopt;
    }
    if (!is_all_digits(id)) return std::nullopt;
    const std::size_t tail_len = segs.size() - tail_start;
    if (tail_len == 0) return std::string(id);
    if (tail_len == 2 && (segs[tail_start] == "video" || segs[tail_start] == "photo") &&
        is_all_digits(segs[tail_start + 1])) {
        return std::string(id);
    }
    return std::nullopt;
}

std::string x_syndication_token(std::string_view status_id) {
    double n = 0.0;
    try {
        n = std::stod(std::string(status_id));
    } catch (...) {
        return {};
    }
    constexpr double kPi = 3.14159265358979323846;
    const std::string raw = radix36_double((n / 1e15) * kPi);
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c != '0' && c != '.') out.push_back(c);
    }
    return out;
}

Result<YouTubeResolved> resolve_youtube(
    IHttpClient& http,
    std::string_view url,
    bool audio_only,
    std::string_view api_base,
    std::stop_token stop,
    std::string_view proxy,
    bool probe_streams) {
    const auto vid = youtube_video_id(url);
    if (!vid) {
        return Result<YouTubeResolved>::err("YouTube: unsupported URL (single video links only)");
    }

    std::string base(api_base);
    if (!base.empty() && base.back() != '/') base.push_back('/');
    const std::string endpoint = base + "youtubei/v1/player?prettyPrint=false";

    std::string last_reason;
    for (const auto& client : kClients) {
        if (stop.stop_requested()) return Result<YouTubeResolved>::err("cancelled");

        json::Object cobj;
        cobj["clientName"] = client.name;
        cobj["clientVersion"] = client.version;
        cobj["deviceMake"] = client.device_make;
        cobj["deviceModel"] = client.device_model;
        cobj["osName"] = client.os_name;
        cobj["osVersion"] = client.os_version;
        cobj["userAgent"] = client.user_agent;
        cobj["hl"] = "en";
        cobj["gl"] = "US";
        if (client.android_sdk) cobj["androidSdkVersion"] = static_cast<std::uint64_t>(*client.android_sdk);

        json::Object ctx;
        ctx["client"] = std::move(cobj);

        json::Object body;
        body["videoId"] = *vid;
        body["context"] = std::move(ctx);
        body["contentCheckOk"] = true;
        body["racyCheckOk"] = true;

        HttpRequest req;
        req.method = "POST";
        req.url = endpoint;
        req.user_agent = client.user_agent;
        req.content_type = "application/json";
        req.headers.emplace_back("X-YouTube-Client-Name", std::to_string(client.id));
        req.headers.emplace_back("X-YouTube-Client-Version", client.version);
        req.body = json::dump_compact(json::Value(std::move(body)));
        if (!proxy.empty()) req.proxy = proxy;

        auto resp = http.send(req, stop);
        if (!resp) return Result<YouTubeResolved>::err(resp.error());
        if (!resp.value().is_success() || !resp.value().body) continue;

        auto text = read_body_limited(*resp.value().body, kMaxApiBody, stop);
        if (!text) continue;
        const auto parsed = json::parse(text.value());
        if (!parsed || !parsed.value->is_object()) continue;

        // Check playabilityStatus
        if (const auto* ps = parsed.value->get("playabilityStatus"); ps && ps->is_object()) {
            const auto* st = ps->get("status");
            if (st && st->as_string() && *st->as_string() != "OK") {
                if (const auto* r = ps->get("reason"); r && r->as_string()) {
                    last_reason = std::string(*r->as_string());
                }
                continue;
            }
        }

        YouTubeResolved out;
        out.client_name = client.name;
        out.user_agent = client.user_agent;
        if (const auto* vd = parsed.value->get("videoDetails"); vd && vd->is_object()) {
            if (const auto* t = vd->get("title"); t && t->as_string() && !t->as_string()->empty()) {
                out.title = sanitize_filename(*t->as_string());
            }
        }

        const auto* sd = parsed.value->get("streamingData");
        if (!sd || !sd->is_object()) continue;

        // Parse progressive formats (e.g., itag 18)
        std::optional<MediaStream> best_prog;
        if (const auto* fmts = sd->get("formats"); fmts && fmts->as_array()) {
            for (const auto& f : *fmts->as_array()) {
                auto ms = parse_yt_format(f);
                if (!ms) continue;
                if (to_lower_ascii(ms->mime).find("video/mp4") != std::string::npos) {
                    if (!best_prog || ms->height > best_prog->height ||
                        (ms->height == best_prog->height && ms->bitrate > best_prog->bitrate)) {
                        best_prog = std::move(ms);
                    }
                }
            }
        }
        out.progressive = best_prog;

        // Parse adaptive formats (H.264 up to 1080p + AAC audio)
        std::optional<MediaStream> best_vid;
        std::optional<MediaStream> best_aud;
        if (const auto* afmts = sd->get("adaptiveFormats"); afmts && afmts->as_array()) {
            for (const auto& f : *afmts->as_array()) {
                auto ms = parse_yt_format(f);
                if (!ms) continue;
                const std::string low = to_lower_ascii(ms->mime);
                if (low.find("video/mp4") != std::string::npos &&
                    low.find("avc1") != std::string::npos && ms->height <= kMaxVideoHeight) {
                    if (!best_vid || ms->height > best_vid->height ||
                        (ms->height == best_vid->height && ms->bitrate > best_vid->bitrate)) {
                        best_vid = std::move(ms);
                    }
                } else if (low.find("audio/mp4") != std::string::npos &&
                           low.find("mp4a") != std::string::npos) {
                    if (!best_aud || ms->bitrate > best_aud->bitrate) {
                        best_aud = std::move(ms);
                    }
                }
            }
        }

        // Candidates from best to worst; with probe_streams the first whose streams can
        // be fetched to the end wins, otherwise the next client is asked.
        std::vector<YouTubeChoiceKind> order;
        if (audio_only) {
            if (best_aud) order.push_back(YouTubeChoiceKind::Audio);
            if (best_prog) order.push_back(YouTubeChoiceKind::Progressive);
        } else {
            if (best_vid && best_aud) order.push_back(YouTubeChoiceKind::Split);
            if (best_prog) order.push_back(YouTubeChoiceKind::Progressive);
            if (const auto* hls = sd->get("hlsManifestUrl"); hls && hls->as_string()) {
                out.hls_url = std::string(*hls->as_string());
                order.push_back(YouTubeChoiceKind::Hls);
            }
        }
        for (const auto kind : order) {
            std::vector<const MediaStream*> streams;
            if (kind == YouTubeChoiceKind::Split) streams = {&*best_vid, &*best_aud};
            if (kind == YouTubeChoiceKind::Audio) streams = {&*best_aud};
            if (kind == YouTubeChoiceKind::Progressive) streams = {&*best_prog};
            std::string limited;
            if (probe_streams) {
                for (const auto* stream : streams) {
                    if (stop.stop_requested()) return Result<YouTubeResolved>::err("cancelled");
                    if (auto probed = probe_stream_end(http, *stream, out.user_agent, stop, proxy);
                        !probed) {
                        limited = probed.error();
                        break;
                    }
                }
            }
            if (!limited.empty()) {
                last_reason = std::string("streams from the ") + client.name +
                              " client cannot be fetched to the end (" + limited + ")";
                continue;
            }
            out.kind = kind;
            if (kind == YouTubeChoiceKind::Split) {
                out.video = best_vid;
                out.audio = best_aud;
            } else if (kind == YouTubeChoiceKind::Audio) {
                out.audio = best_aud;
            }
            return Result<YouTubeResolved>::ok(std::move(out));
        }
    }

    if (!last_reason.empty()) {
        return Result<YouTubeResolved>::err("YouTube: " + last_reason);
    }
    return Result<YouTubeResolved>::err(
        "YouTube: no fully downloadable stream (clients tried: VISIONOS, IOS_PRODUCER, ANDROID_VR)");
}

namespace {

// A video.twimg.com path names the frame size ("/vid/avc1/1280x720/x.mp4"); the label is
// its shorter side, so a vertical 720x1280 is "720p" too.
std::string x_variant_label(std::string_view url, std::uint64_t bitrate, bool is_hls) {
    if (is_hls) return "HLS";
    if (const auto parsed = parse_url(url)) {
        for (const auto seg : split_path(parsed->path)) {
            const auto x = seg.find('x');
            if (x == std::string_view::npos) continue;
            std::uint32_t w = 0;
            std::uint32_t h = 0;
            const auto [wp, wec] = std::from_chars(seg.data(), seg.data() + x, w);
            const auto [hp, hec] = std::from_chars(seg.data() + x + 1, seg.data() + seg.size(), h);
            if (wec == std::errc() && wp == seg.data() + x && hec == std::errc() &&
                hp == seg.data() + seg.size() && w > 0 && h > 0) {
                return std::to_string(std::min(w, h)) + "p";
            }
        }
    }
    if (bitrate > 0) return std::to_string(bitrate / 1000) + " kbps";
    return "MP4";
}

// A unified card is advertiser-built, and its other objects carry arbitrary destination
// URLs: only media on X's own video CDN is taken from it.
bool x_card_media_trusted(std::string_view url) {
    const auto parsed = parse_url(url);
    return parsed && parsed->scheme == "https" && parsed->userinfo.empty() && !parsed->port &&
           (parsed->host == "twimg.com" || parsed->host.ends_with(".twimg.com"));
}

// The variants of one media item.
struct XItem {
    std::vector<XVariant> mp4;
    std::vector<XVariant> hls;
};

XItem x_item(const json::Array& vars, bool from_card) {
    XItem item;
    for (const auto& v : vars) {
        if (!v.is_object()) continue;
        const auto* src = v.get("src") ? v.get("src") : v.get("url");
        const auto* ct = v.get("type") ? v.get("type") : v.get("content_type");
        if (!src || !src->as_string() || src->as_string()->empty() || !ct || !ct->as_string()) {
            continue;
        }
        const std::string link(*src->as_string());
        if (from_card && !x_card_media_trusted(link)) continue;
        const std::string low_ct = to_lower_ascii(*ct->as_string());
        const std::uint64_t br = parse_u64_field(v.get("bitrate")).value_or(0);
        if (low_ct.find("video/mp4") != std::string::npos) {
            item.mp4.push_back(XVariant{link, x_variant_label(link, br, false), br, false});
        } else if (low_ct.find("mpegurl") != std::string::npos) {
            item.hls.push_back(XVariant{link, x_variant_label(link, 0, true), 0, true});
        }
    }
    return item;
}

void x_add_item(const json::Value* vars, bool from_card, std::vector<XItem>& items) {
    if (vars && vars->as_array()) items.push_back(x_item(*vars->as_array(), from_card));
}

// The media of an ad's unified card: binding_values.unified_card.string_value holds a JSON
// document whose media_entities map media keys to media objects with video_info. Its
// "components" (component_objects of type "media", data.id = media key) give the order
// shown; entities no component names follow in key order.
void x_card_items(const json::Value& tweet, std::vector<XItem>& items) {
    const auto* card = tweet.get("card");
    const auto* bindings = card ? card->get("binding_values") : nullptr;
    const auto* unified = bindings ? bindings->get("unified_card") : nullptr;
    const auto* text = unified ? unified->get("string_value") : nullptr;
    if (!text || !text->as_string()) return;
    const auto doc = json::parse(*text->as_string());
    if (!doc || !doc.value->is_object()) return;
    const auto* entities = doc.value->get("media_entities");
    if (!entities || !entities->as_object()) return;

    std::vector<const json::Value*> order;
    auto add = [&](const json::Value* media) {
        if (media && media->is_object() && std::find(order.begin(), order.end(), media) == order.end()) {
            order.push_back(media);
        }
    };
    const auto* components = doc.value->get("components");
    const auto* objects = doc.value->get("component_objects");
    if (components && components->as_array() && objects && objects->is_object()) {
        for (const auto& name : *components->as_array()) {
            if (!name.as_string()) continue;
            const auto* obj = objects->get(*name.as_string());
            const auto* type = obj ? obj->get("type") : nullptr;
            if (!type || type->as_string() != "media") continue;
            const auto* data = obj->get("data");
            const auto* id = data ? data->get("id") : nullptr;
            if (id && id->as_string()) add(entities->get(*id->as_string()));
        }
    }
    for (const auto& [key, media] : *entities->as_object()) add(&media);

    for (const auto* media : order) {
        if (const auto* vi = media->get("video_info"); vi && vi->is_object()) {
            x_add_item(vi->get("variants"), true, items);
        }
    }
}

// The variants of a tweet's first video, best first; empty when it has none. An item with
// an MP4 is preferred to one that offers only a playlist.
std::vector<XVariant> x_tweet_variants(const json::Value& tweet) {
    std::vector<XItem> items;
    if (const auto* vid = tweet.get("video"); vid && vid->is_object()) {
        x_add_item(vid->get("variants"), false, items);
    }
    if (const auto* mds = tweet.get("mediaDetails"); mds && mds->as_array()) {
        for (const auto& md : *mds->as_array()) {
            if (const auto* vi = md.get("video_info"); vi && vi->is_object()) {
                x_add_item(vi->get("variants"), false, items);
            }
        }
    }
    x_card_items(tweet, items);

    auto chosen = std::find_if(items.begin(), items.end(), [](const XItem& i) { return !i.mp4.empty(); });
    if (chosen == items.end()) {
        chosen = std::find_if(items.begin(), items.end(), [](const XItem& i) { return !i.hls.empty(); });
    }
    if (chosen == items.end()) return {};

    std::stable_sort(chosen->mp4.begin(), chosen->mp4.end(), [](const XVariant& a, const XVariant& b) {
        return a.bitrate > b.bitrate;  // 0 (no bitrate) sorts last
    });
    std::vector<XVariant> out;
    for (auto* list : {&chosen->mp4, &chosen->hls}) {
        for (auto& v : *list) {
            const bool seen = std::any_of(out.begin(), out.end(), [&](const XVariant& o) { return o.url == v.url; });
            if (!seen) out.push_back(std::move(v));
        }
    }
    return out;
}

// The web client's public bearer token and TweetResultByRestId query. X changes the query id
// and the feature list now and then; yt-dlp's twitter.py tracks the current ones.
constexpr std::string_view kXBearer =
    "Bearer AAAAAAAAAAAAAAAAAAAAANRILgAAAAAAnNwIzUejRCOuH5E6I8xnZz4puTs"
    "%3D1Zv7ttfk8LF81IUq16cHjhLTvJu4FA33AGWWjCpTnA";
constexpr std::string_view kXTweetQuery = "graphql/2ICDjqPd81tulZcYrtpTuQ/TweetResultByRestId";
constexpr std::string_view kXFeatures =
    R"({"creator_subscriptions_tweet_preview_api_enabled":true,)"
    R"("tweetypie_unmention_optimization_enabled":true,)"
    R"("responsive_web_edit_tweet_api_enabled":true,)"
    R"("graphql_is_translatable_rweb_tweet_is_translatable_enabled":true,)"
    R"("view_counts_everywhere_api_enabled":true,)"
    R"("longform_notetweets_consumption_enabled":true,)"
    R"("responsive_web_twitter_article_tweet_consumption_enabled":false,)"
    R"("tweet_awards_web_tipping_enabled":false,)"
    R"("freedom_of_speech_not_reach_fetch_enabled":true,)"
    R"("standardized_nudges_misinfo":true,)"
    R"("tweet_with_visibility_results_prefer_gql_limited_actions_policy_enabled":true,)"
    R"("longform_notetweets_rich_text_read_enabled":true,)"
    R"("longform_notetweets_inline_media_enabled":true,)"
    R"("responsive_web_graphql_exclude_directive_enabled":true,)"
    R"("verified_phone_label_enabled":false,)"
    R"("responsive_web_media_download_video_enabled":false,)"
    R"("responsive_web_graphql_skip_user_profile_image_extensions_enabled":false,)"
    R"("responsive_web_graphql_timeline_navigation_enabled":true,)"
    R"("responsive_web_enhance_cards_enabled":false})";

std::string with_trailing_slash(std::string_view base) {
    std::string out(base);
    if (!out.empty() && out.back() != '/') out.push_back('/');
    return out;
}

// Sends `req` and parses the answer as a JSON object; the error is a short reason.
Result<json::Value> x_fetch_json(
    IHttpClient& http, HttpRequest req, std::stop_token stop, std::string_view proxy) {
    req.user_agent = "Mozilla/5.0 (compatible; Downloader-Cpp/0.14.0)";
    if (!proxy.empty()) req.proxy = proxy;
    auto resp = http.send(req, stop);
    if (!resp) return Result<json::Value>::err(resp.error());
    if (!resp.value().is_success() || !resp.value().body) {
        return Result<json::Value>::err("HTTP " + std::to_string(resp.value().status_code));
    }
    auto body = read_body_limited(*resp.value().body, kMaxApiBody, stop);
    if (!body) return Result<json::Value>::err("failed to read the response");
    auto parsed = json::parse(body.value());
    if (!parsed || !parsed.value->is_object()) return Result<json::Value>::err("invalid JSON");
    return Result<json::Value>::ok(std::move(*parsed.value));
}

// The value at a path of object keys, or null.
const json::Value* json_at(const json::Value* v, std::initializer_list<std::string_view> path) {
    for (const auto key : path) {
        if (!v) return nullptr;
        v = v->get(key);
    }
    return v;
}

// Skips the wrapper around a tweet with limited actions.
const json::Value* x_unwrap(const json::Value* result) {
    const auto* inner = result ? result->get("tweet") : nullptr;
    return inner && inner->is_object() ? inner : result;
}

// A GraphQL tweet in the syndication shape that x_tweet_variants reads: "text",
// "mediaDetails", "card" with binding_values as an object, and "quoted_tweet".
json::Value x_from_graphql(const json::Value& result, bool with_quoted) {
    const json::Value* tweet = x_unwrap(&result);
    if (const auto* original = json_at(tweet, {"legacy", "retweeted_status_result", "result"})) {
        tweet = x_unwrap(original);
    }
    json::Object out;
    if (const auto* text = json_at(tweet, {"legacy", "full_text"})) out["text"] = *text;
    if (const auto* media = json_at(tweet, {"legacy", "extended_entities", "media"})) {
        out["mediaDetails"] = *media;
    }
    if (const auto* list = json_at(tweet, {"card", "legacy", "binding_values"}); list && list->as_array()) {
        json::Object bindings;
        for (const auto& entry : *list->as_array()) {
            const auto* key = entry.get("key");
            const auto* value = entry.get("value");
            if (key && key->as_string() && value) bindings[std::string(*key->as_string())] = *value;
        }
        json::Object card;
        card["binding_values"] = std::move(bindings);
        out["card"] = std::move(card);
    }
    if (with_quoted) {
        if (const auto* quoted = json_at(tweet, {"quoted_status_result", "result"})) {
            out["quoted_tweet"] = x_from_graphql(*quoted, false);
        }
    }
    return json::Value(std::move(out));
}

Result<json::Value> x_graphql_tweet(
    IHttpClient& http, const std::string& id, std::string_view api_base, std::stop_token stop, std::string_view proxy) {
    const std::string base = with_trailing_slash(api_base);
    HttpRequest activate;
    activate.method = "POST";
    activate.url = base + "1.1/guest/activate.json";
    activate.authorization = kXBearer;
    activate.body = "";
    const auto guest = x_fetch_json(http, std::move(activate), stop, proxy);
    if (!guest) return Result<json::Value>::err("guest token: " + guest.error());
    const auto* token = guest.value().get("guest_token");
    // The token goes into a header, so nothing but digits is accepted.
    if (!token || !token->as_string() || token->as_string()->empty() || !is_all_digits(*token->as_string())) {
        return Result<json::Value>::err("guest token: unexpected response");
    }

    HttpRequest query;
    query.url = base + std::string(kXTweetQuery) + "?variables=" +
                percent_encode_filename(
                    R"({"tweetId":")" + id +
                    R"(","withCommunity":false,"includePromotedContent":false,"withVoice":false})") +
                "&features=" + percent_encode_filename(kXFeatures);
    query.authorization = kXBearer;
    query.headers.emplace_back("X-Guest-Token", std::string(*token->as_string()));
    const auto answer = x_fetch_json(http, std::move(query), stop, proxy);
    if (!answer) return Result<json::Value>::err(answer.error());

    const auto* found = json_at(&answer.value(), {"data", "tweetResult"});
    if (!found || !found->is_object()) return Result<json::Value>::err("unexpected response");
    const auto* result = found->get("result");
    if (!result) return Result<json::Value>::err("post not found");
    if (const auto* tweet = x_unwrap(result); tweet->get("legacy")) {
        return Result<json::Value>::ok(x_from_graphql(*result, true));
    }
    const auto* reason = result->get("reason");
    const std::string_view why = reason ? reason->as_string().value_or("") : "";
    if (why.starts_with("Nsfw")) return Result<json::Value>::err("age-restricted post, X requires a login");
    if (why == "Protected") return Result<json::Value>::err("protected account, X requires a login");
    return Result<json::Value>::err("post withheld or deleted");
}

}  // namespace

Result<XResolved> resolve_x(
    IHttpClient& http,
    std::string_view url,
    const XEndpoints& endpoints,
    std::stop_token stop,
    std::string_view proxy) {
    const auto sid = x_status_id(url);
    if (!sid) {
        return Result<XResolved>::err("x: unsupported URL (status links only)");
    }

    auto tweet = x_graphql_tweet(http, *sid, endpoints.api, stop, proxy);
    if (!tweet) {
        if (stop.stop_requested()) return Result<XResolved>::err("cancelled");
        HttpRequest req;
        req.url = with_trailing_slash(endpoints.syndication) + "tweet-result?id=" + *sid +
                  "&token=" + x_syndication_token(*sid);
        auto syndicated = x_fetch_json(http, std::move(req), stop, proxy);
        if (!syndicated) {
            // Only the GraphQL reason: the syndication API answers 403 whatever is wrong, and
            // error_code() would take that for a missing login.
            return Result<XResolved>::err("x: tweet is unavailable (" + tweet.error() + ")");
        }
        tweet = std::move(syndicated);
    }
    const json::Value& post = tweet.value();

    std::optional<std::string> title;
    if (const auto* txt = post.get("text"); txt && txt->as_string()) {
        std::string first_line(*txt->as_string());
        if (const auto nl = first_line.find('\n'); nl != std::string::npos) first_line.resize(nl);
        first_line = trim_ascii(first_line);
        if (first_line.size() > 80) first_line.resize(80);
        if (!first_line.empty()) title = sanitize_filename(first_line);
    }

    auto variants = x_tweet_variants(post);
    if (variants.empty()) {
        if (const auto* quoted = post.get("quoted_tweet"); quoted && quoted->is_object()) {
            variants = x_tweet_variants(*quoted);
        }
    }
    if (variants.empty()) return Result<XResolved>::err("x: tweet has no video");

    XResolved out;
    out.url = variants.front().url;
    out.title = std::move(title);
    out.bitrate = variants.front().bitrate;
    out.is_hls = variants.front().is_hls;
    out.variants = std::move(variants);
    return Result<XResolved>::ok(std::move(out));
}


namespace {

std::string unescape_fb_json_url(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            const char next = raw[i + 1];
            if (next == '/') {
                out.push_back('/');
                ++i;
                continue;
            }
            if (next == '\\') {
                out.push_back('\\');
                ++i;
                continue;
            }
            if (next == 'u' && i + 5 < raw.size()) {
                std::uint32_t cp = 0;
                const auto sv = raw.substr(i + 2, 4);
                const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), cp, 16);
                if (ec == std::errc() && ptr == sv.data() + sv.size() && cp >= 0x20 && cp <= 0x7E) {
                    out.push_back(static_cast<char>(cp));
                    i += 5;
                    continue;
                }
            }
        }
        out.push_back(raw[i]);
    }
    // Decode HTML &amp; if present
    for (std::size_t p = 0; (p = out.find("&amp;", p)) != std::string::npos;) {
        out.replace(p, 5, "&");
    }
    return out;
}

std::optional<std::string> extract_json_string_field(std::string_view html, std::string_view key) {
    const std::string pat = "\"" + std::string(key) + "\"";
    std::size_t pos = 0;
    while ((pos = html.find(pat, pos)) != std::string_view::npos) {
        pos += pat.size();
        while (pos < html.size() && std::isspace(static_cast<unsigned char>(html[pos]))) ++pos;
        if (pos >= html.size() || html[pos] != ':') continue;
        ++pos;
        while (pos < html.size() && std::isspace(static_cast<unsigned char>(html[pos]))) ++pos;
        if (pos >= html.size() || html[pos] != '"') continue;
        ++pos;
        const std::size_t start = pos;
        while (pos < html.size()) {
            if (html[pos] == '\\' && pos + 1 < html.size()) {
                pos += 2;
                continue;
            }
            if (html[pos] == '"') break;
            ++pos;
        }
        if (pos < html.size() && pos > start) {
            std::string val = unescape_fb_json_url(html.substr(start, pos - start));
            if (val.starts_with("http://") || val.starts_with("https://")) {
                return val;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::string> extract_meta_content(std::string_view html, std::string_view prop) {
    const std::string pat = "property=\"" + std::string(prop) + "\"";
    const auto p = html.find(pat);
    if (p == std::string_view::npos) return std::nullopt;
    const auto tag_end = html.find('>', p);
    if (tag_end == std::string_view::npos) return std::nullopt;
    const auto tag = html.substr(p, tag_end - p);
    const auto cpos = tag.find("content=\"");
    if (cpos == std::string_view::npos) return std::nullopt;
    const auto cend = tag.find('"', cpos + 9);
    if (cend == std::string_view::npos) return std::nullopt;
    return unescape_fb_json_url(tag.substr(cpos + 9, cend - (cpos + 9)));
}

}  // namespace

std::optional<std::string> facebook_reel_id(std::string_view url) {
    const auto parsed = parse_url(url);
    if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https")) {
        return std::nullopt;
    }
    static constexpr std::array<std::string_view, 6> kFbHosts{
        "facebook.com", "www.facebook.com", "m.facebook.com",
        "mbasic.facebook.com", "web.facebook.com", "fb.watch",
    };
    if (std::find(kFbHosts.begin(), kFbHosts.end(), parsed->host) == kFbHosts.end()) {
        return std::nullopt;
    }
    const auto segs = split_path(parsed->path);
    if (parsed->host == "fb.watch") {
        if (!segs.empty() && !segs[0].empty()) return std::string(segs[0]);
        return std::nullopt;
    }
    // /reel/<ID> or /reels/<ID>
    if (segs.size() >= 2 && (segs[0] == "reel" || segs[0] == "reels") && is_all_digits(segs[1])) {
        return std::string(segs[1]);
    }
    // /share/r/<CODE> or /share/v/<CODE>
    if (segs.size() >= 3 && segs[0] == "share" && (segs[1] == "r" || segs[1] == "v") &&
        !segs[2].empty()) {
        return std::string(segs[2]);
    }
    // /watch/?v=<ID>
    if (segs.size() == 1 && segs[0] == "watch" && parsed->query) {
        std::string_view q = *parsed->query;
        while (!q.empty()) {
            const auto amp = q.find('&');
            const auto part = (amp == std::string_view::npos) ? q : q.substr(0, amp);
            if (part.starts_with("v=") && is_all_digits(part.substr(2))) {
                return std::string(part.substr(2));
            }
            if (amp == std::string_view::npos) break;
            q = q.substr(amp + 1);
        }
    }
    // /<user>/videos/<ID> or /<user>/videos/<slug>/<ID>
    if (segs.size() >= 3 && segs[1] == "videos") {
        const auto last = segs.back();
        if (is_all_digits(last)) return std::string(last);
    }
    return std::nullopt;
}

Result<FacebookResolved> resolve_facebook_reel(
    IHttpClient& http,
    std::string_view url,
    std::optional<std::string> cookie,
    std::string_view fetch_url_override,
    std::stop_token stop,
    std::string_view proxy) {
    const auto rid = facebook_reel_id(url);
    if (!rid) {
        return Result<FacebookResolved>::err("facebook: unsupported URL (Reel or video links only)");
    }

    HttpRequest req;
    req.method = "GET";
    req.url = fetch_url_override.empty() ? std::string(url) : std::string(fetch_url_override);
    req.user_agent = kBrowserUa;
    req.cookie = std::move(cookie);
    req.headers.emplace_back("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
    req.headers.emplace_back("Accept-Language", "en-US,en;q=0.9");
    req.headers.emplace_back("Sec-Fetch-Mode", "navigate");
    if (!proxy.empty()) req.proxy = proxy;

    auto resp = http.send(req, stop);
    if (!resp) return Result<FacebookResolved>::err(resp.error());
    if (!resp.value().is_success() || !resp.value().body) {
        return Result<FacebookResolved>::err(
            "facebook: HTTP " + std::to_string(resp.value().status_code));
    }

    auto html_res = read_body_limited(*resp.value().body, 8 * 1024 * 1024, stop);
    if (!html_res) return Result<FacebookResolved>::err("facebook: failed reading reel page");
    const std::string& html = html_res.value();

    // Priority HD keys, then SD keys, then og:video meta tags
    std::optional<std::string> hd;
    for (const std::string_view key : {"browser_native_hd_url", "playable_url_quality_hd", "hd_src_no_ratelimit", "hd_src"}) {
        if ((hd = extract_json_string_field(html, key))) break;
    }
    std::optional<std::string> sd;
    for (const std::string_view key : {"browser_native_sd_url", "playable_url", "sd_src_no_ratelimit", "sd_src"}) {
        if ((sd = extract_json_string_field(html, key))) break;
    }
    if (!hd && !sd) {
        if (auto og = extract_meta_content(html, "og:video:secure_url")) sd = std::move(og);
        else if (auto og2 = extract_meta_content(html, "og:video")) sd = std::move(og2);
    }

    if (!hd && !sd) {
        if (html.find("login_form") != std::string::npos ||
            html.find("/login/") != std::string::npos) {
            return Result<FacebookResolved>::err(
                "facebook: login required or reel is private (pass browser cookies to download)");
        }
        return Result<FacebookResolved>::err("facebook: no playable video stream found in reel page");
    }

    FacebookResolved out;
    out.user_agent = kBrowserUa;
    if (hd) {
        out.url = *hd;
        out.sd_url = sd;
        out.is_hd = true;
    } else {
        out.url = *sd;
        out.is_hd = false;
    }

    if (auto title = extract_meta_content(html, "og:title"); title && !title->empty()) {
        std::string t = *title;
        if (const auto bar = t.rfind(" | Facebook"); bar != std::string::npos) {
            t.resize(bar);
        }
        t = trim_ascii(t);
        if (t.size() > 80) t.resize(80);
        if (!t.empty()) out.title = sanitize_filename(t);
    }
    if (!out.title) {
        out.title = "facebook_reel_" + *rid;
    }
    return Result<FacebookResolved>::ok(std::move(out));
}

namespace {

struct ThreadsLink {
    std::string_view code;
    bool is_share{false};  // a share code: only its redirect tells the post's code
};

std::optional<ThreadsLink> parse_threads_path(std::string_view path) {
    const auto segs = split_path(path);
    ThreadsLink link;
    if (segs.size() >= 3 && segs[0].size() > 1 && segs[0].front() == '@' && segs[1] == "post") {
        link.code = segs[2];  // a tail such as /media is the same post
    } else if (segs.size() == 2 && segs[0] == "t") {
        link.code = segs[1];
    } else if (segs.size() == 2 && segs[0] == "share") {
        link.code = segs[1];
        link.is_share = true;
    } else {
        return std::nullopt;
    }
    const bool valid = std::ranges::all_of(link.code, [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '_';
    });
    if (!valid) return std::nullopt;
    return link;
}

bool is_threads_host(std::string_view host) {
    return host == "threads.com" || host == "www.threads.com" || host == "threads.net" ||
           host == "www.threads.net";
}

// The post with this code anywhere in `v`, or null. Its media keys tell a post from other
// objects that only name the code.
const json::Value* threads_find_post(const json::Value& v, std::string_view code) {
    if (const auto* obj = v.as_object()) {
        const auto* c = v.get("code");
        if (c && c->as_string() == code && (v.get("video_versions") || v.get("carousel_media"))) {
            return &v;
        }
        for (const auto& [key, child] : *obj) {
            if (const auto* found = threads_find_post(child, code)) return found;
        }
    } else if (const auto* arr = v.as_array()) {
        for (const auto& child : *arr) {
            if (const auto* found = threads_find_post(child, code)) return found;
        }
    }
    return nullptr;
}

// Adds the media's video, if it has one, to `out`; the first one added sets the URL.
void threads_add_video(const json::Value& media, ThreadsResolved& out) {
    const auto* versions = media.get("video_versions");
    const auto* list = versions ? versions->as_array() : nullptr;
    if (!list) return;
    std::string best_url;
    std::uint64_t best_width = 0;
    std::uint64_t best_height = 0;
    for (const auto& version : *list) {
        const auto* u = version.get("url");
        const auto url = u ? u->as_string() : std::nullopt;
        if (!url) continue;
        const auto parsed = parse_url(*url);
        if (!parsed || parsed->scheme != "https" || parsed->host.empty()) continue;
        const std::uint64_t width = parse_u64_field(version.get("width")).value_or(0);
        // The versions of one video share its aspect ratio, so the width ranks them.
        if (!best_url.empty() && width <= best_width) continue;
        best_url = std::string(*url);
        best_width = width;
        best_height = parse_u64_field(version.get("height")).value_or(0);
    }
    if (best_url.empty()) return;
    if (out.video_count++ > 0) return;
    out.url = std::move(best_url);
    out.height = best_height <= UINT32_MAX ? static_cast<std::uint32_t>(best_height) : 0;
}

void threads_add_post_videos(const json::Value& post, ThreadsResolved& out) {
    threads_add_video(post, out);
    const auto* carousel = post.get("carousel_media");
    if (const auto* items = carousel ? carousel->as_array() : nullptr) {
        for (const auto& item : *items) threads_add_video(item, out);
    }
}

}  // namespace

std::optional<std::string> threads_link_code(std::string_view url) {
    const auto parsed = parse_url(url);
    if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https") ||
        !is_threads_host(parsed->host)) {
        return std::nullopt;
    }
    const auto link = parse_threads_path(parsed->path);
    if (!link) return std::nullopt;
    return std::string(link->code);
}

Result<ThreadsResolved> resolve_threads(
    IHttpClient& http,
    std::string_view url,
    std::optional<std::string> cookie,
    std::stop_token stop,
    std::string_view proxy) {
    if (!threads_link_code(url)) {
        return Result<ThreadsResolved>::err("threads: unsupported URL (post or share links only)");
    }

    // Ask www.threads.com directly: threads.net and the bare domain redirect there, and a
    // redirect to another origin drops the headers below. A tail such as /media is left out,
    // as that page's post data has no caption.
    const auto asked = parse_url(url);
    const auto segs = split_path(asked->path);
    HttpRequest req;
    req.url = "https://www.threads.com";
    for (std::size_t i = 0; i < std::min<std::size_t>(segs.size(), 3); ++i) {
        req.url += "/" + std::string(segs[i]);
    }
    req.user_agent = kBrowserUa;
    req.cookie = std::move(cookie);
    // Without both of these Threads serves a shell page that has no post data.
    req.headers.emplace_back("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
    req.headers.emplace_back("Sec-Fetch-Mode", "navigate");
    req.headers.emplace_back("Sec-Fetch-Dest", "document");
    req.headers.emplace_back("Sec-Fetch-Site", "none");
    req.headers.emplace_back("Accept-Language", "en-US,en;q=0.9");
    if (!proxy.empty()) req.proxy = proxy;

    auto resp = http.send(req, stop);
    if (!resp) return Result<ThreadsResolved>::err(resp.error());
    if (!resp.value().is_success() || !resp.value().body) {
        return Result<ThreadsResolved>::err(
            "threads: HTTP " + std::to_string(resp.value().status_code));
    }

    // A share link redirects to its post. A post that is gone redirects to the home page, and
    // an unknown share code is not redirected at all.
    const auto landed = parse_url(resp.value().final_url);
    const auto link = landed && is_threads_host(landed->host) ? parse_threads_path(landed->path)
                                                               : std::nullopt;
    if (!link || link->is_share) {
        return Result<ThreadsResolved>::err(
            "threads: post not found (it may be deleted, private or the link is wrong)");
    }

    auto page = read_body_limited(*resp.value().body, 8 * 1024 * 1024, stop);
    if (!page) return Result<ThreadsResolved>::err("threads: failed reading the post page");
    const std::string_view html = page.value();

    // The page holds many JSON scripts; parse only those that name the post and hold media.
    const std::string code_field = "\"code\":\"" + std::string(link->code) + "\"";
    constexpr std::string_view kScript = "<script type=\"application/json\"";
    std::optional<json::Value> document;
    const json::Value* post = nullptr;
    for (std::size_t pos = 0; !post && (pos = html.find(kScript, pos)) != std::string_view::npos;) {
        const auto open_end = html.find('>', pos);
        if (open_end == std::string_view::npos) break;
        const auto close = html.find("</script>", open_end);
        if (close == std::string_view::npos) break;
        const auto body = html.substr(open_end + 1, close - open_end - 1);
        pos = close;
        if (body.find(code_field) == std::string_view::npos ||
            body.find("\"video_versions\"") == std::string_view::npos) {
            continue;
        }
        document = json::parse(body).value;
        if (document) post = threads_find_post(*document, link->code);
    }
    if (!post) {
        return Result<ThreadsResolved>::err(
            "threads: the page has no post data (the post may require a login)");
    }

    ThreadsResolved out;
    threads_add_post_videos(*post, out);
    if (out.url.empty()) {
        const auto* share = json_at(post, {"text_post_app_info", "share_info"});
        for (const std::string_view key : {"quoted_post", "quoted_attachment_post"}) {
            const auto* quoted = share ? share->get(key) : nullptr;
            if (quoted && out.url.empty()) threads_add_post_videos(*quoted, out);
        }
    }
    if (out.url.empty()) return Result<ThreadsResolved>::err("threads: post has no video");

    if (const auto* text = json_at(post, {"caption", "text"}); text && text->as_string()) {
        std::string line = trim_ascii(*text->as_string());
        if (const auto nl = line.find('\n'); nl != std::string::npos) line.resize(nl);
        if (line.size() > 80) {
            std::size_t cut = 80;
            // Never cut inside a UTF-8 sequence: the rest would become '_' in the file name.
            while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80) --cut;
            line.resize(cut);
        }
        line = trim_ascii(line);
        if (!line.empty()) out.title = sanitize_filename(line);
    }
    if (!out.title) out.title = "threads_" + std::string(link->code);
    return Result<ThreadsResolved>::ok(std::move(out));
}

}  // namespace dlcore::protocols::sites
