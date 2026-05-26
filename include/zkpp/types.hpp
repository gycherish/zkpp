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

struct stat_info {
    xid_t czxid{};
    xid_t mzxid{};
    std::chrono::milliseconds ctime{};
    std::chrono::milliseconds mtime{};
    version_t version{any_version};
    version_t cversion{any_version};
    version_t aversion{any_version};
    xid_t ephemeral_owner{};
    std::int32_t data_length{};
    std::int32_t num_children{};
    xid_t pzxid{};
};

struct session_info {
    session_id_t session_id{0};
    password_t password{};
    std::chrono::milliseconds session_timeout{30'000};
};

struct client_config {
    std::vector<std::string> servers;
    std::chrono::milliseconds session_timeout{30'000};
    std::chrono::milliseconds conn_timeout{5'000};
    bool read_only{false};
};

struct node_info {
    stat_info stat{};
    std::vector<std::uint8_t> data{};
};

struct event {
    session_state state{session_state::closed};
    event_type type{event_type::none};
    std::string path{};
};

} // namespace zkpp
