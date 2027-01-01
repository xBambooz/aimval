#include "av/assets/image.hpp"

#include <basisu/encoder/basisu_gpu_texture.h>
#include <basisu/encoder/basisu_uastc_enc.h>
#include <basisu/transcoder/basisu_transcoder.h>
#include <basisu/transcoder/basisu_transcoder_uastc.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace av::assets {
namespace {

using Format = basist::transcoder_texture_format;
using Bytes = std::span<const std::byte>;

template <typename T>
T ktx_read(Bytes bytes, std::size_t offset)
{
    if (offset > bytes.size() || sizeof(T) > bytes.size() - offset) {
        throw std::runtime_error("truncated KTX2 header or mip index");
    }
    T result;
    std::memcpy(&result, bytes.data() + offset, sizeof(T));
    return result;
}

Texture unpack_native(Bytes bytes, const basist::ktx2_header& header, ImageUsage usage,
                      TextureFormat format, std::size_t block_bytes, const char* label)
{
    const std::uint32_t width = header.m_pixel_width;
    const std::uint32_t height = header.m_pixel_height;
    const std::uint32_t levels = header.m_level_count;
    const std::uint32_t compression = header.m_supercompression_scheme;
    if (!width || !height || width > 16384 || height > 16384 ||
        !levels || levels > std::bit_width(std::max(width, height)) ||
        header.m_type_size != 1 || header.m_face_count != 1 ||
        header.m_pixel_depth != 0 || header.m_layer_count != 0 ||
        (compression != basist::KTX2_SS_NONE && compression != basist::KTX2_SS_ZSTANDARD)) {
        throw std::runtime_error(std::string("unsupported native ") + label + " KTX2 layout");
    }

    Texture texture{format, usage == ImageUsage::color || usage == ImageUsage::color_bc3, {}};
    texture.mips.reserve(levels);
    const auto index_end = sizeof(header) + sizeof(basist::ktx2_level_index) * levels;
    std::array<std::pair<std::uint64_t, std::uint64_t>, std::bit_width(16384u)> ranges{};
    for (std::uint32_t level = 0; level < levels; ++level) {
        const auto index = ktx_read<basist::ktx2_level_index>(
            bytes, sizeof(header) + level * sizeof(basist::ktx2_level_index));
        const std::uint64_t offset = index.m_byte_offset;
        const std::uint64_t length = index.m_byte_length;
        TextureMip mip{std::max(1u, width >> level), std::max(1u, height >> level), {}};
        const auto size = std::size_t{(mip.width + 3) / 4} * ((mip.height + 3) / 4) * block_bytes;
        if (offset < index_end || offset > bytes.size() || length > bytes.size() - offset ||
            index.m_uncompressed_byte_length != size) {
            throw std::runtime_error(
                std::string("invalid native ") + label + " KTX2 mip range or size");
        }
        for (std::uint32_t previous = 0; previous < level; ++previous) {
            const auto [begin, end] = ranges[previous];
            if (offset < end && begin < offset + length) {
                throw std::runtime_error("overlapping native KTX2 mips");
            }
        }
        ranges[level] = {offset, offset + length};
        if (compression == basist::KTX2_SS_ZSTANDARD) {
            mip.bytes.resize(size);
            if (ZSTD_decompress(mip.bytes.data(), size, bytes.data() + offset, length) != size) {
                throw std::runtime_error(
                    std::string("native ") + label + " KTX2 mip Zstandard decode failed");
            }
        } else {
            if (length != size) {
                throw std::runtime_error(
                    std::string("invalid native ") + label + " KTX2 mip length");
            }
            const auto* first = reinterpret_cast<const std::uint8_t*>(bytes.data() + offset);
            mip.bytes.assign(first, first + size);
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

void encode_rgb_normal(basist::ktx2_transcoder& basis, TextureMip& mip, std::uint32_t level)
{
    const auto pixels = mip.width * mip.height;
    std::vector<std::uint8_t> rgba(std::size_t{pixels} * 4);
    if (!basis.transcode_image_level(level, 0, 0, rgba.data(), pixels, Format::cTFRGBA32)) {
        throw std::runtime_error("cannot decode KTX2 normal channels");
    }
    auto* output = mip.bytes.data();
    for (std::uint32_t y = 0; y < mip.height; y += 4) {
        for (std::uint32_t x = 0; x < mip.width; x += 4) {
            std::uint8_t block[32];
            for (std::uint32_t i = 0; i < 16; ++i) {
                const auto sy = std::min(y + i / 4, mip.height - 1);
                const auto sx = std::min(x + i % 4, mip.width - 1);
                const auto offset = (std::size_t{sy} * mip.width + sx) * 4;
                block[i * 2] = rgba[offset];
                block[i * 2 + 1] = rgba[offset + 1];
            }
            basist::encode_bc4(output, block, 2);
            basist::encode_bc4(output + 8, block + 1, 2);
            output += 16;
        }
    }
}

}

namespace {

unsigned encode_opaque_block(const std::array<std::uint8_t, 64>& pixels, std::uint8_t* dst,
                             unsigned width, unsigned height, unsigned effort)
{
    constexpr unsigned rejected = UINT_MAX;
    basist::uastc_block block;
    basisu::encode_uastc(pixels.data(), block, effort | basisu::cPackUASTCFavorBC7Error);
    basist::bc7_optimization_results result{};
    if (!basist::transcode_uastc_to_bc7(block, result)) return rejected;
    if (result.m_mode == 6) {
        // Mode 6 shares the low bit between all endpoint channels.
        result.m_low[0].m_c[3] = result.m_high[0].m_c[3] = 127;
        result.m_pbits[0][0] = result.m_pbits[0][1] = 1;
    }
    basist::encode_bc7_block(dst, &result);
    basisu::color_rgba decoded[16];
    if (!basisu::unpack_bc7(dst, decoded)) return rejected;

    unsigned squared_error = 0;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const auto i = y * 4 + x;
            if (decoded[i][3] != 255) return rejected;
            for (unsigned c = 0; c < 3; ++c) {
                const int difference = int(decoded[i][c]) - pixels[i * 4 + c];
                if (std::abs(difference) > 64) return rejected;
                squared_error += difference * difference;
            }
        }
    }
    return squared_error;
}

}

bool initialize_basis()
{
    // The encoder initializes the transcoder and shared codec tables. A single
    // thread-safe local static makes both codec paths wait for all of that work.
    // Keep this lazy: native BC KTX2 passthrough does not use Basis at all.
    static const bool initialized = basisu::basisu_encoder_init();
    return initialized;
}

void compress_opaque_color(Texture& texture)
{
    if (texture.format != TextureFormat::rgba8 || !texture.srgb || texture.mips.size() != 1) {
        return;
    }
    const auto& base = texture.mips.front();
    // shortcut: limit synchronous install work to one megapixel per texture, revisit with an encoder cache.
    if (base.width < 64 || base.height < 64 || std::uint64_t{base.width} * base.height > 1024 * 1024 ||
        !std::has_single_bit(base.width) || !std::has_single_bit(base.height)) {
        return;
    }
    for (std::size_t i = 3; i < base.bytes.size(); i += 4) {
        if (base.bytes[i] != 255) return;
    }

    if (!initialize_basis()) return;

    // The input has exactly one mip. Generate lower mips in place instead of
    // duplicating its largest RGBA payload; restore that original mip if any
    // encoder/quality check rejects the candidate (or an exception unwinds).
    struct RestoreBase {
        Texture& texture;
        bool active{true};
        ~RestoreBase() { if (active) texture.mips.resize(1); }
    } restore{texture};
    complete_rgba8_mips(texture);
    Texture compressed{TextureFormat::bc7, true, {}};
    compressed.mips.reserve(texture.mips.size());
    for (const auto& mip : texture.mips) {
        auto& output = compressed.mips.emplace_back(TextureMip{mip.width, mip.height, {}});
        output.bytes.resize(std::size_t{(mip.width + 3) / 4} * ((mip.height + 3) / 4) * 16);
        auto* dst = output.bytes.data();
        std::uint64_t squared_error = 0;
        for (unsigned y = 0; y < mip.height; y += 4) {
            for (unsigned x = 0; x < mip.width; x += 4, dst += 16) {
                std::array<std::uint8_t, 64> pixels;
                for (unsigned i = 0; i < 16; ++i) {
                    const auto sx = std::min(x + i % 4, mip.width - 1);
                    const auto sy = std::min(y + i / 4, mip.height - 1);
                    const auto offset = (std::size_t{sy} * mip.width + sx) * 4;
                    std::copy_n(mip.bytes.data() + offset, 4, pixels.data() + i * 4);
                }
                const auto width = std::min(4u, mip.width - x);
                const auto height = std::min(4u, mip.height - y);
                auto error = encode_opaque_block(pixels, dst, width, height, basisu::cPackUASTCLevelFastest);
                if (error > width * height * 3 * 9) {
                    error = encode_opaque_block(pixels, dst, width, height, basisu::cPackUASTCLevelDefault);
                }
                if (error == UINT_MAX) return;
                squared_error += error;
            }
        }
        // Tiny mips resolve across only a few screen pixels and carry mixed UV islands.
        const unsigned rms_limit = std::min(mip.width, mip.height) >= 64 ? 3 : 8;
        if (squared_error > std::uint64_t{mip.width} * mip.height * 3 * rms_limit * rms_limit) return;
    }
    restore.active = false;
    texture = std::move(compressed);
}

std::uint32_t bc7_row_pitch(const TextureMip& mip)
{
    if (!mip.width || !mip.height || mip.width > 16384 || mip.height > 16384) {
        throw std::runtime_error("Invalid BC7 texture dimensions");
    }
    const auto pitch = ((mip.width + 3) / 4) * 16;
    if (mip.bytes.size() != std::size_t{pitch} * ((mip.height + 3) / 4)) {
        throw std::runtime_error("Invalid BC7 texture size");
    }
    return pitch;
}

Texture decode_bc7(const Texture& texture)
{
    if (!initialize_basis()) throw std::runtime_error("Basis initialization failed");
    Texture decoded{TextureFormat::rgba8, texture.srgb, {}};
    for (const auto& mip : texture.mips) {
        (void)bc7_row_pitch(mip);
        auto& output = decoded.mips.emplace_back(TextureMip{mip.width, mip.height, {}});
        output.bytes.resize(std::size_t{mip.width} * mip.height * 4);
        const auto* block = mip.bytes.data();
        for (unsigned y = 0; y < mip.height; y += 4) {
            for (unsigned x = 0; x < mip.width; x += 4, block += 16) {
                basisu::color_rgba pixels[16];
                if (!basisu::unpack_bc7(block, pixels)) {
                    throw std::runtime_error("Invalid BC7 texture block");
                }
                for (unsigned row = 0; row < std::min(4u, mip.height - y); ++row) {
                    const auto offset = (std::size_t{y + row} * mip.width + x) * 4;
                    std::memcpy(output.bytes.data() + offset, pixels + row * 4,
                                std::min(4u, mip.width - x) * 4);
                }
            }
        }
    }
    return decoded;
}

Texture decode_ktx2(Bytes bytes, ImageUsage usage)
{
    if (usage == ImageUsage::packed_lightmap || bytes.size() > UINT32_MAX) {
        throw std::runtime_error("invalid KTX2 usage or size");
    }
    const auto header = ktx_read<basist::ktx2_header>(bytes, 0);
    if (std::memcmp(header.m_identifier, basist::g_ktx2_file_identifier, 12) != 0) {
        throw std::runtime_error("invalid KTX2 signature");
    }
    // Upstream carries native BC1/BC3/BC7 alongside Basis data in its GLBs.
    constexpr std::uint32_t vk_bc1_rgba_unorm = 133;
    constexpr std::uint32_t vk_bc1_rgba_srgb = 134;
    constexpr std::uint32_t vk_bc3_unorm = 137;
    constexpr std::uint32_t vk_bc3_srgb = 138;
    constexpr std::uint32_t vk_bc7_unorm = 145;
    constexpr std::uint32_t vk_bc7_srgb = 146;
    if (header.m_vk_format == vk_bc1_rgba_unorm || header.m_vk_format == vk_bc1_rgba_srgb) {
        return unpack_native(bytes, header, usage, TextureFormat::bc1, 8, "BC1");
    }
    if (header.m_vk_format == vk_bc3_unorm || header.m_vk_format == vk_bc3_srgb) {
        return unpack_native(bytes, header, usage, TextureFormat::bc3, 16, "BC3");
    }
    if (header.m_vk_format == vk_bc7_unorm || header.m_vk_format == vk_bc7_srgb) {
        return unpack_native(bytes, header, usage, TextureFormat::bc7, 16, "BC7");
    }

    if (!initialize_basis()) throw std::runtime_error("Basis initialization failed");

    basist::ktx2_transcoder basis;
    if (!basis.init(bytes.data(), static_cast<std::uint32_t>(bytes.size())) ||
        basis.get_faces() != 1 || basis.get_layers() > 1 || !basis.is_ldr() ||
        basis.get_width() > 16384 || basis.get_height() > 16384 ||
        !basis.start_transcoding()) {
        throw std::runtime_error("invalid or unsupported 2D Basis KTX2");
    }

    Texture texture;
    texture.srgb = usage == ImageUsage::color || usage == ImageUsage::color_bc3;
    auto format = Format::cTFBC7_RGBA;
    texture.format = TextureFormat::bc7;
    if (usage == ImageUsage::normal) {
        format = Format::cTFBC5_RG;
        texture.format = TextureFormat::bc5;
    } else if (usage == ImageUsage::red) {
        format = Format::cTFBC4_R;
        texture.format = TextureFormat::bc4;
    } else if (usage == ImageUsage::color_bc3) {
        format = Format::cTFBC3_RGBA;
        texture.format = TextureFormat::bc3;
    }

    // Basis 1.60 BC5 always reads R and the alpha plane. For RGB/RG input,
    // decode the channels explicitly before compressing them into BC5.
    const bool green_in_alpha = basis.is_etc1s()
        ? basis.get_dfd_channel_id1() == basist::KTX2_DF_CHANNEL_ETC1S_GGG
        : basis.get_dfd_channel_id0() == basist::KTX2_DF_CHANNEL_UASTC_RRRG;
    const bool rgb_normal = usage == ImageUsage::normal && !green_in_alpha;
    for (std::uint32_t level = 0; level < basis.get_levels(); ++level) {
        basist::ktx2_image_level_info info{};
        if (!basis.get_image_level_info(info, level, 0, 0)) {
            throw std::runtime_error("invalid KTX2 mip");
        }
        TextureMip mip{info.m_orig_width, info.m_orig_height, {}};
        mip.bytes.resize(std::size_t{info.m_total_blocks} *
                         basist::basis_get_bytes_per_block_or_pixel(format));
        if (rgb_normal) {
            encode_rgb_normal(basis, mip, level);
        } else if (!basis.transcode_image_level(level, 0, 0, mip.bytes.data(),
                                                info.m_total_blocks, format)) {
            throw std::runtime_error("KTX2 mip transcode failed");
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

}
