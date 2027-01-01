#pragma once

#include "av/audio/stock_cues.hpp"
#include "av/core/file_layers.hpp"

#include <filesystem>
#include <iterator>
#include <string_view>

namespace av::import {

[[nodiscard]] inline bool valid_audio_reference(std::string_view reference)
{
    const std::filesystem::path relative{reference};
    if (!av::valid_asset_relative_path(relative)) return false;
    if (std::next(relative.begin()) == relative.end()) return false;
    const auto prefix = *relative.begin();
    return prefix == "media" || prefix == "aim-audio" ||
           reference == av::audio::stock_audio_manifest || av::audio::valid_stock_clip(reference);
}

} // namespace av::import
