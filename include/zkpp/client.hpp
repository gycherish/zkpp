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
    exec::task<void> close();
    exec::task<event> next_event();

private:
    class impl;
    std::unique_ptr<impl> m_impl;
};

} // namespace zkpp
