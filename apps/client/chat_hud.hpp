#pragma once

#include "match_chat_settings.hpp"
#include "chat_logic.hpp"
#include "match_chat_emoji.hpp"

struct ImDrawList;

namespace aimval {

enum class ChatAction {
    none, settings, group, option, swatch, default_color, keep_visible, tab, people, person,
    message, reply, copy, quiet, block, report, join, server, retry, scroll, newest, find, expand,
    supporter_link, gradient_panel, gradient_preset, gradient_point, gradient_wheel, gradient_save, gradient_clear,
    gradient_animate, gradient_speed, gradient_scale, gradient_direction, gradient_reset
};

struct ChatHit {
    ChatRect rect;
    ChatAction action{};
    int value{};
    int id{};
    MatchChatScope scope{};
    std::string sender, name, text;
    bool discord{};
};

struct ChatLiveServer {
    std::string code, label;
    bool closed{}, joinable{};
};

enum class ChatJoin { closed, full, current, confirm, join };

inline std::size_t chat_server_label_position(std::string_view text, std::string_view label, std::string_view code)
{
    if (label.empty() || code.empty()) return text.npos;
    const auto first = text.find(label);
    if (first == text.npos || text.find(label, first + label.size()) != text.npos) return text.npos;
    return first;
}

inline ChatJoin chat_join_decision(const ChatLiveServer* server, std::string_view current,
                                   bool online, bool confirmed)
{
    if (!server || server->closed) return ChatJoin::closed;
    if (server->code == current) return ChatJoin::current;
    if (!server->joinable) return ChatJoin::full;
    if (online && !confirmed) return ChatJoin::confirm;
    return ChatJoin::join;
}

struct ChatInputState {
    int wheel{}, pages{}, jump{}, find{}, drag_revision{};
    bool oldest{}, dragging{};
    float drag{};
};

class I18nCatalog;

struct ChatHudView {
    const I18nCatalog* locale{};
    ChatSettings settings;
    ChatFeatures features;
    std::vector<ChatPerson> people;
    std::vector<ChatLiveServer> servers;
    ChatInputState input;
    ChatHit selected;
    std::array<int, 3> unread{};
    std::string own_name, find, confirm_join, current_server, failed, recipient;
    ChatGroup group{};
    NameGradient gradient{}, gradient_draft{};
    std::string gradient_error;
    int gradient_point{};
    bool supporter{}, gradient_open{}, gradient_saving{};
    int tab{-1}, limit{500}, people_scroll{}, generation{};
    float pointer_x{-1}, pointer_y{-1};
    bool people_open{}, round_live{}, report_confirm{}, blocked{}, quiet{}, online{}, select_all{};
};

struct ChatHudLayout {
    ChatRect box, scroll_thumb, scroll_history;
    std::vector<ChatHit> hits;
    int page{};
};

struct ChatRowKey {
    MatchChatScope scope{};
    int id{};
    int row{};
    bool operator==(const ChatRowKey&) const = default;
};

struct ChatRenderState {
    ChatHudLayout layout;
    ChatInputState input;
    std::optional<ChatRowKey> anchor;
    std::optional<ChatRowKey> match;
    std::optional<ChatRowKey> newest_at_scroll;
    int tab{-1}, generation{};
    bool open{};
};

struct IngameHudData;

float draw_chat(ImDrawList& dl, ImFont& font, ImFont& history_font, const ChatEmojiGlyphs& glyphs,
                const IngameHudData& data, float width, float height, float scale, float min_top,
                ChatRenderState& state, double now = 0.);

} // namespace aimval
