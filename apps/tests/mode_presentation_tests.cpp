#include "../client/death_camera.hpp"
#include "../client/drill_session.hpp"
#include "../client/ingame_hud.hpp"
#include "../client/online_session.hpp"
#include "../client/overlay.hpp"
#include "../client/duel_announcer.hpp"

#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/core/sight.hpp"
#include "av/net/map_assets.hpp"
#include "net_fixture.hpp"

#include <d3d11.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <doctest/doctest.h>
#include <fstream>
#include <limits>
#include <numbers>
#include <set>
#include <thread>

TEST_CASE("Wave HUD shows current group and countdown")
{
    av::sim::DrillWaves waves;
    waves.wave = 2; waves.waves = 3; waves.group = 2; waves.groups = 2;
    waves.play = 1; waves.plays = 2; waves.next = 0.5; waves.first = false;
    auto text = aimval::wave_hud_text(waves);
    CHECK(text.label == "Next group in 0.5 s");
    CHECK(text.value == "2/2");
    CHECK(text.sub == "Wave 2/3");
    waves.phase = av::sim::DrillWaves::Phase::live;
    text = aimval::wave_hud_text(waves);
    CHECK(text.label == "Wave");
    CHECK(text.value == "2/3");
    CHECK(text.sub == "Group 2/2   Play 1/2");
    waves.phase = av::sim::DrillWaves::Phase::done;
    text = aimval::wave_hud_text(waves);
    CHECK(text.label == "All waves");
    CHECK(text.value == "Cleared");
}

namespace {

using namespace aimval;
using namespace av::sim;
using av::audio::Cue;
using nlohmann::json;

using av::audio::cue_names;

struct PresentationLog {
    std::vector<std::pair<std::string, std::string>> cues;
    std::set<std::string> effects;
    bool moved_crosshair{}, fired_crosshair{}, hit{};
};

void log_presentation(PresentationLog& log, const SessionPresentation& frame)
{
    CHECK_FALSE(frame.crosshair.ads);
    CHECK(frame.crosshair.scope == 0);
    log.moved_crosshair |= frame.crosshair.movement_error_px > 0;
    log.fired_crosshair |= frame.crosshair.firing_error_px > 0;
    log.hit |= frame.crosshair.hit;
    REQUIRE(frame.effects);
    if (!frame.effects->tracers().empty()) log.effects.insert("tracer");
    if (!frame.effects->decals().empty()) log.effects.insert("decal");
    for (const auto& burst : frame.effects->bursts())
        log.effects.insert(burst.headshot ? "headshot burst" : "body burst");
    if (!frame.effects->blood_impacts().empty()) log.effects.insert("blood");
    if (!frame.kills.empty()) log.effects.insert("kill banner");
}

struct SnapshotFeed {
    std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    av::net::UdpSocket server;
    std::unique_ptr<OnlineSession> session;
    PlayerSettings player;
    Settings settings{};
    av::net::UdpEndpoint peer{};
    av::net::Tag key;
    std::uint64_t id = 1, sequence = 1, events_sent = 0;
    std::array<char, av::net::maxDatagram> buffer{};

    explicit SnapshotFeed(std::string mode = "duels", std::string_view weapon = "vandal",
                          std::shared_ptr<av::net::MovementMap> terrain = {})
    {
        using namespace av::net;
        server.bind(0, true);
        const auto token = issue_token(random_secret(), random_tag(), 30);
        const auto address = UdpSocket::resolve("127.0.0.1", server.port());
        session = std::make_unique<OnlineSession>(
            RoomConnection{"TEST23", "ascent", std::move(mode), std::string(weapon), token,
                           address, terrain ? std::move(terrain) : std::make_shared<MovementMap>()},
            root);
        player.binds = av::read_json(root / "data/input/default-binds.json");
        settings.yaw_per_count = .01;
        settings.pitch_limit = 89;
        settings.fov_16_9 = 103;
        step(tick_seconds);
        const auto hello = receive();
        REQUIRE_FALSE(hello.empty());
        Reader reader(hello);
        REQUIRE(read_kind(reader) == Kind::hello);
        Challenge proof{};
        REQUIRE(reader.get(proof.nonce));
        proof.cookie = random_tag();
        auto challenge = message(Kind::challenge);
        challenge.put(proof.nonce);
        challenge.put(proof.cookie);
        REQUIRE(server.send(peer, challenge.data));
        step(tick_seconds);
        const auto connect = receive();
        REQUIRE_FALSE(connect.empty());
        Reader connected(connect);
        REQUIRE(read_kind(connected) == Kind::connect);
        key = session_key(proof, token);
        Writer welcome;
        write_welcome(welcome, 1, 0);
        REQUIRE(server.send(peer, seal(Kind::welcome, {id, 1, 0}, welcome.data, key)));
        step(0);
        REQUIRE(session->client().id() == id);
    }

    std::string receive()
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        do {
            if (const auto packet = server.receive(buffer, peer)) return std::string(*packet);
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < deadline);
        return {};
    }

    void step(double elapsed = 0, DrillAudio* audio = nullptr)
    {
        session->step({}, player, settings, elapsed, {}, true, audio);
    }

    av::net::RoomEvent event(av::net::EventPayload payload, av::net::Tick tick,
                             std::uint32_t generation)
    {
        const bool transient = std::holds_alternative<av::net::ShotEvent>(payload) ||
            std::holds_alternative<av::net::FoleyEvent>(payload);
        return {++events_sent, tick, transient ? tick + av::net::effectLifetime : 0, generation,
                std::move(payload)};
    }

    void send(av::net::Snapshot snapshot, std::vector<av::net::RoomEvent> events = {},
              DrillAudio* audio = nullptr)
    {
        using namespace av::net;
        const auto through = events.empty() ? events_sent : events.front().id - 1;
        const auto payload = encode_snapshot(snapshot, 0, {}, through, events);
        REQUIRE(server.send(peer, seal(Kind::snapshot, {id, ++sequence, 0}, payload, key)));
        step(0, audio);
        REQUIRE(session->client().latest().tick == snapshot.tick);
    }

    av::net::Snapshot duel(av::net::Tick tick, av::net::DuelPhase phase, bool dead,
                           av::net::Tick nextFreeze = 0, std::uint32_t generation = 1,
                           av::net::DuelEnd reason = av::net::DuelEnd::timeout)
    {
        using namespace av::net;
        Snapshot snapshot;
        snapshot.tick = tick;
        snapshot.generation = generation;
        snapshot.players[0].id = id;
        snapshot.players[0].weapon.slot = 1;
        snapshot.players[0].weapon.health = dead ? 0 : 10000;
        snapshot.players[1].id = id + 1;
        snapshot.players[1].weapon.slot = 1;
        snapshot.players[1].weapon.health = 10000;
        snapshot.players[1].weapon.armor = 5000;
        DuelState duel;
        duel.phase = phase;
        duel.round = 1;
        duel.slot = 0;
        duel.deadline = tick + 200;
        duel.nextFreeze = nextFreeze;
        duel.mapGeneration = 1;
        duel.map = "ascent";
        duel.result.round = phase == DuelPhase::result || phase == DuelPhase::complete ? 1 : 0;
        duel.result.reason = reason;
        snapshot.duel = std::move(duel);
        return snapshot;
    }

    av::net::Snapshot pvp(av::net::Tick tick, std::uint64_t opponent, bool dead)
    {
        using namespace av::net;
        Snapshot snapshot;
        snapshot.tick = tick;
        snapshot.generation = 1;
        snapshot.players[0].id = id;
        snapshot.players[0].weapon.slot = 1;
        snapshot.players[0].weapon.health = dead ? 0 : 10000;
        snapshot.players[1].id = opponent;
        snapshot.players[1].weapon.slot = 1;
        snapshot.players[1].weapon.health = 10000;
        return snapshot;
    }

    SessionPresentation frame()
    {
        return session->presentation(session->camera(settings.fov_16_9), session->remote_view());
    }
};

av::InputSample aim_at(const av::MapCamera& camera, Vec3 target, double degrees_per_count)
{
    const auto delta = target - Vec3(camera.eye[0], camera.eye[1], camera.eye[2]);
    const auto yaw = std::atan2(-delta.x, -delta.z);
    const auto pitch = std::atan2(delta.y, std::hypot(delta.x, delta.z));
    constexpr auto degrees = 180 / std::numbers::pi;
    av::InputSample input;
    input.dx = std::lround(std::remainder(camera.yaw - yaw, 2 * std::numbers::pi)
                          * degrees / degrees_per_count);
    input.dy = std::lround((camera.pitch - pitch) * degrees / degrees_per_count);
    return input;
}

av::net::Snapshot announcer_snapshot(av::net::Tick tick, av::net::DuelPhase phase,
                                     std::uint32_t round, std::uint32_t scene_limit,
                                     std::array<std::uint32_t, 2> score,
                                     std::uint8_t slot = 0, bool paused = false,
                                     std::uint32_t result_round = 0, std::uint8_t winner = 0)
{
    using namespace av::net;
    Snapshot snapshot;
    snapshot.tick = tick;
    snapshot.generation = 1;
    snapshot.players[0].id = 1;
    snapshot.players[0].weapon.slot = 1;
    snapshot.players[0].weapon.health = 10000;
    snapshot.players[1].id = 2;
    snapshot.players[1].weapon.slot = 1;
    snapshot.players[1].weapon.health = 10000;
    DuelState duel;
    duel.phase = phase;
    duel.round = round;
    duel.slot = slot;
    duel.deadline = tick + 200;
    duel.sceneLimit = static_cast<std::uint16_t>(scene_limit);
    duel.score = score;
    duel.paused = paused;
    duel.result.round = result_round;
    duel.result.winner = winner;
    snapshot.duel = std::move(duel);
    return snapshot;
}

}

TEST_CASE("Ingame HUD ability bar uses the scaled bottom-center anchors")
{
    const auto hd = ability_bar_layout(1920, 1080);
    CHECK(hd.row_left == 734.f);
    CHECK(hd.pitch == 113.f);
    CHECK(hd.slot == 93.f);
    CHECK(hd.icon_size == 45.f);
    CHECK(hd.charge_width == 96.f);
    CHECK(hd.charge_height == 20.f);
    CHECK(hd.icon_cy == 1018.f);
    CHECK(hd.charge_top == 1042.f);
    CHECK(hd.key_cy == 1066.f);
    CHECK(hd.slot_cx(0) == 790.5f);
    CHECK(hd.slot_cx(1) == 903.5f);
    CHECK(hd.slot_cx(2) == 1016.5f);
    CHECK(hd.slot_cx(3) == 1129.5f);

    const auto qhd = ability_bar_layout(2560, 1440);
    CHECK(qhd.row_left == doctest::Approx(978.6667f));
    CHECK(qhd.pitch == doctest::Approx(150.6667f));
    CHECK(qhd.slot == 124.f);
    CHECK(qhd.icon_size == 60.f);
    CHECK(qhd.charge_width == 128.f);
    CHECK(qhd.charge_height == doctest::Approx(26.6667f));
    CHECK(qhd.icon_cy == doctest::Approx(1357.3333f));
    CHECK(qhd.charge_top == doctest::Approx(1389.3333f));
    CHECK(qhd.key_cy == doctest::Approx(1421.3333f));
    CHECK(qhd.slot_cx(0) == 1054.f);
    CHECK(qhd.slot_cx(1) == doctest::Approx(1204.6667f));
    CHECK(qhd.slot_cx(2) == doctest::Approx(1355.3333f));
    CHECK(qhd.slot_cx(3) == 1506.f);

    for (const auto layout : {hd, qhd}) {
        CHECK(layout.icon_cy + .5f * layout.icon_size < layout.charge_top);
        CHECK(layout.charge_top < layout.pip_cy);
        CHECK(layout.pip_cy < layout.charge_top + layout.charge_height);
        CHECK(layout.charge_top + layout.charge_height < layout.key_cy);
    }
    const auto legacy = ability_bar_layout(1920, 1080, true);
    CHECK(legacy.pitch == 108.f);
    CHECK(legacy.icon_cy == 969.f);
    CHECK(legacy.charge_top == 994.f);
    CHECK(legacy.pip_cy == 1016.f);
    CHECK(legacy.key_cy == 1031.f);
}

TEST_CASE("H4 drill enemy portrait count rule")
{
    CHECK(drill_enemy_portrait_count(8, true, false, true) == 5);
    CHECK(drill_enemy_portrait_count(6, true, false, true) == 5);
    CHECK(drill_enemy_portrait_count(5, true, false, true) == 5);
    CHECK(drill_enemy_portrait_count(4, true, false, true) == 4);
    CHECK(drill_enemy_portrait_count(1, true, false, true) == 1);
    CHECK(drill_enemy_portrait_count(0, true, false, false) == 0);
    CHECK(drill_enemy_portrait_count(0, false, false, true) == 5);
    CHECK(drill_enemy_portrait_count(0, false, false, false) == 0);
    CHECK(drill_enemy_portrait_count(2, true, true, true) == 5);
    CHECK(drill_enemy_portrait_count(0, true, true, false) == 0);
}

TEST_CASE("D8 Duel report drops replayed and previous-life hits")
{
    using namespace av::net;
    SnapshotFeed feed;
    feed.send(feed.duel(1, DuelPhase::fight, false));
    auto hit = [&](std::uint32_t shot, std::uint8_t zone, std::uint16_t damage,
                   std::uint32_t generation, Tick tick) {
        return feed.event(HitEvent{shot, 1, 0, zone, damage, 0, {0, 0, 0}, {0, 0, 0}},
                          tick, generation);
    };
    std::vector<RoomEvent> first{
        hit(1, static_cast<std::uint8_t>(HitZone::body), 1000, 1, 2),
        hit(2, static_cast<std::uint8_t>(HitZone::head), 500, 1, 2),
        feed.event(HitEvent{3, 0, 1, static_cast<std::uint8_t>(HitZone::legs), 400, 0,
                            {0, 0, 0}, {0, 0, 0}}, 2, 1),
        feed.event(KillEvent{1, 0, 6434, 2512, false, "vandal", {}}, 2, 1)
    };
    auto first_death = feed.duel(2, DuelPhase::death, true, 300);
    first_death.duel->result.damage = {0, 1500};
    feed.send(std::move(first_death), std::move(first));
    auto frame = feed.frame();
    REQUIRE(frame.combat_report);
    const auto& report = *frame.combat_report;
    REQUIRE(report.opponents.size() == 1);
    CHECK(report.opponents.front().hits_taken.head == 1);
    CHECK(report.opponents.front().hits_taken.body == 1);
    CHECK(report.opponents.front().hits_dealt.legs == 1);
    CHECK(report.opponents.front().damage_taken == doctest::Approx(15));
    REQUIRE(feed.session->death_kill());
    CHECK(report.killer_health ==
          static_cast<int>(std::lround(feed.session->death_kill()->health / 100.0)));
    CHECK(report.killer_armor ==
          static_cast<int>(std::lround(feed.session->death_kill()->armor / 100.0)));
    CHECK(report.killer_health == 64);
    CHECK(report.killer_armor == 25);

    feed.send(feed.duel(3, DuelPhase::freeze, false));
    CHECK_FALSE(feed.frame().combat_report);

    std::vector<RoomEvent> replay{
        hit(3, static_cast<std::uint8_t>(HitZone::legs), 9000, 1, 2),
        hit(4, static_cast<std::uint8_t>(HitZone::body), 9000, 0, 4),
        hit(5, static_cast<std::uint8_t>(HitZone::legs), 250, 1, 4),
        feed.event(KillEvent{1, 0, 0, 0, false, "vandal", {}}, 4, 1)
    };
    auto second_death = feed.duel(4, DuelPhase::death, true, 400);
    second_death.duel->result.damage = {0, 250};
    feed.send(std::move(second_death), std::move(replay));
    const auto live_frame = feed.frame();
    REQUIRE(live_frame.combat_report);
    REQUIRE(live_frame.combat_report->opponents.size() == 1);
    const auto& live = live_frame.combat_report->opponents.front();
    CHECK(live.hits_taken.legs == 1);
    CHECK(live.hits_taken.total_hits() == 1);
    CHECK(live.damage_taken == doctest::Approx(2.5));
    CHECK(live_frame.combat_report->killer_health == 1);
}

TEST_CASE("D8 PvP report keeps the current life and resets the opponent")
{
    using namespace av::net;
    SnapshotFeed feed("pvp");
    auto hit = [&](std::uint32_t shot, std::uint8_t zone, std::uint16_t damage, Tick tick) {
        return feed.event(HitEvent{shot, 1, 0, zone, damage, 0, {0, 0, 0}, {0, 0, 0}},
                          tick, 1);
    };
    feed.send(feed.pvp(1, 2, false));
    feed.send(feed.pvp(2, 2, false), {hit(1, static_cast<std::uint8_t>(HitZone::body),
                                         4000, 2)});
    CHECK_FALSE(feed.frame().combat_report);
    feed.send(feed.pvp(3, 2, true));
    auto first_death = feed.frame();
    REQUIRE(first_death.combat_report);
    REQUIRE(first_death.combat_report->opponents.size() == 1);
    CHECK(first_death.combat_report->opponents.front().damage_taken == doctest::Approx(40));

    feed.send(feed.pvp(4, 2, false));
    feed.send(feed.pvp(5, 2, true), {hit(2, static_cast<std::uint8_t>(HitZone::body), 9000, 3),
                                     hit(3, static_cast<std::uint8_t>(HitZone::head), 1000, 5)});
    const auto second_death = feed.frame();
    REQUIRE(second_death.combat_report);
    REQUIRE(second_death.combat_report->opponents.size() == 1);
    CHECK(second_death.combat_report->opponents.front().hits_taken.head == 1);
    CHECK(second_death.combat_report->opponents.front().hits_taken.total_hits() == 1);
    CHECK(second_death.combat_report->opponents.front().damage_taken == doctest::Approx(10));

    feed.send(feed.pvp(6, 3, false));
    feed.send(feed.pvp(7, 3, true));
    const auto swapped = feed.frame();
    REQUIRE(swapped.combat_report);
    REQUIRE(swapped.combat_report->opponents.size() == 1);
    CHECK(swapped.combat_report->opponents.front().hits_taken.total_hits() == 0);
    CHECK(swapped.combat_report->opponents.front().damage_taken == 0);
}

TEST_CASE("Scoreboard opens in player-hosted PvP duels and tracks both players")
{
    using namespace av::net;
    SnapshotFeed feed("pvp");
    feed.session->set_own_name("Bambooz");
    feed.session->set_opponent_name("Rival");
    feed.send(feed.pvp(1, 2, false));
    auto hit = feed.event(HitEvent{1, 0, 1, static_cast<std::uint8_t>(HitZone::head),
                                   10000, 0, {0, 0, 0}, {0, 0, 0}}, 2, 1);
    auto kill = feed.event(KillEvent{0, 1, 0, 0, true, "vandal", {}}, 2, 1);
    feed.send(feed.pvp(2, 2, false), {hit, kill});
    CHECK(feed.session->pvp_mode());
    const auto mode = scoreboard_mode_for(false, true, feed.session->client().in_arena(),
        feed.session->duel_state().has_value(), feed.session->pvp_mode());
    CHECK(mode == ScoreboardMode::pvp);
    CHECK(scoreboard_visible(mode, true, true, false, false, false));
    const auto stats = feed.session->pvp_scoreboard();
    CHECK(stats[0].kills == 1);
    CHECK(stats[0].deaths == 0);
    CHECK(stats[0].hits == 1);
    CHECK(stats[0].headshots == 1);
    CHECK(stats[1].kills == 0);
    CHECK(stats[1].deaths == 1);
    const auto board = feed.session->scoreboard_hud(-1, -1);
    CHECK(board.mode == ScoreboardMode::pvp);
    REQUIRE(board.teams.size() == 2);
    CHECK(board.teams[0].name == "Allies");
    CHECK(board.teams[1].name == "Enemies");
    REQUIRE(board.teams[0].rows.size() == 1);
    REQUIRE(board.teams[1].rows.size() == 1);
    CHECK(board.teams[0].rows[0].name == "Bambooz");
    CHECK(board.teams[0].rows[0].kills == 1);
    CHECK(board.teams[0].rows[0].deaths == 0);
    CHECK(board.teams[0].rows[0].assists == 0);
    CHECK(board.teams[0].rows[0].stat == "100%");
    CHECK(board.teams[0].rows[0].self);
    CHECK(board.teams[1].rows[0].name == "Rival");
    CHECK(board.teams[1].rows[0].deaths == 1);
}

TEST_CASE("Scoreboard opens in solo duels with completed scene stats and match score")
{
    using namespace av::net;
    SnapshotFeed feed("duels");
    feed.session->set_own_name("Bambooz");
    feed.session->set_opponent_name("Iron Bot");
    auto fight = feed.duel(1, DuelPhase::fight, false);
    fight.duel->score = {2, 1};
    feed.send(fight);
    auto result = feed.duel(2, DuelPhase::result, false);
    result.duel->score = {2, 1};
    result.duel->result.round = 1;
    result.duel->result.reason = DuelEnd::elimination;
    result.duel->result.winner = 1;
    result.duel->result.shots[0].zoneHits = {1, 1, 0};
    result.duel->result.shots[1].zoneHits = {0, 1, 0};
    feed.send(result);
    const auto mode = scoreboard_mode_for(false, true, feed.session->client().in_arena(),
        feed.session->duel_state().has_value(), feed.session->pvp_mode());
    CHECK(mode == ScoreboardMode::duel);
    CHECK(scoreboard_visible(mode, true, true, false, false, false));
    const auto board = feed.session->scoreboard_hud(-1, -1);
    CHECK(board.mode == ScoreboardMode::duel);
    REQUIRE(board.teams.size() == 2);
    CHECK(board.teams[0].score == 2);
    CHECK(board.teams[1].score == 1);
    REQUIRE(board.teams[0].rows.size() == 1);
    REQUIRE(board.teams[1].rows.size() == 1);
    CHECK(board.teams[0].rows[0].name == "Bambooz");
    CHECK(board.teams[0].rows[0].kills == 1);
    CHECK(board.teams[0].rows[0].stat == "50%");
    CHECK(board.teams[1].rows[0].name == "Iron Bot");
    CHECK(board.teams[1].rows[0].deaths == 1);
    CHECK(board.teams[1].rows[0].stat == "0%");
}

TEST_CASE("Scoreboard opens in drills and reports bots and session info")
{
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    DrillSession drill(root, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
    const auto mode = scoreboard_mode_for(true, false, false, false, false);
    CHECK(mode == ScoreboardMode::drill);
    CHECK(scoreboard_visible(mode, true, true, false, false, false));
    const auto board = drill.scoreboard_hud("Bambooz", 0);
    CHECK(board.mode == ScoreboardMode::drill);
    REQUIRE(board.teams.size() == 2);
    REQUIRE(board.teams[0].rows.size() == 1);
    CHECK(board.teams[0].name == "Practice");
    CHECK(board.teams[0].rows[0].name == "Bambooz");
    CHECK(board.teams[0].rows[0].ping == "Local");
    CHECK(board.teams[0].rows[0].self);
    CHECK(board.teams[1].name == "Bots");
    CHECK_FALSE(board.teams[1].rows.empty());
    REQUIRE_FALSE(board.info.empty());
    CHECK(board.info.front().label == "Drill");
    CHECK_FALSE(board.info.front().value.empty());
    bool has_bots = false;
    for (const auto& info : board.info) has_bots |= info.label == "Bots";
    CHECK(has_bots);
}

TEST_CASE("D8 skipped result fades into the next freeze")
{
    using namespace av::net;
    SnapshotFeed feed;
    feed.send(feed.duel(1, DuelPhase::fight, false));
    feed.send(feed.duel(2, DuelPhase::result, false, 42, 1, DuelEnd::skipped));
    CHECK(feed.session->status().find("Round skipped") != std::string::npos);
    feed.send(feed.duel(41, DuelPhase::result, false, 42, 1, DuelEnd::skipped));
    CHECK(feed.frame().fade > .98);
    feed.send(feed.duel(42, DuelPhase::result, false, 42, 1, DuelEnd::skipped));
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(43, DuelPhase::freeze, false));
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(44, DuelPhase::freeze, false));
    CHECK(feed.frame().fade < 1);
}

TEST_CASE("D8 map change keeps the fade through loading")
{
    using namespace av::net;
    SnapshotFeed feed;
    feed.send(feed.duel(1, DuelPhase::fight, false));
    feed.send(feed.duel(2, DuelPhase::result, false, 42));
    feed.send(feed.duel(41, DuelPhase::result, false, 42));
    CHECK(feed.frame().fade > .98);
    auto loading = feed.duel(42, DuelPhase::loading, false);
    loading.duel->loadingMap = "abyss";
    loading.duel->loadId = 1;
    feed.send(std::move(loading));
    CHECK(feed.session->status().find("Loading map") != std::string::npos);
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(60, DuelPhase::loading, false));
    CHECK(feed.frame().fade == 1);
    auto freeze = feed.duel(61, DuelPhase::freeze, false, 0, 2);
    freeze.duel->map = "abyss";
    freeze.duel->mapGeneration = 2;
    feed.send(std::move(freeze));
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(62, DuelPhase::freeze, false, 0, 2));
    CHECK(feed.frame().fade < 1);
}

TEST_CASE("D8 load timeout keeps the fade into the fallback freeze")
{
    using namespace av::net;
    SnapshotFeed feed;
    feed.send(feed.duel(1, DuelPhase::fight, false));
    feed.send(feed.duel(2, DuelPhase::result, false, 42));
    auto loading = feed.duel(42, DuelPhase::loading, false);
    loading.duel->loadingMap = "abyss";
    loading.duel->loadId = 1;
    loading.duel->deadline = 100;
    feed.send(std::move(loading));
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(99, DuelPhase::loading, false));
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(100, DuelPhase::freeze, false));
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(101, DuelPhase::freeze, false));
    CHECK(feed.frame().fade < 1);
}

TEST_CASE("D8 last scene fade holds through complete")
{
    using namespace av::net;
    SnapshotFeed feed;
    feed.send(feed.duel(1, DuelPhase::fight, false));
    feed.send(feed.duel(2, DuelPhase::death, true, 42));
    feed.send(feed.duel(42, DuelPhase::result, true, 42));
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(43, DuelPhase::complete, true, 42));
    CHECK(feed.frame().fade == 1);
    feed.send(feed.duel(44, DuelPhase::complete, true, 42));
    CHECK(feed.frame().fade == 1);
}

TEST_CASE("D8 combat report uses the lethal drill shooter")
{
    namespace fs = std::filesystem;
    const fs::path source = AV_TEST_SOURCE_ROOT;
    const auto root = fs::path(AV_TEST_SCRATCH) / "d8-drill";
    fs::create_directories(root / "data/drills");
    fs::create_directories(root / "data/rulesets");
    for (const auto* file : {"upstream-drills.json", "upstream.json", "upstream-weapons.json",
                             "player-loadout.json", "valorant.json"}) {
        fs::copy_file(source / "data/rulesets" / file, root / "data/rulesets" / file,
                      fs::copy_options::overwrite_existing);
    }
    auto arena = av::read_json(source / "data/drills/arena.json");
    arena["spawners"] = json::array({arena["spawners"][1]});
    arena["spawners"][0]["position"]["y"] = 0;
    auto& actor = arena["actors"][0];
    actor["name"] = "Training bot";
    actor["body"] = {{"shape", "humanoid"}, {"headSize", 1}, {"bodyWidth", .44},
                     {"bodyHeight", 1.8}, {"look", "kayo"}, {"weapon", "vandal"}};
    actor["health"] = 200;
    actor["armor"] = 50;
    actor["behaviors"] = json::parse(R"([{
        "kind": "shooter", "difficulty": "hard", "reaction": [0.2, 0.5],
        "fireInterval": [0.35, 0.5], "aimErrorDeg": 4, "maxRangeM": 40
    }])");
    arena["rules"]["playerDeath"] = "endRound";
    std::ofstream(root / "data/drills/arena.json") << arena.dump();
    DrillSession drill(root, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 8);
    for (int i = 0; i < 1280 && !drill.result().complete; ++i)
        drill.advance(tick_seconds, nullptr);
    REQUIRE(drill.result().playerDied);
    const auto frame = drill.presentation();
    REQUIRE(frame.combat_report);
    REQUIRE(frame.death_age == 0);
    REQUIRE(frame.killer_id != 0);
    const auto& report = *frame.combat_report;
    REQUIRE(report.opponents.size() == 1);
    CHECK(report.killer_player_name == "Training bot");
    CHECK(report.killer_health == 200);
    CHECK(report.killer_armor == 50);
    CHECK(report.killer_agent_name == "KAY/O");
    CHECK(report.killer_weapon_name == "Vandal");
    const auto& row = report.opponents.front();
    CHECK(row.is_killer);
    CHECK(row.damage_taken == doctest::Approx(drill.result().damageTaken));
    CHECK(row.hits_taken.total_hits() == drill.result().enemyShotsHit);
    CHECK(row.hits_dealt.total_hits() == drill.result().hits);
    CHECK(row.hits_dealt.total_hits() == 0);
}

TEST_CASE("D7 shot confirmation preserves the predicted tracer and corrects the decal")
{
    DrillShotEffects effects;
    PelletResult predicted;
    predicted.direction = {0, 0, -1};
    predicted.holes.push_back({{0, 0, -5}, {0, 0, 1}});
    effects.add(std::span(&predicted, 1), {}, 0, true, {}, {}, {}, 10);
    REQUIRE(effects.tracers().size() == 1);
    REQUIRE(effects.decals().size() == 1);
    CHECK(effects.decals().front().prediction == 10);
    CHECK(effects.bursts().empty());

    av::net::ShotEvent shot{10, 0, 1, {0, 0, 0}, {0, 0, -1},
                           {0, 0, -4}, {0, 0, 1}, 5, true};
    effects.add_authoritative(shot, .02, true);
    REQUIRE(effects.tracers().size() == 1);
    effects.expire(.08);
    REQUIRE(effects.decals().size() == 1);
    CHECK_FALSE(effects.decals().front().prediction.has_value());
    CHECK(effects.decals().front().seconds == 0.);
    CHECK(effects.decals().front().impact.point.z == -4);
    CHECK(effects.bursts().empty());

    shot.shooter = 1;
    effects.add_authoritative(shot, .08, false);
    REQUIRE(effects.tracers().size() == 2);
    // Enemy tracers carry their shooter so the draw can start them at the 3P muzzle.
    CHECK(effects.tracers().back().id != 0);
    CHECK(effects.tracers().back().shooter == remote_agent_id);
    effects.confirm_hit({0, 0, -4}, true, .08);
    REQUIRE(effects.bursts().size() == 1);
    CHECK(effects.bursts().front().headshot);
}

TEST_CASE("D7 online tracer selection advances once per shot id")
{
    const av::net::ShotEvent base{5, 1, 1, {0, 0, 0}, {0, 0, -1}, {0, 0, -4}, {0, 0, 1}, 5, true};

    SUBCASE("pellets reuse the decision and cycle index but keep their own endpoint and alpha")
    {
        DrillShotEffects effects;
        effects.add_authoritative(base, .01, false);
        auto sibling = base;
        sibling.impact = {1, 0, -4};
        effects.add_authoritative(sibling, .01, false);
        REQUIRE(effects.tracers().size() == 2);
        CHECK(effects.tracers()[0].end.x == doctest::Approx(0));
        CHECK(effects.tracers()[1].end.x == doctest::Approx(1));
        const auto& style = *effects.tracer_catalog().enemy_style();
        for (const auto& tracer : effects.tracers()) {
            const float alpha = TracerCatalog::start_alpha(style, tracer.id) *
                static_cast<float>(TracerCatalog::intensity(style, 0));
            CHECK(tracer.alpha_scale == doctest::Approx(alpha));
        }
        // The next shot moves the cycle on by one.
        auto next = base;
        next.shot = 6;
        effects.add_authoritative(next, .02, false);
        REQUIRE(effects.tracers().size() == 3);
        const auto& last = effects.tracers().back();
        CHECK(last.alpha_scale == doctest::Approx(
            TracerCatalog::start_alpha(style, last.id) *
            static_cast<float>(TracerCatalog::intensity(style, 1))));
    }

    SUBCASE("custom frequency advances once per shot and resets")
    {
        TracerSettings settings;
        settings.custom = true;
        settings.enemy.enabled = true;
        settings.enemy.random = false;
        settings.enemy.frequency = 2;
        DrillShotEffects effects;
        effects.set_tracer_settings(settings);
        // Shot 5 is selected at count 0; its siblings reuse the decision.
        effects.add_authoritative(base, .01, false);
        effects.add_authoritative(base, .01, false);
        effects.add_authoritative(base, .01, false);
        CHECK(effects.tracers().size() == 3);
        // Contact-only wall events never advance.
        auto hole = base;
        hole.contactOnly = true;
        effects.add_authoritative(hole, .01, false);
        CHECK(effects.tracers().size() == 3);
        // Shot 6 lands on count 1 and is skipped.
        auto next = base;
        next.shot = 6;
        effects.add_authoritative(next, .02, false);
        CHECK(effects.tracers().size() == 3);
        // Shot 7 lands on count 2 and draws, advancing once for both pellets.
        next.shot = 7;
        effects.add_authoritative(next, .03, false);
        effects.add_authoritative(next, .03, false);
        CHECK(effects.tracers().size() == 5);
        // A settings refresh drops the cached decision; the counter stays at 3.
        effects.set_tracer_settings(settings);
        effects.add_authoritative(next, .04, false);
        CHECK(effects.tracers().size() == 5);
        // Clear resets the counters, so shot 5 selects again.
        effects.clear();
        effects.add_authoritative(base, .05, false);
        CHECK(effects.tracers().size() == 1);
    }

    SUBCASE("zero shot id is never cached")
    {
        DrillShotEffects effects;
        auto shot = base;
        shot.shot = 0;
        effects.add_authoritative(shot, .01, false);
        effects.add_authoritative(shot, .02, false);
        REQUIRE(effects.tracers().size() == 2);
        const auto& style = *effects.tracer_catalog().enemy_style();
        for (std::size_t i = 0; i < effects.tracers().size(); ++i) {
            const auto& tracer = effects.tracers()[i];
            const float alpha = TracerCatalog::start_alpha(style, tracer.id) *
                static_cast<float>(TracerCatalog::intensity(style, static_cast<std::uint32_t>(i)));
            CHECK(tracer.alpha_scale == doctest::Approx(alpha));
        }
    }

    SUBCASE("missed own prediction uses the local weapon style and predictions do not draw")
    {
        DrillShotEffects effects;
        const av::net::ShotEvent own{9, 0, 1, {0, 0, 0}, {0, 0, -1}, {}, {}, 0, false};
        effects.add_authoritative(own, .01, true, false, "vandal");
        CHECK(effects.tracers().empty());
        effects.add_authoritative(own, .02, false, false, "vandal");
        REQUIRE(effects.tracers().size() == 1);
        CHECK(effects.tracers().front().shooter == 0);
        REQUIRE(effects.tracers().front().style != nullptr);
        CHECK(effects.tracers().front().style->id == "tracer-1p");
    }
}

TEST_CASE("OnlineSession plays local and remote ability cues and foley from replicated state")
{
    using namespace av::net;
    const std::array floor{
        Triangle{{{-20, 0, -20}, {20, 0, 20}, {20, 0, -20}}},
        Triangle{{{-20, 0, -20}, {-20, 0, 20}, {20, 0, 20}}}};
    auto terrain = std::make_shared<MovementMap>(
        MovementMap{CollisionWorld(floor), {}, ProjectileWorld{}});
    SnapshotFeed feed("duels", "vandal", std::move(terrain));
    DrillAudio audio(feed.root, false);
    auto snap = feed.duel(1, DuelPhase::fight, false);
    snap.players[0].movement.position = {0, 0, 0};
    snap.players[0].movement.grounded = true;
    snap.players[1].movement.position = {0, 0, -6};
    snap.players[1].movement.grounded = true;
    feed.send(snap, {}, &audio);

    const auto total_req = [&](std::string_view prefix) {
        unsigned total = 0;
        for (const auto& [path, n] : audio.ability_requested)
            if (path.starts_with(std::string("aim-audio/") + std::string(prefix))) total += n;
        return total;
    };
    const auto remote_req = [&](std::string_view prefix) {
        unsigned total = 0;
        for (const auto& [path, n] : audio.remote_ability_requested)
            if (path.starts_with(std::string("aim-audio/") + std::string(prefix))) total += n;
        return total;
    };
    const auto local_req = [&](std::string_view prefix) {
        return total_req(prefix) - remote_req(prefix);
    };

    // Local seat (0): Jett Tailwind prime/dash, Updraft, Blade Storm equip/throw/burst.
    OnlineSession::ReplicatedAbilityState local_jett;
    local_jett.state.enabled = true;
    local_jett.state.agent = AgentId::jett;
    local_jett.events = {
        {AbilityEventType::accepted, AbilitySlot::e},
        {AbilityEventType::start, AbilitySlot::e, 0, "dash"},
        {AbilityEventType::accepted, AbilitySlot::q},
        {AbilityEventType::swap, AbilitySlot::x, 0, "equip"},
    };
    local_jett.state.bladestormActive = true;
    local_jett.shot = true;
    local_jett.alternate = true;
    local_jett.pellets = 3;
    feed.session->set_replicated_ability(0, local_jett);
    feed.step(tick_seconds, &audio);
    CHECK(local_req("jett/prime") == 1);
    CHECK(local_req("jett/dash") == 1);
    CHECK(local_req("jett/updraft") == 1);
    CHECK(local_req("jett/equip") == 1);
    CHECK(local_req("jett/throw") == 1);
    CHECK(local_req("jett/burst-3") == 1);
    CHECK(local_req("jett/burst-last") == 1);

    // Local seat (0): Neon High Gear equip, sprint bar loop, slide and step clock foley.
    OnlineSession::ReplicatedAbilityState local_neon;
    local_neon.state.enabled = local_neon.state.highGear = true;
    local_neon.state.agent = AgentId::neon;
    local_neon.events = {{AbilityEventType::start, AbilitySlot::e, 0, "high-gear"}};
    local_neon.view.sprinting = true;
    feed.session->set_replicated_ability(0, local_neon);
    const auto forward_key = feed.player.binds.at("moveForward").at(0).get<unsigned>();
    av::InputSample move;
    move.edges.push_back({forward_key, true, 0});
    feed.session->step(move, feed.player, feed.settings, tick_seconds, {}, true, &audio);
    const auto base_step_cues = audio.requested[unsigned(Cue::step)] -
        audio.remote_requested[unsigned(Cue::step)];
    for (int i = 0; i < 70; ++i) feed.step(tick_seconds, &audio);
    CHECK(local_req("neon/equip") == 1);
    CHECK(local_req("neon/bar-1") == 1);
    CHECK(local_req("neon/bar-2") == 1);
    CHECK(local_req("neon/sprint-") >= 1);
    CHECK(audio.requested[unsigned(Cue::step)] - audio.remote_requested[unsigned(Cue::step)] ==
          base_step_cues);
    local_neon.events.clear();
    local_neon.view.sprinting = false;
    local_neon.view.sliding = true;
    feed.session->set_replicated_ability(0, local_neon);
    feed.step(tick_seconds, &audio);
    CHECK(local_req("neon/slide-") >= 4);

    // Remote seat (1): Jett + Neon ability cues and movement foley from replicated snapshots.
    OnlineSession::ReplicatedAbilityState remote_jett;
    remote_jett.state.enabled = true;
    remote_jett.state.agent = AgentId::jett;
    remote_jett.events = {
        {AbilityEventType::accepted, AbilitySlot::e},
        {AbilityEventType::start, AbilitySlot::e, 0, "dash"},
        {AbilityEventType::accepted, AbilitySlot::q},
        {AbilityEventType::swap, AbilitySlot::x, 0, "equip"},
    };
    remote_jett.state.bladestormActive = true;
    remote_jett.shot = true;
    feed.session->set_replicated_ability(1, remote_jett);
    snap.tick = 2;
    feed.send(snap, {}, &audio);
    CHECK(remote_req("jett/prime") == 1);
    CHECK(remote_req("jett/dash") == 1);
    CHECK(remote_req("jett/updraft") == 1);
    CHECK(remote_req("jett/equip") == 1);
    CHECK(remote_req("jett/throw") == 1);

    OnlineSession::ReplicatedAbilityState remote_neon;
    remote_neon.state.enabled = remote_neon.state.highGear = true;
    remote_neon.state.agent = AgentId::neon;
    remote_neon.events = {{AbilityEventType::start, AbilitySlot::e, 0, "high-gear"}};
    feed.session->set_replicated_ability(1, remote_neon);
    snap.players[1].movement.velocity = {5.4, 0, 0};
    snap.tick = 3;
    feed.send(snap, {}, &audio);
    for (int i = 0; i < 40; ++i) {
        ++snap.tick;
        feed.send(snap, {}, &audio);
    }
    // Ordinary footstep FoleyEvent is suppressed while Neon High Gear foley owns footsteps.
    ++snap.tick;
    feed.send(snap, {feed.event(FoleyEvent{1, FoleyCue::footstep, {0, 0, -6}}, snap.tick,
                                snap.generation)}, &audio);
    CHECK(audio.remote_requested[unsigned(Cue::step)] == 0);
    // Reload FoleyEvent still passes through.
    ++snap.tick;
    feed.send(snap, {feed.event(FoleyEvent{1, FoleyCue::reload, {0, 0, -6}}, snap.tick,
                                snap.generation)}, &audio);
    CHECK(audio.remote_requested[unsigned(Cue::reload)] == 1);

    remote_neon.events.clear();
    remote_neon.view.sprinting = true;
    feed.session->set_replicated_ability(1, remote_neon);
    for (int i = 0; i < 40; ++i) {
        ++snap.tick;
        feed.send(snap, {}, &audio);
    }
    snap.players[1].movement.grounded = false;
    ++snap.tick;
    feed.send(snap, {}, &audio);
    snap.players[1].movement.grounded = true;
    ++snap.tick;
    feed.send(snap, {}, &audio);
    remote_neon.view.sprinting = false;
    remote_neon.view.sliding = true;
    feed.session->set_replicated_ability(1, remote_neon);
    ++snap.tick;
    feed.send(snap, {}, &audio);
    CHECK(remote_req("neon/equip") == 1);
    CHECK(remote_req("neon/bar-1") == 1);
    CHECK(remote_req("neon/bar-2") == 1);
    CHECK(remote_req("neon/run-") >= 1);
    CHECK(remote_req("neon/sprint-") >= 1);
    CHECK(remote_req("neon/jump-") == 1);
    CHECK(remote_req("neon/air-") == 1);
    CHECK(remote_req("neon/land-") == 1);
    CHECK(remote_req("neon/slide-") >= 4);

    // Dead remote player emits no new ability cues.
    const auto before_death = remote_req("neon/jump-");
    snap.players[1].weapon.health = 0;
    snap.players[1].movement.grounded = false;
    ++snap.tick;
    feed.send(snap, {}, &audio);
    CHECK(remote_req("neon/jump-") == before_death);
}

TEST_CASE("Duel announcer plays the first scene line when a short freeze ends early")
{
    using av::net::DuelPhase;
    using Event = aimval::DuelAnnouncer::Event;
    aimval::DrillAudio audio(AV_TEST_SOURCE_ROOT, false);
    aimval::DuelAnnouncer announcer;
    announcer.update(announcer_snapshot(10, DuelPhase::freeze, 1, 50, {0, 0}), audio);
    CHECK(announcer.requested(Event::first_scene) == 0);
    announcer.update(announcer_snapshot(20, DuelPhase::fight, 1, 50, {0, 0}), audio);
    CHECK(announcer.requested(Event::first_scene) == 1);
    announcer.update(announcer_snapshot(21, DuelPhase::fight, 1, 50, {0, 0}), audio);
    CHECK(announcer.requested(Event::first_scene) == 1);
}

TEST_CASE("Duel announcer calls five scenes left and a three scene win streak")
{
    using av::net::DuelPhase;
    using Event = aimval::DuelAnnouncer::Event;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    aimval::DrillAudio audio(root, false);
    aimval::DuelAnnouncer announcer;
    const auto step = [&](const av::net::Snapshot& snapshot) {
        announcer.update(snapshot, audio);
    };
    step(announcer_snapshot(1, DuelPhase::loading, 1, 50, {0, 0}));
    step(announcer_snapshot(400, DuelPhase::result, 1, 50, {1, 0}, 0, false, 1, 1));
    step(announcer_snapshot(600, DuelPhase::result, 2, 50, {2, 0}, 0, false, 2, 1));
    CHECK(announcer.requested(Event::streak) == 0);
    step(announcer_snapshot(800, DuelPhase::result, 3, 50, {3, 0}, 0, false, 3, 1));
    CHECK(announcer.requested(Event::streak) == 1);
    step(announcer_snapshot(1000, DuelPhase::result, 4, 50, {4, 0}, 0, false, 4, 1));
    CHECK(announcer.requested(Event::streak) == 1);
    step(announcer_snapshot(1200, DuelPhase::result, 5, 50, {4, 1}, 0, false, 5, 0));
    step(announcer_snapshot(1400, DuelPhase::freeze, 46, 50, {4, 1}));
    CHECK(announcer.requested(Event::five_left) == 1);
    step(announcer_snapshot(1401, DuelPhase::freeze, 46, 50, {4, 1}));
    CHECK(announcer.requested(Event::five_left) == 1);
}

TEST_CASE("D9 Duel announcer maps official lines and stays silent where no line fits")
{
    using av::net::DuelPhase;
    using Event = aimval::DuelAnnouncer::Event;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    aimval::DrillAudio audio(root, false);
    aimval::DuelAnnouncer announcer;
    const auto step = [&](const av::net::Snapshot& snapshot) {
        announcer.update(snapshot, audio);
    };

    step(announcer_snapshot(1, DuelPhase::loading, 1, 50, {0, 0}));
    CHECK(announcer.requested(Event::session_start) == 1);
    step(announcer_snapshot(200, DuelPhase::freeze, 1, 50, {0, 0}));
    CHECK(announcer.requested(Event::first_scene) == 1);
    step(announcer_snapshot(201, DuelPhase::freeze, 1, 50, {0, 0}));
    CHECK(announcer.requested(Event::first_scene) == 1);
    step(announcer_snapshot(202, DuelPhase::fight, 1, 50, {0, 0}));
    CHECK(announcer.requested(Event::first_scene) == 1);

    step(announcer_snapshot(400, DuelPhase::result, 1, 50, {1, 0}, 0, false, 1, 1));
    CHECK(announcer.requested(Event::lead_taken) == 1);
    step(announcer_snapshot(401, DuelPhase::result, 1, 50, {1, 0}, 0, false, 1, 1));
    CHECK(announcer.requested(Event::lead_taken) == 1);
    step(announcer_snapshot(600, DuelPhase::result, 2, 50, {1, 1}, 0, false, 2, 0));
    CHECK(announcer.requested(Event::tied) == 1);
    step(announcer_snapshot(800, DuelPhase::result, 3, 50, {1, 2}, 0, false, 3, 2));
    CHECK(announcer.requested(Event::lead_lost) == 1);

    step(announcer_snapshot(1000, DuelPhase::freeze, 41, 50, {1, 2}));
    CHECK(announcer.requested(Event::ten_left) == 1);
    step(announcer_snapshot(1001, DuelPhase::freeze, 41, 50, {1, 2}));
    CHECK(announcer.requested(Event::ten_left) == 1);
    step(announcer_snapshot(1200, DuelPhase::freeze, 50, 50, {1, 2}));
    CHECK(announcer.requested(Event::last_scene) == 1);

    step(announcer_snapshot(1300, DuelPhase::paused, 50, 50, {1, 2}, 0, true));
    CHECK(announcer.requested(Event::pause) == 1);
    step(announcer_snapshot(1400, DuelPhase::freeze, 50, 50, {1, 2}));
    CHECK(announcer.requested(Event::resume) == 1);

    step(announcer_snapshot(1600, DuelPhase::complete, 50, 50, {1, 2}, 0, false, 50, 2));
    CHECK(announcer.requested(Event::defeat) == 1);
    CHECK(announcer.requested(Event::victory) == 0);
    CHECK(announcer.played(Event::defeat) == 0);

    aimval::DuelAnnouncer winner;
    winner.update(announcer_snapshot(1, DuelPhase::loading, 1, 50, {0, 0}), audio);
    winner.update(announcer_snapshot(200, DuelPhase::freeze, 1, 50, {0, 0}), audio);
    winner.update(announcer_snapshot(400, DuelPhase::result, 1, 50, {0, 1}, 0, false, 1, 2),
                  audio);
    CHECK(winner.requested(Event::lead_lost) == 1);
    winner.update(announcer_snapshot(600, DuelPhase::result, 2, 50, {1, 1}, 0, false, 2, 1),
                  audio);
    CHECK(winner.requested(Event::tied) == 1);
    winner.update(announcer_snapshot(800, DuelPhase::result, 3, 50, {2, 1}, 0, false, 3, 1),
                  audio);
    CHECK(winner.requested(Event::lead_taken) == 1);
    CHECK(winner.requested(Event::victory) == 0);
    winner.update(announcer_snapshot(1000, DuelPhase::complete, 3, 50, {2, 1}, 0, false, 3, 1),
                  audio);
    CHECK(winner.requested(Event::victory) == 1);
    CHECK(winner.requested(Event::defeat) == 0);

    // The same score line is lead taken for one seat and lead lost for the other.
    aimval::DuelAnnouncer other_seat;
    other_seat.update(announcer_snapshot(1, DuelPhase::loading, 1, 50, {0, 0}, 1), audio);
    other_seat.update(announcer_snapshot(200, DuelPhase::freeze, 1, 50, {0, 0}, 1), audio);
    other_seat.update(announcer_snapshot(400, DuelPhase::result, 1, 50, {1, 0}, 1, false, 1, 1),
                      audio);
    CHECK(other_seat.requested(Event::lead_lost) == 1);
    CHECK(other_seat.requested(Event::lead_taken) == 0);

    for (const auto event : {Event::lead_taken, Event::lead_lost, Event::tied, Event::defeat,
                             Event::pause, Event::resume}) {
        CAPTURE(aimval::DuelAnnouncer::name(event));
        CHECK(announcer.requested(event) > 0);
    }
}

TEST_CASE("OnlineSession accepts every lobby random-tier loadout")
{
    for (const std::string_view weapon : {"random-early", "random-mid", "random-end", "vandal"}) {
        CAPTURE(weapon);
        CHECK(valid_room_loadout(weapon));
    }
    CHECK_FALSE(valid_room_loadout(""));
    CHECK_FALSE(valid_room_loadout("random-invalid"));
    CHECK_FALSE(valid_room_loadout("../vandal"));
    CHECK_FALSE(valid_room_loadout("abcdefghijklmnopqrstuvwxyz"));
}

TEST_CASE("OnlineSession names the opponent while a Duel waits for a reconnect")
{
    SnapshotFeed feed;
    feed.session->set_opponent_name("Reyna");
    feed.send(feed.duel(60, av::net::DuelPhase::waiting, false));
    CHECK(feed.session->status() == "Waiting for Reyna");
    feed.session->set_opponent_name({});
    CHECK(feed.session->status() == "Waiting for opponent");
}

TEST_CASE("OnlineSession keeps the current terrain when a staged load falls back")
{
    SnapshotFeed feed;
    const auto initial = feed.session->terrain();
    REQUIRE(initial);
    auto loading = feed.duel(10, av::net::DuelPhase::loading, false);
    loading.duel->loadId = 7;
    loading.duel->loadingMap = "abyss";
    loading.duel->map = "ascent";
    feed.send(loading);
    REQUIRE(feed.session->client().latest().duel->phase == av::net::DuelPhase::loading);
    auto staged = std::make_shared<av::net::MovementMap>();
    feed.session->stage_map(7, "abyss", staged);
    REQUIRE(feed.session->has_staged_map());

    // The server kept the previous map when the load timed out. The staged
    // terrain must not replace the terrain the session is actually using.
    auto fallback = feed.duel(11, av::net::DuelPhase::freeze, false);
    fallback.duel->loadId = 7;
    fallback.duel->map = "ascent";
    fallback.duel->round = 1;
    feed.send(fallback);
    CHECK(feed.session->client().latest().duel->phase == av::net::DuelPhase::freeze);
    CHECK_FALSE(feed.session->has_staged_map());
    CHECK(feed.session->map() == "ascent");
    CHECK(feed.session->terrain() == initial);
    CHECK(feed.session->status().find("Map change failed") != std::string::npos);

    loading.tick = 12;
    loading.duel->loadId = 8;
    loading.duel->loadingMap = "ascent";
    feed.send(loading);
    fallback.tick = 13;
    fallback.duel->loadId = 8;
    feed.send(fallback);
    CHECK(feed.session->status().find("Map change failed") == std::string::npos);
}

TEST_CASE("OnlineSession slot requests reconcile with PvP snapshots")
{
    using namespace av::net;
    UdpSocket server;
    server.bind(0, true);
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    const auto token = issue_token(random_secret(), random_tag(), 30);
    const auto address = UdpSocket::resolve("127.0.0.1", server.port());
    auto terrain = std::make_shared<MovementMap>();
    OnlineSession session({"TEST23", "ascent", "pvp", "vandal", token, address, terrain},
                          root);
    PlayerSettings player;
    player.binds = av::read_json(root / "data/input/default-binds.json");
    Settings settings{};
    const auto step = [&](double elapsed, const av::InputSample& input = {}) {
        session.step(input, player, settings, elapsed, {}, true);
    };
    const auto press = [&](const char* action) {
        return av::KeyEdge{player.binds.at(action).at(0).get<unsigned>(), true, 0};
    };
    std::array<char, maxDatagram> buffer{};
    UdpEndpoint peer{};
    const auto receive = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        do {
            if (const auto packet = server.receive(buffer, peer)) return *packet;
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < deadline);
        return std::string_view{};
    };
    step(tick_seconds);
    Reader hello(receive());
    REQUIRE(read_kind(hello) == Kind::hello);
    Challenge proof{};
    REQUIRE(hello.get(proof.nonce));
    proof.cookie = random_tag();
    auto challenge = message(Kind::challenge);
    challenge.put(proof.nonce);
    challenge.put(proof.cookie);
    REQUIRE(server.send(peer, challenge.data));
    step(tick_seconds);
    Reader connect(receive());
    REQUIRE(read_kind(connect) == Kind::connect);

    constexpr std::uint64_t id = 1;
    const auto key = session_key(proof, token);
    Writer welcome;
    write_welcome(welcome, 1, 0);
    REQUIRE(server.send(peer, seal(Kind::welcome, {id, 1, 0}, welcome.data, key)));
    std::uint64_t sequence = 1;
    const auto snapshot_at = [&](Tick tick, std::uint8_t slot, std::uint16_t health) {
        Snapshot snapshot;
        snapshot.tick = tick;
        auto& self = snapshot.players[0];
        self.id = id;
        self.weapon.slot = slot;
        self.weapon.health = health;
        const auto payload = encode_snapshot(snapshot, 0, {});
        REQUIRE(server.send(peer, seal(Kind::snapshot, {id, ++sequence, 0}, payload, key)));
        step(0);
        REQUIRE(session.client().latest().tick == tick);
    };
    const auto next_move = [&] {
        const auto packet = receive();
        Reader body(packet);
        Header header;
        REQUIRE(open(Kind::input, packet, key, header, body));
        const auto batch = decode_moves(body);
        REQUIRE(batch);
        REQUIRE(batch->count > 0);
        return batch->moves[0];
    };

    constexpr std::uint16_t alive = 10000;
    snapshot_at(1, 1, alive);
    av::InputSample input;
    input.edges = {press("equipSecondary")};
    SUBCASE("same-frame switch back to primary")
    {
        input.edges.push_back(press("equipPrimary"));
        step(0, input);
        step(tick_seconds);
        CHECK(requested_slot(next_move().buttons) == 0);
        CHECK(session.active_slot() == 0);
    }
    SUBCASE("a snapshot older than the switch cannot confirm it")
    {
        step(tick_seconds, input);
        const auto move = next_move();
        REQUIRE(requested_slot(move.buttons) == 1);
        input.edges = {press("equipPrimary")};
        step(tick_seconds, input);
        REQUIRE(requested_slot(next_move().buttons) == 0);
        snapshot_at(move.tick - 1, 1, alive);
        step(tick_seconds);
        CHECK(requested_slot(next_move().buttons) == 0);
    }
    SUBCASE("confirmed switch stops retransmission")
    {
        step(tick_seconds, input);
        const auto move = next_move();
        REQUIRE(requested_slot(move.buttons) == 1);
        snapshot_at(move.tick, 2, alive);
        step(tick_seconds);
        CHECK(requested_slot(next_move().buttons) == -1);
        CHECK(session.active_slot() == 1);
    }
    SUBCASE("PvP respawn drops an unconfirmed switch")
    {
        snapshot_at(2, 1, alive / 2);
        step(tick_seconds, input);
        const auto move = next_move();
        REQUIRE(requested_slot(move.buttons) == 1);
        SUBCASE("local death is observed")
        {
            snapshot_at(move.tick, 1, 0);
            step(tick_seconds);
            CHECK(requested_slot(next_move().buttons) == -1);
        }
        SUBCASE("the death snapshot was lost") {}
        snapshot_at(move.tick + 2, 1, alive);
        step(tick_seconds);
        CHECK(requested_slot(next_move().buttons) == -1);
        CHECK(session.active_slot() == 0);
        CHECK_FALSE(session.client().latest().duel);
    }
}

TEST_CASE("Duel status drops score and room code across phases")
{
    using namespace av::net;
    SnapshotFeed feed;
    CHECK(feed.session->status() == "Connecting");

    auto make_duel = [&](Tick tick, DuelPhase phase, std::uint32_t round,
                         std::uint32_t limit, std::uint32_t s0, std::uint32_t s1) {
        auto snap = feed.duel(tick, phase, phase == DuelPhase::death);
        snap.duel->round = round;
        snap.duel->sceneLimit = limit;
        snap.duel->score = {s0, s1};
        snap.duel->deadline = phase == DuelPhase::paused ? 0 : tick + 307;
        return snap;
    };

    feed.send(make_duel(1, DuelPhase::waiting, 1, 100, 0, 0));
    CHECK(feed.session->status() == "Waiting for opponent");

    feed.send(make_duel(2, DuelPhase::loading, 1, 100, 0, 0));
    CHECK(feed.session->status() == "Loading map");

    feed.send(make_duel(3, DuelPhase::paused, 1, 100, 0, 0));
    CHECK(feed.session->status() == "Paused");

    feed.send(make_duel(4, DuelPhase::freeze, 3, 100, 2, 1));
    CHECK(feed.session->status() == "Get ready | Scene 3 / 100 | 2.4 s");

    feed.send(make_duel(5, DuelPhase::fight, 3, 100, 2, 1));
    CHECK(feed.session->status() == "Scene 3 / 100");
    CHECK(feed.session->status().find(" - ") == std::string::npos);
    CHECK(feed.session->status().find("Room") == std::string::npos);

    auto death = make_duel(6, DuelPhase::death, 3, 100, 3, 1);
    death.duel->result.winner = 1;
    death.duel->result.reason = DuelEnd::elimination;
    death.duel->result.damage = {14000, 5000};
    death.duel->result.duration = 233; // 1.8203 s
    death.duel->result.reaction = {27, missingReaction}; // 210.9 ms
    feed.send(std::move(death));
    CHECK(feed.session->status() ==
          "Round won | Scene 3 / 100 | 140 damage | 1.82 s | 211 ms reaction");

    feed.send(make_duel(7, DuelPhase::fight, 4, 0, 2, 2));
    CHECK(feed.session->status() == "Scene 4");

    feed.send(make_duel(8, DuelPhase::complete, 100, 100, 60, 40));
    CHECK(feed.session->status() == "Match complete | Scene 100 / 100");
}

TEST_CASE("Overlay row layout places stats left-to-right and room code top-right")
{
    for (const auto& [w, h] : std::array<std::pair<float, float>, 2>{
             {{1920.f, 1080.f}, {2560.f, 1440.f}}}) {
        const float scale = h / 1080.f;
        const auto row = aimval::overlay_row_layout(
            {175.f * scale, 230.f * scale, 200.f * scale},
            true, true, 181.f * scale, w, scale);
        REQUIRE(row.rtt.has_value());
        REQUIRE(row.loss.has_value());
        REQUIRE(row.room.has_value());
        for (const auto& box : {row.fps, *row.rtt, *row.loss, *row.room}) {
            CHECK(box.y0 == 0.f);
            CHECK(box.y1 == doctest::Approx(32.f * scale));
            CHECK(box.x1 > box.x0);
        }
        CHECK(row.fps.x0 == doctest::Approx(4.f * scale));
        CHECK(row.rtt->x0 == doctest::Approx(row.fps.x1 + 6.f * scale));
        CHECK(row.loss->x0 == doctest::Approx(row.rtt->x1 + 6.f * scale));
        CHECK(row.room->x0 > row.loss->x1);
        CHECK(row.room->x1 == doctest::Approx(w - 4.f * scale));
    }
    const auto drill = aimval::overlay_row_layout({175.f, 0.f, 0.f}, false, false, 0.f, 1920.f, 1.f);
    CHECK_FALSE(drill.rtt.has_value());
    CHECK_FALSE(drill.loss.has_value());
    CHECK_FALSE(drill.room.has_value());
}

TEST_CASE("Online kill banner tier resets per round and increments within a round")
{
    using namespace av::net;
    SnapshotFeed feed;
    feed.send(feed.duel(1, DuelPhase::fight, false, 0, 1));
    feed.send(feed.duel(2, DuelPhase::fight, false, 0, 1),
              {feed.event(KillEvent{0, 1, 10000, 0, true, "vandal", "demonstone"}, 2, 1)});
    auto first = feed.frame();
    REQUIRE(first.kills.size() == 1);
    CHECK(first.kills[0].tier == 1);
    CHECK(first.kills[0].headshot);
    CHECK(first.kills[0].skin == "demonstone");

    // Next Duel scene (generation 2), even within 1 second: tier must reset to 1.
    feed.step(0.5);
    feed.send(feed.duel(3, DuelPhase::fight, false, 0, 2));
    feed.send(feed.duel(4, DuelPhase::fight, false, 0, 2),
              {feed.event(KillEvent{0, 1, 10000, 0, false, "vandal", "demonstone"}, 4, 2)});
    auto second_scene = feed.frame();
    REQUIRE(second_scene.kills.size() == 1);
    CHECK(second_scene.kills[0].tier == 1);

    // Second kill in the same round (generation 2), even > 3 seconds later: tier increments to 2.
    feed.step(5.0);
    feed.send(feed.duel(5, DuelPhase::fight, false, 0, 2),
              {feed.event(KillEvent{0, 1, 10000, 0, true, "vandal", "demonstone"}, 5, 2)});
    auto same_round = feed.frame();
    REQUIRE(same_round.kills.size() == 1);
    CHECK(same_round.kills[0].tier == 2);
}

TEST_CASE("Online armor type follows loadout and renders shield states offscreen")
{
    using namespace av::net;
    SnapshotFeed feed;
    auto heavy_full = feed.duel(1, DuelPhase::fight, false, 0, 1);
    heavy_full.duel->weapon = "vandal";
    heavy_full.players[0].weapon.armor = 5000;
    feed.send(heavy_full);
    const auto f_heavy = feed.frame();
    CHECK(f_heavy.hud.armor == 50);
    CHECK(f_heavy.hud.armor_type == IngameHudData::ArmorType::heavy);

    // Heavy shield damaged to 20 stays heavy-styled.
    auto heavy_dmg = feed.duel(2, DuelPhase::fight, false, 0, 1);
    heavy_dmg.duel->weapon = "vandal";
    heavy_dmg.players[0].weapon.armor = 2000;
    feed.send(heavy_dmg);
    const auto f_dmg = feed.frame();
    CHECK(f_dmg.hud.armor == 20);
    CHECK(f_dmg.hud.armor_type == IngameHudData::ArmorType::heavy);

    // Light shield (Early/Mid loadout) uses light-styled shield.
    auto light_full = feed.duel(3, DuelPhase::fight, false, 0, 2);
    light_full.duel->weapon = "spectre";
    light_full.players[0].weapon.armor = 2500;
    feed.send(light_full);
    const auto f_light = feed.frame();
    CHECK(f_light.hud.armor == 25);
    CHECK(f_light.hud.armor_type == IngameHudData::ArmorType::light);

    // Offscreen D3D11 WARP render of all four armor states.
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    IngameHud hud(device.Get(), root);
    const auto out_dir = root / "build/validation/h2";
    std::filesystem::create_directories(out_dir);

    const auto render_shot = [&](const char* filename, unsigned w, unsigned h,
                                 std::optional<int> armor, IngameHudData::ArmorType type) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)));
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));
        const float bg[4]{0.08f, 0.10f, 0.12f, 1.0f};
        ctx->ClearRenderTargetView(rtv.Get(), bg);
        D3D11_VIEWPORT vp{0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
        ctx->RSSetViewports(1, &vp);

        IngameHudData data{};
        data.active = true;
        data.health = 100;
        data.armor = armor;
        data.armor_type = type;
        data.magazine = 25;
        data.reserve = 75;
        hud.draw(ctx.Get(), rtv.Get(), w, h, data);

        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging)));
        ctx->CopyResource(staging.Get(), tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(w) * h * 4);
        for (unsigned row = 0; row < h; ++row) {
            std::memcpy(pixels.data() + static_cast<std::size_t>(row) * w * 4,
                        static_cast<const std::uint8_t*>(mapped.pData) +
                            static_cast<std::size_t>(row) * mapped.RowPitch,
                        static_cast<std::size_t>(w) * 4);
        }
        ctx->Unmap(staging.Get(), 0);
        const auto path = (out_dir / filename).string();
        CHECK(stbi_write_png(path.c_str(), static_cast<int>(w), static_cast<int>(h), 4,
                             pixels.data(), static_cast<int>(w * 4)) != 0);
    };

    render_shot("heavy-50-1080p.png", 1920, 1080, 50, IngameHudData::ArmorType::heavy);
    render_shot("heavy-20-1080p.png", 1920, 1080, 20, IngameHudData::ArmorType::heavy);
    render_shot("light-25-1080p.png", 1920, 1080, 25, IngameHudData::ArmorType::light);
    render_shot("none-0-1080p.png", 1920, 1080, std::nullopt, IngameHudData::ArmorType::none);
    render_shot("heavy-50-1440p.png", 2560, 1440, 50, IngameHudData::ArmorType::heavy);
}

TEST_CASE("Ingame HUD killfeed plates are flat and low ammo keeps the white readout")
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    IngameHud hud(device.Get(), root);

    const unsigned w = 1920, h = 1080;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)));
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));
    const float bg[4]{0.08f, 0.10f, 0.12f, 1.0f};
    ctx->ClearRenderTargetView(rtv.Get(), bg);
    D3D11_VIEWPORT vp{0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
    ctx->RSSetViewports(1, &vp);

    // One ally kill and a magazine at the former low-ammo threshold.
    IngameHudData data{};
    data.active = true;
    data.health = 100;
    data.armor = 25;
    data.armor_type = IngameHudData::ArmorType::light;
    data.magazine = 2;
    data.reserve = 20;
    data.hud_time_seconds = 5.0;
    KillFeedRow row;
    row.killer_name = "Bambooz";
    row.victim_name = "Opponent";
    row.killer_agent = "jett";
    row.victim_agent = "bot";
    row.weapon = "vandal";
    row.killer_side = KillFeedSide::ally;
    row.victim_side = KillFeedSide::enemy;
    row.alpha = 1.f;
    data.killfeed.push_back(row);

    // Second row: both duel KAY/O portraits in their picked Vulcan colors.
    KillFeedRow color_row;
    color_row.killer_name = "Bambooz";
    color_row.victim_name = "Opponent";
    color_row.killer_agent = "kayo";
    color_row.victim_agent = "kayo";
    color_row.killer_color = 0;
    color_row.victim_color = 1;
    color_row.weapon = "vandal";
    color_row.killer_side = KillFeedSide::self;
    color_row.victim_side = KillFeedSide::enemy;
    color_row.alpha = 1.f;
    data.killfeed.push_back(color_row);
    data.ally_portraits.push_back({HudPortraitKind::kayo, true, 0});
    data.enemy_portraits.push_back({HudPortraitKind::kayo, true, 1});

    hud.draw(ctx.Get(), rtv.Get(), w, h, data);

    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging)));
    ctx->CopyResource(staging.Get(), tex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(w) * h * 4);
    for (unsigned row_i = 0; row_i < h; ++row_i) {
        std::memcpy(pixels.data() + static_cast<std::size_t>(row_i) * w * 4,
                    static_cast<const std::uint8_t*>(mapped.pData) +
                        static_cast<std::size_t>(row_i) * mapped.RowPitch,
                    static_cast<std::size_t>(w) * 4);
    }
    ctx->Unmap(staging.Get(), 0);

    const auto out_dir = root / "build/validation/hud-flat";
    std::filesystem::create_directories(out_dir);
    const auto path = (out_dir / "killfeed-low-ammo-1080p.png").string();
    CHECK(stbi_write_png(path.c_str(), static_cast<int>(w), static_cast<int>(h), 4,
                         pixels.data(), static_cast<int>(w) * 4) != 0);

    const auto at = [&](unsigned x, unsigned y) {
        const auto* p = pixels.data() + (static_cast<std::size_t>(y) * w + x) * 4;
        return std::array<int, 4>{p[0], p[1], p[2], p[3]};
    };
    const auto count_color = [&](int r, int g, int b) {
        int count = 0;
        for (unsigned y = 70; y < 90; ++y) {
            for (unsigned x = 0; x < w; ++x) {
                const auto c = at(x, y);
                if (c[0] == r && c[1] == g && c[2] == b) ++count;
            }
        }
        return count;
    };

    // The row is one flat green half and one flat red half. The four-stop ramp colors are gone.
    CHECK(count_color(122, 177, 151) > 200);
    CHECK(count_color(231, 96, 89) > 200);
    CHECK(count_color(198, 98, 81) == 0);
    CHECK(count_color(222, 99, 85) == 0);
    CHECK(count_color(247, 95, 87) == 0);
    CHECK(count_color(255, 92, 103) == 0);
    CHECK(count_color(123, 148, 121) == 0);
    CHECK(count_color(110, 156, 126) == 0);
    CHECK(count_color(120, 192, 170) == 0);
    CHECK(count_color(137, 211, 188) == 0);

    // Low ammo keeps the plain white readout: no orange tint left in the magazine glyph box.
    const int readout_y = h - 58;
    int orange = 0, white = 0;
    for (int y = readout_y - 22; y <= readout_y + 22; ++y) {
        for (int x = 1920 / 2 + 290; x <= 1920 / 2 + 366; ++x) {
            const auto c = at(static_cast<unsigned>(x), static_cast<unsigned>(y));
            if (c[0] - c[2] > 60) ++orange;
            if (c[0] > 200 && c[1] > 200 && c[2] > 200) ++white;
        }
    }
    CHECK(white > 20);
    CHECK(orange == 0);

    // Light armor (25) draws the same green shield as heavy armor: MI_UI_Temp_FillableArmor is
    // green while any armor remains, light or heavy, and only goes warm white when destroyed.
    int green_shield = 0;
    for (int y = 998; y <= 1046; ++y) {
        for (int x = 535; x <= 585; ++x) {
            const auto c = at(static_cast<unsigned>(x), static_cast<unsigned>(y));
            if (c[1] > 180 && c[2] > 140 && c[0] < 110) ++green_shield;
        }
    }
    CHECK(green_shield > 40);
}

TEST_CASE("Weapon inventory column populates slots, keybinds, and renders switch and idle fade")
{
    using namespace av::net;
    SnapshotFeed feed;
    auto s = feed.duel(1, DuelPhase::fight, false, 0, 1);
    s.duel->weapon = "vandal";
    feed.send(s);
    const auto f = feed.frame();
    REQUIRE(f.hud.weapons.size() == 3);
    CHECK(f.hud.weapons[0].weapon_id == "melee");
    CHECK(f.hud.weapons[0].keybind == "3");
    CHECK_FALSE(f.hud.weapons[0].equipped);
    CHECK(f.hud.weapons[1].weapon_id == "classic");
    CHECK(f.hud.weapons[1].keybind == "2");
    CHECK_FALSE(f.hud.weapons[1].equipped);
    CHECK(f.hud.weapons[2].weapon_id == "vandal");
    CHECK(f.hud.weapons[2].keybind == "1");
    CHECK(f.hud.weapons[2].equipped);

    nlohmann::json custom_binds = {
        {"equipPrimary", nlohmann::json::array({static_cast<unsigned>('Q')})},
        {"equipSecondary", nlohmann::json::array({0x05u})},
        {"equipMelee", nlohmann::json::array({static_cast<unsigned>('3')})},
    };
    CHECK(hud_keybind_label(custom_binds, "equipPrimary", "1") == "Q");
    CHECK(hud_keybind_label(custom_binds, "equipSecondary", "2") == "M4");
    CHECK(hud_keybind_label(custom_binds, "equipMelee", "3") == "3");

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    IngameHud hud(device.Get(), root);
    const auto out_dir = root / "build/validation/h1";
    std::filesystem::create_directories(out_dir);

    const auto render_inv = [&](const char* filename, unsigned w, unsigned h,
                                int equipped_idx, double time_s, double change_s,
                                bool missing_icon = false) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)));
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));
        const float bg[4]{0.08f, 0.10f, 0.12f, 1.0f};
        ctx->ClearRenderTargetView(rtv.Get(), bg);
        D3D11_VIEWPORT vp{0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
        ctx->RSSetViewports(1, &vp);

        IngameHudData data{};
        data.active = true;
        data.health = 100;
        data.armor = 50;
        data.armor_type = IngameHudData::ArmorType::heavy;
        data.magazine = 25;
        data.reserve = 75;
        data.hud_time_seconds = time_s;
        data.last_slot_change_seconds = change_s;
        data.weapons = {
            {"melee", "Melee", "VCT 2026 Sigil", "3", equipped_idx == 0},
            {"classic", "Classic", "", "2", equipped_idx == 1},
            {missing_icon ? "unknown-gun" : "vandal", "Vandal", "Prelude to Chaos", "1", equipped_idx == 2},
        };
        hud.draw(ctx.Get(), rtv.Get(), w, h, data);

        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging)));
        ctx->CopyResource(staging.Get(), tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(w) * h * 4);
        for (unsigned row = 0; row < h; ++row) {
            std::memcpy(pixels.data() + static_cast<std::size_t>(row) * w * 4,
                        static_cast<const std::uint8_t*>(mapped.pData) +
                            static_cast<std::size_t>(row) * mapped.RowPitch,
                        static_cast<std::size_t>(w) * 4);
        }
        ctx->Unmap(staging.Get(), 0);
        const auto path = (out_dir / filename).string();
        CHECK(stbi_write_png(path.c_str(), static_cast<int>(w), static_cast<int>(h), 4,
                             pixels.data(), static_cast<int>(w * 4)) != 0);
    };

    render_inv("switch-1-1080p.png", 1920, 1080, 2, 1.0, 0.9);
    render_inv("switch-2-1080p.png", 1920, 1080, 1, 2.0, 1.9);
    render_inv("switch-3-1080p.png", 1920, 1080, 0, 3.0, 2.9);
    render_inv("idle-fade-1080p.png", 1920, 1080, 2, 8.0, 2.9);
    render_inv("switch-1-1440p.png", 2560, 1440, 2, 1.0, 0.9);
    render_inv("missing-icon-1080p.png", 1920, 1080, 2, 1.0, 0.9, true);

    // DrillSession presentation populates carried weapons and renders cleanly.
    const auto drill_path = root / "data/drills/arena.json";
    if (std::filesystem::is_regular_file(drill_path)) {
        DrillSession drill(root, Drill{"aimval-arena", "", "", "", "", "arena.json"}, 0);
        const auto drill_pres = drill.presentation();
        CHECK_FALSE(drill_pres.hud.weapons.empty());
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1920;
        td.Height = 1080;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)));
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));
        const float bg[4]{0.08f, 0.10f, 0.12f, 1.0f};
        ctx->ClearRenderTargetView(rtv.Get(), bg);
        D3D11_VIEWPORT vp{0.f, 0.f, 1920.f, 1080.f, 0.f, 1.f};
        ctx->RSSetViewports(1, &vp);
        auto drill_hud = drill_pres.hud;
        drill_hud.active = true;
        hud.draw(ctx.Get(), rtv.Get(), 1920, 1080, drill_hud);
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging)));
        ctx->CopyResource(staging.Get(), tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<std::uint8_t> pixels(1920ull * 1080ull * 4ull);
        for (unsigned row = 0; row < 1080; ++row) {
            std::memcpy(pixels.data() + static_cast<std::size_t>(row) * 1920 * 4,
                        static_cast<const std::uint8_t*>(mapped.pData) +
                            static_cast<std::size_t>(row) * mapped.RowPitch,
                        1920ull * 4ull);
        }
        ctx->Unmap(staging.Get(), 0);
        const auto drill_png = (out_dir / "drill-1080p.png").string();
        CHECK(stbi_write_png(drill_png.c_str(), 1920, 1080, 4, pixels.data(), 1920 * 4) != 0);
    }
}

TEST_CASE("D8 Duel presenter driven past the swap time holds death age and minimap pulse")
{
    using namespace av::net;
    SnapshotFeed feed;

    auto alive = feed.duel(1, DuelPhase::fight, false);
    alive.players[0].movement.position = {0, 0, 2};
    alive.players[1].movement.position = {0, 0, -4};
    feed.send(std::move(alive));
    REQUIRE(feed.session->minimap_enemy_visible());

    auto make_death = [&](Tick tick, bool enemy_dead, bool self_dead) {
        auto s = feed.duel(tick, DuelPhase::death, self_dead);
        s.players[0].movement.position = {0, 0, 2};
        s.players[1].movement.position = {0, 0, -4};
        s.players[1].weapon.health = enemy_dead ? 0 : 10000;
        s.duel->deathTick = 10;
        s.duel->nextFreeze = 10 + 256;
        s.duel->deathRegion = {0, 1};
        s.duel->deathDamage = {160, 40};
        s.duel->deathFrom = {0, 0};
        return s;
    };

    // Drive opponent death from t = 0.0 s past the 2.0 s swap threshold (256 ticks).
    feed.send(make_death(10, true, false));
    REQUIRE(feed.session->opponent_death_age().has_value());
    CHECK(*feed.session->opponent_death_age() == doctest::Approx(0.0));
    {
        const auto pres = feed.frame();
        CHECK(pres.hud.markers.empty());
        REQUIRE(pres.hud.pulses.size() == 1);
        CHECK(pres.hud.pulses.front().death_icon);
        CHECK(pres.hud.pulses.front().enemy);
        CHECK(pres.hud.pulses.front().age_seconds == doctest::Approx(0.0f));
    }

    feed.send(make_death(10 + 256, true, false));
    REQUIRE(feed.session->opponent_death_age().has_value());
    CHECK(*feed.session->opponent_death_age() == doctest::Approx(2.0));
    {
        const auto pres = feed.frame();
        REQUIRE(pres.hud.pulses.size() == 1);
        CHECK(pres.hud.pulses.front().age_seconds == doctest::Approx(2.0f));
    }

    // Drive past 2.5 s while death phase continues (e.g., before round reset).
    feed.send(make_death(10 + 320, true, false));
    REQUIRE(feed.session->opponent_death_age().has_value());
    CHECK(*feed.session->opponent_death_age() == doctest::Approx(2.5));
    {
        const auto pres = feed.frame();
        REQUIRE(pres.hud.pulses.size() == 1);
        CHECK(pres.hud.pulses.front().age_seconds == doctest::Approx(2.5f));
    }

    // Past MinimapPulseTime (5.0 s), the minimap death pulse stops.
    feed.send(make_death(10 + 640, true, false));
    REQUIRE(feed.session->opponent_death_age().has_value());
    CHECK(*feed.session->opponent_death_age() == doctest::Approx(5.0));
    CHECK(feed.frame().hud.pulses.empty());

    // Local death driven past 2.0 s also advances death_age cleanly until freeze resets it.
    auto reset = feed.duel(10 + 641, DuelPhase::freeze, false, 0, 2);
    reset.players[0].movement.position = {0, 0, 2};
    reset.players[1].movement.position = {0, 0, -4};
    feed.send(std::move(reset));
    CHECK_FALSE(feed.session->opponent_death_age().has_value());

    feed.send(make_death(10 + 642, false, true));
    auto self_past_swap = make_death(10 + 642 + 280, false, true);
    self_past_swap.duel->deathTick = 10 + 642;
    self_past_swap.duel->nextFreeze = 10 + 642 + 256;
    feed.send(std::move(self_past_swap));
    const auto self_pres = feed.frame();
    REQUIRE(self_pres.death_age.has_value());
    CHECK(*self_pres.death_age >= 2.0);
}

TEST_CASE("Minimap death pulse skips when enemy was not visible on minimap")
{
    using namespace av::net;
    SnapshotFeed feed;

    auto unseen = feed.duel(1, DuelPhase::fight, false);
    unseen.players[0].movement.position = {0, 0, 2};
    unseen.players[0].movement.view.yaw = 0;
    // Place opponent behind the viewer so SightTracker never sees them.
    unseen.players[1].movement.position = {0, 0, 12};
    for (Tick t = 1; t <= 80; ++t) {
        auto step_snap = unseen;
        step_snap.tick = t;
        feed.send(std::move(step_snap));
    }
    REQUIRE_FALSE(feed.session->minimap_enemy_visible());

    auto killed = unseen;
    killed.tick = 81;
    killed.duel->phase = DuelPhase::death;
    killed.duel->deathTick = 81;
    killed.players[1].weapon.health = 0;
    feed.send(std::move(killed));
    REQUIRE(feed.session->opponent_death_age().has_value());
    CHECK(feed.frame().hud.pulses.empty());
}

TEST_CASE("Drill death puck spawn, lifetime, and minimap pulse")
{
    using namespace av::sim;
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;

    auto make_session = [&](std::optional<std::string> map_name) {
        DrillFile syn;
        syn.item.shareCode = "synthetic-death-puck";
        syn.item.name = "Synthetic Death Puck";
        syn.item.type = DrillType::aim;
        syn.source = "synthetic-death-puck.json";
        syn.doc.meta.id = "synthetic-death-puck";
        syn.doc.meta.seed = 7;
        syn.doc.environment.map = std::move(map_name);
        syn.doc.rules.weapon = "vandal";
        syn.doc.rules.duration = 60.0;
        syn.doc.playerSpawn.position = {0.0, 0.0, 4.0};

        SceneBlock floor;
        floor.id = "floor";
        floor.shape = BlockShape::box;
        floor.position = {0.0, -0.5, 0.0};
        floor.size = {30.0, 1.0, 30.0};
        floor.collidable = true;
        syn.doc.blocks.push_back(floor);

        SceneBlock wall;
        wall.id = "wall";
        wall.shape = BlockShape::box;
        wall.position = {6.0, 1.5, -7.0};
        wall.size = {4.0, 3.0, 0.5};
        wall.collidable = true;
        syn.doc.blocks.push_back(wall);

        SceneActor actor;
        actor.id = "bot";
        actor.health = 100;
        actor.body.shape = BodyShape::humanoid;
        actor.body.headSize = 1;
        actor.body.bodyWidth = 0.44;
        actor.body.bodyHeight = 1.8;
        actor.body.look = "jett";
        syn.doc.actors.push_back(actor);

        syn.doc.spawners.push_back({"sp-1", SpawnerKind::fixed, "bot", {0.0, 0.0, -4.0}, {}});
        syn.doc.spawners.push_back({"sp-2", SpawnerKind::fixed, "bot", {6.0, 0.0, -10.0}, {}});

        const auto blocks = drill_blocks(syn.doc, false);
        const auto proj_blocks = drill_blocks(syn.doc, true);
        std::vector<ProjectileTriangle> proj_tris;
        proj_tris.reserve(proj_blocks.size());
        for (const auto& t : proj_blocks) proj_tris.push_back({t, ShotSurface::impenetrable});
        return DrillSession(source, std::move(syn), 0,
                            CollisionWorld(blocks), ProjectileWorld(proj_tris),
                            drill_ground({}, blocks, 0.7));
    };

    PlayerSettings player{};
    player.binds = av::read_json(source / "data/input/default-binds.json");
    const Settings settings{};

    SUBCASE("with map enabled, drill death emits minimap pulse for 5s and advances past 2s swap")
    {
        auto drill = make_session("ascent");
        for (int i = 0; i < 512; ++i) {
            drill.apply_input(drill.scripted_input(player, settings), player, settings);
            drill.advance(tick_seconds, nullptr);
            if (std::ranges::any_of(drill.bots(), [](const auto& b) { return !b.alive; })) break;
        }
        REQUIRE(drill.bots().size() == 2);
        const auto dead_it = std::ranges::find_if(drill.bots(), [](const auto& b) { return !b.alive; });
        REQUIRE(dead_it != drill.bots().end());
        const auto dead_id = dead_it->id;
        const auto find_dead = [&]() -> const av::sim::DrillBot& {
            const auto it = std::ranges::find(drill.bots(), dead_id, &av::sim::DrillBot::id);
            REQUIRE(it != drill.bots().end());
            return *it;
        };
        {
            const auto& bot = find_dead();
            REQUIRE_FALSE(bot.alive);
            REQUIRE(bot.deathTick.has_value());
            CHECK(*bot.deathTick >= bot.bornTick);
            CHECK(bot.deathDamage > 0);
        }

        const auto dead_age = [&]() {
            const auto& bot = find_dead();
            return (drill.round().tick() - *bot.deathTick) * tick_seconds;
        };
        CHECK(dead_age() < 2.0);
        {
            const auto pres = drill.presentation();
            REQUIRE(pres.hud.pulses.size() == 1);
            CHECK(pres.hud.pulses.front().death_icon);
            CHECK(pres.hud.pulses.front().enemy);
            CHECK(pres.hud.pulses.front().age_seconds == doctest::Approx(static_cast<float>(dead_age())));
        }

        // Advance past the 2.0 s DefaultSwapDelay (256 ticks).
        for (int i = 0; i < 256; ++i) drill.advance(tick_seconds, nullptr);
        CHECK(dead_age() >= 2.0);
        CHECK(dead_age() < 5.0);
        {
            const auto pres = drill.presentation();
            REQUIRE(pres.hud.pulses.size() == 1);
            CHECK(pres.hud.pulses.front().death_icon);
            CHECK(pres.hud.pulses.front().age_seconds == doctest::Approx(static_cast<float>(dead_age())));
        }

        // Advance past MinimapPulseTime (5.0 s).
        for (int i = 0; i < 384; ++i) drill.advance(tick_seconds, nullptr);
        CHECK(dead_age() >= 5.0);
        CHECK(drill.presentation().hud.pulses.empty());
    }

    SUBCASE("without map, drill death skips minimap pulse")
    {
        auto drill = make_session(std::nullopt);
        for (int i = 0; i < 512; ++i) {
            drill.apply_input(drill.scripted_input(player, settings), player, settings);
            drill.advance(tick_seconds, nullptr);
            if (std::ranges::any_of(drill.bots(), [](const auto& b) { return !b.alive; })) break;
        }
        REQUIRE(drill.bots().size() == 2);
        REQUIRE(std::ranges::any_of(drill.bots(), [](const auto& b) { return !b.alive; }));
        CHECK(drill.presentation().hud.pulses.empty());
    }
}
