#pragma once

#include <memory>
#include <set>
#include <string_view>
#include <exec/task.hpp>
#include <asio/io_context.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/types.hpp"

namespace zkpp {

/// ZooKeeper client over a single multiplexed TCP connection.
///
/// Threading: the asio::io_context passed in must be driven by at most one
/// thread at a time (i.e. only one caller of ctx.run() / run_one() / poll()
/// at any instant). Internal state is not synchronised, so running the
/// io_context concurrently from multiple threads will race. When
/// multi-threaded execution is desired, drive the context from a single
/// worker thread and dispatch calls onto it via asio::post / asio::dispatch.
///
/// Lifetime: the client owns no background task on its own -- the muxer
/// loops are driven by run(), which the caller awaits/spawns. Destroying
/// the client is safe once run() has returned (close() makes it return).
class client {
public:
    /// Constructs a client bound to `ctx` using the connection parameters in
    /// `cfg`. Does not initiate a connection -- call connect() for that.
    ///
    /// @throws std::system_error{errc::bad_arguments} when cfg.servers is
    ///         malformed or empty.
    explicit client(asio::io_context& ctx, const client_config& cfg);

    ~client();

    client(const client&) = delete;
    client& operator=(const client&) = delete;
    client(client&&) noexcept;
    client& operator=(client&&) noexcept;

    /// Initiates a new ZK session: connects to one of the servers in
    /// client_config.servers (with conn_timeout per attempt) and runs the
    /// handshake proposing client_config.session_timeout. After it returns
    /// you must drive run() to pump the reader / heartbeat loops -- pending
    /// business calls block on their responses, so nothing makes progress
    /// until run() is being awaited. The returned session_info carries the
    /// server-clamped negotiated session_timeout (not the proposed value).
    ///
    /// The same client instance can be reused: once a previous run() has
    /// returned (via close() or a session_expired exit), calling connect()
    /// again starts a fresh session on the same instance. The terminal
    /// state from the previous lifecycle is cleared automatically. The
    /// previous run() must have returned -- calling connect() while a
    /// run() is still alive races on internal state and is undefined.
    ///
    /// @throws std::system_error carrying the last transport error (e.g.
    ///         connection_refused / timed_out) if every server attempt fails;
    ///         it matches error_condition::connection_loss while keeping the
    ///         concrete code.
    /// @throws std::system_error{errc::session_expired} if the server
    ///         rejects the handshake.
    exec::task<session_info> connect();

    /// Resumes a previously established session whose session_info was
    /// captured from an earlier connect() return. Failure modes match the
    /// no-argument overload; an expired session_id is rejected as
    /// errc::session_expired.
    exec::task<session_info> connect(const session_info& info);

    /// Creates a znode at `path` with `mode`, writing `data` as its initial
    /// contents, optionally with an explicit ACL list. An empty `acls` span
    /// falls back to ZK's OPEN_ACL_UNSAFE (world / anyone / all).
    ///
    /// Recursive: every missing prefix of `path` is created as an empty
    /// persistent node with the same `acls` (ZK forbids ephemeral parents);
    /// `data` is written only to the final segment. A restrictive list that
    /// omits the CREATE perm for the calling session fails at the first
    /// missing intermediate.
    ///
    /// Idempotent: calling create on an existing leaf returns the original
    /// path without modifying its data or ACL (use set / set_acl for that).
    ///
    /// For create_mode::*_sequential, ZK appends a numeric suffix server-
    /// side; the return value is the actual assigned path.
    ///
    /// @return The actual path of the created (or pre-existing) node.
    exec::task<std::string> create(std::string_view path, create_mode mode,
                                   std::span<const std::uint8_t> data = {},
                                   std::span<const acl> acls = {});

    /// Deletes the znode at `path`. CAS via `version`: when `version` is
    /// not any_version the server only deletes if its current version
    /// matches.
    ///
    /// Idempotent: deleting a path that does not exist succeeds silently --
    /// the node is already in the desired (absent) state.
    ///
    /// @throws std::system_error{errc::not_empty} if the node has children.
    /// @throws std::system_error{errc::bad_version} on CAS mismatch.
    exec::task<void> remove(std::string_view path, version_t version = any_version);

    /// Reads the data and stat of the znode at `path`. With `watch=true`
    /// the server arms a one-shot watch that fires on the next data change
    /// or deletion; the resulting event surfaces through next_event().
    ///
    /// @throws std::system_error{errc::no_node} if the path does not exist.
    exec::task<node_info> get(std::string_view path, bool watch = false);

    /// Lists the children of the znode at `path`. With `watch=true` arms a
    /// one-shot watch on the path's child set.
    ///
    /// @throws std::system_error{errc::no_node} if the path does not exist.
    exec::task<std::set<std::string>> children(std::string_view path, bool watch = false);

    /// Tests whether a znode exists at `path`. Unlike get / children, this
    /// returns false instead of throwing for a missing node; the watch
    /// (when armed) still fires on subsequent creation.
    exec::task<bool> exists(std::string_view path, bool watch = false);

    /// Writes `data` to the znode at `path`. CAS via `version`.
    ///
    /// @throws std::system_error{errc::no_node} if the path does not exist.
    /// @throws std::system_error{errc::bad_version} on CAS mismatch.
    exec::task<void> set(std::string_view path, std::span<const std::uint8_t> data, version_t version = any_version);

    /// Returns the current ACL list of the znode at `path`.
    ///
    /// @throws std::system_error{errc::no_node} if the path does not exist.
    exec::task<std::vector<acl>> get_acl(std::string_view path);

    /// Replaces the ACL list of the znode at `path` with `acls`. CAS via
    /// `version`.
    ///
    /// @throws std::system_error{errc::no_node} if the path does not exist.
    /// @throws std::system_error{errc::bad_version} on CAS mismatch.
    /// @throws std::system_error{errc::invalid_acl} if `acls` is malformed.
    exec::task<void> set_acl(std::string_view path, std::span<const acl> acls, version_t version = any_version);

    /// Attaches a digest-scheme identity to the current session. The server
    /// hashes "user:password" and adds the resulting principal to the
    /// session's identity list, so subsequent operations can satisfy ACLs
    /// whose id is "user:base64(sha1(user:password))". Persists across
    /// transparent reconnects within the session; lost on session expiry.
    /// Must be called after connect(); concurrent calls are serialised
    /// internally.
    ///
    /// Other ZK schemes don't need add_*_auth: world is implicit; ip is
    /// derived server-side from the socket; auth in an ACL refers to
    /// whatever identities have already been added. sasl and x509 require
    /// multi-round / TLS-derived auth and are out of scope.
    ///
    /// @throws std::system_error{errc::auth_failed} if the server rejects
    ///         the credential at the protocol level.
    exec::task<void> add_digest_auth(std::string_view user, std::string_view password);

    /// Drives the muxer's reader and heartbeat loops. Must be awaited (or
    /// spawned) after connect() returns -- without it pending submit()s
    /// never get their responses dispatched. The task returns when close()
    /// is called (clean shutdown) or throws errc::session_expired if the
    /// session is lost beyond recovery.
    ///
    /// Typical use:
    ///     co_await c.connect();
    ///     co_await stdexec::when_all(c.run(), business(c));
    /// where business() ends by calling c.close() so run() unwinds and the
    /// when_all completes.
    exec::task<void> run();

    /// Synchronously signals shutdown: cancels the muxer's pending IO, wakes
    /// any in-flight business call with errc::connection_loss, and pushes a
    /// terminal event{state: closed}. The run() task unwinds shortly after.
    /// Idempotent.
    ///
    /// After close: subsequent business calls throw errc::closed;
    /// next_event() returns the terminal closed event once and then also
    /// throws errc::closed.
    void close() noexcept;

    /// Returns the next event in the queue, suspending if it is empty.
    /// Events include session state transitions (connected after a
    /// successful reconnect, expired on session loss, closed on shutdown)
    /// and watch triggers (node_created / node_deleted /
    /// node_data_changed / node_children_changed for previously armed
    /// watches).
    ///
    /// @throws std::system_error{errc::closed} once the terminal closed
    ///         event has been consumed.
    exec::task<event> next_event();

private:
    class impl;
    std::unique_ptr<impl> m_impl;
};

} // namespace zkpp
