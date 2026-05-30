#pragma once

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <exec/task.hpp>
#include "zkpp/types.hpp"

namespace zkpp {

struct server_endpoint {
    std::string host;
    std::uint16_t port;
};

// Parses a comma-separated list of "host:port" pairs (the ZK connect-string form).
// Whitespace around entries is trimmed. Throws std::system_error{errc::bad_arguments}
// if any entry is malformed or no valid entries are found.
std::vector<server_endpoint> parse_servers(std::string_view csv);

class conn {
public:
    conn(asio::io_context& ctx, std::chrono::milliseconds conn_timeout, bool read_only);

    conn(const conn&) = delete;
    conn& operator=(const conn&) = delete;
    conn(conn&&) = delete;
    conn& operator=(conn&&) = delete;

    // Resolve and TCP-connect to one of `servers`, trying each in order. If
    // every attempt fails, throws std::system_error carrying the last
    // attempt's original error (e.g. connection_refused / timed_out), which
    // matches error_condition::connection_loss. The current socket is closed before
    // each attempt so retries start clean.
    exec::task<void> connect_any(std::span<const server_endpoint> servers);

    // Exchange ConnectRequest/Response. Pass an empty session_info (session_id == 0)
    // to start a new session with `proposed_session_timeout`; pass a previously
    // returned session_info to resume that session (the server may invalidate it
    // with timeOut == 0, which surfaces as errc::session_expired).
    exec::task<session_info> handshake(
        const session_info& session_in,
        std::chrono::milliseconds proposed_session_timeout);

    // Loops connect_any + handshake against `servers` until success or `deadline`
    // passes, using exponential backoff between attempts. Throws
    // std::system_error{errc::session_expired} on deadline or when the server
    // refuses the session resume. Used by muxer to recover from transient TCP
    // failures while the session is still within its lifetime.
    exec::task<session_info> reconnect_within(
        std::span<const server_endpoint> servers,
        std::chrono::steady_clock::time_point deadline,
        const session_info& session);

    // Length-prefixed frame IO. buf's capacity is preserved so callers can recycle it.
    exec::task<void> read_frame(std::vector<std::uint8_t>& buf);
    exec::task<void> write_frame(std::span<const std::uint8_t> payload);

    asio::ip::tcp::socket& socket() noexcept { return m_sock; }

private:
    asio::io_context& m_ctx;
    asio::ip::tcp::socket m_sock;
    std::vector<std::uint8_t> m_write_hdr;
    std::chrono::milliseconds m_conn_timeout;
    bool m_read_only;
    // Round-robin cursor into the servers list. Bumps past whichever server
    // we last successfully connected to, so the next attempt starts on a
    // different node -- the failed one is likely still down.
    std::size_t m_cursor{0};
};

} // namespace zkpp
