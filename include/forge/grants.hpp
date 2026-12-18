// Where the host's decisions about plugins' permissions persist between runs
// (docs/permissions.md). The runtime asks Policy::on_install only about the
// permissions its store has no decision about, and keeps what it, grant,
// revoke and answered requests decide.
//
//     config.grants = forge::file_grant_store(settings_dir / "grants.json");
//
// Decisions are keyed by plugin id and signer (the key that signed its
// package: "" while packages are unsigned), not by version: an update from
// the same publisher keeps them, and asks only about permissions it adds.
#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

// What was decided for one plugin.
struct grant_record {
    std::vector<std::string> granted; // held
    std::vector<std::string> refused; // optional ones not granted: not asked again

    bool operator==(const grant_record&) const = default;
};

// Implement it with your application's settings. Called on the main thread.
class GrantStore {
public:
    GrantStore() = default;
    GrantStore(const GrantStore&) = delete;
    GrantStore& operator=(const GrantStore&) = delete;
    virtual ~GrantStore() = default;

    // What was decided for plugin `plugin_id` signed by `signer`, if anything.
    virtual std::optional<grant_record> load(std::string_view plugin_id, std::string_view signer) = 0;
    virtual void save(std::string_view plugin_id, std::string_view signer, const grant_record& record) = 0;
};

// Kept in memory only: forgotten when the program ends. What a runtime uses
// when Config::grants is null.
[[nodiscard]] std::shared_ptr<GrantStore> memory_grant_store();

// Kept in a JSON file at `path`, read when the store is made (a missing file
// is an empty store; an unreadable one throws std::runtime_error) and
// rewritten at each save (through a temporary file, then renamed).
[[nodiscard]] std::shared_ptr<GrantStore> file_grant_store(std::filesystem::path path);

} // namespace forge
