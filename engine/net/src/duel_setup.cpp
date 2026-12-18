#include "av/net/duels.hpp"

#include "av/core/json.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cctype>
#include <cmath>
#include <deque>
#include <numbers>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace av::net {
namespace {

using Json = nlohmann::json;

double number(const Json& value, double min, double max)
{
    const auto n = value.get<double>();
    if (!std::isfinite(n) || n < min || n > max) {
        throw std::runtime_error("Duel value is outside its supported range");
    }
    return n;
}

Tick time_ticks(const Json& value, double minimum)
{
    return static_cast<Tick>(std::ceil(number(value, minimum, 500) * tickRate));
}

const std::filesystem::path& require_ruleset_file(const std::filesystem::path& path)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        throw RulesetMissing(path);
    }
    return path;
}

const std::filesystem::path& require_ruleset_dir(const std::filesystem::path& root)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
        throw RulesetMissing(root);
    }
    return root;
}

sim::Vec3 position(const Json& value)
{
    if (!value.is_array() || value.size() != 3) {
        throw std::runtime_error("Expected a duel spawn coordinate");
    }
    return {number(value[0], -10000, 10000), number(value[1], -10000, 10000),
            number(value[2], -10000, 10000)};
}

DuelSide read_spawn(const Json& spawn)
{
    const auto& area = spawn.at("area");
    const auto& yaw = spawn.at("yaw");
    DuelSide side{position(area.at(0)), position(area.at(1)),
                  number(yaw.at(0), -2 * std::numbers::pi, 2 * std::numbers::pi),
                  number(yaw.at(1), -2 * std::numbers::pi, 2 * std::numbers::pi), {}};
    if (side.low.x > side.high.x || side.low.y > side.high.y || side.low.z > side.high.z
        || side.yawLow > side.yawHigh) {
        throw std::runtime_error("Reversed duel spawn range");
    }
    side.peek = (side.low + side.high) * 0.5;
    return side;
}

DuelSide read_side(const Json& value)
{
    auto side = read_spawn(value.at("spawn"));
    if (!value.contains("alts")) return side;
    const auto& alts = value.at("alts");
    if (!alts.is_array() || alts.size() > maxDuelSpawnAlts) {
        throw std::runtime_error("A side holds at most " + std::to_string(maxDuelSpawnAlts)
                                 + " extra spawns");
    }
    for (const auto& alt : alts) side.alts.push_back(read_spawn(alt));
    return side;
}

std::vector<DuelSmoke> read_smokes(const Json& entry)
{
    std::vector<DuelSmoke> smokes;
    if (!entry.contains("smokes")) return smokes;
    const auto& list = entry.at("smokes");
    if (!list.is_array() || list.size() > maxSceneSmokes) {
        throw std::runtime_error("A scene holds at most " + std::to_string(maxSceneSmokes)
                                 + " smokes");
    }
    for (const auto& item : list) {
        if (!item.is_object() || !item.contains("agent") || !item.at("agent").is_string()) {
            throw std::runtime_error("Invalid smoke");
        }
        const auto& agent = item.at("agent").get_ref<const std::string&>();
        const auto index = smoke_agent_index(agent);
        if (!index) throw std::runtime_error("Unknown smoke agent " + agent.substr(0, 24));
        smokes.push_back({*index,
            {number(item.at("x"), -10000, 10000), number(item.at("y"), -10000, 10000),
             number(item.at("z"), -10000, 10000)},
            number(item.value("delay", Json(0)), 0, maxSmokeDelay)});
    }
    return smokes;
}

DuelSetup read_setup(const Json& entry)
{
    auto id = entry.at("id").get<std::string>();
    if (id.empty() || id.size() > maxDuelSceneId) throw std::runtime_error("Invalid scene ID");
    const auto& sides = entry.at("sides");
    std::optional<bool> player_attacker;
    if (entry.contains("playerSide")) {
        const auto& side = entry.at("playerSide").get_ref<const std::string&>();
        if (side == "attacker") player_attacker = true;
        else if (side == "defender") player_attacker = false;
        else throw std::runtime_error("Invalid playerSide");
    }
    return {std::move(id), {read_side(sides.at("attacker")), read_side(sides.at("defender"))},
            time_ticks(entry.at("freezeSeconds"), 0),
            time_ticks(entry.at("timeLimit"), 1.0 / tickRate),
            number(entry.value("weight", Json(1)), 0.000001, 1e6), player_attacker,
            read_smokes(entry)};
}

const Json& scene_entries(const Json& doc, std::string_view map)
{
    const auto& entries = doc.at("setups");
    if (doc.at("map").get_ref<const std::string&>() != map
        || !entries.is_array() || entries.size() > 65535) {
        throw std::runtime_error("Invalid duel setup file");
    }
    return entries;
}

// How far an authored spawn height may move to meet a walkable floor. Any floor farther away
// is another level (often the ground plane under the whole map), so the scene is rejected and
// the editor must fix it.
constexpr double maxFloorSnap = 0.75;

enum class SpawnFault { none, noFloor, floorHeight, wall, killVolume, headroom };

struct SpawnCheck {
    SpawnFault fault = SpawnFault::none;
    double error = 0;
    // Signed height of the nearest walkable floor under the area centre, if any is in reach.
    std::optional<double> nearestFloor;
};

// Art solids over the standing capsule (a ceiling or a wall mesh the pawn collision lacks).
bool blocked_overhead(const sim::ProjectileWorld* art, const sim::Capsule& capsule,
                      sim::Vec3 feet)
{
    constexpr double clearFromFeet = 0.3;
    const double height = 2 * capsule.halfHeight;
    return art && art->raycast_solid(feet + sim::Vec3(0, clearFromFeet, 0), {0, 1, 0},
                                     height - clearFromFeet).has_value();
}

SpawnCheck check_spawns(DuelSide& side, const sim::CollisionWorld& collision,
                        const sim::Capsule& capsule, const sim::ProjectileWorld* art)
{
    const sim::Vec3 lift(0, capsule.halfHeight, 0);
    const sim::Vec3 nudge(0, 0.45, 0);
    const auto center = (side.low + side.high) * 0.5;
    const auto positions = [&](int axis) {
        return std::array{side.low[axis], center[axis], side.high[axis]};
    };
    SpawnCheck result;
    side.checkedSpawns.clear();
    for (const auto x : positions(0)) {
        for (const auto y : positions(1)) {
            for (const auto z : positions(2)) {
                const sim::Vec3 feet{x, y, z};
                auto landed = collision.move(feet + lift, {}, capsule, true);
                const auto natural = landed;
                auto stand = landed.center - lift;
                bool ok = landed.grounded && !landed.hitWall
                    && std::abs(stand.y - feet.y) <= 0.16;
                if (!ok) {
                    // Nudge spawns slightly upward like VALORANT placement before failing.
                    landed = collision.move(feet + lift + nudge, {}, capsule, true);
                    stand = landed.center - lift;
                    ok = landed.grounded && !landed.hitWall
                        && std::abs(stand.y - feet.y) <= 0.50;
                }
                bool overhead = false;
                bool crowded = false;
                if (ok && collision.overlaps_capsule(landed.center + sim::Vec3(0, 0.01, 0),
                        capsule.radius - 0.01, capsule.halfHeight - capsule.radius)) {
                    ok = false;
                    crowded = true;
                }
                if (ok && blocked_overhead(art, capsule, stand)) {
                    ok = false;
                    overhead = true;
                }
                if (!ok || collision.in_kill_volume(feet) || collision.in_kill_volume(stand)) {
                    if (result.fault == SpawnFault::none) {
                        result.error = stand.y - feet.y;
                        if (collision.in_kill_volume(feet) || collision.in_kill_volume(stand))
                            result.fault = SpawnFault::killVolume;
                        else if (overhead) result.fault = SpawnFault::headroom;
                        else if (crowded) result.fault = SpawnFault::wall;
                        else if (!natural.grounded) result.fault = SpawnFault::noFloor;
                        else if (natural.hitWall || landed.hitWall) result.fault = SpawnFault::wall;
                        else result.fault = SpawnFault::floorHeight;
                    }
                    side.checkedSpawns.clear();
                    return result;
                }
                if (std::ranges::find(side.checkedSpawns, stand) == side.checkedSpawns.end())
                    side.checkedSpawns.push_back(stand);
            }
        }
    }
    return result;
}

// Walkable floor heights in [low, high] under one column, from the top down.
void floors_in_band(const sim::CollisionWorld& collision, const sim::Capsule& capsule,
                    double x, double z, double low, double high, std::vector<double>& floors)
{
    constexpr double step = 0.05;
    const double reach = high - low + 0.5;
    double top = high + 0.1;
    for (int found = 0; found < 8; ++found) {
        const double hit = collision.floor_distance({x, top, z}, reach, capsule.walkableNormal);
        if (hit >= reach) return;
        const double floor = top - hit;
        if (floor < low) return;
        if (floor <= high && std::ranges::none_of(floors, [&](double known) {
                return std::abs(known - floor) < 0.01;
            })) {
            floors.push_back(floor);
        }
        top = floor - step;
    }
}

// Keeps the authored spawn centre and yaw. The height moves at most maxFloorSnap, to the walkable
// floor nearest the authored height. The area shrinks toward its centre only as far as the floor,
// walls, headroom and kill volumes demand.
SpawnCheck settle_spawn(DuelSide& side, const sim::CollisionWorld& collision,
                        const sim::Capsule& capsule, const sim::ProjectileWorld* art)
{
    auto first = check_spawns(side, collision, capsule, art);
    const DuelSide authored = side;
    const auto center = (authored.low + authored.high) * 0.5;
    {
        std::vector<double> reachable;
        floors_in_band(collision, capsule, center.x, center.z, center.y - 4.5, center.y + 4.5,
                       reachable);
        for (const double floor : reachable) {
            if (!first.nearestFloor
                || std::abs(floor - center.y) < std::abs(*first.nearestFloor)) {
                first.nearestFloor = floor - center.y;
            }
        }
    }
    if (first.fault == SpawnFault::none) return first;
    for (const double scale : {1.0, 0.75, 0.5, 0.25, 0.0}) {
        DuelSide shrunk = authored;
        for (const int axis : {0, 2}) {
            shrunk.low[axis] = center[axis] + (authored.low[axis] - center[axis]) * scale;
            shrunk.high[axis] = center[axis] + (authored.high[axis] - center[axis]) * scale;
        }
        std::vector<double> floors;
        const auto add = [&](double x, double z) {
            floors_in_band(collision, capsule, x, z, center.y - maxFloorSnap,
                           center.y + maxFloorSnap, floors);
        };
        add(center.x, center.z);
        for (const double x : {shrunk.low.x, shrunk.high.x}) {
            for (const double z : {shrunk.low.z, shrunk.high.z}) add(x, z);
        }
        std::ranges::sort(floors, [&](double a, double b) {
            return std::abs(a - center.y) < std::abs(b - center.y);
        });
        for (const double y : floors) {
            DuelSide trial = shrunk;
            trial.low.y = trial.high.y = y;
            trial.peek = (trial.low + trial.high) * 0.5;
            if (check_spawns(trial, collision, capsule, art).fault == SpawnFault::none) {
                side = std::move(trial);
                return {};
            }
        }
    }
    side = authored;
    check_spawns(side, collision, capsule, art);
    return first;
}

std::string describe_fault(const SpawnCheck& check)
{
    const auto meters = [](double value) {
        std::array<char, 24> text;
        std::snprintf(text.data(), text.size(), "%.2f m", std::abs(value));
        return std::string(text.data());
    };
    switch (check.fault) {
    case SpawnFault::noFloor:
    case SpawnFault::floorHeight: {
        std::string text = "has no floor within " + meters(maxFloorSnap) + " of its height";
        if (check.nearestFloor) {
            text += " (nearest floor " + meters(*check.nearestFloor)
                + (*check.nearestFloor < 0 ? " below)" : " above)");
        }
        return text;
    }
    case SpawnFault::wall: return "touches a wall";
    case SpawnFault::killVolume: return "is inside a kill volume";
    case SpawnFault::headroom: return "has a ceiling or solid mesh over its head";
    case SpawnFault::none: break;
    }
    return "is valid";
}

DuelSceneList validate_duel_entries(const nlohmann::json& doc, std::string_view map,
    const sim::CollisionWorld& collision, const sim::ProjectileWorld* art,
    const sim::MovementRules& rules,
    const std::function<void(std::string_view, std::string_view)>& invalid,
    bool snapToFloor = true)
{
    DuelSceneList list;
    if (doc.contains("revision")) {
        const auto& revision = doc.at("revision");
        if (!revision.is_number_unsigned()) throw std::runtime_error("Invalid scene revision");
        list.revision = revision.get<std::uint64_t>();
    }
    std::set<std::string> ids;
    const auto& capsule = rules.capsule();
    for (const auto& entry : scene_entries(doc, map)) {
        std::string id = "<missing ID>";
        try {
            if (entry.is_object() && entry.contains("id") && entry.at("id").is_string())
                id = entry.at("id").get<std::string>();
            auto setup = read_setup(entry);
            auto& [a, b] = setup.sides;
            const auto faultA = snapToFloor ? settle_spawn(a, collision, capsule, art)
                                            : check_spawns(a, collision, capsule, art);
            const auto faultB = snapToFloor ? settle_spawn(b, collision, capsule, art)
                                            : check_spawns(b, collision, capsule, art);
            if (faultA.fault != SpawnFault::none || faultB.fault != SpawnFault::none) {
                std::string reason = "Spawn rejected:";
                if (faultA.fault != SpawnFault::none)
                    reason += " attacker " + describe_fault(faultA) + ";";
                if (faultB.fault != SpawnFault::none)
                    reason += " defender " + describe_fault(faultB) + ";";
                reason.pop_back();
                throw std::runtime_error(reason);
            }
            const auto overlap = [&](const DuelSide& x, const DuelSide& y) {
                for (const auto& first : x.checkedSpawns) {
                    for (const auto& second : y.checkedSpawns) {
                        const auto delta = first - second;
                        const auto vertical = std::max(0.0, std::abs(delta.y)
                            - 2 * (capsule.halfHeight - capsule.radius));
                        if (std::hypot(delta.x, delta.z, vertical) < 2 * capsule.radius) return true;
                    }
                }
                return false;
            };
            if (overlap(a, b)) throw std::runtime_error("Spawn capsules can overlap");
            // A bad extra spawn is dropped and reported, so the scene stays in rotation.
            const auto vet = [&](DuelSide& side, const DuelSide& other, std::size_t slot) {
                std::vector<DuelSide> kept;
                for (auto& alt : side.alts) {
                    const auto fault = snapToFloor ? settle_spawn(alt, collision, capsule, art)
                                                   : check_spawns(alt, collision, capsule, art);
                    std::string reason;
                    if (fault.fault != SpawnFault::none) reason = describe_fault(fault);
                    else if (overlap(alt, other)) reason = "overlaps the opposing spawn";
                    else if (std::ranges::any_of(setup.sides[1 - slot].alts, [&](const DuelSide& o) {
                                 return !o.checkedSpawns.empty() && overlap(alt, o);
                             })) reason = "overlaps an opposing extra spawn";
                    if (reason.empty()) kept.push_back(std::move(alt));
                    else invalid(id, "Dropped extra spawn that " + reason);
                }
                side.alts = std::move(kept);
            };
            vet(a, b, 0);
            vet(b, a, 1);
            for (const auto& smoke : setup.smokes) {
                // A smoke centre must sit over walkable ground within the map and outside kill volumes.
                constexpr double reach = 6;
                const bool floor = collision.floor_distance(smoke.position, reach,
                                                            capsule.walkableNormal) < reach;
                if (!floor || collision.in_kill_volume(smoke.position)) {
                    throw std::runtime_error(std::string("Smoke ") + std::string(
                        smokeAgents[smoke.agent]) + " is outside the map");
                }
            }
            if (!ids.insert(setup.id).second) throw std::runtime_error("Duplicate scene ID");
            list.scenes.push_back(std::move(setup));
        } catch (const std::exception& error) {
            invalid(id, error.what());
        }
    }
    return list;
}

} // namespace

bool DuelSceneLists::publish(std::shared_ptr<const DuelSceneList> next)
{
    if (!next || next->scenes.empty() || (latest_ && next->revision <= latest_->revision))
        return false;
    latest_ = std::move(next);
    return true;
}

DuelRules::DuelRules(const std::filesystem::path& root)
    : weapons(sim::WeaponRules::load(
          require_ruleset_file(require_ruleset_dir(root) / "upstream-weapons.json"),
          require_ruleset_file(root / "upstream.json"))),
      abilities(sim::AbilityRules::load(read_json(root / "upstream.json"))),
      bodies(sim::DrillBodies::load(require_ruleset_file(root / "upstream-drills.json"))),
      loadout(PlayerLoadoutRules::load(require_ruleset_file(root / "player-loadout.json")))
{
    const auto combat = read_json(root / "upstream-drills.json").at("combat");
    const auto armorData = combat.at("armor").at("heavy");
    health = number(combat.at("playerHealth"), 1, 500);
    for (const auto& [kind, values] : combat.at("armor").items()) {
        armorKinds[kind] = {number(values.at(0), 0, 500), number(values.at(1), 0, 1),
                            number(values.at(2), 0, 500)};
    }
    armor = number(armorData.at(0), 0, 500);
    absorption = number(armorData.at(1), 0, 1);
    const auto duel = read_json(require_ruleset_file(root / "duels.json"));
    if (duel.contains("loadouts")) {
        for (const auto& tier : duel.at("loadouts")) {
            const double points = number(tier.at("armor"), 0, 500);
            auto name = tier.at("name").get<std::string>();
            std::ranges::transform(name, name.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            auto& weaponsInTier = loadoutTiers["random-" + name];
            for (const auto& weapon : tier.at("weapons")) {
                const auto id = weapon.get<std::string>();
                weaponsInTier.push_back(id);
                if (!loadoutArmor.emplace(id, points).second) {
                    throw std::runtime_error("Duplicate duel loadout weapon");
                }
            }
        }
    }
    loadoutArmor.try_emplace("vandal", armor);
    resultTicks = time_ticks(duel.at("resultSeconds"), 1.0 / tickRate);
    smokes = SmokeTable::load(root / "smokes.json");
    if (duel.contains("sceneLimit")) {
        const auto& limit = duel.at("sceneLimit");
        if (!limit.is_number_integer()) throw std::runtime_error("Duel sceneLimit must be an integer");
        sceneLimit = static_cast<std::uint16_t>(number(limit, 0, 10000));
    }
}

std::vector<DuelSetup> load_duel_setups(const std::filesystem::path& folder,
                                        std::string_view map, bool drafts)
{
    if (map.empty() || !std::ranges::all_of(map, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        })) {
        throw std::runtime_error("Invalid duel map name");
    }
    auto path = folder / (std::string(map) + ".json");
    if (!std::filesystem::exists(path) && drafts) {
        path = folder / (std::string(map) + ".draft.json");
    }
    if (!std::filesystem::exists(path)) return {};

    return parse_duel_setups(read_json(path), map);
}

std::vector<DuelSetup> parse_duel_setups(const nlohmann::json& doc, std::string_view map)
{
    std::vector<DuelSetup> setups;
    std::set<std::string> ids;
    for (const auto& entry : scene_entries(doc, map)) {
        auto setup = read_setup(entry);
        if (!ids.insert(setup.id).second) throw std::runtime_error("Duplicate duel setup ID");
        setups.push_back(std::move(setup));
    }
    return setups;
}

DuelSceneList validate_duel_list(const nlohmann::json& doc, std::string_view map,
    const MovementMap& movement, const sim::MovementRules& rules,
    const std::function<void(std::string_view, std::string_view)>& invalid, bool snapToFloor)
{
    const auto* art = movement.projectiles.triangle_count() > 0 ? &movement.projectiles : nullptr;
    auto list = validate_duel_entries(doc, map, movement.collision, art, rules, invalid,
                                      snapToFloor);
    find_duel_peeks(list.scenes, movement, rules);
    return list;
}

void validate_duel_spawns(const nlohmann::json& doc, std::string_view map,
    const sim::CollisionWorld& collision, const sim::MovementRules& rules,
    const std::function<void(std::string_view, std::string_view)>& invalid)
{
    (void)validate_duel_entries(doc, map, collision, nullptr, rules, invalid);
}

std::shared_ptr<DuelSceneLists> load_duel_scene_lists(
    const std::filesystem::path& folder, std::string_view map, bool drafts,
    const MovementMap& movement, const sim::MovementRules& rules,
    const std::function<void(std::string_view, std::string_view)>& invalid,
    const std::function<void(std::string_view)>& failed)
{
    auto lists = std::make_shared<DuelSceneLists>();
    const auto local = folder / (std::string(map) + ".json");
    const auto draft = folder / (std::string(map) + ".draft.json");
    const auto cache = folder / (std::string(map) + ".cache.json");
    for (const auto& file : {std::filesystem::exists(local) || !drafts ? local : draft, cache}) {
        try {
            if (std::filesystem::exists(file)) {
                lists->publish(std::make_shared<DuelSceneList>(
                    validate_duel_list(read_json(file), map, movement, rules, invalid)));
            }
        } catch (const std::exception& error) {
            if (failed) failed(error.what());
        }
    }
    return lists;
}

bool duel_visible(const sim::ProjectileWorld& world, sim::Vec3 a, sim::Vec3 b, std::uint32_t* blocker)
{
    const auto delta = b - a;
    const auto distance = glm::length(delta);
    return distance == 0 || !world.opaque_crossing(a, delta / distance, distance, blocker);
}

std::vector<SmokeInstance> smoke_instances(std::span<const DuelSmokeState> wire)
{
    std::vector<SmokeInstance> result;
    for (const auto& smoke : wire) {
        result.push_back({smoke.agent,
            {smoke.position[0] / 1000.0, smoke.position[1] / 1000.0, smoke.position[2] / 1000.0},
            smoke.form});
    }
    return result;
}

std::vector<SmokeSphere> snapshot_smokes(const std::optional<DuelState>& duel,
                                         const SmokeTable& table, Tick now)
{
    if (!duel || duel->smokes.empty()) return {};
    return active_smokes(smoke_instances(duel->smokes), table, now);
}

bool duel_can_see(const sim::ProjectileWorld* world,
                  const sim::MovementRules& rules,
                  const sim::PlayerState& viewer,
                  const sim::PlayerState& target,
                  const SightConfig& config,
                  std::span<const SmokeSphere> smokes,
                  SightBlockers* blockers)
{
    const auto viewerEye = rules.interpolate(viewer, viewer, 1).eye;
    const auto targetHead = rules.interpolate(target, target, 1).eye;
    const auto targetFeet = target.position + sim::Vec3(0.0, 0.1, 0.0);
    const auto targetChest = (targetFeet + targetHead) * 0.5;
    const double cosPitch = std::cos(viewer.view.pitch);
    const sim::Vec3 forward{
        -std::sin(viewer.view.yaw) * cosPitch,
        std::sin(viewer.view.pitch),
        -std::cos(viewer.view.yaw) * cosPitch};
    const double cosHalfAngle = std::cos(config.coneHalfAngleRadians);
    const std::array points{targetHead, targetChest, targetFeet};
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto& point = points[i];
        const auto delta = point - viewerEye;
        const double distance = glm::length(delta);
        if (distance == 0) return true;
        if (distance > config.maxRangeMeters) continue;
        if (glm::dot(delta / distance, forward) < cosHalfAngle) continue;
        if (!smokes.empty() && smoke_occludes(smokes, viewerEye, point)) continue;
        if (!world || duel_visible(*world, viewerEye, point, blockers ? &(*blockers)[i] : nullptr))
            return true;
    }
    return false;
}

void find_duel_peeks(std::span<DuelSetup> setups, const MovementMap& map,
                     const sim::MovementRules& rules)
{
    const auto& capsule = rules.capsule();
    const sim::Vec3 lift(0, capsule.halfHeight, 0);
    const auto eye = [&](sim::Vec3 feet) {
        sim::PlayerState p;
        p.position = feet;
        return rules.interpolate(p, p, 1).eye;
    };
    // Most scenes only need a short strafe. A wide peek can need a longer walk, so the second
    // stage searches farther before giving up. A side with no line of sight keeps its spawn
    // centre, which makes the bot hold the angle instead of walking off in a random direction.
    struct Stage {
        double radius;
        int directions;
    };
    constexpr std::array stages{Stage{5, 32}, Stage{15, 64}};
    // Move a little past the first visible point so the eye is not exactly on the corner.
    constexpr int marginSteps = 2;
    const auto step_for = [&](double yaw) {
        return sim::Vec3(std::cos(yaw) * capsule.radius, 0, std::sin(yaw) * capsule.radius);
    };
    const auto advance = [&](sim::Vec3 from, sim::Vec3 step, sim::Vec3& out) {
        const auto moved = map.collision.move(from + lift, step, capsule, true);
        if (!moved.grounded || moved.hitWall || map.collision.in_kill_volume(moved.center - lift)) {
            return false;
        }
        out = moved.center - lift;
        return true;
    };
    // Walks a straight line the way the bot steers, sliding along walls, and reports whether
    // it arrives. A step that barely moves toward the goal counts as blocked.
    const auto walk_straight = [&](sim::Vec3 from, sim::Vec3 to) {
        auto p = from;
        for (int i = 0; i < 200; ++i) {
            sim::Vec3 delta = to - p;
            delta.y = 0;
            const double length = glm::length(delta);
            if (length <= 0.1) return true;
            const double stride = std::min(length, capsule.radius);
            const auto moved = map.collision.move(p + lift, delta * (stride / length), capsule,
                                                  true);
            const auto next = moved.center - lift;
            if (!moved.grounded || map.collision.in_kill_volume(next)) return false;
            sim::Vec3 rest = to - next;
            rest.y = 0;
            if (length - glm::length(rest) < stride * 0.5) return false;
            p = next;
        }
        return false;
    };
    // Some peeks need a turn, for example around a corner. Flood the walkable floor on a grid
    // and take the nearest cell with sight, then reduce its path to one straight turn.
    const auto find_turned_peek = [&](sim::Vec3 start, sim::Vec3 target, sim::Vec3& turn,
                                      sim::Vec3& peek) {
        constexpr double radius = 25;
        // A coarse grid keeps map load fast; the straight legs are rechecked in fine steps.
        constexpr double cell = 1.0;
        const int span = static_cast<int>(radius / cell);
        const int width = 2 * span + 1;
        std::vector<int> parent(static_cast<std::size_t>(width * width), -2);
        std::vector<sim::Vec3> spot(parent.size());
        const auto index = [&](int x, int z) { return (z + span) * width + (x + span); };
        std::deque<std::pair<int, int>> open{{0, 0}};
        parent[static_cast<std::size_t>(index(0, 0))] = -1;
        spot[static_cast<std::size_t>(index(0, 0))] = start;
        while (!open.empty()) {
            const auto [x, z] = open.front();
            open.pop_front();
            const auto from = spot[static_cast<std::size_t>(index(x, z))];
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = x + dx;
                    const int nz = z + dz;
                    if ((dx == 0 && dz == 0) || std::abs(nx) > span || std::abs(nz) > span
                        || nx * nx + nz * nz > span * span) {
                        continue;
                    }
                    const auto n = static_cast<std::size_t>(index(nx, nz));
                    if (parent[n] != -2) continue;
                    sim::Vec3 next;
                    if (!advance(from, sim::Vec3(dx * cell, 0, dz * cell), next)) continue;
                    parent[n] = index(x, z);
                    spot[n] = next;
                    if (!duel_visible(map.projectiles, eye(next), target)) {
                        open.emplace_back(nx, nz);
                        continue;
                    }
                    std::vector<sim::Vec3> path;
                    for (int at = static_cast<int>(n); at >= 0;
                         at = parent[static_cast<std::size_t>(at)]) {
                        path.push_back(spot[static_cast<std::size_t>(at)]);
                    }
                    std::ranges::reverse(path);
                    // The farthest path point reachable in a straight line keeps the turn late.
                    for (std::size_t k = path.size() - 1; k > 0; --k) {
                        if (walk_straight(start, path[k]) && walk_straight(path[k], next)) {
                            // A straight walk to the visible cell needs no turn.
                            turn = k + 1 == path.size() ? sim::Vec3{} : path[k];
                            peek = next;
                            return true;
                        }
                    }
                    // This cell needs more than one turn; keep looking for a simpler one.
                }
            }
        }
        return false;
    };
    for (auto& setup : setups) {
        const std::array centers{setup.sides[0].peek, setup.sides[1].peek};
        for (std::size_t slot = 0; slot < centers.size(); ++slot) {
            const auto start = centers[slot];
            const auto target = eye(centers[1 - slot]);
            setup.sides[slot].peekTurn = {};
            if (duel_visible(map.projectiles, eye(start), target)) continue;
            bool foundAny = false;
            for (const auto& stage : stages) {
                double best = stage.radius + capsule.radius;
                double bestYaw = 0;
                bool found = false;
                for (int i = 0; i < stage.directions; ++i) {
                    const double yaw = i * 2 * std::numbers::pi / stage.directions;
                    const auto step = step_for(yaw);
                    auto p = start;
                    for (double distance = capsule.radius; distance < best;
                         distance += capsule.radius) {
                        sim::Vec3 next;
                        if (!advance(p, step, next)) break;
                        p = next;
                        if (duel_visible(map.projectiles, eye(p), target)) {
                            best = distance;
                            bestYaw = yaw;
                            found = true;
                            break;
                        }
                    }
                }
                if (!found) continue;
                auto p = start;
                const auto step = step_for(bestYaw);
                for (double distance = capsule.radius; distance <= best;
                     distance += capsule.radius) {
                    sim::Vec3 next;
                    if (!advance(p, step, next)) break;
                    p = next;
                }
                for (int extra = 0; extra < marginSteps; ++extra) {
                    sim::Vec3 next;
                    if (!advance(p, step, next)
                        || !duel_visible(map.projectiles, eye(next), target)) {
                        break;
                    }
                    p = next;
                }
                setup.sides[slot].peek = p;
                foundAny = true;
                break;
            }
            if (!foundAny) {
                sim::Vec3 turn;
                sim::Vec3 peek;
                if (find_turned_peek(start, target, turn, peek)) {
                    // Step a little past the first visible point, along the second leg.
                    auto heading = peek - turn;
                    heading.y = 0;
                    if (glm::length(heading) > 0) {
                        const auto step = heading * (capsule.radius / glm::length(heading));
                        for (int extra = 0; extra < marginSteps; ++extra) {
                            sim::Vec3 next;
                            if (!advance(peek, step, next)
                                || !duel_visible(map.projectiles, eye(next), target)) {
                                break;
                            }
                            peek = next;
                        }
                    }
                    setup.sides[slot].peek = peek;
                    setup.sides[slot].peekTurn = turn;
                    foundAny = true;
                }
            }
            // The bot reads a zero waypoint as no peek and holds the spawn angle.
            if (!foundAny) setup.sides[slot].peek = {};
        }
    }
}

} // namespace av::net
