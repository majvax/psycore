// Events: how the host and libraries call plugins back, and how plugins talk
// to the host and to each other, without polling.
//
//     runtime.events().send("app.key", int32_t{key});   // now, to subscribed plugins
//     runtime.events().post("app.saved", path);          // any thread; delivered by pump()
//     runtime.events().pump();                           // once per iteration of your loop
//
//     // The host can subscribe too, e.g. to what plugins emit:
//     auto sub = runtime.events().subscribe("notes.saved", [](const forge::args& a) {
//         std::println("saved {}", a.get<std::string_view>(0));
//         return 0;
//     });
#pragma once

#include <forge/abi.h>
#include <forge/log.hpp>
#include <forge/value.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>

namespace forge {

namespace detail {

// Something events are delivered to: a plugin, or a host handler.
class subscriber {
public:
    subscriber() = default;
    subscriber(const subscriber&) = delete;
    subscriber& operator=(const subscriber&) = delete;
    virtual ~subscriber() = default;

    // Non-zero: handled (a sent event goes no further).
    virtual int32_t deliver(int32_t event, std::span<const forge_value> args) = 0;
    // Running right now (it called a library that sends): skipped by send.
    [[nodiscard]] virtual bool busy() const { return false; }
};

} // namespace detail

class Events {
public:
    // The thread that makes it is the main thread: the only one that delivers.
    explicit Events(log_sink log = {});
    ~Events();
    Events(const Events&) = delete;
    Events& operator=(const Events&) = delete;

    // The C table libraries use (forge_registrar::events).
    [[nodiscard]] const forge_events* abi() const;

    // The id of an event name, the same for every caller. Any thread.
    int32_t intern(std::string_view name);
    // Whether anyone subscribed to it. Any thread.
    [[nodiscard]] bool wanted(int32_t event) const;
    [[nodiscard]] bool wanted(std::string_view name) { return wanted(intern(name)); }

    // Delivers now, in subscription order, until a subscriber returns
    // non-zero: that result, or 0. From another thread it is posted instead.
    int32_t send(int32_t event, std::span<const forge_value> args);
    // Queued (copied) for every subscriber; delivered by pump(). Any thread.
    void post(int32_t event, std::span<const forge_value> args);
    // Delivers everything posted so far. Main thread.
    void pump();
    // Called after each post, from the posting thread (wake a sleeping loop).
    void set_waker(void (*wake)(void* ctx), void* ctx);

    template <class... A>
    int32_t send(std::string_view name, const A&... args)
    {
        const forge_value values[sizeof...(A) + 1] = {to_abi(args)..., {}};
        return send(intern(name), std::span<const forge_value>(values, sizeof...(A)));
    }
    template <class... A>
    void post(std::string_view name, const A&... args)
    {
        const forge_value values[sizeof...(A) + 1] = {to_abi(args)..., {}};
        post(intern(name), std::span<const forge_value>(values, sizeof...(A)));
    }

    // A host handler: gets the event's arguments, returns non-zero if it handled it.
    using handler = std::function<int32_t(const forge::args&)>;

    // Unsubscribes when destroyed (or reset()).
    class subscription {
    public:
        subscription() = default;
        subscription(subscription&& other) noexcept;
        subscription& operator=(subscription&& other) noexcept;
        ~subscription();
        void reset();
        explicit operator bool() const { return events_ != nullptr; }

    private:
        friend class Events;
        subscription(Events* events, int32_t event, detail::subscriber* sub) : events_(events), event_(event), sub_(sub)
        {
        }
        Events* events_ = nullptr;
        int32_t event_ = -1;
        detail::subscriber* sub_ = nullptr;
    };

    // Main thread.
    [[nodiscard]] subscription subscribe(std::string_view name, handler h);

    // Main thread; used by the runtime for plugins.
    void subscribe(int32_t event, detail::subscriber* sub);
    void unsubscribe(int32_t event, detail::subscriber* sub);
    // Nothing is delivered to `sub` any more (it is going away).
    void forget(detail::subscriber* sub);
    // Queued for `target` alone (a worker's result). Any thread.
    void post_to(detail::subscriber* target, int32_t event, std::span<const forge_value> args);

    static constexpr int32_t max_events = 4096;

private:
    struct impl;
    std::unique_ptr<impl> impl_;
};

} // namespace forge
