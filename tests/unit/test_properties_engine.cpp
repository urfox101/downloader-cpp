// Behavioural tests for the download engine, the Manager and the IPC server, driven through a
// scripted in-memory IHttpClient (no network). They cover defects that the property suites could
// only describe: a server that sends no bytes, a server that lies about ranges, a pause during a
// failing request, site resolvers bypassing the proxy, header injection through try_add, concurrent
// adds, hostile names reaching Manager::remove, and an idle IPC client. All state lives in temporary
// directories; nothing reads or writes the user's settings, queue or download folder.
#include "proptest.hpp"

#include "dlcore/engine.hpp"
#include "dlcore/http_client.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/protocols/sites.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"

#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace dlcore;
using pt::Rng;
using Clock = std::chrono::steady_clock;

namespace {

// ------------------------------------------------------------------ fake server ---

class MemStream final : public IHttpStream {
public:
    explicit MemStream(std::string data) : data_(std::move(data)) {}
    Result<std::size_t> read(std::span<std::uint8_t> buf, std::stop_token) override {
        const std::size_t n = std::min(buf.size(), data_.size() - pos_);
        std::memcpy(buf.data(), data_.data() + pos_, n);
        pos_ += n;
        return Result<std::size_t>::ok(n);
    }

private:
    std::string data_;
    std::size_t pos_{0};
};

HttpResponse make_response(std::uint16_t status, HeaderList headers, std::string body) {
    HttpResponse r;
    r.status_code = status;
    r.reason_phrase = status < 300 ? "OK" : "Error";
    r.final_url = "http://fake.test/file.bin";
    r.headers = std::move(headers);
    r.content_length = body.size();
    r.body = std::make_unique<MemStream>(std::move(body));
    return r;
}

// A scripted client: `handler` answers each request; every request is recorded.
class FakeHttp final : public IHttpClient {
public:
    using Handler = std::function<Result<HttpResponse>(const HttpRequest&, std::stop_token)>;
    explicit FakeHttp(Handler h) : handler_(std::move(h)) {}

    Result<HttpResponse> send(const HttpRequest& req, std::stop_token stop) override {
        {
            std::lock_guard lock(mu_);
            requests_.push_back(req);
        }
        return handler_(req, stop);
    }
    std::vector<HttpRequest> requests() const {
        std::lock_guard lock(mu_);
        return requests_;
    }

private:
    Handler handler_;
    mutable std::mutex mu_;
    std::vector<HttpRequest> requests_;
};

std::string payload(std::size_t n) {
    std::string s(n, '\0');
    for (std::size_t i = 0; i < n; ++i) s[i] = static_cast<char>((i * 31 + 7) % 251);
    return s;
}

// "bytes=a-b" -> (a, b)
std::optional<std::pair<std::uint64_t, std::uint64_t>> requested_range(const HttpRequest& req) {
    if (!req.range || !req.range->starts_with("bytes=")) return std::nullopt;
    const std::string spec = req.range->substr(6);
    const auto dash = spec.find('-');
    if (dash == std::string::npos) return std::nullopt;
    return std::make_pair(std::stoull(spec.substr(0, dash)), std::stoull(spec.substr(dash + 1)));
}

std::string content_range(std::uint64_t a, std::uint64_t b, std::uint64_t total) {
    return "bytes " + std::to_string(a) + "-" + std::to_string(b) + "/" + std::to_string(total);
}

std::string read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

struct Run {
    Outcome outcome{Outcome::Failed};
    Task task;
};

Run run_task(const std::filesystem::path& dir, std::shared_ptr<FakeHttp> http, std::uint32_t connections,
             std::uint32_t retries = 1, std::string url = "http://fake.test/file.bin", std::string proxy = {}) {
    Run r;
    r.task.id = 1;
    r.task.url = std::move(url);
    r.task.dir = dir;
    r.task.connections = connections;
    std::mutex mu;
    EngineCtx ctx;
    ctx.http = std::move(http);
    ctx.retries = retries;
    ctx.auto_verify = false;
    ctx.proxy = std::move(proxy);
    r.outcome = download_task(r.task, mu, ctx);
    return r;
}

// --------------------------------------------------------------------- engine ---

// REGRESSION (engine.cpp worker read loop): a ranged response with a correct 206 and an empty body
// made the read return 0 with no error; the worker released the segment and claimed it again at
// once, re-requesting forever in a tight loop (no backoff, no retry count). An early end of the
// body is now a failed read: retried with backoff, and an error after `retries` attempts. Run in a
// child process so a regression fails on the timeout instead of hanging the suite.
void test_zero_byte_ranged_response(const std::filesystem::path& tmp) {
    constexpr std::uint64_t kTotal = 1000;
    auto http = std::make_shared<FakeHttp>([](const HttpRequest& req, std::stop_token) -> Result<HttpResponse> {
        const auto rr = requested_range(req);
        if (!rr) return Result<HttpResponse>::ok(make_response(200, {}, payload(kTotal)));
        if (rr->first == 0 && rr->second == 0) {
            return Result<HttpResponse>::ok(make_response(206, {{"content-range", content_range(0, 0, kTotal)}}, payload(1)));
        }
        return Result<HttpResponse>::ok(make_response(206, {{"content-range", content_range(rr->first, rr->second, kTotal)}}, ""));
    });
    const auto t0 = Clock::now();
    const Run r = run_task(tmp / "zero", http, 1, 1);
    PT_CHECK_MSG(r.outcome == Outcome::Failed && r.task.status == Status::Error, "a server that sends no bytes did not fail the task");
    PT_CHECK_MSG(r.task.error && r.task.error->find("connection closed") != std::string::npos, "error: " << r.task.error.value_or("<none>"));
    PT_CHECK_MSG(http->requests().size() <= 4, "requests: " << http->requests().size() << " (expected probe + 1 + retries)");
    PT_CHECK(Clock::now() - t0 < std::chrono::seconds(15));
}

// REGRESSION (same loop, server without Range support): when the body ended early, the request was
// repeated without a Range header, so the new body (which starts at byte 0) was written at the
// offset where the old one stopped, corrupting the file. The retry now restarts at byte 0.
void test_no_range_early_eof_restarts(const std::filesystem::path& tmp) {
    constexpr std::size_t kTotal = 5000;
    std::atomic<int> gets{0};
    auto http = std::make_shared<FakeHttp>([&](const HttpRequest& req, std::stop_token) -> Result<HttpResponse> {
        // Range is ignored: always 200 with the full length announced.
        if (req.range && *req.range == "bytes=0-0") return Result<HttpResponse>::ok(make_response(200, {}, payload(kTotal)));
        auto resp = make_response(200, {}, gets.fetch_add(1) == 0 ? payload(kTotal).substr(0, 1800) : payload(kTotal));
        resp.content_length = kTotal;
        return Result<HttpResponse>::ok(std::move(resp));
    });
    const auto dir = tmp / "norange";
    const Run r = run_task(dir, http, 4, 1);
    PT_CHECK_MSG(r.outcome == Outcome::Completed, "outcome " << static_cast<int>(r.outcome) << " " << r.task.error.value_or(""));
    const std::string got = read_file(r.task.final_path());
    PT_CHECK_MSG(got == payload(kTotal), "file differs from the payload (" << got.size() << " bytes)");
}

// REGRESSION (engine.cpp worker): a 206 response was accepted on its status alone and its body
// written at the requested offset, so a server answering every range with the start of the file
// (or with a different file) produced a corrupt download that was then published. The
// Content-Range of each ranged response must now start at the requested offset, end inside the
// segment, and name the probed total; a shorter range than requested is legal and continued.
void test_lying_content_range(const std::filesystem::path& tmp) {
    constexpr std::uint64_t kTotal = 600 * 1024;  // two segments at kMinSplitBytes = 256 KiB
    const std::string data = payload(kTotal);
    enum class Lie { StartAtZero, OtherTotal, BeyondRequest, None, ShortRanges };
    for (const Lie lie : {Lie::StartAtZero, Lie::OtherTotal, Lie::BeyondRequest, Lie::None, Lie::ShortRanges}) {
        auto http = std::make_shared<FakeHttp>([&, lie](const HttpRequest& req, std::stop_token) -> Result<HttpResponse> {
            const auto rr = requested_range(req);
            if (!rr) return Result<HttpResponse>::ok(make_response(200, {}, data));
            std::uint64_t a = rr->first;
            std::uint64_t b = rr->second;
            std::uint64_t total = kTotal;
            if (!(a == 0 && b == 0)) {
                switch (lie) {
                    case Lie::StartAtZero: a = 0; break;
                    case Lie::OtherTotal: total = kTotal + 1; break;
                    case Lie::BeyondRequest: b = kTotal - 1; break;
                    case Lie::ShortRanges: b = std::min(b, a + 100 * 1024 - 1); break;
                    case Lie::None: break;
                }
            }
            const std::uint64_t send_to = std::min<std::uint64_t>(b, kTotal - 1);
            return Result<HttpResponse>::ok(make_response(206, {{"content-range", content_range(a, b, total)}}, data.substr(a, send_to - a + 1)));
        });
        const auto dir = tmp / ("lie" + std::to_string(static_cast<int>(lie)));
        const Run r = run_task(dir, http, 2, 0);
        if (lie == Lie::None || lie == Lie::ShortRanges) {
            PT_CHECK_MSG(r.outcome == Outcome::Completed, "honest server failed: " << r.task.error.value_or(""));
            PT_CHECK_MSG(read_file(r.task.final_path()) == data, "honest server: content differs");
        } else {
            PT_CHECK_MSG(r.outcome == Outcome::Failed, "lie " << static_cast<int>(lie) << " was not detected");
            PT_CHECK_MSG(!std::filesystem::exists(r.task.final_path()), "a corrupt file was published");
            const std::string want = lie == Lie::OtherTotal ? "the file changed on the server" : "Content-Range";
            PT_CHECK_MSG(r.task.error && r.task.error->find(want) != std::string::npos, "error: " << r.task.error.value_or("<none>"));
        }
    }
}

// REGRESSION (engine.cpp probe loop and site resolvers): pause() sets Paused and stops the run,
// but a probe or resolver request cut short by the stop failed with an error that is not
// "mirror-worthy" ("cancelled", or an HTTP error that arrives just then), and that path set
// Status::Error, overwriting the user's pause. A failure after a stop now ends as Paused.
void test_pause_during_failing_probe(const std::filesystem::path& tmp) {
    struct Case { const char* url; bool http_error; };
    for (const Case c : {Case{"http://fake.test/file.bin", false}, Case{"http://fake.test/file.bin", true},
                         Case{"https://www.youtube.com/watch?v=dQw4w9WgXcQ", false}, Case{"https://x.com/user/status/1234567890123456789", false},
                         Case{"https://www.facebook.com/reel/987654321098765", true}, Case{"https://www.threads.com/share/FZLzDUZXL", false}}) {
        auto http = std::make_shared<FakeHttp>([c](const HttpRequest&, std::stop_token stop) -> Result<HttpResponse> {
            const auto t0 = Clock::now();
            while (!stop.stop_requested() && Clock::now() - t0 < std::chrono::seconds(10)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (c.http_error) return Result<HttpResponse>::ok(make_response(403, {}, ""));
            return Result<HttpResponse>::err("cancelled");
        });
        Task task;
        task.id = 1;
        task.url = c.url;
        task.dir = tmp / "pause";
        std::mutex mu;
        std::stop_source ss;
        EngineCtx ctx;
        ctx.http = http;
        ctx.retries = 0;
        ctx.auto_verify = false;
        ctx.stop = ss.get_token();
        Outcome out = Outcome::Completed;
        std::thread t([&] { out = download_task(task, mu, ctx); });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        {
            // What Manager::pause does.
            std::lock_guard lock(mu);
            ss.request_stop();
            task.status = Status::Paused;
        }
        t.join();
        std::lock_guard lock(mu);
        PT_CHECK_MSG(out == Outcome::Paused && task.status == Status::Paused,
                     c.url << (c.http_error ? " (http error)" : " (cancelled)") << ": outcome " << static_cast<int>(out) << ", status "
                           << static_cast<int>(task.status) << ", error " << task.error.value_or(""));
    }
}

// REGRESSION (sites.cpp resolve_youtube / resolve_x / resolve_facebook_reel): the resolvers built
// their own requests without req.proxy, so with a proxy configured the site lookups went out
// directly (a leak of the user's address and a failure where only the proxy has access). The
// GitHub resolver and the download itself already used it. Every request now carries the proxy.
void test_resolvers_use_proxy(const std::filesystem::path& tmp) {
    const std::string proxy = "http://proxy.test:3128";
    for (const char* url : {"https://www.youtube.com/watch?v=dQw4w9WgXcQ", "https://x.com/user/status/1234567890123456789",
                            "https://www.facebook.com/reel/987654321098765", "https://www.threads.com/share/FZLzDUZXL", "http://fake.test/file.bin"}) {
        auto http = std::make_shared<FakeHttp>([](const HttpRequest&, std::stop_token) -> Result<HttpResponse> {
            return Result<HttpResponse>::ok(make_response(500, {}, ""));
        });
        (void)run_task(tmp / "proxy", http, 1, 0, url, proxy);
        const auto reqs = http->requests();
        PT_CHECK_MSG(!reqs.empty(), url << ": no request made");
        for (const auto& q : reqs) {
            PT_CHECK_MSG(q.proxy && *q.proxy == proxy, url << ": request to " << q.url << " bypassed the proxy");
        }
    }
}

// -------------------------------------------------------------------- Threads ---

std::string threads_versions(const std::string& name) {
    return R"("video_versions":[{"height":360,"type":103,"url":"https://cdn.test/)" + name + R"(-360.mp4","width":640},)"
           R"({"height":720,"type":101,"url":"https:\/\/cdn.test\/)" + name + R"(-720.mp4?a=1\u0026b=2","width":1280},)"
           R"({"height":2000,"type":102,"url":"http://cdn.test/)" + name + R"(-plain.mp4","width":4000}])";
}

std::string threads_script(const std::string& json) {
    return R"(<script type="application/json" nonce="n" data-sjs>)" + json + "</script>";
}

// A post page trimmed from a real one (2026-12): a related post's video comes before the
// post's own data, and other scripts name the post without its media.
std::string threads_page(const std::string& post_fields) {
    return "<html>" + threads_script(R"({"params":{"code":"DhKuwcyAiRk"}})") +
           threads_script(R"({"relatedPosts":[{"post":{"code":"DhIVr2MjQnC",)" + threads_versions("related") +
                          R"(,"parent":{"code":"DhKuwcyAiRk"}}}]})") +
           threads_script(R"({"require":[["x",[{"data":{"media":{"code":"DhKuwcyAiRk",)" + post_fields + "}}}]]]}") + "</html>";
}

constexpr const char* kThreadsPost = "https://www.threads.com/@goosetria/post/DhKuwcyAiRk";

Result<protocols::sites::ThreadsResolved> resolve_threads_page(
    std::string body, std::string final_url = std::string(kThreadsPost) + "?xmt=AQG0", const char* url = "https://www.threads.com/share/FZLzDUZXL") {
    FakeHttp http([&](const HttpRequest&, std::stop_token) -> Result<HttpResponse> {
        auto resp = make_response(200, {}, body);
        resp.final_url = final_url;
        return Result<HttpResponse>::ok(std::move(resp));
    });
    auto r = protocols::sites::resolve_threads(http, url);
    for (const auto& q : http.requests()) {
        // Threads leaves the post data out of the page without both of these.
        auto has = [&](std::string_view name, std::string_view value) {
            return std::any_of(q.headers.begin(), q.headers.end(), [&](const auto& h) { return h.first == name && h.second.find(value) != std::string::npos; });
        };
        PT_CHECK(has("Accept", "text/html") && has("Sec-Fetch-Mode", "navigate"));
    }
    return r;
}

// Only the linked post's media counts: its own video, its carousel, then the post it quotes.
void test_threads_post_video() {
    const auto own = resolve_threads_page(threads_page(threads_versions("own") + R"(,"carousel_media":null,"caption":{"text":"First line.\nSecond"})"));
    PT_CHECK_MSG(own.is_ok(), (own ? std::string() : own.error()));
    if (own) {
        PT_CHECK_MSG(own.value().url == "https://cdn.test/own-720.mp4?a=1&b=2", own.value().url);
        PT_CHECK(own.value().height == 720 && own.value().video_count == 1);
        PT_CHECK_MSG(own.value().title == "First line", own.value().title.value_or("<none>"));
    }

    const std::string carousel = R"("video_versions":null,"caption":null,"carousel_media":[{"code":"A","video_versions":null},{"code":"B",)" +
                                 threads_versions("second") + R"(},{"code":"C",)" + threads_versions("third") + "}]";
    const auto album = resolve_threads_page(threads_page(carousel));
    PT_CHECK(album.is_ok() && album.value().url == "https://cdn.test/second-720.mp4?a=1&b=2" && album.value().video_count == 2);
    PT_CHECK(album.is_ok() && album.value().title == "threads_DhKuwcyAiRk");

    const std::string share = R"("text_post_app_info":{"share_info":{"quoted_attachment_post":null,"quoted_post":{"code":"Q",)" + threads_versions("quoted") + "}}}";
    const auto quoted = resolve_threads_page(threads_page(R"("video_versions":null,)" + share));
    PT_CHECK(quoted.is_ok() && quoted.value().url == "https://cdn.test/quoted-720.mp4?a=1&b=2");
    const auto both = resolve_threads_page(threads_page(threads_versions("own") + "," + share));
    PT_CHECK(both.is_ok() && both.value().url == "https://cdn.test/own-720.mp4?a=1&b=2" && both.value().video_count == 1);

    // A long caption is cut between characters, not inside one.
    std::string cjk;
    for (int i = 0; i < 40; ++i) cjk += "\xE4\xB8\xAD";
    const auto cut = resolve_threads_page(threads_page(threads_versions("own") + R"(,"caption":{"text":")" + cjk + R"("})"));
    PT_CHECK(cut.is_ok() && cut.value().title == cjk.substr(0, 78));
}

// REGRESSION (sites.cpp resolve_threads): a threads.net link was requested as it is; its
// redirect to www.threads.com is cross-origin, which drops the headers the page depends on.
void test_threads_asks_canonical_url() {
    struct Case { const char* url; const char* want; };
    for (const Case c : {Case{"https://www.threads.net/t/DhKuwcyAiRk", "https://www.threads.com/t/DhKuwcyAiRk"},
                         Case{"http://threads.com/share/FZLzDUZXL/?x=1#y", "https://www.threads.com/share/FZLzDUZXL"},
                         Case{"https://www.threads.com/@goosetria/post/DhKuwcyAiRk/media?xmt=AQG0", kThreadsPost}}) {
        FakeHttp http([](const HttpRequest&, std::stop_token) { return Result<HttpResponse>::ok(make_response(500, {}, "")); });
        const auto r = protocols::sites::resolve_threads(http, c.url);
        PT_CHECK(!r && r.error() == "threads: HTTP 500");
        const auto reqs = http.requests();
        PT_CHECK_MSG(reqs.size() == 1 && reqs.front().url == c.want, c.url << " -> " << (reqs.empty() ? "" : reqs.front().url));
    }
}

void test_threads_failures() {
    struct Case { std::string body; std::string final_url; const char* want; };
    const std::string good = threads_page(threads_versions("own"));
    for (const auto& c : {
             Case{threads_page(R"("video_versions":null,"carousel_media":null)"), kThreadsPost, "threads: post has no video"},
             Case{threads_page(R"("video_versions":"x","carousel_media":{"a":1},"text_post_app_info":[])"), kThreadsPost, "threads: post has no video"},
             Case{good, "https://www.threads.com/?error=invalid_post", "threads: post not found"},
             Case{good, "https://www.threads.com/share/FZLzDUZXL", "threads: post not found"},
             Case{good, "https://evil.example/@goosetria/post/DhKuwcyAiRk", "threads: post not found"},
             Case{"<html></html>", kThreadsPost, "threads: the page has no post data"},
             Case{threads_script(R"({"code":"DhKuwcyAiRk","video_versions":[)"), kThreadsPost, "threads: the page has no post data"},
             Case{R"(<script type="application/json">{"code":"DhKuwcyAiRk","video_versions":[]})", kThreadsPost, "threads: the page has no post data"},
         }) {
        const auto r = resolve_threads_page(c.body, c.final_url);
        PT_CHECK_MSG(!r && r.error().starts_with(c.want), c.want << " -> " << (r ? r.value().url : r.error()));
    }
}

// The whole download: the page, then the MP4, named after the caption. The page's cookie is
// not sent to the CDN.
void test_threads_download(const std::filesystem::path& tmp) {
    const std::string data = payload(3000);
    auto http = std::make_shared<FakeHttp>([&](const HttpRequest& req, std::stop_token) -> Result<HttpResponse> {
        const bool page = req.url == "https://www.threads.com/share/FZLzDUZXL";
        PT_CHECK_MSG(req.cookie.has_value() == page, "cookie on " << req.url);
        if (!page && !req.url.starts_with("https://cdn.test/own-720.mp4")) return Result<HttpResponse>::ok(make_response(404, {}, ""));
        auto resp = make_response(200, {}, page ? threads_page(threads_versions("own") + R"(,"caption":{"text":"My clip"})") : data);
        resp.final_url = page ? kThreadsPost : req.url;
        return Result<HttpResponse>::ok(std::move(resp));
    });
    Task task;
    task.id = 1;
    task.url = "https://www.threads.com/share/FZLzDUZXL";
    task.cookie = "sessionid=secret";
    task.dir = tmp / "threads";
    task.connections = 1;
    std::filesystem::create_directories(task.dir);
    std::mutex mu;
    EngineCtx ctx;
    ctx.http = http;
    ctx.retries = 0;
    ctx.auto_verify = false;
    const auto out = download_task(task, mu, ctx);
    PT_CHECK_MSG(out == Outcome::Completed, task.error.value_or(""));
    PT_CHECK(task.final_path().filename() == "My clip.mp4" && task.category == Category::Video);
    PT_CHECK(read_file(task.final_path()) == data);
    PT_CHECK(std::find(task.log.begin(), task.log.end(), "Threads: 720p MP4") != task.log.end());
}

// ------------------------------------------------------------------------ X ---

// The syndication response for an X ad (x.com/DeemosTech/status/2120192217482690735, saved
// 2026-12), trimmed: no mediaDetails; the video is only in the unified card, a JSON document
// inside the string binding_values.unified_card.string_value.
constexpr std::string_view kXAdTweet = R"json({"__typename":"Tweet","id_str":"2120192217482690735","text":"\ud83d\ude80 Introducing HYPER3D Rigging.\n\nRigging, now prompt-editable.\n","user":{"name":"Hyper3D by Deemos","screen_name":"DeemosTech"},"card":{"name":"unified_card","url":"card://2120192212990566403","binding_values":{"unified_card":{"string_value":"{\"type\":\"video_website\",\"component_objects\":{\"details_1\":{\"type\":\"details\",\"data\":{\"title\":{\"content\":\"\\u200b\",\"is_rtl\":false},\"subtitle\":{\"content\":\"hyper3d.ai\",\"is_rtl\":false},\"destination\":\"browser_with_docked_media_1\"}},\"media_1\":{\"type\":\"media\",\"data\":{\"id\":\"13_2119791624872189952\",\"destination\":\"browser_with_docked_media_1\"}}},\"destination_objects\":{\"browser_with_docked_media_1\":{\"type\":\"browser_with_docked_media\",\"data\":{\"url_data\":{\"url\":\"https://hyper3d.ai\",\"vanity\":\"hyper3d.ai\"},\"media_id\":\"13_2119791624872189952\"}}},\"components\":[\"media_1\",\"details_1\"],\"media_entities\":{\"13_2119791624872189952\":{\"id_str\":\"2119791624872189952\",\"type\":\"video\",\"media_key\":\"13_2119791624872189952\",\"original_info\":{\"width\":1920,\"height\":1080},\"video_info\":{\"aspect_ratio\":[16,9],\"duration_millis\":26333,\"variants\":[{\"bitrate\":256000,\"content_type\":\"video/mp4\",\"url\":\"https://video.twimg.com/amplify_video/2119791624872189952/vid/avc1/480x270/Af0ADz5sIGuvLR6X.mp4\"},{\"bitrate\":10368000,\"content_type\":\"video/mp4\",\"url\":\"https://video.twimg.com/amplify_video/2119791624872189952/vid/avc1/1920x1080/U5lmsRTulgqwPWGk.mp4\"},{\"content_type\":\"application/x-mpegURL\",\"url\":\"https://video.twimg.com/amplify_video/2119791624872189952/pl/yWwQUSWk2YyJCYKL.m3u8?v=cfc\"},{\"bitrate\":832000,\"content_type\":\"video/mp4\",\"url\":\"https://video.twimg.com/amplify_video/2119791624872189952/vid/avc1/640x360/tpLC0Pqs-5QkOjyr.mp4\"},{\"bitrate\":2176000,\"content_type\":\"video/mp4\",\"url\":\"https://video.twimg.com/amplify_video/2119791624872189952/vid/avc1/1280x720/xr0U3XQ7kITyzwNm.mp4\"}]}}}}","type":"STRING"},"card_url":{"scribe_key":"card_url","string_value":"https://twitter.com","type":"STRING"}}}})json";

// A card whose unified_card string holds `doc` (a JSON document, escaped here).
std::string x_card(std::string_view doc) {
    json::Object unified;
    unified["string_value"] = std::string(doc);
    unified["type"] = std::string("STRING");
    json::Object bindings;
    bindings["unified_card"] = json::Value(std::move(unified));
    json::Object card;
    card["name"] = std::string("unified_card");
    card["binding_values"] = json::Value(std::move(bindings));
    return json::dump_compact(json::Value(std::move(card)));
}

Result<protocols::sites::XResolved> resolve_x_body(std::string body) {
    auto http = std::make_shared<FakeHttp>([body](const HttpRequest&, std::stop_token) -> Result<HttpResponse> {
        return Result<HttpResponse>::ok(make_response(200, {}, body));
    });
    return protocols::sites::resolve_x(*http, "https://x.com/someone/status/1234567890123456789");
}

std::vector<std::string> x_labels(const protocols::sites::XResolved& x) {
    std::vector<std::string> out;
    for (const auto& v : x.variants) out.push_back(v.label);
    return out;
}

// REGRESSION (sites.cpp resolve_x): an ad or promoted post has no mediaDetails; its video is
// in the unified card, which was never read, so the post failed with "tweet has no video".
// Every variant is now returned, best first, with a label from the frame size in its URL.
void test_x_unified_card_variants() {
    const auto x = resolve_x_body(std::string(kXAdTweet));
    PT_CHECK_MSG(x.is_ok(), (x ? std::string() : x.error()));
    if (!x) return;
    const std::vector<std::string> want{"1080p", "720p", "360p", "270p", "HLS"};
    PT_CHECK_MSG(x_labels(x.value()) == want, "labels differ");
    const auto& v = x.value().variants;
    PT_CHECK(v.front().url == "https://video.twimg.com/amplify_video/2119791624872189952/vid/avc1/1920x1080/U5lmsRTulgqwPWGk.mp4");
    PT_CHECK(v.front().bitrate == 10368000 && v[1].bitrate == 2176000 && v[2].bitrate == 832000 && v[3].bitrate == 256000);
    PT_CHECK(v.back().is_hls && v.back().url.ends_with(".m3u8?v=cfc") && v.back().bitrate == 0);
    PT_CHECK(x.value().url == v.front().url && x.value().bitrate == 10368000 && !x.value().is_hls);
    PT_CHECK(x.value().title && x.value().title->find("Introducing HYPER3D Rigging") != std::string::npos);
}

// The search order: the tweet's mediaDetails, then its card, then the quoted tweet's
// mediaDetails, then the quoted tweet's card. In a card, "components" order wins over the
// key order of media_entities, a vertical frame is labelled by its shorter side, and an MP4
// without a bitrate sorts after those with one.
void test_x_quoted_tweet_card() {
    const std::string doc = R"({"components":["m_z","m_a"],"component_objects":{)"
        R"("m_a":{"type":"media","data":{"id":"key_a"}},"m_z":{"type":"media","data":{"id":"key_z"}}},)"
        R"("media_entities":{"key_a":{"type":"video","video_info":{"variants":[)"
        R"({"bitrate":100,"content_type":"video/mp4","url":"https://video.twimg.com/a/vid/640x360/a.mp4"}]}},)"
        R"("key_z":{"type":"video","video_info":{"variants":[)"
        R"({"content_type":"video/mp4","url":"https://video.twimg.com/z/vid/320x568/c.mp4"},)"
        R"({"content_type":"application/x-mpegURL","url":"https://video.twimg.com/z/pl/z.m3u8"},)"
        R"({"bitrate":950000,"content_type":"video/mp4","url":"https://video.twimg.com/z/vid/720x1280/b.mp4"}]}}}})";
    const std::string media_details =
        R"("mediaDetails":[{"type":"video","video_info":{"variants":[{"bitrate":5,"content_type":"video/mp4","url":"https://video.twimg.com/md/vid/1280x720/m.mp4"}]}}])";

    const auto quoted = resolve_x_body(R"({"text":"Look","quoted_tweet":{"text":"inner","card":)" + x_card(doc) + "}}");
    PT_CHECK_MSG(quoted.is_ok(), (quoted ? std::string() : quoted.error()));
    if (!quoted) return;
    PT_CHECK_MSG((x_labels(quoted.value()) == std::vector<std::string>{"720p", "320p", "HLS"}), "quoted card labels/order");
    PT_CHECK(quoted.value().url == "https://video.twimg.com/z/vid/720x1280/b.mp4");
    PT_CHECK(quoted.value().title == "Look");

    // The tweet's own card comes before the quoted tweet's mediaDetails.
    const auto own_card = resolve_x_body(R"({"card":)" + x_card(doc) + R"(,"quoted_tweet":{)" + media_details + "}}");
    PT_CHECK(own_card.is_ok() && own_card.value().url == "https://video.twimg.com/z/vid/720x1280/b.mp4");
    // The tweet's mediaDetails come before its card.
    const auto own_media = resolve_x_body("{" + media_details + R"(,"card":)" + x_card(doc) + "}");
    PT_CHECK(own_media.is_ok() && own_media.value().url == "https://video.twimg.com/md/vid/1280x720/m.mp4");
    PT_CHECK(own_media.is_ok() && x_labels(own_media.value()) == std::vector<std::string>{"720p"});
    // The quoted tweet's mediaDetails come before its card.
    const auto quoted_media = resolve_x_body(R"({"quoted_tweet":{)" + media_details + R"(,"card":)" + x_card(doc) + "}}");
    PT_CHECK(quoted_media.is_ok() && quoted_media.value().url == "https://video.twimg.com/md/vid/1280x720/m.mp4");
}

// A card is built by the advertiser: media from anywhere but https://*.twimg.com is ignored.
void test_x_card_untrusted_host_rejected() {
    auto card_with = [](std::initializer_list<std::string_view> urls) {
        std::string vars;
        for (const auto u : urls) {
            if (!vars.empty()) vars += ",";
            vars += R"({"bitrate":1000,"content_type":"video/mp4","url":")" + std::string(u) + R"("})";
        }
        return R"({"media_entities":{"k":{"type":"video","video_info":{"variants":[)" + vars + "]}}}}";
    };
    const auto bad = resolve_x_body(R"({"card":)" + x_card(card_with({
        "https://evil.example/vid/1920x1080/a.mp4", "http://video.twimg.com/vid/1280x720/b.mp4",
        "https://video.twimg.com.evil.example/vid/640x360/c.mp4", "https://user@video.twimg.com/d.mp4",
        "https://video.twimg.com:8443/e.mp4", "file:///C:/f.mp4"})) + "}");
    PT_CHECK_MSG(!bad && bad.error() == "x: tweet has no video", (bad ? bad.value().url : bad.error()));
    const auto mixed = resolve_x_body(R"({"card":)" + x_card(card_with({
        "https://evil.example/vid/1920x1080/a.mp4", "https://video.twimg.com/vid/1280x720/b.mp4"})) + "}");
    PT_CHECK(mixed.is_ok() && mixed.value().variants.size() == 1 &&
             mixed.value().url == "https://video.twimg.com/vid/1280x720/b.mp4");
}

// A card string that is not a JSON document, or a document of the wrong shape, is no video.
void test_x_card_invalid_json() {
    for (const std::string& card : {x_card("{not json"), x_card(""), x_card("[1,2]"),
                                   x_card(R"({"media_entities":[1]})"),
                                   x_card(R"({"media_entities":{"k":{"video_info":{"variants":"x"}}}})"),
                                   x_card(R"({"components":[7,{"a":1}],"component_objects":[],"media_entities":{"k":5}})"),
                                   std::string(R"({"binding_values":{"unified_card":{"string_value":42}}})"),
                                   std::string(R"({"binding_values":"x"})")}) {
        const auto x = resolve_x_body(R"({"text":"t","card":)" + card + "}");
        PT_CHECK_MSG(!x && x.error() == "x: tweet has no video", card << " -> " << (x ? x.value().url : x.error()));
    }
}

// X's GraphQL API as the resolver sees it: guest token, then the tweet. Anything else, the
// syndication API included, answers `syndication` (403 when empty, as since 2026-12).
struct XApi {
    std::string tweet;  // the body of TweetResultByRestId; empty: HTTP 404
    std::string guest = R"({"guest_token":"2134608080688337193"})";  // empty: HTTP 403
    std::string syndication{};

    std::shared_ptr<FakeHttp> http() const {
        return std::make_shared<FakeHttp>([api = *this](const HttpRequest& req, std::stop_token) -> Result<HttpResponse> {
            auto answer = [](const std::string& body, std::uint16_t status) {
                return Result<HttpResponse>::ok(body.empty() ? make_response(status, {}, "") : make_response(200, {}, body));
            };
            if (req.url == "https://api.x.com/1.1/guest/activate.json") return answer(api.guest, 403);
            if (req.url.starts_with("https://api.x.com/graphql/")) return answer(api.tweet, 404);
            return answer(api.syndication, 403);
        });
    }
};

constexpr const char* kXPost = "https://x.com/azakhary/status/2133998121222836352/video/1";

std::string x_graphql(const std::string& result) { return R"({"data":{"tweetResult":{"result":)" + result + "}}}"; }

// "extended_entities" of a post with one video, trimmed from a real answer (2026-12).
std::string x_entities(const std::string& name) {
    return R"("extended_entities":{"media":[{"type":"video","video_info":{"variants":[)"
           R"({"content_type":"application/x-mpegURL","url":"https://video.twimg.com/)" + name + R"(/pl/p.m3u8?tag=29"},)"
           R"({"bitrate":2176000,"content_type":"video/mp4","url":"https://video.twimg.com/)" + name + R"(/vid/avc1/1280x720/b.mp4?tag=29"},)"
           R"({"bitrate":10368000,"content_type":"video/mp4","url":"https://video.twimg.com/)" + name + R"(/vid/avc1/1920x1080/a.mp4?tag=29"}]}}]})";
}

// REGRESSION (sites.cpp resolve_x): the syndication API, the only source until 0.13.0, began to
// answer 403 for every post. The GraphQL API with a guest token now comes first.
void test_x_graphql_guest() {
    const auto http = XApi{x_graphql(R"({"__typename":"Tweet","legacy":{"full_text":"After the hands demo\nmore",)" +
                                     x_entities("own") + "}}")}.http();
    const auto x = protocols::sites::resolve_x(*http, kXPost);
    PT_CHECK_MSG(x.is_ok(), (x ? std::string() : x.error()));
    if (!x) return;
    PT_CHECK(x_labels(x.value()) == (std::vector<std::string>{"1080p", "720p", "HLS"}));
    PT_CHECK(x.value().url == "https://video.twimg.com/own/vid/avc1/1920x1080/a.mp4?tag=29");
    PT_CHECK(x.value().title == "After the hands demo");

    const auto reqs = http->requests();
    PT_CHECK_MSG(reqs.size() == 2, reqs.size() << " requests");
    if (reqs.size() != 2) return;
    PT_CHECK(reqs[0].method == "POST" && reqs[0].authorization && reqs[0].authorization->starts_with("Bearer "));
    PT_CHECK(reqs[1].method == "GET" && reqs[1].authorization == reqs[0].authorization);
    PT_CHECK(reqs[1].url.find("%22tweetId%22%3A%222133998121222836352%22") != std::string::npos);
    PT_CHECK(reqs[1].headers.size() == 1 && reqs[1].headers[0].first == "X-Guest-Token" &&
             reqs[1].headers[0].second == "2134608080688337193");
}

// The other places a GraphQL tweet keeps its video: the wrapper around a post with limited
// actions, an ad's card (binding_values is a key/value list here), a quoted post, a repost.
void test_x_graphql_shapes() {
    const std::string post = R"({"__typename":"Tweet","legacy":{"full_text":"t",)" + x_entities("v") + "}}";
    const std::string limited = R"({"__typename":"TweetWithVisibilityResults","tweet":)" + post + "}";
    const auto ad = json::parse(kXAdTweet);
    PT_CHECK(static_cast<bool>(ad));
    if (!ad) return;
    const auto* unified = ad.value->get("card")->get("binding_values")->get("unified_card");
    for (const std::string& result : {
             limited,
             R"({"legacy":{"full_text":"ad"},"card":{"legacy":{"binding_values":[{"key":"card_url","value":{"string_value":"u"}},)"
             R"({"key":"unified_card","value":)" + json::dump_compact(*unified) + "}]}}}",
             R"({"legacy":{"full_text":"q"},"quoted_status_result":{"result":)" + post + "}}",
             R"({"legacy":{"full_text":"q"},"quoted_status_result":{"result":)" + limited + "}}",
             R"({"legacy":{"full_text":"RT","retweeted_status_result":{"result":)" + post + "}}}"}) {
        const auto x = protocols::sites::resolve_x(*XApi{x_graphql(result)}.http(), kXPost);
        PT_CHECK_MSG(x && x.value().variants.front().label == "1080p", result << " -> " << (x ? x.value().url : x.error()));
    }
    const auto none = protocols::sites::resolve_x(*XApi{x_graphql(R"({"legacy":{"full_text":"words"}})")}.http(), kXPost);
    PT_CHECK_MSG(!none && none.error() == "x: tweet has no video", (none ? none.value().url : none.error()));
}

// When the GraphQL API fails, the syndication API is asked; when both fail, the error says why.
void test_x_graphql_failures() {
    const std::string bad_token = R"({"guest_token":"1\r\nX-Evil: 1"})";
    const std::string post = R"({"legacy":{)" + x_entities("v") + "}}";
    struct Case { XApi api; const char* reason; };
    for (Case c : {Case{XApi{x_graphql(post), ""}, "guest token: HTTP 403"},
                   Case{XApi{x_graphql(post), bad_token}, "guest token: unexpected response"},
                   Case{XApi{""}, "HTTP 404"},
                   Case{XApi{"<html>"}, "invalid JSON"},
                   Case{XApi{R"({"errors":[{"message":"x"}]})"}, "unexpected response"},
                   Case{XApi{R"({"data":{"tweetResult":{}}})"}, "post not found"},
                   Case{XApi{x_graphql("[]")}, "post withheld or deleted"},
                   Case{XApi{x_graphql(R"({"__typename":"TweetTombstone"})")}, "post withheld or deleted"},
                   Case{XApi{x_graphql(R"({"reason":"NsfwLoggedOut"})")}, "age-restricted post, X requires a login"},
                   Case{XApi{x_graphql(R"({"reason":"Protected"})")}, "protected account, X requires a login"}}) {
        const auto both = protocols::sites::resolve_x(*c.api.http(), kXPost);
        const std::string want = std::string("x: tweet is unavailable (") + c.reason + ")";
        PT_CHECK_MSG(!both && both.error() == want, want << " <> " << (both ? both.value().url : both.error()));

        c.api.syndication = std::string(kXAdTweet);
        const auto http = c.api.http();
        const auto x = protocols::sites::resolve_x(*http, kXPost);
        PT_CHECK_MSG(x && x.value().variants.front().label == "1080p", c.reason << " -> " << (x ? x.value().url : x.error()));
        PT_CHECK(http->requests().back().url.starts_with("https://cdn.syndication.twimg.com/tweet-result?id=2133998121222836352&token="));
    }
}

// Serves `data` as a server with Range support does.
Result<HttpResponse> serve_ranged(const HttpRequest& req, const std::string& data) {
    const auto rr = requested_range(req);
    if (!rr) return Result<HttpResponse>::ok(make_response(200, {}, data));
    const std::uint64_t end = std::min<std::uint64_t>(rr->second, data.size() - 1);
    return Result<HttpResponse>::ok(make_response(
        206, {{"content-range", content_range(rr->first, end, data.size())}}, data.substr(rr->first, end - rr->first + 1)));
}

// An X post whose video has 1080p, 720p and HLS variants, each served as `Mode` says.
struct XServer {
    enum class Mode { Ok, NotFound, BreaksMidway };
    Mode p1080 = Mode::Ok, p720 = Mode::Ok, hls = Mode::Ok;
    bool pause_on_1080p = false;  // the stop arrives while 1080p fails

    static constexpr std::string_view kApi =
        R"({"text":"Fallback clip","mediaDetails":[{"type":"video","video_info":{"variants":[)"
        R"({"bitrate":2176000,"content_type":"video/mp4","url":"https://video.twimg.com/v/vid/1280x720/b.mp4"},)"
        R"({"content_type":"application/x-mpegURL","url":"https://video.twimg.com/v/pl/c.m3u8"},)"
        R"({"bitrate":10368000,"content_type":"video/mp4","url":"https://video.twimg.com/v/vid/1920x1080/a.mp4"}]}}]})";
    const std::string big = payload(3000);   // 1080p
    const std::string small = std::string(1000, 'B');  // 720p
    const std::string playlist = "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nv.m3u8\n";
};

struct XRun {
    Outcome outcome{Outcome::Failed};
    std::vector<std::string> notes;
    std::vector<std::string> urls;
    std::size_t asked(std::string_view suffix) const {
        return static_cast<std::size_t>(std::count_if(
            urls.begin(), urls.end(), [&](const std::string& u) { return u.ends_with(suffix); }));
    }
};

// Runs `task` (an X status link) once against `srv`. `on_notice`, when given, runs for each
// fallback notice with the task's mutex and stop source, as a Manager would see them.
XRun run_x(Task& task, const XServer& srv, std::uint32_t retries = 0,
           std::function<void(Task&, std::mutex&, std::stop_source&)> on_notice = {}) {
    std::stop_source ss;
    auto broken = std::make_shared<std::atomic<int>>(0);
    auto media = [broken](const HttpRequest& req, XServer::Mode mode, const std::string& data) -> Result<HttpResponse> {
        if (mode == XServer::Mode::NotFound) return Result<HttpResponse>::ok(make_response(404, {}, ""));
        const auto rr = requested_range(req);
        if (mode == XServer::Mode::BreaksMidway && rr && !(rr->first == 0 && rr->second == 0)) {
            // The first ranged GET sends 40% of the bytes, every later one fails.
            if (broken->fetch_add(1) > 0) return Result<HttpResponse>::ok(make_response(500, {}, ""));
            const std::uint64_t end = std::min<std::uint64_t>(rr->second, data.size() - 1);
            return Result<HttpResponse>::ok(make_response(
                206, {{"content-range", content_range(rr->first, end, data.size())}},
                data.substr(rr->first, data.size() * 2 / 5)));
        }
        return serve_ranged(req, data);
    };
    auto http = std::make_shared<FakeHttp>([&](const HttpRequest& req, std::stop_token) -> Result<HttpResponse> {
        if (req.url.starts_with("https://cdn.syndication.twimg.com/")) {
            return Result<HttpResponse>::ok(make_response(200, {}, std::string(XServer::kApi)));
        }
        if (req.url.ends_with("/a.mp4")) {
            if (srv.pause_on_1080p) {
                ss.request_stop();
                return Result<HttpResponse>::ok(make_response(404, {}, ""));
            }
            return media(req, srv.p1080, srv.big);
        }
        if (req.url.ends_with("/b.mp4")) return media(req, srv.p720, srv.small);
        if (req.url.ends_with("/c.m3u8")) return media(req, srv.hls, srv.playlist);
        return Result<HttpResponse>::ok(make_response(404, {}, ""));
    });
    XRun r;
    std::mutex mu;
    EngineCtx ctx;
    ctx.http = http;
    ctx.retries = retries;
    ctx.auto_verify = false;
    ctx.stop = ss.get_token();
    ctx.on_notice = [&](const std::string& note) {
        r.notes.push_back(note);
        if (on_notice) on_notice(task, mu, ss);
    };
    r.outcome = download_task(task, mu, ctx);
    for (const auto& q : http->requests()) r.urls.push_back(q.url);
    return r;
}

Task x_task(const std::filesystem::path& dir) {
    Task task;
    task.id = 1;
    task.url = "https://x.com/someone/status/1234567890123456789";
    task.dir = dir;
    task.connections = 1;
    std::filesystem::create_directories(dir);
    return task;
}

using XMode = XServer::Mode;

// REGRESSION (engine.cpp X downloads): only the best variant was tried, so a post whose
// 1080p file failed could not be downloaded at all. The variants are now tried best first:
// a fetch failure moves on to the next one, starting over in a clean part file; a pause or a
// local error stops at once; when every variant fails, the last error is reported.
void test_x_variant_fallback(const std::filesystem::path& tmp) {
    const XServer data;
    // 1080p breaks after 1200 of 3000 bytes: 720p is fetched into the same, truncated part file.
    {
        Task task = x_task(tmp / "x-midway");
        XServer srv;
        srv.p1080 = XMode::BreaksMidway;
        const auto r = run_x(task, srv);
        PT_CHECK_MSG(r.outcome == Outcome::Completed, "midway: " << task.error.value_or(""));
        PT_CHECK(task.final_path().filename() == "Fallback clip.mp4");
        PT_CHECK_MSG(read_file(task.final_path()) == data.small, "midway: the 720p file holds stale 1080p bytes");
        PT_CHECK(task.total == data.small.size() && task.category == Category::Video);
        PT_CHECK_MSG((r.notes == std::vector<std::string>{"X: 1080p failed (http 500 Error); trying 720p"}),
                     "notes: " << r.notes.size());
        PT_CHECK(!r.notes.empty() && std::find(task.log.begin(), task.log.end(), r.notes.front()) != task.log.end());
        PT_CHECK(r.asked("/c.m3u8") == 0);
    }
    // Every MP4 fails: the playlist is saved under its own name, and the MP4 part file is gone.
    {
        Task task = x_task(tmp / "x-hls");
        XServer srv;
        srv.p1080 = XMode::NotFound;
        srv.p720 = XMode::BreaksMidway;
        const auto r = run_x(task, srv);
        PT_CHECK_MSG(r.outcome == Outcome::Completed, "hls: " << task.error.value_or(""));
        PT_CHECK(task.final_path().filename() == "Fallback clip.m3u8" && read_file(task.final_path()) == data.playlist);
        PT_CHECK(task.category == Category::Video);
        PT_CHECK(!std::filesystem::exists(task.dir / "Fallback clip.mp4.part") &&
                 !std::filesystem::exists(task.dir / "Fallback clip.mp4"));
        PT_CHECK_MSG((r.notes == std::vector<std::string>{"X: 1080p failed (http 404 Error); trying 720p",
                                                          "X: 720p failed (http 500 Error); trying HLS"}),
                     "notes: " << r.notes.size());
    }
    // Every variant fails: the last error is the task's.
    {
        Task task = x_task(tmp / "x-all");
        XServer srv;
        srv.p1080 = srv.p720 = srv.hls = XMode::NotFound;
        const auto r = run_x(task, srv);
        PT_CHECK(r.outcome == Outcome::Failed && task.status == Status::Error);
        PT_CHECK_MSG(task.error == "http 404 Error", task.error.value_or("<none>"));
        PT_CHECK(r.notes.size() == 2 && r.asked("/a.mp4") && r.asked("/b.mp4") && r.asked("/c.m3u8"));
    }
    // A local error (the file exists and the policy is Skip) is not tried again with 720p.
    {
        Task task = x_task(tmp / "x-exists");
        std::ofstream(task.dir / "Fallback clip.mp4") << "mine";
        task.conflict = ConflictPolicy::Skip;
        const auto r = run_x(task, XServer{});
        PT_CHECK(r.outcome == Outcome::Failed && task.error && task.error->starts_with("file exists:"));
        PT_CHECK(r.notes.empty() && !r.asked("/b.mp4") && !r.asked("/c.m3u8"));
    }
    // A pause while 1080p fails ends the run: no other variant is asked for.
    {
        Task task = x_task(tmp / "x-pause");
        XServer srv;
        srv.pause_on_1080p = true;
        const auto r = run_x(task, srv);
        PT_CHECK(r.outcome == Outcome::Paused && task.status == Status::Paused);
        PT_CHECK(r.notes.empty() && !r.asked("/b.mp4") && !r.asked("/c.m3u8"));
    }
}

// REGRESSION (engine.cpp download_x_variants): a run that fell back to the playlist left the
// task named "Fallback clip.m3u8", and the name was only fixed when a later variant of the
// same run changed type. Started again (Manager::start and dlx's state file keep the name),
// the run began with 1080p and wrote the MP4 into "Fallback clip.m3u8". Every attempt now
// gives a name this resolution chose the type of its variant.
void test_x_restart_after_playlist_fallback(const std::filesystem::path& tmp) {
    const XServer data;
    Task task = x_task(tmp / "x-restart");
    XServer first;
    first.p1080 = first.p720 = XMode::NotFound;
    first.hls = XMode::BreaksMidway;
    const auto r1 = run_x(task, first);
    PT_CHECK_MSG(r1.outcome == Outcome::Failed && task.suggested_name == "Fallback clip.m3u8" &&
                 task.file_name == "Fallback clip.m3u8",
                 "first run: " << task.suggested_name.value_or("<none>") << " / " << task.file_name);
    PT_CHECK(std::filesystem::exists(task.dir / "Fallback clip.m3u8.part"));

    // What Manager::start keeps: the task as the failed run left it, queued again.
    task.status = Status::Queued;
    const auto r2 = run_x(task, XServer{});
    PT_CHECK_MSG(r2.outcome == Outcome::Completed, "second run: " << task.error.value_or(""));
    PT_CHECK_MSG(task.final_path().filename() == "Fallback clip.mp4", "saved as " << task.final_path().filename().string());
    PT_CHECK(read_file(task.final_path()) == data.big);
    PT_CHECK(!std::filesystem::exists(task.dir / "Fallback clip.m3u8") &&
             !std::filesystem::exists(task.dir / "Fallback clip.m3u8.part"));
}

// A name the user chose (dlx --out clip.mp4) is never given a playlist: the HLS variant is
// skipped, so when every MP4 fails the run fails with the last MP4's error.
void test_x_fixed_name_skips_playlist(const std::filesystem::path& tmp) {
    Task task = x_task(tmp / "x-fixed");
    task.suggested_name = "mine.mp4";
    XServer srv;
    srv.p1080 = srv.p720 = XMode::NotFound;
    const auto r = run_x(task, srv);
    PT_CHECK(r.outcome == Outcome::Failed && task.status == Status::Error);
    PT_CHECK_MSG(task.error == "http 404 Error", task.error.value_or("<none>"));
    PT_CHECK(r.asked("/c.m3u8") == 0 && r.asked("/b.mp4") > 0);
    PT_CHECK(!std::filesystem::exists(task.dir / "mine.mp4"));
    PT_CHECK(std::any_of(task.log.begin(), task.log.end(),
                         [](const std::string& l) { return l.starts_with("X: HLS skipped"); }));
    PT_CHECK(r.notes == std::vector<std::string>{"X: 1080p failed (http 404 Error); trying 720p"});
}

// REGRESSION (engine.cpp transfer): a variant's failure set Status::Error before the next
// variant was tried, so for a moment the task looked failed (dlxctl wait returned) and a
// pause in that moment was ignored (Manager::pause acts on Downloading only). Until the last
// variant, the task now stays Downloading without an error, and a pause there ends the run.
void test_x_no_error_between_variants(const std::filesystem::path& tmp) {
    {
        Task task = x_task(tmp / "x-between");
        XServer srv;
        srv.p1080 = XMode::NotFound;
        std::vector<std::pair<Status, bool>> seen;
        const auto r = run_x(task, srv, 0, [&](Task& t, std::mutex& mu, std::stop_source&) {
            std::lock_guard lock(mu);
            seen.emplace_back(t.status, t.error.has_value());
        });
        PT_CHECK(r.outcome == Outcome::Completed);
        PT_CHECK_MSG(seen.size() == 1 && seen[0].first == Status::Downloading && !seen[0].second,
                     "between variants: status " << (seen.empty() ? -1 : static_cast<int>(seen[0].first))
                                                 << (seen.empty() || !seen[0].second ? "" : " with an error"));
    }
    {
        Task task = x_task(tmp / "x-pause-between");
        XServer srv;
        srv.p1080 = XMode::NotFound;
        const auto r = run_x(task, srv, 0, [](Task& t, std::mutex& mu, std::stop_source& ss) {
            // What Manager::pause does.
            std::lock_guard lock(mu);
            if (t.status == Status::Downloading || t.status == Status::Verifying) {
                ss.request_stop();
                t.status = Status::Paused;
            }
        });
        PT_CHECK_MSG(r.outcome == Outcome::Paused && task.status == Status::Paused,
                     "outcome " << static_cast<int>(r.outcome) << ", status " << static_cast<int>(task.status));
        PT_CHECK(r.asked("/b.mp4") == 0 && r.asked("/c.m3u8") == 0);
    }
}

// The first variant is retried as any download is; a later one at most once, and a 404 not
// at all, so a post whose files are all gone fails in seconds rather than in minutes.
void test_x_later_variants_retry_less(const std::filesystem::path& tmp) {
    Task task = x_task(tmp / "x-retries");
    XServer srv;
    srv.p1080 = srv.p720 = XMode::NotFound;
    srv.hls = XMode::BreaksMidway;
    const auto r = run_x(task, srv, 2);
    PT_CHECK(r.outcome == Outcome::Failed);
    // 1080p: 1 + 2 probes. 720p: one probe. HLS: a probe, the first GET (40%), then the
    // rest asked once more after one retry.
    PT_CHECK_MSG(r.asked("/a.mp4") == 3, "1080p requests: " << r.asked("/a.mp4"));
    PT_CHECK_MSG(r.asked("/b.mp4") == 1, "720p requests: " << r.asked("/b.mp4"));
    PT_CHECK_MSG(r.asked("/c.m3u8") == 4, "HLS requests: " << r.asked("/c.m3u8"));
    PT_CHECK_MSG(task.error == "http 500 Error", task.error.value_or("<none>"));
}

// The native clients refuse a request whose header values contain CR, LF or NUL (they are
// written as "Name: value\r\n" lines). Checked without network: the refusal comes first.
void test_http_client_refuses_header_injection() {
    auto client = make_native_http_client();
    auto refused = [&](HttpRequest req) {
        req.url = "http://127.0.0.1:9/";
        req.connect_timeout = std::chrono::milliseconds(200);
        const auto r = client->send(req, {});
        return !r && r.error().find("invalid header value") != std::string::npos;
    };
    HttpRequest a; a.referer = "http://x/\r\nX-Injected: 1";
    HttpRequest b; b.user_agent = std::string("ua\nX: 1");
    HttpRequest c; c.cookie = std::string("a=b\r\n", 5);
    HttpRequest d; d.authorization = std::string("Bearer x\0y", 10);
    HttpRequest e; e.headers = {{"X-Ok", "v\r\nX-Injected: 1"}};
    for (const auto& req : {a, b, c, d, e}) PT_CHECK(refused(req));
}

// ------------------------------------------------------------------------ manager ---

// A Manager whose state (settings, queue) lives in `state` and whose downloads go to `dl`; the
// fake client answers every request with 500, so nothing is ever downloaded.
std::unique_ptr<Manager> make_manager(const std::filesystem::path& state, const std::filesystem::path& dl) {
    std::filesystem::create_directories(state);
    Settings s = Settings::defaults();
    s.download_dir = dl;
    (void)s.save(state / "settings.json");
    auto http = std::make_shared<FakeHttp>([](const HttpRequest&, std::stop_token) -> Result<HttpResponse> {
        return Result<HttpResponse>::ok(make_response(500, {}, ""));
    });
    return std::make_unique<Manager>(state, http);
}

// REGRESSION (manager.cpp add_entry): referer, user agent, cookie and authorization from IPC and
// the remote API were stored as given and later written verbatim as header lines, so a CR/LF in
// one injected request headers. try_add now refuses them.
void test_manager_rejects_header_injection(const std::filesystem::path& tmp) {
    auto m = make_manager(tmp / "inj-state", tmp / "inj-dl");
    auto add = [&](auto set) {
        NewDownload d;
        d.url = "http://h.test/file";
        d.start = false;
        set(d);
        return m->try_add(std::move(d));
    };
    PT_CHECK(add([](NewDownload& d) { d.referer = "http://ok/"; }).is_ok());
    PT_CHECK(!add([](NewDownload& d) { d.referer = "http://x/\r\nX-Injected: 1"; }));
    PT_CHECK(!add([](NewDownload& d) { d.user_agent = "ua\nX: 1"; }));
    PT_CHECK(!add([](NewDownload& d) { d.cookie = "a=b\rX: 1"; }));
    PT_CHECK(!add([](NewDownload& d) { d.authorization = std::string("Bearer a\0b", 10); }));
    PT_CHECK(!add([](NewDownload& d) { d.headers = {{"X-A", "1\r\nX-B: 2"}}; }));
    PT_CHECK(m->snapshots().size() == 1);
    m->shutdown();
}

// SUSPECTED (perf commit e5edc27): try_add could return another task's id under concurrent adds.
// Not reproducible: add_entry takes the id from next_id_ and returns the id it stored, both under
// entries_mu_. This checks the property under contention.
void test_manager_concurrent_adds_unique_ids(const std::filesystem::path& tmp) {
    auto m = make_manager(tmp / "conc-state", tmp / "conc-dl");
    constexpr int kThreads = 8;
    constexpr int kPerThread = 40;
    std::vector<std::vector<std::uint64_t>> ids(kThreads);
    {
        std::vector<std::thread> ts;
        for (int t = 0; t < kThreads; ++t) {
            ts.emplace_back([&, t] {
                for (int i = 0; i < kPerThread; ++i) {
                    NewDownload d;
                    d.url = "http://h.test/f" + std::to_string(t) + "-" + std::to_string(i);
                    d.start = false;
                    if (auto r = m->try_add(std::move(d))) ids[t].push_back(r.value());
                }
            });
        }
        for (auto& th : ts) th.join();
    }
    std::set<std::uint64_t> all;
    std::size_t n = 0;
    for (const auto& v : ids) {
        n += v.size();
        all.insert(v.begin(), v.end());
    }
    PT_CHECK_MSG(n == kThreads * kPerThread, "adds failed: " << n);
    PT_CHECK_MSG(all.size() == n, "duplicate ids returned");
    for (int t = 0; t < kThreads; ++t) {
        for (std::size_t i = 0; i < ids[t].size(); ++i) {
            const auto s = m->snapshot(ids[t][i]);
            PT_CHECK_MSG(s && s->url == "http://h.test/f" + std::to_string(t) + "-" + std::to_string(i), "id names another task");
        }
    }
    m->shutdown();
}

// REGRESSION (data loss): remove(id, true) deletes final_path() and part_path(), which joined an
// unsanitised suggested_name (from IPC, the remote API or an imported or saved queue) to the
// task's directory. A traversal or absolute name deleted a file outside the download folder.
void test_manager_remove_stays_in_dir(const std::filesystem::path& tmp) {
    namespace fs = std::filesystem;
    const fs::path victim = tmp / "victim.txt";
    const fs::path victim2 = tmp / "victim2.txt";
    { std::ofstream(victim) << "keep"; }
    { std::ofstream(victim2) << "keep"; }
    const fs::path dl = tmp / "rm" / "base" / "dl";
    {
        auto m = make_manager(tmp / "rm-state", dl);
        for (const std::string& name : {std::string("../../../victim.txt"), victim.string(), std::string("..\\..\\..\\victim.txt")}) {
            NewDownload d;
            d.url = "http://h.test/x";
            d.dir = dl;
            d.suggested_name = name;
            d.start = false;
            const auto id = m->try_add(std::move(d));
            PT_CHECK(id.is_ok());
            if (!id) continue;
            const auto s = m->snapshot(id.value());
            PT_CHECK_MSG(s && s->path.parent_path().lexically_normal() == dl.lexically_normal(), "snapshot path " << (s ? s->path.string() : ""));
            m->remove(id.value(), true);
        }
        m->shutdown();
    }
    PT_CHECK_MSG(fs::exists(victim), "remove(id, true) deleted a file outside the download folder");
    // The same through a saved queue (downloads.json written by an attacker or an old import).
    const fs::path state = tmp / "rm-state2";
    fs::create_directories(state);
    Task t;
    t.id = 9;
    t.url = "http://h.test/y";
    t.dir = dl;
    t.file_name = "../../../victim2.txt";
    t.status = Status::Paused;
    { std::ofstream(state / "downloads.json", std::ios::binary) << "[" << json::dump_compact(task_to_json(t)) << "]"; }
    {
        auto m = make_manager(state, dl);
        PT_CHECK(m->snapshot(9).has_value());
        m->remove(9, true);
        m->shutdown();
    }
    PT_CHECK_MSG(fs::exists(victim2), "remove(id, true) of a loaded task deleted a file outside the download folder");
}

// A queue written by an older version can hold bytes that are not UTF-8 (they were dumped
// unchanged); it must load, with U+FFFD in their place, not be set aside as corrupt.
void test_manager_loads_old_queue_with_invalid_utf8(const std::filesystem::path& tmp) {
    namespace fs = std::filesystem;
    const fs::path state = tmp / "old-state";
    fs::create_directories(state);
    const std::string dl = (tmp / "old-dl").generic_string();
    {
        std::ofstream out(state / "downloads.json", std::ios::binary);
        out << "[{\"id\":3,\"url\":\"http://h.test/a\",\"kind\":0,\"dir\":\"" << dl << "\",\"file_name\":\"caf\xE9.txt\",\"status\":2}]";
    }
    auto m = make_manager(state, tmp / "old-dl");
    const auto s = m->snapshot(3);
    PT_CHECK_MSG(s.has_value(), "the old queue was not loaded");
    if (s) PT_CHECK_MSG(s->name == "caf\xEF\xBF\xBD.txt", "name " << pt::escape(s->name));
    PT_CHECK(!fs::exists(state / "downloads.json.corrupt"));
    m->shutdown();
}

// --------------------------------------------------------------------------- ipc ---

#ifdef _WIN32
using RawSocket = SOCKET;
void close_raw(RawSocket s) { closesocket(s); }
bool raw_valid(RawSocket s) { return s != INVALID_SOCKET; }
#else
using RawSocket = int;
void close_raw(RawSocket s) { ::close(s); }
bool raw_valid(RawSocket s) { return s >= 0; }
#endif

RawSocket connect_idle(std::uint16_t port) {
    const RawSocket s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (!raw_valid(s)) return s;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    (void)::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    return s;
}

// REGRESSION (ipc.cpp accept thread): one thread serves every IPC connection and read each request
// with a blocking recv() without a timeout, so a client that connected and sent nothing blocked
// every later client (the browser extension's native host) and stop() (the app could not exit)
// until it disconnected. The read now has a 5 s deadline and checks stop() every 200 ms.
void test_ipc_idle_client(const std::filesystem::path& tmp) {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    const auto state = tmp / "ipc";
    std::filesystem::create_directories(state);
    std::atomic<int> handled{0};
    IpcServer srv(state, [&](const IpcCommand&) { handled.fetch_add(1); });
    const auto ep = srv.start();
    PT_CHECK(ep.is_ok());
    if (!ep) return;
    const RawSocket idle = connect_idle(ep.value().port);
    PT_CHECK(raw_valid(idle));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // the server is now reading from it
    const auto t0 = Clock::now();
    json::Object ping;
    ping["cmd"] = std::string("ping");
    const auto reply = send_ipc_request(ep.value(), json::Value(std::move(ping)));
    const auto waited = Clock::now() - t0;
    PT_CHECK_MSG(reply.is_ok() && reply.value().get("ok") && reply.value().get("ok")->as_bool() == true, "ping failed behind an idle client");
    PT_CHECK_MSG(waited < std::chrono::seconds(8), "ping waited " << std::chrono::duration_cast<std::chrono::milliseconds>(waited).count() << " ms");
    // stop() returns promptly while another idle client holds the thread.
    const RawSocket idle2 = connect_idle(ep.value().port);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto t1 = Clock::now();
    srv.stop();
    PT_CHECK_MSG(Clock::now() - t1 < std::chrono::seconds(2), "stop() blocked behind an idle client");
    close_raw(idle);
    close_raw(idle2);
}

}  // namespace

int main(int argc, char** argv) {
    pt::TempDir tmp("engine");
    pt::Suite s;
    s.isolated("engine.zero_byte_ranged_response_fails", 30000, [&] { test_zero_byte_ranged_response(tmp.path()); });
    s.isolated("engine.no_range_early_eof_restarts_at_zero", 30000, [&] { test_no_range_early_eof_restarts(tmp.path()); });
    s.isolated("engine.content_range_checked", 60000, [&] { test_lying_content_range(tmp.path()); });
    s.isolated("engine.pause_during_failing_request_stays_paused", 60000, [&] { test_pause_during_failing_probe(tmp.path()); });
    s.test("engine.site_resolvers_use_proxy", [&] { test_resolvers_use_proxy(tmp.path()); });
    s.test("threads.post_video", test_threads_post_video);
    s.test("threads.asks_canonical_url", test_threads_asks_canonical_url);
    s.test("threads.failures", test_threads_failures);
    s.test("engine.threads_download", [&] { test_threads_download(tmp.path()); });
    s.test("x.unified_card_variants", test_x_unified_card_variants);
    s.test("x.quoted_tweet_card", test_x_quoted_tweet_card);
    s.test("x.card_untrusted_host_rejected", test_x_card_untrusted_host_rejected);
    s.test("x.card_invalid_json_has_no_video", test_x_card_invalid_json);
    s.test("x.graphql_guest", test_x_graphql_guest);
    s.test("x.graphql_shapes", test_x_graphql_shapes);
    s.test("x.graphql_failures_fall_back", test_x_graphql_failures);
    s.isolated("engine.x_variant_fallback", 60000, [&] { test_x_variant_fallback(tmp.path()); });
    s.isolated("engine.x_restart_after_playlist_fallback", 60000, [&] { test_x_restart_after_playlist_fallback(tmp.path()); });
    s.isolated("engine.x_fixed_name_skips_playlist", 60000, [&] { test_x_fixed_name_skips_playlist(tmp.path()); });
    s.isolated("engine.x_no_error_between_variants", 60000, [&] { test_x_no_error_between_variants(tmp.path()); });
    s.isolated("engine.x_later_variants_retry_less", 60000, [&] { test_x_later_variants_retry_less(tmp.path()); });
    s.test("http.client_refuses_header_injection", test_http_client_refuses_header_injection);
    s.test("manager.try_add_rejects_header_injection", [&] { test_manager_rejects_header_injection(tmp.path()); });
    s.test("manager.concurrent_adds_unique_ids", [&] { test_manager_concurrent_adds_unique_ids(tmp.path()); });
    s.test("manager.remove_with_hostile_name_stays_in_dir", [&] { test_manager_remove_stays_in_dir(tmp.path()); });
    s.test("manager.loads_old_queue_with_invalid_utf8", [&] { test_manager_loads_old_queue_with_invalid_utf8(tmp.path()); });
    s.isolated("ipc.idle_client_does_not_block", 30000, [&] { test_ipc_idle_client(tmp.path()); });
    return s.run(argc, argv, "properties-engine");
}
