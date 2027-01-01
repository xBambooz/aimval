#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace av::ui {

// Retain the exact bytes last uploaded to an owner-exclusive constant buffer.
// A new render pass invalidates this cache; differing object padding or float
// representations conservatively cause another upload rather than skipping one.
template<std::size_t Bytes>
class ExactUploadCache {
public:
    template<class Value>
    bool needs_upload(const Value& value) noexcept
    {
        static_assert(sizeof(Value) == Bytes);
        if (valid_ && std::memcmp(bytes_.data(), &value, Bytes) == 0) return false;
        std::memcpy(bytes_.data(), &value, Bytes);
        valid_ = true;
        return true;
    }

    void invalidate() noexcept { valid_ = false; }

private:
    std::array<std::byte, Bytes> bytes_{};
    bool valid_{};
};

// Never truncate indices. Preserve the existing 32-bit path whenever any
// value cannot be represented exactly as an unsigned 16-bit index.
inline bool compact_indices(std::span<const int> indices, std::vector<std::uint16_t>& compact)
{
    compact.clear();
    if (indices.empty() || std::ranges::any_of(indices, [](int index) {
        return index < 0 || index > std::numeric_limits<std::uint16_t>::max();
    })) return false;
    compact.reserve(indices.size());
    for (const auto index : indices) compact.push_back(static_cast<std::uint16_t>(index));
    return true;
}

} // namespace av::ui
