#include "zkpp/error.hpp"

#include <string>
#include <system_error>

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
};

} // namespace

const std::error_category& zkpp_category() noexcept {
    static zkpp_error_category category;
    return category;
}

std::error_code make_error_code(errc e) noexcept {
    return {static_cast<int>(e), zkpp_category()};
}

} // namespace zkpp
