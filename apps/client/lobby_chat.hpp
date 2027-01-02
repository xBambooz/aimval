#pragma once

#include "name_gradient.hpp"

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
#include <unordered_set>
#include <utility>

namespace aimval {

inline bool moderation_staff(const nlohmann::json& reply)
{
    const auto role = reply.find("role");
    return role != reply.end() && (*role == "moderator" || *role == "admin" || *role == "owner");
}

// Arena seats change between fights. Hosted rooms also confirm the displayed seat.
inline std::string moderation_target(const nlohmann::json& reply, std::uint64_t session, int seat)
{
    const auto players = reply.find("players");
    if (!session || players == reply.end() || !players->is_array()) return {};
    const auto session_id = std::to_string(session);
    std::string result;
    for (const auto& player : *players) {
        if (!player.is_object() || !player.contains("self") || player["self"] != false) continue;
        if (!player.contains("session") || player["session"] != session_id) continue;
        if (seat >= 0 && (!player.contains("seat") || player["seat"] != seat)) return {};
        if (!result.empty() || !player.contains("id") || !player["id"].is_string()) return {};
        result = player["id"].get<std::string>();
        if (result.empty()) return {};
    }
    return result;
}

struct LobbyChatLine {
    int id{};
    std::string name;
    int color{};
    std::string text;
    bool you{};
    std::chrono::steady_clock::time_point at{};
    std::string sender{};
    std::uint32_t name_rgb{};
    std::string source, to, to_id, reply_name, reply_text, duel_code, server_code, server_label;
    bool notice{}, warning{};
    std::chrono::steady_clock::time_point duel_until{}, received{};
};

class LobbyChat {
public:
    static constexpr std::size_t max_lines = 200;

    struct Added {
        std::size_t lines{};  // new lines of any author
        bool history{};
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
                const bool empty_live_match = code_.empty() && connected_;
                reset();
                code_ = code->get<std::string>();
                connected_ = empty_live_match;
            }
        }
        gradients_ = read_name_gradients(response, "chatNameStyles", "chatNameMotion");
        max_length_ = number(response, "chatMax");
        const auto node = response.find("chat");
        if (node == response.end()) {
            if (max_length_ > 0) connected_ = true;
            return added;
        }
        const auto chat = std::move(*node);
        response.erase(node);
        if (!chat.is_array()) return added;
        added.history = !std::exchange(connected_, true);
        const auto now = std::chrono::steady_clock::now();
        for (const auto& item : chat) {
            if (!item.is_object()) continue;
            const int id = number(item, "id");
            if (id <= cursor_) continue;
            cursor_ = id;
            const auto sender = text(item, "sender");
            if (muted(sender)) continue;
            const auto rgb = static_cast<std::uint32_t>(number(item, "nameRgb"));
            lines_.push_back({id, text(item, "name"), number(item, "color"), text(item, "text"),
                              item.contains("you") && item.at("you") == true,
                              now - std::chrono::milliseconds(std::max(0, number(item, "age"))), sender,
                              readable_chat_color(rgb) ? rgb : default_chat_color(sender)});
            auto& line = lines_.back();
            line.received = added.history ? line.at : now;
            line.source = text(item, "source");
            line.to = text(item, "to");
            line.to_id = text(item, "toId");
            line.notice = line.name == "Server" && line.sender.empty();
            if (const auto server = item.find("server"); server != item.end() && server->is_object()) {
                line.server_code = text(*server, "code");
                line.server_label = text(*server, "label");
            }
            line.warning = line.notice && ((item.contains("warning") && item["warning"] == true) ||
                line.text.starts_with("Private moderator warning:") ||
                line.text.starts_with("Chat muted on this server") ||
                line.text.starts_with("Your command-issued chat mute"));
            if (const auto reply = item.find("reply"); reply != item.end() && reply->is_object()) {
                line.reply_name = text(*reply, "name");
                line.reply_text = text(*reply, "text");
            }
            if (const auto duel = item.find("duel"); duel != item.end() && duel->is_object()) {
                line.duel_code = text(*duel, "code");
                line.duel_until = now + std::chrono::seconds(std::clamp(number(*duel, "seconds"), 0, 300));
            }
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
        disconnected();
        muted_.clear();
        code_.clear();
        lines_.clear();
        cursor_ = 0;
        max_length_ = 0;
    }

    void disconnected() { connected_ = false; gradients_.clear(); }

    [[nodiscard]] NameGradient gradient(std::string_view sender) const
    {
        const auto it = gradients_.find(sender);
        return it == gradients_.end() ? NameGradient{} : it->second;
    }

    bool muted(const std::string& sender) const { return muted_.contains(sender); }

    void toggle_mute(const std::string& sender)
    {
        if (sender.empty() || muted_.erase(sender)) return;
        muted_.insert(sender);
        std::erase_if(lines_, [&](const auto& line) { return line.sender == sender; });
    }

    // The newest line id seen; sent as `chatSince` so the service skips what the client has.
    [[nodiscard]] int cursor() const noexcept { return cursor_; }
    // Longest message the lobby accepts, zero when the service has no chat.
    [[nodiscard]] int max_length() const noexcept { return max_length_; }
    [[nodiscard]] bool supported() const noexcept { return max_length_ > 0; }
    [[nodiscard]] const std::vector<LobbyChatLine>& lines() const noexcept { return lines_; }
    [[nodiscard]] std::string_view code() const noexcept { return code_; }

private:
    std::unordered_set<std::string> muted_;
    NameGradients gradients_;
    // Service data is untrusted, so a field of the wrong type reads as empty.
    static int number(const nlohmann::json& object, const char* key)
    {
        const auto it = object.find(key);
        if (it == object.end() || !it->is_number_integer()) return 0;
        if (it->is_number_unsigned())
            return std::in_range<int>(it->get<std::uint64_t>()) ? it->get<int>() : 0;
        return std::in_range<int>(it->get<std::int64_t>()) ? it->get<int>() : 0;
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
    bool connected_{};
};

// Applies one WM_CHAR UTF-16 unit to UTF-8 text: 8 (Backspace) removes the last code point,
// other control units are ignored, and text stops growing at limit code points. A high
// surrogate waits in pending for its low half.
inline bool utf8_continuation(char byte)
{
    return (static_cast<unsigned char>(byte) & 0xC0) == 0x80;
}

inline void type_chat_unit(std::string& text, std::size_t& caret, char16_t& pending,
                           std::uintptr_t unit, int limit)
{
    if (unit < 0xDC00 || unit > 0xDFFF) pending = 0;
    if (unit == 8) {
        if (!caret) return;
        auto start = caret - 1;
        while (start && utf8_continuation(text[start])) --start;
        text.erase(start, caret - start);
        caret = start;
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
    const auto points = std::ranges::count_if(text, [](char c) { return !utf8_continuation(c); });
    if (points >= limit) return;
    char bytes[4];
    std::size_t count = 0;
    const auto put = [&](char32_t byte) { bytes[count++] = static_cast<char>(byte); };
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
    text.insert(caret, bytes, count);
    caret += count;
}

inline void type_chat_unit(std::string& text, char16_t& pending, std::uintptr_t unit, int limit)
{
    auto caret = text.size();
    type_chat_unit(text, caret, pending, unit, limit);
}

} // namespace aimval
