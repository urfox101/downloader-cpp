#ifdef _WIN32
#include <winsock2.h>
#else
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "dlcore/category.hpp"
#include "dlcore/engine.hpp"
#include "dlcore/checksum.hpp"
#include "dlcore/http_client.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/limiter.hpp"
#include "dlcore/protocols/mp4mux.hpp"
#include "dlcore/protocols/protocols.hpp"
#include "dlcore/protocols/sites.hpp"
#include "dlcore/protocols/torrent.hpp"
#include "dlcore/segments.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"
#include "expect.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <span>
#include <stdexcept>
#include <thread>
#include <string>
#include <vector>

namespace {

std::span<const std::uint8_t> as_bytes(std::string_view s) {
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

void test_ipc_endpoint_file() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("dlcpp_ipc_" + dlcore::generate_random_hex(8));
    fs::create_directory(dir);
    const auto path = dir / "ipc.json";
    fs::create_directory(path);
    {
        dlcore::IpcServer invalid(dir, {});
        EXPECT(!invalid.start());
    }
    EXPECT(fs::is_directory(path));
    EXPECT(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}) == 1);
    fs::remove(path);
    std::ofstream(path) << "superseded endpoint";
    {
        dlcore::IpcServer server(dir, {});
        const auto started = server.start();
        EXPECT(started.is_ok());
        const auto published = dlcore::read_ipc_endpoint(dir);
        EXPECT(published.is_ok());
        if (started && published) {
            EXPECT(started.value().port == published.value().port);
            EXPECT(started.value().token == published.value().token);
        }
#ifndef _WIN32
        using fs::perms;
        EXPECT((fs::status(path).permissions() & perms::all) ==
               (perms::owner_read | perms::owner_write));
#endif
    }
    EXPECT(!fs::exists(path));
    EXPECT(fs::is_empty(dir));
    fs::remove(dir);
}

void test_crypto_vectors() {
    using namespace dlcore;
    EXPECT(hash_bytes(as_bytes(""), HashAlgo::Md5) == "d41d8cd98f00b204e9800998ecf8427e");
    EXPECT(hash_bytes(as_bytes("abc"), HashAlgo::Md5) == "900150983cd24fb0d6963f7d28e17f72");
    EXPECT(hash_bytes(as_bytes(""), HashAlgo::Sha1) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    EXPECT(hash_bytes(as_bytes("abc"), HashAlgo::Sha1) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    EXPECT(hash_bytes(as_bytes(""), HashAlgo::Sha256) ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT(hash_bytes(as_bytes("abc"), HashAlgo::Sha256) ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT(hash_bytes(as_bytes(""), HashAlgo::Sha512) ==
           "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
           "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
    EXPECT(hash_bytes(as_bytes("abc"), HashAlgo::Sha512) ==
           "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
           "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    EXPECT(hash_bytes(as_bytes(""), HashAlgo::Blake2b) ==
           "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419"
           "d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce");
    EXPECT(hash_bytes(as_bytes("abc"), HashAlgo::Blake2b) ==
           "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d1"
           "7d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");
}

void test_checksum_parsers() {
    using namespace dlcore;
    const std::string gnu =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad *app.tar.gz\n";
    const auto g = find_in_checksum_list(gnu, "app.tar.gz", std::nullopt, false);
    EXPECT(g.has_value());
    EXPECT(g->algo == HashAlgo::Sha256);

    const std::string bsd =
        "SHA256 (app.tar.gz) = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n";
    const auto b = find_in_checksum_list(bsd, "app.tar.gz", std::nullopt, false);
    EXPECT(b.has_value());
    EXPECT(b->algo == HashAlgo::Sha256);

    const HeaderList hdrs{
        {"Digest", "SHA-256=ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0="},
        {"Content-MD5", "kAFQmDzST7DWlj99KOF/cg=="},
    };
    const auto hcs = checksums_from_headers(hdrs, true);
    EXPECT(hcs.size() == 2);
    EXPECT(hcs[0].expected == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT(hcs[1].expected == "900150983cd24fb0d6963f7d28e17f72");

    EXPECT(etag_md5("\"900150983cd24fb0d6963f7d28e17f72\"").has_value());
    EXPECT(!etag_md5("W/\"900150983cd24fb0d6963f7d28e17f72\"").has_value());
}

void test_util_and_headers() {
    using namespace dlcore;
    EXPECT(parse_size("500K") == 500ULL * 1024ULL);
    EXPECT(parse_size("2M") == 2ULL * 1024ULL * 1024ULL);
    EXPECT(sanitize_filename("../../evil:file?.exe") == "evil_file_.exe");
    EXPECT(sanitize_filename("CON.txt") == "_CON.txt");
    EXPECT(category_from_name("movie.mkv") == Category::Video);
    EXPECT(category_from_name("archive.tar.zst") == Category::Archive);
    EXPECT(name_from_disposition("attachment; filename*=UTF-8''hello%20world.zip") == "hello world.zip");

    EXPECT(validate_headers({{"X-Custom", "123"}}).is_ok());
    EXPECT(validate_headers({{"Cookie", "a=b"}}).is_err());
    EXPECT(validate_headers({{"Authorization", "Bearer x"}}).is_err());
    EXPECT(validate_headers({{"X-Bad", "val\r\nInjected: 1"}}).is_err());
    EXPECT(validate_source("https://user:pass@example.com/a").is_err());
    EXPECT(validate_source("https://example.com/file.iso").is_ok());
}

void test_segments_and_mirrors() {
    using namespace dlcore;
    auto segs = plan_segments(4ULL * 1024ULL * 1024ULL, 4);
    EXPECT(segs.size() == 4);

    // Claim all 4, then 5th worker steals half of the largest remaining segment
    for (int i = 0; i < 4; ++i) {
        EXPECT(claim_segment(segs, true).has_value());
    }
    const auto stolen = claim_segment(segs, true);
    EXPECT(stolen.has_value());
    EXPECT(segs.size() == 5);

    for (auto& s : segs) s.pos = s.end;
    EXPECT(verify_segment_coverage(segs, 4ULL * 1024ULL * 1024ULL).is_ok());

    Task t;
    t.url = "https://primary.example/file.bin";
    t.cookie = "sid=secret";
    t.authorization = "Basic abc";
    t.referer = "https://primary.example/page";
    t.user_agent = "CustomUA/1.0";
    t.headers = {{"X-Api", "v1"}};
    t.mirrors = {
        "https://primary.example/mirror2.bin",
        "https://other.cdn/file.bin",
    };
    const auto sources = build_sources(t);
    EXPECT(sources.size() == 3);
    EXPECT(sources[1].cookie.has_value());   // same origin
    EXPECT(!sources[2].cookie.has_value());  // different origin isolated
    EXPECT(!sources[2].authorization.has_value());
    EXPECT(sources[2].headers.empty());
    EXPECT(sources[2].user_agent == "CustomUA/1.0");  // UA goes everywhere

    ProbeResult p_ok; p_ok.total = 1000; p_ok.range = true;
    ProbeResult p_bad_sz; p_bad_sz.total = 999; p_bad_sz.range = true;
    ProbeResult p_no_rng; p_no_rng.total = 1000; p_no_rng.range = false;
    EXPECT(mirror_accepts(1000, true, p_ok));
    EXPECT(!mirror_accepts(1000, true, p_bad_sz));
    EXPECT(!mirror_accepts(1000, true, p_no_rng));
}

void test_schedule_and_json() {
    using namespace dlcore;
    Schedule sch{true, "23:00", "06:30"};
    EXPECT(sch.allows(23 * 60 + 30));
    EXPECT(sch.allows(2 * 60));
    EXPECT(!sch.allows(12 * 60));

    const auto p = json::parse(R"({"a":1,"b":[true,null,"hi\u0020there"]})");
    EXPECT(p.value.has_value());
    EXPECT(p.value->get("a")->as_u64() == 1);
    EXPECT((*p.value->get("b")->as_array())[2].as_string() == "hi there");
}

void test_rate_limiter_cancel() {
    using namespace dlcore;
    RateLimiter lim(1024);  // 1 KiB/s
    std::stop_source ss;
    ss.request_stop();
    EXPECT(!lim.acquire(65536, ss.get_token()));
}

void test_protocols_parsers() {
    using namespace dlcore::protocols;
    const std::string metalink = R"(
        <metalink xmlns="urn:ietf:params:xml:ns:metalink">
          <file name="ubuntu.iso">
            <size>1024</size>
            <hash type="sha-256">ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad</hash>
            <url priority="20">https://slow.example/ubuntu.iso</url>
            <url priority="1">https://fast.example/ubuntu.iso</url>
          </file>
        </metalink>
    )";
    const auto ml = parse_metalink(metalink);
    EXPECT(ml.is_ok());
    EXPECT(ml.value().size() == 1);
    EXPECT(ml.value()[0].urls[0].url == "https://fast.example/ubuntu.iso");

    const std::string m3u8 =
        "#EXTM3U\n"
        "#EXT-X-TARGETDURATION:6\n"
        "#EXT-X-MEDIA-SEQUENCE:10\n"
        "#EXTINF:5.5,\n"
        "seg0.ts\n"
        "#EXT-X-ENDLIST\n";
    const auto hls = parse_hls_playlist(m3u8, "https://cdn.example/live/index.m3u8");
    EXPECT(hls.is_ok());
    EXPECT(hls.value().end_list);
    EXPECT(hls.value().segments.size() == 1);
    EXPECT(hls.value().segments[0].uri == "https://cdn.example/live/seg0.ts");

    const auto base = dlcore::parse_url("https://site.example/dir/index.html");
    const auto links = extract_html_links(
        "<!-- <a href='ignored'> --><a href=\"/a.zip\">A</a><img src='pic.png'>", *base);
    EXPECT(links.size() == 2);
}


// A loopback-only HTTP fixture. The response order is scripted and the native HTTP
// client handles the actual wire protocol on both Windows and Linux.
#ifdef _WIN32
using TestSocketHandle = SOCKET;
constexpr auto kInvalidTestSocket = INVALID_SOCKET;
using TestSocklen = int;

class TestSocketRuntime {
public:
    TestSocketRuntime() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("WSAStartup");
    }
    ~TestSocketRuntime() { WSACleanup(); }
};
#else
using TestSocketHandle = int;
constexpr TestSocketHandle kInvalidTestSocket = -1;
using TestSocklen = socklen_t;
struct TestSocketRuntime {};
#endif

struct TestSocket {
    explicit TestSocket(TestSocketHandle handle) : handle(handle) {}
    ~TestSocket() {
        if (handle == kInvalidTestSocket) return;
#ifdef _WIN32
        closesocket(handle);
#else
        ::close(handle);
#endif
    }
    TestSocket(const TestSocket&) = delete;
    TestSocket& operator=(const TestSocket&) = delete;

    TestSocketHandle handle;
};

class GitHubHttpFixture {
public:
    explicit GitHubHttpFixture(std::vector<std::string> responses)
        : listener_(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)),
          responses_(std::move(responses)) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        TestSocklen size = sizeof(address);
        if (listener_.handle == kInvalidTestSocket ||
            ::bind(listener_.handle, reinterpret_cast<const sockaddr*>(&address), size) != 0 ||
            ::listen(listener_.handle, 4) != 0 ||
            ::getsockname(listener_.handle, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
            throw std::runtime_error("GitHub HTTP fixture could not bind loopback");
        }
        base_ = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port));
        worker_ = std::jthread([this](std::stop_token stop) { serve(stop); });
    }

    [[nodiscard]] const std::string& base() const { return base_; }

    [[nodiscard]] std::vector<std::string> requests() {
        std::lock_guard lock(requests_mu_);
        return requests_;
    }

private:
    void serve(std::stop_token stop) {
        std::size_t sent = 0;
        while (!stop.stop_requested()) {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(listener_.handle, &readable);
            timeval wait{0, 100000};
#ifdef _WIN32
            constexpr int nfds = 0;  // ignored by Winsock
#else
            const int nfds = listener_.handle + 1;
#endif
            if (::select(nfds, &readable, nullptr, nullptr, &wait) <= 0) continue;
            const TestSocket peer(::accept(listener_.handle, nullptr, nullptr));
            if (peer.handle == kInvalidTestSocket) continue;
#ifdef _WIN32
            const DWORD timeout_ms = 1500;
            setsockopt(peer.handle, SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
            const timeval timeout{1, 500000};
            setsockopt(peer.handle, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif

            std::string request;
            std::array<char, 1024> buffer{};
            while (request.size() < 8192 && request.find("\r\n\r\n") == std::string::npos) {
                const auto count = ::recv(peer.handle, buffer.data(), static_cast<int>(buffer.size()), 0);
                if (count <= 0) break;
                request.append(buffer.data(), static_cast<std::size_t>(count));
            }
            if (request.empty()) continue;
            {
                std::lock_guard lock(requests_mu_);
                requests_.push_back(std::move(request));
            }
            std::string_view response =
                sent < responses_.size() ? std::string_view(responses_[sent++])
                                         : "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            while (!response.empty()) {
#ifdef MSG_NOSIGNAL
                constexpr int flags = MSG_NOSIGNAL;
#else
                constexpr int flags = 0;
#endif
                const auto count = ::send(peer.handle, response.data(), static_cast<int>(response.size()), flags);
                if (count <= 0) break;
                response.remove_prefix(static_cast<std::size_t>(count));
            }
        }
    }

    [[no_unique_address]] TestSocketRuntime runtime_;
    TestSocket listener_;
    std::vector<std::string> responses_;
    std::string base_;
    std::mutex requests_mu_;
    std::vector<std::string> requests_;
    std::jthread worker_;  // stops before the sockets and request storage are destroyed
};

std::string github_json_response(std::string_view status, std::string_view body) {
    return "HTTP/1.1 " + std::string(status) + "\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + std::string(body);
}

void test_github_repo_urls() {
    using dlcore::protocols::sites::github_repo_ref;
    struct Case {
        std::string_view url;
        std::string_view owner;
        std::string_view repo;
        std::string_view ref{};
        std::string_view tree_suffix{};
        std::string_view ref_namespace{};
    };
    constexpr Case cases[] = {
        {"https://github.com/Octo/Repo_1.0-A", "Octo", "Repo_1.0-A"},
        {"https://GITHUB.COM/octo/repo.git/?from=clone#readme", "octo", "repo"},
        {"https://github.com:443/octo/repo/", "octo", "repo"},
        {"https://github.com/pull/example", "pull", "example"},
        {"https://github.com/octo/repo/tree/next", "octo", "repo", "next"},
        {"https://github.com/octo/repo/tree/next/src/tools/", "octo", "repo", "next", "src/tools"},
        {"https://github.com/octo/repo/tree/feature%2fcli/docs?tab=readme", "octo", "repo", "feature/cli"},
        {"https://github.com/octo/repo/tree/refs/heads/main", "octo", "repo", "main", {}, "refs/heads/"},
        {"https://github.com/octo/repo/tree/refs/tags/pack%2Fv2", "octo", "repo", "pack/v2", {}, "refs/tags/"},
        {"https://github.com/octo/repo/releases/tag/pack/v2.0/", "octo", "repo", "pack/v2.0", {}, "refs/tags/"},
        {"https://github.com/octo/repo/releases/tag/v1%2Brc", "octo", "repo", "v1+rc", {}, "refs/tags/"},
    };
    for (const auto& test : cases) {
        const auto parsed = github_repo_ref(test.url);
        EXPECT(parsed.has_value());
        if (!parsed) continue;
        EXPECT(parsed->owner == test.owner && parsed->repo == test.repo);
        if (test.ref.empty()) EXPECT(!parsed->ref);
        else EXPECT(parsed->ref && *parsed->ref == test.ref);
        EXPECT(parsed->tree_suffix == test.tree_suffix);
        EXPECT(parsed->ref_namespace == test.ref_namespace);
    }

    for (const std::string_view url : {
             "https://github.com", "https://github.com/octo", "https://github.com/orgs/octo",
             "https://github.com/topics/cpp", "https://github.com/issues/assigned",
             "https://github.com/codespaces/new",
             "https://github.com/octo/repo/issues/12", "https://github.com/octo/repo/pull/42",
             "https://github.com/octo/repo/commits/main", "https://github.com/octo/repo/releases/latest",
             "https://github.com/octo/repo/archive/refs/heads/main.zip",
             "https://github.com/octo/repo/blob/main/src/main.cpp",
             "https://github.com/octo/repo/raw/main/logo.png",
             "https://github.com/octo/repo/releases/download/v1/artifact.zip",
             "https://codeload.github.com/octo/repo/zip/main",
             "https://gist.github.com/octo/abcdef", "http://github.com/octo/repo",
             "https://api.github.com/repos/octo/repo", "https://github.com.example/octo/repo",
             "https://who@github.com/octo/repo", "https://@github.com/octo/repo",
             "https://[github.com]/octo/repo", "https://github.com:8443/octo/repo",
             "https://github.com/./repo", "https://github.com/../repo",
             "https://github.com/octo/.", "https://github.com/octo/...git",
             "https://github.com/octo/.git", "https://github.com/octo/r%2Fescape",
             "https://github.com/octo/my repo", "https://github.com/octo/repo//",
             "https://github.com/octo/repo/tree/", "https://github.com/octo/repo/releases/tag",
             "https://github.com/octo/repo/tree/release%2F..%2Fmain",
             "https://github.com/octo/repo/tree/bad%0Aref", "https://github.com/octo/repo/tree/bad%XY",
         }) {
        if (github_repo_ref(url)) std::cerr << "Unexpected GitHub repository URL: " << url << '\n';
        EXPECT(!github_repo_ref(url));
    }
}

void test_github_repo_resolution() {
    using dlcore::protocols::sites::resolve_github_repo;
    GitHubHttpFixture fixture({
        github_json_response("200 OK", R"({"default_branch":"patch/v2"})"),
        github_json_response("403 Forbidden", R"({"message":"API rate limit exceeded"})"),
        github_json_response("200 OK", R"({"default_branch":"../outside"})"),
        github_json_response("200 OK", R"([{"ref":"refs/heads/feature/new"},
                                            {"ref":"refs/heads/feature/n"}])"),
        github_json_response("200 OK", R"([{"ref":"refs/tags/feature/new/docs"},
                                            {"ref":"refs/tags/feature/new/docs2"}])"),
        github_json_response("200 OK", "[]"),
        github_json_response("200 OK", "[]"),
        github_json_response("403 Forbidden", R"({"message":"API rate limit exceeded"})"),
    });
    const auto http = dlcore::make_native_http_client();
    auto check = [&](std::string_view link, std::string_view effective, std::string_view name) {
        const auto resolved = resolve_github_repo(*http, link, fixture.base() + "/");
        EXPECT(resolved.is_ok());
        if (resolved) {
            EXPECT(resolved.value().url == effective);
            EXPECT(resolved.value().filename == name);
        }
    };
    check("https://github.com/octo/repo.git", "https://codeload.github.com/octo/repo/zip/refs/heads/patch%2Fv2",
          "repo-patch-v2.zip");
    check("https://github.com/octo/limited", "https://github.com/octo/limited/archive/HEAD.zip", "limited.zip");
    check("https://github.com/octo/bad", "https://github.com/octo/bad/archive/HEAD.zip", "bad.zip");
    check("https://github.com/octo/repo/tree/feature/new/docs/source",
          "https://codeload.github.com/octo/repo/zip/refs/tags/feature%2Fnew%2Fdocs", "repo-feature-new-docs.zip");
    check("https://github.com/octo/repo/tree/main/docs",
          "https://codeload.github.com/octo/repo/zip/main", "repo-main.zip");
    check("https://github.com/octo/repo/tree/slash%2Fbranch/sub/path",
          "https://codeload.github.com/octo/repo/zip/slash%2Fbranch", "repo-slash-branch.zip");
    check("https://github.com/octo/repo/releases/tag/v1%2Brc",
          "https://codeload.github.com/octo/repo/zip/refs/tags/v1%2Brc", "repo-v1+rc.zip");

    check("https://github.com/octo/repo/tree/refs/heads/main",
          "https://codeload.github.com/octo/repo/zip/refs/heads/main", "repo-main.zip");
    check("https://github.com/octo/repo/tree/refs/tags/pack%2Fv2/docs",
          "https://codeload.github.com/octo/repo/zip/refs/tags/pack%2Fv2", "repo-pack-v2.zip");
    const auto unresolved = resolve_github_repo(
        *http, "https://github.com/octo/repo/tree/feature/next/docs", fixture.base());
    EXPECT(!unresolved && unresolved.error().find("%2F") != std::string::npos);

    std::stop_source cancel;
    cancel.request_stop();
    EXPECT(!resolve_github_repo(*http, "https://github.com/octo/repo", fixture.base(), cancel.get_token()));

    class ProxyCheck final : public dlcore::IHttpClient {
    public:
        dlcore::Result<dlcore::HttpResponse> send(
            const dlcore::HttpRequest& request, std::stop_token) override {
            EXPECT(request.proxy == "127.0.0.1:8888");
            return dlcore::Result<dlcore::HttpResponse>::err("fixture unavailable");
        }
    } proxy_check;
    const auto proxied = resolve_github_repo(proxy_check, "https://github.com/octo/repo",
                                            fixture.base(), {}, "127.0.0.1:8888");
    EXPECT(proxied && proxied.value().url == "https://github.com/octo/repo/archive/HEAD.zip");

    const auto received = fixture.requests();
    const std::string_view expected[] = {
        "/repos/octo/repo", "/repos/octo/limited", "/repos/octo/bad",
        "/repos/octo/repo/git/matching-refs/heads/feature%2F",
        "/repos/octo/repo/git/matching-refs/tags/feature%2F",
        "/repos/octo/repo/git/matching-refs/heads/main%2F",
        "/repos/octo/repo/git/matching-refs/tags/main%2F",
        "/repos/octo/repo/git/matching-refs/heads/feature%2F",
    };
    EXPECT(received.size() == std::size(expected));
    if (received.size() != std::size(expected)) return;
    for (std::size_t i = 0; i < received.size(); ++i) {
        const std::string lower = dlcore::to_lower_ascii(received[i]);
        EXPECT(lower.starts_with("get " + dlcore::to_lower_ascii(expected[i]) + " http/"));
        EXPECT(lower.find("\r\nuser-agent: downloader-cpp\r\n") != std::string::npos);
        EXPECT(lower.find("\r\nauthorization:") == std::string::npos);
        EXPECT(lower.find("\r\ncookie:") == std::string::npos);
    }
}

class InterruptedArchiveStream final : public dlcore::IHttpStream {
public:
    dlcore::Result<std::size_t> read(std::span<std::uint8_t> buffer, std::stop_token) override {
        if (wrote_bytes_) return dlcore::Result<std::size_t>::err("fixture read timeout");
        const auto count = std::min(buffer.size(), std::size_t{64});
        std::fill_n(buffer.begin(), count, static_cast<std::uint8_t>('x'));
        wrote_bytes_ = true;
        return dlcore::Result<std::size_t>::ok(count);
    }

private:
    bool wrote_bytes_{false};
};

// Redirect the real engine's network requests to the loopback fixture. Only the
// destination changes, so Range and credential forwarding can be checked on the wire.
class FixtureHttpClient final : public dlcore::IHttpClient {
public:
    explicit FixtureHttpClient(std::string base) : base_(std::move(base)) {}

    void interrupt_next_download() { interrupt_ = true; }

    dlcore::Result<dlcore::HttpResponse> send(
        const dlcore::HttpRequest& request, std::stop_token stop) override {
        const auto url = dlcore::parse_url(request.url);
        if (!url || url->host != "codeload.github.com") {
            return dlcore::Result<dlcore::HttpResponse>::err("unexpected download host");
        }
        auto local = request;
        local.url = base_ + url->path;
        auto response = http_->send(local, stop);
        if (response && !request.range && interrupt_) {
            response.value().body = std::make_unique<InterruptedArchiveStream>();
            interrupt_ = false;
        }
        return response;
    }

private:
    bool interrupt_{false};
    std::string base_;
    std::unique_ptr<dlcore::IHttpClient> http_ = dlcore::make_native_http_client();
};

void test_github_archive_download() {
    using namespace dlcore;
    namespace fs = std::filesystem;
    // ZIP end of central directory for an empty archive (22 bytes).
    const std::string zip = std::string("PK\x05\x06", 4) + std::string(18, '\0');
    const std::string response =
        "HTTP/1.1 200 OK\r\nContent-Type: application/zip\r\nTransfer-Encoding: chunked\r\n"
        "Connection: close\r\n\r\n16\r\n" + zip + "\r\n0\r\n\r\n";
    GitHubHttpFixture fixture({response, response, response, response, response});
    auto http = std::make_shared<FixtureHttpClient>(fixture.base());

    Task task;
    task.url = "https://github.com/octo/repo.git/tree/feature%2Fcli";
    task.dir = fs::temp_directory_path() / ("dlcpp_github_" + generate_random_hex(8));
    const bool created = fs::create_directory(task.dir);
    EXPECT(created);
    if (!created) return;
    task.cookie = "test_private_cookie=dummy";
    task.authorization = "Bearer fixture-only";
    task.referer = "https://github.com/octo/repo?test=2";
    task.headers.emplace_back("X-Fixture-Private", "fixture-only");
    task.connections = 8;
    std::mutex task_mu;
    EngineCtx ctx;
    ctx.http = http;
    ctx.retries = 0;
    ctx.auto_verify = false;

    EXPECT(download_task(task, task_mu, ctx) == Outcome::Completed);
    EXPECT(task.file_name == "repo-feature-cli.zip");
    EXPECT(task.category == Category::Archive);
    EXPECT(task.total == zip.size());
    EXPECT(!task.resumable && task.segments.size() == 1);
    EXPECT(!fs::exists(task.part_path()));
    {
        std::ifstream file(task.final_path(), std::ios::binary);
        const std::string downloaded{std::istreambuf_iterator<char>(file), {}};
        EXPECT(downloaded == zip);
    }
    fs::remove(task.final_path());

    // A persisted part and a subsequent interrupted response both need a clean restart
    // when the host ignores Range. An explicit output name still describes an archive.
    task.resumable = true;
    task.file_name = "custom.bin";
    task.suggested_name = "custom.bin";
    task.segments = {Seg{0, 64, 90, false}};
    task.total = 90;
    std::ofstream(task.part_path(), std::ios::binary) << std::string(64, 'x');
    ctx.retries = 1;
    http->interrupt_next_download();
    EXPECT(download_task(task, task_mu, ctx) == Outcome::Completed);
    EXPECT(task.file_name == "custom.bin" && task.category == Category::Archive);
    EXPECT(task.total == zip.size() && !task.resumable);
    {
        std::ifstream file(task.final_path(), std::ios::binary);
        const std::string downloaded{std::istreambuf_iterator<char>(file), {}};
        EXPECT(downloaded == zip);
    }
    EXPECT(!fs::exists(task.part_path()));
    fs::remove(task.final_path());
    std::error_code cleanup;
    EXPECT(fs::remove(task.dir, cleanup));

    const auto received = fixture.requests();
    EXPECT(received.size() == 5);
    for (std::size_t i = 0; i < received.size(); ++i) {
        const std::string lower = to_lower_ascii(received[i]);
        EXPECT(lower.starts_with("get /octo/repo/zip/feature%2fcli http/"));
        EXPECT(lower.find("\r\ncookie:") == std::string::npos);
        EXPECT(lower.find("\r\nauthorization:") == std::string::npos);
        EXPECT(lower.find("\r\nreferer:") == std::string::npos);
        EXPECT(lower.find("\r\nx-fixture-private:") == std::string::npos);
        if (i == 0 || i == 2) EXPECT(lower.find("\r\nrange: bytes=0-0\r\n") != std::string::npos);
        else EXPECT(lower.find("\r\nrange:") == std::string::npos);
    }
}

void test_sites_and_torrent_parsers() {
    using namespace dlcore::protocols::sites;
    using namespace dlcore::protocols::torrent;

    // YouTube ID parsing
    EXPECT(youtube_video_id("https://youtu.be/dQw4w9WgXcQ") == "dQw4w9WgXcQ");
    EXPECT(youtube_video_id("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=42") == "dQw4w9WgXcQ");
    EXPECT(youtube_video_id("https://youtube.com/shorts/dQw4w9WgXcQ") == "dQw4w9WgXcQ");
    EXPECT(youtube_video_id("https://www.youtube.com/embed/dQw4w9WgXcQ") == "dQw4w9WgXcQ");
    EXPECT(!youtube_video_id("https://www.youtube.com/@channel").has_value());
    EXPECT(!youtube_video_id("https://www.youtube.com/playlist?list=PL123").has_value());

    // X status ID & syndication token
    EXPECT(x_status_id("https://x.com/user/status/1234567890123456789") == "1234567890123456789");
    EXPECT(x_status_id("https://twitter.com/i/web/status/1234567890123456789/video/1") == "1234567890123456789");
    EXPECT(!x_status_id("https://x.com/user").has_value());
    EXPECT(!x_syndication_token("1234567890123456789").empty());

    // Facebook Reel / video URL parsing
    EXPECT(facebook_reel_id("https://www.facebook.com/reel/987654321098765") == "987654321098765");
    EXPECT(facebook_reel_id("https://m.facebook.com/reels/987654321098765/") == "987654321098765");
    EXPECT(facebook_reel_id("https://www.facebook.com/share/r/1AbCdEfGh/") == "1AbCdEfGh");
    EXPECT(facebook_reel_id("https://www.facebook.com/watch/?v=987654321098765") == "987654321098765");
    EXPECT(facebook_reel_id("https://fb.watch/abcXYZ123/") == "abcXYZ123");
    EXPECT(!facebook_reel_id("https://www.facebook.com/profile.php?id=123").has_value());

    // Threads post and share links
    for (const char* link : {"https://www.threads.com/@goosetria/post/DhKuwcyAiRk", "https://threads.net/@a.b_c/post/DhKuwcyAiRk/?xmt=AQG0",
                             "https://www.threads.com/@goosetria/post/DhKuwcyAiRk/media", "https://www.threads.net/t/DhKuwcyAiRk"}) {
        EXPECT(threads_link_code(link) == "DhKuwcyAiRk");
    }
    EXPECT(threads_link_code("https://www.threads.com/share/FZLzDUZXL") == "FZLzDUZXL");
    for (const char* link : {"https://www.threads.com/@goosetria", "https://www.threads.com/", "https://www.threads.com/search?q=x",
                             "https://www.threads.com/share", "https://www.threads.com/@a/post/bad%20code",
                             "https://threads.com.evil.example/share/FZLzDUZXL", "ftp://www.threads.com/share/FZLzDUZXL"}) {
        EXPECT(!threads_link_code(link).has_value());
    }

    // Bencode round-trip & .torrent parsing
    const std::string payload = "Hello BitTorrent C++20!";
    dlcore::Sha1Hasher sh;
    sh.update({reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()});
    const auto p_hash = sh.finalize();
    std::string p_hash_str(reinterpret_cast<const char*>(p_hash.data()), p_hash.size());

    BValue::Dict info;
    info["length"] = BValue{static_cast<std::int64_t>(payload.size())};
    info["name"] = BValue{std::string("hello.txt")};
    info["piece length"] = BValue{static_cast<std::int64_t>(16384)};
    info["pieces"] = BValue{p_hash_str};
    BValue::Dict root;
    root["announce"] = BValue{std::string("http://127.0.0.1:6969/announce")};
    root["info"] = BValue{std::move(info)};

    const std::string encoded = bencode_encode(BValue{std::move(root)});
    const auto meta = parse_torrent_bytes(
        {reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size()});
    EXPECT(meta.is_ok());
    EXPECT(meta.value().name == "hello.txt");
    EXPECT(meta.value().total_length == payload.size());
    EXPECT(meta.value().piece_hashes.size() == 1);
    EXPECT(meta.value().info_hash_hex.size() == 40);

    // Magnet URI parsing (40-hex + x.pe)
    const std::string mag_uri =
        "magnet:?xt=urn:btih:" + meta.value().info_hash_hex +
        "&dn=hello.txt&tr=http%3A%2F%2F127.0.0.1%3A6969%2Fannounce&x.pe=127.0.0.1:51413";
    const auto mag = parse_magnet_uri(mag_uri);
    EXPECT(mag.is_ok());
    EXPECT(mag.value().info_hash == meta.value().info_hash);
    EXPECT(mag.value().display_name == "hello.txt");
    EXPECT(mag.value().initial_peers.size() == 1);
    EXPECT(mag.value().initial_peers[0].port == 51413);
}

}  // namespace

// ---- fragmented MP4 builders for the muxer test ----
namespace fmp4 {
using Bytes = std::vector<std::uint8_t>;

void be32(Bytes& b, std::uint32_t v) {
    for (int i = 3; i >= 0; --i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void be64(Bytes& b, std::uint64_t v) {
    be32(b, static_cast<std::uint32_t>(v >> 32));
    be32(b, static_cast<std::uint32_t>(v));
}
Bytes box(const char* tag, const Bytes& payload) {
    Bytes b;
    be32(b, static_cast<std::uint32_t>(8 + payload.size()));
    b.insert(b.end(), tag, tag + 4);
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}
Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes b;
    for (const auto& p : parts) b.insert(b.end(), p.begin(), p.end());
    return b;
}
Bytes zeros(std::size_t n) { return Bytes(n, 0); }

// One single-track fragmented stream: `frags` fragments of one sample each, every
// sample `sample_dur` long in `media_scale`, with a payload of `fill` bytes.
Bytes stream(bool video, std::uint32_t media_scale, std::uint32_t sample_dur, int frags, std::uint8_t fill,
             bool fragmented = true) {
    Bytes mvhd;
    be32(mvhd, 0);           // version 0, flags
    be32(mvhd, 0);           // creation
    be32(mvhd, 0);           // modification
    be32(mvhd, 1000);        // movie timescale
    be32(mvhd, 0);           // duration
    be32(mvhd, 0x00010000);  // rate
    mvhd.push_back(1);
    mvhd.push_back(0);       // volume
    const Bytes rest = zeros(10 + 36 + 24);
    mvhd.insert(mvhd.end(), rest.begin(), rest.end());
    be32(mvhd, 2);           // next_track_ID
    Bytes tkhd;
    be32(tkhd, 7);  // flags
    be32(tkhd, 0);
    be32(tkhd, 0);
    be32(tkhd, 9);  // track id, rewritten by the muxer
    be32(tkhd, 0);
    be32(tkhd, 0);  // duration
    const Bytes tk_rest = zeros(60);
    tkhd.insert(tkhd.end(), tk_rest.begin(), tk_rest.end());
    Bytes mdhd;
    be32(mdhd, 0);
    be32(mdhd, 0);
    be32(mdhd, 0);
    be32(mdhd, media_scale);
    be32(mdhd, 0);
    be32(mdhd, 0);
    Bytes hdlr;
    be32(hdlr, 0);
    be32(hdlr, 0);
    hdlr.insert(hdlr.end(), video ? "vide" : "soun", (video ? "vide" : "soun") + 4);
    const Bytes h_rest = zeros(13);
    hdlr.insert(hdlr.end(), h_rest.begin(), h_rest.end());
    Bytes trex;
    be32(trex, 0);
    be32(trex, 9);  // track id
    be32(trex, 1);
    be32(trex, sample_dur);
    be32(trex, 0);
    be32(trex, 0);
    const Bytes trak = box("trak", cat({box("tkhd", tkhd), box("mdia", cat({box("mdhd", mdhd), box("hdlr", hdlr)}))}));
    Bytes moov_payload = cat({box("mvhd", mvhd), trak});
    if (fragmented) moov_payload = cat({moov_payload, box("mvex", box("trex", trex))});
    Bytes out = cat({box("ftyp", Bytes{'d', 'a', 's', 'h', 0, 0, 0, 0}), box("moov", moov_payload),
                     box("sidx", zeros(24))});
    for (int i = 0; i < frags; ++i) {
        const Bytes payload(100 + 10 * i, static_cast<std::uint8_t>(fill + i));
        Bytes mfhd;
        be32(mfhd, 0);
        be32(mfhd, static_cast<std::uint32_t>(i + 1));
        Bytes tfhd;
        be32(tfhd, 0x020000);  // default-base-is-moof
        be32(tfhd, 9);
        Bytes tfdt;
        be32(tfdt, 0x01000000);
        be64(tfdt, static_cast<std::uint64_t>(sample_dur) * i);
        Bytes trun;
        be32(trun, 0x000301);  // data offset, sample duration, sample size
        be32(trun, 1);
        const std::size_t trun_size = 8 + 4 + 4 + 4 + 8;
        const std::size_t moof_size = 8 + (8 + 8) + 8 + (8 + 8) + (8 + 12) + trun_size;
        be32(trun, static_cast<std::uint32_t>(moof_size + 8));
        be32(trun, sample_dur);
        be32(trun, static_cast<std::uint32_t>(payload.size()));
        const Bytes moof = box("moof", cat({box("mfhd", mfhd), box("traf", cat({box("tfhd", tfhd), box("tfdt", tfdt), box("trun", trun)}))}));
        EXPECT(moof.size() == moof_size);
        out = cat({out, moof, box("mdat", payload)});
    }
    return out;
}

std::uint32_t u32(const Bytes& b, std::size_t at) {
    return (std::uint32_t{b[at]} << 24) | (std::uint32_t{b[at + 1]} << 16) | (std::uint32_t{b[at + 2]} << 8) | b[at + 3];
}
std::string tag(const Bytes& b, std::size_t at) { return std::string(b.begin() + at + 4, b.begin() + at + 8); }
}  // namespace fmp4

void test_mp4_mux() {
    using namespace fmp4;
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "dlcore_mp4mux_test";
    fs::remove_all(dir);
    fs::create_directories(dir);

    // Video: 2 fragments of 1 s (timescale 1000). Audio: 3 fragments of 0.5 s (48 kHz).
    const Bytes video = stream(true, 1000, 1000, 2, 0x10);
    const Bytes audio = stream(false, 48000, 24000, 3, 0x40);
    // Both streams side by side in one file, as a YouTube split download's part file.
    const fs::path part = dir / "both.part";
    {
        std::ofstream f(part, std::ios::binary);
        f.write(reinterpret_cast<const char*>(video.data()), static_cast<std::streamsize>(video.size()));
        f.write(reinterpret_cast<const char*>(audio.data()), static_cast<std::streamsize>(audio.size()));
    }
    const fs::path out_path = dir / "out.mp4";
    const auto muxed = dlcore::protocols::mp4mux::mux(
        {part, 0, video.size()}, {part, video.size(), audio.size()}, out_path);
    EXPECT(muxed.is_ok());
    if (!muxed) std::cerr << muxed.error() << '\n';

    Bytes out;
    {
        std::ifstream f(out_path, std::ios::binary);
        out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    // Top level: ftyp, moov, then five moof+mdat pairs interleaved by time (ties to video).
    std::vector<std::string> top;
    std::vector<std::size_t> at;
    for (std::size_t pos = 0; pos + 8 <= out.size();) {
        top.push_back(tag(out, pos));
        at.push_back(pos);
        const std::uint32_t size = u32(out, pos);
        if (size < 8) break;
        pos += size;
    }
    const std::vector<std::string> want_top{"ftyp", "moov", "moof", "mdat", "moof", "mdat", "moof",
                                            "mdat", "moof", "mdat", "moof", "mdat"};
    EXPECT(top == want_top);
    if (top != want_top) return;

    const std::size_t moov = at[1];
    const std::size_t moov_end = moov + u32(out, moov);
    // Track ids 1 and 2 in the two tkhd and trex boxes; mvhd's next_track_ID is 3.
    std::vector<std::uint32_t> tkhd_ids;
    std::vector<std::uint32_t> trex_ids;
    std::uint32_t mehd_duration = 0;
    for (std::size_t pos = moov + 8; pos < moov_end;) {
        const std::uint32_t size = u32(out, pos);
        if (tag(out, pos) == "mvhd") EXPECT(u32(out, pos + size - 4) == 3);
        if (tag(out, pos) == "trak") tkhd_ids.push_back(u32(out, pos + 8 + 8 + 12));
        if (tag(out, pos) == "mvex") {
            for (std::size_t q = pos + 8; q < pos + size;) {
                if (tag(out, q) == "trex") trex_ids.push_back(u32(out, q + 12));
                if (tag(out, q) == "mehd") mehd_duration = u32(out, q + 12);
                q += u32(out, q);
            }
        }
        pos += size;
    }
    EXPECT((tkhd_ids == std::vector<std::uint32_t>{1, 2}));
    EXPECT((trex_ids == std::vector<std::uint32_t>{1, 2}));
    EXPECT(mehd_duration == 2000);  // the longer stream: 2 s of video at movie timescale 1000

    // Fragments: sequence 1..5, tracks V A A V A, each mdat carrying its input payload.
    const std::vector<std::uint32_t> want_tracks{1, 2, 2, 1, 2};
    const std::vector<std::uint8_t> want_fill{0x10, 0x40, 0x41, 0x11, 0x42};
    for (std::size_t k = 0; k < 5; ++k) {
        const std::size_t moof = at[2 + 2 * k];
        const std::size_t mdat = at[3 + 2 * k];
        EXPECT(u32(out, moof + 8 + 12) == k + 1);               // mfhd sequence
        EXPECT(u32(out, moof + 8 + 16 + 8 + 12) == want_tracks[k]);  // traf/tfhd track id
        EXPECT(out[mdat + 8] == want_fill[k]);
        EXPECT(out[mdat + u32(out, mdat) - 1] == want_fill[k]);
    }

    // A stream without mvex is not fragmented, and the partial output is removed.
    const Bytes flat = stream(true, 1000, 1000, 1, 0x10, false);
    const fs::path flat_path = dir / "flat.mp4";
    {
        std::ofstream f(flat_path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(flat.data()), static_cast<std::streamsize>(flat.size()));
    }
    const fs::path bad_out = dir / "bad.mp4";
    const auto bad = dlcore::protocols::mp4mux::mux(
        {flat_path, 0, flat.size()}, {part, video.size(), audio.size()}, bad_out);
    EXPECT(!bad.is_ok());
    if (!bad) EXPECT(bad.error() == "mp4 mux: input is not fragmented");
    EXPECT(!fs::exists(bad_out));

    // Swapped inputs: the "video" input must hold a video track.
    const auto swapped = dlcore::protocols::mp4mux::mux(
        {part, video.size(), audio.size()}, {part, 0, video.size()}, bad_out);
    EXPECT(!swapped.is_ok());
    // A region running past the end of the file is refused.
    const auto too_long = dlcore::protocols::mp4mux::mux(
        {part, 0, video.size()}, {part, video.size(), audio.size() + 1}, bad_out);
    EXPECT(!too_long.is_ok());

    std::error_code ec;
    fs::remove_all(dir, ec);
}

int main() {
    test_ipc_endpoint_file();
    test_crypto_vectors();
    test_checksum_parsers();
    test_util_and_headers();
    test_segments_and_mirrors();
    test_schedule_and_json();
    test_rate_limiter_cancel();
    test_protocols_parsers();
    test_sites_and_torrent_parsers();
    test_github_repo_urls();
    test_github_repo_resolution();
    test_github_archive_download();
    test_mp4_mux();

    if (g_failures > 0) {
        std::cerr << g_failures << " unit test assertions failed.\n";
        return 1;
    }
    std::cout << "All unit_core tests passed.\n";
    return 0;
}
