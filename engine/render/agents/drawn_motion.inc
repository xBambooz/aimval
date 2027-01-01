// Movement the game draws that AIMVAL only draws: never part of a pose the Duel server or a rewind
// hit-tests. Source: TP_Core_AnimGraph_v2, states Navigation > Jump/Fall and AdditiveActions.

namespace {

// BP "Stop Alpha Min" and "Stop Alpha Max" are both .25 in TP_Core_AnimGraph_v2, so the standing stop
// additive always has this weight.
constexpr float stop_weight = .25f;

float smooth01(double t)
{
    const float x = std::clamp(static_cast<float>(t), 0.f, 1.f);
    return x * x * (3 - 2 * x);
}

// A clip over every animated joint at a time in seconds, looped or held on its last frame.
std::vector<Joint> clip_joints(const DrawnMotion::Clip& clip, std::size_t count, double seconds, bool loop)
{
    const double u = clip.length > 0 ? seconds / clip.length : 0;
    const double frame = (loop ? u - std::floor(u) : std::clamp(u, 0., 1.)) * (clip.frames - 1);
    const auto i = std::min(static_cast<unsigned>(frame), clip.frames - 2);
    const auto f = std::clamp(static_cast<float>(frame - i), 0.f, 1.f);
    std::vector<Joint> out(count);
    for (std::size_t s = 0; s < count; ++s) {
        const auto& a = clip.keys[i * count + s];
        const auto& b = clip.keys[(i + 1) * count + s];
        out[s] = {glm::mix(a.translation, b.translation, f), nlerp(a.rotation, b.rotation, f)};
    }
    return out;
}

// Bones under `roots`, without the subtrees under `cut` (the game's branch filters).
std::array<bool, max_bones> branch_mask(std::span<const std::string> names, std::span<const int> parents,
    std::initializer_list<std::string_view> roots, std::initializer_list<std::string_view> cut)
{
    std::array<bool, max_bones> mask{};
    for (std::size_t i = 0; i < parents.size(); ++i) {
        const bool inherited = parents[i] >= 0 && mask[parents[i]];
        mask[i] = std::ranges::find(cut, names[i]) == cut.end() &&
            (inherited || std::ranges::find(roots, names[i]) != roots.end());
    }
    return mask;
}

// Layered bone blend with mesh space rotation: masked bones take `over`'s component rotation and local
// translation, the others keep their own component rotation.
void layer_pose(Pose& base, const Pose& over, std::span<const int> parents,
                const std::array<bool, max_bones>& mask, float weight)
{
    std::array<glm::quat, max_bones> from, top, out;
    const glm::quat identity{1, 0, 0, 0};
    for (std::size_t i = 0; i < parents.size(); ++i) {
        const int p = parents[i];
        auto& joint = base.joints[i];
        from[i] = (p >= 0 ? from[p] : identity) * joint.rotation;
        top[i] = (p >= 0 ? top[p] : identity) * over.joints[i].rotation;
        out[i] = mask[i] ? nlerp(from[i], top[i], weight) : from[i];
        joint.rotation = glm::normalize(glm::inverse(p >= 0 ? out[p] : identity) * out[i]);
        if (mask[i]) joint.translation = glm::mix(joint.translation, over.joints[i].translation, weight);
    }
}

// `pose` plus an additive clip frame. Local space: the delta rotates each joint. Mesh space: it rotates
// the joint's component rotation (ApplyMeshSpaceAdditive).
Pose add_pose(Pose pose, std::span<const Joint> delta, std::span<const unsigned> animated,
              std::span<const int> parents, float weight, bool mesh)
{
    const glm::quat identity{1, 0, 0, 0};
    std::array<glm::quat, max_bones> turn;
    turn.fill(identity);
    for (std::size_t s = 0; s < animated.size(); ++s) {
        const auto bone = animated[s];
        turn[bone] = nlerp(identity, delta[s].rotation, weight);
        pose.joints[bone].translation += delta[s].translation * weight;
    }
    std::array<glm::quat, max_bones> from, out;
    for (std::size_t i = 0; i < parents.size(); ++i) {
        const int p = parents[i];
        auto& joint = pose.joints[i];
        if (!mesh) {
            joint.rotation = glm::normalize(turn[i] * joint.rotation);
            continue;
        }
        from[i] = (p >= 0 ? from[p] : identity) * joint.rotation;
        out[i] = turn[i] * from[i];
        joint.rotation = glm::normalize(glm::inverse(p >= 0 ? out[p] : identity) * out[i]);
    }
    return pose;
}

// TP_Core_Jump_LB_Blendspace: a centre sample and four at 720 cm/s, linear between the three corners
// around the velocity (the triangles Unreal bakes for this layout), clamped at the diamond.
std::array<float, 5> jump_weights(glm::vec2 local)
{
    float x = std::abs(local.x) / 720.f, y = std::abs(local.y) / 720.f;
    if (const float sum = x + y; sum > 1) { x /= sum; y /= sum; }
    // centre, north, south, east, west
    return {1 - x - y, local.y >= 0 ? y : 0.f, local.y < 0 ? y : 0.f, local.x >= 0 ? x : 0.f,
            local.x < 0 ? x : 0.f};
}

} // namespace

void Rig::set_drawn(const nlohmann::json& doc)
{
    if (!locomotion_) return;
    auto out = std::make_shared<DrawnMotion>();
    const auto& drawn = doc.at("drawn");
    const float scale = drawn.value("tScale", 64.f);
    const auto clip = [&](const nlohmann::json& j) {
        DrawnMotion::Clip c;
        c.frames = j.at("frames").get<unsigned>();
        c.length = j.at("length").get<double>();
        c.keys = joints(base64(j.at("t").get<std::string>()), base64(j.at("q").get<std::string>()));
        for (auto& key : c.keys) key.translation /= scale;
        require(c.frames >= 2 && std::isfinite(c.length) && c.length > 0 &&
                c.keys.size() == std::size_t(c.frames) * animated_.size(), "Invalid drawn motion clip");
        return c;
    };
    for (const auto* name : {"stop", "landLower", "landUpper", "crouchLand", "jumpAdd", "crouchJumpAdd",
                             "crouchJump", "fall", "crouchFall", "meleeJumpAdd"}) {
        if (drawn.contains(name)) out->clips.emplace(name, clip(drawn.at(name)));
    }
    if (drawn.contains("jump")) {
        constexpr std::array names{"centre", "north", "south", "east", "west"};
        for (std::size_t i = 0; i < names.size(); ++i) out->jump[i] = clip(drawn.at("jump").at(names[i]));
    }
    // A weapon's own movement blendspaces (the Odin's legs and arms, the knife's arms).
    if (drawn.contains("holds")) {
        for (const auto& [hold, sets] : drawn.at("holds").items()) {
            auto merged = doc;
            merged.erase("drawn");
            for (const auto* part : {"legs", "upper"}) {
                if (sets.contains(part)) merged[part] = sets.at(part);
            }
            out->holds.emplace(hold, Locomotion::load(merged, animated_.size()));
        }
    }
    const auto timings = drawn.value("blends", nlohmann::json::object());
    for (const auto& [name, times] : timings.items()) {
        out->blends.emplace(name, std::pair{times.at(0).get<double>(), times.at(1).get<double>()});
    }
    const auto mask = [&](std::initializer_list<std::string_view> roots,
                          std::initializer_list<std::string_view> cut) {
        return branch_mask(names_, parents_, roots, cut);
    };
    out->upper = mask({"Spine1", "MasterWeaponAim"}, {});
    out->land_lower = mask({"Pelvis"}, {});
    out->land_upper = mask({"Splitter"}, {"Pelvis", "MasterWeaponAim", "R_WeaponPoint", "L_WeaponPoint"});
    out->stop = mask({"Splitter"}, {"MasterWeapon", "L_Clavicle", "R_Clavicle", "Pelvis",
                                    "L_IK_FootTarget", "R_IK_FootTarget", "IK_RootTarget"});
    drawn_ = std::move(out);
}

float Rig::drawn_action_weight(std::string_view name, double seconds) const
{
    if (drawn_) {
        if (const auto it = drawn_->blends.find(name); it != drawn_->blends.end()) {
            const double length = clip_duration(name);
            if (seconds < 0 || seconds >= length) return 0.f;
            const auto [in, out] = it->second;
            const double enter = in > 0 ? std::min(1., seconds / in) : 1.;
            const double exit = out > 0 ? std::min(1., (length - seconds) / out) : 1.;
            return static_cast<float>(std::min(enter, exit));
        }
    }
    return action_weight(name, seconds);
}

Pose Rig::air_pose(const Pose& still, bool jumping, bool crouched, std::string_view hold,
                   glm::vec2 local, double seconds) const
{
    const auto& clips = drawn_->clips;
    const auto* leg_name = crouched ? (jumping ? "crouchJump" : "crouchFall") : "fall";
    const auto* add_name = crouched ? "crouchJumpAdd"
        : hold.starts_with("melee") ? "meleeJumpAdd" : "jumpAdd";
    const bool blendspace = jumping && !crouched;
    if (blendspace ? drawn_->jump[0].frames == 0 : !clips.contains(leg_name)) return still;

    auto legs = still;
    const auto count = animated_.size();
    if (blendspace) {
        const auto weights = jump_weights(local);
        float total = 0;
        for (std::size_t i = 0; i < weights.size(); ++i) {
            if (weights[i] <= 0) continue;
            const auto sample = clip_joints(drawn_->jump[i], count, seconds, false);
            total += weights[i];
            const float share = weights[i] / total;
            for (std::size_t s = 0; s < count; ++s) {
                auto& joint = legs.joints[animated_[s]];
                joint = share >= 1 ? sample[s]
                    : Joint{glm::mix(joint.translation, sample[s].translation, share),
                            nlerp(joint.rotation, sample[s].rotation, share)};
            }
        }
    } else {
        // Takeoff clips hold their last frame, falls loop.
        const auto sample = clip_joints(clips.find(leg_name)->second, count, seconds, !jumping);
        for (std::size_t s = 0; s < count; ++s) legs.joints[animated_[s]] = sample[s];
    }
    auto upper = still;
    if (jumping) {
        if (const auto add = clips.find(add_name); add != clips.end()) {
            // The crouched jump additive plays at .3.
            upper = add_pose(still, clip_joints(add->second, count, seconds, false), animated_, parents_,
                             crouched ? .3f : 1.f, false);
        }
    }
    layer_pose(legs, upper, parents_, drawn_->upper, 1.f);
    legs.ground = still.ground;
    return legs;
}

void Rig::add_stop(Pose& pose, double seconds, float weight) const
{
    const auto found = drawn_->clips.find("stop");
    if (found == drawn_->clips.end() || weight <= 0 || seconds >= found->second.length) return;
    const auto moved = add_pose(pose, clip_joints(found->second, animated_.size(), seconds, false),
                                animated_, parents_, stop_weight * weight, true);
    layer_pose(pose, moved, parents_, drawn_->stop, 1.f);
}

void Rig::add_landing(Pose& pose, double seconds, bool crouched) const
{
    const auto add = [&](const char* name, const std::array<bool, max_bones>& mask) {
        const auto found = drawn_->clips.find(name);
        if (found == drawn_->clips.end()) return;
        // AdditiveActions: Conduit > JumpLand blends .05 s, back .2 s.
        const float weight = action_overlay_weight(seconds, found->second.length, .05, .2);
        if (weight <= 0) return;
        const auto moved = add_pose(pose, clip_joints(found->second, animated_.size(), seconds, false),
                                    animated_, parents_, weight, false);
        layer_pose(pose, moved, parents_, mask, 1.f);
    };
    if (crouched) {
        add("crouchLand", drawn_->land_upper);
    } else {
        add("landLower", drawn_->land_lower);
        add("landUpper", drawn_->land_upper);
    }
}
