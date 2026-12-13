#include "av/core/json.hpp"
#ifdef AV_TEST_RENDERER
#include "av/render/static_map.hpp"
#endif
#include "av/sim/movement.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <optional>
#include <stdexcept>

int aimval_doctest_main(int argc, char** argv);
int check_duel_drafts_cli(std::string_view mapFilter);
int fix_duel_drafts_cli(std::string_view mapFilter);
int diagnose_scene_file_cli(std::string_view map, const std::filesystem::path& file,
                            const std::filesystem::path& artCollision);
int check_scene_file_cli(std::string_view map, const std::filesystem::path& file, bool strict,
                         const std::filesystem::path& outPath);

namespace {

using namespace av::sim;
using nlohmann::json;
namespace fs = std::filesystem;
const fs::path source = AV_TEST_SOURCE;

constexpr int skipped = 77;
constexpr double positionTolerance = 0.001;
constexpr double angleTolerance = 0.0001;
constexpr double velocityTolerance = 0.001;
constexpr double radiansToDegrees = 180 / std::numbers::pi;

std::optional<fs::path> upstream_dir()
{
    const char* selected = std::getenv("AIMVAL_UPSTREAM");
    const fs::path upstream = selected && *selected ? fs::path(selected)
                                                    : source / ".upstream/open-aim";
    if (!fs::exists(upstream / ".git")) {
        std::cout << "Skipped upstream trace checks. Set AIMVAL_UPSTREAM to the openVaim clone.\n";
        return std::nullopt;
    }
    return upstream;
}

Vec3 read_vec(const json& value)
{
    return {value.at("x").get<double>(), value.at("y").get<double>(), value.at("z").get<double>()};
}

// port: app/site/next/js/CnrSARj_.js (beautified 452-482, 514-552) @f74986c
// port: app/site/next/js/D_iGclxB.js (beautified 302-325) @f74986c
std::vector<Triangle> fixture_blocks(const json& blocks)
{
    std::vector<Triangle> triangles;
    for (const auto& block : blocks) {
        if (!block.at("collidable").get<bool>()) {
            continue;
        }
        const auto shape = block.at("shape").get<std::string>();
        if (shape != "plane" && shape != "box") {
            throw std::runtime_error("Trace fixture block shape is unsupported: " + shape);
        }
        const auto position = read_vec(block.at("position"));
        auto half = read_vec(block.at("size")) / 2.0;
        double centerY = 0;
        if (shape == "plane") {
            half.y = std::max(half.y, 0.025);
            centerY = -half.y;
        }
        const double angle = block.at("rotationY").get<double>();
        const double sine = std::sin(angle);
        const double cosine = std::cos(angle);
        const auto vertex = [&](Vec3 v) -> glm::vec3 {
            return Vec3(position.x + v.x * cosine + v.z * sine, position.y + v.y,
                        position.z - v.x * sine + v.z * cosine);
        };
        const double xmin = -half.x;
        const double xmax = half.x;
        const double ymin = centerY - half.y;
        const double ymax = centerY + half.y;
        const double zmin = -half.z;
        const double zmax = half.z;
        const auto face = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
            const auto first = vertex(a);
            const auto third = vertex(c);
            triangles.push_back({first, vertex(b), third});
            triangles.push_back({first, third, vertex(d)});
        };
        face({xmax,ymin,zmin}, {xmax,ymax,zmin}, {xmax,ymax,zmax}, {xmax,ymin,zmax});
        face({xmin,ymin,zmin}, {xmin,ymin,zmax}, {xmin,ymax,zmax}, {xmin,ymax,zmin});
        face({xmin,ymax,zmin}, {xmin,ymax,zmax}, {xmax,ymax,zmax}, {xmax,ymax,zmin});
        face({xmin,ymin,zmin}, {xmax,ymin,zmin}, {xmax,ymin,zmax}, {xmin,ymin,zmax});
        face({xmin,ymin,zmax}, {xmax,ymin,zmax}, {xmax,ymax,zmax}, {xmin,ymax,zmax});
        face({xmin,ymin,zmin}, {xmin,ymax,zmin}, {xmax,ymax,zmin}, {xmax,ymin,zmin});
    }
    return triangles;
}

struct Fixture {
    CollisionWorld world;
    PlayerState spawn;
    double runSpeed;
};

Fixture fixture(const fs::path& upstream, const fs::path& tape, const MovementRules& rules)
{
    const auto name = tape.stem().string();
    if (!name.starts_with("ascent-")) {
        throw std::runtime_error("Movement trace name must identify an Ascent fixture");
    }
    const bool step = name.starts_with("ascent-step");
    const auto scenario = step ? "ascent-a-retake-pre-aim-easy.json"
                               : "ascent-a-main-attack-pre-aim-easy.json";
    const auto scene = av::read_json(upstream / "scenarios" / scenario);
    const auto& value = scene.at("scene").at("doc");
    const json doc = value.is_string() ? json::parse(value.get<std::string>()) : value;
    const auto& setup = doc.at("playerSpawn");
    PlayerState spawn;
    spawn.position = read_vec(setup.at("position"));
    spawn.view.yaw = setup.at("yaw").get<double>();
    // Same spawn edit used by tools/trace/scenarios.mjs when recording this fixture.
    if (name.starts_with("ascent-wall")) {
        spawn.position.x = -40;
        spawn.position.z = -45.5;
    }
    const auto blocks = fixture_blocks(doc.at("blocks"));
    const auto map = doc.at("environment").at("map").get<std::string>();
    const auto weapon = doc.at("rules").at("weapon").get<std::string>();
    return {CollisionWorld::load_map(upstream / "app/site/aim-maps" / (map + ".collision.json"), blocks,
                                    false),
            spawn, rules.weapon_run_speed(weapon)};
}

struct TraceError {
    std::size_t frame;
    std::string field;
    double actual;
    double expected;
    double error;
    double tolerance;
};

struct Comparison {
    std::optional<TraceError> first;
    json maxima = json::object();

    void check(std::size_t frame, std::string_view field, double actual,
               double expected, double tolerance)
    {
        const double error = std::abs(actual - expected);
        auto& peak = maxima[std::string(field)];
        if (peak.is_null() || peak.get<double>() < error) {
            peak = error;
        }
        if ((!std::isfinite(error) || error > tolerance) && !first) {
            first = TraceError{frame, std::string(field), actual, expected, error, tolerance};
        }
    }

    void vector(std::size_t frame, const std::string& field, Vec3 actual, Vec3 expected,
                double tolerance)
    {
        // Check components for actionable failures and the full displacement against tolerance.
        check(frame, field + ".x", actual.x, expected.x, tolerance);
        check(frame, field + ".y", actual.y, expected.y, tolerance);
        check(frame, field + ".z", actual.z, expected.z, tolerance);
        const Vec3 delta = actual - expected;
        check(frame, field, std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z),
              0, tolerance);
    }
};

void compare(Comparison& result, std::size_t frame, const json& row, const PlayerState& player,
             const MovementPose& pose)
{
    const auto& expected = row.at("player");
    const auto& velocity = expected.at("velocity");
    const auto& camera = row.at("camera");
    result.vector(frame, "player.position", player.position, read_vec(expected.at("position")),
                  positionTolerance);
    result.vector(frame, "camera.position", pose.eye, read_vec(camera.at("position")),
                  positionTolerance);
    result.vector(frame, "player.velocity",
                  player.velocity, {velocity.at("x").get<double>(),
                                    expected.at("verticalVelocity").get<double>(),
                                    velocity.at("y").get<double>()}, velocityTolerance);
    result.check(frame, "player.yawDeg", player.view.yaw * radiansToDegrees,
                 expected.at("yaw").get<double>() * radiansToDegrees, angleTolerance);
    result.check(frame, "player.pitchDeg", player.view.pitch * radiansToDegrees,
                 expected.at("pitch").get<double>() * radiansToDegrees, angleTolerance);
    result.check(frame, "camera.yawDeg", pose.view.yaw * radiansToDegrees,
                 camera.at("yaw").get<double>() * radiansToDegrees, angleTolerance);
    result.check(frame, "camera.pitchDeg", pose.view.pitch * radiansToDegrees,
                 camera.at("pitch").get<double>() * radiansToDegrees, angleTolerance);
    result.check(frame, "player.grounded", player.grounded, expected.at("grounded").get<bool>(), 0);
    result.check(frame, "player.crouchAmount", player.crouchAmount,
                 expected.at("crouchAmount").get<double>(), 1e-8);
    result.check(frame, "player.stationaryTicks", static_cast<double>(player.stationaryTicks),
                 expected.at("stationaryTicks").get<double>(), 0);
}

double benchmark(const Fixture& setup, const MovementRules& rules,
                 const std::vector<MovementInput>& inputs)
{
    using Clock = std::chrono::steady_clock;
    constexpr int repeats = 256;
    const MovementModifiers modifiers{setup.runSpeed};
    const auto start = Clock::now();
    double checksum = 0;
    for (int repeat = 0; repeat < repeats; ++repeat) {
        auto player = setup.spawn;
        for (const auto& input : inputs) {
            rules.step(player, input, setup.world, modifiers);
        }
        checksum += player.position.x;
    }
    const auto end = Clock::now();
    if (!std::isfinite(checksum)) {
        throw std::runtime_error("Nonfinite state during the simulation benchmark");
    }
    return std::chrono::duration<double, std::nano>(end - start).count()
        / (static_cast<double>(inputs.size()) * repeats);
}

int replay_trace(const fs::path& tape, bool timeTicks)
{
    const auto upstream = upstream_dir();
    if (!upstream) {
        return skipped;
    }
    const auto rules = MovementRules::load(source / "data/rulesets/upstream.json");
    const auto loadStart = std::chrono::steady_clock::now();
    const auto setup = fixture(*upstream, tape, rules);
    const auto loadTime = std::chrono::steady_clock::now() - loadStart;
    std::ifstream file(tape, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Cannot open movement trace " + tape.string());
    }

    auto player = setup.spawn;
    const MovementModifiers modifiers{setup.runSpeed};
    std::vector<MovementInput> inputs;
    Comparison result;
    std::string line;
    constexpr double traceSensitivity = 0.4;
    while (std::getline(file, line)) {
        const auto row = json::parse(line);
        const auto frame = inputs.size();
        if (row.at("frame") != frame || row.at("tick") != frame + 1 || row.at("dt") != tick_seconds) {
            throw std::runtime_error("Invalid fixed tick at trace frame " + std::to_string(frame));
        }
        const auto& sample = row.at("input").at("resolved");
        const auto view = rules.mouse_look(player.view, sample.at("mouseDx").get<double>(),
                                           sample.at("mouseDy").get<double>(), traceSensitivity);
        const MovementInput input{sample.at("forward").get<double>(),
                                  sample.at("strafe").get<double>(), view,
                                  sample.at("jump").get<bool>(), sample.at("crouch").get<bool>(),
                                  sample.at("walk").get<bool>()};
        rules.step(player, input, setup.world, modifiers);
        const auto pose = rules.interpolate(player, player, 1);
        compare(result, frame, row, player, pose);
        inputs.push_back(input);
    }
    if (inputs.empty() || !file.eof()) {
        throw std::runtime_error("Could not read movement trace " + tape.string());
    }

    json summary{{"trace", tape.filename().string()}, {"frames", inputs.size()},
                 {"maxErrors", result.maxima}, {"passed", !result.first}};
    if (result.first) {
        const auto& error = *result.first;
        summary["firstDivergence"] = {{"frame", error.frame}, {"field", error.field},
            {"actual", error.actual}, {"expected", error.expected}, {"error", error.error},
            {"tolerance", error.tolerance}};
        std::cerr << std::setprecision(16) << "Frame " << error.frame << ' ' << error.field
                  << " expected " << error.expected << ", got " << error.actual
                  << " (error " << error.error << ", tolerance " << error.tolerance << ")\n";
    }
    if (timeTicks) {
        summary["fixtureLoadMs"] = std::chrono::duration<double, std::milli>(loadTime).count();
        summary["collisionTriangles"] = setup.world.triangle_count();
        summary["meanNsPerPlayerTick"] = benchmark(setup, rules, inputs);
    }
    std::cout << summary.dump() << '\n';
    return result.first ? 1 : 0;
}

int check_maps()
{
    const auto upstream = upstream_dir();
    if (!upstream) {
        return skipped;
    }
    std::size_t maps = 0;
    bool abyss = false;
    for (const auto directory : {"app/site/aim-maps", "base/aim-maps"}) {
        for (const auto& file : fs::directory_iterator(*upstream / directory)) {
            const auto name = file.path().filename().string();
            if (name.ends_with(".collision.json")) {
                const auto start = std::chrono::steady_clock::now();
                const auto world = CollisionWorld::load_map(file.path());
                const auto elapsed = std::chrono::steady_clock::now() - start;
                if (world.triangle_count() == 0) {
                    throw std::runtime_error("No pawn collision in " + name);
                }
                std::cout << name << " " << world.triangle_count() << " triangles, "
                          << std::chrono::duration<double, std::milli>(elapsed).count()
                          << " ms\n";
                abyss |= name == "infinity.collision.json";
                ++maps;
            }
        }
    }
    if (maps != 15 || !abyss) {
        std::cerr << "Expected 15 map collision loads including Abyss, got " << maps << '\n';
        return 1;
    }
    return 0;
}

// Dev aid: aimval_tests --walk-spot <collision.json> <x> <y> <z> <yaw degrees> <ticks> [unfiltered]
// walks a pawn forward from a spot with the real movement rules and prints the feet height per
// tick plus the largest rise over the start height (decor collision checks).
int walk_spot(int argc, char** argv)
{
    const auto rules = MovementRules::load(source / "data/rulesets/upstream.json");
    const bool filtered = !(argc >= 9 && std::string_view(argv[8]) == "unfiltered");
    const auto world = CollisionWorld::load_map(argv[2], {}, filtered);
    PlayerState player;
    player.position = {std::stod(argv[3]), std::stod(argv[4]), std::stod(argv[5])};
    player.view.yaw = std::stod(argv[6]) / radiansToDegrees;
    const int ticks = std::stoi(argv[7]);
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    const MovementInput input{1, 0, player.view, false, false, false};
    double top = player.position.y;
    double low = player.position.y;
    for (int tick = 0; tick < ticks; ++tick) {
        rules.step(player, input, world, modifiers);
        top = std::max(top, player.position.y);
        low = std::min(low, player.position.y);
        std::cout << tick << ' ' << player.position.x << ' ' << player.position.y << ' '
                  << player.position.z << '\n';
    }
    std::cout << "rise " << top - player.position.y << " maxAboveStart "
              << top - std::stod(argv[4]) << " minBelowStart " << std::stod(argv[4]) - low << '\n';
    return 0;
}


// Dev aid: aimval_tests --scan-floor <collision.json> <x0> <z0> <x1> <z1> <step> prints standing
// spots "x y z" (every floor level 1.5 m or more apart) of the filtered pawn world.
int scan_floor(char** argv)
{
    const auto world = CollisionWorld::load_map(argv[2], {}, true);
    double low = 1e9;
    double high = -1e9;
    for (const auto& triangle : world.terrain_triangles()) {
        for (const auto& vertex : triangle) {
            low = std::min<double>(low, vertex.y);
            high = std::max<double>(high, vertex.y);
        }
    }
    const double x0 = std::stod(argv[3]);
    const double z0 = std::stod(argv[4]);
    const double x1 = std::stod(argv[5]);
    const double z1 = std::stod(argv[6]);
    const double step = std::stod(argv[7]);
    for (double x = x0; x <= x1; x += step) {
        for (double z = z0; z <= z1; z += step) {
            double lastFloor = -1e9;
            for (double y = low; y <= high + 1; y += 0.3) {
                const double distance = world.floor_distance({x, y, z}, 0.3, 0.5);
                if (distance >= 0.3) continue;
                const double floorY = y - distance;
                if (floorY - lastFloor < 1.5) continue;
                if (world.overlaps_capsule({x, floorY + 1.0, z}, 0.3, 0.6)) continue;
                lastFloor = floorY;
                std::cout << x << ' ' << floorY + 0.01 << ' ' << z << '\n';
            }
        }
    }
    return 0;
}

// Dev aid: aimval_tests --walk-points <collision.json> <points file> <ticks> [unfiltered] walks a
// pawn forward from every "x y z" point along 4 headings and prints the largest rise and drop.
int walk_points(int argc, char** argv)
{
    const auto rules = MovementRules::load(source / "data/rulesets/upstream.json");
    const bool filtered = !(argc >= 6 && std::string_view(argv[5]) == "unfiltered");
    const auto world = CollisionWorld::load_map(argv[2], {}, filtered);
    const int ticks = std::stoi(argv[4]);
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    std::ifstream points(argv[3]);
    double x = 0;
    double y = 0;
    double z = 0;
    while (points >> x >> y >> z) {
        for (const double heading : {0.0, 90.0, 180.0, 270.0}) {
            PlayerState player;
            player.position = {x, y, z};
            player.view.yaw = heading / radiansToDegrees;
            const MovementInput input{1, 0, player.view, false, false, false};
            double top = y;
            double low = y;
            for (int tick = 0; tick < ticks; ++tick) {
                rules.step(player, input, world, modifiers);
                top = std::max(top, player.position.y);
                low = std::min(low, player.position.y);
            }
            std::cout << x << ' ' << y << ' ' << z << ' ' << heading << ' ' << top - y << ' '
                      << y - low << '\n';
        }
    }
    return 0;
}
}

int main(int argc, char** argv)
{
    try {
        if (argc >= 8 && std::string_view(argv[1]) == "--scan-floor") return scan_floor(argv);
        if (argc >= 5 && std::string_view(argv[1]) == "--walk-points") return walk_points(argc, argv);
        if (argc >= 8 && std::string_view(argv[1]) == "--walk-spot") {
            return walk_spot(argc, argv);
        }
        if (argc >= 2 && std::string_view(argv[1]) == "--trace") {
            if (argc == 3 || (argc == 4 && std::string_view(argv[3]) == "--benchmark")) {
                return replay_trace(argv[2], argc == 4);
            }
            std::cerr << "Usage: aimval_tests --trace <file> [--benchmark]\n";
            return 2;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--check-map-collision") {
            return check_maps();
        }
        if (argc >= 2 && std::string_view(argv[1]) == "--check-drafts") {
            return check_duel_drafts_cli(argc >= 3 ? argv[2] : "");
        }
        if (argc >= 4 && std::string_view(argv[1]) == "--check-scenes") {
            bool strict = false;
            std::filesystem::path out;
            for (int i = 4; i < argc; ++i) {
                if (std::string_view(argv[i]) == "--strict") strict = true;
                else if (std::string_view(argv[i]) == "--out" && i + 1 < argc) out = argv[++i];
            }
            return check_scene_file_cli(argv[2], argv[3], strict, out);
        }
        if (argc == 5 && std::string_view(argv[1]) == "--diagnose-scenes") {
            return diagnose_scene_file_cli(argv[2], argv[3], argv[4]);
        }
#ifdef AV_TEST_RENDERER
        if (argc == 3 && std::string_view(argv[1]) == "--audit-map-overlaps") {
            std::cout << av::audit_map_overlaps(argv[2]);
            return 0;
        }
#endif
        if (argc >= 2 && std::string_view(argv[1]) == "--fix-drafts") {
            return fix_duel_drafts_cli(argc >= 3 ? argv[2] : "");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
    return aimval_doctest_main(argc, argv);
}
