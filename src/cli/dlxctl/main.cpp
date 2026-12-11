// dlxctl: remote control of a running manager, headless `serve`, diagnostics and
// local helpers. Parity with upstream Downloader core/src/bin/dlxctl.rs (see docs/cli.md).
//
// Output contract: human text by default; with --json exactly one line on stdout,
// {"ok":true,"data":...} or {"ok":false,"error":{"code","message"}}. Parser errors
// (unknown flag, missing value) go to stderr with exit 2, even with --json.

#include "dlxctl.hpp"

#include "dlcore/ipc.hpp"
#include "dlcore/protocols/protocols.hpp"

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <utility>

namespace dlxctl {
namespace {

CliResult<Output> run_command(const CommandSpec& spec, const Globals& g, const Parsed& p) {
    const std::string_view cmd = spec.name;

    if (g.local && (cmd == "list" || cmd == "add" || cmd == "export" || cmd == "import")) {
        return run_local(cmd, g, p);
    }
    if (g.local && spec.route) {
        return CliResult<Output>::err(
            {"invalid", "--local supports list, add, export and import only"});
    }

    if (cmd == "doctor") return run_doctor(g, p);
    if (cmd == "modules") return run_modules(g, p);
    if (cmd == "schema") {
        // Always the envelope, with or without --json (like `help --json`).
        print_json(envelope_ok(full_schema()));
        return CliResult<Output>::ok(printed_output(kExitOk));
    }
    if (cmd == "serve") return run_serve(g, p);
    if (cmd == "wait") return run_wait(g, p);

    if (cmd == "generate-token") {
        auto tok = dlcore::generate_remote_token();
        if (!tok) return CliResult<Output>::err(error_from_message(tok.error()));
        json::Object d;
        d["token"] = tok.value();
        return CliResult<Output>::ok(make_output(json::Value(std::move(d)), tok.value()));
    }
    if (cmd == "crawl") {
        const auto depth = parse_number<std::uint32_t>(*p.get("depth"));
        const auto pages = parse_number<std::uint32_t>(*p.get("pages"));
        if (!depth || !pages) return CliResult<Output>::err({"invalid", "invalid --depth or --pages"});
        auto http = dlcore::make_native_http_client();
        auto res = dlcore::protocols::crawl_links(*http, *p.get("url"), *depth, *pages);
        if (!res) return CliResult<Output>::err(error_from_message(res.error()));
        json::Array arr;
        std::string human;
        for (const auto& u : res.value()) {
            arr.emplace_back(u);
            human += (human.empty() ? "" : "\n") + u;
        }
        return CliResult<Output>::ok(make_output(json::Value(std::move(arr)), std::move(human)));
    }
    if (cmd == "ftp") {
        auto res = dlcore::protocols::list_ftp(*p.get("url"));
        if (!res) return CliResult<Output>::err(error_from_message(res.error()));
        json::Array arr;
        std::string human;
        for (const auto& e : res.value()) {
            arr.emplace_back(e);
            human += (human.empty() ? "" : "\n") + e;
        }
        return CliResult<Output>::ok(make_output(json::Value(std::move(arr)), std::move(human)));
    }
    if (cmd == "register-browser") {
        auto res = dlcore::browser::register_native_host(g.state_dir(), *p.get("host"));
        if (!res) return CliResult<Output>::err(error_from_message(res.error()));
        json::Array arr;
        for (const auto& path : res.value()) arr.emplace_back(path.string());
        return CliResult<Output>::ok(
            make_output(json::Value(std::move(arr)), "Registered browser native messaging host."));
    }
    if (cmd == "unregister-browser") {
        if (auto res = dlcore::browser::unregister_native_host(g.state_dir()); !res) {
            return CliResult<Output>::err(error_from_message(res.error()));
        }
        return CliResult<Output>::ok(
            make_output(json::Value(true), "Unregistered browser native messaging host."));
    }

    // Remote commands with a single call.
    if (cmd == "list") return remote_simple(g, "GET", "/downloads");
    if (cmd == "start-all") return remote_simple(g, "POST", "/start-all");
    if (cmd == "pause-all") return remote_simple(g, "POST", "/pause-all");
    if (cmd == "status" || cmd == "start" || cmd == "pause" || cmd == "remove") {
        const auto id = id_arg(p, "id");
        if (!id) return CliResult<Output>::err({"invalid", "invalid download id: " + *p.get("id")});
        const std::string path = "/downloads/" + std::to_string(*id);
        if (cmd == "status") return remote_simple(g, "GET", path);
        if (cmd == "remove") return remote_simple(g, "DELETE", path);
        return remote_simple(g, "POST", path + "/" + std::string(cmd));
    }
    if (cmd == "add") {
        auto token_check = remote_for(g);
        if (!token_check) return CliResult<Output>::err(token_check.error());
        auto req = build_add(p, true);
        if (!req) return CliResult<Output>::err(req.error());
        return remote_simple(g, "POST", "/downloads",
                             json::dump_compact(json::Value(std::move(req.value().body))));
    }
    if (cmd == "export") {
        auto out = remote_simple(g, "GET", "/export");
        if (!out) return out;
        if (const auto file = p.get("file")) {
            if (auto w = write_text_file(*file, out.value().human); !w) {
                return CliResult<Output>::err(w.error());
            }
            return CliResult<Output>::ok(make_output(json::Value(*file), "Exported queue to " + *file));
        }
        return out;
    }
    if (cmd == "import") {
        auto token_check = remote_for(g);
        if (!token_check) return CliResult<Output>::err(token_check.error());
        const std::string file = *p.get("file");
        auto text = read_text_file(file);
        if (!text) return CliResult<Output>::err(text.error());
        if (const auto parsed = json::parse(text.value()); !parsed) {
            return CliResult<Output>::err({"invalid", file + ": " + parsed.error});
        }
        return remote_simple(g, "POST",
                             std::string("/import?start=") + (p.has("start") ? "1" : "0"),
                             std::move(text).value());
    }
    return CliResult<Output>::err({"invalid", "unknown command: " + std::string(cmd)});
}

}  // namespace
}  // namespace dlxctl

int main(int argc, char* argv[]) {
    using namespace dlxctl;
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    // UTF-8 arguments: on Windows argv is in the ANSI code page, and these become paths.
    std::vector<std::string> args = dlcore::utf8_args(argc, argv);
    if (!args.empty()) args.erase(args.begin());
    Globals g;
    if (const char* env = std::getenv("DOWNLOADER_REMOTE_TOKEN"); env != nullptr && *env != '\0') {
        g.token = env;
    }

    std::size_t i = 0;
    const CommandSpec* spec = nullptr;
    for (; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "-h" || a == "--help") {
            print_main_help(std::cout);
            return kExitOk;
        }
        if (a == "-V" || a == "--version") {
            std::cout << "dlxctl " << dlcore::kAppVersion << '\n';
            return kExitOk;
        }
        if (const auto gm = take_global(args, i, g); gm == GlobalMatch::Consumed) {
            continue;
        } else if (gm == GlobalMatch::Missing) {
            return usage_error("a value is required for '" + a + "' but none was supplied", nullptr);
        }
        if (a.starts_with("-")) return usage_error("unexpected argument '" + a + "' found", nullptr);
        spec = find_command(a);
        if (spec == nullptr) return usage_error("unrecognized subcommand '" + a + "'", nullptr);
        ++i;
        break;
    }
    if (spec == nullptr) {
        print_main_help(std::cerr);
        return kExitUsage;
    }

    auto parsed = parse_command_args(*spec, args, i, g);
    if (parsed.help) {
        print_command_help(std::cout, *spec);
        return kExitOk;
    }
    if (parsed.error) return usage_error(*parsed.error, spec);
    if (spec->name == "add" && parsed.parsed.has("video") && parsed.parsed.has("audio")) {
        return usage_error("the argument '--audio' cannot be used with '--video'", spec);
    }
    if (spec->name == "help") return run_help(g, parsed.parsed);
    return finish(run_command(*spec, g, parsed.parsed), g);
}
