#include <chrono>
#include <span>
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
#include "conn.hpp"
#include "muxer.hpp"
#include "proto.hpp"
#include "test_helpers.hpp"

TEST_CASE("muxer round-trips an exists request for /", "[muxer][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }
    auto servers = zkpp::parse_servers(*env);

    asio::io_context ctx;
    zkpp::conn c{ctx};
    zkpp::testing::io_thread io{ctx};

    auto setup = [&]() -> exec::task<void> {
        co_await c.connect_any(servers);
        (void) co_await c.handshake({}, std::chrono::milliseconds{30000});
    };
    stdexec::sync_wait(setup());

    zkpp::muxer mux{c};
    bool ok = false;

    auto driver = [&]() -> exec::task<void> {
        std::vector<std::uint8_t> body;
        zkpp::proto::encode(body, zkpp::proto::exists_req{.path = "/", .watch = false});

        auto resp_bytes = co_await mux.submit(zkpp::proto::opcode::exists, body);
        std::span<const std::uint8_t> cursor{resp_bytes};
        auto resp = zkpp::proto::decode_exists_resp(cursor);
        ok = (resp.stat.czxid >= 0);

        std::error_code ignored;
        c.socket().close(ignored);
    };

    stdexec::sync_wait(stdexec::when_all(mux.run(), driver()));

    REQUIRE(ok);
}

TEST_CASE("muxer surfaces no_node for get on a missing path", "[muxer][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }
    auto servers = zkpp::parse_servers(*env);

    asio::io_context ctx;
    zkpp::conn c{ctx};
    zkpp::testing::io_thread io{ctx};

    auto setup = [&]() -> exec::task<void> {
        co_await c.connect_any(servers);
        (void) co_await c.handshake({}, std::chrono::milliseconds{30000});
    };
    stdexec::sync_wait(setup());

    zkpp::muxer mux{c};
    bool got_no_node = false;

    auto driver = [&]() -> exec::task<void> {
        std::vector<std::uint8_t> body;
        zkpp::proto::encode(body, zkpp::proto::get_data_req{
            .path = "/zkpp-no-such-node-please",
            .watch = false,
        });
        try {
            (void) co_await mux.submit(zkpp::proto::opcode::get_data, body);
        }
        catch (const std::system_error& e) {
            got_no_node = (e.code() == zkpp::errc::no_node);
        }

        std::error_code ignored;
        c.socket().close(ignored);
    };

    stdexec::sync_wait(stdexec::when_all(mux.run(), driver()));

    REQUIRE(got_no_node);
}

TEST_CASE("muxer submit on closed socket throws connection_loss", "[muxer][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }
    auto servers = zkpp::parse_servers(*env);

    asio::io_context ctx;
    zkpp::conn c{ctx};
    zkpp::testing::io_thread io{ctx};

    auto setup = [&]() -> exec::task<void> {
        co_await c.connect_any(servers);
        (void) co_await c.handshake({}, std::chrono::milliseconds{30000});
    };
    stdexec::sync_wait(setup());

    // Close the socket out-of-band; subsequent submit's write must fail and
    // surface as connection_loss, regardless of the underlying asio error code.
    std::error_code ignored;
    c.socket().close(ignored);

    zkpp::muxer mux{c};
    bool got_connection_loss = false;

    auto driver = [&]() -> exec::task<void> {
        std::vector<std::uint8_t> body;
        zkpp::proto::encode(body, zkpp::proto::exists_req{.path = "/", .watch = false});
        try {
            (void) co_await mux.submit(zkpp::proto::opcode::exists, body);
        }
        catch (const std::system_error& e) {
            got_connection_loss = (e.code() == zkpp::errc::connection_loss);
        }
    };

    stdexec::sync_wait(driver());

    REQUIRE(got_connection_loss);
}
