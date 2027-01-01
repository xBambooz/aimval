// First person ability hands. Included in viewmodel.cpp, which owns the types used here.

std::array<std::filesystem::path, 6> Viewmodel::Impl::arms_pack_candidates(
    const std::string& filename) const
{
    const auto layered = FileLayers::upward(arms_asset_root).resolve(
        std::filesystem::path("content/viewmodels") / filename);
    return {arms_file_dir / filename,
            pack_root(arms_asset_root) / "viewmodels" / filename,
            layered.value_or(std::filesystem::path{}),
            arms_asset_root / "assets-local" / "content" / "viewmodels" / filename,
            arms_asset_root / "content-src" / "packs" / "viewmodels" / filename,
            arms_asset_root / "content-src" / "viewmodels" / filename};
}

const Viewmodel::Impl::AbilitySet* Viewmodel::Impl::ability_set(const std::string& agent,
                                                                const Rig& hands)
{
    // Clips resolve bone names once, so each hand skeleton gets its own set.
    const auto key = agent + (&hands == &arms ? std::string{} : "|" + loaded_arms_pack);
    if (const auto found = ability_sets.find(key); found != ability_sets.end()) {
        return found->second.get();
    }
    auto& slot = ability_sets[key];
    const auto filename = agent + "-abilities-player-arms.pack";
    std::error_code error;
    for (const auto& path : arms_pack_candidates(filename)) {
        if (path.empty() || !std::filesystem::is_regular_file(path, error)) continue;
        try {
            const auto pack = assets::read_pack(path);
            const auto stem = "aim-viewmodel/" + path.stem().string();
            const auto manifest = parse(blob(pack, stem + ".json"));
            const auto bytes = blob(pack, stem + ".bin").bytes;
            auto set = std::make_unique<AbilitySet>();
            set->montages = read_montages(manifest.at("montages"));
            if (manifest.contains("prop")) {
                const auto& spec = manifest.at("prop");
                set->prop_rig = read_rig(spec.at("skeleton"));
                set->prop_socket = spec.at("socket").get<std::string>();
                const auto& q = spec.at("rotation");
                set->prop_rotation = glm::quat{q.at(3).get<float>(), q.at(0).get<float>(),
                                               q.at(1).get<float>(), q.at(2).get<float>()};
                const auto materials = materials_from(device.Get(), set->textures, pack, spec,
                                                      json::array({json::object()}), true);
                set->prop = mesh(device.Get(), manifest, bytes, "prop", set->prop_rig, false,
                                 materials);
            }
            // A clip belongs to the hands or to the prop, by the list that plays it.
            const auto load = [&](const std::vector<MontageSegment>& segments, const Rig& rig,
                                  std::map<std::string, PackedClip, std::less<>>& into) {
                for (const auto& segment : segments) {
                    if (into.contains(segment.clip)) continue;
                    into.emplace(segment.clip,
                                 read_packed_clip(manifest, bytes, segment.clip,
                                                  manifest.at("clips").at(segment.clip), rig, false));
                }
            };
            for (const auto& [name, montage] : set->montages) {
                load(montage.segments, hands, set->hands);
                if (set->prop) load(montage.prop, set->prop_rig, set->props);
            }
            slot = std::move(set);
            return slot.get();
        } catch (const std::exception& exception) {
            av::log(LogLevel::warning,
                    "1P abilities unavailable (" + filename + "): " + exception.what());
        }
    }
    av::log(LogLevel::warning, "1P abilities: no usable " + filename);
    return nullptr;
}

void Viewmodel::Impl::pose_ability(const ViewmodelInput& input, const Rig& hands_rig, Pose& hands,
                                   EvaluatedPose& pose)
{
    const auto& play = input.ability;
    if (!play.active()) return;
    const auto* set = ability_set(play.montage.substr(0, play.montage.find('.')), hands_rig);
    if (!set) return;
    const auto found = set->montages.find(play.montage);
    if (found == set->montages.end()) return;
    const auto& montage = found->second;
    if (montage_finished(montage, play.seconds)) return;
    const auto frame = montage_frame(montage.segments, montage.loop_from,
                                     play.seconds * montage.rate);
    if (!frame) return;
    const float weight = montage_weight(montage, play.seconds);
    auto target = hands;
    set->hands.at(frame->segment->clip).sample(frame->seconds, target);
    if (const auto outgoing = outgoing_montage_frame(set->montages, play, weight)) {
        set->hands.at(outgoing->segment->clip).sample(outgoing->seconds, hands);
    }
    blend_pose(hands, target, weight);
    pose.ability = set;
    if (!set->prop) return;
    const auto held = montage_frame(montage.prop, montage.prop_loop_from,
                                    play.seconds * montage.prop_rate);
    if (!held) return;
    auto prop = set->prop_rig.bind;
    set->props.at(held->segment->clip).sample(held->seconds, prop);
    pose.prop = set->prop_rig.world(prop);
}

void Viewmodel::Impl::report_ability_notifies(const ViewmodelInput& input, const Rig& hands_rig,
                                              EvaluatedPose& pose)
{
    ability_notifies_.clear();
    const auto* set = static_cast<const AbilitySet*>(pose.ability);
    socket_hands_ = pose.kaw.empty() ? arms.world(arms.bind) : pose.kaw;
    if (pose.kaw.empty() && !pose.aw.empty()) socket_hands_ = pose.aw;
    socket_hands_rig_ = hands_rig;
    socket_mount_ = pose.mount;
    socket_prop_.clear();
    socket_prop_rig_ = {};
    if (!set) return;
    if (set->prop && !pose.prop.empty()) {
        const int socket = hands_rig.index(set->prop_socket);
        if (socket >= 0 && static_cast<std::size_t>(socket) < socket_hands_.size()) {
            socket_prop_ = pose.prop;
            socket_prop_rig_ = set->prop_rig;
            socket_prop_mount_ = pose.mount * socket_hands_[static_cast<std::size_t>(socket)] *
                glm::mat4_cast(set->prop_rotation);
            pose.prop_mount = socket_prop_mount_;
        } else {
            pose.prop.clear(); // No socket to hold it.
        }
    }
    const auto found = set->montages.find(input.ability.montage);
    if (found == set->montages.end()) return;
    const auto& montage = found->second;
    if (input.ability.serial != ability_serial_) {
        ability_serial_ = input.ability.serial;
        ability_reported_ = -1.f;
    }
    const float until = input.ability.seconds * montage.rate;
    montage_notifies(montage, ability_reported_, until, [&](const MontageNotify& n, float late) {
        vm::AbilityNotify out{.montage = found->first, .name = n.name, .asset = n.asset,
                              .socket = n.socket, .kind = n.kind, .time = n.time,
                              .duration = n.duration, .late = late,
                              .serial = input.ability.serial};
        if (const auto at = ability_socket(n.socket)) out.transform = *at;
        ability_notifies_.push_back(out);
    });
    ability_reported_ = std::max(ability_reported_, until);
}
