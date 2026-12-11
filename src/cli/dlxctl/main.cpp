// dlxctl: remote control of a running manager, headless `serve`, diagnostics and
// local helpers. Parity with upstream Downloader core/src/bin/dlxctl.rs (see docs/cli.md).
//
// Output contract: human text by default; with --json exactly one line on stdout,
// {"ok":true,"data":...} or {"ok":false,"error":{"code","message"}}. Parser errors
// (unknown flag, missing value) go to stderr with exit 2, even with --json.

#include "dlxctl.hpp"

#include "dlcore/ipc.hpp"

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

    if (cmd == "generate-token" || cmd == "crawl" || cmd == "ftp" || cmd == "register-browser" ||
        cmd == "unregister-browser") {
        return run_tool(cmd, g, p);
    }
    return run_remote(cmd, g, p);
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
