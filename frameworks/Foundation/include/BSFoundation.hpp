// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <string>
#include <vector>
#include <functional>
#include <cstdint>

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
    using TimerCallback = std::function<void()>;

    void schedule(TimerCallback cb) { queue_.push_back(std::move(cb)); }
    void tick() {
        auto pending = std::move(queue_);
        queue_.clear();
        for (auto& fn : pending) {
            if (fn) fn();
        }
    }

private:
    std::vector<TimerCallback> queue_;
};

} // namespace bosx::foundation
