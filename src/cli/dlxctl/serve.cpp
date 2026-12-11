// dlxctl serve: a headless queue manager with remote control until Ctrl+C.
#include "dlxctl.hpp"

#include "dlcore/manager.hpp"

#include <atomic>
#include <csignal>
#include <iostream>
#include <thread>
#include <utility>

namespace dlxctl {

using namespace std::chrono_literals;

namespace {

std::atomic<bool> g_interrupted{false};
static_assert(std::atomic<bool>::is_always_lock_free);

extern "C" void on_interrupt(int /*sig*/) {
    g_interrupted.store(true);
}

void install_interrupt_handlers() {
    std::signal(SIGINT, on_interrupt);
    std::signal(SIGTERM, on_interrupt);
#ifdef SIGBREAK
    std::signal(SIGBREAK, on_interrupt);
#endif
}

}  // namespace

CliResult<Output> run_serve(const Globals& g, const Parsed& p) {
    dlcore::Manager mgr(g.state_dir());
    dlcore::RemoteSettings rs = mgr.settings().remote;
    rs.enabled = true;
    if (const auto bind = p.get("bind")) rs.bind = *bind;
    if (g.token) rs.token = *g.token;
    // The token is passed to the server only; it is never written to settings.json.
    auto server = dlcore::RemoteServer::start(mgr, rs);
    if (!server) {
        mgr.shutdown();
        return CliResult<Output>::err(error_from_message(server.error()));
    }
    install_interrupt_handlers();
    const std::string address = server.value()->address();
    std::cerr << "Remote control listening on " << address << '\n';
    if (g.json) {
        json::Object d;
        d["listening"] = address;
        print_json(envelope_ok(json::Value(std::move(d))));
    }
    while (!g_interrupted.load()) {
        std::this_thread::sleep_for(100ms);
    }
    server.value()->stop();
    server.value().reset();
    mgr.shutdown();
    return CliResult<Output>::ok(printed_output(kExitOk));
}

}  // namespace dlxctl
