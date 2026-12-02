#include "dlcore/category.hpp"
#include "dlcore/checksum.hpp"
#include "dlcore/http_client.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/limiter.hpp"
#include "dlcore/protocols/protocols.hpp"
#include "dlcore/protocols/sites.hpp"
#include "dlcore/protocols/torrent.hpp"
#include "dlcore/segments.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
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

    if (g_failures > 0) {
        std::cerr << g_failures << " unit test assertions failed.\n";
        return 1;
    }
    std::cout << "All unit_core tests passed.\n";
    return 0;
}
