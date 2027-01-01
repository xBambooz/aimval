#include "av/sim/drill_body.hpp"
#include "av/sim/selected_shapes.hpp"
#include "av/core/agent_shoulders.hpp"
#include "av/core/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <glm/gtc/matrix_transform.hpp>
#include <mutex>
#include <numbers>
#include <stdexcept>

namespace av::sim {
namespace {

using nlohmann::json;

struct BodyCache {
    std::string bytes;
    std::shared_ptr<const DrillBodies> bodies;
    json roundRules;
};
std::mutex cacheMutex;
BodyCache cached;

Vec3 vector(const json& value)
{
    return {value.at(0), value.at(1), value.at(2)};
}

std::vector<std::uint8_t> decode_base64(std::string_view encoded)
{
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<std::uint8_t> bytes;
    bytes.reserve((encoded.size() * 3) / 4);
    unsigned value = 0;
    unsigned available = 0;
    for (const char c : encoded) {
        if (c == '=') {
            break;
        }
        const auto digit = alphabet.find(c);
        if (digit == alphabet.npos) {
            throw std::runtime_error("Invalid rig base64");
        }
        value = value * 64 + static_cast<unsigned>(digit);
        available += 6;
        if (available >= 8) {
            available -= 8;
            bytes.push_back(static_cast<std::uint8_t>((value >> available) & 0xff));
        }
    }
    return bytes;
}

template <class JointType>
std::vector<JointType> decode_joints(std::string_view posEncoded, std::string_view rotEncoded)
{
    const auto pos = decode_base64(posEncoded);
    const auto rot = decode_base64(rotEncoded);
    if (pos.size() % 6 != 0 || rot.size() % 8 != 0 || pos.size() / 6 != rot.size() / 8) {
        throw std::runtime_error("Invalid rig joint arrays");
    }
    const std::size_t count = pos.size() / 6;
    std::vector<JointType> result(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::int16_t t[3]{};
        std::int16_t q[4]{};
        std::memcpy(t, pos.data() + i * 6, 6);
        std::memcpy(q, rot.data() + i * 8, 8);
        result[i].translation = {static_cast<double>(t[0]), static_cast<double>(t[1]),
                                 static_cast<double>(t[2])};
        result[i].orientation = {
            static_cast<double>(q[3]) / 32767.0,
            static_cast<double>(q[0]) / 32767.0,
            static_cast<double>(q[1]) / 32767.0,
            static_cast<double>(q[2]) / 32767.0,
        };
    }
    return result;
}

glm::dquat nlerp(const glm::dquat& a, const glm::dquat& b, double t)
{
    const auto oriented = glm::dot(a, b) < 0.0 ? -b : b;
    return glm::normalize(a + (oriented - a) * t);
}

bool is_loop_seam_track(std::string_view name)
{
    return name.starts_with("walk") || name.starts_with("run") || name.starts_with("crouchWalk");
}

std::string_view weapon_suffix(const ActorBody& body)
{
    if (!body.weapon || body.weapon->empty() || *body.weapon == "melee") return {};
    return body.weaponPose == "ads" ? ":vandal:ads" : ":vandal";
}

template <class ClipMap>
auto find_clip(const ClipMap& clips, std::string_view base, std::string_view suffix,
               std::string& keyBuf)
    -> std::pair<std::string_view, const typename ClipMap::mapped_type*>
{
    if (!suffix.empty()) {
        keyBuf.assign(base);
        keyBuf.append(suffix);
        if (const auto it = clips.find(std::string_view(keyBuf)); it != clips.end()) {
            return {it->first, &it->second};
        }
    }
    if (const auto it = clips.find(base); it != clips.end()) {
        return {it->first, &it->second};
    }
    return {{}, nullptr};
}

void write_crouch_motion(std::string_view key, std::string& out)
{
    const auto colon = key.find(':');
    const auto motion = key.substr(0, colon);
    const auto suffix = colon == key.npos ? std::string_view{} : key.substr(colon);
    out.assign((motion == "stand" || motion == "crouch") ? "crouch" : "crouchWalk");
    if (!motion.empty() && motion != "stand" && motion != "crouch") {
        const char last = motion.back();
        if (last == 'E' || last == 'W' || last == 'S') {
            out.push_back(last);
        }
    }
    out.append(suffix);
}

void decompose_world(const glm::dmat4& m, Vec3& center, glm::dquat& orientation)
{
    center = Vec3(m[3]);
    const Vec3 c0(m[0]);
    const Vec3 c1(m[1]);
    const Vec3 c2(m[2]);
    double sx = glm::length(c0);
    const double sy = glm::length(c1);
    const double sz = glm::length(c2);
    if (glm::determinant(glm::dmat3(m)) < 0.0) {
        sx = -sx;
    }
    const glm::dmat3 rot(c0 / sx, c1 / sy, c2 / sz);
    orientation = glm::normalize(glm::quat_cast(rot));
}

}

DrillBodies DrillBodies::load(const std::filesystem::path& file)
{
    auto bytes = read_json_bytes(file);
    {
        std::lock_guard lock(cacheMutex);
        if (cached.bodies && cached.bytes == bytes) {
            return *cached.bodies;
        }
    }
    auto document = json::parse(bytes);
    const auto& data = document.at("hitboxes");
    DrillBodies result;
    result.sphereRadius_ = data.at("sphereRadius");
    const auto& shapes = data.at("shapes");
    if (shapes.size() != shapeCount) {
        throw std::runtime_error("Invalid humanoid hitbox count");
    }
    for (std::size_t i = 0; i < shapeCount; ++i) {
        const auto& shape = shapes.at(i);
        const auto& kind = shape.at("kind");
        const auto& zone = shape.at("zone");
        auto& local = result.shapes_[i];
        local.kind = kind == "sphere" ? HitShapeKind::sphere
            : kind == "capsule" ? HitShapeKind::capsule : HitShapeKind::box;
        local.zone = zone == "head" ? HitZone::head
            : zone == "body" ? HitZone::body : HitZone::legs;
        local.radius = shape.value("radius", 0.0);
        local.halfLength = shape.value("halfLength", 0.0);
        if (shape.contains("half")) {
            local.halfExtents = vector(shape.at("half"));
        }
    }

    const auto& rig = data.at("rig");
    const auto names = rig.at("names").get<std::vector<std::string>>();
    result.names_ = names;
    result.shoulders_ = {
        static_cast<std::size_t>(std::ranges::find(names, "L_Shoulder") - names.begin()),
        static_cast<std::size_t>(std::ranges::find(names, "R_Shoulder") - names.begin())};
    result.parents_ = rig.at("parents").get<std::vector<int>>();
    result.animated_ = rig.at("animated").get<std::vector<std::uint16_t>>();
    const auto& bind = rig.at("bind");
    result.bind_ = decode_joints<Joint>(bind.at("t").get<std::string>(),
                                        bind.at("q").get<std::string>());
    if (result.parents_.size() != names.size() || result.bind_.size() != names.size()) {
        throw std::runtime_error("Invalid rig skeleton sizes");
    }
    for (std::size_t i = 0; i < result.parents_.size(); ++i) {
        if (result.parents_[i] >= static_cast<int>(i) || result.parents_[i] < -1) {
            throw std::runtime_error("Invalid rig parent index");
        }
    }
    for (const auto index : result.animated_) {
        if (index >= result.parents_.size()) {
            throw std::runtime_error("Invalid rig animated bone index");
        }
    }

    auto motion = std::make_shared<Motion>();
    for (const auto& [key, entry] : rig.at("bases").items()) {
        auto joints = decode_joints<Joint>(entry.at("t").get<std::string>(),
                                           entry.at("q").get<std::string>());
        if (joints.size() != result.animated_.size()) {
            throw std::runtime_error("Invalid rig base pose size");
        }
        motion->bases.emplace(key, std::move(joints));
    }
    for (const auto& [key, entry] : rig.at("tracks").items()) {
        Track track;
        track.loopSeam = is_loop_seam_track(key);
        track.moving = entry.at("moving").get<std::vector<std::uint16_t>>();
        for (const auto idx : track.moving) {
            if (idx >= result.animated_.size()) {
                throw std::runtime_error("Invalid rig track bone index");
            }
        }
        track.frames = decode_joints<Joint>(entry.at("t").get<std::string>(),
                                            entry.at("q").get<std::string>());
        motion->tracks.emplace(key, std::move(track));
    }
    for (const auto& [key, entry] : rig.at("clips").items()) {
        Clip clip;
        clip.frames = entry.at("frames").get<unsigned>();
        clip.duration = entry.at("duration").get<double>();
        clip.ground = entry.at("ground").get<double>();
        clip.base = &motion->bases.at(entry.at("base").get<std::string>());
        if (entry.contains("track") && entry.at("track").is_string()) {
            const auto trackName = entry.at("track").get<std::string>();
            if (!trackName.empty()) {
                clip.track = &motion->tracks.at(trackName);
                if (clip.track->frames.size()
                    != static_cast<std::size_t>(clip.frames) * clip.track->moving.size()) {
                    throw std::runtime_error("Invalid rig track frame count");
                }
            }
        }
        motion->clips.emplace(key, clip);
    }
    for (const auto& entry : rig.at("pitchBones")) {
        const auto bone = entry.at(0).get<std::uint16_t>();
        if (bone >= result.parents_.size()) {
            throw std::runtime_error("Invalid rig pitch bone index");
        }
        result.pitchBones_.push_back({bone, entry.at(1).get<double>()});
    }

    const auto& attachments = data.at("attachments");
    if (attachments.size() != shapeCount) {
        throw std::runtime_error("Invalid hitbox attachment count");
    }
    constexpr double halfPi = std::numbers::pi / 2.0;
    for (std::size_t i = 0; i < shapeCount; ++i) {
        const auto& att = attachments.at(i);
        const auto boneIt = std::ranges::find(names, att.at("bone").get<std::string>());
        if (boneIt == names.end()) {
            throw std::runtime_error("Unknown attachment bone");
        }
        result.attachments_[i].bone = static_cast<std::uint16_t>(boneIt - names.begin());
        result.skull_[i] = att.at("bone").get<std::string>() == "Head";
        const auto centerCm = vector(att.at("centerCm"));
        const auto& q = att.at("quaternion");
        glm::dquat rot(q.at(3).get<double>(), q.at(0).get<double>(),
                       q.at(1).get<double>(), q.at(2).get<double>());
        if (att.at("kind").get<std::string>() == "capsule") {
            rot = rot * glm::angleAxis(halfPi, Vec3{1, 0, 0});
        }
        result.attachments_[i].frame = glm::translate(glm::dmat4(1.0), centerCm)
            * glm::mat4_cast(rot)
            * glm::scale(glm::dmat4(1.0), Vec3{-100.0, 100.0, 100.0});
    }
    // Keep the rig's parent-first order, including ancestors without their own hitbox.
    std::vector<bool> required(names.size()), skullRequired(names.size());
    for (std::size_t shape = 0; shape < shapeCount; ++shape) {
        const auto& attachment = result.attachments_[shape];
        for (int i = attachment.bone; i >= 0 && !required[i]; i = result.parents_[i]) {
            required[i] = true;
        }
        if (result.skull_[shape] && result.shapes_[shape].zone == HitZone::head) {
            result.skullMask_ |= std::uint32_t{1} << shape;
            for (int i = attachment.bone; i >= 0 && !skullRequired[i]; i = result.parents_[i]) {
                skullRequired[i] = true;
            }
        }
    }
    for (std::size_t i = 0; i < required.size(); ++i) {
        if (required[i]) motion->hitboxBones.push_back(i);
        if (skullRequired[i]) motion->skullBones.push_back(i);
    }
    result.motion_ = std::move(motion);
    if (bytes.size() <= 1024 * 1024) {
        auto bodies = std::make_shared<const DrillBodies>(result);
        // The round reads the same file again, but only the body loader needs hitboxes.
        document.erase("hitboxes");
        std::lock_guard lock(cacheMutex);
        cached = {std::move(bytes), std::move(bodies), std::move(document)};
    }
    return result;
}

json DrillBodies::load_round_rules(const std::filesystem::path& file)
{
    const auto bytes = read_json_bytes(file);
    {
        std::lock_guard lock(cacheMutex);
        if (cached.bodies && cached.bytes == bytes) return cached.roundRules;
    }
    auto document = json::parse(bytes);
    document.erase("hitboxes");
    return document;
}

DrillBodies::Pose DrillBodies::player_pose(const PlayerMotion& motion)
{
    constexpr double pi = std::numbers::pi;
    constexpr double movingSpeed = 0.2; // Metres per second.
    constexpr double runningSpeed = 4.4;
    constexpr double risingSpeed = 0.25;
    Pose pose;
    pose.position = motion.feet;
    pose.yaw = motion.viewYaw + pi;
    pose.crouch = motion.crouch;
    pose.pitch = std::clamp(motion.pitch, -1.35, 1.35);
    pose.velocity = motion.velocity;
    pose.hasVelocity = true;
    const double speed = std::hypot(motion.velocity.x, motion.velocity.z);
    pose.moving = speed > movingSpeed;
    pose.running = motion.grounded && speed >= runningSpeed;
    pose.walkTime = motion.seconds;
    if (!motion.grounded) {
        // The clip phase is not on the wire, so a rising and a falling body use a fixed early
        // frame of its clip, the same on the server and the client.
        pose.airPhase = motion.velocity.y > risingSpeed ? 1 : 2;
        pose.airTime = pose.airPhase == 1 ? 0.15 : 0.35;
    }
    return pose;
}

// port: app/site/next/js/CnrSARj_.js (122-145, 732-746, 1029-1076, 1120-1154) @91eb5be
// port: app/site/next/js/BiMsX6Xn.js (4276-4304, _S / aimActorPose) @91eb5be
DrillBodies::SkeletonPose DrillBodies::skeleton(const ActorBody& body, const Pose& pose,
                                                Scratch& scratch, Bones bones) const
{
    constexpr double pi = std::numbers::pi;
    constexpr double halfPi = pi / 2.0;
    constexpr double aimAirJumpLead = drillAirJumpLeadSeconds;

    const auto suffix = weapon_suffix(body);
    const double amount = std::clamp(pose.crouch, 0.0, 1.0);
    double crouchBlend = amount;
    double seconds = pose.walkTime;
    std::string_view motionKey;
    const Clip* clip1 = nullptr;
    const Clip* clip2 = nullptr;
    double w = 0.0;

    if (!motion_) {
        throw std::out_of_range("Missing rig clip");
    }
    const auto& clips_ = motion_->clips;
    const bool motionValid = !body.motion || body.motion->empty() || drill_native_motion(*body.motion);
    if (!motionValid) {
        std::tie(motionKey, clip1) = find_clip(clips_, "stand", suffix, scratch.keyBuf);
        crouchBlend = 0.0;
    } else if (pose.airPhase != 0) {
        const bool low = amount > 0.5 || (body.motion && body.motion->starts_with("crouch"));
        const std::string_view name = pose.airPhase == 1 ? (low ? "crouchJump" : "jump")
            : pose.airPhase == 2 ? (low ? "crouchFall" : "fall") : "land";
        std::tie(motionKey, clip1) = find_clip(clips_, name, suffix, scratch.keyBuf);
        if (clip1 == nullptr) {
            throw std::out_of_range("Missing rig clip");
        }
        const double duration = clip1->duration;
        seconds = pose.airTime + (pose.airPhase == 1 ? aimAirJumpLead : 0.0);
        if (pose.airPhase != 2) {
            seconds = std::min(seconds, std::max(0.0, duration - 1e-3));
        }
        crouchBlend = 0.0;
    } else if (!pose.moving) {
        const std::string_view base = amount >= 1.0 ? "crouch" : "stand";
        std::tie(motionKey, clip1) = find_clip(clips_, base, suffix, scratch.keyBuf);
        crouchBlend = amount >= 1.0 ? 0.0 : amount;
    } else {
        const std::string_view family = amount >= 1.0 ? "crouchWalk" : pose.running ? "run" : "walk";
        crouchBlend = amount >= 1.0 ? 0.0 : amount;
        double vx = pose.velocity.x;
        double vz = pose.velocity.z;
        if (!pose.hasVelocity || !std::isfinite(vx) || !std::isfinite(vz)
            || std::hypot(vx, vz) < 0.01) {
            const double dirAngle = pose.moveDir == "right" ? halfPi
                : pose.moveDir == "left" ? -halfPi
                : pose.moveDir == "back" ? pi : 0.0;
            vx = std::sin(pose.yaw - dirAngle);
            vz = std::cos(pose.yaw - dirAngle);
        }
        const double sn = std::sin(pose.yaw);
        const double cs = std::cos(pose.yaw);
        const double f = vx * sn + vz * cs;
        const double r = vz * sn - vx * cs;
        const double angle = std::atan2(r, f);

        struct DirKey {
            double angle;
            const char* tag;
        };
        static constexpr std::array<DirKey, 11> walkDirs{{
            {-pi, "S"}, {-pi * 0.75, "SW"}, {-pi * 0.625, "WSW"}, {-pi * 0.5, "W"},
            {-pi * 0.25, "NW"}, {0.0, ""}, {pi * 0.25, "NE"}, {pi * 0.5, "E"},
            {pi * 0.625, "ESE"}, {pi * 0.75, "SE"}, {pi, "S"},
        }};
        static constexpr std::array<DirKey, 5> runDirs{{
            {-pi, "S"}, {-pi * 0.5, "W"}, {0.0, ""}, {pi * 0.5, "E"}, {pi, "S"},
        }};
        const auto dirs = family == "walk" ? std::span<const DirKey>(walkDirs)
                                           : std::span<const DirKey>(runDirs);
        std::size_t j = 0;
        while (j < dirs.size() - 2 && angle > dirs[j + 1].angle) {
            ++j;
        }
        const auto& a = dirs[j];
        const auto& b = dirs[j + 1];
        scratch.baseBuf.assign(family);
        scratch.baseBuf.append(a.tag);
        std::tie(motionKey, clip1) = find_clip(clips_, scratch.baseBuf, suffix, scratch.keyBuf);
        scratch.baseBuf.assign(family);
        scratch.baseBuf.append(b.tag);
        clip2 = find_clip(clips_, scratch.baseBuf, suffix, scratch.keyBuf).second;
        w = (angle - a.angle) / (b.angle - a.angle);
    }

    if (crouchBlend >= 1.0) {
        write_crouch_motion(motionKey, scratch.baseBuf);
        const auto it = clips_.find(std::string_view(scratch.baseBuf));
        if (it == clips_.end()) {
            throw std::out_of_range("Missing rig clip");
        }
        motionKey = it->first;
        clip1 = &it->second;
        crouchBlend = 0.0;
    }
    if (clip1 == nullptr) {
        throw std::out_of_range("Missing rig clip");
    }

    const auto sample_clip = [](const Clip& clip, double t, std::vector<Joint>& out) {
        out.assign(clip.base->begin(), clip.base->end());
        if (clip.frames <= 1 || clip.duration <= 0.0 || !clip.track) {
            return;
        }
        const auto& track = *clip.track;
        const unsigned n = track.loopSeam ? clip.frames - 1 : clip.frames;
        const double wrapped = std::fmod(std::fmod(t, clip.duration) + clip.duration,
                                         clip.duration);
        const double pos = (wrapped / clip.duration) * static_cast<double>(n);
        const unsigned f0 = static_cast<unsigned>(std::floor(pos)) % n;
        const unsigned f1 = (f0 + 1) % n;
        const double alpha = pos - std::floor(pos);
        const std::size_t stride = track.moving.size();
        for (std::size_t s = 0; s < stride; ++s) {
            const std::uint16_t animIdx = track.moving[s];
            const auto& a = track.frames[f0 * stride + s];
            const auto& b = track.frames[f1 * stride + s];
            out[animIdx].translation = a.translation + (b.translation - a.translation) * alpha;
            out[animIdx].orientation = nlerp(a.orientation, b.orientation, alpha);
        }
    };

    auto& anim = scratch.anim;
    auto& mix = scratch.mix;
    sample_clip(*clip1, seconds, anim);

    if (clip2 != nullptr && w > 0.001) {
        const double d1 = clip1->duration;
        const double d2 = clip2->duration;
        const double g2 = (d1 > 0.0 && d2 > 0.0)
            ? (std::fmod(std::fmod(seconds, d1) + d1, d1) / d1) * d2 : seconds;
        sample_clip(*clip2, g2, mix);
        for (std::size_t k = 0; k < anim.size(); ++k) {
            anim[k].translation += (mix[k].translation - anim[k].translation) * w;
            anim[k].orientation = nlerp(anim[k].orientation, mix[k].orientation, w);
        }
    }

    double stageY = -clip1->ground;
    if (crouchBlend > 0.0) {
        write_crouch_motion(motionKey, scratch.keyBuf);
        if (const auto it = clips_.find(std::string_view(scratch.keyBuf)); it != clips_.end()) {
            sample_clip(it->second, seconds, mix);
            for (std::size_t k = 0; k < anim.size(); ++k) {
                anim[k].translation += (mix[k].translation - anim[k].translation) * crouchBlend;
                anim[k].orientation = nlerp(anim[k].orientation, mix[k].orientation, crouchBlend);
            }
            stageY = -(clip1->ground * (1.0 - crouchBlend)
                       + it->second.ground * crouchBlend);
        }
    }

    auto& local = scratch.local;
    local.assign(bind_.begin(), bind_.end());
    for (std::size_t k = 0; k < animated_.size(); ++k) {
        local[animated_[k]] = anim[k];
    }
    if (body.look && narrow_shoulders(*body.look)) {
        for (std::size_t side = 0; side < shoulders_.size(); ++side) {
            if (shoulders_[side] < local.size()) {
                local[shoulders_[side]].translation = Vec3{narrowShoulderCm[0],
                    narrowShoulderCm[1], narrowShoulderCm[2]} * (side ? -1.0 : 1.0);
            }
        }
    }

    if (std::abs(pose.pitch) > 1e-4) {
        for (const auto& [bi, frac] : pitchBones_) {
            double ax = 0.0, ay = 0.0, az = 0.0, aw = 1.0;
            for (int n = parents_[bi]; n >= 0; n = parents_[n]) {
                const auto& q = local[n].orientation;
                const double x = q.x * aw + q.w * ax + q.y * az - q.z * ay;
                const double y = q.y * aw + q.w * ay + q.z * ax - q.x * az;
                const double z = q.z * aw + q.w * az + q.x * ay - q.y * ax;
                aw = q.w * aw - q.x * ax - q.y * ay - q.z * az;
                ax = x;
                ay = y;
                az = z;
            }
            const double X = -ax, Y = -ay, Z = -az;
            const double cx = -2.0 * Z, cz = 2.0 * X;
            double vx = aw * cx + Y * cz;
            double vy = 1.0 + Z * cx - X * cz;
            double vz = aw * cz - Y * cx;
            const double vl = std::hypot(vx, vy, vz);
            if (vl > 0.0) {
                vx /= vl;
                vy /= vl;
                vz /= vl;
            }
            const double ang = -pose.pitch * frac;
            const double hs = std::sin(ang / 2.0);
            const double hc = std::cos(ang / 2.0);
            const double rx = vx * hs, ry = vy * hs, rz = vz * hs;
            auto& q = local[bi].orientation;
            const double x = q.x, y = q.y, z = q.z, qw = q.w;
            q = {
                hc * qw - rx * x - ry * y - rz * z,
                hc * x + rx * qw + ry * z - rz * y,
                hc * y + ry * qw + rz * x - rx * z,
                hc * z + rz * qw + rx * y - ry * x,
            };
        }
    }

    const glm::dquat wq = glm::angleAxis(-halfPi, Vec3{0, 1, 0})
        * glm::angleAxis(-halfPi, Vec3{1, 0, 0});
    const glm::dmat4 stageMat = glm::translate(glm::dmat4(1.0), Vec3{0.0, stageY, 0.0})
        * glm::mat4_cast(wq)
        * glm::scale(glm::dmat4(1.0), Vec3{0.01, -0.01, 0.01});

    auto& world = scratch.bones;
    world.resize(local.size());
    const auto transform = [&](std::size_t i) {
        const glm::dmat4 m = glm::translate(glm::dmat4(1.0), local[i].translation)
            * glm::mat4_cast(local[i].orientation);
        world[i] = (parents_[i] >= 0 ? world[parents_[i]] : stageMat) * m;
    };
    if (bones == Bones::Hitboxes) {
        for (const auto i : motion_->hitboxBones) transform(i);
    } else if (bones == Bones::Skulls) {
        for (const auto i : motion_->skullBones) transform(i);
    } else {
        for (std::size_t i = 0; i < local.size(); ++i) transform(i);
    }

    return {pose.scale * body.hitbox_scale(), glm::angleAxis(pose.yaw, Vec3{0, 1, 0})};
}

std::span<const HitShape> DrillBodies::place(const ActorBody& body, const Pose& pose,
                                             Shapes& output) const
{
    thread_local Scratch scratch;
    return place(body, pose, output, scratch);
}

std::span<const HitShape> DrillBodies::place(const ActorBody& body, const Pose& pose,
                                             Shapes& output, Scratch& scratch) const
{
    if (body.shape == BodyShape::sphere) {
        output[0] = {HitShapeKind::sphere, HitZone::head, pose.position};
        output[0].radius = body.radius.value_or(sphereRadius_ * body.headSize) * pose.scale;
        return std::span(output).first(1);
    }

    // Only a single-frame, unblended stance is independent of the animation clock.
    struct Stance {
        const Clip* clip;
        double pitch;
        bool narrow;
        std::array<Joint, shapeCount> local;
    };
    const Clip* clip = nullptr;
    Stance* stance = nullptr;
    bool reuse = false;
    const bool narrow = body.look && narrow_shoulders(*body.look);
    if (!pose.moving && !pose.airPhase && (pose.crouch == 0 || pose.crouch == 1) &&
        motion_ && (!body.motion || body.motion->empty() || drill_native_motion(*body.motion))) {
        clip = find_clip(motion_->clips, pose.crouch == 1 ? "crouch" : "stand",
                         weapon_suffix(body), scratch.keyBuf).second;
        if (clip && clip->frames == 1) {
            // A new rig can reuse an old clip address. Check its lifetime before comparing pointers.
            thread_local std::weak_ptr<const Motion> owner;
            thread_local std::vector<Stance> poses;
            thread_local std::size_t next = 0;
            if (owner.lock() != motion_) {
                poses.clear();
                next = 0;
                owner = motion_;
            }
            for (auto& entry : poses) {
                if (entry.clip == clip && entry.pitch == pose.pitch && entry.narrow == narrow) {
                    stance = &entry;
                    reuse = true;
                    break;
                }
            }
            if (!reuse) {
                constexpr std::size_t limit = 32;
                if (poses.size() < limit) poses.emplace_back();
                stance = &poses[next];
                next = (next + 1) % limit;
                stance->clip = nullptr;
                stance->pitch = pose.pitch;
                stance->narrow = narrow;
            }
        }
    }
    const auto skeleton = reuse
        ? SkeletonPose{pose.scale * body.hitbox_scale(), glm::angleAxis(pose.yaw, Vec3{0, 1, 0})}
        : this->skeleton(body, pose, scratch, Bones::Hitboxes);
    output = shapes_;
    for (std::size_t i = 0; i < shapeCount; ++i) {
        Vec3 localCenter;
        glm::dquat localOrientation;
        if (reuse) {
            localCenter = stance->local[i].translation;
            localOrientation = stance->local[i].orientation;
        } else {
            decompose_world(scratch.bones[attachments_[i].bone] * attachments_[i].frame,
                            localCenter, localOrientation);
            if (stance) stance->local[i] = {localCenter, localOrientation};
        }
        auto& shape = output[i];
        shape.center = pose.position + skeleton.yaw * (localCenter * skeleton.scale);
        shape.orientation = skeleton.yaw * localOrientation;
        shape.radius *= skeleton.scale;
        shape.halfLength *= skeleton.scale;
        shape.halfExtents *= skeleton.scale;
    }
    if (stance && !reuse) stance->clip = clip;
    return output;
}

std::span<const HitShape> DrillBodies::place_skulls(const ActorBody& body, const Pose& pose,
                                                    Shapes& output) const
{
    static_assert(shapeCount < 32);
    if (!skullMask_ || body.shape == BodyShape::sphere) return {};
    thread_local Scratch scratch;

    // Independent compact stance cache leaves the collision/full-place hot
    // path untouched. Its keys and lifetime checks are identical to place().
    struct Stance {
        const Clip* clip{};
        double pitch{};
        std::array<Joint, shapeCount> local;
    };
    const Clip* clip = nullptr;
    Stance* stance = nullptr;
    bool reuse = false;
    if (!pose.moving && !pose.airPhase && (pose.crouch == 0 || pose.crouch == 1) &&
        motion_ && (!body.motion || body.motion->empty() || drill_native_motion(*body.motion))) {
        clip = find_clip(motion_->clips, pose.crouch == 1 ? "crouch" : "stand",
                         weapon_suffix(body), scratch.keyBuf).second;
        if (clip && clip->frames == 1) {
            thread_local std::weak_ptr<const Motion> owner;
            thread_local std::vector<Stance> poses;
            thread_local std::size_t next = 0;
            if (owner.lock() != motion_) {
                poses.clear();
                next = 0;
                owner = motion_;
            }
            for (auto& entry : poses) {
                if (entry.clip == clip && entry.pitch == pose.pitch) {
                    stance = &entry;
                    reuse = true;
                    break;
                }
            }
            if (!reuse) {
                constexpr std::size_t limit = 32;
                if (poses.size() < limit) poses.emplace_back();
                stance = &poses[next];
                next = (next + 1) % limit;
                stance->clip = nullptr;
                stance->pitch = pose.pitch;
            }
        }
    }
    const auto skeleton = reuse
        ? SkeletonPose{pose.scale * body.hitbox_scale(), glm::angleAxis(pose.yaw, Vec3{0, 1, 0})}
        : this->skeleton(body, pose, scratch, Bones::Skulls);
    std::size_t count = 0;
    for_selected_shape(skullMask_, [&](unsigned i) {
        Vec3 localCenter;
        glm::dquat localOrientation;
        if (reuse) {
            localCenter = stance->local[count].translation;
            localOrientation = stance->local[count].orientation;
        } else {
            decompose_world(scratch.bones[attachments_[i].bone] * attachments_[i].frame,
                            localCenter, localOrientation);
            if (stance) stance->local[count] = {localCenter, localOrientation};
        }
        auto& shape = output[count++] = shapes_[i];
        shape.center = pose.position + skeleton.yaw * (localCenter * skeleton.scale);
        shape.orientation = skeleton.yaw * localOrientation;
        shape.radius *= skeleton.scale;
        shape.halfLength *= skeleton.scale;
        shape.halfExtents *= skeleton.scale;
    });
    if (stance && !reuse) stance->clip = clip;
    return std::span(output).first(count);
}

std::span<const HitShape> DrillBodies::place_from_bones(
    std::span<const glm::mat4> joints, const glm::mat4& model, double scale,
    Shapes& output, std::span<const std::string> boneNames) const
{
    const glm::dmat4 dmodel(model);
    output = shapes_;
    for (std::size_t i = 0; i < shapeCount; ++i) {
        std::size_t idx = attachments_[i].bone;
        if (!boneNames.empty()) {
            const auto& want = names_[idx];
            if (idx >= boneNames.size() || boneNames[idx] != want) {
                const auto found = std::ranges::find(boneNames, want);
                if (found == boneNames.end()) {
                    continue;
                }
                idx = static_cast<std::size_t>(found - boneNames.begin());
            }
        }
        if (idx >= joints.size()) {
            continue;
        }
        Vec3 center;
        glm::dquat orientation;
        decompose_world(dmodel * glm::dmat4(joints[idx]) * attachments_[i].frame,
                        center, orientation);
        auto& shape = output[i];
        shape.center = center;
        shape.orientation = orientation;
        shape.radius *= scale;
        shape.halfLength *= scale;
        shape.halfExtents *= scale;
    }
    return output;
}

std::optional<Vec3> DrillBodies::bone_center(const ActorBody& body, const Pose& pose,
                                             std::string_view bone) const
{
    if (body.shape == BodyShape::sphere) return std::nullopt;
    const auto index = std::ranges::find(names_, bone);
    if (index == names_.end()) return std::nullopt;
    thread_local Scratch scratch;
    const auto skeleton = this->skeleton(body, pose, scratch, Bones::All);
    return pose.position
        + skeleton.yaw * (Vec3(scratch.bones[index - names_.begin()][3]) * skeleton.scale);
}

}
