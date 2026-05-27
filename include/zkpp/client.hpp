#pragma once

#include <memory>
#include <set>
#include <string_view>
#include <exec/task.hpp>
#include <asio/io_context.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/types.hpp"

namespace zkpp {

/**
 * @brief ZooKeeper client over a single multiplexed TCP connection.
 *
 * @note Threading: the asio::io_context passed in must be driven by at most
 *       one thread at a time (i.e. only one caller of ctx.run() / run_one() /
 *       poll() at any instant). Internal state is not synchronised, so running
 *       the io_context concurrently from multiple threads will race. When
 *       multi-threaded execution is desired, drive the context from a single
 *       worker thread and dispatch calls onto it via asio::post or
 *       asio::dispatch.
 */
class client {
public:
    explicit client(asio::io_context& ctx, const client_config& cfg);
    ~client();

    client(const client&) = delete;
    client& operator=(const client&) = delete;
    client(client&&) noexcept;
    client& operator=(client&&) noexcept;

    exec::task<session_info> connect();
    exec::task<session_info> connect(const session_info& info);
    // create atomically applies the ACL list to the new node; an empty acls
    // span falls back to OPEN_ACL_UNSAFE. Auto-created intermediates use the
    // same acls, so a restrictive list missing CREATE for the current session
    // will fail at the first missing parent. Use set_acl to change ACL
    // post-hoc (which has a brief window with the previous ACL).
    exec::task<std::string> create(std::string_view path, create_mode mode, std::span<const acl> acls = {});
    exec::task<void> remove(std::string_view path, version_t version = any_version);
    exec::task<node_info> get(std::string_view path, bool watch = false);
    exec::task<std::set<std::string>> children(std::string_view path, bool watch = false);
    exec::task<bool> exists(std::string_view path, bool watch = false);
    exec::task<void> set(std::string_view path, std::span<const std::uint8_t> data, version_t version = any_version);
    exec::task<std::vector<acl>> get_acl(std::string_view path);
    exec::task<void> set_acl(std::string_view path, std::span<const acl> acls, version_t version = any_version);
    // Attaches a digest-scheme identity to the current session. The server
    // hashes "user:password" and adds the resulting principal to the
    // session's identity list, so subsequent operations can satisfy ACLs
    // whose id is "user:base64(sha1(user:password))". Persists across
    // transparent reconnects within the session; lost on session expiry.
    // Must be called after connect(); concurrent calls are serialised
    // internally. Throws errc::auth_failed only on protocol-level rejection
    // (ZK's digest provider accepts any well-formed user:password).
    //
    // Other ZK schemes (world, ip, auth) don't need add_*_auth -- world is
    // implicit, ip is derived server-side from the socket, and auth in an
    // ACL refers to whatever identities have already been added. sasl and
    // x509 require multi-round / TLS-derived auth and are out of scope.
    exec::task<void> add_digest_auth(std::string_view user, std::string_view password);
    exec::task<void> close();
    exec::task<event> next_event();

private:
    class impl;
    std::unique_ptr<impl> m_impl;
};

} // namespace zkpp
