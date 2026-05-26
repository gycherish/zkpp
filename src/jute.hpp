#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>
#include "zkpp/error.hpp"

namespace zkpp::jute {

inline void encode_int32(std::vector<std::uint8_t>& buf, std::int32_t v) {
    auto uv = static_cast<std::uint32_t>(v);
    buf.push_back(static_cast<std::uint8_t>((uv >> 24) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((uv >> 16) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((uv >> 8)  & 0xFF));
    buf.push_back(static_cast<std::uint8_t>( uv        & 0xFF));
}

inline void encode_int64(std::vector<std::uint8_t>& buf, std::int64_t v) {
    auto uv = static_cast<std::uint64_t>(v);
    buf.push_back(static_cast<std::uint8_t>((uv >> 56) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((uv >> 48) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((uv >> 40) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((uv >> 32) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((uv >> 24) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((uv >> 16) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((uv >> 8)  & 0xFF));
    buf.push_back(static_cast<std::uint8_t>( uv        & 0xFF));
}

inline void encode_bool(std::vector<std::uint8_t>& buf, bool v) {
    buf.push_back(v ? 1 : 0);
}

inline void encode_string(std::vector<std::uint8_t>& buf, std::string_view s) {
    encode_int32(buf, static_cast<std::int32_t>(s.size()));
    const auto* p = reinterpret_cast<const std::uint8_t*>(s.data());
    buf.insert(buf.end(), p, p + s.size());
}

inline void encode_buffer(std::vector<std::uint8_t>& buf, std::span<const std::uint8_t> data) {
    encode_int32(buf, static_cast<std::int32_t>(data.size()));
    buf.insert(buf.end(), data.begin(), data.end());
}

inline std::int32_t decode_int32(std::span<const std::uint8_t>& cursor) {
    if (cursor.size() < 4) {
        throw std::system_error{make_error_code(errc::marshalling_error)};
    }
    auto uv = (static_cast<std::uint32_t>(cursor[0]) << 24)
            | (static_cast<std::uint32_t>(cursor[1]) << 16)
            | (static_cast<std::uint32_t>(cursor[2]) << 8)
            |  static_cast<std::uint32_t>(cursor[3]);
    cursor = cursor.subspan(4);
    return static_cast<std::int32_t>(uv);
}

inline std::int64_t decode_int64(std::span<const std::uint8_t>& cursor) {
    if (cursor.size() < 8) {
        throw std::system_error{make_error_code(errc::marshalling_error)};
    }
    auto uv = (static_cast<std::uint64_t>(cursor[0]) << 56)
            | (static_cast<std::uint64_t>(cursor[1]) << 48)
            | (static_cast<std::uint64_t>(cursor[2]) << 40)
            | (static_cast<std::uint64_t>(cursor[3]) << 32)
            | (static_cast<std::uint64_t>(cursor[4]) << 24)
            | (static_cast<std::uint64_t>(cursor[5]) << 16)
            | (static_cast<std::uint64_t>(cursor[6]) << 8)
            |  static_cast<std::uint64_t>(cursor[7]);
    cursor = cursor.subspan(8);
    return static_cast<std::int64_t>(uv);
}

inline bool decode_bool(std::span<const std::uint8_t>& cursor) {
    if (cursor.empty()) {
        throw std::system_error{make_error_code(errc::marshalling_error)};
    }
    bool v = cursor[0] != 0;
    cursor = cursor.subspan(1);
    return v;
}

// View references cursor's underlying buffer. Negative length is zk null and yields empty.
inline std::string_view decode_string(std::span<const std::uint8_t>& cursor) {
    auto len = decode_int32(cursor);
    if (len < 0) {
        return {};
    }
    auto n = static_cast<std::size_t>(len);
    if (cursor.size() < n) {
        throw std::system_error{make_error_code(errc::marshalling_error)};
    }
    auto sv = std::string_view{reinterpret_cast<const char*>(cursor.data()), n};
    cursor = cursor.subspan(n);
    return sv;
}

// View references cursor's underlying buffer. Negative length is zk null and yields empty.
inline std::span<const std::uint8_t> decode_buffer(std::span<const std::uint8_t>& cursor) {
    auto len = decode_int32(cursor);
    if (len < 0) {
        return {};
    }
    auto n = static_cast<std::size_t>(len);
    if (cursor.size() < n) {
        throw std::system_error{make_error_code(errc::marshalling_error)};
    }
    auto out = cursor.subspan(0, n);
    cursor = cursor.subspan(n);
    return out;
}

} // namespace zkpp::jute
