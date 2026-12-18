#include "av/sim/doors.hpp"
#include "av/core/json.hpp"
#include "av/sim/hitscan.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace av::sim {
namespace {

using nlohmann::json;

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

std::vector<Triangle> MapDoor::collision() const
{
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
    const auto doorDoc = read_json(definitions);
    const auto maps = doorDoc.find("maps");
    if (maps == doorDoc.end() || !maps->contains(std::string(map))) {
        return result;
    }
    const auto colDoc = read_json(collision);
    const auto& prims = colDoc.at("prims");

    for (const auto& entry : maps->at(std::string(map)).at("doors")) {
        MapDoor door;
        door.id = entry.at("id").get<std::string>();
        const auto kind = entry.value("kind", std::string("slide"));
        door.kind = kind == "rotate" ? DoorKind::rotate : DoorKind::slide;
        door.duration = entry.value("duration", 1.0);
        door.cycle = entry.value("cycle", false);
        door.useDistance = entry.value("useDistance", 4.0);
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
                part.translation = dir * distance;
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
    return result;
}

void MapDoors::add(MapDoor door)
{
    doors_.push_back(std::move(door));
}

std::uint32_t MapDoors::packed_state() const
{
    std::uint32_t state = 0;
    for (std::size_t i = 0; i < std::min<std::size_t>(doors_.size(), 2); ++i) {
        const auto& door = doors_[i];
        const auto progress = static_cast<std::uint32_t>(std::lround(door.progress * 16383));
        state |= ((static_cast<std::uint32_t>(door.phase) << 14) | progress) << (i * 16);
    }
    return state;
}

bool MapDoors::apply_state(std::uint32_t state)
{
    bool changed = false;
    for (std::size_t i = 0; i < std::min<std::size_t>(doors_.size(), 2); ++i) {
        auto& door = doors_[i];
        const auto packed = (state >> (i * 16)) & 0xffff;
        const double progress = static_cast<double>(packed & 0x3fff) / 16383;
        changed |= door.progress != progress;
        door.progress = progress;
        door.phase = static_cast<DoorPhase>(packed >> 14);
    }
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
    for (auto& door : doors_) {
        if (!door.triggerCenter) continue;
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

std::optional<DoorTransition> MapDoors::use(Vec3 feet, ViewAngles view)
{
    const Vec3 eye{feet.x, feet.y + 1.6, feet.z};
    const double cosPitch = std::cos(view.pitch);
    const Vec3 forward{-std::sin(view.yaw) * cosPitch, std::sin(view.pitch),
                       -std::cos(view.yaw) * cosPitch};
    int best = -1;
    double bestDistance = 1e30;
    for (std::size_t i = 0; i < doors_.size(); ++i) {
        auto& door = doors_[i];
        if (door.triggerCenter || (door.cycle && door.active())) continue;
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
    auto& door = doors_[static_cast<std::size_t>(best)];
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

bool MapDoors::set_open(std::string_view id, bool open, bool instant)
{
    const auto it = std::ranges::find(doors_, id, &MapDoor::id);
    if (it == doors_.end()) return false;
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

void MapDoors::write_collision(CollisionWorld& world, ProjectileWorld* projectiles) const
{
    std::vector<Triangle> triangles;
    for (const auto& door : doors_) {
        auto shape = door.collision();
        triangles.insert(triangles.end(), shape.begin(), shape.end());
    }
    if (projectiles) {
        std::vector<ProjectileTriangle> solids;
        solids.reserve(triangles.size());
        for (const auto& triangle : triangles) solids.push_back({triangle, ShotSurface::metal});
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
