#pragma once

#include <coroutine>
#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <exec/task.hpp>
#include "zkpp/types.hpp"

namespace zkpp {

enum class watch_kind {
    data,
    exists,
    children,
};

// Tracks which watch kinds are registered per path. ZK watches are one-shot
// from the server's perspective; the registry mirrors that by exposing clear()
// to drop everything on a path once a notification fires there.
class registry {
public:
    void add(std::string_view path, watch_kind kind);
    void clear(std::string_view path);
    // Drops every registered watch. Used when a session ends and the
    // server-side state goes with it; old entries would otherwise be replayed
    // by set_watches against a brand-new session, which is wrong.
    void clear_all() noexcept;

    struct snapshot {
        std::vector<std::string> data;
        std::vector<std::string> exists;
        std::vector<std::string> children;
    };
    snapshot take_snapshot() const;

    bool empty() const noexcept { return m_entries.empty(); }
    std::size_t size() const noexcept { return m_entries.size(); }

private:
    struct entry {
        bool data{};
        bool exists{};
        bool children{};
    };
    std::unordered_map<std::string, entry> m_entries;
};

// Bounded FIFO of events. If the queue is full at push time the oldest event
// is dropped so producers never block; a counter tracks how many events have
// been lost this way so the application can surface that however it prefers
// (logging, metrics, etc.). This matches the "watch + reread" reconciliation
// model ZK callers are expected to use.
class event_queue {
public:
    static constexpr std::size_t default_capacity = 1024;

    explicit event_queue(std::size_t capacity = default_capacity);

    void push(event e);

    std::size_t dropped_count() const noexcept { return m_dropped_count; }

    // Pushes a terminal event{state: closed} and stops accepting further data.
    // The trailing closed event is still delivered to one pop; subsequent pops
    // throw std::system_error{errc::closed}.
    void close();

    // Resets the queue to an accepting state: clears any leftover events
    // (including a terminal closed event consumers may not have popped),
    // resets the dropped counter, and re-opens push() / pop(). Used when the
    // owning client reconnects so the same instance can be driven again.
    void reopen() noexcept;

    // Returns the next event, suspending if the queue is empty. Throws
    // std::system_error{errc::closed} when the queue is empty after close().
    exec::task<event> pop();

private:
    std::size_t m_capacity;
    std::deque<event> m_queue;
    std::coroutine_handle<> m_waiter{};
    std::size_t m_dropped_count{0};
    bool m_closed{false};

    void notify_waiter();
    auto wait_for_data();
};

} // namespace zkpp
