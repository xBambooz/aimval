#pragma once

#include <string_view>

namespace aimval {

inline constexpr char kofi_action[] = "open-kofi";
inline constexpr wchar_t kofi_url[] = L"https://ko-fi.com/bambooz";

inline constexpr const wchar_t* title_bar_link(std::string_view action)
{
    if (action == kofi_action) return kofi_url;
    return nullptr;
}

}
