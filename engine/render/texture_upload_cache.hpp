#pragma once

#include "av/assets/scene.hpp"

#include <d3d11.h>
#include <xxhash.h>

#include <array>

#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

namespace av {

// The live render models own the views. A cache hit never keeps an unloaded model's VRAM alive.
template<class View, class Upload>
std::shared_ptr<const View> reuse_texture_upload(ID3D11Device* device, const assets::Texture& texture,
                                                 bool color, bool flip, Upload upload)
{
    struct Key {
        std::uintptr_t device;
        std::array<std::uint64_t, 2> digest;
        auto operator<=>(const Key&) const = default;
    };
    static std::mutex mutex;
    static std::map<Key, std::weak_ptr<const View>> cache;

    const auto create = [&] { return std::make_shared<const View>(upload()); };
    Key key{reinterpret_cast<std::uintptr_t>(device), {}};
    std::unique_ptr<XXH3_state_t, decltype(&XXH3_freeState)> hash(XXH3_createState(), XXH3_freeState);
    if (!hash || XXH3_128bits_reset(hash.get()) != XXH_OK) {
        return create();
    }
    const auto add = [&hash](const void* bytes, std::size_t size) {
        return XXH3_128bits_update(hash.get(), bytes, size) == XXH_OK;
    };
    const std::array options{static_cast<std::uint8_t>(texture.format), std::uint8_t(color),
                             std::uint8_t(flip)};
    const auto count = texture.mips.size();
    bool hashed = add(options.data(), options.size()) && add(&count, sizeof(count));
    for (const auto& mip : texture.mips) {
        const auto size = mip.bytes.size();
        hashed = hashed &&
                 add(&mip.width, sizeof(mip.width)) &&
                 add(&mip.height, sizeof(mip.height)) && add(&size, sizeof(size)) &&
                 add(mip.bytes.data(), size);
    }
    if (!hashed) {
        return create();
    }

    const auto digest = XXH3_128bits_digest(hash.get());
    key.digest = {digest.low64, digest.high64};

    std::scoped_lock lock(mutex);
    if (const auto found = cache.find(key); found != cache.end()) {
        if (auto view = found->second.lock()) {
            return view;
        }
    }
    std::erase_if(cache, [](const auto& entry) { return entry.second.expired(); });
    auto view = create();
    cache.emplace(key, view);
    return view;
}

}
