#pragma once

#include "av/assets/scene.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace av::import {

struct MapTextureDedupStats {
    std::size_t before{}, after{};
    std::uint64_t payload_before{}, payload_after{}, comparisons{}, unindexed{};
};

struct MapTextureDedup {
    std::vector<std::uint32_t> remap;
    std::vector<std::uint32_t> representatives;
    std::uint64_t payload_before{}, payload_after{};
    std::uint64_t comparisons{}, unindexed{}; // Bucket cap can miss duplicates; never false matches.
    [[nodiscard]] MapTextureDedupStats stats() const {
        return {remap.size(), representatives.size(), payload_before, payload_after, comparisons, unindexed};
    }
};

inline std::uint64_t texture_payload_bytes(const assets::Texture& texture)
{
    std::uint64_t count = 0;
    for (const auto& mip : texture.mips) count += mip.bytes.size();
    return count;
}

inline bool exact_texture_equal(const assets::Texture& a, const assets::Texture& b)
{
    if (a.format != b.format || a.srgb != b.srgb || a.mips.size() != b.mips.size()) return false;
    for (std::size_t i = 0; i < a.mips.size(); ++i) {
        const auto& x = a.mips[i];
        const auto& y = b.mips[i];
        if (x.width != y.width || x.height != y.height || x.bytes != y.bytes) return false;
    }
    return true;
}

// A deliberately cheap candidate key, not a content hash or equality proof.
// Including all mip metadata and evenly distributed bytes avoids scanning large
// unrelated textures; exact equality still compares EVERY byte of every mip.
inline std::uint64_t texture_candidate_key(const assets::Texture& texture)
{
    std::uint64_t hash = 14695981039346656037ULL;
    const auto number = [&](std::uint64_t n) {
        for (unsigned i = 0; i < 8; ++i) {
            hash ^= (n >> (i * 8)) & 255;
            hash *= 1099511628211ULL;
        }
    };
    number(static_cast<std::uint8_t>(texture.format));
    number(texture.srgb);
    number(texture.mips.size());
    for (const auto& mip : texture.mips) {
        number(mip.width);
        number(mip.height);
        number(mip.bytes.size());
        constexpr std::size_t samples = 32;
        if (mip.bytes.size() <= samples) {
            for (auto byte : mip.bytes) number(byte);
        } else {
            const auto last = mip.bytes.size() - 1;
            for (std::size_t i = 0; i < samples; ++i) {
                // Avoid overflowing size_t on very large malformed payloads.
                const auto offset = (last / (samples - 1)) * i +
                    ((last % (samples - 1)) * i) / (samples - 1);
                number(mip.bytes[offset]);
            }
        }
    }
    return hash;
}

inline MapTextureDedup plan_map_texture_dedup(std::span<const assets::Texture> textures)
{
    if (textures.size() >= assets::no_index) throw std::runtime_error("Too many map textures");
    MapTextureDedup result;
    result.remap.resize(textures.size());
    result.representatives.reserve(textures.size());
    // Pathological equal sampled keys cannot trigger unbounded quadratic
    // full-image comparisons. Missing a dedup opportunity is safe.
    constexpr std::size_t bucket_limit = 16;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> buckets;
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto& texture = textures[i];
        const auto bytes = texture_payload_bytes(texture);
        result.payload_before += bytes;
        auto& candidates = buckets[texture_candidate_key(texture)];
        bool matched = false;
        for (const auto original : candidates) {
            ++result.comparisons;
            if (exact_texture_equal(texture, textures[original])) {
                result.remap[i] = result.remap[original];
                matched = true;
                break;
            }
        }
        if (matched) continue;
        result.remap[i] = static_cast<std::uint32_t>(result.representatives.size());
        result.representatives.push_back(static_cast<std::uint32_t>(i));
        result.payload_after += bytes;
        if (candidates.size() < bucket_limit) candidates.push_back(static_cast<std::uint32_t>(i));
        else ++result.unindexed;
    }
    return result;
}

// Call only with a plan made from the same, still-unmodified texture vector.
// Move the stable first representatives; no copies of image payloads.
inline void apply_map_texture_dedup(std::vector<assets::Texture>& textures, const MapTextureDedup& plan)
{
    if (plan.remap.size() != textures.size()) throw std::runtime_error("Stale map texture dedup plan");
    if (plan.representatives.size() == textures.size()) return;
    std::vector<assets::Texture> unique;
    unique.reserve(plan.representatives.size());
    for (const auto index : plan.representatives) unique.push_back(std::move(textures.at(index)));
    textures = std::move(unique);
}

} // namespace av::import
