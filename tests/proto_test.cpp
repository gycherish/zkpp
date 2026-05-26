#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "zkpp/error.hpp"
#include "jute.hpp"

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
