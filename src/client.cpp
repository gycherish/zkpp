#include "zkpp/client.hpp"

#include <memory>
#include <asio/io_context.hpp>

namespace zkpp {

class client::impl {
public:
    impl(asio::io_context& ctx, const client_config& cfg)
        : m_ctx{ctx}, m_cfg{cfg} {}

    impl(const impl&) = delete;
    impl& operator=(const impl&) = delete;
    impl(impl&&) = delete;
    impl& operator=(impl&&) = delete;

private:
    asio::io_context& m_ctx;
    client_config m_cfg;
};

client::client(asio::io_context& ctx, const client_config& cfg)
    : m_impl{std::make_unique<impl>(ctx, cfg)} {}

client::~client() = default;

client::client(client&&) noexcept = default;
client& client::operator=(client&&) noexcept = default;

} // namespace zkpp
