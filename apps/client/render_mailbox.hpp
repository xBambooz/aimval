#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

namespace aimval {

// RenderThread already throttles submissions to its configured CPU backlog.
// Keep the normal bounded queue in stable storage rather than allocating a
// deque node/block for every large Frame. The overflow path preserves FIFO
// behavior even for an unusual debug configuration or direct test caller.
template<class T>
class RenderMailbox {
public:
    explicit RenderMailbox(unsigned lag)
        : ring_(lag < 63 ? static_cast<std::size_t>(lag) + 2 : 64)
    {}

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }
    [[nodiscard]] std::size_t size() const noexcept { return count_ + overflow_.size(); }
    [[nodiscard]] std::size_t ring_pushes() const noexcept { return ring_pushes_; }
    [[nodiscard]] std::size_t overflow_pushes() const noexcept { return overflow_pushes_; }

    [[nodiscard]] T& front() noexcept
    {
        return count_ ? *ring_[head_] : overflow_.front();
    }
    [[nodiscard]] T& back() noexcept
    {
        return overflow_.empty() ? *ring_[(head_ + count_ - 1) % ring_.size()] : overflow_.back();
    }

    void push_back(T&& value)
    {
        // Do not insert new frames ahead of an older overflow frame.
        if (count_ == ring_.size() || !overflow_.empty()) {
            overflow_.push_back(std::move(value));
            ++overflow_pushes_;
            return;
        }
        ring_[(head_ + count_) % ring_.size()].emplace(std::move(value));
        ++count_;
        ++ring_pushes_;
    }

    void pop_front() noexcept
    {
        if (count_) {
            ring_[head_].reset();
            head_ = (head_ + 1) % ring_.size();
            --count_;
        } else {
            overflow_.pop_front();
        }
    }

private:
    std::vector<std::optional<T>> ring_;
    std::deque<T> overflow_;
    std::size_t head_{}, count_{}, ring_pushes_{}, overflow_pushes_{};
};

} // namespace aimval
