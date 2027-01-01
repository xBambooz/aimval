#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace aimval {

// CPU-side work counts from the last HUD draw. Draw count is submitted D3D
// sprite draws, not GPU time; ImGui and minimap draw calls are separate.
struct HudWorkStats {
    std::size_t sprite_instances{}, sprite_runs{}, sprite_uploads{}, sprite_draws{};
    std::size_t sprite_upload_reuses{}, minimap_uploads{}, minimap_upload_reuses{};
    std::size_t label_formats{}, label_measures{}, label_hits{};
};

// Three float4s exactly as in the legacy Sprite cbuffer and instanced VS layout.
struct HudSpriteInstance {
    std::array<float, 4> rect{};
    std::array<float, 4> tint{};
    std::array<float, 4> xform{};
};
static_assert(sizeof(HudSpriteInstance) == 48 && std::is_trivially_copyable_v<HudSpriteInstance>);

[[nodiscard]] inline HudSpriteInstance hud_sprite_instance(
    std::array<float, 4> rect_px, unsigned screen_w, unsigned screen_h,
    std::array<float, 4> tint, float angle_rad = 0.f, bool flip_x = false, bool sample_center = false)
{
    const float w = static_cast<float>(screen_w);
    const float h = static_cast<float>(screen_h);
    HudSpriteInstance result{};
    result.rect = {(rect_px[0] + rect_px[2] * .5f) / w * 2.f - 1.f,
                   1.f - (rect_px[1] + rect_px[3] * .5f) / h * 2.f,
                   rect_px[2] / w, rect_px[3] / h};
    result.tint = tint;
    result.xform = {angle_rad == 0.f ? 1.f : std::cos(angle_rad),
                    angle_rad == 0.f ? std::copysign(0.f, angle_rad) : std::sin(angle_rad),
                    flip_x ? -1.f : 1.f, sample_center ? 1.f : 0.f};
    return result;
}

// Never sort translucent UI. Merge contiguous same-texture sprites only,
// including overlaps; all instances in a run retain their submission order.
template<class Texture>
class HudSpriteBatch {
public:
    struct Run { Texture texture; std::size_t first, count; };
    void begin()
    {
        instances_.clear();
        runs_.clear();
    }
    void reserve(std::size_t count)
    {
        instances_.reserve(count);
        uploaded_.reserve(count);
        runs_.reserve(count);
    }
    void append(Texture texture, HudSpriteInstance instance)
    {
        if (!texture) return;
        const auto index = instances_.size();
        instances_.push_back(instance);
        if (!runs_.empty() && runs_.back().texture == texture) {
            ++runs_.back().count;
        } else {
            runs_.push_back({texture, index, 1});
        }
    }
    [[nodiscard]] std::span<const HudSpriteInstance> instances() const { return instances_; }
    [[nodiscard]] std::span<const Run> runs() const { return runs_; }

    // Compare exact uploaded bytes, including signed zeros and float payload.
    // Resource binding/texture selection is derived from today's runs separately.
    [[nodiscard]] bool upload_matches() const
    {
        return uploaded_valid_ && uploaded_.size() == instances_.size() &&
            (instances_.empty() || std::memcmp(uploaded_.data(), instances_.data(),
                                             instances_.size() * sizeof(HudSpriteInstance)) == 0);
    }
    void remember_upload()
    {
        uploaded_ = instances_;
        uploaded_valid_ = true;
    }
    void invalidate_upload() { uploaded_valid_ = false; }
private:
    std::vector<HudSpriteInstance> instances_, uploaded_;
    std::vector<Run> runs_;
    bool uploaded_valid_{};
};

// A fixed call-site cache: only the rendered value and text metric inputs are
// cached. Positions, colors, alpha, visibility and animation are never cached.
template<class Key>
class HudLabelCache {
public:
    struct Value { std::string text; std::array<float, 2> extent{}; };
    template<class Query, class Format, class Measure>
    const Value& get(const Query& key, const void* font_identity, float size,
                     Format&& format, Measure&& measure, HudWorkStats* stats = nullptr)
    {
        bool changed = !key_ || *key_ != key;
        if (changed) {
            auto text = format(key);
            key_ = Key(key);
            value_.text = std::move(text);
            measured_ = false;
            if (stats) ++stats->label_formats;
        }
        if (!measured_ || font_ != font_identity || size_ != size) {
            value_.extent = measure(value_.text);
            font_ = font_identity;
            size_ = size;
            measured_ = true;
            if (stats) ++stats->label_measures;
        } else if (stats) {
            ++stats->label_hits;
        }
        return value_;
    }
    void invalidate_metrics() { measured_ = false; }
private:
    std::optional<Key> key_;
    Value value_;
    const void* font_{};
    float size_{};
    bool measured_{};
};

// Caller supplies a trivially copyable, completely initialized layout with no
// padding. Remember only after a successful GPU upload.
template<class Constants>
class HudExactUploadCache {
public:
    static_assert(std::is_trivially_copyable_v<Constants>);
    [[nodiscard]] bool matches(const Constants& value) const
    {
        return valid_ && std::memcmp(bytes_.data(), &value, sizeof(Constants)) == 0;
    }
    void remember(const Constants& value)
    {
        std::memcpy(bytes_.data(), &value, sizeof(Constants));
        valid_ = true;
    }
    void invalidate() { valid_ = false; }
private:
    std::array<std::byte, sizeof(Constants)> bytes_{};
    bool valid_{};
};

} // namespace aimval
