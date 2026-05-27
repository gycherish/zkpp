#include "proto.hpp"

#include <chrono>
#include <cstdint>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "jute.hpp"

namespace zkpp::proto {
namespace {

// OPEN_ACL_UNSAFE: a single ACL entry granting all permissions to everyone.
inline constexpr std::int32_t open_acl_perms = 31;
inline constexpr std::string_view open_acl_scheme = "world";
inline constexpr std::string_view open_acl_id = "anyone";

void encode_open_acl_unsafe(std::vector<std::uint8_t>& buf) {
    jute::encode_int32(buf, 1);
    jute::encode_int32(buf, open_acl_perms);
    jute::encode_string(buf, open_acl_scheme);
    jute::encode_string(buf, open_acl_id);
}

void encode_string_vector(std::vector<std::uint8_t>& buf, std::span<const std::string> v) {
    jute::encode_int32(buf, static_cast<std::int32_t>(v.size()));
    for (const auto& s : v) {
        jute::encode_string(buf, s);
    }
}

event_type to_event_type(std::int32_t wire) noexcept {
    switch (wire) {
    case 1: return event_type::node_created;
    case 2: return event_type::node_deleted;
    case 3: return event_type::node_data_changed;
    case 4: return event_type::node_children_changed;
    default: return event_type::none;
    }
}

session_state to_session_state(std::int32_t wire) noexcept {
    switch (wire) {
    case 0: return session_state::closed;
    case 1: return session_state::connecting;
    case 3: return session_state::connected;
    case -112: return session_state::expired;
    default: return session_state::closed;
    }
}

// Wire values for CreateMode flags as defined by ZK's protocol; not derived
// from the enum's underlying numeric value so the public enum stays decoupled
// from the wire format.
std::int32_t to_wire(create_mode m) noexcept {
    switch (m) {
    case create_mode::persistent: return 0;
    case create_mode::ephemeral: return 1;
    case create_mode::persistent_sequential: return 2;
    case create_mode::ephemeral_sequential: return 3;
    }
    return 0;
}

} // namespace

errc map_zk_err(std::int32_t code) noexcept {
    switch (code) {
    case 0: return errc::ok;
    case -4: return errc::connection_loss;
    case -5: return errc::marshalling_error;
    case -6: return errc::unimplemented;
    case -7: return errc::operation_timeout;
    case -8: return errc::bad_arguments;
    case -101: return errc::no_node;
    case -103: return errc::bad_version;
    case -108: return errc::no_children_for_ephemerals;
    case -110: return errc::node_exists;
    case -111: return errc::not_empty;
    case -112: return errc::session_expired;
    case -114: return errc::invalid_acl;
    case -115: return errc::auth_failed;
    default: return errc::runtime_inconsistency;
    }
}

std::int32_t to_zk_err(errc e) noexcept {
    switch (e) {
    case errc::ok: return 0;
    case errc::connection_loss: return -4;
    case errc::marshalling_error: return -5;
    case errc::unimplemented: return -6;
    case errc::operation_timeout: return -7;
    case errc::bad_arguments: return -8;
    case errc::no_node: return -101;
    case errc::bad_version: return -103;
    case errc::no_children_for_ephemerals: return -108;
    case errc::node_exists: return -110;
    case errc::not_empty: return -111;
    case errc::session_expired: return -112;
    case errc::invalid_acl: return -114;
    case errc::auth_failed: return -115;
    case errc::closed:
    case errc::invalid_path:
    case errc::runtime_inconsistency:
    default: return -2;
    }
}

void encode(std::vector<std::uint8_t>& buf, const request_header& m) {
    jute::encode_int32(buf, static_cast<std::int32_t>(m.xid));
    jute::encode_int32(buf, static_cast<std::int32_t>(m.op));
}

void encode(std::vector<std::uint8_t>& buf, const connect_req& m) {
    jute::encode_int32(buf, m.protocol_version);
    jute::encode_int64(buf, m.last_zxid_seen);
    jute::encode_int32(buf, m.timeout_ms);
    jute::encode_int64(buf, m.session_id);
    jute::encode_buffer(buf, std::span<const std::uint8_t>{
        reinterpret_cast<const std::uint8_t*>(m.password.data()),
        m.password.size(),
    });
    jute::encode_bool(buf, m.read_only);
}

void encode(std::vector<std::uint8_t>& buf, const get_data_req& m) {
    jute::encode_string(buf, m.path);
    jute::encode_bool(buf, m.watch);
}

void encode(std::vector<std::uint8_t>& buf, const set_data_req& m) {
    jute::encode_string(buf, m.path);
    jute::encode_buffer(buf, m.data);
    jute::encode_int32(buf, m.version);
}

void encode(std::vector<std::uint8_t>& buf, const exists_req& m) {
    jute::encode_string(buf, m.path);
    jute::encode_bool(buf, m.watch);
}

void encode(std::vector<std::uint8_t>& buf, const create_req& m) {
    jute::encode_string(buf, m.path);
    jute::encode_buffer(buf, m.data);
    if (m.acls.empty()) {
        encode_open_acl_unsafe(buf);
    }
    else {
        jute::encode_int32(buf, static_cast<std::int32_t>(m.acls.size()));
        for (const auto& a : m.acls) {
            jute::encode_int32(buf, static_cast<std::int32_t>(a.perms));
            jute::encode_string(buf, a.scheme);
            jute::encode_string(buf, a.id);
        }
    }
    jute::encode_int32(buf, to_wire(m.mode));
}

void encode(std::vector<std::uint8_t>& buf, const remove_req& m) {
    jute::encode_string(buf, m.path);
    jute::encode_int32(buf, m.version);
}

void encode(std::vector<std::uint8_t>& buf, const get_acl_req& m) {
    jute::encode_string(buf, m.path);
}

void encode(std::vector<std::uint8_t>& buf, const set_acl_req& m) {
    jute::encode_string(buf, m.path);
    jute::encode_int32(buf, static_cast<std::int32_t>(m.acls.size()));
    for (const auto& a : m.acls) {
        jute::encode_int32(buf, static_cast<std::int32_t>(a.perms));
        jute::encode_string(buf, a.scheme);
        jute::encode_string(buf, a.id);
    }
    jute::encode_int32(buf, m.version);
}

void encode(std::vector<std::uint8_t>& buf, const get_children_req& m) {
    jute::encode_string(buf, m.path);
    jute::encode_bool(buf, m.watch);
}

void encode(std::vector<std::uint8_t>& buf, const set_watches_req& m) {
    jute::encode_int64(buf, m.relative_zxid);
    encode_string_vector(buf, m.data_watches);
    encode_string_vector(buf, m.exist_watches);
    encode_string_vector(buf, m.child_watches);
}

void encode(std::vector<std::uint8_t>& buf, const auth_req& m) {
    jute::encode_int32(buf, m.type);
    jute::encode_string(buf, m.scheme);
    jute::encode_buffer(buf, m.auth);
}

stat_info decode_stat(std::span<const std::uint8_t>& cursor) {
    stat_info s;
    s.czxid = jute::decode_int64(cursor);
    s.mzxid = jute::decode_int64(cursor);
    s.ctime = std::chrono::milliseconds{jute::decode_int64(cursor)};
    s.mtime = std::chrono::milliseconds{jute::decode_int64(cursor)};
    s.version = jute::decode_int32(cursor);
    s.cversion = jute::decode_int32(cursor);
    s.aversion = jute::decode_int32(cursor);
    s.ephemeral_owner = jute::decode_int64(cursor);
    s.data_length = jute::decode_int32(cursor);
    s.num_children = jute::decode_int32(cursor);
    s.pzxid = jute::decode_int64(cursor);
    return s;
}

reply_header decode_reply_header(std::span<const std::uint8_t>& cursor) {
    reply_header h;
    h.xid = jute::decode_int32(cursor);
    h.zxid = jute::decode_int64(cursor);
    h.err = jute::decode_int32(cursor);
    return h;
}

connect_resp decode_connect_resp(std::span<const std::uint8_t>& cursor) {
    connect_resp r;
    r.protocol_version = jute::decode_int32(cursor);
    r.timeout_ms = jute::decode_int32(cursor);
    r.session_id = jute::decode_int64(cursor);
    auto pwd = jute::decode_buffer(cursor);
    if (pwd.size() != r.password.size()) {
        throw std::system_error{make_error_code(errc::marshalling_error)};
    }
    for (std::size_t i = 0; i < r.password.size(); ++i) {
        r.password[i] = static_cast<char>(pwd[i]);
    }
    // read_only is optional on the wire (older servers omit it).
    r.read_only = !cursor.empty() && jute::decode_bool(cursor);
    return r;
}

get_data_resp decode_get_data_resp(std::span<const std::uint8_t>& cursor) {
    get_data_resp r;
    auto data = jute::decode_buffer(cursor);
    r.data.assign(data.begin(), data.end());
    r.stat = decode_stat(cursor);
    return r;
}

set_data_resp decode_set_data_resp(std::span<const std::uint8_t>& cursor) {
    return set_data_resp{decode_stat(cursor)};
}

exists_resp decode_exists_resp(std::span<const std::uint8_t>& cursor) {
    return exists_resp{decode_stat(cursor)};
}

create_resp decode_create_resp(std::span<const std::uint8_t>& cursor) {
    return create_resp{std::string{jute::decode_string(cursor)}};
}

get_acl_resp decode_get_acl_resp(std::span<const std::uint8_t>& cursor) {
    auto count = jute::decode_int32(cursor);
    get_acl_resp r;
    if (count > 0) {
        r.acls.reserve(static_cast<std::size_t>(count));
        for (std::int32_t i = 0; i < count; ++i) {
            acl a;
            a.perms = static_cast<acl_perm>(jute::decode_int32(cursor));
            a.scheme = std::string{jute::decode_string(cursor)};
            a.id = std::string{jute::decode_string(cursor)};
            r.acls.push_back(std::move(a));
        }
    }
    r.stat = decode_stat(cursor);
    return r;
}

set_acl_resp decode_set_acl_resp(std::span<const std::uint8_t>& cursor) {
    return set_acl_resp{decode_stat(cursor)};
}

get_children_resp decode_get_children_resp(std::span<const std::uint8_t>& cursor) {
    auto count = jute::decode_int32(cursor);
    get_children_resp r;
    if (count <= 0) {
        return r;
    }
    for (std::int32_t i = 0; i < count; ++i) {
        r.children.insert(std::string{jute::decode_string(cursor)});
    }
    return r;
}

event decode_watcher_event(std::span<const std::uint8_t>& cursor) {
    auto type = jute::decode_int32(cursor);
    auto state = jute::decode_int32(cursor);
    auto path = jute::decode_string(cursor);
    return event{
        .state = to_session_state(state),
        .type = to_event_type(type),
        .path = std::string{path},
    };
}

} // namespace zkpp::proto
