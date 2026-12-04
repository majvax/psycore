#include "counter.hpp"

int64_t counter_t::increment(std::string_view name, int64_t by)
{
    auto it = counters_.find(name);
    if (it == counters_.end()) {
        it = counters_.emplace(std::string(name), 0).first;
    }
    return it->second += by;
}

int64_t counter_t::value(std::string_view name) const
{
    auto it = counters_.find(name);
    return it == counters_.end() ? 0 : it->second;
}

void counter_t::reset(std::string_view name)
{
    if (auto it = counters_.find(name); it != counters_.end()) {
        counters_.erase(it);
    }
}
