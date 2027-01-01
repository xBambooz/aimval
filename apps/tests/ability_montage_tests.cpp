#include "viewmodel/ability_montage.hpp"
#include "../client/hand_tracker.hpp"
#include "../client/jett_flight_lifecycle.hpp"
#include "../client/source_ability_bindings.hpp"

#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

TEST_CASE("Ability montage timeline: loops, blends and notifies")
{
    const auto table = av::vm::read_montages(nlohmann::json::parse(R"({"jett.C.cast":{
        "length":1.0,"rate":2.0,"blendIn":0.1,"blendOut":0.2,"loopFrom":0.5,
        "segments":[{"clip":"intro","start":0,"from":0,"to":0.5,"rate":1},
                    {"clip":"loop","start":0.5,"from":0,"to":0.5,"rate":1}],
        "notifies":[{"name":"a","kind":"audio","time":0},{"name":"b","time":0.75}]}})"));
    const auto& m = table.at("jett.C.cast");
    const auto at = [&](float t) { return *av::vm::montage_frame(m.segments, m.loop_from, t); };
    CHECK(at(0.25f).segment->clip == "intro");
    CHECK(at(0.75f).segment->clip == "loop");
    CHECK(at(2.25f).segment->clip == "loop"); // Wrapped from 2.25 to 0.75.
    CHECK(at(2.25f).seconds == doctest::Approx(0.25f));
    CHECK_FALSE(av::vm::montage_finished(m, 100.f));
    CHECK(av::vm::montage_weight(m, 0.05f) == doctest::Approx(0.5f));
    CHECK(av::vm::montage_weight(m, 100.f) == doctest::Approx(1.f));

    std::vector<std::string> fired;
    const auto collect = [&](float after, float until) {
        fired.clear();
        av::vm::montage_notifies(m, after, until,
                                 [&](const auto& n, float) { fired.push_back(n.name); });
    };
    collect(-1.f, 0.1f);
    CHECK(fired == std::vector<std::string>{"a"});
    collect(0.1f, 0.8f);
    CHECK(fired == std::vector<std::string>{"b"});
    collect(0.8f, 1.3f); // b repeats at 1.25, a is before the loop.
    CHECK(fired == std::vector<std::string>{"b"});

    auto once = m;
    once.loop_from = -1;
    CHECK(av::vm::montage_finished(once, 0.5f));
    CHECK(av::vm::montage_weight(once, 0.4f) == doctest::Approx(0.5f));
}

TEST_CASE("Ability hand tracker keeps one start per clip and replays the equip after it")
{
    aimval::HandTracker tracker;
    aimval::AbilityPlay play;
    float equip = 30.f;
    tracker.apply({av::sim::HandClip::jettQ, 0}, 10.0, play, equip);
    CHECK(play.montage == "jett.Q.cast");
    CHECK(play.seconds == 0.f);
    const auto first = play.serial;
    tracker.apply({av::sim::HandClip::jettQ, 12}, 10.1, play, equip);
    CHECK(play.serial == first);
    CHECK(play.seconds == doctest::Approx(0.1f));
    tracker.apply({av::sim::HandClip::jettQ, 0}, 11.0, play, equip); // Cast again.
    CHECK(play.serial != first);
    CHECK(equip == 30.f);
    tracker.apply({}, 11.5, play, equip);
    CHECK_FALSE(play.active());
    CHECK(equip == 0.f);
    equip = 0.05f; // Switched weapon 0.05 s ago, 0.1 s into the smoke outro.
    tracker.apply({av::sim::HandClip::jettCOutro, 13}, 20.0, play, equip);
    CHECK_FALSE(play.active());
}

TEST_CASE("Every implemented kit hand clip is in its agent's ability pack or is named")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto folder = av::pack_root(source) / "viewmodels";
    std::set<std::string> missing_packs;
    // Kit slots the sim implements that have no hand clip, so none passes silently.
    MESSAGE("jett.X, chamber.Q, chamber.X: played by their gun viewmodel packs, no hand clip");
    MESSAGE("neon.Q slide: no first person montage in the game export");
    for (int i = 1; i < static_cast<int>(av::sim::HandClip::count); ++i) {
        const std::string name(av::sim::hand_clip_name(static_cast<av::sim::HandClip>(i)));
        REQUIRE_FALSE(name.empty());
        const auto agent = name.substr(0, name.find('.'));
        const auto stem = agent + "-abilities-player-arms";
        if (!std::filesystem::is_regular_file(folder / (stem + ".pack"))) {
            if (missing_packs.insert(agent).second) MESSAGE("no ability pack staged for " << agent);
            continue;
        }
        const auto pack = av::assets::read_pack(folder / (stem + ".pack"));
        const auto found = std::ranges::find(pack.blobs, "aim-viewmodel/" + stem + ".json",
                                             &av::assets::PackedBlob::name);
        REQUIRE(found != pack.blobs.end());
        const auto* text = reinterpret_cast<const char*>(found->bytes.data());
        const auto table = av::vm::read_montages(
            nlohmann::json::parse(text, text + found->bytes.size()).at("montages"));
        CAPTURE(name);
        CHECK(table.contains(name));
    }
}

TEST_CASE("Jett thrown Cloudburst cue retires independently of its landed zone")
{
    using aimval::JettCloud;
    using aimval::JettFlightLifecycle;
    JettFlightLifecycle life;
    const JettCloud own{.born = 10, .flying = true};
    const JettCloud enemy{.born = 10, .enemy = true, .flying = true};
    const JettCloud newer{.born = 13, .flying = true};
    const std::array both{own, enemy};
    CHECK(life.update(10, both).empty());
    CHECK(life.update(11, {}).empty());
    CHECK(life.update(12, both).empty()); // one missing tick does not restart the cue
    CHECK(life.update(13, std::span(&newer, 1)).empty());
    const auto retired = life.update(14, std::span(&newer, 1));
    REQUIRE(retired.size() == 2);
    CHECK(retired[0] == JettFlightLifecycle::owner(own));
    CHECK(retired[1] == JettFlightLifecycle::owner(enemy));
    CHECK(life.update(15, {}).empty());
    CHECK(life.update(16, {}).size() == 1);
    CHECK(life.update(17, {}).empty());
    const JettCloud landed{.born = 20, .life = 300};
    CHECK(life.update(20, std::span(&landed, 1)).empty());
    CHECK(life.update(25, {}).empty());
    CHECK(life.update(30, std::span(&own, 1)).empty());
    life.reset();
    CHECK(life.update(0, {}).empty());
}

TEST_CASE("Jett Cloudburst release blends from the actual casting loop, not the weapon")
{
    // Source pack: Jett cast Intro 0-.15, loop .15-1.15; outro .5, blendIn .2.
    const auto table = av::vm::read_montages(nlohmann::json::parse(R"({
        "jett.C.cast":{"length":1.15,"rate":1,"blendIn":0,"blendOut":0,"loopFrom":0.15,
            "segments":[{"clip":"intro","start":0,"from":0,"to":0.15,"rate":1},
                        {"clip":"loop","start":0.15,"from":0,"to":1,"rate":1}]},
        "jett.C.outro":{"length":0.5,"rate":1,"blendIn":0.2,"blendOut":0,
            "segments":[{"clip":"outro","start":0,"from":0,"to":0.5,"rate":1}]}})"));
    using av::sim::HandClip;
    aimval::HandTracker tracker;
    aimval::AbilityPlay play;
    float equip = 30.f;
    tracker.apply({HandClip::jettCCast, 0}, 10., play, equip);
    const auto cast_serial = play.serial;
    tracker.apply({HandClip::jettCCast, 160}, 11.25, play, equip); // wrapped loop
    tracker.apply({HandClip::jettCOutro, 0}, 11.25, play, equip);
    CHECK(play.serial != cast_serial);
    CHECK(play.outgoing_montage == "jett.C.cast");
    CHECK(play.outgoing_seconds == doctest::Approx(1.25f));
    const auto& outro = table.at("jett.C.outro");
    auto from = av::vm::outgoing_montage_frame(table, play, av::vm::montage_weight(outro, play.seconds));
    REQUIRE(from);
    CHECK(from->segment->clip == "loop");
    CHECK(from->seconds == doctest::Approx(0.1f));

    tracker.apply({HandClip::jettCOutro, 13}, 11.25 + 13 * av::sim::tick_seconds, play, equip);
    from = av::vm::outgoing_montage_frame(table, play, av::vm::montage_weight(outro, play.seconds));
    REQUIRE(from);
    CHECK(from->seconds == doctest::Approx(0.1f + 13 * av::sim::tick_seconds));
    tracker.apply({HandClip::jettCOutro, 26}, 11.25 + 26 * av::sim::tick_seconds, play, equip);
    CHECK_FALSE(av::vm::outgoing_montage_frame(table, play, av::vm::montage_weight(outro, play.seconds)));
    tracker.apply({}, 11.5, play, equip);
    CHECK_FALSE(play.active());
    CHECK(play.outgoing_montage.empty());
}

TEST_CASE("Source camera cues obey authoritative victim, viewer and montage lifetimes")
{
    using namespace aimval;
    SourceCameraClock clock;
    SourceCameraInput frame;
    frame.active = true;
    frame.epoch = 2;
    frame.viewer = 8;
    frame.snapshot_tick = frame.visual_tick = 100;
    frame.concussed = true;
    CHECK(clock.sample(frame).view().empty()); // a late observed victim has no known start
    frame.concussed = false;
    CHECK(clock.sample(frame).view().empty());
    frame.snapshot_tick = 110;
    frame.visual_tick = 112;
    frame.concussed = true;
    const auto rising = clock.sample(frame);
    REQUIRE(rising.count == 1);
    CHECK(rising.values[0].cue == SourceCameraCue::hush_concuss);
    CHECK(rising.values[0].age == doctest::Approx(2 * av::sim::tick_seconds));
    frame.viewer = 9;
    CHECK(clock.sample(frame).view().empty()); // no caster/victim transfer
    frame.exact_concuss_start = 100;
    const auto replay = clock.sample(frame);
    REQUIRE(replay.count == 1);
    CHECK(replay.values[0].age == doctest::Approx(12 * av::sim::tick_seconds));
    CHECK(replay.values[0].id != rising.values[0].id);
    frame.concussed = false;
    frame.exact_concuss_start.reset();
    frame.montage = "hush.X.equip";
    frame.serial = 7;
    frame.montage_seconds = .4f;
    const auto equip = clock.sample(frame);
    REQUIRE(equip.count == 1);
    CHECK(equip.values[0].cue == SourceCameraCue::hush_x_equip);
    frame.montage = {};
    frame.visual_tick += av::sim::tick_rate;
    const auto tail = clock.sample(frame);
    REQUIRE(tail.count == 1);
    CHECK(tail.values[0].id == equip.values[0].id);
    CHECK(tail.values[0].stop == doctest::Approx(.4f));
    frame.visual_tick += 2 * av::sim::tick_rate;
    CHECK(clock.sample(frame).view().empty());
    frame.montage = "jett.E.dashN";
    frame.montage_seconds = .75f;
    frame.serial = 8;
    const auto dash = clock.sample(frame);
    REQUIRE(dash.count == 1);
    frame.montage_seconds = .76f;
    const auto still_dashing = clock.sample(frame);
    REQUIRE(still_dashing.count == 1); // .75 is animation rate, not duration
    CHECK(still_dashing.values[0].id == dash.values[0].id);
    frame.montage = {};
    CHECK(clock.sample(frame).view().empty()); // stop with the active hand clip
    frame.montage = "jett.E.dashN";
    frame.serial++;
    frame.montage_seconds = .1f;
    REQUIRE(clock.sample(frame).count == 1);
    frame.montage_seconds = -1.f;
    CHECK(clock.sample(frame).view().empty()); // invalid/stale montage clock cannot sustain
    frame.montage = {};
    frame.active = false;
    CHECK(clock.sample(frame).view().empty());
}

TEST_CASE("Source ability bindings cannot enable unavailable or unproven particle assets")
{
    using namespace aimval;
    const std::vector<std::string> names{
        "source-ability_hush_concuss_hud", "source-ability_hush_q_notify"};
    nlohmann::json doc = {{"schema", 1}, {"cameraCues", {
        {"source-ability_hush_concuss_hud", source_hush_concuss_receipt},
        {"source-ability_hush_x_equip_hud", source_hush_equip_receipt}}}};
    const auto exact = source_ability_bindings(doc, names);
    CHECK(exact.camera[0]);
    CHECK_FALSE(exact.camera[1]); // source receipt alone is not a baked cue
    CHECK(exact.any());
    doc["cameraCues"]["source-ability_hush_concuss_hud"] = "bad";
    CHECK_FALSE(source_ability_bindings(doc, names).any());
    doc["notifyCues"] = nlohmann::json::array({{
        {"montage", "hush.Q.equip"}, {"asset", "/Game/TestOnly/FixtureParticle"},
        {"cue", "source-ability_hush_q_notify"}, {"receipt", source_hush_equip_receipt},
        {"maxSeconds", .5}, {"follow", true}
    }});
    const auto notify = source_ability_bindings(doc, names);
    REQUIRE(notify.notifies.size() == 1);
    CHECK(notify.notifies[0].asset == "/Game/TestOnly/FixtureParticle");
    doc["notifyCues"][0].erase("follow");
    CHECK_FALSE(source_ability_bindings(doc, names).any());
    doc["notifyCues"] = nlohmann::json::array();
    doc["cameraCues"]["source-ability_jett_x_equip_camera"] = source_jett_receipt;
    const std::vector<std::string> knife_names{"source-ability_jett_x_equip_camera"};
    CHECK_FALSE(source_ability_bindings(doc, knife_names).any()); // exact source timing alone does not establish active equip event
    doc["schema"] = "bad";
    CHECK_FALSE(source_ability_bindings(doc, names).any());
}
