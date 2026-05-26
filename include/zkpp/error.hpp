#pragma once

#include <system_error>
#include <type_traits>

namespace zkpp {

/**
 * @brief Error codes raised by zkpp APIs.
 *
 * Thrown as std::system_error carrying a std::error_code built from
 * zkpp_category(). Callers match specific errors via e.code() == errc::xxx.
 */
enum class errc {
    ok = 0,

    // session / connection
    session_expired,
    connection_loss,
    auth_failed,
    operation_timeout,
    closed,

    // protocol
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

/// Returns the singleton std::error_category for zkpp::errc.
const std::error_category& zkpp_category() noexcept;

/// Creates a std::error_code from a zkpp::errc value.
std::error_code make_error_code(errc e) noexcept;

} // namespace zkpp

namespace std {

template <>
struct is_error_code_enum<::zkpp::errc> : true_type {};

} // namespace std
