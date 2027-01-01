#pragma once

#include "chat_logic.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace aimval::home_social {

// Read the lobby's aggregate, not a sum of visible server slots (which can show
// bots, omit private rooms and count capacity instead of actual occupancy).
inline std::optional<std::uint64_t> players_online(const nlohmann::json& reply)
{
    const auto it = reply.find("players");
    if (it == reply.end()) return {};
    if (it->is_number_unsigned()) return it->get<std::uint64_t>();
    if (!it->is_number_integer()) return {};
    const auto count = it->get<std::int64_t>();
    return count < 0 ? std::nullopt : std::optional<std::uint64_t>(count);
}

inline std::string prepare_message(std::string_view draft, int limit)
{
    constexpr std::string_view whitespace = " \t\r\n";
    const auto start = draft.find_first_not_of(whitespace);
    if (limit <= 0 || start == draft.npos) return {};
    auto text = draft.substr(start, draft.find_last_not_of(whitespace) - start + 1);
    if (std::ranges::count_if(text, [](char c) { return !utf8_continuation(c); }) > limit)
        return {};
    return std::string(text);
}

inline void update_unread(std::size_t& unread, const LobbyChat& chat, LobbyChat::Added added,
                          const ChatSettings& settings, MatchChatScope scope, bool active)
{
    if (active || added.history || !chat_channel_visible(settings, scope, false)) {
        unread = 0;
        return;
    }
    const auto& lines = chat.lines();
    const auto first = lines.end() - static_cast<std::ptrdiff_t>(std::min(lines.size(), added.lines));
    unread = std::min<std::size_t>(100, unread + std::count_if(first, lines.end(), [&](const auto& line) {
        return !line.you && !line.notice && !line.warning &&
            chat_visibility(settings, scope, line, true, false, false) == ChatVisibility::normal;
    }));
}

inline std::string_view channel_label(MatchChatScope scope, const LobbyChatLine& line)
{
    return scope == MatchChatScope::private_chat ? "Private" : line.source == "discord" ? "Discord" : "Global";
}

class GlobalFeed {
public:
    void set_open(bool open)
    {
        open_ = open;
        if (open) unread_ = 0;
    }
    void absorb(nlohmann::json& reply, const ChatSettings& settings = {})
    {
        const auto code = reply.find("code");
        if (code == reply.end() || !code->is_string() || code->get_ref<const std::string&>().empty()) {
            available = false;
            return;
        }
        const bool restarted = code->get_ref<const std::string&>() != chat_.code();
        const auto added = chat_.absorb(reply);
        available = !chat_.code().empty() && chat_.supported();
        if (restarted) unread_ = 0;
        else if (available) update_unread(unread_, chat_, added, settings, MatchChatScope::global, open_);
    }
    [[nodiscard]] const LobbyChat& chat() const { return chat_; }
    [[nodiscard]] std::size_t unread() const { return unread_; }

    bool available{};

private:
    LobbyChat chat_;
    std::size_t unread_{};
    bool open_{};
};

}
