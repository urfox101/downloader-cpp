#include "dlcore/checksum.hpp"
#include "dlcore/engine.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/util.hpp"
#include "dlcore/protocols/sites.hpp"
#include "dlcore/protocols/torrent.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
void expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << '\n';
        ++g_failures;
    }
}
#define EXPECT(x) expect((x), #x, __LINE__)

class LocalHttpServer {
public:
    LocalHttpServer(std::vector<std::uint8_t> payload, std::string sha256_hex)
        : payload_(std::move(payload)), sha256_hex_(std::move(sha256_hex)) {}

    ~LocalHttpServer() { stop(); }

    std::uint16_t start() {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        int opt = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        ::listen(listen_fd_, 64);
        socklen_t len = sizeof(addr);
        ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);

        thread_ = std::jthread([this](std::stop_token st) { serve(st); });
        return port_;
    }

    void stop() {
        thread_.request_stop();
        if (thread_.joinable()) thread_.join();
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
    }

private:
    void serve(std::stop_token st) {
        while (!st.stop_requested()) {
            pollfd pfd{listen_fd_, POLLIN, 0};
            if (::poll(&pfd, 1, 100) <= 0) continue;
            const int cs = ::accept(listen_fd_, nullptr, nullptr);
            if (cs < 0) continue;
            std::thread([this, cs]() { handle_client(cs); }).detach();
        }
    }

    void handle_client(int cs) {
        std::string req;
        char buf[2048];
        while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
            const ssize_t n = ::recv(cs, buf, sizeof(buf), 0);
            if (n <= 0) break;
            req.append(buf, static_cast<std::size_t>(n));
        }
        const auto sp1 = req.find(' ');
        const auto sp2 = (sp1 == std::string::npos) ? std::string::npos : req.find(' ', sp1 + 1);
        const std::string path =
            (sp1 != std::string::npos && sp2 != std::string::npos)
                ? req.substr(sp1 + 1, sp2 - sp1 - 1)
                : "/";


        if (path.starts_with("/youtubei/v1/player")) {
            const std::string body = R"({
                "playabilityStatus": {"status": "OK"},
                "videoDetails": {"title": "Test Video 1080p"},
                "streamingData": {
                    "formats": [
                        {"itag": 18, "url": "https://cdn.example/360p.mp4", "mimeType": "video/mp4; codecs=\"avc1.42001E, mp4a.40.2\"", "height": 360, "bitrate": 500000}
                    ],
                    "adaptiveFormats": [
                        {"itag": 137, "url": "https://cdn.example/1080p.mp4", "mimeType": "video/mp4; codecs=\"avc1.640028\"", "height": 1080, "bitrate": 4000000},
                        {"itag": 140, "url": "https://cdn.example/audio.m4a", "mimeType": "audio/mp4; codecs=\"mp4a.40.2\"", "bitrate": 128000}
                    ]
                }
            })";
            const std::string r = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                  std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            ::send(cs, r.data(), r.size(), MSG_NOSIGNAL);
            ::close(cs);
            return;
        }


        if (path.starts_with("/reel/987654321098765")) {
            const std::string body =
                "<html><head><meta property=\"og:title\" content=\"Cool Cooking Reel | Facebook\"></head>"
                "<body><script>{\"browser_native_sd_url\":\"https:\\/\\/video.fbcdn.net\\/sd.mp4?a=1\\u0026b=2\","
                "\"browser_native_hd_url\":\"https:\\/\\/video.fbcdn.net\\/hd.mp4?oe=1\\u0026oh=2\"}</script></body></html>";
            const std::string r = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " +
                                  std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            ::send(cs, r.data(), r.size(), MSG_NOSIGNAL);
            ::close(cs);
            return;
        }

        if (path.starts_with("/tweet-result")) {
            const std::string body = R"({
                "text": "Awesome C++20 clip\nsecond line",
                "video": {
                    "variants": [
                        {"type": "video/mp4", "src": "https://video.twimg.com/low.mp4", "bitrate": 256000},
                        {"type": "video/mp4", "src": "https://video.twimg.com/hd.mp4", "bitrate": 2176000}
                    ]
                }
            })";
            const std::string r = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                  std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            ::send(cs, r.data(), r.size(), MSG_NOSIGNAL);
            ::close(cs);
            return;
        }

        if (path == "/fail503") {
            const std::string r = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            ::send(cs, r.data(), r.size(), MSG_NOSIGNAL);
            ::close(cs);
            return;
        }

        if (path == "/payload.bin.sha256") {
            const std::string body = sha256_hex_ + "  payload.bin\n";
            const std::string r = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) +
                                  "\r\nConnection: close\r\n\r\n" + body;
            ::send(cs, r.data(), r.size(), MSG_NOSIGNAL);
            ::close(cs);
            return;
        }

        // Parse optional Range: bytes=start-end
        std::uint64_t start = 0;
        std::uint64_t end = payload_.empty() ? 0 : payload_.size() - 1;
        bool is_range = false;
        const std::string lower = dlcore::to_lower_ascii(req);
        if (const auto rpos = lower.find("range: bytes="); rpos != std::string::npos) {
            const auto eol = lower.find("\r\n", rpos);
            const std::string rval = lower.substr(rpos + 13, eol - (rpos + 13));
            const auto dash = rval.find('-');
            if (dash != std::string::npos) {
                start = std::stoull(rval.substr(0, dash));
                if (dash + 1 < rval.size()) {
                    end = std::min<std::uint64_t>(std::stoull(rval.substr(dash + 1)), payload_.size() - 1);
                }
                is_range = true;
            }
        }

        const std::size_t len = (end >= start && start < payload_.size()) ? (end - start + 1) : 0;
        std::ostringstream hdr;
        if (is_range) {
            hdr << "HTTP/1.1 206 Partial Content\r\n"
                << "Content-Range: bytes " << start << "-" << end << "/" << payload_.size() << "\r\n";
        } else {
            hdr << "HTTP/1.1 200 OK\r\n";
        }
        hdr << "Content-Length: " << len << "\r\n"
            << "ETag: \"test-etag-1\"\r\n"
            << "Connection: close\r\n\r\n";
        const std::string h = hdr.str();
        ::send(cs, h.data(), h.size(), MSG_NOSIGNAL);
        if (len > 0) {
            ::send(cs, payload_.data() + start, len, MSG_NOSIGNAL);
        }
        ::close(cs);
    }

    std::vector<std::uint8_t> payload_;
    std::string sha256_hex_;
    int listen_fd_{-1};
    std::uint16_t port_{0};
    std::jthread thread_;
};

struct CmdResult {
    int exit_code{-1};
    std::string out;
};

// Runs a shell command, capturing stdout (stderr discarded) and the exit status.
CmdResult run_capture(const std::string& cmd) {
    CmdResult r;
    FILE* f = ::popen((cmd + " 2>/dev/null").c_str(), "r");
    if (f == nullptr) return r;
    char buf[4096];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) r.out.append(buf, n);
    const int st = ::pclose(f);
    r.exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return r;
}

// The "data" member of a dlxctl --json envelope when "ok" is true.
std::optional<dlcore::json::Value> ok_data(const CmdResult& r) {
    auto parsed = dlcore::json::parse(r.out);
    if (!parsed || !parsed.value->is_object()) return std::nullopt;
    const auto* ok = parsed.value->get("ok");
    const auto* data = parsed.value->get("data");
    if (ok == nullptr || ok->as_bool() != true || data == nullptr) return std::nullopt;
    return *data;
}

std::string error_code_of(const CmdResult& r) {
    auto parsed = dlcore::json::parse(r.out);
    if (!parsed) return {};
    const auto* err = parsed.value->get("error");
    const auto* code = err != nullptr ? err->get("code") : nullptr;
    return code != nullptr && code->as_string() ? std::string(*code->as_string()) : std::string();
}

// `dlxctl --json serve` as a child process; reads the {"listening":ADDR} line.
class ServeProcess {
public:
    ServeProcess(const std::string& dlxctl, const std::string& token,
                 const std::filesystem::path& data_dir) {
        int fds[2]{-1, -1};
        if (::pipe(fds) != 0) return;
        pid_ = ::fork();
        if (pid_ == 0) {
            ::dup2(fds[1], STDOUT_FILENO);
            ::close(fds[0]);
            ::close(fds[1]);
            const std::string dir = data_dir.string();
            ::execl(dlxctl.c_str(), dlxctl.c_str(), "--json", "--token", token.c_str(),
                    "--data-dir", dir.c_str(), "serve", "--bind", "127.0.0.1:0",
                    static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ::close(fds[1]);
        if (pid_ < 0) {
            ::close(fds[0]);
            return;
        }
        std::string line;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (line.find('\n') == std::string::npos &&
               std::chrono::steady_clock::now() < deadline) {
            pollfd pfd{fds[0], POLLIN, 0};
            if (::poll(&pfd, 1, 200) <= 0) continue;
            char buf[512];
            const ssize_t n = ::read(fds[0], buf, sizeof(buf));
            if (n <= 0) break;
            line.append(buf, static_cast<std::size_t>(n));
        }
        ::close(fds[0]);
        CmdResult r;
        r.exit_code = 0;
        r.out = line;
        if (const auto data = ok_data(r)) {
            if (const auto* l = data->get("listening"); l != nullptr && l->as_string()) {
                address_ = std::string(*l->as_string());
            }
        }
    }

    ~ServeProcess() { (void)stop(); }
    ServeProcess(const ServeProcess&) = delete;
    ServeProcess& operator=(const ServeProcess&) = delete;

    [[nodiscard]] const std::string& address() const noexcept { return address_; }

    // Ctrl+C (SIGINT) and wait; returns the exit status, or -1 when it had to be killed.
    int stop() {
        if (pid_ <= 0) return -1;
        ::kill(pid_, SIGINT);
        int status = 0;
        for (int i = 0; i < 100; ++i) {
            if (::waitpid(pid_, &status, WNOHANG) == pid_) {
                pid_ = -1;
                return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        ::kill(pid_, SIGKILL);
        ::waitpid(pid_, &status, 0);
        pid_ = -1;
        return -1;
    }

private:
    pid_t pid_{-1};
    std::string address_;
};

}  // namespace

int main(int argc, char* argv[]) {
    // 1. Create a 1 MiB deterministic payload
    std::vector<std::uint8_t> payload(1024 * 1024);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 31 + 17) & 0xFF);
    }
    const std::string expected_sha256 = dlcore::hash_bytes(payload, dlcore::HashAlgo::Sha256);

    LocalHttpServer srv(payload, expected_sha256);
    const std::uint16_t port = srv.start();

    const auto tmp_dir =
        std::filesystem::temp_directory_path() / ("dlcpp_e2e_" + dlcore::generate_random_hex(4));
    std::filesystem::create_directories(tmp_dir);

    // Test 1: Multi-connection Range download + sidecar .sha256 auto-verification
    {
        dlcore::Task task;
        task.url = "http://127.0.0.1:" + std::to_string(port) + "/payload.bin";
        task.dir = tmp_dir;
        task.connections = 4;

        std::mutex mu;
        dlcore::EngineCtx ctx;
        ctx.http = std::shared_ptr<dlcore::IHttpClient>(dlcore::make_native_http_client());
        ctx.auto_verify = true;
        ctx.retries = 2;

        const auto outcome = dlcore::download_task(task, mu, ctx);
        EXPECT(outcome == dlcore::Outcome::Completed);
        EXPECT(task.verification.has_value());
        EXPECT(task.verification->state == dlcore::VerifyState::Verified);
        EXPECT(task.verification->actual == expected_sha256);
        EXPECT(std::filesystem::file_size(task.final_path()) == payload.size());
    }

    // Test 2: Mirror fallback when primary returns 503
    {
        dlcore::Task task;
        task.url = "http://127.0.0.1:" + std::to_string(port) + "/fail503";
        task.mirrors = {"http://127.0.0.1:" + std::to_string(port) + "/payload.bin"};
        task.dir = tmp_dir;
        task.suggested_name = "from_mirror.bin";
        task.connections = 4;
        task.checksum = dlcore::Checksum::guess(expected_sha256);

        std::mutex mu;
        dlcore::EngineCtx ctx;
        ctx.http = std::shared_ptr<dlcore::IHttpClient>(dlcore::make_native_http_client());
        ctx.retries = 0;

        const auto outcome = dlcore::download_task(task, mu, ctx);
        EXPECT(outcome == dlcore::Outcome::Completed);
        EXPECT(std::filesystem::file_size(tmp_dir / "from_mirror.bin") == payload.size());
    }

    // Test 3: Manager export/import scrubs cookies & authorization
    {
        const auto state_dir = tmp_dir / "state";
        dlcore::Manager mgr(state_dir);
        dlcore::NewDownload nd;
        nd.url = "http://127.0.0.1:" + std::to_string(port) + "/payload.bin";
        nd.cookie = "session=supersecret";
        nd.authorization = "Basic dXNlcjpwYXNz";
        nd.start = false;
        const auto added = mgr.try_add(std::move(nd));
        EXPECT(added.is_ok());

        const std::string exported = mgr.export_queue();
        EXPECT(exported.find("supersecret") == std::string::npos);
        EXPECT(exported.find("dXNlcjpwYXNz") == std::string::npos);
        mgr.shutdown();
    }

    // Test 4: Local TCP IPC server + client round-trip
    {
        const auto ipc_dir = tmp_dir / "ipc";
        std::atomic<bool> got_ping{false};
        dlcore::IpcServer ipc(ipc_dir, [&](const dlcore::IpcCommand& c) {
            if (c.cmd == "ping") got_ping.store(true);
        });
        const auto ep = ipc.start();
        EXPECT(ep.is_ok());
        dlcore::json::Object req;
        req["cmd"] = "ping";
        const auto resp = dlcore::send_ipc_request(ep.value(), dlcore::json::Value(std::move(req)));
        EXPECT(resp.is_ok());
        EXPECT(got_ping.load());
        ipc.stop();
    }

    // Test 5: CLI smoke tests if binary paths passed
    if (argc >= 3) {
        const std::string dlx = argv[1];
        const std::string dlxctl = argv[2];
        EXPECT(std::system((dlx + " --tools --json > /dev/null").c_str()) == 0);
        EXPECT(std::system((dlx + " --schema > /dev/null").c_str()) == 0);
        EXPECT(std::system((dlxctl + " doctor --json > /dev/null").c_str()) == 0);
    }


    // Test 6: YouTube InnerTube & X Syndication resolvers against local loopback server
    {
        auto http = dlcore::make_native_http_client();
        const std::string base = "http://127.0.0.1:" + std::to_string(port) + "/";
        const auto yt = dlcore::protocols::sites::resolve_youtube(
            *http, "https://youtu.be/dQw4w9WgXcQ", false, base);
        EXPECT(yt.is_ok());
        EXPECT(yt.value().title == "Test Video 1080p");
        EXPECT(yt.value().kind == dlcore::protocols::sites::YouTubeChoiceKind::Split);
        EXPECT(yt.value().video->url == "https://cdn.example/1080p.mp4");
        EXPECT(yt.value().audio->url == "https://cdn.example/audio.m4a");

        const auto xv = dlcore::protocols::sites::resolve_x(
            *http, "https://x.com/someone/status/1234567890123456789", {base, base});
        EXPECT(xv.is_ok());
        EXPECT(xv.value().title == "Awesome C++20 clip");
        EXPECT(xv.value().url == "https://video.twimg.com/hd.mp4");
        EXPECT(xv.value().bitrate == 2176000);
        const auto fb = dlcore::protocols::sites::resolve_facebook_reel(
            *http,
            "https://www.facebook.com/reel/987654321098765",
            std::nullopt,
            base + "reel/987654321098765");
        EXPECT(fb.is_ok());
        EXPECT(fb.value().is_hd);
        EXPECT(fb.value().url == "https://video.fbcdn.net/hd.mp4?oe=1&oh=2");
        EXPECT(fb.value().sd_url == "https://video.fbcdn.net/sd.mp4?a=1&b=2");
        EXPECT(fb.value().title == "Cool Cooking Reel");

    }

    // Test 7: Real BEP-3 BitTorrent Loopback Seeder -> download_from_peers + SHA-1 verification
    {
        using namespace dlcore::protocols::torrent;
        std::vector<std::uint8_t> bt_payload(40000);
        for (std::size_t i = 0; i < bt_payload.size(); ++i) {
            bt_payload[i] = static_cast<std::uint8_t>((i * 73 + 5) & 0xFF);
        }
        constexpr std::uint64_t kPieceLen = 32768;
        std::string pieces_hashes;
        for (std::uint64_t off = 0; off < bt_payload.size(); off += kPieceLen) {
            const std::size_t plen = std::min<std::size_t>(kPieceLen, bt_payload.size() - off);
            dlcore::Sha1Hasher sh;
            sh.update({bt_payload.data() + off, plen});
            const auto d = sh.finalize();
            pieces_hashes.append(reinterpret_cast<const char*>(d.data()), d.size());
        }
        BValue::Dict info;
        info["length"] = BValue{static_cast<std::int64_t>(bt_payload.size())};
        info["name"] = BValue{std::string("seeded.bin")};
        info["piece length"] = BValue{static_cast<std::int64_t>(kPieceLen)};
        info["pieces"] = BValue{pieces_hashes};
        BValue::Dict root;
        root["info"] = BValue{std::move(info)};
        const std::string tor_bytes = bencode_encode(BValue{std::move(root)});
        const auto meta = parse_torrent_bytes(
            {reinterpret_cast<const std::uint8_t*>(tor_bytes.data()), tor_bytes.size()});
        EXPECT(meta.is_ok());

        // Start minimal BEP-3 loopback seeder
        const int sfd = ::socket(AF_INET, SOCK_STREAM, 0);
        int opt = 1;
        ::setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ::bind(sfd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        ::listen(sfd, 4);
        socklen_t alen = sizeof(addr);
        ::getsockname(sfd, reinterpret_cast<sockaddr*>(&addr), &alen);
        const std::uint16_t bt_port = ntohs(addr.sin_port);

        std::jthread seeder([&, sfd]() {
            const int cs = ::accept(sfd, nullptr, nullptr);
            if (cs < 0) return;
            std::uint8_t hs[68]{};
            ::recv(cs, hs, 68, MSG_WAITALL);
            ::send(cs, hs, 68, MSG_NOSIGNAL);  // echo matching info_hash handshake
            const std::uint8_t unchoke[5]{0, 0, 0, 1, 1};
            ::send(cs, unchoke, 5, MSG_NOSIGNAL);
            while (true) {
                std::uint8_t lbuf[4]{};
                if (::recv(cs, lbuf, 4, MSG_WAITALL) != 4) break;
                const std::uint32_t mlen =
                    (std::uint32_t(lbuf[0]) << 24) | (std::uint32_t(lbuf[1]) << 16) |
                    (std::uint32_t(lbuf[2]) << 8) | std::uint32_t(lbuf[3]);
                if (mlen == 0) continue;
                std::vector<std::uint8_t> msg(mlen);
                if (::recv(cs, msg.data(), mlen, MSG_WAITALL) != static_cast<ssize_t>(mlen)) break;
                if (msg[0] == 6 && mlen == 13) {  // Request
                    const std::uint32_t idx = (std::uint32_t(msg[1]) << 24) | (std::uint32_t(msg[2]) << 16) |
                                              (std::uint32_t(msg[3]) << 8) | std::uint32_t(msg[4]);
                    const std::uint32_t beg = (std::uint32_t(msg[5]) << 24) | (std::uint32_t(msg[6]) << 16) |
                                              (std::uint32_t(msg[7]) << 8) | std::uint32_t(msg[8]);
                    const std::uint32_t blen = (std::uint32_t(msg[9]) << 24) | (std::uint32_t(msg[10]) << 16) |
                                               (std::uint32_t(msg[11]) << 8) | std::uint32_t(msg[12]);
                    const std::uint64_t off = idx * kPieceLen + beg;
                    std::vector<std::uint8_t> resp(4 + 9 + blen);
                    const std::uint32_t rlen = 9 + blen;
                    resp[0] = (rlen >> 24) & 0xFF; resp[1] = (rlen >> 16) & 0xFF;
                    resp[2] = (rlen >> 8) & 0xFF; resp[3] = rlen & 0xFF;
                    resp[4] = 7;  // Piece
                    std::memcpy(resp.data() + 5, msg.data() + 1, 8);
                    std::memcpy(resp.data() + 13, bt_payload.data() + off, blen);
                    ::send(cs, resp.data(), resp.size(), MSG_NOSIGNAL);
                }
            }
            ::close(cs);
            ::close(sfd);
        });

        const auto bt_out = tmp_dir / "bt_out";
        const auto dl = download_from_peers(
            meta.value(), {PeerEndpoint{"127.0.0.1", bt_port}}, bt_out);
        EXPECT(dl.is_ok());
        EXPECT(dl.value() == bt_payload.size());
        EXPECT(std::filesystem::file_size(bt_out / "seeded.bin") == bt_payload.size());
    }

    // Test 8: dlxctl serve + remote control commands over the authenticated HTTP API
    if (argc >= 3) {
        const std::string dlxctl = argv[2];
        const std::string token = dlcore::generate_random_hex(16);
        const auto serve_dir = tmp_dir / "serve_state";
        const auto out_dir = tmp_dir / "remote_out";
        std::filesystem::create_directories(serve_dir);
        ServeProcess serve(dlxctl, token, serve_dir);
        EXPECT(!serve.address().empty());
        if (!serve.address().empty()) {
            const std::string ctl = dlxctl + " --endpoint http://" + serve.address() +
                                    " --json --token " + token + " ";
            const std::string src = "http://127.0.0.1:" + std::to_string(port) + "/payload.bin";

            auto r = run_capture(ctl + "list");
            EXPECT(r.exit_code == 0);
            auto data = ok_data(r);
            EXPECT(data && data->as_array() && data->as_array()->empty());

            r = run_capture(ctl + "add " + src + " --paused --priority -2 -d " + out_dir.string());
            EXPECT(r.exit_code == 0);
            data = ok_data(r);
            const auto* id_v = data ? data->get("id") : nullptr;
            const std::uint64_t id = (id_v != nullptr) ? id_v->as_u64().value_or(0) : 0;
            EXPECT(id != 0);
            const std::string ids = std::to_string(id);

            r = run_capture(ctl + "status " + ids);
            EXPECT(r.exit_code == 0);
            data = ok_data(r);
            const auto* st = data ? data->get("status") : nullptr;
            EXPECT(st != nullptr && st->as_string() && *st->as_string() == "paused");

            // Duplicate with --unique -> exit 6.
            r = run_capture(ctl + "add " + src + " --paused --unique");
            EXPECT(r.exit_code == 6);
            EXPECT(error_code_of(r) == "duplicate");

            EXPECT(run_capture(ctl + "pause " + ids).exit_code == 0);

            // Start it and wait for completion.
            EXPECT(run_capture(ctl + "start " + ids).exit_code == 0);
            r = run_capture(ctl + "wait " + ids + " --timeout 30");
            EXPECT(r.exit_code == 0);
            std::error_code fec;
            EXPECT(std::filesystem::file_size(out_dir / "payload.bin", fec) == payload.size());

            EXPECT(run_capture(ctl + "remove " + ids).exit_code == 0);
            r = run_capture(ctl + "status " + ids);
            EXPECT(r.exit_code != 0);

            // Wrong token -> auth, exit 4. Missing token -> exit 4. Bad endpoint -> exit 2.
            r = run_capture(dlxctl + " --endpoint http://" + serve.address() +
                            " --json --token wrong-token-0123456789 list");
            EXPECT(r.exit_code == 4);
            EXPECT(error_code_of(r) == "auth");
            r = run_capture("DOWNLOADER_REMOTE_TOKEN= " + dlxctl + " --endpoint http://" +
                            serve.address() + " --json list");
            EXPECT(r.exit_code == 4);
            EXPECT(run_capture(dlxctl + " --endpoint ftp://127.0.0.1 --json --token x list")
                       .exit_code == 2);
            // Token from the environment.
            EXPECT(run_capture("DOWNLOADER_REMOTE_TOKEN=" + token + " " + dlxctl +
                               " --endpoint http://" + serve.address() + " --json list")
                       .exit_code == 0);
            // --video with --audio is a usage error (exit 2).
            EXPECT(run_capture(ctl + "add " + src + " --video --audio").exit_code == 2);

            // doctor sees the running manager and accepts the token.
            r = run_capture(dlxctl + " --endpoint http://" + serve.address() + " --token " +
                            token + " --data-dir " + serve_dir.string() + " --json doctor");
            EXPECT(r.out.find("token accepted") != std::string::npos);

            const std::string endpoint = serve.address();
            EXPECT(serve.stop() == 0);  // graceful Ctrl+C
            // Server gone -> network, exit 3.
            r = run_capture(dlxctl + " --endpoint http://" + endpoint + " --json --token " +
                            token + " list");
            EXPECT(r.exit_code == 3);
        }

        // Discovery: help/schema envelopes and unknown commands.
        auto r = run_capture(dlxctl + " help --json");
        EXPECT(r.exit_code == 0 && ok_data(r).has_value());
        r = run_capture(dlxctl + " schema");
        EXPECT(r.exit_code == 0 && ok_data(r).has_value());
        EXPECT(run_capture(dlxctl + " help add --json").exit_code == 0);
        EXPECT(run_capture(dlxctl + " help no-such-command --json").exit_code == 2);
        EXPECT(run_capture(dlxctl + " no-such-command").exit_code == 2);
    }

    srv.stop();
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);

    if (g_failures > 0) {
        std::cerr << g_failures << " integration test assertions failed.\n";
        return 1;
    }
    std::cout << "All integration_download_e2e tests passed.\n";
    return 0;
}
