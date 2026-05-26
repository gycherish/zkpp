#pragma once

#include <memory>
#include <set>
#include <string_view>
#include <exec/task.hpp>
#include <asio/io_context.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/types.hpp"

namespace zkpp {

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
    exec::task<std::string> create(std::string_view path, create_mode mode, std::span<const std::uint8_t> data = {});
    exec::task<void> remove(std::string_view path, version_t version = any_version);
    exec::task<node_info> get(std::string_view path, bool watch = false);
    exec::task<std::set<std::string>> children(std::string_view path, bool watch = false);
    exec::task<bool> exists(std::string_view path, bool watch = false);
    exec::task<void> set(std::string_view path, std::span<const std::uint8_t> data, version_t version = any_version);
    exec::task<void> close();
    exec::task<event> next_event();

private:
    class impl;
    std::unique_ptr<impl> m_impl;
};

} // namespace zkpp
