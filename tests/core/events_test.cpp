// Events between the host and plugins, without a runtime.

#include <forge/events.hpp>

#include <doctest/doctest.h>

#include <string>
#include <string_view>
#include <vector>

TEST_CASE("posted events keep their strings while the queue grows")
{
    forge::Events events;
    std::vector<std::string> received;
    auto sub = events.subscribe("t.text", [&](const forge::args& a) {
        received.emplace_back(a.get<std::string_view>(0));
        received.back() += a.get<std::string_view>(1);
        return 0;
    });
    // Short and long strings (inline and heap-allocated in std::string), and
    // enough events that the queue reallocates many times before the pump.
    std::vector<std::string> expected;
    for (int i = 0; i < 1000; ++i) {
        const std::string head = "event number " + std::to_string(i);
        const std::string tail = i % 2 == 0 ? std::string("") : std::string(static_cast<size_t>(i % 50), 'x');
        events.post("t.text", head, tail);
        expected.push_back(head + tail);
    }
    events.pump();
    CHECK(received == expected);
}
