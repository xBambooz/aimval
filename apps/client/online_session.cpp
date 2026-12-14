#include "online_session.hpp"
#include "observer_crosshair.hpp"
#include "lobby_http.hpp"
#include "combat_report.hpp"
#include "crouch_toggle.hpp"
#include "scroll_input.hpp"
#include "drill_session.hpp"
#include "map_session.hpp"

#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/duel_bot.hpp"
#include "av/net/duels.hpp"
#include "av/net/lobby_protocol.hpp"

#include <rtc/rtc.h>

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
#include <numbers>

namespace aimval {

struct LocalDuel {
    av::sim::MovementRules rules = av::net::network_movement_rules();
    std::unique_ptr<av::net::Rooms> rooms;
};

namespace {

constexpr auto radians = std::numbers::pi / 180;
constexpr auto angle_units = 65536.0 / 360;
constexpr std::string_view code_chars =
    "23456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghjklmnpqrstuvwxyz";
constexpr av::net::UdpEndpoint local_endpoint{0, 1};
constexpr av::net::UdpEndpoint guest_endpoint{0, 2};
constexpr std::uint64_t local_time = 1;
constexpr std::uint8_t quick_msg_packet = 0x01;
constexpr std::uint8_t quick_msg_token = 0x02;
constexpr std::size_t quick_token_bytes = 56;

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

RoomConnection connect_local_duel(const std::filesystem::path& root, RoomRequest request,
    std::shared_ptr<av::net::MovementMap> terrain, std::optional<std::uint32_t> seed,
    av::net::LoadDuelMap load_map)
{
    using namespace av::net;
    if (!map_assets(request.map)) throw std::runtime_error("Unsupported Duel map");
    const auto data = root / "data";
    if (!terrain) terrain = load_online_terrain(root, request.map);
    auto stages = parse_duel_setups(request.preview, request.map);
    auto setups = std::make_shared<std::vector<DuelSetup>>(std::move(stages));
    auto duel_rules = std::make_shared<DuelRules>(data / "rulesets");
    auto local = std::make_shared<LocalDuel>();
    find_duel_peeks(*setups, *terrain, local->rules);
    const auto* movement = &local->rules;
    const auto profile = BotProfile::load(data / "duels/bot-ranks.json", request.bot);
    const auto secret = random_secret();
    const auto weapon = request.weapon.empty() ? std::string("vandal") : request.weapon;
    const auto factory = [terrain, movement, duel_rules, setups, weapon, seed,
                          map_name = request.map, load_map = std::move(load_map)](
                             std::string_view, std::string_view) {
        if (load_map) {
            auto lists = std::make_shared<DuelSceneLists>();
            lists->publish(std::make_shared<DuelSceneList>(DuelSceneList{1, *setups}));
            return make_duel_simulation(DuelMap{terrain, std::move(lists)}, *movement, duel_rules,
                                        seed ? *seed : std::random_device{}(), weapon,
                                        map_name, load_map);
        }
        return make_duel_simulation(terrain, *movement, duel_rules, setups,
                                    seed ? *seed : std::random_device{}(), weapon);
    };
    const auto bot = [profile, seed](std::string_view) {
        return std::make_unique<DuelBot>(profile, seed ? *seed : std::random_device{}());
    };
    local->rooms = std::make_unique<Rooms>(1, secret, factory, RewindMode::enabled, bot);
    std::string reply;
    const SendPacket receive = [&](UdpEndpoint, std::string_view bytes) { reply = bytes; };
    const auto nonce = random_tag();
    local->rooms->admin(local_endpoint, hello(Kind::adminHello, nonce), 0, receive);
    Reader reader(reply);
    if (read_kind(reader) != Kind::adminChallenge) {
        throw std::runtime_error("Duel preview handshake failed");
    }
    const auto proof = read_challenge(reader);
    if (!proof) throw std::runtime_error("Duel preview handshake failed");
    local->rooms->admin(local_endpoint, create_room_request(
        *proof, secret, request.map, "duels", request.bot), 0, receive);
    reader = Reader(reply);
    Tag reply_nonce{}, id{};
    if (read_kind(reader) != Kind::roomCreated || !reader.get(reply_nonce) ||
        reply_nonce != nonce || !reader.get(id) || id == Tag{}) {
        throw std::runtime_error("Could not start Duel preview");
    }
    return {{}, std::move(request.map), "duels", weapon, issue_token(secret, id, local_time + 30),
            {}, std::move(terrain), std::move(local)};
}

std::shared_ptr<av::net::MovementMap> load_online_terrain(const std::filesystem::path& root,
                                                        std::string_view map)
{
    const auto path = map_collision_path(root, map);
    return std::make_shared<av::net::MovementMap>(av::net::MovementMap{
        av::sim::CollisionWorld::load_map(path), {}, av::sim::ProjectileWorld::load_map(path)});
}

nlohmann::json duel_lobby_request(const std::filesystem::path& root, const nlohmann::json& command,
                                 std::wstring_view lobby_override)
{
    Lobby lobby(root, lobby_override);
    const auto& operation = command.at("op");
    if (operation == "host" || operation == "join") lobby.check_protocols();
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
    if (!request.preview.is_null()) return connect_local_duel(root, std::move(request));
    std::shared_ptr<av::net::MovementMap> terrain;
    Lobby lobby(root, lobby_override);
    lobby.check_protocols();
    if (request.code.empty()) {
        if (!av::net::map_assets(request.map)) throw std::runtime_error("Unsupported room map");
        terrain = load_online_terrain(root, request.map);
        nlohmann::json payload{{"map", request.map}, {"mode", request.mode}};
        if (!request.bot.empty()) payload["bot"] = request.bot;
        if (!request.weapon.empty()) payload["weapon"] = request.weapon;
        request.code = lobby.post(L"/rooms", payload).at("code").get<std::string>();
    }
    if (request.code.size() != 6 || request.code.find_first_not_of(code_chars) != request.code.npos) {
        throw std::runtime_error("Invalid room code");
    }
    const auto join = lobby.post(L"/join",
                                 {{"code", request.code}, {"describe", true}, {"ticket", request.ticket}});
    const auto map = join.value("map", request.map);
    const auto mode = join.value("mode", request.mode);
    const auto weapon = join.value("weapon", std::string("vandal"));
    if (!av::net::map_assets(map) || mode.empty()) {
        throw std::runtime_error("Lobby did not provide a supported map and mode");
    }
    if (!valid_room_loadout(weapon)) {
        throw std::runtime_error("Invalid room loadout");
    }
    if (!request.map.empty() && map != request.map) {
        throw std::runtime_error("Room map changed while loading");
    }
    if (!terrain) terrain = load_online_terrain(root, map);
    RoomConnection result{std::move(request.code), map, mode, weapon, {}, {}, std::move(terrain),
                          {}, std::move(request.ticket),
                          join.contains("bot") || !request.bot.empty()};
    result.lobby = std::wstring(lobby_override);
    return result;
}

namespace {

RoomConnection exchanged_room_token(const std::filesystem::path& root, RoomConnection connection,
                                    std::wstring_view lobby_override)
{
    Lobby lobby(root, lobby_override);
    lobby.check_protocols();
    const auto join = lobby.post(L"/join", {{"code", connection.code}, {"ticket", connection.ticket}});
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
    connection.server = av::net::UdpSocket::resolve(address.c_str(), static_cast<std::uint16_t>(port));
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
      weapons_(av::sim::WeaponRules::load(root / "data/rulesets/upstream-weapons.json",
                                          root / "data/rulesets/upstream.json")),
      loadout_rules_(DrillLoadoutRules::load(root / "data/rulesets/player-loadout.json")),
      smoke_table_(av::net::SmokeTable::load(root / "data/rulesets/smokes.json")),
      loadout_(weapons_, loadout_rules_),
      client_(connection_.token, [this](auto state, const auto& input) {
          return predict(state, input);
      })
{
    loadout_.reset(connection_.weapon == "any" || connection_.weapon.starts_with("random-")
                       ? "vandal" : connection_.weapon);
    remote_primary_weapon_ = std::string(loadout_.start_weapon());
    for (const unsigned char byte : connection_.token.room) session_ += std::format("{:02x}", byte);
    gun_ = previous_gun_ = loadout_.gun();
    client_.set_weapon_reconcile([this](const auto& snapshot, const auto& player) {
        reconcile_weapon(snapshot, player);
    });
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
    if (!connection_.local && !connection_.quick_peer) socket_.emplace().bind(0);
}

void OnlineSession::set_replicated_ability(std::size_t seat, ReplicatedAbilityState ability)
{
    if (seat < replicated_abilities_.size()) {
        replicated_abilities_[seat] = std::move(ability);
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
    row.opponent = !opponent_name_.empty() ? opponent_name_ : connection_.bot ? "Bot" : "Opponent";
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
        std::vector<std::uint32_t> written;
        for (const auto& row : rows) {
            db.append_duel(row);
            written.push_back(row.scene);
        }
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

std::string_view OnlineSession::slot_weapon(int slot) const
{
    const auto* definition = loadout_.weapon(slot);
    return definition ? std::string_view(definition->id) : std::string_view{};
}

std::string_view OnlineSession::remote_slot_weapon(int slot) const
{
    // The remote player's own loadout, never the local one: their sidearm and melee are not ours.
    const auto weapon = loadout_rules_.weapon_in_slot(remote_primary_weapon_, slot);
    return weapon.empty() ? std::string_view(remote_primary_weapon_) : weapon;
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
    const auto& entry = weapon_history_[snapshot.tick % weapon_history_.size()];
    if (weapon_generation_ != snapshot.generation) {
        weapon_generation_ = snapshot.generation;
        weapon_history_ = {};
        if (snapshot.duel && !snapshot.duel->weapon.empty())
            scene_equip_ |= loadout_.rearm(snapshot.duel->weapon);
    } else if (snapshot.duel && !snapshot.duel->weapon.empty() &&
               snapshot.duel->weapon != loadout_.start_weapon()) {
        weapon_history_ = {};
        loadout_.reset(snapshot.duel->weapon);
    } else if (entry && entry->tick == snapshot.tick) {
        loadout_ = entry->loadout;
    }
    if (snapshot.duel && !snapshot.duel->otherWeapon.empty()) {
        remote_primary_weapon_ = snapshot.duel->otherWeapon;
    } else {
        remote_primary_weapon_ = std::string(loadout_.start_weapon());
    }
    loadout_.restore(state.weapon);
    const auto& previous = client_.predicted().weapon;
    // Health can only rise on respawn in PvP.
    const bool respawn = !snapshot.duel && previous.slot && state.weapon.health > previous.health;
    const bool dead = state.weapon.slot && state.weapon.health == 0;
    const bool confirmed_slot = desired_slot_ && desired_slot_->first_sent &&
        snapshot.tick >= *desired_slot_->first_sent && state.weapon.slot == desired_slot_->slot + 1;
    if (dead || respawn || confirmed_slot) desired_slot_.reset();
}

av::net::PlayerState OnlineSession::predict(av::net::PlayerState state,
                                            const av::sim::PlayerInput& input)
{
    using namespace av::net;
    const auto& snapshot = client_.latest();
    // The viewmodel clock is the weapon age, so a phase that skips the weapon step (result,
    // paused, dead) still ages it or the 1P animation holds one frame until the next round.
    if (state.weapon.slot && state.weapon.health == 0) {
        predicted_shot_.reset();
        loadout_.idle();
        return state;
    }
    if (const auto& duel = snapshot.duel) {
        const bool active_post_kill = duel->phase == DuelPhase::death
            || (duel->phase == DuelPhase::result && duel->result.reason == DuelEnd::elimination);
        if (duel->phase != DuelPhase::freeze && duel->phase != DuelPhase::fight && !active_post_kill) {
            predicted_shot_.reset();
            loadout_.idle();
            return state;
        }
    }
    const bool frozen = snapshot.duel && snapshot.duel->phase == DuelPhase::freeze;
    loadout_.select(requested_slot(input.buttons));
    loadout_.aim(input.buttons);
    const auto& definition = loadout_.weapon();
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
            if (other.id == 0 || other.id == state.id) continue;
            if (other.weapon.slot && other.weapon.health == 0) continue;
            blockers[blocker_count++] = player_blocker(rules_, other);
            break;
        }
        state = predict_movement(state, input, rules_, connection_.terrain->collision,
            definition.id, av::sim::weapon_movement_ratio(loadout_.gun(), definition),
            std::span<const av::sim::MovementBlocker>(blockers.data(), blocker_count));
    }
    predicted_shot_id_ = combat_shot_id(input.tick);
    av::sim::ShotRandom spread(predicted_shot_id_);
    const auto pose = rules_.interpolate(state.movement, state.movement, 1);
    predicted_shot_ = loadout_.advance(input, state.movement, pose.eye, spread, frozen);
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
                         DrillAudio* audio)
{
    using av::sim::MoveButton;
    using namespace av::net;
    shot_effects_.set_headshot_effect(player.headshot_effect);
    shot_effects_.set_tracer_settings(player.tracers);
    kayo_arms_ = settings.kayo_arms_override.value_or(player.kayo_arms);
    capture_fire_seconds_ = settings.duel_capture_pose.fire_seconds;
    capture_reload_seconds_ = settings.duel_capture_pose.reload_seconds;
    capture_ads_ = settings.duel_capture_pose.ads;
    kills_.clear();
    aim_spring_.step(static_cast<float>(elapsed));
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
    if (!active) {
        held_.reset();
        if (!player.ads_toggle) desired_zoom_ = 0;
        jump_ = click_ = reload_ = alternate_ = false;
        click_view_.reset();
        // An inspect that already started keeps playing while the menu blocks input (VALORANT
        // only cancels it on a shot, reload, ADS or switch, which the checks below still do).
        crouch_last_pressed_ = crouch_toggled_ = false;
        melee_inspect_queued_ = false;
    }
    const auto& current_duel = client_.latest().duel;
    bool inspect_down = false, ads_down = false;
    const bool zoom2_bound = scope_zoom_key_bound(player);
    look_steps_.clear();
    const auto on_edge = [&](const av::KeyEdge& edge) {
        if (!active || edge.key >= held_.size()) return;
        const bool fresh_down = edge.down && !held_[edge.key];
        held_.set(edge.key, edge.down);
        if (edge.down) {
            jump_ |= fresh_down && bound("jump", edge.key);
            if (bound("fire", edge.key)) {
                click_ = true;
                // Marks where in the ordered motion this press happened; applied after the
                // motion before it, so the shot aims where the camera pointed at the click.
                look_steps_.push_back({0, 0, desired_zoom_, true});
            }
            reload_ |= bound("reload", edge.key);
            inspect_down |= fresh_down && bound("inspect", edge.key);
            if (fresh_down && bound("ads", edge.key)) {
                alternate_ = ads_down = true;
                if (player.ads_toggle && !loadout_.weapon().levels.empty()) {
                    const auto count = static_cast<int>(loadout_.weapon().levels.size());
                    desired_zoom_ = av::sim::scope_click_zoom(desired_zoom_, count,
                        player.scope_zoom_key_only && zoom2_bound, seconds(), scope_opened_at_);
                } else if (!player.ads_toggle && !loadout_.weapon().levels.empty()) {
                    desired_zoom_ = 1;
                    scope_opened_at_ = seconds();
                }
            }
            if (fresh_down && zoom2_bound && bound("adsZoom2", edge.key) && player.ads_toggle) {
                desired_zoom_ = av::sim::scope_second_zoom(desired_zoom_,
                    static_cast<int>(loadout_.weapon().levels.size()), true);
            }
            if (fresh_down && zoom2_bound && bound("adsZoom2", edge.key) && !player.ads_toggle &&
                !loadout_.weapon().levels.empty()) {
                desired_zoom_ = av::sim::scope_second_zoom(desired_zoom_,
                    static_cast<int>(loadout_.weapon().levels.size()), false);
            }
            if (fresh_down) {
                if (weapon() == "melee" && bound("inspect", edge.key)) {
                    inspect_start_ = seconds();
                }
                constexpr std::array actions{"equipPrimary", "equipSecondary", "equipMelee"};
                for (int i = 0; i < static_cast<int>(actions.size()); ++i) {
                    const int effective_slot = desired_slot_ ? desired_slot_->slot : active_slot();
                    if (bound(actions[i], edge.key) && !slot_weapon(i).empty() && i != effective_slot) {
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
        } else if (!player.ads_toggle) {
            if (bound("ads", edge.key)) desired_zoom_ = zoom2_bound && pressed("adsZoom2")
                ? std::min(2, static_cast<int>(loadout_.weapon().levels.size())) : 0;
            if (zoom2_bound && bound("adsZoom2", edge.key))
                desired_zoom_ = pressed("ads") && desired_zoom_ > 0 ? 1 : 0;
        }
    };
    if (sample.events.empty()) {
        for (const auto& edge : sample.edges) on_edge(edge);
        // Read as motion after the edges, so a click in it aims at the end of the motion.
        const bool clicked = std::erase_if(look_steps_, [](const LookStep& step) { return step.click; }) > 0;
        if (sample.dx || sample.dy) look_steps_.push_back({sample.dx, sample.dy, desired_zoom_, false});
        if (clicked) look_steps_.push_back({0, 0, desired_zoom_, true});
    } else {
        for (const auto& event : sample.events) {
            if (event.kind == av::InputEvent::Kind::motion) {
                // Each stretch of motion keeps the zoom in force when it arrived, so an ADS
                // press between two reports changes the sensitivity from there on.
                look_steps_.push_back({event.dx, event.dy, desired_zoom_, false});
            } else {
                on_edge({event.key, event.down, event.qpc});
            }
        }
    }
    if (active) {
        const auto scroll = scroll_action(sample.wheel, player.scroll_jump, player.scroll_cycle);
        jump_ |= scroll.jump;
        if (scroll.cycle != 0) {
            const int from = desired_slot_ ? desired_slot_->slot : active_slot();
            const int to = cycle_slot(from, scroll.cycle, 3,
                [&](int slot) { return !slot_weapon(slot).empty(); });
            if (to != from) {
                desired_slot_ = SlotRequest{to, std::nullopt};
                desired_zoom_ = 0;
            }
        }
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
            if (audio) audio->gun_inspect(loadout_.weapon().id);
        }
    }
    if (inspect_down && !alternate_ && (melee_pending || (melee_held && !desired_slot_))) {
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
        if (audio) audio->melee_inspect(gun_.melee.form);
        melee_inspect_queued_ = false;
    }
    client_.set_remote_buffer_ticks(static_cast<av::net::Tick>(
        network_buffering_ticks(player.network_buffering)));
    if (duel_sync_ == DuelSync::playing && connection_.quick_peer &&
        connection_.quick_peer->is_closed()) {
        duel_sync_ = DuelSync::expired;
    }
    if (connection_.quick_peer) {
        std::vector<std::string> incoming;
        connection_.quick_peer->drain_packets(incoming);
        const av::net::SendPacket send_to_peer = [&](av::net::UdpEndpoint to, std::string_view reply) {
            if (to == local_endpoint) client_.receive(reply, tick_ + 1);
            else if (to == guest_endpoint) (void)connection_.quick_peer->send_packet(reply);
        };
        for (const auto& pkt : incoming) {
            if (connection_.local) {
                connection_.local->rooms->receive(guest_endpoint, pkt, tick_ + 1, local_time, send_to_peer);
            } else {
                client_.receive(pkt, tick_ + 1);
            }
        }
    }
    std::array<char, av::net::maxDatagram> buffer;
    av::net::UdpEndpoint sender{};
    for (int i = 0; socket_ && i < av::net::tickRate; ++i) {
        const auto packet = socket_->receive(buffer, sender);
        if (!packet) break;
        // Packets received before ticks_.advance belong to the upcoming tick_ + 1 step.
        if (sender == connection_.server) client_.receive(*packet, tick_ + 1);
    }
    const auto& snapshot = client_.latest();
    const auto& duel = snapshot.duel;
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
            *pending_map_outcome_ == std::pair(duel->loadId, duel->mapGeneration)) {
            map_failure_until_ = tick_ + 4 * av::net::tickRate;
        }
        pending_map_outcome_.reset();
    }
    if (staged_map_ && (!duel || duel->phase != av::net::DuelPhase::loading ||
                        duel->loadId != staged_map_->load_id)) {
        // A load that falls back keeps the current map and terrain. A same-map
        // reload has nothing to commit either, so only a real map change moves
        // the staged terrain into the session.
        if (duel && duel->loadId == staged_map_->load_id && duel->map == staged_map_->name &&
            staged_map_->name != connection_.map && staged_map_->terrain) {
            connection_.map = std::move(staged_map_->name);
            connection_.terrain = std::move(staged_map_->terrain);
        }
        staged_map_.reset();
        client_.map_ready(0);
    }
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
            last_spring_yaw_ = view_.yaw;
            last_spring_pitch_ = view_.pitch;
            // A new scene unscopes, but not an aim pressed on this frame or still held down.
            if (!ads_down) {
                desired_zoom_ = !player.ads_toggle && pressed("ads") &&
                    !loadout_.weapon().levels.empty() ? 1 : 0;
            }
            desired_slot_.reset();
            crouch_last_pressed_ = crouch_toggled_ = false;
            shot_effects_.clear();
            shot_errors_ = {};
            predicted_ids_ = {};
            enemy_audio_ids_ = {};
            hit_audio_shot_ = 0;
            hit_audio_head_ = false;
            confirmed_hit_until_ = 0;
            sight_tracker_.reset();
            enemy_visible_on_minimap_ = false;
            round_spawn_ = self->movement.position;
            round_start_tick_ = snapshot.tick;
            replicated_abilities_ = {};
            // The equip cue follows the equip animation: the first scene, then only a new weapon.
            if (std::exchange(scene_equip_, false) || !round_) {
                if (audio) audio->reset_equip();
            }
            round_ = round;
        }
    }
    gun_ = loadout_.gun();
    const auto self_it = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
    const bool local_dead = self_it != snapshot.players.end() &&
                            self_it->weapon.slot != 0 && self_it->weapon.health == 0;
    if (client_.watching()) {
        set_view_angles(client_.predicted().movement.view.yaw / radians,
                        client_.predicted().movement.view.pitch / radians);
    } else if (active && !local_dead) {
        for (const auto& step : look_steps_) {
            if (step.dx || step.dy) {
                view_.apply_counts(step.dx, step.dy, settings.yaw_per_count * player.sensitivity,
                    settings.pitch_limit,
                    av::sim::look_sensitivity(gun_, loadout_.weapon(), step.zoom, player.ads,
                                              player.scope),
                    player.invert_mouse_y);
            }
            if (step.click && !click_view_) click_view_ = std::pair{view_.yaw, view_.pitch};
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
    av::sim::PlayerInput input;
    const int move_forward = auto_move_[0] ? auto_move_[0]
        : int(pressed("moveForward")) - int(pressed("moveBack"));
    const int move_strafe = auto_move_[1] ? auto_move_[1]
        : int(pressed("moveRight")) - int(pressed("moveLeft"));
    input.moveAxes = {static_cast<std::int8_t>(127 * move_forward),
                      static_cast<std::int8_t>(127 * move_strafe)};
    input.yaw = static_cast<std::uint16_t>(std::lround(view_.yaw * angle_units));
    input.pitch = static_cast<std::int16_t>(std::lround(view_.pitch * angle_units));
    // port: openVaim 1.5.0 (crouchToggle) the toggle setting flips on each rising edge;
    // with it off the crouch key simply follows the held state.
    if (player.crouch_toggle) {
        crouch_held_ = crouch_toggle_step(true, pressed("crouch"),
                                          crouch_last_pressed_, crouch_toggled_);
    } else {
        crouch_last_pressed_ = pressed("crouch");
        crouch_toggled_ = false;
        crouch_held_ = crouch_last_pressed_;
    }
    walk_held_ = pressed("walk") != player.default_to_walk;
    if (crouch_held_) input.buttons |= static_cast<std::uint32_t>(MoveButton::crouch);
    if (walk_held_) input.buttons |= static_cast<std::uint32_t>(MoveButton::walk);
    // Held Use grabs a rope, then drops it once the rope's minimum attach time has passed.
    if (abilities_enabled()) {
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
    if (abilities_enabled() && !client_.watching() && duel
        && (duel->phase == DuelPhase::fight || duel->phase == DuelPhase::death)) {
        constexpr const char* bindings[]{"ability1", "ability2", "ability3", "ultimate", "ads", "fire", "jump"};
        for (unsigned bit = 0; bit < std::size(bindings); ++bit)
            if (pressed(bindings[bit])) input.buttons |= 1u << (16 + bit);
    }
    if (pressed("use")) input.buttons |= static_cast<std::uint32_t>(MoveButton::use);
    if ((auto_move_[0] || auto_move_[1]) && auto_buttons_) input.buttons |= auto_buttons_;
    bool fired = false;
    for (int n = ticks_.advance(elapsed); n > 0; --n) {
        const bool post_kill = duel && (duel->phase == DuelPhase::death
            || (duel->phase == DuelPhase::result && duel->result.reason == DuelEnd::elimination));
        const bool combat = round_ && !local_dead
            && (!duel || duel->phase == DuelPhase::fight || post_kill);
        const auto zoom = desired_zoom_;
        if (zoom > 0) input.buttons |= aimButton;
        if (zoom == 2) input.buttons |= secondZoomButton;
        if (desired_slot_) {
            input.buttons |= static_cast<std::uint32_t>(desired_slot_->slot + 1) << 6;
            if (!desired_slot_->first_sent && client_.status() == av::net::Client::Status::connected)
                desired_slot_->first_sent = client_.next_move_tick();
        }
        if (std::exchange(jump_, false)) input.buttons |= static_cast<std::uint32_t>(MoveButton::jump);
        if (std::exchange(reload_, false)) input.buttons |= reloadButton;
        const bool alternate = std::exchange(alternate_, false) && combat &&
            (weapon() == "classic" || weapon() == "melee");
        if (alternate) input.buttons |= alternateButton;
        const bool clicked = std::exchange(click_, false);
        const bool trigger = clicked || pressed("fire");
        // The shot a click starts carries the aim at the click. Later ticks and held fire
        // carry the camera as of the end of the frame.
        const auto frame_yaw = input.yaw;
        const auto frame_pitch = input.pitch;
        if (clicked && click_view_ && combat) {
            input.yaw = static_cast<std::uint16_t>(std::lround(click_view_->first * angle_units));
            input.pitch = static_cast<std::int16_t>(std::lround(click_view_->second * angle_units));
        }
        if (clicked) click_view_.reset();
        const bool burst_view = combat && !trigger && !alternate && zoom > 0 &&
            gun_.burstRemaining > 0;
        if (burst_view) input.buttons |= burstViewButton;
        input.shotCount = combat && (trigger || alternate || burst_view) ? 1 : 0;
        previous_movement_ = client_.predicted().movement;
        previous_gun_ = gun_;
        const int previous_slot = active_slot();
        predicted_shot_.reset();
        av::net::ShotViews shot_views{displayed};
        const auto packet = client_.step(++tick_, input, &shot_views);
        input.yaw = frame_yaw;
        input.pitch = frame_pitch;
        gun_ = loadout_.gun();
        if (active_slot() != previous_slot) {
            ++swaps_;
            previous_gun_ = gun_;
            last_slot_change_seconds_ = seconds();
            inspect_start_.reset();
        }
        if (!previous_movement_.grounded && client_.predicted().movement.grounded) {
            land_shake_.trigger(static_cast<float>(std::max(0.0, -previous_movement_.velocity.y)));
            if (av::sim::tag_scale(client_.predicted().movement) < 1.0) {
                hit_roll_.on_land_tagged(static_cast<float>(std::max(0.0, -previous_movement_.velocity.y)),
                                         hit_roll_.next_phase());
            }
        }
        if (predicted_shot_ && predicted_shot_->melee == av::sim::MeleeAttack::none) {
            fired = true;
            ++shots_;
            shot_errors_.push(av::sim::DrillResult::ErrorSample::from_shot(tick_, *predicted_shot_));
            const auto& state = client_.predicted().movement;
            const auto resolved = av::sim::resolve_weapon_shot(connection_.terrain->projectiles,
                weapons_, loadout_.weapon(), *predicted_shot_, {});
            shot_effects_.add(resolved.pellets, state.view, seconds(), true, {},
                              loadout_.weapon().id, tracer_skins_[active_slot()], predicted_shot_id_,
                              loadout_.gun().viewmodel_burst.index);
            predicted_ids_[predicted_shot_id_ % predicted_ids_.size()] = predicted_shot_id_;
            if (audio) {
                // The own shot sounds now. The server event of a predicted shot stays silent.
                unsigned impacts = 0;
                for (const auto& pellet : resolved.pellets) {
                    const auto* wall = first_wall_impact(pellet);
                    if (!wall || impacts++ >= 4) continue;
                    audio->impact(wall->point,
                                  connection_.terrain->projectiles.material_at(wall->point, wall->normal));
                }
            }
        }
        if (gun_.reloadEndTick || (predicted_shot_ && loadout_.weapon().unscopeAfterShot))
            desired_zoom_ = 0;
        if (round_ && audio) {
            const auto& movement = client_.predicted().movement;
            const auto& latest = client_.latest();
            const auto self = std::ranges::find(latest.players, client_.id(),
                                                &av::net::PlayerState::id);
            const std::size_t local_seat = self != latest.players.end()
                ? static_cast<std::size_t>(self - latest.players.begin()) : 0;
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
            audio->ability_step(state, view, events, tick_,
                                active_local && local_ability.shot,
                                active_local && local_ability.alternate,
                                local_ability.pellets);
            audio->neon_foley(state, view, movement, tick_);
            audio->step(movement, rules_.interpolate(movement, movement, 1),
                        loadout_.weapon(), gun_, shots_, alternate, swaps_,
                        walk_held_ || crouch_held_ || neon_foley_active,
                        state.enabled && state.bladestormActive, neon_foley_active,
                        [this](av::sim::Vec3 feet) {
                            return connection_.terrain
                                ? connection_.terrain->collision.step_surface(feet)
                                : av::unknown_step_surface;
                        });
            local_ability.events.clear();
            local_ability.shot = local_ability.alternate = false;
        }
        input.buttons &= static_cast<std::uint32_t>(MoveButton::crouch) |
                         static_cast<std::uint32_t>(MoveButton::walk);
        if (auto& local = connection_.local) {
            const av::net::SendPacket send_to_peer = [&](av::net::UdpEndpoint to, std::string_view reply) {
                if (to == local_endpoint) client_.receive(reply, tick_);
                else if (to == guest_endpoint && connection_.quick_peer) {
                    (void)connection_.quick_peer->send_packet(reply);
                }
            };
            if (!packet.empty()) local->rooms->receive(local_endpoint, packet, tick_, local_time, send_to_peer);
            (void)local->rooms->step(tick_, send_to_peer);
        } else if (connection_.quick_peer) {
            if (!packet.empty()) (void)connection_.quick_peer->send_packet(packet);
            if (tick_ % av::net::tickRate == 0) {
                const auto report = client_.movement_report();
                if (!report.empty()) (void)connection_.quick_peer->send_packet(report);
                const auto name = client_.arena_name(own_name_);
                if (!name.empty()) (void)connection_.quick_peer->send_packet(name);
            }
        } else if (socket_ && !packet.empty()) {
            (void)socket_->send(connection_.server, packet);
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
    if (audio) audio->set_announcer_volume(player.announcer_volume);
    combat_feedback(audio);
    shot_effects_.expire(seconds());
    const auto active_remote = remote_view();
    bool direct_sight = false;
    if (active_remote && (!duel || duel->phase == av::net::DuelPhase::fight)) {
        av::sim::PlayerState viewer = client_.predicted().movement;
        viewer.view = {view_.yaw * radians, view_.pitch * radians};
        av::sim::PlayerState target;
        target.position = {active_remote->player.x, active_remote->player.y,
                           active_remote->player.z};
        target.crouchAmount = active_remote->crouch;
        const auto* world = connection_.terrain ? &connection_.terrain->projectiles : nullptr;
        direct_sight = av::net::duel_can_see(world, rules_, viewer, target,
            av::net::defaultSightConfig,
            av::net::snapshot_smokes(snapshot.duel, smoke_table_, snapshot.tick));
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

void OnlineSession::combat_feedback(DrillAudio* audio)
{
    using namespace av::net;
    const auto& snapshot = client_.latest();
    const auto self = std::ranges::find(snapshot.players, client_.id(), &PlayerState::id);
    if (!client_.id() || self == snapshot.players.end()) return;
    const auto seat = static_cast<std::size_t>(self - snapshot.players.begin());
    if (combat_generation_ != snapshot.generation) {
        if (client_.in_arena()) reveal_tick_.reset();
        else if (dead_since_[0] || dead_since_[1] || scene_fade_hold_) reveal_tick_ = snapshot.tick;
        combat_generation_ = snapshot.generation;
        shot_holes_ = {};
        combat_participant_ = {};
        death_kill_.reset();
        dead_since_ = {};
        paused_death_tick_.reset();
        scene_fade_hold_ = false;
        kill_streak_ = 0;
        killfeed_.clear();
        last_hit_ = {};
        last_slot_change_seconds_ = seconds();
        inspect_start_.reset();
        melee_inspect_start_ = -1;
        replicated_abilities_ = {};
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
            if (!dead_since_[i]) dead_since_[i] = snapshot.tick;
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
    if (audio) audio->listen(pose);
    const auto positioned = [&](Cue cue, std::string_view weapon, const EventPoint& origin) {
        const auto point = vector(origin);
        auto ray_end = point;
        if (cue != Cue::enemy) ray_end.y += rules_.capsule().radius;
        const bool occluded = audio->bank().occlusion_enabled() && connection_.terrain &&
            !duel_visible(connection_.terrain->projectiles, pose.eye, ray_end);
        if (cue == Cue::step || cue == Cue::land) {
            audio->positioned_step(cue, weapon, point,
                                   connection_.terrain ? connection_.terrain->collision.step_surface(point)
                                                       : av::unknown_step_surface,
                                   occluded);
        } else {
            audio->positioned(cue, weapon, point, occluded);
        }
    };
    const auto enemy_fire = [&](std::string_view weapon, const EventPoint& origin,
                                const EventPoint& direction) {
        const auto point = vector(origin);
        const bool occluded = audio->bank().occlusion_enabled() && connection_.terrain &&
            !duel_visible(connection_.terrain->projectiles, pose.eye, point);
        audio->enemy_fire(weapon, point, vector(direction), occluded);
    };
    for (const auto& event : client_.take_events(tick_)) {
        if (event.generation != snapshot.generation) continue;
        if (const auto* shot = std::get_if<ShotEvent>(&event.payload)) {
            // Knife swings have no bullet trail. HitEvent still drives confirmed hit feedback.
            if (shot->slot == 3) continue;
            const bool predicted = shot->shooter == seat &&
                predicted_ids_[shot->shot % predicted_ids_.size()] == shot->shot;
            const std::string_view weapon = shot->shooter == seat
                ? std::string_view(loadout_.weapon().id)
                : (shot->slot ? remote_slot_weapon(shot->slot - 1) : remote_start_weapon());
            shot_effects_.add_authoritative(*shot, seconds(), predicted, shot->shooter != seat,
                                            weapon);
            if (audio && !predicted && shot->contact && !shot->contactOnly && connection_.terrain) {
                const auto point = vector(shot->impact);
                const auto normal = vector(shot->normal);
                if (glm::dot(normal, normal) > 1e-6) {
                    const bool occluded = audio->bank().occlusion_enabled() &&
                        !duel_visible(connection_.terrain->projectiles, pose.eye, point);
                    audio->impact(point, connection_.terrain->projectiles.material_at(point, normal),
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
                    heard = shot->shot;
                    enemy_fire(weapon, shot->origin, shot->direction);
                }
            }
        } else if (const auto* foley = std::get_if<FoleyEvent>(&event.payload);
                   audio && foley && (foley->seat != seat || client_.watching())) {
            const auto& remote_ability = replicated_abilities_[foley->seat];
            const bool neon_foley_active = remote_ability.state.enabled &&
                remote_ability.state.agent == av::sim::AgentId::neon &&
                remote_ability.state.highGear;
            if (!neon_foley_active || (foley->cue != FoleyCue::jump &&
                                       foley->cue != FoleyCue::land &&
                                       foley->cue != FoleyCue::footstep)) {
                constexpr std::array cues{Cue::jump, Cue::land, Cue::reload, Cue::equip, Cue::step};
                const auto cue = cues[static_cast<unsigned>(foley->cue)];
                const auto slot = snapshot.players[foley->seat].weapon.slot;
                positioned(cue, slot ? remote_slot_weapon(int(slot) - 1) : remote_start_weapon(), foley->position);
            }
        } else if (const auto* hit = std::get_if<HitEvent>(&event.payload);
                   hit && hit->damage && event.generation == snapshot.generation &&
                   event.tick > combat_life_ended_) {
            combat_participant_.record(hit->shooter == seat, static_cast<av::sim::HitZone>(hit->zone),
                                       hit->damage / 100.0);
            if (hit->victim < last_hit_.size()) last_hit_[hit->victim] = LastHit{hit->shot, hit->origin, hit->point};
            if (hit->victim == seat) {
                shot_effects_.damage_from(vector(hit->origin), seconds());
                const auto shooter_slot = hit->shooter < snapshot.players.size() ? snapshot.players[hit->shooter].weapon.slot : 0;
                const auto shooter_weapon = shooter_slot ? remote_slot_weapon(int(shooter_slot) - 1) : remote_start_weapon();
                hit_roll_.on_hit(shooter_weapon, hit->zone == static_cast<std::uint8_t>(av::sim::HitZone::head),
                                 hit_roll_.next_phase());
            } else if (hit->shooter == seat) {
                const auto zone = hit->zone <= static_cast<std::uint8_t>(av::sim::HitZone::legs)
                    ? static_cast<av::sim::HitZone>(hit->zone)
                    : av::sim::HitZone::body;
                const bool head = zone == av::sim::HitZone::head;
                const auto point = vector(hit->point);
                const auto origin = vector(hit->origin);
                const auto delta = point - origin;
                const std::optional<av::sim::Vec3> dir = glm::dot(delta, delta) > 1e-9
                    ? std::optional<av::sim::Vec3>(glm::normalize(delta))
                    : std::nullopt;
                confirmed_hit_until_ = seconds() + .16;
                shot_effects_.confirm_hit(point, zone, dir, true, seconds(), remote_agent_id);
                if (audio && (hit_audio_shot_ != hit->shot || (head && !hit_audio_head_))) {
                    audio->confirm_hit(weapon(), head);
                    hit_audio_shot_ = hit->shot;
                    hit_audio_head_ = head;
                }
            }
        } else if (const auto* kill = std::get_if<KillEvent>(&event.payload)) {
            if (dead_since_[kill->victim]) dead_since_[kill->victim] = event.tick;
            if (kill->victim == seat && dead_since_[seat]) death_kill_ = *kill;
            if (!client_.watching() && kill->killer == seat && !kill->weapon.empty()) {
                kill_streak_ = std::min(kill_streak_ + 1, 5u);
                kills_.push_back({seconds(), kill->headshot, kill_streak_, kill->skin});
                if (audio) audio->confirm_kill(kill->weapon, kill->skin, kill_streak_);
            }
            note_kill(*kill, seat);
        }
    }
    if (audio) {
        const auto remote_seat = 1 - seat;
        const auto& remote = snapshot.players[remote_seat];
        if (remote.id != 0) {
            auto& remote_ability = replicated_abilities_[remote_seat];
            const bool remote_dead = (remote.weapon.slot && remote.weapon.health == 0) ||
                dead_since_[remote_seat].has_value();
            auto state = remote_ability.state;
            auto view = remote_ability.view;
            if (remote_dead) {
                state.enabled = false;
                view.sprinting = view.sliding = false;
            }
            const auto ray_end = remote.movement.position +
                av::sim::Vec3{0, rules_.capsule().radius, 0};
            const bool occluded = audio->bank().occlusion_enabled() && connection_.terrain &&
                !duel_visible(connection_.terrain->projectiles, pose.eye, ray_end);
            const auto events = !remote_dead
                ? std::span<const av::sim::AbilityEvent>(remote_ability.events)
                : std::span<const av::sim::AbilityEvent>{};
            audio->remote_ability_step(remote.id, state, view, events, snapshot.tick,
                                       remote.movement, !remote_dead && remote_ability.shot,
                                       !remote_dead && remote_ability.alternate,
                                       remote_ability.pellets, occluded);
            remote_ability.events.clear();
            remote_ability.shot = remote_ability.alternate = false;
        }
        round_audio(*audio, snapshot);
    }
}

void OnlineSession::round_audio(DrillAudio& audio, const av::net::Snapshot& snapshot)
{
    using av::audio::Cue;
    using av::net::DuelPhase;
    if (!snapshot.duel || !snapshot.duel->round) return;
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
        if (scene_smoke_form_[i] == smoke.form) continue;
        scene_smoke_form_[i] = smoke.form;
        const auto* kind = smoke_table_.find(smoke.agent);
        if (!kind) continue;
        const double age = (static_cast<double>(snapshot.tick) - smoke.form) * av::sim::tick_seconds;
        if (age < 0 || age >= kind->duration + kind->contract) continue;
        audio.scene_smoke({smoke.position[0] / 1000.0, smoke.position[1] / 1000.0,
                           smoke.position[2] / 1000.0}, age);
    }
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
    const auto packet = client_.select_agent(agent);
    if (socket_ && !packet.empty()) (void)socket_->send(connection_.server, packet);
}

void OnlineSession::arena_choice(av::net::ArenaChoice choice, std::uint64_t target)
{
    const auto packet = client_.arena_choice(choice, target);
    if (socket_ && !packet.empty()) {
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

av::sim::MovementPose OnlineSession::render_pose(double a) const
{
    const double interp = std::clamp(a, 0.0, 1.0);
    auto state = client_.predicted().movement;
    const auto feet = client_.local_pose();
    auto previous = previous_movement_;
    previous.position += av::sim::Vec3{feet.x, feet.y, feet.z} - state.position;
    state.position = {feet.x, feet.y, feet.z};
    return rules_.interpolate(previous, state, interp);
}

av::MapCamera OnlineSession::camera(double fov, double a) const
{
    const double interp = std::clamp(a, 0.0, 1.0);
    const auto eye = render_pose(interp).eye;
    const double cam_yaw = std::lerp(previous_gun_.cameraRecoil.yaw, gun_.cameraRecoil.yaw, interp);
    const double cam_pitch = std::lerp(previous_gun_.cameraRecoil.pitch, gun_.cameraRecoil.pitch, interp);
    const double zoom_mag = std::lerp(previous_gun_.zoomMagnification, gun_.zoomMagnification, interp);
    const auto zoom_fov = 2 * std::atan(std::tan(fov * radians / 2) / zoom_mag) / radians;
    const auto shake = land_shake_.sample();
    const auto roll = hit_roll_.sample();
    return {{float(eye.x), float(eye.y) + shake.eye_y_m, float(eye.z)},
            float(view_.yaw * radians + cam_yaw) + roll.yaw_rad,
            float(view_.pitch * radians + cam_pitch) + roll.pitch_rad, float(zoom_fov), shake.roll_rad + roll.roll_rad};
}

av::ViewmodelInput OnlineSession::weapon_view() const
{
    return weapon_view(alpha());
}

av::ViewmodelInput OnlineSession::weapon_view(double a) const
{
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
    const double prev_sec = previous_gun_.tick * av::sim::tick_seconds;
    const double cur_sec = gun_.tick * av::sim::tick_seconds;
    model.seconds = model.equip_seconds = static_cast<float>(std::lerp(prev_sec, cur_sec, interp));
    if (inspect_start_) model.inspect_seconds = static_cast<float>(seconds() - *inspect_start_);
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
    if (gun_.zoomLevel > 0) {
        const auto fov = definition.levels.at(gun_.zoomLevel - 1).viewmodelFovDegrees;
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
    model.zoom_scale = static_cast<float>(1.0 / std::max(1e-3,
        std::lerp(previous_gun_.zoomMagnification, gun_.zoomMagnification, interp)));
    const auto& spray = gun_.zoomLevel > 0 ? gun_.zoom : gun_.hip;
    const auto& spread = spray.spread;
    const double progress = spread.duration > 0 ? 1.0 - spread.remaining / spread.duration : 1.0;
    model.firing_error = static_cast<float>(std::lerp(spread.start, spread.target, progress));
    return model;
}

void OnlineSession::note_kill(const av::net::KillEvent& kill, std::size_t seat)
{
    if (kill.weapon.empty() || kill.killer > 1 || kill.victim > 1 || kill.killer == kill.victim) return;
    const auto name = [&](std::size_t who) -> std::string {
        if (client_.in_arena()) {
            const auto id = who == seat && client_.watching() ? client_.watching() :
                client_.latest().players[who].id;
            const auto& rows = client_.roster();
            const auto row = std::ranges::find(rows, id, &av::net::ArenaRow::session);
            if (row != rows.end() && !row->name.empty()) return row->name;
            if (client_.watching()) return std::format("Player {:04X}", id & 0xffff);
        }
        if (who == seat) return own_name_.empty() ? "Player" : own_name_;
        if (!opponent_name_.empty()) return opponent_name_;
        return connection_.bot || connection_.local ? "Bot" : "Opponent";
    };
    KillFeedEntry entry;
    entry.killer_name = name(kill.killer);
    entry.victim_name = name(kill.victim);
    const auto look = [&](std::size_t who) {
        const auto id = agent(who != seat);
        return id == av::sim::AgentId::none ? duel_agent_id : av::sim::agent_name(id);
    };
    entry.killer_agent = look(kill.killer);
    entry.victim_agent = look(kill.victim);
    entry.killer_side = kill.killer == seat ? KillFeedSide::self : KillFeedSide::enemy;
    entry.victim_side = kill.victim == seat ? KillFeedSide::self : KillFeedSide::enemy;
    entry.weapon = kill.weapon;
    entry.headshot = kill.headshot;
    if (const auto& hit = last_hit_[kill.victim]) {
        const auto& holes = shot_holes_[hit->shot % shot_holes_.size()];
        if (holes.shot == hit->shot) {
            entry.wallbang = killfeed::through_wall(hit->origin, hit->point, holes.points);
        }
    }
    entry.start = seconds();
    killfeed_.push_back(std::move(entry));
    if (killfeed_.size() > 16) killfeed_.erase(killfeed_.begin());
}

SessionPresentation OnlineSession::presentation(
    const av::MapCamera& camera, const std::optional<av::net::RemoteView>& remote) const
{
    SessionPresentation out(loadout_.weapon(), gun_, active_slot());
    out.effects = &shot_effects_;
    out.crosshair.hit = seconds() < confirmed_hit_until_;
    out.kills = kills_;
    out.hud.killfeed = killfeed::rows(killfeed_, seconds());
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
    out.damage_angle = shot_effects_.damage_angle(camera, seconds());
    auto& h = out.hud;
    const auto& kit = ability_view();
    h.agent = kit.agent;
    h.abilities_enabled = kit.enabled;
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
            slots[2] = {1, 1, true, kit.highGear || kit.sprinting, kit.sliding, "E"};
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
        default: break;
        }
    }
    h.shot_errors = shot_errors_;
    h.map_id = map();
    h.player_x = camera.eye[0];
    h.player_z = camera.eye[2];
    h.player_yaw = camera.yaw;
    h.hud_time_seconds = seconds();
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
    const auto& snapshot = client_.latest();
    if (const auto self = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
        self != snapshot.players.end() && self->weapon.slot != 0) {
        h.health = static_cast<int>(std::ceil(self->weapon.health / 100.0));
        h.armor = static_cast<int>(std::ceil(self->weapon.armor / 100.0));
        double max_armor = 0.0;
        if (const auto found = loadout_armor_.find(start_weapon()); found != loadout_armor_.end()) {
            max_armor = found->second;
        } else if (*h.armor > 25) {
            max_armor = 50.0;
        } else if (*h.armor > 0) {
            max_armor = 25.0;
        }
        h.armor_type = max_armor >= 50.0 ? IngameHudData::ArmorType::heavy
                     : max_armor > 0.0   ? IngameHudData::ArmorType::light
                                         : IngameHudData::ArmorType::none;
        const auto seat = static_cast<std::size_t>(self - snapshot.players.begin());
        if (!client_.watching() && dead_since_[seat] &&
            (!snapshot.duel || snapshot.duel->phase != av::net::DuelPhase::complete)) {
            const auto& enemy = snapshot.players[1 - seat];
            const auto beginning = snapshot.duel && snapshot.duel->deathTick
                ? snapshot.duel->deathTick : *dead_since_[seat];
            const auto now = paused_death_tick_.value_or(snapshot.tick);
            out.death_age = now >= beginning ? (now - beginning) * av::sim::tick_seconds : 0;
            auto& report = out.combat_report.emplace();
            report.active = true;
            auto row = combat_participant_;
            row.player_name = !opponent_name_.empty() ? opponent_name_ :
                connection_.bot || connection_.local ? "Bot" : "Opponent";
            if (snapshot.duel) {
                row.agent_id = agent(true) == av::sim::AgentId::none ?
                    duel_agent_id : av::sim::agent_name(agent(true));
                row.agent_name = combat_display_name(row.agent_id);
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
            } else {
                report.killer_player_name = "Environment";
            }
            if (enemy.id) report.opponents.push_back(std::move(row));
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
    h.timer_seconds = snapshot.tick * av::sim::tick_seconds;
    if (snapshot.duel) {
        const auto& duel = *snapshot.duel;
        h.show_scores = true;
        h.left_score = duel.score[duel.slot];
        h.right_score = duel.score[1 - duel.slot];
        h.timer_seconds = duel.deadline > snapshot.tick
            ? std::ceil((duel.deadline - snapshot.tick) * av::sim::tick_seconds) : 0;
        const double age = snapshot.tick >= round_start_tick_
            ? (snapshot.tick - round_start_tick_) * av::sim::tick_seconds : 0.0;
        if (duel.round != 0 && (duel.phase == av::net::DuelPhase::freeze
            || (duel.phase == av::net::DuelPhase::fight && age < 2.5))) {
            h.pulses.push_back({static_cast<float>(round_spawn_.x),
                                static_cast<float>(round_spawn_.z), 0.f,
                                static_cast<float>(age), false});
            h.pulses.push_back({duel.enemyPulse[0] / 1000.f, duel.enemyPulse[1] / 1000.f,
                                6.0f, static_cast<float>(age), true});
        }
    }
    const auto self = std::ranges::find(snapshot.players, client_.id(), &av::net::PlayerState::id);
    if (self != snapshot.players.end()) {
        const auto seat = static_cast<std::size_t>(self - snapshot.players.begin());
        const bool self_alive = !dead_since_[seat] && self->weapon.health > 0;
        const auto self_kind = h.agent != av::sim::AgentId::none
            ? portrait_for_agent(h.agent)
            : HudPortraitKind::kayo;
        h.ally_portraits.push_back({self_kind, self_alive});
        for (std::size_t i = 0; i < snapshot.players.size(); ++i) {
            const auto& p = snapshot.players[i];
            if (p.id == 0 || p.id == client_.id()) {
                continue;
            }
            const bool enemy_alive = !dead_since_[i] && p.weapon.health > 0;
            h.enemy_portraits.push_back({agent(true) == av::sim::AgentId::none ?
                HudPortraitKind::kayo : portrait_for_agent(agent(true)), enemy_alive});
        }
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

std::optional<av::net::RemoteView> OnlineSession::remote_view() const
{
    const auto fraction = static_cast<std::uint16_t>(std::clamp(ticks_.alpha() * 65536, 0.0, 65535.0));
    return client_.remote_view(fraction);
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

void OnlineSession::stage_map(std::uint32_t loadId, std::string map,
                              std::shared_ptr<av::net::MovementMap> terrain)
{
    const auto& duel = client_.latest().duel;
    if (!duel || duel->phase != av::net::DuelPhase::loading || duel->loadId != loadId ||
        duel->loadingMap != map) return;
    staged_map_ = StagedMap{loadId, std::move(map), std::move(terrain)};
    client_.map_ready(loadId);
}

void OnlineSession::fail_map_load(std::uint32_t load_id)
{
    const auto& duel = client_.latest().duel;
    if (duel && duel->phase == av::net::DuelPhase::loading && duel->loadId == load_id) {
        if (staged_map_ && staged_map_->load_id == load_id) {
            staged_map_.reset();
        }
        client_.map_ready(load_id, false);
    }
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
    using av::net::DuelPhase;
    const auto& snapshot = client_.latest();
    if (duel_sync_ == DuelSync::reconnecting || duel_sync_ == DuelSync::admitting) {
        return "Reconnecting";
    }
    if (duel_sync_ == DuelSync::finishing) return "Loading results";
    if (duel_sync_ == DuelSync::expired || client_.status() == av::net::Client::Status::timedOut) {
        return "Connection lost";
    }
    if (!client_.snapshot_count()) return "Connecting";
    if (client_.watching()) {
        const auto& rows = client_.roster();
        const auto target = std::ranges::find(rows, client_.watching(), &av::net::ArenaRow::session);
        const auto name = target != rows.end() && !target->name.empty() ? target->name :
            std::format("Player {:04X}", client_.watching() & 0xffff);
        return std::format("Watching {} | Tab to switch | Esc to queue", name);
    }
    if (snapshot.arenaWaiting) return snapshot.duel ? "Bot practice | Tab to switch" : "Free roam | Queued | Hold Tab for practice or watch";
    if (!snapshot.duel) return "PvP";
    const auto& duel = *snapshot.duel;
    if (duel.phase == DuelPhase::waiting) {
        const auto& name = opponent_name_.empty() ? std::string("opponent") : opponent_name_;
        return std::format("Waiting for {}", name);
    }
    if (duel.phase == DuelPhase::loading) return "Loading map";
    if (duel.phase == DuelPhase::paused) {
        if (duel.deadline > snapshot.tick) {
            const auto seconds = (duel.deadline - snapshot.tick) * av::sim::tick_seconds;
            return std::format("Resuming in {:.1f} s", seconds);
        }
        return "Paused";
    }
    const auto you = duel.slot;
    const auto round = duel.sceneLimit > 0
        ? std::format("Scene {} / {}", duel.round, duel.sceneLimit)
        : std::format("Scene {}", duel.round);
    std::string suffix;
    if (map_failure_until_ > tick_) suffix += " | Map change failed";
    else if (!queued_map_.empty() && queued_map_ != duel.map) {
        suffix += " | Map change queued for the next scene";
    }
    if (flag_notice_until_ > tick_ && !flag_notice_.empty()) suffix += " | " + flag_notice_;
    if (duel.votes && (duel.phase == DuelPhase::freeze || duel.phase == DuelPhase::fight)) {
        const auto votes = static_cast<unsigned>((duel.votes & 1) + ((duel.votes >> 1) & 1));
        suffix += std::format(" | Skip vote {}/2", votes);
    }
    if (duel.phase == DuelPhase::complete) return "Match complete | " + round;
    if (duel.phase == DuelPhase::death || duel.phase == DuelPhase::result) {
        const auto& result = duel.result;
        const auto outcome = result.reason == av::net::DuelEnd::skipped ? "Round skipped" :
                             result.reason == av::net::DuelEnd::timeout ? "Time" :
                             !result.winner ? "Round drawn" :
                             result.winner == you + 1 ? "Round won" : "Round lost";
        auto text = std::format("{} | {} | {:.0f} damage | {:.2f} s", outcome, round,
                                result.damage[you] / 100.0, result.duration * av::sim::tick_seconds);
        if (result.reaction[you] != av::net::missingReaction) {
            text += std::format(" | {:.0f} ms reaction",
                                result.reaction[you] * av::sim::tick_seconds * 1000);
        }
        return text + suffix;
    }
    if (duel.phase == DuelPhase::freeze) {
        const auto seconds = (duel.deadline > snapshot.tick ? duel.deadline - snapshot.tick : 0) *
                             av::sim::tick_seconds;
        return std::format("Get ready | {} | {:.1f} s", round, seconds) + suffix;
    }
    return round + suffix;
}

namespace {

std::string trim_copy(std::string_view value)
{
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' ||
                              value.front() == '\r' || value.front() == '\n')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' ||
                              value.back() == '\r' || value.back() == '\n')) {
        value.remove_suffix(1);
    }
    return std::string(value);
}

std::string normalize_fingerprint_text(std::string_view value)
{
    const auto trimmed = trim_copy(value);
    if (trimmed.size() != 8 + 95 || !trimmed.starts_with("sha-256 ")) {
        throw std::runtime_error("Invalid DTLS fingerprint");
    }
    std::string out = "sha-256 ";
    for (std::size_t i = 8; i < trimmed.size(); ++i) {
        const char ch = trimmed[i];
        const std::size_t pos = (i - 8) % 3;
        if (pos == 2) {
            if (ch != ':') throw std::runtime_error("Invalid DTLS fingerprint");
            out.push_back(':');
        } else {
            const auto uch = static_cast<unsigned char>(ch);
            if (!std::isxdigit(uch)) throw std::runtime_error("Invalid DTLS fingerprint");
            out.push_back(static_cast<char>(std::toupper(uch)));
        }
    }
    return out;
}

std::string extract_sdp_fingerprint(std::string_view sdp)
{
    std::string found;
    std::size_t pos = 0;
    while (pos < sdp.size()) {
        const auto end = sdp.find('\n', pos);
        auto line = end == std::string_view::npos ? sdp.substr(pos) : sdp.substr(pos, end - pos);
        pos = end == std::string_view::npos ? sdp.size() : end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        constexpr std::string_view prefix = "a=fingerprint:";
        if (line.starts_with(prefix)) {
            auto fp = normalize_fingerprint_text(line.substr(prefix.size()));
            if (!found.empty() && found != fp) {
                throw std::runtime_error("Inconsistent DTLS fingerprint in SDP");
            }
            found = std::move(fp);
        }
    }
    if (found.empty()) throw std::runtime_error("Missing DTLS fingerprint in SDP");
    return found;
}

std::vector<std::string> parse_ice_urls(const nlohmann::json& list)
{
    std::vector<std::string> urls;
    if (!list.is_array()) return urls;
    for (const auto& entry : list) {
        if (!entry.is_object() || !entry.contains("urls")) continue;
        std::vector<std::string> raw;
        if (entry["urls"].is_string()) {
            raw.push_back(entry["urls"].get<std::string>());
        } else if (entry["urls"].is_array()) {
            for (const auto& u : entry["urls"]) {
                if (u.is_string()) raw.push_back(u.get<std::string>());
            }
        }
        const auto user = entry.value("username", std::string{});
        const auto pass = entry.value("credential", std::string{});
        for (const auto& u : raw) {
            if (!user.empty() && !pass.empty() &&
                (u.starts_with("turn:") || u.starts_with("turns:"))) {
                const auto colon = u.find(':');
                urls.push_back(u.substr(0, colon + 1) + user + ":" + pass + "@" + u.substr(colon + 1));
            } else {
                urls.push_back(u);
            }
        }
    }
    return urls;
}

nlohmann::json quick_lobby_request(const std::filesystem::path& root, const nlohmann::json& command,
                                   std::wstring_view lobby_override)
{
    Lobby lobby(root, lobby_override);
    const auto op = command.value("op", std::string{});
    if (op == "ice" || op == "host" || op == "join") lobby.check_protocols();
    return lobby.post(L"/quick", command);
}

} // namespace

bool valid_quick_invite(std::string_view value)
{
    try {
        (void)parse_quick_invite(value);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::string parse_quick_invite(std::string_view value)
{
    auto trimmed = trim_copy(value);
    constexpr std::string_view prefix = "aimval://quick/";
    if (trimmed.starts_with(prefix)) trimmed.erase(0, prefix.size());
    if (trimmed.size() < 20 || trimmed.size() > 64) {
        throw std::runtime_error("Invalid quick invite");
    }
    for (const char ch : trimmed) {
        const auto uch = static_cast<unsigned char>(ch);
        if (!std::isalnum(uch) && ch != '-' && ch != '_') {
            throw std::runtime_error("Invalid quick invite");
        }
    }
    return trimmed;
}

RoomConnection connect_quick_local_duel(
    const std::filesystem::path& root, std::string map, std::string weapon,
    std::shared_ptr<QuickPeer> peer, av::net::RoomToken& guest_token_out,
    std::shared_ptr<av::net::MovementMap> terrain, std::optional<std::uint32_t> seed)
{
    using namespace av::net;
    if (!map_assets(map)) throw std::runtime_error("Unsupported Duel map");
    if (!valid_room_loadout(weapon)) throw std::runtime_error("Invalid duel weapon");
    const auto data = root / "data";
    auto stages = load_duel_setups(data / "duels", map, false);
    if (stages.empty()) {
        throw std::runtime_error("No approved local duel scenes for this map");
    }
    if (!terrain) terrain = load_online_terrain(root, map);
    auto setups = std::make_shared<std::vector<DuelSetup>>(std::move(stages));
    auto duel_rules = std::make_shared<DuelRules>(data / "rulesets");
    auto local = std::make_shared<LocalDuel>();
    find_duel_peeks(*setups, *terrain, local->rules);
    const auto* movement = &local->rules;
    const auto secret = random_secret();
    const auto effective_weapon = weapon.empty() ? std::string("vandal") : weapon;
    const auto factory = [terrain, movement, duel_rules, setups, effective_weapon, seed](
                             std::string_view, std::string_view) {
        return make_duel_simulation(terrain, *movement, duel_rules, setups,
                                    seed ? *seed : std::random_device{}(), effective_weapon);
    };
    local->rooms = std::make_unique<Rooms>(1, secret, factory, RewindMode::enabled);
    std::string reply;
    const SendPacket receive = [&](UdpEndpoint, std::string_view bytes) { reply = bytes; };
    const auto nonce = random_tag();
    local->rooms->admin(local_endpoint, hello(Kind::adminHello, nonce), 0, receive);
    Reader reader(reply);
    if (read_kind(reader) != Kind::adminChallenge) {
        throw std::runtime_error("Quick host room handshake failed");
    }
    const auto proof = read_challenge(reader);
    if (!proof) throw std::runtime_error("Quick host room handshake failed");
    const auto host_seat = random_tag();
    auto guest_seat = random_tag();
    while (guest_seat == host_seat) guest_seat = random_tag();
    local->rooms->admin(local_endpoint, create_room_request(
        *proof, secret, map, "duels", {}, {host_seat, guest_seat}), 0, receive);
    reader = Reader(reply);
    Tag reply_nonce{}, id{};
    if (read_kind(reader) != Kind::roomCreated || !reader.get(reply_nonce) ||
        reply_nonce != nonce || !reader.get(id) || id == Tag{}) {
        throw std::runtime_error("Could not start Quick Host room");
    }
    guest_token_out = issue_token(secret, id, local_time + 60, guest_seat);
    return {{}, std::move(map), "duels", effective_weapon,
            issue_token(secret, id, local_time + 60, host_seat),
            {}, std::move(terrain), std::move(local), {}, false, {}, std::move(peer)};
}

struct QuickPeer::Impl {
    std::mutex mutex;
    int pc{0};
    int dc{0};
    int ctrl_dc{0};
    bool is_host{};
    std::atomic_bool open{false};
    std::atomic_bool ctrl_open{false};
    std::atomic_bool closed{false};
    std::atomic_size_t dropped{0};
    std::deque<std::string> inbound;
    std::optional<av::net::RoomToken> guest_token;
    std::chrono::steady_clock::time_point rate_window{};
    std::size_t rate_count{};

    static void RTC_API on_dc_open(int, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (self) self->open.store(true);
    }

    static void RTC_API on_ctrl_open(int, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (self) self->ctrl_open.store(true);
    }

    static void RTC_API on_dc_closed(int, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (!self) return;
        self->open.store(false);
        self->closed.store(true);
    }

    static void RTC_API on_dc_error(int, const char*, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (!self) return;
        self->open.store(false);
        self->closed.store(true);
    }

    static void RTC_API on_dc_message(int, const char* message, int size, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (!self || !message || size < 2 || size > static_cast<int>(maxPacketBytes + 1)) {
            if (self) self->dropped.fetch_add(1);
            return;
        }
        const auto type = static_cast<std::uint8_t>(message[0]);
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(self->mutex);
        if (self->rate_window == std::chrono::steady_clock::time_point{} ||
            now - self->rate_window >= std::chrono::seconds(1)) {
            self->rate_window = now;
            self->rate_count = 0;
        }
        if (++self->rate_count > maxPacketsPerSecond) {
            self->dropped.fetch_add(1);
            return;
        }
        if (type == quick_msg_packet) {
            if (self->inbound.size() >= maxQueueDepth) {
                self->dropped.fetch_add(1);
                return;
            }
            self->inbound.emplace_back(message + 1, static_cast<std::size_t>(size - 1));
        } else if (type == quick_msg_token && !self->is_host && !self->guest_token &&
                   size == static_cast<int>(1 + quick_token_bytes)) {
            av::net::Reader reader({message + 1, quick_token_bytes});
            if (auto token = av::net::read_token(reader)) self->guest_token = *token;
            else self->dropped.fetch_add(1);
        } else {
            self->dropped.fetch_add(1);
        }
    }

    void attach_channel(int channel)
    {
        {
            std::lock_guard lock(mutex);
            dc = channel;
        }
        rtcSetUserPointer(channel, this);
        rtcSetOpenCallback(channel, on_dc_open);
        rtcSetClosedCallback(channel, on_dc_closed);
        rtcSetErrorCallback(channel, on_dc_error);
        rtcSetMessageCallback(channel, on_dc_message);
        if (rtcIsOpen(channel)) open.store(true);
    }

    void attach_ctrl_channel(int channel)
    {
        {
            std::lock_guard lock(mutex);
            ctrl_dc = channel;
        }
        rtcSetUserPointer(channel, this);
        rtcSetOpenCallback(channel, on_ctrl_open);
        rtcSetClosedCallback(channel, on_dc_closed);
        rtcSetErrorCallback(channel, on_dc_error);
        rtcSetMessageCallback(channel, on_dc_message);
        if (rtcIsOpen(channel)) ctrl_open.store(true);
    }
};

QuickPeer::QuickPeer() : impl_(std::make_unique<Impl>()) {}

QuickPeer::~QuickPeer() { close(); }

bool QuickPeer::send_packet(std::string_view bytes)
{
    if (!impl_ || !impl_->open.load() || impl_->closed.load() ||
        bytes.empty() || bytes.size() > maxPacketBytes) {
        return false;
    }
    int dc = 0;
    {
        std::lock_guard lock(impl_->mutex);
        dc = impl_->dc;
    }
    if (dc <= 0 || !rtcIsOpen(dc)) return false;
    std::string message;
    message.reserve(1 + bytes.size());
    message.push_back(static_cast<char>(quick_msg_packet));
    message.append(bytes);
    return rtcSendMessage(dc, message.data(), static_cast<int>(message.size())) >= 0;
}

bool QuickPeer::send_token(const av::net::RoomToken& token)
{
    if (!impl_ || !impl_->open.load() || impl_->closed.load()) return false;
    int dc = 0;
    {
        std::lock_guard lock(impl_->mutex);
        dc = impl_->dc;
    }
    if (dc <= 0 || !rtcIsOpen(dc)) return false;
    av::net::Writer writer;
    av::net::write_token(writer, token);
    if (writer.data.size() != quick_token_bytes) return false;
    std::string message;
    message.reserve(1 + writer.data.size());
    message.push_back(static_cast<char>(quick_msg_token));
    message.append(writer.data);
    return rtcSendMessage(dc, message.data(), static_cast<int>(message.size())) >= 0;
}

void QuickPeer::drain_packets(std::vector<std::string>& out)
{
    if (!impl_) return;
    std::lock_guard lock(impl_->mutex);
    while (!impl_->inbound.empty()) {
        out.push_back(std::move(impl_->inbound.front()));
        impl_->inbound.pop_front();
    }
}

std::optional<av::net::RoomToken> QuickPeer::take_guest_token()
{
    if (!impl_) return std::nullopt;
    std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->guest_token, std::nullopt);
}

bool QuickPeer::is_open() const { return impl_ && impl_->open.load() && impl_->ctrl_open.load(); }
bool QuickPeer::is_closed() const { return !impl_ || impl_->closed.load(); }
std::size_t QuickPeer::dropped_packets() const { return impl_ ? impl_->dropped.load() : 0; }

void QuickPeer::close()
{
    if (!impl_) return;
    impl_->open.store(false);
    impl_->ctrl_open.store(false);
    impl_->closed.store(true);
    int dc = 0;
    int ctrl = 0;
    int pc = 0;
    {
        std::lock_guard lock(impl_->mutex);
        dc = std::exchange(impl_->dc, 0);
        ctrl = std::exchange(impl_->ctrl_dc, 0);
        pc = std::exchange(impl_->pc, 0);
    }
    for (int ch : {dc, ctrl}) {
        if (ch > 0) {
            rtcSetOpenCallback(ch, nullptr);
            rtcSetClosedCallback(ch, nullptr);
            rtcSetErrorCallback(ch, nullptr);
            rtcSetMessageCallback(ch, nullptr);
            rtcClose(ch);
            rtcDeleteDataChannel(ch);
        }
    }
    if (pc > 0) {
        rtcSetDataChannelCallback(pc, nullptr);
        rtcSetLocalDescriptionCallback(pc, nullptr);
        rtcSetLocalCandidateCallback(pc, nullptr);
        rtcSetStateChangeCallback(pc, nullptr);
        rtcClosePeerConnection(pc);
        rtcDeletePeerConnection(pc);
    }
}

struct QuickHostSession::Impl {
    Role role{Role::host};
    State state{State::idle};
    std::filesystem::path root;
    std::wstring lobby_override;
    std::string name;
    int color{};
    std::string map;
    std::string weapon{"vandal"};
    std::string invite;
    std::string ticket;
    std::string opponent_name;
    int opponent_color{1};
    std::string expected_remote_fp;
    std::string status_text;
    std::string error;

    std::shared_ptr<QuickPeer> peer;
    std::mutex sig_mutex;
    std::vector<std::string> pending_candidates;
    std::size_t remote_cursor{};
    bool remote_desc_set{};
    bool answer_sent{};
    bool local_offer_sent{};
    std::string local_offer_sdp;
    std::string local_fp;

    std::future<nlohmann::json> rpc;
    std::string rpc_op;
    std::chrono::steady_clock::time_point next_poll{};
    std::chrono::steady_clock::time_point deadline{};
    std::optional<RoomConnection> ready_connection;

    static void RTC_API on_local_description(int, const char* sdp, const char*, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (!self || !sdp) return;
        try {
            auto fp = extract_sdp_fingerprint(sdp);
            std::lock_guard lock(self->sig_mutex);
            self->local_fp = std::move(fp);
            self->local_offer_sdp = sdp;
        } catch (const std::exception&) {
        }
    }

    static void RTC_API on_local_candidate(int, const char* cand, const char*, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (!self || !cand) return;
        std::lock_guard lock(self->sig_mutex);
        if (self->pending_candidates.size() < 32) {
            self->pending_candidates.emplace_back(cand);
        }
    }

    static void RTC_API on_state_change(int, rtcState pc_state, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (!self || !self->peer) return;
        if (pc_state == RTC_FAILED || pc_state == RTC_CLOSED) {
            self->peer->impl_->open.store(false);
            self->peer->impl_->closed.store(true);
        }
    }

    static void RTC_API on_data_channel(int, int dc, void* ptr)
    {
        auto* self = static_cast<Impl*>(ptr);
        if (!self || !self->peer || dc <= 0) return;
        self->peer->impl_->attach_channel(dc);
        self->peer->impl_->ctrl_open.store(true);
    }

    int create_pc(const std::vector<std::string>& ice_urls)
    {
        std::vector<const char*> ptrs;
        ptrs.reserve(ice_urls.size());
        for (const auto& u : ice_urls) ptrs.push_back(u.c_str());

        rtcConfiguration config{};
        config.iceServers = ptrs.empty() ? nullptr : ptrs.data();
        config.iceServersCount = static_cast<int>(ptrs.size());
        config.maxMessageSize = static_cast<int>(QuickPeer::maxPacketBytes + 16);

        const int pc = rtcCreatePeerConnection(&config);
        if (pc <= 0) throw std::runtime_error("Could not create WebRTC peer connection");
        peer->impl_->pc = pc;
        rtcSetUserPointer(pc, this);
        rtcSetLocalDescriptionCallback(pc, on_local_description);
        rtcSetLocalCandidateCallback(pc, on_local_candidate);
        rtcSetStateChangeCallback(pc, on_state_change);
        if (role == Role::guest) rtcSetDataChannelCallback(pc, on_data_channel);
        return pc;
    }

    void create_channels(int pc)
    {
        rtcDataChannelInit dc_init{};
        dc_init.reliability.unordered = true;
        dc_init.reliability.unreliable = true;
        dc_init.reliability.maxRetransmits = 0;
        const int dc = rtcCreateDataChannelEx(pc, "aimval-duel", &dc_init);
        if (dc <= 0) throw std::runtime_error("Could not create WebRTC data channel");
        peer->impl_->attach_channel(dc);
        peer->impl_->ctrl_open.store(true);
    }
};

QuickHostSession::QuickHostSession() = default;

QuickHostSession::~QuickHostSession() { cancel(); }

void QuickHostSession::start_host(const std::filesystem::path& root, RoomRequest request,
                                  std::string name, int color, std::wstring_view lobby_override)
{
    cancel();
    impl_ = std::make_unique<Impl>();
    auto& s = *impl_;
    s.role = Role::host;
    s.root = root;
    s.lobby_override = std::wstring(lobby_override);
    s.name = std::move(name);
    s.color = std::clamp(color, 0, 7);
    s.map = std::move(request.map);
    s.weapon = request.weapon.empty() ? std::string("vandal") : std::move(request.weapon);

    if (!av::net::map_assets(s.map) || !valid_room_loadout(s.weapon)) {
        s.state = State::failed;
        s.error = "Unsupported Quick Host map or weapon";
        return;
    }
    if (av::net::load_duel_setups(root / "data/duels", s.map, false).empty()) {
        s.state = State::failed;
        s.error = "No approved local duel scenes for this map";
        return;
    }

    s.state = State::hosting;
    s.status_text = "Preparing Quick Host...";
    s.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    s.rpc_op = "ice";
    s.rpc = std::async(std::launch::async, quick_lobby_request, s.root,
                       nlohmann::json{{"op", "ice"}}, s.lobby_override);
}

void QuickHostSession::start_join(const std::filesystem::path& root, std::string invite,
                                  std::string name, int color, std::wstring_view lobby_override)
{
    cancel();
    impl_ = std::make_unique<Impl>();
    auto& s = *impl_;
    s.role = Role::guest;
    s.root = root;
    s.lobby_override = std::wstring(lobby_override);
    s.name = std::move(name);
    s.color = std::clamp(color, 0, 7);

    try {
        s.invite = parse_quick_invite(invite);
    } catch (const std::exception& failure) {
        s.state = State::failed;
        s.error = failure.what();
        return;
    }

    s.state = State::joining;
    s.status_text = "Joining Quick Host...";
    s.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    s.rpc_op = "join";
    nlohmann::json payload{{"op", "join"}, {"invite", s.invite}, {"name", s.name}, {"color", s.color}};
    s.rpc = std::async(std::launch::async, quick_lobby_request, s.root, std::move(payload), s.lobby_override);
}

void QuickHostSession::poll()
{
    if (!impl_) return;
    auto& s = *impl_;
    if (s.state == State::idle || s.state == State::connected ||
        s.state == State::failed || s.state == State::closed) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (now >= s.deadline) {
        s.state = State::failed;
        s.error = "Quick Host connection timed out";
        if (s.peer) s.peer->close();
        return;
    }
    if (s.peer && s.peer->is_closed()) {
        s.state = State::failed;
        s.error = "Peer connection closed";
        return;
    }

    if (s.rpc.valid() && s.rpc.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto op = std::exchange(s.rpc_op, {});
        try {
            const auto response = s.rpc.get();
            if (response.value("closed", false)) {
                s.state = State::failed;
                s.error = "Quick Host session closed";
                if (s.peer) s.peer->close();
                return;
            }
            if (op == "ice") {
                const auto ice_urls = parse_ice_urls(response.value("iceServers", nlohmann::json::array()));
                s.peer = std::make_shared<QuickPeer>();
                s.peer->impl_->is_host = true;
                const int pc = s.create_pc(ice_urls);
                s.create_channels(pc);
                if (rtcSetLocalDescription(pc, nullptr) < 0) {
                    throw std::runtime_error("Could not generate WebRTC offer");
                }
                s.status_text = "Creating Quick Host invite...";
            } else if (op == "host") {
                s.invite = response.at("invite").get<std::string>();
                s.ticket = response.at("hostTicket").get<std::string>();
                s.status_text = "Waiting for peer...";
                s.next_poll = now + std::chrono::milliseconds(400);
            } else if (op == "join") {
                s.ticket = response.at("guestTicket").get<std::string>();
                s.map = response.at("map").get<std::string>();
                s.weapon = response.at("weapon").get<std::string>();
                s.opponent_name = response.at("hostName").get<std::string>();
                s.opponent_color = std::clamp(response.value("hostColor", 0), 0, 7);
                s.expected_remote_fp = normalize_fingerprint_text(
                    response.at("hostFingerprint").get<std::string>());
                if (!av::net::map_assets(s.map) || !valid_room_loadout(s.weapon)) {
                    throw std::runtime_error("Unsupported Quick Host map or weapon");
                }
                const auto offer_sdp = response.at("offer").get<std::string>();
                if (extract_sdp_fingerprint(offer_sdp) != s.expected_remote_fp) {
                    throw std::runtime_error("Host DTLS fingerprint mismatch");
                }

                const auto ice_urls = parse_ice_urls(response.value("iceServers", nlohmann::json::array()));
                s.peer = std::make_shared<QuickPeer>();
                s.peer->impl_->is_host = false;
                const int pc = s.create_pc(ice_urls);
                if (rtcSetRemoteDescription(pc, offer_sdp.c_str(), "offer") < 0) {
                    throw std::runtime_error("Could not apply host WebRTC offer");
                }
                s.remote_desc_set = true;
                if (response.contains("candidates") && response["candidates"].is_array()) {
                    for (const auto& cand : response["candidates"]) {
                        if (cand.is_string()) {
                            const auto c = cand.get<std::string>();
                            (void)rtcAddRemoteCandidate(pc, c.c_str(), nullptr);
                        }
                    }
                    s.remote_cursor = response["candidates"].size();
                }
                s.state = State::connecting;
                s.status_text = "Connecting to host...";
                s.deadline = now + std::chrono::seconds(30);
                s.next_poll = now;
            } else if (op == "poll") {
                if (s.role == Role::host && response.value("claimed", false)) {
                    if (s.state == State::hosting) {
                        s.state = State::connecting;
                        s.deadline = now + std::chrono::seconds(30);
                        s.status_text = "Connecting to peer...";
                    }
                    s.opponent_name = response.value("guestName", std::string("Opponent"));
                    s.opponent_color = std::clamp(response.value("guestColor", 1), 0, 7);
                    if (!s.remote_desc_set && response.contains("answer") &&
                        response.contains("guestFingerprint")) {
                        s.expected_remote_fp = normalize_fingerprint_text(
                            response.at("guestFingerprint").get<std::string>());
                        const auto answer_sdp = response.at("answer").get<std::string>();
                        if (extract_sdp_fingerprint(answer_sdp) != s.expected_remote_fp) {
                            throw std::runtime_error("Peer DTLS fingerprint mismatch");
                        }
                        if (rtcSetRemoteDescription(s.peer->impl_->pc, answer_sdp.c_str(), "answer") < 0) {
                            throw std::runtime_error("Could not apply peer WebRTC answer");
                        }
                        s.remote_desc_set = true;
                    }
                }
                if (s.remote_desc_set && response.contains("candidates") &&
                    response["candidates"].is_array()) {
                    for (const auto& cand : response["candidates"]) {
                        if (cand.is_string()) {
                            const auto c = cand.get<std::string>();
                            (void)rtcAddRemoteCandidate(s.peer->impl_->pc, c.c_str(), nullptr);
                        }
                    }
                    s.remote_cursor = response.value("nextCursor", s.remote_cursor);
                }
                s.next_poll = now + std::chrono::milliseconds(400);
            } else if (op == "signal") {
                s.next_poll = now + std::chrono::milliseconds(200);
            }
        } catch (const std::exception& failure) {
            s.state = State::failed;
            s.error = failure.what();
            if (s.peer) s.peer->close();
            return;
        }
    }

    if (s.role == Role::host && !s.local_offer_sent && !s.rpc.valid() && s.peer) {
        std::string offer_sdp;
        std::string fp;
        std::vector<std::string> initial_candidates;
        {
            std::lock_guard lock(s.sig_mutex);
            offer_sdp = s.local_offer_sdp;
            fp = s.local_fp;
            if (!offer_sdp.empty() && !fp.empty()) {
                initial_candidates.swap(s.pending_candidates);
            }
        }
        if (!offer_sdp.empty() && !fp.empty()) {
            s.local_offer_sent = true;
            s.rpc_op = "host";
            nlohmann::json payload{
                {"op", "host"},
                {"name", s.name},
                {"color", s.color},
                {"map", s.map},
                {"weapon", s.weapon},
                {"fingerprint", fp},
                {"offer", offer_sdp}
            };
            if (!initial_candidates.empty()) payload["candidates"] = std::move(initial_candidates);
            s.rpc = std::async(std::launch::async, quick_lobby_request, s.root,
                               std::move(payload), s.lobby_override);
        }
        return;
    }

    if (s.peer && s.peer->is_open()) {
        if (s.role == Role::host) {
            try {
                av::net::RoomToken guest_token{};
                auto connection = connect_quick_local_duel(
                    s.root, s.map, s.weapon, s.peer, guest_token);
                if (!s.peer->send_token(guest_token)) {
                    throw std::runtime_error("Could not send room token to peer");
                }
                s.ready_connection = std::move(connection);
                s.state = State::connected;
                s.status_text = "Connected";
                if (!s.invite.empty() && !s.ticket.empty()) {
                    std::thread([root = s.root, invite = s.invite, ticket = s.ticket,
                                 lobby = s.lobby_override] {
                        try {
                            (void)quick_lobby_request(
                                root, {{"op", "close"}, {"invite", invite}, {"ticket", ticket}}, lobby);
                        } catch (const std::exception&) {}
                    }).detach();
                }
            } catch (const std::exception& failure) {
                s.state = State::failed;
                s.error = failure.what();
                s.peer->close();
            }
            return;
        }
        s.status_text = "Waiting for room token (dropped=" +
                        std::to_string(s.peer->dropped_packets()) + ")...";
        if (auto token = s.peer->take_guest_token()) {
            try {
                auto terrain = load_online_terrain(s.root, s.map);
                s.ready_connection = RoomConnection{
                    s.invite, s.map, "duels", s.weapon, *token, {}, std::move(terrain),
                    {}, {}, false, s.lobby_override, s.peer};
                s.state = State::connected;
                s.status_text = "Connected";
            } catch (const std::exception& failure) {
                s.state = State::failed;
                s.error = failure.what();
                s.peer->close();
            }
            return;
        }
    }

    if (!s.rpc.valid() && !s.ticket.empty()) {
        std::vector<std::string> candidates;
        std::string answer_sdp;
        std::string answer_fp;
        {
            std::lock_guard lock(s.sig_mutex);
            candidates.swap(s.pending_candidates);
            if (s.role == Role::guest && !s.answer_sent && !s.local_offer_sdp.empty() &&
                !s.local_fp.empty()) {
                answer_sdp = s.local_offer_sdp;
                answer_fp = s.local_fp;
                s.answer_sent = true;
            }
        }
        if (!answer_sdp.empty() || !candidates.empty()) {
            s.rpc_op = "signal";
            nlohmann::json payload{{"op", "signal"}, {"invite", s.invite}, {"ticket", s.ticket}};
            if (!answer_sdp.empty()) {
                payload["answer"] = std::move(answer_sdp);
                payload["fingerprint"] = std::move(answer_fp);
            }
            if (!candidates.empty()) payload["candidates"] = std::move(candidates);
            s.rpc = std::async(std::launch::async, quick_lobby_request, s.root,
                               std::move(payload), s.lobby_override);
        } else if (now >= s.next_poll) {
            s.rpc_op = "poll";
            nlohmann::json payload{
                {"op", "poll"},
                {"invite", s.invite},
                {"ticket", s.ticket},
                {"cursor", s.remote_cursor}
            };
            s.rpc = std::async(std::launch::async, quick_lobby_request, s.root,
                               std::move(payload), s.lobby_override);
        }
    }
}

void QuickHostSession::cancel()
{
    if (!impl_) return;
    auto& s = *impl_;
    if (s.rpc.valid()) {
        try { (void)s.rpc.get(); } catch (const std::exception&) {}
    }
    if (s.state != State::connected && !s.invite.empty() && !s.ticket.empty()) {
        try {
            (void)quick_lobby_request(
                s.root, {{"op", "close"}, {"invite", s.invite}, {"ticket", s.ticket}},
                s.lobby_override);
        } catch (const std::exception&) {}
    }
    if (s.peer && s.state != State::connected) s.peer->close();
    s.state = State::closed;
}

QuickHostSession::State QuickHostSession::state() const
{
    return impl_ ? impl_->state : State::idle;
}

QuickHostSession::Role QuickHostSession::role() const
{
    return impl_ ? impl_->role : Role::host;
}

const std::string& QuickHostSession::invite() const
{
    static const std::string empty;
    return impl_ ? impl_->invite : empty;
}

std::string QuickHostSession::invite_link() const
{
    return impl_ && !impl_->invite.empty() ? "aimval://quick/" + impl_->invite : std::string{};
}

const std::string& QuickHostSession::status_text() const
{
    static const std::string empty;
    return impl_ ? impl_->status_text : empty;
}

const std::string& QuickHostSession::error() const
{
    static const std::string empty;
    return impl_ ? impl_->error : empty;
}

const std::string& QuickHostSession::map() const
{
    static const std::string empty;
    return impl_ ? impl_->map : empty;
}

const std::string& QuickHostSession::weapon() const
{
    static const std::string empty;
    return impl_ ? impl_->weapon : empty;
}

const std::string& QuickHostSession::opponent_name() const
{
    static const std::string empty;
    return impl_ ? impl_->opponent_name : empty;
}

int QuickHostSession::opponent_color() const
{
    return impl_ ? impl_->opponent_color : 1;
}

bool QuickHostSession::ready_to_connect() const
{
    return impl_ && impl_->state == State::connected && impl_->ready_connection.has_value();
}

RoomConnection QuickHostSession::take_connection()
{
    if (!ready_to_connect()) throw std::runtime_error("Quick Host connection is not ready");
    auto connection = std::move(*impl_->ready_connection);
    impl_->ready_connection.reset();
    return connection;
}

}
