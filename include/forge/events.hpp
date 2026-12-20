// Events: how the host and libraries call plugins back, and how plugins talk
// to the host and to each other, without polling.
//
// Events are typed. Each one is declared once, with the types of its
// arguments (a library's or the host's registrar::event), and every send and
// post is checked against that declaration:
//
//     inline constexpr forge::event<int64_t> tick{"app.tick", {"dt"}};
//     inline constexpr forge::event<std::string_view> saved{"notes.saved", {"path"}};
//     runtime.registry().add_library("app", [](forge::registrar& r) { r.event(tick); r.event(saved); });
//
//     runtime.events().send(tick, dt);           // now, to its subscribers
//     runtime.events().post(saved, path);        // any thread; delivered by pump()
//     runtime.events().pump();                   // once per iteration of your loop
//
//     // The host can subscribe too, e.g. to what plugins emit:
//     auto sub = runtime.events().subscribe(saved, [](std::string_view path) {
//         std::println("saved {}", path);
//     });
#pragma once

#include <forge/abi.h>
#include <forge/config.hpp>
#include <forge/log.hpp>
#include <forge/registry.hpp>
#include <forge/service.hpp>
#include <forge/value.hpp>

#include <concepts>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace forge {

namespace detail {

// Something events are delivered to: a plugin, or a host handler.
class subscriber {
public:
    subscriber() = default;
    subscriber(const subscriber&) = delete;
    subscriber& operator=(const subscriber&) = delete;
    virtual ~subscriber() = default;

    // Its arguments match the event's declaration (Events::declaration):
    // scalars, strings, and structured values as FORGE_TYPE_ENCODED.
    // Non-zero: handled (a sent event goes no further).
    virtual int32_t deliver(int32_t event, std::span<const forge_value> args) = 0;
    // Running right now (it called a library that sends): skipped by send.
    [[nodiscard]] virtual bool busy() const { return false; }
    // Whether it holds all of `permissions` (ids in Registry::permissions())
    // now: an event needing others skips it.
    [[nodiscard]] virtual bool holds(std::span<const uint32_t> /*permissions*/) const { return true; }
};

} // namespace detail

class Events {
public:
    // The thread that makes it is the main thread: the only one that delivers.
    // `limits` bound the values of events (strings, structured values).
    explicit Events(log_sink log = {}, Limits limits = {});
    ~Events();
    Events(const Events&) = delete;
    Events& operator=(const Events&) = delete;

    // The C table libraries use (forge_registrar::events).
    [[nodiscard]] const forge_events* abi() const;

    // ------------------------------------------------------------ declarations

    // Declares an event (the registry does, for its libraries' events). The
    // same event declared again with the same parameters is fine. False,
    // logged, if another declaration of it has other parameters, or there are
    // too many events. `e` must outlive the declaration (see undeclare).
    bool declare(const Event& e);
    // Forgets the declaration `e` (its library is going away).
    void undeclare(const Event& e);
    // The declaration of an event, or nullptr if it has none. Any thread.
    [[nodiscard]] const Event* declaration(int32_t event) const;

    // The id of an event name, the same for every caller. Any thread.
    int32_t intern(std::string_view name);
    // The id of a declared event, or -1 (nothing is interned). Any thread.
    [[nodiscard]] int32_t find(std::string_view name) const;

    // Whether anyone subscribed to it. Any thread.
    [[nodiscard]] bool wanted(int32_t event) const;
    template <class... A>
    [[nodiscard]] bool wanted(const event<A...>& e)
    {
        return wanted(intern(e.name()));
    }

    // ------------------------------------------------------------ sending

    // Delivers now, in subscription order, until a subscriber returns
    // non-zero: that result, or 0. From another thread it is posted instead.
    // An undeclared event, or values that don't match its declaration, are
    // refused (logged): 0.
    int32_t send(int32_t event, std::span<const forge_value> args);
    // Delivers now to every subscriber, whatever each returns (none can keep
    // it from the next), then calls `after` (if given) after each one: a turn
    // each, such as drawing in a frame. Main thread only: from another thread
    // it is refused (logged). Refused like send.
    void broadcast(int32_t event, std::span<const forge_value> args, const std::function<void()>& after = {});
    // Queued (copied) for every subscriber; delivered by pump(). Any thread.
    // Refused like send.
    void post(int32_t event, std::span<const forge_value> args);
    // Why `args` cannot be sent as event `event` ("" if they can): it is not
    // declared, or they don't match its declaration. send and post check this
    // themselves (and log); a backend checks first to tell its plugin. Any thread.
    [[nodiscard]] std::string check(int32_t event, std::span<const forge_value> args) const;
    // Delivers everything posted so far. Main thread.
    void pump();
    // Called after each post, from the posting thread (wake a sleeping loop).
    void set_waker(void (*waker)(void* ctx), void* ctx);
    // Calls the waker now (something else is ready for the loop). Any thread.
    void wake() const;

    // The same for a typed event: its arguments' types are checked at compile time.
    template <class... A, class... B>
        requires(sizeof...(B) == sizeof...(A) && (std::constructible_from<A, const B&> && ...))
    int32_t send(const event<A...>& e, const B&... args)
    {
        std::array<std::string, sizeof...(A) + 1> storage;
        const auto values = detail::event_values<A...>(storage, args...);
        return send(intern(e.name()), std::span<const forge_value>(values.data(), sizeof...(A)));
    }
    template <class... A, class... B>
        requires(sizeof...(B) == sizeof...(A) && (std::constructible_from<A, const B&> && ...))
    void broadcast(const event<A...>& e, const B&... args)
    {
        broadcast_with(e, {}, args...);
    }
    template <class... A, class... B>
        requires(sizeof...(B) == sizeof...(A) && (std::constructible_from<A, const B&> && ...))
    void broadcast_with(const event<A...>& e, const std::function<void()>& after, const B&... args)
    {
        std::array<std::string, sizeof...(A) + 1> storage;
        const auto values = detail::event_values<A...>(storage, args...);
        broadcast(intern(e.name()), std::span<const forge_value>(values.data(), sizeof...(A)), after);
    }
    template <class... A, class... B>
        requires(sizeof...(B) == sizeof...(A) && (std::constructible_from<A, const B&> && ...))
    void post(const event<A...>& e, const B&... args)
    {
        std::array<std::string, sizeof...(A) + 1> storage;
        const auto values = detail::event_values<A...>(storage, args...);
        post(intern(e.name()), std::span<const forge_value>(values.data(), sizeof...(A)));
    }

    // ------------------------------------------------------------ subscribing

    // A host handler of raw values (they match the event's declaration).
    using handler = std::function<int32_t(std::span<const forge_value>)>;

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
        subscription(Events* events, detail::subscriber* sub) : events_(events), sub_(sub) { }
        Events* events_ = nullptr;
        detail::subscriber* sub_ = nullptr;
    };

    // A host handler for event `e`: `f(args...)` gets its arguments as A...
    // (strings as std::string_view, valid during the call), and returns
    // nothing, whether it handled it (bool), or an int32_t (non-zero:
    // handled). Main thread. Throws std::invalid_argument if `e` is not
    // declared, or with other types.
    template <class... A, class F>
        requires std::invocable<F&, A...>
    [[nodiscard]] subscription subscribe(const event<A...>& e, F f)
    {
        const int32_t id = find(e.name());
        check_declaration(id, e.name(), {detail::type_tag<A>()...});
        return subscribe(id, [f = std::move(f)](std::span<const forge_value> args) mutable -> int32_t {
            return [&]<size_t... I>(std::index_sequence<I...>) -> int32_t {
                using R = std::invoke_result_t<F&, A...>;
                if constexpr (std::is_void_v<R>) {
                    std::invoke(f, detail::from_abi<A>(args[I])...);
                    return 0;
                } else if constexpr (std::is_same_v<R, bool>) {
                    return std::invoke(f, detail::from_abi<A>(args[I])...) ? 1 : 0;
                } else {
                    return static_cast<int32_t>(std::invoke(f, detail::from_abi<A>(args[I])...));
                }
            }(std::index_sequence_for<A...>{});
        });
    }
    // A handler of raw values for a declared event. Main thread. Throws
    // std::invalid_argument if it is not declared.
    [[nodiscard]] subscription subscribe(int32_t event, handler h);

    // Main thread; used by plugins (backends). Subscribing to an undeclared
    // event does nothing: check declaration() first.
    void subscribe(int32_t event, detail::subscriber* sub);
    void unsubscribe(int32_t event, detail::subscriber* sub);
    // Nothing is delivered to `sub` any more (it is going away).
    void forget(detail::subscriber* sub);

    static constexpr int32_t max_events = 4096;

private:
    // Throws std::invalid_argument unless `event` is declared with `params`
    // (detail::type_tag values: structured types are only compared as such).
    void check_declaration(int32_t event, std::string_view name, std::initializer_list<type_ref> params) const;

    struct impl;
    std::unique_ptr<impl> impl_;
};

} // namespace forge
