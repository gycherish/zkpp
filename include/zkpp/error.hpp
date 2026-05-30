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

/// Abstract error conditions for classifying concrete error codes that share
/// a cause. `e.code() == error_condition::connection_loss` matches both zkpp's own
/// connection_loss and the underlying transport failure (asio's connection
/// refused / reset / eof, ...), while e.code() keeps the original code so the
/// specific reason is still available via e.code().message().
///
/// Each enumerator reuses the matching errc's numeric value so the condition
/// shares zkpp_category() (which also serves as the condition category) and a
/// zkpp connection_loss *code* compares equal to this condition directly.
enum class error_condition {
    connection_loss = static_cast<int>(errc::connection_loss),
};

const std::error_category& zkpp_category() noexcept;

std::error_code make_error_code(errc e) noexcept;
std::error_condition make_error_condition(error_condition c) noexcept;

} // namespace zkpp

namespace std {

template <>
struct is_error_code_enum<::zkpp::errc> : true_type {};

template <>
struct is_error_condition_enum<::zkpp::error_condition> : true_type {};

} // namespace std
