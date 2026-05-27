#pragma once 

#include <cstdint>
#include <array>
#include <chrono>
#include <string>
#include <vector>

namespace zkpp {

inline constexpr int password_size = 16;

using xid_t = std::int64_t;
using session_id_t = std::int64_t;
using password_t = std::array<char, password_size>;
using version_t = std::int32_t;
inline constexpr version_t any_version = -1;

enum class create_mode {
    persistent,
    ephemeral,
    persistent_sequential,
    ephemeral_sequential,
};

enum class event_type {
    none,
    node_created,
    node_deleted,
    node_data_changed,
    node_children_changed
};

enum class session_state {
    closed,
    connecting,
    connected,
    expired
};

/// Per-znode metadata returned by ZK. zxid fields are the server's monotonic
/// transaction ids; version counters increment on each respective change.
struct stat_info {
    xid_t czxid{};                       ///< Creation zxid.
    xid_t mzxid{};                       ///< Last data-modification zxid.
    std::chrono::milliseconds ctime{};   ///< Creation time (since epoch).
    std::chrono::milliseconds mtime{};   ///< Last data-modification time.
    version_t version{any_version};      ///< Data version.
    version_t cversion{any_version};     ///< Children version.
    version_t aversion{any_version};     ///< ACL version.
    xid_t ephemeral_owner{};             ///< Owning session id; 0 if not ephemeral.
    std::int32_t data_length{};
    std::int32_t num_children{};
    xid_t pzxid{};                       ///< zxid of the last children change.
};

/// Persistent session handle returned by client::connect. Pass back to
/// client::connect(info) to resume the same session within its timeout
/// (e.g. across process restarts). session_timeout is the server-clamped
/// value negotiated at handshake.
struct session_info {
    session_id_t session_id{0};
    password_t password{};
    std::chrono::milliseconds session_timeout{30'000};
};

struct client_config {
    /// ZK-style connect string: "host:port" entries separated by commas,
    /// e.g. "zk1.local:2181,zk2.local:2181".
    std::string servers{};
    /// Proposed session timeout; the server clamps to its tickTime * [2, 20].
    std::chrono::milliseconds session_timeout{30'000};
    /// Per-attempt bound for a single connect or handshake exchange.
    std::chrono::milliseconds conn_timeout{5'000};
    /// Tell the server this client tolerates read-only operation when
    /// quorum is lost.
    bool read_only{false};
};

struct node_info {
    stat_info stat{};
    std::vector<std::uint8_t> data{};
};

/// Unified entry from client::next_event(). A session-state transition has
/// type == none and path == ""; a watch trigger carries the node-level type
/// and path while state reflects the session's state at delivery.
struct event {
    session_state state{session_state::closed};
    event_type type{event_type::none};
    std::string path{};
};

/// ZK ACL permission bits, combined via bitwise operators on the type.
/// `remove` is named after our public client::remove() (the ZK protocol
/// calls it DELETE, but `delete` is a C++ keyword and so can't be an
/// enumerator).
enum class acl_perm {
    none = 0,
    read = 0x01,
    write = 0x02,
    create = 0x04,
    remove = 0x08,
    admin = 0x10,
    all = 0x1f,
};

constexpr acl_perm operator|(acl_perm a, acl_perm b) noexcept {
    using u = std::underlying_type_t<acl_perm>;
    return static_cast<acl_perm>(static_cast<u>(a) | static_cast<u>(b));
}

constexpr acl_perm operator&(acl_perm a, acl_perm b) noexcept {
    using u = std::underlying_type_t<acl_perm>;
    return static_cast<acl_perm>(static_cast<u>(a) & static_cast<u>(b));
}

constexpr acl_perm operator~(acl_perm a) noexcept {
    using u = std::underlying_type_t<acl_perm>;
    return static_cast<acl_perm>(~static_cast<u>(a));
}

constexpr acl_perm& operator|=(acl_perm& a, acl_perm b) noexcept {
    a = a | b;
    return a;
}

constexpr acl_perm& operator&=(acl_perm& a, acl_perm b) noexcept {
    a = a & b;
    return a;
}

/// One entry in a znode's ACL list. perms is an OR of acl_perm flags;
/// scheme/id follow ZK's auth scheme conventions (e.g. {"world", "anyone"},
/// {"digest", "user:base64(sha1(user:password))"}, {"ip", "1.2.3.4/16"}).
struct acl {
    acl_perm perms{};
    std::string scheme{};
    std::string id{};
};

} // namespace zkpp
