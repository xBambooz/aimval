#pragma once
#include <string>
#include <string_view>

namespace av::workshop {
std::string encode_run(std::string_view json);
std::string decode_run(std::string_view encoded);
}
