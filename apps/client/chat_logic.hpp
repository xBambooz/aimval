#pragma once

#include "match_chat_input.hpp"
#include "../../game/services/chat_settings.hpp"

#include <cctype>
#include <ctime>
#include <format>

namespace aimval {

enum class ChatCommandKind { text, whisper, reply, global, match, block, unblock, find, duel, clear, help, unknown };

struct ChatCommand {
    ChatCommandKind kind{};
    std::string_view target, text;
};

inline std::string_view chat_trim(std::string_view text)
{
    const auto start = text.find_first_not_of(" \t");
    if (start == text.npos) return {};
    return text.substr(start, text.find_last_not_of(" \t") - start + 1);
}

inline ChatCommand parse_chat_command(std::string_view text)
{
    text = chat_trim(text);
    if (!text.starts_with('/')) return {ChatCommandKind::text, {}, text};
    const auto split = text.find_first_of(" \t");
    const auto word = text.substr(1, split == text.npos ? split : split - 1);
    auto args = split == text.npos ? std::string_view{} : chat_trim(text.substr(split));
    using Kind = ChatCommandKind;
    constexpr std::pair<std::string_view, Kind> commands[]{
        {"w", Kind::whisper}, {"msg", Kind::whisper}, {"r", Kind::reply}, {"g", Kind::global},
        {"m", Kind::match}, {"block", Kind::block}, {"unblock", Kind::unblock}, {"find", Kind::find},
        {"duel", Kind::duel}, {"clear", Kind::clear}, {"help", Kind::help}
    };
    const auto command = std::ranges::find(commands, word, &std::pair<std::string_view, Kind>::first);
    if (command == std::end(commands)) return {Kind::unknown, {}, text};
    const auto kind = command->second;
    if (kind != Kind::whisper && kind != Kind::block && kind != Kind::unblock) return {kind, {}, args};
    if (args.empty()) return {kind, {}, {}};
    const bool quoted = args.starts_with('"');
    if (quoted) args.remove_prefix(1);
    const auto end = args.find_first_of(quoted ? "\"" : " \t");
    if (quoted && end == args.npos) return {kind, {}, {}};
    return {kind, args.substr(0, end), end == args.npos ? std::string_view{} : chat_trim(args.substr(end + 1))};
}

// Moderator commands belong to the lobby. The mod host reserves these names, so it can never answer them.
// Keep in step with private/mods/moderator-commands.json.
inline bool chat_moderator_command(std::string_view text)
{
    text = chat_trim(text);
    if (!text.starts_with('!')) return false;
    std::string word(text.substr(1, text.find_first_of(" \t") - 1));
    for (char& c : word) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    constexpr std::string_view names[]{
        "help", "commands", "maps", "map", "restart", "rr", "nextmap", "skip", "swap", "mode",
        "players", "status", "rotation", "tp", "bot", "kick", "warn", "mute", "unmute"
    };
    return std::ranges::find(names, std::string_view(word)) != std::end(names);
}

inline bool chat_mod_host_command(ChatCommandKind kind, std::string_view text)
{
    return kind == ChatCommandKind::unknown ||
        (kind == ChatCommandKind::text && text.starts_with('!') && !chat_moderator_command(text));
}

inline bool chat_contains(std::string_view text, std::string_view needle, bool whole = false)
{
    if (needle.empty()) return false;
    const auto unicode = [](unsigned char c) { return c >= 128; };
    if (std::ranges::any_of(text, unicode) || std::ranges::any_of(needle, unicode)) {
        const auto widen = [](std::string_view utf8) {
            const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                                 static_cast<int>(utf8.size()), nullptr, 0);
            std::wstring wide(size, L'\0');
            if (size) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                          static_cast<int>(utf8.size()), wide.data(), size);
            return wide;
        };
        const auto wide = widen(text);
        const auto term = widen(needle);
        if (term.empty() || term.size() > wide.size()) return false;
        const auto word = [](wchar_t c) {
            WORD kind{};
            GetStringTypeW(CT_CTYPE1, &c, 1, &kind);
            return (kind & (C1_ALPHA | C1_DIGIT)) != 0 || c == L'_';
        };
        for (std::size_t i = 0; i <= wide.size() - term.size(); ++i) {
            if (whole && ((i && word(wide[i - 1])) ||
                (i + term.size() < wide.size() && word(wide[i + term.size()])))) continue;
            const int length = static_cast<int>(term.size());
            if (CompareStringOrdinal(wide.data() + i, length, term.data(), length, TRUE) == CSTR_EQUAL)
                return true;
        }
        return false;
    }
    if (needle.size() > text.size()) return false;
    const auto byte = [](char c) { return static_cast<unsigned char>(c); };
    const auto word = [&](char c) { return std::isalnum(byte(c)) || c == '_' || byte(c) >= 128; };
    for (std::size_t i = 0; i <= text.size() - needle.size(); ++i) {
        if (whole && ((i && word(text[i - 1])) ||
            (i + needle.size() < text.size() && word(text[i + needle.size()])))) continue;
        if (std::ranges::equal(text.substr(i, needle.size()), needle, [&](char a, char b) {
            return std::tolower(byte(a)) == std::tolower(byte(b));
        })) return true;
    }
    return false;
}

inline bool chat_channel_visible(const ChatSettings& settings, MatchChatScope scope, bool live)
{
    if (live && (settings.focus == 2 || (settings.focus == 1 && scope == MatchChatScope::global))) return false;
    switch (scope) {
    case MatchChatScope::global: return settings.show_global;
    case MatchChatScope::match: return settings.show_match;
    case MatchChatScope::private_chat: return settings.show_private;
    }
    return false;
}

inline bool chat_filtered(const ChatSettings& settings, std::string_view text)
{
    return std::ranges::any_of(settings.filters, [&](const auto& word) { return chat_contains(text, word); });
}

inline bool chat_mentioned(const ChatSettings& settings, std::string_view text, std::string_view name)
{
    return (settings.mentions && chat_contains(text, name, true)) ||
        std::ranges::any_of(settings.watch, [&](const auto& word) {
            return chat_contains(text, word, !settings.watch_substring);
        });
}

enum class ChatVisibility { hidden, normal, filtered, duel };

inline ChatVisibility chat_visibility(const ChatSettings& settings, MatchChatScope scope,
                                      const LobbyChatLine& line, bool open, bool live, bool quiet)
{
    if (line.warning) return ChatVisibility::normal;
    if (!open && settings.hide_all) return ChatVisibility::hidden;
    if (!chat_channel_visible(settings, scope, live) || chat_blocked(settings, line.sender) || quiet)
        return ChatVisibility::hidden;
    if (line.notice) return settings.show_server ? ChatVisibility::normal : ChatVisibility::hidden;
    if (chat_filtered(settings, line.text))
        return settings.filter_mode ? ChatVisibility::hidden : ChatVisibility::filtered;
    if (!line.duel_code.empty() && settings.duel_posts)
        return settings.duel_posts == 2 ? ChatVisibility::hidden : ChatVisibility::duel;
    return ChatVisibility::normal;
}

inline bool chat_notify(const ChatSettings& settings, MatchChatScope scope, const LobbyChatLine& line,
                        std::string_view name, bool history, bool live, bool quiet)
{
    if (!settings.sound || !settings.volume || history || line.you || line.notice || line.warning ||
        chat_visibility(settings, scope, line, false, live, quiet) != ChatVisibility::normal) return false;
    if (settings.sound_mention && chat_mentioned(settings, line.text, name)) return true;
    if (scope == MatchChatScope::private_chat) return settings.sound_private;
    return scope == MatchChatScope::global ? settings.sound_global : settings.sound_match;
}

inline std::string chat_time_label(std::time_t age)
{
    const auto timestamp = std::time(nullptr) - age;
    std::tm local{};
    if (localtime_s(&local, &timestamp) != 0) return {};
    return std::format("{:02}:{:02}", local.tm_hour, local.tm_min);
}

inline std::string_view chat_display_name(const LobbyChatLine& line)
{
    constexpr std::string_view tag = "[Discord] ";
    if (line.source == "discord" && line.name.starts_with(tag)) return std::string_view(line.name).substr(tag.size());
    return line.name;
}

template<class Tag>
constexpr bool chat_session_ended(const std::pair<Tag, std::uint64_t>& before,
                                  const std::pair<Tag, std::uint64_t>& after, bool online)
{
    return before.first != after.first || (!online && before != after);
}

struct ChatPerson {
    std::string id, name;
    bool dm{};
    std::uint32_t name_rgb{};
};

inline const ChatPerson* chat_find_person(std::string_view name, const std::vector<ChatPerson>& people)
{
    if (name.empty()) return nullptr;
    const ChatPerson* found = nullptr;
    for (const auto& player : people) {
        if (name.size() != player.name.size() || !chat_contains(player.name, name)) continue;
        if (found) return nullptr;
        found = &player;
    }
    return found;
}

struct ChatFeatures {
    bool private_chat{}, reply{}, report{}, duel{};
};

inline std::string_view resolve_private_chat(MatchChatMessage& message, ChatCommand command,
    bool supported, const std::vector<ChatPerson>& people, std::string_view recipient, std::string_view last_sender)
{
    using Kind = ChatCommandKind;
    if (!supported) return "Not available on this server yet";
    if (command.kind == Kind::whisper) {
        if (command.target.empty() || command.text.empty()) return "Use /w name message";
        const auto* target = chat_find_person(command.target, people);
        if (!target) return "Player not found";
        if (!target->dm) return "This player is not accepting private messages";
        recipient = target->id;
    } else if (command.kind == Kind::reply) {
        if (last_sender.empty() || command.text.empty()) return "No private conversation to reply to";
        recipient = last_sender;
    }
    if (recipient.empty()) return "Choose a player";
    message.target = recipient;
    message.scope = MatchChatScope::private_chat;
    if (command.kind == Kind::whisper || command.kind == Kind::reply) {
        message.reply_to = 0;
        message.text = std::string(command.text);
    }
    return {};
}

} // namespace aimval
