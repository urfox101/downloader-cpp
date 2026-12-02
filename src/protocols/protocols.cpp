#include "dlcore/protocols/protocols.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <deque>
#include <fstream>
#include <sstream>
#include <unordered_set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace dlcore::protocols {

std::vector<Capability> capabilities() {
    return {
        {"HTTP/HTTPS multi-connection engine (C++20)", true, "up to 32 segments + dynamic stealing"},
        {"FTP / directory browser (native C++20)", true, "EPSV/PASV, SIZE, MDTM, RETR, NLST"},
        {"Metalink v3 / v4 XML", true, "priority mirrors + multi-hash verification"},
        {"HLS (.m3u8) playlist & segments", true, "master/media playlist parser"},
        {"Webpage link grabber", true, "bounded same-origin HTML crawler"},
        {"BitTorrent / magnet (native C++20)", true, "Bencode, Magnet, HTTP Tracker, BEP-3 Peer Wire"},
        {"YouTube video & audio (InnerTube C++20)", true, "ANDROID_VR / ANDROID / IOS single-video resolver"},
        {"X (Twitter) post video (C++20)", true, "Syndication API MP4/HLS resolver"},
        {"Facebook Reel / video (C++20)", true, "Relay JSON HD/SD MP4 resolver (reel, share/r, fb.watch)"},
        {"Integrity verification (pure C++20)", true, "MD5, SHA-1, SHA-256, SHA-512, BLAKE2b-512"},
    };
}

namespace {

#ifdef _WIN32
using SockT = SOCKET;
inline constexpr SockT kInvalidSock = INVALID_SOCKET;
void close_ftp_sock(SockT s) noexcept {
    if (s != INVALID_SOCKET) closesocket(s);
}
void ensure_ftp_wsa() {
    static struct Init {
        Init() { WSADATA d{}; WSAStartup(MAKEWORD(2, 2), &d); }
    } init;
}
#else
using SockT = int;
inline constexpr SockT kInvalidSock = -1;
void close_ftp_sock(SockT s) noexcept {
    if (s >= 0) ::close(s);
}
void ensure_ftp_wsa() {}
#endif

struct ScopedSock {
    SockT s{kInvalidSock};
    ~ScopedSock() noexcept { close_ftp_sock(s); }
    ScopedSock() = default;
    explicit ScopedSock(SockT v) : s(v) {}
    ScopedSock(const ScopedSock&) = delete;
    ScopedSock& operator=(const ScopedSock&) = delete;
};

Result<SockT> tcp_connect(const std::string& host, std::uint16_t port) {
    ensure_ftp_wsa();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    const std::string pstr = std::to_string(port);
    if (::getaddrinfo(host.c_str(), pstr.c_str(), &hints, &res) != 0 || !res) {
        return Result<SockT>::err("network error: DNS resolve failed for " + host);
    }
    struct Guard { addrinfo* p; ~Guard() { if (p) ::freeaddrinfo(p); } } g{res};
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        SockT s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == kInvalidSock) continue;
        if (::connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) {
            return Result<SockT>::ok(s);
        }
        close_ftp_sock(s);
    }
    return Result<SockT>::err("network error: FTP connect failed to " + host);
}

struct FtpReply {
    int code{0};
    std::string text;
};

Result<FtpReply> read_ftp_reply(SockT sock) {
    std::string acc;
    int first_code = 0;
    bool multiline = false;
    while (acc.size() < 65536) {
        std::string line;
        char ch = 0;
        while (line.size() < 8192) {
            const auto n = ::recv(sock, &ch, 1, 0);
            if (n <= 0) return Result<FtpReply>::err("network error: FTP connection closed");
            line.push_back(ch);
            if (ch == '\n') break;
        }
        acc += line;
        if (line.size() >= 4 && std::isdigit(static_cast<unsigned char>(line[0])) &&
            std::isdigit(static_cast<unsigned char>(line[1])) &&
            std::isdigit(static_cast<unsigned char>(line[2]))) {
            const int code = (line[0] - '0') * 100 + (line[1] - '0') * 10 + (line[2] - '0');
            if (!multiline) {
                first_code = code;
                if (line[3] == '-') {
                    multiline = true;
                } else if (line[3] == ' ') {
                    return Result<FtpReply>::ok(FtpReply{first_code, acc});
                }
            } else if (code == first_code && line[3] == ' ') {
                return Result<FtpReply>::ok(FtpReply{first_code, acc});
            }
        }
    }
    return Result<FtpReply>::err("FTP reply exceeded size limit");
}

Result<FtpReply> ftp_cmd(SockT sock, const std::string& cmd) {
    for (char c : cmd) {
        if (c == '\r' || c == '\n' || c == '\0') {
            return Result<FtpReply>::err("invalid FTP command character");
        }
    }
    const std::string wire = cmd + "\r\n";
    if (::send(sock, wire.data(), static_cast<int>(wire.size()), 0) <= 0) {
        return Result<FtpReply>::err("network error: FTP send failed");
    }
    return read_ftp_reply(sock);
}

std::optional<std::uint16_t> parse_epsv_port(std::string_view reply) {
    const auto lp = reply.find("|||");
    if (lp == std::string_view::npos) return std::nullopt;
    const auto rp = reply.find('|', lp + 3);
    if (rp == std::string_view::npos) return std::nullopt;
    std::uint16_t port = 0;
    const auto sv = reply.substr(lp + 3, rp - (lp + 3));
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), port);
    if (ec != std::errc() || ptr != sv.data() + sv.size() || port == 0) return std::nullopt;
    return port;
}

std::optional<std::uint16_t> parse_pasv_port(std::string_view reply) {
    const auto lp = reply.find('(');
    const auto rp = reply.find(')', lp == std::string_view::npos ? 0 : lp);
    if (lp == std::string_view::npos || rp == std::string_view::npos) return std::nullopt;
    std::array<int, 6> nums{};
    std::size_t idx = 0;
    std::size_t pos = lp + 1;
    while (pos < rp && idx < 6) {
        const auto comma = reply.find(',', pos);
        const auto end = (comma == std::string_view::npos || comma > rp) ? rp : comma;
        int val = 0;
        const auto sv = reply.substr(pos, end - pos);
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
        if (ec != std::errc() || ptr != sv.data() + sv.size() || val < 0 || val > 255) {
            return std::nullopt;
        }
        nums[idx++] = val;
        pos = end + 1;
    }
    if (idx != 6) return std::nullopt;
    return static_cast<std::uint16_t>((nums[4] << 8) | nums[5]);
}

Result<SockT> open_ftp_data(SockT ctrl, const std::string& peer_host) {
    auto r = ftp_cmd(ctrl, "EPSV");
    std::optional<std::uint16_t> port;
    if (r && r.value().code == 229) {
        port = parse_epsv_port(r.value().text);
    }
    if (!port) {
        auto r2 = ftp_cmd(ctrl, "PASV");
        if (!r2 || r2.value().code != 227) {
            return Result<SockT>::err("FTP passive mode failed");
        }
        port = parse_pasv_port(r2.value().text);
    }
    if (!port) return Result<SockT>::err("FTP could not parse passive data port");
    // Always connect to control peer host (prevents FTP bounce/SSRF)
    return tcp_connect(peer_host, *port);
}

}  // namespace

Result<std::vector<std::string>> list_ftp(std::string_view ftp_url, std::stop_token stop) {
    const auto u = parse_url(ftp_url);
    if (!u || u->scheme != "ftp") return Result<std::vector<std::string>>::err("invalid ftp url");
    auto cs = tcp_connect(u->host, u->effective_port().value_or(21));
    if (!cs) return Result<std::vector<std::string>>::err(cs.error());
    ScopedSock ctrl(cs.value());

    auto greet = read_ftp_reply(ctrl.s);
    if (!greet || greet.value().code != 220) return Result<std::vector<std::string>>::err("FTP greeting failed");
    auto usr = ftp_cmd(ctrl.s, "USER anonymous");
    if (!usr) return Result<std::vector<std::string>>::err(usr.error());
    if (usr.value().code == 331) {
        auto pwd = ftp_cmd(ctrl.s, "PASS downloader@example.com");
        if (!pwd || pwd.value().code != 230) return Result<std::vector<std::string>>::err("FTP login failed");
    }
    if (!u->path.empty() && u->path != "/") {
        auto cwd = ftp_cmd(ctrl.s, "CWD " + u->path);
        if (!cwd || cwd.value().code != 250) return Result<std::vector<std::string>>::err("FTP CWD failed");
    }
    auto ds = open_ftp_data(ctrl.s, u->host);
    if (!ds) return Result<std::vector<std::string>>::err(ds.error());
    ScopedSock data(ds.value());

    auto nlst = ftp_cmd(ctrl.s, "NLST");
    if (!nlst || (nlst.value().code != 125 && nlst.value().code != 150)) {
        return Result<std::vector<std::string>>::err("FTP NLST failed");
    }

    std::string listing;
    std::array<char, 4096> buf{};
    while (!stop.stop_requested() && listing.size() < 1024 * 1024) {
        const auto n = ::recv(data.s, buf.data(), static_cast<int>(buf.size()), 0);
        if (n <= 0) break;
        listing.append(buf.data(), static_cast<std::size_t>(n));
    }
    close_ftp_sock(data.s);
    data.s = kInvalidSock;
    (void)read_ftp_reply(ctrl.s);

    std::vector<std::string> entries;
    std::istringstream iss(listing);
    std::string line;
    while (std::getline(iss, line)) {
        const std::string clean = trim_ascii(line);
        if (!clean.empty() && clean != "." && clean != "..") {
            entries.push_back(clean);
        }
    }
    return Result<std::vector<std::string>>::ok(std::move(entries));
}

Result<std::uint64_t> download_ftp(
    std::string_view ftp_url,
    const std::filesystem::path& dest_path,
    RateLimiter* limiter,
    std::stop_token stop) {
    const auto u = parse_url(ftp_url);
    if (!u || u->scheme != "ftp") return Result<std::uint64_t>::err("invalid ftp url");
    auto cs = tcp_connect(u->host, u->effective_port().value_or(21));
    if (!cs) return Result<std::uint64_t>::err(cs.error());
    ScopedSock ctrl(cs.value());

    auto greet = read_ftp_reply(ctrl.s);
    if (!greet || greet.value().code != 220) return Result<std::uint64_t>::err("FTP greeting failed");
    auto usr = ftp_cmd(ctrl.s, "USER anonymous");
    if (!usr) return Result<std::uint64_t>::err(usr.error());
    if (usr.value().code == 331) {
        auto pwd = ftp_cmd(ctrl.s, "PASS downloader@example.com");
        if (!pwd || pwd.value().code != 230) return Result<std::uint64_t>::err("FTP login failed");
    }
    auto typ = ftp_cmd(ctrl.s, "TYPE I");
    if (!typ || typ.value().code != 200) return Result<std::uint64_t>::err("FTP TYPE I failed");

    auto ds = open_ftp_data(ctrl.s, u->host);
    if (!ds) return Result<std::uint64_t>::err(ds.error());
    ScopedSock data(ds.value());

    auto retr = ftp_cmd(ctrl.s, "RETR " + u->path);
    if (!retr || (retr.value().code != 125 && retr.value().code != 150)) {
        return Result<std::uint64_t>::err("FTP RETR failed");
    }

    std::ofstream out(dest_path, std::ios::binary | std::ios::trunc);
    if (!out) return Result<std::uint64_t>::err("cannot open destination file");

    std::uint64_t total = 0;
    std::array<std::uint8_t, 32768> buf{};
    while (!stop.stop_requested()) {
        const auto n = ::recv(data.s, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0);
        if (n <= 0) break;
        if (limiter && !limiter->acquire(static_cast<std::uint64_t>(n), stop)) {
            return Result<std::uint64_t>::err("cancelled");
        }
        out.write(reinterpret_cast<const char*>(buf.data()), n);
        total += static_cast<std::uint64_t>(n);
    }
    out.flush();
    close_ftp_sock(data.s);
    data.s = kInvalidSock;
    auto fin = read_ftp_reply(ctrl.s);
    if (!fin || (fin.value().code != 226 && fin.value().code != 250)) {
        return Result<std::uint64_t>::err("FTP transfer did not complete cleanly");
    }
    return Result<std::uint64_t>::ok(total);
}

// ================= Metalink v3/v4 XML Parser =================
namespace {

std::optional<std::string> xml_attr(std::string_view tag, std::string_view attr_name) {
    const std::string pat = std::string(attr_name) + "=";
    const auto pos = tag.find(pat);
    if (pos == std::string_view::npos) return std::nullopt;
    std::size_t val_start = pos + pat.size();
    if (val_start >= tag.size()) return std::nullopt;
    const char quote = tag[val_start];
    if (quote != '"' && quote != '\'') return std::nullopt;
    const auto end = tag.find(quote, val_start + 1);
    if (end == std::string_view::npos) return std::nullopt;
    return std::string(tag.substr(val_start + 1, end - (val_start + 1)));
}

bool is_safe_metalink_name(std::string_view name) {
    if (name.empty() || name.front() == '/' || name.find('\\') != std::string_view::npos ||
        name.find(':') != std::string_view::npos || name.find('\0') != std::string_view::npos) {
        return false;
    }
    std::size_t start = 0;
    while (start < name.size()) {
        const auto slash = name.find('/', start);
        const auto seg = name.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (seg.empty() || seg == "." || seg == "..") return false;
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

}  // namespace

Result<std::vector<MetalinkFile>> parse_metalink(std::string_view xml) {
    if (xml.size() > 4 * 1024 * 1024) {
        return Result<std::vector<MetalinkFile>>::err("metalink descriptor exceeds 4 MiB");
    }
    std::vector<MetalinkFile> files;
    std::size_t pos = 0;
    while (true) {
        const auto fstart = xml.find("<file", pos);
        if (fstart == std::string_view::npos) break;
        const auto ftag_end = xml.find('>', fstart);
        if (ftag_end == std::string_view::npos) break;
        const auto fend = xml.find("</file>", ftag_end);
        if (fend == std::string_view::npos) break;

        const std::string_view open_tag = xml.substr(fstart, ftag_end - fstart + 1);
        const std::string_view body = xml.substr(ftag_end + 1, fend - (ftag_end + 1));
        pos = fend + 7;

        const auto name = xml_attr(open_tag, "name");
        if (!name || !is_safe_metalink_name(*name)) {
            return Result<std::vector<MetalinkFile>>::err("invalid or unsafe metalink file name");
        }
        MetalinkFile mf;
        mf.name = *name;

        // Parse <size>...</size>
        if (const auto s1 = body.find("<size>"); s1 != std::string_view::npos) {
            if (const auto s2 = body.find("</size>", s1 + 6); s2 != std::string_view::npos) {
                const std::string sz_str = trim_ascii(body.substr(s1 + 6, s2 - (s1 + 6)));
                std::uint64_t sz = 0;
                const auto [ptr, ec] = std::from_chars(sz_str.data(), sz_str.data() + sz_str.size(), sz);
                if (ec == std::errc() && ptr == sz_str.data() + sz_str.size()) mf.size = sz;
            }
        }

        // Parse <url ...>...</url>
        std::size_t upos = 0;
        while (true) {
            const auto u1 = body.find("<url", upos);
            if (u1 == std::string_view::npos) break;
            const auto uend = body.find('>', u1);
            const auto uclose = body.find("</url>", uend == std::string_view::npos ? u1 : uend);
            if (uend == std::string_view::npos || uclose == std::string_view::npos) break;
            const auto utag = body.substr(u1, uend - u1 + 1);
            const std::string uval = trim_ascii(body.substr(uend + 1, uclose - (uend + 1)));
            upos = uclose + 6;
            if (const auto pu = parse_url(uval); pu && pu->userinfo.empty() &&
                (pu->scheme == "http" || pu->scheme == "https" || pu->scheme == "ftp")) {
                std::uint32_t prio = 999999;
                if (const auto p = xml_attr(utag, "priority")) {
                    std::from_chars(p->data(), p->data() + p->size(), prio);
                } else if (const auto pref = xml_attr(utag, "preference")) {
                    std::uint32_t pv = 0;
                    if (std::from_chars(pref->data(), pref->data() + pref->size(), pv).ec == std::errc()) {
                        prio = 1000000U - std::min(pv, 1000000U);
                    }
                }
                mf.urls.push_back(MetalinkUrl{uval, prio});
            }
        }
        std::sort(mf.urls.begin(), mf.urls.end(), [](const auto& a, const auto& b) {
            return a.priority < b.priority;
        });

        // Parse <hash type="...">...</hash> (excluding inside <pieces>)
        std::size_t hpos = 0;
        while (true) {
            const auto h1 = body.find("<hash", hpos);
            if (h1 == std::string_view::npos) break;
            const auto hend = body.find('>', h1);
            const auto hclose = body.find("</hash>", hend == std::string_view::npos ? h1 : hend);
            if (hend == std::string_view::npos || hclose == std::string_view::npos) break;
            const auto htag = body.substr(h1, hend - h1 + 1);
            const std::string hval = to_lower_ascii(trim_ascii(body.substr(hend + 1, hclose - (hend + 1))));
            hpos = hclose + 7;
            if (const auto htype = xml_attr(htag, "type")) {
                mf.hashes.push_back(MetalinkHash{to_lower_ascii(*htype), hval});
            }
        }

        files.push_back(std::move(mf));
    }
    if (files.empty()) {
        return Result<std::vector<MetalinkFile>>::err("metalink contains no <file> entries");
    }
    return Result<std::vector<MetalinkFile>>::ok(std::move(files));
}

// ================= HLS (.m3u8) Playlist Parser =================
Result<HlsPlaylist> parse_hls_playlist(
    std::string_view m3u8_text, std::string_view base_url) {
    if (m3u8_text.size() >= 3 && static_cast<unsigned char>(m3u8_text[0]) == 0xEF &&
        static_cast<unsigned char>(m3u8_text[1]) == 0xBB &&
        static_cast<unsigned char>(m3u8_text[2]) == 0xBF) {
        m3u8_text.remove_prefix(3);
    }
    const auto base = parse_url(base_url);
    if (!base) return Result<HlsPlaylist>::err("invalid HLS base url");

    HlsPlaylist pl;
    std::istringstream iss{std::string(m3u8_text)};
    std::string line;
    bool saw_header = false;
    bool pending_variant = false;
    HlsVariant cur_var;
    bool pending_seg = false;
    double cur_dur = 0.0;
    std::optional<std::string> key_method, key_uri, key_iv;
    std::uint64_t seq = 0;

    while (std::getline(iss, line)) {
        const std::string s = trim_ascii(line);
        if (s.empty()) continue;
        if (!saw_header) {
            if (s != "#EXTM3U") return Result<HlsPlaylist>::err("HLS playlist missing #EXTM3U header");
            saw_header = true;
            continue;
        }
        if (s.starts_with("#EXT-X-DISCONTINUITY") || s.starts_with("#EXT-X-I-FRAMES-ONLY") ||
            s.starts_with("#EXT-X-PART:") || s.starts_with("#EXT-X-SKIP:") || s.starts_with("#EXT-X-GAP")) {
            return Result<HlsPlaylist>::err("unsupported HLS tag: " + s);
        }
        if (s.starts_with("#EXT-X-TARGETDURATION:")) {
            try { pl.target_duration = std::stod(s.substr(22)); } catch (...) {}
        } else if (s.starts_with("#EXT-X-MEDIA-SEQUENCE:")) {
            const auto sv = std::string_view(s).substr(22);
            std::from_chars(sv.data(), sv.data() + sv.size(), pl.media_sequence);
            seq = pl.media_sequence;
        } else if (s == "#EXT-X-ENDLIST") {
            pl.end_list = true;
        } else if (s.starts_with("#EXT-X-KEY:")) {
            const std::string_view attrs = std::string_view(s).substr(11);
            if (attrs.find("METHOD=SAMPLE-AES") != std::string_view::npos) {
                return Result<HlsPlaylist>::err("unsupported HLS encryption: SAMPLE-AES");
            }
            if (attrs.find("METHOD=NONE") != std::string_view::npos) {
                key_method.reset(); key_uri.reset(); key_iv.reset();
            } else if (attrs.find("METHOD=AES-128") != std::string_view::npos) {
                key_method = "AES-128";
                if (const auto u = attrs.find("URI=\""); u != std::string_view::npos) {
                    if (const auto e = attrs.find('"', u + 5); e != std::string_view::npos) {
                        if (auto ru = resolve_relative_url(*base, attrs.substr(u + 5, e - (u + 5)))) {
                            key_uri = ru->to_string();
                        }
                    }
                }
            }
        } else if (s.starts_with("#EXT-X-STREAM-INF:")) {
            pl.is_master = true;
            pending_variant = true;
            cur_var = HlsVariant{};
            const auto bw = s.find("BANDWIDTH=");
            if (bw != std::string::npos) {
                std::size_t end = s.find(',', bw + 10);
                const auto sv = std::string_view(s).substr(bw + 10, end == std::string::npos ? std::string::npos : end - (bw + 10));
                std::from_chars(sv.data(), sv.data() + sv.size(), cur_var.bandwidth);
            }
        } else if (s.starts_with("#EXTINF:")) {
            pending_seg = true;
            const auto comma = s.find(',', 8);
            try {
                cur_dur = std::stod(s.substr(8, comma == std::string::npos ? std::string::npos : comma - 8));
            } catch (...) {
                cur_dur = 0.0;
            }
        } else if (s.front() != '#') {
            auto resolved = resolve_relative_url(*base, s);
            if (!resolved) continue;
            if (pending_variant) {
                cur_var.uri = resolved->to_string();
                pl.variants.push_back(std::move(cur_var));
                pending_variant = false;
            } else if (pending_seg) {
                HlsSegment seg;
                seg.uri = resolved->to_string();
                seg.duration = cur_dur;
                seg.sequence = seq++;
                seg.key_method = key_method;
                seg.key_uri = key_uri;
                seg.key_iv = key_iv;
                pl.segments.push_back(std::move(seg));
                pending_seg = false;
            }
        }
    }
    if (!saw_header) return Result<HlsPlaylist>::err("empty HLS playlist");
    std::sort(pl.variants.begin(), pl.variants.end(), [](const auto& a, const auto& b) {
        return a.bandwidth > b.bandwidth;
    });
    return Result<HlsPlaylist>::ok(std::move(pl));
}

// ================= HTML Link Grabber =================
std::vector<std::string> extract_html_links(
    std::string_view html, const ParsedUrl& base_url) {
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;

    auto decode_entities = [](std::string s) {
        const std::array<std::pair<std::string_view, std::string_view>, 5> kEnt{{
            {"&amp;", "&"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&lt;", "<"}, {"&gt;", ">"},
        }};
        for (const auto& [from, to] : kEnt) {
            for (std::size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) {
                s.replace(p, from.size(), to);
            }
        }
        return s;
    };

    const std::string lower = to_lower_ascii(html);
    std::size_t pos = 0;
    while (pos < lower.size() && out.size() < 4096) {
        const auto lt = lower.find('<', pos);
        if (lt == std::string::npos) break;
        if (lower.compare(lt, 4, "<!--") == 0) {
            const auto end = lower.find("-->", lt + 4);
            pos = (end == std::string::npos) ? lower.size() : end + 3;
            continue;
        }
        const auto gt = lower.find('>', lt + 1);
        if (gt == std::string::npos) break;
        const std::string_view tag_lower = std::string_view(lower).substr(lt + 1, gt - lt - 1);
        const std::string_view tag_orig = html.substr(lt + 1, gt - lt - 1);
        pos = gt + 1;

        if (tag_lower.starts_with("script")) {
            const auto end = lower.find("</script>", pos);
            pos = (end == std::string::npos) ? lower.size() : end + 9;
            continue;
        }
        if (tag_lower.starts_with("style")) {
            const auto end = lower.find("</style>", pos);
            pos = (end == std::string::npos) ? lower.size() : end + 8;
            continue;
        }

        const auto sp = tag_lower.find_first_of(" \t\r\n/");
        const std::string_view name = (sp == std::string_view::npos) ? tag_lower : tag_lower.substr(0, sp);
        std::string_view attr;
        if (name == "a" || name == "area" || name == "link") attr = "href=";
        else if (name == "img" || name == "audio" || name == "video" || name == "source" || name == "iframe") attr = "src=";
        else continue;

        const auto apos = tag_lower.find(attr);
        if (apos == std::string_view::npos) continue;
        std::size_t vstart = apos + attr.size();
        while (vstart < tag_orig.size() && std::isspace(static_cast<unsigned char>(tag_orig[vstart]))) ++vstart;
        if (vstart >= tag_orig.size()) continue;
        std::string raw;
        if (tag_orig[vstart] == '"' || tag_orig[vstart] == '\'') {
            const char q = tag_orig[vstart++];
            const auto vend = tag_orig.find(q, vstart);
            if (vend == std::string_view::npos) continue;
            raw = std::string(tag_orig.substr(vstart, vend - vstart));
        } else {
            const auto vend = tag_orig.find_first_of(" \t\r\n>", vstart);
            raw = std::string(tag_orig.substr(vstart, vend == std::string_view::npos ? std::string_view::npos : vend - vstart));
        }
        raw = decode_entities(trim_ascii(raw));
        if (raw.empty() || raw.starts_with("javascript:") || raw.starts_with("mailto:") || raw.starts_with("#")) {
            continue;
        }
        if (const auto resolved = resolve_relative_url(base_url, raw)) {
            if (resolved->scheme == "http" || resolved->scheme == "https") {
                const std::string s = resolved->to_string();
                if (seen.insert(s).second) out.push_back(s);
            }
        }
    }
    return out;
}

Result<std::vector<std::string>> crawl_links(
    IHttpClient& http,
    std::string_view start_url,
    std::uint32_t max_depth,
    std::uint32_t max_pages,
    std::stop_token stop) {
    const auto root = parse_url(start_url);
    if (!root || (root->scheme != "http" && root->scheme != "https")) {
        return Result<std::vector<std::string>>::err("invalid crawl start url");
    }
    max_depth = std::min(max_depth, 8U);
    max_pages = std::clamp(max_pages, 1U, 128U);

    std::deque<std::pair<std::string, std::uint32_t>> queue;
    std::unordered_set<std::string> visited;
    std::vector<std::string> discovered;
    std::unordered_set<std::string> discovered_set;

    queue.emplace_back(root->to_string(), 0U);
    visited.insert(root->to_string());
    std::uint32_t pages = 0;

    while (!queue.empty() && pages < max_pages && !stop.stop_requested()) {
        auto [url, depth] = std::move(queue.front());
        queue.pop_front();
        ++pages;

        HttpRequest req;
        req.url = url;
        auto resp = http.send(req, stop);
        if (!resp || !resp.value().is_success() || !resp.value().body) continue;
        const auto cur_parsed = parse_url(resp.value().final_url);
        if (!cur_parsed || !same_origin(*root, *cur_parsed)) continue;

        auto body = read_body_limited(*resp.value().body, 2 * 1024 * 1024, stop);
        if (!body) continue;

        for (const auto& link : extract_html_links(body.value(), *cur_parsed)) {
            if (discovered_set.insert(link).second) {
                discovered.push_back(link);
            }
            if (depth < max_depth) {
                if (const auto lp = parse_url(link); lp && same_origin(*root, *lp)) {
                    if (visited.insert(link).second) {
                        queue.emplace_back(link, depth + 1);
                    }
                }
            }
        }
    }
    return Result<std::vector<std::string>>::ok(std::move(discovered));
}

}  // namespace dlcore::protocols
