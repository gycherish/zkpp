#include "watch.hpp"

#include <coroutine>
#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>
#include <exec/task.hpp>
#include "zkpp/error.hpp"
#include "zkpp/types.hpp"

namespace zkpp {

void registry::add(std::string_view path, watch_kind kind) {
    auto& e = m_entries[std::string{path}];
    switch (kind) {
    case watch_kind::data: {
        e.data = true;
        break;
    }
    case watch_kind::exists: {
        e.exists = true;
        break;
    }
    case watch_kind::children: {
        e.children = true;
        break;
    }
    }
}

void registry::clear(std::string_view path) {
    auto it = m_entries.find(std::string{path});
    if (it != m_entries.end()) {
        m_entries.erase(it);
    }
}

void registry::clear_all() noexcept {
    m_entries.clear();
}

registry::snapshot registry::take_snapshot() const {
    snapshot s;
    for (const auto& [path, e] : m_entries) {
        if (e.data) {
            s.data.push_back(path);
        }
        if (e.exists) {
            s.exists.push_back(path);
        }
        if (e.children) {
            s.children.push_back(path);
        }
    }
    return s;
}

event_queue::event_queue(std::size_t capacity) : m_capacity{capacity} {}

void event_queue::push(event e) {
    if (m_queue.size() >= m_capacity) {
        m_queue.pop_front();
        ++m_dropped_count;
    }
    m_queue.push_back(std::move(e));
    notify_waiter();
}

void event_queue::close() {
    if (m_closed) {
        return;
    }
    m_closed = true;
    push(event{
        .state = session_state::closed,
        .type = event_type::none,
        .path = {},
    });
}

void event_queue::reopen() noexcept {
    m_queue.clear();
    m_closed = false;
    m_dropped_count = 0;
}

auto event_queue::wait_for_data() {
    struct awaiter {
        event_queue* q;
        bool await_ready() noexcept { return !q->m_queue.empty(); }
        void await_suspend(std::coroutine_handle<> h) noexcept {
            q->m_waiter = h;
        }
        void await_resume() noexcept {}
    };
    return awaiter{this};
}

void event_queue::notify_waiter() {
    if (auto h = std::exchange(m_waiter, std::coroutine_handle<>{})) {
        h.resume();
    }
}

exec::task<event> event_queue::pop() {
    while (m_queue.empty()) {
        if (m_closed) {
            throw std::system_error{make_error_code(errc::closed)};
        }
        co_await wait_for_data();
    }
    auto e = std::move(m_queue.front());
    m_queue.pop_front();
    co_return e;
}

} // namespace zkpp
