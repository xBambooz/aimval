#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace aimval {

struct ChatBlocked {
    std::string id, name;
    bool operator==(const ChatBlocked&) const = default;
};

// Every number and switch is an int so one table can drive saving, the settings page and the
// in-game chat box.
struct ChatSettings {
    int hide_all{}, show_global{1}, show_match{1}, show_private{1}, show_server{1}, duel_posts{};
    int seconds{15}, focus{}, fold{5}, timestamps{}, mentions{1}, replies{}, filter_mode{},
        watch_substring{}, counter{1}, keep_failed{1};
    int sound{1}, volume{100}, sound_global{1}, sound_match{1}, sound_private{1}, sound_mention{1};
    int text_size{15}, width{440}, lines{8}, open_lines{14}, opacity{35}, name_colors{1}, animate_names{1};
    int private_from{}, listed{1}, block_after_report{};

    std::vector<ChatBlocked> blocked;
    std::vector<std::string> filters, watch;
    std::array<std::string, 6> presets{"gg", "Nice shot", "Rematch?", "Good luck", "One more?", "Thanks"};
    std::string client; // Random id that keeps a guest's private messages and blocks steady.

    bool operator==(const ChatSettings&) const = default;
};

enum class ChatGroup { channels, messages, sound, look, privacy };
inline constexpr std::array chat_group_names{"Channels", "Messages", "Sound", "Look", "Privacy"};

struct ChatOption {
    const char* key;
    const char* label;
    ChatGroup group;
    int ChatSettings::*value;
    int low{0}, high{1}, step{1};
    const char* suffix{""};
    std::array<const char*, 3> choices{}; // Names for 0, 1 and 2 when set.

    [[nodiscard]] constexpr bool toggle() const { return !choices[0] && low == 0 && high == 1; }
};

inline constexpr auto chat_options = std::to_array<ChatOption>({
    {"hideAll", "Hide all chat", ChatGroup::channels, &ChatSettings::hide_all},
    {"showGlobal", "Global chat", ChatGroup::channels, &ChatSettings::show_global},
    {"showMatch", "Match chat", ChatGroup::channels, &ChatSettings::show_match},
    {"showPrivate", "Private messages", ChatGroup::channels, &ChatSettings::show_private},
    {"showServer", "Server messages", ChatGroup::channels, &ChatSettings::show_server},
    {"duelPosts", "Duel posts", ChatGroup::channels, &ChatSettings::duel_posts, 0, 2, 1, "", {"Show", "Collapse", "Hide"}},
    {"seconds", "Message duration", ChatGroup::messages, &ChatSettings::seconds, 5, 60, 5, " s"},
    {"focus", "Quiet during rounds", ChatGroup::messages, &ChatSettings::focus, 0, 2, 1, "", {"Off", "Global", "All chat"}},
    {"fold", "Fold repeats", ChatGroup::messages, &ChatSettings::fold, 0, 15, 5, " s"},
    {"timestamps", "Timestamps", ChatGroup::messages, &ChatSettings::timestamps},
    {"mentions", "Highlight my name", ChatGroup::messages, &ChatSettings::mentions},
    {"replies", "Reply preview", ChatGroup::messages, &ChatSettings::replies, 0, 2, 1, "", {"Message", "Name", "Off"}},
    {"filterMode", "Filtered words", ChatGroup::messages, &ChatSettings::filter_mode, 0, 1, 1, "", {"Collapse", "Hide"}},
    {"watchSubstring", "Match part of a word", ChatGroup::messages, &ChatSettings::watch_substring},
    {"counter", "Length counter", ChatGroup::messages, &ChatSettings::counter, 0, 2, 1, "", {"Off", "Last 50", "Always"}},
    {"keepFailed", "Keep failed messages", ChatGroup::messages, &ChatSettings::keep_failed},
    {"sound", "Chat sounds", ChatGroup::sound, &ChatSettings::sound},
    {"volume", "Chat volume", ChatGroup::sound, &ChatSettings::volume, 0, 100, 10, "%"},
    {"soundGlobal", "Global sound", ChatGroup::sound, &ChatSettings::sound_global},
    {"soundMatch", "Match sound", ChatGroup::sound, &ChatSettings::sound_match},
    {"soundPrivate", "Private sound", ChatGroup::sound, &ChatSettings::sound_private},
    {"soundMention", "Name mention sound", ChatGroup::sound, &ChatSettings::sound_mention},
    {"textSize", "Text size", ChatGroup::look, &ChatSettings::text_size, 12, 24},
    {"width", "Width", ChatGroup::look, &ChatSettings::width, 300, 700, 20},
    {"lines", "Lines while playing", ChatGroup::look, &ChatSettings::lines, 2, 16},
    {"openLines", "Lines while typing", ChatGroup::look, &ChatSettings::open_lines, 6, 24},
    {"opacity", "Background", ChatGroup::look, &ChatSettings::opacity, 0, 100, 5, "%"},
    {"nameColors", "Name colors", ChatGroup::look, &ChatSettings::name_colors},
    {"animateNames", "Animate name colors", ChatGroup::look, &ChatSettings::animate_names},
    {"privateFrom", "Who can message me", ChatGroup::privacy, &ChatSettings::private_from, 0, 2, 1, "", {"Everyone", "Replies", "Nobody"}},
    {"listed", "Show me as online", ChatGroup::privacy, &ChatSettings::listed},
    {"blockAfterReport", "Block after a report", ChatGroup::privacy, &ChatSettings::block_after_report},
});

[[nodiscard]] inline std::string chat_option_text(const ChatOption& option, int value)
{
    if (option.choices[0]) return option.choices[static_cast<std::size_t>(std::clamp(value, 0, 2))];
    if (option.toggle()) return value ? "On" : "Off";
    if (option.value == &ChatSettings::fold && !value) return "Off";
    return std::to_string(value) + option.suffix;
}

// Choices and switches wrap around. Numbers stop at their limits.
constexpr void step_chat_option(ChatSettings& settings, const ChatOption& option, int direction)
{
    auto& value = settings.*option.value;
    if (option.choices[0] || option.toggle()) {
        const int count = option.high - option.low + 1;
        value = option.low + (value - option.low + direction + count) % count;
    } else value = std::clamp(value + direction * option.step, option.low, option.high);
}

[[nodiscard]] inline bool chat_blocked(const ChatSettings& settings, std::string_view sender)
{
    return !sender.empty() &&
        std::ranges::find(settings.blocked, sender, &ChatBlocked::id) != settings.blocked.end();
}

} // namespace aimval
