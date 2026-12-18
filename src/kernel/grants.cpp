// Grant stores: in memory, or a JSON file written by glaze.
#include <forge/grants.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <glaze/glaze.hpp>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace forge {

namespace {

struct stored_plugin {
    std::string id;
    std::string signer;
    std::vector<std::string> granted;
    std::vector<std::string> refused;
};

struct grant_file {
    uint32_t version = 1;
    std::vector<stored_plugin> plugins;
};

class memory_store : public GrantStore {
public:
    std::optional<grant_record> load(std::string_view plugin_id, std::string_view signer) override
    {
        const std::scoped_lock lock(mutex_);
        const stored_plugin* p = find(plugin_id, signer);
        if (p == nullptr) {
            return std::nullopt;
        }
        return grant_record{p->granted, p->refused};
    }

    void save(std::string_view plugin_id, std::string_view signer, const grant_record& record) override
    {
        const std::scoped_lock lock(mutex_);
        stored_plugin* p = find(plugin_id, signer);
        if (p == nullptr) {
            file_.plugins.push_back({std::string(plugin_id), std::string(signer), {}, {}});
            p = &file_.plugins.back();
        }
        p->granted = record.granted;
        p->refused = record.refused;
        written();
    }

protected:
    // After each save, with the lock held.
    virtual void written() { }

    stored_plugin* find(std::string_view id, std::string_view signer)
    {
        auto it = std::ranges::find_if(file_.plugins,
                                       [&](const stored_plugin& p) { return p.id == id && p.signer == signer; });
        return it == file_.plugins.end() ? nullptr : &*it;
    }

    std::mutex mutex_;
    grant_file file_;
};

class file_store final : public memory_store {
public:
    explicit file_store(std::filesystem::path path) : path_(std::move(path))
    {
        std::error_code ec;
        if (!std::filesystem::exists(path_, ec)) {
            return;
        }
        std::ifstream in(path_, std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        if (!in) {
            throw std::runtime_error(std::format("cannot read the grant store {}", path_.string()));
        }
        const std::string json = text.str();
        if (const auto err = glz::read<glz::opts{.error_on_unknown_keys = true}>(file_, json)) {
            throw std::runtime_error(
                std::format("invalid grant store {}: {}", path_.string(), glz::format_error(err, json)));
        }
        if (file_.version != 1) {
            throw std::runtime_error(
                std::format("grant store {}: version {} is not supported", path_.string(), file_.version));
        }
    }

protected:
    void written() override
    {
        std::string json;
        if (glz::write<glz::opts{.prettify = true}>(file_, json)) {
            throw std::runtime_error("cannot write the grant store");
        }
        const std::filesystem::path tmp = path_.string() + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out << json;
            if (!out.flush()) {
                throw std::runtime_error(std::format("cannot write {}", tmp.string()));
            }
        }
        std::error_code ec;
        std::filesystem::rename(tmp, path_, ec);
        if (ec) {
            throw std::runtime_error(std::format("cannot write {}: {}", path_.string(), ec.message()));
        }
    }

private:
    std::filesystem::path path_;
};

} // namespace

std::shared_ptr<GrantStore> memory_grant_store()
{
    return std::make_shared<memory_store>();
}

std::shared_ptr<GrantStore> file_grant_store(std::filesystem::path path)
{
    return std::make_shared<file_store>(std::move(path));
}

} // namespace forge
