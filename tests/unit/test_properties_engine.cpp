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
                         Case{"https://www.facebook.com/reel/987654321098765", true}}) {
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
                            "https://www.facebook.com/reel/987654321098765", "http://fake.test/file.bin"}) {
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
    s.test("http.client_refuses_header_injection", test_http_client_refuses_header_injection);
    s.test("manager.try_add_rejects_header_injection", [&] { test_manager_rejects_header_injection(tmp.path()); });
    s.test("manager.concurrent_adds_unique_ids", [&] { test_manager_concurrent_adds_unique_ids(tmp.path()); });
    s.test("manager.remove_with_hostile_name_stays_in_dir", [&] { test_manager_remove_stays_in_dir(tmp.path()); });
    s.test("manager.loads_old_queue_with_invalid_utf8", [&] { test_manager_loads_old_queue_with_invalid_utf8(tmp.path()); });
    s.isolated("ipc.idle_client_does_not_block", 30000, [&] { test_ipc_idle_client(tmp.path()); });
    return s.run(argc, argv, "properties-engine");
}
