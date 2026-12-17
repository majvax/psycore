#include "text.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace text {

std::string upper(std::string_view s)
{
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

std::string repeat(std::string_view s, int32_t times)
{
    if (times < 0 || static_cast<size_t>(times) * s.size() > 1 << 20) {
        throw std::invalid_argument("text.repeat: times must be in [0, 1 MiB / len]");
    }
    std::string out;
    out.reserve(static_cast<size_t>(times) * s.size());
    for (int32_t i = 0; i < times; ++i) {
        out += s;
    }
    return out;
}

int64_t words(std::string_view s)
{
    int64_t n = 0;
    bool in_word = false;
    for (unsigned char c : s) {
        const bool space = std::isspace(c) != 0;
        n += static_cast<int64_t>(!space && !in_word);
        in_word = !space;
    }
    return n;
}

} // namespace text
