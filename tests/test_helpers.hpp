#pragma once

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>

namespace zkpp::testing {

inline std::optional<std::string> getenv_string(const char* name) {
    const char* v = std::getenv(name);
    if (!v) {
        return std::nullopt;
    }
    return std::string{v};
}

inline std::vector<std::string> split_csv(std::string_view s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < s.size()) {
        auto comma = s.find(',', start);
        auto end = comma == std::string_view::npos ? s.size() : comma;
        if (end > start) {
            out.emplace_back(s.substr(start, end - start));
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return out;
}

class io_thread {
public:
    explicit io_thread(asio::io_context& ctx)
        : m_guard{asio::make_work_guard(ctx)},
          m_thread{[&ctx] { ctx.run(); }} {}

    ~io_thread() {
        m_guard.reset();
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    io_thread(const io_thread&) = delete;
    io_thread& operator=(const io_thread&) = delete;
    io_thread(io_thread&&) = delete;
    io_thread& operator=(io_thread&&) = delete;

private:
    asio::executor_work_guard<asio::io_context::executor_type> m_guard;
    std::thread m_thread;
};

} // namespace zkpp::testing
