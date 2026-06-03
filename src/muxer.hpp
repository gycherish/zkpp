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
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"
#include "conn.hpp"
#include "proto.hpp"
#include "watch.hpp"

namespace zkpp {

// Multiplexes many concurrent ZK requests over a single conn. Each submit()
// allocates an xid, sends the framed request (serialised with other writes
// through an internal cooperative lock), and suspends until the read loop
// matches an incoming reply by xid. Write order on the wire is not stable
// across concurrent submits; only response-to-request matching is.
//
// run() owns the long-running reader + heartbeat loops and the reconnect
// loop: TCP-level disconnects within the session window are recovered
// transparently via conn::reconnect_within plus a set_watches replay, while
// session expiry surfaces a terminal event{state: expired} through the
// event_queue.
class muxer {
public:
    muxer(conn& c, registry& reg, event_queue& events);

    muxer(const muxer&) = delete;
    muxer& operator=(const muxer&) = delete;
    muxer(muxer&&) = delete;
    muxer& operator=(muxer&&) = delete;

    // Sends a request (request_header + body) and awaits the matching reply
    // body (without the reply_header). A non-zero err in the reply_header
    // translates to a std::system_error via proto::map_zk_err. A connection
    // failure surfaces as errc::connection_loss; a session-level failure as
    // errc::session_expired.
    exec::task<std::vector<std::uint8_t>> submit(
        proto::opcode op,
        std::span<const std::uint8_t> body);

    // Specialised submit for AuthPacket: uses the fixed xid_auth, serialises
    // against any other in-flight auth (replies cannot be demultiplexed by
    // xid since they all carry xid_auth). Returns the empty response body on
    // success; throws errc::auth_failed (or another mapped errc) if the
    // server rejects the credential.
    exec::task<void> submit_auth(std::span<const std::uint8_t> body);

    // Outer run loop. Drives reader + heartbeat for one session attempt; on
    // a transient connection loss attempts conn::reconnect_within plus a
    // set_watches replay, then resumes. Exits cleanly when close() is called,
    // when the session is no longer recoverable, or when the user releases
    // the muxer.
    exec::task<void> run(
        std::vector<server_endpoint> servers,
        session_info initial_session);

    // Signals run() to stop. Wakes any pending submit with connection_loss,
    // pushes a terminal closed event into the event queue, cancels the
    // heartbeat timer, and closes the socket so both reader and heartbeat
    // unwind promptly.
    void close();

    // Drops the terminal state set by close() (or by a session-expired exit
    // from run()) and clears the per-session lock and pending bookkeeping so
    // a brand-new run() cycle can start on the same instance. Must only be
    // called once the previous run() has returned -- otherwise there is no
    // task to drive the reset bookkeeping and behaviour is undefined.
    void reset() noexcept;

private:
    struct pending {
        std::variant<std::monostate, std::vector<std::uint8_t>, std::exception_ptr> result;
        std::coroutine_handle<> awaiter;
    };

    conn& m_conn;
    registry& m_registry;
    event_queue& m_event_queue;

    xid_t m_next_xid{0};
    std::unordered_map<xid_t, pending*> m_pending;

    // Cooperative write lock: only one in-flight write_frame at a time.
    bool m_writing{false};
    std::queue<std::coroutine_handle<>> m_write_waiters;

    // Cooperative auth lock: ZK auth replies all carry xid_auth so there is
    // no way to demultiplex concurrent in-flight auth requests on the wire.
    // We serialise add_auth callers so only one auth round-trip is in flight.
    bool m_authing{false};
    std::queue<std::coroutine_handle<>> m_auth_waiters;

    bool m_shutdown{false};
    // Why run() became terminal. submit()/submit_auth() throw this once
    // m_shutdown is set. Defaults to closed for the close() path; the
    // session-expired branch in run() overrides it to session_expired so
    // post-expiry business calls fail fast with the right reason.
    errc m_terminal_reason{errc::closed};
    asio::steady_timer* m_heartbeat_timer{nullptr};

    auto acquire_write();
    void release_write() noexcept;

    auto acquire_auth();
    void release_auth() noexcept;

    auto await_pending(pending& slot, xid_t xid);

    exec::task<void> reader_loop();
    exec::task<void> heartbeat_loop(std::chrono::milliseconds period);
    exec::task<void> send_set_watches();

    void dispatch(std::vector<std::uint8_t>& frame);
    void deliver(xid_t xid, std::variant<std::vector<std::uint8_t>, std::exception_ptr> v);

    void wake_all_pending(std::exception_ptr ex);
};

} // namespace zkpp
