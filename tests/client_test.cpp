#include <array>
#include <chrono>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>
#include <exec/task.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/client.hpp"
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"
#include "test_helpers.hpp"

namespace {

zkpp::client_config make_config(std::string servers) {
    zkpp::client_config cfg;
    cfg.servers = std::move(servers);
    return cfg;
}

// Connects, then runs c.run() alongside `body(session)` via when_all. When
// body finishes (success or exception) c.close() is called so run() unwinds,
// and any exception from body propagates up after the join.
//
// upon_stopped is required: c.close() cancels the muxer's pending socket
// read, asio reports it as op_aborted, exec::asio::use_sender maps that to
// set_stopped, and exec::task propagates stopped up through when_all. That
// would otherwise unwind the caller's coroutine past the rest of its body
// (so a test that does two with_session calls in a row would silently skip
// the second one). Absorbing stopped back to set_value keeps the caller's
// flow intact -- the close was intentional, after all.
template <typename Body>
exec::task<void> with_session(zkpp::client& c, Body body) {
    auto session = co_await c.connect();
    auto wrapped = [&]() -> exec::task<void> {
        std::exception_ptr ex;
        try {
            co_await body(session);
        }
        catch (...) {
            ex = std::current_exception();
        }
        c.close();
        if (ex) std::rethrow_exception(ex);
    };
    co_await (stdexec::when_all(c.run(), wrapped()) | stdexec::upon_stopped([] {}));
}

} // namespace

TEST_CASE("client basic CRUD against local zk", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info& session) -> exec::task<void> {
            REQUIRE(session.session_id != 0);

            auto path = co_await c.create("/zkpp-test-crud", zkpp::create_mode::ephemeral);
            REQUIRE(path == "/zkpp-test-crud");

            REQUIRE(co_await c.exists("/zkpp-test-crud", false));

            auto node = co_await c.get("/zkpp-test-crud", false);
            REQUIRE(node.data.empty());

            std::vector<std::uint8_t> payload{0x01, 0x02, 0x03};
            co_await c.set("/zkpp-test-crud", payload, -1);

            auto node2 = co_await c.get("/zkpp-test-crud", false);
            REQUIRE(node2.data == payload);

            auto kids = co_await c.children("/", false);
            REQUIRE(kids.contains("zkpp-test-crud"));

            co_await c.remove("/zkpp-test-crud", -1);
            REQUIRE_FALSE(co_await c.exists("/zkpp-test-crud", false));
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client create is recursive and creates missing parents as persistent", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info&) -> exec::task<void> {
            // Clean up any leftovers from a previous run.
            for (auto p : {"/zkpp-recur/a/b", "/zkpp-recur/a", "/zkpp-recur"}) {
                try { co_await c.remove(p, -1); }
                catch (const std::system_error&) { /* ignore */ }
            }

            // Deepest path does not exist yet; intermediates must be auto-created.
            auto leaf = co_await c.create("/zkpp-recur/a/b", zkpp::create_mode::persistent);
            REQUIRE(leaf == "/zkpp-recur/a/b");

            REQUIRE(co_await c.exists("/zkpp-recur", false));
            REQUIRE(co_await c.exists("/zkpp-recur/a", false));
            REQUIRE(co_await c.exists("/zkpp-recur/a/b", false));

            // Bottom-up cleanup so the test leaves zk clean.
            co_await c.remove("/zkpp-recur/a/b", -1);
            co_await c.remove("/zkpp-recur/a", -1);
            co_await c.remove("/zkpp-recur", -1);
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client create on an existing path is idempotent", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info&) -> exec::task<void> {
            try { co_await c.remove("/zkpp-idem", -1); }
            catch (const std::system_error&) { /* ignore */ }

            auto p1 = co_await c.create("/zkpp-idem", zkpp::create_mode::persistent);
            REQUIRE(p1 == "/zkpp-idem");

            // Second create must not throw; the existing node is left untouched.
            auto p2 = co_await c.create("/zkpp-idem", zkpp::create_mode::persistent);
            REQUIRE(p2 == "/zkpp-idem");

            auto node = co_await c.get("/zkpp-idem", false);
            REQUIRE(node.data.empty());

            co_await c.remove("/zkpp-idem", -1);
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client delete of a missing node succeeds", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info&) -> exec::task<void> {
            // Removing a node that does not exist is a no-op, not an error.
            co_await c.remove("/zkpp-absent", -1);

            // Create then remove twice; the second remove is also a no-op.
            co_await c.create("/zkpp-idem-del", zkpp::create_mode::persistent);
            co_await c.remove("/zkpp-idem-del", -1);
            co_await c.remove("/zkpp-idem-del", -1);
            REQUIRE_FALSE(co_await c.exists("/zkpp-idem-del", false));
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client create writes initial data to the leaf", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info&) -> exec::task<void> {
            // Idempotent remove clears any leftover from a previous run.
            co_await c.remove("/zkpp-data", -1);

            std::vector<std::uint8_t> payload{0xde, 0xad, 0xbe, 0xef};
            auto path = co_await c.create("/zkpp-data", zkpp::create_mode::persistent, payload);
            REQUIRE(path == "/zkpp-data");

            auto node = co_await c.get("/zkpp-data", false);
            REQUIRE(node.data == payload);

            co_await c.remove("/zkpp-data", -1);
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client sequential create returns a suffixed path", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info&) -> exec::task<void> {
            auto p = co_await c.create("/zkpp-seq-", zkpp::create_mode::ephemeral_sequential);
            REQUIRE(p.size() > std::string_view{"/zkpp-seq-"}.size());
            REQUIRE(p.starts_with("/zkpp-seq-"));
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client get with watch delivers node_data_changed when another session writes", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client watcher{ctx, make_config(*env)};
    zkpp::client mutator{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    zkpp::event ev{};

    auto driver = [&]() -> exec::task<void> {
        co_await watcher.connect();
        co_await mutator.connect();

        auto body = [&]() -> exec::task<void> {
            std::exception_ptr ex;
            try {
                // Mutator sets up the node; watcher watches it.
                (void) co_await mutator.create("/zkpp-test-watch", zkpp::create_mode::ephemeral);
                (void) co_await watcher.get("/zkpp-test-watch", true);

                // Mutator writes, expect the watcher to see a node_data_changed event.
                std::vector<std::uint8_t> payload{0xAB};
                co_await mutator.set("/zkpp-test-watch", payload, -1);

                ev = co_await watcher.next_event();
            }
            catch (...) {
                ex = std::current_exception();
            }
            watcher.close();
            mutator.close();
            if (ex) std::rethrow_exception(ex);
        };
        co_await stdexec::when_all(watcher.run(), mutator.run(), body());
    };

    stdexec::sync_wait(driver());

    REQUIRE(ev.path == "/zkpp-test-watch");
    REQUIRE(ev.type == zkpp::event_type::node_data_changed);
    REQUIRE(ev.state == zkpp::session_state::connected);
}

TEST_CASE("client close emits terminal closed event then makes next_event throw", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    bool got_closed_event = false;
    bool subsequent_throws_closed = false;
    bool business_throws_closed = false;

    auto driver = [&]() -> exec::task<void> {
        co_await c.connect();
        c.close();   // synchronous shutdown; no run() ever started

        auto terminal = co_await c.next_event();
        got_closed_event =
            (terminal.state == zkpp::session_state::closed)
            && (terminal.type == zkpp::event_type::none);

        try {
            (void) co_await c.next_event();
        }
        catch (const std::system_error& e) {
            subsequent_throws_closed = (e.code() == zkpp::errc::closed);
        }

        try {
            (void) co_await c.exists("/", false);
        }
        catch (const std::system_error& e) {
            business_throws_closed = (e.code() == zkpp::errc::closed);
        }
    };

    stdexec::sync_wait(driver());

    REQUIRE(got_closed_event);
    REQUIRE(subsequent_throws_closed);
    REQUIRE(business_throws_closed);
}

TEST_CASE("client exists with watch fires node_created when path appears", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client watcher{ctx, make_config(*env)};
    zkpp::client mutator{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    zkpp::event ev{};

    auto driver = [&]() -> exec::task<void> {
        co_await watcher.connect();
        co_await mutator.connect();

        auto body = [&]() -> exec::task<void> {
            std::exception_ptr ex;
            try {
                // Ensure the path does not exist; arm the exists watch on it.
                try { co_await mutator.remove("/zkpp-test-exists", -1); }
                catch (const std::system_error&) { /* ignore if absent */ }

                bool present = co_await watcher.exists("/zkpp-test-exists", true);
                REQUIRE_FALSE(present);

                (void) co_await mutator.create("/zkpp-test-exists", zkpp::create_mode::ephemeral);

                ev = co_await watcher.next_event();
            }
            catch (...) {
                ex = std::current_exception();
            }
            watcher.close();
            mutator.close();
            if (ex) std::rethrow_exception(ex);
        };
        co_await stdexec::when_all(watcher.run(), mutator.run(), body());
    };

    stdexec::sync_wait(driver());

    REQUIRE(ev.path == "/zkpp-test-exists");
    REQUIRE(ev.type == zkpp::event_type::node_created);
}

TEST_CASE("client create atomically applies an explicit acl list", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info&) -> exec::task<void> {
            std::array<zkpp::acl, 1> acls{
                zkpp::acl{
                    .perms = zkpp::acl_perm::read | zkpp::acl_perm::write,
                    .scheme = "world",
                    .id = "anyone",
                },
            };
            auto path = co_await c.create(
                "/zkpp-test-acl-create", zkpp::create_mode::ephemeral, {}, acls);
            REQUIRE(path == "/zkpp-test-acl-create");

            // Verify the ACL the server stored matches what we asked for, with
            // no transient OPEN_ACL_UNSAFE window in between.
            auto fetched = co_await c.get_acl("/zkpp-test-acl-create");
            REQUIRE(fetched.size() == 1);
            REQUIRE(fetched[0].perms == (zkpp::acl_perm::read | zkpp::acl_perm::write));
            REQUIRE(fetched[0].scheme == "world");
            REQUIRE(fetched[0].id == "anyone");
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client add_digest_auth completes a digest handshake", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info&) -> exec::task<void> {
            // ZK's digest provider accepts any well-formed user:password and
            // hashes it into a session principal -- success means the wire
            // round-trip works. The second call exercises the internal auth
            // serialisation lock.
            co_await c.add_digest_auth("alice", "secret");
            co_await c.add_digest_auth("alice", "secret");
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client set_acl + get_acl round-trip narrows and reads back the acl", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        co_await with_session(c, [&](const zkpp::session_info&) -> exec::task<void> {
            // create always lands as OPEN_ACL_UNSAFE; narrow it after the fact.
            auto path = co_await c.create("/zkpp-test-acl", zkpp::create_mode::ephemeral);
            REQUIRE(path == "/zkpp-test-acl");

            auto initial = co_await c.get_acl("/zkpp-test-acl");
            REQUIRE(initial.size() == 1);
            REQUIRE(initial[0].perms == zkpp::acl_perm::all);
            REQUIRE(initial[0].scheme == "world");
            REQUIRE(initial[0].id == "anyone");

            std::array<zkpp::acl, 1> narrow{
                zkpp::acl{
                    .perms = zkpp::acl_perm::read,
                    .scheme = "world",
                    .id = "anyone",
                },
            };
            co_await c.set_acl("/zkpp-test-acl", narrow, -1);

            auto after = co_await c.get_acl("/zkpp-test-acl");
            REQUIRE(after.size() == 1);
            REQUIRE(after[0].perms == zkpp::acl_perm::read);
        });
    };

    stdexec::sync_wait(driver());
}

TEST_CASE("client can be reused across multiple connect/run/close cycles", "[client][integration]") {
    auto env = zkpp::testing::getenv_string("ZKPP_TEST_SERVERS");
    if (!env) {
        SKIP("ZKPP_TEST_SERVERS not set; integration test skipped");
    }

    asio::io_context ctx;
    zkpp::client c{ctx, make_config(*env)};
    zkpp::testing::io_thread io{ctx};

    auto driver = [&]() -> exec::task<void> {
        // First cycle on this client instance: create a persistent node so
        // we can observe state surviving across cycles.
        co_await with_session(c, [&](const zkpp::session_info& s) -> exec::task<void> {
            REQUIRE(s.session_id != 0);
            co_await c.remove("/zkpp-reuse", -1);   // idempotent
            auto path = co_await c.create("/zkpp-reuse", zkpp::create_mode::persistent);
            REQUIRE(path == "/zkpp-reuse");
        });

        // Second cycle on the same instance: must succeed (terminal state
        // from the first cycle was cleared) and must see the node from the
        // previous session.
        co_await with_session(c, [&](const zkpp::session_info& s) -> exec::task<void> {
            REQUIRE(s.session_id != 0);
            REQUIRE(co_await c.exists("/zkpp-reuse", false));
            co_await c.remove("/zkpp-reuse", -1);
            REQUIRE_FALSE(co_await c.exists("/zkpp-reuse", false));
        });
    };

    stdexec::sync_wait(driver());
}
