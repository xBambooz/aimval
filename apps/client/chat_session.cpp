#include "menus.hpp"
#include "player_screens.hpp"

#include <av/net/transport.hpp>
#include <cmath>
#include <format>
#include <imgui.h>
#include <numbers>
#include <shellapi.h>
#include <windowsx.h>

namespace aimval {

std::string_view Menus::chat_client()
{
    auto& client = settings_.chat.client;
    if (client.size() == 32 && std::ranges::all_of(client, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    })) return client;
    client.clear();
    for (unsigned char byte : av::net::random_tag()) client += std::format("{:02x}", byte);
    save();
    return client;
}

std::string Menus::chat_player_name() const
{
    auto name = duel_identity_name();
    int points = 0;
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (!utf8_continuation(name[i]) && ++points > 24) {
            name.resize(i);
            break;
        }
    }
    if (chat_trim(name).empty()) return "Player";
    return name;
}

void Menus::add_chat_presence(nlohmann::json& request)
{
    constexpr std::array dm{"everyone", "replies", "nobody"};
    request["client"] = chat_client();
    request["nameStyles"] = true;
    request["nameMotion"] = true;
    if (pending_gradient_ && request["op"] == "globalPoll") {
        const auto& style = *pending_gradient_;
        request["setNameStyle"] = style[0] ? nlohmann::json(style.colors) : nullptr;
        request["setNameMotion"] = style[0] ? nlohmann::json{
            {"speed", style.motion.speed}, {"scale", style.motion.scale},
            {"direction", style.motion.right ? "right" : "left"}, {"enabled", style.animated}} : nullptr;
    }
    request["name"] = chat_player_name();
    if (settings_.chat_name_rgb) request["nameRgb"] = settings_.chat_name_rgb;
    request["presence"] = {{"listed", settings_.chat.listed != 0},
                           {"dm", dm[std::clamp(settings_.chat.private_from, 0, 2)]}};
    request["privateCode"] = private_chat.code();
    request["privateSince"] = private_chat.cursor();
    const auto command = parse_chat_command(match_chat_editor_.text);
    if (chat_people_open || chat_deferred || (match_chat_open() && command.kind == ChatCommandKind::whisper))
        request["people"] = true;
}

LobbyChat::Added Menus::absorb_chat_presence(nlohmann::json& result)
{
    if (!result.is_object()) return {};
    supporter_ = false;
    gradient_ = {};
    if (const auto style = result.find("ownNameStyle"); style != result.end() && style->is_object()) {
        supporter_ = style->contains("active") && (*style)["active"] == true;
        if (supporter_ && style->contains("colors")) gradient_ = read_name_gradient((*style)["colors"]);
        if (const auto motion = result.find("ownNameMotion"); motion != result.end()) read_name_motion(gradient_, *motion);
    }
    if (!supporter_ || result.contains("nameStyleSaved")) pending_gradient_.reset();
    if (result.contains("nameStyleSaved")) gradient_error_ = result.value("nameStyleError", std::string{});
    if (!supporter_) {
        gradient_open_ = false;
        gradient_dragging_ = false;
    }
    if (const auto features = result.find("features"); features != result.end() && features->is_array()) {
        const auto has = [&](const char* feature) {
            return std::ranges::any_of(*features, [&](const auto& item) { return item == feature; });
        };
        chat_features = {has("private"), has("reply"), has("report"), has("duel")};
    } else {
        chat_features = {};
    }
    if (const auto people = result.find("people"); people != result.end() && people->is_array()) {
        chat_people.clear();
        chat_deferred_ready = true;
        for (const auto& person : *people) {
            if (!person.is_object() || !person.contains("id") || !person["id"].is_string() ||
                !person.contains("name") || !person["name"].is_string()) continue;
            const auto rgb = person.find("nameRgb");
            const auto color = rgb != person.end() && rgb->is_number_unsigned() ?
                rgb->get<std::uint32_t>() : 0;
            chat_people.push_back({person["id"].get<std::string>(), person["name"].get<std::string>(),
                                   person.contains("dm") && person["dm"] == true,
                                   readable_chat_color(color) ? color : 0u});
            if (chat_people.size() == 100) break;
        }
    }
    if (auto inbox = result.find("private"); inbox != result.end()) {
        const auto added = private_chat.absorb(*inbox);
        if (added.others) {
            for (auto line = private_chat.lines().rbegin(); line != private_chat.lines().rend(); ++line) {
                if (line->you || line->sender.empty() || chat_blocked(settings_.chat, line->sender)) continue;
                chat_last_sender = line->sender;
                if (chat_reply_target.empty()) {
                    chat_reply_target = line->sender;
                    chat_reply_name = line->name;
                }
                break;
            }
        }
        return added;
    }
    return {};
}

bool Menus::chat_quiet(std::string_view sender) const
{
    const auto it = chat_quiet_players_.find(sender);
    return it != chat_quiet_players_.end() && it->second > std::chrono::steady_clock::now();
}

void Menus::clear_match_quiet()
{
    constexpr auto until_match = std::chrono::steady_clock::time_point::max() - std::chrono::seconds(1);
    std::erase_if(chat_quiet_players_, [&](const auto& entry) { return entry.second == until_match; });
    chat_drafts_[static_cast<int>(MatchChatScope::match)].clear();
    if (match_chat_scope_ == MatchChatScope::match) match_chat_editor_.replace({});
    std::erase_if(chat_failures_, [](const auto& draft) { return draft.scope == MatchChatScope::match; });
    if (chat_expanded && chat_expanded->first == MatchChatScope::match) chat_expanded.reset();
}

void Menus::switch_chat_scope(MatchChatScope scope)
{
    if (match_chat_scope_ == scope) return;
    chat_drafts_[static_cast<int>(match_chat_scope_)] = match_chat_editor_.text;
    match_chat_scope_ = scope;
    chat_reply_line_ = 0;
    match_chat_editor_.replace(chat_drafts_[static_cast<int>(scope)]);
}

void Menus::submit_chat_draft()
{
    const auto text = chat_trim(match_chat_editor_.text);
    if (text.empty() || match_chat_outbox_) return;
    MatchChatMessage message{match_chat_scope_, std::string(text), settings_.chat_name_rgb};
    message.draft = text;
    message.draft_scope = match_chat_scope_;
    message.reply_to = chat_reply_line_;
    match_chat_outbox_ = std::move(message);
}

void Menus::resolve_chat_command(MatchChatMessage& message, bool match_available, std::string& error)
{
    using Kind = ChatCommandKind;
    const auto parsed = parse_chat_command(message.text);
    const auto text = std::string(parsed.text);
    const auto local = [&] {
        if (match_chat_editor_.text == message.draft) match_chat_editor_.replace({});
        chat_drafts_[static_cast<int>(match_chat_scope_)].clear();
        message.text.clear();
    };
    const auto unavailable = [&] { error = "Not available on this server yet"; };
    switch (parsed.kind) {
    case Kind::text:
        if (message.scope == MatchChatScope::private_chat)
            error = resolve_private_chat(message, parsed, chat_features.private_chat,
                                         chat_people, chat_reply_target, chat_last_sender);
        break;
    case Kind::unknown:
        break;
    case Kind::match:
    case Kind::global:
        if (parsed.kind == Kind::match && !match_available) {
            error = "Match chat is unavailable";
            return;
        }
        message.scope = parsed.kind == Kind::match ? MatchChatScope::match : MatchChatScope::global;
        message.reply_to = 0;
        if (text.empty()) {
            local();
            switch_chat_scope(message.scope);
        } else {
            message.text = text;
        }
        return;
    case Kind::whisper:
    case Kind::reply:
        error = resolve_private_chat(message, parsed, chat_features.private_chat,
                                     chat_people, chat_reply_target, chat_last_sender);
        return;
    case Kind::block:
    case Kind::unblock: {
        const auto blocked = std::ranges::find_if(settings_.chat.blocked, [&](const auto& entry) {
            return entry.name.size() == parsed.target.size() && chat_contains(entry.name, parsed.target);
        });
        if (parsed.kind == Kind::unblock && blocked != settings_.chat.blocked.end()) {
            settings_.chat.blocked.erase(blocked);
        } else if (parsed.kind == Kind::block) {
            const auto* target = chat_find_person(parsed.target, chat_people);
            if (!target) target = chat_find_person(parsed.target, chat_authors_);
            if (!target) {
                error = "Player not found";
                return;
            }
            if (!chat_blocked(settings_.chat, target->id))
                settings_.chat.blocked.push_back({target->id, target->name});
        } else {
            error = "Player not found";
            return;
        }
        save();
        local();
        return;
    }
    case Kind::find:
        chat_find = text;
        if (!chat_find.empty()) ++chat_input_.find;
        local();
        return;
    case Kind::clear:
        ++chat_clear;
        local();
        return;
    case Kind::help:
        error = "/w  /r  /g  /m  /block  /unblock  /find  /duel  /clear";
        local();
        return;
    case Kind::duel:
        if (!chat_features.duel) return unavailable();
        if (!party_state.is_object() || !party_state.value("host", false)) {
            error = "Open a Duel lobby first";
            return;
        }
        message.operation = "duelPost";
        message.scope = MatchChatScope::global;
        return;
    }
}

void Menus::confirm_chat_send(const MatchChatMessage& message)
{
    if (message.draft.empty()) return;
    auto& draft = chat_drafts_[static_cast<int>(message.draft_scope)];
    if (draft == message.draft) draft.clear();
    if (match_chat_scope_ == message.draft_scope && match_chat_editor_.text == message.draft) {
        match_chat_editor_.replace({});
        chat_reply_line_ = 0;
    }
    if (chat_sent_.empty() || chat_sent_.back() != message.draft) chat_sent_.push_back(message.draft);
    if (chat_sent_.size() > 20) chat_sent_.erase(chat_sent_.begin());
    chat_sent_index_ = chat_sent_.size();
}

void Menus::restore_chat_send(const MatchChatMessage& message)
{
    if (!settings_.chat.keep_failed || message.draft.empty() || message.operation == "reportChat") return;
    if (match_chat_editor_.text.empty() && chat_drafts_[static_cast<int>(message.scope)].empty()) {
        switch_chat_scope(message.scope);
        match_chat_editor_.replace(message.text);
        chat_drafts_[static_cast<int>(message.scope)] = message.text;
        if (message.scope == MatchChatScope::private_chat) {
            chat_reply_target = message.target;
            const auto person = std::ranges::find(chat_people, message.target, &ChatPerson::id);
            chat_reply_name = person == chat_people.end() ? std::string{} : person->name;
        }
    } else {
        chat_failures_.push_back(message);
        if (chat_failures_.size() > LobbyChat::max_lines) chat_failures_.pop_front();
    }
}

void Menus::set_chat_settings_viewport(ChatSettingsViewport viewport, const ChatHudLayout& layout,
                                       int generation)
{
    std::lock_guard lock(chat_settings_viewport_mutex_);
    if (generation != chat_generation_.load()) return;
    chat_settings_viewport_ = viewport;
    chat_layout_ = layout;
}

void Menus::publish_chat_view(ChatHudView& view, int length)
{
    if (match_chat_open()) {
        if (chat_tab_ == -1) chat_unread_.fill(0);
        else chat_unread_[chat_tab_] = 0;
    }
    view.settings = settings_.chat;
    view.features = chat_features;
    if (chat_people_open) view.people = chat_people;
    view.servers = chat_servers;
    view.input = chat_input_;
    view.selected = chat_selected_;
    view.unread = chat_unread_;
    view.own_name = chat_player_name();
    view.find = chat_find;
    view.current_server = chat_current_server;
    if (std::chrono::steady_clock::now() < chat_join_until_) view.confirm_join = chat_join_code_;
    if (chat_failures_.size() == 1) view.failed = "Restore failed message";
    else if (!chat_failures_.empty())
        view.failed = std::format("Restore failed messages ({})", chat_failures_.size());
    view.recipient = chat_reply_name;
    view.group = chat_group_;
    view.supporter = supporter_;
    view.locale = player_screens_ ? &player_screens_->locale_catalog() : nullptr;
    view.gradient = gradient_;
    view.gradient_draft = gradient_draft_;
    view.gradient_open = gradient_open_;
    view.gradient_saving = pending_gradient_.has_value();
    view.gradient_point = gradient_point_;
    view.gradient_error = gradient_error_;
    view.tab = chat_tab_;
    if (view.tab >= 0 && !chat_channel_visible(settings_.chat, static_cast<MatchChatScope>(view.tab),
                                               view.round_live)) view.tab = -1;
    view.generation = chat_generation_.load();
    view.limit = length > 0 ? length : 500;
    view.people_open = chat_people_open;
    view.people_scroll = chat_people_scroll_;
    view.pointer_x = chat_pointer_x_;
    view.pointer_y = chat_pointer_y_;
    view.report_confirm = chat_report_confirm_;
    view.blocked = chat_blocked(settings_.chat, chat_selected_.sender);
    view.quiet = chat_quiet(chat_selected_.sender);
    view.online = chat_online;
    view.select_all = match_chat_editor_.selected;
}

void Menus::count_chat_unread(MatchChatScope scope, int count)
{
    auto& unread = chat_unread_[static_cast<int>(scope)];
    unread = std::min(unread + count, 99);
}

void Menus::remember_chat_authors(const LobbyChat& history, LobbyChat::Added added)
{
    const auto& lines = history.lines();
    const auto first = lines.end() - static_cast<std::ptrdiff_t>(std::min(lines.size(), added.lines));
    for (auto it = first; it != lines.end(); ++it) {
        if (it->you || it->sender.empty()) continue;
        const auto previous = std::ranges::find(chat_authors_, it->sender, &ChatPerson::id);
        if (previous != chat_authors_.end()) chat_authors_.erase(previous);
        chat_authors_.push_back({it->sender, std::string(chat_display_name(*it))});
        if (chat_authors_.size() > LobbyChat::max_lines) chat_authors_.erase(chat_authors_.begin());
    }
}

void Menus::absorb_chat_servers(const nlohmann::json& response)
{
    if (!response.is_object()) return;
    const auto servers = response.find("servers");
    if (servers == response.end() || !servers->is_array()) return;
    for (const auto& row : *servers) {
        if (!row.is_object() || !row.contains("code") || !row["code"].is_string()) continue;
        ChatLiveServer server;
        server.code = row["code"].get<std::string>();
        server.closed = row.contains("closed") && row["closed"] == true;
        server.joinable = row.contains("joinable") && row["joinable"] == true;
        if (row.contains("label") && row["label"].is_string()) server.label = row["label"].get<std::string>();
        const auto target = std::ranges::find(chat_servers, server.code, &ChatLiveServer::code);
        if (target != chat_servers.end()) chat_servers.erase(target);
        chat_servers.push_back(std::move(server));
        if (chat_servers.size() > 100) chat_servers.erase(chat_servers.begin());
    }
}

void Menus::request_chat_servers(nlohmann::json& request, const LobbyChat& history) const
{
    std::vector<std::string> codes;
    for (auto it = history.lines().rbegin(); it != history.lines().rend() && codes.size() < 10; ++it) {
        if (!it->server_code.empty() && std::ranges::find(codes, it->server_code) == codes.end())
            codes.push_back(it->server_code);
    }
    if (!codes.empty()) request["servers"] = codes;
}

void Menus::finish_chat_report(const MatchChatMessage& message)
{
    if (!settings_.chat.block_after_report || chat_blocked(settings_.chat, message.target)) return;
    settings_.chat.blocked.push_back({message.target, message.text});
    save();
}

void Menus::join_chat_server(const std::string& code)
{
    const auto now = std::chrono::steady_clock::now();
    const auto server = std::ranges::find(chat_servers, code, &ChatLiveServer::code);
    const bool confirm = chat_join_code_ == code && now < chat_join_until_;
    const auto decision = chat_join_decision(server == chat_servers.end() ? nullptr : &*server,
                                             chat_current_server, chat_online, confirm);
    if (decision == ChatJoin::join) chat_join.emplace(code, true);
    else if (decision == ChatJoin::confirm) {
        chat_join_code_ = code;
        chat_join_until_ = now + std::chrono::seconds(3);
    }
}

bool Menus::chat_mouse(unsigned message, WPARAM wp, LPARAM lp, bool history_only)
{
    if (message == WM_MOUSEWHEEL) {
        if (history_only) {
            const auto window = static_cast<HWND>(window_);
            POINT cursor{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT bounds{};
            if (!ScreenToClient(window, &cursor) || !GetClientRect(window, &bounds) ||
                bounds.right <= 0 || bounds.bottom <= 0 || !PtInRect(&bounds, cursor)) return false;
            std::lock_guard lock(chat_settings_viewport_mutex_);
            const auto& viewport = chat_settings_viewport_;
            const float x = cursor.x * viewport.backbuffer_width / bounds.right - viewport.x;
            const float y = cursor.y * viewport.backbuffer_height / bounds.bottom - viewport.y;
            if (!ChatRect{0, 0, viewport.width, viewport.height}.contains(x, y) ||
                !chat_layout_.scroll_history.contains(x, y)) return false;
            chat_input_.wheel += GET_WHEEL_DELTA_WPARAM(wp);
        } else if (chat_people_open) {
            chat_people_scroll_ = std::clamp(chat_people_scroll_ - GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA,
                                            0, std::max(0, static_cast<int>(chat_people.size()) - 9));
        } else {
            chat_input_.wheel += GET_WHEEL_DELTA_WPARAM(wp);
        }
        return true;
    }
    if (message != WM_LBUTTONDOWN && message != WM_LBUTTONUP && message != WM_MOUSEMOVE) return false;
    ChatSettingsViewport viewport;
    ChatHudLayout layout;
    {
        std::lock_guard lock(chat_settings_viewport_mutex_);
        viewport = chat_settings_viewport_;
        if (message == WM_LBUTTONDOWN) layout = chat_layout_;
    }
    RECT bounds{};
    if (viewport.width <= 0 || !GetClientRect(static_cast<HWND>(window_), &bounds) ||
        bounds.right <= 0 || bounds.bottom <= 0) return false;
    const float x = GET_X_LPARAM(lp) * viewport.backbuffer_width / bounds.right - viewport.x;
    const float y = GET_Y_LPARAM(lp) * viewport.backbuffer_height / bounds.bottom - viewport.y;
    chat_pointer_x_ = x;
    chat_pointer_y_ = y;
    if (chat_input_.dragging) {
        chat_input_.drag = (y - chat_drag_track_.top) / (chat_drag_track_.bottom - chat_drag_track_.top);
        ++chat_input_.drag_revision;
        if (message == WM_LBUTTONUP) chat_input_.dragging = false;
        return true;
    }
    const auto update_wheel = [&] {
        constexpr float turn = 2.f * std::numbers::pi_v<float>;
        const float dx = x - (gradient_wheel_.left + gradient_wheel_.right) * .5f;
        const float dy = y - (gradient_wheel_.top + gradient_wheel_.bottom) * .5f;
        const float saturation = std::min(1.f, 2.f * std::hypot(dx, dy) /
            (gradient_wheel_.right - gradient_wheel_.left));
        const float hue = (std::atan2(dy, dx) + turn) / turn;
        float r, g, b;
        ImGui::ColorConvertHSVtoRGB(hue, saturation, 1.f, r, g, b);
        const auto channel = [](float value) { return std::uint32_t(std::lround(144 + value * 111)); };
        gradient_draft_[gradient_point_] = (channel(r) << 16) | (channel(g) << 8) | channel(b);
    };
    if (gradient_dragging_) {
        update_wheel();
        if (message == WM_LBUTTONUP) gradient_dragging_ = false;
        return true;
    }
    if (message != WM_LBUTTONDOWN) return false;
    for (auto it = layout.hits.rbegin(); it != layout.hits.rend(); ++it) {
        if (!it->rect.contains(x, y)) continue;
        if (it->action == ChatAction::gradient_wheel) {
            const float radius = (it->rect.right - it->rect.left) * .5f;
            if (std::hypot(x - it->rect.left - radius, y - it->rect.top - radius) <= radius) {
                gradient_wheel_ = it->rect;
                gradient_dragging_ = true;
                update_wheel();
            }
        } else if (it->action == ChatAction::scroll) {
            chat_drag_track_ = it->rect;
            const auto& thumb = layout.scroll_thumb;
            const float thumb_height = thumb.bottom - thumb.top;
            const float grab = y >= thumb.top && y < thumb.bottom ? y - thumb.top : thumb_height * .5f;
            chat_drag_track_.top += grab;
            chat_drag_track_.bottom += grab - thumb_height;
            if (chat_drag_track_.bottom <= chat_drag_track_.top) return true;
            chat_input_.dragging = true;
            chat_input_.drag = (y - chat_drag_track_.top) / (chat_drag_track_.bottom - chat_drag_track_.top);
            ++chat_input_.drag_revision;
        } else {
            click_chat(*it);
        }
        return true;
    }
    if (!layout.box.contains(x, y)) {
        gradient_open_ = false;
        match_chat_settings_open_ = false;
        chat_people_open = false;
        chat_selected_ = {};
        chat_report_confirm_ = false;
    }
    return true;
}

void Menus::click_chat(ChatHit hit)
{
    const auto now = std::chrono::steady_clock::now();
    switch (hit.action) {
    case ChatAction::supporter_link:
        ShellExecuteW(nullptr, L"open", L"https://ko-fi.com/bambooz", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ChatAction::gradient_panel:
        if (!supporter_) break;
        gradient_open_ = !gradient_open_;
        if (gradient_open_) {
            gradient_draft_ = gradient_[0] ? gradient_ : name_gradient_presets[0];
            gradient_point_ = 0;
            gradient_error_.clear();
        }
        break;
    case ChatAction::gradient_preset:
        gradient_draft_.colors = name_gradient_presets[hit.value].colors;
        break;
    case ChatAction::gradient_point:
        gradient_point_ = hit.value;
        break;
    case ChatAction::gradient_animate:
        gradient_draft_.animated = !gradient_draft_.animated;
        break;
    case ChatAction::gradient_speed:
        gradient_draft_.motion.speed = std::clamp(gradient_draft_.motion.speed + hit.value,
            NameMotion::min_speed, NameMotion::max_speed);
        break;
    case ChatAction::gradient_scale:
        gradient_draft_.motion.scale = std::clamp(gradient_draft_.motion.scale + hit.value,
            NameMotion::min_scale, NameMotion::max_scale);
        break;
    case ChatAction::gradient_direction:
        gradient_draft_.motion.right = !gradient_draft_.motion.right;
        break;
    case ChatAction::gradient_reset:
        gradient_draft_.motion = {};
        break;
    case ChatAction::gradient_save:
    case ChatAction::gradient_clear:
        if (supporter_ && !pending_gradient_) {
            pending_gradient_ = hit.action == ChatAction::gradient_save ? gradient_draft_ : NameGradient{};
            gradient_error_.clear();
        }
        break;
    case ChatAction::settings:
        gradient_open_ = false;
        match_chat_settings_open_ = !match_chat_settings_open_;
        chat_people_open = false;
        chat_selected_ = {};
        break;
    case ChatAction::group:
        gradient_open_ = false;
        chat_group_ = static_cast<ChatGroup>(hit.value);
        break;
    case ChatAction::option:
        step_chat_option(settings_.chat, chat_options[std::abs(hit.value) - 1], hit.value < 0 ? -1 : 1);
        save();
        break;
    case ChatAction::swatch:
        settings_.chat_name_rgb = chat_swatches[hit.value];
        save();
        break;
    case ChatAction::default_color:
        settings_.chat_name_rgb = 0;
        save();
        break;
    case ChatAction::keep_visible:
        settings_.keep_match_chat_visible = !settings_.keep_match_chat_visible;
        save();
        break;
    case ChatAction::tab:
        chat_tab_ = hit.value;
        if (hit.value >= 0) switch_chat_scope(static_cast<MatchChatScope>(hit.value));
        break;
    case ChatAction::people:
        chat_people_open = !chat_people_open;
        chat_people_scroll_ = 0;
        match_chat_settings_open_ = false;
        chat_selected_ = {};
        break;
    case ChatAction::person:
        chat_selected_ = std::move(hit);
        chat_report_confirm_ = false;
        chat_people_open = false;
        match_chat_settings_open_ = false;
        break;
    case ChatAction::message:
        chat_tab_ = static_cast<int>(MatchChatScope::private_chat);
        switch_chat_scope(MatchChatScope::private_chat);
        chat_reply_target = hit.sender;
        chat_reply_name = hit.name;
        chat_reply_line_ = 0;
        chat_people_open = false;
        chat_selected_ = {};
        break;
    case ChatAction::reply:
        chat_tab_ = static_cast<int>(hit.scope);
        switch_chat_scope(hit.scope);
        if (hit.scope == MatchChatScope::private_chat) {
            chat_reply_target = hit.sender;
            chat_reply_name = hit.name;
        }
        chat_reply_line_ = hit.id;
        chat_selected_ = {};
        break;
    case ChatAction::copy:
        copy_chat(hit.text);
        chat_selected_ = {};
        break;
    case ChatAction::quiet:
        if (!hit.value) chat_quiet_players_.erase(hit.sender);
        else if (hit.value < 0) {
            chat_quiet_players_[hit.sender] = std::chrono::steady_clock::time_point::max() -
                std::chrono::seconds(hit.value == -1 ? 1 : 0);
        } else {
            chat_quiet_players_[hit.sender] = now + std::chrono::minutes(hit.value);
        }
        break;
    case ChatAction::block:
        if (chat_blocked(settings_.chat, hit.sender)) {
            std::erase_if(settings_.chat.blocked, [&](const auto& entry) { return entry.id == hit.sender; });
        } else {
            settings_.chat.blocked.push_back({hit.sender, hit.name});
        }
        save();
        break;
    case ChatAction::report:
        if (std::exchange(chat_report_confirm_, true) && !match_chat_outbox_) {
            match_chat_outbox_ = MatchChatMessage{hit.scope, hit.name, 0, hit.sender, hit.id, "reportChat"};
            chat_report_confirm_ = false;
            chat_selected_ = {};
        }
        break;
    case ChatAction::server:
        join_chat_server(hit.sender);
        break;
    case ChatAction::join:
        if (chat_join_code_ == hit.sender && now < chat_join_until_) chat_join.emplace(hit.sender, false);
        else {
            chat_join_code_ = hit.sender;
            chat_join_until_ = now + std::chrono::seconds(3);
        }
        break;
    case ChatAction::retry:
        if (!chat_failures_.empty()) {
            auto failed = std::move(chat_failures_.front());
            chat_failures_.pop_front();
            switch_chat_scope(failed.scope);
            if (!match_chat_editor_.text.empty()) {
                MatchChatMessage replaced{match_chat_scope_, match_chat_editor_.text, settings_.chat_name_rgb};
                if (match_chat_scope_ == MatchChatScope::private_chat) replaced.target = chat_reply_target;
                replaced.reply_to = chat_reply_line_;
                chat_failures_.push_back(std::move(replaced));
            }
            if (failed.scope == MatchChatScope::private_chat) {
                chat_reply_target = failed.target;
                const auto person = std::ranges::find(chat_people, failed.target, &ChatPerson::id);
                chat_reply_name = person == chat_people.end() ? std::string{} : person->name;
            }
            match_chat_editor_.replace(std::move(failed.text));
            chat_reply_line_ = failed.reply_to;
        }
        break;
    case ChatAction::newest:
        chat_input_.oldest = false;
        ++chat_input_.jump;
        break;
    case ChatAction::expand:
        if (chat_expanded && *chat_expanded == std::pair(hit.scope, hit.id)) chat_expanded.reset();
        else chat_expanded.emplace(hit.scope, hit.id);
        break;
    case ChatAction::find: chat_input_.find += hit.value; break;
    default: break;
    }
}

} // namespace aimval
