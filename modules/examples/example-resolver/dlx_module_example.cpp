// dlx-module-example: a tiny external resolver/hook module for Downloader.
//
// Reads one JSON request line on stdin and answers with at most one JSON line.
// Resolve: the output URL is `--base` plus the last path segment of the input URL.
// Copy it as a starting point; see docs/modules.md for the protocol.
//
// Options (all from module.json "command"):
//   --base <url>        prefix for resolved URLs (required to resolve)
//   --header <K:V>      add a response header (repeatable)
//   --filename <name>   suggest a file name
//   --mirror <url>      add a mirror (repeatable)
//   --log <file>        append every request line to <file> (inside the module folder)
//   --skip              answer {"ok":true,"skip":true}
//   --fail <message>    answer {"ok":false,"error":message}
//   test modes (Downloader's own tests only): --sleep, --flood, --garbage
//
// Development-only: built with the tests, never shipped in packages or the installer.
#include "dlcore/json.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using dlcore::json::Array;
using dlcore::json::Object;
using dlcore::json::Value;

struct Options {
    std::optional<std::string> base;
    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<std::string> filename;
    std::vector<std::string> mirrors;
    std::optional<std::string> log;
    bool skip{false};
    std::optional<std::string> fail;
    std::string mode;
};

std::string trim(std::string_view s) {
    const auto b = s.find_first_not_of(" \t");
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(" \t");
    return std::string(s.substr(b, e - b + 1));
}

std::optional<std::string> parse_options(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto value = [&]() -> std::optional<std::string> {
            if (i + 1 >= argc) return std::nullopt;
            return std::string(argv[++i]);
        };
        auto need = [&](std::optional<std::string>& dst) -> std::optional<std::string> {
            dst = value();
            if (!dst) return std::string(arg) + " needs a value";
            return std::nullopt;
        };
        std::optional<std::string> v;
        if (arg == "--base") {
            if (auto e = need(v)) return e;
            o.base = v;
        } else if (arg == "--header") {
            if (auto e = need(v)) return e;
            const auto colon = v->find(':');
            if (colon == std::string::npos) return "--header needs K:V";
            o.headers.emplace_back(trim(std::string_view(*v).substr(0, colon)),
                                   trim(std::string_view(*v).substr(colon + 1)));
        } else if (arg == "--filename") {
            if (auto e = need(v)) return e;
            o.filename = v;
        } else if (arg == "--mirror") {
            if (auto e = need(v)) return e;
            o.mirrors.push_back(*v);
        } else if (arg == "--log") {
            if (auto e = need(v)) return e;
            o.log = v;
        } else if (arg == "--skip") {
            o.skip = true;
        } else if (arg == "--fail") {
            if (auto e = need(v)) return e;
            o.fail = v;
        } else if (arg == "--sleep" || arg == "--flood" || arg == "--garbage") {
            o.mode = std::string(arg);
        } else if (arg == "--stdio") {
            // accepted for compatibility
        } else {
            return "unknown option " + std::string(arg);
        }
    }
    return std::nullopt;
}

Value error_answer(std::string message) {
    Object o;
    o["ok"] = false;
    o["error"] = std::move(message);
    return Value(std::move(o));
}

Value skip_answer() {
    Object o;
    o["ok"] = true;
    o["skip"] = true;
    return Value(std::move(o));
}

Value answer(const Options& o, const Value& request) {
    if (o.fail) return error_answer(*o.fail);
    if (o.skip) return skip_answer();
    if (!o.base) return error_answer("no --base configured");
    std::string_view url;
    if (const auto* u = request.get("url"); u && u->as_string()) url = *u->as_string();
    url = url.substr(0, url.find_first_of("?#"));
    const auto slash = url.rfind('/');
    const std::string_view name = slash == std::string_view::npos ? url : url.substr(slash + 1);
    if (name.empty()) return skip_answer();
    Object headers;
    for (const auto& [k, v] : o.headers) headers[k] = v;
    Array mirrors;
    for (const auto& m : o.mirrors) mirrors.emplace_back(m);
    Object out;
    out["ok"] = true;
    out["url"] = *o.base + std::string(name);
    out["headers"] = std::move(headers);
    out["mirrors"] = std::move(mirrors);
    if (o.filename) out["filename"] = *o.filename;
    return Value(std::move(out));
}

}  // namespace

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    Options o;
    if (auto err = parse_options(argc, argv, o)) {
        std::cout << dlcore::json::dump_compact(error_answer(*err)) << '\n';
        return 0;
    }
    std::string line;
    std::getline(std::cin, line);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (o.log) {
        std::ofstream log(*o.log, std::ios::app | std::ios::binary);
        if (log) log << line << '\n';
    }
    if (o.mode == "--sleep") {
        std::this_thread::sleep_for(std::chrono::seconds(600));
        return 0;
    }
    if (o.mode == "--flood") {
        const std::string chunk(1U << 20U, 'x');
        std::cout << chunk;
        std::cout.flush();
        return 0;
    }
    if (o.mode == "--garbage") {
        std::cout << "hello, not json\n";
        return 0;
    }
    const auto request = dlcore::json::parse(line);
    if (!request) {
        std::cout << dlcore::json::dump_compact(error_answer("request is not JSON")) << '\n';
        return 0;
    }
    std::string_view op;
    if (const auto* v = request.value->get("op"); v && v->as_string()) op = *v->as_string();
    if (op == "resolve") {
        std::cout << dlcore::json::dump_compact(answer(o, *request.value)) << '\n';
    } else if (op == "event") {
        // Events need no answer; a real hook would act on request["path"] here.
    } else {
        std::cout << dlcore::json::dump_compact(error_answer("unknown op")) << '\n';
    }
    std::cout.flush();
    return 0;
}
