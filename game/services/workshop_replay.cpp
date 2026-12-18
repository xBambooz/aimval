#include "workshop_replay.hpp"
#include <windows.h>
#include <wincrypt.h>
#include <zlib.h>
#include <array>
#include <stdexcept>

namespace av::workshop {
namespace {
constexpr size_t compressed_limit = 4 * 1024 * 1024;
constexpr size_t expanded_limit = 64 * 1024 * 1024;

std::string base64(std::string_view data) {
    DWORD size = 0;
    if (!CryptBinaryToStringA(reinterpret_cast<const BYTE*>(data.data()), static_cast<DWORD>(data.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &size))
        throw std::runtime_error("Base64 encoding failed");
    std::string out(size, '\0');
    if (!CryptBinaryToStringA(reinterpret_cast<const BYTE*>(data.data()), static_cast<DWORD>(data.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &size))
        throw std::runtime_error("Base64 encoding failed");
    out.resize(size);
    return out;
}

std::string gzip(std::string_view input, bool encode) {
    if (input.size() > (encode ? expanded_limit : compressed_limit)) throw std::runtime_error("Replay too large");
    z_stream stream{};
    int result = encode ? deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) : inflateInit2(&stream, 16 + MAX_WBITS);
    if (result != Z_OK) throw std::runtime_error("Gzip initialization failed");
    struct Cleanup { z_stream* stream; bool encode; ~Cleanup() { if (encode) deflateEnd(stream); else inflateEnd(stream); } } cleanup{&stream, encode};
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());
    std::string out;
    std::array<char, 16384> buffer{};
    do {
        stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
        stream.avail_out = static_cast<uInt>(buffer.size());
        result = encode ? deflate(&stream, Z_FINISH) : inflate(&stream, Z_NO_FLUSH);
        if (result != Z_OK && result != Z_STREAM_END) throw std::runtime_error("Invalid gzip replay");
        size_t count = buffer.size() - stream.avail_out;
        if (count > (encode ? compressed_limit : expanded_limit) - out.size()) throw std::runtime_error("Replay too large");
        out.append(buffer.data(), count);
    } while (result != Z_STREAM_END);
    if (stream.avail_in) throw std::runtime_error("Trailing gzip data");
    return out;
}
}

std::string encode_run(std::string_view json) { return base64(gzip(json, true)); }
std::string decode_run(std::string_view encoded) {
    if (encoded.empty() || encoded.size() > ((compressed_limit + 2) / 3) * 4 || encoded.size() % 4) throw std::runtime_error("Invalid base64 replay");
    DWORD size = 0;
    if (!CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, nullptr, &size, nullptr, nullptr) || size > compressed_limit)
        throw std::runtime_error("Invalid base64 replay");
    std::string bytes(size, '\0');
    if (!CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, reinterpret_cast<BYTE*>(bytes.data()), &size, nullptr, nullptr))
        throw std::runtime_error("Invalid base64 replay");
    bytes.resize(size);
    if (base64(bytes) != encoded) throw std::runtime_error("Noncanonical base64 replay");
    return gzip(bytes, false);
}
}
