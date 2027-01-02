#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "player_screens.hpp"
#include "duel_preview.hpp"
#include "menus.hpp"
#include "buy_menu_input.hpp"
#include "menu_side_button.hpp"
#include "match_chat_input.hpp"
#include <cstring>
#include "scoreboard.hpp"
#include "scroll_input.hpp"
#include "loading_motion.hpp"
#include "online_session.hpp"
#include "lobby_http.hpp"
#include <shellapi.h>
#include "valorant_import.hpp"

#include "../installer_common/theme.hpp"
#include "av/core/json.hpp"
#include "av/input/raw_input.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/transport.hpp"
#include "av/platform/system_font.hpp"
#include "av/platform/window.hpp"
#include "av/render/d3d11_renderer.hpp"
#include "av/render/upload_context.hpp"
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
#ifndef _WIN32
#include <SDL3/SDL_clipboard.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <format>
#include <fstream>
#include <future>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>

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

std::optional<av::net::UdpEndpoint> resolve_directory_endpoint(const std::string& host, std::uint16_t port,
    std::stop_token stop, directory::Probes::Clock::time_point deadline)
{
    using Clock = directory::Probes::Clock;
#ifndef _WIN32
    // getaddrinfo cannot be cancelled, so a slow lookup finishes on its own after this returns.
    std::promise<std::optional<av::net::UdpEndpoint>> lookup;
    auto found = lookup.get_future();
    std::thread([lookup = std::move(lookup), host, port]() mutable {
        try {
            lookup.set_value(av::net::UdpSocket::resolve(host.c_str(), port));
        } catch (const std::exception&) {
            lookup.set_value(std::nullopt);
        }
    }).detach();
    while (found.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) {
        if (stop.stop_requested() || Clock::now() >= deadline) return {};
    }
    return found.get();
#else
    IN_ADDR address{};
    if (InetPtonA(AF_INET, host.c_str(), &address) == 1) return av::net::UdpEndpoint{address.S_un.S_addr, port};
    if (host.find_first_not_of("0123456789.") == host.npos || Clock::now() >= deadline) return {};

    const std::wstring hostname(host.begin(), host.end());
    ADDRINFOEXW hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    OVERLAPPED completion{};
    completion.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!completion.hEvent) return {};
    HANDLE lookup{};
    ADDRINFOEXW* found{};
    int result = GetAddrInfoExW(hostname.c_str(), nullptr, NS_DNS, nullptr, &hints, &found,
        nullptr, &completion, nullptr, &lookup);
    if (result == WSA_IO_PENDING) {
        while (!stop.stop_requested() && Clock::now() < deadline &&
               WaitForSingleObject(completion.hEvent, 5) == WAIT_TIMEOUT) {}
        if (WaitForSingleObject(completion.hEvent, 0) == WAIT_TIMEOUT) {
            GetAddrInfoExCancel(&lookup);
            // The event also covers a lookup that completed concurrently with cancellation.
            WaitForSingleObject(completion.hEvent, INFINITE);
        }
        result = GetAddrInfoExOverlappedResult(&completion);
    }
    std::optional<av::net::UdpEndpoint> peer;
    if (result == 0 && found && found->ai_addr && found->ai_addrlen >= sizeof(sockaddr_in)) {
        const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(found->ai_addr);
        peer = av::net::UdpEndpoint{ipv4->sin_addr.s_addr, port};
    }
    if (found) FreeAddrInfoExW(found);
    CloseHandle(completion.hEvent);
    return peer;
#endif
}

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

std::string discord_avatar_key(std::string_view id, std::string_view hash)
{
    if (id.empty() || id.size() > 22 || hash.empty() || hash.size() > 128 ||
        id.find_first_not_of("0123456789") != std::string::npos ||
        hash.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
            std::string::npos) return {};
    return std::string(id) + '/' + std::string(hash);
}

std::string discord_avatar_key(const nlohmann::json& profile)
{
    const auto id = profile.find("discordId");
    const auto hash = profile.find("discordAvatar");
    if (id == profile.end() || !id->is_string() || hash == profile.end() || !hash->is_string()) return {};
    return discord_avatar_key(id->get_ref<const std::string&>(), hash->get_ref<const std::string&>());
}

bool download_discord_avatar(const std::filesystem::path& destination, std::string_view key)
{
    const auto path = L"/avatars/" + std::wstring(key.begin(), key.end()) +
                      L".webp?size=128";
    Http session(WinHttpOpen(L"AimVal", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 3000, 3000, 3000, 5000)) return false;
    Http connection(WinHttpConnect(session.get(), L"cdn.discordapp.com", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return false;
    Http request(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr,
                                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    WINHTTP_FLAG_SECURE));
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return false;
    DWORD status = 0, length = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX) ||
        status != 200) return false;
    std::vector<unsigned char> bytes;
    for (;;) {
        DWORD count = 0;
        unsigned char buffer[4096];
        if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &count)) return false;
        if (!count) break;
        bytes.insert(bytes.end(), buffer, buffer + count);
        if (bytes.size() > 2 * 1024 * 1024) return false;
    }
    if (bytes.size() <= 12 || !std::equal(bytes.begin(), bytes.begin() + 4, "RIFF") ||
        !std::equal(bytes.begin() + 8, bytes.begin() + 12, "WEBP")) return false;
    return write_account_file(destination, bytes.data(), bytes.size());
}

std::string discord_avatar_image(std::string_view key, bool fetch)
{
    if (key.empty()) return {};
    auto name = "discord_" + std::string(key) + ".webp";
    std::ranges::replace(name, '/', '_');
    const auto path = lobby_cache_dir() / name;
    std::error_code error;
    if (std::filesystem::is_regular_file(path, error)) return "lobby-cache/" + name;
    if (!fetch) return {};
    // Home and Standings can ask for the same avatar while a download is in progress.
    static std::mutex downloads;
    const std::scoped_lock lock(downloads);
    if (std::filesystem::is_regular_file(path, error) || download_discord_avatar(path, key))
        return "lobby-cache/" + name;
    return {};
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
        const auto key = menu_side_button(msg, wp, lp);
        if (av::detail::is_side_button(key)) DefSubclassProc(window, msg, wp, lp);
        return key ? TRUE : 0;
    }
    return DefSubclassProc(window, msg, wp, lp);
}

std::string bound_key_name(unsigned vk)
{
    return format_keybind_code(vk);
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
      settings_tab_(initial_tab), use_rml_(use_rml)
{
    enforce_competitive_lighting(settings_);
    enforce_competitive_lighting(default_settings_);
    duel_own_color = std::clamp(settings_.duel_color, 0, 7);
    duel_own_agent = std::string(normalize_duel_agent(settings_.duel_agent));
    duel_name = settings_.duel_name;
    const auto data = av::executable_folder() / "data";
    settings_.profile_directory = default_settings_.profile_directory = path_.parent_path();
    account_capture_view_ = account_capture_view_mode;
    if (lobby_capture_view_mode == "practice-pause" || lobby_capture_view_mode == "practice-collection") {
        practice_held_key_ = "vandal";
        if (lobby_capture_view_mode == "practice-collection") return_to_ = Screen::pause;
    }
    if (lobby_capture_view_mode.starts_with("pause-")) {
        const auto& view = lobby_capture_view_mode;
        if (view == "pause-local-settings") {
            return_to_ = Screen::pause;
        } else if (view == "pause-match-settings") {
            match_overlay_.open = true;
            match_overlay_.settings = true;
            publish_match_overlay();
        } else {
            match_controls_.map = "ascent";
            match_controls_.map_picker = view == "pause-match-local";
            match_controls_.duel = view == "pause-match-host" || view == "pause-match-guest" || view == "pause-host-map-picker";
            match_controls_.host = view == "pause-match-host" || view == "pause-host-map-picker";
            match_controls_.can_spectate = view == "pause-match-guest" || view == "pause-match-online";
            match_controls_.spectating = view == "pause-match-online";
            match_controls_.available_maps = {"ascent", "duality", "pitt"};
            if (match_controls_.duel) {
                match_controls_.scene = 3;
                match_controls_.scene_limit = 10;
            }
            host_map_picker_open_ = view == "pause-host-map-picker";
        }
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
    if (const auto font = av::system_font("bahnschrift.ttf"); !font.empty()) {
        io.Fonts->AddFontFromFileTTF(font.string().c_str(), theme::body + 1.f);
        io.Fonts->AddFontFromFileTTF(font.string().c_str(), theme::heading);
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
    duel_probe_stop_.request_stop();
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
    if ((msg == WM_ACTIVATEAPP && !wp) || (msg == WM_SIZE && wp == SIZE_MINIMIZED))
        duel_probe_stop_.request_stop();
    const bool chat_open = match_chat_open();
    const auto window = static_cast<HWND>(window_);
    if ((msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) && GetForegroundWindow() != window) {
        // Windows routes inactive scrolling. Keep it out of every normal input path.
        if (msg == WM_MOUSEWHEEL && !IsIconic(window) && IsWindowVisible(window)) {
            if (chat_open) chat_mouse(msg, wp, lp, true);
            else if (open() && use_rml_ && player_screens_)
                player_screens_->scroll_home_chat(wp, lp);
        }
        return true;
    }
    const bool chat_enter = match_chat_key_enabled_ && msg == WM_KEYDOWN && wp == VK_RETURN &&
        GetForegroundWindow() == static_cast<HWND>(window_);
    const bool shift = chat_enter && GetKeyState(VK_SHIFT) < 0;
    const bool enabled = chat_enter && (shift || !scoreboard_bind_down(settings_.binds, 0, av::physical_key_down));
    const auto chat_key = match_chat_key(msg, wp, lp, chat_open, enabled, shift, match_chat_available_);
    if (chat_key == MatchChatKey::open_match || chat_key == MatchChatKey::open_global) {
        open_match_chat(chat_key == MatchChatKey::open_match ? MatchChatScope::match : MatchChatScope::global);
        return true;
    }
    if (chat_open || match_chat_key_capture_) {
        if (msg == WM_APPCOMMAND) return true;
        if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) {
            if (chat_open) chat_mouse(msg, wp, lp);
            return true;
        }
        if (msg == WM_CHAR) {
            if (chat_open) match_chat_editor_.type(wp);
            return true;
        }
        if (chat_key == MatchChatKey::cancel) {
            if (std::exchange(gradient_open_, false)) {
                gradient_dragging_ = false;
                return true;
            }
            if (std::exchange(match_chat_settings_open_, false) || std::exchange(chat_people_open, false))
                return true;
            if (!chat_selected_.sender.empty()) {
                chat_selected_ = {};
                return true;
            }
        }
        if (chat_key == MatchChatKey::send) submit_chat_draft();
        if (chat_key == MatchChatKey::cancel) close_match_chat();
        if (chat_open && msg == WM_KEYDOWN && chat_key == MatchChatKey::none) {
            const bool ctrl = GetKeyState(VK_CONTROL) < 0;
            if (wp == VK_PRIOR || wp == VK_NEXT) {
                chat_input_.pages += wp == VK_PRIOR ? 1 : -1;
            } else if (ctrl && (wp == VK_HOME || wp == VK_END)) {
                chat_input_.oldest = wp == VK_HOME;
                ++chat_input_.jump;
            } else if (ctrl && wp == 'C') {
                copy_chat(match_chat_editor_.text);
            } else if (ctrl && wp == 'V') {
                for (wchar_t unit : menu_wide(paste_chat())) {
                    if (unit >= 0x20 && unit != 0x7F) match_chat_editor_.type(unit);
                }
            } else if (wp == VK_UP || wp == VK_DOWN) {
                if (wp == VK_UP && chat_sent_index_ > 0) {
                    if (chat_sent_index_ == chat_sent_.size()) chat_recall_draft_ = match_chat_editor_.text;
                    match_chat_editor_.replace(chat_sent_[--chat_sent_index_]);
                } else if (wp == VK_DOWN && chat_sent_index_ < chat_sent_.size()) {
                    ++chat_sent_index_;
                    match_chat_editor_.replace(chat_sent_index_ == chat_sent_.size() ?
                        chat_recall_draft_ : chat_sent_[chat_sent_index_]);
                }
            } else if (wp == VK_TAB) {
                const auto command = parse_chat_command(match_chat_editor_.text);
                const bool complete = command.kind == ChatCommandKind::whisper && command.text.empty();
                if (complete) {
                    const auto person = std::ranges::find_if(chat_people, [&](const auto& player) {
                        return command.target.empty() || chat_contains(player.name, command.target);
                    });
                    if (person != chat_people.end()) match_chat_editor_.replace("/w \"" + person->name + "\" ");
                } else {
                    const int direction = GetKeyState(VK_SHIFT) < 0 ? 3 : 1;
                    int channel = chat_tab_ + 1;
                    for (int i = 0; i < 4; ++i) {
                        channel = (channel + direction) % 4;
                        if (!channel) {
                            chat_tab_ = -1;
                            break;
                        }
                        const auto scope = static_cast<MatchChatScope>(channel - 1);
                        if (chat_channel_visible(settings_.chat, scope, false) &&
                            (scope != MatchChatScope::private_chat || chat_features.private_chat)) {
                            chat_tab_ = channel - 1;
                            switch_chat_scope(scope);
                            break;
                        }
                    }
                }
            } else {
                match_chat_editor_.edit(wp, ctrl);
            }
        }
        if (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP)
            return true;
    }
    const bool overlay_visible = match_overlay_visible_.load() || buy_menu_open_.load();
    const bool menu_open = open();
    if (!menu_open && !overlay_visible) {
        return false;
    }
    const unsigned side_button = menu_side_button(msg, wp, lp);
    if (side_button && (!menu_open || binding_.empty() || msg == WM_XBUTTONUP)) {
        if (!menu_open && buy_menu_open_.load() && !match_overlay_visible_.load() &&
            GetForegroundWindow() == static_cast<HWND>(window_) &&
            (msg == WM_XBUTTONDOWN || msg == WM_XBUTTONDBLCLK || msg == WM_APPCOMMAND) &&
            matches_buy_bind(settings_.binds, side_button)) {
            request_buy_close(side_button);
        }
        return true;
    }
    if (!menu_open && overlay_visible) {
        const bool release = msg == WM_KILLFOCUS || msg == WM_CAPTURECHANGED;
        if (!release && GetForegroundWindow() != static_cast<HWND>(window_)) return false;
        const bool is_buy = buy_menu_open_.load() && !match_overlay_visible_.load();
        const auto pointer_key = msg == WM_MBUTTONDOWN ? VK_MBUTTON :
            msg == WM_MOUSEWHEEL ? wheel_key(GET_WHEEL_DELTA_WPARAM(wp)) :
            msg == WM_MOUSEHWHEEL ? hwheel_key(GET_WHEEL_DELTA_WPARAM(wp)) : 0;
        if (is_buy && pointer_key && matches_buy_bind(settings_.binds, pointer_key)) {
            request_buy_close(pointer_key);
            return true;
        }
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            const bool repeat = (lp & (1 << 30)) != 0;
            const auto key = av::window_physical_key(static_cast<unsigned>(wp), lp);
            const auto action = buy_menu_key(is_buy, settings_.binds, key, repeat);
            if (action != BuyMenuKey::pass) {
                if (action == BuyMenuKey::close) request_buy_close(key);
                return true;
            }
            if (key == VK_ESCAPE) {
                if (!repeat) {
                    if (!is_buy && use_rml_) {
                        std::lock_guard lock(match_message_mutex_);
                        match_messages_.push_back({msg, wp, lp});
                    } else {
                        request_match_overlay(MatchOverlayAction::resume);
                    }
                }
                return true;
            }
        }
        const bool input = msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN ||
            msg == WM_LBUTTONUP || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP ||
            msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MOUSEWHEEL ||
            msg == WM_MOUSEHWHEEL || msg == WM_MOUSELEAVE || msg == WM_KEYDOWN ||
            msg == WM_KEYUP || msg == WM_CHAR || release;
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
                if (use_rml_ && player_screens_) player_screens_->invalidate();
            } else {
                escape_ = true;
            }
        }
        return true;
    }
    if (!binding_.empty()) {
        unsigned key = side_button;
        switch (msg) {
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
            key = av::window_physical_key(static_cast<unsigned>(wp), lp);
            break;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: key = VK_LBUTTON; break;
        case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: key = VK_RBUTTON; break;
        case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: key = VK_MBUTTON; break;
        case WM_MOUSEWHEEL:
            if (const int delta = GET_WHEEL_DELTA_WPARAM(wp); delta != 0)
                key = delta > 0 ? wheel_up_key : wheel_down_key;
            break;
        case WM_MOUSEHWHEEL:
            if (const int delta = GET_WHEEL_DELTA_WPARAM(wp); delta != 0)
                key = delta > 0 ? wheel_right_key : wheel_left_key;
            break;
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

bool Menus::capture_open_control(std::string_view selector)
{
    return player_screens_ && player_screens_->capture_open_control(selector);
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
    if (next == Screen::drills) practice_selection_.reset();
    if (screen_ == Screen::results && next != Screen::results) set_practice_timeline({});
    if (screen_ == Screen::servers && next != screen_) {
        cancel_login();
        standings_from_home_ = open_standings_pending_ = false;
        account_.page = DuelAccount::Page::servers;
        account_.player = nullptr;
        account_.draft = account_.owner;
    }
    if (next != Screen::playing && next != Screen::settings) {
        close_match_overlay();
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
        duel_return_to_drills_ = screen_ == Screen::drills ||
            (screen_ == Screen::server_agent_picker && server_agent_caller_ == Screen::drills);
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
    if (player_screens_ && screen_ == Screen::drills && next != screen_) {
        player_screens_->suspend_menu_clips();
    }
    if (player_screens_ && screen_ == Screen::collection && next != screen_) {
        player_screens_->release_collection_preview();
    }
    if (player_screens_ && next != Screen::playing) {
        player_screens_->invalidate();
    }
    if (screen_ != next) duel_probe_stop_.request_stop();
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
    if (!match_overlay_.visible()) host_map_picker_open_ = false;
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
    match_overlay_.leave_collection();
    publish_match_overlay();
    clear_match_messages();
}

void Menus::close_match_overlay()
{
    if (match_collection()) return_from_collection();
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

bool Menus::open_match_collection()
{
    if (!use_rml_ || !player_screens_ || !match_overlay_.enter_collection()) return false;
    cancel_host_map_picker();
    clear_match_messages();
    return true;
}

void Menus::return_from_collection()
{
    if (match_collection()) {
        player_screens_->release_collection_preview();
        match_overlay_.leave_collection();
        clear_match_messages();
    } else {
        set_screen(return_to_ == Screen::pause ? Screen::pause : Screen::drills);
    }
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

void Menus::open_discord()
{
    ShellExecuteW(nullptr, L"open", L"https://discord.bambooz.dev", nullptr, nullptr, SW_SHOWNORMAL);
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
        // Only the game thread draws Collection and owns its appearance edits.
        const bool collection = GetCurrentThreadId() ==
            GetWindowThreadProcessId(static_cast<HWND>(window_), nullptr) && match_collection();
        const bool escape = collection && std::ranges::any_of(messages, [](const auto& message) {
            return message.message == WM_KEYDOWN && message.wp == VK_ESCAPE;
        });
        (void)player_screens_->draw(renderer, collection ? Screen::collection : Screen::match_overlay,
                                    escape, fov, reflex_available);
        for (const auto& message : messages) {
            if (message.message == WM_KEYDOWN && message.wp == VK_ESCAPE) {
                if (collection) continue;
                if (!player_screens_->dismiss_menu_select()) request_match_overlay(MatchOverlayAction::resume);
            } else {
                player_screens_->message(message.message, message.wp, message.lp);
            }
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
    const auto finish = [&] {
        ImGui::End();
        ImGui::Render();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        ImGui::SetCurrentContext(previous);
    };
    const auto controls = match_controls();
    if (!controls.host) host_map_picker_open_ = false;
    if (host_map_picker_open_) {
        ImGui::TextUnformatted("Change map");
        if (ImGui::BeginChild("Maps", {280, std::min(420.0f, io.DisplaySize.y * .55f)})) {
            for (const auto& id : controls.available_maps) {
                if (ImGui::Button(map_name(id), {260, 36}) && host_map_picker_open_.exchange(false))
                    request_match_overlay(MatchOverlayAction::change_map, id);
            }
        }
        ImGui::EndChild();
        if (ImGui::Button("Cancel", {260, 36})) host_map_picker_open_ = false;
        finish();
        return;
    }
    ImGui::TextUnformatted("Match");
    ImGui::Spacing();
    if (ImGui::Button("Resume", {260, 36})) {
        request_match_overlay(MatchOverlayAction::resume);
    }
    if (ImGui::Button("Settings", {260, 36})) {
        request_match_overlay(MatchOverlayAction::settings);
    }
    if (ImGui::Button("Discord", {260, 36})) open_discord();
    if (ImGui::Button("Leave", {260, 36})) {
        request_match_overlay(MatchOverlayAction::leave);
    }
    if (!controls.report_label.empty() && ImGui::Button(controls.report_label.c_str(), {260, 36}))
        request_match_overlay(MatchOverlayAction::report_server);
    if (controls.can_spectate && ImGui::Button(controls.spectating ? "Play" : "Spectate", {260, 36}))
        request_match_overlay(controls.spectating ? MatchOverlayAction::play : MatchOverlayAction::spectate);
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
    if (controls.host) {
        ImGui::BeginDisabled(controls.available_maps.empty());
        if (ImGui::Button("Change map", {260, 36})) host_map_picker_open_ = true;
        ImGui::EndDisabled();
    } else if (controls.map_picker) {
        const bool can_switch = !controls.available_maps.empty();
        if (can_switch) {
            if (std::ranges::find(controls.available_maps, match_map_selection_) ==
                controls.available_maps.end()) {
                match_map_selection_ = controls.available_maps.front();
            }
        } else {
            match_map_selection_ = controls.map;
        }
        const std::string preview = match_map_selection_.empty() ? "Arena" : map_name(match_map_selection_);
        if (ImGui::BeginCombo("Map", preview.c_str())) {
            if (can_switch) {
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
    finish();
}

void Menus::open_buy_menu()
{
    {
        std::lock_guard lock(buy_mutex_);
        buy_request_.clear();
        buy_close_request_.reset();
    }
    buy_hovered_ = false;
    ++buy_opens_;
    buy_menu_open_ = true;
}

void Menus::close_buy_menu()
{
    buy_menu_open_ = false;
}

void Menus::open_match_chat(MatchChatScope scope)
{
    match_chat_scope_ = scope;
    chat_tab_ = -1;
    match_chat_editor_.replace(chat_drafts_[static_cast<int>(scope)]);
    chat_sent_index_ = chat_sent_.size();
    chat_input_ = {};
    match_chat_settings_open_ = false;
    ++chat_generation_;
    {
        std::lock_guard lock(chat_settings_viewport_mutex_);
        chat_layout_ = {};
    }
    match_chat_open_ = true;
}

#ifdef _WIN32
std::string Menus::paste_chat() const
{
    if (!OpenClipboard(static_cast<HWND>(window_))) return {};
    std::wstring wide;
    if (const auto handle = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* text = static_cast<const wchar_t*>(GlobalLock(handle))) {
            const auto length = GlobalSize(handle) / sizeof(wchar_t);
            const auto view = std::wstring_view(text, std::min<std::size_t>(length, 2000));
            wide = view.substr(0, view.find(L'\0'));
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return menu_utf8(wide);
}

void Menus::copy_chat(std::string_view text) const
{
    const auto wide = menu_wide(text);
    if (!OpenClipboard(static_cast<HWND>(window_))) return;
    const auto bytes = (wide.size() + 1) * sizeof(wchar_t);
    if (const auto handle = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        bool copied = false;
        if (auto* data = GlobalLock(handle)) {
            std::memcpy(data, wide.c_str(), bytes);
            GlobalUnlock(handle);
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, handle);
        }
        if (!copied) GlobalFree(handle);
    }
    CloseClipboard();
}
#else
std::string Menus::paste_chat() const
{
    const std::unique_ptr<char, decltype(&SDL_free)> text(SDL_GetClipboardText(), SDL_free);
    return text ? menu_utf8(menu_wide(text.get()).substr(0, 2000)) : std::string{};
}

void Menus::copy_chat(std::string_view text) const { SDL_SetClipboardText(std::string(text).c_str()); }
#endif

void Menus::close_match_chat()
{
    gradient_open_ = false;
    gradient_dragging_ = false;
    match_chat_key_capture_ = true;
    match_chat_open_ = false;
    ++chat_generation_;
    chat_drafts_[static_cast<int>(match_chat_scope_)] = match_chat_editor_.text;
    chat_people_open = false;
    chat_selected_ = {};
    chat_input_.dragging = false;
    match_chat_settings_open_ = false;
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

std::string Menus::likely_drill_map() const
{
    return screen_ == Screen::drills && player_screens_ ? player_screens_->likely_drill_map() : std::string{};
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
    if (origin.code.size() != 16) return false;
    for (auto& c : origin.code) {
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    if (origin.replay) {
        const auto builtin = std::ranges::find_if(drills_, [&](const Drill& drill) {
            return !drill.is_creator && drill.id == origin.code;
        });
        if (builtin != drills_.end()) {
            select_drill(builtin->file);
            origin.builtin = true;
            launch_config_ = {};
            launch_config_.workshop = std::move(origin);
            return true;
        }
    }
    const auto file = "workshop-" + origin.code + ".json";
    if (origin.replay) {
        const auto& scene = origin.published;
        workshop_replay_ = WorkshopReplayLaunch{
            {.id = origin.code, .name = scene.item.name, .map = scene.doc.environment.map.value_or(""),
             .file = file, .is_creator = true}, std::move(origin)};
        return true;
    }
    launch_config_.workshop.reset();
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

std::vector<PracticePose> Menus::practice_poses(std::string_view map) const
{
    if (path_.empty()) return {};
    const auto folder = path_.parent_path() / "practice-positions" / map;
    std::vector<std::filesystem::path> files;
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        if (it->path().extension() == ".json") files.push_back(it->path());
    }
    std::ranges::sort(files);

    std::vector<PracticePose> poses;
    for (const auto& file : files) {
        try {
            const auto row = av::read_json(file);
            const auto feet = row.at("feet").get<std::array<double, 3>>();
            const auto yaw = row.at("yaw").get<double>();
            const auto pitch = row.at("pitch").get<double>();
            if (std::ranges::all_of(feet, [](double v) { return std::isfinite(v); }) &&
                std::isfinite(yaw) && std::isfinite(pitch) && std::abs(pitch) <= 1.5707963267948966) {
                poses.push_back({{feet[0], feet[1], feet[2]}, {yaw, pitch}, row.value("incendiary", false)});
            }
        } catch (const std::exception&) {
            // Leave an unreadable saved position available for recovery.
        }
    }
    return poses;
}

void Menus::store_practice_pose(const av::sim::PlayerState& player)
{
    if (!practice_selection_ || path_.empty()) return;
    if (!player.grounded || player.crouchAmount > 0 || player.inKillVolume) {
        error("Stand on solid ground to save a position.");
        return;
    }
    store_practice_pose(PracticePose{player.position, player.view});
}

void Menus::store_practice_pose(const PracticePose& pose)
{
    if (!practice_selection_ || path_.empty()) return;
    const auto folder = path_.parent_path() / "practice-positions" / practice_selection_->map;
    const auto file = folder / std::format("{}-{}.json",
        std::chrono::system_clock::now().time_since_epoch().count(), GetCurrentProcessId());
    auto temp = file;
    temp += ".tmp";
    try {
        std::filesystem::create_directories(folder);
        const auto& p = pose.feet;
        const nlohmann::json row{{"feet", {p.x, p.y, p.z}}, {"yaw", pose.view.yaw}, {"pitch", pose.view.pitch},
                                 {"incendiary", pose.incendiary}};
        {
            std::ofstream out(temp, std::ios::binary);
            out.exceptions(std::ios::badbit | std::ios::failbit);
            out << row.dump();
            out.close();
        }
        std::filesystem::rename(temp, file);
        error({});
    } catch (const std::exception&) {
        std::error_code cleanup;
        std::filesystem::remove(temp, cleanup);
        error("Could not save this position.");
    }
}

std::optional<WorkshopOrigin> Menus::take_workshop_origin()
{
    if (practice_selection_) return std::nullopt;
    if (auto replay = std::exchange(workshop_replay_, std::nullopt)) return std::move(replay->origin);
    if (screen_ == Screen::results || screen_ == Screen::pause || screen_ == Screen::agent_picker)
        launch_config_.restart_workshop();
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
        {"fire", "Fire"}, {"ads", "Aim down sights"}, {"adsZoom2", "Toggle Zoom Level"}, {"reload", "Reload"}, {"use", "Use"},
        {"equipPrimary", "Primary weapon"}, {"equipSecondary", "Secondary weapon"},
        {"equipMelee", "Melee"}, {"equipSpike", "Spike"}, {"equipLast", "Last equipped weapon"}, {"inspect", "Inspect"},
        {"ability1", "Ability 1"}, {"ability2", "Ability 2"}, {"ability3", "Ability 3"},
        {"ultimate", "Ultimate"}, {"bigMap", "Map"}, {"buyMenu", "Buy menu"},
        {"scoreboard", "Scoreboard"},
        {"agentPicker", "Change agent"}, {"serverAgentPicker", "Change server agent"},
        {"allChat", "Global chat"},
        {"practiceSave", "Save practice position"},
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

void Menus::open_server_agent_picker()
{
    const auto listing = std::ranges::find_if(servers, [&](const auto& row) {
        return row.at("code") == room_request.code;
    });
    server_agent_options_.clear();
    for (const auto& agent : duel_agents) {
        if (listing != servers.end() && listing->value("abilities", false) &&
            (av::sim::agent_from_string(agent.id) == av::sim::AgentId::none ||
             (listing->contains("allowedAgents") &&
              !std::ranges::any_of(listing->at("allowedAgents"), [&](const auto& allowed) {
                  return allowed == agent.id;
              })))) continue;
        server_agent_options_.push_back(agent.id);
    }
    const auto saved = std::ranges::find(server_agent_options_, normalize_duel_agent(settings_.duel_agent));
    server_agent_choice_ = saved != server_agent_options_.end() ? *saved
        : server_agent_options_.empty() ? std::string_view{} : server_agent_options_.front();
    server_agent_caller_ = screen_;
    set_screen(Screen::server_agent_picker);
}

void Menus::open_match_agent_picker(std::uint8_t mask, std::string_view current)
{
    server_agent_options_.clear();
    for (const auto& agent : duel_agents) {
        if (mask & (1u << static_cast<unsigned>(av::sim::agent_from_string(agent.id))))
            server_agent_options_.push_back(agent.id);
    }
    if (server_agent_options_.empty()) return;
    const auto picked = std::ranges::find(server_agent_options_, current);
    server_agent_choice_ = picked != server_agent_options_.end() ? *picked : server_agent_options_.front();
    server_agent_caller_ = screen_;
    set_screen(Screen::server_agent_picker);
}

void Menus::cancel_server_agent_picker()
{
    if (connecting) return;
    if (!match_agent_picker_open()) room_request = {};
    error({});
    set_screen(server_agent_caller_);
}

MenuAction Menus::confirm_server_agent()
{
    if (connecting || server_agent_choice_.empty()) return MenuAction::none;
    if (match_agent_picker_open()) {
        set_screen(Screen::playing);
        return MenuAction::swap_agent;
    }
    room_request.server_agent = server_agent_choice_;
    duel_own_agent = settings_.duel_agent = room_request.server_agent;
    duel_own_color = std::clamp(settings_.duel_color, 0, 7);
    save();
    return MenuAction::connect;
}

void Menus::duel_lobby_action(std::string_view action, const std::string& value)
{
    if (connecting || party_busy || !party_command.is_null()) return;
    if (action == "servers" || action == "standings") {
        if (screen_ != Screen::servers) {
            server_caller_ = screen_;
            error({});
            set_screen(Screen::servers);
        }
        if (action == "standings") {
            standings_from_home_ = open_standings_pending_ = true;
            account_.page = DuelAccount::Page::standings;
            account_.board = nullptr;
            account_.period.clear();
            account_.previous.clear();
            account_.message.clear();
        } else {
            refresh_duel_panel();
        }
    } else if (action == "host") {
        party_command = {{"op", "host"}, {"map", room_request.map}, {"name", duel_identity_name()},
                         {"color", settings_.duel_color},
                         {"agent", std::string(normalize_duel_agent(settings_.duel_agent))}};
        if (account_profile_.signed_in && !account_profile_.discord_id.empty())
            party_command["discordId"] = account_profile_.discord_id;
        if (!room_request.weapon.empty()) party_command["weapon"] = room_request.weapon;
    } else if (action == "join" || action == "play") {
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
                         {"color", settings_.duel_color},
                         {"agent", std::string(normalize_duel_agent(settings_.duel_agent))}};
        if (action == "play") party_command["pickAgent"] = true;
        if (account_profile_.signed_in && !account_profile_.discord_id.empty())
            party_command["discordId"] = account_profile_.discord_id;
    } else if (action == "color" || action == "agent") {
        const bool abilities = !party_state.is_null() && party_state.value("abilities", false);
        if (action == "color") {
            int picked = settings_.duel_color;
            try {
                picked = std::stoi(value);
            } catch (...) {
                return;
            }
            if (picked < 0 || picked > 7) return;
            settings_.duel_color = picked;
            duel_own_color = picked;
            if (!abilities) {
                settings_.duel_agent = "vulcan";
                duel_own_agent = "vulcan";
            }
        } else {
            if (!is_valid_duel_agent(value)
                || (abilities && av::sim::agent_from_string(value) == av::sim::AgentId::none)) return;
            settings_.duel_agent = value;
            duel_own_agent = value;
        }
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
                         {"color", settings_.duel_color},
                         {"ready", ready}};
        if (action == "agent" || !abilities)
            party_command["agent"] = std::string(normalize_duel_agent(settings_.duel_agent));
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
    if (party_state.value("abilities", false))
        room_request.solo_agent = me.at("agent").get<std::string>();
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
    return quick_caps_.is_object() && quick_caps_.value("available", false) &&
        (!duel_quick_relay_only_ || quick_caps_.value("relay", false));
}

bool Menus::guest_can_join(const std::string& text) const
{
    return quick_host_guest_ok() && valid_quick_invite(text);
}

bool Menus::quick_host_guest_ok() const
{
    return quick_caps_.is_object() && quick_caps_.value("guest", false);
}

bool Menus::quick_host_public_ok() const
{
    return false;
}

bool Menus::quick_host_arena_ok() const
{
    return quick_host_enabled() && quick_caps_.value("arena", false) &&
        quick_caps_.value("relay", false) && duel_quick_relay_only_;
}

void Menus::start_quick_host(bool public_room, std::size_t capacity)
{
    start_quick_host(RoomRequest{{}, settings_.duel_map, "duels", {}, settings_.duel_weapon},
                     public_room, capacity);
}

void Menus::start_quick_host(RoomRequest request, bool public_room, std::size_t capacity)
{
    if (!quick_host_enabled()) {
        error("Hosting on this PC is unavailable. Try again or choose Official (NAE).");
        return;
    }
    if (public_room && !account_signed_in()) {
        error("Sign in to host a public server");
        return;
    }
    if (public_room && !quick_host_public_ok()) {
        error("Public hosting requires a server login token and an official relay");
        return;
    }
    if (!account_signed_in() && !quick_host_guest_ok()) {
        error("Sign in to host on this PC");
        return;
    }
    if (connecting || party_busy || !party_command.is_null() || quick_host_active()) return;
    resolve_room_loadout(request);
    if (request.weapon == "any") request.weapon = "vandal";
    error({});
    quick_host = std::make_unique<QuickHostSession>();
    quick_host->start_host(av::executable_folder(),
                           std::move(request),
                           duel_identity_name(), settings_.duel_color, duel_lobby_override,
                           duel_quick_relay_only_, !account_signed_in(), quick_host_guest_ok(), public_room,
                           quick_host_arena_ok() ? capacity : 0);
    if (quick_host->state() == QuickHostSession::State::failed) {
        error(quick_host->error());
        quick_host.reset();
    }
    if (player_screens_) player_screens_->invalidate_duel_panel();
}

void Menus::start_quick_join(const std::string& invite)
{
    // A pasted invite can arrive before the first capability refresh completes.
    const bool caps_known = quick_caps_.contains("available");
    if (caps_known && !quick_host_enabled()) {
        error("PC-hosted invites are unavailable. Try again.");
        return;
    }
    const bool guest_available = !caps_known || quick_host_guest_ok();
    if (!account_signed_in() && !guest_available) {
        error("Sign in to join a private match");
        return;
    }
    if (connecting || party_busy || !party_command.is_null() || quick_host_active()) return;
    error({});
    quick_host = std::make_unique<QuickHostSession>();
    quick_host->start_join(av::executable_folder(), invite, duel_identity_name(), settings_.duel_color,
                           duel_lobby_override, duel_quick_relay_only_, !account_signed_in(), guest_available);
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
        copy_chat(quick_host->invite_link());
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
    const auto startup = startup_import();
    const bool standalone = startup == StartupImport::off || startup == StartupImport::capture ||
        startup == StartupImport::capture_preview;
    return standalone && screen_ == Screen::drills && !account_profile_.first_launch_seen &&
        !account_profile_.signed_in && !account_.signing_in() && account_status_.empty();
}

std::string Menus::duel_identity_name() const
{
    return account_profile_.signed_in ? account_profile_.effective_name() : duel_name;
}

std::string Menus::official_account_token()
{
    const auto official = lobby_url({}, nullptr);
    if (lobby_url(duel_lobby_override, _wgetenv(L"AIMVAL_LOBBY_URL")) != official) return {};
    return lobby_identity.get(official);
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

std::future<std::vector<Menus::HomeStanding>> Menus::fetch_home_standings() const
{
    return std::async(std::launch::async, [root = av::executable_folder(),
            endpoint = lobby_url(duel_lobby_override, _wgetenv(L"AIMVAL_LOBBY_URL"))] {
        const auto result = Lobby(root, endpoint).account(endpoint, {{"op", "standings"}}, {});
        const auto& source = result.at("rows");
        if (!source.is_array()) throw std::runtime_error("Invalid standings");
        std::vector<HomeStanding> rows;
        for (const auto& row : source) {
            auto wide = menu_wide(row.at("name").get<std::string>());
            // The menu fonts have no supplementary glyph coverage. Keep the readable part or use the Discord handle.
            std::erase_if(wide, [](wchar_t c) { return c == L'\ufffd' || (c >= 0xd800 && c <= 0xdfff); });
            std::vector<WORD> types(wide.size());
            const bool has_word = !wide.empty() &&
                GetStringTypeW(CT_CTYPE1, wide.data(), static_cast<int>(wide.size()), types.data()) &&
                std::ranges::any_of(types, [](WORD type) { return (type & (C1_ALPHA | C1_DIGIT)) != 0; });
            auto name = account_trim(menu_utf8(wide));
            if (!has_word) name = row.value("username", name);
            rows.push_back({std::move(name), discord_avatar_key(row), {},
                            row.at("wins").get<std::uint64_t>()});
        }
        return rows;
    });
}

std::string Menus::standing_avatar_key(const nlohmann::json& row)
{
    return discord_avatar_key(row);
}

std::vector<Menus::HomeStanding> Menus::cache_home_avatars(std::vector<HomeStanding> rows)
{
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto& row = rows[i];
        // Keep the existing download budget while showing cached avatars throughout the list.
        if (row.avatar.empty()) row.avatar = discord_avatar_image(row.avatar_key, i < 3);
    }
    return rows;
}

std::string Menus::cached_account_discord_avatar() const
{
    return discord_avatar_image(discord_avatar_key(account_profile_.discord_id, account_profile_.discord_avatar), false);
}

void Menus::account_request(nlohmann::json body, std::string revoke)
{
    auto& a = account_;
    if (a.request.valid()) return;
    if (a.endpoint.empty()) a.endpoint = lobby_url(duel_lobby_override, _wgetenv(L"AIMVAL_LOBBY_URL"));
    a.operation = body.at("op").get<std::string>();
    if (a.operation == "standings") body["nameStyles"] = true;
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
            owner_request = a.operation == "me" || a.operation == "update" || a.operation == "poll",
            payload = std::move(body),
            token = std::move(revoke)] {
        auto result = Lobby(root, endpoint).account(endpoint, payload, token);
        if (owner_request && result.contains("profile"))
            (void)discord_avatar_image(discord_avatar_key(result["profile"]), true);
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
    if (quick_host_active()) {
        cancel_quick_host();
        return;
    }
    error({});
    using Page = DuelAccount::Page;
    auto& a = account_;
    if (a.page == Page::servers || (a.page == Page::standings && standings_from_home_)) {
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
    if (account_capture_view_.empty() && account_signed_in() && !a.request.valid() &&
        lobby_identity.get(a.endpoint).empty()) {
        a.owner = a.options = a.draft = a.board = a.player = nullptr;
        a.page = Page::servers;
        TokenStore::remove(account_token_path(account_directory()));
        account_profile_.sign_out();
        account_panel_open_ = false;
        persist_account_profile();
        a.message = "Session expired. Sign in again.";
        refresh_party();
    }
    if (a.signing_in() && !a.canceled && now >= a.expires) {
        cancel_login();
        a.message = "Sign-in expired. Try again.";
    }
    if (!a.request.valid()) {
        if (open_standings_pending_) {
            open_standings_pending_ = false;
            a.page = Page::standings;
            account_request({{"op", "standings"}});
        } else if (!a.key.empty() && now >= a.next_poll) {
            account_request({{"op", "poll"}, {"key", a.key}});
        }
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
            if (a.period.empty()) a.current_period = period;
            a.previous = previous_season(a.current_period, result["previous"]);
            a.period = period;
            standings_styles_ = read_name_gradients(result, "standingsNameStyles", "standingsNameMotion");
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
    if (lobby_capture_view_mode == "standings")
        return a.board.is_array() && (!player_screens_ || !player_screens_->standings_avatars_pending());
    if (a.page == DuelAccount::Page::player) return a.player.is_object();
    if (a.board.empty()) throw std::runtime_error("Profile capture requires a public standings row");
    a.player_id = a.board.at(0).at("id").get<std::string>();
    if (!account_hex(a.player_id, 24)) throw std::runtime_error("Invalid profile id");
    a.page = DuelAccount::Page::player;
    account_request({{"op", "profile"}, {"id", a.player_id}});
    return false;
}

bool Menus::send_home_chat(MatchChatMessage message, bool request_people)
{
    if (home_chat_queued_ || home_chat_sending_) return false;
    home_chat_error_.clear();
    if (message.operation.empty()) {
        using Kind = ChatCommandKind;
        const auto parsed = parse_chat_command(message.text);
        const bool whisper = request_people && parsed.kind == Kind::whisper && chat_features.private_chat;
        if (whisper) {
            home_whisper_waiting_ = true;
            home_chat_due_ = {};
        } else if (message.scope == MatchChatScope::private_chat ||
                   parsed.kind == Kind::whisper || parsed.kind == Kind::reply) {
            home_chat_error_ = resolve_private_chat(message, parsed, chat_features.private_chat,
                                                   chat_people, message.target, chat_last_sender);
        }
        if (!home_chat_error_.empty()) return false;
        if (!whisper && !chat_channel_visible(settings_.chat, message.scope, false)) {
            home_chat_error_ = "Chat is hidden";
            return false;
        }
        if (!whisper) {
            const auto& chat = message.scope == MatchChatScope::private_chat ? private_chat : home_global_feed_.chat();
            message.text = home_social::prepare_message(message.text, chat.max_length());
            if (message.text.empty()) {
                if (!parsed.text.empty()) home_chat_error_ = "Message unavailable or too long";
                return false;
            }
        }
    }
    home_chat_queued_ = std::move(message);
    return true;
}

void Menus::poll_home_social(bool chat_open, MatchChatScope active_scope, bool people)
{
    using namespace std::chrono;
    const auto endpoint = lobby_url(duel_lobby_override, _wgetenv(L"AIMVAL_LOBBY_URL"));
    // UI captures don't join or poll production chat. A loopback lobby is allowed for integration tests.
    if (!lobby_capture_view().empty() && !endpoint.starts_with(L"http://127.0.0.1:")) return;
    const auto window = static_cast<HWND>(window_);
    if (connecting || IsIconic(window) || GetForegroundWindow() != window) return;
    const auto now = steady_clock::now();
    home_count_live_ = endpoint == lobby_url({}, nullptr) || endpoint == lobby_url({}, nullptr) + L"/";
    home_global_feed_.set_open(!settings_.chat.show_global || (chat_open && active_scope == MatchChatScope::global));
    const bool private_active = chat_open && active_scope == MatchChatScope::private_chat;
    if (private_active || !settings_.chat.show_private) home_private_unread_ = 0;
    if (home_count_request_.valid() && home_count_request_.wait_for(seconds(0)) == std::future_status::ready) {
        home_count_checked_ = true;
        try { home_player_count_ = home_social::players_online(home_count_request_.get()); }
        catch (const std::exception&) { home_player_count_.reset(); }
    }
    if (!home_count_request_.valid() && now >= home_count_due_) {
        if (now > home_count_due_ + seconds(30)) home_player_count_.reset();
        home_count_due_ = now + seconds(15);
        home_count_request_ = std::async(std::launch::async, [root = av::executable_folder(), endpoint] {
            return Lobby(root, endpoint).online_count();
        });
    }
    if (home_chat_request_.valid() && home_chat_request_.wait_for(seconds(0)) == std::future_status::ready) {
        home_chat_checked_ = true;
        try {
            auto result = home_chat_request_.get();
            if (home_chat_sending_ && home_chat_sending_->operation == "reportChat") {
                if (!result.value("reported", false)) throw std::runtime_error("Report failed");
                finish_chat_report(*home_chat_sending_);
                home_chat_error_ = "Report sent";
            } else {
                absorb_chat_servers(result);
                const auto private_added = absorb_chat_presence(result);
                home_social::update_unread(home_private_unread_, private_chat, private_added, settings_.chat,
                                           MatchChatScope::private_chat, private_active);
                const auto& chat = home_global_feed_.chat();
                const bool continuous = home_global_feed_.available && result.is_object() &&
                    result.contains("code") && result["code"].is_string() &&
                    result["code"].get_ref<const std::string&>() == chat.code();
                const auto cursor = chat.cursor();
                home_global_feed_.absorb(result, settings_.chat);
                const auto name = chat_player_name();
                const auto notify = [&](MatchChatScope scope, const LobbyChatLine& line) {
                    return chat_notify(settings_.chat, scope, line, name, false, false, chat_quiet(line.sender));
                };
                if (continuous && std::ranges::any_of(chat.lines(), [&](const auto& line) {
                    return line.id > cursor && notify(MatchChatScope::global, line);
                })) home_chat_sound_ = true;
                if (!private_added.history && private_added.others) {
                    const auto& lines = private_chat.lines();
                    const auto first = lines.end() - static_cast<std::ptrdiff_t>(std::min(lines.size(), private_added.lines));
                    if (std::any_of(first, lines.end(), [&](const auto& line) {
                        return notify(MatchChatScope::private_chat, line);
                    })) home_chat_sound_ = true;
                }
                if (home_chat_sending_) {
                    const bool confirmed = home_chat_sending_->scope == MatchChatScope::private_chat
                        ? result.contains("private") : home_global_feed_.available;
                    if (!confirmed) throw std::runtime_error("Could not confirm your message was sent.");
                    using Kind = ChatCommandKind;
                    const auto kind = parse_chat_command(home_chat_sending_->draft).kind;
                    if (kind == Kind::whisper || kind == Kind::reply) {
                        chat_reply_target = home_chat_sending_->target;
                        const auto person = std::ranges::find(chat_people, chat_reply_target, &ChatPerson::id);
                        if (person != chat_people.end()) {
                            chat_reply_name = person->name;
                        } else {
                            const auto& lines = private_chat.lines();
                            auto sent = std::find_if(lines.rbegin(), lines.rend(), [&](const auto& line) {
                                return line.you && line.to_id == chat_reply_target;
                            });
                            chat_reply_name = sent == lines.rend() ? std::string{} : sent->to;
                        }
                    }
                }
            }
            if (home_whisper_waiting_ && (result.contains("people") || !chat_features.private_chat)) {
                auto message = std::exchange(home_chat_queued_, {});
                home_whisper_waiting_ = false;
                if (!send_home_chat(*message, false)) home_chat_restore_ = std::move(message);
            }
        } catch (const std::exception& failure) {
            if (home_chat_sending_) {
                if (home_chat_sending_->operation.empty()) home_chat_restore_ = std::move(home_chat_sending_);
                home_chat_error_ = failure.what();
            } else {
                home_global_feed_.available = false;
                private_chat.disconnected();
                if (home_whisper_waiting_) {
                    home_whisper_waiting_ = false;
                    home_chat_restore_ = std::exchange(home_chat_queued_, {});
                    home_chat_error_ = failure.what();
                }
            }
            home_chat_due_ = now + seconds(5);
        }
        home_chat_sending_.reset();
    }
    if (home_chat_request_.valid() ||
        ((!home_chat_queued_ || home_whisper_waiting_) && now < home_chat_due_)) return;
    if (!home_whisper_waiting_) home_chat_sending_ = std::exchange(home_chat_queued_, {});
    const auto& chat = home_global_feed_.chat();
    nlohmann::json command{{"op", "globalPoll"}, {"chatSince", chat.cursor()}, {"code", chat.code()}};
    if (home_chat_sending_) {
        const auto& message = *home_chat_sending_;
        const bool direct = message.scope == MatchChatScope::private_chat;
        if (message.operation == "reportChat") {
            command["op"] = "reportChat";
            command["channel"] = direct ? "private" : "global";
            command["id"] = message.reply_to;
            command["sender"] = message.target;
        } else {
            command["op"] = direct ? "privateChat" : "globalChat";
            command["text"] = message.text;
            if (direct) command["to"] = message.target;
            if (message.reply_to) command["replyTo"] = message.reply_to;
        }
    }
    add_chat_presence(command);
    if (people || home_whisper_waiting_) command["people"] = true;
    request_chat_servers(command, chat);
    home_chat_request_ = std::async(std::launch::async, duel_lobby_request,
                                    av::executable_folder(), std::move(command), endpoint);
    // Keep unread counts current while collapsed without the in-game poll cadence.
    home_chat_due_ = now + seconds(chat_open ? 2 : 5);
}

void Menus::poll_duel_panel()
{
    using namespace std::chrono;
    poll_account();
    const auto window = static_cast<HWND>(window_);
    const bool probe_visible = !connecting && !IsIconic(window) &&
        (capture_duel_panel || GetForegroundWindow() == window) &&
        (player_screens_ ? player_screens_->directory_visible() : screen_ == Screen::servers);
    if (!probe_visible) duel_probe_stop_.request_stop();
    if (duel_probe_request_.valid() &&
        duel_probe_request_.wait_for(seconds(0)) == std::future_status::ready) {
        auto measured = duel_probe_request_.get();
        if (!duel_probe_stop_.stop_requested() && servers.is_array()) {
            probes_ = std::move(measured);
            probes_.apply(servers);
            if (player_screens_) player_screens_->invalidate_duel_panel();
        }
    }
    if (duel_list_request_.valid() &&
        duel_list_request_.wait_for(seconds(0)) == std::future_status::ready) {
        auto result = duel_list_request_.get();
        if (duel_refresh_pending_) return;
        quick_caps_ = std::move(result.quick_caps);
        duel_list_failed_ = result.list.is_null();
        duel_list_ = std::move(result.list);
        servers = duel_list_failed_ ? nlohmann::json(nullptr) : duel_list_.at("rooms");
        if (servers.is_array()) {
            probes_.apply(servers);
            if (probe_visible && !duel_probe_request_.valid()) {
                duel_probe_stop_ = std::stop_source{};
                duel_probe_request_ = std::async(std::launch::async,
                    [rooms = servers, probes = probes_, stop = duel_probe_stop_.get_token()]() mutable {
                        try { probes.measure(rooms, stop, resolve_directory_endpoint); }
                        catch (const std::exception&) { /* Keep the directory usable without a socket. */ }
                        return probes;
                    });
            }
        }
        if (screen_ == Screen::servers && account_.page == DuelAccount::Page::servers) refresh_party();
        if (result.stats) duel_stats_ = *result.stats;
        duel_history_ = std::move(result.history);
        if (player_screens_) player_screens_->invalidate_duel_panel();
    }
    const auto now = steady_clock::now();
    if ((screen_ != Screen::drills && screen_ != Screen::servers && screen_ != Screen::online) ||
        connecting || IsIconic(window) ||
        (!capture_duel_panel && GetForegroundWindow() != window) ||
        duel_list_request_.valid() || (!duel_refresh_pending_ && now < duel_list_at_)) return;
    duel_refresh_pending_ = false;
    duel_list_at_ = now + seconds(5);
    duel_list_request_ = std::async(std::launch::async, [root = av::executable_folder(),
        endpoint = duel_lobby_override, profile = path_.parent_path()] {
        DuelPanelUpdate update;
        update.quick_caps = quick_host_capabilities(root, endpoint);
        try {
            auto response = duel_lobby_request(root, {{"op", "list"}, {"quickHost", true},
                                                       {"deathmatch", true}, {"duelpool", true},
                                                       {"practice", true}}, endpoint);
            if (response.at("rooms").is_array()) {
                response["rooms"] = directory::rooms(response.at("rooms"));
                update.list = std::move(response);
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
            if (lobby_capture_view() == "watch") throw;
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
        : screen_ == Screen::agent_picker || screen_ == Screen::server_agent_picker ? "Pick your agent"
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
        if (button("Host Duels")) {
            room_request = {{}, selected_map, "duelpool", {}};
            resolve_room_loadout(room_request);
            action = MenuAction::connect;
        }
        ImGui::SameLine();
        if (button("Host Deathmatch")) {
            room_request = {{}, selected_map, "deathmatch", {}};
            resolve_room_loadout(room_request);
            action = MenuAction::connect;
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
                duel_lobby_action("play", room_code_.data());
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
            if (button("Join")) duel_lobby_action("play", code);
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
        ImGui::SameLine();
        if (button("Discord")) open_discord();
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
    case Screen::server_agent_picker:
        for (const auto agent : server_agent_options_) {
            if (button(std::string(duel_agent_display_name(agent)).c_str(), 140, agent == server_agent_choice_))
                server_agent_choice_ = agent;
        }
        if (button("Back") || esc) cancel_server_agent_picker();
        else if (button(match_agent_picker_open() ? "Select agent" : "Join server")) action = confirm_server_agent();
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
    if (!player_menu.name.empty() && !player_screens_)
        player_screens_ = std::make_unique<PlayerScreens>(*this, renderer);
    if (using_rml() || !player_menu.name.empty()) {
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

void Menus::draw_loading(av::D3D11Renderer& renderer, bool vsync)
{
    draw_load_screen(renderer, Screen::loading, vsync);
}

void Menus::draw_connecting(av::D3D11Renderer& renderer, bool vsync)
{
    draw_load_screen(renderer, Screen::connecting, vsync);
}

void Menus::draw_load_screen(av::D3D11Renderer& renderer, Screen screen, bool vsync)
{
    std::scoped_lock lock(av::upload_context_mutex); // A preload may still be uploading.
    if (use_rml_) {
        try {
            if (!player_screens_) {
                player_screens_ = std::make_unique<PlayerScreens>(*this, renderer);
            }
            // UV zoom and pulse are per-frame; only content inputs rebuild the stage labels.
            const auto selection = screen == Screen::loading && connecting_map.empty()
                ? (loading_drill ? loading_drill->drill.id : selected().id) : std::string{};
            auto key = std::format("{}|{}|{}|{}|{}|{}", static_cast<int>(screen), connecting_map,
                                   selection, loading_drill_serial, loading_step, loading_fill >= 1.f);
            if (key != load_key_) {
                load_key_ = std::move(key);
                player_screens_->invalidate();
            }
            player_screens_->draw(renderer, screen, false, 103.0, false);
            (void)renderer.present(vsync);
            return;
        } catch (const std::exception& failure) {
            use_rml_ = false;
            player_screens_.reset();
            error_ = failure.what();
        }
    }
    draw_load_fallback(renderer);
    (void)renderer.present(vsync);
}

// Plain fallback keeps the destination and actual loading stage, without a fake percentage.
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
    const bool ready = loading_fill >= 1.f;
    ImGui::TextUnformatted(ready ? "Ready" : "Loading");
    if (!connecting_map.empty()) ImGui::TextUnformatted(map_name(connecting_map));
    else if (loading_drill) ImGui::TextUnformatted(loading_drill->drill.name.c_str());
    else if (!drills_.empty() || practice_selection_ || recording_selection_ || workshop_replay_)
        ImGui::TextUnformatted(selected().name.c_str());
    const bool motion = !ui_reduced_motion() && settings_.interface_mode != InterfaceMode::performance;
    const float seconds = static_cast<float>(ImGui::GetTime());
    const auto pulse = loading::status_pulse(seconds, motion);
    ImGui::TextColored(ImVec4(.99f, .28f, .35f, pulse), "*");
    ImGui::SameLine();
    ImGui::TextUnformatted(ready ? "Entering" : loading_step == 0 ? "Loading map" :
        loading_step == 1 ? "Preparing session" : "Entering");
    ImGui::End();
    ImGui::Render();
    auto* target = renderer.target();
    renderer.context()->OMSetRenderTargets(1, &target, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}
}
