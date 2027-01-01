#include "av/sim/doors.hpp"
#include "av/core/json.hpp"
#include "av/sim/hitscan.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <numbers>
#include <stdexcept>

namespace av::sim {
namespace {

using nlohmann::json;
constexpr std::uint32_t switchContact = 0x80000000u;

DoorHealth read_health(const json& entry, std::string_view mesh, std::string_view brokenMesh = {})
{
    DoorHealth health;
    if (const auto value = entry.find("health"); value != entry.end()) {
        health.maxHealth = value->get<double>();
        if (!std::isfinite(health.maxHealth) || health.maxHealth <= 0)
            throw std::runtime_error("Invalid door object health");
    }
    if (const auto stages = entry.find("damageStages"); stages != entry.end()) {
        if (!health.maxHealth || !stages->is_array() || stages->size() >= DoorHealth::brokenStage)
            throw std::runtime_error("Invalid door object damageStages");
        double previous = health.maxHealth;
        for (const auto& stage : *stages) {
            DoorDamageStage damage{stage.at("health"), stage.at("mesh")};
            if (!std::isfinite(damage.health) || damage.health <= 0 || damage.health >= previous ||
                damage.mesh.empty() || damage.mesh == mesh || damage.mesh == brokenMesh ||
                damage.mesh.find(':') != std::string::npos ||
                std::ranges::find(health.stages, damage.mesh, &DoorDamageStage::mesh) != health.stages.end()) {
                throw std::runtime_error("Invalid door object damage stage");
            }
            previous = damage.health;
            health.stages.push_back(std::move(damage));
        }
    }
    return health;
}

std::array<Triangle, 12> switch_box(const ShootableSwitch& target)
{
    const glm::vec3 low(target.center - target.half);
    const glm::vec3 high(target.center + target.half);
    const glm::vec3 points[] = {{low.x, low.y, low.z}, {high.x, low.y, low.z},
        {high.x, high.y, low.z}, {low.x, high.y, low.z}, {low.x, low.y, high.z},
        {high.x, low.y, high.z}, {high.x, high.y, high.z}, {low.x, high.y, high.z}};
    const unsigned faces[][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 4, 7, 3},
        {1, 2, 6, 5}, {0, 1, 5, 4}, {3, 7, 6, 2}};
    std::array<Triangle, 12> triangles;
    for (std::size_t i = 0; i < std::size(faces); ++i) {
        const auto& f = faces[i];
        triangles[2 * i] = {points[f[0]], points[f[1]], points[f[2]]};
        triangles[2 * i + 1] = {points[f[0]], points[f[2]], points[f[3]]};
    }
    return triangles;
}

Vec3 rotate_y(const Vec3& p, const Vec3& pivot, double angle)
{
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const Vec3 d = p - pivot;
    return {pivot.x + d.x * c - d.z * s, p.y, pivot.z + d.x * s + d.z * c};
}

Triangle transform_triangle(const Triangle& t, auto&& f)
{
    Triangle out{};
    for (int i = 0; i < 3; ++i) {
        const Vec3 p = f(Vec3(t[i]));
        out[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
    }
    return out;
}

std::vector<Triangle> primitive_triangles(const json& primitive, const double* m)
{
    const auto pos = primitive.at("pos").get<std::vector<double>>();
    const auto idx = primitive.at("idx").get<std::vector<std::size_t>>();
    if (pos.size() % 3 != 0 || idx.size() % 3 != 0) {
        throw std::runtime_error("Invalid door collision primitive");
    }
    const double det = m[0] * (m[5] * m[10] - m[6] * m[9])
        - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
    const std::array<std::size_t, 3> winding{0, det > 0 ? 2u : 1u, det > 0 ? 1u : 2u};
    std::vector<Triangle> out;
    out.reserve(idx.size() / 3);
    for (std::size_t i = 0; i < idx.size(); i += 3) {
        Triangle tri{};
        for (std::size_t v = 0; v < 3; ++v) {
            const auto index = idx[i + winding[v]];
            if (index >= pos.size() / 3) {
                throw std::runtime_error("Door collision vertex index out of range");
            }
            const auto* p = pos.data() + 3 * index;
            for (int axis = 0; axis < 3; ++axis) {
                const auto* row = m + 4 * axis;
                tri[v][axis] = static_cast<float>(
                    row[0] * p[0] + row[1] * p[1] + row[2] * p[2] + row[3]);
            }
        }
        out.push_back(tri);
    }
    return out;
}

Vec3 use_eye(Vec3 feet)
{
    return {feet.x, feet.y + 1.6, feet.z};
}

bool usable(const MapDoor& door)
{
    return !door.broken() && !door.triggerCenter &&
        !(door.cycle && door.active()) && door.switchCooldownRemaining <= 0;
}

std::optional<DoorTransition> press_switch(MapDoor& door)
{
    door.switchCooldownRemaining = door.switchCooldown;
    if (door.cycle) {
        const bool forward = door.progress == 0;
        door.phase = forward ? DoorPhase::opening : DoorPhase::closing;
        return DoorTransition{door.id, forward};
    }
    if (door.phase == DoorPhase::closed || door.phase == DoorPhase::closing) {
        door.phase = DoorPhase::opening;
        return DoorTransition{door.id, true};
    }
    if (door.phase == DoorPhase::open || door.phase == DoorPhase::opening) {
        door.phase = DoorPhase::closing;
        return DoorTransition{door.id, false};
    }
    return std::nullopt;
}

constexpr std::size_t legacyDoors = 2;

std::uint16_t pack_door(const MapDoor& door)
{
    const auto progress = static_cast<std::uint16_t>(std::lround(door.progress * 16383));
    return static_cast<std::uint16_t>((static_cast<unsigned>(door.phase) << 14) | progress);
}

bool apply_door(MapDoor& door, std::uint16_t state)
{
    const double progress = static_cast<double>(state & 0x3fff) / 16383;
    const bool changed = door.progress != progress;
    door.progress = progress;
    door.phase = static_cast<DoorPhase>(state >> 14);
    return changed;
}

Vec3 triangle_center(const std::vector<Triangle>& tris)
{
    Vec3 sum{};
    double count = 0;
    for (const auto& t : tris) {
        for (const auto& v : t) {
            sum += Vec3(v);
            ++count;
        }
    }
    return count > 0 ? sum / count : Vec3{};
}

} // namespace

double MapDoor::openness() const
{
    if (motion.size() < 2) return progress;
    const auto right = std::ranges::upper_bound(motion, progress, {}, &DoorMotionKey::time);
    if (right == motion.begin()) return right->amount;
    if (right == motion.end()) return motion.back().amount;
    const auto& left = *std::prev(right);
    const double span = right->time - left.time;
    const double t = (progress - left.time) / span;
    if (left.linear) return left.amount + (right->amount - left.amount) * t;
    const double t2 = t * t;
    const double t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * left.amount + (t3 - 2 * t2 + t) * left.leave * span
        + (-2 * t3 + 3 * t2) * right->amount + (t3 - t2) * right->arrive * span;
}

double MapDoor::switch_press_amount(const SwitchPressMotion& press) const
{
    if ((!press.hold && !active()) || press.time <= 0) return 0;
    const bool opening = phase == DoorPhase::opening || phase == DoorPhase::open;
    const double elapsed = (opening ? progress : 1 - progress) * duration;
    double amount = std::max(0.0, 1 - std::abs(2 * elapsed / press.time - 1));
    if (press.hold) {
        // Pulled whenever the door is heading away from how the round started.
        const double travel = std::min(1.0, elapsed / press.time);
        amount = opening != initialOpen ? travel : 1 - travel;
    }
    return press.smooth ? amount * amount * (3 - 2 * amount) : amount;
}

std::vector<Triangle> MapDoor::collision() const
{
    if (broken()) return {};
    std::vector<Triangle> out;
    const double amount = openness();
    for (const auto& part : parts) {
        if (kind == DoorKind::rotate) {
            for (const auto& tri : part.closed) {
                out.push_back(transform_triangle(tri, [&](const Vec3& p) {
                    return rotate_y(p, center, angle * amount);
                }));
            }
        } else {
            const Vec3 shift = part.translation * amount;
            for (const auto& tri : part.closed) {
                out.push_back(transform_triangle(tri, [&](const Vec3& p) { return p + shift; }));
            }
        }
    }
    return out;
}

MapDoors MapDoors::load(const std::filesystem::path& definitions, std::string_view map,
                        const std::filesystem::path& collision)
{
    MapDoors result;
    if (!std::filesystem::is_regular_file(definitions) ||
        !std::filesystem::is_regular_file(collision)) {
        return result;
    }
    auto definitionBytes = read_json_bytes(definitions);
    const auto doorDoc = json::parse(definitionBytes);
    const auto maps = doorDoc.find("maps");
    if (maps == doorDoc.end() || !maps->contains(std::string(map))) {
        return result;
    }
    auto collisionBytes = read_json_bytes(collision);

    // Keep one pristine copy. Edits can preserve both file size and modification time.
    struct CacheEntry {
        std::string map;
        std::string definitions;
        std::string collision;
        MapDoors doors;
    };
    static std::mutex mutex;
    static std::optional<CacheEntry> cached;
    {
        std::lock_guard lock(mutex);
        if (cached && cached->map == map && cached->definitions == definitionBytes &&
            cached->collision == collisionBytes) {
            return cached->doors;
        }
    }

    const auto colDoc = json::parse(collisionBytes);
    const auto& prims = colDoc.at("prims");

    const auto& definition = maps->at(std::string(map));
    result.keepClosedWithoutBreakage_ = definition.value("keepClosedWithoutBreakage", false);
    for (const auto& entry : definition.at("doors")) {
        MapDoor door;
        door.id = entry.at("id").get<std::string>();
        const auto kind = entry.value("kind", std::string("slide"));
        door.kind = kind == "rotate" ? DoorKind::rotate : DoorKind::slide;
        door.duration = entry.value("duration", 1.0);
        door.cycle = entry.value("cycle", false);
        door.useDistance = entry.value("useDistance", 4.0);
        door.switchCooldown = entry.value("switchCooldown", 0.0);
        door.resetOnRound = entry.value("resetOnRound", false);
        door.switchSight = entry.value("switchSight", 0.0);
        door.health = read_health(entry, door.id);
        door.damageLights = entry.value("damageLights", false);
        constexpr std::string_view surfaces[] = {"ignored", "free", "glass", "dirt", "wood",
                                                 "concrete", "metal", "impenetrable"};
        const auto surface = std::ranges::find(surfaces, entry.value("surface", door.health.maxHealth > 0 ? "impenetrable" : "metal"));
        if (surface == std::end(surfaces))
            throw std::runtime_error("Unknown surface for door " + door.id);
        door.surface = static_cast<ShotSurface>(surface - surfaces);
        if (const auto target = entry.find("shootable"); target != entry.end()) {
            auto& shot = door.shootable.emplace();
            shot.mesh = target->at("mesh").get<std::string>();
            shot.brokenMesh = target->value("brokenMesh", std::string{});
            shot.health = read_health(*target, shot.mesh, shot.brokenMesh);
            shot.timer = target->value("timer", 0.0);
            const auto center = target->at("center").get<std::array<double, 3>>();
            const auto half = target->at("half").get<std::array<double, 3>>();
            if (!shot.health.maxHealth || shot.mesh.empty() || shot.mesh == door.id ||
                shot.mesh == shot.brokenMesh || shot.mesh.find(':') != std::string::npos ||
                shot.brokenMesh.find(':') != std::string::npos || shot.brokenMesh == door.id ||
                !std::isfinite(shot.timer) || shot.timer < 0 ||
                !std::ranges::all_of(center, [](double value) { return std::isfinite(value); }) ||
                !std::ranges::all_of(half, [](double value) { return std::isfinite(value) && value > 0; })) {
                throw std::runtime_error("Invalid shootable switch for door " + door.id);
            }
            shot.center = {center[0], center[1], center[2]};
            shot.half = {half[0], half[1], half[2]};
        }
        door.initialOpen = entry.value("initialOpen", false);
        if (door.initialOpen) {
            door.progress = 1;
            door.phase = DoorPhase::open;
        }
        const auto switches = entry.find("switches");
        if (switches != entry.end()) {
            for (const auto& position : *switches) {
                const auto point = position.get<std::array<double, 3>>();
                door.switches.emplace_back(point[0], point[1], point[2]);
            }
        }
        if (const auto axes = entry.find("switchAxes"); axes != entry.end()) {
            for (const auto& axis : *axes) {
                const auto value = axis.get<std::array<double, 3>>();
                door.switchAxes.emplace_back(value[0], value[1], value[2]);
            }
        }
        if (const auto motions = entry.find("switchPress"); motions != entry.end()) {
            if (!motions->is_array() || motions->size() != door.switches.size()) {
                throw std::runtime_error("switchPress must match switches for door " + door.id);
            }
            for (const auto& motion : *motions) {
                if (motion.is_null()) {
                    door.switchPress.emplace_back();
                    continue;
                }
                const auto axis = motion.at("axis").get<std::array<double, 3>>();
                SwitchPressMotion press;
                press.mesh = motion.at("mesh").get<std::string>();
                press.axis = Vec3{axis[0], axis[1], axis[2]};
                press.time = motion.at("time").get<double>();
                press.angle = motion.value("angle", 0.0) * std::numbers::pi / 180.0;
                press.offset = motion.value("offset", 0.0);
                const auto curve = motion.value("curve", std::string("linear"));
                const double length = glm::length(press.axis);
                if (press.mesh.empty() || press.mesh.find(':') != std::string::npos ||
                    !std::isfinite(length) || length <= 0 ||
                    !std::isfinite(press.time) || press.time <= 0 || press.time > door.duration ||
                    !std::isfinite(press.angle) || !std::isfinite(press.offset) ||
                    motion.contains("angle") == motion.contains("offset") ||
                    (curve != "linear" && curve != "smoothstep")) {
                    throw std::runtime_error("Invalid switchPress motion for door " + door.id);
                }
                press.axis /= length;
                press.smooth = curve == "smoothstep";
                press.hold = motion.value("hold", false);
                door.switchPress.push_back(std::move(press));
            }
        }
        if (const auto trigger = entry.find("trigger"); trigger != entry.end()) {
            const auto center = trigger->at("center").get<std::array<double, 3>>();
            const auto half = trigger->at("half").get<std::array<double, 3>>();
            door.triggerCenter = Vec3{center[0], center[1], center[2]};
            door.triggerHalf = {half[0], half[1], half[2]};
            door.closeDelay = trigger->at("closeDelay");
            door.openCooldown = trigger->at("openCooldown");
        }
        const auto& mapData = maps->at(std::string(map));
        door.sounds = mapData.value("sounds", door.sounds);
        const auto& audioData = entry.contains("movementStopFadeMs") ? entry : mapData;
        if (const auto fade = audioData.find("movementStopFadeMs"); fade != audioData.end()) {
            if (!fade->is_number_unsigned() || fade->get<std::uint64_t>() > std::numeric_limits<unsigned>::max()) {
                throw std::runtime_error("Invalid movementStopFadeMs for door " + door.id);
            }
            door.movementStopFadeMs = fade->get<unsigned>();
        }
        if (const auto motion = mapData.find("motion"); motion != mapData.end()) {
            for (const auto& key : *motion) {
                const DoorMotionKey frame{key.at(0), key.at(1), key.at(2), key.at(3), key.at(4)};
                if (!door.motion.empty() && frame.time <= door.motion.back().time) {
                    throw std::runtime_error("Door motion keys must be in increasing time order");
                }
                door.motion.push_back(frame);
            }
        }

        if (door.kind == DoorKind::slide) {
            const auto& panels = entry.at("panels");
            std::vector<std::vector<Triangle>> perPanel;
            std::vector<Vec3> centers;
            std::vector<Triangle> all;
            for (const auto& panel : panels) {
                // A door the map collision leaves out carries its own shape.
                if (const auto shape = panel.find("primitive"); shape != panel.end()) {
                    const auto m = panel.at("matrix").get<std::array<double, 12>>();
                    auto tris = primitive_triangles(*shape, m.data());
                    centers.push_back(triangle_center(tris));
                    all.insert(all.end(), tris.begin(), tris.end());
                    perPanel.push_back(std::move(tris));
                    continue;
                }
                const auto name = panel.at("name").get<std::string>();
                int index = -1;
                for (std::size_t i = 0; i < prims.size(); ++i) {
                    if (prims[i].value("name", std::string{}) == name) {
                        index = static_cast<int>(i);
                        break;
                    }
                }
                if (index < 0) {
                    throw std::runtime_error("Door primitive missing: " + name);
                }
                std::vector<Triangle> tris;
                const auto& sets = colDoc.at("sets");
                auto walkSets = colDoc.value("walkSets", std::vector<std::string>{"pawn"});
                walkSets.emplace_back("gameplay");
                for (const auto& setName : walkSets) {
                    if (!sets.contains(setName)) continue;
                    const auto& set = sets.at(setName);
                    const auto m = set.at("m").get<std::vector<double>>();
                    if (m.size() != 12 * set.at("prim").size()) {
                        throw std::runtime_error("Invalid door collision placement: " + setName);
                    }
                    for (std::size_t j = 0; j < set.at("prim").size(); ++j) {
                        if (set.at("prim").at(j).get<int>() != index) continue;
                        auto part = primitive_triangles(prims[index], m.data() + j * 12);
                        tris.insert(tris.end(), part.begin(), part.end());
                    }
                }
                if (tris.empty()) {
                    throw std::runtime_error("Door primitive has no placed instance: " + name);
                }
                centers.push_back(triangle_center(tris));
                all.insert(all.end(), tris.begin(), tris.end());
                perPanel.push_back(std::move(tris));
            }
            Vec3 center{};
            for (const auto& c : centers) center += c;
            center /= static_cast<double>(centers.size());
            door.center = center;
            const double distance = entry.value("distance", 2.8);
            for (std::size_t i = 0; i < perPanel.size(); ++i) {
                Vec3 dir = centers[i] - center;
                dir.y = 0;
                double len = std::sqrt(dir.x * dir.x + dir.z * dir.z);
                if (len < 1e-6) {
                    dir = {0, 0, 1};
                    len = 1;
                }
                dir /= len;
                DoorPart part;
                part.closed = std::move(perPanel[i]);
                const double lift = entry.value("lift", 0.0);
                part.translation = lift != 0 ? Vec3{0, lift, 0} : dir * distance;
                door.parts.push_back(std::move(part));
            }
            door.radius = 0;
            Vec3 low = center;
            Vec3 high = center;
            for (const auto& tri : all) {
                for (const auto& v : tri) {
                    const Vec3 d = Vec3(v) - center;
                    door.radius = std::max(door.radius, std::sqrt(d.x * d.x + d.z * d.z));
                    low = glm::min(low, Vec3(v));
                    high = glm::max(high, Vec3(v));
                }
            }
            door.doorwayCenter = (low + high) * 0.5;
            door.doorwayHalf = (high - low) * 0.5;
        } else {
            const auto name = entry.at("name").get<std::string>();
            const auto center = entry.at("center").get<std::array<double, 3>>();
            const double yaw = entry.value("yaw", 0.0) * std::numbers::pi / 180.0;
            const double angleDegrees = entry.value("angle", 90.0);
            door.center = {center[0], center[1], center[2]};
            door.angle = angleDegrees * std::numbers::pi / 180.0;
            int index = -1;
            for (std::size_t i = 0; i < prims.size(); ++i) {
                if (prims[i].value("name", std::string{}) == name) {
                    index = static_cast<int>(i);
                    break;
                }
            }
            if (index < 0) {
                throw std::runtime_error("Door primitive missing: " + name);
            }
            const auto pos = prims[index].at("pos").get<std::vector<double>>();
            const auto idx = prims[index].at("idx").get<std::vector<std::size_t>>();
            const double c = std::cos(yaw);
            const double s = std::sin(yaw);
            const auto to_world = [&](double lx, double ly, double lz) -> Vec3 {
                // Collision local cm -> glb metres (x, up, length) -> map world at yaw.
                const double gx = lx / 100.0;
                const double gy = lz / 100.0;
                const double gz = ly / 100.0;
                const double wx = s * gx + c * gz;
                const double wz = -c * gx + s * gz;
                return {door.center.x + wx, door.center.y + gy, door.center.z + wz};
            };
            DoorPart part;
            part.closed.reserve(idx.size() / 3);
            for (std::size_t i = 0; i < idx.size(); i += 3) {
                Triangle tri{};
                for (int v = 0; v < 3; ++v) {
                    const auto k = idx[i + v] * 3;
                    const Vec3 p = to_world(pos[k], pos[k + 1], pos[k + 2]);
                    tri[v] = {static_cast<float>(p.x), static_cast<float>(p.y),
                              static_cast<float>(p.z)};
                }
                part.closed.push_back(tri);
            }
            door.radius = 0;
            for (const auto& tri : part.closed) {
                for (const auto& v : tri) {
                    const Vec3 d = Vec3(v) - door.center;
                    door.radius = std::max(door.radius, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z));
                }
            }
            door.parts.push_back(std::move(part));
        }
        result.add(std::move(door));
    }
    // A primitive may expand into many placed triangles.
    std::size_t bytes = definitionBytes.size() + collisionBytes.size();
    for (const auto& door : result.doors()) {
        for (const auto& part : door.parts) bytes += part.closed.size() * sizeof(Triangle);
    }
    if (bytes <= 2 * 1024 * 1024) {
        CacheEntry entry{std::string(map), std::move(definitionBytes),
                         std::move(collisionBytes), result};
        std::lock_guard lock(mutex);
        cached = std::move(entry);
    }
    return result;
}

void MapDoors::add(MapDoor door)
{
    door.health.reset();
    if (door.shootable) door.shootable->health.reset();
    doors_.push_back(std::move(door));
}

std::uint32_t MapDoors::packed_state() const
{
    std::uint32_t state = 0;
    for (std::size_t i = 0; i < std::min(doors_.size(), legacyDoors); ++i) {
        state |= static_cast<std::uint32_t>(pack_door(doors_[i])) << (i * 16);
    }
    return state;
}

bool MapDoors::apply_state(std::uint32_t state)
{
    bool changed = false;
    for (std::size_t i = 0; i < std::min(doors_.size(), legacyDoors); ++i) {
        changed |= apply_door(doors_[i], static_cast<std::uint16_t>(state >> (i * 16)));
    }
    return changed;
}

std::vector<std::uint16_t> MapDoors::extra_motion_state() const
{
    if (!breakageEnabled_ || doors_.size() <= legacyDoors) return {};
    std::vector<std::uint16_t> result;
    result.reserve(doors_.size() - legacyDoors);
    for (const auto& door : std::span(doors_).subspan(legacyDoors)) result.push_back(pack_door(door));
    return result;
}

bool MapDoors::apply_extra_motion_state(std::span<const std::uint16_t> states)
{
    if (doors_.size() <= legacyDoors || states.size() != doors_.size() - legacyDoors) return false;
    bool changed = false;
    for (std::size_t i = 0; i < states.size(); ++i) changed |= apply_door(doors_[legacyDoors + i], states[i]);
    return changed;
}

bool MapDoors::set_progress(std::string_view id, double progress)
{
    const auto it = std::ranges::find(doors_, id, &MapDoor::id);
    if (it == doors_.end() || !std::isfinite(progress)) return false;
    it->progress = std::clamp(progress, 0.0, 1.0);
    return true;
}

bool MapDoors::update(double seconds)
{
    transitions_.clear();
    bool changed = false;
    for (auto& door : doors_) {
        door.switchCooldownRemaining = std::max(0.0, door.switchCooldownRemaining - seconds);
        if (door.shootable && door.shootable->remaining > 0) {
            auto& shot = *door.shootable;
            shot.remaining = std::max(0.0, shot.remaining - seconds);
            if (shot.remaining == 0) {
                shot.health.reset();
                changed = true;
            }
        }
        if (!door.active()) continue;
        const double delta = seconds / std::max(1e-6, door.duration);
        if (door.phase == DoorPhase::opening) {
            door.progress = std::min(1.0, door.progress + delta);
            if (door.progress >= 1.0) {
                door.phase = door.cycle ? DoorPhase::closed : DoorPhase::open;
                transitions_.push_back({door.id, !door.cycle});
            }
        } else {
            door.progress = std::max(0.0, door.progress - delta);
            if (door.progress <= 0.0) {
                door.phase = DoorPhase::closed;
                transitions_.push_back({door.id, false});
            }
        }
        changed = true;
    }
    return changed;
}

bool MapDoors::reset_round()
{
    bool moved = false;
    transitions_.clear();
    for (auto& door : doors_) {
        moved |= door.broken();
        door.health.reset();
        if (door.shootable) {
            moved |= door.shootable->health.broken();
            door.shootable->health.reset();
            door.shootable->remaining = 0;
        }
        if (!door.resetOnRound && !door.health.maxHealth && !door.shootable) continue;
        const double initial = door.initialOpen ? 1 : 0;
        moved |= door.progress != initial;
        door.progress = initial;
        door.phase = door.initialOpen ? DoorPhase::open : DoorPhase::closed;
        door.switchCooldownRemaining = 0;
    }
    return moved;
}

void MapDoors::update_proximity(double seconds, std::span<const Vec3> feet, const Capsule& capsule)
{
    const auto occupied = [&](Vec3 center, Vec3 half) {
        return std::ranges::any_of(feet, [&](Vec3 position) {
            const auto delta = position + Vec3{0, capsule.halfHeight, 0} - center;
            const auto gap = glm::max(glm::abs(delta) - half -
                Vec3{0, capsule.halfHeight - capsule.radius, 0}, Vec3{0});
            return glm::dot(gap, gap) <= capsule.radius * capsule.radius;
        });
    };
    const auto doors = std::span(doors_).first(breakageEnabled_ ? doors_.size() : std::min(doors_.size(), legacyDoors));
    for (auto& door : doors) {
        if (door.broken() || !door.triggerCenter) continue;
        door.cooldownRemaining = std::max(0.0, door.cooldownRemaining - seconds);
        if (occupied(*door.triggerCenter, door.triggerHalf)) {
            door.unoccupiedSeconds = 0;
            if (door.phase == DoorPhase::closed && door.cooldownRemaining == 0) {
                door.phase = DoorPhase::opening;
            }
        } else if (door.phase == DoorPhase::open || door.phase == DoorPhase::opening) {
            door.unoccupiedSeconds += seconds;
            if (door.unoccupiedSeconds >= door.closeDelay) {
                door.unoccupiedSeconds = 0;
                if (occupied(door.doorwayCenter, door.doorwayHalf)) continue;
                door.phase = DoorPhase::closing;
                door.cooldownRemaining = door.openCooldown;
            }
        }
    }
}

std::optional<MapDoors::SwitchTarget> MapDoors::nearest_switch(Vec3 eye, const ProjectileWorld* world) const
{
    std::optional<SwitchTarget> best;
    const auto count = breakageEnabled_ ? doors_.size() : std::min(doors_.size(), legacyDoors);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& door = doors_[i];
        if (!usable(door) || (holdOpen_ && door.initialOpen)) continue;
        for (std::size_t s = 0; s < door.switches.size(); ++s) {
            const auto& position = door.switches[s];
            const double distance = glm::length(position - eye);
            if (distance > door.useDistance || (best && distance >= best->distance)) continue;
            if (door.switchSight > 0 && world && !world->sight_clear(eye, position, door.switchSight)) continue;
            best = {i, {position, s < door.switchAxes.size() ? door.switchAxes[s] : Vec3{0, .01, 0}}, distance};
        }
    }
    return best;
}

void MapDoors::hold_open(bool hold)
{
    holdOpen_ = hold;
    if (!hold) return;
    for (const auto& door : doors_) if (door.initialOpen) (void)set_open(door.id, true);
}

bool MapDoors::switch_ready(const MapDoor& door) { return usable(door); }

std::optional<MapDoors::SwitchPlace> MapDoors::switch_in_reach(Vec3 feet, const ProjectileWorld* world) const
{
    const auto target = nearest_switch(use_eye(feet), world);
    return target ? std::optional{target->place} : std::nullopt;
}

std::optional<DoorTransition> MapDoors::use(Vec3 feet, ViewAngles view, const ProjectileWorld* world)
{
    const Vec3 eye = use_eye(feet);
    const double cosPitch = std::cos(view.pitch);
    const Vec3 forward{-std::sin(view.yaw) * cosPitch, std::sin(view.pitch),
                       -std::cos(view.yaw) * cosPitch};
    const auto target = nearest_switch(eye, world);
    int best = target ? static_cast<int>(target->door) : -1;
    double bestDistance = target ? target->distance : 1e30;
    const auto count = breakageEnabled_ ? doors_.size() : std::min(doors_.size(), legacyDoors);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& door = doors_[i];
        if (!usable(door) || !door.switches.empty() || door.shootable || door.health.maxHealth > 0) continue;
        const double dx = feet.x - door.center.x;
        const double dz = feet.z - door.center.z;
        const double horizontal = std::sqrt(dx * dx + dz * dz);
        const double reach = door.useDistance + std::min(door.radius, 2.0);
        if (horizontal > reach || feet.y < door.center.y - 2.5 ||
            feet.y > door.center.y + door.radius + 1.0) {
            continue;
        }
        const Vec3 toDoor = door.center - eye;
        const double length = std::sqrt(toDoor.x * toDoor.x + toDoor.y * toDoor.y +
                                        toDoor.z * toDoor.z);
        const double facing = length > 1e-6
            ? (forward.x * toDoor.x + forward.y * toDoor.y + forward.z * toDoor.z) / length : 1.0;
        if (facing < 0.15 && horizontal > 1.2) continue;
        const double distance = horizontal;
        if (distance < bestDistance) {
            bestDistance = distance;
            best = static_cast<int>(i);
        }
    }
    if (best < 0) return std::nullopt;
    return press_switch(doors_[static_cast<std::size_t>(best)]);
}

void DoorHealth::reset()
{
    health = maxHealth;
    stage = 0;
}

bool DoorHealth::damage(double amount)
{
    if (!maxHealth || broken() || !std::isfinite(amount) || amount <= 0) return false;
    health = std::max(0.0, health - amount);
    if (health == 0) {
        stage = brokenStage;
        return true;
    }
    if (stages.empty()) stage = static_cast<std::uint8_t>(std::clamp(std::ceil((1 - health / maxHealth) * 254), 1.0, 254.0));
    while (stage < stages.size() && health <= stages[stage].health) ++stage;
    return false;
}

bool DoorHealth::accepts(std::uint8_t value) const
{
    return value == 0 || (maxHealth && (value == brokenStage || stages.empty() || value <= stages.size()));
}

bool MapDoors::damage(std::uint32_t contact, double amount)
{
    const auto id = contact & ~switchContact;
    if (!breakageEnabled_ || id == 0 || id > doors_.size()) return false;
    auto& door = doors_[id - 1];
    if (!(contact & switchContact)) {
        // A garage door with switches cannot be damaged while fully open.
        if (door.phase == DoorPhase::open && !door.switches.empty()) return false;
        return door.health.damage(amount);
    }

    if (!door.shootable || !usable(door) || (holdOpen_ && door.initialOpen) ||
        !door.shootable->health.damage(amount)) return false;
    door.shootable->remaining = door.shootable->timer;
    (void)press_switch(door);
    return true;
}

bool MapDoors::damage(std::span<const PelletResult> pellets)
{
    bool broken = false;
    for (const auto& pellet : pellets) {
        const auto contact = std::ranges::find_if(pellet.holes, [&](const WallImpact& wall) {
            const auto id = wall.door & ~switchContact;
            if (id == 0 || id > doors_.size() || wall.exit) return false;
            const auto& door = doors_[id - 1];
            return (wall.door & switchContact) ? door.shootable.has_value() : door.health.maxHealth > 0;
        });
        if (contact != pellet.holes.end()) broken |= damage(contact->door, contact->damage);
    }
    return broken;
}

bool MapDoors::set_breakage_enabled(bool enabled)
{
    if (breakageEnabled_ == enabled) return false;
    breakageEnabled_ = enabled;
    bool changed = false;
    for (auto& door : doors_) {
        changed |= door.health.maxHealth > 0 || door.shootable.has_value();
        door.health.reset();
        if (door.shootable) {
            door.shootable->health.reset();
            door.shootable->remaining = 0;
        }
    }
    if (!enabled && doors_.size() > legacyDoors) {
        for (auto& door : std::span(doors_).subspan(legacyDoors)) {
            door.progress = door.initialOpen ? 1 : 0;
            door.phase = door.initialOpen ? DoorPhase::open : DoorPhase::closed;
        }
        return true;
    }
    return changed;
}

std::vector<std::uint8_t> MapDoors::damage_state() const
{
    if (!breakageEnabled_) return {};
    const bool hasSwitches = std::ranges::any_of(doors_, [](const MapDoor& door) {
        return door.shootable.has_value();
    });
    if (!hasSwitches && !std::ranges::any_of(doors_, [](const MapDoor& door) {
            return door.health.maxHealth > 0;
        })) return {};
    std::vector<std::uint8_t> stages;
    stages.reserve(doors_.size() * (hasSwitches ? 2 : 1));
    for (const auto& door : doors_) stages.push_back(door.health.stage);
    if (hasSwitches) {
        for (const auto& door : doors_) stages.push_back(door.shootable ? door.shootable->health.stage : 0);
    }
    return stages;
}

bool MapDoors::apply_damage_state(std::span<const std::uint8_t> stages)
{
    if (!stages.empty() && stages.size() != doors_.size() && stages.size() != 2 * doors_.size()) return false;
    const auto doorStage = [&](std::size_t i) { return stages.empty() ? std::uint8_t{0} : stages[i]; };
    const auto switchStage = [&](std::size_t i) {
        return stages.size() > doors_.size() ? stages[doors_.size() + i] : std::uint8_t{0};
    };
    for (std::size_t i = 0; i < doors_.size(); ++i) {
        const auto& door = doors_[i];
        if (!door.health.accepts(doorStage(i)) ||
            (door.shootable ? !door.shootable->health.accepts(switchStage(i)) : switchStage(i) != 0))
            return false;
    }
    const auto apply = [](DoorHealth& health, std::uint8_t stage) {
        const bool wasBroken = health.broken();
        health.stage = stage;
        return wasBroken != health.broken();
    };
    bool moved = false;
    for (std::size_t i = 0; i < doors_.size(); ++i) {
        auto& door = doors_[i];
        moved |= apply(door.health, doorStage(i));
        if (door.shootable) moved |= apply(door.shootable->health, switchStage(i));
    }
    return moved;
}

bool MapDoors::set_open(std::string_view id, bool open, bool instant)
{
    const auto it = std::ranges::find(doors_, id, &MapDoor::id);
    if (it == doors_.end() || (!breakageEnabled_ && static_cast<std::size_t>(it - doors_.begin()) >= legacyDoors)) return false;
    auto& door = *it;
    if (instant) {
        door.progress = open ? 1.0 : 0.0;
        door.phase = open ? DoorPhase::open : DoorPhase::closed;
        return true;
    }
    if (open) {
        if (door.phase == DoorPhase::open || door.phase == DoorPhase::opening) return false;
        door.phase = DoorPhase::opening;
    } else {
        if (door.phase == DoorPhase::closed || door.phase == DoorPhase::closing) return false;
        door.phase = DoorPhase::closing;
    }
    return true;
}

void MapDoors::write_collision(CollisionWorld& world, ProjectileWorld* projectiles,
                               std::span<const ProjectileTriangle> extra) const
{
    std::vector<Triangle> triangles;
    std::vector<ProjectileTriangle> solids;
    for (std::size_t i = 0; i < doors_.size(); ++i) {
        const auto& door = doors_[i];
        if (!breakageEnabled_ && !keepClosedWithoutBreakage_ &&
            door.health.maxHealth > 0 && door.switches.empty()) continue;
        auto shape = door.collision();
        triangles.insert(triangles.end(), shape.begin(), shape.end());
        if (!projectiles) continue;
        const auto id = static_cast<std::uint32_t>(i + 1);
        for (const auto& triangle : shape) {
            solids.push_back({triangle, door.surface, false, unknown_step_surface, id, id});
        }
        if (breakageEnabled_ && !door.broken() && door.shootable && !door.shootable->health.broken()) {
            const auto trigger = id | switchContact;
            for (const auto& triangle : switch_box(*door.shootable)) {
                solids.push_back({triangle, ShotSurface::impenetrable, false,
                                  unknown_step_surface, trigger, trigger});
            }
        }
    }
    for (const auto& solid : extra) triangles.push_back(solid.vertices);
    if (projectiles) {
        solids.insert(solids.end(), extra.begin(), extra.end());
        projectiles->set_dynamic_triangles(solids);
    }
    world.set_dynamic_triangles(std::move(triangles));
}

const MapDoor* MapDoors::find(std::string_view id) const
{
    const auto it = std::find_if(doors_.begin(), doors_.end(),
        [&](const MapDoor& d) { return d.id == id; });
    return it == doors_.end() ? nullptr : &*it;
}

} // namespace av::sim
