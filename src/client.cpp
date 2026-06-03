#include "zkpp/client.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <asio/io_context.hpp>
#include <exec/task.hpp>
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"
#include "conn.hpp"
#include "muxer.hpp"
#include "proto.hpp"
#include "watch.hpp"

namespace zkpp {

class client::impl {
public:
    impl(asio::io_context& ctx, const client_config& cfg)
        : m_cfg{cfg},
          m_servers{parse_servers(cfg.servers)},
          m_conn{ctx, cfg.conn_timeout, cfg.read_only},
          m_mux{m_conn, m_registry, m_event_queue}
    {}

    impl(const impl&) = delete;
    impl& operator=(const impl&) = delete;
    impl(impl&&) = delete;
    impl& operator=(impl&&) = delete;

    exec::task<session_info> connect() {
        return connect_impl(session_info{});
    }

    exec::task<session_info> connect(const session_info& info) {
        return connect_impl(info);
    }

    // Walks every prefix of `path` in order, creating each one if absent. The
    // last segment carries the caller's `mode` and `data`; preceding segments
    // are forced to persistent (ZK forbids ephemerals from owning children)
    // and created empty. node_exists anywhere is treated as "already there,
    // keep going", so calling create on an existing leaf is idempotent -- the
    // existing node's data is left untouched (use set to overwrite).
    exec::task<std::string> create(std::string_view path, create_mode mode,
                                   std::span<const std::uint8_t> data, std::span<const acl> acls) {
        std::string result;
        std::size_t pos = 1;
        while (true) {
            auto next = path.find('/', pos);
            bool last = (next == std::string_view::npos);
            auto seg = last ? path : path.substr(0, next);

            std::vector<std::uint8_t> body;
            proto::encode(body, proto::create_req{
                .path = seg,
                .data = last ? data : std::span<const std::uint8_t>{},
                .acls = acls,
                .mode = last ? mode : create_mode::persistent,
            });

            try {
                auto resp_bytes = co_await m_mux.submit(proto::opcode::create, body);
                if (last) {
                    std::span<const std::uint8_t> cursor{resp_bytes};
                    result = std::move(proto::decode_create_resp(cursor).path);
                }
            }
            catch (const std::system_error& e) {
                if (e.code() != errc::node_exists) {
                    throw;
                }
                if (last) {
                    result = path;
                }
            }

            if (last) {
                co_return result;
            }
            pos = next + 1;
        }
    }

    exec::task<void> remove(std::string_view path, version_t version) {
        std::vector<std::uint8_t> body;
        proto::encode(body, proto::remove_req{
            .path = path,
            .version = version,
        });
        try {
            co_await m_mux.submit(proto::opcode::remove, body);
        }
        catch (const std::system_error& e) {
            // Idempotent: a missing node is already in the desired state.
            // bad_version (node present but version mismatch) still propagates.
            if (e.code() != errc::no_node) {
                throw;
            }
        }
    }

    exec::task<node_info> get(std::string_view path, bool watch) {
        if (watch) {
            m_registry.add(path, watch_kind::data);
        }
        std::vector<std::uint8_t> body;
        proto::encode(body, proto::get_data_req{
            .path = path,
            .watch = watch,
        });
        auto resp_bytes = co_await m_mux.submit(proto::opcode::get_data, body);
        std::span<const std::uint8_t> cursor{resp_bytes};
        auto resp = proto::decode_get_data_resp(cursor);
        co_return node_info{
            .stat = resp.stat,
            .data = std::move(resp.data),
        };
    }

    exec::task<std::set<std::string>> children(std::string_view path, bool watch) {
        if (watch) {
            m_registry.add(path, watch_kind::children);
        }
        std::vector<std::uint8_t> body;
        proto::encode(body, proto::get_children_req{
            .path = path,
            .watch = watch,
        });
        auto resp_bytes = co_await m_mux.submit(proto::opcode::get_children, body);
        std::span<const std::uint8_t> cursor{resp_bytes};
        auto resp = proto::decode_get_children_resp(cursor);
        co_return std::move(resp.children);
    }

    exec::task<bool> exists(std::string_view path, bool watch) {
        if (watch) {
            m_registry.add(path, watch_kind::exists);
        }
        std::vector<std::uint8_t> body;
        proto::encode(body, proto::exists_req{
            .path = path,
            .watch = watch,
        });
        try {
            co_await m_mux.submit(proto::opcode::exists, body);
            co_return true;
        }
        catch (const std::system_error& e) {
            if (e.code() == errc::no_node) {
                // The watch is still armed on the server side and will fire
                // when the path is created.
                co_return false;
            }
            throw;
        }
    }

    exec::task<void> set(std::string_view path, std::span<const std::uint8_t> data, version_t version) {
        std::vector<std::uint8_t> body;
        proto::encode(body, proto::set_data_req{
            .path = path,
            .data = data,
            .version = version,
        });
        co_await m_mux.submit(proto::opcode::set_data, body);
    }

    exec::task<std::vector<acl>> get_acl(std::string_view path) {
        std::vector<std::uint8_t> body;
        proto::encode(body, proto::get_acl_req{.path = path});
        auto resp_bytes = co_await m_mux.submit(proto::opcode::get_acl, body);
        std::span<const std::uint8_t> cursor{resp_bytes};
        auto resp = proto::decode_get_acl_resp(cursor);
        co_return std::move(resp.acls);
    }

    exec::task<void> set_acl(std::string_view path, std::span<const acl> acls, version_t version) {
        std::vector<std::uint8_t> body;
        proto::encode(body, proto::set_acl_req{
            .path = path,
            .acls = acls,
            .version = version,
        });
        co_await m_mux.submit(proto::opcode::set_acl, body);
    }

    exec::task<void> add_digest_auth(std::string_view user, std::string_view password) {
        std::string cred;
        cred.reserve(user.size() + 1 + password.size());
        cred.append(user);
        cred.push_back(':');
        cred.append(password);

        std::vector<std::uint8_t> body;
        proto::encode(body, proto::auth_req{
            .type = 0,
            .scheme = proto::scheme_digest,
            .auth = std::span<const std::uint8_t>{
                reinterpret_cast<const std::uint8_t*>(cred.data()),
                cred.size(),
            },
        });
        co_await m_mux.submit_auth(body);
    }

    exec::task<void> run() {
        return m_mux.run(m_servers, m_session);
    }

    void close() noexcept {
        m_mux.close();
    }

    exec::task<event> next_event() {
        return m_event_queue.pop();
    }

private:
    exec::task<session_info> connect_impl(session_info seed) {
        // Drop any terminal state from a previous lifecycle so the same
        // client instance can be driven through another connect / run /
        // close cycle. On the first connect this is a no-op.
        m_mux.reset();
        m_event_queue.reopen();
        m_registry.clear_all();

        co_await m_conn.connect_any(m_servers);
        auto proposed = seed.session_id == 0
            ? m_cfg.session_timeout
            : seed.session_timeout;
        auto session = co_await m_conn.handshake(seed, proposed);
        m_session = session;
        co_return session;
    }

    client_config m_cfg;
    std::vector<server_endpoint> m_servers;
    conn m_conn;
    registry m_registry;
    event_queue m_event_queue;
    muxer m_mux;
    session_info m_session{};
};

client::client(asio::io_context& ctx, const client_config& cfg)
    : m_impl{std::make_unique<impl>(ctx, cfg)} {}

client::~client() = default;

client::client(client&&) noexcept = default;
client& client::operator=(client&&) noexcept = default;

exec::task<session_info> client::connect() {
    return m_impl->connect();
}

exec::task<session_info> client::connect(const session_info& info) {
    return m_impl->connect(info);
}

exec::task<std::string> client::create(std::string_view path, create_mode mode,
                                       std::span<const std::uint8_t> data, std::span<const acl> acls) {
    return m_impl->create(path, mode, data, acls);
}

exec::task<void> client::remove(std::string_view path, version_t version) {
    return m_impl->remove(path, version);
}

exec::task<node_info> client::get(std::string_view path, bool watch) {
    return m_impl->get(path, watch);
}

exec::task<std::set<std::string>> client::children(std::string_view path, bool watch) {
    return m_impl->children(path, watch);
}

exec::task<bool> client::exists(std::string_view path, bool watch) {
    return m_impl->exists(path, watch);
}

exec::task<void> client::set(std::string_view path, std::span<const std::uint8_t> data, version_t version) {
    return m_impl->set(path, data, version);
}

exec::task<std::vector<acl>> client::get_acl(std::string_view path) {
    return m_impl->get_acl(path);
}

exec::task<void> client::set_acl(std::string_view path, std::span<const acl> acls, version_t version) {
    return m_impl->set_acl(path, acls, version);
}

exec::task<void> client::add_digest_auth(std::string_view user, std::string_view password) {
    return m_impl->add_digest_auth(user, password);
}

exec::task<void> client::run() {
    return m_impl->run();
}

void client::close() noexcept {
    m_impl->close();
}

exec::task<event> client::next_event() {
    return m_impl->next_event();
}

} // namespace zkpp
