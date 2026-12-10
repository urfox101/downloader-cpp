#include "dlcore/protocols/torrent.hpp"
#include "dlcore/checksum.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>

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

namespace dlcore::protocols::torrent {

namespace {

inline constexpr std::size_t kMaxTorrentBytes = 8 * 1024 * 1024;
inline constexpr std::uint32_t kBlockSize = 16384;

class BParser {
public:
    BParser(std::string_view in, std::size_t max_depth) : in_(in), max_depth_(max_depth) {}

    BencodeParseResult parse(std::size_t depth = 0) {
        if (depth > max_depth_) return {std::nullopt, pos_, "bencode nesting depth exceeded"};
        if (pos_ >= in_.size()) return {std::nullopt, pos_, "unexpected end of bencode"};
        const char c = in_[pos_];
        if (c == 'i') return parse_int();
        if (c == 'l') return parse_list(depth + 1);
        if (c == 'd') return parse_dict(depth + 1);
        if (std::isdigit(static_cast<unsigned char>(c))) return parse_bytes();
        return {std::nullopt, pos_, "invalid bencode token"};
    }

    [[nodiscard]] std::size_t pos() const noexcept { return pos_; }
    [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> info_span() const noexcept {
        return info_span_;
    }

private:
    BencodeParseResult parse_int() {
        ++pos_;  // skip 'i'
        const auto end = in_.find('e', pos_);
        if (end == std::string_view::npos) return {std::nullopt, pos_, "unterminated bencode int"};
        const auto sv = in_.substr(pos_, end - pos_);
        std::int64_t val = 0;
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
        if (ec != std::errc() || ptr != sv.data() + sv.size()) {
            return {std::nullopt, pos_, "invalid bencode integer"};
        }
        pos_ = end + 1;
        return {BValue{val}, pos_, {}};
    }

    BencodeParseResult parse_bytes() {
        const auto colon = in_.find(':', pos_);
        if (colon == std::string_view::npos) return {std::nullopt, pos_, "missing ':' in bencode string"};
        const auto len_sv = in_.substr(pos_, colon - pos_);
        std::size_t len = 0;
        const auto [ptr, ec] = std::from_chars(len_sv.data(), len_sv.data() + len_sv.size(), len);
        if (ec != std::errc() || ptr != len_sv.data() + len_sv.size()) {
            return {std::nullopt, pos_, "invalid bencode string length"};
        }
        pos_ = colon + 1;
        // pos_ <= in_.size() here; `pos_ + len` could wrap for a huge length prefix.
        if (len > in_.size() - pos_) return {std::nullopt, pos_, "truncated bencode byte string"};
        std::string out(in_.substr(pos_, len));
        pos_ += len;
        return {BValue{std::move(out)}, pos_, {}};
    }

    BencodeParseResult parse_list(std::size_t depth) {
        ++pos_;  // skip 'l'
        BValue::List list;
        while (pos_ < in_.size() && in_[pos_] != 'e') {
            auto elem = parse(depth);
            if (!elem) return elem;
            list.push_back(std::move(*elem.value));
        }
        if (pos_ >= in_.size() || in_[pos_] != 'e') {
            return {std::nullopt, pos_, "unterminated bencode list"};
        }
        ++pos_;
        return {BValue{std::move(list)}, pos_, {}};
    }

    BencodeParseResult parse_dict(std::size_t depth) {
        ++pos_;  // skip 'd'
        BValue::Dict dict;
        while (pos_ < in_.size() && in_[pos_] != 'e') {
            auto k = parse_bytes();
            if (!k) return k;
            const std::string key = std::get<std::string>(std::move(k.value->data));
            const std::size_t val_start = pos_;
            auto v = parse(depth);
            if (!v) return v;
            const std::size_t val_end = pos_;
            if (depth == 1 && key == "info") {
                info_span_ = std::make_pair(val_start, val_end);
            }
            dict.insert_or_assign(key, std::move(*v.value));
        }
        if (pos_ >= in_.size() || in_[pos_] != 'e') {
            return {std::nullopt, pos_, "unterminated bencode dict"};
        }
        ++pos_;
        return {BValue{std::move(dict)}, pos_, {}};
    }

    std::string_view in_;
    std::size_t pos_{0};
    std::size_t max_depth_{64};
    std::optional<std::pair<std::size_t, std::size_t>> info_span_;
};

void encode_impl(std::string& out, const BValue& v) {
    if (const auto* i = v.as_int()) {
        out += "i" + std::to_string(*i) + "e";
    } else if (const auto* s = v.as_bytes()) {
        out += std::to_string(s->size()) + ":" + *s;
    } else if (const auto* l = v.as_list()) {
        out.push_back('l');
        for (const auto& elem : *l) encode_impl(out, elem);
        out.push_back('e');
    } else if (const auto* d = v.as_dict()) {
        out.push_back('d');
        for (const auto& [k, val] : *d) {
            out += std::to_string(k.size()) + ":" + k;
            encode_impl(out, val);
        }
        out.push_back('e');
    }
}

std::optional<std::array<std::uint8_t, 20>> hex_to_hash20(std::string_view hex) {
    if (hex.size() != 40) return std::nullopt;
    auto hv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + c - 'a';
        if (c >= 'A' && c <= 'F') return 10 + c - 'A';
        return -1;
    };
    std::array<std::uint8_t, 20> out{};
    for (std::size_t i = 0; i < 20; ++i) {
        const int hi = hv(hex[i * 2]);
        const int lo = hv(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return out;
}

std::optional<std::array<std::uint8_t, 20>> base32_to_hash20(std::string_view b32) {
    if (b32.size() != 32) return std::nullopt;
    std::array<std::uint8_t, 20> out{};
    std::uint32_t acc = 0;
    int bits = 0;
    std::size_t idx = 0;
    for (unsigned char c : b32) {
        int v = -1;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a';
        else if (c >= '2' && c <= '7') v = 26 + (c - '2');
        if (v < 0) return std::nullopt;
        acc = (acc << 5) | static_cast<std::uint32_t>(v);
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            out[idx++] = static_cast<std::uint8_t>((acc >> bits) & 0xFFU);
        }
    }
    return out;
}

std::string percent_encode_bytes(std::span<const std::uint8_t> data) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(data.size() * 3);
    for (std::uint8_t b : data) {
        if ((b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') ||
            b == '-' || b == '_' || b == '.' || b == '~') {
            out.push_back(static_cast<char>(b));
        } else {
            out.push_back('%');
            out.push_back(kHex[(b >> 4) & 0x0F]);
            out.push_back(kHex[b & 0x0F]);
        }
    }
    return out;
}

std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

void write_be32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFU);
    p[3] = static_cast<std::uint8_t>(v & 0xFFU);
}

#ifdef _WIN32
using BtSock = SOCKET;
inline constexpr BtSock kBadSock = INVALID_SOCKET;
void close_bt_sock(BtSock s) noexcept { if (s != INVALID_SOCKET) closesocket(s); }
void ensure_bt_wsa() {
    static struct Init { Init() { WSADATA d{}; WSAStartup(MAKEWORD(2, 2), &d); } } i;
}
#else
using BtSock = int;
inline constexpr BtSock kBadSock = -1;
void close_bt_sock(BtSock s) noexcept { if (s >= 0) ::close(s); }
void ensure_bt_wsa() {}
#endif

bool send_all(BtSock s, const std::uint8_t* data, std::size_t len) {
    std::size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        const int n = ::send(s, reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
#else
        const ssize_t n = ::send(s, data + sent, len - sent, MSG_NOSIGNAL);
#endif
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool recv_exact(BtSock s, std::uint8_t* dst, std::size_t len) {
    std::size_t got = 0;
    while (got < len) {
        const auto n = ::recv(s, reinterpret_cast<char*>(dst + got), static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace

BencodeParseResult bencode_parse(std::string_view input, std::size_t max_depth) {
    BParser p(input, max_depth);
    return p.parse(0);
}

std::string bencode_encode(const BValue& v) {
    std::string out;
    encode_impl(out, v);
    return out;
}

Result<TorrentMeta> parse_torrent_bytes(std::span<const std::uint8_t> bytes) {
    if (bytes.size() > kMaxTorrentBytes) {
        return Result<TorrentMeta>::err("torrent descriptor exceeds 8 MiB");
    }
    const std::string_view sv(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    BParser parser(sv, 64);
    auto root = parser.parse(0);
    if (!root || !root.value->as_dict() || !parser.info_span()) {
        return Result<TorrentMeta>::err("invalid torrent bencode or missing info dictionary");
    }

    const auto [info_start, info_end] = *parser.info_span();
    Sha1Hasher sha1;
    sha1.update(bytes.subspan(info_start, info_end - info_start));
    const auto ih = sha1.finalize();

    TorrentMeta meta;
    meta.info_hash = ih;
    meta.info_hash_hex = to_hex_lower(ih);

    if (const auto* ann = root.value->get("announce"); ann && ann->as_bytes()) {
        meta.trackers.push_back(*ann->as_bytes());
    }
    if (const auto* al = root.value->get("announce-list"); al && al->as_list()) {
        for (const auto& tier : *al->as_list()) {
            if (const auto* tl = tier.as_list()) {
                for (const auto& u : *tl) {
                    if (const auto* us = u.as_bytes()) meta.trackers.push_back(*us);
                }
            }
        }
    }

    const auto* info = root.value->get("info");
    if (!info || !info->as_dict()) {
        return Result<TorrentMeta>::err("invalid torrent info dictionary");
    }
    const auto* name = info->get("name");
    const auto* plen = info->get("piece length");
    const auto* pieces = info->get("pieces");
    if (!name || !name->as_bytes() || !plen || !plen->as_int() || *plen->as_int() <= 0 ||
        !pieces || !pieces->as_bytes() || (pieces->as_bytes()->size() % 20 != 0)) {
        return Result<TorrentMeta>::err("torrent info missing name, piece length, or valid pieces");
    }

    meta.name = sanitize_filename(*name->as_bytes());
    meta.piece_length = static_cast<std::uint64_t>(*plen->as_int());
    // The peer protocol addresses blocks inside a piece with 32-bit offsets.
    if (meta.piece_length > 0xFFFFFFFFULL) {
        return Result<TorrentMeta>::err("torrent piece length is too large");
    }
    const std::string& pbytes = *pieces->as_bytes();
    const std::size_t num_pieces = pbytes.size() / 20;
    meta.piece_hashes.resize(num_pieces);
    for (std::size_t i = 0; i < num_pieces; ++i) {
        std::memcpy(meta.piece_hashes[i].data(), pbytes.data() + i * 20, 20);
    }

    if (const auto* files = info->get("files"); files && files->as_list()) {
        for (const auto& f : *files->as_list()) {
            const auto* flen = f.get("length");
            const auto* fpath = f.get("path");
            if (!flen || !flen->as_int() || *flen->as_int() < 0 || !fpath || !fpath->as_list()) {
                return Result<TorrentMeta>::err("invalid multi-file entry in torrent");
            }
            std::filesystem::path rel(meta.name);
            for (const auto& seg : *fpath->as_list()) {
                if (!seg.as_bytes() || seg.as_bytes()->empty()) {
                    return Result<TorrentMeta>::err("invalid path segment in torrent");
                }
                rel /= sanitize_filename(*seg.as_bytes());
            }
            const auto len = static_cast<std::uint64_t>(*flen->as_int());
            if (len > std::numeric_limits<std::uint64_t>::max() - meta.total_length) {
                return Result<TorrentMeta>::err("torrent file lengths overflow");
            }
            meta.files.push_back(TorrentFileEntry{std::move(rel), len});
            meta.total_length += len;
        }
    } else if (const auto* len = info->get("length"); len && len->as_int() && *len->as_int() >= 0) {
        meta.total_length = static_cast<std::uint64_t>(*len->as_int());
        meta.files.push_back(TorrentFileEntry{std::filesystem::path(meta.name), meta.total_length});
    } else {
        return Result<TorrentMeta>::err("torrent info missing length/files");
    }

    // BEP 3: one hash per piece, the last piece possibly short. download_from_peers sizes
    // its buffer from total_length and copies a piece per hash, so a mismatch would write
    // past the buffer.
    const std::uint64_t expected_pieces =
        meta.total_length / meta.piece_length + (meta.total_length % meta.piece_length != 0 ? 1 : 0);
    if (expected_pieces != meta.piece_hashes.size()) {
        return Result<TorrentMeta>::err("torrent piece count does not match its length");
    }

    return Result<TorrentMeta>::ok(std::move(meta));
}

Result<TorrentMeta> parse_torrent_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return Result<TorrentMeta>::err("cannot open torrent file: " + path.string());
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parse_torrent_bytes(bytes);
}

Result<MagnetLink> parse_magnet_uri(std::string_view uri) {
    if (!uri.starts_with("magnet:?")) {
        return Result<MagnetLink>::err("invalid magnet URI: missing magnet:? prefix");
    }
    MagnetLink m;
    bool found_hash = false;
    std::string_view q = uri.substr(8);
    while (!q.empty()) {
        const auto amp = q.find('&');
        const auto part = (amp == std::string_view::npos) ? q : q.substr(0, amp);
        const auto eq = part.find('=');
        if (eq != std::string_view::npos) {
            const auto k = part.substr(0, eq);
            const std::string v = percent_decode(part.substr(eq + 1));
            if (k == "xt" && to_lower_ascii(v).starts_with("urn:btih:")) {
                const std::string_view hash_part = std::string_view(v).substr(9);
                std::optional<std::array<std::uint8_t, 20>> decoded;
                if (hash_part.size() == 40) decoded = hex_to_hash20(hash_part);
                else if (hash_part.size() == 32) decoded = base32_to_hash20(hash_part);
                if (decoded) {
                    m.info_hash = *decoded;
                    m.info_hash_hex = to_hex_lower(*decoded);
                    found_hash = true;
                }
            } else if (k == "dn" && !v.empty()) {
                m.display_name = sanitize_filename(v);
            } else if (k == "tr" && !v.empty()) {
                m.trackers.push_back(v);
            } else if (k == "x.pe") {
                const auto colon = v.rfind(':');
                if (colon != std::string::npos) {
                    std::uint16_t port = 0;
                    const auto psv = std::string_view(v).substr(colon + 1);
                    const auto [ptr, ec] = std::from_chars(psv.data(), psv.data() + psv.size(), port);
                    if (ec == std::errc() && ptr == psv.data() + psv.size() && port > 0) {
                        m.initial_peers.push_back(PeerEndpoint{v.substr(0, colon), port});
                    }
                }
            }
        }
        if (amp == std::string_view::npos) break;
        q = q.substr(amp + 1);
    }
    if (!found_hash) {
        return Result<MagnetLink>::err("invalid magnet URI: missing valid btih info_hash");
    }
    return Result<MagnetLink>::ok(std::move(m));
}

Result<std::vector<PeerEndpoint>> announce_http_tracker(
    IHttpClient& http,
    std::string_view tracker_url,
    const std::array<std::uint8_t, 20>& info_hash,
    std::string_view peer_id,
    std::uint64_t left_bytes,
    std::stop_token stop) {
    std::string url(tracker_url);
    url += (url.find('?') == std::string::npos) ? "?" : "&";
    url += "info_hash=" + percent_encode_bytes(info_hash);
    url += "&peer_id=" + percent_encode_bytes(
                             std::span<const std::uint8_t>(
                                 reinterpret_cast<const std::uint8_t*>(peer_id.data()),
                                 std::min<std::size_t>(peer_id.size(), 20)));
    url += "&port=6881&uploaded=0&downloaded=0&compact=1&left=" + std::to_string(left_bytes);

    HttpRequest req;
    req.url = url;
    auto resp = http.send(req, stop);
    if (!resp) return Result<std::vector<PeerEndpoint>>::err(resp.error());
    if (!resp.value().is_success() || !resp.value().body) {
        return Result<std::vector<PeerEndpoint>>::err("tracker returned HTTP error");
    }
    auto body = read_body_limited(*resp.value().body, 1024 * 1024, stop);
    if (!body) return Result<std::vector<PeerEndpoint>>::err(body.error());

    const auto parsed = bencode_parse(body.value());
    if (!parsed || !parsed.value->as_dict()) {
        return Result<std::vector<PeerEndpoint>>::err("invalid tracker bencode response");
    }
    if (const auto* fail = parsed.value->get("failure reason"); fail && fail->as_bytes()) {
        return Result<std::vector<PeerEndpoint>>::err("tracker error: " + *fail->as_bytes());
    }

    std::vector<PeerEndpoint> peers;
    if (const auto* p = parsed.value->get("peers")) {
        if (const auto* compact = p->as_bytes(); compact && (compact->size() % 6 == 0)) {
            for (std::size_t i = 0; i < compact->size(); i += 6) {
                const auto* b = reinterpret_cast<const std::uint8_t*>(compact->data() + i);
                std::string ip = std::to_string(b[0]) + "." + std::to_string(b[1]) + "." +
                                 std::to_string(b[2]) + "." + std::to_string(b[3]);
                const auto port = static_cast<std::uint16_t>((b[4] << 8) | b[5]);
                if (port > 0) peers.push_back(PeerEndpoint{std::move(ip), port});
            }
        } else if (const auto* plist = p->as_list()) {
            for (const auto& entry : *plist) {
                const auto* ip = entry.get("ip");
                const auto* port = entry.get("port");
                if (ip && ip->as_bytes() && port && port->as_int() && *port->as_int() > 0) {
                    peers.push_back(PeerEndpoint{*ip->as_bytes(), static_cast<std::uint16_t>(*port->as_int())});
                }
            }
        }
    }
    return Result<std::vector<PeerEndpoint>>::ok(std::move(peers));
}

Result<std::uint64_t> download_from_peers(
    const TorrentMeta& meta,
    const std::vector<PeerEndpoint>& peers,
    const std::filesystem::path& output_dir,
    RateLimiter* limiter,
    std::stop_token stop) {
    if (peers.empty()) {
        return Result<std::uint64_t>::err("torrent: no peers available");
    }
    // TorrentMeta is a plain struct: re-check what the piece loop below relies on (every
    // piece offset lies inside full_data) instead of trusting the caller.
    if (meta.piece_length == 0 || meta.piece_length > 0xFFFFFFFFULL ||
        meta.total_length / meta.piece_length + (meta.total_length % meta.piece_length != 0 ? 1 : 0) !=
            meta.piece_hashes.size()) {
        return Result<std::uint64_t>::err("torrent: piece count does not match its length");
    }
    std::uint64_t file_sum = 0;
    for (const auto& f : meta.files) {
        if (f.length > meta.total_length - file_sum) {
            return Result<std::uint64_t>::err("torrent: file lengths exceed the total length");
        }
        file_sum += f.length;
    }
    ensure_bt_wsa();

    const std::string peer_id = "-DC0900-" + generate_random_hex(6);
    std::vector<std::uint8_t> full_data(meta.total_length, 0);
    std::vector<bool> have_piece(meta.piece_hashes.size(), false);
    std::size_t completed_pieces = 0;

    for (const auto& peer : peers) {
        if (completed_pieces == meta.piece_hashes.size() || stop.stop_requested()) break;

        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        const std::string pstr = std::to_string(peer.port);
        if (::getaddrinfo(peer.ip.c_str(), pstr.c_str(), &hints, &res) != 0 || !res) continue;

        BtSock sock = kBadSock;
        for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
            BtSock s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (s == kBadSock) continue;
            if (::connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) {
                sock = s;
                break;
            }
            close_bt_sock(s);
        }
        ::freeaddrinfo(res);
        if (sock == kBadSock) continue;

        struct SockGuard {
            BtSock s;
            ~SockGuard() noexcept { close_bt_sock(s); }
        } guard{sock};

        // BEP-3 68-byte Handshake
        std::array<std::uint8_t, 68> hs{};
        hs[0] = 19;
        std::memcpy(hs.data() + 1, "BitTorrent protocol", 19);
        std::memcpy(hs.data() + 28, meta.info_hash.data(), 20);
        std::memcpy(hs.data() + 48, peer_id.data(), 20);
        if (!send_all(sock, hs.data(), hs.size())) continue;

        std::array<std::uint8_t, 68> peer_hs{};
        if (!recv_exact(sock, peer_hs.data(), peer_hs.size())) continue;
        if (peer_hs[0] != 19 || std::memcmp(peer_hs.data() + 28, meta.info_hash.data(), 20) != 0) {
            continue;
        }

        // Send Interested (len=1, id=2)
        const std::array<std::uint8_t, 5> interested{0, 0, 0, 1, 2};
        if (!send_all(sock, interested.data(), interested.size())) continue;

        // Wait for Unchoke (id=1), skipping Bitfield (5) / Have (4) / Keepalive (len=0)
        bool unchoked = false;
        while (!unchoked && !stop.stop_requested()) {
            std::array<std::uint8_t, 4> len_buf{};
            if (!recv_exact(sock, len_buf.data(), 4)) break;
            const std::uint32_t mlen = read_be32(len_buf.data());
            if (mlen == 0) continue;
            if (mlen > 2 * 1024 * 1024) break;
            std::vector<std::uint8_t> payload(mlen);
            if (!recv_exact(sock, payload.data(), mlen)) break;
            if (payload[0] == 1) unchoked = true;
        }
        if (!unchoked) continue;

        // Request each missing piece in 16 KiB blocks
        for (std::size_t pi = 0; pi < meta.piece_hashes.size() && !stop.stop_requested(); ++pi) {
            if (have_piece[pi]) continue;
            const std::uint64_t piece_offset = static_cast<std::uint64_t>(pi) * meta.piece_length;
            const std::uint64_t piece_len =
                std::min<std::uint64_t>(meta.piece_length, meta.total_length - piece_offset);
            std::vector<std::uint8_t> piece_buf(piece_len, 0);

            bool piece_ok = true;
            for (std::uint64_t begin = 0; begin < piece_len; begin += kBlockSize) {
                const auto blen = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(kBlockSize, piece_len - begin));
                std::array<std::uint8_t, 17> req_msg{};
                write_be32(req_msg.data(), 13);
                req_msg[4] = 6;  // Request
                write_be32(req_msg.data() + 5, static_cast<std::uint32_t>(pi));
                write_be32(req_msg.data() + 9, static_cast<std::uint32_t>(begin));
                write_be32(req_msg.data() + 13, blen);
                if (!send_all(sock, req_msg.data(), req_msg.size())) {
                    piece_ok = false;
                    break;
                }

                // Read until Piece (id=7) arrives
                bool got_block = false;
                while (!got_block && !stop.stop_requested()) {
                    std::array<std::uint8_t, 4> len_buf{};
                    if (!recv_exact(sock, len_buf.data(), 4)) break;
                    const std::uint32_t mlen = read_be32(len_buf.data());
                    if (mlen == 0) continue;
                    if (mlen > 2 * 1024 * 1024) break;
                    std::vector<std::uint8_t> msg(mlen);
                    if (!recv_exact(sock, msg.data(), mlen)) break;
                    if (msg[0] == 7 && mlen >= 9) {
                        const std::uint32_t r_idx = read_be32(msg.data() + 1);
                        const std::uint32_t r_beg = read_be32(msg.data() + 5);
                        const std::size_t data_len = mlen - 9;
                        if (r_idx == pi && r_beg == begin && data_len == blen) {
                            if (limiter && !limiter->acquire(data_len, stop)) {
                                return Result<std::uint64_t>::err("cancelled");
                            }
                            std::memcpy(piece_buf.data() + begin, msg.data() + 9, data_len);
                            got_block = true;
                        }
                    }
                }
                if (!got_block) {
                    piece_ok = false;
                    break;
                }
            }

            if (!piece_ok) break;
            // Verify piece SHA-1 hash
            // hash_bytes uses the platform SHA-1 (CNG / OpenSSL), several times faster
            // than Sha1Hasher on whole pieces.
            if (hash_bytes(piece_buf, HashAlgo::Sha1) != to_hex_lower(meta.piece_hashes[pi])) {
                return Result<std::uint64_t>::err(
                    "verification failed: torrent piece " + std::to_string(pi) + " SHA-1 mismatch");
            }
            std::memcpy(full_data.data() + piece_offset, piece_buf.data(), piece_buf.size());
            have_piece[pi] = true;
            ++completed_pieces;
        }
    }

    if (stop.stop_requested()) return Result<std::uint64_t>::err("cancelled");
    if (completed_pieces != meta.piece_hashes.size()) {
        return Result<std::uint64_t>::err("torrent: could not complete all pieces from peers");
    }

    // Write verified files to output_dir
    std::uint64_t cursor = 0;
    for (const auto& f : meta.files) {
        const auto dest = output_dir / f.relative_path;
        std::error_code ec;
        std::filesystem::create_directories(dest.parent_path(), ec);
        std::ofstream out(dest, std::ios::binary | std::ios::trunc);
        if (!out) return Result<std::uint64_t>::err("cannot write torrent output file: " + dest.string());
        if (f.length > 0) {
            out.write(reinterpret_cast<const char*>(full_data.data() + cursor),
                      static_cast<std::streamsize>(f.length));
        }
        cursor += f.length;
    }
    return Result<std::uint64_t>::ok(meta.total_length);
}

}  // namespace dlcore::protocols::torrent
