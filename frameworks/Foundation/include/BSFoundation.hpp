// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace bosx::foundation {

class BSString {
public:
    BSString() = default;
    BSString(const char* s) : data_(s ? s : "") {}
    BSString(std::string s) : data_(std::move(s)) {}

    const char* c_str() const noexcept { return data_.c_str(); }
    const std::string& str() const noexcept { return data_; }
    size_t length() const noexcept { return data_.size(); }
    bool empty() const noexcept { return data_.empty(); }

    BSString append(const BSString& other) const { return BSString(data_ + other.data_); }
    bool operator==(const BSString& o) const noexcept { return data_ == o.data_; }

private:
    std::string data_;
};

template <typename T>
class BSArray {
public:
    void add(const T& item) { items_.push_back(item); }
    void add(T&& item) { items_.push_back(std::move(item)); }
    size_t count() const noexcept { return items_.size(); }
    T& operator[](size_t i) { return items_[i]; }
    const T& operator[](size_t i) const { return items_[i]; }
    auto begin() { return items_.begin(); }
    auto end() { return items_.end(); }
    auto begin() const { return items_.begin(); }
    auto end() const { return items_.end(); }

private:
    std::vector<T> items_;
};

class BSRunLoop {
public:
    using Clock = std::chrono::steady_clock;
    using TimerCallback = std::function<void()>;
    using TimerId = uint64_t;

    // Runs once on the next tick.
    void schedule(TimerCallback cb) { queue_.push_back(std::move(cb)); }

    // Runs once `delay` from now, or every `delay` when repeats is set. The ID cancels it.
    TimerId scheduleTimer(std::chrono::milliseconds delay, TimerCallback cb, bool repeats = false) {
        timers_.push_back({++lastId_, Clock::now() + delay, delay, repeats, std::move(cb)});
        return lastId_;
    }

    bool cancelTimer(TimerId id) {
        return std::erase_if(timers_, [&](const Timer& t) { return t.id == id; }) > 0;
    }

    size_t timerCount() const noexcept { return timers_.size(); }

    // Callbacks may schedule or cancel timers; anything they add waits for a later tick.
    void tick() { tick(Clock::now()); }
    void tick(Clock::time_point now) {
        auto pending = std::move(queue_);
        queue_.clear();
        for (auto& fn : pending) {
            if (fn) fn();
        }

        std::vector<std::pair<Clock::time_point, TimerId>> due;
        for (const auto& t : timers_) {
            if (t.deadline <= now) due.emplace_back(t.deadline, t.id);
        }
        std::sort(due.begin(), due.end());  // earliest deadline first, then oldest
        for (const auto& [deadline, id] : due) {
            size_t i = 0;
            while (i < timers_.size() && timers_[i].id != id) ++i;
            if (i == timers_.size()) continue;  // cancelled by an earlier callback
            TimerCallback fn = timers_[i].callback;
            if (timers_[i].repeats) timers_[i].deadline = now + timers_[i].interval;
            else timers_.erase(timers_.begin() + static_cast<std::ptrdiff_t>(i));
            if (fn) fn();
        }
    }

private:
    struct Timer {
        TimerId id;
        Clock::time_point deadline;
        std::chrono::milliseconds interval;
        bool repeats;
        TimerCallback callback;
    };
    std::vector<TimerCallback> queue_;
    std::vector<Timer> timers_;
    TimerId lastId_ = 0;
};

} // namespace bosx::foundation
