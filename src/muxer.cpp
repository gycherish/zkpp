#include "muxer.hpp"

#include <chrono>
#include <coroutine>
#include <cstdint>
#include <exception>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>
#include <asio/steady_timer.hpp>
#include <exec/asio/use_sender.hpp>
#include <exec/task.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/error.hpp"
#include "conn.hpp"
#include "proto.hpp"
#include "watch.hpp"

namespace zkpp {

namespace {

std::exception_ptr as_connection_loss(std::exception_ptr e) {
    try {
        std::rethrow_exception(e);
    }
    catch (const std::exception& ex) {
        return std::make_exception_ptr(std::system_error{
            make_error_code(errc::connection_loss), ex.what()});
    }
}

bool is_session_expired(std::exception_ptr e) {
    try {
        std::rethrow_exception(e);
    }
    catch (const std::system_error& ex) {
        return ex.code() == errc::session_expired;
    }
    catch (const std::exception&) {
        return false;
    }
}

} // namespace

muxer::muxer(conn& c, registry& reg, event_queue& events)
    : m_conn{c}, m_registry{reg}, m_event_queue{events} {}

auto muxer::acquire_write() {
    struct awaiter {
        muxer* m;
        bool await_ready() noexcept {
            if (m->m_writing) {
                return false;
            }
            m->m_writing = true;
            return true;
        }
        void await_suspend(std::coroutine_handle<> h) noexcept {
            m->m_write_waiters.push(h);
        }
        void await_resume() noexcept {}
    };
    return awaiter{this};
}

void muxer::release_write() noexcept {
    if (m_write_waiters.empty()) {
        m_writing = false;
        return;
    }
    auto h = m_write_waiters.front();
    m_write_waiters.pop();
    h.resume();
}

auto muxer::acquire_auth() {
    struct awaiter {
        muxer* m;
        bool await_ready() noexcept {
            if (m->m_authing) {
                return false;
            }
            m->m_authing = true;
            return true;
        }
        void await_suspend(std::coroutine_handle<> h) noexcept {
            m->m_auth_waiters.push(h);
        }
        void await_resume() noexcept {}
    };
    return awaiter{this};
}

void muxer::release_auth() noexcept {
    if (m_auth_waiters.empty()) {
        m_authing = false;
        return;
    }
    auto h = m_auth_waiters.front();
    m_auth_waiters.pop();
    h.resume();
}

auto muxer::await_pending(pending& slot, xid_t xid) {
    struct awaiter {
        muxer* m;
        pending* slot;
        xid_t xid;

        bool await_ready() noexcept {
            return !std::holds_alternative<std::monostate>(slot->result);
        }
        void await_suspend(std::coroutine_handle<> h) noexcept {
            slot->awaiter = h;
        }
        std::vector<std::uint8_t> await_resume() {
            m->m_pending.erase(xid);
            if (auto* ex = std::get_if<std::exception_ptr>(&slot->result)) {
                std::rethrow_exception(*ex);
            }
            return std::move(std::get<std::vector<std::uint8_t>>(slot->result));
        }
    };
    return awaiter{this, &slot, xid};
}

exec::task<std::vector<std::uint8_t>> muxer::submit(
    proto::opcode op,
    std::span<const std::uint8_t> body)
{
    if (m_shutdown) {
        throw std::system_error{make_error_code(m_terminal_reason)};
    }

    auto xid = ++m_next_xid;
    pending slot;
    m_pending[xid] = &slot;

    std::vector<std::uint8_t> frame;
    proto::encode(frame, proto::request_header{.xid = xid, .op = op});
    frame.insert(frame.end(), body.begin(), body.end());

    co_await acquire_write();
    std::exception_ptr write_error;
    try {
        co_await m_conn.write_frame(frame);
    }
    catch (...) {
        write_error = std::current_exception();
    }
    release_write();

    if (write_error) {
        m_pending.erase(xid);
        std::rethrow_exception(as_connection_loss(write_error));
    }

    co_return co_await await_pending(slot, xid);
}

exec::task<void> muxer::submit_auth(std::span<const std::uint8_t> body) {
    if (m_shutdown) {
        throw std::system_error{make_error_code(m_terminal_reason)};
    }

    co_await acquire_auth();

    pending slot;
    m_pending[proto::xid_auth] = &slot;

    std::vector<std::uint8_t> frame;
    proto::encode(frame, proto::request_header{
        .xid = proto::xid_auth,
        .op = proto::opcode::auth,
    });
    frame.insert(frame.end(), body.begin(), body.end());

    co_await acquire_write();
    std::exception_ptr write_error;
    try {
        co_await m_conn.write_frame(frame);
    }
    catch (...) {
        write_error = std::current_exception();
    }
    release_write();

    if (write_error) {
        m_pending.erase(proto::xid_auth);
        release_auth();
        std::rethrow_exception(as_connection_loss(write_error));
    }

    std::exception_ptr resume_error;
    try {
        co_await await_pending(slot, proto::xid_auth);
    }
    catch (...) {
        resume_error = std::current_exception();
    }
    release_auth();
    if (resume_error) {
        std::rethrow_exception(resume_error);
    }
}

void muxer::dispatch(std::vector<std::uint8_t>& frame) {
    std::span<const std::uint8_t> cursor{frame};
    auto header = proto::decode_reply_header(cursor);

    if (header.xid == proto::xid_ping || header.xid == proto::xid_set_watches) {
        // Out-of-band reply with no pending caller. Body is ignored.
        return;
    }
    if (header.xid == proto::xid_notification) {
        // Server-pushed watch event: clear the registry entry (ZK fires each
        // path's watches once) and route to the event queue for next_event().
        auto e = proto::decode_watcher_event(cursor);
        m_registry.clear(e.path);
        m_event_queue.push(std::move(e));
        return;
    }

    if (header.err != 0) {
        deliver(header.xid, std::make_exception_ptr(std::system_error{
            make_error_code(proto::map_zk_err(header.err))}));
        return;
    }

    deliver(header.xid, std::vector<std::uint8_t>{cursor.begin(), cursor.end()});
}

void muxer::deliver(
    xid_t xid,
    std::variant<std::vector<std::uint8_t>, std::exception_ptr> v)
{
    auto it = m_pending.find(xid);
    if (it == m_pending.end()) {
        return;
    }
    auto* slot = it->second;
    if (auto* bytes = std::get_if<std::vector<std::uint8_t>>(&v)) {
        slot->result = std::move(*bytes);
    }
    else {
        slot->result = std::get<std::exception_ptr>(v);
    }
    if (auto h = std::exchange(slot->awaiter, std::coroutine_handle<>{})) {
        h.resume();
    }
}

void muxer::wake_all_pending(std::exception_ptr ex) {
    auto snapshot = std::move(m_pending);
    m_pending.clear();
    for (auto& [xid, slot] : snapshot) {
        slot->result = ex;
        if (auto h = std::exchange(slot->awaiter, std::coroutine_handle<>{})) {
            h.resume();
        }
    }
}

exec::task<void> muxer::reader_loop() {
    std::vector<std::uint8_t> frame_buf;
    while (!m_shutdown) {
        co_await m_conn.read_frame(frame_buf);
        dispatch(frame_buf);
    }
}

exec::task<void> muxer::heartbeat_loop(std::chrono::milliseconds period) {
    asio::steady_timer timer{m_conn.socket().get_executor()};
    m_heartbeat_timer = &timer;

    std::vector<std::uint8_t> ping_frame;
    proto::encode(ping_frame, proto::request_header{
        .xid = proto::xid_ping,
        .op = proto::opcode::ping,
    });

    while (!m_shutdown) {
        timer.expires_after(period);
        co_await timer.async_wait(exec::asio::use_sender);
        if (m_shutdown) {
            break;
        }

        co_await acquire_write();
        std::exception_ptr write_error;
        try {
            co_await m_conn.write_frame(ping_frame);
        }
        catch (...) {
            write_error = std::current_exception();
        }
        release_write();
        if (write_error) {
            m_heartbeat_timer = nullptr;
            std::rethrow_exception(write_error);
        }
    }

    m_heartbeat_timer = nullptr;
}

exec::task<void> muxer::send_set_watches() {
    auto snap = m_registry.take_snapshot();
    if (snap.data.empty() && snap.exists.empty() && snap.children.empty()) {
        co_return;
    }

    std::vector<std::uint8_t> body;
    proto::encode(body, proto::set_watches_req{
        .relative_zxid = 0,
        .data_watches = snap.data,
        .exist_watches = snap.exists,
        .child_watches = snap.children,
    });

    std::vector<std::uint8_t> frame;
    proto::encode(frame, proto::request_header{
        .xid = proto::xid_set_watches,
        .op = proto::opcode::set_watches,
    });
    frame.insert(frame.end(), body.begin(), body.end());

    co_await acquire_write();
    std::exception_ptr write_error;
    try {
        co_await m_conn.write_frame(frame);
    }
    catch (...) {
        write_error = std::current_exception();
    }
    release_write();
    if (write_error) {
        std::rethrow_exception(write_error);
    }
}

exec::task<void> muxer::run(
    std::vector<server_endpoint> servers,
    session_info initial_session)
{
    auto session = initial_session;

    while (!m_shutdown) {
        auto session_deadline =
            std::chrono::steady_clock::now() + session.session_timeout;
        auto period = session.session_timeout / 3;
        if (period <= std::chrono::milliseconds{0}) {
            period = std::chrono::seconds{1};
        }

        std::exception_ptr session_failure;
        try {
            // upon_stopped is required so that close() cancelling the socket
            // (which makes reader_loop and heartbeat_loop both set_stopped via
            // use_sender) does not propagate stopped through this co_await
            // and unwind the entire run() task. We want to fall through to
            // the m_shutdown check and co_return normally instead.
            co_await (stdexec::when_all(reader_loop(), heartbeat_loop(period))
                      | stdexec::upon_stopped([] {}));
        }
        catch (...) {
            session_failure = std::current_exception();
        }

        // heartbeat_loop points m_heartbeat_timer at a local timer and clears it on its own
        // return paths, but a cancelled heartbeat_loop (reader_loop errored first, so the
        // when_all stopped it) unwinds through the stopped channel without clearing it, leaving
        // the pointer dangling at the destroyed local. Clear it here: once the when_all above has
        // returned that timer is gone regardless of how, so a concurrent close() during the
        // reconnect below must not dereference it.
        m_heartbeat_timer = nullptr;

        // Whatever the cause, no pending request from the previous socket
        // can be answered now -- the server has no memory of them on the
        // new socket. Wake them all with connection_loss so callers can
        // retry; watches will be restored via set_watches after reconnect.
        wake_all_pending(std::make_exception_ptr(std::system_error{
            make_error_code(errc::connection_loss)}));

        if (m_shutdown) {
            co_return;
        }
        if (!session_failure) {
            // Both loops returned without error and without shutdown? Treat
            // as a clean stop.
            co_return;
        }

        // Connection dropped: surface a connecting state so consumers can see
        // the reconnect window (connecting -> connected on success, or
        // connecting -> expired if the session is lost).
        m_event_queue.push(event{
            .state = session_state::connecting,
            .type = event_type::none,
            .path = {},
        });

        // Try to reconnect within the session's remaining lifetime.
        try {
            session = co_await m_conn.reconnect_within(servers, session_deadline, session);
        }
        catch (...) {
            if (is_session_expired(std::current_exception())) {
                m_event_queue.push(event{
                    .state = session_state::expired,
                    .type = event_type::none,
                    .path = {},
                });
                m_event_queue.close();
                wake_all_pending(std::make_exception_ptr(std::system_error{
                    make_error_code(errc::session_expired)}));
                // Mark the muxer terminal so any further submit() fails fast
                // with session_expired instead of writing to a dead socket
                // (or, worse, stalling on a reader_loop that no longer runs).
                m_shutdown = true;
                m_terminal_reason = errc::session_expired;
                co_return;
            }
            throw;
        }

        try {
            co_await send_set_watches();
        }
        catch (...) {
            // set_watches write failed: treat as another connection loss
            // and loop around to attempt another reconnect.
            continue;
        }

        m_event_queue.push(event{
            .state = session_state::connected,
            .type = event_type::none,
            .path = {},
        });
    }
}

void muxer::reset() noexcept {
    m_shutdown = false;
    m_terminal_reason = errc::closed;
    m_pending.clear();
    m_writing = false;
    m_authing = false;
    // The waiter queues should already be drained because every prior
    // submit() that grabbed (or was waiting for) the write/auth lock has
    // been woken via wake_all_pending and unwound. Swap with empty queues
    // defensively so a stray waiter from a broken invariant doesn't carry
    // over to the next session.
    decltype(m_write_waiters){}.swap(m_write_waiters);
    decltype(m_auth_waiters){}.swap(m_auth_waiters);
    m_heartbeat_timer = nullptr;
}

void muxer::close() {
    if (m_shutdown) {
        return;
    }
    m_shutdown = true;

    wake_all_pending(std::make_exception_ptr(std::system_error{
        make_error_code(errc::connection_loss)}));

    m_event_queue.close();

    if (m_heartbeat_timer) {
        m_heartbeat_timer->cancel();
    }
    std::error_code ignored;
    m_conn.socket().close(ignored);
}

} // namespace zkpp
