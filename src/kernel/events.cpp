#include <forge/events.hpp>

#include "kernel/check.hpp"
#include "kernel/log_util.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace forge {

namespace {

// A host function subscribed to an event.
class handler_subscriber final : public detail::subscriber {
public:
    handler_subscriber(Events::handler h, log_sink log, std::string event)
        : handler_(std::move(h))
        , log_(std::move(log))
        , event_(std::move(event))
    {
    }

    int32_t deliver(int32_t /*event*/, std::span<const forge_value> args) override
    {
        if (running_) {
            return 0; // it sent the event itself
        }
        running_ = true;
        struct leave {
            bool& flag;
            ~leave() { flag = false; }
        } leaving{running_};
        try {
            return handler_(args);
        } catch (const std::exception& e) {
            detail::log(log_, log_level::error, "Host handler of event {}: {}", event_, e.what());
        } catch (...) {
            detail::log(log_, log_level::error, "Host handler of event {}: unknown exception", event_);
        }
        return 0;
    }
    [[nodiscard]] bool busy() const override { return running_; }

private:
    Events::handler handler_;
    log_sink log_;
    std::string event_;
    bool running_ = false;
};

// Strings hashed and compared as string_view: no allocation per lookup.
struct string_hash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
};

} // namespace

struct Events::impl {
    struct queued {
        int32_t event;
        std::vector<forge_value> values;
        // The values' strings and encoded values point here. One buffer that
        // moving a queued never moves, and no copy: when the queue grows, its
        // values stay valid.
        std::unique_ptr<char[]> bytes;
    };

    // Most events waiting for a pump: beyond, posts are dropped (and logged),
    // so that a plugin posting in a loop cannot exhaust the host's memory.
    static constexpr size_t max_queued = size_t{64} * 1024;

    log_sink log;
    Limits limits;
    forge_events abi{};
    std::thread::id main = std::this_thread::get_id();

    mutable std::shared_mutex names_mutex;
    std::unordered_map<std::string, int32_t, string_hash, std::equal_to<>> ids;

    std::mutex declare_mutex;
    std::vector<std::atomic<const Event*>> declarations = std::vector<std::atomic<const Event*>>(max_events);
    // Whether a refusal of the event was logged already: once per event.
    std::vector<std::atomic<bool>> refusal_logged = std::vector<std::atomic<bool>>(max_events);

    std::vector<std::atomic<uint32_t>> counts = std::vector<std::atomic<uint32_t>>(max_events); // for wanted()
    std::vector<std::vector<detail::subscriber*>> subscribers; // main thread
    std::vector<std::unique_ptr<handler_subscriber>> handlers; // host handlers, owned

    std::mutex queue_mutex;
    std::vector<queued> queue, delivering;
    bool overflow_logged = false;
    bool pumping = false; // main thread: a subscriber pumping again does nothing

    std::atomic<void (*)(void*)> wake{nullptr};
    std::atomic<void*> wake_ctx{nullptr};

    [[nodiscard]] bool on_main() const { return std::this_thread::get_id() == main; }

    // Why `args` cannot be event `event`'s, or "".
    [[nodiscard]] std::string check(int32_t event, std::span<const forge_value> args) const
    {
        if (event < 0 || event >= max_events) {
            return "invalid event";
        }
        const Event* e = declarations[static_cast<size_t>(event)].load(std::memory_order_acquire);
        if (e == nullptr) {
            return "not declared (declare it with registrar::event)";
        }
        return detail::check_values(limits, e->types, e->signature.params, e->signature.names, args);
    }

    // Logs (once per event) that it was refused.
    void refused(int32_t event, std::string_view why)
    {
        if (event >= 0 && event < max_events
            && refusal_logged[static_cast<size_t>(event)].exchange(true, std::memory_order_relaxed)) {
            return;
        }
        std::string name = std::format("#{}", event);
        {
            const std::shared_lock lock(names_mutex);
            for (const auto& [n, id] : ids) {
                if (id == event) {
                    name = n;
                    break;
                }
            }
        }
        detail::log(log, log_level::error, "Event {} refused: {} (logged once)", name, why);
    }
};

Events::Events(log_sink log, Limits limits) : impl_(std::make_unique<impl>())
{
    impl_->log = std::move(log);
    impl_->limits = limits;
    forge_events& abi = impl_->abi;
    abi.host = this;
    abi.intern = [](void* host, const char* name, size_t len) {
        return static_cast<Events*>(host)->intern({name, len});
    };
    abi.wanted = [](void* host, int32_t event) { return static_cast<Events*>(host)->wanted(event); };
    abi.send = [](void* host, int32_t event, const forge_value* args, size_t count) {
        return static_cast<Events*>(host)->send(event, {args, count});
    };
    abi.post = [](void* host, int32_t event, const forge_value* args, size_t count) {
        static_cast<Events*>(host)->post(event, {args, count});
    };
    abi.set_waker = [](void* host, void (*waker)(void*), void* ctx) {
        static_cast<Events*>(host)->set_waker(waker, ctx);
    };
}

Events::~Events() = default;

const forge_events* Events::abi() const
{
    return &impl_->abi;
}

// ---------------------------------------------------------------- declarations

bool Events::declare(const Event& e)
{
    const int32_t id = intern(e.name);
    if (id < 0 || id >= max_events - 1) {
        detail::log(impl_->log, log_level::error, "Cannot declare event {}: too many events", e.name);
        return false;
    }
    const std::scoped_lock lock(impl_->declare_mutex);
    auto& slot = impl_->declarations[static_cast<size_t>(id)];
    if (const Event* other = slot.load(std::memory_order_relaxed); other != nullptr && other != &e) {
        if (other->signature.params != e.signature.params) {
            detail::log(impl_->log, log_level::error, "Cannot declare event {}: it is declared with other types",
                        e.name);
            return false;
        }
        return true; // the first declaration stays
    }
    slot.store(&e, std::memory_order_release);
    return true;
}

void Events::undeclare(const Event& e)
{
    const int32_t id = find(e.name);
    if (id < 0) {
        return;
    }
    const std::scoped_lock lock(impl_->declare_mutex);
    const Event* expected = &e;
    impl_->declarations[static_cast<size_t>(id)].compare_exchange_strong(expected, nullptr);
}

const Event* Events::declaration(int32_t event) const
{
    if (event < 0 || event >= max_events) {
        return nullptr;
    }
    return impl_->declarations[static_cast<size_t>(event)].load(std::memory_order_acquire);
}

void Events::check_declaration(int32_t event, std::string_view name, std::initializer_list<type_ref> params) const
{
    const Event* e = declaration(event);
    if (e == nullptr) {
        throw std::invalid_argument(std::format("event {} is not declared (declare it with registrar::event)", name));
    }
    const auto& declared = e->signature.params;
    const bool same = std::ranges::equal(declared, params, [](type_ref d, type_ref p) {
        return p == detail::structured_type ? detail::encoded(d) : d == p;
    });
    if (!same) {
        throw std::invalid_argument(std::format("event {} is declared with other types", name));
    }
}

// ---------------------------------------------------------------- names

int32_t Events::intern(std::string_view name)
{
    {
        const std::shared_lock lock(impl_->names_mutex);
        if (auto it = impl_->ids.find(name); it != impl_->ids.end()) {
            return it->second;
        }
    }
    const std::unique_lock lock(impl_->names_mutex);
    if (auto it = impl_->ids.find(name); it != impl_->ids.end()) {
        return it->second;
    }
    const auto id = static_cast<int32_t>(impl_->ids.size());
    if (id >= max_events - 1) {
        // The last id is shared by every name beyond the limit, and is never declared.
        detail::log(impl_->log, log_level::error, "Too many event names: '{}' is not delivered", name);
        return max_events - 1;
    }
    impl_->ids.emplace(std::string(name), id);
    return id;
}

int32_t Events::find(std::string_view name) const
{
    const std::shared_lock lock(impl_->names_mutex);
    auto it = impl_->ids.find(name);
    return it == impl_->ids.end() || declaration(it->second) == nullptr ? -1 : it->second;
}

bool Events::wanted(int32_t event) const
{
    return event >= 0 && event < max_events
           && impl_->counts[static_cast<size_t>(event)].load(std::memory_order_relaxed) > 0;
}

void Events::set_waker(void (*waker)(void*), void* ctx)
{
    impl_->wake_ctx.store(ctx);
    impl_->wake.store(waker);
}

void Events::wake() const
{
    if (auto waker = impl_->wake.load()) {
        waker(impl_->wake_ctx.load());
    }
}

// ---------------------------------------------------------------- subscribers

void Events::subscribe(int32_t event, detail::subscriber* sub)
{
    if (event < 0 || event >= max_events || sub == nullptr || declaration(event) == nullptr) {
        return;
    }
    auto& subscribers = impl_->subscribers;
    if (subscribers.size() <= static_cast<size_t>(event)) {
        subscribers.resize(static_cast<size_t>(event) + 1);
    }
    auto& list = subscribers[static_cast<size_t>(event)];
    if (std::ranges::find(list, sub) != list.end()) {
        return;
    }
    list.push_back(sub);
    impl_->counts[static_cast<size_t>(event)].fetch_add(1, std::memory_order_relaxed);
}

void Events::unsubscribe(int32_t event, detail::subscriber* sub)
{
    if (event < 0 || static_cast<size_t>(event) >= impl_->subscribers.size()) {
        return;
    }
    if (std::erase(impl_->subscribers[static_cast<size_t>(event)], sub) > 0) {
        impl_->counts[static_cast<size_t>(event)].fetch_sub(1, std::memory_order_relaxed);
    }
}

void Events::forget(detail::subscriber* sub)
{
    for (size_t event = 0; event < impl_->subscribers.size(); ++event) {
        unsubscribe(static_cast<int32_t>(event), sub);
    }
}

Events::subscription Events::subscribe(int32_t event, handler h)
{
    const Event* e = declaration(event);
    if (e == nullptr) {
        throw std::invalid_argument(std::format("event #{} is not declared", event));
    }
    auto sub = std::make_unique<handler_subscriber>(std::move(h), impl_->log, e->name);
    subscribe(event, sub.get());
    impl_->handlers.push_back(std::move(sub));
    return {this, impl_->handlers.back().get()};
}

// ---------------------------------------------------------------- delivery

int32_t Events::send(int32_t event, std::span<const forge_value> args)
{
    if (!impl_->on_main()) {
        post(event, args);
        return 0;
    }
    if (!wanted(event) || static_cast<size_t>(event) >= impl_->subscribers.size()) {
        return 0;
    }
    if (std::string why = impl_->check(event, args); !why.empty()) {
        impl_->refused(event, why);
        return 0;
    }
    // A copy: a subscriber may subscribe or unsubscribe while handling it.
    const auto list = impl_->subscribers[static_cast<size_t>(event)];
    const Event* decl = declaration(event);
    for (detail::subscriber* sub : list) {
        const auto& now = impl_->subscribers[static_cast<size_t>(event)];
        if (sub->busy() || std::ranges::find(now, sub) == now.end()
            || (decl != nullptr && !sub->holds(decl->permission_ids))) {
            continue;
        }
        if (const int32_t r = sub->deliver(event, args); r != 0) {
            return r;
        }
    }
    return 0;
}

void Events::broadcast(int32_t event, std::span<const forge_value> args, const std::function<void()>& after)
{
    if (!impl_->on_main()) {
        impl_->refused(event, "broadcast from a thread other than the main one");
        return;
    }
    if (!wanted(event) || static_cast<size_t>(event) >= impl_->subscribers.size()) {
        return;
    }
    if (std::string why = impl_->check(event, args); !why.empty()) {
        impl_->refused(event, why);
        return;
    }
    // A copy: a subscriber may subscribe or unsubscribe while handling it.
    const auto list = impl_->subscribers[static_cast<size_t>(event)];
    const Event* decl = declaration(event);
    for (detail::subscriber* sub : list) {
        const auto& now = impl_->subscribers[static_cast<size_t>(event)];
        if (sub->busy() || std::ranges::find(now, sub) == now.end()
            || (decl != nullptr && !sub->holds(decl->permission_ids))) {
            continue;
        }
        sub->deliver(event, args);
        if (after) {
            after();
        }
    }
}

std::string Events::check(int32_t event, std::span<const forge_value> args) const
{
    return impl_->check(event, args);
}

void Events::post(int32_t event, std::span<const forge_value> args)
{
    if (!wanted(event)) {
        return;
    }
    if (std::string why = impl_->check(event, args); !why.empty()) {
        impl_->refused(event, why);
        return;
    }
    impl::queued q{event, {args.begin(), args.end()}, nullptr};
    size_t bytes = 0;
    for (const forge_value& v : q.values) {
        if (v.type == FORGE_TYPE_STR || v.type == FORGE_TYPE_ENCODED) {
            bytes += v.as.str.len;
        }
    }
    if (bytes > 0) {
        q.bytes = std::make_unique_for_overwrite<char[]>(bytes);
        char* next = q.bytes.get();
        for (forge_value& v : q.values) {
            if ((v.type == FORGE_TYPE_STR || v.type == FORGE_TYPE_ENCODED) && v.as.str.len > 0) {
                std::memcpy(next, v.as.str.data, v.as.str.len);
                v.as.str.data = next;
                next += v.as.str.len;
            }
        }
    }
    static_assert(std::is_nothrow_move_constructible_v<impl::queued>, "the queue must move its events, never copy");
    {
        const std::scoped_lock lock(impl_->queue_mutex);
        if (impl_->queue.size() >= impl::max_queued) {
            if (!impl_->overflow_logged) {
                impl_->overflow_logged = true;
                detail::log(impl_->log, log_level::error, "Event queue full ({} events): events are dropped",
                            impl::max_queued);
            }
            return;
        }
        impl_->queue.push_back(std::move(q));
    }
    wake();
}

void Events::pump()
{
    if (impl_->pumping) {
        return;
    }
    {
        const std::scoped_lock lock(impl_->queue_mutex);
        if (impl_->queue.empty()) {
            return;
        }
        std::swap(impl_->queue, impl_->delivering);
        impl_->overflow_logged = false;
    }
    impl_->pumping = true;
    struct leave {
        impl& self;
        ~leave()
        {
            self.pumping = false;
            const std::scoped_lock lock(self.queue_mutex);
            self.delivering.clear();
        }
    } leaving{*impl_};
    for (const impl::queued& q : impl_->delivering) {
        if (static_cast<size_t>(q.event) >= impl_->subscribers.size()) {
            continue;
        }
        const auto list = impl_->subscribers[static_cast<size_t>(q.event)];
        const Event* decl = declaration(q.event);
        for (detail::subscriber* sub : list) {
            const auto& now = impl_->subscribers[static_cast<size_t>(q.event)];
            if (std::ranges::find(now, sub) != now.end() && (decl == nullptr || sub->holds(decl->permission_ids))) {
                sub->deliver(q.event, q.values);
            }
        }
    }
}

// ---------------------------------------------------------------- subscription

Events::subscription::subscription(subscription&& other) noexcept
    : events_(std::exchange(other.events_, nullptr))
    , sub_(std::exchange(other.sub_, nullptr))
{
}

Events::subscription& Events::subscription::operator=(subscription&& other) noexcept
{
    if (this != &other) {
        reset();
        events_ = std::exchange(other.events_, nullptr);
        sub_ = std::exchange(other.sub_, nullptr);
    }
    return *this;
}

Events::subscription::~subscription()
{
    reset();
}

void Events::subscription::reset()
{
    if (events_ == nullptr) {
        return;
    }
    events_->forget(sub_);
    auto& handlers = events_->impl_->handlers;
    std::erase_if(handlers, [&](const auto& h) { return h.get() == sub_; });
    events_ = nullptr;
    sub_ = nullptr;
}

} // namespace forge
