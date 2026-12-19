// An installer: what a host shows its user before plugins run, and how their
// answers persist (docs/permissions.md).
//
// The host is a notes app. Its services need permissions: reading notes
// needs nothing, notes.write is the notes service's own, and networking is a
// global one the host declares. Each plugin package asks for some in its
// forge.toml:
//
//   example.journal  requires notes.write: writes a note each day
//   example.cloud    requires notes.write, optional networking, which it
//                    requests when it starts (forge.permissions.request)
//   example.greedy   requires networking: refused by the user, not loaded
//
// A scripted user answers here (this example runs as a test); a real host
// shows dialogs in Policy::on_install and on_permission_request. Their
// answers go to a grant file: run it again, and nobody is asked.
//
//   forge-example-installer [plugin_dir [grants.json]]
#include <forge/runtime.hpp>
#include <forge/service.hpp>

#include <filesystem>
#include <functional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The app's library: its services and the permissions they need, declared
// where they are (add_library<^^notes_app> registers them).
namespace[[= forge::library("app")]] notes_app {

// A global permission the app declares, with what it gives, for the user.
FORGE_PERMISSION inline constexpr forge::permission_info networking{"networking", "Connect to the Internet"};

class[[= forge::name("notes")]] FORGE_SERVICE notes_service {
public:
    explicit notes_service(std::vector<std::string>& notes) : notes_(notes) { }

    // Needs nothing.
    [[nodiscard]] int64_t count() const { return static_cast<int64_t>(notes_.size()); }
    // Needs notes.write: the service's own, declared by using it.
    [[= forge::perm::scoped("write")]] void write(std::string_view text) { notes_.emplace_back(text); }
    // Needs notes.write and networking.
    [[= forge::perm::scoped("write")]][[= forge::perm::global("networking")]] [[nodiscard]] int64_t sync() const
    {
        return static_cast<int64_t>(notes_.size());
    }

private:
    std::vector<std::string>& notes_;
};

} // namespace notes_app

namespace {

std::string list(std::span<const std::string> names)
{
    std::string out;
    for (const std::string& n : names) {
        out += (out.empty() ? "" : ", ") + n;
    }
    return out.empty() ? "nothing" : out;
}

// One run of the app: what it asked, how many notes the plugins wrote.
struct run_result {
    int questions = 0;
    size_t notes = 0;
    std::vector<std::string> loaded;
};

run_result run(const std::filesystem::path& plugin_dir, const std::filesystem::path& grants_file)
{
    run_result result;
    std::vector<std::string> notes;

    forge::Config config;
    // Its plugins are signed by the examples' key, made by the build
    // (docs/signing.md); without signing support, development mode loads them.
    if (std::string_view(FORGE_EXAMPLE_TRUST).empty()) {
        config.development_mode = true;
    } else {
        config.trust.add(forge::load_public_key(FORGE_EXAMPLE_TRUST), forge::trust_scope::all);
    }
    config.log = [](forge::log_level level, std::string_view message) { // in order with the rest, on stdout
        if (level >= forge::log_level::info && !message.starts_with("Load")) {
            std::println("[forge] {}", message);
        }
    };
    config.grants = forge::file_grant_store(grants_file); // the user's answers, kept between runs

    // At install: the user ticks what they allow. This one trusts the notes
    // permissions, but not the network.
    config.policy.on_install = [&](const forge::manifest& m, std::span<const std::string> required,
                                   std::span<const std::string> optional) {
        ++result.questions;
        std::println("[installer] {} {} asks for: {} (required), {} (optional)",
                     m.plugin.name.empty() ? m.plugin.id : m.plugin.name, m.plugin.version, list(required),
                     list(optional));
        std::vector<std::string> yes;
        for (const auto& p : required) {
            if (p != "networking") {
                yes.push_back(p);
            }
        }
        std::println("[installer]   the user allows: {}", list(yes));
        return yes;
    };
    // Later, a running plugin asks: this time the user says yes (a real host
    // shows a dialog, and calls reply when it is closed).
    config.policy.on_permission_request = [&](const forge::manifest& m, std::string_view permission,
                                              std::function<void(bool)> reply) {
        ++result.questions;
        std::println("[installer] {} asks for {} now: the user allows it", m.plugin.id, permission);
        reply(true);
    };

    forge::Runtime runtime(config);
    runtime.registry().add_library<^^notes_app>(notes); // notes_service(notes), networking declared first

    // What is there, before anything runs.
    for (const forge::plugin_info& p : runtime.discover(plugin_dir)) {
        const forge::manifest* m = p.manifest.get();
        std::println("[installer] found {} ({}): requires {}, may ask for {}", p.id, forge::to_string(p.state),
                     m ? list(m->permissions.required) : "-", m ? list(m->permissions.optional) : "-");
    }
    runtime.load_plugins(plugin_dir); // the policy is asked here; refused ones are logged and skipped
    result.loaded = runtime.plugins();
    for (const std::string& id : result.loaded) {
        std::println("[installer] {} holds: {}", id, list(runtime.granted(id)));
    }

    runtime.start();
    runtime.pump(); // answers to requests made in on_load
    runtime.broadcast("daily");
    runtime.stop();
    result.notes = notes.size();
    return result;
}

} // namespace

int main(int argc, char** argv)
{
    const std::span<char*> args(argv + 1, static_cast<size_t>(argc - 1));
    const std::filesystem::path plugin_dir = !args.empty() ? args[0] : FORGE_EXAMPLE_PLUGIN_DIR;
    const std::filesystem::path grants = args.size() > 1
                                             ? std::filesystem::path(args[1])
                                             : std::filesystem::temp_directory_path() / "forge-example-grants.json";
    std::filesystem::remove(grants); // a fresh install

    std::println("[host] first run");
    const run_result first = run(plugin_dir, grants);
    std::println("[host] second run: the answers are in {}", grants.string());
    const run_result second = run(plugin_dir, grants);
    std::filesystem::remove(grants);

    const std::vector<std::string> expected{"example.cloud", "example.journal"};
    // First: journal, cloud and greedy at install, cloud's request. Second:
    // greedy again (a required permission refused is asked again), nothing else.
    const bool ok = first.loaded == expected && second.loaded == expected && first.questions == 4
                    && second.questions == 1 && first.notes == 2 && second.notes == 2;
    std::println("[host] {} questions, then {}; {} notes each run", first.questions, second.questions, first.notes);
    return ok ? 0 : 1;
}
