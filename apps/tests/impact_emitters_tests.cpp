// Upstream app/site/next/js/OkAdunfX.js valHeadshotRenderer, openVaim 1.5.1.
#include "../client/impact_emitters.hpp"
#include "sim_drill_fixture.hpp"

#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"

#include <doctest/doctest.h>
#include <glm/geometric.hpp>

#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using aimval::EmitterCurve;
using aimval::EmitterVertex;
using aimval::ImpactEmitters;
using aimval::Vec3;

const fs::path kImpactRoot = av::sim::test::upstream() / "app/site/aim-impact";

nlohmann::json load_blood_json(const char* folder)
{
    return av::read_json(kImpactRoot / folder / "emitters.json");
}

av::MapCamera default_camera(Vec3 eye = {0.0, 1.6, 5.0})
{
    av::MapCamera cam{};
    cam.eye = {static_cast<float>(eye.x), static_cast<float>(eye.y), static_cast<float>(eye.z)};
    cam.yaw = 0.0f;
    cam.pitch = 0.0f;
    cam.fov_16_9 = 103.0f;
    cam.roll = 0.0f;
    return cam;
}

double vec3_len(const float v[3])
{
    return std::sqrt(static_cast<double>(v[0]) * v[0] +
                     static_cast<double>(v[1]) * v[1] +
                     static_cast<double>(v[2]) * v[2]);
}

bool all_vertex_floats_finite(const EmitterVertex& v)
{
    for (float f : v.c) if (!std::isfinite(f)) return false;
    for (float f : v.ax) if (!std::isfinite(f)) return false;
    for (float f : v.ay) if (!std::isfinite(f)) return false;
    for (float f : v.p) if (!std::isfinite(f)) return false;
    for (float f : v.g) if (!std::isfinite(f)) return false;
    for (float f : v.k) if (!std::isfinite(f)) return false;
    for (float f : v.t) if (!std::isfinite(f)) return false;
    for (float f : v.x) if (!std::isfinite(f)) return false;
    return true;
}

} // namespace

TEST_CASE("ImpactEmitters pick and curve interpolate per component")
{
    const auto range_json = nlohmann::json::parse(R"({
        "r": [[1, 2, 3], [4, 5, 6]]
    })");
    const EmitterCurve c = aimval::parse_emitter_curve(range_json);
    const auto p0 = aimval::pick(c, 0.25);
    REQUIRE(p0.has_value());
    REQUIRE(p0->size() == 3);
    CHECK((*p0)[0] == doctest::Approx(1.75f));
    CHECK((*p0)[1] == doctest::Approx(2.75f));
    CHECK((*p0)[2] == doctest::Approx(3.75f));
    CHECK((*p0)[0] != (*p0)[1]);
    CHECK((*p0)[1] != (*p0)[2]);

    std::vector<float> out;
    const auto* cr = aimval::curve(c, 0.5, 0.5, out);
    REQUIRE(cr != nullptr);
    REQUIRE(cr->size() == 3);
    CHECK((*cr)[0] == doctest::Approx(2.5f));
    CHECK((*cr)[1] == doctest::Approx(3.5f));
    CHECK((*cr)[2] == doctest::Approx(4.5f));

    // Also verify end-to-end through ImpactEmitters::spawn + update with a hand-written json.
    const auto doc = nlohmann::json::parse(R"({
        "scaleDist": [[0, 1], [10000, 1]],
        "sizeScale": 1,
        "speed": 1,
        "textures": ["a.png"],
        "emitters": [{
            "tex": 0,
            "mode": "tex",
            "align": "PSA_Rectangle",
            "sub": [1, 1],
            "count": 1,
            "pivot": [0, 0],
            "life": {"c": [1.0]},
            "size": {"r": [[1, 2, 3], [4, 5, 6]]},
            "rot": {"c": [0]}
        }]
    })");
    ImpactEmitters sys(doc, 42);
    const Vec3 point{0.0, 1.6, 0.0};
    const Vec3 cam_pos{0.0, 1.6, 5.0};
    REQUIRE(sys.spawn(point, 100.0, std::nullopt, cam_pos));
    sys.update(100.0, default_camera(cam_pos));
    REQUIRE(sys.vertices().size() == 1);
    const double wx = vec3_len(sys.vertices()[0].ax) / 0.01;
    const double wy = vec3_len(sys.vertices()[0].ay) / 0.01;
    CHECK(wx >= 1.0);
    CHECK(wx <= 4.0);
    CHECK(wy == doctest::Approx(wx + 1.0).epsilon(1e-4));
}

TEST_CASE("ImpactEmitters constant color reaches EmitterVertex k unchanged")
{
    const auto doc = nlohmann::json::parse(R"({
        "scaleDist": [[0, 1], [10000, 1]],
        "sizeScale": 1,
        "speed": 1,
        "textures": ["a.png"],
        "emitters": [{
            "tex": 0,
            "mode": "emit",
            "tint": [0.62, 0.035, 0.04],
            "align": "PSA_Square",
            "sub": [1, 1],
            "count": 1,
            "pivot": [0, 0],
            "life": {"c": [1.0]},
            "size": {"c": [100, 100, 100]},
            "color": {"c": [0.1, 0.2, 0.3]},
            "alpha": {"c": [0.75]}
        }]
    })");
    ImpactEmitters sys(doc, 7);
    const Vec3 point{0.0, 1.6, 0.0};
    const Vec3 cam_pos{0.0, 1.6, 5.0};
    REQUIRE(sys.spawn(point, 10.0, std::nullopt, cam_pos));
    sys.update(10.0, default_camera(cam_pos));
    REQUIRE(sys.vertices().size() == 1);
    const auto& v = sys.vertices()[0];
    CHECK(v.k[0] == doctest::Approx(0.1f));
    CHECK(v.k[1] == doctest::Approx(0.2f));
    CHECK(v.k[2] == doctest::Approx(0.3f));
    CHECK(v.k[3] == doctest::Approx(0.75f));
    CHECK(v.t[0] == doctest::Approx(0.62f));
    CHECK(v.t[1] == doctest::Approx(0.035f));
    CHECK(v.t[2] == doctest::Approx(0.04f));
    CHECK(v.t[3] == doctest::Approx(0.0f));
}

TEST_CASE("ImpactEmitters enforces 160 particle cap across 50 spawns")
{
    ImpactEmitters sys(load_blood_json("val-headshot-blood"), 123);
    const Vec3 point{0.0, 1.6, 0.0};
    const Vec3 cam_pos{0.0, 1.6, 5.0};
    for (int i = 0; i < 50; ++i) {
        REQUIRE(sys.spawn(point, 100.0, std::nullopt, cam_pos));
    }
    CHECK(sys.live() == ImpactEmitters::MAXP);
    sys.update(100.0, default_camera(cam_pos));
    CHECK(sys.live() == ImpactEmitters::MAXP);
    // Advance slightly so droplets (sizeLife[0] == 0) grow past the 1px cull threshold.
    sys.update(105.0, default_camera(cam_pos));
    CHECK(sys.live() == ImpactEmitters::MAXP);
    CHECK(sys.vertices().size() == ImpactEmitters::MAXP);
}

TEST_CASE("ImpactEmitters farther camera produces larger quad axes via scaleDist")
{
    const auto json = load_blood_json("val-headshot-blood");
    const Vec3 point{0.0, 1.6, 0.0};

    ImpactEmitters near_sys(json, 99);
    const Vec3 near_cam{0.0, 1.6, 1.0}; // 100 cm
    REQUIRE(near_sys.spawn(point, 0.0, std::nullopt, near_cam));
    near_sys.update(0.0, default_camera(near_cam));
    REQUIRE(!near_sys.vertices().empty());

    ImpactEmitters far_sys(json, 99);
    const Vec3 far_cam{0.0, 1.6, 50.0}; // 5000 cm
    REQUIRE(far_sys.spawn(point, 0.0, std::nullopt, far_cam));
    far_sys.update(0.0, default_camera(far_cam));
    REQUIRE(!far_sys.vertices().empty());

    double near_max = 0.0;
    for (const auto& v : near_sys.vertices()) {
        near_max = std::max(near_max, std::max(vec3_len(v.ax), vec3_len(v.ay)));
    }
    double far_max = 0.0;
    for (const auto& v : far_sys.vertices()) {
        far_max = std::max(far_max, std::max(vec3_len(v.ax), vec3_len(v.ay)));
    }
    CHECK(far_max > near_max * 1.3);
}

TEST_CASE("ImpactEmitters expires particles far in the future and clears cleanly")
{
    ImpactEmitters sys(load_blood_json("val-headshot-blood"), 5);
    const Vec3 point{0.0, 1.6, 0.0};
    const Vec3 cam_pos{0.0, 1.6, 5.0};
    REQUIRE(sys.spawn(point, 100.0, std::nullopt, cam_pos));
    CHECK(sys.live() > 0);
    sys.update(100.0, default_camera(cam_pos));
    CHECK(!sys.vertices().empty());

    // Clear removes all live particles and vertices.
    sys.clear();
    CHECK(sys.live() == 0);
    CHECK(sys.vertices().empty());

    // Respawn and advance far in the future -> all particles expire.
    REQUIRE(sys.spawn(point, 100.0, std::nullopt, cam_pos));
    CHECK(sys.live() > 0);
    sys.update(100000.0, default_camera(cam_pos));
    CHECK(sys.live() == 0);
    CHECK(sys.vertices().empty());
}

TEST_CASE("ImpactEmitters skips tex >= 8 and maps mode strings accurately")
{
    const auto doc = nlohmann::json::parse(R"({
        "scaleDist": [[0, 1], [10000, 1]],
        "sizeScale": 1,
        "speed": 1,
        "textures": ["0", "1", "2", "3", "4", "5", "6", "7", "8"],
        "emitters": [
            {"tex": 8, "mode": "tex", "count": 2, "life": {"c": [1]}, "size": {"c": [50, 50, 50]}},
            {"tex": 0, "mode": "add", "count": 1, "life": {"c": [1]}, "size": {"c": [50, 50, 50]}},
            {"tex": 1, "mode": "dark", "count": 1, "life": {"c": [1]}, "size": {"c": [50, 50, 50]}},
            {"tex": 2, "mode": "tex", "count": 1, "life": {"c": [1]}, "size": {"c": [50, 50, 50]}}
        ]
    })");
    ImpactEmitters sys(doc, 1);
    CHECK(sys.textures().size() == 8);
    const Vec3 point{0.0, 1.6, 0.0};
    const Vec3 cam_pos{0.0, 1.6, 5.0};
    REQUIRE(sys.spawn(point, 0.0, std::nullopt, cam_pos));
    CHECK(sys.live() == 3);
    sys.update(0.0, default_camera(cam_pos));
    REQUIRE(sys.vertices().size() == 3);
    CHECK(sys.vertices()[0].t[3] == doctest::Approx(1.0f));
    CHECK(sys.vertices()[1].t[3] == doctest::Approx(2.0f));
    CHECK(sys.vertices()[2].t[3] == doctest::Approx(3.0f));
}

TEST_CASE("ImpactEmitters produces finite floats for all three upstream blood files")
{
    for (const char* folder : {"val-headshot-blood", "val-bodyshot-blood", "val-legshot-blood"}) {
        ImpactEmitters sys(load_blood_json(folder), 2026);
        CHECK(!sys.textures().empty());
        const Vec3 point{1.0, 1.6, -2.0};
        const Vec3 cam_pos{1.0, 1.6, 3.0};
        const Vec3 dir{0.0, 0.0, 1.0};
        REQUIRE(sys.spawn(point, 10.0, dir, cam_pos));
        CHECK(sys.live() > 0);
        const auto cam = default_camera(cam_pos);
        for (int step = 0; step < 30; ++step) {
            sys.update(10.0 + step * 2.0, cam);
            for (const auto& v : sys.vertices()) {
                CHECK(all_vertex_floats_finite(v));
            }
        }
    }
}

TEST_CASE("Blood follows an actor only for local emitters in the upstream body set")
{
    const auto layers = av::FileLayers::from_content(AV_TEST_SOURCE_ROOT);
    const auto file = layers.resolve("aim-impact/val-bodyshot-blood/emitters.json");
    if (!file) {
        MESSAGE("Needs the openVaim aim-impact emitters (AIMVAL_UPSTREAM)");
        return;
    }
    const auto data = av::read_json(*file);
    const auto camera = default_camera();
    constexpr double tick_step = 128.0 / 60.0;

    const auto centre = [](const ImpactEmitters& emitters, float texture) {
        Vec3 sum{};
        int count = 0;
        for (const auto& v : emitters.vertices()) {
            if (v.x[1] != texture) continue;
            sum += Vec3(v.c[0], v.c[1], v.c[2]);
            ++count;
        }
        REQUIRE(count > 0);
        return sum / double(count);
    };

    const Vec3 hit{0.0, 1.2, 0.0};
    constexpr auto directory = "aim-impact/val-bodyshot-blood";
    ImpactEmitters fixed(data, 7, directory), attached(data, 7, directory);
    const auto key = aimval::blood_anchor_key(3, av::sim::HitZone::body);
    REQUIRE(key != 0);
    REQUIRE(fixed.spawn(hit, 0, Vec3{0, 0, -1}, {0.0, 1.6, 5.0}));
    REQUIRE(attached.spawn(hit, 0, Vec3{0, 0, -1}, {0.0, 1.6, 5.0}, key));

    // The actor strafes 3 m along +X over 6 frames, with the body origin tracking it.
    Vec3 origin{0.0, 1.2, 0.0};
    double tick = 0;
    for (int frame = 0; frame < 6; ++frame) {
        tick += tick_step;
        const Vec3 next{origin.x + 0.5, origin.y, origin.z};
        attached.follow(key, origin, next, 0.0);
        origin = next;
        fixed.update(tick, camera);
        attached.update(tick, camera);
    }
    CHECK(glm::length(centre(attached, 0) - centre(fixed, 0)) < .001);
    CHECK(glm::length(centre(attached, 1) - centre(fixed, 1) - Vec3{3, 0, 0}) < .001);
}

TEST_CASE("ImpactEmitters move and rotate existing local blood before a new hit")
{
    const auto data = nlohmann::json::parse(R"({"emitters":[
        {"tex":0,"local":true,"loc":{"c":[0,100,0]},"vel":{"c":[0,100,0]}},
        {"tex":1,"local":false,"loc":{"c":[0,100,0]},"vel":{"c":[0,100,0]}}
    ]})");
    ImpactEmitters blood(data, 7);
    const Vec3 origin{0, 1, 0}, next{2, 1, 0}, direction{0, 0, -1}, eye{0, 1.6, 5};
    const auto camera = default_camera(eye);
    const auto key = aimval::blood_anchor_key(3, av::sim::HitZone::body);
    REQUIRE(blood.spawn(origin, 0, direction, eye, key));
    REQUIRE(blood.spawn(origin, 0, direction, eye));
    blood.update(0, camera);
    blood.follow(key, origin, next, std::numbers::pi / 2);
    constexpr double tick = 128.0 / 16.0;
    REQUIRE(blood.spawn(next, tick, direction, eye, key));
    blood.update(tick, camera);

    const auto& v = blood.vertices();
    REQUIRE(v.size() == 6);
    CHECK(v[0].c[0] == doctest::Approx(2));
    CHECK(v[0].c[2] == doctest::Approx(-1.0625));
    for (std::size_t i = 1; i < 4; ++i) {
        CHECK(v[i].c[0] == doctest::Approx(1.0625));
        CHECK(v[i].c[2] == doctest::Approx(0));
    }
    CHECK(v[4].c[0] == doctest::Approx(3));
    CHECK(v[4].c[2] == doctest::Approx(0));
}

TEST_CASE("Blood emitter delays use source time and defer motion until birth")
{
    const auto data = nlohmann::json::parse(R"({"speed":2,"emitters":[
        {"delay":0.125,"vel":{"c":[0,100,0]}}
    ]})");
    const auto camera = default_camera();
    ImpactEmitters blood(data, 7);
    REQUIRE(blood.spawn({0, 1, 0}, 0, Vec3{0, 0, -1}, {0, 1.6, 5}));
    blood.update(7, camera);
    CHECK(blood.vertices().empty());
    blood.update(8, camera);
    REQUIRE(blood.vertices().size() == 1);
    CHECK(blood.vertices()[0].c[0] == doctest::Approx(0));

    blood.clear();
    REQUIRE(blood.spawn({0, 1, 0}, 8, Vec3{0, 0, -1}, {0, 1.6, 5}));
    blood.update(12, camera);
    CHECK(blood.vertices().empty());
    blood.update(17, camera);
    REQUIRE(blood.vertices().size() == 1);
    CHECK(blood.vertices()[0].c[0] == doctest::Approx(2.0 / 128.0));
}

TEST_CASE("Blood legacy birth delays apply only to named emitter sets and allow explicit zero")
{
    struct Burst { const char* set; int texture; double delay; };
    constexpr Burst bursts[]{
        {"val-headshot-blood", 1, .1}, {"val-headshot-blood", 4, .01},
        {"val-bodyshot-blood", 0, .05}, {"val-legshot-blood", 0, .05},
        {"val-legshot-blood", 1, .04}, {"val-legshot-blood", 2, .04},
    };
    const auto camera = default_camera();
    for (const auto& [set, texture, delay] : bursts) {
        CAPTURE(set);
        CAPTURE(texture);
        auto data = load_blood_json(set);
        auto& emitters = data.at("emitters");
        std::erase_if(emitters.get_ref<nlohmann::json::array_t&>(), [&](const auto& e) {
            return e.at("tex") != texture;
        });
        REQUIRE(emitters.size() == 1);
        emitters[0].erase("sizeLife");
        emitters[0].erase("size");
        const auto directory = std::string("aim-impact/") + set;
        ImpactEmitters legacy(data, 7, directory), unrelated(data, 7, "aim-impact/val-headshot");
        emitters[0]["delay"] = 0;
        ImpactEmitters explicit_zero(data, 7, directory);
        for (auto* effect : {&legacy, &unrelated, &explicit_zero}) {
            REQUIRE(effect->spawn({0, 1, 0}, 0, Vec3{0, 0, -1}, {0, 1.6, 5}));
            effect->update(0, camera);
        }
        CHECK(legacy.vertices().empty());
        CHECK_FALSE(unrelated.vertices().empty());
        CHECK_FALSE(explicit_zero.vertices().empty());
        const double birth = aimval::seconds_to_impact_tick(delay / data.at("speed").get<double>());
        legacy.update(birth - .001, camera);
        CHECK(legacy.vertices().empty());
        legacy.update(birth, camera);
        CHECK_FALSE(legacy.vertices().empty());
    }
}

TEST_CASE("Blood anchor pose averages each zone and keys per actor and zone")
{
    using av::sim::HitShape;
    using av::sim::HitShapeKind;
    using av::sim::HitZone;
    const std::array shapes{
        HitShape{HitShapeKind::sphere, HitZone::head, {0, 2, 0}},
        HitShape{HitShapeKind::sphere, HitZone::head, {0, 1.8, 0}},
        HitShape{HitShapeKind::sphere, HitZone::body, {0, 1.2, 0}},
        HitShape{HitShapeKind::sphere, HitZone::legs, {0, 0.4, 0}},
    };
    const auto pose = aimval::blood_anchor_pose(5, 1.5, shapes);
    CHECK(pose.actor == 5);
    CHECK(pose.zone[0].y == doctest::Approx(1.9));
    CHECK(pose.zone[1].y == doctest::Approx(1.2));
    CHECK(pose.zone[2].y == doctest::Approx(0.4));
    CHECK(aimval::blood_anchor_key(0, HitZone::head) == 0);
    CHECK(aimval::blood_anchor_key(5, HitZone::head) != aimval::blood_anchor_key(5, HitZone::body));
    CHECK(aimval::blood_anchor_key(5, HitZone::head) != aimval::blood_anchor_key(6, HitZone::head));
}
