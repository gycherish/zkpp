#include "muxer.hpp"

#include <chrono>
#include <coroutine>
#include <cstdint>
#include <exception>
#include <span>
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

} // namespace

muxer::muxer(conn& c) : m_conn{c} {}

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
        if (m_shutdown_error) {
            std::rethrow_exception(m_shutdown_error);
        }
        throw std::system_error{make_error_code(errc::connection_loss)};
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
        auto cl = as_connection_loss(write_error);
        shutdown_with(cl);
        std::rethrow_exception(cl);
    }

    co_return co_await await_pending(slot, xid);
}

void muxer::dispatch(std::vector<std::uint8_t>& frame) {
    std::span<const std::uint8_t> cursor{frame};
    auto header = proto::decode_reply_header(cursor);

    if (header.xid == proto::xid_ping) {
        return;
    }
    if (header.xid == proto::xid_notification) {
        // Watch dispatch is a phase 6 concern.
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

void muxer::shutdown_with(std::exception_ptr ex) {
    if (m_shutdown) {
        return;
    }
    m_shutdown = true;
    m_shutdown_error = std::move(ex);

    auto err = m_shutdown_error
        ? m_shutdown_error
        : std::make_exception_ptr(std::system_error{make_error_code(errc::connection_loss)});

    auto snapshot = std::move(m_pending);
    m_pending.clear();
    for (auto& [xid, slot] : snapshot) {
        slot->result = err;
        if (auto h = std::exchange(slot->awaiter, std::coroutine_handle<>{})) {
            h.resume();
        }
    }

    // Wake the heartbeat timer if it is currently waiting.
    if (m_heartbeat_timer) {
        m_heartbeat_timer->cancel();
    }
    // Force any pending socket op (reader's read, writer's write) to abort so
    // both loops unwind without waiting on the network.
    std::error_code ignored;
    m_conn.socket().close(ignored);
}

exec::task<void> muxer::reader_loop() {
    std::vector<std::uint8_t> frame_buf;
    while (!m_shutdown) {
        try {
            co_await m_conn.read_frame(frame_buf);
        }
        catch (...) {
            shutdown_with(as_connection_loss(std::current_exception()));
            co_return;
        }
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
        // If timer is cancelled, the sender completes with set_stopped and
        // the coroutine exits cleanly here without throwing.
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
            shutdown_with(as_connection_loss(write_error));
            break;
        }
    }

    m_heartbeat_timer = nullptr;
}

exec::task<void> muxer::run(std::chrono::milliseconds session_timeout) {
    auto period = session_timeout / 3;
    if (period <= std::chrono::milliseconds{0}) {
        period = std::chrono::seconds{1};
    }
    co_await stdexec::when_all(reader_loop(), heartbeat_loop(period));
}

} // namespace zkpp
