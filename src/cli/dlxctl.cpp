#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/protocols/protocols.hpp"
#include "dlcore/util.hpp"

#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

void emit_ok(const dlcore::json::Value& data, bool json_mode, const std::string& human) {
    if (json_mode) {
        dlcore::json::Object env;
        env["ok"] = true;
        env["data"] = data;
        std::cout << dlcore::json::dump_compact(dlcore::json::Value(std::move(env))) << '\n';
    } else if (!human.empty()) {
        std::cout << human << '\n';
    }
}

int emit_err(std::string_view code, const std::string& msg, bool json_mode) {
    if (json_mode) {
        dlcore::json::Object err;
        err["code"] = std::string(code);
        err["message"] = msg;
        dlcore::json::Object env;
        env["ok"] = false;
        env["error"] = std::move(err);
        std::cout << dlcore::json::dump_compact(dlcore::json::Value(std::move(env))) << '\n';
    } else {
        std::cerr << "error (" << code << "): " << msg << '\n';
    }
    return dlcore::exit_code_for_error(code);
}

void print_help() {
    std::cout << "dlxctl " << dlcore::kAppVersion << " - Control and diagnostics CLI\n"
              << "Usage: dlxctl [--data-dir DIR] [--json] <command> [args...]\n\n"
              << "Commands:\n"
              << "  list                     List persisted downloads\n"
              << "  add URL [--dir DIR]      Add a download to the local queue\n"
              << "  export [FILE]            Export unfinished queue to JSON (scrubbed)\n"
              << "  import FILE [--start]    Import queue JSON\n"
              << "  crawl URL [--depth N]    Crawl webpage links (same-origin BFS)\n"
              << "  ftp URL                  List FTP directory entries\n"
              << "  generate-token           Generate a 256-bit hex remote API token\n"
              << "  doctor                   Run environment & browser host diagnostics\n"
              << "  register-browser PATH    Register Chrome/Brave/Edge native messaging host\n"
              << "  unregister-browser       Unregister browser native messaging host\n"
              << "  schema / help --json     Print machine-readable command schema\n";
}

}  // namespace

int main(int argc, char* argv[]) {
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    std::filesystem::path data_dir = dlcore::default_state_dir();
    bool json_mode = false;
    std::vector<std::string> args;

    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--json") {
            json_mode = true;
        } else if (a == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else {
            args.emplace_back(a);
        }
    }

    if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") {
        if (json_mode) {
            dlcore::json::Object s;
            s["name"] = "dlxctl";
            s["version"] = std::string(dlcore::kAppVersion);
            s["commands"] = dlcore::json::Array{
                "list", "add", "export", "import", "crawl", "ftp",
                "generate-token", "doctor", "register-browser", "unregister-browser", "schema"};
            emit_ok(dlcore::json::Value(std::move(s)), true, {});
        } else {
            print_help();
        }
        return 0;
    }

    const std::string& cmd = args[0];

    if (cmd == "schema") {
        dlcore::json::Object s;
        s["name"] = "dlxctl";
        s["version"] = std::string(dlcore::kAppVersion);
        emit_ok(dlcore::json::Value(std::move(s)), true, {});
        return 0;
    }

    if (cmd == "generate-token") {
        const std::string tok = dlcore::generate_random_hex(32);
        dlcore::json::Object d;
        d["token"] = tok;
        emit_ok(dlcore::json::Value(std::move(d)), json_mode, tok);
        return 0;
    }

    if (cmd == "doctor") {
        dlcore::json::Object d;
        d["version"] = std::string(dlcore::kAppVersion);
        d["state_dir"] = data_dir.string();
        const auto free_b = dlcore::free_space(data_dir);
        if (free_b) d["free_space_bytes"] = *free_b;
        const auto chrome = dlcore::browser::check_registration(data_dir, dlcore::browser::BrowserKind::Chrome);
        d["chrome_native_host"] = chrome.registered;
        d["chrome_detail"] = chrome.detail;
        dlcore::json::Array tools;
        for (const auto& c : dlcore::protocols::capabilities()) {
            dlcore::json::Object to;
            to["name"] = c.name;
            to["available"] = c.available;
            tools.emplace_back(std::move(to));
        }
        d["tools"] = std::move(tools);

        std::ostringstream human;
        human << "Downloader C++20 Doctor (" << dlcore::kAppVersion << ")\n"
              << "  State dir: " << data_dir.string() << "\n"
              << "  Free space: " << (free_b ? dlcore::human_size(*free_b) : "unknown") << "\n"
              << "  Chrome Native Host: " << (chrome.registered ? "OK" : chrome.detail);
        emit_ok(dlcore::json::Value(std::move(d)), json_mode, human.str());
        return 0;
    }

    if (cmd == "register-browser") {
        if (args.size() < 2) return emit_err("invalid", "usage: dlxctl register-browser <host-exe-path>", json_mode);
        auto res = dlcore::browser::register_native_host(data_dir, args[1]);
        if (!res) return emit_err("error", res.error(), json_mode);
        dlcore::json::Array arr;
        for (const auto& p : res.value()) arr.emplace_back(p.string());
        emit_ok(dlcore::json::Value(std::move(arr)), json_mode, "Registered browser native messaging host.");
        return 0;
    }

    if (cmd == "unregister-browser") {
        (void)dlcore::browser::unregister_native_host(data_dir);
        emit_ok(dlcore::json::Value(true), json_mode, "Unregistered browser native messaging host.");
        return 0;
    }

    if (cmd == "crawl") {
        if (args.size() < 2) return emit_err("invalid", "usage: dlxctl crawl URL [--depth N]", json_mode);
        std::uint32_t depth = 1;
        for (std::size_t i = 2; i + 1 < args.size(); ++i) {
            if (args[i] == "--depth") depth = static_cast<std::uint32_t>(std::stoul(args[i + 1]));
        }
        auto http = dlcore::make_native_http_client();
        auto res = dlcore::protocols::crawl_links(*http, args[1], depth);
        if (!res) return emit_err(dlcore::error_code(res.error()), res.error(), json_mode);
        dlcore::json::Array arr;
        std::ostringstream human;
        for (const auto& u : res.value()) {
            arr.emplace_back(u);
            human << u << '\n';
        }
        emit_ok(dlcore::json::Value(std::move(arr)), json_mode, human.str());
        return 0;
    }

    if (cmd == "ftp") {
        if (args.size() < 2) return emit_err("invalid", "usage: dlxctl ftp ftp://host/path", json_mode);
        auto res = dlcore::protocols::list_ftp(args[1]);
        if (!res) return emit_err(dlcore::error_code(res.error()), res.error(), json_mode);
        dlcore::json::Array arr;
        std::ostringstream human;
        for (const auto& e : res.value()) {
            arr.emplace_back(e);
            human << e << '\n';
        }
        emit_ok(dlcore::json::Value(std::move(arr)), json_mode, human.str());
        return 0;
    }

    dlcore::Manager mgr(data_dir);

    if (cmd == "list") {
        const auto snaps = mgr.snapshots();
        dlcore::json::Array arr;
        std::ostringstream human;
        for (const auto& s : snaps) {
            arr.push_back(dlcore::snapshot_to_json(s));
            human << "#" << s.id << " [" << dlcore::status_name(s.status) << "] "
                  << s.name << " (" << dlcore::human_size(s.downloaded);
            if (s.total) human << " / " << dlcore::human_size(*s.total);
            human << ")\n";
        }
        emit_ok(dlcore::json::Value(std::move(arr)), json_mode,
                snaps.empty() ? "No downloads." : human.str());
        return 0;
    }

    if (cmd == "add") {
        if (args.size() < 2) return emit_err("invalid", "usage: dlxctl add URL [--dir DIR]", json_mode);
        dlcore::NewDownload nd;
        nd.url = args[1];
        nd.start = false;
        for (std::size_t i = 2; i + 1 < args.size(); ++i) {
            if (args[i] == "--dir") nd.dir = args[i + 1];
        }
        auto id = mgr.try_add(std::move(nd));
        if (!id) return emit_err(dlcore::error_code(id.error()), id.error(), json_mode);
        dlcore::json::Object d;
        d["id"] = id.value();
        emit_ok(dlcore::json::Value(std::move(d)), json_mode,
                "Added download #" + std::to_string(id.value()));
        return 0;
    }

    if (cmd == "export") {
        const std::string exported = mgr.export_queue();
        if (args.size() >= 2) {
            std::ofstream out(args[1], std::ios::binary | std::ios::trunc);
            out << exported << '\n';
            emit_ok(dlcore::json::Value(args[1]), json_mode, "Exported queue to " + args[1]);
        } else {
            std::cout << exported << '\n';
        }
        return 0;
    }

    if (cmd == "import") {
        if (args.size() < 2) return emit_err("invalid", "usage: dlxctl import FILE [--start]", json_mode);
        std::ifstream in(args[1]);
        if (!in) return emit_err("error", "cannot open file: " + args[1], json_mode);
        std::ostringstream oss;
        oss << in.rdbuf();
        const bool start = (args.size() >= 3 && args[2] == "--start");
        auto rep = mgr.import_queue(oss.str(), start);
        if (!rep) return emit_err("invalid", rep.error(), json_mode);
        dlcore::json::Object d;
        d["added"] = static_cast<std::uint64_t>(rep.value().added.size());
        d["skipped"] = static_cast<std::uint64_t>(rep.value().skipped.size());
        emit_ok(dlcore::json::Value(std::move(d)), json_mode,
                "Imported " + std::to_string(rep.value().added.size()) + " downloads (" +
                    std::to_string(rep.value().skipped.size()) + " skipped)");
        return 0;
    }

    return emit_err("invalid", "unknown command: " + cmd, json_mode);
}
