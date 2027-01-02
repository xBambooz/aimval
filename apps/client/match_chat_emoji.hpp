#pragma once

#include <array>
#include <bitset>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

struct ImFont;
struct ImFontAtlas;

namespace aimval {

inline constexpr std::array chat_emoji_codepoints{
    0x1F600, 0x1F602, 0x1F622, 0x2764, 0x1F91D,
    0x1F44D, 0x1F44E, 0x1F525, 0x1F389, 0x1F44B,
};
using ChatEmojiGlyphs = std::bitset<chat_emoji_codepoints.size()>;

// ImGui's 16-bit font atlas uses a private slot for each rasterized emoji.
inline constexpr unsigned chat_emoji_slot = 0xE000;
static_assert(chat_emoji_codepoints.size() <= 64);

inline void append_chat_literal(std::string& display, std::string_view literal)
{
    for (std::size_t i = 0; i < literal.size(); ++i) {
        // Raw private-use characters must never address the emoji slots.
        if (i + 2 < literal.size() && literal.substr(i).starts_with("\xEE\x80") &&
            static_cast<unsigned char>(literal[i + 2]) >= 0x80 &&
            static_cast<unsigned char>(literal[i + 2]) < 0x80 + chat_emoji_codepoints.size()) {
            display += "\xEF\xBF\xBD";
            i += 2;
        } else {
            display += literal[i];
        }
    }
}

inline void append_chat_display(std::string& display, std::string_view input,
                                const ChatEmojiGlyphs& glyphs)
{
    if (glyphs.none()) {
        display += input;
        return;
    }
    constexpr std::string_view whitespace = " \t\r\n\f\v";
    constexpr std::array shortcodes{
        std::pair{":happy:", 0u}, std::pair{":smile:", 0u},
        std::pair{":laugh:", 1u}, std::pair{":joy:", 1u},
        std::pair{":sad:", 2u}, std::pair{":cry:", 2u},
        std::pair{":heart:", 3u}, std::pair{":gg:", 4u},
        std::pair{":thumbsup:", 5u}, std::pair{":thumbsdown:", 6u},
        std::pair{":fire:", 7u}, std::pair{":party:", 8u}, std::pair{":wave:", 9u},
    };
    while (!input.empty()) {
        const auto start = input.find_first_not_of(whitespace);
        display += input.substr(0, start);
        if (start == std::string_view::npos) break;
        input.remove_prefix(start);
        const auto word = input.substr(0, input.find_first_of(whitespace));
        input.remove_prefix(word.size());

        // Match a whole whitespace-delimited word, optionally surrounded by
        // prose punctuation. URLs, addresses, markup and malformed tags stay literal.
        const auto first = word.find_first_not_of("([{");
        const auto last = word.find_last_not_of(")]}!?,.;");
        const auto token = last != std::string_view::npos && first <= last
            ? word.substr(first, last - first + 1) : std::string_view{};
        bool replaced = false;
        if (token.size() >= 4 && token.size() <= 12 && token.front() == ':' && token.back() == ':') {
            for (const auto& [shortcode, slot] : shortcodes) {
                if (token != shortcode || !glyphs.test(slot)) continue;
                display += word.substr(0, first);
                display += "\xEE\x80";
                display += static_cast<char>(0x80 + slot);
                display += word.substr(last + 1);
                replaced = true;
                break;
            }
        }
        if (!replaced) append_chat_literal(display, word);
    }
}

[[nodiscard]] ChatEmojiGlyphs build_chat_emoji_atlas(ImFontAtlas& atlas, ImFont& font,
    float size, const std::filesystem::path& emoji_font, ImFont* name_font = nullptr);

} // namespace aimval
