#include "menus.hpp"
#include "buy_menu_input.hpp"
#include "loading_motion.hpp"
#include "online_session.hpp"
#include "lobby_http.hpp"
#include <shellapi.h>
#include "player_screens.hpp"

#include "../installer_common/theme.hpp"
#include "av/core/json.hpp"
#include "av/net/map_assets.hpp"
#include "av/platform/window.hpp"
#include "av/render/d3d11_renderer.hpp"
#include "av/sim/scene_doc.hpp"
#include "creator_map.hpp"
#include "lobby_art.hpp"
#include "updates.hpp"

#include <commctrl.h>
#include <commdlg.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <format>
#include <random>
#include <stdexcept>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace aimval {

std::string DrillResult::record_text(double value) const
{
    return timed_records ? std::format("{:.2f} s", value) : std::format("{:.0f}", value);
}

namespace {
namespace theme = av::installer::theme;
constexpr const char* ranks[]{
    "Iron", "Bronze", "Silver", "Gold", "Platinum",
    "Diamond", "Ascendant", "Immortal", "Radiant"
};
constexpr const char* types[]{"All types", "Aim", "Hold", "Flash", "Moment"};
constexpr std::string_view type_ids[]{"", "aim", "hold", "flash", "moment"};
constexpr float control_height = 32;
std::wstring duel_lobby_override;
bool capture_duel_panel{};
bool capture_combat_report_fixture{};
bool capture_duel_summary_fixture{};
std::string lobby_capture_view_mode;
std::string account_capture_view_mode;

std::string menu_utf8(std::wstring_view text)
{
    if (text.empty()) return {};
    const int size = static_cast<int>(text.size());
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size,
                                          nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string result(count, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, result.data(), count,
                        nullptr, nullptr);
    return result;
}

std::wstring menu_wide(std::string_view text)
{
    if (text.empty()) return {};
    const int size = static_cast<int>(text.size());
    const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), size, nullptr, 0);
    if (count <= 0) return {};
    std::wstring result(count, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), size, result.data(), count);
    return result;
}

void cache_discord_avatar(const std::filesystem::path& profile_directory, const nlohmann::json& profile)
{
    if (profile_directory.empty() || !profile.is_object()) return;
    const auto id = profile.value("discordId", std::string{});
    const auto hash = profile.value("discordAvatar", std::string{});
    if (id.empty() || hash.empty() || id.find_first_not_of("0123456789") != std::string::npos ||
        hash.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
            std::string::npos) return;
    const std::wstring path = L"/avatars/" + std::wstring(id.begin(), id.end()) + L"/" +
        std::wstring(hash.begin(), hash.end()) + L".png?size=128";
    Http session(WinHttpOpen(L"AimVal", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 3000, 3000, 3000, 5000)) return;
    Http connection(WinHttpConnect(session.get(), L"cdn.discordapp.com", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return;
    Http request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
                                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    WINHTTP_FLAG_SECURE));
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return;
    DWORD status = 0, length = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX) ||
        status != 200) return;
    std::vector<unsigned char> bytes;
    for (;;) {
        DWORD count = 0;
        unsigned char buffer[4096];
        if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &count) || !count) break;
        bytes.insert(bytes.end(), buffer, buffer + count);
        if (bytes.size() > 2 * 1024 * 1024) return;
    }
    static constexpr unsigned char signature[]{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (bytes.size() <= sizeof(signature) ||
        !std::equal(std::begin(signature), std::end(signature), bytes.begin())) return;
    write_account_file(profile_directory / L"discord-avatar.png", bytes.data(), bytes.size());
}
std::optional<std::array<int, 2>> menu_capture_size;

ImVec4 ink(COLORREF value)
{
    return {GetRValue(value) / 255.f, GetGValue(value) / 255.f,
            GetBValue(value) / 255.f, 1};
}

void set_theme()
{
    auto& style = ImGui::GetStyle();
    for (auto& color : style.Colors) {
        color = ink(theme::border);
    }
    style.Colors[ImGuiCol_Text] = ink(theme::text);
    style.Colors[ImGuiCol_TextDisabled] = ink(theme::muted);
    style.Colors[ImGuiCol_WindowBg] = ink(theme::background);
    style.Colors[ImGuiCol_ChildBg] = ink(theme::panel);
    style.Colors[ImGuiCol_PopupBg] = ink(theme::panel);
    style.Colors[ImGuiCol_ScrollbarBg] = ink(theme::panel);
    style.Colors[ImGuiCol_TableRowBg] = ink(theme::panel);
    style.Colors[ImGuiCol_TableHeaderBg] = ink(theme::raised);
    for (auto color : {ImGuiCol_Button, ImGuiCol_FrameBg,
                      ImGuiCol_Tab, ImGuiCol_TableRowBgAlt, ImGuiCol_ScrollbarGrab}) {
        style.Colors[color] = ink(theme::raised);
    }
    for (auto color : {ImGuiCol_ButtonHovered, ImGuiCol_FrameBgHovered, ImGuiCol_HeaderHovered,
                      ImGuiCol_TabHovered, ImGuiCol_FrameBgActive, ImGuiCol_HeaderActive,
                      ImGuiCol_ScrollbarGrabHovered, ImGuiCol_ScrollbarGrabActive}) {
        style.Colors[color] = ink(theme::hover);
    }
    style.Colors[ImGuiCol_ButtonActive] = ink(theme::border);
    style.Colors[ImGuiCol_Header] = ink(theme::border);
    style.Colors[ImGuiCol_TabSelected] = ink(theme::hover);
    style.Colors[ImGuiCol_CheckMark] = ink(theme::accent);
    style.Colors[ImGuiCol_SliderGrab] = ink(theme::dim);
    style.Colors[ImGuiCol_SliderGrabActive] = ink(theme::dim);
    style.Colors[ImGuiCol_TextSelectedBg] = ink(theme::border);
    style.Colors[ImGuiCol_NavCursor] = ink(theme::accent_hover);
    style.WindowPadding = {24, 20};
    style.FramePadding = {10, 8};
    style.ItemSpacing = {10, 8};
    style.CellPadding = {10, 3};
    style.FrameRounding = 4;
    style.ChildRounding = 4;
    style.PopupRounding = 4;
    style.WindowBorderSize = 0;
    style.FrameBorderSize = 1;
}

LRESULT CALLBACK menu_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp,
                           UINT_PTR id, DWORD_PTR data)
{
    auto& menus = *reinterpret_cast<Menus*>(data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(window, menu_proc, id);
    }
    if (menus.message(msg, wp, lp)) {
        return msg == WM_XBUTTONDOWN ? TRUE : 0;
    }
    return DefSubclassProc(window, msg, wp, lp);
}

std::string bound_key_name(unsigned vk)
{
    switch (vk) {
    case 0: return "Unbound";
    case VK_LBUTTON: return "Mouse 1";
    case VK_RBUTTON: return "Mouse 2";
    case VK_MBUTTON: return "Mouse 3";
    case VK_XBUTTON1: return "Mouse 4";
    case VK_XBUTTON2: return "Mouse 5";
    case 255: return "Wheel up";
    case 256: return "Wheel down";
    }
    const auto scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    char name[32]{};
    const auto code = ((scan & 0xff) << 16) | ((scan & 0xff00) ? (1 << 24) : 0);
    return GetKeyNameTextA(code, name, sizeof(name)) ? name : std::to_string(vk);
}
}

std::string key_name(unsigned vk) { return bound_key_name(vk); }

bool Menus::button(const char* text, float width, bool primary)
{
    if (primary) {
        ImGui::PushStyleColor(ImGuiCol_Text, ink(theme::background));
        ImGui::PushStyleColor(ImGuiCol_Button, ink(theme::accent));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ink(theme::accent_hover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ink(theme::pressed));
    }
    const bool clicked = ImGui::Button(text, {width, control_height});
    if (primary) {
        ImGui::PopStyleColor(4);
    }
    return clicked;
}

void Menus::configure_duel_panel(std::wstring lobby, bool capture,
                                 std::optional<std::array<int, 2>> capture_size)
{
    duel_lobby_override = std::move(lobby);
    capture_duel_panel = capture;
    menu_capture_size = capture_size;
}

void Menus::configure_combat_report_fixture(bool enabled)
{
    capture_combat_report_fixture = enabled;
}

void Menus::configure_duel_summary_fixture(bool enabled)
{
    capture_duel_summary_fixture = enabled;
}

void Menus::configure_lobby_capture(std::string view)
{
    lobby_capture_view_mode = std::move(view);
}

void Menus::configure_account_capture(std::string view)
{
    account_capture_view_mode = std::move(view);
}

std::string_view Menus::lobby_capture_view()
{
    return lobby_capture_view_mode;
}

namespace {

av::sim::DuelSessionSummary duel_summary_fixture()
{
    av::sim::DuelSessionSummary summary;
    summary.session = "fixture";
    summary.map = "ascent";
    summary.opponent = "Rival";
    summary.scenes = 6;
    summary.wins = 4;
    summary.losses = 1;
    summary.draws = 1;
    summary.skipped = 0;
    summary.damageDealt = 52000;
    summary.damageTaken = 31000;
    summary.hits = {9, 24, 5};
    summary.reactionMs = 198;
    summary.ownReaction = {196, 6, 0};
    summary.opponentReaction = {214, 5, 1};
    summary.timeToKillMs = 438;
    summary.firstShotAccuracy = 0.67;
    summary.counterStrafeRate = 0.5;
    constexpr std::array outcomes{av::sim::DuelOutcome::elimination,
                                  av::sim::DuelOutcome::elimination,
                                  av::sim::DuelOutcome::timeout,
                                  av::sim::DuelOutcome::elimination,
                                  av::sim::DuelOutcome::elimination,
                                  av::sim::DuelOutcome::elimination};
    for (std::size_t i = 0; i < outcomes.size(); ++i) {
        av::sim::DuelSceneRecord round;
        round.session = summary.session;
        round.mapGeneration = 1;
        round.scene = static_cast<std::uint32_t>(i + 1);
        round.sceneId = std::format("ascent-{}", i + 1);
        round.map = summary.map;
        round.opponent = summary.opponent;
        round.won = outcomes[i] == av::sim::DuelOutcome::elimination && i != 1;
        round.outcome = outcomes[i];
        round.damageDealt = 8500 + static_cast<std::int64_t>(i) * 400;
        round.damageTaken = 4200 + static_cast<std::int64_t>(i) * 250;
        round.hits = {1 + static_cast<std::int64_t>(i % 3),
                      3 + static_cast<std::int64_t>(i % 4),
                      static_cast<std::int64_t>(i % 2)};
        round.reactionMs = 170.0 + static_cast<double>(i) * 15;
        round.opponentReactionMs = 190.0 + static_cast<double>(i) * 12;
        round.timeToKillMs = 380.0 + static_cast<double>(i) * 30;
        round.firstShotHit = i % 3 != 1;
        round.counterStrafe = i % 2 == 0;
        summary.rounds.push_back(std::move(round));
    }
    return summary;
}

}

Menus::Menus(const av::D3D11Renderer& renderer, void* window, std::filesystem::path file,
             PlayerSettings settings, Screen initial, int initial_tab, bool use_rml,
             std::optional<std::string> movement_ruleset)
    : update_watcher(av::executable_folder()), window_(window), path_(std::move(file)), settings_(std::move(settings)),
      default_settings_(settings_),
      session_movement_ruleset_(std::move(movement_ruleset)),
      ui_prefs_path_(ui_preferences_path(path_)),
      ui_prefs_(load_ui_preferences(ui_prefs_path_)), screen_(initial),
      settings_tab_(initial_tab), use_rml_(use_rml && !has_imgui_preference(path_))
{
    enforce_competitive_lighting(settings_);
    enforce_competitive_lighting(default_settings_);
    duel_own_color = std::clamp(settings_.duel_color, 0, 7);
    duel_name = settings_.duel_name;
    const auto data = av::executable_folder() / "data";
    settings_.profile_directory = default_settings_.profile_directory = path_.parent_path();
    account_capture_view_ = account_capture_view_mode;
    if (lobby_capture_view_mode == "practice-pause" || lobby_capture_view_mode == "practice-collection") {
        practice_held_key_ = "vandal";
        if (lobby_capture_view_mode == "practice-collection") return_to_ = Screen::pause;
    }
    if (account_capture_view_.empty()) {
        account_profile_ = load_account_profile(account_directory());
        const auto token = TokenStore::load(account_token_path(account_directory()));
        if (token.empty()) {
            account_profile_.signed_in = false;
        } else {
            const auto endpoint = lobby_url(duel_lobby_override, _wgetenv(L"AIMVAL_LOBBY_URL"));
            if (!endpoint.empty()) {
                account_.endpoint = endpoint;
                lobby_identity.set(endpoint, token);
            }
            account_profile_.signed_in = true;
            if (!account_profile_.discord_id.empty())
                duel_name = account_profile_.effective_name();
            account_request({{"op", "me"}});
        }
    } else if (account_capture_view_ == "modal") {
        account_profile_ = {};
    } else if (account_capture_view_ == "duels-signed-out") {
        account_profile_ = {};
        account_profile_.first_launch_seen = true;
    } else if (account_capture_view_ == "card" || account_capture_view_ == "panel") {
        account_profile_ = {};
        account_profile_.discord_id = "123456789012345678";
        account_profile_.username = "avery";
        account_profile_.global_name = "Avery";
        account_profile_.signed_in = true;
        account_profile_.first_launch_seen = true;
        std::error_code exists_error;
        if (std::filesystem::is_regular_file(account_directory() / L"avatar.png", exists_error))
            account_profile_.avatar_file = "avatar.png";
        account_panel_open_ = account_capture_view_ == "panel";
        duel_name = account_profile_.effective_name();
    }
    const auto duel_rules = av::read_json(data / "rulesets/duels.json");
    buy_data_["armor"] = av::read_json(data / "rulesets/upstream-drills.json")
        .at("combat").at("armor");
    // Named, so the range below does not walk a destroyed temporary.
    const auto weapon_rules = av::read_json(data / "rulesets/upstream-weapons.json");
    for (const auto& weapon : weapon_rules.at("weapons")) {
        auto& stats = buy_data_["weapons"][weapon.at("id").get<std::string>()];
        for (const auto* key : {"fireRatePerSecond", "magazineSize", "pelletsPerShot",
                                "reloadSeconds", "baseRunSpeedMetersPerSecond",
                                "damageByDistance"}) {
            stats[key] = weapon.at(key);
        }
    }
    for (const auto& tier : duel_rules.at("loadouts")) {
        duel_weapon_tiers_.emplace_back(tier.at("name").get<std::string>(),
                                       tier.at("weapons").get<std::vector<std::string>>());
    }
    if (settings_.duel_map != "random" && !av::net::is_duel_map(settings_.duel_map)) {
        settings_.duel_map = "ascent";
    }
    if (capture_combat_report_fixture) {
        combat_report_ = combat_report_fixture();
    }
    if (capture_duel_summary_fixture) {
        duel_summary_ = duel_summary_fixture();
    }
    if (lobby_capture_view_mode == "playlist-result" || lobby_capture_view_mode == "replay") {
        result_.seconds = 42.3;
        result_.score = 1850.0;
        result_.hit_rate = 0.64;
        result_.kills = 18;
        result_.end_reason = "cleared";
        result_.rank = 4;
    }
    if (lobby_capture_view_mode == "replay") {
        PracticeTimeline timeline;
        av::sim::DrillBot enemy;
        enemy.id = 1;
        enemy.position = {4, 0, 6};
        for (std::uint64_t tick = 0; tick <= 1280; tick += 128) {
            timeline.record(tick, {static_cast<double>(tick) / 320.0, 0, 0}, 0,
                            std::span<const av::sim::DrillBot>(&enemy, 1), tick == 640);
        }
        set_practice_timeline(std::move(timeline));
        practice_playback_.seek(practice_timeline_, 500);
        replay_open_ = true;
    }
    if (settings_.duel_weapon != "any" && !std::ranges::any_of(duel_weapon_tiers_, [&](const auto& tier) {
            return settings_.duel_weapon == "random-" + tier.first ||
                   std::ranges::find(tier.second, settings_.duel_weapon) != tier.second.end();
        })) {
        settings_.duel_weapon = "vandal";
    }
    const auto catalog = av::read_json(data / "ui/drills.json");
    for (const auto& row : catalog) {
        drills_.push_back({
            row.at("id"),
            row.at("name"),
            row.at("map"),
            row.at("type"),
            row.at("weapon"),
            row.at("file"),
            row.value("playCount", std::int64_t{0}),
            row.value("sort", std::int64_t{0}),
            row.value("description", std::string{}),
            row.value("buyMenu", true),
            row.value("duration", 0.0),
            row.value("trackNoFire", false),
            false,
        });
    }
    drills_.push_back({
        "aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json",
        0, 9999, {}, true, 0.0, false, false
    });
    catalog_size_ = drills_.size();
    refresh_creator_drills();
    maps_ = {"*", ""};
    map_names_ = {"All maps", "Arena"};
    const auto maps = av::read_json(data / "maps.json").at("maps");
    for (const auto& [id, map] : maps.items()) {
        maps_.push_back(id);
        map_names_.push_back(map.at("name"));
    }
    IMGUI_CHECKVERSION();
    context_ = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NoMouseCursorChange;
    const auto windows = _wgetenv(L"WINDIR");
    if (windows) {
        const auto font = std::filesystem::path(windows) / "Fonts/bahnschrift.ttf";
        if (std::filesystem::exists(font)) {
            io.Fonts->AddFontFromFileTTF(font.string().c_str(), theme::body + 1.f);
            io.Fonts->AddFontFromFileTTF(font.string().c_str(), theme::heading);
        }
    }
    set_theme();
    const auto hwnd = static_cast<HWND>(window_);
    if (menu_capture_size && !SetWindowPos(hwnd, nullptr, 0, 0, (*menu_capture_size)[0],
        (*menu_capture_size)[1], SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER)) {
        ImGui::DestroyContext(context_);
        throw std::runtime_error("Cannot size the AimVal menu capture");
    }
    const bool win32 = ImGui_ImplWin32_Init(hwnd);
    const bool dx11 = win32 && ImGui_ImplDX11_Init(renderer.device(), renderer.context());
    if (!dx11 || !SetWindowSubclass(hwnd, menu_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        if (dx11) {
            ImGui_ImplDX11_Shutdown();
        }
        if (win32) {
            ImGui_ImplWin32_Shutdown();
        }
        ImGui::DestroyContext(context_);
        throw std::runtime_error("Cannot initialize AimVal menus");
    }
}

Menus::~Menus()
{
    RemoveWindowSubclass(static_cast<HWND>(window_), menu_proc, 1);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext(context_);
}

namespace {
StartupImport startup_import_mode{StartupImport::off};
}

void Menus::configure_startup_import(StartupImport mode) { startup_import_mode = mode; }

StartupImport Menus::startup_import() { return startup_import_mode; }

bool Menus::message(unsigned msg, std::uintptr_t wp, std::intptr_t lp)
{
    if (match_chat_open_.load()) {
        if (msg == WM_CHAR) {
            type_match_chat(wp);
            return true;
        }
        // The Enter that opened chat (Shift+Enter) must come up before Enter can send.
        if (msg == WM_KEYUP && wp == VK_RETURN) match_chat_enter_armed_ = true;
        if (msg == WM_KEYDOWN && wp == VK_RETURN && match_chat_enter_armed_) {
            const auto first = match_chat_text_.find_first_not_of(' ');
            if (first != std::string::npos) match_chat_outbox_ = match_chat_text_.substr(first);
            close_match_chat();
        }
        if (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP)
            return true;
    }
    const bool overlay_visible = match_overlay_visible_.load() || buy_menu_open_.load();
    if (!open() && !overlay_visible) {
        return false;
    }
    if (!open() && overlay_visible) {
        const bool is_buy = buy_menu_open_.load() && !match_overlay_visible_.load();
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            const bool repeat = (lp & (1 << 30)) != 0;
            const auto key = static_cast<unsigned>(wp);
            const auto action = buy_menu_key(is_buy, settings_.binds, key, repeat);
            if (action != BuyMenuKey::pass) {
                if (action == BuyMenuKey::close) request_buy_close(key);
                return true;
            }
            if (key == VK_ESCAPE) {
                if (!repeat) request_match_overlay(MatchOverlayAction::resume);
                return true;
            }
        }
        const bool input = msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN ||
            msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP ||
            msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MOUSEWHEEL ||
            msg == WM_MOUSEHWHEEL || msg == WM_MOUSELEAVE || msg == WM_KEYDOWN ||
            msg == WM_KEYUP || msg == WM_CHAR;
        if (input) {
            std::lock_guard lock(match_message_mutex_);
            match_messages_.push_back({msg, wp, lp});
            return true;
        }
        return false;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        if (!(lp & (1 << 30))) {
            if (!binding_.empty()) {
                binding_.clear();
            } else {
                escape_ = true;
            }
        }
        return true;
    }
    if (!binding_.empty()) {
        unsigned key{};
        switch (msg) {
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
            key = static_cast<unsigned>(wp);
            if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU) {
                key = MapVirtualKeyW((lp >> 16 & 0xff) | (lp & (1 << 24) ? 0xe000 : 0),
                                     MAPVK_VSC_TO_VK_EX);
            }
            break;
        case WM_LBUTTONDOWN: key = VK_LBUTTON; break;
        case WM_RBUTTONDOWN: key = VK_RBUTTON; break;
        case WM_MBUTTONDOWN: key = VK_MBUTTON; break;
        case WM_XBUTTONDOWN: key = GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
            break;
        case WM_MOUSEWHEEL: key = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 255 : 256; break;
        }
        if (key) {
            settings_.binds.at(binding_)[bind_slot_] = key == VK_DELETE ? 0 : key;
            for (auto& slot : settings_.binds.at(binding_)) {
                if (slot.is_null()) {
                    slot = 0;
                }
            }
            binding_.clear();
            changed_binding_ = true;
            if (use_rml_ && player_screens_) {
                save();
                player_screens_->invalidate();
            }
            return true;
        }
        return true;
    }
    if (use_rml_ && player_screens_) {
        return player_screens_->message(msg, wp, lp);
    }
    return ImGui_ImplWin32_WndProcHandler(static_cast<HWND>(window_), msg, wp, lp) != 0;
}

void Menus::save()
{
    enforce_competitive_lighting(settings_);
    if (!path_.empty()) {
        try {
            save_player_settings(path_, settings_);
            error_.clear();
        } catch (const std::exception&) {
            error_ = "Could not save AimVal settings.";
        }
    }
}

void Menus::adopt_duel_name(const std::string& name)
{
    duel_name = name;
    // Only a name the player applied is stored. Scripted lobby runs set duel_name directly.
    if (!std::exchange(duel_name_apply_pending_, false)) return;
    if (name.empty() || settings_.duel_name == name) return;
    settings_.duel_name = name;
    save();
}

void Menus::save_ui_prefs()
{
    if (!ui_prefs_path_.empty()) {
        try {
            save_ui_preferences(ui_prefs_path_, ui_prefs_);
            error_.clear();
        } catch (const std::exception&) {
            error_ = "Could not save AimVal UI preferences.";
        }
    }
}

void Menus::set_language(std::string_view code)
{
    ui_prefs_.language = normalize_locale(code);
    if (player_screens_) {
        player_screens_->reload_locale();
    }
}

void Menus::open_agent_picker()
{
    return_to_ = screen_;
    set_screen(Screen::agent_picker);
}

void Menus::finish_creator_recording(const CreatorRecordingLaunch& launch, std::optional<nlohmann::json> take)
{
    if (player_screens_) player_screens_->finish_creator_recording(launch, std::move(take));
    set_screen(Screen::creator);
}

void Menus::set_screen(Screen next)
{
    if (screen_ == Screen::results && next != Screen::results) set_practice_timeline({});
    if (screen_ == Screen::servers && next != screen_) {
        cancel_login();
        account_.page = DuelAccount::Page::servers;
        account_.player = nullptr;
        account_.draft = account_.owner;
    }
    if (next != Screen::playing && next != Screen::settings) {
        match_overlay_.close();
        publish_match_overlay();
        clear_match_messages();
    }
    if (next == Screen::online && duel_return_to_drills_ &&
        (screen_ == Screen::duel_lobby || screen_ == Screen::playing)) {
        next = Screen::drills;
        duel_return_to_drills_ = false;
    }
    if (next == Screen::playing || next == Screen::drills || next == Screen::results || next == Screen::online) {
        practice_held_key_.clear();
    }
    if ((next == Screen::duel_lobby && screen_ != next) ||
        (next == Screen::playing && connecting && screen_ != Screen::duel_lobby)) {
        duel_return_to_drills_ = screen_ == Screen::drills;
    }
    if (next == Screen::drills && next != screen_) duel_list_at_ = {};
    if (next == Screen::duel_lobby && screen_ != next) {
        std::snprintf(duel_name_input_.data(), duel_name_input_.size(), "%s", duel_name.c_str());
    }
    if (screen_ == Screen::playing || next == Screen::playing) {
        auto& io = ImGui::GetIO();
        io.ClearInputKeys();
        io.ClearInputMouse();
        io.ClearEventsQueue();
    }
    if (player_screens_ && next != Screen::playing) {
        player_screens_->invalidate();
    }
    screen_ = next;
    binding_.clear();
}

void Menus::escape()
{
    if (screen_ == Screen::playing) {
        set_screen(Screen::pause);
    }
}

void Menus::publish_match_overlay()
{
    match_overlay_open_ = match_overlay_.open;
    match_overlay_visible_ = match_overlay_.visible();
    match_settings_ = match_overlay_.settings;
}

void Menus::clear_match_messages()
{
    std::lock_guard lock(match_message_mutex_);
    match_messages_.clear();
}

void Menus::open_match_overlay()
{
    match_overlay_.open = true;
    match_overlay_.settings = false;
    publish_match_overlay();
    clear_match_messages();
}

void Menus::close_match_overlay()
{
    match_overlay_.close();
    publish_match_overlay();
    clear_match_messages();
}

void Menus::request_match_overlay(MatchOverlayAction action, std::string map)
{
    std::lock_guard lock(match_message_mutex_);
    match_request_ = {action, std::move(map)};
}

MatchOverlayRequest Menus::poll_match_overlay()
{
    std::lock_guard lock(match_message_mutex_);
    return std::exchange(match_request_, {});
}

void Menus::set_match_controls(MatchOverlayControls value)
{
    std::lock_guard lock(match_message_mutex_);
    match_controls_ = std::move(value);
}

MatchOverlayControls Menus::match_controls()
{
    std::lock_guard lock(match_message_mutex_);
    return match_controls_;
}

void Menus::open_match_settings()
{
    if (!match_overlay_.enter_settings()) {
        return;
    }
    publish_match_overlay();
    return_to_ = Screen::playing;
    set_screen(Screen::settings);
}

void Menus::return_from_settings()
{
    if (match_overlay_.open) {
        match_overlay_.leave_settings();
        publish_match_overlay();
        set_screen(Screen::playing);
        return;
    }
    set_screen(return_to_);
}

void Menus::draw_match_overlay(const av::D3D11Renderer& renderer, double fov,
                               bool reflex_available)
{
    if (!match_overlay_visible_.load()) {
        return;
    }
    std::vector<OverlayMessage> messages;
    {
        std::lock_guard lock(match_message_mutex_);
        messages.swap(match_messages_);
    }
    if (use_rml_ && player_screens_) {
        (void)player_screens_->draw(renderer, Screen::match_overlay, false, fov,
                                    reflex_available);
        for (const auto& message : messages) {
            player_screens_->message(message.message, message.wp, message.lp);
        }
        return;
    }
    auto* previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(context_);
    for (const auto& message : messages) {
        ImGui_ImplWin32_WndProcHandler(static_cast<HWND>(window_), message.message,
                                       message.wp, message.lp);
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    auto& io = ImGui::GetIO();
    io.DisplaySize = {static_cast<float>(renderer.width()),
                      static_cast<float>(renderer.height())};
    ImGui::NewFrame();
    ImGui::GetBackgroundDrawList()->AddRectFilled(
        {0, 0}, io.DisplaySize, IM_COL32(4, 7, 10, 160));
    ImGui::SetNextWindowPos({io.DisplaySize.x * .5f, io.DisplaySize.y * .5f},
                            ImGuiCond_Always, {.5f, .5f});
    ImGui::Begin("Match", nullptr, ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::TextUnformatted("Match");
    ImGui::Spacing();
    if (ImGui::Button("Resume", {260, 36})) {
        request_match_overlay(MatchOverlayAction::resume);
    }
    if (ImGui::Button("Settings", {260, 36})) {
        request_match_overlay(MatchOverlayAction::settings);
    }
    if (ImGui::Button("Leave", {260, 36})) {
        request_match_overlay(MatchOverlayAction::leave);
    }
    const auto controls = match_controls();
    if (controls.duel) {
        if (ImGui::Button("Vote to skip", {260, 36})) request_match_overlay(MatchOverlayAction::skip);
        if (ImGui::BeginCombo("Flag scene", "Choose reason")) {
            for (const auto& [label, action] : {
                std::pair{"Stuck spawn", MatchOverlayAction::flag_stuck},
                std::pair{"Seen at spawn", MatchOverlayAction::flag_seen},
                std::pair{"Unfair angle", MatchOverlayAction::flag_angle},
                std::pair{"Other", MatchOverlayAction::flag_other}}) {
                if (ImGui::Selectable(label)) request_match_overlay(action);
            }
            ImGui::EndCombo();
        }
    }
    if (controls.host) {
        if (ImGui::Button(controls.paused ? "Resume match" : "Pause match", {260, 36}))
            request_match_overlay(controls.paused ? MatchOverlayAction::unpause : MatchOverlayAction::pause);
    }
    if (controls.host || controls.map_picker) {
        const bool can_switch = controls.host || !controls.available_maps.empty();
        if (controls.host) {
            if (match_map_selection_ != "random" &&
                (match_map_selection_ == controls.map ||
                 !av::sim::is_upstream_map(match_map_selection_))) {
                match_map_selection_ = "random";
            }
        } else if (can_switch) {
            if (std::ranges::find(controls.available_maps, match_map_selection_) ==
                controls.available_maps.end()) {
                match_map_selection_ = controls.available_maps.front();
            }
        } else {
            match_map_selection_ = controls.map;
        }
        const std::string preview = controls.host && match_map_selection_ == "random"
            ? "Random"
            : (match_map_selection_.empty() ? "Arena" : map_name(match_map_selection_));
        if (ImGui::BeginCombo("Map", preview.c_str())) {
            if (controls.host) {
                if (ImGui::Selectable("Random", match_map_selection_ == "random"))
                    match_map_selection_ = "random";
                for (const auto id : av::net::duel_map_ids()) {
                    if (id != controls.map && ImGui::Selectable(map_name(std::string(id)),
                                                                 match_map_selection_ == id))
                        match_map_selection_ = id;
                }
            } else if (can_switch) {
                for (const auto& id : controls.available_maps) {
                    if (ImGui::Selectable(map_name(id), match_map_selection_ == id))
                        match_map_selection_ = id;
                }
            } else {
                ImGui::Selectable(preview.c_str(), true);
            }
            ImGui::EndCombo();
        }
        ImGui::BeginDisabled(!can_switch);
        if (ImGui::Button("Switch map", {260, 36}))
            request_match_overlay(MatchOverlayAction::change_map, match_map_selection_);
        ImGui::EndDisabled();
    }
    if (controls.host) {
        if (ImGui::Button("Back to lobby", {260, 36}))
            request_match_overlay(MatchOverlayAction::back_to_lobby);
        if (ImGui::Button("End session", {260, 36}))
            request_match_overlay(MatchOverlayAction::end_session);
    }
    if (!controls.status.empty()) ImGui::TextUnformatted(controls.status.c_str());
    ImGui::End();
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ImGui::SetCurrentContext(previous);
}

void Menus::open_buy_menu()
{
    {
        std::lock_guard lock(buy_mutex_);
        buy_request_.clear();
        buy_close_request_.reset();
    }
    buy_menu_open_ = true;
}

void Menus::close_buy_menu()
{
    buy_menu_open_ = false;
}

void Menus::open_match_chat()
{
    match_chat_text_.clear();
    match_chat_surrogate_ = 0;
    match_chat_enter_armed_ = false;
    match_chat_open_ = true;
}

void Menus::close_match_chat()
{
    match_chat_open_ = false;
    match_chat_text_.clear();
}

void Menus::type_match_chat(std::uintptr_t unit)
{
    type_chat_unit(match_chat_text_, match_chat_surrogate_, unit,
                   duel_chat.supported() ? duel_chat.max_length() : 120);
}

void Menus::set_buy_state(BuyState state)
{
    std::lock_guard lock(buy_mutex_);
    buy_state_ = std::move(state);
}

BuyState Menus::buy_state() const
{
    std::lock_guard lock(buy_mutex_);
    return buy_state_;
}

void Menus::request_buy(std::string item)
{
    if (item.empty()) return;
    std::lock_guard lock(buy_mutex_);
    buy_request_ = std::move(item);
}

std::string Menus::poll_buy()
{
    std::lock_guard lock(buy_mutex_);
    return std::exchange(buy_request_, {});
}

void Menus::request_buy_close(unsigned key)
{
    std::lock_guard lock(buy_mutex_);
    buy_close_request_ = key;
}

std::optional<unsigned> Menus::poll_buy_close()
{
    std::lock_guard lock(buy_mutex_);
    return std::exchange(buy_close_request_, std::nullopt);
}

void Menus::remember_drill_buy(const std::string& drill, std::string_view item,
                               const av::sim::BuyOriginal& original)
{
    const auto at = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    av::sim::remember_buy(settings_.drill_loadouts, drill, item, original, at);
    save();
}

void Menus::draw_buy_menu(const av::D3D11Renderer& renderer, double fov, bool reflex_available)
{
    if (!buy_menu_open_.load()) return;
    std::vector<OverlayMessage> messages;
    {
        std::lock_guard lock(match_message_mutex_);
        messages.swap(match_messages_);
    }
    if (use_rml_ && player_screens_) {
        (void)player_screens_->draw(renderer, Screen::buy_menu, false, fov, reflex_available);
        for (const auto& message : messages) {
            player_screens_->message(message.message, message.wp, message.lp);
        }
        return;
    }
    auto* previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(context_);
    for (const auto& message : messages) {
        ImGui_ImplWin32_WndProcHandler(static_cast<HWND>(window_), message.message,
                                       message.wp, message.lp);
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    auto& io = ImGui::GetIO();
    io.DisplaySize = {static_cast<float>(renderer.width()),
                      static_cast<float>(renderer.height())};
    ImGui::NewFrame();
    ImGui::GetBackgroundDrawList()->AddRectFilled(
        {0, 0}, io.DisplaySize, IM_COL32(4, 7, 10, 160));
    ImGui::SetNextWindowPos({io.DisplaySize.x * .5f, io.DisplaySize.y * .5f},
                            ImGuiCond_Always, {.5f, .5f});
    ImGui::Begin("Buy", nullptr, ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::TextUnformatted("Buy");
    ImGui::SameLine();
    if (ImGui::Button("Close")) request_buy_close();
    ImGui::Spacing();
    const auto state = buy_state();
    if (!state.notice.empty()) ImGui::TextUnformatted(state.notice.c_str());
    int column = 0;
    ImGui::BeginGroup();
    for (const auto& group : av::sim::buy_groups()) {
        if (group.column != column) {
            column = group.column;
            ImGui::EndGroup();
            ImGui::SameLine();
            ImGui::BeginGroup();
        }
        ImGui::TextUnformatted(std::string(group.title).c_str());
        for (const auto item : group.items) {
            const std::string id(item);
            auto label = av::sim::buy_name(id);
            if (id == state.gun || id == state.armor) label += " *";
            if (ImGui::Button((label + "##" + id).c_str(), {130, 28})) {
                request_buy(id);
            }
        }
    }
    ImGui::EndGroup();
    ImGui::End();
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ImGui::SetCurrentContext(previous);
}

bool Menus::should_auto_restart(bool player_died) const
{
    return screen_ == Screen::results && ui_prefs_.should_auto_restart(
        result_.saved_run.has_value(), player_screens_ && player_screens_->playlist_running(), player_died);
}

void Menus::results(DrillResult result)
{
    result_ = result;
    set_screen(Screen::results);
}

void Menus::select_drill(std::string_view file)
{
    launch_config_.workshop.reset();
    auto found = std::ranges::find(drills_, file, &Drill::file);
    if (found == drills_.end()) {
        const std::filesystem::path path(file);
        if (!std::filesystem::is_regular_file(path)) {
            throw std::runtime_error("Unknown drill file: " + std::string(file));
        }
        const auto drill = av::sim::load_drill(path);
        std::string type = std::string(av::sim::to_string(drill.item.type));
        drills_.push_back({
            drill.item.shareCode,
            drill.item.name,
            drill.doc.environment.map.value_or(""),
            type,
            drill.doc.rules.weapon,
            path.string(),
            0,
            0,
            drill.item.description,
            drill.doc.rules.extras.value("buyMenu", true) && drill.doc.rules.weapon != "melee",
            drill.doc.rules.duration,
            drill.doc.rules.extras.value("trackNoFire", false),
            true,
        });
        selected_ = drills_.size() - 1;
        lobby_selection_dirty_ = true;
        return;
    }
    selected_ = static_cast<std::size_t>(found - drills_.begin());
    lobby_selection_dirty_ = true;
}

void Menus::submit_workshop_score(const WorkshopOrigin& origin, const av::sim::DrillResult& result, std::shared_ptr<const av::client::DrillRecording> recording)
{
    if (player_screens_) player_screens_->submit_workshop_score(origin, result, std::move(recording));
}

bool Menus::select_workshop_drill(WorkshopOrigin origin)
{
    launch_config_.workshop.reset();
    if (origin.code.size() != 16) return false;
    for (auto& c : origin.code) {
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    const auto file = "workshop-" + origin.code + ".json";
    std::error_code error;
    if (!std::filesystem::is_regular_file(creator_folder() / file, error) || error) return false;
    refresh_creator_drills();
    const auto count = std::ranges::count(drills_, file, &Drill::file);
    const auto found = std::ranges::find(drills_, file, &Drill::file);
    if (count != 1 || found == drills_.end() || !found->is_creator) return false;
    select_drill(file);
    launch_config_ = {};
    launch_config_.workshop = std::move(origin);
    return true;
}

std::optional<WorkshopOrigin> Menus::take_workshop_origin()
{
    return launch_config_.take_workshop_origin(selected().file);
}

void Menus::refresh_creator_drills()
{
    // Creator exports are ordinary lobby drill files saved under
    // %APPDATA%/AimVal/creator. They play through the same loader.
    const auto previous = drills_.size() > selected_ ? drills_[selected_].file : std::string();
    drills_.resize(catalog_size_);
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(creator_folder(), error)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") {
            continue;
        }
        try {
            const auto drill = av::sim::load_drill(entry.path());
            std::string type = std::string(av::sim::to_string(drill.item.type));
            drills_.push_back({
                drill.item.shareCode,
                drill.item.name,
                drill.doc.environment.map.value_or(""),
                type,
                drill.doc.rules.weapon,
                entry.path().filename().string(),
                0,
                0,
                drill.item.description,
                drill.doc.rules.extras.value("buyMenu", true) && drill.doc.rules.weapon != "melee",
                drill.doc.rules.duration,
                drill.doc.rules.extras.value("trackNoFire", false),
                true,
            });
        } catch (const std::exception&) {
            // A half-written or hand-edited export does not hide the lobby.
            continue;
        }
    }
    if (!previous.empty()) {
        const auto found = std::ranges::find(drills_, previous, &Drill::file);
        if (found != drills_.end()) {
            selected_ = static_cast<std::size_t>(found - drills_.begin());
        }
    }
    if (selected_ >= drills_.size()) {
        selected_ = 0;
    }
}

void Menus::keybinds()
{
    constexpr std::pair<const char*, const char*> actions[]{
        {"moveForward", "Forward"}, {"moveBack", "Backward"}, {"moveLeft", "Left"},
        {"moveRight", "Right"}, {"jump", "Jump"}, {"walk", "Walk"}, {"crouch", "Crouch"},
        {"fire", "Fire"}, {"ads", "Aim down sights"}, {"adsZoom2", "Scope 2x zoom"}, {"reload", "Reload"}, {"use", "Use"},
        {"equipPrimary", "Primary weapon"}, {"equipSecondary", "Secondary weapon"},
        {"equipMelee", "Melee"}, {"equipSpike", "Spike"}, {"equipLast", "Last equipped weapon"}, {"inspect", "Inspect"},
        {"ability1", "Ability 1"}, {"ability2", "Ability 2"}, {"ability3", "Ability 3"},
        {"ultimate", "Ultimate"}, {"bigMap", "Map"}, {"buyMenu", "Buy menu"},
        {"agentPicker", "Change agent"}, {"allChat", "All chat (with Shift)"},
    };
    ImGui::TextDisabled("Esc cancels. Delete clears the binding.");
    const int columns = ImGui::GetContentRegionAvail().x >= 950 ? 2 : 1;
    if (!ImGui::BeginTable("Bindings", columns, ImGuiTableFlags_SizingFixedSame)) {
        return;
    }
    for (std::size_t i = 0; i < std::size(actions); ++i) {
        ImGui::TableNextColumn();
        const auto& [action, title] = actions[i];
        ImGui::PushID(action);
        for (unsigned slot = 0; slot < 2; ++slot) {
            ImGui::PushID(slot);
            const auto& keys = settings_.binds.at(action);
            const auto vk = slot < keys.size() ? keys[slot].get<unsigned>() : 0;
            const auto name = binding_ == action && slot == bind_slot_ ? "Press a key" :
                bound_key_name(vk);
            if (button((name + "###key").c_str(), 136)) {
                binding_ = action;
                bind_slot_ = slot;
            }
            ImGui::PopID();
            ImGui::SameLine();
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(title);
        ImGui::PopID();
    }
    ImGui::EndTable();
}

const char* Menus::map_name(const std::string& map) const
{
    const auto it = std::ranges::find(maps_, map);
    return it == maps_.end() ? map.c_str() : map_names_[it - maps_.begin()].c_str();
}

MenuAction Menus::drill_list()
{
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo("##map", map_names_[map_].c_str())) {
        for (int i = 0; i < static_cast<int>(maps_.size()); ++i) {
            if (ImGui::Selectable(map_names_[i].c_str(), i == map_)) {
                map_ = i;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    ImGui::Combo("##type", &type_, types, std::size(types));
    ImGui::SameLine();
    ImGui::Checkbox("Favorites only", &only_favorites_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(128);
    if (ImGui::Combo("Enemy rank", &settings_.rank, ranks, std::size(ranks))) {
        save();
    }
    const auto matches = [&](const Drill& row) {
        return (map_ == 0 || row.map == maps_[map_]) &&
            (type_ == 0 || row.type == type_ids[type_]) &&
            (!only_favorites_ || std::ranges::find(settings_.favorites, row.id) !=
                                 settings_.favorites.end());
    };
    const bool can_play = selected_ < drills_.size() && matches(drills_[selected_]);
    ImGui::BeginDisabled(!can_play);
    const bool start = button("Play", 120, can_play);
    ImGui::EndDisabled();
    if (ImGui::BeginTable("drills", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                         {0, -16})) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Drill", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Map", ImGuiTableColumnFlags_WidthFixed, 125);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableSetupColumn("Favorite", ImGuiTableColumnFlags_WidthFixed, 94);
        ImGui::TableHeadersRow();
        bool any = false;
        for (std::size_t i = 0; i < drills_.size(); ++i) {
            const auto& row = drills_[i];
            if (!matches(row)) {
                continue;
            }
            any = true;
            ImGui::PushID(row.id.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (i == selected_) {
                const auto fill = ImGui::GetColorU32(ImGuiCol_Header);
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, fill);
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, fill);
            }
            ImGui::AlignTextToFramePadding();
            if (ImGui::Selectable(row.name.c_str(), i == selected_, 0, {0, 24})) {
                selected_ = i;
                launch_config_.workshop.reset();
            }
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(map_name(row.map));
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            const auto type = std::ranges::find(type_ids, row.type);
            ImGui::TextUnformatted(type == std::end(type_ids) ? row.type.c_str()
                                                              : types[type - type_ids]);
            ImGui::TableNextColumn();
            auto favorite = std::ranges::find(settings_.favorites, row.id);
            const bool saved = favorite != settings_.favorites.end();
            if (button(saved ? "Remove" : "Add", 82)) {
                if (saved) {
                    settings_.favorites.erase(favorite);
                } else {
                    settings_.favorites.push_back(row.id);
                }
                save();
            }
            ImGui::PopID();
        }
        if (!any) {
            ImGui::TableNextColumn();
            ImGui::TextUnformatted("No drills match these filters.");
        }
        ImGui::EndTable();
    }
    return start ? MenuAction::start : MenuAction::none;
}

std::string Menus::creator_map() const
{
    return player_screens_ ? player_screens_->creator_place() : std::string{};
}

std::string Menus::equipped_buddy(std::string_view weapon) const
{
    return player_screens_ ? player_screens_->equipped_buddy(weapon) : "none";
}

void Menus::duel_lobby_action(std::string_view action, const std::string& value)
{
    if (connecting || party_busy || !party_command.is_null()) return;
    if (action == "servers") {
        if (screen_ != Screen::servers) {
            server_caller_ = screen_;
            error({});
            set_screen(Screen::servers);
        }
        refresh_duel_panel();
    } else if (action == "host") {
        party_command = {{"op", "host"}, {"map", room_request.map}, {"name", duel_identity_name()},
                         {"color", settings_.duel_color}};
        if (account_profile_.signed_in && !account_profile_.discord_id.empty())
            party_command["discordId"] = account_profile_.discord_id;
        if (!room_request.weapon.empty()) party_command["weapon"] = room_request.weapon;
    } else if (action == "join") {
        if (valid_quick_invite(value)) {
            start_quick_join(value);
            return;
        }
        auto code = value;
        for (auto& c : code) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (!directory::valid_code(code)) {
            error("Enter a valid six-character room code");
            return;
        }
        selected_code_ = code;
        error({});
        party_command = {{"op", "join"}, {"code", code}, {"name", duel_identity_name()},
                         {"color", settings_.duel_color}};
        if (account_profile_.signed_in && !account_profile_.discord_id.empty())
            party_command["discordId"] = account_profile_.discord_id;
    } else if (action == "color") {
        int picked = settings_.duel_color;
        try {
            picked = std::stoi(value);
        } catch (...) {
            return;
        }
        if (picked < 0 || picked > 7) return;
        settings_.duel_color = picked;
        duel_own_color = picked;
        save();
        if (party_state.is_null()) {
            refresh_party();
            return;
        }
        const auto& players = party_state.at("players");
        const auto me = std::ranges::find_if(players, [](const auto& p) { return p.at("you") == true; });
        const bool ready = me != players.end() && me->at("ready") == true;
        party_command = {{"op", "update"}, {"code", party_state.at("code")},
                         {"ticket", party_state.at("ticket")}, {"name", duel_identity_name()},
                         {"revision", party_state.at("revision")},
                         {"color", settings_.duel_color}, {"ready", ready}};
        if (account_profile_.signed_in && !account_profile_.discord_id.empty())
            party_command["discordId"] = account_profile_.discord_id;
    } else if (action == "ready" && start_party_bot_locally()) {
        error({});
        return;
    } else {
        if (party_state.is_null()) return;
        party_command = {{"code", party_state.at("code")}, {"ticket", party_state.at("ticket")}};
        if (action == "leave") {
            party_command["op"] = "leave";
        } else if (action == "kick") {
            party_command["op"] = "kick";
            party_command["revision"] = party_state.at("revision");
            const auto& players = party_state.at("players");
            party_command["seat"] = players.front().at("you") == true ? 1 : 0;
        } else {
            const auto& players = party_state.at("players");
            const auto me = std::ranges::find_if(players, [](const auto& p) { return p.at("you") == true; });
            const bool ready = me != players.end() && me->at("ready") == true;
            party_command["op"] = "update";
            party_command["name"] = value.empty() ? duel_identity_name() : value;
            if (account_profile_.signed_in && !account_profile_.discord_id.empty())
                party_command["discordId"] = account_profile_.discord_id;
            duel_name_apply_pending_ = !value.empty();
            party_command["revision"] = party_state.at("revision");
            party_command["color"] = settings_.duel_color;
            party_command["ready"] = action == "ready" ? !ready : ready;
        }
    }
    error({});
}

bool Menus::duel_lobby_chat(const std::string& text)
{
    if (connecting || !party_command.is_null() || party_state.is_null() ||
        !duel_chat.supported()) return false;
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string::npos) return false;
    party_command = {{"op", "chat"}, {"code", party_state.at("code")},
                     {"ticket", party_state.at("ticket")}, {"text", text.substr(first)}};
    return true;
}

void Menus::duel_lobby_settings(nlohmann::json changes)
{
    if (connecting || party_busy || !party_command.is_null() ||
        party_state.is_null() || !party_state.value("host", false)) return;
    if (std::ranges::all_of(changes.items(), [&](const auto& change) {
            const auto current = party_state.find(change.key());
            return current != party_state.end() && *current == change.value();
        })) return;
    changes["op"] = "settings";
    changes["code"] = party_state.at("code");
    changes["ticket"] = party_state.at("ticket");
    changes["revision"] = party_state.at("revision");
    party_command = std::move(changes);
    error({});
}

void Menus::duel_lobby_timing(std::string_view freeze, std::string_view limit)
{
    nlohmann::json changes = {{"freezeSeconds", nullptr}, {"timeLimitSeconds", nullptr}};
    const auto add = [&](std::string_view value, const char* key, double max) {
        if (value.empty()) return true;
        double seconds;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, seconds);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(seconds)
            || seconds < 0 || seconds > max) return false;
        changes[key] = seconds;
        return true;
    };
    if (!add(freeze, "freezeSeconds", 60) || !add(limit, "timeLimitSeconds", 600)) {
        error("Enter freeze from 0 to 60 s and time limit from 0 to 600 s");
        return;
    }
    duel_lobby_settings(std::move(changes));
}

void Menus::draw_duel_lobby_settings()
{
    const bool solo_available = party_state.at("players").size() == 1;
    const auto map = party_state.at("map").get<std::string>();
    const auto weapon = party_state.at("weapon").get<std::string>();
    const auto scenes = party_state.at("scenes").get<int>();
    const auto bot = party_state.at("bot");
    const auto show = [](const nlohmann::json& value) {
        return value.is_null() ? std::string{} : value.dump();
    };
    const auto freeze = show(party_state.at("freezeSeconds"));
    const auto limit = show(party_state.at("timeLimitSeconds"));
    if (!party_state.value("host", false)) {
        ImGui::Text("Map: %s  Weapon: %s", party_state.at("mapName").get_ref<const std::string&>().c_str(),
                    weapon.c_str());
        ImGui::Text("Scenes: %s  Freeze: %s  Time limit: %s",
                    scenes ? std::to_string(scenes).c_str() : "Unlimited",
                    freeze.empty() ? "Scene default" : freeze.c_str(),
                    limit.empty() ? "Scene default" : limit.c_str());
        return;
    }
    if (ImGui::BeginCombo("Map", map == "random" ? "Random" : map_name(map))) {
        if (ImGui::Selectable("Random", map == "random"))
            duel_lobby_settings({{"map", "random"}});
        for (const auto id : av::net::duel_map_ids()) {
            if (ImGui::Selectable(map_name(std::string(id)), map == id))
                duel_lobby_settings({{"map", id}});
        }
        ImGui::EndCombo();
    }
    if (ImGui::BeginCombo("Weapon", weapon == "any" ? "Any" : weapon.c_str())) {
        if (ImGui::Selectable("Any", weapon == "any"))
            duel_lobby_settings({{"weapon", "any"}});
        for (const auto& [tier, list] : duel_weapon_tiers_) {
            for (const auto& id : list) {
                if (ImGui::Selectable(id.c_str(), weapon == id))
                    duel_lobby_settings({{"weapon", id}});
            }
            if (ImGui::Selectable(("Random from " + tier).c_str(), weapon == "random-" + tier))
                duel_lobby_settings({{"weapon", "random-" + tier}});
        }
        ImGui::EndCombo();
    }
    if (ImGui::BeginCombo("Scenes", scenes ? std::to_string(scenes).c_str() : "Unlimited")) {
        for (const int count : {0, 50, 100, 200}) {
            if (ImGui::Selectable(count ? std::to_string(count).c_str() : "Unlimited", count == scenes))
                duel_lobby_settings({{"scenes", count}});
        }
        ImGui::EndCombo();
    }
    if (solo_available && ImGui::BeginCombo("Solo opponent",
        bot.is_null() ? "Off" : duel_bot_label(bot.get_ref<const std::string&>()).data())) {
        if (ImGui::Selectable("Off", bot.is_null())) duel_lobby_settings({{"bot", nullptr}});
        for (const auto i : duel_bot_display_order) {
            if (ImGui::Selectable(duel_bot_labels[i].data(), !bot.is_null() &&
                bot.get_ref<const std::string&>() == duel_bot_ids[i]))
                duel_lobby_settings({{"bot", duel_bot_ids[i]}});
        }
        ImGui::EndCombo();
    }
    const auto key = party_state.at("code").get<std::string>() + party_state.at("revision").dump();
    if (party_timing_key_ != key) {
        party_timing_key_ = key;
        std::snprintf(party_freeze_.data(), party_freeze_.size(), "%s", freeze.c_str());
        std::snprintf(party_limit_.data(), party_limit_.size(), "%s", limit.c_str());
    }
    ImGui::InputTextWithHint("Freeze (s)", "Scene default", party_freeze_.data(), party_freeze_.size());
    ImGui::InputTextWithHint("Time limit (s)", "Scene default", party_limit_.data(), party_limit_.size());
    if (button("Apply timing")) duel_lobby_timing(party_freeze_.data(), party_limit_.data());
    if (!solo_available) {
        ImGui::SameLine();
        if (button("Kick guest")) duel_lobby_action("kick");
    }
}

void Menus::refresh_party()
{
    if (player_screens_) player_screens_->invalidate();
}

void Menus::resolve_room_loadout(RoomRequest& request) const
{
    std::mt19937 random(std::random_device{}());
    if (request.map == "random") {
        const auto maps = av::net::duel_map_ids();
        request.map = maps[std::uniform_int_distribution<std::size_t>(0, maps.size() - 1)(random)];
    }
    for (const auto& [tier, weapons] : duel_weapon_tiers_) {
        if (request.weapon == "random-" + tier && !weapons.empty()) {
            request.weapon = weapons[std::uniform_int_distribution<std::size_t>(0, weapons.size() - 1)(random)];
            break;
        }
    }
}

MenuAction Menus::launch_panel_duel(bool solo)
{
    if (connecting || party_busy || !party_command.is_null()) return MenuAction::none;
    room_request = {{}, settings_.duel_map, "duels",
                    solo ? std::string(duel_bot_ids.at(settings_.duel_bot_rank)) : std::string{},
                    settings_.duel_weapon};
    resolve_room_loadout(room_request);
    if (solo) {
        // Bots default to this PC: no sign in, relay or guest is involved.
        if (settings_.duel_bot_server == 0) {
            room_request.local = true;
            if (room_request.weapon == "any") room_request.weapon = "vandal";
        }
        return MenuAction::connect;
    }
    duel_lobby_action("host");
    return MenuAction::none;
}

bool Menus::start_party_bot_locally()
{
    if (settings_.duel_bot_server != 0 || party_state.is_null() || !party_state.value("host", false) ||
        party_state.at("players").size() != 1 || !party_state.at("bot").is_string()) return false;
    const auto me = party_state.at("players").front();
    if (me.value("ready", false)) return false;
    room_request = {{}, party_state.at("map").get<std::string>(), "duels",
                    party_state.at("bot").get<std::string>(), party_state.at("weapon").get<std::string>()};
    resolve_room_loadout(room_request);
    if (room_request.weapon == "any") room_request.weapon = "vandal";
    room_request.local = true;
    // Close the official lobby in the background so it does not linger as a listed room.
    party_leave_ = std::async(std::launch::async, [root = av::executable_folder(), endpoint = duel_lobby_override,
        command = nlohmann::json{{"op", "leave"}, {"code", party_state.at("code")},
                                 {"ticket", party_state.at("ticket")}}] {
        try { duel_lobby_request(root, command, endpoint); } catch (const std::exception&) {}
    });
    party_state = nullptr;
    party_command = nullptr;
    local_start_ = true;
    return true;
}

bool Menus::quick_host_enabled() const
{
    return quick_caps_.is_object() && quick_caps_.value("available", false);
}

bool Menus::guest_can_join(const std::string& text) const
{
    return quick_host_guest_ok() && valid_quick_invite(text);
}

bool Menus::quick_host_guest_ok() const
{
    return quick_caps_.is_object() && quick_caps_.value("guest", false);
}

void Menus::start_quick_host()
{
    if (!quick_host_enabled()) return;
    if (!account_signed_in() && !quick_host_guest_ok()) {
        error("Sign in to host on this PC");
        return;
    }
    if (connecting || party_busy || !party_command.is_null() || quick_host_active()) return;
    std::mt19937 random(std::random_device{}());
    auto map = settings_.duel_map;
    auto weapon = settings_.duel_weapon;
    if (map == "random") {
        const auto maps = av::net::duel_map_ids();
        map = maps[std::uniform_int_distribution<std::size_t>(0, maps.size() - 1)(random)];
    }
    for (const auto& [tier, weapons] : duel_weapon_tiers_) {
        if (weapon == "random-" + tier && !weapons.empty()) {
            weapon = weapons[std::uniform_int_distribution<std::size_t>(0, weapons.size() - 1)(random)];
            break;
        }
    }
    if (weapon == "any") weapon = "vandal";
    error({});
    quick_host = std::make_unique<QuickHostSession>();
    quick_host->start_host(av::executable_folder(),
                           RoomRequest{{}, std::move(map), "duels", {}, std::move(weapon)},
                           duel_identity_name(), settings_.duel_color, duel_lobby_override,
                           duel_quick_relay_only_, !account_signed_in());
    if (quick_host->state() == QuickHostSession::State::failed) {
        error(quick_host->error());
        quick_host.reset();
    }
    if (player_screens_) player_screens_->invalidate_duel_panel();
}

void Menus::start_quick_join(const std::string& invite)
{
    if (!quick_host_enabled()) {
        error("Hosting on a PC is unavailable right now");
        return;
    }
    if (!account_signed_in() && !quick_host_guest_ok()) {
        error("Sign in to join a private match");
        return;
    }
    if (connecting || party_busy || !party_command.is_null() || quick_host_active()) return;
    error({});
    quick_host = std::make_unique<QuickHostSession>();
    quick_host->start_join(av::executable_folder(), invite, duel_identity_name(), settings_.duel_color,
                           duel_lobby_override, duel_quick_relay_only_, !account_signed_in());
    if (quick_host->state() == QuickHostSession::State::failed) {
        error(quick_host->error());
        quick_host.reset();
    }
    if (player_screens_) player_screens_->invalidate_duel_panel();
}

void Menus::cancel_quick_host()
{
    if (!quick_host) return;
    quick_host->cancel();
    quick_host.reset();
    if (player_screens_) player_screens_->invalidate_duel_panel();
}

void Menus::copy_quick_invite()
{
    if (quick_host && !quick_host->invite().empty()) {
        ImGui::SetClipboardText(quick_host->invite_link().c_str());
    }
}

bool Menus::quick_host_active() const
{
    if (!quick_host) return false;
    const auto st = quick_host->state();
    return st != QuickHostSession::State::idle && st != QuickHostSession::State::closed;
}

std::string Menus::quick_host_status() const
{
    return quick_host ? quick_host->status_text() : std::string{};
}

bool Menus::quick_host_has_invite() const
{
    return quick_host && quick_host->role() == QuickHostSession::Role::host &&
           !quick_host->invite().empty();
}

void Menus::persist_account_profile()
{
    if (account_directory().empty()) return;
    if (!save_account_profile(account_directory(), account_profile_))
        account_status_ = "Could not save your profile.";
}

void Menus::apply_account_profile(const nlohmann::json& profile)
{
    account_profile_.apply_lobby_profile(profile);
    account_profile_.first_launch_seen = true;
    persist_account_profile();
    if (account_profile_.signed_in) duel_name = account_profile_.effective_name();
}

bool Menus::account_modal_visible() const
{
    return screen_ == Screen::drills && !account_profile_.first_launch_seen &&
        !account_profile_.signed_in && !account_.signing_in() && account_status_.empty();
}

std::string Menus::duel_identity_name() const
{
    return account_profile_.signed_in ? account_profile_.effective_name() : duel_name;
}

void Menus::finish_sign_in()
{
    account_profile_.first_launch_seen = true;
    persist_account_profile();
    if (account_profile_.signed_in) {
        duel_name = account_profile_.effective_name();
        account_status_.clear();
    }
}

void Menus::account_refresh_profile()
{
    if (account_profile_.signed_in && !account_.request.valid())
        account_request({{"op", "me"}});
}

void Menus::account_choose_avatar()
{
    if (!account_profile_.signed_in) return;
    wchar_t path[4096]{};
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = static_cast<HWND>(window_);
    dialog.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.bmp;*.webp\0All files\0*.*\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = static_cast<DWORD>(std::size(path));
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    dialog.lpstrTitle = L"Choose a profile picture";
    if (!GetOpenFileNameW(&dialog)) return;
    const auto destination = account_directory() / L"avatar.png";
    if (!crop_square_avatar_png(std::filesystem::path(path), destination)) {
        account_status_ = "Could not read that image.";
        return;
    }
    account_profile_.avatar_file = "avatar.png";
    account_profile_.first_launch_seen = true;
    account_status_.clear();
    persist_account_profile();
}

void Menus::account_reset_avatar()
{
    account_profile_.avatar_file.clear();
    account_status_.clear();
    persist_account_profile();
}

void Menus::account_action(std::string_view action, const std::string& value)
{
    if (action == "profile-open") {
        if (!account_profile_.signed_in) {
            if (!account_.signing_in()) account_request({{"op", "login"}});
            return;
        }
        account_panel_open_ = !account_panel_open_;
        account_status_.clear();
        return;
    }
    if (action == "profile-close") {
        account_panel_open_ = false;
        return;
    }
    if (action == "account-later") {
        account_profile_.first_launch_seen = true;
        persist_account_profile();
        return;
    }
    if (action == "account-sign-in") {
        if (account_.request.valid() || account_.signing_in()) return;
        account_status_.clear();
        account_request({{"op", "login"}});
        return;
    }
    if (action == "account-cancel-sign-in") {
        cancel_login();
        account_status_.clear();
        return;
    }
    if (action == "account-sign-out") {
        if (account_profile_.signed_in || !lobby_identity.get(account_.endpoint).empty())
            account_request({{"op", "logout"}});
        TokenStore::remove(account_token_path(account_directory()));
        account_profile_.sign_out();
        account_panel_open_ = false;
        account_status_ = "Signed out.";
        persist_account_profile();
        return;
    }
    if (action == "account-save-name") {
        const auto next = account_trim(value);
        if (next.empty()) {
            account_profile_.display_name_override.clear();
        } else if (!valid_account_display_name(next)) {
            account_status_ = "Enter 1 to 24 characters.";
            return;
        } else {
            account_profile_.display_name_override = next;
        }
        account_profile_.first_launch_seen = true;
        account_status_.clear();
        persist_account_profile();
        if (account_profile_.signed_in) duel_name = account_profile_.effective_name();
        return;
    }
    if (action == "account-change-avatar") {
        account_choose_avatar();
        return;
    }
    if (action == "account-reset-avatar") {
        account_reset_avatar();
        return;
    }
}

void Menus::account_request(nlohmann::json body, std::string revoke)
{
    auto& a = account_;
    if (a.request.valid()) return;
    if (a.endpoint.empty()) a.endpoint = lobby_url(duel_lobby_override, _wgetenv(L"AIMVAL_LOBBY_URL"));
    a.operation = body.at("op").get<std::string>();
    a.message.clear();
    if (a.operation == "login") {
        a.canceled = false;
        a.expires = DuelAccount::Clock::now() + std::chrono::minutes(5);
    }
    if (a.operation == "me" || a.operation == "update" || a.operation == "logout") {
        if (revoke.empty()) revoke = lobby_identity.get(a.endpoint);
        if (a.operation == "logout") {
            lobby_identity.set({}, {});
            a.owner = a.options = a.draft = a.player = a.board = nullptr;
            a.page = DuelAccount::Page::servers;
            TokenStore::remove(account_token_path(account_directory()));
            account_profile_.sign_out();
            account_panel_open_ = false;
            persist_account_profile();
        }
    }
    a.request = std::async(std::launch::async, [root = av::executable_folder(), endpoint = a.endpoint,
            profile_directory = account_directory(), payload = std::move(body),
            token = std::move(revoke)] {
        auto result = Lobby(root, endpoint).account(endpoint, payload, token);
        if (result.is_object() && result.contains("profile"))
            cache_discord_avatar(profile_directory, result["profile"]);
        return result;
    });
    refresh_party();
}

void Menus::cancel_login()
{
    auto& a = account_;
    if (!a.signing_in()) return;
    a.canceled = true;
    if (!a.request.valid() && !a.key.empty()) {
        account_request({{"op", "cancel"}, {"key", std::exchange(a.key, {})}});
    }
    refresh_party();
}

void Menus::server_back()
{
    if (party_busy || connecting) return;
    using Page = DuelAccount::Page;
    auto& a = account_;
    if (a.page == Page::servers) {
        set_screen(server_caller_);
        return;
    }
    a.page = a.page == Page::player ? Page::standings : Page::servers;
    a.player = nullptr;
    a.player_id.clear();
    a.draft = a.owner;
    a.message.clear();
    refresh_party();
}

void Menus::poll_account()
{
    using namespace std::chrono;
    using Page = DuelAccount::Page;
    auto& a = account_;
    const auto now = steady_clock::now();
    if (a.endpoint.empty()) a.endpoint = lobby_url(duel_lobby_override, _wgetenv(L"AIMVAL_LOBBY_URL"));
    if (!a.owner.is_null() && !a.request.valid() && lobby_identity.get(a.endpoint).empty()) {
        a.owner = a.options = a.draft = a.board = a.player = nullptr;
        a.page = Page::servers;
        a.message = "Session expired. Sign in again.";
        refresh_party();
    }
    if (a.signing_in() && !a.canceled && now >= a.expires) {
        cancel_login();
        a.message = "Sign-in expired. Try again.";
    }
    if (!a.request.valid()) {
        if (!a.key.empty() && now >= a.next_poll) account_request({{"op", "poll"}, {"key", a.key}});
        return;
    }
    if (a.request.wait_for(seconds(0)) != std::future_status::ready) return;
    const auto op = std::exchange(a.operation, {});
    refresh_party();
    try {
        auto result = a.request.get();
        if (op == "login") {
            const auto key = result.at("key").get<std::string>();
            const auto url = result.at("url").get<std::string>();
            if (!account_hex(key, 48)) throw std::runtime_error("Invalid login");
            a.key = key;
            if (a.canceled || !discord_url(url, public_lobby(a.endpoint)) ||
                reinterpret_cast<INT_PTR>(ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr,
                                                       SW_SHOWNORMAL)) <= 32) {
                const bool canceled = a.canceled;
                cancel_login();
                if (!canceled) a.message = "Could not open Discord. Try again.";
                return;
            }
            a.next_poll = now + seconds(3);
        } else if (op == "poll" && result.value("pending", false)) {
            if (a.canceled) cancel_login();
            else a.next_poll = now + seconds(3);
        } else if (op == "poll" || op == "me" || op == "update") {
            if (op == "poll") {
                a.key.clear();
                const auto token = result.at("token").get<std::string>();
                if (!account_hex(token, 48)) throw std::runtime_error("Invalid session");
                if (a.canceled) {
                    account_request({{"op", "logout"}}, token);
                    return;
                }
                if (!TokenStore::save(account_token_path(account_directory()), token))
                    account_status_ = "Could not save your session.";
                lobby_identity.set(a.endpoint, token);
                if (!result.contains("options")) {
                    account_request({{"op", "me"}});
                    return;
                }
            }
            const auto& profile = result.at("profile");
            if (!account_hex(profile.at("id").get<std::string>(), 24) ||
                !profile.at("name").is_string() || !valid_outfit(profile, result.at("options")))
                throw std::runtime_error("Invalid profile");
            a.owner = a.draft = profile;
            a.options = result.at("options");
            apply_account_profile(profile);
            if (op == "poll") finish_sign_in();
            if (op == "poll" && a.page == Page::servers) a.page = Page::owner;
        } else if (op == "standings" && a.page == Page::standings) {
            const auto period = result.at("period").get<std::string>();
            if (!result.at("rows").is_array() || (period != "lifetime" && !duel_season(period)))
                throw std::runtime_error("Invalid season");
            a.previous = previous_season(period, result["previous"]);
            a.period = period;
            a.board = std::move(result.at("rows"));
        } else if (op == "profile" && a.page == Page::player &&
                   result.at("profile").at("id") == a.player_id) {
            a.player = std::move(result.at("profile"));
        }
    } catch (const AccountExpired&) {
        lobby_identity.set({}, {});
        a.owner = a.draft = a.options = a.board = a.player = nullptr;
        a.page = Page::servers;
        TokenStore::remove(account_token_path(account_directory()));
        account_profile_.sign_out();
        account_panel_open_ = false;
        persist_account_profile();
        a.message = "Session expired. Sign in again.";
    } catch (const std::exception&) {
        a.draft = a.owner;
        if (op == "login" || op == "poll") {
            a.key.clear();
            lobby_identity.set({}, {});
            TokenStore::remove(account_token_path(account_directory()));
            account_profile_.sign_out();
            persist_account_profile();
            if (!a.canceled) a.message = "Discord sign-in failed. Retry or play as a guest.";
        } else if (op == "me" && a.owner.is_null()) {
            lobby_identity.set({}, {});
            TokenStore::remove(account_token_path(account_directory()));
            account_profile_.sign_out();
            account_panel_open_ = false;
            persist_account_profile();
            a.message = "Could not load your profile. Sign in again.";
        } else if (op == "logout") {
            a.message = "Signed out locally. The service could not confirm revocation.";
        } else if (op != "cancel") {
            a.message = "Could not load or save account data. Try again.";
        }
    }
}

void Menus::refresh_duel_panel()
{
    duel_refresh_pending_ = true;
    poll_duel_panel();
}

bool Menus::directory_capture_ready()
{
    if (lobby_capture_view_mode.empty()) return !servers.is_null();
    auto& a = account_;
    if (a.request.valid()) return false;
    if (!a.message.empty()) throw std::runtime_error(a.message);
    if (a.page == DuelAccount::Page::servers) {
        a.page = DuelAccount::Page::standings;
        account_request({{"op", "standings"}});
        return false;
    }
    if (lobby_capture_view_mode == "standings") return a.board.is_array();
    if (a.page == DuelAccount::Page::player) return a.player.is_object();
    if (a.board.empty()) throw std::runtime_error("Profile capture requires a public standings row");
    a.player_id = a.board.at(0).at("id").get<std::string>();
    if (!account_hex(a.player_id, 24)) throw std::runtime_error("Invalid profile id");
    a.page = DuelAccount::Page::player;
    account_request({{"op", "profile"}, {"id", a.player_id}});
    return false;
}

void Menus::poll_duel_panel()
{
    using namespace std::chrono;
    poll_account();
    if (duel_list_request_.valid() &&
        duel_list_request_.wait_for(seconds(0)) == std::future_status::ready) {
        auto result = duel_list_request_.get();
        if (duel_refresh_pending_) return;
        quick_caps_ = std::move(result.quick_caps);
        duel_list_failed_ = result.list.is_null();
        duel_list_ = std::move(result.list);
        servers = duel_list_failed_ ? nlohmann::json(nullptr) : duel_list_.at("rooms");
        if (screen_ == Screen::servers && account_.page == DuelAccount::Page::servers) refresh_party();
        if (result.stats) duel_stats_ = *result.stats;
        duel_history_ = std::move(result.history);
        if (player_screens_) player_screens_->invalidate_duel_panel();
    }
    const auto window = static_cast<HWND>(window_);
    const auto now = steady_clock::now();
    if ((screen_ != Screen::drills && screen_ != Screen::servers) || connecting || IsIconic(window) ||
        (!capture_duel_panel && GetForegroundWindow() != window) ||
        duel_list_request_.valid() || (!duel_refresh_pending_ && now < duel_list_at_)) return;
    duel_refresh_pending_ = false;
    duel_list_at_ = now + seconds(5);
    duel_list_request_ = std::async(std::launch::async, [this, root = av::executable_folder(),
        endpoint = duel_lobby_override, profile = path_.parent_path()] {
        DuelPanelUpdate update;
        update.quick_caps = quick_host_capabilities(root, endpoint);
        try {
            auto response = duel_lobby_request(root, {{"op", "list"}}, endpoint);
            if (response.at("rooms").is_array()) {
                response["rooms"] = directory::rooms(response.at("rooms"));
                update.list = std::move(response);
                probes_.measure(update.list.at("rooms"));
            }
        } catch (const std::exception&) {
            // The panel owns this failure state.
        }
        if (!profile.empty()) {
            try {
                av::sim::DrillHistory history(profile);
                update.stats = history.duel_stats();
                update.history = history.duel_history(8);
            } catch (const std::exception&) {
                // A local history failure does not hide the lobby response.
            }
        }
        return update;
    });
}

void Menus::copy_match_code(bool invite)
{
    const auto& code = party_state.at("code").get_ref<const std::string&>();
    ImGui::SetClipboardText((invite ? "aimval://join/" + code : code).c_str());
}

void Menus::open_duel_history(std::size_t index)
{
    if (index >= duel_history_.size() || settings_.profile_directory.empty()) return;
    try {
        auto summary = av::sim::DrillHistory(settings_.profile_directory)
                           .duel_session(duel_history_[index].session);
        if (summary) {
            duel_summary_ = std::move(summary);
            set_screen(Screen::duel_summary);
        }
    } catch (const std::exception& failure) {
        error(failure.what());
    }
}

void Menus::close_duel_summary(bool rematch)
{
    duel_rematch_pending = rematch && !party_state.is_null();
    if (party_state.is_null()) {
        set_screen(Screen::drills);
        return;
    }
    party_command = {{"op", "poll"}, {"code", party_state.at("code")},
                     {"ticket", party_state.at("ticket")}};
    set_screen(Screen::duel_lobby);
}

MenuAction Menus::draw(const av::D3D11Renderer& renderer, double fov, bool reflex_available)
{
    if (use_rml_) {
        try {
            if (!player_screens_) {
                player_screens_ = std::make_unique<PlayerScreens>(*this, renderer);
            }
            poll_duel_panel();
            return player_screens_->draw(renderer, screen_, std::exchange(escape_, false),
                                         fov, reflex_available);
        } catch (const std::exception& failure) {
            use_rml_ = false;
            player_screens_.reset();
            error_ = failure.what();
        }
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    auto& io = ImGui::GetIO();
    io.DisplaySize = {static_cast<float>(renderer.width()), static_cast<float>(renderer.height())};
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("AimVal", nullptr, ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::GetWindowDrawList()->AddRectFilled({0, 0}, {io.DisplaySize.x, 3},
                                            ImGui::GetColorU32(ink(theme::accent)));
    const auto title = screen_ == Screen::settings ? "Settings"
        : screen_ == Screen::collection ? "Collection"
        : screen_ == Screen::calibration ? "Calibration"
        : screen_ == Screen::agent_picker ? "Pick your agent"
        : screen_ == Screen::pause ? "Paused"
        : screen_ == Screen::results ? "Results"
        : screen_ == Screen::duel_summary ? "Duel summary"
        : screen_ == Screen::online ? "Online"
        : screen_ == Screen::servers ? "Servers"
        : screen_ == Screen::duel_lobby ? "Duel lobby"
        : screen_ == Screen::match_overlay ? "Match" : "Drills";
    const bool heading = io.Fonts->Fonts.Size > 1;
    if (heading) {
        ImGui::PushFont(io.Fonts->Fonts[1]);
    }
    ImGui::TextUnformatted(title);
    if (heading) {
        ImGui::PopFont();
    }
    if (!error_.empty()) {
        ImGui::TextColored(ink(theme::accent_hover), "%s", error_.c_str());
    }
    const bool esc = std::exchange(escape_, false);
    MenuAction action{};
    const auto available_update = update_watcher.available();
    if (toast_visible(screen_ == Screen::drills || screen_ == Screen::duel_lobby,
                      ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId),
                      dismissed_update, available_update)) {
        ImGui::Text("AimVal %s is available.", available_update->c_str());
        if (button("Update and restart", 180, true)) action = MenuAction::update_restart;
        ImGui::SameLine();
        if (button("Later")) dismissed_update = *available_update;
    }
    switch (screen_) {
    case Screen::drills:
        poll_duel_panel();
        for (std::size_t i = 0; i < duel_history_.size(); ++i) {
            const auto& history = duel_history_[i];
            ImGui::PushID(static_cast<int>(i));
            if (button(("Duel on " + history.map).c_str(), 140)) open_duel_history(i);
            ImGui::PopID();
        }
        if (button("Online")) {
            error({});
            set_screen(Screen::online);
        }
        ImGui::SameLine();
        if (button("Settings")) {
            return_to_ = Screen::drills;
            screen_ = Screen::settings;
        }
        ImGui::SameLine();
        if (button("Updates")) {
            dismissed_update.clear();
            if (!available_update && !open_updates_notes(running_build_version(av::executable_folder()))) {
                error("Could not open the AimVal launcher.");
            }
        }
        if (available_update) {
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("AimVal %s is available", available_update->c_str());
            ImGui::SameLine();
            const auto position = ImGui::GetCursorScreenPos();
            ImGui::Dummy({8, 8});
            ImGui::GetWindowDrawList()->AddCircleFilled({position.x + 4, position.y + 4}, 3,
                                                       ImGui::GetColorU32(ink(theme::accent)));
        }
        ImGui::SameLine();
        if (button("Quit")) {
            action = MenuAction::quit;
        } else if (screen_ == Screen::drills) {
            const auto list_action = drill_list();
            if (list_action != MenuAction::none) {
                action = list_action;
            }
        }
        break;
    case Screen::online: {
        const auto selected_map = selected().map.empty() ? std::string("ascent") : selected().map;
        ImGui::Text("Map: %s", map_name(selected_map));
        ImGui::BeginDisabled(connecting || party_busy);
        if (button("Host PvP")) {
            room_request = {{}, selected_map, "pvp", {}};
            action = MenuAction::connect;
        }
        ImGui::SameLine();
        if (button("Host Duels")) {
            room_request = {{}, selected_map, "duels", {}};
            duel_lobby_action("host");
        }
        if (ImGui::BeginCombo("Solo opponent", duel_bot_labels[room_rank_].data())) {
            for (const auto index : duel_bot_display_order) {
                const int i = static_cast<int>(index);
                if (ImGui::Selectable(duel_bot_labels[i].data(), i == room_rank_)) room_rank_ = i;
            }
            ImGui::EndCombo();
        }
        if (button("Solo Duels")) {
            room_request = {{}, selected_map, "duels", std::string(duel_bot_ids[room_rank_])};
            room_request.local = settings_.duel_bot_server == 0;
            action = MenuAction::connect;
        }
        ImGui::InputText("Room code", room_code_.data(), room_code_.size());
        if (button("Join room")) {
            if (room_code_.front()) {
                duel_lobby_action("join", room_code_.data());
            } else {
                error("Enter a room code");
            }
        }
        ImGui::SameLine();
        if (button("Servers")) duel_lobby_action("servers");
        ImGui::SameLine();
        if (button("Back") || (esc && !connecting)) set_screen(Screen::drills);
        ImGui::EndDisabled();
        break;
    }
    case Screen::servers:
        poll_duel_panel();
        ImGui::BeginDisabled(party_busy);
        if (button("Refresh")) duel_lobby_action("servers");
        ImGui::SameLine();
        if (button("Back") || esc) server_back();
        ImGui::EndDisabled();
        if (servers.is_array() && servers.empty()) ImGui::TextUnformatted("No open duel lobbies");
        for (const auto& room : servers) {
            const auto code = room.at("code").get<std::string>();
            ImGui::PushID(code.c_str());
            ImGui::Text("%s  %s  %d/%d", room.at("name").get_ref<const std::string&>().c_str(),
                        code.c_str(), room.value("count", 1), room.value("capacity", 2));
            ImGui::SameLine();
            if (button("Join")) duel_lobby_action("join", code);
            ImGui::PopID();
        }
        break;
    case Screen::duel_lobby: {
        if (party_state.is_null()) break;
        const auto code = party_state.at("code").get<std::string>();
        ImGui::Text("Match code  %s", code.c_str());
        ImGui::SameLine();
        if (button("Copy code")) copy_match_code();
        ImGui::SameLine();
        if (button("Copy invite")) copy_match_code(true);
        bool ready = false;
        int own_color = std::clamp(settings_.duel_color, 0, 7);
        static constexpr std::array<const char*, 8> color_names{
            "Purple", "Blue", "Cyan", "Green", "Yellow", "Orange", "Pink", "Red"};
        for (const auto& player : party_state.at("players")) {
            const int seat_color = std::clamp(player.value("color", 0), 0, 7);
            ImGui::Text("%s (%s)  %s", player.at("name").get_ref<const std::string&>().c_str(),
                        color_names[seat_color],
                        player.at("ready") == true ? "Ready" : "Not ready");
            if (player.at("you") == true) {
                ready = player.at("ready") == true;
                own_color = seat_color;
            }
        }
        if (party_state.at("players").size() == 1) ImGui::TextUnformatted("Open slot");
        ImGui::Text("KAY/O color: %s", color_names[own_color]);
        ImGui::BeginDisabled(connecting || party_busy);
        draw_duel_lobby_settings();
        for (int i = 0; i < 8; ++i) {
            if (i % 4 != 0) ImGui::SameLine();
            if (button(color_names[i], 88, own_color == i)) {
                duel_lobby_action("color", std::to_string(i));
            }
        }
        if (button(ready ? "Unready" : "Ready")) {
            duel_lobby_action("ready", duel_identity_name());
        }
        ImGui::SameLine();
        if (button("Leave lobby") || (esc && !connecting)) duel_lobby_action("leave");
        ImGui::EndDisabled();
        break;
    }
    case Screen::settings:
        if (button("Back") || esc) {
            return_from_settings();
        } else {
            settings_page(fov, reflex_available);
        }
        break;
    case Screen::pause:
        if (button("Resume", 120, true) || esc) {
            action = MenuAction::resume;
        }
        ImGui::SameLine();
        if (button("Settings")) {
            return_to_ = Screen::pause;
            screen_ = Screen::settings;
        }
        ImGui::SameLine();
        if (button("End round")) {
            action = MenuAction::finish;
        }
        break;
    case Screen::results:
        ImGui::Text("Drill   %s", selected().name.c_str());
        ImGui::Text("Time   %.1f s", result_.seconds);
        if (result_.score) {
            ImGui::Text("Score   %.0f", *result_.score);
        }
        if (result_.hit_rate) {
            ImGui::Text("Hit rate   %.1f%%", *result_.hit_rate * 100);
        }
        if (std::ranges::any_of(result_.best_scores, [](const auto& best) { return bool(best); })) {
            ImGui::TextUnformatted("Rank records");
            for (std::size_t i = 0; i < result_.best_scores.size(); ++i) {
                if (const auto best = result_.best_scores[i]) {
                    ImGui::Text("%s   %s", ranks[i], result_.record_text(*best).c_str());
                }
            }
        } else {
            ImGui::TextDisabled("No rank records yet");
        }
        if (button("Play again", 120, true)) {
            action = MenuAction::start;
        }
        ImGui::SameLine();
        if (button("Drills") || esc) {
            action = MenuAction::leave;
        }
        break;
    case Screen::duel_summary:
        if (duel_summary_) {
            const auto ms = [](std::optional<double> value) {
                return value ? std::format("{:.0f} ms", *value) : std::string("-");
            };
            const auto percent = [](std::optional<double> value) {
                return value ? std::format("{:.0f}%", *value * 100) : std::string("-");
            };
            ImGui::Text("%s   %s",
                        duel_summary_->map.empty() ? "Duel" : map_name(duel_summary_->map),
                        duel_summary_->opponent.c_str());
            ImGui::Text("Scenes %lld   Won %lld   Lost %lld   Skipped %lld",
                        static_cast<long long>(duel_summary_->scenes),
                        static_cast<long long>(duel_summary_->wins),
                        static_cast<long long>(duel_summary_->losses),
                        static_cast<long long>(duel_summary_->skipped));
            ImGui::Text("Reaction %s   Time to kill %s",
                        ms(duel_summary_->reactionMs).c_str(),
                        ms(duel_summary_->timeToKillMs).c_str());
            ImGui::Text("First shot %s   Counter strafe %s",
                        percent(duel_summary_->firstShotAccuracy).c_str(),
                        percent(duel_summary_->counterStrafeRate).c_str());
            ImGui::Text("Damage dealt %.0f   Damage taken %.0f",
                        duel_summary_->damageDealt / 100.0, duel_summary_->damageTaken / 100.0);
            ImGui::Text("Hits %lld head / %lld body / %lld legs",
                        static_cast<long long>(duel_summary_->hits[0]),
                        static_cast<long long>(duel_summary_->hits[1]),
                        static_cast<long long>(duel_summary_->hits[2]));
        }
        if (!party_state.is_null()) {
            if (button("Rematch", 160, true)) close_duel_summary(true);
            ImGui::SameLine();
        }
        if (button(party_state.is_null() ? "Back to menu" : "Back to lobby", 160) || esc)
            close_duel_summary();
        break;
    case Screen::collection:
    case Screen::calibration:
        if (button("Back") || esc) {
            set_screen(Screen::drills);
        }
        break;
    case Screen::agent_picker:
        for (const char* name : {"jett", "neon", "chamber", "reyna", "iso", "raze"}) {
            if (button(name, 140, ui_prefs_.agent == name)) {
                ui_prefs_.agent = name;
                save_ui_prefs();
                action = MenuAction::start;
            }
            ImGui::SameLine();
        }
        if (button("Close") || esc) {
            action = MenuAction::resume;
        }
        break;
    case Screen::connecting:
        ImGui::SetNextWindowPos({float(renderer.width()) / 2, float(renderer.height()) / 2},
                                ImGuiCond_Always, {.5f, .5f});
        ImGui::Begin("Connecting", nullptr, ImGuiWindowFlags_NoDecoration |
                                            ImGuiWindowFlags_NoInputs |
                                            ImGuiWindowFlags_AlwaysAutoResize |
                                            ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextUnformatted("Loading");
        ImGui::End();
        break;
    case Screen::match_overlay:
        (void)button("Resume", 260, true);
        (void)button("Settings", 260);
        (void)button("Leave", 260);
        break;
    case Screen::buy_menu:
    case Screen::playing:
    case Screen::loading:
    case Screen::combat_report:
        break;
    }
    ImGui::End();
    ImGui::Render();
    auto* target = renderer.target();
    renderer.context()->OMSetRenderTargets(1, &target, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    return action;
}

void Menus::draw_online_hud(const av::D3D11Renderer& renderer, const std::string& status)
{
    if (using_rml()) {
        player_screens_->draw_online_hud(renderer, status);
        return;
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({float(renderer.width()) / 2, 22}, ImGuiCond_Always, {.5f, 0});
    ImGui::Begin("Room", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted(status.c_str());
    ImGui::End();
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

void Menus::draw_combat_report(const av::D3D11Renderer& renderer, const CombatReport& report,
                               float opacity)
{
    if (!player_screens_) player_screens_ = std::make_unique<PlayerScreens>(*this, renderer);
    if (combat_report_ != report) {
        set_combat_report(report);
        player_screens_->invalidate();
    }
    (void)player_screens_->draw(renderer, Screen::combat_report, false, 103.0, false, opacity);
}

void Menus::draw_loading(av::D3D11Renderer& renderer)
{
    draw_load_screen(renderer, Screen::loading);
}

void Menus::draw_connecting(av::D3D11Renderer& renderer)
{
    draw_load_screen(renderer, Screen::connecting);
}

void Menus::draw_load_screen(av::D3D11Renderer& renderer, Screen screen)
{
    if (use_rml_) {
        try {
            if (!player_screens_) {
                player_screens_ = std::make_unique<PlayerScreens>(*this, renderer);
            }
            // The fill width changes every frame; the motion tick writes it. Only
            // content inputs belong in the key, so the step list is not rebuilt per frame.
            auto key = std::format("{}|{}|{}", static_cast<int>(screen), connecting_map,
                                   loading_step);
            if (key != load_key_) {
                load_key_ = std::move(key);
                player_screens_->invalidate();
            }
            player_screens_->draw(renderer, screen, false, 103.0, false);
            (void)renderer.present(settings_.vsync);
            return;
        } catch (const std::exception& failure) {
            use_rml_ = false;
            player_screens_.reset();
            error_ = failure.what();
        }
    }
    draw_load_fallback(renderer);
}

// Plain fallback for when the RmlUi screens cannot start. It keeps the destination,
// progress source and sweep so a failed UI start does not look frozen during a load.
void Menus::draw_load_fallback(av::D3D11Renderer& renderer)
{
    constexpr float background[4]{.043f, .051f, .071f, 1};
    renderer.clear(background);
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({float(renderer.width()) / 2, float(renderer.height()) / 2},
                            ImGuiCond_Always, {.5f, .5f});
    ImGui::Begin("Loading", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted("Loading");
    if (!connecting_map.empty()) ImGui::TextUnformatted(map_name(connecting_map));
    constexpr float bar_width = 280.f;
    constexpr float bar_height = 4.f;
    const ImVec2 bar = ImGui::GetCursorScreenPos();
    auto* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(bar, {bar.x + bar_width, bar.y + bar_height},
                        ImGui::GetColorU32(ink(theme::raised)));
    if (loading_fill >= 0.f) {
        list->AddRectFilled(bar, {bar.x + bar_width * std::clamp(loading_fill, 0.f, 1.f),
                                  bar.y + bar_height}, ImGui::GetColorU32(ink(theme::accent)));
    } else {
        const bool motion = !ui_reduced_motion() && settings_.interface_mode != InterfaceMode::performance;
        const float seconds = static_cast<float>(ImGui::GetTime());
        const auto [left, right] = loading::visible_sweep(seconds + .55f, motion);
        list->AddRectFilled({bar.x + bar_width * left, bar.y},
                            {bar.x + bar_width * right, bar.y + bar_height},
                            ImGui::GetColorU32(ink(theme::accent)));
    }
    ImGui::Dummy({bar_width, bar_height});
    ImGui::End();
    ImGui::Render();
    auto* target = renderer.target();
    renderer.context()->OMSetRenderTargets(1, &target, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    (void)renderer.present(settings_.vsync);
}
}
