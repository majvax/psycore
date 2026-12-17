#include <forge/events.hpp>

#include "kernel/log_util.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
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
    explicit handler_subscriber(Events::handler h) : handler_(std::move(h)) { }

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
        return handler_(forge::args("", args));
    }
    [[nodiscard]] bool busy() const override { return running_; }

private:
    Events::handler handler_;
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
        detail::subscriber* target; // null: the subscribers
        std::vector<forge_value> values;
        // The values' strings point here. One buffer that moving a queued never
        // moves, and no copy: when the queue grows, its values stay valid.
        std::unique_ptr<char[]> strings;
    };

    // Most events waiting for a pump: beyond, posts are dropped (and logged),
    // so that a plugin posting in a loop cannot exhaust the host's memory.
    static constexpr size_t max_queued = size_t{64} * 1024;

    log_sink log;
    forge_events abi{};
    std::thread::id main = std::this_thread::get_id();

    mutable std::mutex names_mutex;
    std::unordered_map<std::string, int32_t, string_hash, std::equal_to<>> ids;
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
};

Events::Events(log_sink log) : impl_(std::make_unique<impl>())
{
    impl_->log = std::move(log);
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
    abi.set_waker = [](void* host, void (*wake)(void*), void* ctx) {
        static_cast<Events*>(host)->set_waker(wake, ctx);
    };
}

Events::~Events() = default;

const forge_events* Events::abi() const
{
    return &impl_->abi;
}

int32_t Events::intern(std::string_view name)
{
    const std::scoped_lock lock(impl_->names_mutex);
    if (auto it = impl_->ids.find(name); it != impl_->ids.end()) {
        return it->second;
    }
    const auto id = static_cast<int32_t>(impl_->ids.size());
    if (id >= max_events) {
        detail::log(impl_->log, log_level::error, "Too many event names: '{}' is not delivered", name);
        return max_events - 1; // shares the last one
    }
    impl_->ids.emplace(std::string(name), id);
    return id;
}

bool Events::wanted(int32_t event) const
{
    return event >= 0 && event < max_events
           && impl_->counts[static_cast<size_t>(event)].load(std::memory_order_relaxed) > 0;
}

void Events::set_waker(void (*wake)(void*), void* ctx)
{
    impl_->wake_ctx.store(ctx);
    impl_->wake.store(wake);
}

void Events::subscribe(int32_t event, detail::subscriber* sub)
{
    if (event < 0 || event >= max_events || sub == nullptr) {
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
    const std::scoped_lock lock(impl_->queue_mutex);
    std::erase_if(impl_->queue, [&](const impl::queued& q) { return q.target == sub; });
    for (impl::queued& q : impl_->delivering) {
        if (q.target == sub) {
            q.event = -1; // being delivered: skipped
        }
    }
}

Events::subscription Events::subscribe(std::string_view name, handler h)
{
    const int32_t event = intern(name);
    auto sub = std::make_unique<handler_subscriber>(std::move(h));
    subscribe(event, sub.get());
    impl_->handlers.push_back(std::move(sub));
    return {this, event, impl_->handlers.back().get()};
}

int32_t Events::send(int32_t event, std::span<const forge_value> args)
{
    if (!impl_->on_main()) {
        post(event, args);
        return 0;
    }
    if (!wanted(event) || static_cast<size_t>(event) >= impl_->subscribers.size()) {
        return 0;
    }
    // A copy: a subscriber may subscribe or unsubscribe while handling it.
    const auto list = impl_->subscribers[static_cast<size_t>(event)];
    for (detail::subscriber* sub : list) {
        const auto& now = impl_->subscribers[static_cast<size_t>(event)];
        if (sub->busy() || std::ranges::find(now, sub) == now.end()) {
            continue;
        }
        if (const int32_t r = sub->deliver(event, args); r != 0) {
            return r;
        }
    }
    return 0;
}

void Events::post_to(detail::subscriber* target, int32_t event, std::span<const forge_value> args)
{
    if (event < 0 || event >= max_events) {
        return;
    }
    impl::queued q{event, target, {args.begin(), args.end()}, nullptr};
    size_t bytes = 0;
    for (const forge_value& v : q.values) {
        if (v.type == FORGE_TYPE_STR) {
            bytes += v.as.str.len;
        }
    }
    if (bytes > 0) {
        q.strings = std::make_unique_for_overwrite<char[]>(bytes);
        char* next = q.strings.get();
        for (forge_value& v : q.values) {
            if (v.type == FORGE_TYPE_STR && v.as.str.len > 0) {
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
    if (auto wake = impl_->wake.load()) {
        wake(impl_->wake_ctx.load());
    }
}

void Events::post(int32_t event, std::span<const forge_value> args)
{
    if (wanted(event)) {
        post_to(nullptr, event, args);
    }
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
        if (q.event < 0) {
            continue; // its target went away
        }
        if (q.target != nullptr) {
            q.target->deliver(q.event, q.values);
        } else if (static_cast<size_t>(q.event) < impl_->subscribers.size()) {
            const auto list = impl_->subscribers[static_cast<size_t>(q.event)];
            for (detail::subscriber* sub : list) {
                const auto& now = impl_->subscribers[static_cast<size_t>(q.event)];
                if (std::ranges::find(now, sub) != now.end()) {
                    sub->deliver(q.event, q.values);
                }
            }
        }
    }
}

// ---------------------------------------------------------------- subscription

Events::subscription::subscription(subscription&& other) noexcept
    : events_(std::exchange(other.events_, nullptr))
    , event_(other.event_)
    , sub_(std::exchange(other.sub_, nullptr))
{
}

Events::subscription& Events::subscription::operator=(subscription&& other) noexcept
{
    if (this != &other) {
        reset();
        events_ = std::exchange(other.events_, nullptr);
        event_ = other.event_;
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
