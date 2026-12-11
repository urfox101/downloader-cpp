// dlxctl modules: list, approve, revoke, enable or disable modules in settings.json.
#include "dlxctl.hpp"

#include "dlcore/modules.hpp"
#include "dlcore/settings.hpp"

#include <utility>

namespace dlxctl {

CliResult<Output> run_modules(const Globals& g, const Parsed& p) {
    namespace mods = dlcore::modules;
    const auto dir = g.state_dir();
    const auto settings_json = dir / "settings.json";
    const auto mdir = mods::modules_dir_for(dir);
    const std::string action(*p.get("action"));
    const auto id = p.get("id");
    if (action != "list" && action != "approve" && action != "revoke" && action != "enable" &&
        action != "disable") {
        return CliResult<Output>::err(
            {"invalid", "unknown modules action: " + action + " (list, approve, revoke, enable, disable)"});
    }
    if (p.get("sha256") && action != "approve") {
        return CliResult<Output>::err({"invalid", "--sha256 is only valid with approve"});
    }
    if ((action == "approve" || action == "revoke") && !id) {
        return CliResult<Output>::err({"invalid", "modules " + action + " needs a module id"});
    }
    if ((action == "list" || action == "enable" || action == "disable") && id) {
        return CliResult<Output>::err({"invalid", "modules " + action + " takes no module id"});
    }

    if (action == "list") {
        const auto settings = dlcore::Settings::load(settings_json);
        const auto list = mods::list_modules(settings.modules, mdir);
        std::string human = std::string("modules ") + (settings.modules.enabled ? "enabled" : "disabled") +
                            " (" + mdir.string() + ")";
        for (const auto& m : list) {
            human += "\n" + m.id + "  " + m.version + "  " +
                     (m.builtin ? "built-in" : m.problem ? "error: " + *m.problem
                                              : m.approved ? "approved" : "not approved");
            if (!m.builtin && !m.sha256.empty()) human += "  sha256:" + m.sha256;
        }
        return CliResult<Output>::ok(make_output(mods::module_list_to_json(list), std::move(human)));
    }
    if (action == "approve") {
        const auto sha = p.get("sha256");
        std::optional<std::string_view> expected;
        if (sha) expected = *sha;
        auto res = mods::approve_in_file(settings_json, mdir, *id, expected);
        if (!res) return CliResult<Output>::err({"module", res.error()});
        const auto& sum = res.value();
        return CliResult<Output>::ok(make_output(
            mods::summary_to_json(sum),
            "approved " + sum.id + " " + sum.version + " (sha256:" + sum.sha256 + ", runs " +
                sum.program.string() + ")"));
    }
    if (action == "revoke") {
        auto res = mods::revoke_in_file(settings_json, *id);
        if (!res) return CliResult<Output>::err({"module", res.error()});
        json::Object d;
        d["id"] = std::string(*id);
        d["revoked"] = res.value();
        return CliResult<Output>::ok(make_output(
            json::Value(std::move(d)),
            res.value() ? "revoked " + std::string(*id) : std::string(*id) + " was not approved"));
    }
    const bool enable = action == "enable";
    if (auto res = mods::set_enabled_in_file(settings_json, enable); !res) {
        return CliResult<Output>::err(error_from_message(res.error()));
    }
    json::Object d;
    d["enabled"] = enable;
    return CliResult<Output>::ok(
        make_output(json::Value(std::move(d)), enable ? "modules enabled" : "modules disabled"));
}

}  // namespace dlxctl
