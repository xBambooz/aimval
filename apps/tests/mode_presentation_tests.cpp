#include "../client/buy_menu_input.hpp"
#include "../client/crosshair_profile.hpp"
#include "../client/death_camera.hpp"
#include "../client/drill_session.hpp"
#include "../client/hush_hud.hpp"
#include "../client/ingame_hud.hpp"
#include "../client/kill_banner_math.hpp"
#include "../client/map_session.hpp"
#include "../client/match_chat_settings.hpp"
#include "../client/online_session.hpp"
#include "../client/overlay.hpp"
#include "../client/duel_announcer.hpp"
#include "../client/scroll_input.hpp"
#include "../../game/screens/duel_preview.hpp"

#include "av/assets/pack.hpp"
#include "av/core/json.hpp"
#include "av/render/static_map.hpp"
#include "av/core/log.hpp"
#include "av/core/sight.hpp"
#include "av/net/map_assets.hpp"
#include "net_fixture.hpp"

#include <d3d11.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <doctest/doctest.h>
#include <fstream>
#include <iterator>
#include <limits>
#include <numbers>
#include <set>
#include <thread>

TEST_CASE("Minimized menus skip presenting while the room and lobby keep polling")
{
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "apps/client/frame_loop.cpp";
    std::ifstream source(path);
    REQUIRE(source.good());
    const std::string code(std::istreambuf_iterator<char>{source.rdbuf()}, {});
    const auto start = code.find("if (minimized || (menus->connecting && background_cap)");
    REQUIRE(start != code.npos);
    const auto draw = code.find("if (!auto_restart && !menus->connecting && !minimized)", start);
    REQUIRE(draw != code.npos);
    const auto after_draw = code.find("if (restart_test && restart_test_results_at", draw);
    REQUIRE(after_draw != code.npos);
    CHECK(code.find("online->step(", start) < draw);
    CHECK(code.find("menus->draw(renderer", draw) < after_draw);
    CHECK(code.find("party_request.wait_for(", after_draw) != code.npos);
    CHECK(code.find("connecting.wait_for(", after_draw) != code.npos);
}

TEST_CASE("Wave HUD shows current group and countdown")
{
    av::sim::DrillWaves waves;
    waves.wave = 2; waves.waves = 3; waves.group = 2; waves.groups = 2;
    waves.play = 1; waves.plays = 2; waves.next = 0.5; waves.first = false;
    auto text = aimval::wave_hud_text(waves);
    CHECK(text.title == "Next group 2/2");
    CHECK(text.detail == "0.5 s   Wave 2/3");
    waves.phase = av::sim::DrillWaves::Phase::live;
    text = aimval::wave_hud_text(waves);
    CHECK(text.title == "Wave 2/3");
    CHECK(text.detail == "Group 2/2   Play 1/2");
    waves.phase = av::sim::DrillWaves::Phase::done;
    text = aimval::wave_hud_text(waves);
    CHECK(text.title == "All waves cleared");
    CHECK(text.kind == aimval::MatchTitleKind::waves_cleared);
}

TEST_CASE("mode_presentation match titles follow state changes and retain their last text during dismissal")
{
    using namespace aimval;
    using Kind = MatchTitleKind;
    MatchTitleTimeline timeline;
    CHECK_FALSE(timeline.update({}, 1.).has_value());
    const auto begin = timeline.update({Kind::respawning, "Respawning", "3.2 s"}, 2.);
    REQUIRE(begin.has_value());
    CHECK(begin->intro == 0.);
    CHECK_FALSE(begin->outro);
    const auto intro = timeline.update({Kind::respawning, "Respawning", "3.1 s"}, 2.14);
    REQUIRE(intro.has_value());
    CHECK(intro->intro == doctest::Approx(.14));
    CHECK_FALSE(intro->outro);
    CHECK(timeline.current().detail == "3.1 s");
    const auto hold = timeline.update({Kind::respawning, "Respawning", "0.5 s"}, 4.);
    REQUIRE(hold.has_value());
    CHECK(hold->intro == 2.);
    CHECK_FALSE(hold->outro);
    const auto dismiss = timeline.update({}, 4.01);
    REQUIRE(dismiss.has_value());
    CHECK(dismiss->outro == 0.);
    const auto outro = timeline.update({}, 4.11);
    REQUIRE(outro.has_value());
    REQUIRE(outro->outro.has_value());
    CHECK(*outro->outro == doctest::Approx(.1));
    CHECK(timeline.current().detail == "0.5 s");
    CHECK_FALSE(timeline.update({}, 4.35).has_value());
    CHECK(timeline.current().empty());

    REQUIRE(timeline.update({Kind::paused, "Paused"}, 5.).has_value());
    const auto resumed = timeline.update({Kind::resuming, "Resuming", "2.9 s"}, 5.4);
    REQUIRE(resumed.has_value());
    CHECK(resumed->intro == 0.);
    CHECK_FALSE(resumed->outro);
    CHECK_FALSE(timeline.update({}, 8.).has_value());
    CHECK(timeline.current().empty());
}

TEST_CASE("Playing a server opens agent selection before connecting")
{
    const auto read_source = [](const char* relative) {
        std::ifstream file(std::filesystem::path(AV_TEST_SOURCE_ROOT) / relative);
        REQUIRE(file.good());
        return std::string(std::istreambuf_iterator<char>{file.rdbuf()}, {});
    };
    const auto screen = read_source("game/screens/player_screens.cpp");
    const auto play = screen.find("action == \"join-server\"");
    REQUIRE(play != screen.npos);
    const auto dispatch = screen.find("handle_agent_action(action, element)", play);
    REQUIRE(dispatch != screen.npos);
    CHECK(screen.find("join_browser_room(code)", play) < dispatch);
    const auto join_browser = screen.find("void PlayerScreens::join_browser_room(");
    REQUIRE(join_browser != screen.npos);
    CHECK(screen.find("duel_lobby_action(\"play\", code)", join_browser) <
          screen.find("void PlayerScreens::update_quick_status(", join_browser));
    const auto picker_doc = read_source("game/screens/documents/agent_picker.rml");
    CHECK(picker_doc.find("action=\"ap-confirm\"") != picker_doc.npos);
    const auto picker_actions = read_source("game/screens/screen_collection.cpp");
    const auto choose = picker_actions.find("action == \"ap-pick\"");
    const auto confirm_action = picker_actions.find("action == \"ap-confirm\"", choose);
    REQUIRE(choose != picker_actions.npos);
    REQUIRE(confirm_action != picker_actions.npos);
    CHECK(picker_actions.find("server_agent_choice_ = *picked", choose) < confirm_action);
    CHECK(picker_actions.find("action_ = menus_.confirm_server_agent()", confirm_action) != picker_actions.npos);

    const auto frame = read_source("apps/client/frame_loop.cpp");
    const auto gate = frame.find("if (party_pick_agent &&");
    REQUIRE(gate != frame.npos);
    const auto picker = frame.find("menus->open_server_agent_picker();", gate);
    REQUIRE(picker != frame.npos);
    CHECK(frame.find("} else {", picker) < frame.find("action = MenuAction::connect;", picker));

    const auto menus = read_source("apps/client/menus.cpp");
    const auto confirm = menus.find("MenuAction Menus::confirm_server_agent()");
    REQUIRE(confirm != menus.npos);
    CHECK(menus.find("room_request.server_agent = server_agent_choice_", confirm) <
          menus.find("return MenuAction::connect;", confirm));
}

namespace {

aimval::MapLoadIdentity authoritative_load(const aimval::OnlineSession& session)
{
    const auto& snapshot = session.client().latest();
    REQUIRE(snapshot.duel);
    const auto& duel = *snapshot.duel;
    return {duel.loadId, duel.mapGeneration, snapshot.generation, duel.loadingMap, duel.map};
}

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
                          std::shared_ptr<av::net::MovementMap> terrain = {},
                          av::net::Tag room = av::net::random_tag(), std::string server_agent = {},
                          std::uint64_t capabilities = 0)
    {
        using namespace av::net;
        server.bind(0, true);
        const auto token = issue_token(random_secret(), room, 30);
        const auto address = UdpSocket::resolve("127.0.0.1", server.port());
        RoomConnection connection{"TEST23", "ascent", std::move(mode), std::string(weapon), token,
                                  address, terrain ? std::move(terrain) : std::make_shared<MovementMap>()};
        connection.server_agent = std::move(server_agent);
        session = std::make_unique<OnlineSession>(std::move(connection), root);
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
        REQUIRE(server.send(peer, seal(Kind::welcome, {id, 1, capabilities}, welcome.data, key)));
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
              DrillAudio* audio = nullptr, bool foley_metadata = false,
              std::uint64_t watching_target = 0, bool dm_presentation = false,
              bool dm_names = false, bool defer = false)
    {
        using namespace av::net;
        if (watching_target) snapshot.arenaWaiting = true;
        const auto through = events.empty() ? events_sent : events.front().id - 1;
        const auto payload = encode_snapshot(snapshot, 0, {}, through, events, nullptr,
                                             GameProtocol::current, true, false, foley_metadata, false,
                                             dm_presentation, dm_names);
        const auto kind = watching_target ? Kind::arenaView : Kind::snapshot;
        REQUIRE(server.send(peer, seal(kind, {id, ++sequence, watching_target}, payload, key)));
        if (defer) return;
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

TEST_CASE("mode_presentation Duels equips a waiting purchase and submits it in the next fight")
{
    using namespace av::net;
    SnapshotFeed feed("arena", "vandal", {}, arenaRoomId);
    auto& session = *feed.session;
    CHECK_FALSE(session.can_buy());
    Tick tick = 0;
    for (const std::string_view gun : {"sheriff", "phantom", "marshal"}) {
        auto waiting = feed.pvp(++tick, 0, false);
        waiting.players[1] = {};
        waiting.arenaWaiting = true;
        feed.send(waiting);
        REQUIRE(session.can_buy());
        session.buy_weapon(gun);
        CHECK(session.weapon() == gun);
        waiting.tick = ++tick;
        feed.send(waiting);
        CHECK(session.weapon() == gun);

        ++tick;
        auto freeze = feed.duel(tick, DuelPhase::freeze, false, 0, tick + 1);
        freeze.duel->weapon = "vandal";
        feed.send(freeze);
        feed.step(tick_seconds);
        bool sent = false;
        for (int i = 0; i < 10 && !sent; ++i) {
            const auto packet = feed.receive();
            if (packet.empty()) break;
            Header header{};
            Reader body("");
            if (!open(Kind::input, packet, feed.key, header, body)) continue;
            const auto moves = decode_moves(body);
            sent = moves && moves->control == DuelControl::buyWeapon && moves->weapon == gun;
        }
        CHECK(sent);
        freeze.tick = ++tick;
        freeze.duel->weapon = gun;
        freeze.players[0].weapon.slot = gun == "sheriff" ? 2 : 1;
        feed.send(freeze);
        CHECK(session.weapon() == gun);
    }

    SnapshotFeed private_duel;
    auto waiting = private_duel.duel(1, DuelPhase::waiting, false);
    waiting.players[1] = {};
    private_duel.send(waiting);
    REQUIRE(private_duel.session->can_buy());
    private_duel.session->buy_weapon("ghost");
    CHECK(private_duel.session->weapon() == "ghost");
}

TEST_CASE("A borrowed online tick is repaid before another borrow")
{
    TickAccumulator timer;
    CHECK(timer.advance(.25 * tick_seconds) == 0);
    CHECK(timer.borrow());
    CHECK(timer.alpha() == -.75);
    CHECK(timer.advance(.5 * tick_seconds) == 0);
    CHECK_FALSE(timer.borrow());
    CHECK(timer.advance(.25 * tick_seconds) == 0);
    CHECK(timer.advance(100 * tick_seconds) == 8);
    CHECK(timer.alpha() == 0);
}

TEST_CASE("A ready online shot predicts on the click frame and repays its tick")
{
    using namespace av::net;
    for (const std::string_view mode : {"duels", "arena", "deathmatch"}) {
        for (const int fps : {128, 144, 240, 480}) {
            CAPTURE(mode);
            CAPTURE(fps);
            SnapshotFeed feed(mode == "deathmatch" ? "deathmatch" : "duels", "vandal", {},
                              mode == "arena" ? arenaRoomId : random_tag());
            auto snapshot = feed.duel(3, DuelPhase::fight, false);
            snapshot.deathmatchActive = mode == "deathmatch";
            snapshot.players[0].weapon.magazine = 30;
            snapshot.players[0].weapon.fireAge = 65535;
            feed.send(snapshot);
            const auto step = [&](const av::InputSample& input, double elapsed) {
                return feed.session->step(input, feed.player, feed.settings, elapsed, {}, true);
            };
            const auto first_tick = feed.session->client().next_move_tick();
            av::InputSample tap;
            tap.edges = {{1, true, 0}, {1, false, 0}};
            const double frame = 1.0 / fps;
            CHECK(step(tap, frame));
            CHECK(feed.session->client().next_move_tick() == first_tick + 1);
            CHECK_FALSE(step({}, 2 * tick_seconds - frame));
            CHECK(feed.session->client().next_move_tick() == first_tick + 2);

            // The next tap is still within the Vandal's recovery. It cannot borrow another tick.
            CHECK_FALSE(step(tap, .25 * tick_seconds));
            CHECK(feed.session->client().next_move_tick() == first_tick + 2);
            CHECK_FALSE(step({}, .75 * tick_seconds));
            CHECK(feed.session->client().next_move_tick() == first_tick + 3);
        }
    }
}

TEST_CASE("OnlineSession predicts one Classic shot per press through reconciliation")
{
    using namespace av::net;
    for (const auto* mode : {"duels", "deathmatch"}) {
        CAPTURE(mode);
        SnapshotFeed feed(mode, "classic");
        auto snapshot = feed.duel(3, DuelPhase::fight, false);
        snapshot.deathmatchActive = std::string_view(mode) == "deathmatch";
        auto& weapon = snapshot.players[0].weapon;
        weapon.slot = 2;
        weapon.magazine = 12;
        weapon.fireAge = 65535;
        feed.send(snapshot);
        const auto step = [&](const av::InputSample& input) {
            return feed.session->step(input, feed.player, feed.settings, tick_seconds, {}, true);
        };
        av::InputSample press;
        press.edges = {{1, true, 0}};
        REQUIRE(step(press));
        weapon = feed.session->client().predicted().weapon;
        REQUIRE(weapon.magazine == 11);
        snapshot.tick = feed.session->client().next_move_tick() - 1;
        feed.send(snapshot);
        for (int tick = 0; tick < 24; ++tick) CHECK_FALSE(step({}));
        CHECK(feed.session->client().predicted().weapon.magazine == 11);

        av::InputSample click;
        click.edges = {{1, false, 0}, {1, true, 0}};
        CHECK(step(click));
        CHECK(feed.session->client().predicted().weapon.magazine == 10);
    }
}

TEST_CASE("An online queued click keeps its movement, stance, zoom, aim and rewind view")
{
    using namespace av::net;
    const char* mode = "duels";
    unsigned walk = VK_LSHIFT, ads = VK_RBUTTON;
    SUBCASE("default binds") {}
    SUBCASE("Duels side buttons") {
        walk = VK_XBUTTON1;
        ads = VK_XBUTTON2;
    }
    SUBCASE("Deathmatch side buttons") {
        mode = "deathmatch";
        walk = VK_XBUTTON2;
        ads = VK_XBUTTON1;
    }
    SnapshotFeed feed(mode, "vandal", {}, random_tag(), {}, shotAimCapability);
    feed.player.binds.at("walk") = {walk};
    feed.player.binds.at("ads") = {ads};
    feed.player.ads_toggle = false;
    feed.player.crouch_toggle = true;
    auto snapshot = feed.duel(3, DuelPhase::fight, false);
    snapshot.deathmatchActive = std::string_view(mode) == "deathmatch";
    snapshot.players[0].weapon.magazine = 30;
    snapshot.players[0].weapon.fireAge = 65535;
    feed.send(snapshot);

    av::InputSample click;
    using KindOfInput = av::InputEvent::Kind;
    click.events = {{KindOfInput::key, true, 87}, {KindOfInput::key, true, walk},
        {KindOfInput::key, true, 162}, {KindOfInput::key, false, 162},
        {KindOfInput::key, true, ads}, {KindOfInput::motion, false, 0, 100},
        {KindOfInput::key, true, 1}, {KindOfInput::key, false, 1}};
    const ShotView click_view{2, 16384, 2, 1};
    const auto first_tick = feed.session->client().next_move_tick();
    CHECK_FALSE(feed.session->step(click, feed.player, feed.settings, 0, click_view, true));
    CHECK(feed.session->client().next_move_tick() == first_tick);

    av::InputSample later;
    later.events = {{KindOfInput::key, false, 87}, {KindOfInput::key, true, 68},
        {KindOfInput::key, false, walk}, {KindOfInput::key, false, ads},
        {KindOfInput::key, true, 162}, {KindOfInput::key, false, 162},
        {KindOfInput::motion, false, 0, 100}};
    feed.session->step(later, feed.player, feed.settings, 2 * tick_seconds, {}, true);
    const auto packet = [&] {
        const auto first = feed.receive();
        REQUIRE_FALSE(first.empty());
        return feed.receive();
    }();
    Header header;
    Reader body("");
    REQUIRE(open(Kind::input, packet, feed.key, header, body));
    const auto batch = decode_moves(body);
    REQUIRE(batch);
    REQUIRE(batch->count == 2);
    constexpr auto stance = static_cast<std::uint32_t>(MoveButton::crouch) |
                            static_cast<std::uint32_t>(MoveButton::walk);
    const auto& shot = batch->moves[1];
    CHECK(shot.tick == first_tick);
    CHECK(shot.shotCount == 1);
    CHECK(shot.moveAxes == std::array<std::int8_t, 2>{127, 0});
    CHECK((shot.buttons & stance) == stance);
    CHECK(requested_zoom(shot.buttons) == 1);
    CHECK(batch->views[1][0] == click_view);
    REQUIRE(shot.shots[0].aim);
    CHECK(shot.shots[0].aim->yaw != shot.yaw);
    const auto& next = batch->moves[0];
    CHECK(next.tick == first_tick + 1);
    CHECK(next.shotCount == 0);
    CHECK(next.moveAxes == std::array<std::int8_t, 2>{0, 127});
    CHECK((next.buttons & stance) == 0);
    CHECK(requested_zoom(next.buttons) == 0);
}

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

TEST_CASE("mode_presentation Duels waiting range loads an original map and refills in the kill tick")
{
    namespace fs = std::filesystem;
    using nlohmann::json;
    const auto root = fs::path(AV_TEST_SCRATCH) / "waiting-range";
    const auto content = root / "content";
    const auto pack_path = content / "maps" / (std::string(waiting_range_map_id) + ".pack");
    fs::create_directories(pack_path.parent_path());
    fs::remove(pack_path);
    const struct RestoreEnv {
        const wchar_t* key;
        std::wstring value;
        explicit RestoreEnv(const wchar_t* name) : key(name)
        {
            if (const auto* previous = _wgetenv(name)) value = previous;
        }
        ~RestoreEnv() { _wputenv_s(key, value.c_str()); }
    } restore_content{L"AIMVAL_CONTENT"}, restore_upstream{L"AIMVAL_UPSTREAM"},
      restore_assets{L"AIMVAL_ASSETS"};
    REQUIRE(_wputenv_s(L"AIMVAL_CONTENT", content.c_str()) == 0);
    // Use the fixture's collision blob even when the developer has this map installed.
    REQUIRE(_wputenv_s(L"AIMVAL_UPSTREAM", root.c_str()) == 0);
    REQUIRE(_wputenv_s(L"AIMVAL_ASSETS", root.c_str()) == 0);

    auto [unavailable, missing] = DrillSession::start_waiting_range(root, "vandal", "classic", "valorant", 7);
    CHECK_FALSE(unavailable);
    CHECK(missing.empty());

    const auto source = fs::path(AV_TEST_SOURCE_ROOT) / "data";
    fs::create_directories(root / "data");
    fs::copy(source / "rulesets", root / "data/rulesets",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    fs::copy_file(source / "maps.json", root / "data/maps.json", fs::copy_options::overwrite_existing);
    const std::array vertices{std::array{-166.f, 12.516855f, -78.f}, std::array{-166.f, 12.516855f, -18.f},
                              std::array{-106.f, 12.516855f, -18.f}, std::array{-106.f, 12.516855f, -78.f}};
    const std::vector<unsigned> indices{0, 1, 2, 0, 2, 3};
    json positions = json::array();
    for (const auto& vertex : vertices)
        for (auto component : vertex) positions.push_back(component);
    const auto identity = std::array{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    const json collision{{"map", waiting_range_map_id}, {"space", "studio-m"},
        {"prims", json::array({{{"name", "Floor"}, {"pos", positions}, {"idx", indices}, {"tris", 2}}})},
        {"sets", {{"pawn", {{"prim", {0}}, {"m", identity}, {"count", 1}, {"tris", 2}}}}}};
    av::assets::Pack pack;
    auto& material = pack.scene.materials.emplace_back();
    material.base_color = {.52f, .48f, .38f, 1.f};
    material.double_sided = true;
    auto& mesh = pack.scene.meshes.emplace_back().primitives.emplace_back();
    mesh.material = 0;
    for (const auto& point : vertices) {
        auto& vertex = mesh.vertices.emplace_back();
        vertex.position = point;
        vertex.normal = {0, 1, 0};
        vertex.color = {1, 1, 1, 1};
    }
    mesh.indices.assign(indices.begin(), indices.end());
    auto& node = pack.scene.nodes.emplace_back();
    node.mesh = 0;
    node.local = node.world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    pack.scene.roots = {0};
    const auto blob = [&](std::string name, std::string_view value) {
        const auto bytes = std::as_bytes(std::span(value));
        pack.blobs.push_back({"aim-maps/" + std::string(waiting_range_map_id) + "." + name, {bytes.begin(), bytes.end()}});
    };
    blob("pvs.json", R"({"cell":1,"layer":1,"batches":[],"cells":{}})");
    blob("lightmaps.json", "null");
    blob("lights.json", R"({"lights":[],"fogs":[]})");
    blob("collision.json", collision.dump());
    av::assets::write_pack(pack_path, pack);

    auto [range, resolved_pack] = DrillSession::start_waiting_range(root, "vandal", "classic", "valorant", 7);
    REQUIRE(range);
    CHECK(resolved_pack == pack_path);
    CHECK(range->drill_file().doc.environment.map == waiting_range_map_id);
    CHECK(range->round().player().position.x == doctest::Approx(-132.61633));
    CHECK_FALSE(av::net::is_duel_map(waiting_range_map_id));
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)));
    av::StaticMap map(device.Get(), resolved_pack);
    const D3D11_TEXTURE2D_DESC desc{96, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    CHECK(map.draw(context.Get(), target.Get(), 96, 64, range->camera(103), {}, {}, false).drawn >= 1);

    const auto active_ids = [&] {
        std::set<std::uint32_t> ids;
        for (const auto& bot : range->bots()) {
            if (!bot.alive) continue;
            const auto d = bot.position - Vec3{-136, 13.40, -48.25};
            CHECK(std::hypot(d.x, d.z) >= 7);
            CHECK(std::hypot(d.x, d.z) <= 18);
            CHECK(std::abs(std::atan2(-d.x, -d.z) - 1.5707963) <= std::numbers::pi / 6);
            CHECK(bot.yaw == doctest::Approx(std::atan2(-d.x, -d.z)));
            CHECK(bot.health == 100);
            CHECK(bot.armor == 0);
            CHECK(bot.crouch == 0);
            for (const auto& other : range->bots()) {
                if (!other.alive || other.id >= bot.id) continue;
                CHECK(std::hypot(other.position.x - bot.position.x, other.position.z - bot.position.z) >= 2);
            }
            ids.insert(bot.id);
        }
        CHECK(ids.size() == 5);
        return ids;
    };
    const auto step = [&] { range->advance(tick_seconds, nullptr); };
    step();
    const auto initial = active_ids();
    REQUIRE(initial.size() == 5);
    for (int i = 0; i < 20; ++i) step();
    CHECK(active_ids() == initial);
    const auto eye = range->round().pose().eye;
    const auto nearest = std::ranges::min_element(range->bots(), {}, [&](const auto& bot) {
        const auto offset = bot.position - eye;
        return std::hypot(offset.x, offset.y, offset.z);
    });
    REQUIRE(nearest != range->bots().end());
    const auto target_id = nearest->id;
    av::sim::DrillBodies::Shapes storage;
    const auto shapes = range->bodies().place(*nearest->body, range->bot_draw_pose(*nearest, 1), storage);
    const auto torso = std::ranges::find(shapes, av::sim::HitZone::body, &av::sim::HitShape::zone);
    REQUIRE(torso != shapes.end());
    const auto aim = torso->center - eye;
    constexpr auto degrees = 180 / std::numbers::pi;
    const auto yaw = std::atan2(-aim.x, -aim.z) * degrees;
    const auto pitch = std::atan2(aim.y, std::hypot(aim.x, aim.z)) * degrees;
    PlayerSettings player;
    player.binds = av::read_json(source / "input/default-binds.json");
    Settings settings{};
    settings.pitch_limit = 89;
    av::InputSample press;
    const auto fire = player.binds.at("fire").at(0).get<unsigned>();
    press.edges.push_back({fire, true, 0});
    press.edges.push_back({fire, false, 0});
    range->set_view_angles(90, -80);
    range->apply_input(press, player, settings);
    step();
    CHECK(range->result().shots == 1);
    CHECK(range->weapon_view().kill_count == 0);
    CHECK(range->waiting_range_score() == 0);
    for (int recovery = 0; recovery < 40; ++recovery) step();
    for (int attempt = 0; attempt < 8 && range->result().kills == 0; ++attempt) {
        range->set_view_angles(yaw, pitch);
        range->apply_input(press, player, settings);
        step();
        if (range->result().kills == 0)
            for (int recovery = 0; recovery < 40; ++recovery) step();
    }
    REQUIRE(range->result().kills == 1);
    CHECK(range->weapon_view().kill_count == 1);
    CHECK(range->waiting_range_score() == 1);
    const auto replaced = active_ids();
    CHECK_FALSE(replaced.contains(target_id));
    CHECK(std::ranges::count_if(replaced, [&](auto id) { return !initial.contains(id); }) == 1);
    const auto kills_at = range->round().tick();
    for (int i = 1; i < 60 * av::sim::tick_rate; ++i) step();
    CHECK(range->round().tick() == kills_at + 60 * av::sim::tick_rate - 1);
    CHECK(active_ids() == replaced);
    CHECK(range->waiting_range_score() == 1);
    CHECK(range->buy_weapon("phantom"));
    CHECK(range->active_weapon() == "phantom");
    step();
    const auto reset = active_ids();
    CHECK(std::ranges::none_of(reset, [&](auto id) { return replaced.contains(id); }));
    CHECK(range->weapon_view().kill_count == 1);
    CHECK(range->waiting_range_score() == 0);
    CHECK_FALSE(range->result().complete);

    // Re-entry uses the same prepared scene even if its source pack is unavailable.
    REQUIRE(fs::remove(pack_path));
    for (int visit = 0; visit < 20; ++visit) {
        range->reset_waiting_range("vandal");
        CHECK(range->active_weapon() == "vandal");
        CHECK(range->round().weapon_state().magazine == range->round().weapon().magazineSize);
        CHECK(range->result().shots == 0);
        CHECK(range->result().kills == 0);
        CHECK(range->weapon_view().kill_count == 0);
        CHECK(range->waiting_range_score() == 0);
        CHECK(range->result().time == 0);
        CHECK(range->bots().empty());
        step();
        CHECK(active_ids().size() == 5);
        range->apply_input(press, player, settings);
        step();
        CHECK(range->result().shots == 1);
        CHECK(range->waiting_range_score() == static_cast<int>(range->result().kills));
    }
}

TEST_CASE("mode_presentation Range ceiling scoreboard placement matches Tech_1_Scoreboard_2")
{
    using Spec = av::StaticMap::RangeScoreboardSpec;
    const auto dot = [](std::array<float, 3> a, std::array<float, 3> b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const auto sub = [](std::array<float, 3> a, std::array<float, 3> b) -> std::array<float, 3> {
        return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    };
    // Axis unit orthogonality and right-handed outward normal toward player (+X, tilted -15 deg Y).
    CHECK(dot(Spec::screen_normal, Spec::screen_right) == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(dot(Spec::screen_normal, Spec::screen_up) == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(dot(Spec::screen_right, Spec::screen_up) == doctest::Approx(0.0f).epsilon(1e-5f));
    CHECK(Spec::screen_normal[0] == doctest::Approx(std::cos(15.0 * std::numbers::pi / 180.0)).epsilon(1e-5));
    CHECK(Spec::screen_normal[1] == doctest::Approx(-std::sin(15.0 * std::numbers::pi / 180.0)).epsilon(1e-5));

    // All four hanging text centers sit 0.89 cm (0.0089 m) in front of the screen plane.
    for (const auto& pos : {Spec::score_label, Spec::score_digits, Spec::remaining_label, Spec::remaining_digits}) {
        const float dist = dot(sub(pos, Spec::screen_tl), Spec::screen_normal);
        CHECK(dist == doctest::Approx(0.0089f).epsilon(0.001f));
        // Inside horizontal screen width (Z_av in [-52.4283, -44.0846]) and vertical height.
        CHECK(pos[2] < Spec::screen_tl[2]);
        CHECK(pos[2] > Spec::screen_tr[2]);
        CHECK(pos[1] < Spec::screen_tl[1]);
        CHECK(pos[1] > Spec::screen_bl[1]);
    }

    // Score & Remaining rows share top header and bottom counter elevations.
    CHECK(Spec::score_label[1] == doctest::Approx(Spec::remaining_label[1]).epsilon(1e-4f));
    CHECK(Spec::score_digits[1] == doctest::Approx(Spec::remaining_digits[1]).epsilon(1e-4f));
    CHECK(Spec::score_label[1] > Spec::score_digits[1]);
    CHECK(Spec::score_label[2] > Spec::remaining_label[2]);
    CHECK(Spec::digit_world_size_m == doctest::Approx(1.20f));
    CHECK(Spec::label_em_height_m == doctest::Approx(20.0f * (96.0f / 72.0f) * 0.01f).epsilon(1e-5f));
}

TEST_CASE("mode_presentation Duels range gating follows arena controls and the pairing snapshot")
{
    using namespace av::net;
    SnapshotFeed feed("arena", "vandal", {}, arenaRoomId, {}, observedViewCapability);
    const auto send_roster = [&](bool spectator) {
        Writer page;
        page.put(std::uint8_t{0});
        page.put(std::uint8_t{2});
        for (const auto id : {feed.id, feed.id + 1}) {
            page.put(id);
            page.put(std::uint64_t{0});
            page.put(std::uint64_t{0});
            for (int i = 0; i < 8; ++i) page.put(std::uint32_t{0});
            page.put(std::uint16_t{0});
            page.put(std::uint8_t{0});
        }
        REQUIRE(feed.server.send(feed.peer,
            seal(Kind::arenaRoster, {feed.id, ++feed.sequence, 0}, page.data, feed.key)));
        Writer state;
        state.put(arenaStatePageMarker);
        state.put(std::uint8_t{0});
        state.put(std::uint8_t{2});
        state.put(feed.id);
        state.put(std::uint64_t{0});
        state.put(std::uint64_t{0});
        state.put(std::uint8_t(spectator));
        state.put(feed.id + 1);
        state.put(feed.id);
        state.put(std::uint64_t{0});
        state.put(std::uint8_t{0});
        REQUIRE(feed.server.send(feed.peer,
            seal(Kind::arenaRoster, {feed.id, ++feed.sequence, 0}, state.data, feed.key)));
        feed.step();
    };
    auto waiting = feed.pvp(1, 0, false);
    waiting.players[1] = {};
    waiting.arenaWaiting = true;
    using RangeView = OnlineSession::WaitingRangeView;
    feed.send(waiting);
    CHECK(feed.session->waiting_range_view(true) == RangeView::loading);
    send_roster(false);
    CHECK(feed.session->waiting_range_view(false) == RangeView::loading);
    CHECK(feed.session->waiting_range_view(true) == RangeView::range);
    REQUIRE(feed.session->can_run_waiting_range());
    CHECK(feed.session->match_chat_available());
    CHECK(feed.session->match_agent_picker_mask() != 0);
    CHECK(agent_picker_down(feed.player.binds, [](unsigned key) { return key == VK_F2; }, true));
    const auto mode = scoreboard_mode_for(false, true, feed.session->client().in_arena(), false, false);
    CHECK(mode == ScoreboardMode::arena);
    CHECK(scoreboard_visible(mode, true, true, false, false, false));
    for (const auto choice : {ArenaChoice::rtv, ArenaChoice::challenge, ArenaChoice::accept,
                              ArenaChoice::spectate, ArenaChoice::watch}) {
        const auto target = choice == ArenaChoice::rtv || choice == ArenaChoice::spectate ? 0 : feed.id + 1;
        feed.session->arena_choice(choice, target);
        Header header{};
        Reader body("");
        REQUIRE(open(Kind::arenaChoice, feed.receive(), feed.key, header, body));
        std::uint8_t action{};
        REQUIRE(body.get(action));
        CHECK(action == static_cast<std::uint8_t>(choice));
        CHECK(feed.session->can_run_waiting_range());
    }
    send_roster(true);
    CHECK(feed.session->waiting_range_view(false) == RangeView::match);
    CHECK_FALSE(feed.session->can_run_waiting_range());
    send_roster(false);
    REQUIRE(feed.session->can_run_waiting_range());
    auto spectating = feed.duel(2, DuelPhase::fight, false);
    std::swap(spectating.players[0], spectating.players[1]);
    feed.send(spectating, {}, nullptr, false, feed.id + 1);
    CHECK_FALSE(feed.session->can_run_waiting_range());
    waiting.tick = 3;
    feed.send(waiting);
    REQUIRE(feed.session->can_run_waiting_range());

    auto duel = feed.duel(4, DuelPhase::freeze, false, 0, 2);
    duel.players[0].weapon.magazine = 19;
    feed.send(duel, {}, nullptr, false, 0, false, false, true);
    const auto begin = std::chrono::steady_clock::now();
    feed.step();
    CHECK_FALSE(feed.session->can_run_waiting_range());
    const auto live = feed.frame();
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin);
    MESSAGE("Pairing snapshot to clean online presentation: ", elapsed.count(), " ms");
    CHECK(feed.session->client().id() == feed.id);
    REQUIRE(feed.session->client().latest().duel.has_value());
    CHECK(feed.session->client().latest().duel->phase == DuelPhase::freeze);
    CHECK(feed.session->client().latest().players[0].weapon.magazine == 19);
    CHECK(live.kills.empty());
    REQUIRE(live.effects);
    CHECK(live.effects->tracers().empty());
    CHECK(live.effects->decals().empty());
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
    CHECK(hd.charge_top == 1040.f);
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
    CHECK(qhd.charge_top == doctest::Approx(1386.6667f));
    CHECK(qhd.key_cy == doctest::Approx(1421.3333f));
    CHECK(qhd.slot_cx(0) == 1054.f);
    CHECK(qhd.slot_cx(1) == doctest::Approx(1204.6667f));
    CHECK(qhd.slot_cx(2) == doctest::Approx(1355.3333f));
    CHECK(qhd.slot_cx(3) == 1506.f);

    for (const auto layout : {hd, qhd}) {
        // The 20-row ornament has a transparent first row.
        CHECK(layout.icon_cy + .5f * layout.icon_size < layout.charge_top + layout.charge_height / 20.f);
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
    CHECK(legacy.divider_y == legacy.charge_top);
    CHECK(legacy.outline_top == legacy.charge_top);
}

TEST_CASE("Ingame HUD dividers align with the outline strokes at each scale")
{
    const auto hd = ability_bar_layout(1920, 1080);
    const auto qhd = ability_bar_layout(2560, 1440);
    const auto four_three = ability_bar_layout(1280, 960);

    CHECK(hd.charge_top - hd.divider_y == 35.f);
    CHECK(qhd.charge_top - qhd.divider_y == doctest::Approx(46.6667f));
    CHECK(four_three.charge_top - four_three.divider_y == doctest::Approx(31.1111f));
    CHECK(hd.divider_y == 1005.f);
    CHECK(qhd.divider_y == 1340.f);
    CHECK(four_three.divider_y == doctest::Approx(893.3333f));
    CHECK(hd.outline_top + 5.f == hd.divider_y);
    // The low-state overlay ends on the outline's bottom line at 1080p, 1440p and 4:3.
    CHECK(hd.low_state_bottom == 1055.f);
    CHECK(qhd.low_state_bottom == doctest::Approx(1055.f * (1440.f / 1080.f)));
    CHECK(four_three.low_state_bottom == doctest::Approx(1055.f * (960.f / 1080.f)));
    CHECK(qhd.outline_top + 5.f * (1440.f / 1080.f) == doctest::Approx(qhd.divider_y));
    CHECK(four_three.outline_top + 5.f * (960.f / 1080.f) == doctest::Approx(four_three.divider_y));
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

TEST_CASE("Deathmatch uses each kill's actual actors even when another player is nearest")
{
    using namespace av::net;
    SnapshotFeed feed("deathmatch", "vandal", {}, random_tag(), {},
                      dmReportCapability | dmKillActorsCapability | dmPresentationCapability |
                          deathmatchAssistsCapability);
    auto snapshot = feed.duel(1, DuelPhase::fight, false);
    snapshot.deathmatchActive = true;
    snapshot.players[1].id = UINT64_MAX - 1;
    auto nearest = snapshot.players[1];
    nearest.movement.position = {0, 0, -4};
    auto other = nearest;
    other.id = 25;
    other.movement.position = {2, 0, -9};
    snapshot.deathmatch = {
        {nearest, 1, true, false, 0, 1, DeathmatchPresentation{"vandal", "", "look:3vulcan"}},
        {other, 1, false, false, 1, 0, DeathmatchPresentation{"operator", "", "look:5vulcan"}},
    };
    feed.send(snapshot, {}, nullptr, false, 0, true);
    snapshot.tick = 2;
    snapshot.deathmatchAssists = 1;
    snapshot.deathmatch[1].assists = 3;
    KillEvent third_party{1, 0, 10000, 5000, true, "operator", {}};
    third_party.deathmatch = DeathmatchKillActors{other.id, nearest.id,
                                                  "look:5vulcan", "look:3vulcan", false, true, true};
    third_party.deathmatch->assisters[0] = feed.id;
    feed.send(snapshot, {feed.event(third_party, 2, 1)}, nullptr, false, 0, true);
    auto frame = feed.frame();
    REQUIRE(frame.hud.killfeed.size() == 1);
    const auto& row = frame.hud.killfeed.front();
    CHECK(row.killer_name == "Player 0019");
    CHECK(row.victim_name == "Bot 2");
    CHECK(row.killer_color == 5);
    CHECK(row.victim_color == 3);
    CHECK(row.killer_side == KillFeedSide::enemy);
    CHECK(row.victim_side == KillFeedSide::enemy);
    CHECK(row.weapon == "operator");
    CHECK(row.headshot);
    CHECK(row.wallbang);
    REQUIRE(row.assisters.size() == 1);
    CHECK(row.assisters.front().side == KillFeedSide::self);
    CHECK(row.assisters.front().agent == feed.session->scoreboard_look(feed.id).agent);
    CHECK(frame.kills.empty());
    CHECK_FALSE(frame.combat_report);
    CHECK(std::ranges::any_of(frame.hud.markers, [](const auto& marker) {
        return marker.enemy && marker.agent_color == 3;
    }));
    CHECK(std::ranges::any_of(frame.hud.markers, [](const auto& marker) {
        return marker.enemy && marker.agent_color == 5;
    }));
    const auto board = feed.session->scoreboard_hud();
    const auto& scoreboard = board.teams.front().rows;
    const auto ranked = std::ranges::find(scoreboard, other.id, &ScoreboardRow::session);
    REQUIRE(ranked != scoreboard.end());
    CHECK(ranked->name == row.killer_name);
    CHECK(ranked->agent_color == row.killer_color);
    CHECK(ranked->loadout == "Operator");
    CHECK(ranked->ping == "-");
    CHECK(ranked->assists == 3);
    const auto self = std::ranges::find(scoreboard, true, &ScoreboardRow::self);
    REQUIRE(self != scoreboard.end());
    CHECK(self->assists == 1);
    const auto bot = std::ranges::find(scoreboard, "Bot 2", &ScoreboardRow::name);
    REQUIRE(bot != scoreboard.end());
    CHECK(bot->ping == "0 ms");
    snapshot.tick = 3;
    KillEvent own{0, 1, 10000, 5000, true, "vandal", "sample-vandal"};
    own.deathmatch = DeathmatchKillActors{feed.id, other.id, "look:2vulcan", "look:0jett"};
    snapshot.duel->score = {7, 0};
    feed.send(snapshot, {feed.event(own, 3, 1)}, nullptr, false, 0, true);
    const auto own_frame = feed.frame();
    // The gun's kill counter shows the match total in Deathmatch.
    CHECK(feed.session->weapon_view(1).gun_kill_count == 7);
    REQUIRE(own_frame.kills.size() == 1);
    REQUIRE(own_frame.hud.killfeed.size() == 2);
    CHECK(own_frame.hud.killfeed.back().victim_agent == "jett");
    CHECK(own_frame.hud.killfeed.back().killer_side == KillFeedSide::self);
    CHECK(own_frame.hud.killfeed.back().round_kill_number == 1);

    snapshot.tick = 4;
    snapshot.duel->phase = DuelPhase::death;
    snapshot.duel->deathTick = 4;
    snapshot.players[0].weapon.health = 0;
    snapshot.deathmatch.pop_back(); // The killer left before the snapshot arrived.
    KillEvent death{1, 0, 9000, 2000, false, "operator", {}};
    death.deathmatch = DeathmatchKillActors{other.id, feed.id, "look:5vulcan", "look:2vulcan"};
    feed.send(snapshot, {feed.event(death, 4, 1)}, nullptr, false, 0, true);
    DeathmatchReport report;
    report.killer = other.id;
    report.killerWeapon = "operator";
    report.killerHealth = 9000;
    report.killerArmor = 2000;
    report.opponents.push_back({other.id, false, true, {15000, {1, 0, 0}}, {15000, {0, 4, 0}}});
    const auto payload = encode_deathmatch_report(report, snapshot.duel->mapGeneration, 4);
    REQUIRE(feed.server.send(feed.peer, seal(Kind::deathmatchReport, {feed.id, feed.sequence, 0},
                                              payload, feed.key)));
    feed.step();
    const auto death_frame = feed.frame();
    REQUIRE(death_frame.combat_report);
    CHECK(death_frame.combat_report->killer_player_name == "Player 0019");
    CHECK(death_frame.combat_report->killer_agent_color == 5);
    CHECK(death_frame.killer_id == render_agent_id(other.id));

    // With AVDMN1 (dmNamesCapability), server-provided ranked bot names and human names appear everywhere.
    SnapshotFeed ranked_feed("deathmatch", "vandal", {}, random_tag(), {},
                             dmReportCapability | dmKillActorsCapability | dmPresentationCapability | dmNamesCapability);
    auto rsnap = ranked_feed.duel(1, DuelPhase::fight, false);
    rsnap.deathmatchActive = true;
    rsnap.players[1].id = UINT64_MAX - 1;
    auto rbot = rsnap.players[1];
    auto rhuman = rbot;
    rhuman.id = 25;
    rsnap.deathmatch = {
        {rbot, 1, true, false, 0, 1, DeathmatchPresentation{"vandal", "", "look:3vulcan", "Radiant Bot 2"}},
        {rhuman, 1, false, false, 1, 0, DeathmatchPresentation{"operator", "", "look:5vulcan", "Ryan"}, 27},
    };
    ranked_feed.send(rsnap, {}, nullptr, false, 0, true, true);
    rsnap.tick = 2;
    KillEvent rkill{1, 0, 10000, 5000, true, "operator", {}};
    rkill.deathmatch = DeathmatchKillActors{rhuman.id, rbot.id, "look:5vulcan", "look:3vulcan", false, true, true};
    ranked_feed.send(rsnap, {ranked_feed.event(rkill, 2, 1)}, nullptr, false, 0, true, true);
    const auto rframe = ranked_feed.frame();
    REQUIRE(rframe.hud.killfeed.size() == 1);
    CHECK(rframe.hud.killfeed.front().killer_name == "Ryan");
    CHECK(rframe.hud.killfeed.front().victim_name == "Radiant Bot 2");
    const auto rboard = ranked_feed.session->scoreboard_hud();
    const auto rbot_row = std::ranges::find(rboard.teams.front().rows, "Radiant Bot 2", &ScoreboardRow::name);
    REQUIRE(rbot_row != rboard.teams.front().rows.end());
    CHECK(rbot_row->ping == "0 ms");
    const auto rhuman_row = std::ranges::find(rboard.teams.front().rows, "Ryan", &ScoreboardRow::name);
    REQUIRE(rhuman_row != rboard.teams.front().rows.end());
    CHECK(rhuman_row->ping == "27 ms");
    rsnap.tick = 3;
    rsnap.duel->phase = DuelPhase::death;
    rsnap.duel->deathTick = 3;
    rsnap.players[0].weapon.health = 0;
    KillEvent rdeath{1, 0, 9000, 2000, false, "vandal", {}};
    rdeath.deathmatch = DeathmatchKillActors{rbot.id, ranked_feed.id, "look:3vulcan", "look:2vulcan"};
    ranked_feed.send(rsnap, {ranked_feed.event(rdeath, 3, 1)}, nullptr, false, 0, true, true);
    DeathmatchReport rreport;
    rreport.killer = rbot.id;
    rreport.killerWeapon = "vandal";
    rreport.killerHealth = 9000;
    rreport.opponents.push_back({rbot.id, true, false, {5000, {0, 1, 0}}, {15000, {1, 0, 0}}});
    const auto rpayload = encode_deathmatch_report(rreport, rsnap.duel->mapGeneration, 3);
    REQUIRE(ranked_feed.server.send(ranked_feed.peer, seal(Kind::deathmatchReport,
        {ranked_feed.id, ranked_feed.sequence, 0}, rpayload, ranked_feed.key)));
    ranked_feed.step();
    const auto rdeath_frame = ranked_feed.frame();
    REQUIRE(rdeath_frame.combat_report);
    CHECK(rdeath_frame.combat_report->killer_player_name == "Radiant Bot 2");
    REQUIRE(rdeath_frame.combat_report->opponents.size() == 1);
    CHECK(rdeath_frame.combat_report->opponents.front().player_name == "Radiant Bot 2");
}

TEST_CASE("Deathmatch report uses authoritative rows and the real killer")
{
    using namespace av::net;
    SnapshotFeed feed("deathmatch", "vandal", {}, random_tag(), {}, dmReportCapability);
    auto live = feed.duel(1, DuelPhase::fight, false);
    live.deathmatchActive = true;
    feed.send(live);
    auto death = feed.duel(2, DuelPhase::death, true);
    death.deathmatchActive = true;
    death.duel->deathTick = 2;
    death.deathmatch.push_back({death.players[1]}); // Nearest player is neither opponent in the report.
    feed.send(death);
    CHECK_FALSE(feed.frame().combat_report);

    DeathmatchReport wire;
    wire.killer = 9;
    wire.killerHealth = 3200;
    wire.killerArmor = 1500;
    wire.killerWeapon = "vandal";
    wire.opponents = {
        {9, false, false, {}, {11000, {1, 0, 0}}},
        {6, false, true, {15000, {0, 3, 1}}, {4000, {0, 1, 0}}},
        {4, false, false, {8000, {0, 2, 0}}, {}},
    };
    const auto payload = encode_deathmatch_report(wire, death.duel->mapGeneration, death.duel->deathTick);
    REQUIRE(feed.server.send(feed.peer, seal(Kind::deathmatchReport, {feed.id, feed.sequence, 0},
                                              payload, feed.key)));
    feed.step();
    const auto frame = feed.frame();
    REQUIRE(frame.combat_report);
    const auto& report = *frame.combat_report;
    REQUIRE(report.opponents.size() == 3);
    CHECK(report.killer_player_name == "Player 0009");
    CHECK(report.killer_health == 32);
    CHECK(report.killer_armor == 15);
    CHECK(frame.killer_id == render_agent_id(9));
    CHECK(report.opponents[0].damage_taken == 110);
    CHECK(report.opponents[0].hits_taken.head == 1);
    const auto killed = std::ranges::find(report.opponents, "Player 0006", &CombatParticipantReport::player_name);
    REQUIRE(killed != report.opponents.end());
    CHECK(killed->eliminated);
    CHECK(killed->damage_dealt == 150);
    CHECK(killed->damage_taken == 40);
    CHECK(killed->hits_dealt.legs == 1);
    const auto board = feed.session->scoreboard_hud();
    for (const auto& row : board.teams.front().rows) CHECK(row.assists == 0);

    live.tick = 3;
    live.duel->round = 2;
    feed.send(live);
    CHECK_FALSE(feed.frame().combat_report);
    death.tick = 4;
    death.duel->round = 2;
    death.duel->deathTick = 4;
    feed.send(death);
    CHECK_FALSE(feed.frame().combat_report);
    const auto environmental = encode_deathmatch_report({}, death.duel->mapGeneration, death.duel->deathTick);
    REQUIRE(feed.server.send(feed.peer, seal(Kind::deathmatchReport, {feed.id, feed.sequence, 0},
                                              environmental, feed.key)));
    feed.step();
    const auto fall = feed.frame();
    REQUIRE(fall.combat_report);
    CHECK(fall.combat_report->killer_player_name == "Environment");
    CHECK(fall.combat_report->opponents.empty());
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

TEST_CASE("Online hit audio requires a clear path to the impact")
{
    using namespace av::net;
    using av::audio::Cue;
    const Triangle wall{{{-3, -1, -3}, {3, -1, -3}, {0, 5, -3}}};
    const std::array cover{ProjectileTriangle{wall, ShotSurface::wood}};
    auto terrain = std::make_shared<MovementMap>();
    terrain->projectiles = ProjectileWorld(cover);
    SnapshotFeed feed("pvp", "vandal", terrain);
    DrillAudio audio(feed.root, false);
    feed.send(feed.pvp(1, 2, false));

    const EventPoint origin{0, 1.5f, 0};
    const auto hit = [&](Tick tick, HitZone zone, EventPoint point) {
        feed.send(feed.pvp(tick, 2, false),
                  {feed.event(HitEvent{static_cast<std::uint32_t>(tick), 0, 1, static_cast<std::uint8_t>(zone),
                                       1000, 0, point, origin}, tick, 1)}, &audio);
    };
    hit(2, HitZone::body, {0, 1, -6});
    hit(3, HitZone::head, {0, 1.5f, -6});
    CHECK(audio.requested[unsigned(Cue::body)] == 0);
    CHECK(audio.requested[unsigned(Cue::head)] == 0);
    CHECK(feed.session->pvp_scoreboard()[0].hits == 2);

    hit(4, HitZone::body, {0, 1, -2});
    hit(5, HitZone::head, {0, 1.5f, -2});
    CHECK(audio.requested[unsigned(Cue::body)] == 1);
    CHECK(audio.requested[unsigned(Cue::head)] == 1);

    // Mixed shotgun pellets on the same shot coalesce to Cue::head without double-triggering body.
    feed.send(feed.pvp(6, 2, false), {
        feed.event(HitEvent{60, 0, 1, static_cast<std::uint8_t>(HitZone::body),
                            800, 0, {0, 1, -2}, origin}, 6, 1),
        feed.event(HitEvent{60, 0, 1, static_cast<std::uint8_t>(HitZone::head),
                            2000, 0, {0, 1.5f, -2}, origin}, 6, 1),
    }, &audio);
    CHECK(audio.requested[unsigned(Cue::body)] == 1);
    CHECK(audio.requested[unsigned(Cue::head)] == 2);

    // Incoming enemy hits trigger victim audio and coalesce mixed pellets per shot.
    feed.send(feed.pvp(7, 2, false), {
        feed.event(HitEvent{70, 1, 0, static_cast<std::uint8_t>(HitZone::body),
                            4000, 0, {0, 1, 0}, {0, 1.5f, -2}}, 7, 1),
    }, &audio);
    CHECK(audio.requested[unsigned(Cue::victim_body)] == 1);
    CHECK(audio.requested[unsigned(Cue::victim_head)] == 0);
    feed.send(feed.pvp(8, 2, false), {
        feed.event(HitEvent{80, 1, 0, static_cast<std::uint8_t>(HitZone::body),
                            800, 0, {0, 1, 0}, {0, 1.5f, -2}}, 8, 1),
        feed.event(HitEvent{80, 1, 0, static_cast<std::uint8_t>(HitZone::head),
                            2000, 0, {0, 1.5f, 0}, {0, 1.5f, -2}}, 8, 1),
    }, &audio);
    CHECK(audio.requested[unsigned(Cue::victim_body)] == 1);
    CHECK(audio.requested[unsigned(Cue::victim_head)] == 1);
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
    const auto board = feed.session->scoreboard_hud();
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
    const auto board = feed.session->scoreboard_hud();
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

TEST_CASE("Duel and Arena scoreboard and combat report resolve every opponent portrait")
{
    using namespace av::net;
    for (const bool arena : {false, true}) {
        SnapshotFeed feed("duels", "vandal", {}, arena ? arenaRoomId : random_tag());
        feed.session->set_duel_colors(3, 6, std::nullopt);
        if (arena) {
            feed.session->set_duel_look("waylay", 3);
            feed.session->set_duel_agents("waylay", "vulcan");
        }
        Tick tick = 0;
        for (const auto& opponent : duel_agents) {
            CAPTURE(arena);
            CAPTURE(opponent.id);
            ++tick;
            const auto generation = static_cast<std::uint32_t>(tick);
            const auto seat = static_cast<std::uint8_t>(tick % 2);
            const auto enemy_seat = static_cast<std::uint8_t>(1 - seat);
            const auto enemy_session = 100 + tick;
            auto snapshot = feed.duel(tick, DuelPhase::death, true, 0, generation);
            snapshot.players[1].id = enemy_session;
            if (seat) std::ranges::swap(snapshot.players[0], snapshot.players[1]);
            snapshot.duel->slot = seat;
            if (arena) {
                SlotSkins skins;
                skins[playerModelSlot] = duel_look(opponent.id, 6);
                feed.send(snapshot, {feed.event(SkinsEvent{enemy_seat, skins}, tick, generation)});
            } else {
                feed.send(snapshot);
                feed.session->set_duel_agents("waylay", opponent.id);
            }
            const std::string_view id = opponent.id;
            const auto expected = id == "vulcan" ? "/ui/kayo_colors/kayo_6.png"
                                                : std::format("/ui/hud/portraits/{}.png", id);
            if (arena) {
                const auto remote = feed.session->scoreboard_look(enemy_session);
                CHECK(agent_portrait_texture(remote.agent, remote.color) == expected);
                CHECK(feed.session->scoreboard_look(feed.id).agent == "waylay");
                CHECK(feed.session->scoreboard_look(enemy_session + 1).agent.empty());
            } else {
                const auto scoreboard = feed.session->scoreboard_hud();
                REQUIRE(scoreboard.teams.size() == 2);
                const auto& own = scoreboard.teams[0].rows.front().self ? scoreboard.teams[0].rows.front()
                                                                       : scoreboard.teams[1].rows.front();
                const auto& remote = scoreboard.teams[0].rows.front().self ? scoreboard.teams[1].rows.front()
                                                                          : scoreboard.teams[0].rows.front();
                CHECK(own.agent == "waylay");
                CHECK(agent_portrait_texture(remote.agent, remote.agent_color) == expected);
            }
            const auto frame = feed.frame();
            REQUIRE(frame.combat_report);
            const auto& report = *frame.combat_report;
            CHECK(report.killer_agent_id == id);
            REQUIRE(report.opponents.size() == 1);
            const auto& row = report.opponents.front();
            CHECK(agent_portrait_texture(row.agent_id, row.agent_color) == expected);
        }
        if (arena) {
            feed.send(feed.duel(tick + 1, DuelPhase::fight, false, 0, static_cast<std::uint32_t>(tick + 1)));
            CHECK(feed.session->opponent_look(3).agent == "vulcan");
            CHECK_FALSE(feed.frame().combat_report);
        }
    }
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
    CHECK(feed.session->status().empty());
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
    const auto board = drill.scoreboard_hud();
    REQUIRE_FALSE(board.teams[1].rows.empty());
    CHECK(board.teams[1].rows.front().agent == row.agent_id);
    CHECK(row.damage_taken == doctest::Approx(drill.result().damageTaken));
    CHECK(row.hits_taken.total_hits() == drill.result().enemyShotsHit);
    CHECK(row.hits_dealt.total_hits() == drill.result().hits);
    CHECK(row.hits_dealt.total_hits() == 0);
}

TEST_CASE("D7 shot confirmation preserves the predicted tracer and corrects the decal")
{
    DrillShotEffects effects;
    effects.set_headshot_effect(HeadshotEffect::flash);
    PelletResult predicted;
    predicted.direction = {0, 0, -1};
    predicted.holes.push_back({{0, 0, -5}, {0, 0, 1}});
    effects.add(std::span(&predicted, 1), {}, 0, true, {}, {}, "test-skin", 10);
    REQUIRE(effects.tracers().size() == 1);
    REQUIRE(effects.decals().size() == 1);
    CHECK(effects.decals().front().prediction == 10);
    const auto impact_id = effects.decals().front().id;
    CHECK(impact_id != 0);
    CHECK(effects.decals().front().skin == "test-skin");
    CHECK(effects.bursts().empty());

    av::net::ShotEvent shot{10, 0, 1, {0, 0, 0}, {0, 0, -1},
                           {0, 0, -4}, {0, 0, 1}, 5, true};
    effects.add_authoritative(shot, .02, true, false, {}, "test-skin");
    REQUIRE(effects.tracers().size() == 1);
    effects.expire(.08);
    REQUIRE(effects.decals().size() == 1);
    CHECK_FALSE(effects.decals().front().prediction.has_value());
    CHECK(effects.decals().front().id == impact_id);
    CHECK(effects.decals().front().skin == "test-skin");
    CHECK(effects.decals().front().seconds == 0.);
    CHECK(effects.decals().front().impact.point.z == -4);
    CHECK(effects.decals().front().impact.surface == ShotSurface::concrete);
    CHECK(effects.bursts().empty());

    shot.shooter = 1;
    effects.add_authoritative(shot, .08, false);
    CHECK(effects.decals().back().impact.surface == ShotSurface::concrete);
    shot.surface = 255;
    effects.add_authoritative(shot, .08, false);
    CHECK(effects.decals().back().impact.surface == ShotSurface::ignored);
    REQUIRE(effects.tracers().size() == 3);
    // Enemy tracers carry their shooter so the draw can start them at the 3P muzzle.
    CHECK(effects.tracers().back().id != 0);
    CHECK(effects.tracers().back().shooter == remote_agent_id);
    effects.confirm_hit({0, 0, -4}, true, .08);
    REQUIRE(effects.bursts().size() == 1);
    CHECK(effects.bursts().front().headshot);
}

TEST_CASE("Bullet marks tell a wall that let the bullet through from one that stopped it")
{
    using Kind = BulletMark::Kind;
    const ProjectileWorld world{};
    BulletWalls walls{&world, {}};
    PelletResult pellet;
    pellet.direction = {0, 0, -1};
    pellet.holes = {{{0, 0, -5}, {0, 0, 1}, ShotSurface::concrete, false},
                    {{0, 0, -6}, {0, 0, -1}, ShotSurface::concrete, true},
                    {{0, 0, -9}, {0, 0, 1}, ShotSurface::concrete, false}};
    const auto kinds = [](const DrillShotEffects& effects) {
        std::vector<Kind> out;
        for (const auto& decal : effects.decals()) {
            REQUIRE(decal.bullet);
            out.push_back(decal.bullet->kind);
        }
        return out;
    };
    for (const auto& [stopping, entry] : {std::pair{.5f, Kind::light}, {1.f, Kind::medium}, {1.5f, Kind::heavy}}) {
        walls.penetration.stopping = stopping;
        DrillShotEffects effects;
        effects.add(std::span(&pellet, 1), {}, 0, false, {}, "vandal", {}, 1, 0, false, {}, walls);
        CHECK(kinds(effects) == std::vector{entry, Kind::exit, Kind::stopped});
    }
    DrillShotEffects blocked;
    PelletResult first = pellet;
    first.holes.resize(1);
    blocked.add(std::span(&first, 1), {}, 0, false, {}, "vandal", {}, 1, 0, false, {}, walls);
    CHECK(kinds(blocked) == std::vector{Kind::blocked});

    // The server confirms each hole on its own. Its effect must go on, not start again.
    walls.penetration.stopping = 1;
    DrillShotEffects own;
    own.add(std::span(&pellet, 1), {}, 0, true, {}, "vandal", {}, 7, 0, false, {}, walls);
    const std::vector before(own.decals().begin(), own.decals().end());
    for (std::size_t i = 0; i < pellet.holes.size(); ++i) {
        const auto& hole = pellet.holes[i];
        av::net::ShotEvent shot{7, 0, 1, {0, 0, 0}, {0, 0, -1},
            {0, 0, float(hole.point.z)}, {0, 0, float(hole.normal.z)}, 5, true};
        shot.contactOnly = i > 0;
        own.add_authoritative(shot, .05, true, false, "vandal", {}, {}, walls);
    }
    CHECK(kinds(own) == std::vector{Kind::medium, Kind::exit, Kind::stopped});
    REQUIRE(own.decals().size() == before.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        CHECK(own.decals()[i].id == before[i].id);
        CHECK(own.decals()[i].seconds == 0.);
    }
}

TEST_CASE("A server-blocked bullet impact replaces a predicted penetration mark")
{
    using Kind = BulletMark::Kind;
    const ProjectileWorld world{};
    const BulletWalls walls{&world, {.stopping = 1}};
    PelletResult pellet;
    pellet.direction = {0, 0, -1};
    pellet.holes = {{{0, 0, -5}, {0, 0, 1}, ShotSurface::concrete, false},
                    {{0, 0, -6}, {0, 0, -1}, ShotSurface::concrete, true}};
    DrillShotEffects effects;
    effects.add(std::span(&pellet, 1), {}, 0, true, {}, "vandal", {}, 7, 0, false, {}, walls);
    REQUIRE(effects.decals().front().bullet);
    REQUIRE(effects.decals().front().bullet->kind == Kind::medium);
    const auto id = effects.decals().front().id;
    const av::net::ShotEvent shot{7, 0, 1, {0, 0, 0}, {0, 0, -1},
        {0, 0, -5}, {0, 0, 1}, static_cast<std::uint8_t>(ShotSurface::concrete), true};
    effects.add_authoritative(shot, .05, true, false, "vandal", {}, {}, walls);
    REQUIRE(effects.decals().size() == 1);
    const auto& decal = effects.decals().front();
    REQUIRE(decal.bullet);
    CHECK(decal.bullet->kind == Kind::blocked);
    CHECK(decal.id == id);
    CHECK(decal.seconds == 0.);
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

    SUBCASE("unpredicted first-person stock sniper trails match third-person contrails")
    {
        DrillShotEffects effects;
        effects.load_tracers(std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/tracers/tracers.json");
        auto own = base;
        own.shooter = 0;
        effects.add_authoritative(own, .01, false, false, "operator", "default-operator",
                                  {}, {}, remote_agent_id, 42);
        REQUIRE(effects.tracers().size() == 1);
        CHECK(effects.tracers().front().contrail == 1);
        CHECK(effects.tracers().front().viewmodel_skin == "default-operator");
        CHECK(effects.tracers().front().viewpoint_actor == 42);
        auto enemy = base;
        ++enemy.shot;
        effects.add_authoritative(enemy, .02, false, true, "operator", "default-operator",
                                  {}, {}, remote_agent_id);
        REQUIRE(effects.tracers().size() == 2);
        CHECK(effects.tracers().back().contrail == 1);
        CHECK(effects.tracers().back().weapon_id == "operator");
    }

    SUBCASE("missed own predictions use the shot skin and its intensity cycle")
    {
        DrillShotEffects effects;
        effects.load_tracers(std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/tracers/tracers.json");
        const auto* skin = effects.tracer_catalog().find("kuronami-1p");
        REQUIRE(skin != nullptr);
        auto own = base;
        own.shooter = 0;
        effects.add_authoritative(own, .01, false, false, "vandal", "kuronami-vandal-standard");
        ++own.shot;
        effects.add_authoritative(own, .02, false, false, "vandal", "kuronami-vandal-standard");
        ++own.shot;
        effects.add_authoritative(own, .03, false, false, "vandal");
        REQUIRE(effects.tracers().size() == 3);
        for (std::uint32_t i = 0; i < 2; ++i) {
            const auto& tracer = effects.tracers()[i];
            REQUIRE(tracer.style == skin);
            CHECK(tracer.alpha_scale == doctest::Approx(
                TracerCatalog::start_alpha(*skin, tracer.id) * TracerCatalog::intensity(*skin, i)));
        }
        CHECK(effects.tracers()[2].style == effects.tracer_catalog().weapon_style("vandal"));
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

TEST_CASE("OnlineSession plays Deathmatch remote Foley once and suppresses local echoes")
{
    using namespace av::net;
    using av::audio::Cue;
    SnapshotFeed feed("deathmatch");
    DrillAudio audio(feed.root, false);
    auto snap = feed.duel(10, DuelPhase::fight, false);
    snap.deathmatchActive = true;
    snap.deathmatch = {{av::net::PlayerState{2, av::sim::PlayerState{{2, 0, -3}}}, 1},
                       {av::net::PlayerState{3, av::sim::PlayerState{{6, 0, -9}}}, 1}};
    ++snap.tick;
    feed.send(snap, {}, &audio);

    ++snap.tick;
    const std::vector events{
        feed.event(FoleyEvent{0, FoleyCue::reload, {}, "vandal"}, snap.tick, snap.generation),
        feed.event(FoleyEvent{1, FoleyCue::equip, {6, 0, -9}, "classic"}, snap.tick, snap.generation),
        feed.event(FoleyEvent{1, FoleyCue::reload, {6, 0, -9}, "classic"}, snap.tick, snap.generation),
        feed.event(FoleyEvent{1, FoleyCue::reload, {2, 0, -3}, "vandal"}, snap.tick, snap.generation),
    };
    feed.send(snap, events, &audio);
    CHECK(audio.remote_requested[unsigned(Cue::equip)] == 1);
    CHECK(audio.remote_requested[unsigned(Cue::reload)] == 2);
    CHECK(audio.requested[unsigned(Cue::reload)] == 2);

    ++snap.tick;
    feed.send(snap, events, &audio);
    CHECK(audio.remote_requested[unsigned(Cue::equip)] == 1);
    CHECK(audio.remote_requested[unsigned(Cue::reload)] == 2);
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

TEST_CASE("Duel announcer stays quiet when the barrier cue marks the start")
{
    using av::net::DuelPhase;
    using Event = aimval::DuelAnnouncer::Event;
    aimval::DrillAudio audio(AV_TEST_SOURCE_ROOT, false);
    aimval::DuelAnnouncer announcer;
    announcer.skip_start();
    announcer.update(announcer_snapshot(10, DuelPhase::freeze, 1, 50, {0, 0}), audio);
    announcer.update(announcer_snapshot(20, DuelPhase::fight, 1, 50, {0, 0}), audio);
    CHECK(announcer.requested(Event::first_scene) == 0);
    announcer.update(announcer_snapshot(30, DuelPhase::complete, 1, 50, {1, 0}), audio);
    CHECK(announcer.requested(Event::victory) == 1);
}

TEST_CASE("Streak announcements require three confirmed kills in Duels or Deathmatch")
{
    using Event = aimval::DuelAnnouncer::Event;
    aimval::DrillAudio audio(AV_TEST_SOURCE_ROOT, false);
    for (const auto mode : {"duels", "duelpool", "deathmatch"}) {
        aimval::DuelAnnouncer announcer;
        announcer.kill(mode, 3, false, audio);
        announcer.kill(mode, 2, true, audio);
        CHECK(announcer.requested(Event::streak) == 0);
        announcer.kill(mode, 3, true, audio);
        announcer.kill(mode, 4, true, audio);
        CHECK(announcer.requested(Event::streak) == 1);
    }
    aimval::DuelAnnouncer other;
    for (const auto mode : {"practice", "drills", "pvp"}) other.kill(mode, 3, true, audio);
    CHECK(other.requested(Event::streak) == 0);
}

TEST_CASE("Duel announcer calls five scenes left without counting scene wins as kills")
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
    step(announcer_snapshot(1000, DuelPhase::result, 4, 50, {4, 0}, 0, false, 4, 1));
    CHECK(announcer.requested(Event::streak) == 0);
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
    CHECK(feed.session->match_title().title == "Waiting for opponent");
    CHECK(feed.session->match_title().detail == "Reyna");
    feed.session->set_opponent_name({});
    CHECK(feed.session->status() == "Waiting for opponent");
    CHECK(feed.session->match_title().detail.empty());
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
    feed.session->stage_map(authoritative_load(*feed.session), staged);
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
    const auto step = [&](double elapsed, const av::InputSample& input = {},
                          std::optional<ShotView> displayed = {}) {
        session.step(input, player, settings, elapsed, displayed, true);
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
    REQUIRE(server.send(peer, seal(Kind::welcome, {id, 1, shotAimCapability}, welcome.data, key)));
    std::uint64_t sequence = 1;
    const auto snapshot_at = [&](Tick tick, std::uint8_t slot, std::uint16_t health, bool fight = false) {
        Snapshot snapshot;
        snapshot.tick = tick;
        if (fight) {
            auto& duel = snapshot.duel.emplace();
            duel.phase = DuelPhase::fight;
            duel.round = 1;
            duel.map = "ascent";
            duel.deadline = tick + tickRate;
        }
        auto& self = snapshot.players[0];
        self.id = id;
        self.weapon.slot = slot;
        self.weapon.health = health;
        const auto payload = encode_snapshot(snapshot, 0, {});
        REQUIRE(server.send(peer, seal(Kind::snapshot, {id, ++sequence, 0}, payload, key)));
        step(0);
        REQUIRE(session.client().latest().tick == tick);
    };
    const auto next_batch = [&] {
        const auto packet = receive();
        Reader body(packet);
        Header header;
        REQUIRE(open(Kind::input, packet, key, header, body));
        const auto batch = decode_moves(body);
        REQUIRE(batch);
        REQUIRE(batch->count > 0);
        return *batch;
    };

    const auto next_move = [&] { return next_batch().moves[0]; };

    constexpr std::uint16_t alive = 10000;
    snapshot_at(1, 1, alive);
    av::InputSample input;
    input.edges = {press("equipSecondary")};
    SUBCASE("a pending flick keeps its displayed view across zero ticks and held fire")
    {
        const ShotView clicked{10, 20, 30, 29};
        const ShotView later{12, 21, 32, 31};
        snapshot_at(2, 1, alive, true);
        session.set_view_angles(30, 5);
        input.edges = {press("fire"), press("moveRight")};
        step(0, input, clicked);
        session.set_view_angles(90, -10);
        auto release = press("fire");
        release.down = false;
        input.edges = {release, press("fire")};
        step(0, input, later);
        step(2 * tick_seconds, {}, later);

        const auto first = next_batch();
        REQUIRE(first.moves[0].shotCount == 1);
        REQUIRE(first.moves[0].shots[0].aim);
        CHECK(first.moves[0].shots[0].aim->yaw == 5461);
        CHECK(first.moves[0].yaw == 16384);
        CHECK(first.moves[0].moveAxes[1] == 0);
        CHECK(first.views[0][0] == clicked);

        const auto second = next_batch();
        REQUIRE(second.moves[0].shotCount == 1);
        CHECK(second.moves[0].moveAxes[1] == 127);
        CHECK_FALSE(second.moves[0].shots[0].aim);
        CHECK(second.views[0][0] == later);
        CHECK(second.moves[1].shots[0].aim == first.moves[0].shots[0].aim);
        CHECK(second.views[1][0] == clicked);
    }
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
    CHECK(feed.session->status().empty());

    feed.send(make_duel(5, DuelPhase::fight, 3, 100, 2, 1));
    CHECK(feed.session->status().empty());

    auto death = make_duel(6, DuelPhase::death, 3, 100, 3, 1);
    death.players[0].weapon.health = 10000;
    death.players[1].weapon.health = 0;
    death.duel->result.round = 3;
    death.duel->result.winner = 1;
    death.duel->result.reason = DuelEnd::elimination;
    death.duel->result.damage = {14000, 5000};
    death.duel->result.duration = 233; // 1.8203 s
    death.duel->result.reaction = {27, missingReaction}; // 210.9 ms
    feed.send(std::move(death));
    CHECK(feed.session->status().empty());
    CHECK(feed.frame().hud.round_reaction_ms == 211);
    CHECK(feed.frame().hud.round_reaction_age >= 0.f);

    feed.send(make_duel(7, DuelPhase::fight, 4, 0, 2, 2));
    CHECK(feed.session->status().empty());
    CHECK_FALSE(feed.frame().hud.round_reaction_ms);

    auto loss = make_duel(8, DuelPhase::death, 4, 100, 3, 2);
    loss.duel->result.round = 4;
    loss.duel->result.reason = DuelEnd::elimination;
    loss.duel->result.winner = 2;
    loss.duel->result.reaction = {32, 64};
    feed.send(std::move(loss));
    CHECK(feed.session->status().empty());
    CHECK_FALSE(feed.frame().hud.round_reaction_ms);
    const auto lost = feed.frame();
    REQUIRE(lost.combat_report);
    CHECK(lost.combat_report->killer_reaction_ms == 500);
    auto no_interval = make_duel(9, DuelPhase::result, 5, 100, 4, 2);
    no_interval.duel->result.round = 5;
    no_interval.duel->result.reason = DuelEnd::elimination;
    no_interval.duel->result.winner = 1;
    feed.send(std::move(no_interval));
    CHECK_FALSE(feed.frame().hud.round_reaction_ms);

    feed.send(make_duel(10, DuelPhase::complete, 100, 100, 60, 40));
    CHECK(feed.session->status().empty());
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

TEST_CASE("Duel and Arena keep kill-banner events available after the elimination frame")
{
    using namespace av::net;
    for (const bool arena : {false, true}) {
        CAPTURE(arena);
        SnapshotFeed feed("duels", "vandal", {}, arena ? arenaRoomId : random_tag());
        feed.session->set_duel_agents("vulcan", "clove");
        feed.send(feed.duel(1, DuelPhase::fight, false));
        auto eliminated = feed.duel(2, DuelPhase::death, false, 240, 1, DuelEnd::elimination);
        eliminated.players[1].weapon.health = 0;
        feed.send(eliminated, {feed.event(KillEvent{0, 1, 10000, 0, true, "vandal", "demonstone"}, 2, 1)});

        // A render frame can arrive after the network step that emitted the event.
        eliminated.tick = 3;
        feed.send(eliminated);
        const auto frame = feed.frame();
        REQUIRE(frame.kills.size() == 1);
        CHECK_FALSE(frame.combat_report);
        CHECK(frame.fade < 1);
        CHECK(frame.kills.front().headshot);
        CHECK(frame.kills.front().skin == "demonstone");
        CHECK(frame.kills.front().victim == "clove");

        std::size_t seen = 0;
        CHECK(first_unseen_kill(seen, frame.kills.size()) == 0);
        feed.step(tick_seconds);
        CHECK(first_unseen_kill(seen, feed.frame().kills.size()) == 1);
    }
}

TEST_CASE("Online killfeed numbers each killer per round while the kill banner tracks the local streak")
{
    using namespace av::net;
    SnapshotFeed feed;
    feed.send(feed.duel(1, DuelPhase::fight, false, 0, 1));
    feed.send(feed.duel(2, DuelPhase::fight, false, 0, 1),
              {feed.event(KillEvent{0, 1, 10000, 0, true, "vandal", "demonstone"}, 2, 1)});
    auto first = feed.frame();
    REQUIRE(first.kills.size() == 1);
    CHECK(first.kills[0].tier == 1);
    REQUIRE(first.hud.killfeed.size() == 1);
    CHECK(first.hud.killfeed.back().round_kill_number == 1);
    CHECK(first.kills[0].headshot);
    CHECK(first.kills[0].skin == "demonstone");

    // Next Duel scene (generation 2), even within 1 second: tier must reset to 1.
    feed.step(0.5);
    feed.send(feed.duel(3, DuelPhase::fight, false, 0, 2));
    feed.send(feed.duel(4, DuelPhase::fight, false, 0, 2),
              {feed.event(KillEvent{0, 1, 10000, 0, false, "vandal", "demonstone"}, 4, 2)});
    auto second_scene = feed.frame();
    REQUIRE(second_scene.kills.size() == 2);
    CHECK(second_scene.kills.back().tier == 1);

    // Second kill in the same round (generation 2), even > 3 seconds later: tier increments to 2.
    feed.step(5.0);
    feed.send(feed.duel(5, DuelPhase::fight, false, 0, 2),
              {feed.event(KillEvent{0, 1, 10000, 0, true, "vandal", "demonstone"}, 5, 2)});
    auto same_round = feed.frame();
    REQUIRE(same_round.kills.size() == 3);
    CHECK(same_round.kills.back().tier == 2);
    REQUIRE_FALSE(same_round.hud.killfeed.empty());
    CHECK(same_round.hud.killfeed.back().round_kill_number == 2);
    feed.send(feed.duel(6, DuelPhase::fight, true, 0, 2),
              {feed.event(KillEvent{1, 0, 10000, 0, false, "vandal", {}}, 6, 2)});
    auto traded = feed.frame();
    REQUIRE_FALSE(traded.hud.killfeed.empty());
    CHECK(traded.hud.killfeed.back().round_kill_number == 1);

    feed.send(feed.duel(7, DuelPhase::fight, false, 0, 2),
              {feed.event(KillEvent{0, 1, 10000, 0, false, "vandal", {}}, 7, 2)});
    const auto third = feed.frame();
    REQUIRE_FALSE(third.hud.killfeed.empty());
    CHECK(third.hud.killfeed.back().round_kill_number == 1); // the trade above was a death
    REQUIRE_FALSE(third.kills.empty());
    CHECK(third.kills.back().tier == 1);

    // A new scene of the same match keeps the streak going.
    auto scene = feed.duel(8, DuelPhase::fight, false, 0, 3);
    scene.duel->score = {3, 1};
    feed.send(scene, {feed.event(KillEvent{0, 1, 10000, 0, false, "vandal", {}}, 8, 3)});
    const auto next_scene = feed.frame();
    REQUIRE_FALSE(next_scene.hud.killfeed.empty());
    CHECK(next_scene.hud.killfeed.back().round_kill_number == 2);

    // A new match starts at 0-0 and restarts the count.
    feed.send(feed.duel(9, DuelPhase::fight, false, 0, 4),
              {feed.event(KillEvent{0, 1, 10000, 0, false, "vandal", {}}, 9, 4)});
    const auto rematch = feed.frame();
    REQUIRE_FALSE(rematch.hud.killfeed.empty());
    CHECK(rematch.hud.killfeed.back().round_kill_number == 1);
}

TEST_CASE("Online Duel submits collision doors from the installed map pack")
{
    const auto* lobby = _wgetenv(L"AIMVAL_TEST_DOOR_LOBBY");
    if (!lobby) return; // This integration check needs local-duel.ps1 and installed map packs.
    REQUIRE(std::wstring_view(lobby).starts_with(L"http://127.0.0.1:"));
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto* map_id = std::getenv("AIMVAL_TEST_DOOR_MAP");
    const std::string map = map_id ? map_id : "duality";
    const bool arena = std::getenv("AIMVAL_TEST_DOOR_ARENA") != nullptr;
    auto terrain = load_online_terrain(root, map);
    REQUIRE_FALSE(terrain->doors.empty());
    const auto join = [&](std::string code) {
        auto room = connect_room(root, {std::move(code), map, "duels", {}, "vandal"}, lobby);
        room.terrain = terrain;
        return renew_room_token(root, std::move(room), lobby);
    };
    auto host = join(arena ? "ARENA2" : "");
    OnlineSession guest(join(host.code), root);
    OnlineSession player(std::move(host), root);
    PlayerSettings binds;
    binds.binds = av::read_json(root / "data/input/default-binds.json");
    Settings settings{};
    settings.yaw_per_count = .01;
    settings.pitch_limit = 89;
    settings.fov_16_9 = 103;
    const auto& snapshot = player.client().latest();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    const auto step = [&](OnlineSession& session) {
        session.step({}, binds, settings, tick_seconds, {}, true);
        const auto& duel = session.client().latest().duel;
        if (duel && duel->phase == av::net::DuelPhase::loading && !session.has_staged_map()) {
            REQUIRE(duel->loadingMap == map);
            session.stage_map(authoritative_load(session), terrain);
        }
    };
    while ((!snapshot.duel || snapshot.duel->phase != av::net::DuelPhase::fight) &&
           std::chrono::steady_clock::now() < deadline) {
        step(player);
        step(guest);
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    REQUIRE(snapshot.duel);
    REQUIRE(snapshot.duel->phase == av::net::DuelPhase::fight);
    CHECK(player.client().in_arena() == arena);
    CHECK(player.map_doors().packed_state() == snapshot.mapDoors);

    const auto dump = std::filesystem::path(AV_TEST_SCRATCH) / "online-door-batches.json";
    std::filesystem::create_directories(dump.parent_path());
    const auto previous_dump = std::getenv("AIMVAL_BATCH_DUMP");
    const std::string restore_dump = previous_dump ? previous_dump : "";
    const auto inspect = [&] {
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                           D3D11_SDK_VERSION, &device, nullptr, &context)));
        const std::wstring wide_map(map.begin(), map.end());
        av::StaticMap world(device.Get(), map_pack(root, wide_map), map_sky(root, wide_map));
        constexpr unsigned width = 2560, height = 1440;
        const D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
            D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
        av::MapVideo video;
        video.shadows = false;
        const MapDrawGeometry frame(player.map_doors(), player.camera_world());
        REQUIRE(frame.doors.size() == terrain->doors.doors().size());
        world.set_doors(frame.doors);
        for (const auto& door : player.map_doors().doors()) {
            CAPTURE(map);
            CAPTURE(door.id);
            REQUIRE(std::ranges::any_of(door.parts, [](const auto& part) { return !part.closed.empty(); }));
            const auto center = door.center;
            const bool look_north = door.id == "lotus-b";
            const auto eye_y = center.y + (door.kind == DoorKind::rotate ? 1.7 : 0.0);
            const av::MapCamera camera{{static_cast<float>(center.x - (look_north ? 0 : 3.4)),
                static_cast<float>(eye_y), static_cast<float>(center.z + (look_north ? 3.4 : 0))},
                look_north ? 0.f : -90.f, 0};
            (void)world.draw(context.Get(), target.Get(), width, height, camera, {}, video);
            const auto batches = av::read_json(dump).at("batches");
            CHECK(std::ranges::any_of(batches, [&](const auto& batch) {
                return batch.at("label").template get_ref<const std::string&>().starts_with("AimValDoor:" + door.id + ":");
            }));
        }
    };
    REQUIRE(_putenv_s("AIMVAL_BATCH_DUMP", dump.string().c_str()) == 0);
    try { inspect(); } catch (...) { _putenv_s("AIMVAL_BATCH_DUMP", restore_dump.c_str()); throw; }
    _putenv_s("AIMVAL_BATCH_DUMP", restore_dump.c_str());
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
    const auto* shots = std::getenv("AIMVAL_HUD_SHOT");
    const auto out_dir = root / "build/validation/h2";
    if (shots) std::filesystem::create_directories(out_dir);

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
        if (!shots) return;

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

TEST_CASE("Bottom HUD low health and low ammo render at 1080p, 1440p and 4:3")
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    IngameHud hud(device.Get(), root);
    const auto* out = std::getenv("AIMVAL_HUD_SHOT");
    for (const bool full : {false, true})
    for (const auto [w, h] : {std::pair{1920u, 1080u}, std::pair{2560u, 1440u}, std::pair{1280u, 960u}}) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> tex, staging;
        ComPtr<ID3D11RenderTargetView> rtv;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)));
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));
        IngameHudData data{};
        data.active = true;
        data.health = full ? 100 : 20;
        data.overheal = full ? 50.f : 0.f;
        data.armor = 50;
        data.armor_max = 50.f;
        data.armor_type = IngameHudData::ArmorType::heavy;
        data.magazine = full ? 100 : 4;
        data.magazine_size = full ? 100 : 25;
        data.reserve = full ? 200 : 75;
        const float bg[4]{0.35f, 0.40f, 0.45f, 1.f};
        const D3D11_VIEWPORT vp{0.f, 0.f, float(w), float(h), 0.f, 1.f};
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging)));
        // The glow flashes once on entry, then only the numbers pulse: white and pink ends of a cycle.
        for (const auto [phase, time] : {std::pair{"flash", 10.0}, std::pair{"white", 11.00004}, std::pair{"pink", 11.25}}) {
            data.hud_time_seconds = static_cast<decltype(data.hud_time_seconds)>(time);
            ctx->ClearRenderTargetView(rtv.Get(), bg);
            ctx->RSSetViewports(1, &vp);
            hud.draw(ctx.Get(), rtv.Get(), w, h, data);
            if (!out) continue;
            ctx->CopyResource(staging.Get(), tex.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            const auto path = (std::filesystem::path(out) /
                std::format("{}-{}x{}-{}.png", full ? "full" : "low", w, h, phase)).string();
            CHECK(stbi_write_png(path.c_str(), int(w), int(h), 4, mapped.pData, int(mapped.RowPitch)) != 0);
            ctx->Unmap(staging.Get(), 0);
        }
    }
}

TEST_CASE("Match chat HUD draws the settings palette only when open")
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    IngameHud hud(device.Get(), root);
    const auto render = [&](unsigned w, unsigned h) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> target, staging;
        ComPtr<ID3D11RenderTargetView> view;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)));
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(target.Get(), nullptr, &view)));
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
        const D3D11_VIEWPORT viewport{0.f, 0.f, float(w), float(h), 0.f, 1.f};
        ctx->RSSetViewports(1, &viewport);
        IngameHudData data{};
        data.active = true;
        data.chat_input = "Good round";
        data.chat_caret = 4;
        data.chat_name_rgb = chat_swatches[3];
        data.chat_view.features = {true, true, true, true};
        data.chat_view.own_name = "Jordan";
        data.chat_view.people = {{"aria", "Aria", true}, {"miles", "Miles Chen", true},
                                 {"lena", "Lena", false}, {"jules", "Jules", true}};
        data.chat_view.group = ChatGroup::look;
        for (int i = 1; i <= 20; ++i) {
            const auto scope = i % 3 == 0 ? MatchChatScope::global : MatchChatScope::match;
            data.chat.push_back({i % 2 ? "Aria" : "Miles Chen",
                i % 2 ? "One more on Ascent after this? I've got time for another round." : "Nice shot :fire:",
                chat_swatches[i % 7], float(21 - i), false, scope, {i, scope == MatchChatScope::global}});
            data.chat.back().sender = i % 2 ? "aria" : "miles";
        }
        data.chat[11].source = "discord";
        data.chat[11].name = "Lena";
        data.chat[11].text = "Good games tonight :gg:";
        const auto tag = [&](int index, std::string code, bool joinable, bool closed) {
            auto& line = data.chat[index];
            line.scope = MatchChatScope::global;
            line.server_label = "[DM Sunset 2/24]";
            line.text = "We're warming up over here, come join us at " + line.server_label + "!";
            line.server_code = code;
            data.chat_view.servers.push_back({code, "[DM Sunset 3/24]", closed, joinable});
        };
        tag(13, "ACTV23", true, false);
        tag(15, "FUE524", false, false);
        tag(16, "CLSED2", false, true);
        tag(17, "CRRNT3", true, false);
        data.chat_view.online = true;
        data.chat_view.current_server = "CRRNT3";
        data.chat_view.confirm_join = "ACTV23";
        data.chat[18].scope = MatchChatScope::private_chat;
        data.chat[18].text = "Jordan, can you send me the map code?";
        data.chat[19].scope = MatchChatScope::global;
        data.chat[19].text = "Looking for a duel";
        data.chat[19].duel_code = "DUEL22";
        for (const std::string_view state : {"closed", "scrollback", "settings", "people", "name-menu"}) {
            data.chat_open = state != "closed";
            if (state == "scrollback") data.spectator = SpectatorHud{"jett", "Aria", 2, true};
            else data.spectator.reset();
            data.chat_settings_open = state == "settings";
            data.chat_view.people_open = state == "people";
            if (state == "name-menu") {
                data.chat_view.selected = {{}, ChatAction::person, 0, 20, MatchChatScope::match,
                                           "aria", "Aria", "Good games tonight"};
            }
            ctx->ClearRenderTargetView(view.Get(),
                state == "people" ? std::array{.76f, .70f, .64f, 1.f}.data() :
                                    std::array{.12f, .14f, .17f, 1.f}.data());
            hud.draw(ctx.Get(), view.Get(), w, h, data);
            if (state == "scrollback") {
                data.chat_view.input.wheel = 3 * 120;
                constexpr float clear[]{.12f, .14f, .17f, 1.f};
                ctx->ClearRenderTargetView(view.Get(), clear);
                hud.draw(ctx.Get(), view.Get(), w, h, data);
                const auto visible_people = [&] {
                    std::vector<int> ids;
                    for (const auto& hit : hud.chat_layout().hits)
                        if (hit.action == ChatAction::person) ids.push_back(hit.id);
                    return ids;
                };
                const auto before = visible_people();
                REQUIRE_FALSE(before.empty());
                data.chat.push_back({"Jules", "I can play next.", chat_swatches[4], .1f,
                                     false, MatchChatScope::global, {21, true}});
                data.chat.back().sender = "jules";
                ctx->ClearRenderTargetView(view.Get(), clear);
                hud.draw(ctx.Get(), view.Get(), w, h, data);
                CHECK(visible_people() == before);
                CHECK(std::ranges::any_of(hud.chat_layout().hits, [](const auto& hit) {
                    return hit.action == ChatAction::newest;
                }));
                data.chat.pop_back();
            } else if (state == "settings") {
                ++data.chat_view.input.jump;
                constexpr float clear[]{.12f, .14f, .17f, 1.f};
                ctx->ClearRenderTargetView(view.Get(), clear);
                hud.draw(ctx.Get(), view.Get(), w, h, data);
            }
            const auto& hits = hud.chat_layout().hits;
            for (const auto& hit : hits) {
                CHECK(hit.rect.left >= 0);
                CHECK(hit.rect.top >= 0);
                CHECK(hit.rect.right <= float(w));
                CHECK(hit.rect.bottom <= float(h));
            }
            const auto swatch = std::ranges::find(hits, ChatAction::swatch, &ChatHit::action);
            CHECK((swatch != hits.end()) == data.chat_settings_open);
            if (state == "closed") CHECK(hits.empty());
            if (data.spectator) {
                const float scale = h / 1080.f;
                CHECK(hud.chat_layout().box.top >= spectator_card_height(scale) + spectator_chat_gap(scale));
            }
            if (state == "settings") {
                CHECK(std::ranges::any_of(hits, [](const auto& hit) {
                    return hit.action == ChatAction::server && hit.sender == "ACTV23";
                }));
                CHECK_FALSE(std::ranges::any_of(hits, [](const auto& hit) {
                    return hit.action == ChatAction::server && hit.sender != "ACTV23";
                }));
            }
            if (state == "people") CHECK(std::ranges::count(hits, ChatAction::message, &ChatHit::action) == 3);
            if (state == "name-menu") CHECK(std::ranges::count(hits, ChatAction::report, &ChatHit::action) == 1);
            ctx->CopyResource(staging.Get(), target.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            const auto* pixels = static_cast<const std::uint8_t*>(mapped.pData);
            if (swatch != hits.end()) {
                const auto& sample = swatch->rect;
                const auto* point = pixels + static_cast<unsigned>(sample.top + 4) * mapped.RowPitch +
                    static_cast<unsigned>(sample.left + 4) * 4;
                const auto rgb = (unsigned(point[0]) << 16) | (unsigned(point[1]) << 8) | unsigned(point[2]);
                CHECK(rgb == chat_swatches[0]);
            }
            if (const char* dir = std::getenv("AIMVAL_MATCH_CHAT_SHOTS")) {
                std::filesystem::create_directories(dir);
                const auto path = std::filesystem::path(dir) / std::format("{}-{}p.png", state, h);
                CHECK(stbi_write_png(path.string().c_str(), w, h, 4, pixels, mapped.RowPitch) != 0);
            }
            if (const char* path = std::getenv("AIMVAL_MATCH_CHAT_SETTINGS_SHOT"); data.chat_settings_open && path)
                CHECK(stbi_write_png(path, w, h, 4, pixels, mapped.RowPitch) != 0);
            ctx->Unmap(staging.Get(), 0);
        }
        data.active = false;
        data.chat_open = true;
        data.chat_view.selected = {};
        hud.draw(ctx.Get(), view.Get(), w, h, data, {}, false, 0.0);
        const auto& summary_hits = hud.chat_layout().hits;
        CHECK(std::ranges::any_of(summary_hits, [](const auto& hit) { return hit.action == ChatAction::tab; }));
        CHECK(std::ranges::any_of(summary_hits, [](const auto& hit) { return hit.action == ChatAction::person; }));
        const float composer_step = 32.f * h / 1080.f;
        const auto scroll = std::ranges::find(summary_hits, ChatAction::scroll, &ChatHit::action);
        REQUIRE(scroll != summary_hits.end());
        // The history now reaches the single text-composer row; no legacy preset padding.
        CHECK(hud.chat_layout().box.bottom - scroll->rect.bottom == doctest::Approx(composer_step));
        CHECK_FALSE(std::ranges::any_of(summary_hits, [&](const auto& hit) {
            return hit.rect.right <= hud.chat_layout().box.right &&
                   hit.rect.top >= hud.chat_layout().box.bottom - composer_step &&
                   hit.rect.bottom <= hud.chat_layout().box.bottom;
        }));

        // Legacy saved quick messages must not reserve rows or create hit targets.
        const auto summary_box = hud.chat_layout().box;
        const auto summary_page = hud.chat_layout().page;
        const auto summary_count = summary_hits.size();
        data.chat_view.settings.presets.fill("A long saved quick message");
        hud.draw(ctx.Get(), view.Get(), w, h, data, {}, false, 0.0);
        CHECK(hud.chat_layout().box.top == doctest::Approx(summary_box.top));
        CHECK(hud.chat_layout().page == summary_page);
        CHECK(hud.chat_layout().hits.size() == summary_count);

        data.chat_view.failed = "Retry message";
        hud.draw(ctx.Get(), view.Get(), w, h, data, {}, false, 0.0);
        const auto& retry_hits = hud.chat_layout().hits;
        const auto retry = std::ranges::find(retry_hits, ChatAction::retry, &ChatHit::action);
        REQUIRE(retry != retry_hits.end());
        CHECK(hud.chat_layout().box.bottom - retry->rect.bottom == doctest::Approx(composer_step));
    };
    render(1280, 720);
    render(1920, 1080);
    render(2560, 1440);
}

TEST_CASE("Top HUD mirrors the enemy portrait and keeps the ally facing forward")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto fixture = root / "build/tmp/top-hud-portrait-test";
    const auto file = fixture / "data/overrides/ui/hud/portraits/clove.png";
    std::filesystem::create_directories(file.parent_path());
    constexpr std::array<std::uint8_t, 8> red_then_blue{255, 0, 0, 255, 0, 0, 255, 255};
    REQUIRE(stbi_write_png(file.string().c_str(), 2, 1, 4, red_then_blue.data(), 8));
    const auto frames = file.parent_path().parent_path() / "frames";
    std::filesystem::create_directories(frames);
    constexpr std::array<std::uint8_t, 4> white{255, 255, 255, 255};
    constexpr std::array<std::uint8_t, 12> separator{255, 255, 255, 255, 255, 255, 255, 128, 255, 255, 255, 255};
    REQUIRE(stbi_write_png((frames / "top_endpoint.png").string().c_str(), 1, 1, 4, white.data(), 4));
    REQUIRE(stbi_write_png((frames / "bottom_separator.png").string().c_str(), 3, 1, 4, separator.data(), 12));

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    IngameHud hud(device.Get(), fixture);
    constexpr unsigned w = 960, h = 540;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)));
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));
    const float black[]{0, 0, 0, 1};
    ctx->ClearRenderTargetView(rtv.Get(), black);
    IngameHudData data{};
    data.active = true;
    const HudPortrait clove{HudPortraitKind::none, true, -1, "clove"};
    data.ally_portraits.push_back(clove);
    data.enemy_portraits.push_back(clove);
    hud.draw(ctx.Get(), rtv.Get(), w, h, data);

    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging)));
    ctx->CopyResource(staging.Get(), tex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + 19 * mapped.RowPitch;
    CHECK(row[356 * 4] > row[356 * 4 + 2]); // Ally: red on the left.
    CHECK(row[365 * 4 + 2] > row[365 * 4]);
    CHECK(row[595 * 4 + 2] > row[595 * 4]); // Enemy: blue on the left.
    CHECK(row[604 * 4] > row[604 * 4 + 2]);
    CHECK(row[300 * 4 + 1] > 0);
    CHECK(row[660 * 4] > 0);
    CHECK(std::memcmp(row + 382 * 4, row + 300 * 4, 4) == 0); // Ally inner cap and body.
    CHECK(std::memcmp(row + 577 * 4, row + 660 * 4, 4) == 0); // Enemy inner cap and body.
    CHECK(std::memcmp(row + 225 * 4, row + 300 * 4, 4) == 0); // Ally body edge and middle.
    CHECK(std::memcmp(row + 735 * 4, row + 660 * 4, 4) == 0); // Enemy body edge and middle.
    ctx->Unmap(staging.Get(), 0);
}

TEST_CASE("Ingame HUD killfeed follows the source widget and low ammo keeps the white readout")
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

    // An ally's second kill leaves the space to the left clear.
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
    row.round_kill_number = 2;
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
    color_row.round_kill_number = 5;
    data.killfeed.push_back(color_row);
    data.round_reaction_ms = 250;
    data.ally_portraits.push_back({HudPortraitKind::kayo, true, 0});
    data.enemy_portraits.push_back({HudPortraitKind::kayo, true, 1});
    data.ally_portraits.push_back({HudPortraitKind::none, true, -1, "clove"});
    data.enemy_portraits.push_back({HudPortraitKind::none, true, -1, "clove"});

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
    if (std::getenv("AIMVAL_HUD_SHOT")) {
        std::filesystem::create_directories(out_dir);
        const auto path = (out_dir / "killfeed-low-ammo-1080p.png").string();
        CHECK(stbi_write_png(path.c_str(), static_cast<int>(w), static_cast<int>(h), 4,
                             pixels.data(), static_cast<int>(w) * 4) != 0);
    }


    const auto at = [&](unsigned x, unsigned y) {
        const auto* p = pixels.data() + (static_cast<std::size_t>(y) * w + x) * 4;
        return std::array<int, 4>{p[0], p[1], p[2], p[3]};
    };
    const auto count_color = [&](int r, int g, int b) {
        int count = 0;
        for (unsigned y = 97; y < 129; ++y) {
            for (unsigned x = 0; x < w; ++x) {
                const auto c = at(x, y);
                if (c[0] == r && c[1] == g && c[2] == b) ++count;
            }
        }
        return count;
    };

    // The first row spans 96 to 130 and ends 20 from the right. Plates use the source primaries.
    CHECK(count_color(0x66, 0xC3, 0xA9) > 60);
    CHECK(count_color(0xF1, 0x5B, 0x56) > 60);
    const auto same = [&](unsigned x0, unsigned x1, unsigned y) {
        for (unsigned x = x0; x < x1; ++x)
            if (at(x, y) != at(x0 - 1, y)) return false;
        return true;
    };
    CHECK(same(1500, 1900, 95));
    CHECK_FALSE(same(1500, 1900, 96));
    CHECK_FALSE(same(1500, 1900, 129));
    CHECK(same(1500, 1900, 131));
    CHECK(same(1901, 1920, 112));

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

    // Empty names and no weapon put the row's left edge at x=1746, so two assisters span 1674 to 1746.
    data.killfeed = {KillFeedRow{}, KillFeedRow{}};
    data.killfeed.front().assisters = {{"jett", -1, KillFeedSide::self}, {"kayo", -1, KillFeedSide::enemy}};
    ctx->ClearRenderTargetView(rtv.Get(), bg);
    hud.draw(ctx.Get(), rtv.Get(), w, h, data);
    ctx->CopyResource(staging.Get(), tex.Get());
    REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const auto assist_pixel = [&](unsigned x, unsigned y) {
        const auto* p = static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch + x * 4;
        return std::array<int, 4>{p[0], p[1], p[2], p[3]};
    };
    const auto clear = assist_pixel(1700, 140);
    CHECK(assist_pixel(1674, 105) == std::array<int, 4>{231, 236, 119, 255});
    CHECK(assist_pixel(1690, 105) != clear);
    CHECK(assist_pixel(1726, 105) != clear);
    CHECK(assist_pixel(1690, 113) != clear);
    CHECK(assist_pixel(1690, 115) == clear); // 18 px tall from the row's top at 96
    CHECK(assist_pixel(1800, 132) == clear); // the next row keeps its normal gap
    CHECK(assist_pixel(1800, 136) != clear);
    CHECK(assist_pixel(1690, 144) == clear); // no strip without assisters
    if (std::getenv("AIMVAL_HUD_SHOT")) {
        const auto path = (out_dir / "killfeed-assists-1080p.png").string();
        CHECK(stbi_write_png(path.c_str(), w, h, 4, mapped.pData, mapped.RowPitch) != 0);
    }
    ctx->Unmap(staging.Get(), 0);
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
    const auto* shots = std::getenv("AIMVAL_HUD_SHOT");
    const auto out_dir = root / "build/validation/h1";
    if (shots) std::filesystem::create_directories(out_dir);

    std::function<void(IngameHudData&)> tweak;
    const auto render_inv = [&](const char* filename, unsigned w, unsigned h,
                                int equipped_idx, double time_s, double change_s,
                                bool missing_icon = false, float reaction_age = -1.f,
                                bool kill_banner = false) {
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
        if (reaction_age >= 0.f) {
            data.round_reaction_ms = 211;
            data.round_reaction_age = reaction_age;
            data.kill_banner = kill_banner;
        }
        if (tweak) tweak(data);
        hud.draw(ctx.Get(), rtv.Get(), w, h, data);
        if (!shots) return;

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
    for (const float age : {.028f, .061f, .094f, .128f, .161f, .5f, 1.9f, 2.f}) {
        render_inv(std::format("reaction-{}ms.png", static_cast<int>(age * 1000)).c_str(),
                   1920, 1080, 2, 8.0, 2.9, false, age);
    }
    render_inv("reaction-over-kill-banner.png", 1920, 1080, 2, 8.0, 2.9, false, .5f, true);

    // Low health, partial shield and low ammo. The first frame starts both low states.
    tweak = [](IngameHudData& d) {
        d.health = 4;
        d.armor = 23;
        d.armor_max = 50.f;
        d.magazine = 8;
        d.magazine_size = 25;
    };
    for (const auto& [name, time] : {std::pair{"vitals-low-0ms.png", 20.0}, {"vitals-low-250ms.png", 20.25},
                                     {"vitals-low-400ms.png", 20.4}}) {
        render_inv(name, 1920, 1080, 2, time, 2.9);
    }
    tweak = [](IngameHudData& d) {
        d.health = 61;
        d.armor = 0;
        d.armor_max = 50.f;
        d.magazine = 9;  // .36 of the magazine, not low yet
        d.magazine_size = 25;
    };
    render_inv("vitals-normal.png", 1920, 1080, 2, 21.0, 2.9);
    tweak = {};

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
        if (!shots) return;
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

TEST_CASE("Hush client HUD slot readiness and rendering")
{
    av::sim::AbilityView view;
    view.enabled = true;
    view.agent = av::sim::AgentId::hush;
    view.hushFlowCharges = 1;
    view.hushFlowRing = 0.45f;
    view.hushDiceCharges = {0, 1};
    view.hushDiceOut = {true, false};
    view.hushEquipping = 2;
    view.hushUltCharges = 1;
    view.hushUltOut = true;

    std::array<aimval::AbilitySlotHud, 4> slots;
    aimval::populate_hush_abilities(slots, view);

    CHECK(slots[0].key == "C");
    CHECK(slots[0].available);
    CHECK(slots[0].primed);
    CHECK(slots[1].key == "Q");
    CHECK(slots[1].available); // no charge left, but the die can be redirected
    CHECK(slots[1].primed);
    CHECK(slots[2].key == "E");
    CHECK(slots[2].available);
    CHECK(slots[2].active);
    CHECK(slots[3].key == "X");
    CHECK(slots[3].available);
    CHECK(slots[3].active);

    // Verify IngameHud + screen FX render cleanly for Hush without crashing.
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    const HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
        &device, &level, &context);
    if (FAILED(hr)) return;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = 1280;
    td.Height = 720;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)));
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));

    aimval::IngameHud hud(device.Get(), AV_TEST_SOURCE_ROOT);
    aimval::IngameHudData data;
    data.active = true;
    data.self_agent = "hush";
    data.abilities_enabled = true;
    data.abilities = slots;
    data.health = 100;
    data.armor = 50;
    data.armor_type = aimval::IngameHudData::ArmorType::heavy;
    data.screen_fx.enabled = true;
    data.screen_fx.time = 1.25f;
    data.ally_portraits.push_back({aimval::HudPortraitKind::hush, true});

    hud.draw(context.Get(), rtv.Get(), 1280, 720, data);
    CHECK(aimval::is_hush_hud(data));
}

TEST_CASE("Authoritative duel blind maps server tick window to local DrillBlind")
{
    struct FakeDuel {
        std::uint32_t blindFrom{};
        std::uint32_t blindUntil{};
    };
    constexpr double tick_sec = 1.0 / 128.0;
    const FakeDuel duel{1000, 1256}; // 2.0 s window at 128 Hz

    // Before window: inactive.
    CHECK_FALSE(aimval::duel_blind_from_snapshot(999, duel, 10.0, tick_sec).active(10.0));

    // Inside [from, until): active with full width as seconds and remaining age aligned.
    const auto active = aimval::duel_blind_from_snapshot(1064, duel, 10.0, tick_sec);
    CHECK(active.active(10.0));
    CHECK(active.seconds == doctest::Approx(2.0));
    CHECK(active.from == doctest::Approx(9.5));

    // At or past until: inactive.
    CHECK_FALSE(aimval::duel_blind_from_snapshot(1256, duel, 11.5, tick_sec).active(11.5));
    CHECK_FALSE(aimval::duel_blind_from_snapshot(1300, duel, 12.0, tick_sec).active(12.0));
}

TEST_CASE("Hush duel blind keeps its start and flash position between snapshots")
{
    struct FakeDuel {
        std::uint32_t blindFrom{};
        std::uint32_t blindUntil{};
    };
    av::sim::HushWorld own, other;
    own.bursts[0] = {{9, 9, 9}, 500}; // her own older flash
    other.bursts[0] = {{1, 2, 3}, 1000};
    aimval::DuelBlind blind;
    const auto first = blind.update(1000, FakeDuel{1000, 1256}, 10.0, own, other);
    CHECK(first.agent == "hush");
    CHECK(first.source == av::sim::Vec3{1, 2, 3});
    // Frames between snapshots and a later snapshot leave it where it was.
    CHECK(blind.update(1000, FakeDuel{1000, 1256}, 10.01, own, other).from == first.from);
    CHECK(blind.update(1002, FakeDuel{1000, 1256}, 10.02, own, other).from == first.from);
    // The window ends on the server a moment early: the fade still plays.
    CHECK(blind.update(1256, FakeDuel{}, first.until - .01, own, other).from == first.from);
    // Cleared long before its end (death, new round): gone at once.
    CHECK(blind.update(2000, FakeDuel{2000, 2256}, 20.0, own, other).active(20.0));
    CHECK_FALSE(blind.update(2010, FakeDuel{}, 20.1, own, other).active(20.1));
}

TEST_CASE("Spectator FoleyEvent routes watched player as spectator_1p without doubling playback")
{
    using namespace av::net;
    using av::audio::Cue;
    SnapshotFeed feed("duelpool", "vandal", {}, arenaRoomId);
    aimval::DrillAudio audio(feed.root, false);
    auto snap = feed.duel(10, DuelPhase::fight, false);
    snap.players[0].id = 2; // Watched target.
    snap.players[1].id = 3; // Opponent.
    snap.players[0].movement.velocity = {5.4, 0, 0};
    ++snap.tick;
    feed.send(snap, {}, &audio, true, 2);
    REQUIRE(feed.session->client().watching() == 2);

    // Stepping locally for multiple ticks while watching must NOT synthesize duplicate 1P steps.
    const auto stepsBefore = audio.requested[unsigned(Cue::step)];
    for (int i = 0; i < 40; ++i) {
        feed.step(av::sim::tick_seconds, &audio);
        ++snap.tick;
        feed.send(snap, {}, &audio, true, 2);
    }
    CHECK(audio.requested[unsigned(Cue::step)] == stepsBefore);

    // Receiving the watched seat's server FoleyEvent plays once cleanly as non-spatial spectator_1p.
    ++snap.tick;
    const std::vector watchedStep{
        feed.event(FoleyEvent{0, FoleyCue::footstep, {1, 0, 2}, "vandal",
                              FoleyMetadata{2, 42, 0, FoleyGait::run, "jett", snap.duel->round}},
                   snap.tick, snap.generation),
    };
    feed.send(snap, watchedStep, &audio, true, 2);
    CHECK(audio.requested[unsigned(Cue::step)] == stepsBefore);
    // The event is due on the watched playback clock, after interpolation catches up.
    const auto buffer = feed.session->client().remote_buffer_ticks() + maxAdaptiveBufferTicks;
    for (av::net::Tick i = 0; i <= buffer; ++i) {
        feed.step(av::sim::tick_seconds, &audio);
        ++snap.tick;
        feed.send(snap, {}, &audio, true, 2);
    }
    CHECK(audio.requested[unsigned(Cue::step)] == stepsBefore + 1);
    CHECK(audio.remote_requested[unsigned(Cue::step)] == 0);
}

TEST_CASE("Deathmatch OnlineSession skips quiet, distant and stale-life footsteps")
{
    using namespace av::net;
    using av::audio::Cue;
    SnapshotFeed feed("deathmatch");
    aimval::DrillAudio audio(feed.root, false);
    auto snap = feed.duel(10, DuelPhase::fight, false);
    snap.deathmatchActive = true;
    snap.deathmatch = {
        {av::net::PlayerState{20, av::sim::PlayerState{{4, 0, -6}}}, 1, true},
        {av::net::PlayerState{30, av::sim::PlayerState{{40, 0, 0}}}, 1, false},
    };
    ++snap.tick;
    feed.send(snap, {}, &audio, true);

    ++snap.tick;
    const std::vector events{
        // Remote walk MUST never play on listener.
        feed.event(FoleyEvent{1, FoleyCue::footstep, {4, 0, -6}, "vandal",
                              FoleyMetadata{20, 1, 0, FoleyGait::walk, "bot", 1}},
                   snap.tick, snap.generation),
        // Beyond 34m acoustic horizon MUST be culled on listener.
        feed.event(FoleyEvent{1, FoleyCue::footstep, {40, 0, 0}, "vandal",
                              FoleyMetadata{30, 2, 0, FoleyGait::run, "vulcan", 1}},
                   snap.tick, snap.generation),
        // Only the in-range run for the bot's current life is audible.
        feed.event(FoleyEvent{1, FoleyCue::footstep, {4, 0, -6}, "vandal",
                              FoleyMetadata{20, 3, 0, FoleyGait::run, "bot", 1}},
                   snap.tick, snap.generation),
        feed.event(FoleyEvent{1, FoleyCue::footstep, {4, 0, -6}, "vandal",
                              FoleyMetadata{20, 4, 0, FoleyGait::run, "bot", 2}},
                   snap.tick, snap.generation),
    };
    feed.send(snap, events, &audio, true);
    CHECK(audio.remote_requested[unsigned(Cue::step)] == 1);
}

TEST_CASE("DrillAudio deduplicates movement ticks and keeps rope foley in first person")
{
    using av::audio::Cue;
    aimval::DrillAudio audio(AV_TEST_SOURCE_ROOT, false);

    av::sim::PlayerState player;
    av::sim::MovementPose pose;
    av::sim::WeaponDefinition def;
    def.id = "vandal";
    def.runSpeed = 5.4;
    av::sim::WeaponState gun;
    // Same tick repeated must never double-play local footsteps.
    player.grounded = true;
    player.velocity = {5.4, 0, 0};
    for (int i = 0; i < 60; ++i) {
        audio.step(player, pose, def, gun, 0, 0, false, false, false, {}, "jett", 1,
                   aimval::AudioViewpoint::local_1p, 10);
    }
    CHECK(audio.requested[unsigned(Cue::step)] == 0);

    for (std::uint64_t tick = 11; tick <= 50; ++tick) {
        audio.step(player, pose, def, gun, 0, 0, false, false, false, {}, "jett", 1,
                   aimval::AudioViewpoint::local_1p, tick);
    }
    CHECK(audio.requested[unsigned(Cue::step)] == 1);

    // Rope slide in local 1P stays non-spatial (never remote_requested).
    const auto remoteBefore = audio.remote_requested[unsigned(Cue::step)];
    audio.rope_slide({1, 0, 2}, true, "jett");
    CHECK(audio.requested[unsigned(Cue::step)] == 2);
    CHECK(audio.remote_requested[unsigned(Cue::step)] == remoteBefore);

    player.grounded = false;
    player.velocity.y = 4;
    const auto jumpBefore = audio.requested[unsigned(Cue::jump)];
    const auto corrected = player;
    audio.step(player, pose, def, gun, 0, 0, false, false, false, {}, "jett", 1,
               aimval::AudioViewpoint::local_1p, 51, &corrected);
    CHECK(audio.requested[unsigned(Cue::jump)] == jumpBefore);
}

TEST_CASE("mode_presentation: every agent has four ability icon paths without a simulation kit")
{
    using namespace av::net;
    const auto layers = av::FileLayers::upward(AV_TEST_SOURCE_ROOT);
    SnapshotFeed feed;
    auto snapshot = feed.duel(10 * tickRate, DuelPhase::fight, false);
    snapshot.duel.reset();
    feed.send(snapshot);
    for (const auto& agent : duel_agents) {
        feed.session->set_duel_agents(agent.id, "vulcan");
        const auto data = feed.frame().hud;
        CAPTURE(agent.id);
        CHECK(data.ability_icon_agent == agent.id);
        CHECK(data.agent == av::sim::AgentId::none);
        CHECK_FALSE(data.abilities_enabled);
        const std::array<std::string_view, 4> keys{"C", "Q", "E", "X"};
        for (std::size_t i = 0; i < ability_icon_slots.size(); ++i) {
            CHECK(data.abilities[i].key == keys[i]);
            const char slot = ability_icon_slots[i];
            const auto path = ability_icon_path(data.ability_icon_agent, slot);
            CHECK(path == std::string("ui/hud/abilities/") + agent.id + "_" + slot + ".png");
            if (!layers.resolve(path)) MESSAGE("Missing optional icon: ", path);
        }
    }
}

TEST_CASE("mode_presentation: Deathmatch top bar keeps your rank and map timer through death")
{
    using namespace av::net;
    SnapshotFeed feed("deathmatch", "vandal", {}, random_tag(), {}, dmPresentationCapability);
    auto snapshot = feed.duel(10 * tickRate, DuelPhase::fight, false);
    snapshot.deathmatchActive = true;
    snapshot.duel->deadline = snapshot.tick + 120 * tickRate;
    for (std::uint16_t kills = 1; kills <= 23; ++kills) {
        auto player = snapshot.players[1];
        player.id += kills;
        snapshot.deathmatch.push_back({player, 1, false, false, kills, 0, std::nullopt});
    }
    feed.send(snapshot);
    const auto alive = feed.frame().hud;
    REQUIRE(alive.deathmatch_mode);
    CHECK_FALSE(alive.show_scores);
    CHECK_FALSE(alive.hide_round_timer);
    CHECK(alive.timer_seconds == 120);
    REQUIRE(alive.deathmatch_cards.size() == 24);
    CHECK(alive.deathmatch_cards.front().kills == 23);
    CHECK(alive.deathmatch_cards[8].place == 9);
    CHECK(alive.deathmatch_cards.back().self);
    CHECK(alive.deathmatch_cards.back().place == 24);

    snapshot.tick += tickRate;
    snapshot.players[0].weapon.health = 0;
    snapshot.duel->phase = DuelPhase::death;
    snapshot.duel->deadline = snapshot.tick + tickRate;
    feed.send(snapshot);
    const auto dead = feed.frame().hud;
    CHECK_FALSE(dead.hide_round_timer);
    CHECK(dead.timer_seconds == 119);

    snapshot.tick += tickRate;
    snapshot.duel->phase = DuelPhase::loading;
    feed.send(snapshot);
    CHECK(feed.frame().hud.hide_round_timer);
}

TEST_CASE("mode_presentation: Deathmatch cards fit the top bar at narrow and wide resolutions")
{
    for (const auto [width, height] : {std::pair{1280u, 720u}, std::pair{2560u, 1080u}}) {
        for (const std::size_t count : {2, 6, 14, 24}) {
            CAPTURE(width);
            CAPTURE(count);
            const auto layout = deathmatch_top_bar_layout(width, height, count);
            REQUIRE(layout.unit > 0.f);
            CHECK(layout.left_count == count / 2);
            CHECK(layout.card_x(0) >= 0.f);
            CHECK(layout.card_x(count - 1) + layout.card_width() <= float(width));
            CHECK(layout.card_x(layout.left_count - 1) + layout.card_width() <= layout.center_x - 62.f * height / 1080.f);
            CHECK(layout.card_x(layout.left_count) >= layout.center_x + 62.f * height / 1080.f);
            for (std::size_t i = 1; i < count; ++i)
                CHECK(layout.card_x(i - 1) + layout.card_width() < layout.card_x(i));
        }
    }
}

static ScoreboardHud deathmatch_scoreboard_fixture(bool check_stale = false)
{
    using namespace av::net;
    SnapshotFeed feed("deathmatch", "vandal", {}, random_tag(), {}, dmPresentationCapability);
    feed.session->set_own_name("Local Player");
    auto snapshot = feed.duel(20, DuelPhase::fight, false);
    snapshot.deathmatchActive = true;
    snapshot.duel->score = {24, 11};
    const auto add = [&](std::uint64_t id, std::uint8_t slot, bool bot, std::uint16_t kills) -> auto& {
        auto player = snapshot.players[1];
        player.id = id;
        player.weapon.slot = slot;
        return snapshot.deathmatch.emplace_back(player, 1, bot, false, kills, 0);
    };
    add(20, 1, false, 31).presentation = DeathmatchPresentation{"phantom", {}, "jett", "PlayerOne"};
    add(UINT64_MAX, 1, true, 20);
    add(UINT64_MAX - 1, 2, true, 19);
    add(23, 2, false, 18);
    add(24, 2, false, 17).presentation = DeathmatchPresentation{"sheriff", {}, "reyna", "PlayerTwo"};
    add(25, 3, false, 16);
    add(26, 1, false, 10).player.weapon.health = 0;
    add(27, 2, false, 9);

    const std::array<std::uint64_t, 4> sessions{UINT64_MAX, UINT64_MAX - 1, 23, 25};
    Writer page;
    page.put(arenaLookPageMarker);
    page.put<std::uint8_t>(0);
    page.put<std::uint8_t>(arenaFullNamePageFlag | sessions.size());
    page.put<std::uint8_t>(sessions.size());
    for (auto id : sessions) {
        page.put(id);
        page.put<std::uint8_t>(0);
    }
    for (std::string_view value : {"vandal", "classic", "classic", "melee",
                                   "", "", "Spare Mag", "Close Range"}) {
        page.put<std::uint8_t>(value.size());
        page.data.append(value);
    }
    REQUIRE(feed.server.send(feed.peer, seal(Kind::arenaRoster,
        {feed.id, feed.sequence + 1, 0}, page.data, feed.key)));
    feed.send(snapshot, {}, nullptr, false, 0, true);
    auto board = feed.session->scoreboard_hud();
    if (check_stale) {
        ++snapshot.tick;
        snapshot.deathmatch[0].presentation.reset();
        feed.send(snapshot, {}, nullptr, false, 0, true);
        const auto& client = feed.session->client();
        REQUIRE(client.latest().deathmatch[0].presentation); // The renderer still has its cached look.
        CHECK(client.deathmatch_held_weapon(20).empty());
        CHECK(client.deathmatch_held_weapon(23).empty());
        CHECK(client.deathmatch_held_weapon(24) == "sheriff");
    }
    return board;
}

TEST_CASE("mode_presentation: Scoreboard Deathmatch lists held weapons from complete and sparse snapshots")
{
    const auto board = deathmatch_scoreboard_fixture(true);
    REQUIRE(board.teams.size() == 1);
    const auto& rows = board.teams[0].rows;
    REQUIRE(rows.size() == 9);
    constexpr std::array<std::string_view, 9> expected{
        "Phantom", "Vandal", "Vandal", "Classic", "Classic", "Sheriff", "Melee", "", ""};
    for (std::size_t i = 0; i < rows.size(); ++i) {
        CAPTURE(i);
        CHECK(rows[i].loadout == expected[i]);
        CHECK(rows[i].tone == (i == 1 ? ScoreboardTeamTone::ally : ScoreboardTeamTone::enemy));
    }
    CHECK(rows[1].self);
    CHECK_FALSE(rows[7].alive);
}

TEST_CASE("mode_presentation: Scoreboard Duels uses player tints and labels all three ability weapons")
{
    CHECK(free_for_all_scoreboard_tone(true) == ScoreboardTeamTone::ally);
    CHECK(free_for_all_scoreboard_tone(false) == ScoreboardTeamTone::enemy);
    CHECK(scoreboard_weapon_name("headhunter") == "Headhunter");
    CHECK(scoreboard_weapon_name("tourdeforce") == "Tour De Force");
    CHECK(scoreboard_weapon_name("bladestorm") == "Bladestorm");
}

TEST_CASE("Deathmatch HUD top bar and scoreboard render")
{
    using namespace aimval;
    namespace fs = std::filesystem;
    const fs::path root(AV_TEST_SOURCE_ROOT);
    const fs::path out_dir = root / "build/tmp/dm-spawn";
    fs::create_directories(out_dir);

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1,
                                   D3D11_SDK_VERSION, &device, nullptr, &ctx);
    REQUIRE(SUCCEEDED(hr));

    IngameHud hud(device.Get(), root);
    auto save_hud = [&](const char* name, const IngameHudData& data, unsigned w = 1920, unsigned h = 1080) {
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
        const float clear[4] = {0.09f, 0.11f, 0.14f, 1.f};
        ctx->ClearRenderTargetView(rtv.Get(), clear);
        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        D3D11_VIEWPORT vp{0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
        ctx->RSSetViewports(1, &vp);
        hud.draw(ctx.Get(), rtv.Get(), w, h, data);
        auto sd = td;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&sd, nullptr, &staging)));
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
        CHECK(stbi_write_png((out_dir / name).string().c_str(), int(w), int(h), 4,
                             pixels.data(), int(w * 4)) != 0);
    };

    IngameHudData data{};
    data.active = true;
    data.health = 100;
    data.armor = 50;
    data.armor_type = IngameHudData::ArmorType::heavy;
    data.magazine = 25;
    data.reserve = 75;
    data.timer_seconds = 482.0;
    data.deathmatch_mode = true;
    data.deathmatch_goal = 40;
    data.deathmatch_cards = {
        {"jett", -1, 31, 9, 1, false},
        {"reyna", -1, 24, 11, 2, true},
        {"neon", -1, 19, 12, 3, false},
        {"chamber", -1, 16, 14, 4, false},
        {"iso", -1, 12, 15, 5, false},
        {"raze", -1, 8, 17, 6, false},
    };
    KillFeedRow kf{};
    kf.killer_name = "NRG zekken Bot 3";
    kf.victim_name = "Radiant Bot 1";
    kf.killer_agent = "reyna";
    kf.victim_agent = "jett";
    kf.weapon = "vandal";
    kf.killer_side = KillFeedSide::self;
    kf.victim_side = KillFeedSide::enemy;
    kf.headshot = true;
    kf.alpha = 1.f;
    data.killfeed.push_back(std::move(kf));
    save_hud("dm-hud-top.png", data);
    auto crowded = data;
    crowded.killfeed.clear();
    crowded.self_agent = "jett";
    crowded.map_id = "ascent";
    crowded.player_x = -33.3f;
    crowded.player_z = -44.7f;
    crowded.deathmatch_cards[1].self = false;
    for (int place = 7; place <= 24; ++place) {
        const auto& agent = av::net::duel_agents[static_cast<std::size_t>(place)];
        crowded.deathmatch_cards.push_back({agent.id, -1, 7 - place / 4, 17, place, place == 24});
    }
    save_hud("dm-hud-24-720p.png", crowded, 1280, 720);
    save_hud("dm-hud-24-wide.png", crowded, 2560, 1080);
    crowded.deathmatch_mode = false;
    save_hud("ability-icons-disabled-720p.png", crowded, 1280, 720);

    ScoreboardHud board{};
    board.mode = ScoreboardMode::pvp;
    board.footer = "Room DM-TEST";
    auto& team = board.teams.emplace_back();
    team.name = "Deathmatch";
    const auto ranks = read_player_ranks(nlohmann::json{{"playerRanks", {{"42", 26}, {"43", 27}}}});
    auto add_row = [&](std::uint64_t session, std::string name, std::string agent,
                       int kills, int deaths, bool self, double ping) {
        auto row = make_scoreboard_row(session, std::move(name), std::move(agent), -1, ping, ranks);
        row.loadout = "Vandal";
        row.kills = kills;
        row.deaths = deaths;
        row.self = self;
        team.rows.push_back(std::move(row));
    };
    add_row(43, "PlayerOne", "jett", 31, 9, false, 31.);
    add_row(42, "Local Player", "reyna", 24, 11, true, 22.);
    add_row(0, "Radiant Bot 1", "neon", 19, 12, false, 0.);
    add_row(0, "NRG zekken Bot 3", "chamber", 16, 14, false, 0.);
    data.scoreboard = std::move(board);
    save_hud("dm-hud-scoreboard.png", data);
    save_hud("dm-hud-scoreboard-720p.png", data, 1280, 720);
    save_hud("dm-hud-scoreboard-1440p.png", data, 2560, 1440);
    if (const char* output = std::getenv("AIMVAL_TEST_SCOREBOARD_DEATHMATCH_SHOT")) {
        auto deathmatch = data;
        deathmatch.scoreboard = deathmatch_scoreboard_fixture();
        save_hud(output, deathmatch);
    }
    if (const char* output = std::getenv("AIMVAL_TEST_PLAYER_NAME_SHOT")) {
        auto unicode = data;
        auto& rows = unicode.scoreboard.teams.front().rows;
        rows[0].name = "José! #[DJ]";
        rows[1].name = "Саша";
        rows[2].name = "さくら日本";
        rows[3].name = "한글 😀";
        auto& kill = unicode.killfeed.front();
        kill.killer_name = rows[3].name;
        kill.victim_name = rows[2].name;
        unicode.killfeed.push_back(kill);
        unicode.killfeed.back().killer_name = rows[0].name;
        unicode.killfeed.back().victim_name = rows[1].name;
        save_hud(output, unicode);
    }

    data.deathmatch_mode = false;
    data.killfeed.clear();
    auto& duels = data.scoreboard;
    duels.mode = ScoreboardMode::arena;
    duels.stat_label = "Wins";
    duels.footer = "Middle click for cursor    Right click a player to duel    Enter  Watch";
    auto& group = duels.teams.front();
    group.name = "Duels";
    group.tone = ScoreboardTeamTone::neutral;
    const auto duel_ranks = read_player_ranks(nlohmann::json{
        {"playerRanks", {{"44", 10}, {"45", 15}, {"46", 20}}}});
    group.rows.push_back(make_scoreboard_row(44, "Spectating Player", "neon", -1, 21., duel_ranks));
    group.rows.push_back(make_scoreboard_row(45, "Waiting Player", "", -1, 40., duel_ranks));
    group.rows.push_back(make_scoreboard_row(46, "Duelist", "clove", -1, 18., duel_ranks));
    group.rows.erase(group.rows.begin() + 2, group.rows.begin() + 4);
    group.rows[0].status = "Playing";
    group.rows[1].status = "Playing";
    group.rows[2].status = "Spectating";
    group.rows[3].status = "Waiting";
    group.rows[4].status = "Playing";
    group.rows[2].selected = true;
    for (auto& row : group.rows) {
        row.kills = std::max(0, row.kills);
        row.deaths = std::max(0, row.deaths);
        row.assists = 0;
        row.stat = std::to_string(row.kills / 3);
    }
    std::ranges::sort(group.rows, scoreboard_row_precedes);
    save_hud("duels-scoreboard.png", data);
    if (const char* output = std::getenv("AIMVAL_TEST_SCOREBOARD_COLORS_SHOT")) {
        constexpr std::string_view ranked_name = "Lili in the Little Hills";
        static_assert(ranked_name.size() == 24);
        group.rows[0].name = ranked_name;
        REQUIRE(player_rank_icon(group.rows[0].rank));
        group.rows[0].loadout = scoreboard_weapon_name("vandal");
        group.rows[1].loadout = scoreboard_weapon_name("sheriff");
        group.rows[2].loadout = scoreboard_weapon_name("melee");
        group.rows[3].loadout = scoreboard_weapon_name("headhunter");
        group.rows[4].loadout = scoreboard_weapon_name("tourdeforce");
        group.rows[4].alive = false;
        auto& jett = group.rows.emplace_back(make_scoreboard_row(47, "Tailwind", "jett", -1, 28., duel_ranks));
        jett.loadout = scoreboard_weapon_name("bladestorm");
        jett.status = "Playing";
        jett.kills = 6;
        jett.deaths = 3;
        jett.assists = 2;
        jett.stat = "1";
        for (auto& row : group.rows) row.tone = free_for_all_scoreboard_tone(row.self);
        std::ranges::sort(group.rows, scoreboard_row_precedes);
        save_hud(output, data);
    }
}

TEST_CASE("Scoreboard selection follows its session as kills reorder the board")
{
    std::vector<av::net::ArenaRow> roster(3);
    roster[0].session = 41;
    roster[1].session = 42;
    roster[2].session = 43;
    auto index = scoreboard_selection_index(roster, 42, 0);
    CHECK(index == 1);
    std::rotate(roster.begin(), roster.begin() + 2, roster.end());
    index = scoreboard_selection_index(roster, 42, index);
    REQUIRE(index == 2);
    CHECK(roster[index].session == 42);

    DuelScoreboardInput in;
    in.names = {"Player", "Rival"};
    in.stats[0].kills = 3;
    in.stats[1].kills = 4;
    CHECK(make_duel_scoreboard(in).teams.front().rows.front().name == "Rival");
}

TEST_CASE("mode_presentation server AFK state drives the title and idle disconnect")
{
    using namespace av::net;
    SnapshotFeed feed("duels", "vandal", {}, arenaRoomId);
    auto waiting = feed.pvp(1, 0, false);
    waiting.players[1] = {};
    waiting.arenaWaiting = true;
    feed.send(waiting);
    const auto presence = [&](std::uint8_t count) {
        Writer status;
        status.put(arenaAfkPageMarker);
        status.put(count);
        if (count == 1) status.put(feed.id);
        REQUIRE(feed.server.send(feed.peer,
            seal(Kind::arenaRoster, {feed.id, ++feed.sequence, 0}, status.data, feed.key)));
        feed.step();
    };
    presence(1);
    CHECK(feed.session->match_title().title == "AFK Detected");
    presence(0);
    CHECK(feed.session->match_title().title == "Waiting for opponent");
    presence(arenaAfkKick);
    CHECK(feed.session->match_title().title == "Disconnected for inactivity");
}

TEST_CASE("mode_presentation Duels uses the same opponent portrait on the top bar, scoreboard and killfeed")
{
    using namespace av::net;
    SnapshotFeed feed("duels", "vandal", {}, arenaRoomId);
    feed.session->set_duel_colors(3, 6, std::nullopt);
    feed.session->set_duel_agents("vulcan", "vulcan");
    constexpr std::uint64_t rival = 2;

    Writer roster;
    roster.put(std::uint8_t{0});
    roster.put(std::uint8_t{1});
    roster.put(rival);
    roster.put(feed.id);
    roster.put(std::uint64_t{0});
    for (int stat = 0; stat < 8; ++stat) roster.put(std::uint32_t{0});
    roster.put(std::uint16_t{0});
    roster.put(std::uint8_t{0});
    REQUIRE(feed.server.send(feed.peer,
        seal(Kind::arenaRoster, {feed.id, ++feed.sequence, 0}, roster.data, feed.key)));

    const auto selected = duel_look("vulcan", 3);
    Writer appearance;
    appearance.put(arenaLookPageMarker);
    appearance.put(std::uint8_t{0});
    appearance.put(std::uint8_t{1});
    appearance.put(rival);
    appearance.put(static_cast<std::uint8_t>(selected.size()));
    appearance.data += selected;
    REQUIRE(feed.server.send(feed.peer,
        seal(Kind::arenaRoster, {feed.id, ++feed.sequence, 0}, appearance.data, feed.key)));

    SlotSkins skins;
    skins[playerModelSlot] = selected;
    feed.send(feed.duel(1, DuelPhase::fight, false), {feed.event(SkinsEvent{1, skins}, 1, 1)});
    REQUIRE(feed.session->client().roster().size() == 1);
    REQUIRE(feed.session->client().roster().front().look == selected);
    feed.send(feed.duel(2, DuelPhase::fight, false),
        {feed.event(KillEvent{0, 1, 10000, 0, false, "vandal", {}}, 2, 1)});

    const auto hud = feed.frame().hud;
    REQUIRE(hud.killfeed.size() == 1);
    CHECK(hud.enemy_agent == "vulcan");
    CHECK(hud.enemy_color == 4);
    const auto row = feed.session->scoreboard_look(rival);
    CHECK(row.agent == hud.enemy_agent);
    CHECK(row.color == hud.enemy_color);
    CHECK(hud.killfeed.front().victim_agent == hud.enemy_agent);
    CHECK(hud.killfeed.front().victim_color == hud.enemy_color);
}

TEST_CASE("Duels killfeed keeps the original actors when a kill and a re-pair arrive together")
{
    using namespace av::net;
    for (const bool own_kill : {false, true}) {
        CAPTURE(own_kill);
        SnapshotFeed feed("duels", "vandal", {}, arenaRoomId);
        feed.session->set_duel_colors(3, 6, std::nullopt);
        feed.session->set_duel_agents("vulcan", "vulcan");
        auto scene = feed.duel(1, DuelPhase::fight, false);
        SlotSkins first;
        first[playerModelSlot] = duel_look("vulcan", 6);
        feed.send(scene, {feed.event(SkinsEvent{1, first}, 1, 1)});

        scene.tick = 2;
        const std::uint8_t killer = own_kill ? 0 : 1;
        const std::uint8_t victim = 1 - killer;
        feed.send(scene, {feed.event(KillEvent{killer, victim, 10000, 0, false, "vandal", {}}, 2, 1)},
                  nullptr, false, 0, false, false, true);
        auto next = feed.duel(3, DuelPhase::fight, false, 0, 2);
        next.players[1].id = 19;
        std::swap(next.players[0], next.players[1]);
        next.duel->slot = 1;
        SlotSkins second;
        second[playerModelSlot] = duel_look("reyna", 4);
        feed.send(next, {feed.event(SkinsEvent{0, second}, 3, 2)});
        const auto frame = feed.frame();
        REQUIRE(frame.hud.killfeed.size() == 1);
        const auto row = frame.hud.killfeed.front();
        CHECK(row.killer_agent == "vulcan");
        CHECK(row.victim_agent == "vulcan");
        CHECK(row.killer_color == (own_kill ? 3 : 6));
        CHECK(row.victim_color == (own_kill ? 6 : 3));
        CHECK(frame.kills.size() == (own_kill ? 1 : 0));
        if (own_kill) CHECK(frame.kills.front().victim == "vulcan");
        CHECK(feed.session->scoreboard_look(19).agent == "reyna");

        next.tick = 4;
        feed.send(next);
        const auto after = feed.frame();
        REQUIRE(after.hud.killfeed.size() == 1);
        CHECK(after.hud.killfeed.front().victim_agent == row.victim_agent);
        CHECK(after.hud.killfeed.front().victim_color == row.victim_color);
        CHECK(after.hud.killfeed.front().killer_name == row.killer_name);
    }
}

TEST_CASE("Spectated killfeed keeps both observed portraits after switching")
{
    using namespace av::net;
    SnapshotFeed feed("duels", "vandal", {}, arenaRoomId, {}, observedViewCapability);
    auto watched = feed.duel(1, DuelPhase::fight, false);
    watched.players[0].id = 12;
    watched.players[1].id = 13;
    auto& skins = watched.observedSkins.emplace();
    skins[0][playerModelSlot] = duel_look("reyna", 1);
    skins[1][playerModelSlot] = duel_look("vulcan", 4);
    feed.send(watched, {}, nullptr, false, 12);
    watched.tick = 2;
    feed.send(watched, {feed.event(KillEvent{1, 0, 10000, 0, false, "vandal", {}}, 2, 1)},
              nullptr, false, 12, false, false, true);

    watched.tick = 21;
    watched.generation = 2;
    watched.players[0].id = 24;
    watched.players[1].id = 25;
    skins[0][playerModelSlot] = duel_look("jett", 2);
    skins[1][playerModelSlot] = duel_look("clove", 3);
    feed.send(watched, {}, nullptr, false, 24);
    const auto frame = feed.frame();
    REQUIRE(frame.hud.killfeed.size() == 1);
    CHECK(frame.hud.killfeed.front().killer_agent == "vulcan");
    CHECK(frame.hud.killfeed.front().killer_color == 4);
    CHECK(frame.hud.killfeed.front().victim_agent == "reyna");
    CHECK(frame.kills.empty());
}

TEST_CASE("Finding an opponent cues once, only after a real wait")
{
    aimval::OpponentFound found;
    CHECK_FALSE(found.update(false, true, 0)); // Joined straight into a Duel.
    CHECK_FALSE(found.update(true, false, 1));
    CHECK_FALSE(found.update(false, false, 20)); // No confirmed pair.
    CHECK_FALSE(found.update(true, false, 21));
    CHECK(found.update(false, true, 30));
    CHECK_FALSE(found.update(false, true, 31));
    CHECK_FALSE(found.update(true, false, 60)); // The gap before the next opponent.
    CHECK_FALSE(found.update(false, true, 60.5));
}

TEST_CASE("mode_presentation: drills can hide enemy minimap markers")
{
    using namespace aimval;
    std::vector<MinimapMarker> markers{{1.f, 1.f, true, 1}, {2.f, 2.f, false}, {3.f, 3.f, true}};
    hide_enemy_markers(markers);
    REQUIRE(markers.size() == 1);
    CHECK_FALSE(markers.front().enemy);
}

TEST_CASE("Waiting map collision and spawn clearance with staged assets")
{
    namespace fs = std::filesystem;
    using namespace av::sim;
    const char* assets = std::getenv("AIMVAL_ASSETS");
    const auto path = fs::path(assets ? assets : "") / "aim-maps/range.collision.json";
    if (!fs::is_regular_file(path)) {
        MESSAGE("Skipping waiting map collision audit without staged Range assets.");
        return;
    }
    const auto root = fs::path(AV_TEST_SOURCE_ROOT);
    const auto movement = MovementRules::load_ruleset(root / "data/rulesets", "valorant");
    const auto capsule = movement.capsule();
    const auto world = load_drill_map_worlds(path, {}, {}, capsule.walkableNormal);
    for (const auto offset : {-3.0, 0.0, 3.0}) {
        auto center = Vec3{-137., 13.4 + capsule.halfHeight, -48.25 + offset};
        unsigned stalled{};
        for (unsigned i = 0; i < 155; ++i) {
            const auto next = world.collision.move(center, {-0.1, -.05, 0}, capsule, true);
            stalled += next.center.x > center.x - .075;
            center = next.center;
        }
        MESSAGE("Walk offset ", offset, " ended at ", center.x, ", ", center.y, " after ", stalled, " stalled steps");
        CHECK(stalled == 0);
    }
    unsigned spawns{}, overlapped{}, blocked{}, offFloor{};
    for (std::uint32_t seed = 1; seed <= 100; ++seed) {
        auto [range, pack] = DrillSession::start_waiting_range(root, "vandal", "classic", "valorant", seed);
        REQUIRE(range);
        range->advance(tick_seconds, nullptr);
        const auto eye = range->round().pose().eye;
        for (const auto& bot : range->bots()) {
            if (!bot.alive) continue;
            ++spawns;
            const auto foot = bot.position;
            const auto center = foot + Vec3{0, capsule.halfHeight + .03, 0};
            overlapped += world.collision.overlaps_capsule(center, capsule.radius, capsule.halfHeight - capsule.radius);
            blocked += !world.projectiles.sight_clear(eye, foot + Vec3{0, 1.45, 0});
            const auto floor = world.ground.raycast_solid(foot + Vec3{0,.1,0}, {0,-1,0}, .2);
            offFloor += !floor || std::abs(floor->distance - .1) > .025;
        }
    }
    MESSAGE("Sampled ", spawns, " spawns, ", overlapped, " overlap, ", blocked, " obscured, ", offFloor, " off floor");
    CHECK(spawns == 500);
    CHECK(overlapped == 0);
    CHECK(blocked == 0);
    CHECK(offFloor == 0);
}
