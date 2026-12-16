#include "kv.hpp"

#include <format>
#include <stdexcept>

void kv_t::set(std::string_view key, std::string_view value)
{
    entries_.insert_or_assign(std::string(key), std::string(value));
}

std::string kv_t::get(std::string_view key) const
{
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        throw std::out_of_range(std::format("kv: no key '{}'", key));
    }
    return it->second;
}

bool kv_t::has(std::string_view key) const
{
    return entries_.contains(key);
}

bool kv_t::erase(std::string_view key)
{
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        return false;
    }
    entries_.erase(it);
    return true;
}

int64_t kv_t::size() const
{
    return static_cast<int64_t>(entries_.size());
}
