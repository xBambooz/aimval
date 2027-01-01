#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace av::workshop {
inline constexpr std::size_t expanded_limit = 64 * 1024 * 1024;
std::string encode_run(std::string_view json);
std::string decode_run(std::string_view encoded);
}
