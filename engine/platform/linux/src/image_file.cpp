#include "av/platform/image_file.hpp"

#include "av/assets/image.hpp"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#define STB_IMAGE_RESIZE_STATIC
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb_image_resize2.h>

#include <algorithm>
#include <fstream>
#include <iterator>

namespace av {

bool write_png(const std::filesystem::path& path, int width, int height, std::span<const std::uint8_t> rgba)
{
    if (width <= 0 || height <= 0 || rgba.size() != std::size_t(width) * height * 4) return false;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    const auto append = [](void* file, void* data, int size) {
        static_cast<std::ofstream*>(file)->write(static_cast<const char*>(data), size);
    };
    const bool encoded = stbi_write_png_to_func(append, &output, width, height, 4, rgba.data(), width * 4) != 0;
    output.close();
    return encoded && output;
}

std::vector<std::uint8_t> read_square_image(const std::filesystem::path& path, int size)
{
    std::ifstream input(path, std::ios::binary);
    const std::vector<char> bytes{std::istreambuf_iterator<char>(input), {}};
    try {
        const auto image = assets::decode_image(std::as_bytes(std::span(bytes)), path.filename().string(),
                                                assets::ImageUsage::color);
        const auto& pixels = image.mips.at(0);
        const int width = static_cast<int>(pixels.width);
        const int height = static_cast<int>(pixels.height);
        const int side = std::min(width, height);
        const auto* corner = pixels.bytes.data() +
            (std::size_t((height - side) / 2) * width + (width - side) / 2) * 4;
        std::vector<std::uint8_t> result(std::size_t(size) * size * 4);
        if (!stbir_resize_uint8_srgb(corner, side, side, width * 4, result.data(), size, size, size * 4, STBIR_RGBA))
            return {};
        return result;
    } catch (const std::exception&) {
        return {};
    }
}

}
