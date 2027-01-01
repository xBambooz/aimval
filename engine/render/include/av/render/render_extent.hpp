#pragma once

#include <atomic>
#include <cstdint>

namespace av {

struct RenderExtent {
    std::uint32_t width{}, height{};
    bool operator==(const RenderExtent&) const = default;
};

// Keep both dimensions from the same successful target publication. This is
// a value snapshot, not permission to access the underlying swap chain.
class PublishedRenderExtent {
public:
    void publish(RenderExtent extent) noexcept
    {
        const auto packed = (std::uint64_t{extent.width} << 32) | extent.height;
        extent_.store(packed, std::memory_order_release);
    }
    [[nodiscard]] RenderExtent read() const noexcept
    {
        const auto packed = extent_.load(std::memory_order_acquire);
        return {static_cast<std::uint32_t>(packed >> 32), static_cast<std::uint32_t>(packed)};
    }

private:
    std::atomic<std::uint64_t> extent_{0};
};

} // namespace av
