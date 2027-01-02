#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace av {

bool write_png(const std::filesystem::path& path, int width, int height, std::span<const std::uint8_t> rgba);
// The largest centered square of an image, scaled to size. Straight RGBA, or empty if it cannot be read.
std::vector<std::uint8_t> read_square_image(const std::filesystem::path& path, int size);

}
