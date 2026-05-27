#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"
#include "jute.hpp"
#include "proto.hpp"

TEST_CASE("jute int32 round-trip covers zero, sign, and range bounds", "[jute]") {
    const std::array<std::int32_t, 6> values{
        0, 1, -1, 42,
        std::numeric_limits<std::int32_t>::max(),
        std::numeric_limits<std::int32_t>::min(),
    };
    for (auto v : values) {
        std::vector<std::uint8_t> buf;
        zkpp::jute::encode_int32(buf, v);
        REQUIRE(buf.size() == 4);

        std::span<const std::uint8_t> cursor{buf};
        REQUIRE(zkpp::jute::decode_int32(cursor) == v);
        REQUIRE(cursor.empty());
    }
}

TEST_CASE("jute int32 is big-endian on the wire", "[jute]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 0x12345678);
    REQUIRE(buf == std::vector<std::uint8_t>{0x12, 0x34, 0x56, 0x78});
}

TEST_CASE("jute int64 round-trip covers zero, sign, and range bounds", "[jute]") {
    const std::array<std::int64_t, 6> values{
        0, 1, -1, 0x0102030405060708LL,
        std::numeric_limits<std::int64_t>::max(),
        std::numeric_limits<std::int64_t>::min(),
    };
    for (auto v : values) {
        std::vector<std::uint8_t> buf;
        zkpp::jute::encode_int64(buf, v);
        REQUIRE(buf.size() == 8);

        std::span<const std::uint8_t> cursor{buf};
        REQUIRE(zkpp::jute::decode_int64(cursor) == v);
        REQUIRE(cursor.empty());
    }
}

TEST_CASE("jute int64 is big-endian on the wire", "[jute]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int64(buf, 0x0102030405060708LL);
    REQUIRE(buf == std::vector<std::uint8_t>{
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
    });
}

TEST_CASE("jute bool round-trip both values", "[jute]") {
    for (bool v : {true, false}) {
        std::vector<std::uint8_t> buf;
        zkpp::jute::encode_bool(buf, v);
        REQUIRE(buf.size() == 1);

        std::span<const std::uint8_t> cursor{buf};
        REQUIRE(zkpp::jute::decode_bool(cursor) == v);
        REQUIRE(cursor.empty());
    }
}

TEST_CASE("jute string round-trip handles empty, ascii, and utf-8", "[jute]") {
    const std::array<std::string, 4> values{
        std::string{},
        std::string{"hello"},
        std::string{"\xE4\xB8\xAD\xE6\x96\x87"},
        std::string{"a\0b", 3},
    };
    for (const auto& s : values) {
        std::vector<std::uint8_t> buf;
        zkpp::jute::encode_string(buf, s);
        REQUIRE(buf.size() == 4 + s.size());

        std::span<const std::uint8_t> cursor{buf};
        auto decoded = zkpp::jute::decode_string(cursor);
        REQUIRE(decoded == std::string_view{s});
        REQUIRE(cursor.empty());
    }
}

TEST_CASE("jute buffer round-trip handles empty and embedded zeros", "[jute]") {
    std::vector<std::uint8_t> empty_buf;
    std::vector<std::uint8_t> with_zeros{0x00, 0xFF, 0x00, 0x42, 0x00};
    for (const auto& data : {empty_buf, with_zeros}) {
        std::vector<std::uint8_t> out;
        zkpp::jute::encode_buffer(out, data);
        REQUIRE(out.size() == 4 + data.size());

        std::span<const std::uint8_t> cursor{out};
        auto decoded = zkpp::jute::decode_buffer(cursor);
        REQUIRE(decoded.size() == data.size());
        REQUIRE(std::vector<std::uint8_t>(decoded.begin(), decoded.end()) == data);
        REQUIRE(cursor.empty());
    }
}

TEST_CASE("jute string with negative length decodes to empty", "[jute]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, -1);

    std::span<const std::uint8_t> cursor{buf};
    auto decoded = zkpp::jute::decode_string(cursor);
    REQUIRE(decoded.empty());
    REQUIRE(cursor.empty());
}

TEST_CASE("jute buffer with negative length decodes to empty", "[jute]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, -1);

    std::span<const std::uint8_t> cursor{buf};
    auto decoded = zkpp::jute::decode_buffer(cursor);
    REQUIRE(decoded.empty());
    REQUIRE(cursor.empty());
}

TEST_CASE("jute decode_int32 throws on truncated input", "[jute]") {
    std::vector<std::uint8_t> buf{0x01, 0x02};
    std::span<const std::uint8_t> cursor{buf};
    try {
        zkpp::jute::decode_int32(cursor);
        FAIL("expected std::system_error to be thrown");
    }
    catch (const std::system_error& e) {
        REQUIRE(e.code() == zkpp::errc::marshalling_error);
    }
}

TEST_CASE("jute decode_string throws when payload is shorter than length", "[jute]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 10);
    buf.push_back('a');

    std::span<const std::uint8_t> cursor{buf};
    try {
        zkpp::jute::decode_string(cursor);
        FAIL("expected std::system_error to be thrown");
    }
    catch (const std::system_error& e) {
        REQUIRE(e.code() == zkpp::errc::marshalling_error);
    }
}

TEST_CASE("jute sequential encode keeps payload contiguous in one buffer", "[jute]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 7);
    zkpp::jute::encode_string(buf, "hi");
    zkpp::jute::encode_int64(buf, -5);
    zkpp::jute::encode_bool(buf, true);

    std::span<const std::uint8_t> cursor{buf};
    REQUIRE(zkpp::jute::decode_int32(cursor) == 7);
    REQUIRE(zkpp::jute::decode_string(cursor) == "hi");
    REQUIRE(zkpp::jute::decode_int64(cursor) == -5);
    REQUIRE(zkpp::jute::decode_bool(cursor) == true);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto request_header encodes as xid + opcode", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, zkpp::proto::request_header{
        .xid = 42,
        .op = zkpp::proto::opcode::get_data,
    });
    REQUIRE(buf == std::vector<std::uint8_t>{
        0x00, 0x00, 0x00, 0x2A,
        0x00, 0x00, 0x00, 0x04,
    });
}

TEST_CASE("proto connect_req matches expected wire layout", "[proto]") {
    zkpp::proto::connect_req m{
        .protocol_version = 0,
        .last_zxid_seen = 0,
        .timeout_ms = 30000,
        .session_id = 0,
        .password = {},
        .read_only = false,
    };
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, m);

    std::vector<std::uint8_t> expected{
        // protocol_version
        0x00, 0x00, 0x00, 0x00,
        // last_zxid_seen
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        // timeout_ms = 30000
        0x00, 0x00, 0x75, 0x30,
        // session_id
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        // password buffer: len=16 + 16 zero bytes
        0x00, 0x00, 0x00, 0x10,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        // read_only
        0x00,
    };
    REQUIRE(buf == expected);
}

TEST_CASE("proto get_data_req matches expected wire layout", "[proto]") {
    zkpp::proto::get_data_req m{.path = "/foo", .watch = true};
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, m);
    REQUIRE(buf == std::vector<std::uint8_t>{
        0x00, 0x00, 0x00, 0x04,
        '/', 'f', 'o', 'o',
        0x01,
    });
}

TEST_CASE("proto set_data_req encodes path + data + version", "[proto]") {
    std::vector<std::uint8_t> data{0xAB, 0xCD};
    zkpp::proto::set_data_req m{.path = "/x", .data = data, .version = 7};
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, m);

    std::span<const std::uint8_t> cursor{buf};
    REQUIRE(zkpp::jute::decode_string(cursor) == "/x");
    auto decoded_data = zkpp::jute::decode_buffer(cursor);
    REQUIRE(std::vector<std::uint8_t>(decoded_data.begin(), decoded_data.end()) == data);
    REQUIRE(zkpp::jute::decode_int32(cursor) == 7);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto create_req falls back to open_acl_unsafe when acls is empty", "[proto]") {
    std::vector<std::uint8_t> data{0x01, 0x02};
    zkpp::proto::create_req m{
        .path = "/x",
        .data = data,
        .acls = {},
        .mode = zkpp::create_mode::ephemeral,
    };
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, m);

    std::span<const std::uint8_t> cursor{buf};
    REQUIRE(zkpp::jute::decode_string(cursor) == "/x");
    auto decoded_data = zkpp::jute::decode_buffer(cursor);
    REQUIRE(std::vector<std::uint8_t>(decoded_data.begin(), decoded_data.end()) == data);
    REQUIRE(zkpp::jute::decode_int32(cursor) == 1);
    REQUIRE(zkpp::jute::decode_int32(cursor) == 31);
    REQUIRE(zkpp::jute::decode_string(cursor) == "world");
    REQUIRE(zkpp::jute::decode_string(cursor) == "anyone");
    // ZK wire value for EPHEMERAL is 1 (regardless of how the public enum is laid out).
    REQUIRE(zkpp::jute::decode_int32(cursor) == 1);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto create_req encodes the caller's acl list verbatim", "[proto]") {
    std::array<zkpp::acl, 2> acls{
        zkpp::acl{.perms = zkpp::acl_perm::read | zkpp::acl_perm::write,
                  .scheme = "world", .id = "anyone"},
        zkpp::acl{.perms = zkpp::acl_perm::all,
                  .scheme = "digest", .id = "alice:abc="},
    };
    std::vector<std::uint8_t> data;
    zkpp::proto::create_req m{
        .path = "/x",
        .data = data,
        .acls = acls,
        .mode = zkpp::create_mode::persistent,
    };
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, m);

    std::span<const std::uint8_t> cursor{buf};
    REQUIRE(zkpp::jute::decode_string(cursor) == "/x");
    (void) zkpp::jute::decode_buffer(cursor);
    REQUIRE(zkpp::jute::decode_int32(cursor) == 2);
    REQUIRE(zkpp::jute::decode_int32(cursor) == static_cast<std::int32_t>(
        zkpp::acl_perm::read | zkpp::acl_perm::write));
    REQUIRE(zkpp::jute::decode_string(cursor) == "world");
    REQUIRE(zkpp::jute::decode_string(cursor) == "anyone");
    REQUIRE(zkpp::jute::decode_int32(cursor) == static_cast<std::int32_t>(zkpp::acl_perm::all));
    REQUIRE(zkpp::jute::decode_string(cursor) == "digest");
    REQUIRE(zkpp::jute::decode_string(cursor) == "alice:abc=");
    REQUIRE(zkpp::jute::decode_int32(cursor) == 0);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto set_acl_req encodes path + acl list + version", "[proto]") {
    std::array<zkpp::acl, 2> acls{
        zkpp::acl{.perms = zkpp::acl_perm::read | zkpp::acl_perm::write,
                  .scheme = "world", .id = "anyone"},
        zkpp::acl{.perms = zkpp::acl_perm::all,
                  .scheme = "digest", .id = "alice:abc="},
    };
    zkpp::proto::set_acl_req m{.path = "/x", .acls = acls, .version = 7};
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, m);

    std::span<const std::uint8_t> cursor{buf};
    REQUIRE(zkpp::jute::decode_string(cursor) == "/x");
    REQUIRE(zkpp::jute::decode_int32(cursor) == 2);
    REQUIRE(zkpp::jute::decode_int32(cursor) == static_cast<std::int32_t>(
        zkpp::acl_perm::read | zkpp::acl_perm::write));
    REQUIRE(zkpp::jute::decode_string(cursor) == "world");
    REQUIRE(zkpp::jute::decode_string(cursor) == "anyone");
    REQUIRE(zkpp::jute::decode_int32(cursor) == static_cast<std::int32_t>(zkpp::acl_perm::all));
    REQUIRE(zkpp::jute::decode_string(cursor) == "digest");
    REQUIRE(zkpp::jute::decode_string(cursor) == "alice:abc=");
    REQUIRE(zkpp::jute::decode_int32(cursor) == 7);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto get_acl_resp round-trip recovers entries and stat", "[proto]") {
    // Hand-build the wire form: 2 ACL entries followed by an all-zero stat.
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 2);
    zkpp::jute::encode_int32(buf, static_cast<std::int32_t>(zkpp::acl_perm::read));
    zkpp::jute::encode_string(buf, "world");
    zkpp::jute::encode_string(buf, "anyone");
    zkpp::jute::encode_int32(buf, static_cast<std::int32_t>(zkpp::acl_perm::all));
    zkpp::jute::encode_string(buf, "ip");
    zkpp::jute::encode_string(buf, "127.0.0.1");
    for (int i = 0; i < 4; ++i) zkpp::jute::encode_int64(buf, 0);
    for (int i = 0; i < 3; ++i) zkpp::jute::encode_int32(buf, 0);
    zkpp::jute::encode_int64(buf, 0);
    for (int i = 0; i < 2; ++i) zkpp::jute::encode_int32(buf, 0);
    zkpp::jute::encode_int64(buf, 0);

    std::span<const std::uint8_t> cursor{buf};
    auto r = zkpp::proto::decode_get_acl_resp(cursor);
    REQUIRE(r.acls.size() == 2);
    REQUIRE(r.acls[0].perms == zkpp::acl_perm::read);
    REQUIRE(r.acls[0].scheme == "world");
    REQUIRE(r.acls[0].id == "anyone");
    REQUIRE(r.acls[1].perms == zkpp::acl_perm::all);
    REQUIRE(r.acls[1].scheme == "ip");
    REQUIRE(r.acls[1].id == "127.0.0.1");
    REQUIRE(cursor.empty());
}

TEST_CASE("proto remove_req encodes path + version", "[proto]") {
    zkpp::proto::remove_req m{.path = "/p", .version = -1};
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, m);

    std::span<const std::uint8_t> cursor{buf};
    REQUIRE(zkpp::jute::decode_string(cursor) == "/p");
    REQUIRE(zkpp::jute::decode_int32(cursor) == -1);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto set_watches_req encodes relative_zxid + three watch lists", "[proto]") {
    std::vector<std::string> data_watches{"/a", "/b"};
    std::vector<std::string> exist_watches{"/c"};
    std::vector<std::string> child_watches{};
    zkpp::proto::set_watches_req m{
        .relative_zxid = 123,
        .data_watches = data_watches,
        .exist_watches = exist_watches,
        .child_watches = child_watches,
    };
    std::vector<std::uint8_t> buf;
    zkpp::proto::encode(buf, m);

    std::span<const std::uint8_t> cursor{buf};
    REQUIRE(zkpp::jute::decode_int64(cursor) == 123);
    REQUIRE(zkpp::jute::decode_int32(cursor) == 2);
    REQUIRE(zkpp::jute::decode_string(cursor) == "/a");
    REQUIRE(zkpp::jute::decode_string(cursor) == "/b");
    REQUIRE(zkpp::jute::decode_int32(cursor) == 1);
    REQUIRE(zkpp::jute::decode_string(cursor) == "/c");
    REQUIRE(zkpp::jute::decode_int32(cursor) == 0);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto reply_header round-trip", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 42);
    zkpp::jute::encode_int64(buf, 100);
    zkpp::jute::encode_int32(buf, 0);

    std::span<const std::uint8_t> cursor{buf};
    auto h = zkpp::proto::decode_reply_header(cursor);
    REQUIRE(h.xid == 42);
    REQUIRE(h.zxid == 100);
    REQUIRE(h.err == 0);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto stat round-trip preserves all fields", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int64(buf, 1);
    zkpp::jute::encode_int64(buf, 2);
    zkpp::jute::encode_int64(buf, 1000);
    zkpp::jute::encode_int64(buf, 2000);
    zkpp::jute::encode_int32(buf, 3);
    zkpp::jute::encode_int32(buf, 4);
    zkpp::jute::encode_int32(buf, 5);
    zkpp::jute::encode_int64(buf, 0xCAFE);
    zkpp::jute::encode_int32(buf, 10);
    zkpp::jute::encode_int32(buf, 7);
    zkpp::jute::encode_int64(buf, 9);

    std::span<const std::uint8_t> cursor{buf};
    auto s = zkpp::proto::decode_stat(cursor);
    REQUIRE(s.czxid == 1);
    REQUIRE(s.mzxid == 2);
    REQUIRE(s.ctime == std::chrono::milliseconds{1000});
    REQUIRE(s.mtime == std::chrono::milliseconds{2000});
    REQUIRE(s.version == 3);
    REQUIRE(s.cversion == 4);
    REQUIRE(s.aversion == 5);
    REQUIRE(s.ephemeral_owner == 0xCAFE);
    REQUIRE(s.data_length == 10);
    REQUIRE(s.num_children == 7);
    REQUIRE(s.pzxid == 9);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto connect_resp handles missing read_only trailing byte", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 0);
    zkpp::jute::encode_int32(buf, 30000);
    zkpp::jute::encode_int64(buf, 0x1234);
    std::array<std::uint8_t, 16> pwd{};
    pwd.fill(0xAB);
    zkpp::jute::encode_buffer(buf, pwd);

    std::span<const std::uint8_t> cursor{buf};
    auto r = zkpp::proto::decode_connect_resp(cursor);
    REQUIRE(r.protocol_version == 0);
    REQUIRE(r.timeout_ms == 30000);
    REQUIRE(r.session_id == 0x1234);
    for (auto c : r.password) {
        REQUIRE(static_cast<std::uint8_t>(c) == 0xAB);
    }
    REQUIRE(r.read_only == false);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto connect_resp reads trailing read_only byte when present", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 0);
    zkpp::jute::encode_int32(buf, 30000);
    zkpp::jute::encode_int64(buf, 1);
    std::array<std::uint8_t, 16> pwd{};
    zkpp::jute::encode_buffer(buf, pwd);
    zkpp::jute::encode_bool(buf, true);

    std::span<const std::uint8_t> cursor{buf};
    auto r = zkpp::proto::decode_connect_resp(cursor);
    REQUIRE(r.read_only == true);
    REQUIRE(cursor.empty());
}

TEST_CASE("proto get_data_resp round-trip", "[proto]") {
    std::vector<std::uint8_t> data{0xDE, 0xAD, 0xBE, 0xEF};
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_buffer(buf, data);
    for (int i = 0; i < 4; ++i) zkpp::jute::encode_int64(buf, 0);
    for (int i = 0; i < 3; ++i) zkpp::jute::encode_int32(buf, 0);
    zkpp::jute::encode_int64(buf, 0);
    zkpp::jute::encode_int32(buf, static_cast<std::int32_t>(data.size()));
    zkpp::jute::encode_int32(buf, 0);
    zkpp::jute::encode_int64(buf, 0);

    std::span<const std::uint8_t> cursor{buf};
    auto r = zkpp::proto::decode_get_data_resp(cursor);
    REQUIRE(r.data == data);
    REQUIRE(r.stat.data_length == static_cast<std::int32_t>(data.size()));
    REQUIRE(cursor.empty());
}

TEST_CASE("proto create_resp returns sequential path", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_string(buf, "/x0000000001");

    std::span<const std::uint8_t> cursor{buf};
    auto r = zkpp::proto::decode_create_resp(cursor);
    REQUIRE(r.path == "/x0000000001");
    REQUIRE(cursor.empty());
}

TEST_CASE("proto get_children_resp round-trip", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 3);
    zkpp::jute::encode_string(buf, "a");
    zkpp::jute::encode_string(buf, "b");
    zkpp::jute::encode_string(buf, "c");

    std::span<const std::uint8_t> cursor{buf};
    auto r = zkpp::proto::decode_get_children_resp(cursor);
    REQUIRE(r.children == std::set<std::string>{"a", "b", "c"});
    REQUIRE(cursor.empty());
}

TEST_CASE("proto decode_watcher_event maps wire codes to public event", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 3);
    zkpp::jute::encode_int32(buf, 3);
    zkpp::jute::encode_string(buf, "/foo");

    std::span<const std::uint8_t> cursor{buf};
    auto e = zkpp::proto::decode_watcher_event(cursor);
    REQUIRE(e.type == zkpp::event_type::node_data_changed);
    REQUIRE(e.state == zkpp::session_state::connected);
    REQUIRE(e.path == "/foo");
    REQUIRE(cursor.empty());
}

TEST_CASE("proto decode_watcher_event maps session_expired state", "[proto]") {
    std::vector<std::uint8_t> buf;
    zkpp::jute::encode_int32(buf, 0);
    zkpp::jute::encode_int32(buf, -112);
    zkpp::jute::encode_string(buf, "");

    std::span<const std::uint8_t> cursor{buf};
    auto e = zkpp::proto::decode_watcher_event(cursor);
    REQUIRE(e.type == zkpp::event_type::none);
    REQUIRE(e.state == zkpp::session_state::expired);
    REQUIRE(e.path.empty());
}

TEST_CASE("proto map_zk_err covers known codes and falls back", "[proto]") {
    REQUIRE(zkpp::proto::map_zk_err(0) == zkpp::errc::ok);
    REQUIRE(zkpp::proto::map_zk_err(-4) == zkpp::errc::connection_loss);
    REQUIRE(zkpp::proto::map_zk_err(-8) == zkpp::errc::bad_arguments);
    REQUIRE(zkpp::proto::map_zk_err(-101) == zkpp::errc::no_node);
    REQUIRE(zkpp::proto::map_zk_err(-103) == zkpp::errc::bad_version);
    REQUIRE(zkpp::proto::map_zk_err(-110) == zkpp::errc::node_exists);
    REQUIRE(zkpp::proto::map_zk_err(-111) == zkpp::errc::not_empty);
    REQUIRE(zkpp::proto::map_zk_err(-112) == zkpp::errc::session_expired);
    REQUIRE(zkpp::proto::map_zk_err(-114) == zkpp::errc::invalid_acl);
    REQUIRE(zkpp::proto::map_zk_err(-115) == zkpp::errc::auth_failed);
    REQUIRE(zkpp::proto::map_zk_err(99999) == zkpp::errc::runtime_inconsistency);
}

TEST_CASE("proto to_zk_err round-trips with map_zk_err for protocol errors", "[proto]") {
    const std::array<zkpp::errc, 9> codes{
        zkpp::errc::ok,
        zkpp::errc::no_node,
        zkpp::errc::node_exists,
        zkpp::errc::bad_version,
        zkpp::errc::not_empty,
        zkpp::errc::session_expired,
        zkpp::errc::auth_failed,
        zkpp::errc::connection_loss,
        zkpp::errc::bad_arguments,
    };
    for (auto c : codes) {
        REQUIRE(zkpp::proto::map_zk_err(zkpp::proto::to_zk_err(c)) == c);
    }
}
