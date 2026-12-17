#pragma once

// Duel lobby chat as the client keeps it. The lobby service sends the `chat` lines newer than the
// `chatSince` cursor in every party response; absorb() moves them out of the response (so the
// lobby state compare stays about the lobby) into one log per lobby code.

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aimval {

struct LobbyChatLine {
    int id{};
    std::string name;
    int color{};
    std::string text;
    bool you{};
    std::chrono::steady_clock::time_point at{}; // When this client received it.
};

class LobbyChat {
public:
    static constexpr std::size_t max_lines = 40;

    struct Added {
        std::size_t lines{};  // new lines of any author
        std::size_t others{}; // new lines from other players
    };

    // Takes the `chat` array out of a party response. A response for another lobby code starts a
    // fresh log. Lines at or below the cursor are ignored, so a repeated response adds nothing.
    Added absorb(nlohmann::json& response)
    {
        Added added;
        if (!response.is_object()) return added;
        if (const auto code = response.find("code"); code != response.end() && code->is_string()) {
            if (code->get_ref<const std::string&>() != code_) {
                reset();
                code_ = code->get<std::string>();
            }
        }
        max_length_ = number(response, "chatMax");
        const auto node = response.find("chat");
        if (node == response.end()) return added;
        const auto chat = std::move(*node);
        response.erase(node);
        if (!chat.is_array()) return added;
        for (const auto& item : chat) {
            if (!item.is_object()) continue;
            const int id = number(item, "id");
            if (id <= cursor_) continue;
            cursor_ = id;
            lines_.push_back({id, text(item, "name"), number(item, "color"), text(item, "text"),
                              item.contains("you") && item.at("you") == true,
                              std::chrono::steady_clock::now()});
            ++added.lines;
            if (!lines_.back().you) ++added.others;
        }
        if (lines_.size() > max_lines) {
            lines_.erase(lines_.begin(),
                         lines_.end() - static_cast<std::ptrdiff_t>(max_lines));
        }
        return added;
    }

    void reset()
    {
        code_.clear();
        lines_.clear();
        cursor_ = 0;
        max_length_ = 0;
    }

    // The newest line id seen; sent as `chatSince` so the service skips what the client has.
    [[nodiscard]] int cursor() const noexcept { return cursor_; }
    // Longest message the lobby accepts, zero when the service has no chat.
    [[nodiscard]] int max_length() const noexcept { return max_length_; }
    [[nodiscard]] bool supported() const noexcept { return max_length_ > 0; }
    [[nodiscard]] const std::vector<LobbyChatLine>& lines() const noexcept { return lines_; }
    [[nodiscard]] std::string_view code() const noexcept { return code_; }

private:
    // Service data is untrusted, so a field of the wrong type reads as empty.
    static int number(const nlohmann::json& object, const char* key)
    {
        const auto it = object.find(key);
        return it != object.end() && it->is_number_integer() ? it->get<int>() : 0;
    }
    static std::string text(const nlohmann::json& object, const char* key)
    {
        const auto it = object.find(key);
        return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
    }

    std::string code_;
    std::vector<LobbyChatLine> lines_;
    int cursor_{};
    int max_length_{};
};

// Applies one WM_CHAR UTF-16 unit to UTF-8 text: 8 (Backspace) removes the last code point,
// other control units are ignored, and text stops growing at limit code points. A high
// surrogate waits in pending for its low half.
inline void type_chat_unit(std::string& text, char16_t& pending, std::uintptr_t unit, int limit)
{
    if (unit == 8) {
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
            text.pop_back();
        if (!text.empty()) text.pop_back();
        return;
    }
    if (unit < 0x20 || unit == 0x7F || unit > 0xFFFF) return;
    auto code = static_cast<char32_t>(unit);
    if (unit >= 0xD800 && unit <= 0xDBFF) {
        pending = static_cast<char16_t>(unit);
        return;
    }
    if (unit >= 0xDC00 && unit <= 0xDFFF) {
        if (!pending) return;
        code = 0x10000 + ((static_cast<char32_t>(pending) - 0xD800) << 10) + (code - 0xDC00);
        pending = 0;
    }
    const auto points = std::ranges::count_if(text,
        [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; });
    if (points >= limit) return;
    const auto put = [&](char32_t byte) { text += static_cast<char>(byte); };
    if (code < 0x80) {
        put(code);
    } else if (code < 0x800) {
        put(0xC0 | code >> 6);
        put(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        put(0xE0 | code >> 12);
        put(0x80 | (code >> 6 & 0x3F));
        put(0x80 | (code & 0x3F));
    } else {
        put(0xF0 | code >> 18);
        put(0x80 | (code >> 12 & 0x3F));
        put(0x80 | (code >> 6 & 0x3F));
        put(0x80 | (code & 0x3F));
    }
}

} // namespace aimval
