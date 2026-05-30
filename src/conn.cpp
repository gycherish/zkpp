#include "conn.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <asio/buffer.hpp>
#include <asio/connect.hpp>
#include <asio/read.hpp>
#include <asio/steady_timer.hpp>
#include <asio/write.hpp>
#include <asio/ip/tcp.hpp>
#include <exec/asio/use_sender.hpp>
#include <exec/task.hpp>
#include <exec/when_any.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"
#include "jute.hpp"
#include "proto.hpp"

namespace zkpp {

namespace {

// Races `op` against a timer of `timeout`. The first to complete wins; the
// loser is cancelled via stop_token propagation -- exec::asio::use_sender
// binds the receiver's stop_token to asio's cancellation_signal, so a pending
// async op is properly aborted on the asio side. If the timer wins, throws
// operation_timeout; otherwise the op's value/error is forwarded.
template <typename Op>
exec::task<void> with_timeout(asio::io_context& ctx, Op op, std::chrono::milliseconds timeout) {
    asio::steady_timer timer{ctx};
    timer.expires_after(timeout);

    bool timed_out = false;
    co_await exec::when_any(
        std::move(op),
        timer.async_wait(exec::asio::use_sender)
            | stdexec::then([&]() noexcept { timed_out = true; }));

    if (timed_out) {
        throw std::system_error{make_error_code(errc::operation_timeout)};
    }
}

std::string_view trim(std::string_view s) noexcept {
    auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && is_space(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

server_endpoint parse_one(std::string_view spec) {
    auto colon = spec.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon == spec.size() - 1) {
        throw std::system_error{make_error_code(errc::bad_arguments), std::string{spec}};
    }
    auto host = spec.substr(0, colon);
    auto port_text = spec.substr(colon + 1);
    std::uint16_t port = 0;
    auto [ptr, ec] = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (ec != std::errc{} || ptr != port_text.data() + port_text.size()) {
        throw std::system_error{make_error_code(errc::bad_arguments), std::string{spec}};
    }
    return server_endpoint{std::string{host}, port};
}

} // namespace

std::vector<server_endpoint> parse_servers(std::string_view csv) {
    std::vector<server_endpoint> out;
    std::size_t cursor = 0;
    while (cursor <= csv.size()) {
        auto comma = csv.find(',', cursor);
        auto end = comma == std::string_view::npos ? csv.size() : comma;
        auto entry = trim(csv.substr(cursor, end - cursor));
        if (!entry.empty()) {
            out.push_back(parse_one(entry));
        }
        if (comma == std::string_view::npos) {
            break;
        }
        cursor = comma + 1;
    }
    if (out.empty()) {
        throw std::system_error{make_error_code(errc::bad_arguments), "no server endpoints"};
    }
    return out;
}

conn::conn(asio::io_context& ctx, std::chrono::milliseconds conn_timeout, bool read_only)
    : m_ctx{ctx},
      m_sock{ctx},
      m_conn_timeout{conn_timeout},
      m_read_only{read_only}
{}

exec::task<void> conn::connect_any(std::span<const server_endpoint> servers) {
    if (servers.empty()) {
        throw std::system_error{make_error_code(errc::bad_arguments), "empty server list"};
    }
    asio::ip::tcp::resolver resolver{m_ctx};
    std::error_code last_error{};
    auto n = servers.size();
    for (std::size_t i = 0; i < n; ++i) {
        auto idx = (m_cursor + i) % n;
        const auto& srv = servers[idx];
        if (m_sock.is_open()) {
            std::error_code ignored;
            m_sock.close(ignored);
        }
        try {
            auto attempt = [&]() -> exec::task<void> {
                auto endpoints = co_await resolver.async_resolve(
                    srv.host, std::to_string(srv.port), exec::asio::use_sender);
                co_await asio::async_connect(m_sock, endpoints, exec::asio::use_sender);
            };
            co_await with_timeout(m_ctx, attempt(), m_conn_timeout);
            m_cursor = (idx + 1) % n;
            co_return;
        }
        catch (const std::system_error& e) {
            last_error = e.code();
        }
    }
    // Preserve the original transport error (e.g. connection_refused, timed
    // out) so callers see the concrete reason; it still matches
    // error_condition::connection_loss via zkpp_error_category's equivalent().
    throw std::system_error{
        last_error ? last_error : make_error_code(errc::connection_loss),
        "all connection attempts failed"};
}

exec::task<session_info> conn::handshake(
    const session_info& session_in,
    std::chrono::milliseconds proposed_session_timeout) {
    auto proposed = session_in.session_id == 0
        ? proposed_session_timeout
        : session_in.session_timeout;

    proto::connect_req req{
        .protocol_version = 0,
        .last_zxid_seen = 0,
        .timeout_ms = static_cast<std::int32_t>(proposed.count()),
        .session_id = session_in.session_id,
        .password = session_in.password,
        .read_only = m_read_only,
    };

    std::vector<std::uint8_t> buf;
    proto::encode(buf, req);

    auto exchange = [&]() -> exec::task<void> {
        co_await write_frame(buf);
        buf.clear();
        co_await read_frame(buf);
    };
    co_await with_timeout(m_ctx, exchange(), m_conn_timeout);

    std::span<const std::uint8_t> cursor{buf};
    auto resp = proto::decode_connect_resp(cursor);
    if (resp.timeout_ms == 0) {
        throw std::system_error{make_error_code(errc::session_expired)};
    }

    co_return session_info{
        .session_id = resp.session_id,
        .password = resp.password,
        .session_timeout = std::chrono::milliseconds{resp.timeout_ms},
    };
}

exec::task<session_info> conn::reconnect_within(
    std::span<const server_endpoint> servers,
    std::chrono::steady_clock::time_point deadline,
    const session_info& session)
{
    using clock = std::chrono::steady_clock;
    asio::steady_timer backoff{m_ctx};
    auto sleep = std::chrono::milliseconds{100};
    auto max_sleep = std::chrono::milliseconds{1000};

    while (clock::now() < deadline) {
        try {
            co_await connect_any(servers);
            auto new_session = co_await handshake(session, session.session_timeout);
            co_return new_session;
        }
        catch (const std::system_error& e) {
            if (e.code() == errc::session_expired) {
                throw;
            }
            // Otherwise it's a transient connection failure; back off and retry.
        }

        auto remaining = deadline - clock::now();
        if (remaining <= std::chrono::milliseconds{0}) {
            break;
        }
        auto wait = std::min(sleep, std::chrono::duration_cast<std::chrono::milliseconds>(remaining));
        backoff.expires_after(wait);
        co_await backoff.async_wait(exec::asio::use_sender);
        sleep = std::min(sleep * 2, max_sleep);
    }

    throw std::system_error{
        make_error_code(errc::session_expired),
        "reconnect deadline exceeded"};
}

exec::task<void> conn::read_frame(std::vector<std::uint8_t>& buf) {
    std::array<std::uint8_t, 4> hdr{};
    co_await asio::async_read(m_sock, asio::buffer(hdr), exec::asio::use_sender);

    std::span<const std::uint8_t> cursor{hdr};
    auto len = jute::decode_int32(cursor);
    if (len < 0) {
        throw std::system_error{make_error_code(errc::marshalling_error)};
    }
    buf.resize(static_cast<std::size_t>(len));
    if (len > 0) {
        co_await asio::async_read(m_sock, asio::buffer(buf), exec::asio::use_sender);
    }
}

exec::task<void> conn::write_frame(std::span<const std::uint8_t> payload) {
    m_write_hdr.clear();
    jute::encode_int32(m_write_hdr, static_cast<std::int32_t>(payload.size()));

    std::array<asio::const_buffer, 2> bufs{
        asio::buffer(m_write_hdr),
        asio::buffer(payload.data(), payload.size()),
    };
    co_await asio::async_write(m_sock, bufs, exec::asio::use_sender);
}

} // namespace zkpp
