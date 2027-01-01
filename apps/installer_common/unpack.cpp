#include "installer.hpp"

#include <zstd.h>

#include <fstream>
#include <vector>

namespace av::installer {
void unpack_zstd(const std::filesystem::path& packed, const std::filesystem::path& target,
                 std::uint64_t expected_size, const std::function<void(std::uint64_t)>& progress) {
    std::ifstream in(packed, std::ios::binary);
    if (!in) throw std::runtime_error("Could not open the compressed download");
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("Could not create the decompressed file");
    struct Stream {
        ZSTD_DCtx* context = ZSTD_createDCtx();
        ~Stream() { ZSTD_freeDCtx(context); }
    } stream;
    if (!stream.context) throw std::runtime_error("Could not start decompression");
    std::vector<char> input(ZSTD_DStreamInSize());
    std::vector<char> output(ZSTD_DStreamOutSize());
    std::uint64_t written = 0;
    std::size_t pending = 1;
    while (in) {
        in.read(input.data(), static_cast<std::streamsize>(input.size()));
        ZSTD_inBuffer from{input.data(), static_cast<std::size_t>(in.gcount()), 0};
        while (from.pos < from.size) {
            ZSTD_outBuffer to{output.data(), output.size(), 0};
            pending = ZSTD_decompressStream(stream.context, &to, &from);
            if (ZSTD_isError(pending)) {
                throw std::runtime_error(std::string("Corrupt compressed download: ") +
                                         ZSTD_getErrorName(pending));
            }
            written += to.pos;
            if (written > expected_size) throw std::runtime_error("Compressed download is too large");
            out.write(output.data(), static_cast<std::streamsize>(to.pos));
            if (!out) throw std::runtime_error("Could not write the decompressed file");
        }
        if (progress) progress(written);
    }
    out.flush();
    if (!out) throw std::runtime_error("Could not write the decompressed file");
    if (pending != 0 || written != expected_size) {
        throw std::runtime_error("Compressed download is incomplete");
    }
}
}
