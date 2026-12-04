#include "plugin_host.hpp"
#include "registry.hpp"

#include <print>
#include <span>

// Usage: Forge [library_dir] [plugin_dir]
int main(int argc, char** argv)
{
    std::span<char*> args(argv + 1, argc - 1);

    try {
        // Declared first so services outlive the plugins that use them.
        forge::Registry registry;
        registry.load_directory(args.size() > 0 ? args[0] : FORGE_LIBRARY_DIR);

        forge::PluginHost host(registry);
        host.load_directory(args.size() > 1 ? args[1] : FORGE_PLUGIN_DIR);

        host.broadcast("on_load");
        for (int i = 0; i < 3; ++i) {
            host.broadcast("on_call");
        }
        host.broadcast("on_unload");
    } catch (const std::exception& e) {
        std::println(stderr, "[Forge] Error: {}", e.what());
        return 1;
    }
    return 0;
}
