#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <zlib.h>

namespace av::import::pvs_input {

// Public Ascent/Infinity object bakes are about 1.6/5.2 MB uncompressed.
// Leave substantial headroom for larger maps without unbounded allocations.
inline constexpr std::size_t max_compressed_bytes = 64u * 1024 * 1024;
inline constexpr std::size_t max_decoded_bytes = 128u * 1024 * 1024;
inline constexpr std::size_t max_mask_bytes = 128u * 1024;

inline void check_file_size(const std::filesystem::path& path, std::size_t limit)
{
    std::error_code ec;
    const auto length = std::filesystem::file_size(path, ec);
    if (ec || length > limit) {
        throw std::runtime_error("PVS bake exceeds file size limit or cannot be read");
    }
}

inline std::vector<std::byte> read_bounded(const std::filesystem::path& path,
                                           std::size_t limit)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto length = file.tellg();
    if (!file || length < 0 || static_cast<std::uintmax_t>(length) > limit ||
        static_cast<std::uintmax_t>(length) >
            static_cast<std::uintmax_t>(std::numeric_limits<std::streamsize>::max())) {
        throw std::runtime_error("Cannot read PVS bake within size limit");
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(length));
    file.seekg(0);
    if (!file) throw std::runtime_error("Cannot position PVS bake file");
    if (!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()),
                                     static_cast<std::streamsize>(bytes.size()))) {
        throw std::runtime_error("Truncated PVS bake file");
    }
    if (file.peek() != std::char_traits<char>::eof() || file.bad()) {
        throw std::runtime_error("PVS bake changed while reading");
    }
    return bytes;
}

inline std::string gunzip(std::span<const std::byte> source,
                          std::size_t output_limit = max_decoded_bytes,
                          std::size_t input_limit = max_compressed_bytes)
{
    if (source.size() > input_limit || source.size() > max_compressed_bytes ||
        source.size() > std::numeric_limits<uInt>::max()) {
        throw std::runtime_error("Compressed PVS object bake exceeds size limit");
    }
    z_stream stream{};
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(source.data()));
    stream.avail_in = static_cast<uInt>(source.size());
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
        throw std::runtime_error("Cannot start gzip inflate for the PVS object bake");
    }
    struct EndInflate {
        z_stream& stream;
        ~EndInflate() { inflateEnd(&stream); }
    } end{stream};
    std::array<unsigned char, 1 << 15> chunk{};
    std::string text;
    output_limit = std::min(output_limit, max_decoded_bytes);
    int code = Z_OK;
    while (code == Z_OK) {
        stream.next_out = chunk.data();
        stream.avail_out = static_cast<uInt>(chunk.size());
        code = inflate(&stream, Z_NO_FLUSH);
        const auto produced = chunk.size() - stream.avail_out;
        if (produced > output_limit - text.size()) {
            throw std::runtime_error("Decoded PVS object bake exceeds size limit");
        }
        text.append(reinterpret_cast<const char*>(chunk.data()), produced);
    }
    // A PVS bake is one gzip member containing one JSON document.
    if (code != Z_STREAM_END || stream.avail_in != 0) {
        throw std::runtime_error("Truncated or invalid PVS object bake");
    }
    return text;
}

inline std::vector<unsigned char> decode_bits(std::string_view text, std::size_t bytes)
{
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (bytes > max_mask_bytes) {
        throw std::runtime_error("PVS cell mask exceeds size limit");
    }
    const auto chars = bytes / 3 * 4 + (bytes % 3 ? bytes % 3 + 1 : 0);
    const auto padding = (4 - chars % 4) % 4;
    if (text.size() != chars && text.size() != chars + padding) {
        throw std::runtime_error("PVS cell has another bit count");
    }
    if (text.size() > chars && text.substr(chars).find_first_not_of('=') != text.npos) {
        throw std::runtime_error("Invalid base64 padding in a PVS cell");
    }

    std::vector<unsigned char> result;
    result.reserve(bytes);
    unsigned pending = 0;
    unsigned held = 0;
    for (const char ch : text.substr(0, chars)) {
        const auto digit = alphabet.find(ch);
        if (digit == alphabet.npos) {
            throw std::runtime_error("Invalid base64 in a PVS cell");
        }
        pending = (pending << 6) | static_cast<unsigned>(digit);
        held += 6;
        if (held >= 8) {
            held -= 8;
            if (result.size() == bytes) {
                throw std::runtime_error("PVS cell has another bit count");
            }
            result.push_back(static_cast<unsigned char>(pending >> held));
        }
    }
    if (result.size() != bytes || (pending & ((1u << held) - 1))) {
        throw std::runtime_error("Invalid PVS cell bit count or padding");
    }
    return result;
}

// Bound coordinates independently of map size, leaving room for neighbor offsets.
inline std::array<int, 3> cell_coords(std::string_view key)
{
    std::array<int, 3> coords{};
    for (std::size_t i = 0; i < coords.size(); ++i) {
        if (key.empty()) throw std::runtime_error("Invalid PVS cell coordinate");
        const auto [end, ec] = std::from_chars(key.data(), key.data() + key.size(), coords[i]);
        if (ec != std::errc{} || coords[i] < -1000000 || coords[i] > 1000000 ||
            (i + 1 < coords.size() ? end == key.data() + key.size() || *end != ','
                                  : end != key.data() + key.size())) {
            throw std::runtime_error("Invalid PVS cell coordinate");
        }
        if (i + 1 < coords.size()) key.remove_prefix(static_cast<std::size_t>(end - key.data()) + 1);
    }
    return coords;
}

} // namespace av::import::pvs_input
