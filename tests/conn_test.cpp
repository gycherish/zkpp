#include <chrono>
#include <string>
#include <system_error>
#include <vector>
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

TEST_CASE("conn::connect_any throws connection_loss when all servers fail", "[conn]") {
    asio::io_context ctx;
    zkpp::conn c{ctx, std::chrono::seconds{5}, false};

    auto servers = zkpp::parse_servers("127.0.0.1:1,127.0.0.1:2");

    bool got_connection_loss = false;

    auto task = [&]() -> exec::task<void> {
        try {
            co_await c.connect_any(servers);
        }
        catch (const std::system_error& e) {
            got_connection_loss = (e.code() == zkpp::errc::connection_loss);
        }
    };

    zkpp::testing::io_thread io{ctx};
    stdexec::sync_wait(task());

    REQUIRE(got_connection_loss);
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
