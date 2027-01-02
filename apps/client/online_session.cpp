#include "online_session.hpp"
#include "observed_presentation.hpp"
#include "online_motion_ab.hpp"
#include "engine/render/agents/agent_data.hpp"
#include "hush_hud.hpp"
#include "observer_crosshair.hpp"
#include "lobby_http.hpp"
#include "combat_report.hpp"
#include "crouch_toggle.hpp"
#include "scroll_input.hpp"
#include "drill_session.hpp"
#include "map_session.hpp"
#include "duel_preview.hpp"

#include "av/core/json.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/log.hpp"
#include "av/core/melee_motion.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/lobby_protocol.hpp"
#include "av/net/shot_diagnostics.hpp"
#include "av/sim/drill_round.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <limits>
#include <ranges>
#include <numbers>

namespace aimval {

namespace {
av::net::DuelLook deathmatch_actor_look(std::string_view model)
{
    if (auto look = av::net::parse_duel_look(model); look && is_valid_duel_agent(look->agent)) {
        if (look->agent != "vulcan") look->color = -1;
        return *look;
    }
    return {"vulcan", -1};
}

constexpr auto radians = std::numbers::pi / 180;
constexpr auto angle_units = 65536.0 / 360;
constexpr std::string_view code_chars =
    "23456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghjklmnpqrstuvwxyz";

std::string_view flag_name(av::net::DuelFlagReason reason)
{
    using enum av::net::DuelFlagReason;
    switch (reason) {
    case stuckSpawn: return "Stuck spawn";
    case seenAtSpawn: return "Seen at spawn";
    case unfairAngle: return "Unfair angle";
    case other: return "Other";
    }
    return "Other";
}

av::net::DuelControl flag_control(av::net::DuelFlagReason reason)
{
    using enum av::net::DuelFlagReason;
    switch (reason) {
    case stuckSpawn: return av::net::DuelControl::flagStuck;
    case seenAtSpawn: return av::net::DuelControl::flagSeen;
    case unfairAngle: return av::net::DuelControl::flagAngle;
    case other: return av::net::DuelControl::flagOther;
    }
    return av::net::DuelControl::flagOther;
}

av::net::RoomToken parse_token(std::string_view hex)
{
    std::array<char, 56> bytes;
    if (hex.size() != bytes.size() * 2) throw std::runtime_error("Invalid room token size");
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        unsigned byte{};
        const auto* start = hex.data() + i * 2;
        const auto parsed = std::from_chars(start, start + 2, byte, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != start + 2) {
            throw std::runtime_error("Invalid room token encoding");
        }
        bytes[i] = static_cast<char>(byte);
    }
    av::net::Reader reader({bytes.data(), bytes.size()});
    const auto token = av::net::read_token(reader);
    if (!token) throw std::runtime_error("Invalid room token");
    return *token;
}

}

std::shared_ptr<av::net::MovementMap> load_online_terrain(const std::filesystem::path& root,
                                                        std::string_view map)
{
    const auto path = map_collision_path(root, map);
    auto worlds = av::sim::load_client_map_worlds(path, av::map_rope_sidecar(root, path));
    return std::make_shared<av::net::MovementMap>(av::net::MovementMap{
        std::move(worlds.collision), {}, std::move(worlds.projectiles),
        av::sim::MapDoors::load(root / "data/map-doors.json", map, path)});
}

nlohmann::json duel_lobby_request(const std::filesystem::path& root, const nlohmann::json& command,
                                 std::wstring_view lobby_override)
{
    Lobby lobby(root, lobby_override);
    const auto& operation = command.at("op");
    if (operation == "host" || operation == "join") lobby.check_protocols();
    if ((operation == "matchChat" || operation == "matchPoll") && command.contains("invite"))
        return lobby.post(L"/quick", command);
    return lobby.post(L"/party", command);
}

bool valid_room_loadout(std::string_view weapon)
{
    return weapon == "random-early" || weapon == "random-mid" || weapon == "random-end" ||
        (!weapon.empty() && weapon.size() <= 24 &&
         weapon.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") == weapon.npos);
}

RoomConnection connect_room(const std::filesystem::path& root, RoomRequest request,
                            std::wstring_view lobby_override)
{
    if (request.local || !request.preview.is_null())
        throw std::runtime_error("Duels on this PC need the AimVal download. Pick an official server.");
    const auto connect_started = std::chrono::steady_clock::now();
    const auto elapsed_ms = [](auto since) {
        return std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - since).count();
    };
    Lobby lobby(root, lobby_override);
    lobby.check_protocols();
    const auto lobby_ready = std::chrono::steady_clock::now();
    av::log(av::LogLevel::info, std::format("Connect: lobby health {:.0f} ms",
                                             elapsed_ms(connect_started)));
    if (request.code.empty()) {
        if (!av::net::map_assets(request.map)) throw std::runtime_error("Unsupported room map");
        nlohmann::json payload{{"map", request.map}, {"mode", request.mode}};
        if (!request.bot.empty()) payload["bot"] = request.bot;
        if (request.mode == "practice") payload["private"] = request.private_room;
        if (!request.weapon.empty() && request.mode != "deathmatch" && request.mode != "duelpool")
            payload["weapon"] = request.weapon;
        request.code = lobby.post(L"/rooms", payload).at("code").get<std::string>();
        av::log(av::LogLevel::info, std::format("Connect: room create request {:.0f} ms",
                                                 elapsed_ms(lobby_ready)));
    }
    if (request.code.size() != 6 || request.code.find_first_not_of(code_chars) != request.code.npos) {
        throw std::runtime_error("Invalid room code");
    }
    const auto join = lobby.post(L"/join",
                                 {{"code", request.code}, {"describe", true}, {"ticket", request.ticket}});
    av::log(av::LogLevel::info, std::format("Connect: join request {:.0f} ms (total {:.0f} ms)",
                                             elapsed_ms(lobby_ready), elapsed_ms(connect_started)));
    const auto map = join.value("map", request.map);
    const auto mode = join.value("mode", request.mode);
    const auto weapon = join.value("weapon", std::string("vandal"));
    if (!av::net::map_assets(map) || mode.empty()) {
        throw std::runtime_error("Lobby did not provide a supported map and mode");
    }
    if (!valid_room_loadout(weapon)) {
        throw std::runtime_error("Invalid room loadout");
    }
    if (mode != "deathmatch" && mode != "duelpool" && mode != "practice" &&
        request.server_agent.empty() && !request.map.empty() && map != request.map) {
        throw std::runtime_error("Room map changed while loading");
    }
    // Terrain and the visual map load in parallel once the map is known.
    RoomConnection result{std::move(request.code), map, mode, weapon, {}, {}, {},
                          std::move(request.ticket),
                          join.contains("bot") || !request.bot.empty()};
    if (const auto it = join.find("bot"); it != join.end() && it->is_string())
        result.bot_rank = it->get<std::string>();
    else
        result.bot_rank = std::move(request.bot);
    result.lobby = std::wstring(lobby_override);
    result.server_agent = std::move(request.server_agent);
    return result;
}

namespace {

RoomConnection exchanged_room_token(const std::filesystem::path& root, RoomConnection connection,
                                    std::wstring_view lobby_override)
{
    const auto exchange_started = std::chrono::steady_clock::now();
    Lobby lobby(root, lobby_override);
    lobby.check_protocols();
    const auto join = lobby.post(L"/join", {{"code", connection.code}, {"ticket", connection.ticket}});
    const auto exchange_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - exchange_started).count();
    av::log(av::LogLevel::info, std::format("Connect: token exchange {:.0f} ms", exchange_ms));
    if (join.value("mode", connection.mode) != connection.mode ||
        join.value("weapon", connection.weapon) != connection.weapon ||
        join.value("map", connection.map) != connection.map) {
        throw std::runtime_error("Room changed while loading");
    }
    const auto address = join.at("address").get<std::string>();
    const auto port = join.at("port").get<int>();
    if (address.empty() || address.size() > 253 || address.find('\0') != address.npos ||
        port < 1 || port > 65535) {
        throw std::runtime_error("Invalid lobby game endpoint");
    }
    connection.token = parse_token(join.at("token").get<std::string>());
    const auto resolve_started = std::chrono::steady_clock::now();
    connection.server = av::net::UdpSocket::resolve(address.c_str(), static_cast<std::uint16_t>(port));
    av::log(av::LogLevel::info, std::format("Connect: endpoint resolve {:.0f} ms ({})",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - resolve_started).count(),
        address));
    connection.lobby = std::wstring(lobby_override);
    return connection;
}

} // namespace

RoomConnection renew_room_token(const std::filesystem::path& root, RoomConnection connection,
                                std::wstring_view lobby_override)
{
    return exchanged_room_token(root, std::move(connection), lobby_override);
}

OnlineSession::OnlineSession(RoomConnection connection, const std::filesystem::path& root)
    : connection_(std::move(connection)), root_(root),
      rules_(av::net::network_movement_rules()),
      neon_prediction_rules_(av::sim::AbilityRules::load(av::read_json(root / "data/rulesets/upstream.json"))),
      weapons_(av::sim::WeaponRules::load(root / "data/rulesets/upstream-weapons.json",
                                          root / "data/rulesets/upstream.json")),
      loadout_rules_(DrillLoadoutRules::load(root / "data/rulesets/player-loadout.json")),
      smoke_table_(av::net::SmokeTable::load(root / "data/rulesets/smokes.json")),
      minimap_smokes_(smoke_table_),
      loadout_(weapons_, loadout_rules_),
      client_(connection_.token, [this](auto state, const auto& input) {
          return predict(state, input);
      })
{
    client_.request_static_door_breakage();
    if (connection_.mode == "deathmatch") client_.request_deathmatch_boundary();
    reset_map_doors();
    if (const auto packs = av::agents::find_packs(root); !packs.empty()) {
        client_.set_body_rig(av::agents::Rig::pose_key(packs / "rig.pack"));
    }
    loadout_.reset(connection_.weapon == "any" || connection_.weapon.starts_with("random-")
                       ? "vandal" : connection_.weapon);
    remote_primary_weapon_ = std::string(loadout_.start_weapon());
    for (const unsigned char byte : connection_.token.room) session_ += std::format("{:02x}", byte);
    gun_ = previous_gun_ = loadout_.gun();
    client_.set_weapon_reconcile([this](const auto& snapshot, const auto& player) {
        reconcile_weapon(snapshot, player);
    });
    // Preserve existing Duel correction/smoothing defaults. A local developer
    // process can independently compare the existing alternatives, without
    // changing networking settings on the server or persisted player config.
    static const auto motion_ab = [] {
        const char* env = std::getenv("AIMVAL_NET_AB");
        return online_motion_ab::parse(env ? std::string_view(env) : std::string_view{});
    }();
    client_.set_correction_mode(motion_ab.blend_local_corrections
        ? av::net::CorrectionMode::blend : av::net::CorrectionMode::snap);
    client_.set_remote_smoothing(motion_ab.remote_smoothing);
    client_.set_adaptive_remote_buffer(motion_ab.adaptive_remote_buffer);
    client_.set_experimental_jitter_buffer(motion_ab.experimental_jitter_buffer);
    client_.set_experimental_move_lead_recovery(motion_ab.experimental_move_lead_recovery);
    av::log(av::LogLevel::info, std::format(
        "Online motion A/B: local_correction={} remote_smoothing={} adaptive_remote_buffer={} experimental_jitter_buffer={} experimental_move_lead_recovery={}",
        client_.correction_mode() == av::net::CorrectionMode::blend ? "blend" : "snap",
        client_.remote_smoothing() ? "on" : "off",
        client_.adaptive_remote_buffer() ? "on" : "off",
        client_.adaptive_remote_buffer() && client_.experimental_jitter_buffer() ? "on" : "off",
        client_.experimental_move_lead_recovery() ? "on" : "off"));
    av::log(av::LogLevel::info, std::format("Predicted world spark: {} (Duel visual only)",
        predicted_world_spark_enabled() ? "on" : "off"));
    shot_effects_.load_tracers_from_root(root);
    if (const auto file = root / "data/render/hit-fx.json"; std::filesystem::is_regular_file(file)) {
        shot_effects_.configure(av::read_json(file).at("headshot"));
    }
    if (const auto file = root / "data/rulesets/duels.json"; std::filesystem::is_regular_file(file)) {
        const auto doc = av::read_json(file);
        if (const auto it = doc.find("loadouts"); it != doc.end() && it->is_array()) {
            for (const auto& entry : *it) {
                const double armor = entry.value("armor", 0.0);
                if (const auto wit = entry.find("weapons"); wit != entry.end() && wit->is_array()) {
                    for (const auto& w : *wit) {
                        if (w.is_string()) loadout_armor_[w.get<std::string>()] = armor;
                    }
                }
            }
        }
    }
    socket_.emplace().bind(0);
}

void OnlineSession::set_replicated_ability(std::size_t seat, ReplicatedAbilityState ability)
{
    if (seat < replicated_abilities_.size()) {
        replicated_abilities_[seat] = std::move(ability);
        replicated_kits_revision_.reset();
    }
}

void OnlineSession::finish_match(bool leave_party)
{
    if (duel_sync_ != DuelSync::playing && duel_sync_ != DuelSync::admitting &&
        duel_sync_ != DuelSync::reconnecting) return;
    if (!handles_disconnect()) {
        end_session();
        return;
    }
    requested_leave_ = true;
    finish_for_leave_ = leave_party;
    duel_sync_ = DuelSync::finishing;
    reconnect_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    next_duel_request_ = {};
}

void OnlineSession::record_result(const av::net::DuelResult& result, std::size_t seat)
{
    using namespace av::net;
    if (!result.round || seat >= roomCapacity || result.winner > roomCapacity ||
        result.reason > DuelEnd::abandoned || scene_results_.contains(result.round)) return;
    av::sim::DuelSceneRecord row;
    row.session = session_;
    row.mapGeneration = result.mapGeneration;
    row.scene = result.round;
    row.sceneId = result.scene;
    row.map = result.map.empty() ? connection_.map : result.map;
    const auto label = opponent_label();
    row.opponent = label.empty() ? "Opponent" : label;
    row.bot = connection_.bot;
    row.won = result.winner == seat + 1;
    row.skipped = result.reason == DuelEnd::skipped;
    using av::sim::DuelOutcome;
    switch (result.reason) {
    case DuelEnd::timeout: row.outcome = DuelOutcome::timeout; break;
    case DuelEnd::elimination:
        row.outcome = result.winner ? DuelOutcome::elimination : DuelOutcome::trade;
        break;
    case DuelEnd::skipped: row.outcome = DuelOutcome::skipped; break;
    case DuelEnd::abandoned: row.outcome = DuelOutcome::abandoned; break;
    }
    constexpr double tick_ms = av::sim::tick_seconds * 1000;
    if (result.reaction[seat] != missingReaction) row.reactionMs = result.reaction[seat] * tick_ms;
    if (result.reaction[1 - seat] != missingReaction)
        row.opponentReactionMs = result.reaction[1 - seat] * tick_ms;
    if (row.won && result.reason == DuelEnd::elimination)
        row.timeToKillMs = result.duration * tick_ms;
    row.damageDealt = result.damage[seat];
    row.damageTaken = result.damage[1 - seat];
    const auto& shots = result.shots[seat];
    std::ranges::copy(shots.zoneHits, row.hits.begin());
    if (shots.fired) {
        row.firstShotHit = shots.hit;
        row.counterStrafe = shots.counterStrafe;
    }
    scoreboard_results_.emplace(result.round, result);
    scene_results_.emplace(result.round, std::move(row));
    pending_history_.insert(result.round);
    while (scene_results_.contains(result_cursor_ + 1)) ++result_cursor_;
}

void OnlineSession::poll_history(const std::filesystem::path& profile)
{
    using namespace std::chrono_literals;
    const auto now = std::chrono::steady_clock::now();
    if (history_write_.valid() && history_write_.wait_for(0s) == std::future_status::ready) {
        try {
            for (const auto round : history_write_.get()) pending_history_.erase(round);
        } catch (const std::exception& error) {
            next_history_write_ = now + 2s;
            av::log(av::LogLevel::warning, std::string("Could not record Duel scene: ") + error.what());
        }
    }
    if (profile.empty() || preview() || history_write_.valid() || pending_history_.empty() ||
        now < next_history_write_) return;
    std::vector<av::sim::DuelSceneInput> rows;
    for (const auto round : pending_history_) {
        rows.push_back(scene_results_.at(round));
        if (rows.size() == 32) break;
    }
    history_write_ = std::async(std::launch::async, [profile, rows = std::move(rows)] {
        av::sim::DrillHistory db(profile);
        db.append_duels(rows);
        std::vector<std::uint32_t> written;
        for (const auto& row : rows) written.push_back(row.scene);
        return written;
    });
}

void OnlineSession::sync_duel(const std::optional<av::net::DuelState>& duel)
{
    using namespace av::net;
    using namespace std::chrono_literals;
    const auto now = std::chrono::steady_clock::now();
    const auto status = client_.status();
    if (client_.latest().arenaWaiting) return;
    if (duel && duel->result.round && !preview()) {
        if (client_.in_arena()) {
            auto result = duel->result;
            result.round = client_.latest().generation;
            record_result(result, duel->slot);
        } else record_result(duel->result, duel->slot);
    }

    if (duel && duel->phase == DuelPhase::complete) {
        if (!handles_disconnect()) duel_sync_ = DuelSync::completed;
        else if (duel_sync_ == DuelSync::playing || duel_sync_ == DuelSync::admitting) {
            duel_sync_ = DuelSync::finishing;
            reconnect_deadline_ = now + 60s;
        }
    }
    if (duel_sync_ == DuelSync::admitting && status == Client::Status::connected) {
        duel_sync_ = DuelSync::playing;
        reconnect_deadline_ = {};
        duel_retries_ = 0;
    }
    if (handles_disconnect() && status == Client::Status::timedOut &&
        (duel_sync_ == DuelSync::playing || duel_sync_ == DuelSync::admitting)) {
        duel_sync_ = DuelSync::reconnecting;
        if (reconnect_deadline_ == std::chrono::steady_clock::time_point{})
            reconnect_deadline_ = now + 60s;
    }

    if (duel_request_.valid() && duel_request_.wait_for(0s) == std::future_status::ready) {
        try {
            const auto response = duel_request_.get();
            if (response.at("state") == "expired") {
                duel_sync_ = DuelSync::expired;
            } else if (response.contains("token") && duel_sync_ == DuelSync::reconnecting) {
                const auto token = parse_token(response.at("token").get<std::string>());
                if (token.room != connection_.token.room)
                    throw std::runtime_error("Lobby returned another Duel session");
                if (response.at("reservationTicks").is_number_unsigned()) {
                    const auto ticks = response.at("reservationTicks").get<Tick>();
                    const auto remaining = std::chrono::milliseconds(ticks * 1000 / tickRate);
                    reconnect_deadline_ = std::min(reconnect_deadline_, now + remaining + 1s);
                }
                if (now < reconnect_deadline_) {
                    socket_.emplace().bind(0);
                    connection_.token = token;
                    staged_map_.reset();
                    client_.reconnect(token);
                    kill_actors_.clear();
                    opponent_found_ = {};
                    duel_sync_ = DuelSync::admitting;
                }
            } else if (response.contains("rows")) {
                const auto seat = response.at("seat").get<std::size_t>();
                server_scene_count_ = response.at("count").get<std::uint32_t>();
                for (const auto& row : response.at("rows")) record_result(row.get<DuelResult>(), seat);
                if (response.at("state") == "completed") {
                    requested_leave_ = false;
                    if (result_cursor_ >= server_scene_count_) duel_sync_ = DuelSync::completed;
                    else if (duel_sync_ != DuelSync::finishing) {
                        duel_sync_ = DuelSync::finishing;
                        reconnect_deadline_ = now + 60s;
                    }
                }
            }
            duel_retries_ = 0;
            next_duel_request_ = now + 500ms;
        } catch (const std::exception& error) {
            const auto delay = 1u << std::min(duel_retries_++, 2u);
            next_duel_request_ = now + std::chrono::seconds(delay);
            av::log(av::LogLevel::warning, std::string("Duel lobby request failed: ") + error.what());
        }
    }
    if (duel_sync_ == DuelSync::reconnecting || duel_sync_ == DuelSync::admitting ||
        duel_sync_ == DuelSync::finishing) {
        if (now >= reconnect_deadline_) duel_sync_ = DuelSync::expired;
    }

    if (duel_sync_ == DuelSync::completed || duel_sync_ == DuelSync::expired) {
        if (!summary_attempted_ && !preview()) {
            summary_attempted_ = true;
            std::vector<av::sim::DuelSceneRecord> rows;
            for (const auto& [round, row] : scene_results_) rows.push_back(row);
            summary_ = av::sim::summarize_duel_session(session_, std::move(rows));
            if (summary_->map.empty()) summary_->map = connection_.map;
            if (summary_->opponent.empty()) summary_->opponent = opponent_name_;
        }
        return;
    }
    if (!handles_disconnect() || duel_request_.valid() || now < next_duel_request_) return;
    const bool gap = duel && duel->result.round > result_cursor_;
    const char* operation = nullptr;
    if (duel_sync_ == DuelSync::reconnecting) operation = "reconnect";
    if (duel_sync_ == DuelSync::finishing) operation = requested_leave_ ? "finish" : "results";
    if (duel_sync_ == DuelSync::playing && gap) operation = "results";
    if (operation) {
        nlohmann::json command{{"op", operation}, {"code", connection_.code},
            {"ticket", connection_.ticket}, {"session", session_}, {"from", result_cursor_}};
        if (finish_for_leave_) command["leave"] = true;
        duel_request_ = std::async(std::launch::async, duel_lobby_request, root_,
                                   std::move(command), connection_.lobby);
    }
}

av::net::DeathmatchPhaseState OnlineSession::deathmatch_phase_state() const
{
    using namespace av::net;
    const auto& snapshot = client_.latest();
    const auto& duel = snapshot.duel;
    if (!snapshot.deathmatchActive || !duel || !duel->anyLoadout) return {};
    if (duel->phase == DuelPhase::fight) return deathmatch_phase(snapshot.tick, duel->deadline);
    if (duel->phase == DuelPhase::death && deathmatch_rotation_.first == duel->mapGeneration)
        return deathmatch_phase(snapshot.tick, deathmatch_rotation_.second);
    return {};
}

bool OnlineSession::can_equip_slot(int slot) const
{
    return slot >= 0 && av::net::deathmatch_can_equip(deathmatch_phase_state().phase, slot_weapon(slot));
}

std::string_view OnlineSession::slot_weapon(int slot) const
{
    const auto* definition = loadout_.weapon(slot);
    return definition ? std::string_view(definition->id) : std::string_view{};
}

std::string_view OnlineSession::remote_slot_weapon(int slot, std::string_view sampled_loadout) const
{
    // The remote player's own loadout, never the local one: their sidearm and melee are not ours.
    const auto start = sampled_loadout.empty() ? remote_start_weapon() : sampled_loadout;
    const auto weapon = loadout_rules_.weapon_in_slot(start, slot);
    return weapon.empty() ? start : weapon;
}

double OnlineSession::weapon_reload_seconds(std::string_view id) const
{
    if (id.empty()) return 0;
    try {
        return weapons_.weapon(id).reloadSeconds;
    } catch (const std::exception&) {
        return 0;
    }
}

double OnlineSession::weapon_equip_seconds(int slot, std::string_view id) const
{
    if (id.empty()) return 0;
    try {
        const int index = std::clamp(slot - 1, 0, 2);
        return loadout_rules_.ready_seconds(index, weapons_.weapon(id));
    } catch (const std::exception&) {
        return 0;
    }
}

std::string OnlineSession::skin_key(int slot) const
{
    return slot == 2 ? loadout_rules_.meleeSkin : std::string(slot_weapon(slot));
}

std::string OnlineSession::viewmodel_weapon(int slot) const
{
    return slot == 2 ? loadout_rules_.meleeViewmodel : std::string(slot_weapon(slot));
}

void OnlineSession::reconcile_weapon(const av::net::Snapshot& snapshot,
                                      const av::net::PlayerState& state)
{
    // Rebase the ability and input-edge state at the exact movement snapshot tick.
    // The Client immediately replays its pending moves through predict().
    if (!client_.watching() && snapshot.neonPrediction && snapshot.neonPrediction->actor == state.id) {
        neon_prediction_ = snapshot.neonPrediction->restore();
        neon_prediction_buttons_ = snapshot.neonPrediction->buttons;
    } else {
        neon_prediction_ = {};
        neon_prediction_buttons_ = 0;
    }
    if (client_.watching()) {
        remote_primary_weapon_ = snapshot.duel ? snapshot.duel->otherWeapon : std::string{};
        return;
    }
    const auto& entry = weapon_history_[snapshot.tick % weapon_history_.size()];
    if (weapon_generation_ != snapshot.generation) {
        weapon_generation_ = snapshot.generation;
        tour_de_force_ = {};
        hand_tracker_ = {};
        weapon_history_ = {};
        if (snapshot.duel && !snapshot.duel->weapon.empty() &&
            (waiting_purchase_.empty() || !waiting_to_buy()))
            scene_equip_ |= loadout_.rearm(snapshot.duel->weapon);
    } else if (snapshot.duel && !snapshot.duel->weapon.empty() &&
               (waiting_purchase_.empty() || !waiting_to_buy()) &&
               snapshot.duel->weapon != loadout_.start_weapon()) {
        weapon_history_ = {};
        if (state.weapon.slot == 3 && loadout_.weapon().id == "melee") {
            loadout_.rearm(snapshot.duel->weapon, true);
        } else {
            loadout_.reset(snapshot.duel->weapon);
            // A confirmed purchase equips the replacement even when the slot number stays the same.
            ++swaps_;
        }
    } else if (entry && entry->tick == snapshot.tick) {
        loadout_ = entry->loadout;
    }
    if (snapshot.duel && !snapshot.duel->otherWeapon.empty()) {
        remote_primary_weapon_ = snapshot.duel->otherWeapon;
    } else {
        remote_primary_weapon_ = std::string(loadout_.start_weapon());
    }
    if (waiting_purchase_.empty() || !waiting_to_buy()) loadout_.restore(state.weapon);
    const auto& previous = client_.predicted().weapon;
    // Health can only rise on respawn in PvP.
    const bool respawn = !snapshot.duel && previous.slot && state.weapon.health > previous.health;
    const bool dead = state.weapon.slot && state.weapon.health == 0;
    const bool confirmed_slot = desired_slot_ && desired_slot_->first_sent &&
        snapshot.tick >= *desired_slot_->first_sent && state.weapon.slot == desired_slot_->slot + 1;
    if (dead || respawn) { hand_tracker_ = {}; tour_de_force_ = {}; }
    if (dead || respawn || confirmed_slot) desired_slot_.reset();
}

av::net::PlayerState OnlineSession::predict(av::net::PlayerState state,
                                            const av::sim::PlayerInput& input)
{
    using namespace av::net;
    const auto& snapshot = client_.latest();
    // Idle predictions record history like normal steps, so a snapshot replay rewinds the loadout
    // to the snapshot tick instead of stacking idle ticks and fast-forwarding the viewmodel clock.
    const auto idle = [&] {
        predicted_shot_.reset();
        loadout_.idle();
        const auto health = state.weapon.health;
        const auto armor = state.weapon.armor;
        state.weapon = loadout_.snapshot();
        state.weapon.health = health;
        state.weapon.armor = armor;
        weapon_history_[input.tick % weapon_history_.size()].emplace(
            WeaponPrediction{input.tick, loadout_});
        return state;
    };
    // The viewmodel clock is the weapon age, so a phase that skips the weapon step (result,
    // paused, dead) still ages it or the 1P animation holds one frame until the next round.
    if (state.weapon.slot && state.weapon.health == 0) {
        return idle();
    }
    if (const auto& duel = snapshot.duel) {
        if (snapshot.deathmatchWalls && !duel->map.empty() && duel->map != connection_.map) return idle();
        const bool active_post_kill = duel->phase == DuelPhase::death
            || (duel->phase == DuelPhase::result && duel->result.reason == DuelEnd::elimination);
        if (duel->phase != DuelPhase::freeze && duel->phase != DuelPhase::fight && !active_post_kill) {
            return idle();
        }
    }
    const bool frozen = snapshot.duel && snapshot.duel->phase == DuelPhase::freeze;
    bool neonBlocked = false, neonSliding = false;
    auto weaponInput = input;
    if (const auto slot = requested_slot(input.buttons); can_equip_slot(slot)) loadout_.select(slot);
    const bool neon = !frozen && connection_.terrain && client_.neon_slide_accuracy_supported() &&
        neon_prediction_.enabled && neon_prediction_.agent == av::sim::AgentId::neon;
    if (!neon) loadout_.aim(input.buttons);
    const auto& definition = loadout_.weapon();
    const auto before_movement = state.movement;
    if (frozen) {
        constexpr double turn = 2 * std::numbers::pi / 65536;
        state.movement.view = {input.yaw * turn,
            std::clamp(input.pitch * turn, -std::numbers::pi / 2, std::numbers::pi / 2)};
    } else {
        // The opponent blocks at its last confirmed position, the same obstacle the server
        // uses for this tick, so contact does not rubber band.
        std::array<av::sim::MovementBlocker, 1> blockers;
        std::size_t blocker_count = 0;
        for (const auto& other : snapshot.players) {
            if (snapshot.deathmatchWalls || other.id == 0 || other.id == state.id) continue;
            if (other.weapon.slot && other.weapon.health == 0) continue;
            blockers[blocker_count++] = player_blocker(rules_, other);
            break;
        }
        sync_map_doors();
        {
            const auto& world = door_collision_ ? *door_collision_ : connection_.terrain->collision;
            const auto obstacles = std::span<const av::sim::MovementBlocker>(blockers.data(), blocker_count);
            if (neon_prediction_.enabled && neon_prediction_.agent == av::sim::AgentId::neon) {
                auto move = rules_.movement_input(input);
                const auto bits = static_cast<std::uint8_t>((input.buttons & kitButtons) >> 16);
                auto actions = av::sim::ability_input_from_buttons(bits << 8, neon_prediction_buttons_ << 8);
                actions.glideHeld = (bits & 64) != 0;
                actions.weaponKeyPressed = requested_slot(input.buttons) >= 0;
                neon_prediction_buttons_ = bits;
                auto& movement = state.movement;
                auto step = av::sim::ability_before_movement(neon_prediction_, neon_prediction_rules_,
                    static_cast<std::int64_t>(input.tick), actions, move, movement, movement.grounded,
                    movement.hitWall, movement.wallNormal, std::numeric_limits<double>::infinity(),
                    definition.runSpeed);
                if (neon) {
                    loadout_.aim(step.blockAim ? 0 : input.buttons);
                    if (step.blockAim) consume_weapon_alternate(weaponInput);
                }
                if (step.forceCrouch) move.crouch = true;
                if (step.blockJump) move.jump = false;
                av::sim::MovementModifiers modifiers{definition.runSpeed,
                    av::sim::weapon_movement_ratio(loadout_.gun(), definition)};
                if (step.runSpeedOverride > 0) modifiers.weaponRunSpeed = step.runSpeedOverride;
                modifiers.weaponRunSpeed *= step.runSpeedMultiplier;
                if (step.airborneRunSpeedOverride)
                    modifiers.airborneRunSpeedOverride = *step.airborneRunSpeedOverride * step.runSpeedMultiplier;
                modifiers.accelMultiplier = step.accelMultiplier;
                modifiers.frictionMultiplier = step.frictionMultiplier;
                modifiers.brakingMultiplier = step.brakingMultiplier;
                modifiers.aboveMaxDecayOverride = step.aboveMaxDecay;
                modifiers.gravityScale = step.gravityScale;
                modifiers.forceVelocity = step.forceSlide;
                modifiers.glide = step.glide;
                modifiers.blockers = obstacles;
                rules_.step(movement, move, world, modifiers);
                av::sim::ability_after_movement(neon_prediction_, neon_prediction_rules_,
                    static_cast<std::int64_t>(input.tick), actions, movement, movement.hitWall,
                    movement.wallNormal, step.events);
                // Replayed events are deliberately discarded: only server confirmations
                // may emit authoritative kill/fuel/ability effects.
                neonBlocked = step.blockFire;
                neonSliding = step.forceSlide;
            } else {
                state = predict_movement(state, input, rules_, world, definition.id,
                    av::sim::weapon_movement_ratio(loadout_.gun(), definition), obstacles);
            }
        }
    }
    if (const auto* boundary = snapshot.active_deathmatch_boundary()) {
        auto& movement = state.movement;
        const auto after = boundary->range(movement.position.x, movement.position.z);
        const auto before = boundary->range(before_movement.position.x, before_movement.position.z);
        if (after > boundary->radius() && after >= before) {
            const auto view = movement.view;
            movement = before_movement;
            movement.view = view;
            movement.velocity = {};
        }
    }
    predicted_shot_id_ = combat_shot_id(input.tick);
    av::sim::ShotRandom spread(predicted_shot_id_);
    const auto pose = rules_.interpolate(state.movement, state.movement, 1);
    predicted_shot_ = loadout_.advance(weaponInput, state.movement, pose.eye, spread, frozen || neonBlocked, &rules_,
                                       tracer_skins_[2], client_.parity_state_supported(),
                                       neonSliding && client_.neon_slide_accuracy_supported());
    if (predicted_shot_ && definition.id == "bladestorm" && mode() == "practice" &&
        neon_prediction_rules_.jett.unlimited) loadout_.refill_kit_weapon();
    const auto health = state.weapon.health;
    const auto armor = state.weapon.armor;
    state.weapon = loadout_.snapshot();
    state.weapon.health = health;
    state.weapon.armor = armor;
    weapon_history_[input.tick % weapon_history_.size()].emplace(WeaponPrediction{input.tick, loadout_});
    return state;
}

OnlineSession::~OnlineSession()
{
    try {
        if (const auto packet = client_.leave(); socket_ && !packet.empty()) {
            (void)socket_->send(connection_.server, packet);
        }
    } catch (...) {
        // The server expires the session if a final datagram cannot be sent.
    }
}

bool OnlineSession::step(const av::InputSample& sample, const PlayerSettings& player,
                         const Settings& settings, double elapsed,
                         const std::optional<av::net::ShotView>& displayed, bool active,
                         DrillAudio* audio, const DisplayedDuelTarget* displayed_target)
{
    using av::sim::MoveButton;
    using namespace av::net;
    shot_effects_.set_headshot_effect(player.headshot_effect);
    shot_effects_.set_tracer_settings(player.tracers);
    kayo_arms_ = settings.kayo_arms_override.value_or(player.kayo_arms);
    capture_fire_seconds_ = settings.duel_capture_pose.fire_seconds;
    capture_reload_seconds_ = settings.duel_capture_pose.reload_seconds;
    capture_ads_ = settings.duel_capture_pose.ads;
    land_shake_.advance(static_cast<float>(elapsed));
    hit_roll_.advance(static_cast<float>(elapsed));
    slot_keys_ = {
        hud_keybind_label(player.binds, "equipPrimary", "1"),
        hud_keybind_label(player.binds, "equipSecondary", "2"),
        hud_keybind_label(player.binds, "equipMelee", "3"),
    };
    const auto bound = [&](const char* action, unsigned key) {
        return key && std::ranges::any_of(player.binds.at(action), [key](const auto& slot) {
            return slot == key;
        });
    };
    const auto pressed = [&](const char* action) {
        return std::ranges::any_of(player.binds.at(action), [&](const auto& slot) {
            const auto key = slot.template get<unsigned>();
            return key && key < held_.size() && held_[key];
        });
    };
    if (client_.watching()) active = false;
    if (active && (sample.dx || sample.dy || std::ranges::any_of(sample.events, [](const auto& event) {
            return event.kind == av::InputEvent::Kind::motion && (event.dx || event.dy);
        }))) note_arena_activity();
    const bool roster_jump = std::exchange(roster_jump_, false);
    if (!active) {
        held_.reset();
        if (!aim_mode_toggles(player, loadout_.weapon().id)) desired_zoom_ = 0;
        jump_ = click_ = reload_ = alternate_ = false;
        ultimate_pressed_ = false;
        click_view_.reset();
        // An inspect that already started keeps playing while the menu blocks input (VALORANT
        // only cancels it on a shot, reload, ADS or switch, which the checks below still do).
        crouch_toggled_ = false;
        melee_inspect_queued_ = false;
    }
    if (!player.crouch_toggle) crouch_toggled_ = false;
    constexpr auto crouch_button = static_cast<std::uint32_t>(MoveButton::crouch);
    constexpr auto walk_button = static_cast<std::uint32_t>(MoveButton::walk);
    constexpr auto stance_buttons = crouch_button | walk_button;
    const auto controls = [&]() -> ClickControls {
        const int forward = auto_move_[0] ? auto_move_[0]
            : int(pressed("moveForward")) - int(pressed("moveBack"));
        const int strafe = auto_move_[1] ? auto_move_[1]
            : int(pressed("moveRight")) - int(pressed("moveLeft"));
        const bool crouch = player.crouch_toggle ? crouch_toggled_ : pressed("crouch");
        const bool walk = pressed("walk") != player.default_to_walk;
        return {{static_cast<std::int8_t>(127 * forward), static_cast<std::int8_t>(127 * strafe)},
                (crouch ? crouch_button : 0u) | (walk ? walk_button : 0u) |
                    ((auto_move_[0] || auto_move_[1]) ? auto_buttons_ & stance_buttons : 0u),
                desired_zoom_};
    };
    const auto& current_duel = client_.latest().duel;
    bool inspect_down = false, ads_down = false;
    bool crouch_toggle_edges = false;
    const bool zoom2_bound = scope_zoom_key_bound(player);
    const bool neon_owns_aim = client_.neon_slide_accuracy_supported() &&
        av::sim::neon_owns_alternate(neon_prediction_);
    if (neon_owns_aim) desired_zoom_ = 0;
    look_steps_.clear();
    const auto on_edge = [&](const av::KeyEdge& edge) {
        if (!active || edge.key >= held_.size()) return;
        const auto& definition = loadout_.weapon();
        const bool aim_toggle = neon_owns_aim || aim_mode_toggles(player, definition.id);
        const bool fresh_down = edge.down && !held_[edge.key];
        const bool fire_down = fresh_down && bound("fire", edge.key) && !pressed("fire");
        const bool aim_down = fresh_down && bound("ads", edge.key) && !pressed("ads");
        const bool crouch_down = fresh_down && player.crouch_toggle &&
            bound("crouch", edge.key) && !pressed("crouch");
        held_.set(edge.key, edge.down);
        if (crouch_down) {
            crouch_toggled_ = !crouch_toggled_;
            crouch_toggle_edges = !crouch_toggle_edges;
        }
        if (edge.down) {
            jump_ |= fresh_down && bound("jump", edge.key);
            ultimate_pressed_ |= fresh_down && bound("ultimate", edge.key);
            if (!click_ && fire_down) {
                click_ = true;
                look_steps_.push_back({0, 0, desired_zoom_, controls()});
            }
            reload_ |= bound("reload", edge.key);
            inspect_down |= fresh_down && bound("inspect", edge.key);
            if (aim_down) {
                alternate_ = ads_down = true;
                if (!neon_owns_aim && aim_toggle && !definition.levels.empty()) {
                    const auto count = static_cast<int>(definition.levels.size());
                    desired_zoom_ = av::sim::scope_click_zoom(desired_zoom_, count,
                        player.scope_zoom_key_only && zoom2_bound, seconds(), scope_opened_at_);
                } else if (!neon_owns_aim && !aim_toggle && !definition.levels.empty()) {
                    desired_zoom_ = 1;
                    scope_opened_at_ = seconds();
                }
            }
            if (!neon_owns_aim && fresh_down && zoom2_bound && bound("adsZoom2", edge.key) && aim_toggle) {
                desired_zoom_ = av::sim::scope_second_zoom(desired_zoom_,
                    static_cast<int>(definition.levels.size()), true);
            }
            if (!neon_owns_aim && fresh_down && zoom2_bound && bound("adsZoom2", edge.key) && !aim_toggle &&
                !definition.levels.empty()) {
                desired_zoom_ = av::sim::scope_second_zoom(desired_zoom_,
                    static_cast<int>(definition.levels.size()), false);
            }
            if (fresh_down) {
                if (weapon() == "melee" && bound("inspect", edge.key) &&
                    av::melee::melee_inspect_can_start(tracer_skins_[2], melee_inspect_start_ >= 0.)) {
                    inspect_start_ = seconds();
                }
                constexpr std::array actions{"equipPrimary", "equipSecondary", "equipMelee"};
                for (int i = 0; i < static_cast<int>(actions.size()); ++i) {
                    const int effective_slot = desired_slot_ ? desired_slot_->slot : active_slot();
                    if (bound(actions[i], edge.key) && can_equip_slot(i) && i != effective_slot) {
                        desired_slot_ = SlotRequest{i, std::nullopt};
                        desired_zoom_ = 0;
                    }
                }
                const bool can_flag = current_duel
                    && (current_duel->phase == DuelPhase::freeze
                        || current_duel->phase == DuelPhase::fight
                        || current_duel->phase == DuelPhase::death
                        || current_duel->phase == DuelPhase::result)
                    && !(current_duel->flags & (1u << current_duel->slot));
                if (can_flag) {
                    const auto reason = [&]() -> std::optional<DuelFlagReason> {
                        if (bound("flagStuck", edge.key)) return DuelFlagReason::stuckSpawn;
                        if (bound("flagSeen", edge.key)) return DuelFlagReason::seenAtSpawn;
                        if (bound("flagAngle", edge.key)) return DuelFlagReason::unfairAngle;
                        if (bound("flagOther", edge.key)) return DuelFlagReason::other;
                        return std::nullopt;
                    }();
                    if (reason) flag_scene(*reason);
                }
                if (current_duel && bound("skipVote", edge.key)
                    && (current_duel->phase == DuelPhase::freeze
                        || current_duel->phase == DuelPhase::fight)) {
                    client_.duel_control(DuelControl::skip);
                }
            }
        } else if (!aim_toggle) {
            if (bound("ads", edge.key) && !pressed("ads")) desired_zoom_ = zoom2_bound && pressed("adsZoom2")
                ? std::min(2, static_cast<int>(definition.levels.size())) : 0;
            if (zoom2_bound && bound("adsZoom2", edge.key) && !pressed("adsZoom2"))
                desired_zoom_ = pressed("ads") && desired_zoom_ > 0 ? 1 : 0;
        }
    };
    if (sample.events.empty()) {
        for (const auto& edge : sample.edges) on_edge(edge);
        // Without ordered motion, use the sample's final angles and the controls at the edge.
        const auto click = look_steps_.empty() ? std::nullopt : look_steps_.front().click;
        look_steps_.clear();
        if (sample.dx || sample.dy) look_steps_.push_back({sample.dx, sample.dy, desired_zoom_, {}});
        if (click) look_steps_.push_back({0, 0, desired_zoom_, click});
    } else {
        for (const auto& event : sample.events) {
            if (event.kind == av::InputEvent::Kind::motion) {
                // Each stretch of motion keeps the zoom in force when it arrived, so an ADS
                // press between two reports changes the sensitivity from there on.
                look_steps_.push_back({event.dx, event.dy, desired_zoom_, {}});
            } else {
                on_edge({event.key, event.down, event.qpc});
            }
        }
    }
    // The wheel is reported apart from key edges. A notch presses the code the
    // keybind editor stores so a wheel bind behaves like any other key.
    const unsigned hwheel = hwheel_key(sample.hwheel);
    if (hwheel != 0) {
        on_edge({hwheel, true, 0});
        on_edge({hwheel, false, 0});
    }
    if (active) {
        jump_ |= roster_jump;
        for_each_wheel_run(sample, [&](int run) {
            const unsigned wheel = wheel_key(run);
            on_edge({wheel, true, 0});
            on_edge({wheel, false, 0});
            const auto scroll = scroll_action(run, player.scroll_jump,
                player.scroll_cycle && !wheel_is_bound(player.binds, wheel));
            jump_ |= scroll.jump;
            if (scroll.cycle == 0) return;
            const int from = desired_slot_ ? desired_slot_->slot : active_slot();
            const int to = cycle_slot(from, scroll.cycle, 3,
                [&](int slot) { return can_equip_slot(slot); });
            if (to != from) {
                desired_slot_ = SlotRequest{to, std::nullopt};
                desired_zoom_ = 0;
            }
        });
    }
    // port: app/site/next/js/OkAdunfX.js:5 (inspect press while the knife is held) @91eb5be
    const bool melee_held = active_slot() == 2 && loadout_.weapon().id == "melee";
    // An inspect pressed while the knife switch is still pending plays as soon as it lands.
    const bool melee_pending = desired_slot_ && desired_slot_->slot == 2 && slot_weapon(2) == "melee";
    if (!melee_held) {
        if (click_ || reload_ || alternate_ || desired_slot_ || desired_zoom_ > 0 ||
            gun_.adsAmount > 0 || gun_.zoomLevel > 0) {
            inspect_start_.reset();
        } else if (inspect_down && inspect_clips_[active_slot()] &&
                   gun_.tick >= gun_.equipReadyTick && !gun_.reloadEndTick) {
            inspect_start_ = seconds();
            material_inspect_start_ = inspect_start_;
            if (audio) audio->gun_inspect(loadout_.weapon().id);
        }
    }
    if (inspect_down && !alternate_ && (melee_pending || (melee_held && !desired_slot_)) &&
        av::melee::melee_inspect_can_start(tracer_skins_[2],
                                         melee_held && melee_inspect_start_ >= 0.)) {
        melee_inspect_queued_ = true;
    }
    if (click_ || reload_ || alternate_ || (desired_slot_ && !melee_pending) ||
        (!melee_held && !melee_pending)) {
        melee_inspect_start_ = -1;
        melee_inspect_queued_ = false;
    } else if (desired_slot_) {
        melee_inspect_start_ = -1;
    } else if (melee_inspect_queued_) {
        melee_inspect_start_ = gun_.tick * av::sim::tick_seconds;
        material_inspect_start_ = seconds();
        if (audio) audio->melee_inspect(gun_.melee.form);
        melee_inspect_queued_ = false;
    }
    client_.set_remote_buffer_ticks(static_cast<av::net::Tick>(
        network_buffering_ticks(player.network_buffering)));
    std::array<char, av::net::maxDatagram> buffer;
    av::net::UdpEndpoint sender{};
    for (int i = 0; socket_ && i < av::net::tickRate; ++i) {
        const auto packet = socket_->receive(buffer, sender);
        if (!packet) break;
        // Packets received before ticks_.advance belong to the upcoming tick_ + 1 step.
        if (sender == connection_.server) receive_packet(*packet, tick_ + 1);
    }
    const auto& snapshot = client_.latest();
    const auto& duel = snapshot.duel;
    // The same wire field switches to the respawn deadline on death.
    if (snapshot.deathmatchActive && duel && duel->phase == DuelPhase::fight)
        deathmatch_rotation_ = {duel->mapGeneration, duel->deadline};
    else if (!snapshot.deathmatchActive || !duel || duel->phase != DuelPhase::death)
        deathmatch_rotation_ = {};
    if (desired_slot_ && !can_equip_slot(desired_slot_->slot)) desired_slot_.reset();
    if (socket_ && !connection_.server_agent.empty() && tick_ >= next_server_agent_request_ &&
        snapshot.tick && allowed_agents()) {
        const auto agent = av::sim::agent_from_string(connection_.server_agent);
        if (client_.kits().selected == agent || !(allowed_agents() & (1u << static_cast<unsigned>(agent)))) {
            connection_.server_agent.clear();
        } else {
            const auto packet = client_.select_agent(agent);
            if (!packet.empty()) (void)socket_->send(connection_.server, packet);
            next_server_agent_request_ = tick_ + av::net::tickRate / 4;
        }
    }
    if (pending_agent_selection_) {
        const bool confirmed = next_server_agent_request_ && client_.kits_revision() > agent_selection_revision_ &&
            selected_agent() == *pending_agent_selection_;
        if (confirmed || tick_ >= agent_selection_expires_) {
            pending_agent_selection_.reset();
        } else if (tick_ >= next_server_agent_request_ && !client_.watching()) {
            const auto packet = client_.select_agent(*pending_agent_selection_, mode() == "practice");
            if (!packet.empty()) {
                agent_selection_revision_ = client_.kits_revision();
                next_server_agent_request_ = tick_ + av::net::tickRate / 4;
                if (socket_) (void)socket_->send(connection_.server, packet);
            }
        }
    }
    if (pending_flag_) {
        if (!duel || pending_flag_scene_ != std::pair(duel->mapGeneration, duel->round)) {
            pending_flag_.reset();
        } else if ((duel->flags | duel->flagFailures) & (1u << duel->slot)) {
            flag_notice_ = duel->flagFailures & (1u << duel->slot) ? "Could not record flag" :
                std::string("Flag recorded: ") + std::string(flag_name(*pending_flag_));
            flag_notice_until_ = tick_ + 3 * av::net::tickRate;
            pending_flag_.reset();
        }
    }
    sync_duel(duel);
    if (!waiting_purchase_.empty() && duel && !snapshot.arenaWaiting &&
        !snapshot.deathmatchActive && !client_.watching() && av::net::duel_buy_phase(duel->phase)) {
        client_.buy_weapon(std::exchange(waiting_purchase_, {}));
    }
    poll_history(player.profile_directory);
    if (duel && duel->phase == av::net::DuelPhase::loading) {
        if (!duel->loadingMap.empty() && duel->loadingMap != duel->map) {
            pending_map_outcome_ = {duel->loadId, duel->mapGeneration};
        } else {
            pending_map_outcome_.reset();
        }
        map_failure_until_ = 0;
        queued_map_.clear();
    } else if (pending_map_outcome_) {
        if (duel && duel->phase != av::net::DuelPhase::complete &&
            !snapshot.deathmatchActive && *pending_map_outcome_ == std::pair(duel->loadId, duel->mapGeneration)) {
            map_failure_until_ = tick_ + 4 * av::net::tickRate;
        }
        pending_map_outcome_.reset();
    }
    const auto loading_identity = duel && duel->phase == av::net::DuelPhase::loading
        ? std::optional<MapLoadIdentity>{{duel->loadId, duel->mapGeneration, snapshot.generation,
                                         duel->loadingMap, duel->map}} : std::nullopt;
    if (staged_map_ && loading_identity != staged_map_->identity) {
        // The server increments generation when a map commits. Check target and
        // load id, but never commit against a different in-progress load.
        const auto& staged = staged_map_->identity;
        if (!loading_identity && duel &&
            staged.commits_to(duel->loadId, duel->mapGeneration, snapshot.generation, duel->map) &&
            staged.map != connection_.map && staged_map_->terrain) {
            connection_.map = staged.map;
            connection_.terrain = std::move(staged_map_->terrain);
            reset_map_doors();
        }
        staged_map_.reset();
        client_.map_ready(0);
    }
    sync_map_doors();
    const auto round = duel ? duel->round : 0;
    if ((round_ != round || (client_.in_arena() && combat_generation_ != snapshot.generation))
        && client_.id() && (!duel || round || client_.in_arena())) {
        const auto self = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
        if (self != snapshot.players.end()) {
            view_.yaw = self->movement.view.yaw / radians;
            view_.pitch = self->movement.view.pitch / radians;
            gun_ = loadout_.gun();
            previous_gun_ = gun_;
            previous_movement_ = self->movement;
            aim_spring_.reset();
            land_shake_.reset();
            hit_roll_.reset();
            tag_active_ = false;
            tag_event_pending_ = false;
            last_spring_yaw_ = view_.yaw;
            last_spring_pitch_ = view_.pitch;
            // A new scene unscopes, but not an aim pressed on this frame or still held down.
            if (!ads_down) {
                desired_zoom_ = !aim_mode_toggles(player, loadout_.weapon().id) && pressed("ads") &&
                    !loadout_.weapon().levels.empty() ? 1 : 0;
            }
            desired_slot_.reset();
            crouch_toggled_ = crouch_toggle_edges;
            previous_before_borrow_.reset();
            if (click_view_) {
                click_ = false;
                click_view_.reset();
            }
            shot_effects_.clear();
            shot_errors_ = {};
            predicted_ids_ = {};
            enemy_audio_ids_ = {};
            bucky_lead_ = {};
            hit_audio_shot_ = 0;
            hit_audio_head_ = false;
            victim_audio_shot_ = 0;
            victim_audio_head_ = false;
            confirmed_hit_until_ = 0;
            sight_tracker_.reset();
            minimap_blockers_.fill(UINT32_MAX);
            remote_audio_blocker_ = UINT32_MAX;
            enemy_visible_on_minimap_ = false;
            round_spawn_ = self->movement.position;
            round_start_tick_ = snapshot.tick;
            // Deathmatch increments the snapshot round on every respawn.
            if (!snapshot.deathmatchActive || !material_round_start_)
                material_round_start_ = seconds();
            replicated_abilities_ = {};
            replicated_kits_revision_.reset();
            // The equip cue follows the equip animation: the first scene, then only a new weapon.
            if (std::exchange(scene_equip_, false) || !round_) {
                if (audio) audio->reset_equip();
            } else if (audio) {
                audio->reset_movement();
            }
            tour_de_force_ = {};
            round_ = round;
        }
    }
    gun_ = loadout_.gun();
    const auto self_it = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
    const bool local_dead = self_it != snapshot.players.end() &&
                            self_it->weapon.slot != 0 && self_it->weapon.health == 0;
    if (local_dead) {
        desired_zoom_ = 0;
        click_ = false;
        click_view_.reset();
    }
    if (client_.watching()) {
        set_view_angles(client_.predicted().movement.view.yaw / radians,
                        client_.predicted().movement.view.pitch / radians);
    } else if (active && !local_dead) {
        for (const auto& step : look_steps_) {
            if (step.dx || step.dy) {
                view_.apply_counts(step.dx, step.dy, settings.yaw_per_count * player.sensitivity,
                    settings.pitch_limit,
                    av::sim::look_sensitivity(gun_, loadout_.weapon(),
                                              neon_owns_aim ? 0 : step.zoom, player.ads,
                                              player.scope),
                    player.invert_mouse_y);
            }
            if (step.click && !click_view_) {
                click_view_ = ClickView{view_.yaw, view_.pitch, displayed, *step.click, {}};
                if (displayed_target && displayed && displayed_target->view == *displayed)
                    click_view_->target = *displayed_target;
            }
        }
        aim_spring_.configure(weapon());
        if (last_spring_yaw_ && last_spring_pitch_) {
            // Upstream feeds the spring -yaw (AdsSession yawDeg): a turn to the right is negative.
            const auto d_yaw = static_cast<float>(std::remainder(view_.yaw - *last_spring_yaw_, 360.0));
            const auto d_pitch = static_cast<float>(*last_spring_pitch_ - view_.pitch);
            aim_spring_.add_delta(d_yaw, d_pitch);
        }
        last_spring_yaw_ = view_.yaw;
        last_spring_pitch_ = view_.pitch;
    }
    aim_spring_.step(elapsed, av::vm::AimSway::InputTiming::after_step);
    av::sim::PlayerInput frame_input;
    const auto held_controls = controls();
    frame_input.moveAxes = held_controls.move_axes;
    frame_input.yaw = static_cast<std::uint16_t>(std::lround(view_.yaw * angle_units));
    frame_input.pitch = static_cast<std::int16_t>(std::lround(view_.pitch * angle_units));
    crouch_held_ = (held_controls.stance & crouch_button) != 0;
    walk_held_ = (held_controls.stance & walk_button) != 0;
    frame_input.buttons = held_controls.stance;
    // Held Use grabs a rope, then drops it once the rope's minimum attach time has passed.
    if (!abilities_enabled()) {
        replicated_kits_revision_.reset();
    } else if (replicated_kits_revision_ != client_.kits_revision()) {
        replicated_kits_revision_ = client_.kits_revision();
        for (std::size_t i = 0; i < replicated_abilities_.size(); ++i) {
            auto& audioKit = replicated_abilities_[i];
            audioKit.view = client_.kits().seats[i];
            audioKit.state.agent = audioKit.view.agent;
            audioKit.state.enabled = audioKit.view.enabled;
            audioKit.state.highGear = audioKit.view.highGear;
            audioKit.state.bladestormActive = audioKit.view.bladestormActive;
            audioKit.state.chamberActive = audioKit.view.chamberActive;
        }
    }
    const bool ability_controls = abilities_enabled() && !client_.watching() && duel &&
        (duel->phase == DuelPhase::fight || duel->phase == DuelPhase::death);
    if (ability_controls) {
        constexpr const char* bindings[]{"ability1", "ability2", "ability3", "ultimate", "ads", "fire", "jump"};
        for (unsigned bit = 0; bit < std::size(bindings); ++bit)
            if (pressed(bindings[bit])) frame_input.buttons |= 1u << (16 + bit);
    } else {
        ultimate_pressed_ = false;
    }
    if (pressed("use")) frame_input.buttons |= static_cast<std::uint32_t>(MoveButton::use);
    if ((auto_move_[0] || auto_move_[1]) && auto_buttons_) frame_input.buttons |= auto_buttons_;
    bool fired = false;
    const double move_rate = client_.move_clock_rate();
    int tick_count = ticks_.advance(elapsed * move_rate);
    if (tick_count || ticks_.alpha() >= 0) previous_before_borrow_.reset();
    const auto combat_tick = [&] {
        return round_ && !local_dead && (!duel || duel->phase == DuelPhase::fight ||
            duel->phase == DuelPhase::death ||
            (duel->phase == DuelPhase::result && duel->result.reason == DuelEnd::elimination));
    };
    const auto zoom_buttons = [](int zoom) {
        return (zoom > 0 ? aimButton : 0u) | (zoom == 2 ? secondZoomButton : 0u);
    };
    const bool borrow_clock = move_rate == 1 && client_.next_move_tick() < snapshot.tick + maxMoveLead;
    if (!tick_count && ticks_.alpha() >= 0 && std::isfinite(elapsed) && elapsed > 0 &&
        borrow_clock && combat_tick() && (!duel || (duel->phase == DuelPhase::fight && !duel->paused)) &&
        client_.status() == av::net::Client::Status::connected && client_.predicted().id &&
        click_view_ && !desired_slot_ && !reload_ &&
        !(alternate_ && (weapon() == "classic" || weapon() == "bucky" || weapon() == "bladestorm")) &&
        loadout_.weapon().canFire && !gun_.burstRemaining && gun_.queuedEquipFire == av::sim::EquipFire::none) {
        // Use the normal weapon step on a copy to check readiness without committing a shot.
        auto probe = loadout_;
        av::sim::PlayerInput click_input;
        click_input.shotCount = 1;
        click_input.shots.front().fraction = primaryPressedFraction;
        click_input.buttons = zoom_buttons(click_view_->controls.zoom) | click_view_->controls.stance;
        probe.aim(click_input.buttons);
        av::sim::ShotRandom spread(combat_shot_id(client_.next_move_tick()));
        if (probe.advance(click_input, client_.predicted().movement, {}, spread, false) && ticks_.borrow()) {
            previous_before_borrow_ = previous_movement_;
            tick_count = 1;
        }
    }
    for (int n = tick_count; n > 0; --n) {
        const bool combat = combat_tick();
        auto input = frame_input;
        if (n != tick_count) input.buttons &= stance_buttons | static_cast<std::uint32_t>(MoveButton::use);
        if (std::exchange(ultimate_pressed_, false))
            input.buttons |= 1u << (16 + static_cast<unsigned>(av::sim::AbilitySlot::x));
        auto zoom = desired_zoom_;
        if (click_view_ && combat && !desired_slot_) {
            const auto& click = click_view_->controls;
            input.moveAxes = click.move_axes;
            input.buttons = (input.buttons & ~stance_buttons) | click.stance;
            zoom = click.zoom;
        }
        input.buttons |= zoom_buttons(zoom);
        if (desired_slot_) {
            input.buttons |= static_cast<std::uint32_t>(desired_slot_->slot + 1) << 6;
            if (!desired_slot_->first_sent && client_.status() == av::net::Client::Status::connected)
                desired_slot_->first_sent = client_.next_move_tick();
        }
        if (std::exchange(jump_, false)) input.buttons |= static_cast<std::uint32_t>(MoveButton::jump);
        if (std::exchange(reload_, false)) input.buttons |= reloadButton;
        if (alternate_ && ability_controls && client_.neon_slide_accuracy_supported() &&
            neon_prediction_.agent == av::sim::AgentId::neon)
            input.buttons |= av::sim::abilityButtonAlternate << 8;
        if (neon_owns_aim) alternate_ = false;
        const bool alternate = std::exchange(alternate_, false) && combat &&
            (weapon() == "classic" || weapon() == "bucky" || weapon() == "melee" || weapon() == "bladestorm");
        if (alternate) input.buttons |= alternateButton;
        const bool clicked = std::exchange(click_, false);
        const bool primary_down = pressed("fire");
        if (combat && clicked) {
            input.shots.front().fraction = primary_down ? primaryHeldAndPressedFraction : primaryPressedFraction;
        } else if (combat && primary_down) {
            input.shots.front().fraction = primaryHeldFraction;
        }
        const bool trigger = clicked || primary_down;
        // The shot a click starts carries the aim at the click. Later ticks and held fire
        // carry the camera as of the end of the frame.
        input.shots.front().aim.reset();
        av::net::ShotViews shot_views{displayed};
        const DisplayedDuelTarget* firing_target = displayed_target;
        std::optional<DisplayedDuelTarget> click_target;
        if (clicked && click_view_ && combat) {
            input.shots.front().aim = av::sim::ShotAim{
                static_cast<std::uint16_t>(std::lround(click_view_->yaw * angle_units)),
                static_cast<std::int16_t>(std::lround(click_view_->pitch * angle_units))};
            shot_views.front() = click_view_->displayed;
            click_target = std::move(click_view_->target);
            firing_target = click_target ? &*click_target : nullptr;
        }
        if (clicked) click_view_.reset();
        const bool continuation_view = combat && !trigger && !alternate &&
            (gun_.equip_fire_due(gun_.tick + 1) || (zoom > 0 && gun_.burstRemaining > 0));
        if (continuation_view) input.buttons |= burstViewButton;
        input.shotCount = combat && (trigger || alternate || continuation_view) ? 1 : 0;
        previous_movement_ = client_.predicted().movement;
        previous_gun_ = gun_;
        const int previous_slot = active_slot();
        predicted_shot_.reset();
        if (!client_.watching()) {
            std::optional<std::uint16_t> inspect;
            if (!local_dead) {
                const double age = melee_held && melee_inspect_start_ >= 0.
                    ? gun_.tick * av::sim::tick_seconds - melee_inspect_start_
                    : !melee_held && inspect_start_ ? seconds() - *inspect_start_ : -1.;
                if (age >= 0. && age * av::net::tickRate <= 65535.)
                    inspect = static_cast<std::uint16_t>(age * av::net::tickRate);
            }
            client_.set_observed_input(player.left_handed || observed_left_handed_,
                static_cast<std::uint8_t>(previous_slot + 1), inspect);
        }
        const auto packet = client_.step(++tick_, input, &shot_views);
        gun_ = loadout_.gun();
        if (active_slot() != previous_slot) {
            ++swaps_;
            previous_gun_ = gun_;
            last_slot_change_seconds_ = seconds();
            inspect_start_.reset();
        }
        const auto& predicted_movement = client_.predicted().movement;
        const bool tagged = av::sim::tag_scale(predicted_movement) < 1.0;
        const auto fall_distance = land_shake_.fall_distance(
            previous_movement_.position.y, previous_movement_.grounded,
            predicted_movement.position.y, predicted_movement.grounded);
        if (fall_distance > 0.0f) {
            land_shake_.trigger(fall_distance);
            if (tagged) {
                hit_roll_.on_land_tagged(fall_distance, hit_roll_.next_phase());
            }
        }
        hit_roll_.note_tag(tagged);
        if (tagged && !tag_active_) tag_event_pending_ = true;
        else if (!tagged) tag_event_pending_ = false;
        tag_active_ = tagged;
        if (predicted_shot_ && shot_diagnostics_enabled()) {
            const auto& snapshot = client_.latest();
            if (snapshot.duel) {
                const auto self = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
                if (self != snapshot.players.end())
                    log_shot("duel_shot predicted round={} seat={} tick={} shot={} pellets={} spread_deg={} firing_deg={}",
                             snapshot.duel->round, self - snapshot.players.begin(), client_.next_move_tick() - 1,
                             predicted_shot_id_, predicted_shot_->pelletCount,
                             predicted_shot_->spreadDegrees, predicted_shot_->firingDegrees);
            }
        }
        if (predicted_shot_ && predicted_shot_->melee == av::sim::MeleeAttack::none) {
            fired = true;
            ++shots_;
            shot_errors_.push(av::sim::DrillResult::ErrorSample::from_shot(tick_, *predicted_shot_));
            const auto& state = client_.predicted().movement;
            const auto* world = camera_world();
            const auto resolved = av::sim::resolve_weapon_shot(*world,
                weapons_, loadout_.weapon(), *predicted_shot_, {});
            shot_effects_.add(resolved.pellets, state.view, seconds(), true, {},
                              loadout_.weapon().id, tracer_skins_[active_slot()], predicted_shot_id_,
                              loadout_.gun().viewmodel_burst.index, false, {},
                              {world, loadout_.weapon().penetration});
            predicted_ids_[predicted_shot_id_ % predicted_ids_.size()] = predicted_shot_id_;
            // Local visual feedback only. Never call confirm_hit here:
            // authoritative HitEvents alone still decide hit VFX/audio and score.
            if (predicted_world_spark_enabled() && mode() == "duels" && !client_.watching()) {
                const auto& latest = client_.latest();
                auto& sparks = shot_effects_.predicted_world_sparks();
                if (latest.duel && !latest.deathmatchActive && !latest.duel->paused &&
                    latest.duel->phase == DuelPhase::fight && latest.duel->round &&
                    sparks.begin({client_.id(), latest.generation, latest.duel->round, predicted_shot_id_}) &&
                    firing_target && client_.seat() < latest.players.size() &&
                    latest.players[client_.seat()].id == client_.id() &&
                    latest.players[client_.seat()].weapon.health) {
                    const auto& opponent = latest.players[1 - client_.seat()];
                    const ConfirmedHitAttachment life{remote_agent_id, opponent.id,
                        latest.generation, latest.duel->round};
                    if (opponent.id && opponent.weapon.health &&
                        firing_target->matches(life, client_.id(), latest.duel->mapGeneration,
                                               latest.mapDoors, shot_views.front()) &&
                        current_hit_round(latest.tick, latest.duel->roundClock, firing_target->view.tick) &&
                        predicted_spark_view_fresh(latest.tick, firing_target->view)) {
                        // Don't expose hidden opponent geometry through smoke.
                        // Check both the viewed instant and the current local snapshot.
                        const auto viewed_smokes = snapshot_smokes(latest.duel, smoke_table_, firing_target->view.tick);
                        const auto current_smokes = snapshot_smokes(latest.duel, smoke_table_, latest.tick);
                        for (const auto& pellet : resolved.pellets) {
                            const auto contact = predicted_world_contact(pellet, firing_target->hit_shapes(),
                                av::sim::ray_hit_shape, [&](auto origin, auto direction, double limit) {
                                    return world->raycast_solid(origin, direction, limit).has_value();
                                });
                            if (contact && !smoke_occludes(viewed_smokes, pellet.origin, *contact) &&
                                !smoke_occludes(current_smokes, pellet.origin, *contact))
                                sparks.push({*contact, seconds()});
                        }
                    }
                }
            }
            if (audio) {
                // The own shot sounds now. The server event of a predicted shot stays silent.
                unsigned impacts = 0;
                for (const auto& pellet : resolved.pellets) {
                    const auto* wall = first_wall_impact(pellet);
                    if (!wall || impacts++ >= 4) continue;
                    audio->impact(wall->point,
                                  world->material_at(wall->point, wall->normal));
                }
            }
        }
        const auto& definition = loadout_.weapon();
        const bool rescope = aim_mode_toggles(player, definition.id) && player.auto_rescope_sniper && zoom > 0 &&
            zoom <= static_cast<int>(definition.levels.size()) && definition.levels[zoom - 1].scoped;
        if (gun_.reloadEndTick ||
            (predicted_shot_ && definition.unscopeAfterShot && !rescope && desired_zoom_ == zoom))
            desired_zoom_ = 0;
        if (round_ && audio) {
            const auto& movement = client_.predicted().movement;
            const auto& latest = client_.latest();
            const auto self = std::ranges::find(latest.players, client_.id(),
                                                &av::net::PlayerState::id);
            const std::size_t local_seat = self != latest.players.end()
                ? static_cast<std::size_t>(self - latest.players.begin()) : 0;
            const std::uint64_t local_id = self != latest.players.end() ? self->id : client_.id();
            const auto local_agent = duel_body_look(false);
            audio->set_local_agent(local_agent);
            audio->sync_observer(client_.watching(), local_id, local_dead);
            auto& local_ability = replicated_abilities_[local_seat];
            const bool active_local = !local_dead;
            auto state = local_ability.state;
            auto view = local_ability.view;
            if (!active_local) {
                state.enabled = false;
                view.sprinting = view.sliding = false;
            }
            const bool neon_foley_active = state.enabled &&
                state.agent == av::sim::AgentId::neon && state.highGear;
            const auto events = active_local
                ? std::span<const av::sim::AbilityEvent>(local_ability.events)
                : std::span<const av::sim::AbilityEvent>{};
            audio->replicated_kits = true;
            audio->ability_step(state, view, events, tick_,
                                active_local && local_ability.shot,
                                active_local && local_ability.alternate,
                                local_ability.pellets);
            const auto watching = client_.watching();
            const bool movement_live = combat && (!duel || !duel->paused);
            const bool quiet = !watching && (!movement_live || (input.buttons & stance_buttons) != 0);
            audio->neon_foley(state, view, movement, watching ? latest.tick : tick_, quiet);
            // When spectating, predicted movement steps jump snapshot-to-snapshot while server
            // FoleyEvents already stream for the watched seat; route watched foley through
            // spectator_1p in combat_feedback so footsteps are never doubled or 3P-spatialized.
            if (!watching && active_local) {
                tour_de_force_.observe(loadout_.weapon().id, swaps_);
                audio->step(movement, rules_.interpolate(movement, movement, 1),
                            loadout_.weapon(), gun_, shots_, swaps_,
                            quiet || neon_foley_active,
                            state.enabled && state.bladestormActive, neon_foley_active || !movement_live,
                            [this](av::sim::Vec3 feet) {
                                return connection_.terrain
                                    ? connection_.terrain->collision.step_surface(feet)
                                    : av::unknown_step_surface;
                            },
                            local_agent, local_id, AudioViewpoint::local_1p, tick_, &previous_movement_,
                            tour_de_force_.initial(loadout_.weapon().id, swaps_));
            }
            local_ability.events.clear();
            local_ability.shot = local_ability.alternate = false;
        }
        if (socket_ && !packet.empty()) {
            (void)socket_->send(connection_.server, packet);
            if (arena_activity_ && (client_.arena_afk(client_.id()) ||
                    tick_ - arena_activity_sent_ >= av::net::tickRate / 4)) {
                const auto activity = client_.arena_choice(ArenaChoice::activity);
                if (!activity.empty()) (void)socket_->send(connection_.server, activity);
                arena_activity_ = false;
                arena_activity_sent_ = tick_;
            }
            if (pending_choice_) {
                auto& pending = *pending_choice_;
                if (pending.generation != client_.latest().generation || pending.retries >= 4) {
                    pending_choice_.reset();
                } else if (tick_ - pending.sent >= av::net::tickRate / 4) {
                    const auto retry = client_.arena_choice(pending.choice, pending.target);
                    if (!retry.empty()) (void)socket_->send(connection_.server, retry);
                    pending.sent = tick_;
                    ++pending.retries;
                }
            }
            if (tick_ % av::net::tickRate == 0) {
                const auto report = client_.movement_report();
                if (!report.empty()) (void)socket_->send(connection_.server, report);
                const auto name = client_.arena_name(own_name_);
                if (!name.empty()) (void)socket_->send(connection_.server, name);
                if (client_.in_arena()) {
                    const auto packetProfile = client_.arena_crosshair(encode_observer_crosshair(player.crosshair));
                    if (!packetProfile.empty()) (void)socket_->send(connection_.server, packetProfile);
                }
            }
        }
    }
    if (audio) {
        audio->set_announcer_volume(player.announcer_volume);
        const auto door_round = std::pair{snapshot.generation, round};
        audio->map_doors(map_doors_, door_audio_round_ != door_round);
        door_audio_round_ = door_round;
    }
    if (!client_.latest().arenaWaiting) waiting_range_roam_ = false;
    combat_feedback(audio, player.streak_announcements);
    shot_effects_.expire(seconds());
    if (!client_.watching()) {
        shot_effects_.inspect(tracer_skins_[active_slot()], inspect_start_, seconds());
    } else if (const auto view = observed_presentation(alpha()); view && client_.observed_appearance_valid()) {
        const auto& state = observed_presentation::sample(*view);
        const auto slot = state.player.weapon.slot;
        if (slot > 0 && slot <= 3) {
            const auto model = weapon_view(alpha());
            const auto start = model.inspect_seconds >= 0.f
                ? std::optional<double>(model.seconds - model.inspect_seconds) : std::nullopt;
            shot_effects_.inspect(client_.observed_skins()[slot - 1], start, model.seconds);
        }
    }
    if (snapshot.deathmatchActive) {
        if (std::exchange(dm_sight_tick_, snapshot.tick) == snapshot.tick) return fired;
        std::erase_if(dm_sight_, [&](const auto& entry) {
            return std::ranges::none_of(snapshot.deathmatch, [&](const auto& actor) {
                return actor.player.id == entry.first;
            });
        });
        auto viewer = client_.predicted().movement;
        viewer.view = {view_.yaw * radians, view_.pitch * radians};
        std::uint64_t watched{};
        bool viewer_alive = !local_dead;
        for (const auto& actor : snapshot.deathmatch) {
            if (actor.player.id == watched) {
                dm_sight_.erase(watched);
                continue;
            }
            auto& sight = dm_sight_[actor.player.id];
            if (sight.life != actor.life) sight = {actor.life};
            if (!actor.player.weapon.health) {
                if (sight.visible && !sight.death) sight.death = snapshot.tick;
                sight.visible = false;
                continue;
            }
            const bool visible = viewer_alive && av::net::duel_can_see(camera_world(), rules_, viewer,
                actor.player.movement, av::net::defaultSightConfig,
                minimap_smokes_.get(snapshot.duel, snapshot.tick), &sight.blockers);
            sight.visible = sight.tracker.update(snapshot.tick, visible);
        }
        return fired;
    }
    const auto active_remote = remote_view();
    bool direct_sight = false;
    if (active_remote && (!duel || duel->phase == av::net::DuelPhase::fight)) {
        av::sim::PlayerState viewer = client_.predicted().movement;
        viewer.view = {view_.yaw * radians, view_.pitch * radians};
        av::sim::PlayerState target;
        target.position = {active_remote->player.x, active_remote->player.y,
                           active_remote->player.z};
        target.crouchAmount = active_remote->crouch;
        direct_sight = av::net::duel_can_see(camera_world(), rules_, viewer, target,
            av::net::defaultSightConfig,
            minimap_smokes_.get(snapshot.duel, snapshot.tick), &minimap_blockers_);
    }
    enemy_visible_on_minimap_ = sight_tracker_.update(snapshot.tick, direct_sight);
    if (!opponent_death_age()) {
        enemy_death_minimap_latched_ = false;
        enemy_death_minimap_visible_ = false;
    } else if (!enemy_death_minimap_latched_) {
        enemy_death_minimap_latched_ = true;
        enemy_death_minimap_visible_ = enemy_visible_on_minimap_;
    }
    return fired;
}

void OnlineSession::reset_map_doors()
{
    door_audio_round_.reset();
    minimap_blockers_.fill(UINT32_MAX);
    dm_sight_.clear();
    dm_sight_tick_.reset();
    remote_audio_blocker_ = UINT32_MAX;
    wall_generation_ = 0;
    standing_walls_ = 0;
    wall_solids_.clear();
    door_collision_.reset();
    door_projectiles_.reset();
    map_doors_ = connection_.terrain ? connection_.terrain->doors : av::sim::MapDoors{};
    if (!map_doors_.empty()) {
        door_collision_.emplace(connection_.terrain->collision);
        door_projectiles_.emplace(connection_.terrain->projectiles);
        map_doors_.set_breakage_enabled(false);
        map_doors_.write_collision(*door_collision_, &*door_projectiles_);
    }
}

void OnlineSession::sync_map_doors()
{
    const auto& snapshot = client_.latest();
    const auto& walls = snapshot.deathmatchWalls;
    const auto generation = walls ? walls->generation : 0;
    const auto standing = walls ? walls->standing : 0;
    const auto changed = generation != wall_generation_ || standing != standing_walls_;
    if (changed && connection_.terrain) {
        wall_generation_ = generation;
        standing_walls_ = standing;
        wall_solids_ = walls ? av::net::deathmatch_wall_collision(*walls) : decltype(wall_solids_){};
        if (!door_collision_) {
            door_collision_.emplace(connection_.terrain->collision);
            door_projectiles_.emplace(connection_.terrain->projectiles);
        }
    }
    const bool can_break_static_doors = client_.static_door_breakage_supported();
    const bool use_door_state = !map_doors_.keeps_closed_without_breakage() || can_break_static_doors;
    bool doors_changed = map_doors_.set_breakage_enabled(use_door_state &&
        (!snapshot.doorDamage.empty() || !snapshot.extraMapDoors.empty()));
    if (use_door_state) {
        doors_changed |= map_doors_.apply_state(snapshot.mapDoors);
        doors_changed |= map_doors_.apply_extra_motion_state(snapshot.extraMapDoors);
        doors_changed |= map_doors_.apply_damage_state(snapshot.doorDamage);
    }
    if (door_collision_ && (changed || doors_changed))
        map_doors_.write_collision(*door_collision_, &*door_projectiles_, wall_solids_);
}

void OnlineSession::receive_packet(std::string_view packet, av::net::Tick tick)
{
    const auto snapshots = client_.snapshot_count();
    const auto kits = client_.kits_revision();
    client_.receive(packet, tick);
    if (client_.snapshot_count() != snapshots || client_.kits_revision() != kits)
        remember_kill_actors();
}

void OnlineSession::remember_kill_actors()
{
    const auto& snapshot = client_.latest();
    const auto seat = client_.seat();
    if (snapshot.deathmatchActive || !client_.id() || snapshot.players[seat].id != client_.id()) return;

    KillActors actors;
    actors.generation = snapshot.generation;
    actors.seat = seat;
    actors.watching = client_.watching() != 0;
    const auto& roster = client_.roster();
    for (std::size_t i = 0; i < actors.sessions.size(); ++i) {
        const bool opponent = i != seat;
        const auto session = !opponent && actors.watching ? client_.watching() : snapshot.players[i].id;
        actors.sessions[i] = session;
        actors.looks[i] = portrait_look(opponent);
        const auto row = std::ranges::find(roster, session, &av::net::ArenaRow::session);
        if (actors.looks[i].agent.empty() && row != roster.end() && row->look)
            actors.looks[i] = scoreboard_look(session);
        if (const auto name = client_.player_name(session); !name.empty()) actors.names[i] = name;
        else if (actors.watching) actors.names[i] = std::format("Player {:04X}", session & 0xffff);
        else if (!opponent) actors.names[i] = own_name_.empty() ? "Player" : own_name_;
        else {
            actors.names[i] = opponent_label();
            if (actors.names[i].empty()) actors.names[i] = "Opponent";
        }
    }
    if (!kill_actors_.empty() && kill_actors_.back().generation == actors.generation) {
        kill_actors_.back() = std::move(actors);
    } else {
        // A single receive drain can deliver a kill and then the next pod's snapshot.
        if (kill_actors_.size() == av::net::eventHistory) kill_actors_.erase(kill_actors_.begin());
        kill_actors_.push_back(std::move(actors));
    }
}

void OnlineSession::combat_feedback(DrillAudio* audio, bool streak_announcements)
{
    using namespace av::net;
    const auto& snapshot = client_.latest();
    const auto self = std::ranges::find(snapshot.players, client_.id(), &PlayerState::id);
    if (!client_.id() || self == snapshot.players.end()) return;
    const auto seat = static_cast<std::size_t>(self - snapshot.players.begin());
    const auto& roster = client_.roster();
    const auto own_row = std::ranges::find(roster, client_.id(), &ArenaRow::session);
    // Lobby matches have their own start cue.
    if (!client_.in_arena() || !connection_.ticket.empty() || client_.watching() ||
        (own_row != roster.end() && own_row->spectator) || snapshot.deathmatchActive) {
        opponent_found_ = {};
    } else {
        const bool waiting = snapshot.arenaWaiting;
        if (opponent_found_.update(waiting, !waiting && snapshot.duel && snapshot.players[1 - seat].id,
                                   seconds())) {
            announcer_.skip_start(); // The barrier cue replaces the voice line.
            if (audio) (void)audio->ui_sound("duel_start");
        }
    }
    remember_kill_actors();
    if (!material_round_start_ && !snapshot.duel) material_round_start_ = seconds();
    if (combat_generation_ != snapshot.generation) {
        if (dead_since_[0] || dead_since_[1] || scene_fade_hold_) reveal_tick_ = snapshot.tick;
        combat_generation_ = snapshot.generation;
        melee_audio_states_ = {};
        shot_holes_ = {};
        combat_participant_ = {};
        death_kill_.reset();
        dead_since_ = {};
        paused_death_tick_.reset();
        scene_fade_hold_ = false;
        kill_streak_ = 0;
        // A duel scene ends on its first kill, so duel numerals count until death. 0-0 is a new match,
        // except in the arena, where every new opponent starts at 0-0 and only bot kills are dropped.
        const bool left_practice = std::exchange(bot_practice_, snapshot.arenaWaiting && snapshot.duel) &&
            !bot_practice_;
        if (client_.in_arena() ? left_practice
                : !snapshot.duel || snapshot.duel->score == std::array<std::uint32_t, 2>{})
            round_kill_counts_.clear();
        // A streak seen from an earlier opponent may have ended against somebody else since.
        if (const auto opponent = snapshot.players[1 - seat].id)
            std::erase_if(round_kill_counts_, [&](const auto& count) {
                return count.first != client_.id() && count.first != opponent &&
                    count.first != client_.watching();
            });
        // Killfeed rows outlive the scene: each one expires on its own timer (session clock).
        last_hit_ = {};
        last_slot_change_seconds_ = seconds();
        inspect_start_.reset();
        material_inspect_start_.reset();
        melee_inspect_start_ = -1;
        replicated_abilities_ = {};
        replicated_kits_revision_.reset();
        enemy_death_minimap_latched_ = false;
        enemy_death_minimap_visible_ = false;
    }
    if (!snapshot.duel) {
        scene_fade_hold_ = false;
    } else {
        switch (snapshot.duel->phase) {
        case av::net::DuelPhase::death:
        case av::net::DuelPhase::result:
            if (snapshot.duel->nextFreeze) scene_fade_hold_ = true;
            break;
        case av::net::DuelPhase::freeze:
            if (scene_fade_hold_) {
                reveal_tick_ = snapshot.tick;
                scene_fade_hold_ = false;
            }
            break;
        case av::net::DuelPhase::complete:
            // The last scene keeps its fade until the match summary replaces the world.
            if (snapshot.duel->nextFreeze) scene_fade_hold_ = true;
            break;
        default:
            break;
        }
    }
    if (!snapshot.duel && combat_opponent_ != snapshot.players[1 - seat].id) {
        combat_opponent_ = snapshot.players[1 - seat].id;
        round_kill_counts_.erase(snapshot.players[1 - seat].id);
        if (!dead_since_[seat]) combat_participant_ = {};
    }
    if (snapshot.duel && snapshot.duel->paused && snapshot.duel->deathTick) {
        if (!paused_death_tick_) paused_death_tick_ = snapshot.tick;
    } else {
        paused_death_tick_.reset();
    }
    for (std::size_t i = 0; i < snapshot.players.size(); ++i) {
        const auto& combatant = snapshot.players[i];
        if (combatant.id && combatant.weapon.slot && combatant.weapon.health == 0) {
            if (!dead_since_[i]) {
                dead_since_[i] = snapshot.tick;
                if (i == seat && audio && !client_.watching()) {
                    audio->bank().play_agent_death(audio->mixer, portrait_look().agent, snapshot.tick);
                }
            }
        } else if (dead_since_[i]) {
            if (i == seat || snapshot.duel) reveal_tick_ = snapshot.tick;
            if (i == seat) combat_life_ended_ = *dead_since_[i];
            dead_since_[i].reset();
            if (i == seat) {
                death_kill_.reset();
                combat_participant_ = {};
            }
        }
    }
    const auto vector = [](const EventPoint& p) { return av::sim::Vec3{p[0], p[1], p[2]}; };
    using av::audio::Cue;
    auto listener = client_.predicted().movement;
    listener.view = {view_.yaw * radians, view_.pitch * radians};
    const auto pose = rules_.interpolate(listener, listener, 1);
    const auto* world = camera_world();
    if (audio) {
        audio->listen(pose);
        if (snapshot.deathmatchActive) {
            std::array<std::string_view, av::net::maxDeathmatchPlayers> seen{};
            std::size_t count = 0;
            for (const auto& row : snapshot.deathmatch) {
                if (!row.presentation || row.presentation->weapon == "melee") continue;
                const std::string_view weapon = row.presentation->weapon;
                if (std::ranges::find(std::span(seen).first(count), weapon) !=
                    std::span(seen).first(count).end()) continue;
                seen[count++] = weapon;
                audio->preload_enemy_fire(weapon);
            }
        } else for (const int slot : {0, 1}) audio->preload_enemy_fire(remote_slot_weapon(slot));
    }
    const auto positioned = [&](Cue cue, std::string_view weapon, const EventPoint& origin, std::string_view skin) {
        const auto point = vector(origin);
        auto ray_end = point;
        if (cue != Cue::enemy) ray_end.y += rules_.capsule().radius;
        const bool occluded = audio->bank().occlusion_enabled() && world &&
            !duel_visible(*world, pose.eye, ray_end);
        audio->positioned(cue, weapon, point, occluded, skin);
    };
    const auto enemy_fire = [&](std::string_view weapon, const EventPoint& origin,
                                const EventPoint& direction) {
        const auto point = vector(origin);
        const bool occluded = audio->bank().occlusion_enabled() && world &&
            !duel_visible(*world, pose.eye, point);
        audio->enemy_fire(weapon, point, vector(direction), occluded);
    };
    const auto remote_melee = [&](std::string_view skin, unsigned burst, av::sim::Vec3 point) {
        const bool occluded = audio->bank().occlusion_enabled() && world &&
            !duel_visible(*world, pose.eye, point);
        audio->remote_melee(skin, burst, point, occluded);
    };
    const auto watched_actor = client_.watching();
    if (audio && !snapshot.deathmatchActive) {
        for (std::size_t i = 0; i < snapshot.players.size(); ++i) {
            const auto& actor = snapshot.players[i];
            const auto actor_id = i == seat ? watched_actor : actor.id;
            const auto& weapon = actor.weapon;
            const auto previous = std::exchange(melee_audio_states_[i], MeleeAudioState{
                actor_id, weapon.slot == 3 ? weapon.fireAge : std::uint16_t{}, weapon.burst});
            if (!actor_id || weapon.slot != 3 || weapon.fireAge < fireAgeBias) continue;
            const auto elapsed = static_cast<Tick>(weapon.fireAge - fireAgeBias);
            if (elapsed >= effectLifetime) continue;
            // The age may stop advancing during a pause or after death.
            if (previous.actor == actor_id && previous.age >= fireAgeBias &&
                previous.age <= weapon.fireAge && previous.burst == weapon.burst) continue;
            const std::string_view skin = actor_id == watched_actor ? client_.seat_skins(i)[2] : std::string_view{};
            remote_melee(skin, weapon.burst,
                         rules_.interpolate(actor.movement, actor.movement, 1).eye);
        }
    }
    client_.take_events(tick_, incoming_events_);
    const auto& events = incoming_events_;
    const auto batch_has_head = [&](std::uint32_t shot_id, std::size_t target_seat, bool shooter_match) {
        for (const auto& candidate : events) {
            if (candidate.generation != snapshot.generation) continue;
            const auto* other = std::get_if<HitEvent>(&candidate.payload);
            if (!other || !other->damage || other->shot != shot_id) continue;
            if ((shooter_match ? other->shooter : other->victim) != target_seat) continue;
            if (other->zone == static_cast<std::uint8_t>(av::sim::HitZone::head)) return true;
        }
        return false;
    };
    const bool watching = watched_actor != 0;
    const auto watched_weapon_at_slot = [&](std::size_t actor, unsigned slot) -> std::string_view {
        if (!snapshot.duel || actor >= snapshot.players.size() ||
            snapshot.players[actor].weapon.slot != slot) return {};
        return actor == seat ? snapshot.duel->weapon : snapshot.duel->otherWeapon;
    };
    for (const auto& event : events) {
        if (snapshot.duel && event.generation == snapshot.generation && shot_diagnostics_enabled()) {
            if (const auto* hit = std::get_if<HitEvent>(&event.payload))
                log_shot("duel_shot confirmed snapshot_round={} seat={} tick={} shot={} damage={} armor={}",
                         snapshot.duel->round, hit->shooter, event.tick, hit->shot,
                         hit->damage / 100.0, hit->absorbed / 100.0);
        }
        if (event.generation != snapshot.generation && !std::holds_alternative<KillEvent>(event.payload)) continue;
        if (const auto* shot = std::get_if<ShotEvent>(&event.payload)) {
            const std::string_view sound = shot->fireSound;
            const auto* dm_actor = snapshot.deathmatchActive && shot->shooter != seat
                ? client_.deathmatch_actor_at(event.tick, shot->actorId, shot->actorLife, shot->slot)
                : nullptr;
            if (shot->slot == 3 && shot->contactOnly &&
                sound.starts_with(meleeSwingSoundPrefix)) {
                if (audio && shot->shooter != seat) {
                    const auto burst_text = sound.substr(meleeSwingSoundPrefix.size());
                    const auto end = burst_text.data() + burst_text.size();
                    unsigned burst{};
                    const auto parsed = std::from_chars(burst_text.data(), end, burst);
                    auto& heard = enemy_audio_ids_[shot->shot % enemy_audio_ids_.size()];
                    if (parsed.ec == std::errc{} && parsed.ptr == end && burst <= 255 && heard != shot->shot) {
                        heard = shot->shot;
                        const std::string_view skin = dm_actor && dm_actor->player.id == watched_actor
                            ? dm_actor->presentation->skin : std::string_view{};
                        remote_melee(skin, burst, vector(shot->origin));
                    }
                }
                continue;
            }
            // Knife swings have no bullet trail. HitEvent still drives confirmed hit feedback.
            const bool local = shot->shooter == seat;
            const bool predicted = local && !watching &&
                predicted_ids_[shot->shot % predicted_ids_.size()] == shot->shot;
            const bool has_gun_slot = shot->slot == 1 || shot->slot == 2;
            const std::string_view local_weapon = has_gun_slot ? slot_weapon(shot->slot - 1)
                                                               : std::string_view{};
            std::string_view weapon = shot->slot == 3 ? "melee" : watching
                ? watched_weapon_at_slot(shot->shooter, shot->slot) : local
                ? (local_weapon.empty() ? std::string_view(loadout_.weapon().id) : local_weapon)
                : snapshot.deathmatchActive
                    ? (dm_actor ? std::string_view(dm_actor->presentation->weapon)
                        : !sound.empty() ? sound.substr(0, sound.find('.'))
                        : loadout_rules_.weapon_in_slot("vandal", int(shot->slot) - 1))
                    : (shot->slot ? remote_slot_weapon(shot->slot - 1) : remote_start_weapon());
            const bool skinned_slot = shot->slot >= 1 && shot->slot <= 3;
            std::string_view skin = !skinned_slot ? std::string_view{}
                : (local ? std::string_view((watching ? client_.observed_skins() :
                                                       tracer_skins_)[shot->slot - 1])
                    : snapshot.deathmatchActive
                        ? (dm_actor ? std::string_view(dm_actor->presentation->skin) : std::string_view{})
                        : std::string_view(client_.remote_skins()[shot->slot - 1]));
            MeleeSwing swing;
            if (weapon == "melee" && shot->shooter < snapshot.players.size()) {
                // The replicated melee burst holds the swing until the next one starts.
                const auto burst = dm_actor ? dm_actor->player.weapon.burst :
                    snapshot.players[shot->shooter].weapon.burst;
                swing.combo = burst & 0x7fu;
                swing.heavy = (burst & 0x80u) != 0;
                if (world)
                    swing.surface = world->material_at(
                        vector(shot->impact), vector(shot->normal));
            }
            BulletWalls walls;
            if ((world || snapshot.deathmatchActive) && !weapon.empty() && weapon != "melee") {
                try {
                    const auto& rule = weapons_.weapon(weapon);
                    if (world) walls = {world, rule.penetration};
                } catch (const std::exception&) {
                    if (!snapshot.deathmatchActive) throw;
                    weapon = {};
                    skin = {};
                }
            }
            auto remote_actor = remote_agent_id;
            if (!local && snapshot.deathmatchActive) {
                remote_actor = render_agent_id(deathmatch_shot_actor(snapshot.deathmatch, *shot));
                const auto same_actor = [&](const av::net::DeathmatchPlayer& row) {
                    return render_agent_id(row.player.id) == remote_actor;
                };
                if (remote_actor && std::ranges::count_if(snapshot.deathmatch, same_actor) != 1)
                    remote_actor = 0;
            }
            shot_effects_.add_authoritative(*shot, seconds(), predicted, !local, weapon, skin, swing, walls,
                                            remote_actor, local && watching ? client_.watching() : 0);
            if (weapon == "melee") {
                const auto normal = vector(shot->normal);
                if (audio && shot->contact && glm::dot(normal, normal) > 1e-6 && world) {
                    const auto point = vector(shot->impact);
                    audio->melee_impact(point, world->material_at(point, normal), local,
                        audio->bank().occlusion_enabled() && !duel_visible(*world, pose.eye, point));
                }
                continue;
            }
            if (audio && !predicted && shot->contact && !shot->contactOnly && world) {
                const auto point = vector(shot->impact);
                const auto normal = vector(shot->normal);
                if (glm::dot(normal, normal) > 1e-6) {
                    const bool occluded = audio->bank().occlusion_enabled() &&
                        !duel_visible(*world, pose.eye, point);
                    audio->impact(point, world->material_at(point, normal),
                                  occluded);
                }
            }
            if (shot->contactOnly) {
                auto& holes = shot_holes_[shot->shot % shot_holes_.size()];
                if (holes.shot != shot->shot) holes = {shot->shot, {}};
                holes.points.push_back(shot->impact);
            }
            if (audio && (shot->shooter != seat || client_.watching()) && !shot->contactOnly) {
                auto& heard = enemy_audio_ids_[shot->shot % enemy_audio_ids_.size()];
                if (heard != shot->shot) {
                    auto fired = snapshot.deathmatchActive
                        ? std::string(sound.empty() ? weapon : sound)
                        : client_.shot_weapon(event, loadout_rules_);
                    if (fired.empty()) fired = weapon;
                    const bool bucky = fired.starts_with("bucky");
                    if (bucky && bucky_lead_.shot != shot->shot) {
                        // The rest of an alternate shot starts where the first pellet burst, so the
                        // second pellet says where. It comes at most a snapshot later.
                        bucky_lead_ = *shot;
                    } else {
                        const auto& lead = bucky ? bucky_lead_ : *shot;
                        if (bucky && (fired == "bucky.alt" || shot->origin != lead.origin)) {
                            fired = "bucky.alt";
                            enemy_fire("bucky.burst", shot->origin, lead.direction);
                        }
                        heard = shot->shot;
                        enemy_fire(fired, lead.origin, lead.direction);
                    }
                }
            }
        } else if (const auto* foley = std::get_if<FoleyEvent>(&event.payload); audio && foley) {
            if (foley->seat >= snapshot.players.size()) continue;
            const bool watched_self = watching && !snapshot.deathmatchActive && foley->seat == seat;
            if (foley->seat == seat && !watched_self) continue;

            const bool movement_cue = foley->cue == FoleyCue::jump || foley->cue == FoleyCue::land ||
                                      foley->cue == FoleyCue::footstep;
            if (movement_cue && event.generation != snapshot.generation) continue;

            const auto* meta = foley->meta ? &*foley->meta : nullptr;
            const auto duel_actor = watched_self ? watched_actor : snapshot.players[foley->seat].id;
            const av::net::DeathmatchPlayer* dm_actor = nullptr;
            if (meta && meta->actorId) {
                if (snapshot.deathmatchActive) {
                    if (meta->actorId == client_.id()) continue;
                    const auto it = std::ranges::find(snapshot.deathmatch, meta->actorId,
                        [](const av::net::DeathmatchPlayer& row) { return row.player.id; });
                    if (it == snapshot.deathmatch.end() || (meta->life && meta->life != it->life)) continue;
                    dm_actor = &*it;
                } else if (meta->actorId != duel_actor ||
                           (meta->life && snapshot.duel && meta->life != snapshot.duel->round)) {
                    continue;
                }
            }

            const auto& kit = replicated_abilities_[foley->seat].state;
            if (movement_cue && !meta && !snapshot.deathmatchActive && kit.enabled &&
                kit.agent == av::sim::AgentId::neon && kit.highGear) continue;

            constexpr std::array cues{Cue::jump, Cue::land, Cue::reload, Cue::equip, Cue::step};
            const auto cue = cues[static_cast<unsigned>(foley->cue)];
            const auto slot = dm_actor ? dm_actor->player.weapon.slot : snapshot.players[foley->seat].weapon.slot;
            const auto weapon = !foley->weapon.empty() ? std::string_view(foley->weapon)
                : snapshot.deathmatchActive
                    ? (dm_actor && dm_actor->presentation
                        ? std::string_view(dm_actor->presentation->weapon)
                        : loadout_rules_.weapon_in_slot("vandal", int(slot) - 1))
                    : watching ? watched_weapon_at_slot(foley->seat, slot)
                    : slot ? remote_slot_weapon(int(slot) - 1) : remote_start_weapon();

            if (!movement_cue) {
                std::string_view skin;
                if (dm_actor && dm_actor->player.id == watched_actor && !weapon.empty()) {
                    const auto event_slot = static_cast<std::uint8_t>(loadout_rules_.slot_for(weapon) + 1);
                    if (const auto* source = client_.deathmatch_actor_at(event.tick, meta->actorId, meta->life, event_slot);
                        source && source->presentation->weapon == weapon)
                        skin = source->presentation->skin;
                } else if (watched_self && slot >= 1 && slot <= 3 &&
                           weapon == watched_weapon_at_slot(foley->seat, slot)) {
                    skin = client_.seat_skins(foley->seat)[slot - 1];
                }
                if (watched_self) audio->local_cue(cue, weapon, skin);
                else positioned(cue, weapon, foley->position, skin);
                continue;
            }

            StepGait gait = cue == Cue::jump ? StepGait::jump
                : cue == Cue::land ? StepGait::land : StepGait::run;
            if (meta) {
                switch (meta->gait) {
                case av::net::FoleyGait::walk: gait = StepGait::walk; break;
                case av::net::FoleyGait::run: gait = StepGait::run; break;
                case av::net::FoleyGait::crouch_walk: gait = StepGait::crouch_walk; break;
                case av::net::FoleyGait::jump: gait = StepGait::jump; break;
                case av::net::FoleyGait::land: gait = StepGait::land; break;
                case av::net::FoleyGait::unknown: break;
                }
            }
            if (!watched_self && (gait == StepGait::walk || gait == StepGait::crouch_walk)) continue;

            const auto point = vector(foley->position);
            if (!watched_self && glm::distance(point, listener.position) > av::net::footstepRangeMeters) continue;

            const av::StepSurface surface =
                meta && meta->surface != av::unknown_step_surface ? meta->surface
                : (connection_.terrain ? connection_.terrain->collision.step_surface(point)
                                       : av::unknown_step_surface);
            const auto actor_id = dm_actor ? dm_actor->player.id : snapshot.deathmatchActive ? 0 : duel_actor;
            const std::string_view agent_id = meta && !meta->agentId.empty()
                ? std::string_view(meta->agentId)
                : (dm_actor && dm_actor->bot) ? std::string_view("bot")
                : snapshot.deathmatchActive
                    ? (dm_actor && dm_actor->presentation && av::net::parse_duel_look(dm_actor->presentation->model)
                        ? std::string_view(dm_actor->presentation->model).substr(6) : std::string_view{})
                    : duel_body_look(!watched_self);
            const auto event_seq = meta && meta->eventSeq ? meta->eventSeq : event.id;
            const AudioViewpoint viewpoint = watched_self ? AudioViewpoint::spectator_1p
                : (dm_actor && dm_actor->bot) ? AudioViewpoint::third_person_bot
                : AudioViewpoint::third_person_enemy;
            auto ray_end = point;
            ray_end.y += rules_.capsule().radius;
            const bool known_state = meta && meta->gait != av::net::FoleyGait::unknown &&
                                     !meta->agentId.empty() && meta->surface != av::unknown_step_surface;
            const bool authored = !watched_self && known_state &&
                                  audio->bank().has_authored_footstep(agent_id, viewpoint, gait, surface);
            const bool occlusion_known = !watched_self && world && (authored || audio->bank().occlusion_enabled());
            const bool occluded = occlusion_known && !duel_visible(*world, pose.eye, ray_end);
            if (occlusion_known && audio->bank().occlusion_enabled()) {
                audio->measure_footstep_path(actor_id, snapshot.tick, pose.eye, ray_end, occluded,
                    [&](auto from, auto to) { return !duel_visible(*world, from, to); });
            }
            audio->positioned_step(cue, point, surface, occluded,
                                   agent_id, viewpoint, actor_id, event_seq, gait,
                                   known_state ? av::FootstepState::normal : av::FootstepState::unknown,
                                   occlusion_known);
        } else if (const auto* hit = std::get_if<HitEvent>(&event.payload);
                   hit && hit->damage && event.generation == snapshot.generation &&
                   event.tick > combat_life_ended_) {
            if (pvp_mode() && hit->shooter < pvp_stats_.size() && hit->victim < pvp_stats_.size()) {
                auto& stats = pvp_stats_[hit->shooter];
                ++stats.hits;
                if (hit->zone == static_cast<std::uint8_t>(av::sim::HitZone::head)) ++stats.headshots;
            }
            combat_participant_.record(hit->shooter == seat, static_cast<av::sim::HitZone>(hit->zone),
                                       hit->damage / 100.0);
            if (hit->victim < last_hit_.size()) {
                last_hit_[hit->victim] = LastHit{
                    hit->shot, hit->origin, hit->point, hit->anchor ? hit->anchor->player : 0};
            }
            if (hit->victim == seat) {
                if (!(tag_active_ && tag_event_pending_)) {
                    hit_roll_.on_tag_hit();
                }
                tag_event_pending_ = false;
                shot_effects_.damage_from(vector(hit->origin), seconds());
                const bool victim_head = hit->zone == static_cast<std::uint8_t>(av::sim::HitZone::head) ||
                    batch_has_head(hit->shot, seat, false);
                const auto shooter_slot = hit->shooter < snapshot.players.size() ? snapshot.players[hit->shooter].weapon.slot : 0;
                const auto shooter_weapon = !hit->weapon.empty() ? std::string_view(hit->weapon)
                    : watching ? watched_weapon_at_slot(hit->shooter, shooter_slot)
                    : shooter_slot ? remote_slot_weapon(int(shooter_slot) - 1) : remote_start_weapon();
                hit_roll_.on_hit(shooter_weapon, hit->zone == static_cast<std::uint8_t>(av::sim::HitZone::head),
                                 hit_roll_.next_phase());
                if (audio && (victim_audio_shot_ != hit->shot || (victim_head && !victim_audio_head_))) {
                    audio->take_hit(victim_head);
                    victim_audio_shot_ = hit->shot;
                    victim_audio_head_ = victim_head;
                }
            } else if (hit->shooter == seat) {
                const auto zone = hit->zone <= static_cast<std::uint8_t>(av::sim::HitZone::legs)
                    ? static_cast<av::sim::HitZone>(hit->zone)
                    : av::sim::HitZone::body;
                const bool head = zone == av::sim::HitZone::head;
                const bool audio_head = head || batch_has_head(hit->shot, seat, true);
                const auto point = vector(hit->point);
                const auto origin = vector(hit->origin);
                const auto delta = point - origin;
                const std::optional<av::sim::Vec3> dir = glm::dot(delta, delta) > 1e-9
                    ? std::optional<av::sim::Vec3>(glm::normalize(delta))
                    : std::nullopt;
                confirmed_hit_until_ = seconds() + .16;
                std::optional<ConfirmedHitAttachment> attachment;
                std::optional<HitAnchorMetadata> exact;
                const bool valid_anchor = hit->anchor && snapshot.duel && valid_hit_anchor(*hit->anchor) &&
                    hit->anchor->mapGeneration == snapshot.duel->mapGeneration;
                if (snapshot.duel && !snapshot.deathmatchActive && !client_.watching() &&
                    !snapshot.duel->paused && snapshot.duel->phase == DuelPhase::fight &&
                    snapshot.duel->round && hit->victim == 1 - seat &&
                    snapshot.players[hit->victim].id && snapshot.players[hit->victim].weapon.health &&
                    !dead_since_[hit->victim] &&
                    current_hit_round(snapshot.tick, snapshot.duel->roundClock, event.tick)) {
                    const auto player = snapshot.players[hit->victim].id;
                    const auto life = snapshot.duel->round;
                    // Legacy events may use the conservative zone approximation.
                    // A supplied identity that does not match never attaches.
                    if (!hit->anchor || (valid_anchor && hit->anchor->player == player &&
                                         hit->anchor->life == life)) {
                        attachment = ConfirmedHitAttachment{remote_agent_id, player, snapshot.generation,
                            life, snapshot.duel->mapGeneration};
                        if (valid_anchor) exact = hit->anchor;
                    }
                } else if (snapshot.deathmatchActive && valid_anchor && hit->victim != seat) {
                    // Deathmatch relative seat numbers alone are ambiguous.
                    // The negotiated victim identity and life resolve the exact
                    // current roster player; never guess from nearest opponent.
                    const auto victim = std::ranges::find(snapshot.deathmatch, hit->anchor->player,
                        [](const DeathmatchPlayer& row) { return row.player.id; });
                    if (victim != snapshot.deathmatch.end() && victim->life == hit->anchor->life &&
                        victim->player.weapon.health) {
                        const auto actor = render_agent_id(victim->player.id);
                        const auto same_actor = [actor](const DeathmatchPlayer& row) {
                            return render_agent_id(row.player.id) == actor;
                        };
                        if (actor && std::ranges::count_if(snapshot.deathmatch, same_actor) == 1) {
                            attachment = ConfirmedHitAttachment{actor, victim->player.id, snapshot.generation,
                                victim->life, snapshot.duel->mapGeneration};
                            exact = hit->anchor;
                        }
                    }
                }
                // The historical authoritative world point remains the fallback.
                shot_effects_.confirm_hit(point, zone, dir, true, seconds(),
                    attachment ? attachment->actor : 0, attachment, exact);
                if (audio && (hit_audio_shot_ != hit->shot || (audio_head && !hit_audio_head_)) &&
                    (!world || duel_visible(*world, origin, point))) {
                    audio->confirm_hit(weapon(), audio_head);
                    hit_audio_shot_ = hit->shot;
                    hit_audio_head_ = audio_head;
                }
            }
        } else if (const auto* kill = std::get_if<KillEvent>(&event.payload)) {
            if (pvp_mode() && kill->killer < pvp_stats_.size() && kill->victim < pvp_stats_.size() &&
                kill->killer != kill->victim) {
                ++pvp_stats_[kill->victim].deaths;
                if (!kill->weapon.empty()) ++pvp_stats_[kill->killer].kills;
            }
            const auto* dm = kill->deathmatch ? &*kill->deathmatch : nullptr;
            const auto context = std::ranges::find(kill_actors_, event.generation, &KillActors::generation);
            const auto* actors = context == kill_actors_.end() ? nullptr : &*context;
            if (!dm && !snapshot.deathmatchActive && !actors) continue;
            const auto event_seat = !dm && actors ? actors->seat : seat;
            const bool own_kill = dm ? dm->killer == client_.id() : kill->killer == event_seat;
            const bool own_death = dm ? dm->victim == client_.id() : kill->victim == event_seat;
            const bool current_scene = event.generation == snapshot.generation;
            if (current_scene) {
                if ((!dm || own_death) && dead_since_[kill->victim]) dead_since_[kill->victim] = event.tick;
                if (own_death && dead_since_[seat]) death_kill_ = *kill;
            }
            // Duel scenes reset the banner, but the killfeed counts across scenes until death.
            const auto count = note_kill(*kill, event_seat, actors);
            const bool local_view = !client_.watching() && (!actors || !actors->watching);
            if (local_view && own_kill && !kill->weapon.empty()) {
                if (current_scene && !snapshot.deathmatchActive && !own_death && event.tick > combat_life_ended_)
                    combat_participant_.eliminated = true;
                const auto streak = current_scene ? ++kill_streak_ : 1u;
                auto victim_agent = count ? killfeed_.back().victim_agent
                    : dm ? deathmatch_actor_look(dm->victimModel).agent
                    : actors ? actors->looks[kill->victim].agent : portrait_look(!own_death).agent;
                kills_.push_back({seconds(), kill->headshot, std::min(streak, 5u), kill->skin, std::move(victim_agent)});
                if (audio) audio->confirm_kill(kill->weapon, kill->skin, streak, kill->headshot);
            }
            if (own_death && current_scene) kill_streak_ = 0;
            if (audio && count && local_view && own_kill && !bot_practice_)
                announcer_.kill(mode(), snapshot.deathmatchActive ? kill_streak_ : count,
                                streak_announcements, *audio);
        }
    }
    incoming_events_.clear(); // retain capacity, release consumed payload strings
    if (audio) {
        const auto remote_seat = 1 - seat;
        const auto& remote = snapshot.players[remote_seat];
        if (remote.id != 0) {
            auto& remote_ability = replicated_abilities_[remote_seat];
            const bool remote_dead = (remote.weapon.slot && remote.weapon.health == 0) ||
                dead_since_[remote_seat].has_value();
            const auto ray_end = remote.movement.position +
                av::sim::Vec3{0, rules_.capsule().radius, 0};
            const bool occluded = audio->bank().occlusion_enabled() && world &&
                !duel_visible(*world, pose.eye, ray_end, &remote_audio_blocker_);
            if (remote_dead) {
                auto state = remote_ability.state;
                auto view = remote_ability.view;
                state.enabled = false;
                view.sprinting = view.sliding = false;
                audio->remote_ability_step(remote.id, state, view, {}, snapshot.tick,
                                           remote.movement, false, false, remote_ability.pellets, occluded);
            } else {
                // The audio consumer takes const references. Avoid copying the
                // full ability objects (including dynamic vectors) on live frames.
                audio->remote_ability_step(remote.id, remote_ability.state, remote_ability.view,
                    remote_ability.events, snapshot.tick, remote.movement,
                    remote_ability.shot, remote_ability.alternate, remote_ability.pellets, occluded);
            }
            remote_ability.events.clear();
            remote_ability.shot = remote_ability.alternate = false;
        }
        if (snapshot.deathmatchActive && snapshot.duel) {
            const auto& state = *snapshot.duel;
            const bool opening = !dm_life_ || dm_map_ != state.mapGeneration;
            if (state.phase == av::net::DuelPhase::fight && (opening || dm_life_ != state.round)) {
                if (opening) audio->announcer("first_scene");
                audio->spawn();
                dm_map_ = state.mapGeneration;
                dm_life_ = state.round;
            }
            // Actor 0 is you; player ids start above it.
            audio->spawn_protection(0, {}, snapshot.protectedSpawn);
            std::erase_if(dm_lives_, [&](const auto& pair) {
                return std::ranges::none_of(snapshot.deathmatch, [&](const auto& row) { return row.player.id == pair.first; });
            });
            for (const auto& row : snapshot.deathmatch) {
                const auto origin = row.player.movement.position + av::sim::Vec3{0, pose.eye.y - pose.feet.y, 0};
                audio->spawn_protection(row.player.id, origin, row.protectedSpawn);
                if (!row.player.weapon.health) continue;
                auto& life = dm_lives_[row.player.id];
                if (std::exchange(life, row.life) == row.life || opening) continue;
                audio->spawn(origin);
            }
        } else {
            round_audio(*audio, snapshot);
        }
    }
}

void OnlineSession::round_audio(DrillAudio& audio, const av::net::Snapshot& snapshot)
{
    using av::audio::Cue;
    using av::net::DuelPhase;
    if (mode() == "practice" || !snapshot.duel || !snapshot.duel->round) return;
    const auto& duel = *snapshot.duel;
    if (audio_generation_ != snapshot.generation) {
        audio_generation_ = snapshot.generation;
        countdown_second_.reset();
        fight_cue_played_ = result_cue_played_ = false;
        scene_smoke_form_.fill(0);
        scene_smoke_round_ = 0;
    }
    if (duel.round != scene_smoke_round_) {
        scene_smoke_round_ = duel.round;
        scene_smoke_form_.fill(0);
    }
    for (std::size_t i = 0; i < duel.smokes.size() && i < scene_smoke_form_.size(); ++i) {
        const auto& smoke = duel.smokes[i];
        if (smoke.agent == av::net::smoke_agent_index("jett")) continue;
        if (scene_smoke_form_[i] == smoke.form) continue;
        scene_smoke_form_[i] = smoke.form;
        const auto* kind = smoke_table_.find(smoke.agent);
        if (!kind) continue;
        const double age = (static_cast<double>(snapshot.tick) - smoke.form) * av::sim::tick_seconds;
        if (age < 0 || age >= kind->duration + kind->contract) continue;
        audio.scene_smoke({smoke.position[0] / 1000.0, smoke.position[1] / 1000.0,
                           smoke.position[2] / 1000.0}, age);
    }
    std::array<DrillAudio::CloudZone, 3> clouds{};
    std::size_t standing = 0;
    for (const auto& smoke : duel.smokes) {
        if (smoke.agent != av::net::smoke_agent_index("jett") || smoke.form > snapshot.tick
            || standing == clouds.size()) continue;
        const auto* kind = smoke_table_.find(smoke.agent);
        const double age = (snapshot.tick - smoke.form) * av::sim::tick_seconds;
        if (!kind || age >= kind->duration + kind->contract) continue;
        clouds[standing++] = {{smoke.position[0] / 1000.0, smoke.position[1] / 1000.0,
                               smoke.position[2] / 1000.0}, smoke.form};
    }
    audio.cloud_zones(clouds, static_cast<std::int64_t>(snapshot.tick));
    if (duel.phase == DuelPhase::freeze && duel.deadline > snapshot.tick) {
        const auto second = (duel.deadline - snapshot.tick - 1) / av::net::tickRate + 1;
        if (countdown_second_ != second) {
            countdown_second_ = second;
            audio.round_cue(Cue::countdown);
        }
    }
    if (duel.phase == DuelPhase::fight && !std::exchange(fight_cue_played_, true)) {
        audio.round_cue(Cue::fight);
    }
    if (!client_.watching() && duel.result.round == duel.round && duel.result.winner &&
        !std::exchange(result_cue_played_, true)) {
        audio.round_cue(duel.result.winner == duel.slot + 1 ? Cue::win : Cue::loss);
    }
    if (!client_.watching()) announcer_.update(snapshot, audio);
}

void OnlineSession::select_agent(av::sim::AgentId agent)
{
    connection_.server_agent.clear();
    pending_agent_selection_ = agent;
    next_server_agent_request_ = 0;
    agent_selection_expires_ = tick_ + 2 * av::net::tickRate;
}

void OnlineSession::select_practice_agent(std::string_view id)
{
    if (mode() == "practice") select_match_agent(id);
}

std::uint8_t OnlineSession::match_agent_picker_mask() const
{
    const auto& duel = client_.latest().duel;
    if (client_.status() != av::net::Client::Status::connected || client_.watching() ||
        (duel && duel->phase == av::net::DuelPhase::loading)) return 0;
    if (mode() == "practice")
        return allowed_agents() ? static_cast<std::uint8_t>(allowed_agents() | 1u) : 0;
    if (client_.in_arena() && allowed_agents()) return allowed_agents();
    if (mode() == "duels" && allowed_agents()) {
        // Some server-created Duels assign a fixed kit to each seat.
        return static_cast<std::uint8_t>(1u << static_cast<unsigned>(selected_agent()));
    }
    return client_.in_arena() || mode() == "arena" || mode() == "duelpool" ||
        mode() == "duels" || mode() == "deathmatch" ? 0xff : 0;
}

std::string_view OnlineSession::match_agent_choice() const
{
    if (pending_agent_selection_ && *pending_agent_selection_ != av::sim::AgentId::none)
        return av::sim::agent_name(*pending_agent_selection_);
    if (pending_agent_selection_ && !agent_look_.empty()) return agent_look_;
    if (selected_agent() != av::sim::AgentId::none) return av::sim::agent_name(selected_agent());
    return duel_body_look();
}

void OnlineSession::select_match_agent(std::string_view id)
{
    const auto entry = std::ranges::find(duel_agents, id, &DuelAgentInfo::id);
    if (entry == duel_agents.end()) return;
    const auto agent = av::sim::agent_from_string(id);
    if (!(match_agent_picker_mask() & (1u << static_cast<unsigned>(agent)))) return;
    if (mode() == "practice" || (client_.in_arena() && allowed_agents())) {
        if (mode() == "practice") agent_look_ = entry->id;
        select_agent(agent);
    } else if (!allowed_agents()) {
        agent_look_ = entry->id;
        set_duel_look(id, duel_own_color_);
    }
}

bool OnlineSession::waiting_to_buy() const
{
    const auto& snapshot = client_.latest();
    if (!client_.snapshot_count() || client_.status() != av::net::Client::Status::connected ||
        snapshot.deathmatchActive || client_.watching()) return false;
    if (snapshot.duel) return snapshot.duel->phase == av::net::DuelPhase::waiting;
    if (!client_.in_arena() || !snapshot.arenaWaiting) return false;
    const auto& roster = client_.roster();
    const auto self = std::ranges::find(roster, client_.id(), &av::net::ArenaRow::session);
    return self == roster.end() || !self->spectator;
}

void OnlineSession::buy_weapon(std::string_view weapon)
{
    if (!waiting_to_buy()) {
        if (can_buy()) {
            if (av::sim::buy_is_gun(weapon)) note_arena_activity();
            waiting_purchase_.clear();
            client_.buy_weapon(weapon);
        }
        return;
    }
    if (!av::sim::buy_is_gun(weapon)) return;
    note_arena_activity();
    waiting_purchase_ = weapon;
    weapon_history_ = {};
    desired_slot_.reset();
    loadout_.reset(weapon);
    gun_ = previous_gun_ = loadout_.gun();
    ++swaps_;
}

void OnlineSession::note_range_activity(const av::InputSample& sample, const PlayerSettings& player)
{
    if (sample.dx || sample.dy || sample.wheel || std::ranges::any_of(sample.events, [](const auto& event) {
            return event.kind == av::InputEvent::Kind::motion && (event.dx || event.dy);
        })) {
        note_arena_activity();
        return;
    }
    constexpr std::array actions{"moveForward", "moveBack", "moveLeft", "moveRight", "jump", "crouch",
        "walk", "fire", "ads", "adsZoom2", "reload", "equipPrimary", "equipSecondary", "equipMelee",
        "equipLast", "ability1", "ability2", "ability3", "ultimate"};
    if (std::ranges::any_of(sample.edges, [&](const auto& edge) {
            return edge.key && std::ranges::any_of(actions, [&](const char* action) {
                const auto binding = player.binds.find(action);
                return binding != player.binds.end() && std::ranges::any_of(*binding, [&](const auto& key) {
                    return key == edge.key;
                });
            });
        })) note_arena_activity();
}

bool OnlineSession::has_waiting_range(std::string_view mode)
{
    return mode == "duels" || mode == "arena" || mode == "duelpool";
}

OnlineSession::WaitingRangeView OnlineSession::waiting_range_view(bool prepared) const
{
    const auto& snapshot = client_.latest();
    if (!has_waiting_range(mode()) || !client_.snapshot_count()
        || client_.status() != av::net::Client::Status::connected || !snapshot.arenaWaiting
        || snapshot.duel || snapshot.deathmatchActive || client_.watching()
        || (waiting_range_roam_ && !client_.arena_afk(client_.id())))
        return WaitingRangeView::match;

    const auto& roster = client_.roster();
    const auto self = std::ranges::find(roster, client_.id(), &av::net::ArenaRow::session);
    if (self == roster.end()) return WaitingRangeView::loading;
    if (self->spectator) return WaitingRangeView::match;
    return prepared ? WaitingRangeView::range : WaitingRangeView::loading;
}

void OnlineSession::arena_choice(av::net::ArenaChoice choice, std::uint64_t target)
{
    const auto packet = client_.arena_choice(choice, target);
    if (socket_ && !packet.empty()) {
        if (choice == av::net::ArenaChoice::watch || choice == av::net::ArenaChoice::spectate)
            opponent_found_ = {};
        if (choice == av::net::ArenaChoice::roam || choice == av::net::ArenaChoice::practice)
            waiting_range_roam_ = choice == av::net::ArenaChoice::roam;
        if (choice == av::net::ArenaChoice::play) waiting_range_roam_ = false;
        // A retry after a decline would send a fresh invitation.
        if (choice == av::net::ArenaChoice::challenge || choice == av::net::ArenaChoice::accept
            || choice == av::net::ArenaChoice::unpair)
            pending_choice_.reset();
        else if (choice != av::net::ArenaChoice::rtv)
            pending_choice_ = PendingArenaChoice{choice, target, client_.latest().generation, tick_};
        (void)socket_->send(connection_.server, packet);
    }
}

void OnlineSession::set_view_angles(double yaw, double pitch)
{
    view_.yaw = yaw;
    view_.pitch = pitch;
    last_spring_yaw_ = view_.yaw;
    last_spring_pitch_ = view_.pitch;
}

av::MapCamera OnlineSession::camera(double fov) const
{
    return camera(fov, alpha());
}

std::optional<av::net::ObservedView> OnlineSession::observed_presentation(double a) const
{
    return client_.observed_view(static_cast<std::uint16_t>(std::clamp(a * 65536., 0., 65535.)));
}

const av::sim::WeaponDefinition* OnlineSession::observed_weapon(const av::net::ObservedSample& sample) const
{
    if (sample.duel.weapon.empty() || !sample.player.weapon.slot || sample.player.weapon.slot > 3)
        return nullptr;
    try {
        return &weapons_.weapon(sample.duel.weapon);
    } catch (const std::invalid_argument&) {
        return nullptr;
    }
}

std::string OnlineSession::observed_slot_weapon(int slot, double a) const
{
    const auto view = observed_presentation(a);
    if (!view) return {};
    const auto& state = observed_presentation::sample(*view);
    const auto* weapon = observed_weapon(state);
    return weapon && state.player.weapon.slot == slot + 1 ? weapon->id : std::string{};
}

av::sim::MovementPose OnlineSession::render_pose(double a) const
{
    const double interp = std::clamp(a, 0.0, 1.0);
    if (client_.watching()) {
        if (const auto view = observed_presentation(a)) {
            const auto& state = observed_presentation::sample(*view);
            if (!view->older.player.weapon.health || !view->newer.player.weapon.health)
                return rules_.interpolate(state.player.movement, state.player.movement, 0.);
            return rules_.interpolate(view->older.player.movement, view->newer.player.movement, view->fraction);
        }
        return {};
    }
    auto state = client_.predicted().movement;
    const auto feet = client_.local_pose();
    auto previous = previous_movement_;
    previous.position += av::sim::Vec3{feet.x, feet.y, feet.z} - state.position;
    // The shot can predict ahead while the camera still interpolates the preceding movement tick.
    if (previous_before_borrow_ && ticks_.alpha() < 0) {
        auto before = *previous_before_borrow_;
        before.position += av::sim::Vec3{feet.x, feet.y, feet.z} - state.position;
        return rules_.interpolate(before, previous, 1 + ticks_.alpha());
    }
    state.position = {feet.x, feet.y, feet.z};
    return rules_.interpolate(previous, state, interp);
}

av::MapCamera OnlineSession::camera(double fov, double a) const
{
    const double interp = std::clamp(a, 0.0, 1.0);
    const auto pose = render_pose(interp);
    const auto eye = pose.eye;
    if (client_.watching()) {
        av::sim::ViewAngles recoil{};
        double zoom_scale = 1.;
        if (const auto view = observed_presentation(a)) {
            recoil = observed_presentation::camera_recoil(*view);
            if (observed_presentation::sample(*view).player.weapon.health)
                zoom_scale = weapon_view(a).zoom_scale;
        }
        return {{float(eye.x), float(eye.y), float(eye.z)}, float(pose.view.yaw + recoil.yaw),
                float(pose.view.pitch + recoil.pitch), float(zoomed_world_fov(fov, zoom_scale))};
    }
    const double cam_yaw = std::lerp(previous_gun_.cameraRecoil.yaw, gun_.cameraRecoil.yaw, interp);
    const double cam_pitch = std::lerp(previous_gun_.cameraRecoil.pitch, gun_.cameraRecoil.pitch, interp);
    const auto zoom_fov = zoomed_world_fov(fov,
        av::sim::weapon_zoom_fov_scale(previous_gun_, gun_, loadout_.weapon(), interp));
    const auto shake = land_shake_.sample();
    const auto roll = hit_roll_.sample();
    return {{float(eye.x), float(eye.y) + shake.eye_y_m, float(eye.z)},
            float(std::remainder(view_.yaw * radians + cam_yaw + roll.yaw_rad, 2 * std::numbers::pi)),
            float(view_.pitch * radians + cam_pitch) + roll.pitch_rad, float(zoom_fov), shake.roll_rad + roll.roll_rad};
}

av::ViewmodelInput OnlineSession::weapon_view() const
{
    return weapon_view(alpha());
}

std::string_view OnlineSession::duel_body_look(bool opponent) const
{
    using av::sim::AgentId;
    if (!opponent && client_.watching()) {
        if (const auto id = client_.kits().seats[client_.seat()].agent; id != AgentId::none)
            return av::sim::agent_name(id);
        if (client_.observed_appearance_valid()) {
            const auto& model = client_.observed_skins()[av::net::playerModelSlot];
            if (av::net::is_player_model(model)) return "tung";
            if (const auto look = av::net::parse_duel_look(model)) {
                const auto entry = std::ranges::find_if(duel_agents, [&](const DuelAgentInfo& item) {
                    return look->agent == item.id;
                });
                if (entry != duel_agents.end()) return entry->id;
            }
        }
        return "vulcan";
    }
    const auto& snapshot = client_.latest();
    const bool own_selection = !opponent && !client_.watching();
    const bool waiting = waiting_for_opponent();
    const auto selected = own_selection ? selected_agent() : AgentId::none;
    const auto pending = own_selection && !connection_.server_agent.empty()
        ? av::sim::agent_from_string(connection_.server_agent) : AgentId::none;
    if (own_selection && selected == AgentId::none && pending == AgentId::none && !agent_look_.empty())
        return agent_look_;
    if (waiting && pending != AgentId::none) return av::sim::agent_name(pending);
    if (waiting && selected != AgentId::none) return av::sim::agent_name(selected);
    const auto actor = snapshot.players[client_.seat() ^ static_cast<unsigned>(opponent)].id;
    const auto id = client_.watching() ? agent(opponent) : client_.appearance_agent(actor);
    if (id != AgentId::none)
        return av::sim::agent_name(id);
    if (selected != AgentId::none) return av::sim::agent_name(selected);
    if (pending != AgentId::none) return av::sim::agent_name(pending);
    if (client_.watching() && force_default_model()) return "vulcan";
    if (opponent) {
        const auto& model = client_.remote_skins()[av::net::playerModelSlot];
        if (!force_default_model() && av::net::is_player_model(model)) return "tung";
        if (const auto look = av::net::parse_duel_look(model)) {
            const auto entry = std::ranges::find_if(duel_agents, [&](const DuelAgentInfo& item) {
                return look->agent == item.id;
            });
            if (entry != duel_agents.end()) return entry->id;
        }
        if (force_default_model()) return "vulcan";
    }
    return opponent ? std::string_view(*duel_enemy_agent_) : std::string_view(*duel_own_agent_);
}

// The count a gun carries: its owner's match kills in Deathmatch, else kills since the owner last died.
std::uint32_t OnlineSession::gun_kill_count(std::uint64_t owner) const
{
    const auto& latest = client_.latest();
    if (latest.deathmatchActive) {
        for (const auto& row : latest.deathmatch)
            if (row.player.id == owner) return row.kills;
        return latest.duel && owner == client_.id() ? latest.duel->score[0] : 0;
    }
    const auto found = round_kill_counts_.find(owner);
    return found == round_kill_counts_.end() ? 0 : found->second;
}

av::ViewmodelInput OnlineSession::weapon_view(double a) const
{
    if (client_.watching()) {
        av::ViewmodelInput model;
        model.arms_agent = duel_body_look();
        model.kayo_arms_enabled = model.arms_agent == "vulcan";
        model.tint_enabled = false;
        model.gun_kill_count = gun_kill_count(client_.watching());
        if (model.kayo_arms_enabled && client_.observed_appearance_valid()) {
            if (const auto look = av::net::parse_duel_look(client_.observed_skins()[av::net::playerModelSlot]);
                look && look->agent == model.arms_agent) {
                model.tint_enabled = true;
                model.team_tint = look->color;
            }
        }
        const auto view = observed_presentation(a);
        if (!view) return model;
        const auto& state = observed_presentation::sample(*view);
        const auto* definition = observed_weapon(state);
        if (!definition) return model;
        const auto& weapon = state.player.weapon;
        const auto& movement = state.player.movement;
        const auto elapsed = observed_presentation::elapsed(*view);
        const auto render_tick = observed_presentation::tick(*view);
        const auto blend = observed_presentation::same_weapon(*view) ? view->fraction : 0.;
        const auto pose = render_pose(a);
        const auto& from = view->older.player.movement.velocity;
        const auto& to = view->newer.player.movement.velocity;
        const auto velocity = from + (to - from) * view->fraction;
        model.seconds = static_cast<float>((state.duel.roundClock + elapsed) * av::sim::tick_seconds);
        const auto recoil = observed_presentation::camera_recoil(*view);
        model.cam_recoil_yaw = static_cast<float>(-recoil.yaw / radians);
        model.cam_recoil_pitch = static_cast<float>(recoil.pitch / radians);
        model.cam_follow_yaw = static_cast<float>(definition->camFollowYaw);
        model.cam_follow_pitch = static_cast<float>(definition->camFollowPitch);
        if (state.pose) {
            model.seconds = model.equip_seconds = float((state.pose->equipTicks + elapsed) * av::sim::tick_seconds);
            if (const auto& input = state.pose->input) {
                model.left_handed = input->leftHanded;
                if (input->slot == weapon.slot && input->inspectTicks)
                    model.inspect_seconds = float((*input->inspectTicks + elapsed) * av::sim::tick_seconds);
            }
        } else if (weapon.equip) {
            model.equip_seconds = float(std::max(0., weapon_equip_seconds(weapon.slot, definition->id) -
                (weapon.equip - elapsed) * av::sim::tick_seconds));
        }
        av::sim::WeaponState zoom;
        if (observed_presentation::same_weapon(*view)) {
            const auto& old = view->older.player.weapon;
            av::sim::restore_weapon_zoom(zoom, *definition, old.zoom, old.ads / 65535., true);
        }
        const double ads = view->fraction >= 1. ? weapon.ads / 65535.
            : std::lerp(double(weapon.ads), double(view->newer.player.weapon.ads), blend) / 65535.;
        av::sim::restore_weapon_zoom(zoom, *definition, weapon.zoom, ads, true);
        model.ads = float(ads);
        model.zoom_scale = float(zoom.zoomFovScale);
        model.zoomable = !definition->levels.empty();
        if (model.ads > 0.f && model.zoomable) {
            const auto level = std::max(0, zoom.zoomLevel - 1);
            const auto fov = definition->levels[level].viewmodelFovDegrees;
            if (fov > 0.) model.fov_horizontal = std::lerp(model.fov_horizontal, float(fov), model.ads);
        }
        model.is_melee = weapon.slot == 3;
        model.native_graph_frame = !model.is_melee;
        model.run_speed = float(definition->runSpeed);
        // Weapon snapshots use the simulation's walk/run/air/crouch stance order.
        constexpr int walk_stance = 0, crouch_stance = 3;
        model.moving = av::vm::movement_alpha(float(std::hypot(velocity.x, velocity.z)),
            model.run_speed, weapon.stance == crouch_stance, weapon.stance == walk_stance,
            float(av::sim::weapon_movement_ratio(zoom, *definition)));
        const auto fwd = av::map_forward(float(pose.view.yaw), 0.f);
        const auto right = av::map_forward(float(pose.view.yaw - std::numbers::pi / 2.), 0.f);
        model.forward_speed = float(velocity.x * fwd[0] + velocity.z * fwd[2]);
        model.right_speed = float(velocity.x * right[0] + velocity.z * right[2]);
        model.vertical_speed = float(velocity.y);
        model.grounded = movement.grounded;
        model.crouch_alpha = float(pose.crouch);
        if (weapon.reload > elapsed) {
            model.reload_seconds = float(std::max(0., definition->reloadSeconds -
                (weapon.reload - elapsed) * av::sim::tick_seconds));
        }

        const auto& shot = observed_presentation::shot_sample(*view);
        const auto shot_age = observed_presentation::shot_age_ticks(shot);
        const auto shot_tick = observed_presentation::tick(shot) - shot_age;
        if (shot_age >= 0. && shot_tick <= render_tick) {
            model.fire_tick = static_cast<std::int64_t>(shot_tick);
            model.fire_seconds = float((render_tick - shot_tick) * av::sim::tick_seconds);
            model.fire_heavy = (shot.player.weapon.burst & 0x80u) != 0;
            if (model.is_melee) {
                model.melee_combo = shot.player.weapon.burst & 0x7fu;
                model.melee_heavy = model.fire_heavy;
            } else {
                const double rate = shot.player.weapon.zoom ? definition->zoomFireRate : definition->fireRate;
                if (rate > 0.) model.fire_interval_seconds = float(1. / rate);
                model.muzzle_zoomed = shot.player.weapon.zoom > 0;
            }
        }
        return model;
    }
    const auto& definition = loadout_.weapon();
    const double interp = std::clamp(a, 0.0, 1.0);
    const auto& cur_move = client_.predicted().movement;
    const av::sim::Vec3 vel{
        std::lerp(previous_movement_.velocity.x, cur_move.velocity.x, interp),
        std::lerp(previous_movement_.velocity.y, cur_move.velocity.y, interp),
        std::lerp(previous_movement_.velocity.z, cur_move.velocity.z, interp),
    };
    av::ViewmodelInput model;
    model.kayo_arms_enabled = force_default_model() || (kayo_arms_ && agent() == av::sim::AgentId::none);
    if (mode() == "duels" || mode() == "duelpool" || mode() == "arena" ||
        mode() == "practice" || client_.latest().duel || !agent_look_.empty()) {
        model.arms_agent = duel_body_look();
        model.kayo_arms_enabled = model.arms_agent == "vulcan" &&
            (force_default_model() || kayo_arms_);
    }
    const double prev_sec = previous_gun_.tick * av::sim::tick_seconds;
    const double cur_sec = gun_.tick * av::sim::tick_seconds;
    model.buddy_seconds = std::lerp(prev_sec, cur_sec, interp);
    model.seconds = model.equip_seconds = static_cast<float>(model.buddy_seconds);
    tour_de_force_.observe(definition.id, swaps_);
    model.tourdeforce_initial_equip = tour_de_force_.initial(definition.id, swaps_);
    if (inspect_start_) model.inspect_seconds = static_cast<float>(seconds() - *inspect_start_);
    if (material_inspect_start_ && *material_inspect_start_ >= last_slot_change_seconds_)
        model.inspect_start_seconds = static_cast<float>(seconds() - *material_inspect_start_);
    if (material_round_start_)
        model.round_start_seconds = static_cast<float>(seconds() - *material_round_start_);
    if (!kills_.empty()) {
        model.kill_seconds = static_cast<float>(seconds() - kills_.back().seconds);
        model.kill_count = kills_.size();
    }
    model.gun_kill_count = gun_kill_count(client_.id());
    model.ads = static_cast<float>(std::lerp(previous_gun_.adsAmount, gun_.adsAmount, interp));
    model.moving = av::vm::movement_alpha(static_cast<float>(std::hypot(vel.x, vel.z)),
        static_cast<float>(definition.runSpeed), crouch_held_, walk_held_,
        static_cast<float>(av::sim::weapon_movement_ratio(gun_, definition)));
    const auto fwd = av::map_forward(float(view_.yaw * radians), 0.f);
    const auto right = av::map_forward(float(view_.yaw * radians - std::numbers::pi / 2), 0.f);
    model.forward_speed = static_cast<float>(vel.x * fwd[0] + vel.z * fwd[2]);
    model.right_speed = static_cast<float>(vel.x * right[0] + vel.z * right[2]);
    model.vertical_speed = static_cast<float>(vel.y);
    model.grounded = cur_move.grounded;
    model.crouch_alpha = static_cast<float>(
        std::lerp(previous_movement_.crouchAmount, cur_move.crouchAmount, interp));
    model.aim_yaw = aim_spring_.primary().aim_yaw();
    model.aim_pitch = aim_spring_.primary().aim_pitch();
    model.aim_yaw2 = aim_spring_.secondary().aim_yaw();
    model.aim_pitch2 = aim_spring_.secondary().aim_pitch();
    model.run_speed = static_cast<float>(definition.runSpeed);
    model.zoomable = !definition.levels.empty();
    model.is_melee = active_slot() == 2;
    model.native_graph_frame = !model.is_melee;
    if (model.ads > 0.f && !definition.levels.empty()) {
        const std::size_t idx = gun_.zoomLevel > 0 ? static_cast<std::size_t>(gun_.zoomLevel - 1) : 0;
        const auto fov = definition.levels.at(idx).viewmodelFovDegrees;
        if (fov > 0) model.fov_horizontal = std::lerp(model.fov_horizontal, float(fov), model.ads);
    }
    set_viewmodel_fire(model, previous_gun_, gun_, interp, definition);
    if (gun_.reloadEndTick) {
        model.reload_seconds = static_cast<float>(std::max(0.0, definition.reloadSeconds -
            (gun_.reloadEndTick - (gun_.tick - 1 + interp)) * av::sim::tick_seconds));
    }
    // port: app/site/next/js/DXHU7cEs.js:5 (br, melee event age) @91eb5be
    if (melee_inspect_start_ >= 0) {
        model.inspect_seconds = static_cast<float>(std::max(0.0, cur_sec - melee_inspect_start_));
    }
    if (capture_fire_seconds_ >= 0.f || capture_reload_seconds_ >= 0.f || capture_ads_ > 0.f) {
        model.equip_seconds = -1.f;
        model.fire_seconds = capture_fire_seconds_;
        model.fire_tick = capture_fire_seconds_ >= 0.f ? 0 : -1;
        model.fixed_fire_pose = capture_fire_seconds_ >= 0.f;
        model.fire_burst_span = 0.f;
        model.fire_burst_index = 0;
        model.fire_heavy = false;
        model.muzzle_zoomed.reset();
        model.muzzle_spread = model.muzzle_firing_error = 0.f;
        model.fire_interval_seconds = 0.f;
        model.fire_cycle_seconds = 0.f;
        model.reload_seconds = capture_reload_seconds_;
        if (capture_ads_ > 0.f) {
            model.ads = capture_ads_;
        }
    }
    [[maybe_unused]] const auto trigger = hand_tracker_.apply(ability_view().hands, render_seconds(interp), model.ability,
                                             model.equip_seconds, model.fire_seconds);
    // Upstream hands the viewmodel -recoilYaw, matching the spring's yaw sign.
    model.recoil_yaw = static_cast<float>(
        -std::lerp(previous_gun_.shotRecoil.yaw, gun_.shotRecoil.yaw, interp) / radians);
    model.recoil_pitch = static_cast<float>(
        std::lerp(previous_gun_.shotRecoil.pitch, gun_.shotRecoil.pitch, interp) / radians);
    model.cam_recoil_yaw = static_cast<float>(
        -std::lerp(previous_gun_.cameraRecoil.yaw, gun_.cameraRecoil.yaw, interp) / radians);
    model.cam_recoil_pitch = static_cast<float>(
        std::lerp(previous_gun_.cameraRecoil.pitch, gun_.cameraRecoil.pitch, interp) / radians);
    model.cam_follow_yaw = static_cast<float>(definition.camFollowYaw);
    model.cam_follow_pitch = static_cast<float>(definition.camFollowPitch);
    model.zoom_scale = static_cast<float>(
        av::sim::weapon_zoom_fov_scale(previous_gun_, gun_, definition, interp));
    const auto& spray = gun_.zoomLevel > 0 ? gun_.zoom : gun_.hip;
    const auto& spread = spray.spread;
    const double progress = spread.duration > 0 ? 1.0 - spread.remaining / spread.duration : 1.0;
    model.firing_error = static_cast<float>(std::lerp(spread.start, spread.target, progress));
    return model;
}

unsigned OnlineSession::note_kill(const av::net::KillEvent& kill, std::size_t seat, const KillActors* actors)
{
    if (kill.weapon.empty() || kill.killer > 1 || kill.victim > 1 || kill.killer == kill.victim) return 0;
    const auto& snapshot = client_.latest();
    const auto dm_row_for = [&](std::size_t who) -> const av::net::DeathmatchPlayer* {
        if (!snapshot.deathmatchActive || who == seat || kill.victim >= last_hit_.size()) return nullptr;
        const auto& hit = last_hit_[kill.victim];
        if (!hit || !hit->player || hit->player == client_.id()) return nullptr;
        const auto it = std::ranges::find(snapshot.deathmatch, hit->player,
            [](const av::net::DeathmatchPlayer& row) { return row.player.id; });
        return it == snapshot.deathmatch.end() ? nullptr : &*it;
    };
    const auto name = [&](std::size_t who) -> std::string {
        if (snapshot.deathmatchActive) {
            if (who == seat) return own_name_.empty() ? "Player" : own_name_;
            if (const auto* dm = dm_row_for(who)) {
                if (dm->bot) return std::format("Bot {}", UINT64_MAX - dm->player.id + 1);
                if (dm->presentation && !dm->presentation->name.empty()) return dm->presentation->name;
                return std::format("Player {:04X}", dm->player.id & 0xffff);
            }
        }
        if (who == seat) return own_name_.empty() ? "Player" : own_name_;
        const auto label = opponent_label();
        return label.empty() ? std::string("Opponent") : label;
    };
    KillFeedEntry entry;
    if (const auto& dm = kill.deathmatch) {
        entry.killer_session = dm->killer;
        entry.victim_session = dm->victim;
        const auto participant = [&](std::uint64_t id, bool bot, std::string_view model,
                                     std::string& label, std::string& agent_id, int& color, KillFeedSide& side) {
            const bool self = id == client_.id();
            std::string_view server_name;
            if (!self) {
                const auto found = std::ranges::find(snapshot.deathmatch, id,
                    [](const auto& row) { return row.player.id; });
                server_name = client_.player_name(id);
                if (server_name.empty() && found != snapshot.deathmatch.end() && found->presentation)
                    server_name = found->presentation->name;
            }
            label = self ? own_label() : deathmatch_actor_name(id, bot, server_name);
            auto appearance = deathmatch_actor_look(model);
            agent_id = std::move(appearance.agent);
            color = appearance.color;
            side = self ? KillFeedSide::self : KillFeedSide::enemy;
        };
        participant(dm->killer, dm->killerBot, dm->killerModel, entry.killer_name,
                    entry.killer_agent, entry.killer_color, entry.killer_side);
        participant(dm->victim, dm->victimBot, dm->victimModel, entry.victim_name,
                    entry.victim_agent, entry.victim_color, entry.victim_side);
        for (const auto id : dm->assisters) {
            if (!id) continue;
            auto look = scoreboard_look(id);
            if (look.agent.empty()) look = deathmatch_actor_look({});
            const auto side = id == client_.id() ? KillFeedSide::self : KillFeedSide::enemy;
            entry.assisters.push_back({std::move(look.agent), look.color, side});
        }
        entry.wallbang = dm->wallbang;
        entry.round_kill_number = ++round_kill_counts_[dm->killer];
        round_kill_counts_.erase(dm->victim);
    } else {
        const auto id = [&](std::size_t who) {
            if (actors) return actors->sessions[who];
            if (who == seat && client_.watching()) return client_.watching();
            if (const auto* dm = dm_row_for(who)) return dm->player.id;
            return snapshot.players[who].id;
        };
        entry.killer_session = id(kill.killer);
        entry.victim_session = id(kill.victim);
        entry.killer_name = actors ? actors->names[kill.killer] : name(kill.killer);
        entry.victim_name = actors ? actors->names[kill.victim] : name(kill.victim);
        const auto look = [&](std::size_t who) {
            if (actors) return actors->looks[who];
            if (const auto* dm = dm_row_for(who)) return deathmatch_actor_look(dm->model());
            return portrait_look(who != seat);
        };
        const auto killer = look(kill.killer), victim = look(kill.victim);
        entry.killer_agent = killer.agent;
        entry.killer_color = killer.color;
        entry.victim_agent = victim.agent;
        entry.victim_color = victim.color;
        entry.killer_side = kill.killer == seat ? KillFeedSide::self : KillFeedSide::enemy;
        entry.victim_side = kill.victim == seat ? KillFeedSide::self : KillFeedSide::enemy;
        if (const auto& hit = last_hit_[kill.victim];
            hit && (!actors || actors->generation == snapshot.generation)) {
            const auto& holes = shot_holes_[hit->shot % shot_holes_.size()];
            if (holes.shot == hit->shot) {
                entry.wallbang = killfeed::through_wall(hit->origin, hit->point, holes.points);
            }
        }
        entry.round_kill_number = ++round_kill_counts_[entry.killer_session];
        if (client_.latest().duel) round_kill_counts_.erase(entry.victim_session);
    }
    entry.weapon = kill.weapon;
    entry.headshot = kill.headshot;
    entry.start = seconds();
    killfeed_.push_back(std::move(entry));
    if (killfeed_.size() > 16) killfeed_.erase(killfeed_.begin());
    return killfeed_.back().round_kill_number;
}

SessionPresentation OnlineSession::presentation(
    const av::MapCamera& camera, const std::optional<av::net::RemoteView>& remote) const
{
    const bool watching = client_.watching() != 0;
    const auto view = observed_presentation(alpha());
    const auto* observed = view ? &observed_presentation::sample(*view) : nullptr;
    const auto* observed_definition = observed ? observed_weapon(*observed) : nullptr;
    auto out = [&]() -> SessionPresentation {
        if (!watching)
            return {loadout_.weapon(), gun_, active_slot(),
                    std::lerp(previous_gun_.adsLinear, gun_.adsLinear, alpha())};
        if (!observed_definition)
            return {av::sim::WeaponDefinition{}, av::sim::WeaponState{}, 0};
        const auto& weapon = observed->player.weapon;
        av::sim::WeaponState gun;
        gun.magazine = weapon.magazine;
        av::sim::restore_weapon_zoom(gun, *observed_definition, weapon.zoom, weapon_view(alpha()).ads, true);
        return {*observed_definition, gun, weapon.slot - 1};
    }();
    if (view) out.death_age = observed_presentation::death_age(*view);
    out.effects = &shot_effects_;
    out.crosshair.hit = seconds() < confirmed_hit_until_;
    out.kills = kills_;
    out.hud.killfeed = killfeed::rows(killfeed_, seconds());
    for (auto& row : out.hud.killfeed) {
        const auto killer = client_.player_name(row.killer_session);
        const auto victim = client_.player_name(row.victim_session);
        if (!killer.empty()) row.killer_name = killer;
        if (!victim.empty()) row.victim_name = victim;
    }
    // Dev aid for captures: AIMVAL_TEST_KILLFEED fills the feed with rows of staggered ages.
    if (static const bool synthetic = std::getenv("AIMVAL_TEST_KILLFEED") != nullptr; synthetic) {
        struct Sample {
            const char *killer, *victim, *killer_agent, *victim_agent, *weapon;
            KillFeedSide killer_side, victim_side;
            bool headshot, wallbang;
            double age;
        };
        constexpr Sample samples[]{
            {"Teammate", "Opponent", "sage", "neon", "phantom", KillFeedSide::ally, KillFeedSide::enemy,
             true, false, 3.9},
            {"Opponent", "Bambooz", "neon", "jett", "operator", KillFeedSide::enemy, KillFeedSide::self,
             false, true, 3.5},
            {"Bambooz", "Opponent", "jett", "neon", "sheriff", KillFeedSide::self, KillFeedSide::enemy,
             true, true, 2.2},
            {"Opponent", "Bambooz", "neon", "jett", "phantom", KillFeedSide::enemy, KillFeedSide::self,
             false, false, 1.0},
            {"Bambooz", "A very long opponent name here", "jett", "kayo", "vandal", KillFeedSide::self,
             KillFeedSide::enemy, false, false, 0.2},
        };
        std::vector<KillFeedEntry> entries;
        for (const auto& sample : samples) {
            KillFeedEntry entry;
            entry.killer_name = sample.killer;
            entry.victim_name = sample.victim;
            entry.killer_agent = sample.killer_agent;
            entry.victim_agent = sample.victim_agent;
            entry.weapon = sample.weapon;
            entry.killer_side = sample.killer_side;
            entry.victim_side = sample.victim_side;
            entry.headshot = sample.headshot;
            entry.wallbang = sample.wallbang;
            entry.start = seconds() - sample.age;
            entries.push_back(std::move(entry));
        }
        out.hud.killfeed = killfeed::rows(entries, seconds());
    }
    out.damage_indicator = shot_effects_.damage_indicator(camera, seconds());
    auto& h = out.hud;
    const auto& kit = ability_view();
    h.agent = kit.agent;
    h.self_agent = h.agent != av::sim::AgentId::none ? av::sim::agent_name(h.agent) : "kayo";
    h.enemy_agent = agent(true) != av::sim::AgentId::none ? av::sim::agent_name(agent(true)) : "kayo";
    h.abilities_enabled = kit.enabled;
    if (!kit.enabled) h.ability_icon_agent = duel_body_look();
    if (kit.enabled) {
        using enum av::sim::AgentId;
        auto& slots = h.abilities;
        slots[1].key = "Q";
        slots[2].key = "E";
        slots[3].key = "X";
        switch (kit.agent) {
        case jett:
            slots[0] = {kit.cloudburstCharges, 2, kit.cloudburstCharges > 0, false, false, "C"};
            slots[1] = {kit.updraftCharges, 1, kit.updraftCharges > 0, kit.updraftActive, false, "Q"};
            slots[2] = {kit.tailwindCharges, 1, kit.tailwindCharges > 0, kit.tailwindDashing, kit.tailwindPrimed, "E"};
            slots[3] = {kit.blades, 5, kit.blades > 0, kit.bladestormActive, false, "X"};
            break;
        case neon:
            slots[2] = {neon_prediction_.enabled && neon_prediction_.neonFuel.empty() ? 0 : 1, 1,
                !neon_prediction_.enabled || !neon_prediction_.neonFuel.empty(), kit.highGear || kit.sprinting, kit.sliding, "E"};
            break;
        case chamber:
            slots[1] = {kit.headhunterAmmo, 8, kit.headhunterAmmo > 0, kit.chamberWeapon == "headhunter", false, "Q"};
            slots[3] = {kit.tourdeforceAmmo, 5, kit.tourdeforceAmmo > 0, kit.chamberWeapon == "tourdeforce", false, "X"};
            break;
        case reyna:
            slots[1] = {kit.reynaCharges, 2, kit.reynaCharges > 0 && !kit.reynaOrbs.empty(), kit.reynaOverheal > 0, false, "Q"};
            slots[2] = {kit.reynaCharges, 2, slots[1].available, kit.reynaDismissing, false, "E"};
            break;
        case iso:
            slots[2] = {kit.isoCharges, 1, kit.isoCharges > 0, kit.isoFocused, kit.isoShield, "E"};
            break;
        case raze:
            slots[1] = {kit.razeCharges, 2, kit.razeCharges > 0 || kit.razeSatchelActive, kit.razeSatchelActive, kit.razeSatchelArmed, "Q"};
            slots[3] = {kit.razeUltUsed ? 0 : 1, 1, !kit.razeUltUsed, kit.razeLauncher, false, "X"};
            break;
        default:
            if (is_hush_agent(kit.agent)) populate_hush_abilities(slots, kit);
            break;
        }
    }
    if (!watching) h.shot_errors = shot_errors_;
    h.map_id = map();
    h.player_x = camera.eye[0];
    h.player_z = camera.eye[2];
    h.player_yaw = camera.yaw;
    h.hud_time_seconds = seconds();
    if (watching) {
        if (observed_definition) {
            const auto& id = observed_definition->id;
            h.weapons.push_back({id, combat_display_name(id), {}, {}, true});
        }
    } else {
        h.last_slot_change_seconds = last_slot_change_seconds_;
        for (const int slot : {2, 1, 0}) {
            const auto wid = slot_weapon(slot);
            if (wid.empty()) continue;
            h.weapons.push_back({
                std::string(wid),
                combat_display_name(wid),
                {},
                slot_keys_[static_cast<std::size_t>(slot)],
                slot == active_slot(),
            });
        }
    }
    const auto& snapshot = client_.latest();
    if (const auto self = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
        self != snapshot.players.end() && self->weapon.slot != 0) {
        const auto& weapon = observed ? observed->player.weapon : self->weapon;
        h.health = static_cast<int>(std::ceil(weapon.health / 100.0));
        h.armor = static_cast<int>(std::ceil(weapon.armor / 100.0));
        double max_armor = 0.0;
        if (const auto found = loadout_armor_.find(start_weapon()); !watching && found != loadout_armor_.end()) {
            max_armor = found->second;
        } else if (*h.armor > 25) {
            max_armor = 50.0;
        } else if (*h.armor > 0) {
            max_armor = 25.0;
        }
        h.armor_type = max_armor >= 50.0 ? IngameHudData::ArmorType::heavy
                     : max_armor > 0.0   ? IngameHudData::ArmorType::light
                                         : IngameHudData::ArmorType::none;
        h.armor_max = static_cast<float>(max_armor);
        const auto seat = static_cast<std::size_t>(self - snapshot.players.begin());
        if (const auto& duel = snapshot.duel; duel && !client_.watching() &&
            (duel->phase == av::net::DuelPhase::death || duel->phase == av::net::DuelPhase::result) &&
            duel->result.round == duel->round && duel->result.winner == seat + 1 &&
            duel->result.reason == av::net::DuelEnd::elimination &&
            duel->result.reaction[seat] != av::net::missingReaction) {
            h.round_reaction_ms = static_cast<unsigned>(std::lround(
                duel->result.reaction[seat] * av::sim::tick_seconds * 1000));
            const auto now = paused_death_tick_.value_or(snapshot.tick);
            h.round_reaction_age = static_cast<float>(
                (now >= duel->deathTick ? now - duel->deathTick : 0) * av::sim::tick_seconds);
        }
        bool observing = client_.watching() != 0;
        if (!observing && dead_since_[seat] &&
            (!snapshot.duel || snapshot.duel->phase != av::net::DuelPhase::complete)) {
            const auto& enemy = snapshot.players[1 - seat];
            const auto beginning = snapshot.duel && snapshot.duel->deathTick
                ? snapshot.duel->deathTick : *dead_since_[seat];
            const auto now = paused_death_tick_.value_or(snapshot.tick);
            out.death_age = now >= beginning ? (now - beginning) * av::sim::tick_seconds : 0;
            if (const auto* dm = client_.deathmatch_report()) {
                auto& report = out.combat_report.emplace();
                report.active = true;
                report.killer_player_name = "Environment";
                for (const auto& source : dm->opponents | std::views::reverse) {
                    auto& row = report.opponents.emplace_back();
                    const auto found = std::ranges::find(snapshot.deathmatch, source.id,
                        [](const auto& remote) { return remote.player.id; });
                    const std::string_view server_name =
                        found != snapshot.deathmatch.end() && found->presentation
                            ? std::string_view(found->presentation->name)
                            : std::string_view{};
                    row.player_name = deathmatch_actor_name(source.id, source.bot, server_name);
                    row.is_killer = source.id == dm->killer;
                    row.eliminated = source.eliminated;
                    row.damage_dealt = source.dealt.damage / 100.0;
                    row.damage_taken = source.taken.damage / 100.0;
                    const auto hits = [](const auto& values) -> CombatHitBreakdown {
                        return {values[0], values[1], values[2]};
                    };
                    row.hits_dealt = hits(source.dealt.hits);
                    row.hits_taken = hits(source.taken.hits);
                    std::string_view model;
                    if (found != snapshot.deathmatch.end()) {
                        model = found->model();
                        if (found->presentation) row.weapon_id = found->presentation->weapon;
                    }
                    if (row.is_killer && death_kill_ && death_kill_->deathmatch &&
                        death_kill_->deathmatch->killer == source.id)
                        model = death_kill_->deathmatch->killerModel;
                    const auto look = deathmatch_actor_look(model);
                    row.agent_id = look.agent;
                    row.agent_name = combat_display_name(look.agent);
                    row.agent_color = look.color;
                    if (row.is_killer) row.weapon_id = dm->killerWeapon;
                    row.weapon_name = combat_display_name(row.weapon_id);
                    if (row.is_killer) {
                        report.set_killer(row, dm->killerHealth / 100.0, dm->killerArmor / 100.0);
                        out.killer_id = render_agent_id(source.id);
                    }
                }
                std::ranges::stable_sort(report.opponents, std::greater{}, &CombatParticipantReport::is_killer);
            } else if (!snapshot.deathmatchActive || !client_.deathmatch_reports_supported()) {
                auto& report = out.combat_report.emplace();
                report.active = true;
                auto row = combat_participant_;
                const auto label = opponent_label();
                row.player_name = label.empty() ? "Opponent" : label;
                const auto look = portrait_look(true);
                row.agent_id = look.agent;
                row.agent_name = combat_display_name(look.agent);
                row.agent_color = look.color;
                if (snapshot.duel) {
                    row.damage_dealt = snapshot.duel->result.damage[seat] / 100.0;
                    row.damage_taken = snapshot.duel->result.damage[1 - seat] / 100.0;
                }
                row.weapon_id = death_kill_ ? death_kill_->weapon :
                    std::string(enemy.weapon.slot ? remote_slot_weapon(enemy.weapon.slot - 1) : remote_start_weapon());
                const auto environmental = death_kill_ && row.weapon_id.empty();
                row.is_killer = !environmental && enemy.id != 0;
                row.weapon_name = combat_display_name(row.weapon_id);
                if (row.is_killer) {
                    report.set_killer(row, (death_kill_ ? death_kill_->health : enemy.weapon.health) / 100.0,
                                      (death_kill_ ? death_kill_->armor : enemy.weapon.armor) / 100.0);
                    out.killer_id = 1;
                    if (const auto& duel = snapshot.duel; duel && duel->result.round == duel->round &&
                        duel->result.winner == 2 - seat &&
                        duel->result.reason == av::net::DuelEnd::elimination &&
                        duel->result.reaction[1 - seat] != av::net::missingReaction) {
                        report.killer_reaction_ms = static_cast<unsigned>(std::lround(
                            duel->result.reaction[1 - seat] * av::sim::tick_seconds * 1000));
                    }
                } else {
                    report.killer_player_name = "Environment";
                }
                if (enemy.id) report.opponents.push_back(std::move(row));
            }
        }
        if (snapshot.duel && snapshot.duel->nextFreeze &&
            snapshot.duel->phase != av::net::DuelPhase::complete) {
            const auto now = paused_death_tick_.value_or(snapshot.tick);
            const auto end = snapshot.duel->nextFreeze;
            out.fade = std::clamp(
                1. - (double(end) - double(now)) * av::sim::tick_seconds / .8, 0., 1.);
        } else if (snapshot.duel && scene_fade_hold_) {
            out.fade = 1;
        } else if (out.death_age) {
            out.fade = std::clamp((*out.death_age - 1.2) / .8, 0., 1.);
        } else if (reveal_tick_) {
            out.fade = std::clamp(1. - (snapshot.tick - *reveal_tick_) * av::sim::tick_seconds / .35,
                                  0., 1.);
        }
    }
    h.free_for_all = snapshot.deathmatchActive;
    h.timer_seconds = snapshot.tick * av::sim::tick_seconds;
    if (snapshot.duel) {
        const auto& duel = *snapshot.duel;
        const auto own_look = portrait_look();
        const auto enemy_look = portrait_look(true);
        h.self_agent = own_look.agent;
        h.self_color = own_look.color;
        h.enemy_agent = enemy_look.agent;
        h.enemy_color = enemy_look.color;
        if (!client_.watching()) {
            out.blind = duel_blind_.update(snapshot.tick, duel, seconds(),
                                           ability_view().hushWorld, ability_view(true).hushWorld);
            h.blinded = out.blind.active(seconds());
        }
        auto hud_deadline = duel.deadline;
        if (snapshot.deathmatchActive) {
            hud_deadline = 0;
            if (duel.phase == av::net::DuelPhase::fight) hud_deadline = duel.deadline;
            else if (duel.phase == av::net::DuelPhase::death && deathmatch_rotation_.first == duel.mapGeneration)
                hud_deadline = deathmatch_rotation_.second;
            if (const auto phase = deathmatch_phase_state(); phase.deadline) {
                constexpr std::array labels{"Any weapon", "Pistols only", "Secondary buys",
                                            "Headshots only", "Any weapon"};
                h.deathmatch_phase_label = labels[static_cast<std::size_t>(phase.phase)];
                hud_deadline = phase.deadline;
            }
            h.hide_round_timer = hud_deadline == 0;
            h.deathmatch_mode = true;
            h.deathmatch_goal = 40;
            h.show_scores = false;
            h.deathmatch_cards.push_back({
                own_look.agent.empty() ? "kayo" : own_look.agent, own_look.color,
                static_cast<int>(duel.score[0]), static_cast<int>(duel.score[1]), 1, true});
            for (const auto& player : snapshot.deathmatch) {
                auto look = deathmatch_actor_look(player.model());
                h.deathmatch_cards.push_back({
                    std::move(look.agent), look.color, player.kills, player.deaths, 1, false});
            }
            std::ranges::sort(h.deathmatch_cards, [](const auto& a, const auto& b) {
                if (a.kills != b.kills) return a.kills > b.kills;
                if (a.deaths != b.deaths) return a.deaths < b.deaths;
                return a.self > b.self;
            });
            for (std::size_t i = 0; i < h.deathmatch_cards.size(); ++i) {
                h.deathmatch_cards[i].place = static_cast<int>(i + 1);
            }
        } else {
            h.show_scores = true;
            h.left_score = duel.score[duel.slot];
            h.right_score = duel.score[1 - duel.slot];
        }
        h.timer_seconds = hud_deadline > snapshot.tick
            ? std::ceil((hud_deadline - snapshot.tick) * av::sim::tick_seconds) : 0;
        const double age = snapshot.tick >= round_start_tick_
            ? (snapshot.tick - round_start_tick_) * av::sim::tick_seconds : 0.0;
        if (!snapshot.deathmatchActive && duel.round != 0 && (duel.phase == av::net::DuelPhase::freeze
            || (duel.phase == av::net::DuelPhase::fight && age < 2.5))) {
            h.pulses.push_back({static_cast<float>(round_spawn_.x),
                                static_cast<float>(round_spawn_.z), 0.f,
                                static_cast<float>(age), false});
            h.pulses.push_back({duel.enemyPulse[0] / 1000.f, duel.enemyPulse[1] / 1000.f,
                                6.0f, static_cast<float>(age), true});
        }
    }
    const auto self = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
    if (self != snapshot.players.end() && !snapshot.deathmatchActive) {
        const auto seat = static_cast<std::size_t>(self - snapshot.players.begin());
        const bool self_alive = !dead_since_[seat] && self->weapon.health > 0;
        const auto portrait = [&](av::sim::AgentId kit, bool alive, const std::string& look, int color) {
            if (kit != av::sim::AgentId::none && (!snapshot.duel || look == av::sim::agent_name(kit)))
                return HudPortrait{portrait_for_agent(kit), alive};
            if (snapshot.duel) return HudPortrait{HudPortraitKind::none, alive, color, look};
            return HudPortrait{HudPortraitKind::kayo, alive};
        };
        h.ally_portraits.push_back(portrait(h.agent, self_alive, h.self_agent, h.self_color));
        for (std::size_t i = 0; i < snapshot.players.size(); ++i) {
            const auto& p = snapshot.players[i];
            if (p.id == 0 || p.id == client_.id()) {
                continue;
            }
            const bool enemy_alive = !dead_since_[i] && p.weapon.health > 0;
            h.enemy_portraits.push_back(portrait(agent(true), enemy_alive, h.enemy_agent, h.enemy_color));
        }
    }
    if (snapshot.deathmatchActive) {
        const auto time = client_.deathmatch_playback(0);
        for (const auto& actor : snapshot.deathmatch) {
            const auto found = dm_sight_.find(actor.player.id);
            if (found == dm_sight_.end()) continue;
            const auto& sight = found->second;
            if (sight.visible) {
                const auto view = client_.deathmatch_view(actor, time);
                auto look = deathmatch_actor_look(actor.model());
                h.markers.push_back({static_cast<float>(view.player.x), static_cast<float>(view.player.z),
                                     true, 0, std::move(look.agent), look.color});
            } else if (sight.death && snapshot.tick >= *sight.death) {
                const double age = (snapshot.tick - *sight.death) * av::sim::tick_seconds;
                if (age < 5.0) {
                    const auto& position = actor.player.movement.position;
                    h.pulses.push_back({static_cast<float>(position.x), static_cast<float>(position.z),
                                        0.f, static_cast<float>(age), true, true});
                }
            }
        }
        return out;
    }
    const auto opp_death = opponent_death_age();
    if (remote && enemy_visible_on_minimap_ && !opp_death) {
        h.markers.push_back({static_cast<float>(remote->player.x),
                             static_cast<float>(remote->player.z), true});
    }
    if (remote && opp_death && *opp_death < 5.0 && enemy_death_minimap_visible_) {
        h.pulses.push_back({static_cast<float>(remote->player.x),
                            static_cast<float>(remote->player.z), 0.f,
                            static_cast<float>(*opp_death), true, true});
    }
    // D13 supplies the result to record when the server session completes.
    return out;
}

av::net::DuelLook OnlineSession::portrait_look(bool opponent) const
{
    if (client_.watching()) {
        const auto actor = opponent ? client_.latest().players[1 - client_.seat()].id
                                    : client_.observed_actor();
        if (!actor) return {"", -1};
        const auto agent = this->agent(opponent);
        if (agent != av::sim::AgentId::none) return {std::string(av::sim::agent_name(agent)), -1};
        if (!client_.observed_appearance_valid()) return {"", -1};
        const auto& model = (opponent ? client_.remote_skins() : client_.observed_skins())
            [av::net::playerModelSlot];
        if (model.empty()) return {"kayo", -1};
        if (auto look = av::net::parse_duel_look(model)) {
            if (is_valid_duel_agent(look->agent)) {
                if (look->agent != "vulcan") look->color = -1;
                return *look;
            }
        }
        return {"", -1};
    }
    const auto id = duel_body_look(opponent);
    if (id != "vulcan") return {std::string(id), -1};
    int color = opponent ? duel_enemy_color_ : duel_own_color_;
    if (opponent && av::net::parse_duel_look(client_.remote_skins()[av::net::playerModelSlot]))
        color = opponent_look(duel_own_color_).color;
    return {std::string(id), portrait_color_override_.value_or(color)};
}

av::net::DuelLook OnlineSession::scoreboard_look(std::uint64_t session) const
{
    if (!session) return {"", -1};
    const auto& snapshot = client_.latest();
    const auto viewed = client_.watching() ? client_.observed_actor() : client_.id();
    if (session == viewed) {
        auto look = portrait_look();
        if (!look.agent.empty()) return look;
    }
    if (snapshot.deathmatchActive) {
        const auto& roster = snapshot.deathmatch;
        const auto actor = std::ranges::find(roster, session,
            [](const auto& row) { return row.player.id; });
        if (actor == roster.end()) return {"", -1};
        return deathmatch_actor_look(actor->model());
    }
    if (session == snapshot.players[1 - client_.seat()].id) {
        auto look = portrait_look(true);
        if (!look.agent.empty()) return look;
    }
    const auto row = std::ranges::find(client_.roster(), session, &av::net::ArenaRow::session);
    if (row == client_.roster().end() || !row->look) return {"", -1};
    if (av::net::is_player_model(*row->look)) return {*row->look, -1};
    return deathmatch_actor_look(*row->look);
}

int OnlineSession::scoreboard_assists(std::uint64_t session) const
{
    if (!session) return 0;
    const auto& snapshot = client_.latest();
    if (snapshot.deathmatchActive) {
        if (session == client_.id()) return snapshot.deathmatchAssists;
        const auto row = std::ranges::find(snapshot.deathmatch, session,
            [](const auto& player) { return player.player.id; });
        return row == snapshot.deathmatch.end() ? 0 : row->assists;
    }
    const auto player = std::ranges::find(snapshot.players, session, &av::net::PlayerState::id);
    return player == snapshot.players.end() ? 0
        : static_cast<int>(pvp_stats_[player - snapshot.players.begin()].assists);
}

ScoreboardHud OnlineSession::scoreboard_hud(const PlayerRankPoll& ranks) const
{
    ScoreboardHud empty;
    if (client_.in_arena()) return empty;
    const auto& snapshot = client_.latest();
    const auto self = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
    const std::size_t local_seat = self != snapshot.players.end()
        ? static_cast<std::size_t>(self - snapshot.players.begin())
        : static_cast<std::size_t>(client_.seat() % 2);
    const auto alive = [&](std::size_t seat) {
        if (seat >= snapshot.players.size() || !snapshot.players[seat].id) return false;
        const auto& weapon = snapshot.players[seat].weapon;
        return !(weapon.slot && weapon.health == 0);
    };
    const auto display_weapon = [](std::string_view id) {
        return id.empty() ? std::string("-") : scoreboard_weapon_name(id);
    };
    const auto own_weapon = [&] {
        const auto id = slot_weapon(active_slot());
        return display_weapon(id.empty() ? std::string_view(weapon()) : id);
    };
    const auto remote_weapon = [&] {
        const auto& remote = snapshot.players[1 - local_seat];
        const auto id = remote.weapon.slot && remote.weapon.slot <= 3
            ? remote_slot_weapon(static_cast<int>(remote.weapon.slot) - 1)
            : remote_start_weapon();
        return display_weapon(id);
    };
    DuelScoreboardInput in;
    in.names = {own_label(), opponent_label().empty() ? std::string("Opponent") : opponent_label()};
    in.sessions = {client_.id(), connection_.bot ? 0 : snapshot.players[1 - local_seat].id};
    const auto own = scoreboard_look(in.sessions[0]);
    const auto enemy = connection_.bot ? portrait_look(true) : scoreboard_look(in.sessions[1]);
    in.agents = {own.agent, enemy.agent};
    in.agent_colors = {own.color, enemy.color};
    in.loadouts = {own_weapon(), remote_weapon()};
    const auto& pings = client_.duel_pings();
    const auto own_ping = client_.network_stats().rttMs ? client_.network_stats().rttMs : pings[local_seat];
    if (snapshot.deathmatchActive && snapshot.duel) {
        ScoreboardHud board;
        board.mode = ScoreboardMode::pvp;
        board.footer = std::format("Room {}    Maps rotate every 30 minutes", connection_.code);
        auto& team = board.teams.emplace_back();
        team.name = "Deathmatch";
        auto me = make_scoreboard_row(client_.id(), own_label(), own.agent, own.color, own_ping, ranks);
        me.self = true;
        me.tone = free_for_all_scoreboard_tone(me.self);
        me.alive = alive(local_seat);
        me.kills = static_cast<int>(snapshot.duel->score[0]);
        me.deaths = static_cast<int>(snapshot.duel->score[1]);
        me.assists = snapshot.deathmatchAssists;
        me.loadout = own_weapon();
        team.rows.push_back(std::move(me));
        for (const auto& player : snapshot.deathmatch) {
            const auto look = deathmatch_actor_look(player.model());
            auto name = client_.player_name(player.player.id);
            if (name.empty() && player.presentation) name = player.presentation->name;
            auto row = make_scoreboard_row(player.bot ? 0 : player.player.id,
                deathmatch_actor_name(player.player.id, player.bot, name),
                look.agent, look.color, player.bot ? std::optional(0.) : std::optional<double>(player.pingMs), ranks);
            if (!player.presentation) row.rank = no_player_rank;
            row.alive = player.player.weapon.health > 0;
            row.kills = player.kills;
            row.deaths = player.deaths;
            row.assists = player.assists;
            row.loadout = scoreboard_weapon_name(client_.deathmatch_held_weapon(player.player.id));
            row.tone = free_for_all_scoreboard_tone(row.self);
            team.rows.push_back(std::move(row));
        }
        std::ranges::sort(team.rows, scoreboard_row_precedes);
        return board;
    }
    const auto remote_ping = connection_.bot ? std::optional(0.) : pings[1 - local_seat];
    in.ping = {own_ping, remote_ping};
    const auto seat_armor = [&](std::size_t seat) -> int {
        if (seat >= snapshot.players.size() || !snapshot.players[seat].id) return -1;
        return static_cast<int>(snapshot.players[seat].weapon.armor);
    };
    in.armor = {seat_armor(local_seat), seat_armor(1 - local_seat)};
    in.alive = {alive(local_seat), alive(1 - local_seat)};
    if (const auto duel = duel_state()) {
        const auto seat = static_cast<std::size_t>(duel->slot % 2);
        in.mode = ScoreboardMode::duel;
        const auto stats = duel_scoreboard();
        const auto seat_stats = [&](std::size_t own) {
            const auto& s = stats[own == 0 ? seat : 1 - seat];
            return ScoreboardStats{s.kills, s.deaths,
                                   static_cast<std::uint64_t>(scoreboard_assists(in.sessions[own])), s.hits, s.headshots};
        };
        in.stats = {seat_stats(0), seat_stats(1)};
        in.team_scores = {static_cast<int>(duel->score[seat]),
                          static_cast<int>(duel->score[1 - seat])};
        return make_duel_scoreboard(in, ranks);
    }
    in.mode = ScoreboardMode::pvp;
    in.stats = {pvp_stats_[local_seat], pvp_stats_[1 - local_seat]};
    return make_duel_scoreboard(in, ranks);
}

std::optional<av::net::RemoteView> OnlineSession::remote_view() const
{
    const auto fraction = static_cast<std::uint16_t>(std::clamp(ticks_.alpha() * 65536, 0.0, 65535.0));
    if (!connection_.terrain) return client_.remote_view(fraction);
    return client_.remote_view(fraction,
        door_collision_ ? *door_collision_ : connection_.terrain->collision, rules_.capsule());
}

std::optional<av::sim::Vec3> OnlineSession::rope_grip() const
{
    const auto& snapshot = client_.latest();
    const auto remote = std::ranges::find_if(snapshot.players, [&](const auto& state) {
        return state.id != 0 && state.id != client_.id();
    });
    if (remote == snapshot.players.end() || remote->movement.ropeIndex < 0) {
        return std::nullopt;
    }
    const auto view = remote_view();
    if (!view) return std::nullopt;
    return av::sim::Vec3{view->player.x, view->player.y, view->player.z};
}

std::optional<double> OnlineSession::opponent_death_age() const
{
    const auto& snapshot = client_.latest();
    const auto self = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
    if (!client_.id() || self == snapshot.players.end()) return {};
    const auto& since = dead_since_[1 - (self - snapshot.players.begin())];
    if (!since) return {};
    const auto beginning = snapshot.duel && snapshot.duel->deathTick ? snapshot.duel->deathTick : *since;
    const auto now = paused_death_tick_.value_or(snapshot.tick);
    return now >= beginning ? (now - beginning) * av::sim::tick_seconds : 0.;
}

bool OnlineSession::stage_map(const MapLoadIdentity& load,
                              std::shared_ptr<av::net::MovementMap> terrain)
{
    const auto& snapshot = client_.latest();
    const auto& duel = snapshot.duel;
    if (!duel || duel->phase != av::net::DuelPhase::loading ||
        load != MapLoadIdentity{duel->loadId, duel->mapGeneration, snapshot.generation, duel->loadingMap, duel->map})
        return false;
    staged_map_ = StagedMap{load, std::move(terrain)};
    client_.map_ready(load.load_id);
    return true;
}

void OnlineSession::fail_map_load(const MapLoadIdentity& load)
{
    const auto& snapshot = client_.latest();
    const auto& duel = snapshot.duel;
    if (duel && duel->phase == av::net::DuelPhase::loading &&
        load == MapLoadIdentity{duel->loadId, duel->mapGeneration, snapshot.generation, duel->loadingMap, duel->map}) {
        if (staged_map_ && staged_map_->identity == load) staged_map_.reset();
        client_.map_ready(load.load_id, false);
    }
}

bool OnlineSession::adopt_authoritative_map(std::string_view map, std::uint32_t map_generation,
                                            std::shared_ptr<av::net::MovementMap> terrain)
{
    const auto& duel = client_.latest().duel;
    if (!duel || !terrain || !authoritative_map_recovery_matches(
            duel->phase == av::net::DuelPhase::loading, duel->map, duel->mapGeneration,
            map, map_generation)) return false;
    connection_.map = std::string(map);
    connection_.terrain = std::move(terrain);
    staged_map_.reset();
    client_.map_ready(0);
    reset_map_doors();
    sync_map_doors();
    return true;
}

void OnlineSession::flag_scene(av::net::DuelFlagReason reason)
{
    using enum av::net::DuelPhase;
    const auto& duel = client_.latest().duel;
    if (!duel || !duel->round || (duel->flags & (1u << duel->slot))
        || (duel->phase != freeze && duel->phase != fight &&
            duel->phase != death && duel->phase != result)) return;
    client_.duel_control(flag_control(reason));
    pending_flag_ = reason;
    pending_flag_scene_ = {duel->mapGeneration, duel->round};
}

std::string OnlineSession::status() const
{
    auto notice = match_title();
    if (notice.detail.empty()) return std::move(notice.title);
    if (notice.kind == MatchTitleKind::waiting) return "Waiting for " + notice.detail;
    if (notice.kind == MatchTitleKind::respawning || notice.kind == MatchTitleKind::resuming)
        return notice.title + " in " + notice.detail;
    return notice.title + " | " + notice.detail;
}

MatchTitle OnlineSession::match_title() const
{
    using av::net::DuelPhase;
    using Kind = MatchTitleKind;
    const auto& snapshot = client_.latest();
    if (duel_sync_ == DuelSync::reconnecting || duel_sync_ == DuelSync::admitting) {
        return {Kind::reconnecting, "Reconnecting"};
    }
    if (duel_sync_ == DuelSync::finishing) return {Kind::loading_results, "Loading results"};
    if (client_.arena_afk_kicked()) return {Kind::connection_lost, "Disconnected for inactivity"};
    if (duel_sync_ == DuelSync::expired || client_.status() == av::net::Client::Status::timedOut) {
        return {Kind::connection_lost, "Connection lost"};
    }
    if (!client_.snapshot_count()) return {Kind::connecting, "Connecting"};
    if (snapshot.arenaWaiting && client_.arena_afk(client_.id())) return {Kind::afk, "AFK Detected"};
    if (client_.watching()) {
        const auto& rows = client_.roster();
        const auto target = std::ranges::find(rows, client_.watching(), &av::net::ArenaRow::session);
        const auto name = target != rows.end() && !target->name.empty() ? target->name :
            std::format("Player {:04X}", client_.watching() & 0xffff);
        return {Kind::spectator, std::format("Watching {} | Scoreboard to switch | Esc for Play", name)};
    }
    const auto& roster = client_.roster();
    const auto self = std::ranges::find(roster, client_.id(), &av::net::ArenaRow::session);
    if (self != roster.end()) {
        if (self->spectator) return {Kind::spectator, "Spectating | Waiting for a duel | Esc for Play"};
        if (!self->partner) {
            const auto invite = std::ranges::find(roster, client_.id(), &av::net::ArenaRow::challenge);
            if (invite != roster.end())
                return {Kind::challenge_received,
                        std::format("{} challenged you", invite->name.empty() ? "A player" : invite->name),
                        "Right click their name on the scoreboard"};
            if (self->challenge) return {Kind::challenge_sent, "Duel challenge sent"};
        }
    }
    if (!snapshot.duel) {
        if (snapshot.arenaWaiting && mode() == "duels")
            return {Kind::waiting, "Waiting for opponent"};
        return client_.in_arena() ? MatchTitle{} : MatchTitle{Kind::duels, "Duels"};
    }
    const auto& duel = *snapshot.duel;
    if (duel.phase == DuelPhase::waiting) {
        return {Kind::waiting, "Waiting for opponent", opponent_name_};
    }
    if (duel.phase == DuelPhase::loading) return {Kind::loading_map, "Loading map"};
    if (snapshot.deathmatchActive) {
        if (duel.phase == DuelPhase::death) {
            const auto remaining = duel.deadline > snapshot.tick ? duel.deadline - snapshot.tick : 0;
            return {Kind::respawning, "Respawning", std::format("{:.1f} s", remaining * av::sim::tick_seconds)};
        }
        return snapshot.protectedSpawn ? MatchTitle{Kind::spawn_protection, "Spawn protection"} : MatchTitle{};
    }
    if (duel.phase == DuelPhase::paused) {
        if (duel.deadline > snapshot.tick) {
            const auto seconds = (duel.deadline - snapshot.tick) * av::sim::tick_seconds;
            return {Kind::resuming, "Resuming", std::format("{:.1f} s", seconds)};
        }
        return {Kind::paused, "Paused"};
    }
    // Only one-off notices; the Duel has no persistent top bar.
    if (duel.phase == DuelPhase::death || duel.phase == DuelPhase::result) return {};
    MatchTitle notice;
    const auto add = [&](Kind kind, std::string text) {
        if (notice.empty()) {
            notice = {kind, std::move(text)};
        } else {
            if (!notice.detail.empty()) notice.detail += " | ";
            notice.detail += text;
        }
    };
    if (map_failure_until_ > tick_) add(Kind::map_failed, "Map change failed");
    else if (!queued_map_.empty() && queued_map_ != duel.map) {
        add(Kind::map_queued, mode() == "practice" ? "Switching map" : "Map change queued for the next scene");
    }
    if (flag_notice_until_ > tick_ && !flag_notice_.empty()) add(Kind::flag, flag_notice_);
    if (duel.votes && (duel.phase == DuelPhase::freeze || duel.phase == DuelPhase::fight)) {
        const auto votes = static_cast<unsigned>((duel.votes & 1) + ((duel.votes >> 1) & 1));
        add(Kind::skip_vote, std::format("Skip vote {}/2", votes));
    }
    return notice;
}

}
