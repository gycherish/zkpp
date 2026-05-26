#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <system_error>
#include <vector>
#include <asio/io_context.hpp>
#include <asio/steady_timer.hpp>
#include <catch2/catch_test_macros.hpp>
#include <exec/asio/use_sender.hpp>
#include <exec/task.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"
#include "watch.hpp"
#include "test_helpers.hpp"

namespace {

bool contains(const std::vector<std::string>& v, std::string_view s) {
    return std::ranges::find(v, s) != v.end();
}

} // namespace

TEST_CASE("registry add splits paths by kind", "[watch]") {
    zkpp::registry r;
    r.add("/a", zkpp::watch_kind::data);
    r.add("/a", zkpp::watch_kind::exists);
    r.add("/b", zkpp::watch_kind::children);

    auto s = r.take_snapshot();
    REQUIRE(contains(s.data, "/a"));
    REQUIRE(contains(s.exists, "/a"));
    REQUIRE_FALSE(contains(s.children, "/a"));
    REQUIRE_FALSE(contains(s.data, "/b"));
    REQUIRE(contains(s.children, "/b"));
    REQUIRE(r.size() == 2);
}

TEST_CASE("registry clear drops all kinds on a path", "[watch]") {
    zkpp::registry r;
    r.add("/a", zkpp::watch_kind::data);
    r.add("/a", zkpp::watch_kind::exists);
    r.add("/b", zkpp::watch_kind::data);

    r.clear("/a");
    auto s = r.take_snapshot();
    REQUIRE_FALSE(contains(s.data, "/a"));
    REQUIRE_FALSE(contains(s.exists, "/a"));
    REQUIRE(contains(s.data, "/b"));
    REQUIRE(r.size() == 1);
}

TEST_CASE("registry clear of unknown path is a no-op", "[watch]") {
    zkpp::registry r;
    r.add("/a", zkpp::watch_kind::data);
    r.clear("/unknown");
    REQUIRE(r.size() == 1);
}

TEST_CASE("event_queue push then pop returns the event", "[watch]") {
    zkpp::event_queue q;
    q.push(zkpp::event{
        .state = zkpp::session_state::connected,
        .type = zkpp::event_type::node_data_changed,
        .path = "/foo",
    });

    auto driver = [&]() -> exec::task<void> {
        auto e = co_await q.pop();
        REQUIRE(e.state == zkpp::session_state::connected);
        REQUIRE(e.type == zkpp::event_type::node_data_changed);
        REQUIRE(e.path == "/foo");
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("event_queue preserves FIFO order across multiple pushes", "[watch]") {
    zkpp::event_queue q;
    for (int i = 0; i < 3; ++i) {
        q.push(zkpp::event{
            .state = zkpp::session_state::connected,
            .type = zkpp::event_type::node_data_changed,
            .path = "/p" + std::to_string(i),
        });
    }

    auto driver = [&]() -> exec::task<void> {
        for (int i = 0; i < 3; ++i) {
            auto e = co_await q.pop();
            REQUIRE(e.path == "/p" + std::to_string(i));
        }
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("event_queue drops oldest event when capacity is exceeded", "[watch]") {
    zkpp::event_queue q{2};
    q.push(zkpp::event{zkpp::session_state::connected, zkpp::event_type::node_data_changed, "/a"});
    q.push(zkpp::event{zkpp::session_state::connected, zkpp::event_type::node_data_changed, "/b"});
    REQUIRE(q.dropped_count() == 0);
    // This third push overflows; /a should be dropped.
    q.push(zkpp::event{zkpp::session_state::connected, zkpp::event_type::node_data_changed, "/c"});
    REQUIRE(q.dropped_count() == 1);

    auto driver = [&]() -> exec::task<void> {
        auto e1 = co_await q.pop();
        REQUIRE(e1.path == "/b");
        auto e2 = co_await q.pop();
        REQUIRE(e2.path == "/c");
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("event_queue close delivers a terminal closed event then throws", "[watch]") {
    zkpp::event_queue q;
    q.close();

    auto driver = [&]() -> exec::task<void> {
        auto first = co_await q.pop();
        REQUIRE(first.state == zkpp::session_state::closed);
        REQUIRE(first.type == zkpp::event_type::none);
        REQUIRE(first.path.empty());

        try {
            (void) co_await q.pop();
            FAIL("expected closed exception");
        }
        catch (const std::system_error& e) {
            REQUIRE(e.code() == zkpp::errc::closed);
        }
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("event_queue close after pending events leaves earlier events deliverable", "[watch]") {
    zkpp::event_queue q;
    q.push(zkpp::event{zkpp::session_state::connected, zkpp::event_type::node_data_changed, "/x"});
    q.close();

    auto driver = [&]() -> exec::task<void> {
        auto e1 = co_await q.pop();
        REQUIRE(e1.path == "/x");
        auto e2 = co_await q.pop();
        REQUIRE(e2.state == zkpp::session_state::closed);
        try {
            (void) co_await q.pop();
            FAIL("expected closed exception");
        }
        catch (const std::system_error& e) {
            REQUIRE(e.code() == zkpp::errc::closed);
        }
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("event_queue pop suspends on empty and resumes on push", "[watch]") {
    asio::io_context ctx;
    zkpp::event_queue q;

    bool got = false;

    auto pop_task = [&]() -> exec::task<void> {
        auto e = co_await q.pop();
        got = (e.state == zkpp::session_state::expired);
    };

    auto push_task = [&]() -> exec::task<void> {
        asio::steady_timer t{ctx};
        t.expires_after(std::chrono::milliseconds{20});
        co_await t.async_wait(exec::asio::use_sender);
        q.push(zkpp::event{
            .state = zkpp::session_state::expired,
            .type = zkpp::event_type::none,
            .path = {},
        });
    };

    zkpp::testing::io_thread io{ctx};
    stdexec::sync_wait(stdexec::when_all(pop_task(), push_task()));

    REQUIRE(got);
}
