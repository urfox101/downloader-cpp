// dlxctl argument parsing: global options and a command's own arguments.
#include "dlxctl.hpp"

#include <algorithm>
#include <utility>

namespace dlxctl {

GlobalMatch take_global(const std::vector<std::string>& args, std::size_t& i, Globals& g) {
    const std::string_view a = args[i];
    if (a == "--json") {
        g.json = true;
        return GlobalMatch::Consumed;
    }
    if (a == "--local") {
        g.local = true;
        return GlobalMatch::Consumed;
    }
    for (const std::string_view name : {"--endpoint", "--token", "--data-dir"}) {
        std::optional<std::string> value;
        if (a == name) {
            if (i + 1 >= args.size()) return GlobalMatch::Missing;
            value = args[++i];
        } else if (a.size() > name.size() && a.starts_with(name) && a[name.size()] == '=') {
            value = std::string(a.substr(name.size() + 1));
        } else {
            continue;
        }
        if (name == "--endpoint") g.endpoint = *value;
        else if (name == "--token") g.token = *value;
        else g.data_dir = std::filesystem::path(*value);
        return GlobalMatch::Consumed;
    }
    return GlobalMatch::None;
}

ParseOutcome parse_command_args(const CommandSpec& spec, const std::vector<std::string>& args,
                                std::size_t start, Globals& g) {
    ParseOutcome out;
    std::vector<const ArgSpec*> positionals;
    for (const auto& a : spec.args) {
        if (a.positional()) positionals.push_back(&a);
    }
    std::size_t pos_index = 0;
    bool only_positionals = false;
    const auto add_positional = [&](const std::string& value) -> bool {
        if (pos_index >= positionals.size()) {
            out.error = "unexpected argument '" + value + "' found";
            return false;
        }
        const ArgSpec* p = positionals[pos_index];
        out.parsed.values[std::string(p->id)].push_back(value);
        if (!p->multiple) ++pos_index;
        return true;
    };

    for (std::size_t i = start; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (only_positionals || a == "-" || !a.starts_with("-")) {
            if (!add_positional(a)) return out;
            continue;
        }
        if (a == "--") {
            only_positionals = true;
            continue;
        }
        if (a == "-h" || a == "--help") {
            out.help = true;
            return out;
        }
        if (const auto gm = take_global(args, i, g); gm == GlobalMatch::Consumed) {
            continue;
        } else if (gm == GlobalMatch::Missing) {
            out.error = "a value is required for '" + a + "' but none was supplied";
            return out;
        }
        const ArgSpec* match = nullptr;
        std::optional<std::string> inline_value;
        if (a.starts_with("--")) {
            std::string_view name = std::string_view(a).substr(2);
            if (const auto eq = name.find('='); eq != std::string_view::npos) {
                inline_value = std::string(name.substr(eq + 1));
                name = name.substr(0, eq);
            }
            for (const auto& s : spec.args) {
                if (!s.positional() && s.long_name == name) match = &s;
            }
        } else if (a.size() == 2) {
            for (const auto& s : spec.args) {
                if (s.short_name != 0 && s.short_name == a[1]) match = &s;
            }
        }
        if (match == nullptr) {
            out.error = "unexpected argument '" + a + "' found";
            return out;
        }
        const std::string id(match->id);
        if (!match->takes_value) {
            if (inline_value) {
                out.error = "unexpected value '" + *inline_value + "' for '--" + id + "' found";
                return out;
            }
            out.parsed.flags.insert(id);
            continue;
        }
        std::string value;
        if (inline_value) {
            value = *inline_value;
        } else if (i + 1 < args.size()) {
            value = args[++i];
        } else {
            out.error = "a value is required for '--" + id + "' but none was supplied";
            return out;
        }
        if (!match->possible_values.empty() &&
            std::find(match->possible_values.begin(), match->possible_values.end(), value) ==
                match->possible_values.end()) {
            out.error = "invalid value '" + value + "' for '--" + id + "'";
            return out;
        }
        if (!match->multiple && out.parsed.values.contains(id)) {
            out.error = "the argument '--" + id + "' cannot be used multiple times";
            return out;
        }
        out.parsed.values[id].push_back(std::move(value));
    }
    for (const ArgSpec* p : positionals) {
        if (p->required && !out.parsed.values.contains(p->id)) {
            out.error = "the following required arguments were not provided: <" +
                        std::string(p->value_name) + ">";
            return out;
        }
    }
    for (const auto& s : spec.args) {
        if (!s.default_value.empty() && !out.parsed.values.contains(s.id)) {
            out.parsed.values[std::string(s.id)].emplace_back(s.default_value);
        }
    }
    return out;
}

}  // namespace dlxctl
