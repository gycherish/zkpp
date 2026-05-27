#pragma once

#include <cstdint>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"

namespace zkpp::proto {

// Reserved xids the server uses to identify out-of-band messages.
inline constexpr xid_t xid_notification = -1;
inline constexpr xid_t xid_ping = -2;
inline constexpr xid_t xid_auth = -4;
inline constexpr xid_t xid_set_watches = -8;

// ZK built-in auth scheme names that the client refers to by string at the
// wire boundary. Keep these here so callers don't sprinkle string literals
// across the codebase.
inline constexpr std::string_view scheme_digest = "digest";

// Wire opcodes (subset of ZK's OpCode table that this client uses).
enum class opcode : std::int32_t {
    notification = 0,
    create = 1,
    remove = 2,
    exists = 3,
    get_data = 4,
    set_data = 5,
    get_acl = 6,
    set_acl = 7,
    get_children = 8,
    ping = 11,
    auth = 100,
    set_watches = 101,
    close_session = -11,
    error = -1,
};

// Translation between ZK wire error codes and zkpp::errc. Unknown wire codes
// collapse to runtime_inconsistency so callers can still react uniformly.
errc map_zk_err(std::int32_t code) noexcept;
std::int32_t to_zk_err(errc e) noexcept;

struct request_header {
    xid_t xid;
    opcode op;
};

struct reply_header {
    xid_t xid;
    std::int64_t zxid;
    std::int32_t err;
};

struct connect_req {
    std::int32_t protocol_version;
    std::int64_t last_zxid_seen;
    std::int32_t timeout_ms;
    session_id_t session_id;
    password_t password;
    bool read_only;
};

struct connect_resp {
    std::int32_t protocol_version;
    std::int32_t timeout_ms;
    session_id_t session_id;
    password_t password;
    bool read_only;
};

struct get_data_req {
    std::string_view path;
    bool watch;
};

struct get_data_resp {
    std::vector<std::uint8_t> data;
    stat_info stat;
};

struct set_data_req {
    std::string_view path;
    std::span<const std::uint8_t> data;
    version_t version;
};

struct set_data_resp {
    stat_info stat;
};

struct exists_req {
    std::string_view path;
    bool watch;
};

struct exists_resp {
    stat_info stat;
};

struct create_req {
    std::string_view path;
    std::span<const std::uint8_t> data;
    std::span<const acl> acls;       // empty falls back to OPEN_ACL_UNSAFE
    create_mode mode;
};

struct create_resp {
    std::string path;
};

struct remove_req {
    std::string_view path;
    version_t version;
};

struct get_acl_req {
    std::string_view path;
};

struct get_acl_resp {
    std::vector<acl> acls;
    stat_info stat;
};

struct set_acl_req {
    std::string_view path;
    std::span<const acl> acls;
    version_t version;
};

struct set_acl_resp {
    stat_info stat;
};

struct get_children_req {
    std::string_view path;
    bool watch;
};

struct get_children_resp {
    std::set<std::string> children;
};

struct set_watches_req {
    std::int64_t relative_zxid;
    std::span<const std::string> data_watches;
    std::span<const std::string> exist_watches;
    std::span<const std::string> child_watches;
};

struct auth_req {
    std::int32_t type;
    std::string_view scheme;
    std::span<const std::uint8_t> auth;
};

void encode(std::vector<std::uint8_t>& buf, const get_acl_req& m);
void encode(std::vector<std::uint8_t>& buf, const set_acl_req& m);
void encode(std::vector<std::uint8_t>& buf, const request_header& m);
void encode(std::vector<std::uint8_t>& buf, const connect_req& m);
void encode(std::vector<std::uint8_t>& buf, const get_data_req& m);
void encode(std::vector<std::uint8_t>& buf, const set_data_req& m);
void encode(std::vector<std::uint8_t>& buf, const exists_req& m);
void encode(std::vector<std::uint8_t>& buf, const create_req& m);
void encode(std::vector<std::uint8_t>& buf, const remove_req& m);
void encode(std::vector<std::uint8_t>& buf, const get_children_req& m);
void encode(std::vector<std::uint8_t>& buf, const set_watches_req& m);
void encode(std::vector<std::uint8_t>& buf, const auth_req& m);

stat_info decode_stat(std::span<const std::uint8_t>& cursor);
reply_header decode_reply_header(std::span<const std::uint8_t>& cursor);
connect_resp decode_connect_resp(std::span<const std::uint8_t>& cursor);
get_data_resp decode_get_data_resp(std::span<const std::uint8_t>& cursor);
set_data_resp decode_set_data_resp(std::span<const std::uint8_t>& cursor);
exists_resp decode_exists_resp(std::span<const std::uint8_t>& cursor);
create_resp decode_create_resp(std::span<const std::uint8_t>& cursor);
get_acl_resp decode_get_acl_resp(std::span<const std::uint8_t>& cursor);
set_acl_resp decode_set_acl_resp(std::span<const std::uint8_t>& cursor);
get_children_resp decode_get_children_resp(std::span<const std::uint8_t>& cursor);
event decode_watcher_event(std::span<const std::uint8_t>& cursor);

} // namespace zkpp::proto
