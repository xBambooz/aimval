#include "distribution.hpp"
#include <nlohmann/json.hpp>
#include <fstream>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace av::installer {
std::wstring load_dev_access_code(const std::filesystem::path& root) {
    try {
        std::ifstream input(root / L"dev-access.json", std::ios::binary);
        const auto json = nlohmann::json::parse(input);
        const auto code = json.value("code", std::string{});
        if (code.empty() || code.find_first_of("\r\n") != code.npos || code.find('\0') != code.npos)
            return {};
        const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, code.data(),
                                             static_cast<int>(code.size()), nullptr, 0);
        if (!size) return {};
        std::wstring result(size, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, code.data(),
                            static_cast<int>(code.size()), result.data(), size);
        return result;
    } catch (const std::exception&) {
        return {};
    }
}
}
