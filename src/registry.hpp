#pragma once

#include <forge_abi.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace forge {

struct Signature {
    std::vector<uint8_t> params; // FORGE_TYPE_*
    std::vector<std::string> names;
    uint8_t result = FORGE_TYPE_VOID;

    bool variadic() const { return params.size() == 1 && params[0] == FORGE_TYPE_ARGS; }
};

struct Method {
    std::string name;
    Signature signature;
    forge_method_fn fn;

    // Wasm import name carrying the full signature, e.g. "count()->i64", so
    // wasmtime rejects mismatches that lower to the same core wasm type.
    std::string import_name() const;
};

struct Service {
    std::string name;
    std::unique_ptr<void, void (*)(void*)> instance;
    std::vector<Method> methods;
};

// Owns loaded native libraries and the services they registered.
class Registry {
public:
    // Progress is printed to `log`; pass nullptr for silence.
    explicit Registry(std::FILE* log = stdout) : log_(log) {}
    Registry(const Registry&) = delete;
    Registry& operator=(const Registry&) = delete;

    // Loads every .dll/.so in `dir`.
    void load_directory(const std::filesystem::path& dir);
    void load_library(const std::filesystem::path& path);

    const std::vector<Service>& services() const { return services_; }

private:
    static int32_t add_service(void* host, const char* name, void* instance, void (*destroy)(void*));
    static int32_t add_method(void* host, int32_t service, const char* name,
                              const forge_signature* signature, forge_method_fn fn);

    std::FILE* log_;
    // Declared first: destroyed last, after the service instances they own.
    std::vector<std::unique_ptr<void, void (*)(void*)>> libraries_;
    std::vector<Service> services_;
};

} // namespace forge
