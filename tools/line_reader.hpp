#pragma once

#if defined(_WIN32)
#include <future>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <asio/as_tuple.hpp>
#include <asio/error_code.hpp>
#include <asio/io_context.hpp>
#include <asio/experimental/concurrent_channel.hpp>
#else
#include <unistd.h>
#include <istream>
#include <optional>
#include <string>
#include <asio/as_tuple.hpp>
#include <asio/io_context.hpp>
#include <asio/posix/stream_descriptor.hpp>
#include <asio/read_until.hpp>
#include <asio/streambuf.hpp>
#endif
#include <exec/asio/use_sender.hpp>
#include <exec/task.hpp>

// This is a tool-private helper. It is kept in an anonymous namespace so that
// read_line() retains internal linkage: its coroutine frame embeds a sender type
// built from a no-linkage lambda inside the use_sender plumbing, which would
// otherwise trip -Wsubobject-linkage on an externally-linked class.
namespace {

#if defined(_WIN32)

/// Asynchronous, line-oriented reader for stdin.
///
/// A Windows console handle is not overlapped-capable, so asio cannot own stdin
/// the way it does on POSIX. A dedicated thread blocks on getline and hands each
/// line to the io_context through a thread-safe channel. The zero-capacity channel
/// gives natural backpressure: the reader waits until the consumer takes the
/// previous line, so no input is buffered or dropped.
class line_reader {
public:
    explicit line_reader(asio::io_context& ctx) : m_chan{ctx, 0} {
        m_thread = std::thread([this] { read_loop(); });
    }

    line_reader(const line_reader&) = delete;
    line_reader& operator=(const line_reader&) = delete;

    ~line_reader() {
        // getline cannot be interrupted portably; close() wakes any pending send
        // and the detached thread is reaped when the process exits.
        m_chan.close();
        m_thread.detach();
    }

    /// Returns the next line without the trailing newline, or std::nullopt once
    /// stdin reaches EOF or the read is cancelled (shutdown). Mirrors the POSIX
    /// path: input ending is a normal stop, not an error.
    exec::task<std::optional<std::string>> read_line() {
        auto [ec, line] = co_await m_chan.async_receive(asio::as_tuple(exec::asio::use_sender));
        if (ec) {
            co_return std::nullopt;  // channel closed: stdin ended or shutting down
        }
        co_return std::move(line);
    }

private:
    void read_loop() {
        std::string line;
        while (std::getline(std::cin, line)) {
            std::promise<bool> sent;
            std::future<bool> done = sent.get_future();
            // async_send is safe to call off the io thread on a concurrent channel;
            // its completion runs on the io_context once the consumer receives the
            // line, which unblocks this thread.
            m_chan.async_send(asio::error_code{}, line,
                              [&sent](asio::error_code ec) { sent.set_value(!ec); });
            if (!done.get()) {
                return;  // channel closed: the consumer is shutting down
            }
        }
        m_chan.close();  // EOF: surface a channel_closed error to the reader
    }

    asio::experimental::concurrent_channel<void(asio::error_code, std::string)> m_chan;
    std::thread m_thread;
};

#else

/// Asynchronous, line-oriented reader for stdin.
///
/// POSIX exposes stdin as a pollable fd, so asio can own it directly and read
/// asynchronously without a helper thread.
class line_reader {
public:
    explicit line_reader(asio::io_context& ctx) : m_in{ctx, ::dup(STDIN_FILENO)} {}

    line_reader(const line_reader&) = delete;
    line_reader& operator=(const line_reader&) = delete;

    /// Returns the next line without the trailing newline, or std::nullopt once
    /// stdin reaches EOF or the read is cancelled (shutdown). Input ending is a
    /// normal stop, not an error.
    exec::task<std::optional<std::string>> read_line() {
        auto [ec, n] = co_await asio::async_read_until(
            m_in, m_buf, '\n', asio::as_tuple(exec::asio::use_sender));
        if (ec) {
            co_return std::nullopt;  // eof or shutting down
        }
        std::istream is(&m_buf);
        std::string line;
        std::getline(is, line);
        co_return line;
    }

private:
    asio::posix::stream_descriptor m_in;
    asio::streambuf m_buf;
};

#endif

} // namespace
