#include "av/assets/image.hpp"

#include <avif/avif.h>
#include <webp/decode.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>

namespace av::assets {
namespace {

using Bytes = std::span<const std::byte>;

float srgb_to_linear(float value)
{
    return value <= .04045f ? value / 12.92f : std::pow((value + .055f) / 1.055f, 2.4f);
}

TextureMip rgba8(std::uint32_t width, std::uint32_t height)
{
    if (width == 0 || height == 0 || width > 16384 || height > 16384) {
        throw std::runtime_error("invalid texture dimensions");
    }
    return {width, height, std::vector<std::uint8_t>(std::size_t{width} * height * 4)};
}

TextureMip decode_avif(Bytes bytes, bool packed)
{
    const std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)> decoder(
        avifDecoderCreate(), avifDecoderDestroy);
    const std::unique_ptr<avifImage, decltype(&avifImageDestroy)> image(
        avifImageCreateEmpty(), avifImageDestroy);
    if (!decoder || !image) {
        throw std::runtime_error("cannot allocate AVIF decoder");
    }
    decoder->ignoreExif = AVIF_TRUE;
    decoder->ignoreXMP = AVIF_TRUE;
    const auto status = avifDecoderReadMemory(
        decoder.get(), image.get(), reinterpret_cast<const std::uint8_t*>(bytes.data()),
        bytes.size());
    if (status != AVIF_RESULT_OK) {
        throw std::runtime_error(avifResultToString(status));
    }

    auto mip = rgba8(image->width, image->height);
    if (packed) {
        if (image->depth != 8 || image->yuvFormat != AVIF_PIXEL_FORMAT_YUV444 ||
            image->yuvRange != AVIF_RANGE_FULL || image->alphaPremultiplied ||
            image->matrixCoefficients != AVIF_MATRIX_COEFFICIENTS_IDENTITY) {
            throw std::runtime_error("packed lightmap AVIF needs straight full-range RGB8");
        }
        for (std::size_t y = 0; y < mip.height; ++y) {
            for (std::size_t x = 0; x < mip.width; ++x) {
                auto* pixel = &mip.bytes[(y * mip.width + x) * 4];
                pixel[0] = image->yuvPlanes[2][y * image->yuvRowBytes[2] + x];
                pixel[1] = image->yuvPlanes[0][y * image->yuvRowBytes[0] + x];
                pixel[2] = image->yuvPlanes[1][y * image->yuvRowBytes[1] + x];
                pixel[3] = image->alphaPlane ? image->alphaPlane[y * image->alphaRowBytes + x]
                                            : 255;
            }
        }
    } else {
        // Legacy AVIFs require the codec's YUV-to-RGB matrix. No ICC or transfer
        // function is applied, and the output alpha is straight.
        avifRGBImage rgb;
        avifRGBImageSetDefaults(&rgb, image.get());
        rgb.depth = 8;
        rgb.format = AVIF_RGB_FORMAT_RGBA;
        rgb.alphaPremultiplied = AVIF_FALSE;
        rgb.pixels = mip.bytes.data();
        rgb.rowBytes = mip.width * 4;
        const auto converted = avifImageYUVToRGB(image.get(), &rgb);
        if (converted != AVIF_RESULT_OK) {
            throw std::runtime_error(avifResultToString(converted));
        }
    }
    return mip;
}

TextureMip decode_webp(Bytes bytes, bool packed)
{
    const auto* source = reinterpret_cast<const std::uint8_t*>(bytes.data());
    WebPBitstreamFeatures features{};
    if (WebPGetFeatures(source, bytes.size(), &features) != VP8_STATUS_OK ||
        (packed && features.format != 2)) {
        throw std::runtime_error("invalid WebP or lossy packed lightmap");
    }
    auto mip = rgba8(features.width, features.height);
    if (!WebPDecodeRGBAInto(source, bytes.size(), mip.bytes.data(), mip.bytes.size(),
                           static_cast<int>(mip.width * 4))) {
        throw std::runtime_error("WebP decode failed");
    }
    return mip;
}

TextureMip decode_stb(Bytes bytes, bool packed, bool png)
{
    if (bytes.size() > std::numeric_limits<int>::max() || (packed && !png)) {
        throw std::runtime_error("expected an 8-bit lossless lightmap image");
    }
    const auto* source = reinterpret_cast<const stbi_uc*>(bytes.data());
    const auto length = static_cast<int>(bytes.size());
    if (packed && stbi_is_16_bit_from_memory(source, length)) {
        throw std::runtime_error("expected an 8-bit packed PNG");
    }
    int width{}, height{}, channels{};
    if (!stbi_info_from_memory(source, length, &width, &height, &channels)) {
        throw std::runtime_error("invalid PNG or JPEG header");
    }
    auto mip = rgba8(width, height);
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(source, length, &width, &height, &channels, 4),
        stbi_image_free);
    if (!pixels || width != mip.width || height != mip.height) {
        throw std::runtime_error("PNG or JPEG decode failed");
    }
    std::copy_n(pixels.get(), mip.bytes.size(), mip.bytes.data());
    return mip;
}

}

void complete_rgba8_mips(Texture& texture)
{
    if (texture.format != TextureFormat::rgba8 || texture.mips.empty()) {
        throw std::runtime_error("expected an RGBA8 source mip");
    }
    const auto& base = texture.mips.back();
    if (!base.width || !base.height || base.width > 16384 || base.height > 16384 ||
        base.bytes.size() != std::size_t{base.width} * base.height * 4) {
        throw std::runtime_error("invalid RGBA8 source mip");
    }
    static const auto linear = [] {
        std::array<float, 256> values{};
        for (unsigned i = 0; i < values.size(); ++i) {
            values[i] = srgb_to_linear(i / 255.0f);
        }
        return values;
    }();
    while (texture.mips.back().width > 1 || texture.mips.back().height > 1) {
        const auto& src = texture.mips.back();
        assets::TextureMip dst{std::max(1u, src.width / 2), std::max(1u, src.height / 2), {}};
        dst.bytes.resize(std::size_t{dst.width} * dst.height * 4);
        for (unsigned y = 0; y < dst.height; ++y) {
            const unsigned y0 = y * src.height / dst.height;
            const unsigned y1 = (y + 1) * src.height / dst.height;
            for (unsigned x = 0; x < dst.width; ++x) {
                const unsigned x0 = x * src.width / dst.width;
                const unsigned x1 = (x + 1) * src.width / dst.width;
                const float count = static_cast<float>((x1 - x0) * (y1 - y0));
                std::array<float, 4> sum{};
                for (unsigned sy = y0; sy < y1; ++sy) {
                    for (unsigned sx = x0; sx < x1; ++sx) {
                        const auto offset = (std::size_t{sy} * src.width + sx) * 4;
                        for (unsigned c = 0; c < 4; ++c) {
                            const auto sample = src.bytes[offset + c];
                            sum[c] += texture.srgb && c < 3 ? linear[sample] : sample / 255.0f;
                        }
                    }
                }
                const auto offset = (std::size_t{y} * dst.width + x) * 4;
                for (unsigned c = 0; c < 4; ++c) {
                    float value = sum[c] / count;
                    if (texture.srgb && c < 3) {
                        value = value <= .0031308f ? value * 12.92f :
                            1.055f * std::pow(value, 1.0f / 2.4f) - .055f;
                    }
                    dst.bytes[offset + c] = static_cast<std::uint8_t>(std::lround(value * 255));
                }
            }
        }
        texture.mips.push_back(std::move(dst));
    }
}

Texture decode_image(Bytes bytes, std::string_view name, ImageUsage usage)
{
    const auto packed = usage == ImageUsage::packed_lightmap;
    Texture texture;
    texture.srgb = usage == ImageUsage::color || usage == ImageUsage::color_bc3;
    try {
        const std::string_view magic(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (name.ends_with(".avif") || name == "image/avif" ||
            (magic.size() >= 12 && magic.substr(4, 8) == "ftypavif")) {
            texture.mips.push_back(decode_avif(bytes, packed));
        } else if (name.ends_with(".webp") || name == "image/webp") {
            texture.mips.push_back(decode_webp(bytes, packed));
        } else {
            const bool png = name.ends_with(".png") || name == "image/png";
            texture.mips.push_back(decode_stb(bytes, packed, png));
        }
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(name) + ": " + error.what());
    }
    return texture;
}

}
