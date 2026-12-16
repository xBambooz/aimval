#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace av::render_mt {

using FrameId = std::uint64_t;
struct Generation {
    std::uint64_t map{}, resources{}, device{};
    auto operator<=>(const Generation&) const = default;
};
struct FrameKey {
    FrameId frame{};
    Generation generation{};
    auto operator<=>(const FrameKey&) const = default;
};

// Value-only counterpart of MapCamera. Convert on the owner thread.
struct View {
    std::array<float, 3> eye{};
    float yaw{}, pitch{}, fov_16_9{103}, roll{};
    unsigned width{}, height{};
};

// Settings must be an owning value snapshot of effective settings (not a
// pointer/span into UI or mutable renderer state). See the ownership contract.
template<class Settings>
class FrameInput {
public:
    FrameInput(FrameKey key, View view, Settings settings)
        : key_(key), view_(view), settings_(std::move(settings)) {}
    [[nodiscard]] FrameKey key() const noexcept { return key_; }
    [[nodiscard]] const View& view() const noexcept { return view_; }
    [[nodiscard]] const Settings& settings() const noexcept { return settings_; }
private:
    FrameKey key_;
    View view_;
    Settings settings_;
};

template<class Settings>
using PublishedInput = std::shared_ptr<const FrameInput<Settings>>;

// IDs assigned by the resource owner, never addresses or worker completion
// order. ordinal is the original serial order; order-sensitive passes must
// retain it, not sort by material. Generation is carried by FrameKey.
struct DrawPacketKey {
    std::uint32_t pass{}, ordinal{};
    std::uint64_t pipeline{}, material{}, geometry{};
    auto operator<=>(const DrawPacketKey&) const = default;
};

// Each job owns one output and its scratch. Move it only after joining; no
// references into the scratch may escape. The coordinator merges by job index.
template<class Packet, class Scratch>
struct JobOutput {
    FrameKey key{};
    std::uint32_t job_index{};
    std::vector<Packet> packets;
    Scratch scratch{};
};

class FrameCancellation {
public:
    explicit FrameCancellation(FrameKey key) : key_(key) {}
    [[nodiscard]] std::stop_token token() const noexcept { return source_.get_token(); }
    void cancel() noexcept { (void)source_.request_stop(); }
    [[nodiscard]] bool accepts(FrameKey current) const noexcept {
        return current == key_ && !source_.stop_requested();
    }
private:
    FrameKey key_;
    std::stop_source source_;
};

// Consumer must check after the join and before publication on the owner
// thread; cancellation is cooperative, never a substitute for joining.
[[nodiscard]] inline bool can_publish(const FrameCancellation& lifetime,
                                      FrameKey output, FrameKey current) noexcept {
    return output == current && lifetime.accepts(current);
}

} // namespace av::render_mt
