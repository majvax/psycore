// A native plugin in C++ (forge/native.hpp): plain C++ code, run in the
// host's process, at native speed. It moves particles each frame, draws them
// through the canvas service, and seeds a burst in a task on a worker.
//
// It includes the host's world.hpp (forge_add_plugin SERVICES native_world)
// and calls its services typed: host().call<^^world::canvas_service::spark>
// takes the names and types from the declaration, so a mistake doesn't
// compile. (Without the header: host().call("canvas", "spark", x, y).)
#include <forge/native.hpp>

#include "world.hpp"

#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct particle {
    double x = 0, y = 0, vx = 0, vy = 0;
};

class particles final : public forge::native::plugin {
public:
    explicit particles(const forge_plugin_host* h) : plugin(h)
    {
        on("app.frame", [this](double dt) { step(dt); });
        // On a worker: only any-thread services (noise) may be called.
        task("seed", [](forge::native::host& worker, std::string_view args) {
            const int64_t count = std::stoll(std::string(args));
            std::string out;
            for (int64_t i = 0; i < count; ++i) {
                out += std::format("{} ", worker.call<^^world::noise::at>(i));
            }
            return out;
        });
    }

    void on_load() override
    {
        host().call<^^world::canvas_service::text>(std::format("{} loaded (native, not sandboxed)", host().id()));
        spawn("seed", "64", [this](const forge::native::task_result& r) {
            if (!r.ok) {
                host().warn("seeding failed: {}", r.data);
                return;
            }
            // Each noise value gives a particle a direction.
            size_t at = 0;
            for (size_t next = 0; (next = r.data.find(' ', at)) != std::string::npos; at = next + 1) {
                const double angle = std::stod(r.data.substr(at, next - at)) * 6.283185307179586;
                particles_.push_back({0, 0, std::cos(angle), std::sin(angle)});
            }
            host().emit("particles.burst", static_cast<int64_t>(particles_.size()));
        });
    }

    void on_unload() override
    {
        host().call<^^world::canvas_service::text>(
            std::format("{} unloaded with {} particles", host().id(), particles_.size()));
    }

private:
    void step(double dt)
    {
        for (particle& p : particles_) {
            p.x += p.vx * dt;
            p.y += p.vy * dt;
            p.vy -= 0.5 * dt; // gravity
            host().call<^^world::canvas_service::spark>(p.x, p.y);
        }
    }

    std::vector<particle> particles_;
};

} // namespace

FORGE_NATIVE_PLUGIN(particles)
