#include <chrono>
#include <string>
#include <system_error>
#include <vector>
#include <asio/error.hpp>
#include <asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>
#include <exec/task.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"
#include "conn.hpp"
#include "test_helpers.hpp"

TEST_CASE("conn::parse_servers parses a single host:port", "[conn]") {
    auto eps = zkpp::parse_servers("127.0.0.1:2181");
    REQUIRE(eps.size() == 1);
    REQUIRE(eps[0].host == "127.0.0.1");
    REQUIRE(eps[0].port == 2181);
}

TEST_CASE("conn::parse_servers parses comma-separated csv", "[conn]") {
    auto eps = zkpp::parse_servers("a:1,b:2,c:3");
    REQUIRE(eps.size() == 3);
    REQUIRE(eps[0].host == "a");
    REQUIRE(eps[0].port == 1);
    REQUIRE(eps[1].host == "b");
    REQUIRE(eps[1].port == 2);
    REQUIRE(eps[2].host == "c");
    REQUIRE(eps[2].port == 3);
}

TEST_CASE("conn::parse_servers trims whitespace around entries", "[conn]") {
    auto eps = zkpp::parse_servers(" a:1 ,\tb:2 , c:3 ");
    REQUIRE(eps.size() == 3);
    REQUIRE(eps[0].host == "a");
    REQUIRE(eps[1].host == "b");
    REQUIRE(eps[2].host == "c");
}

TEST_CASE("conn::parse_servers rejects malformed entries", "[conn]") {
    for (auto bad : {"hostonly", "host:abc", "host:"}) {
        try {
            zkpp::parse_servers(bad);
            FAIL("expected std::system_error to be thrown");
        }
        catch (const std::system_error& e) {
            REQUIRE(e.code() == zkpp::errc::bad_arguments);
        }
    }
}

TEST_CASE("conn::parse_servers rejects empty input", "[conn]") {
    try {
        zkpp::parse_servers("");
        FAIL("expected std::system_error to be thrown");
    }
    catch (const std::system_error& e) {
        REQUIRE(e.code() == zkpp::errc::bad_arguments);
    }
}

TEST_CASE("connection_loss condition classifies transport errors", "[error]") {
    using zkpp::error_condition;
    // zkpp's own loss (internal wake-ups, ZK CONNECTIONLOSS).
    REQUIRE(zkpp::make_error_code(zkpp::errc::connection_loss) == error_condition::connection_loss);
    // asio transport errors (asio.system / asio.misc categories).
    REQUIRE(std::error_code{asio::error::connection_refused} == error_condition::connection_loss);
    REQUIRE(std::error_code{asio::error::eof} == error_condition::connection_loss);
    REQUIRE(std::error_code{asio::error::broken_pipe} == error_condition::connection_loss);
    // std/generic transport errors.
    REQUIRE(std::make_error_code(std::errc::timed_out) == error_condition::connection_loss);
    // Unrelated errors must not match.
    REQUIRE_FALSE(zkpp::make_error_code(zkpp::errc::no_node) == error_condition::connection_loss);
    REQUIRE_FALSE(std::error_code{asio::error::address_in_use} == error_condition::connection_loss);
}

TEST_CASE("conn::connect_any preserves the original error and matches connection_loss", "[conn]") {
    asio::io_context ctx;
    zkpp::conn c{ctx, std::chrono::seconds{5}, false};

    auto servers = zkpp::parse_servers("127.0.0.1:1,127.0.0.1:2");

    bool matches_condition = false;
    std::error_code original{};

    auto task = [&]() -> exec::task<void> {
        try {
            co_await c.connect_any(servers);
        }
        catch (const std::system_error& e) {
            matches_condition = (e.code() == zkpp::error_condition::connection_loss);
            original = e.code();
        }
    };

    zkpp::testing::io_thread io{ctx};
    stdexec::sync_wait(task());

    // The concrete transport error is preserved (refused ports)...
    REQUIRE(original == asio::error::connection_refused);
    // ...and still classifies as connection_loss via the condition category.
    REQUIRE(matches_condition);
}

TEST_CASE("conn::connect_any throws bad_arguments for empty server list", "[conn]") {
    asio::io_context ctx;
    zkpp::conn c{ctx, std::chrono::seconds{5}, false};

    std::vector<zkpp::server_endpoint> empty;

    bool got_bad_arguments = false;

    auto task = [&]() -> exec::task<void> {
        try {
            co_await c.connect_any(empty);
        }
        catch (const std::system_error& e) {
            got_bad_arguments = (e.code() == zkpp::errc::bad_arguments);
        }
    };

    zkpp::testing::io_thread io{ctx};
    stdexec::sync_wait(task());

    REQUIRE(got_bad_arguments);
}


TEST_CASE("conn handshake gets a session id from local zk", "[conn][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }
    auto servers = zkpp::parse_servers(*env);

    asio::io_context ctx;
    zkpp::conn c{ctx, std::chrono::seconds{5}, false};

    zkpp::session_info session{};

    auto task = [&]() -> exec::task<void> {
        co_await c.connect_any(servers);
        session = co_await c.handshake(zkpp::session_info{}, std::chrono::milliseconds{30000});
    };

    zkpp::testing::io_thread io{ctx};
    stdexec::sync_wait(task());

    REQUIRE(session.session_id != 0);
    REQUIRE(session.session_timeout > std::chrono::milliseconds{0});
}

TEST_CASE("conn handshake surfaces session_expired for stale session", "[conn][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }
    auto servers = zkpp::parse_servers(*env);

    asio::io_context ctx;
    zkpp::conn c{ctx, std::chrono::seconds{5}, false};

    zkpp::session_info stale{
        .session_id = 0xDEADBEEF,
        .password = {},
        .session_timeout = std::chrono::milliseconds{5000},
    };

    bool got_session_expired = false;

    auto task = [&]() -> exec::task<void> {
        co_await c.connect_any(servers);
        try {
            (void) co_await c.handshake(stale, std::chrono::milliseconds{5000});
        }
        catch (const std::system_error& e) {
            got_session_expired = (e.code() == zkpp::errc::session_expired);
        }
    };

    zkpp::testing::io_thread io{ctx};
    stdexec::sync_wait(task());

    REQUIRE(got_session_expired);
}
