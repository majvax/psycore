// forge-sign: keys, and signed packages and libraries (docs/signing.md).
//
//   forge-sign keygen --publisher <name> <prefix>    writes <prefix>.key (secret) and <prefix>.pub
//   forge-sign sign <package dir> --key <file.key>   writes <package dir>/forge.sig
//   forge-sign sign-file <file> --key <file.key>     writes <file>.sig (a shared library)
//   forge-sign verify <package dir | file> [--trust <file.pub>]... [--libraries]
//
// verify exits with 0 for a signature by a trusted key, 1 otherwise.
#include <forge/signing.hpp>
#include <forge/version.hpp>

#include <filesystem>
#include <fstream>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

constexpr std::string_view usage = R"(usage:
  forge-sign keygen --publisher <name> <prefix>    writes <prefix>.key (secret) and <prefix>.pub
  forge-sign sign <package dir> --key <file.key>   writes <package dir>/forge.sig
  forge-sign sign-file <file> --key <file.key>     writes <file>.sig (a shared library)
  forge-sign verify <package dir | file> [--trust <file.pub>]... [--libraries]
)";

struct options {
    std::string command;
    std::vector<std::string> positional;
    std::string publisher;
    std::string key;
    std::vector<std::string> trust;
    bool libraries = false;
};

options parse(std::span<char*> args)
{
    options o;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= args.size()) {
                throw forge::signing_error(std::format("{} needs a value", a));
            }
            return args[++i];
        };
        if (a == "--publisher") {
            o.publisher = value();
        } else if (a == "--key") {
            o.key = value();
        } else if (a == "--trust") {
            o.trust.push_back(value());
        } else if (a == "--libraries") {
            o.libraries = true;
        } else if (a.starts_with("--")) {
            throw forge::signing_error(std::format("unknown option {}", a));
        } else if (o.command.empty()) {
            o.command = a;
        } else {
            o.positional.emplace_back(a);
        }
    }
    return o;
}

void write_new(const std::filesystem::path& path, std::string_view text, bool secret)
{
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        throw forge::signing_error(std::format("{} exists already: not overwritten", path.string()));
    }
    {
        std::ofstream out(path, std::ios::binary);
        if (secret) {
            // Readable by its owner only, before anything is in it.
            std::filesystem::permissions(path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                         ec);
        }
        out << text;
        if (!out.flush()) {
            throw forge::signing_error(std::format("cannot write {}", path.string()));
        }
    }
}

int run(const options& o)
{
    const auto one = [&](std::string_view what) {
        if (o.positional.size() != 1) {
            throw forge::signing_error(std::format("{}: give one {}", o.command, what));
        }
        return std::filesystem::path(o.positional[0]);
    };
    if (o.command == "keygen") {
        const std::filesystem::path prefix = one("output prefix");
        if (o.publisher.empty()) {
            throw forge::signing_error("keygen: --publisher <name> is needed (who the key belongs to)");
        }
        const forge::secret_key key = forge::generate_key(o.publisher);
        write_new(prefix.string() + ".key", forge::to_text(key), true);
        write_new(prefix.string() + ".pub", forge::to_text(key.public_part()), false);
        std::println("key {} for {}: {}.key (secret: keep it out of the repository), {}.pub", key.id, key.publisher,
                     prefix.string(), prefix.string());
        return 0;
    }
    if (o.command == "sign" || o.command == "sign-file") {
        const std::filesystem::path target = one(o.command == "sign" ? "package directory" : "file");
        if (o.key.empty()) {
            throw forge::signing_error(std::format("{}: --key <file.key> is needed", o.command));
        }
        const forge::secret_key key = forge::load_secret_key(o.key);
        if (o.command == "sign") {
            forge::sign_package(target, key);
        } else {
            forge::sign_file(target, key);
        }
        std::println("signed {} with key {} ({})", target.string(), key.id, key.publisher);
        return 0;
    }
    if (o.command == "verify") {
        const std::filesystem::path target = one("package directory or file");
        forge::TrustStore trust;
        for (const std::string& t : o.trust) {
            trust.add(forge::load_public_key(t), forge::trust_scope::all);
        }
        std::error_code ec;
        const forge::signature_info s =
            std::filesystem::is_directory(target, ec)
                ? forge::verify_package(target, trust)
                : forge::verify_file(target, trust,
                                     o.libraries ? forge::trust_scope::libraries : forge::trust_scope::all);
        std::println("{}: {}{}{}{}", target.string(), forge::to_string(s.status),
                     s.key_id.empty() ? ""
                                      : " (key " + s.key_id + (s.publisher.empty() ? "" : ", " + s.publisher) + ")",
                     s.problem.empty() ? "" : ": ", s.problem);
        for (const forge::signed_file& f : s.files) {
            std::println("  {} {} bytes", f.path, f.size);
        }
        return s.status == forge::signature_status::trusted ? 0 : 1;
    }
    if (o.command == "--version" || o.command == "version") {
        std::println("forge-sign {}", FORGE_VERSION_STRING);
        return 0;
    }
    std::print(stderr, "{}", usage);
    return o.command.empty() || o.command == "help" ? 0 : 2;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (!forge::signing_supported()) {
            std::println(stderr, "forge-sign: this build has no signing support (FORGE_SIGNING=OFF)");
            return 2;
        }
        return run(parse(std::span(argv + 1, static_cast<size_t>(argc - 1))));
    } catch (const std::exception& e) {
        std::println(stderr, "forge-sign: {}", e.what());
        return 2;
    }
}
