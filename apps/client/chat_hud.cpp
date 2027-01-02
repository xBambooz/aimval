#include "chat_hud.hpp"
#include "ingame_hud.hpp"
#include "draw_name.hpp"
#include "i18n.hpp"
#include "../installer_common/theme.hpp"

#include <imgui.h>

#include <cfloat>
#include <cmath>
#include <ctime>
#include <format>
#include <numbers>

namespace aimval {
namespace {
namespace theme = av::installer::theme;

ImU32 ink(COLORREF color, int alpha = 255)
{
    return IM_COL32(GetRValue(color), GetGValue(color), GetBValue(color), alpha);
}

float text_width(ImFont& font, float size, std::string_view text)
{
    if (text.empty()) return 0;
    return font.CalcTextSizeA(size, FLT_MAX, 0, text.data(), text.data() + text.size()).x;
}

void write(ImDrawList& dl, ImFont& font, float size, ImVec2 p, ImU32 color, std::string_view text)
{
    if (!text.empty()) dl.AddText(&font, size, p, color, text.data(), text.data() + text.size());
}

void fill(ImDrawList& dl, ChatRect rect, ImU32 color, float rounding = 0)
{
    dl.AddRectFilled({rect.left, rect.top}, {rect.right, rect.bottom}, color, rounding);
}

std::string_view channel_name(MatchChatScope scope)
{
    switch (scope) {
    case MatchChatScope::global: return "Global";
    case MatchChatScope::match: return "Match";
    case MatchChatScope::private_chat: return "Private";
    }
    return {};
}

struct Row {
    ChatRowKey key;
    const ChatHudLine* line;
    std::string text;
    std::size_t name_start{}, name_end{}, link_start{}, link_end{};
    ChatAction join{};
    std::string code;
    bool highlight{};
};

std::vector<Row> build_rows(ImFont& font, float size, float width, const IngameHudData& data,
                            const ChatEmojiGlyphs& glyphs)
{
    const auto& view = data.chat_view;
    const auto& cfg = view.settings;
    std::vector<Row> rows;
    for (const auto& line : data.chat) {
        const float on_screen = line.received_age >= 0 ? line.received_age : line.age;
        if (!data.chat_open && !data.keep_chat_visible && on_screen >= cfg.seconds) continue;
        if (data.chat_open && view.tab >= 0 && int(line.scope) != view.tab && !line.warning) continue;
        std::string text;
        if (cfg.timestamps) {
            text = chat_time_label(static_cast<std::time_t>(line.age));
            if (!text.empty()) text += ' ';
        }
        text += std::format("[{}] ", line.source == "discord" ? "Discord" : channel_name(line.scope));
        const auto name_start = text.size();
        append_chat_literal(text, line.name);
        const auto name_end = text.size();
        text += ": ";
        if (cfg.replies < 2 && !line.reply_name.empty()) {
            auto preview = cfg.replies == 0 && !line.reply_text.empty()
                ? line.reply_name + ": " + line.reply_text : line.reply_name;
            const auto* end = preview.data();
            const float preview_width = std::max(0.f, width - text_width(font, size, "Reply to ..."));
            font.CalcTextSizeA(size, preview_width, 0.f, preview.data(), preview.data() + preview.size(), &end);
            if (end < preview.data() + preview.size()) preview = preview.substr(0, end - preview.data()) + "...";
            rows.push_back({{line.scope, line.history_key.id, -1}, &line, "Reply to " + preview});
        }
        std::size_t link_start = 0, link_end = 0;
        ChatAction action{};
        std::string code;
        const auto server_at = chat_server_label_position(line.text, line.server_label, line.server_code);
        if (server_at != std::string::npos) {
            const auto server = std::ranges::find(view.servers, line.server_code, &ChatLiveServer::code);
            const bool confirmed = view.confirm_join == line.server_code;
            const auto decision = chat_join_decision(server == view.servers.end() ? nullptr : &*server,
                                                     view.current_server, view.online, confirmed);
            append_chat_display(text, std::string_view(line.text).substr(0, server_at), glyphs);
            link_start = text.size();
            if (decision == ChatJoin::closed) {
                text += "[Server closed]";
            } else if (decision == ChatJoin::full) {
                text += server->label + " Full";
            } else if (confirmed && decision == ChatJoin::join && view.online) {
                text += "Leave match?";
                action = ChatAction::server;
            } else {
                text += server->label;
                if (decision != ChatJoin::current) action = ChatAction::server;
            }
            link_end = text.size();
            code = line.server_code;
            append_chat_display(text, std::string_view(line.text).substr(server_at + line.server_label.size()), glyphs);
        } else {
            append_chat_display(text, line.text, glyphs);
        }
        if (line.collapsed && data.chat_open) {
            text += "  ";
            link_start = text.size();
            text += "Show";
            link_end = text.size();
            action = ChatAction::expand;
        }
        if (line.repeats > 1) text += std::format(" ({})", line.repeats);
        if (!line.duel_code.empty() && cfg.duel_posts == 0) {
            text += "  ";
            link_start = text.size();
            text += view.confirm_join == line.duel_code ? "Confirm join" : "Join";
            link_end = text.size();
            action = ChatAction::join;
            code = line.duel_code;
        }
        const bool marked = chat_mentioned(cfg, line.text, view.own_name) ||
            chat_contains(line.text, view.find) || chat_contains(line.name, view.find);
        int row_number = 0;
        for (const auto row : wrap_chat_text(font, size, width, text)) {
            const auto start = static_cast<std::size_t>(row.data() - text.data());
            const auto offset = [&](std::size_t at) { return at > start ? std::min(at - start, row.size()) : 0; };
            rows.push_back({{line.scope, line.history_key.id, row_number++}, &line, std::string(row),
                            offset(name_start), offset(name_end), offset(link_start), offset(link_end),
                            action, code, marked});
        }
    }
    return rows;
}

} // namespace

float draw_chat(ImDrawList& dl, ImFont& font, ImFont& history_font, const ChatEmojiGlyphs& glyphs,
                const IngameHudData& data, float width, float height, float scale, float min_top,
                ChatRenderState& state, double now)
{
    const auto& view = data.chat_view;
    const auto& cfg = view.settings;
    const auto& input = view.input;
    const auto tr = [&](std::string_view label) {
        return view.locale ? view.locale->translate(label) : std::string(label);
    };
    auto& layout = state.layout;
    layout = {};
    const float bottom = height * .935f;
    const bool open = data.chat_open;
    if (!open) {
        state.open = false;
        state.anchor.reset();
    }
    if ((!open && data.chat.empty()) || width < 220 * scale) return bottom;
    const float left = 16 * scale;
    const float right = std::min(left + cfg.width * scale, width - left);
    const float pad = 8 * scale, gap = 4 * scale;
    const float row_height = (cfg.text_size + 5) * scale;
    const float font_size = cfg.text_size * scale;
    const float control = 28 * scale, control_size = 15 * scale;
    const ImVec2 mouse{view.pointer_x, view.pointer_y};
    const auto button = [&](ChatRect rect, std::string_view label, ChatHit hit,
                            bool active = false, bool disabled = false) {
        const bool hover = rect.contains(mouse.x, mouse.y) && hit.action != ChatAction::none;
        fill(dl, rect, ink(active ? theme::border : theme::raised, hover || active ? 255 : 220), 4 * scale);
        dl.PushClipRect({rect.left, rect.top}, {rect.right, rect.bottom}, true);
        std::string shortened;
        const float available = rect.right - rect.left - 2 * gap;
        if (text_width(font, control_size, label) > available) {
            const char* end = label.data();
            font.CalcTextSizeA(control_size, std::max(0.f, available - text_width(font, control_size, "...")),
                               0, label.data(), label.data() + label.size(), &end);
            shortened = std::string(label.data(), end) + "...";
            label = shortened;
        }
        const float x = (rect.left + rect.right - text_width(font, control_size, label)) * .5f;
        write(dl, font, control_size, {x, (rect.top + rect.bottom - control_size) * .5f},
              ink(disabled ? theme::muted : active ? theme::accent : theme::text), label);
        dl.PopClipRect();
        if (hit.action != ChatAction::none) {
            hit.rect = rect;
            layout.hits.push_back(std::move(hit));
        }
    };
    struct Control {
        std::string label;
        ChatHit hit;
        bool active{};
        float width{};
        int row{};
    };
    const float box_width = right - left;
    const auto control_width = [&](std::string_view label) {
        return std::min(box_width, text_width(font, control_size, label) + 3 * gap);
    };
    const auto pack_controls = [&](auto& controls) {
        int row = 0;
        float used = 0;
        for (auto& item : controls) {
            item.width = control_width(item.label);
            if (used > 0 && used + gap + item.width > box_width) {
                ++row;
                used = 0;
            }
            item.row = row;
            used += item.width + (used > 0 ? gap : 0);
        }
        return controls.empty() ? 0 : row + 1;
    };
    const auto draw_controls = [&](const auto& controls, int count, float top) {
        for (int row = 0; row < count; ++row) {
            float used = 0;
            int items = 0;
            for (const auto& item : controls) {
                if (item.row != row) continue;
                used += item.width;
                ++items;
            }
            const float extra = std::max(0.f, (box_width - used - (items - 1) * gap) / items);
            float x = left;
            const float y = top + row * (control + gap);
            for (const auto& item : controls) {
                if (item.row != row) continue;
                const float next = x + item.width + extra;
                button({x, y, std::min(right, next), y + control}, item.label, item.hit, item.active);
                x = next + gap;
            }
        }
    };
    std::vector<Control> tabs;
    int tab_rows = 0;
    if (open) {
        tabs.push_back({"All", {{}, ChatAction::tab, -1}, view.tab == -1});
        for (const auto scope : {MatchChatScope::match, MatchChatScope::global, MatchChatScope::private_chat}) {
            const int i = static_cast<int>(scope);
            if (!chat_channel_visible(cfg, scope, view.round_live) ||
                (scope == MatchChatScope::private_chat && !view.features.private_chat)) continue;
            std::string label(channel_name(scope));
            if (view.unread[i]) label += std::format(" {}", std::min(view.unread[i], 99));
            tabs.push_back({std::move(label), {{}, ChatAction::tab, i}, view.tab == i});
        }
        if (view.features.private_chat) tabs.push_back({"People", {{}, ChatAction::people}, view.people_open});
        float tab_width = 0;
        for (const auto& item : tabs) tab_width += control_width(item.label) + gap;
        const auto settings = tab_width + control_width("Settings") <= box_width ? "Settings" : "...";
        tabs.push_back({settings, {{}, ChatAction::settings}, data.chat_settings_open});
        tab_rows = pack_controls(tabs);
    }

    auto rows = build_rows(history_font, font_size, right - left - 2 * pad - 7 * scale, data, glyphs);
    const int composer_rows = 1 + (view.failed.empty() ? 0 : 1);
    const float history_bottom = open ? bottom - composer_rows * (control + gap) : bottom;
    const int wanted = open ? cfg.open_lines : cfg.lines;
    const float tab_height = tab_rows * (control + gap);
    const int capacity = std::clamp(int((history_bottom - min_top - tab_height) / row_height), 0, wanted);
    layout.page = capacity;
    if (!capacity) return bottom;
    int end = static_cast<int>(rows.size());
    const int first_page_end = std::min(end, capacity);
    if (open) {
        if (!state.open || view.tab != state.tab || view.generation != state.generation) {
            const bool new_session = !state.open || view.generation != state.generation;
            state.anchor.reset();
            state.match.reset();
            state.newest_at_scroll.reset();
            state.input = new_session ? ChatInputState{} : input;
            state.open = true;
            state.tab = view.tab;
            state.generation = view.generation;
        }
        if (state.anchor) {
            auto found = std::ranges::find(rows, *state.anchor, &Row::key);
            if (found == rows.end()) {
                // A live server label can shrink and remove one of its wrapped rows.
                const auto previous = std::find_if(rows.rbegin(), rows.rend(), [&](const auto& row) {
                    return row.key.scope == state.anchor->scope && row.key.id == state.anchor->id;
                });
                if (previous != rows.rend()) found = std::prev(previous.base());
            }
            end = found == rows.end() ? first_page_end : int(found - rows.begin()) + 1;
        }
        if (input.jump != state.input.jump) end = input.oldest ? first_page_end : int(rows.size());
        else end -= (input.wheel / 120 - state.input.wheel / 120) + (input.pages - state.input.pages) * capacity;
        if (input.dragging || input.drag_revision != state.input.drag_revision) {
            end = first_page_end + int(std::clamp(input.drag, 0.f, 1.f) * (rows.size() - first_page_end) + .5f);
        }
        if (!view.find.empty() && input.find != state.input.find && !rows.empty()) {
            const int direction = input.find > state.input.find ? 1 : -1;
            auto anchor = rows.end();
            if (state.match) anchor = std::ranges::find(rows, *state.match, &Row::key);
            int at = anchor == rows.end() ? std::clamp(end - 1, 0, int(rows.size()) - 1) :
                static_cast<int>(anchor - rows.begin());
            for (std::size_t i = 0; i < rows.size(); ++i) {
                at = (at + direction + int(rows.size())) % int(rows.size());
                const auto& row = rows[at];
                if (row.key.row != 0 || !(chat_contains(row.line->text, view.find) ||
                    chat_contains(row.line->name, view.find))) continue;
                end = at + 1;
                state.match = row.key;
                break;
            }
        }
        end = std::clamp(end, first_page_end, static_cast<int>(rows.size()));
        if (end > 0 && end < static_cast<int>(rows.size())) {
            if (!state.anchor) state.newest_at_scroll = rows.back().key;
            state.anchor = rows[end - 1].key;
        } else {
            state.anchor.reset();
            state.newest_at_scroll.reset();
        }
        state.input = input;
    }
    const int first = std::max(0, end - capacity);
    const float history_top = history_bottom - (open ? capacity : end - first) * row_height;
    const int opacity = std::clamp(cfg.opacity, 0, 100) * 255 / 100;
    if (open) {
        layout.box = {left, history_top - tab_height, right, bottom};
        fill(dl, layout.box, ink(theme::background, opacity), 5 * scale);
    }
    for (int i = first; i < end; ++i) {
        const auto& row = rows[i];
        const auto& line = *row.line;
        const float top = history_bottom - (end - i) * row_height;
        const float x = left + pad, y = top + (row_height - font_size) * .5f;
        const float on_screen = line.received_age >= 0 ? line.received_age : line.age;
        const float alpha = open || data.keep_chat_visible ? 1.f :
            std::clamp(std::min(on_screen / .1f, (cfg.seconds - on_screen) / .4f), 0.f, 1.f);
        if (alpha <= 0) continue;
        const int a = int(alpha * 255);
        if (!open) fill(dl, {left, top, right, top + row_height}, ink(theme::background, int(alpha * opacity)));
        const bool find_focus = state.match && *state.match == row.key && !view.find.empty();
        if (find_focus) fill(dl, {left, top, right, top + row_height}, ink(theme::accent, 70));
        const auto body = ink(line.warning || row.highlight ? theme::amber : theme::text, a);
        const auto rgb = cfg.name_colors ? line.name_rgb : 0;
        const auto name = rgb ? IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, a)
                              : ink(theme::muted, a);
        const auto text = std::string_view(row.text);
        const auto segment = [&](std::size_t start, std::size_t end_at, ImU32 color,
                                 const NameGradient& gradient = {}) {
            if (start == end_at) return;
            const float at = x + text_width(history_font, font_size, text.substr(0, start));
            const auto part = text.substr(start, end_at - start);
            const int shadow_alpha = a * 175 / 255;
            write(dl, history_font, font_size, {at + 1, y + 1}, IM_COL32(0, 0, 0, shadow_alpha), part);
            draw_name(dl, &history_font, font_size, {at, y}, color, part, gradient, cfg.animate_names != 0, now);
        };
        segment(0, row.name_start, ink(theme::muted, a));
        segment(row.name_start, row.name_end, name, cfg.name_colors ? line.name_gradient : NameGradient{});
        const auto link_start = row.link_end > row.link_start ? row.link_start : text.size();
        segment(row.name_end, link_start, row.key.row == -1 ? ink(theme::muted, a) : body);
        if (link_start < text.size()) {
            const float lx = x + text_width(history_font, font_size, text.substr(0, link_start));
            const float rx = x + text_width(history_font, font_size, text.substr(0, row.link_end));
            const ChatRect rect{lx, top, rx, top + row_height};
            const bool clickable = open && row.join != ChatAction::none;
            const bool hover = clickable && rect.contains(mouse.x, mouse.y);
            segment(link_start, row.link_end, ink(hover ? theme::text : clickable ? theme::accent : theme::muted, a));
            if (hover) dl.AddLine({lx, y + font_size}, {rx, y + font_size}, ink(theme::accent, a));
            segment(row.link_end, text.size(), body);
            if (clickable) layout.hits.push_back({rect, row.join, 0, line.history_key.id, line.scope, row.code});
        }
        if (open && row.name_end > row.name_start && !line.sender.empty() && !line.you) {
            const float nx = x + text_width(history_font, font_size, text.substr(0, row.name_start));
            const float rx = x + text_width(history_font, font_size, text.substr(0, row.name_end));
            const ChatRect rect{nx, top, rx, top + row_height};
            layout.hits.push_back({rect, ChatAction::person, 0, line.history_key.id, line.scope,
                                  line.sender, line.name, line.text, line.source == "discord"});
        }
    }
    if (!open) return history_top;

    draw_controls(tabs, tab_rows, layout.box.top);
    const float total_rows = static_cast<float>(rows.size());
    if (total_rows > capacity) {
        layout.scroll_history = {left, history_top, right, history_bottom};
        const ChatRect track{right - pad, history_top, right - 2 * scale, history_bottom};
        fill(dl, track, ink(theme::panel, 200), 2 * scale);
        const float track_height = track.bottom - track.top;
        const float thumb = std::max(12 * scale, track_height * capacity / total_rows);
        const float fraction = (end - capacity) / (total_rows - capacity);
        const float top = track.top + fraction * (track_height - thumb);
        layout.scroll_thumb = {track.left, top, track.right, top + thumb};
        fill(dl, layout.scroll_thumb, ink(theme::muted), 2 * scale);
        layout.hits.push_back({{track.left - gap, track.top, right, track.bottom}, ChatAction::scroll});
        if (state.anchor) {
            const auto newest = std::ranges::find(rows, *state.newest_at_scroll, &Row::key);
            const auto start = newest == rows.end() ? rows.begin() : std::next(newest);
            const auto count = std::count_if(start, rows.end(), [](const auto& row) { return row.key.row == 0; });
            button({right - 72 * scale, bottom + gap, right, bottom + gap + control},
                   count ? std::format("{} new", count) : "Latest", {{}, ChatAction::newest});
        }
    }

    const float draft_top = bottom - control;
    if (!view.failed.empty()) {
        button({left, history_bottom + gap, right, draft_top - gap},
               view.failed, {{}, ChatAction::retry});
    }
    fill(dl, {left, draft_top, right, draft_top + control}, ink(theme::panel), 4 * scale);
    const int length = static_cast<int>(std::ranges::count_if(data.chat_input, [](char c) {
        return !utf8_continuation(c);
    }));
    const std::string counter = cfg.counter == 2 || (cfg.counter == 1 && length >= view.limit - 50)
        ? std::format("{}/{}", length, view.limit) : std::string{};
    const float draft_y = draft_top + (control - control_size) * .5f;
    auto prefix = std::string(channel_name(data.chat_scope)) + "  ";
    if (data.chat_scope == MatchChatScope::private_chat && !view.recipient.empty() &&
        text_width(font, control_size, view.recipient) < (right - left) * .28f)
        prefix += view.recipient + "  ";
    write(dl, font, control_size, {left + pad, draft_y}, ink(theme::muted), prefix);
    const float draft_left = left + pad + text_width(font, control_size, prefix);
    const float counter_x = right - pad - text_width(font, control_size, counter);
    const float draft_right = counter_x - (counter.empty() ? 0 : gap);
    const std::string_view draft = data.chat_input;
    const auto caret = std::min(data.chat_caret, draft.size());
    const float caret_x = text_width(font, control_size, draft.substr(0, caret));
    const float draft_x = draft_left - std::max(0.f, caret_x + scale - (draft_right - draft_left));
    dl.PushClipRect({draft_left, draft_top}, {std::max(draft_left, draft_right), draft_top + control}, true);
    if (view.select_all) {
        fill(dl, {draft_x, draft_top + gap, draft_x + text_width(font, control_size, draft), draft_top + control - gap},
             ink(theme::accent, 90));
    }
    write(dl, font, control_size, {draft_x, draft_y}, ink(theme::text), draft);
    dl.AddLine({draft_x + caret_x, draft_y}, {draft_x + caret_x, draft_y + control_size}, ink(theme::text), scale);
    dl.PopClipRect();
    write(dl, font, control_size, {counter_x, draft_y},
          ink(length > view.limit ? theme::amber : theme::muted), counter);

    const float pop_left = right + pad;
    const float pop_right = std::min(width - pad, pop_left + 450 * scale);
    const float inner_left = pop_left + pad, inner_right = pop_right - pad;
    if (!view.find.empty()) {
        button({pop_left, bottom - control, pop_left + 85 * scale, bottom}, "Previous", {{}, ChatAction::find, -1});
        button({pop_left + 89 * scale, bottom - control, pop_left + 155 * scale, bottom}, "Next",
               {{}, ChatAction::find, 1});
    }
    const auto panel = [&](float top) {
        const ChatRect rect{pop_left, top, pop_right, bottom};
        fill(dl, rect, ink(theme::panel), 5 * scale);
        layout.hits.push_back({rect});
    };
    if (data.chat_settings_open && pop_right > pop_left + 100 * scale) {
        const auto num_options = std::ranges::count(chat_options, view.group, &ChatOption::group);
        const bool look = view.group == ChatGroup::look;
        if (look && view.supporter && view.gradient_open) {
            const float side = 122 * scale;
            const int animation_rows = view.gradient_draft.animated ? 5 : 1;
            const float top = bottom - side - (5 + animation_rows) * (control + gap) - 2 * pad;
            panel(top);
            float y = top + pad;
            button({inner_left, y, inner_right, y + control}, tr("Back to chat settings"),
                   {{}, ChatAction::gradient_panel});
            y += control + gap;
            dl.PushClipRect({inner_left, y}, {inner_right, y + control}, true);
            draw_name(dl, &font, control_size * 1.2f, {inner_left, y + gap}, ink(theme::text),
                      view.own_name, cfg.name_colors ? view.gradient_draft : NameGradient{}, cfg.animate_names != 0, now);
            dl.PopClipRect();
            y += control + gap;
            const float cell = (inner_right - inner_left - 2 * gap) / 3;
            constexpr std::array presets{"Sunrise", "Lagoon", "Citrus"};
            constexpr std::array stops{"Left edge", "Left middle", "Right edge"};
            for (int i = 0; i < 3; ++i) {
                const float x = inner_left + i * (cell + gap);
                button({x, y, x + cell, y + control}, tr(presets[i]), {{}, ChatAction::gradient_preset, i},
                       view.gradient_draft.colors == name_gradient_presets[i].colors);
                const float row = y + control + gap;
                button({x, row, x + cell, row + control}, tr(stops[i]), {{}, ChatAction::gradient_point, i},
                       view.gradient_point == i);
                fill(dl, {x + gap, row + control - 3 * scale, x + cell - gap, row + control - scale},
                     name_ink(view.gradient_draft[i]));
            }
            y += 2 * (control + gap);
            const float wheel_left = (inner_left + inner_right - side) * .5f;
            const ChatRect wheel{wheel_left, y, wheel_left + side, y + side};
            const ImVec2 center{wheel_left + side * .5f, y + side * .5f};
            const auto polar = [&](float hue, float saturation) -> ImVec2 {
                const float angle = hue * 2 * std::numbers::pi_v<float>;
                return {center.x + std::cos(angle) * side * .5f * saturation,
                        center.y + std::sin(angle) * side * .5f * saturation};
            };
            const auto uv = ImGui::GetFontTexUvWhitePixel();
            constexpr int slices = 64;
            for (int i = 0; i < slices; ++i) {
                const auto edge = [&](int index) {
                    float r, g, b;
                    ImGui::ColorConvertHSVtoRGB(float(index) / slices, 1.f, 1.f, r, g, b);
                    return IM_COL32(int(144 + r * 111), int(144 + g * 111), int(144 + b * 111), 255);
                };
                dl.PrimReserve(3, 3);
                dl.PrimVtx(center, uv, IM_COL32_WHITE);
                dl.PrimVtx(polar(float(i) / slices, 1.f), uv, edge(i));
                dl.PrimVtx(polar(float(i + 1) / slices, 1.f), uv, edge(i + 1));
            }
            const auto rgb = view.gradient_draft[view.gradient_point];
            const auto channel = [rgb](int shift) { return float((rgb >> shift) & 255); };
            float hue, saturation, value;
            ImGui::ColorConvertRGBtoHSV((channel(16) - 144) / 111, (channel(8) - 144) / 111,
                                       (channel(0) - 144) / 111, hue, saturation, value);
            const auto marker = polar(hue, saturation);
            dl.AddCircle(marker, 5 * scale, IM_COL32_BLACK, 16, 3 * scale);
            dl.AddCircle(marker, 5 * scale, IM_COL32_WHITE, 16, scale);
            layout.hits.push_back({wheel, ChatAction::gradient_wheel});
            if (!view.gradient_error.empty())
                write(dl, font, control_size, {inner_left, y + side - control_size}, ink(theme::amber),
                      tr(view.gradient_error));
            y += side + gap;
            const float value_left = inner_right - 120 * scale;
            const auto label = [&](std::string_view key) {
                write(dl, font, control_size, {inner_left, y + (control - control_size) * .5f}, ink(theme::text), tr(key));
            };
            label("Animate gradient");
            button({value_left, y, inner_right, y + control}, tr(view.gradient_draft.animated ? "On" : "Off"),
                   {{}, ChatAction::gradient_animate}, view.gradient_draft.animated);
            y += control + gap;
            if (view.gradient_draft.animated) {
                const auto step = [&](std::string_view key, ChatAction action, int value, int low, int high) {
                    label(key);
                    button({value_left, y, value_left + control, y + control}, "-",
                           value == low ? ChatHit{} : ChatHit{{}, action, -25}, false, value == low);
                    button({value_left + control + gap, y, inner_right - control - gap, y + control},
                           std::format("{}%", value), {});
                    button({inner_right - control, y, inner_right, y + control}, "+",
                           value == high ? ChatHit{} : ChatHit{{}, action, 25}, false, value == high);
                    y += control + gap;
                };
                const auto& motion = view.gradient_draft.motion;
                step("Gradient speed", ChatAction::gradient_speed, motion.speed, NameMotion::min_speed, NameMotion::max_speed);
                step("Gradient width", ChatAction::gradient_scale, motion.scale, NameMotion::min_scale, NameMotion::max_scale);
                label("Direction");
                button({value_left, y, inner_right, y + control}, tr(motion.right ? "Right" : "Left"),
                       {{}, ChatAction::gradient_direction});
                y += control + gap;
                button({inner_left, y, inner_right, y + control}, tr("Reset animation"), {{}, ChatAction::gradient_reset});
                y += control + gap;
            }
            const float middle = (inner_left + inner_right) * .5f;
            button({inner_left, y, middle - gap * .5f, y + control},
                   tr(view.gradient_saving ? "Saving" : "Save gradient"),
                   view.gradient_saving ? ChatHit{} : ChatHit{{}, ChatAction::gradient_save});
            button({middle + gap * .5f, y, inner_right, y + control}, tr("Remove gradient"),
                   view.gradient_saving || !view.gradient[0] ? ChatHit{} : ChatHit{{}, ChatAction::gradient_clear});
            return history_top;
        }
        const float top = bottom - (num_options + (look ? 5 : 1)) * (control + gap) - 2 * pad;
        panel(top);
        float y = top + pad;
        const float group_width = (inner_right - inner_left - 4 * gap) / 5;
        for (int i = 0; i < 5; ++i) {
            const float x = inner_left + i * (group_width + gap);
            button({x, y, x + group_width, y + control}, chat_group_names[i],
                   {{}, ChatAction::group, i}, static_cast<ChatGroup>(i) == view.group);
        }
        y += control + gap;
        for (std::size_t i = 0; i < chat_options.size(); ++i) {
            const auto& option = chat_options[i];
            if (option.group != view.group) continue;
            const auto current = cfg.*option.value;
            const bool steps = !option.choices[0] && !option.toggle();
            const bool motion_option = option.value == &ChatSettings::animate_names;
            write(dl, font, control_size, {inner_left, y + (control - control_size) * .5f},
                  ink(theme::text), motion_option ? tr(option.label) : option.label);
            const float value_left = inner_right - 120 * scale;
            if (steps) {
                button({value_left, y, value_left + control, y + control}, "-",
                       {{}, ChatAction::option, -static_cast<int>(i + 1)});
                button({inner_right - control, y, inner_right, y + control}, "+",
                       {{}, ChatAction::option, static_cast<int>(i + 1)});
            }
            button({value_left + (steps ? control + gap : 0), y,
                    inner_right - (steps ? control + gap : 0), y + control},
                   motion_option ? tr(chat_option_text(option, current)) : chat_option_text(option, current), steps ? ChatHit{} :
                       ChatHit{{}, ChatAction::option, static_cast<int>(i + 1)}, option.toggle() && current);
            y += control + gap;
        }
        if (look) {
            write(dl, font, control_size, {inner_left, y + (control - control_size) * .5f},
                  ink(theme::text), "Name color");
            const float swatch = 24 * scale;
            for (std::size_t i = 0; i < chat_swatches.size(); ++i) {
                const float x = inner_right - (chat_swatches.size() - i) * (swatch + gap) + gap;
                const ChatRect rect{x, y + 2 * scale, x + swatch, y + control - 2 * scale};
                const auto rgb = chat_swatches[i];
                fill(dl, rect, IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255), 3 * scale);
                if (rgb == data.chat_name_rgb) {
                    dl.AddRect({rect.left, rect.top}, {rect.right, rect.bottom},
                               ink(theme::text), 3 * scale, 0, 2 * scale);
                }
                layout.hits.push_back({rect, ChatAction::swatch, int(i)});
            }
            y += control + gap;
            button({inner_left, y, inner_right, y + control}, "Use default color",
                   {{}, ChatAction::default_color}, data.chat_name_rgb == 0);
            y += control + gap;
            button({inner_left, y, inner_right, y + control}, "Keep chat visible",
                   {{}, ChatAction::keep_visible}, data.keep_chat_visible);
            y += control + gap;
            const ChatRect gradient_row{inner_left, y, inner_right, y + control};
            if (view.supporter) {
                button(gradient_row, tr("Name gradient"), {{}, ChatAction::gradient_panel});
            } else {
                constexpr std::string_view link = "Unlock name gradients on Ko-fi";
                const float line_y = y + (control - control_size) * .5f;
                const auto color = ink(gradient_row.contains(mouse.x, mouse.y) ? theme::text : theme::muted);
                write(dl, font, control_size, {inner_left, line_y}, color, link);
                dl.AddLine({inner_left, line_y + control_size},
                           {inner_left + text_width(font, control_size, link), line_y + control_size}, color);
                layout.hits.push_back({gradient_row, ChatAction::supporter_link});
            }
        }
    } else if (view.people_open) {
        constexpr int visible = 9;
        const int start = std::clamp(view.people_scroll, 0, std::max(0, int(view.people.size()) - visible));
        const int count = std::clamp(int(view.people.size()) - start, 0, visible);
        float y = bottom - (visible + 1) * (control + gap) - 2 * pad;
        panel(y);
        y += pad;
        write(dl, font, control_size, {inner_left, y + (control - control_size) * .5f}, ink(theme::text), "People");
        y += control + gap;
        if (!count) write(dl, font, control_size, {inner_left, y}, ink(theme::muted), "No players online");
        for (int i = start; i < start + count; ++i) {
            const auto& person = view.people[i];
            dl.PushClipRect({inner_left, y}, {inner_right - 100 * scale, y + control}, true);
            const auto rgb = cfg.name_colors ? person.name_rgb : 0;
            const auto color = rgb ? IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255) : ink(theme::text);
            write(dl, font, control_size, {inner_left, y + (control - control_size) * .5f}, color, person.name);
            dl.PopClipRect();
            layout.hits.push_back({{inner_left, y, inner_right - 100 * scale, y + control},
                                   ChatAction::person, int(person.dm), 0, MatchChatScope::private_chat,
                                   person.id, person.name});
            button({inner_right - 94 * scale, y, inner_right, y + control}, "Message",
                   { {}, person.dm ? ChatAction::message : ChatAction::none, 0, 0,
                     MatchChatScope::private_chat, person.id, person.name }, false, !person.dm);
            y += control + gap;
        }
    } else if (!view.selected.sender.empty()) {
        const bool can_message = view.features.private_chat && !view.selected.discord &&
            (view.selected.id || view.selected.value);
        const bool can_reply = view.features.reply && view.selected.id &&
            (!view.selected.discord || view.selected.scope != MatchChatScope::private_chat);
        const bool can_report = view.features.report && view.selected.id;
        const int count = 2 + (view.quiet ? 1 : 4) + int(can_message) + int(can_reply) +
            int(can_report) + int(view.selected.id != 0);
        float y = bottom - count * (control + gap) - 2 * pad;
        panel(y);
        y += pad;
        dl.PushClipRect({inner_left, y}, {inner_right, y + control}, true);
        write(dl, font, control_size, {inner_left, y + (control - control_size) * .5f},
              ink(theme::text), view.selected.name);
        dl.PopClipRect();
        y += control + gap;
        const auto action_row = [&](std::string_view label, ChatAction action, int value = 0) {
            auto hit = view.selected;
            hit.action = action;
            hit.value = value;
            button({inner_left, y, inner_right, y + control}, label, std::move(hit));
            y += control + gap;
        };
        if (can_message) action_row("Message", ChatAction::message);
        if (can_reply) action_row("Reply", ChatAction::reply);
        if (view.selected.id) action_row("Copy", ChatAction::copy);
        if (view.quiet) {
            action_row("Undo quiet", ChatAction::quiet);
        } else {
            action_row("Quiet for 5 minutes", ChatAction::quiet, 5);
            action_row("Quiet for 15 minutes", ChatAction::quiet, 15);
            action_row("Quiet until match ends", ChatAction::quiet, -1);
            action_row("Quiet until exit", ChatAction::quiet, -2);
        }
        action_row(view.blocked ? "Unblock" : "Block", ChatAction::block);
        if (can_report) action_row(view.report_confirm ? "Confirm report" : "Report", ChatAction::report);
    }
    return layout.box.top;
}

} // namespace aimval
