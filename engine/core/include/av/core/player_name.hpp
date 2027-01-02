#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace av {

inline constexpr std::size_t max_player_name_characters = 24;
inline constexpr std::size_t max_player_name_bytes = max_player_name_characters * 4;

// Consumes a Unicode scalar and rejects non-shortest encodings, surrogates and bytes beyond U+10FFFF.
inline bool read_player_name_scalar(std::string_view& text, char32_t& scalar)
{
    if (text.empty()) return false;
    const auto first = static_cast<unsigned char>(text.front());
    unsigned width = 1;
    scalar = first;
    if (first >= 0x80) {
        if (first >= 0xc2 && first <= 0xdf) width = 2;
        else if (first >= 0xe0 && first <= 0xef) width = 3;
        else if (first >= 0xf0 && first <= 0xf4) width = 4;
        else return false;
        if (text.size() < width) return false;
        scalar = first & (0x7f >> width);
        for (unsigned i = 1; i < width; ++i) {
            const auto byte = static_cast<unsigned char>(text[i]);
            if ((byte & 0xc0) != 0x80) return false;
            scalar = (scalar << 6) | (byte & 0x3f);
        }
        constexpr char32_t minimum[]{0, 0, 0x80, 0x800, 0x10000};
        if (scalar < minimum[width] || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff))
            return false;
    }
    text.remove_prefix(width);
    return true;
}

inline bool hidden_player_name_scalar(char32_t c)
{
    return c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0xad || c == 0x34f || c == 0x61c
        || c == 0x115f || c == 0x1160 || c == 0x17b4 || c == 0x17b5 || (c >= 0x180b && c <= 0x180f)
        || (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e)
        || (c >= 0x2060 && c <= 0x206f) || c == 0x3164 || c == 0xffa0
        || (c >= 0xfe00 && c <= 0xfe0f) || c == 0xfeff || (c >= 0xfff9 && c <= 0xfffb)
        || (c >= 0x1d173 && c <= 0x1d17a) || (c >= 0xe0000 && c <= 0xe01ef);
}

inline bool valid_player_name(std::string_view name)
{
    if (name.empty() || name.size() > max_player_name_bytes) return false;
    std::size_t count = 0;
    bool visible = false;
    while (!name.empty()) {
        char32_t c{};
        if (!read_player_name_scalar(name, c) || hidden_player_name_scalar(c)
            || ++count > max_player_name_characters) return false;
        visible |= c != U' ';
    }
    return visible;
}

inline std::string player_name_for_wire(std::string_view name)
{
    std::string cleaned;
    while (!name.empty()) {
        const auto before = name;
        char32_t c{};
        if (!read_player_name_scalar(name, c)) return {};
        if (!hidden_player_name_scalar(c)) cleaned.append(before.substr(0, before.size() - name.size()));
        if (cleaned.size() > max_player_name_bytes) return {};
    }
    const auto start = cleaned.find_first_not_of(' ');
    if (start == std::string::npos) return {};
    const auto end = cleaned.find_last_not_of(' ');
    cleaned = cleaned.substr(start, end - start + 1);
    return valid_player_name(cleaned) ? cleaned : std::string{};
}

inline std::size_t player_name_prefix(std::string_view name, std::size_t max_bytes)
{
    const auto length = name.size();
    while (!name.empty()) {
        const auto before = name.size();
        char32_t c{};
        if (!read_player_name_scalar(name, c) || length - name.size() > max_bytes)
            return length - before;
    }
    return length;
}

} // namespace av
