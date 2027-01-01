#include "pvs_decode.hpp"

#include <doctest/doctest.h>

#include <cstring>
#include <limits>
#include <chrono>

namespace {

using namespace av::import::pvs_input;

std::vector<std::byte> gzip_fixture(std::string_view input)
{
    z_stream stream{};
    REQUIRE(deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                         16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    struct EndDeflate {
        z_stream& stream;
        ~EndDeflate() { deflateEnd(&stream); }
    } end{stream};
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());
    std::vector<std::byte> compressed(deflateBound(&stream, stream.avail_in));
    stream.next_out = reinterpret_cast<Bytef*>(compressed.data());
    stream.avail_out = static_cast<uInt>(compressed.size());
    REQUIRE(deflate(&stream, Z_FINISH) == Z_STREAM_END);
    compressed.resize(stream.total_out);
    return compressed;
}

TEST_CASE("PVS gzip bounds output, input, malformed and trailing bytes")
{
    const std::string valid = R"({"objects":["node"],"cells":{"0,0,0":"AQ=="}})";
    const auto normal = gzip_fixture(valid);
    CHECK(gunzip(normal) == valid);
    CHECK(gunzip(normal, valid.size(), normal.size()) == valid);
    CHECK_THROWS_AS(gunzip(normal, valid.size() - 1), std::runtime_error);
    CHECK_THROWS_AS(gunzip(normal, max_decoded_bytes, normal.size() - 1), std::runtime_error);
    const std::string repeated(70000, 'x');
    const auto compressed = gzip_fixture(repeated);
    CHECK(gunzip(compressed, repeated.size()) == repeated); // crosses chunk boundaries
    CHECK_THROWS_AS(gunzip(compressed, 32768), std::runtime_error);
    auto truncated = normal;
    truncated.pop_back();
    CHECK_THROWS_AS(gunzip(truncated), std::runtime_error);
    auto malformed = normal;
    malformed.front() = std::byte{0};
    CHECK_THROWS_AS(gunzip(malformed), std::runtime_error);
    auto trailing = normal;
    trailing.push_back(std::byte{0});
    CHECK_THROWS_AS(gunzip(trailing), std::runtime_error);
    CHECK_THROWS_AS(gunzip(std::span<const std::byte>{}), std::runtime_error);
    CHECK(gunzip(gzip_fixture("")) == "");
}

TEST_CASE("PVS base64 requires exact bounded decoded length and valid padding")
{
    const std::vector<unsigned char> first{1};
    const std::vector<unsigned char> second{1, 2};
    const std::vector<unsigned char> third{1, 2, 3};
    CHECK(decode_bits("AQ==", 1) == first);
    CHECK(decode_bits("AQ", 1) == first);
    CHECK(decode_bits("AQI=", 2) == second);
    CHECK(decode_bits("AQI", 2) == second);
    CHECK(decode_bits("AQID", 3) == third);
    CHECK(decode_bits("", 0).empty());
    CHECK_THROWS_AS(decode_bits("AQID", 1), std::runtime_error);
    CHECK_THROWS_AS(decode_bits("AQ==junk", 1), std::runtime_error);
    CHECK_THROWS_AS(decode_bits("AQ=", 1), std::runtime_error);
    CHECK_THROWS_AS(decode_bits("!Q==", 1), std::runtime_error);
    CHECK_THROWS_AS(decode_bits("AR==", 1), std::runtime_error);
    CHECK_THROWS_AS(decode_bits("", max_mask_bytes + 1), std::runtime_error);
    CHECK_THROWS_AS(decode_bits("", std::numeric_limits<std::size_t>::max()), std::runtime_error);
    CHECK_THROWS_AS(decode_bits(std::string(70000, 'A'), 1), std::runtime_error);
}

TEST_CASE("PVS file reader checks size before reading")
{
    const auto path = std::filesystem::temp_directory_path() /
        ("aimval-pvs-limit-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Remove {
        std::filesystem::path path;
        ~Remove() { std::error_code ec; std::filesystem::remove(path, ec); }
    } remove{path};
    {
        std::ofstream out(path, std::ios::binary);
        REQUIRE(out.good());
        out.write("abc", 3);
    }
    CHECK_NOTHROW(check_file_size(path, 3));
    CHECK_THROWS_AS(check_file_size(path, 2), std::runtime_error);
    CHECK(read_bounded(path, 3).size() == 3);
    CHECK_THROWS_AS(read_bounded(path, 2), std::runtime_error);
}

TEST_CASE("PVS cell coordinates reject malformed or overflowing neighbor origins")
{
    const std::array<int, 3> expected{-4, 0, 17};
    CHECK(cell_coords("-4,0,17") == expected);
    CHECK_THROWS_AS(cell_coords("2147483647,0,0"), std::runtime_error);
    CHECK_THROWS_AS(cell_coords("-2147483649,0,0"), std::runtime_error);
    CHECK_THROWS_AS(cell_coords("0,0,0junk"), std::runtime_error);
    CHECK_THROWS_AS(cell_coords("0,0"), std::runtime_error);
    CHECK_THROWS_AS(cell_coords("0,0,0,1"), std::runtime_error);
}

} // namespace
