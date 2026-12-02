#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/util.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

inline constexpr std::uint32_t kMaxInBytes = 4U * 1024U * 1024U;
inline constexpr std::uint32_t kMaxOutBytes = 1024U * 1024U;

bool read_native_message(std::string& out) {
    std::uint8_t hdr[4]{};
    if (!std::cin.read(reinterpret_cast<char*>(hdr), 4)) return false;
    const std::uint32_t len = static_cast<std::uint32_t>(hdr[0]) |
                              (static_cast<std::uint32_t>(hdr[1]) << 8) |
                              (static_cast<std::uint32_t>(hdr[2]) << 16) |
                              (static_cast<std::uint32_t>(hdr[3]) << 24);
    if (len == 0 || len > kMaxInBytes) return false;
    out.resize(len);
    return static_cast<bool>(std::cin.read(out.data(), static_cast<std::streamsize>(len)));
}

void write_native_message(const dlcore::json::Value& v) {
    const std::string payload = dlcore::json::dump_compact(v);
    if (payload.size() > kMaxOutBytes) return;
    const auto len = static_cast<std::uint32_t>(payload.size());
    const std::uint8_t hdr[4]{
        static_cast<std::uint8_t>(len & 0xFFU),
        static_cast<std::uint8_t>((len >> 8) & 0xFFU),
        static_cast<std::uint8_t>((len >> 16) & 0xFFU),
        static_cast<std::uint8_t>((len >> 24) & 0xFFU),
    };
    std::cout.write(reinterpret_cast<const char*>(hdr), 4);
    std::cout.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    std::cout.flush();
}

}  // namespace

int main() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    const auto state_dir = dlcore::default_state_dir();
    std::string raw;
    while (read_native_message(raw)) {
        const auto parsed = dlcore::json::parse(raw);
        if (!parsed || !parsed.value->is_object()) {
            dlcore::json::Object err;
            err["ok"] = false;
            err["error"] = "invalid native message json";
            write_native_message(dlcore::json::Value(std::move(err)));
            continue;
        }

        const auto ep = dlcore::read_ipc_endpoint(state_dir);
        if (!ep) {
            dlcore::json::Object err;
            err["ok"] = false;
            err["error"] = ep.error();
            write_native_message(dlcore::json::Value(std::move(err)));
            continue;
        }

        dlcore::json::Object req;
        const auto* type_v = parsed.value->get("type");
        const std::string type = (type_v && type_v->as_string()) ? std::string(*type_v->as_string()) : "ping";
        req["cmd"] = type;
        if (type == "add") {
            dlcore::json::Array dls;
            if (const auto* arr = parsed.value->get("downloads"); arr && arr->as_array()) {
                for (const auto& item : *arr->as_array()) {
                    if (item.is_object()) {
                        if (const auto* u = item.get("url"); u && u->as_string() &&
                            (u->as_string()->starts_with("http://") || u->as_string()->starts_with("https://"))) {
                            dls.push_back(item);
                        }
                    }
                }
            } else if (const auto* u = parsed.value->get("url"); u && u->as_string() &&
                       (u->as_string()->starts_with("http://") || u->as_string()->starts_with("https://"))) {
                dls.push_back(*parsed.value);
            }
            req["downloads"] = std::move(dls);
        }

        auto resp = dlcore::send_ipc_request(ep.value(), dlcore::json::Value(std::move(req)));
        if (!resp) {
            dlcore::json::Object err;
            err["ok"] = false;
            err["error"] = resp.error();
            write_native_message(dlcore::json::Value(std::move(err)));
        } else {
            write_native_message(resp.value());
        }
    }
    return 0;
}
