#pragma once

#include <chrono>
#include <coroutine>
#include <cstdint>
#include <exception>
#include <queue>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>
#include <asio/steady_timer.hpp>
#include <exec/task.hpp>
#include "zkpp/types.hpp"
#include "conn.hpp"
#include "proto.hpp"

namespace zkpp {

// Multiplexes many concurrent ZK requests over a single conn. Each submit()
// allocates an xid, sends the framed request (serialized with other writes
// through an internal cooperative lock), and suspends until the read loop
// matches an incoming reply by xid. Write order on the wire is not stable
// across concurrent submits; only response-to-request matching is.
class muxer {
public:
    explicit muxer(conn& c);

    muxer(const muxer&) = delete;
    muxer& operator=(const muxer&) = delete;
    muxer(muxer&&) = delete;
    muxer& operator=(muxer&&) = delete;

    // Sends a request (request_header + body) and awaits the matching reply
    // body (without the reply_header). A non-zero err in the reply_header
    // translates to a std::system_error via proto::map_zk_err. A connection
    // failure surfaces as errc::connection_loss.
    exec::task<std::vector<std::uint8_t>> submit(
        proto::opcode op,
        std::span<const std::uint8_t> body);

    // Reader loop + periodic ping heartbeat (every session_timeout / 3). Both
    // run as siblings until the connection fails or one of them tears down.
    // On exit, every still-pending submit is woken with the failure reason
    // (or connection_loss if none was recorded) and the underlying socket is
    // closed so any outstanding asio op aborts promptly.
    exec::task<void> run(std::chrono::milliseconds session_timeout);

private:
    struct pending {
        std::variant<std::monostate, std::vector<std::uint8_t>, std::exception_ptr> result;
        std::coroutine_handle<> awaiter;
    };

    conn& m_conn;
    xid_t m_next_xid{0};
    std::unordered_map<xid_t, pending*> m_pending;

    // Cooperative write lock: only one in-flight write_frame at a time.
    bool m_writing{false};
    std::queue<std::coroutine_handle<>> m_write_waiters;

    bool m_shutdown{false};
    std::exception_ptr m_shutdown_error;
    asio::steady_timer* m_heartbeat_timer{nullptr};

    auto acquire_write();
    void release_write() noexcept;

    auto await_pending(pending& slot, xid_t xid);

    exec::task<void> reader_loop();
    exec::task<void> heartbeat_loop(std::chrono::milliseconds period);

    void dispatch(std::vector<std::uint8_t>& frame);
    void deliver(xid_t xid, std::variant<std::vector<std::uint8_t>, std::exception_ptr> v);
    void shutdown_with(std::exception_ptr ex);
};

} // namespace zkpp
