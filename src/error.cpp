#include "zkpp/error.hpp"

#include <string>
#include <system_error>
#include <asio/error.hpp>

namespace zkpp {
namespace {

class zkpp_error_category : public std::error_category {
public:
    const char* name() const noexcept override {
        return "zkpp";
    }

    std::string message(int ev) const override {
        switch (static_cast<errc>(ev)) {
        case errc::ok: {
            return "ok";
        }
        case errc::session_expired: {
            return "session expired";
        }
        case errc::connection_loss: {
            return "connection loss";
        }
        case errc::auth_failed: {
            return "authentication failed";
        }
        case errc::operation_timeout: {
            return "operation timeout";
        }
        case errc::closed: {
            return "client closed";
        }
        case errc::bad_arguments: {
            return "bad arguments";
        }
        case errc::no_node: {
            return "node does not exist";
        }
        case errc::node_exists: {
            return "node already exists";
        }
        case errc::not_empty: {
            return "node has children";
        }
        case errc::bad_version: {
            return "version mismatch";
        }
        case errc::invalid_acl: {
            return "invalid acl";
        }
        case errc::invalid_path: {
            return "invalid path";
        }
        case errc::no_children_for_ephemerals: {
            return "ephemeral nodes cannot have children";
        }
        case errc::marshalling_error: {
            return "marshalling error";
        }
        case errc::unimplemented: {
            return "unimplemented";
        }
        case errc::runtime_inconsistency: {
            return "runtime inconsistency";
        }
        }
        return "unknown zkpp error";
    }

    // Classifies error codes into zkpp conditions; this category doubles as the
    // condition category (like std::generic_category). connection_loss is the
    // only condition today: it matches zkpp's own loss plus the transport
    // failures asio reports on its own categories (asio.system / asio.misc,
    // which do NOT normalize to std::errc in this build) or the std category.
    // This is what lets a caller match by cause via
    // `code == error_condition::connection_loss` regardless of where the code came
    // from -- including the original asio error that connect() preserves.
    bool equivalent(const std::error_code& code, int cond) const noexcept override {
        if (cond != static_cast<int>(errc::connection_loss)) {
            return error_category::equivalent(code, cond);
        }
        if (code == errc::connection_loss || code == asio::error::eof) {
            return true;
        }
        return code == asio::error::connection_refused
            || code == asio::error::connection_reset
            || code == asio::error::connection_aborted
            || code == asio::error::broken_pipe
            || code == asio::error::not_connected
            || code == asio::error::timed_out
            || code == asio::error::host_unreachable
            || code == asio::error::network_unreachable
            || code == asio::error::network_down
            || code == std::errc::connection_refused
            || code == std::errc::connection_reset
            || code == std::errc::connection_aborted
            || code == std::errc::broken_pipe
            || code == std::errc::not_connected
            || code == std::errc::timed_out
            || code == std::errc::host_unreachable
            || code == std::errc::network_unreachable
            || code == std::errc::network_down;
    }
};

} // namespace

const std::error_category& zkpp_category() noexcept {
    static zkpp_error_category category;
    return category;
}

std::error_code make_error_code(errc e) noexcept {
    return {static_cast<int>(e), zkpp_category()};
}

std::error_condition make_error_condition(error_condition c) noexcept {
    return {static_cast<int>(c), zkpp_category()};
}

} // namespace zkpp
