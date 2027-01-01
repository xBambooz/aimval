#pragma once

#include <av/platform/window.hpp>
#include "lobby_chat.hpp"
#include <string>

namespace aimval {

enum class MatchChatScope { match, global, private_chat };
enum class MatchChatKey { none, open_match, open_global, send, cancel };

struct MatchChatMessage {
    MatchChatScope scope{};
    std::string text;
    std::uint32_t name_rgb{};
    std::string target;
    int reply_to{};
    std::string operation;
    std::string draft;
    MatchChatScope draft_scope{};
};

struct MatchChatEditor {
    std::string text;
    std::size_t caret{};
    char16_t pending{};
    bool selected{};

    void replace(std::string value)
    {
        *this = {};
        text = std::move(value);
        caret = text.size();
    }

    void type(std::uintptr_t unit)
    {
        // WM_KEYDOWN handles Backspace, including its Ctrl variant.
        if (selected && unit >= 0x20 && unit != 0x7F) replace({});
        if (unit != VK_BACK) type_chat_unit(text, caret, pending, unit, 500);
    }

    void edit(std::uintptr_t key, bool ctrl)
    {
        if (ctrl && key == 'A') {
            selected = true;
            return;
        }
        if (selected && (key == VK_DELETE || key == VK_BACK)) {
            replace({});
            return;
        }
        const auto previous = [this](std::size_t at) {
            if (at) while (--at && utf8_continuation(text[at])) {}
            return at;
        };
        const auto next = [this](std::size_t at) {
            if (at < text.size()) while (++at < text.size() && utf8_continuation(text[at])) {}
            return at;
        };
        const auto space = [&](std::size_t at) {
            const std::string_view text_view{text};
            const auto glyph = text_view.substr(at, next(at) - at);
            return glyph == " " || glyph == "\xC2\xA0" || glyph == "\xE3\x80\x80" ||
                (glyph.size() == 3 && glyph.starts_with("\xE2\x80") &&
                 static_cast<unsigned char>(glyph[2]) >= 0x80 &&
                 static_cast<unsigned char>(glyph[2]) <= 0x8A);
        };
        const auto left = [&] {
            if (!ctrl) return previous(caret);
            auto at = caret;
            while (at && space(previous(at))) at = previous(at);
            while (at && !space(previous(at))) at = previous(at);
            return at;
        };
        const auto right = [&] {
            if (!ctrl) return next(caret);
            auto at = caret;
            while (at < text.size() && !space(at)) at = next(at);
            while (at < text.size() && space(at)) at = next(at);
            return at;
        };
        switch (key) {
        case VK_LEFT: caret = left(); break;
        case VK_RIGHT: caret = right(); break;
        case VK_HOME: caret = 0; break;
        case VK_END: caret = text.size(); break;
        case VK_BACK: {
            const auto start = left();
            text.erase(start, caret - start);
            caret = start;
            break;
        }
        case VK_DELETE: text.erase(caret, right() - caret); break;
        default: return;
        }
        pending = 0;
        selected = false;
    }
};

[[nodiscard]] constexpr MatchChatKey match_chat_key(
    unsigned message, WPARAM key, LPARAM flags, bool open, bool enabled, bool shift, bool match_available)
{
    if (message != WM_KEYDOWN || (flags & (1L << 30))) return MatchChatKey::none;
    if (key == VK_RETURN) {
        if (open) return MatchChatKey::send;
        if (enabled && shift) return MatchChatKey::open_global;
        if (enabled && match_available) return MatchChatKey::open_match;
    }
    if (key == VK_ESCAPE && open) return MatchChatKey::cancel;
    return MatchChatKey::none;
}

} // namespace aimval
