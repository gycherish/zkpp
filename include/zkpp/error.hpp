#pragma once

#include <system_error>
#include <type_traits>

namespace zkpp {

/// Error codes raised by zkpp APIs through std::system_error built from
/// zkpp_category(). Match via e.code() == errc::xxx.
enum class errc {
    ok = 0,

    // session/connection
    session_expired,
    connection_loss,
    auth_failed,
    operation_timeout,
    closed,

    // protocol
    bad_arguments,
    no_node,
    node_exists,
    not_empty,
    bad_version,
    invalid_acl,
    invalid_path,
    no_children_for_ephemerals,

    // decoding / runtime
    marshalling_error,
    unimplemented,
    runtime_inconsistency,
};

const std::error_category& zkpp_category() noexcept;

std::error_code make_error_code(errc e) noexcept;

} // namespace zkpp

namespace std {

template <>
struct is_error_code_enum<::zkpp::errc> : true_type {};

} // namespace std
