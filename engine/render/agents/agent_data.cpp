#include "agent_data.hpp"
#include "av/core/agent_shoulders.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/log.hpp"


#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <set>
#include <stdexcept>

namespace av::agents {

std::filesystem::path find_packs(const std::filesystem::path& root)
{
    namespace fs = std::filesystem;
    const auto with_rig = [](const fs::path& folder) {
        return fs::is_regular_file(folder / "rig.pack") ? folder : fs::path{};
    };
#ifdef _WIN32
    const auto configured = _wgetenv(L"AIMVAL_CONTENT");
#else
    const auto configured = std::getenv("AIMVAL_CONTENT");
#endif
    if (configured) {
        if (auto folder = with_rig(fs::path(configured) / "agents"); !folder.empty()) {
            return folder;
        }
    }
    for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
        if (auto folder = with_rig(pack_root(dir) / "agents"); !folder.empty()) {
            return folder;
        }
        if (auto folder = with_rig(dir / "content/agents"); !folder.empty()) {
            return folder;
        }
        // Same asset layer map skins use: AIMVAL_ASSETS, else the repo's assets-local.
        if (const auto rig = FileLayers::from_content(dir).resolve("content/agents/rig.pack")) {
            return rig->parent_path();
        }
        if (dir == dir.root_path()) {
            break;
        }
    }
    return {};
}

std::filesystem::path find_model_pack(const std::filesystem::path& root,
    const std::filesystem::path& rig_folder, std::string_view look)
{
    if (look.empty() || look.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") != look.npos)
        return {};
    const auto filename = std::string(look) + ".pack";
    const auto path = rig_folder / filename;
    std::error_code error;
    if (std::filesystem::is_regular_file(path, error)) return path;
    return FileLayers::upward(root).resolve(std::filesystem::path("content/agents") / filename)
        .value_or(std::filesystem::path{});
}

namespace {

using nlohmann::json;
using Bytes = std::span<const std::byte>;

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

const assets::PackedBlob& blob(const assets::Pack& pack, std::string_view name)
{
    const auto entry = std::ranges::find(pack.blobs, name, &assets::PackedBlob::name);
    require(entry != pack.blobs.end(), "Missing agent pack blob");
    return *entry;
}

json parse(Bytes bytes)
{
    const auto* start = reinterpret_cast<const char*>(bytes.data());
    return json::parse(start, start + bytes.size());
}

Bytes range(Bytes bytes, std::size_t offset, std::size_t length)
{
    require(offset <= bytes.size() && length <= bytes.size() - offset, "Invalid agent byte range");
    return bytes.subspan(offset, length);
}

template<class T>
T read(Bytes bytes, std::size_t index)
{
    T value;
    const auto source = range(bytes, index * sizeof(T), sizeof(T));
    std::memcpy(&value, source.data(), sizeof(T));
    return value;
}

Bytes part(Bytes data, const json& desc)
{
    return range(data, desc.at(0).get<unsigned>(), desc.at(1).get<unsigned>());
}

// port: app/site/next/js/CnrSARj_.js (beautified 3707-3725, 4529-4537) @f74986c
std::vector<std::byte> base64(const std::string& encoded)
{
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<std::byte> bytes;
    unsigned value = 0, available = 0;
    for (const char c : encoded) {
        if (c == '=') {
            break;
        }
        const auto digit = alphabet.find(c);
        require(digit != alphabet.npos, "Invalid agent base64");
        value = value * 64 + static_cast<unsigned>(digit);
        available += 6;
        if (available >= 8) {
            available -= 8;
            bytes.push_back(std::byte((value >> available) & 0xff));
        }
    }
    return bytes;
}

template<class T, unsigned N>
glm::vec<N, float> vector(Bytes bytes, unsigned index, float divisor)
{
    glm::vec<N, float> result;
    for (unsigned i = 0; i < N; ++i) {
        result[i] = read<T>(bytes, index * N + i) / divisor;
    }
    return result;
}

std::vector<Joint> joints(Bytes pos, Bytes rot, float position_scale = 1.f)
{
    require(pos.size() % 6 == 0 && rot.size() % 8 == 0 && pos.size() / 6 == rot.size() / 8,
            "Invalid agent joint arrays");
    std::vector<Joint> result;
    for (unsigned i = 0; i < pos.size() / 6; ++i) {
        const auto q = vector<std::int16_t, 4>(rot, i, 32767);
        result.push_back({vector<std::int16_t, 3>(pos, i, position_scale), {q.w, q.x, q.y, q.z}});
    }
    return result;
}

glm::quat nlerp(glm::quat a, glm::quat b, float t)
{
    return glm::normalize(a + ((glm::dot(a, b) < 0 ? -b : b) - a) * t);
}

assets::Texture image(assets::Pack& pack, std::string_view name,
                      std::array<unsigned, 3> fallback, bool srgb)
{
    const auto entry = std::ranges::find(pack.images, name, &assets::PackedImage::name);
    if (entry != pack.images.end()) {
        return entry->texture;
    }
    return {assets::TextureFormat::rgba8, srgb, {{1, 1, {
        std::uint8_t(fallback[0]), std::uint8_t(fallback[1]), std::uint8_t(fallback[2]), 255}}}};
}

// The select_*_clip functions fall back silently because they run per frame and per server tick,
// so name every substitute once here instead.
std::string_view fire_action_class(std::string_view weapon)
{
    const auto cls = weapon_action_class(weapon);
    if (cls == "compact") return "luger";
    if (cls == "battlerifle") return "ak";
    if (weapon.find("headhunter") != weapon.npos) return "headhunter";
    return cls;
}

void report_missing_actions(const Rig& rig)
{
    // One weapon per action class; see weapon_action_class.
    constexpr std::string_view weapons[] = {"vandal", "phantom", "bulldog", "guardian", "warden",
        "classic", "frenzy", "ghost", "sheriff", "shorty", "bandit", "spectre", "stinger", "ares",
        "odin", "operator", "marshal", "outlaw", "bucky", "judge", "melee"};
    const auto report = [](std::string_view asked, const std::string& used) {
        if (used != asked) {
            av::log_once(av::LogLevel::warning, "rig.pack: no " + std::string(asked) + " clip, using " +
                (used.empty() ? std::string("no clip") : used));
        }
    };
    for (const auto weapon : weapons) {
        const auto cls = std::string(weapon_action_class(weapon));
        if (cls == "melee") {
            for (unsigned combo = 0; combo < 4; ++combo) {
                report("attack:melee" + std::to_string(combo + 1),
                       select_melee_attack_clip(rig, combo, false, {}));
            }
            report("attack:melee_alt", select_melee_attack_clip(rig, 0, true, {}));
            report("equip:melee", select_equip_clip(rig, weapon, false));
            continue;
        }
        report("reload:" + cls, select_reload_clip(rig, weapon));
        report("equip:" + cls, select_equip_clip(rig, weapon, false));
        const auto fire = std::string(fire_action_class(weapon));
        report("fire:" + fire, select_fire_clip(rig, weapon, false));
        if (fire == "boltsniper" || fire == "doublesniper" || fire == "leversniper") {
            report("firezoomed:" + fire, select_fire_clip(rig, weapon, true));
        }
    }
}

}

// port: app/site/next/js/CnrSARj_.js (beautified 4529-4549, 5463-5487) @f74986c
std::uint64_t Rig::pose_key(const std::filesystem::path& file)
{
    const assets::SourceFile source{"rig.pack", file};
    return assets::hash_sources({&source, 1});
}

Rig::Rig(const std::filesystem::path& file) : pose_key_(pose_key(file))
{
    auto pack = assets::read_pack(file);
    const auto description = parse(blob(pack, "rig.json").bytes);
    model_bytes_ = blob(pack, "models.bin").bytes;
    const auto& bind = description.at("bind");
    parents_ = bind.at("parents").get<std::vector<int>>();
    animated_ = description.at("animated").get<std::vector<unsigned>>();
    const auto names = description.at("names").get<std::vector<std::string>>();
    const auto defaults = joints(base64(bind.at("t")), base64(bind.at("q")));
    const auto head = std::ranges::find(names, "Head");
    const auto weapon = std::ranges::find(names, "R_WeaponPoint");
    require(parents_.size() == defaults.size() && parents_.size() == names.size() &&
            head != names.end() && weapon != names.end() && parents_.size() <= max_bones,
            "Invalid agent skeleton");
    head_ = static_cast<unsigned>(head - names.begin());
    weapon_bone_ = static_cast<unsigned>(weapon - names.begin());
    names_ = names;
    const auto index = [&](std::string_view name) {
        return static_cast<unsigned>(std::ranges::find(names, name) - names.begin());
    };
    support_ = {index("L_Shoulder"), index("L_Elbow"), index("L_Hand"), index("L_Hand_IKpv_IUE"),
                index("L_Middle1"), index("L_Middle2"), index("L_Middle3")};
    right_shoulder_ = index("R_Shoulder");
    if (description.contains("navigation")) {
        locomotion_ = Locomotion::load(description.at("navigation"), animated_.size());
    }
    for (std::size_t i = 0; i < parents_.size(); ++i) {
        require(parents_[i] >= -1 && parents_[i] < static_cast<int>(i), "Invalid agent parent");
    }
    for (const auto bone : animated_) {
        require(bone < parents_.size(), "Invalid animated agent bone");
        const std::string_view bname = names[bone];
        const bool lower = bname == "Skeleton" || bname == "Root" || bname == "Splitter" ||
            bname == "IK_RootTarget" || bname == "Pelvis" || bname == "L_Hip" ||
            bname == "L_Knee" || bname == "L_Knee_Ndl" || bname == "L_Foot" ||
            bname == "L_Toe" || bname == "L_IK_FootTarget" || bname == "L_Foot_IKpv_IUE" ||
            bname == "R_Hip" || bname == "R_Knee" || bname == "R_Knee_Ndl" ||
            bname == "R_Foot" || bname == "R_Toe" || bname == "R_IK_FootTarget" ||
            bname == "R_Foot_IKpv_IUE";
        if (!lower) {
            upper_body_.push_back(bone);
        }
    }
    const auto neck = parents_[head_];
    require(neck >= 0 && parents_[neck] >= 0, "Invalid agent neck hierarchy");
    const auto chest = parents_[neck];
    for (unsigned i = 0; i < parents_.size(); ++i) {
        head_correction_[i] = i == head_ ? 1.f : int(i) == neck ? 2.f / 3 : int(i) == chest
            ? 1.f / 3 : parents_[i] >= 0 ? head_correction_[parents_[i]] : 0;
    }
    // Match upstream-drills.json pitchBones so the 3P upper body, head, and arms pitch
    // identically to DrillBodies (spine + neck + head = 1.0, spine1..4 + clavicle = 1.0).
    constexpr std::pair<std::string_view, float> pitch_chain[] = {
        {"Spine1", 0.12f}, {"Spine2", 0.14f}, {"Spine3", 0.17f}, {"Spine4", 0.17f},
        {"Neck", 0.20f}, {"Head", 0.20f}, {"L_Clavicle", 0.40f}, {"R_Clavicle", 0.40f}
    };
    for (const auto& [bone_name, weight] : pitch_chain) {
        const auto found = std::ranges::find(names, bone_name);
        if (found == names.end()) {
            continue;
        }
        const auto root_idx = static_cast<unsigned>(found - names.begin());
        PitchBone pb{root_idx, weight, {root_idx}};
        for (unsigned j = root_idx + 1; j < parents_.size(); ++j) {
            for (int p = parents_[j]; p >= static_cast<int>(root_idx); p = parents_[p]) {
                if (p == static_cast<int>(root_idx)) {
                    pb.descendants.push_back(j);
                    break;
                }
            }
        }
        pitch_bones_.push_back(std::move(pb));
    }
    std::ranges::sort(pitch_bones_, {}, &PitchBone::index);
    std::ranges::copy(defaults, bind_.joints.begin());
    inverse_bind_.resize(parents_.size());
    matrices(bind_, inverse_bind_);
    for (auto& matrix : inverse_bind_) {
        matrix = glm::inverse(matrix);
    }
    const auto field_bytes = [&](const json& obj, const char* key,
                                 std::vector<std::byte>& decoded) -> Bytes {
        const auto& value = obj.at(key);
        if (value.is_array()) return part(model_bytes_, value);
        decoded = base64(value.get<std::string>());
        return decoded;
    };
    for (const auto& [name, base] : description.at("bases").items()) {
        // openVaim 1.5.0 stores base poses as [offset, length] parts of models.bin like tracks.
        std::vector<std::byte> decoded_t, decoded_q;
        const auto pose = joints(field_bytes(base, "t", decoded_t), field_bytes(base, "q", decoded_q));
        bases_.emplace(name, expand_base(pose));
    }
    // Some crouch holds (the Battle Rifle's full body CrouchIdlePose) keep the hips at standing height. As in
    // the game's layered blend, the hips come from the crouching legs and the upper body keeps its mesh rotation.
    for (auto& [name, pose] : bases_) {
        const auto colon = name.find(':');
        if (!name.starts_with("crouch") || colon == name.npos) continue;
        const auto vandal = bases_.find(name.substr(0, colon) + ":vandal");
        const auto splitter = index("Splitter");
        if (vandal == bases_.end() || splitter >= parents_.size() ||
            pose.joints[splitter].translation.z - vandal->second.joints[splitter].translation.z < 20.f) continue;
        const auto source = pose.joints[splitter].rotation;
        pose.joints[splitter] = vandal->second.joints[splitter];
        const auto keep = glm::inverse(pose.joints[splitter].rotation) * source;
        for (const auto child : {index("Spine1"), index("MasterWeaponAim")}) {
            if (child < parents_.size() && parents_[child] == int(splitter)) {
                pose.joints[child].rotation = glm::normalize(keep * pose.joints[child].rotation);
            }
        }
    }
    for (const auto& [name, track] : description.at("tracks").items()) {
        auto moving = track.at("moving").get<std::vector<unsigned>>();
        for (auto& bone : moving) {
            require(bone < animated_.size(), "Invalid agent track bone");
            bone = animated_[bone];
        }
        std::vector<std::byte> decoded_t, decoded_q;
        const auto position_scale = track.value("positionScale", 1.f);
        require(std::isfinite(position_scale) && position_scale > 0, "Invalid agent track position scale");
        auto samples = joints(field_bytes(track, "t", decoded_t),
                              field_bytes(track, "q", decoded_q), position_scale);
        tracks_.emplace(name, Track{std::move(moving), std::move(samples)});
    }
    for (const auto& [name, clip] : description.at("clips").items()) {
        const auto track_name = clip.value("track", std::string{});
        const auto* track = track_name.empty() ? nullptr : &tracks_.at(track_name);
        const auto frames = clip.at("frames").get<unsigned>();
        require(!track || track->frames.size() == std::size_t(frames) * track->moving.size(),
                "Invalid agent track size");
        Clip entry{frames, clip.at("duration"), clip.at("ground"),
                   &bases_.at(clip.at("base").get<std::string>()), track, clip.value("once", false)};
        if (clip.contains("montage")) {
            const auto& montage = clip.at("montage");
            const auto space = montage.at("space").get<std::string>();
            require(space == "absolute" || space == "local" || space == "mesh_rotation",
                    "Invalid agent montage space");
            entry.action_space = space == "local" ? ActionSpace::local :
                space == "mesh_rotation" ? ActionSpace::mesh_rotation : ActionSpace::absolute;
            entry.sample_rate = montage.at("sampleRate");
            entry.blend_in = montage.at("blendIn");
            entry.blend_out = montage.at("blendOut");
            entry.exponential_out = montage.value("exponentialOut", false);
            require(entry.once && track && frames > 1 &&
                    std::isfinite(entry.sample_rate) && entry.sample_rate > 0 &&
                    std::isfinite(entry.duration) && entry.duration > 0 &&
                    std::isfinite(entry.blend_in) && entry.blend_in >= 0 &&
                    std::isfinite(entry.blend_out) && entry.blend_out >= 0,
                    "Invalid agent montage timing");
        }
        clips_.emplace(name, entry);
    }
    for (auto& [name, clip] : clips_) {
        const auto upper = clips_.find("upper:" + name.substr(0, name.find(':')));
        if (upper != clips_.end()) clip.upper = &upper->second;
    }
    if (description.contains("navigation") && description.at("navigation").contains("drawn")) {
        set_drawn(description.at("navigation"));
    }
    fallback_ = {{"phoenix", description.at("phoenix")}, {"bot", description.at("bot")}};
    report_missing_actions(*this);
}

Pose Rig::expand_base(std::span<const Joint> joints) const
{
    require(joints.size() == animated_.size(), "Invalid agent base pose size");
    auto pose = bind_;
    for (std::size_t i = 0; i < joints.size(); ++i) pose.joints[animated_[i]] = joints[i];
    return pose;
}

void Rig::add_clips(const nlohmann::json& pack)
{
    for (const auto& [name, clip] : pack.at("clips").items()) {
        const auto key = "death:" + name;
        require(!clips_.contains(key), "Duplicate death clip");
        const auto& base = clip.at("base");
        const auto pose = expand_base(joints(base64(base.at("t")), base64(base.at("q"))));
        auto moving = clip.at("moving").get<std::vector<unsigned>>();
        for (auto& bone : moving) {
            require(bone < animated_.size(), "Invalid death track bone");
            bone = animated_[bone];
        }
        auto samples = joints(base64(clip.at("t")), base64(clip.at("q")));
        const auto frames = clip.at("frames").get<unsigned>();
        const auto duration = clip.at("duration").get<double>();
        require(frames > 0 && duration > 0 && std::isfinite(duration) &&
                samples.size() == std::size_t(frames) * moving.size(),
                "Invalid death track size");
        const auto hide = clip.at("hideGun").is_null() ? std::array<double, 2>{0, 0}
            : clip.at("hideGun").get<std::array<double, 2>>();
        const auto settle = clip.at("settle").get<double>();
        auto& stored_base = bases_.emplace(key, pose).first->second;
        auto& stored_track = tracks_.emplace(key, Track{std::move(moving), std::move(samples)}).first->second;
        const auto upper = clips_.find("upper:death");
        clips_.emplace(key, Clip{frames, duration, 0, &stored_base, &stored_track, true,
                                 upper == clips_.end() ? nullptr : &upper->second});
        death_info_.emplace(key, DeathInfo{settle, hide});
    }
}

bool Rig::has_death_clip(std::string_view name) const
{
    return death_info_.contains(std::string("death:") + std::string(name));
}

bool Rig::death_hides_gun(std::string_view name, double age) const
{
    const auto it = death_info_.find(std::string("death:") + std::string(name));
    return it != death_info_.end() && age >= it->second.hide_gun[0] && age < it->second.hide_gun[1];
}

namespace {

struct MeshParts {
    Bytes pos, nrm, uv, joints, weights, indices;
};

MeshParts packed_mesh_parts(Bytes data, std::span<const unsigned, 6> at,
                            unsigned count, unsigned tris)
{
    require(count <= 65536 && tris <= data.size() / 6, "Invalid agent mesh size");
    return {range(data, at[0], count * 6), range(data, at[1], count * 3),
            range(data, at[2], count * 4), range(data, at[3], count * 4),
            range(data, at[4], count * 4), range(data, at[5], std::size_t(tris) * 6)};
}

void decode_mesh(const MeshParts& parts, bool phoenix, std::size_t bone_count,
                 std::vector<Vertex>& vertices, std::vector<std::uint16_t>& triangles)
{
    const auto& [pos, nrm, uv, joints, weights, indices] = parts;
    const auto count = pos.size() / 6;
    require(count > 0 && indices.size() % 6 == 0, "Invalid agent vertex or index count");
    vertices.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        const auto bones = read<std::array<std::uint8_t, 4>>(joints, i);
        for (const auto bone : bones) {
            require(bone < bone_count, "Invalid agent skin joint");
        }
        vertices.push_back({vector<std::int16_t, 3>(pos, i, phoenix ? 1.f : 10.f),
            phoenix ? vector<std::int16_t, 3>(nrm, i, 32767)
                    : vector<std::int8_t, 3>(nrm, i, 127),
            vector<std::uint16_t, 2>(uv, i, 65535), bones,
            vector<std::uint8_t, 4>(weights, i, 255)});
    }
    triangles.reserve(indices.size() / 2);
    // port: app/site/next/js/CnrSARj_.js (beautified 5421-5427) @f74986c
    for (unsigned i = 0; i < indices.size() / 2; i += 3) {
        for (const unsigned corner : {0, 2, 1}) {
            const auto index = read<std::uint16_t>(indices, i + corner);
            require(index < count, "Invalid agent triangle index");
            triangles.push_back(index);
        }
    }
}

BodyLods load_body_lods(const assets::Pack& pack, const Mesh& base)
{
    // Authored levels share the base bind palette, UV atlas and materials. Layout offsets
    // point to positions, normals, UVs, joints, weights and indices in body-lods.bin.
    const auto manifest = std::ranges::find(pack.blobs, "body-lods.json", &assets::PackedBlob::name);
    if (manifest == pack.blobs.end()) return {};
    const auto doc = parse(manifest->bytes);
    const auto center = doc.at("center").get<std::array<float, 3>>();
    BodyLods result{{center[0], center[1], center[2]}, doc.at("radius").get<float>()};
    require(result.radius > 0 && std::isfinite(result.radius) &&
            std::ranges::all_of(center, [](float value) { return std::isfinite(value); }),
            "Invalid agent LOD sphere");
    const auto data = Bytes(blob(pack, "body-lods.bin").bytes);
    const auto& levels = doc.at("levels");
    require(levels.is_array() && !levels.empty(), "Missing agent LOD levels");
    float previous_size = std::numeric_limits<float>::infinity();
    float previous_leave = previous_size;
    auto previous_tris = base.indices.size() / 3;
    for (const auto& entry : levels) {
        BodyLods::Level level{entry.at("screenSize").get<float>(), entry.at("hysteresis").get<float>()};
        const auto leave = level.screen_size - level.hysteresis;
        const auto tris = entry.at("tris").get<unsigned>();
        require(std::isfinite(level.screen_size) && level.screen_size < previous_size &&
                level.hysteresis >= 0 && leave > 0 && leave < previous_leave &&
                tris > 0 && tris < previous_tris, "Invalid agent LOD transition or triangle count");
        const auto layout = entry.at("layout").get<std::array<unsigned, 6>>();
        decode_mesh(packed_mesh_parts(data, layout, entry.at("verts").get<unsigned>(), tris),
                    false, base.inverse_bind.size(), level.vertices, level.indices);
        result.levels.push_back(std::move(level));
        previous_size = result.levels.back().screen_size;
        previous_leave = leave;
        previous_tris = tris;
    }
    return result;
}

}

// port: app/site/next/js/CnrSARj_.js (beautified 4514-4528, 5210-5228, 5036-5050) @f74986c
Mesh Rig::mesh(const std::filesystem::path& file, BodyLods* lods) const
{
    auto pack = assets::read_pack(file);
    const auto agent = parse(blob(pack, "mesh.json").bytes);
    Mesh result;
    MeshParts parts;
    bool phoenix = false;
    if (agent.contains("layout")) {
        const auto data = Bytes(blob(pack, "mesh.bin").bytes);
        const auto at = agent.at("layout").get<std::array<unsigned, 7>>();
        require(data.size() == at[6] + inverse_bind_.size() * sizeof(glm::mat4),
                "Invalid agent mesh size");
        parts = packed_mesh_parts(data, std::span(at).first<6>(), agent.at("verts").get<unsigned>(),
                                  agent.at("tris").get<unsigned>());
        for (unsigned i = 0; i < inverse_bind_.size(); ++i) {
            result.inverse_bind.push_back(read<glm::mat4>(data.subspan(at[6]), i));
        }
    } else {
        const auto id = agent.at("mesh").get<std::string>();
        phoenix = id == "phoenix";
        const auto& desc = fallback_.at(id);
        parts = {part(model_bytes_, desc.at("pos")), part(model_bytes_, desc.at("nrm")),
                 part(model_bytes_, desc.at("uv")), part(model_bytes_, desc.at("skinIndex")),
                 part(model_bytes_, desc.at("skinWeight")), part(model_bytes_, desc.at("idx"))};
        result.inverse_bind = inverse_bind_;
    }
    decode_mesh(parts, phoenix, inverse_bind_.size(), result.vertices, result.indices);
    result.albedo = image(pack, "albedo", agent.value("mean", std::array{80u, 67u, 63u}), true);
    result.orm = image(pack, "orm", {255, 204, 0}, false);
    if (std::ranges::find(pack.images, "mask", &assets::PackedImage::name) != pack.images.end()) {
        result.mask = image(pack, "mask", {0, 0, 0}, false);
    }
    if (agent.contains("headEffect")) {
        const auto matrix = agent.at("headEffect").get<std::array<float, 16>>();
        require(std::ranges::all_of(matrix, [](float value) { return std::isfinite(value); }),
                "Invalid agent head effect transform");
        result.head_effect = glm::make_mat4(matrix.data());
    }
    if (lods) {
        *lods = {};
        try {
            *lods = load_body_lods(pack, result);
        } catch (const std::exception& error) {
            av::log(av::LogLevel::warning, "Ignoring agent LODs in " + file.string() + ": " + error.what());
        }
    }
    return result;
}

// port: app/site/next/js/CnrSARj_.js (beautified 5272-5350, 5848-5881) @f74986c
std::optional<glm::vec3> weapon_muzzle(std::span<const Mesh> parts)
{
    glm::vec3 low(std::numeric_limits<float>::max()), high(std::numeric_limits<float>::lowest());
    for (const auto& part : parts) {
        for (const auto& vertex : part.vertices) {
            low = glm::min(low, vertex.position);
            high = glm::max(high, vertex.position);
        }
    }
    const auto size = high - low;
    if (!(size.x >= 0) || std::max({size.x, size.y, size.z}) <= 0) {
        return std::nullopt;
    }
    const int axis = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
    const bool far_high = std::abs(high[axis]) >= std::abs(low[axis]);
    const float tip = far_high ? high[axis] : low[axis];
    const float slab = size[axis] * .04f;
    glm::vec3 sum{};
    unsigned count = 0;
    for (const auto& part : parts) {
        for (const auto& vertex : part.vertices) {
            if (std::abs(vertex.position[axis] - tip) <= slab) {
                sum += vertex.position;
                ++count;
            }
        }
    }
    if (!count) {
        return std::nullopt;
    }
    auto muzzle = sum / float(count);
    muzzle[axis] = tip;
    return muzzle;
}


bool weapon_mesh_has_surface(std::span<const Mesh> parts)
{
    std::size_t intact = 0;
    std::size_t collapsed = 0;
    for (const auto& mesh : parts) {
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
            const auto a = mesh.vertices[mesh.indices[i]].position;
            const auto b = mesh.vertices[mesh.indices[i + 1]].position;
            const auto c = mesh.vertices[mesh.indices[i + 2]].position;
            const auto area = glm::cross(b - a, c - a);
            if (glm::dot(area, area) > 0.f) ++intact;
            else ++collapsed;
        }
    }
    return intact > collapsed;
}

std::vector<Mesh> Rig::weapon(const std::filesystem::path& file,
                              [[maybe_unused]] const std::filesystem::path& material_file) const
{
    auto pack = assets::read_pack(file);
    const auto description = parse(blob(pack, "mesh.json").bytes);
    const auto& attach = description.at("attach");
    const auto q = attach.at("q").get<std::array<float, 4>>();
    const auto t = attach.at("t").get<std::array<float, 3>>();
    const glm::quat rotation{q[3], q[0], q[1], q[2]};
    // Guns sit on R_WeaponPoint unshifted; packs imported before that stored a Vandal trigger offset.
    // Only the melee mount (rotated, no X) keeps its offset.
    const bool melee_mount = q[0] == 0.f;
    const glm::vec3 translation = melee_mount ? glm::vec3{t[0], t[1], t[2]} : glm::vec3{0.f};
    const bool bundled = !description.contains("parts");
    const auto parts = bundled ? json::array({description}) : description.at("parts");
    const Bytes bytes = bundled ? Bytes(model_bytes_) : Bytes(blob(pack, "mesh.bin").bytes);
    const auto pos_scale = description.value("posScale", 10.f);
    const auto uv_max = description.value("uvMax", 1.f);
    std::vector<Mesh> meshes;
    for (const auto& desc : parts) {
        const auto count = desc.at("verts").get<unsigned>();
        const auto tris = desc.at("tris").get<unsigned>();
        require(count <= 65536 && tris <= bytes.size() / 6 && count && tris,
                "Invalid agent weapon mesh size");
        const auto field = [&](const char* name, unsigned length) {
            return bundled ? part(bytes, desc.at(name))
                           : range(bytes, desc.at(name).get<unsigned>(), length);
        };
        const auto pos = field("pos", count * 6), nrm = field("nrm", count * 6);
        const auto uv = field("uv", count * 4), idx = field("idx", tris * 6);
        auto& mesh = meshes.emplace_back();
        for (unsigned i = 0; i < count; ++i) {
            const auto p = rotation * vector<std::int16_t, 3>(pos, i, pos_scale) + translation;
            const auto n = rotation * vector<std::int16_t, 3>(nrm, i, 32767);
            mesh.vertices.push_back({p, n, vector<std::uint16_t, 2>(uv, i, 65535) * uv_max,
                                     {std::uint8_t(weapon_bone_), 0, 0, 0}, {1, 0, 0, 0}});
        }
        for (unsigned i = 0; i < tris * 3; i += 3) {
            for (const unsigned corner : {0, 2, 1}) {
                const auto index = read<std::uint16_t>(idx, i + corner);
                require(index < count, "Invalid agent weapon index");
                mesh.indices.push_back(index);
            }
        }
        const auto name = bundled ? "albedo" :
            desc.at("texture").is_string() ? desc.at("texture").get<std::string>() : "";
        mesh.albedo = image(pack, name, name.empty() ? std::array{11u, 16u, 22u}
                                                     : std::array{30u, 30u, 30u}, true);
        mesh.orm = image(pack, "orm", {255, 255, 0}, false);
        mesh.alpha_cutoff = desc.value("alphaCutoff", 0.f);
        mesh.double_sided = desc.value("doubleSided", false);
        mesh.mask = image(pack, "mask", {0, 0, 0}, false);
    }
    return meshes;
}

std::vector<Mesh> Rig::weapon_from_viewmodel(const std::filesystem::path& file,
                                             std::string_view id, bool is_melee) const
{
    auto pack = assets::read_pack(file);
    const std::string manifest_name = "aim-viewmodel/" + std::string(id) + ".json";
    const std::string bin_name = "aim-viewmodel/" + std::string(id) + ".bin";
    const auto manifest_it = std::ranges::find(pack.blobs, manifest_name, &assets::PackedBlob::name);
    require(manifest_it != pack.blobs.end(), "Missing viewmodel manifest in pack");
    const auto bin_it = std::ranges::find(pack.blobs, bin_name, &assets::PackedBlob::name);
    require(bin_it != pack.blobs.end(), "Missing viewmodel mesh binary in pack");
    const auto vm = parse(manifest_it->bytes);
    const Bytes vm_bytes(bin_it->bytes);
    require(vm.contains("gun") && vm.at("gun").is_object() && vm.contains("offsets"),
            "Invalid viewmodel manifest");

    // The game attaches a gun's mesh root to R_WeaponPoint and each gun's own 3P pose places the hands on it.
    glm::vec3 translation{0.f};
    glm::quat rotation{0.5f, 0.5f, -0.5f, 0.5f}; // (w, x, y, z) matching (0.5, -0.5, 0.5, 0.5)
    if (is_melee) {
        // A dual rig would need a second hand mount.
        if (vm.at("gun").contains("skeleton") && vm.at("gun").at("skeleton").contains("names")) {
            for (const auto& entry : vm.at("gun").at("skeleton").at("names")) {
                if (!entry.is_string()) continue;
                const auto n = entry.get<std::string>();
                // Match dual-weapon roots (e.g. Kuronami's DualRoot / R:Skeleton), not
                // single-knife Handle_L / Handle_R butterfly bones.
                require(n != "DualRoot" && !n.starts_with("Offhand:") && !n.starts_with("L:") &&
                        !n.starts_with("R:") && n != "L_Skeleton" && n != "R_Skeleton",
                        "Dual melee viewmodel is unsupported in 3P");
            }
        }
        rotation = {0.70710678f, 0.f, 0.f, 0.70710678f}; // (w, x, y, z) matching (0, 0, 0.7071, 0.7071)
        translation = {0.f, -1.f, 6.f};
    }
    if (is_melee && id == "knife" && has_hold("melee_tactical") && vm.contains("attach") &&
        vm.at("attach").value("bone", std::string{}) == "R_WeaponPoint" &&
        vm.contains("arms") && vm.at("arms").contains("skeleton") &&
        vm.contains("anims") && vm.at("anims").contains("armsIdle") &&
        vm.at("offsets").contains("armsIdle.anim")) {
        const auto& arms = vm.at("arms").at("skeleton");
        const auto& names = arms.at("names");
        const auto fp_socket = std::ranges::find_if(names, [](const auto& name) { return name == "R_WeaponPoint"; });
        const auto tp_parent = parents_[weapon_bone_];
        const auto& idle = vm.at("anims").at("armsIdle");
        if (tp_parent >= 0 && names_[tp_parent] == "R_Hand" && fp_socket != names.end() &&
            idle.value("rig", std::string{}) == "arms" && idle.value("format", std::string{}).empty()) {
            const auto bone = std::distance(names.begin(), fp_socket);
            const auto fp_parent = arms.at("parents").at(bone).get<int>();
            const auto& bones = idle.at("bones");
            const auto slot = std::ranges::find_if(bones, [&](const auto& index) { return index == bone; });
            if (fp_parent >= 0 && names.at(fp_parent) == "R_Hand" && slot != bones.end()) {
                const auto& desc = vm.at("offsets").at("armsIdle.anim");
                constexpr std::size_t stride = 7 * sizeof(float);
                const auto samples = range(vm_bytes, desc.at(0).get<std::size_t>(), desc.at(1).get<std::size_t>());
                const auto offset = std::size_t(std::distance(bones.begin(), slot)) * stride;
                const auto bytes = range(samples, offset, stride);
                std::array<float, 7> local;
                std::memcpy(local.data(), bytes.data(), stride);
                const auto mount = vm.at("attach").at("q").get<std::array<float, 4>>();
                const auto grip = glm::quat(local[6], local[3], local[4], local[5]) *
                    glm::quat(mount[3], mount[0], mount[1], mount[2]);
                const auto tp = pose("stand:melee_tactical", 0., 0.f).joints[weapon_bone_];
                require(std::ranges::all_of(local, [](float value) { return std::isfinite(value); }) &&
                        std::isfinite(glm::length(grip)) && glm::length(grip) > .99f,
                        "Invalid stock knife grip in viewmodel");
                // Reflect the FP grip into the TP bone convention, then express it relative to the animated socket.
                const auto to_socket = glm::inverse(tp.rotation);
                rotation = glm::normalize(to_socket * glm::quat(grip.w, -grip.x, grip.y, -grip.z));
                translation = to_socket * (glm::vec3(local[0], -local[1], local[2]) - tp.translation);
            }
        }
    }

    const auto packed_image = [&](const std::string& name) -> const assets::Texture* {
        if (name.empty()) return nullptr;
        const std::string prefixed = name.starts_with('/') ? name.substr(1) : "aim-viewmodel/" + name;
        for (const auto& key : {prefixed, name}) {
            const auto it = std::ranges::find(pack.images, key, &assets::PackedImage::name);
            if (it != pack.images.end()) return &it->texture;
        }
        return nullptr;
    };
    const auto find_image = [&](const std::string& tex_name,
                                std::array<unsigned, 3> fallback, bool srgb) {
        if (const auto* input = packed_image(tex_name)) {
            auto result = *input;
            return result;
        }
        return assets::Texture{assets::TextureFormat::rgba8, srgb, {{1, 1, {
            std::uint8_t(fallback[0]), std::uint8_t(fallback[1]), std::uint8_t(fallback[2]), 255}}}};
    };

    const auto gun_texture = vm.at("gun").contains("texture") && vm.at("gun").at("texture").is_string()
        ? vm.at("gun").at("texture").get<std::string>()
        : std::string{};
    const auto& offsets = vm.at("offsets");

    struct PartDef {
        const char* name;
        const char* materials;
    };
    constexpr PartDef part_defs[] = {
        {"gun", "skinMaterials"},
        {"magazine", "magazineMaterials"},
        {"scope", "scopeMaterials"},
        {"silencer", "silencerMaterials"},
        {"redDot", "redDotMaterials"},
    };

    std::vector<Mesh> meshes;
    for (const auto& def : part_defs) {
        if (!vm.contains(def.name) || !vm.at(def.name).is_object()) {
            continue;
        }
        const std::string mesh_key = std::string(def.name) + ".mesh";
        if (!offsets.contains(mesh_key)) {
            continue;
        }
        const auto& spec = vm.at(def.name);
        const auto count = spec.at("verts").get<unsigned>();
        const auto tris = spec.at("tris").get<unsigned>();
        const auto offset = offsets.at(mesh_key).at(0).get<std::size_t>();
        const auto size = offsets.at(mesh_key).at(1).get<std::size_t>();
        require(count > 0 && count <= 65536 && tris > 0, "Invalid viewmodel weapon mesh size");
        require(size >= std::size_t(count) * 40 + std::size_t(tris) * 6,
                "Invalid viewmodel weapon mesh range");
        const Bytes section = range(vm_bytes, offset, size);
        const auto part_tex = spec.contains("texture") && spec.at("texture").is_string()
            ? spec.at("texture").get<std::string>()
            : gun_texture;
        const json* mats = vm.contains(def.materials) && vm.at(def.materials).is_array()
            ? &vm.at(def.materials)
            : nullptr;


        auto read_pos = [&](unsigned i) {
            const auto x = read<float>(section, std::size_t(i) * 3);
            const auto y = read<float>(section, std::size_t(i) * 3 + 1);
            const auto z = read<float>(section, std::size_t(i) * 3 + 2);
            return rotation * glm::vec3{x, -y, z} + translation;
        };
        auto read_nrm = [&](unsigned i) {
            const auto base = std::size_t(count) * 12;
            float x{}, y{}, z{};
            const auto s = range(section, base + std::size_t(i) * 12, 12);
            std::memcpy(&x, s.data(), 4);
            std::memcpy(&y, s.data() + 4, 4);
            std::memcpy(&z, s.data() + 8, 4);
            return rotation * glm::vec3{x, -y, z};
        };
        auto read_uv = [&](unsigned i) {
            const auto base = std::size_t(count) * 24;
            float u{}, v{};
            const auto s = range(section, base + std::size_t(i) * 8, 8);
            std::memcpy(&u, s.data(), 4);
            std::memcpy(&v, s.data() + 4, 4);
            return glm::vec2{u, v};
        };
        const auto idx_base = std::size_t(count) * 40;
        auto read_idx = [&](std::size_t idx_pos) {
            std::uint16_t index{};
            const auto s = range(section, idx_base + idx_pos * 2, 2);
            std::memcpy(&index, s.data(), 2);
            require(index < count, "Invalid viewmodel weapon index");
            return index;
        };

        auto emit_mesh = [&](std::size_t start_idx, std::size_t idx_count, const json* mat) {
            if (idx_count < 3) {
                return;
            }
            const auto end_idx = std::min(start_idx + idx_count, std::size_t(tris) * 3);
            std::vector<int> remap(count, -1);
            Mesh mesh;
            for (std::size_t i = start_idx; i + 2 < end_idx; i += 3) {
                for (const unsigned corner : {0u, 2u, 1u}) {
                    const auto src = read_idx(i + corner);
                    if (remap[src] < 0) {
                        remap[src] = static_cast<int>(mesh.vertices.size());
                        mesh.vertices.push_back({
                            read_pos(src), read_nrm(src), read_uv(src),
                            {std::uint8_t(weapon_bone_), 0, 0, 0}, {1, 0, 0, 0}});
                    }
                    mesh.indices.push_back(static_cast<std::uint16_t>(remap[src]));
                }
            }
            if (mesh.indices.empty()) {
                return;
            }
            std::string albedo_name = part_tex;
            std::string orm_name;
            std::array<unsigned, 3> albedo_fallback = albedo_name.empty()
                ? std::array{11u, 16u, 22u} : std::array{30u, 30u, 30u};
            if (mat && mat->is_object()) {
                const auto alpha_mode = mat->value("alphaMode", std::string{});
                if (alpha_mode == "BLEND") {
                    return;
                }
                bool explicit_color = false;
                if (mat->contains("materialMaps") && mat->at("materialMaps").is_object()) {
                    const auto& maps = mat->at("materialMaps");
                    if (maps.contains("map") && maps.at("map").is_string()) {
                        albedo_name = maps.at("map").get<std::string>();
                    } else {
                        albedo_name.clear();
                        explicit_color = true;
                    }
                    if (maps.contains("roughnessMap") && maps.at("roughnessMap").is_string()) {
                        orm_name = maps.at("roughnessMap").get<std::string>();
                    } else if (maps.contains("ormMap") && maps.at("ormMap").is_string()) {
                        orm_name = maps.at("ormMap").get<std::string>();
                    }
                } else if (mat->contains("baseColorTexture")) {
                    if (mat->at("baseColorTexture").is_string()) {
                        albedo_name = mat->at("baseColorTexture").get<std::string>();
                    } else if ((mat->at("baseColorTexture").is_boolean() &&
                                !mat->at("baseColorTexture").get<bool>()) ||
                               mat->at("baseColorTexture").is_null()) {
                        albedo_name.clear();
                        explicit_color = true;
                    }
                }
                if (explicit_color && mat->contains("baseColorFactor") &&
                    mat->at("baseColorFactor").is_array() && mat->at("baseColorFactor").size() >= 3) {
                    const auto& c = mat->at("baseColorFactor");
                    albedo_fallback = {
                        static_cast<unsigned>(std::clamp(c[0].get<float>(), 0.f, 1.f) * 255.f + 0.5f),
                        static_cast<unsigned>(std::clamp(c[1].get<float>(), 0.f, 1.f) * 255.f + 0.5f),
                        static_cast<unsigned>(std::clamp(c[2].get<float>(), 0.f, 1.f) * 255.f + 0.5f),
                    };
                }
                if (alpha_mode == "MASK") {
                    mesh.alpha_cutoff = mat->value("alphaCutoff", 0.5f);
                }
                mesh.double_sided = mat->value("doubleSided", false);
            }
            mesh.albedo = find_image(albedo_name, albedo_fallback, true);
            mesh.orm = find_image(orm_name, {255, 255, 0}, false);
            mesh.mask = {assets::TextureFormat::rgba8, false, {{1, 1, {0, 0, 0, 255}}}};
            meshes.push_back(std::move(mesh));
        };

        if (spec.contains("groups") && spec.at("groups").is_array() && !spec.at("groups").empty()) {
            for (const auto& group : spec.at("groups")) {
                const auto gstart = group.value("start", std::size_t{0});
                const auto gcount = group.value("count", std::size_t{0});
                const auto mat_idx = group.value("materialIndex", std::size_t{0});
                const json* mat = (mats && mat_idx < mats->size()) ? &(*mats)[mat_idx] : nullptr;
                emit_mesh(gstart, gcount, mat);
            }
        } else {
            const json* mat = (mats && !mats->empty()) ? &(*mats)[0] : nullptr;
            emit_mesh(0, std::size_t(tris) * 3, mat);
        }
    }
    return meshes;
}

// port: app/site/next/js/CnrSARj_.js (beautified 4539-4579) @f74986c
Pose Rig::sample(const Clip& clip, double seconds) const
{
    auto pose = *clip.base;
    pose.ground = clip.ground;
    if (clip.track && clip.frames > 1 && clip.duration > 0) {
        const double rate = clip.sample_rate > 0 ? clip.sample_rate : clip.frames / clip.duration;
        const double frame = clip.once
            ? std::clamp(seconds * rate, 0., double(clip.frames - 1))
            : (seconds / clip.duration - std::floor(seconds / clip.duration)) * clip.frames;
        const auto index = static_cast<unsigned>(frame) % clip.frames;
        const auto next = clip.once ? std::min(index + 1, clip.frames - 1) : (index + 1) % clip.frames;
        const auto fraction = static_cast<float>(frame - std::floor(frame));
        const auto& [moving, samples] = *clip.track;
        for (unsigned i = 0; i < moving.size(); ++i) {
            const auto& a = samples[index * moving.size() + i];
            const auto& b = samples[next * moving.size() + i];
            pose.joints[moving[i]] = {glm::mix(a.translation, b.translation, fraction),
                                     nlerp(a.rotation, b.rotation, fraction)};
        }
    }
    return pose;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 7372-7380) @f74986c
std::string Rig::clip(std::string_view base, bool armed, bool ads) const
{
    std::string name(base);
    if (!clips_.contains(name)) {
        name = "stand";
    }
    return armed ? clip_for_hold(base, "vandal", ads) : name;
}

std::string Rig::clip_for_hold(std::string_view base, std::string_view hold, bool ads) const
{
    std::string name(base);
    if (!clips_.contains(name)) {
        name = "stand";
    }
    if (hold.empty()) {
        return name;
    }
    if (ads && clips_.contains(name + ":" + std::string(hold) + ":ads")) {
        return name + ":" + std::string(hold) + ":ads";
    }
    if (clips_.contains(name + ":" + std::string(hold))) {
        return name + ":" + std::string(hold);
    }
    return name;
}

bool Rig::has_hold(std::string_view hold) const
{
    return clips_.contains("stand:" + std::string(hold));
}

bool Rig::has_clip(std::string_view name) const
{
    return clips_.contains(name);
}

double Rig::clip_duration(std::string_view name) const
{
    const auto found = clips_.find(name);
    return found == clips_.end() ? 0.0 : found->second.duration;
}

float Rig::action_weight(std::string_view name, double seconds) const
{
    const auto found = clips_.find(name);
    if (found == clips_.end()) return 0.f;
    const auto& clip = found->second;
    if (clip.blend_in < 0) return action_overlay_weight(seconds, clip.duration);
    if (seconds < 0 || seconds >= clip.duration) return 0.f;
    const double remain = clip.duration - seconds;
    const double enter = clip.blend_in > 0 ? std::min(1., seconds / clip.blend_in) : 1.;
    double exit = clip.blend_out > 0 ? std::min(1., remain / clip.blend_out) : 1.;
    if (clip.exponential_out && exit < 1.) exit = std::exp2(-10. * (1. - exit));
    return static_cast<float>(std::min(enter, exit));
}

Pose Rig::overlay_upper(Pose base, std::string_view clip_name, double seconds, float weight) const
{
    const auto found = clips_.find(clip_name);
    if (found == clips_.end() || weight <= 0.f) {
        return base;
    }
    const auto& clip = found->second;
    const auto upper = sample(clip, seconds);
    const glm::quat identity{1.f, 0.f, 0.f, 0.f};
    if (clip.action_space == ActionSpace::local) {
        for (const auto bone : upper_body_) {
            auto& joint = base.joints[bone];
            joint.translation += upper.joints[bone].translation * weight;
            joint.rotation = glm::normalize(nlerp(identity, upper.joints[bone].rotation, weight) * joint.rotation);
        }
        return base;
    }
    if (clip.action_space == ActionSpace::mesh_rotation) {
        std::array<bool, max_bones> overlay{};
        for (const auto bone : upper_body_) overlay[bone] = true;
        std::array<glm::quat, max_bones> original, blended;
        for (std::size_t bone = 0; bone < parents_.size(); ++bone) {
            auto& joint = base.joints[bone];
            const auto parent = parents_[bone];
            const auto old_parent = parent >= 0 ? original[parent] : identity;
            const auto new_parent = parent >= 0 ? blended[parent] : identity;
            original[bone] = old_parent * joint.rotation;
            if (overlay[bone]) {
                const auto& delta = upper.joints[bone];
                joint.translation += delta.translation * weight;
                blended[bone] = glm::normalize(nlerp(identity, delta.rotation, weight) * original[bone]);
                joint.rotation = glm::normalize(glm::inverse(new_parent) * blended[bone]);
            } else {
                blended[bone] = new_parent * joint.rotation;
            }
        }
        return base;
    }
    if (weight >= 1.f) {
        for (const auto bone : upper_body_) {
            base.joints[bone] = upper.joints[bone];
        }
        return base;
    }
    for (const auto bone : upper_body_) {
        const auto& from = base.joints[bone];
        const auto& to = upper.joints[bone];
        base.joints[bone] = {glm::mix(from.translation, to.translation, weight),
                             nlerp(from.rotation, to.rotation, weight)};
    }
    return base;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 48529-48543) @f74986c
// port: app/site/next/js/CnrSARj_.js (beautified 9683-9716) @f74986c
void Rig::sample_upper_motion(Pose& pose, const Clip& upper, double seconds,
                              double air_seconds, double duration) const
{
    // The source clips have slightly different lengths. Keep looping layers on the same stride.
    const double time = upper.once ? (air_seconds >= 0 ? air_seconds : seconds)
        : (duration > 0 ? seconds / duration * upper.duration : seconds);
    const auto delta = sample(upper, time);
    for (const auto bone : upper_body_) {
        // Keep the weapon-specific grip on the hand as the shared motion moves the arms.
        if (bone == weapon_bone_) continue;
        auto& joint = pose.joints[bone];
        joint.translation += delta.joints[bone].translation;
        joint.rotation = glm::normalize(delta.joints[bone].rotation * joint.rotation);
    }
}

Pose Rig::pose(std::string_view name, double seconds, float crouch, double air_seconds) const
{
    const auto found = clips_.find(name);
    require(found != clips_.end(), "Unknown agent clip");
    const auto sample_motion = [&](const Clip& clip) {
        auto pose = sample(clip, seconds);
        if (clip.upper) sample_upper_motion(pose, *clip.upper, seconds, air_seconds, clip.duration);
        return pose;
    };
    if (crouch <= 0) {
        return sample_motion(found->second);
    }
    const auto end = name.find(':');
    const auto motion = name.substr(0, end);
    std::string crouching;
    if (motion == "jump" || motion == "crouchJump") {
        crouching = "crouchJump";
    } else if (motion == "fall" || motion == "crouchFall") {
        crouching = "crouchFall";
    } else if (motion == "land") {
        crouching = "land";
    } else if (motion == "stand" || motion == "crouch") {
        crouching = "crouch";
    } else {
        crouching = "crouchWalk";
        if (motion.ends_with('E') || motion.ends_with('W') || motion.ends_with('S')) {
            crouching += motion.back();
        }
    }
    // The crouched clip keeps the hold of the standing one (`walk:pistol` crouches to
    // `crouchWalk:pistol`).
    std::string_view hold;
    if (end != name.npos) {
        hold = name.substr(end + 1);
        if (hold.ends_with(":ads")) {
            hold.remove_suffix(4);
        }
    }
    const auto key = clip_for_hold(crouching, hold, name.ends_with(":ads"));
    auto low = sample_motion(clips_.at(key));
    return crouch >= 1 ? low : blend(sample_motion(found->second), low, crouch);
}

Pose Rig::blend(const Pose& from, Pose to, float amount) const
{
    for (const auto bone : animated_) {
        const auto& a = from.joints[bone];
        auto& b = to.joints[bone];
        b = {glm::mix(a.translation, b.translation, amount), nlerp(a.rotation, b.rotation, amount)};
    }
    to.ground = std::lerp(from.ground, to.ground, amount);
    return to;
}

std::optional<Pose> Rig::sample_body(const BodyPoseView& view) const
{
    const auto matches = [&](const auto& key) {
        return key && key->rig == pose_key_ && key->bones == parents_.size();
    };
    const auto joint = [&](const BodyPoseKey& key, std::size_t i) -> const Joint& {
        return key.changed[i] ? key.pose.joints[i] : bind_.joints[i];
    };
    if (!matches(view.newer)) return std::nullopt;
    const bool interpolate = matches(view.older) && view.fraction < 1.f;
    Pose pose;
    for (std::size_t i = 0; i < parents_.size(); ++i) {
        const auto& b = joint(*view.newer, i);
        pose.joints[i] = b;
        if (interpolate) {
            const auto& a = joint(*view.older, i);
            pose.joints[i] = {glm::mix(a.translation, b.translation, view.fraction),
                              nlerp(a.rotation, b.rotation, view.fraction)};
        }
    }
    pose.ground = interpolate ? std::lerp(view.older->pose.ground, view.newer->pose.ground, view.fraction)
                              : view.newer->pose.ground;
    return pose;
}

void Rig::matrices(const Pose& pose, std::span<glm::mat4> out) const
{
    for (unsigned i = 0; i < parents_.size(); ++i) {
        const auto& joint = pose.joints[i];
        auto transform = glm::mat4_cast(joint.rotation);
        transform[3] = glm::vec4(joint.translation, 1.f);
        out[i] = parents_[i] >= 0 ? out[parents_[i]] * transform : transform;
    }
}

void Rig::apply_pitch(std::span<glm::mat4> joints, float pitch) const
{
    const float clamped = std::clamp(pitch, -1.35f, 1.35f);
    if (std::abs(clamped) < 1e-4f || pitch_bones_.empty()) {
        return;
    }
    for (const auto& pb : pitch_bones_) {
        if (pb.index >= joints.size()) {
            continue;
        }
        const glm::vec3 pivot(joints[pb.index][3]);
        const glm::mat4 rot = glm::rotate(glm::mat4(1), -clamped * pb.weight, glm::vec3(0, 1, 0));
        const glm::mat4 delta = glm::translate(glm::mat4(1), pivot) * rot *
                                glm::translate(glm::mat4(1), -pivot);
        for (const auto j : pb.descendants) {
            if (j < joints.size()) {
                joints[j] = delta * joints[j];
            }
        }
    }
}

void Rig::align_head(const glm::mat4& model, std::span<glm::mat4> joints,
                     std::span<const HeadCapsule> volumes) const
{
    const auto head = glm::vec3(model * joints[head_][3]);
    float nearest = std::numeric_limits<float>::infinity();
    glm::vec3 correction{};
    for (const auto& shape : volumes) {
        if (shape.radius <= 0) {
            continue;
        }
        const auto axial = std::clamp(glm::dot(head - shape.center, shape.axis),
                                      -shape.half_length, shape.half_length);
        const auto offset = head - (shape.center + axial * shape.axis);
        const auto distance = glm::length(offset);
        if (distance <= shape.radius) {
            return;
        }
        const float separation = distance - shape.radius;
        if (separation < nearest) {
            nearest = separation;
            correction = offset * (-separation / distance);
        }
    }
    if (std::isfinite(nearest) && glm::determinant(glm::mat3(model)) != 0) {
        // The sim's upper-body collision pose is stationary. Keep the authored
        // gait unless the head leaves its hit volumes, then move the upper chain.
        const glm::vec4 offset(glm::inverse(glm::mat3(model)) * correction, 0);
        for (unsigned i = 0; i < parents_.size(); ++i) {
            joints[i][3] += offset * head_correction_[i];
        }
    }
}

// port: app/site/next/js/CnrSARj_.js (beautified 5456-5460, 5817-5825, 6601-6636) @f74986c
glm::mat4 stage(glm::vec3 position, float yaw, float scale, float ground, float roll)
{
    constexpr float half_pi = std::numbers::pi_v<float> / 2;
    const float lift = .3f * scale * std::sin(std::abs(roll));
    const auto origin =
        glm::translate(glm::mat4(1), position + glm::vec3(0, -ground * scale + lift, 0));
    auto rotate = glm::rotate(origin, yaw - half_pi, {0, 1, 0});
    if (roll != 0) rotate = glm::rotate(rotate, roll, {1, 0, 0});
    return glm::scale(glm::rotate(rotate, -half_pi, {1, 0, 0}), scale * glm::vec3(.01, -.01, .01));
}

// Locomotion blending and grip solving adapted from openVaim (MIT), unkwsr/open-aim v1.6.2.
Locomotion Locomotion::load(const nlohmann::json& doc, std::size_t slots)
{
    const auto read_clip = [](const nlohmann::json& clip, std::size_t count, float scale) {
        Clip c;
        c.frames = clip.at("frames").get<unsigned>();
        c.length = clip.at("length").get<double>();
        if (c.frames > 0) {
            const auto t = base64(clip.at("t").get<std::string>());
            const auto q = base64(clip.at("q").get<std::string>());
            c.keys = joints(t, q);
            for (auto& key : c.keys) key.translation /= scale;
            require(std::isfinite(c.length) && (c.length > 0 || (c.frames == 1 && c.length == 0)) &&
                    c.keys.size() == std::size_t(c.frames) * count, "Invalid bot locomotion clip");
        }
        return c;
    };
    const auto build = [slots, &read_clip](const nlohmann::json& j) {
        Part part;
        part.additive = j.value("additive", false);
        part.slots = j.at("slots").get<std::vector<unsigned>>();
        require(!part.slots.empty() && std::ranges::all_of(part.slots, [slots](unsigned slot) { return slot < slots; }),
                "Invalid locomotion joint slots");
        const float t_scale = j.value("tScale", 1.f);
        require(std::isfinite(t_scale) && t_scale > 0, "Invalid locomotion translation scale");
        std::map<std::string, unsigned, std::less<>> index;
        for (const auto& [name, clip] : j.at("clips").items()) {
            index.emplace(name, static_cast<unsigned>(part.clips.size()));
            part.clips.push_back(read_clip(clip, part.slots.size(), t_scale));
        }
        const auto rings = [&](const nlohmann::json& set) {
            Set out;
            std::vector<std::pair<float, Sample>> samples;
            for (const auto& s : set.at("samples")) {
                const glm::vec2 at{s.at("x").get<float>(), s.at("y").get<float>()};
                const auto clip = index.at(s.at("clip").get<std::string>());
                const auto& frames = part.clips[clip];
                const auto count = part.slots.size();
                // A still pose contributes weight without driving the shared gait phase.
                const auto keys = std::span(frames.keys);
                const bool still = frames.frames > 0 && std::ranges::equal(
                    keys.first(keys.size() - count), keys.subspan(count),
                    [](const Joint& a, const Joint& b) {
                        return a.translation == b.translation &&
                            (a.rotation == b.rotation || a.rotation == -b.rotation);
                    });
                const float rate = still ? 0.f : s.value("rate", 1.f);
                samples.push_back({glm::length(at), Sample{clip, std::atan2(at.x, at.y), rate}});
            }
            std::ranges::sort(samples, {}, &std::pair<float, Sample>::first);
            // Samples within 12 % of a ring's first radius belong to it (cardinals and diagonals of one speed).
            for (const auto& [radius, sample] : samples) {
                if (out.empty() || radius > out.back().radius * 1.12f + 1.f) out.push_back({radius, {}});
                out.back().samples.push_back(sample);
            }
            for (auto& ring : out) {
                float sum = 0;
                unsigned n = 0;
                for (const auto& entry : samples) {
                    if (entry.first >= ring.radius && entry.first <= ring.radius * 1.12f + 1.f) { sum += entry.first; ++n; }
                }
                if (n) ring.radius = sum / float(n);
                std::ranges::sort(ring.samples, {}, &Sample::angle);
            }
            return out;
        };
        part.stand = rings(j.at("sets").at("stand"));
        part.crouch = rings(j.at("sets").at("crouch"));
        const auto smooth = [](const nlohmann::json& set) {
            Smoothing out;
            out.weight_speed = set.value("weightSpeed", 0.f);
            if (set.contains("smoothing")) {
                for (std::size_t a = 0; a < 2 && a < set.at("smoothing").size(); ++a) {
                    const auto& axis = set.at("smoothing")[a];
                    out.time[a] = axis.value("time", 0.f);
                    const auto type = axis.value("type", std::string("BSIT_Linear"));
                    out.type[a] = type == "BSIT_Average" ? 1 : type == "BSIT_Cubic" ? 2 : 0;
                }
            }
            return out;
        };
        const auto grid = [&](const nlohmann::json& set) {
            Part::Grid out;
            if (!set.contains("grid")) return out;
            out.shape.half = set.at("grid").at("half").get<float>();
            out.shape.cells = set.at("grid").at("cells").get<int>();
            require(std::isfinite(out.shape.half) && out.shape.half > 0 && out.shape.cells > 0,
                    "Invalid bot blendspace grid");
            const auto stills = rings(set); // the rings already zero a still pose's rate
            for (const auto& s : set.at("samples")) {
                const auto clip = index.at(s.at("clip").get<std::string>());
                float rate = s.value("rate", 1.f);
                for (const auto& ring : stills) {
                    for (const auto& known : ring.samples) if (known.clip == clip && known.rate == 0) rate = 0;
                }
                out.shape.points.emplace_back(s.at("x").get<float>(), s.at("y").get<float>());
                out.samples.push_back({clip, 0.f, rate});
            }
            out.shape.triangulate();
            require(!out.shape.triangles.empty(), "Flat bot blendspace");
            return out;
        };
        part.stand_grid = grid(j.at("sets").at("stand"));
        part.crouch_grid = grid(j.at("sets").at("crouch"));
        part.stand_smooth = smooth(j.at("sets").at("stand"));
        part.crouch_smooth = smooth(j.at("sets").at("crouch"));
        require(!part.stand.empty() && !part.crouch.empty(), "Empty bot locomotion blendspace");
        return part;
    };
    Locomotion result;
    result.legs_ = build(doc.at("legs"));
    if (const auto it = doc.find("turns"); it != doc.end() && it->contains("startAngleDegrees") &&
        it->at("startAngleDegrees").contains("stand") && it->at("startAngleDegrees").contains("crouch") &&
        it->contains("playRate") && it->contains("maxTwistDegrees")) {
        const auto& turns = *it;
        const auto& start = turns.at("startAngleDegrees");
        const TurnSettings settings{glm::radians(start.at("stand").get<float>()),
            glm::radians(start.at("crouch").get<float>()),
            turns.at("playRate").get<float>(), glm::radians(turns.at("maxTwistDegrees").get<float>())};
        const auto valid_start = [&](float angle) {
            return std::isfinite(angle) && angle > 0 && angle < settings.max_twist;
        };
        require(valid_start(settings.stand_start) && valid_start(settings.crouch_start) &&
                std::isfinite(settings.rate) && settings.rate > 0 &&
                settings.max_twist <= std::numbers::pi_v<float>, "Invalid turn settings");
        const float scale = turns.value("tScale", 1.f);
        require(std::isfinite(scale) && scale > 0 && !result.legs_.additive, "Invalid turn layer");
        constexpr std::array names{"idle", "left45", "left90", "right45", "right90"};
        for (unsigned stance = 0; stance < result.turns_.size(); ++stance) {
            const auto& clips = turns.at(stance == 0 ? "stand" : "crouch");
            for (unsigned i = 0; i < names.size(); ++i) {
                auto clip = read_clip(clips.at(names[i]), result.legs_.slots.size(), scale);
                require(clip.frames >= 2, "Empty turn clip");
                result.turns_[stance][i] = std::move(clip);
            }
        }
        for (const auto& stance : result.turns_) {
            for (unsigned i = 1; i < stance.size(); ++i) {
                require(stance[i].length == result.turn_seconds(), "Turn clips must share a duration");
            }
        }
        const double duration = result.turn_seconds() / settings.rate;
        require(std::isfinite(duration) && duration > 0, "Invalid turn playback duration");
        result.turn_settings_ = settings;
    }
    if (doc.contains("upper")) result.upper_ = build(doc.at("upper"));
    if (doc.contains("blend")) {
        const auto& b = doc.at("blend");
        result.blend_.enter = b.at("enter").value("time", .2f);
        result.blend_.exit = b.at("exit").value("time", .075f);
        result.blend_.reset_on_enter = b.value("resetOnEnter", true);
    }
    if (doc.contains("ub")) {
        // still weapon poses (every rig slot) and the bones the upper body uses.
        const auto& ub = doc.at("ub");
        const float t_scale = ub.value("tScale", 1.f);
        require(std::isfinite(t_scale) && t_scale > 0, "Invalid upper-body translation scale");
        const auto still = [&](const nlohmann::json& j) {
            auto keys = joints(base64(j.at("t").get<std::string>()), base64(j.at("q").get<std::string>()));
            for (auto& key : keys) key.translation /= t_scale;
            return keys;
        };
        auto& u = result.ub_;
        u.stand = still(ub.at("poses").at("stand"));
        u.crouch = still(ub.at("poses").at("crouch"));
        require(u.stand.size() == slots && u.crouch.size() == slots, "Invalid bot upper-body poses");
        const auto& b = ub.at("bones");
        const auto slot = [&](const char* name) {
            const auto v = b.at(name).get<unsigned>();
            require(v < u.stand.size(), "Invalid bot upper-body bone");
            return v;
        };
        u.spine1 = slot("Spine1");
        u.aim = slot("MasterWeaponAim");
        u.weapon = slot("MasterWeapon");
        u.right = {slot("R_Shoulder"), slot("R_Elbow"), slot("R_Hand"), slot("R_Weapon_HandTarget"), slot("R_Hand_IKpv_IUE")};
        u.left = {slot("L_Shoulder"), slot("L_Elbow"), slot("L_Hand"), slot("L_Weapon_HandOffset"), slot("L_Hand_IKpv_IUE")};
        u.loaded = true;
    }
    return result;
}

void Locomotion::add(const Set& set, glm::vec2 local, float scale, std::vector<LocomotionWeight>& out)
{
    if (scale <= 0 || set.empty()) return;
    const float radius = glm::length(local);
    const float angle = std::atan2(local.x, local.y);
    const auto ring_weights = [&](const Ring& ring, float w) {
        if (w <= 0) return;
        const auto& s = ring.samples;
        if (s.size() == 1 || ring.radius < 1.f) {
            for (const auto& sample : s) out.push_back({sample.clip, w / float(s.size()), sample.rate});
            return;
        }
        constexpr float two_pi = 6.28318530718f;
        // Neighbours on either side of the angle, wrapping around.
        std::size_t hi = 0;
        while (hi < s.size() && s[hi].angle < angle) ++hi;
        const auto& b = s[hi % s.size()];
        const auto& a = s[(hi + s.size() - 1) % s.size()];
        float span = b.angle - a.angle;
        if (span <= 0) span += two_pi;
        float from = angle - a.angle;
        if (from < 0) from += two_pi;
        const float t = span > 1e-4f ? std::clamp(from / span, 0.f, 1.f) : 0.f;
        out.push_back({a.clip, w * (1 - t), a.rate});
        out.push_back({b.clip, w * t, b.rate});
    };
    std::size_t upper = 0;
    while (upper < set.size() && set[upper].radius < radius) ++upper;
    if (upper == 0) {
        ring_weights(set.front(), scale);
    } else if (upper == set.size()) {
        ring_weights(set.back(), scale);
    } else {
        const auto& lo = set[upper - 1];
        const auto& hi = set[upper];
        const float t = std::clamp((radius - lo.radius) / std::max(1.f, hi.radius - lo.radius), 0.f, 1.f);
        ring_weights(lo, scale * (1 - t));
        ring_weights(hi, scale * t);
    }
}

std::vector<LocomotionWeight> Locomotion::set_weights(Layer layer, bool crouched, glm::vec2 local,
                                                      bool unreal) const
{
    std::vector<LocomotionWeight> out;
    set_weights(layer, crouched, local, out, unreal);
    return out;
}

void Locomotion::set_weights(Layer layer, bool crouched, glm::vec2 local,
                             std::vector<LocomotionWeight>& out, bool unreal) const
{
    const auto& p = part(layer);
    out.clear();
    if (const auto& grid = crouched ? p.crouch_grid : p.stand_grid; unreal && grid.shape.cells) {
        thread_local std::vector<float> weights;
        weights.resize(grid.samples.size());
        grid.shape.sample(local, weights);
        for (std::size_t i = 0; i < weights.size(); ++i) {
            if (weights[i] > 1e-4f) out.push_back({grid.samples[i].clip, weights[i], grid.samples[i].rate});
        }
        return;
    }
    add(crouched ? p.crouch : p.stand, local, 1, out);
    std::erase_if(out, [](const LocomotionWeight& w) { return w.weight <= 1e-4f; });
}

glm::vec2 BlendFilter::update(double now, glm::vec2 raw, const Locomotion::Smoothing& smoothing)
{
    const float window = std::max(smoothing.time[0], smoothing.time[1]);
    if (window <= 0) {
        samples_.clear();
        return raw;
    }
    samples_.push_back({now, raw});
    std::erase_if(samples_, [&](const auto& s) { return now - s.first >= window || s.first > now; });
    if (samples_.size() > 256) samples_.erase(samples_.begin(), samples_.end() - 256);
    glm::vec2 out = raw;
    for (int a = 0; a < 2; ++a) {
        const float time = smoothing.time[a];
        if (time <= 0) continue;
        float sum = 0, total = 0;
        for (const auto& [at, value] : samples_) {
            const float step = 1 - float(now - at) / time;
            if (step <= 0) continue;
            const float c = smoothing.type[a] == 1 ? 1.f : smoothing.type[a] == 2 ? step * step * step : step;
            sum += c * value[a];
            total += c;
        }
        if (total > 0) out[a] = sum / total;
    }
    return out;
}

std::span<const LocomotionWeight> SampleWeights::update(std::span<const LocomotionWeight> target, float speed, double dt)
{
    if (speed <= 0 || current_.empty()) {
        // Instant, or the first update after a reset (hidden under the Idle -> Movement crossfade).
        current_.assign(target.begin(), target.end());
        return current_;
    }
    const float step = speed > 0 ? speed * static_cast<float>(dt) : 1e9f;
    auto& next = next_;
    next.clear();
    for (const auto& t : target) {
        const auto old = std::ranges::find(current_, t.clip, &LocomotionWeight::clip);
        const float from = old != current_.end() ? old->weight : 0.f;
        next.push_back({t.clip, from + std::clamp(t.weight - from, -step, step), t.rate});
    }
    for (const auto& c : current_) {
        if (std::ranges::find(target, c.clip, &LocomotionWeight::clip) != target.end()) continue;
        if (c.weight - step > 1e-4f) next.push_back({c.clip, c.weight - step, c.rate});
    }
    float total = 0;
    for (const auto& w : next) total += w.weight;
    current_.swap(next);
    if (total > 1e-6f) for (auto& w : current_) w.weight /= total;
    return current_;
}

double Locomotion::cycle_rate(Layer layer, std::span<const LocomotionWeight> weights) const
{
    const auto& p = part(layer);
    double rate = 0, total = 0;
    for (const auto& w : weights) {
        if (p.clips[w.clip].frames < 2 || w.rate == 0) continue;
        rate += w.weight * w.rate / p.clips[w.clip].length;
        total += w.weight;
    }
    return total > 0 ? rate / total : 0;
}

bool Locomotion::mix(const Part& p, std::span<const LocomotionWeight> weights, double phase,
                     std::vector<glm::vec3>& t, std::vector<glm::quat>& q) const
{
    if (weights.empty() || p.slots.empty()) return false;
    const double u = phase - std::floor(phase);
    const auto n = p.slots.size();
    t.assign(n, glm::vec3(0));
    q.assign(n, glm::quat(0, 0, 0, 0));
    thread_local std::vector<glm::quat> ref;
    ref.assign(n, glm::quat(1, 0, 0, 0));
    float total = 0;
    bool first = true;
    for (const auto& w : weights) {
        const auto& clip = p.clips[w.clip];
        total += w.weight;
        if (clip.frames == 0) {
            // Empty additive: no translation, identity rotation.
            for (std::size_t s = 0; s < n; ++s) q[s] += w.weight * (glm::dot(ref[s], glm::quat(1, 0, 0, 0)) < 0
                ? -glm::quat(1, 0, 0, 0) : glm::quat(1, 0, 0, 0));
            continue;
        }
        // The last key repeats the first: frames - 1 intervals over one cycle.
        const double frame = u * double(clip.frames - 1);
        const auto i0 = static_cast<unsigned>(frame);
        const auto i1 = std::min(i0 + 1, clip.frames - 1);
        const auto f = static_cast<float>(frame - i0);
        for (std::size_t s = 0; s < n; ++s) {
            const auto& a = clip.keys[i0 * n + s];
            const auto& b = clip.keys[i1 * n + s];
            const auto rot = nlerp(a.rotation, b.rotation, f);
            if (first && !p.additive) ref[s] = rot;
            t[s] += w.weight * glm::mix(a.translation, b.translation, f);
            q[s] += w.weight * (glm::dot(ref[s], rot) < 0 ? -rot : rot);
        }
        first = false;
    }
    if (total <= 0) return false;
    for (std::size_t s = 0; s < n; ++s) {
        t[s] /= total;
        q[s] = glm::length(q[s]) > 1e-6f ? glm::normalize(q[s]) : glm::quat(1, 0, 0, 0);
    }
    return true;
}

void Locomotion::apply(Layer layer, Pose& pose, std::span<const unsigned> animated,
                       std::span<const LocomotionWeight> weights, double phase, float amount) const
{
    const auto& p = part(layer);
    if (amount <= 0) return;
    thread_local std::vector<glm::vec3> t;
    thread_local std::vector<glm::quat> q;
    if (!mix(p, weights, phase, t, q)) return;
    const float k = std::clamp(amount, 0.f, 1.f);
    for (std::size_t s = 0; s < p.slots.size(); ++s) {
        if (p.slots[s] >= animated.size()) continue;
        auto& joint = pose.joints[animated[p.slots[s]]];
        if (p.additive) {
            // UE local-space additive: rotation delta * base, translation base + delta; faded from identity.
            const auto delta = nlerp(glm::quat(1, 0, 0, 0), q[s], k);
            joint = {joint.translation + t[s] * k, glm::normalize(delta * joint.rotation)};
        } else {
            joint = {glm::mix(joint.translation, t[s], k), nlerp(joint.rotation, q[s], k)};
        }
    }
}

namespace {

// A component-space bone transform (the agent rigs carry no scale).
struct Space {
    glm::vec3 p{};
    glm::quat r{1, 0, 0, 0};
};

Space compose(const Space& parent, const Joint& local)
{
    return {parent.p + parent.r * local.translation, glm::normalize(parent.r * local.rotation)};
}

// Shortest rotation taking unit vector a onto unit vector b.
glm::quat between(glm::vec3 a, glm::vec3 b)
{
    const float d = glm::dot(a, b);
    if (d < -.999999f) {
        auto axis = glm::cross(glm::vec3(1, 0, 0), a);
        if (glm::dot(axis, axis) < 1e-8f) axis = glm::cross(glm::vec3(0, 1, 0), a);
        return glm::angleAxis(3.14159265f, glm::normalize(axis));
    }
    const auto c = glm::cross(a, b);
    return glm::normalize(glm::quat(1 + d, c.x, c.y, c.z));
}

void solve_arm(Pose& out, std::span<const int> parents, std::span<const Space> cs,
               unsigned sh, unsigned el, unsigned hand, unsigned pole, const Space& goal)
{
    if (parents[el] != static_cast<int>(sh) || parents[hand] != static_cast<int>(el)) return;
    const auto root = cs[sh].p;
    const auto joint = cs[el].p;
    const auto end = cs[hand].p;
    float upper = glm::length(joint - root), lower = glm::length(end - joint);
    float max_len = upper + lower;
    const auto to = goal.p - root;
    const float desired = glm::length(to);
    if (desired < 1e-4f || upper < 1e-4f || lower < 1e-4f) return;
    const auto dir = to / desired;
    constexpr float start = .98f, max_scale = 1.1f;
    const float stretch = (max_scale - 1) * std::clamp((desired / max_len - start) / (max_scale - start), 0.f, 1.f);
    upper *= 1 + stretch;
    lower *= 1 + stretch;
    max_len *= 1 + stretch;
    glm::vec3 new_joint, new_end;
    if (desired >= max_len) {
        new_joint = root + upper * dir;
        new_end = root + max_len * dir;
    } else {
        auto bend = cs[pole].p - root;
        bend -= glm::dot(bend, dir) * dir;
        if (glm::dot(bend, bend) < 1e-8f) {
            bend = (joint - root) - glm::dot(joint - root, dir) * dir;
        }
        if (glm::dot(bend, bend) < 1e-8f) return;
        bend = glm::normalize(bend);
        const float cos_angle = (upper * upper + desired * desired - lower * lower) / (2 * upper * desired);
        const float angle = std::acos(std::clamp(cos_angle, -1.f, 1.f));
        const float line = upper * std::sin(angle);
        const float along = std::sqrt(std::max(0.f, upper * upper - line * line)) * (cos_angle < 0 ? -1.f : 1.f);
        new_joint = root + along * dir + line * bend;
        new_end = goal.p;
    }
    const Space shoulder{root, glm::normalize(between(glm::normalize(joint - root), glm::normalize(new_joint - root)) * cs[sh].r)};
    const auto rotated_elbow = glm::normalize(between(glm::normalize(joint - root), glm::normalize(new_joint - root)) * cs[el].r);
    const auto old_lower = glm::normalize(between(glm::normalize(joint - root), glm::normalize(new_joint - root)) * (end - joint));
    const Space elbow{new_joint, glm::normalize(between(old_lower, glm::normalize(new_end - new_joint)) * rotated_elbow)};
    const Space wrist{new_end, goal.r};
    const int above = parents[sh];
    const Space& up = above >= 0 ? cs[above] : Space{};
    const auto local = [](const Space& parent, const Space& child) {
        const auto inv = glm::inverse(parent.r);
        return Joint{inv * (child.p - parent.p), glm::normalize(inv * child.r)};
    };
    out.joints[sh] = local(up, shoulder);
    out.joints[el] = local(shoulder, elbow);
    out.joints[hand] = local(elbow, wrist);
}

} // namespace

namespace {
constexpr float turn_sample_min = std::numbers::pi_v<float> / 4;
constexpr float turn_sample_max = std::numbers::pi_v<float> / 2;
constexpr double turn_enter = .1;
constexpr double turn_exit = .1;
constexpr double turn_reverse = .01;

float yaw_delta(float a, float b)
{
    return std::remainder(a - b, 2 * std::numbers::pi_v<float>);
}

float hermite(float t)
{
    return t * t * (3 - 2 * t);
}
}

bool plant_feet(bool eligible, glm::vec2 velocity)
{
    const float speed = glm::length(velocity);
    return eligible && !(speed > .2f && speed < 20.f);
}

void PlantedTurn::reset(float yaw)
{
    *this = {};
    heading = yaw;
}

void PlantedTurn::update(float yaw, double dt, bool eligible, bool crouched, const TurnSettings& settings,
                         double clip_seconds, float exit_seconds)
{
    const float start = crouched ? settings.crouch_start : settings.stand_start;
    double fade_dt = dt;
    const auto fade_out = [&](double seconds, double remaining) {
        outgoing = step;
        fade_duration_ = fade_left_ = seconds;
        fade_dt = remaining;
    };
    if (!eligible) {
        if (step.direction) fade_out(exit_seconds, dt);
        step = {};
        elapsed_ = 0;
        const float limit = settings.max_twist * static_cast<float>(dt / exit_seconds);
        heading = yaw + std::clamp(yaw_delta(heading, yaw), -settings.max_twist, settings.max_twist);
        heading += std::clamp(yaw_delta(yaw, heading), -limit, limit);
    } else {
        const double duration = clip_seconds / settings.rate;
        double remaining = dt;
        do {
            // Unwrap from the previous aim sample while a step owns the heading.
            float twist = step.direction ? aim_twist_ + yaw_delta(yaw, heading + aim_twist_)
                                         : yaw_delta(yaw, heading);
            const bool reverse = step.direction && step.direction * twist < -start;
            if (reverse) fade_out(turn_reverse, remaining);
            if (reverse || (!step.direction && std::abs(twist) > start)) {
                step = {twist > 0 ? 1 : -1, std::clamp(std::abs(twist), turn_sample_min, turn_sample_max), 0};
                elapsed_ = 0;
            }
            if (std::abs(twist) > settings.max_twist) {
                twist = std::copysign(settings.max_twist, twist);
                heading = yaw - twist;
            }
            if (!step.direction) break;
            const double advance = std::min(remaining, duration - elapsed_);
            elapsed_ += advance;
            remaining -= advance;
            // Ease phase and heading together so the entry blend does not slide the planted foot.
            const float phase = static_cast<float>(elapsed_ / duration) *
                hermite(static_cast<float>(std::min(elapsed_ / turn_enter, 1.0)));
            // The next planted interval starts at the landing yaw, even if aim kept moving.
            const float fraction = phase > step.phase ? (phase - step.phase) / (1.f - step.phase) : 0.f;
            const float travel = step.direction * std::max(0.f, step.direction * twist) * fraction;
            heading = std::remainder(heading + travel, 2 * std::numbers::pi_v<float>);
            aim_twist_ = twist - travel;
            step.phase = phase;
            if (elapsed_ >= duration) {
                if (std::abs(yaw_delta(yaw, heading)) <= start) fade_out(turn_exit, remaining);
                step = {};
            }
        } while (remaining > 0);
    }
    if (!step.direction) {
        elapsed_ = 0;
        aim_twist_ = 0;
    }
    fade_left_ = std::max(0.0, fade_left_ - fade_dt);
    outgoing_weight = fade_left_ > 0 ? hermite(static_cast<float>(fade_left_ / fade_duration_)) : 0.f;
    if (!fade_left_) {
        fade_duration_ = 0;
        outgoing = {};
    }
}

PlantedTurn PlantedTurn::sample(const PlantedTurn& a, const PlantedTurn& b, float alpha)
{
    if (alpha <= 0) return a;
    if (alpha >= 1) return b;

    PlantedTurn result = b;
    result.heading = a.heading + yaw_delta(b.heading, a.heading) * alpha;
    const auto same = [](const TurnStep& x, const TurnStep& y) {
        return x.direction == y.direction && x.angle == y.angle && y.phase >= x.phase;
    };
    if (!b.outgoing.direction) result.outgoing = a.outgoing;
    const auto interpolate_phase = [alpha](const TurnStep& from, TurnStep& to) {
        to.phase = std::lerp(from.phase, to.phase, alpha);
    };

    if (same(a.step, b.step)) {
        interpolate_phase(a.step, result.step);
        result.outgoing_weight = std::lerp(a.outgoing_weight, b.outgoing_weight, alpha);
    } else if (a.step.direction) {
        if (!same(a.step, b.outgoing)) {
            result.outgoing = a.step;
            result.outgoing.phase = 1.f;
        }
        interpolate_phase(a.step, result.outgoing);
        result.outgoing_weight = std::lerp(1.f, b.outgoing_weight, alpha);
        result.step.phase *= alpha;
    } else {
        result.step.phase *= alpha;
        result.outgoing_weight = std::lerp(a.outgoing_weight, b.outgoing_weight, alpha);
    }
    return result;
}

void Locomotion::apply_turn(Pose& pose, std::span<const int> parents, std::span<const unsigned> animated,
                            const PlantedTurn& turn, float yaw, float crouch) const
{
    if (!turn_settings_) return;
    const float offset = yaw_delta(turn.heading, yaw);
    if (std::abs(offset) < 1e-6f && !turn.step.direction && turn.outgoing_weight <= 0) return;

    const auto mix_joint = [](const Joint& a, const Joint& b, float t) -> Joint {
        return {glm::mix(a.translation, b.translation, t), nlerp(a.rotation, b.rotation, t)};
    };
    const auto sample = [&](const Clip& clip, std::size_t slot, float phase) {
        const float frame = phase * static_cast<float>(clip.frames - 1);
        const unsigned index = std::min(static_cast<unsigned>(frame), clip.frames - 2);
        const auto count = legs_.slots.size();
        return mix_joint(clip.keys[index * count + slot], clip.keys[(index + 1) * count + slot], frame - index);
    };
    const auto sample_stance = [&](const auto& clips, const TurnStep& step, std::size_t slot) -> Joint {
        // The view yaw decreases on a right turn.
        const unsigned i = step.direction < 0 ? 3 : 1;
        const float weight = (step.angle - turn_sample_min) / (turn_sample_max - turn_sample_min);
        const auto key = mix_joint(sample(clips[i], slot, step.phase), sample(clips[i + 1], slot, step.phase),
                                   std::clamp(weight, 0.f, 1.f));
        const auto& idle = clips[0].keys[slot];
        return {key.translation - idle.translation, key.rotation * glm::inverse(idle.rotation)};
    };
    const float stance = std::clamp(crouch, 0.f, 1.f);
    const auto delta = [&](const TurnStep& step, std::size_t slot) -> Joint {
        if (!step.direction) return {};
        if (stance <= 0) return sample_stance(turns_[0], step, slot);
        if (stance >= 1) return sample_stance(turns_[1], step, slot);
        return mix_joint(sample_stance(turns_[0], step, slot), sample_stance(turns_[1], step, slot), stance);
    };
    std::array<int, max_bones> slots;
    slots.fill(-1);
    std::array<bool, max_bones> needed{};
    for (std::size_t s = 0; s < legs_.slots.size(); ++s) {
        const auto bone = animated[legs_.slots[s]];
        slots[bone] = static_cast<int>(s);
        for (int i = static_cast<int>(bone); i >= 0 && !needed[i]; i = parents[i]) needed[i] = true;
    }

    // stage() reflects Y in rig space, so positive world yaw is negative rig Z rotation.
    const auto rotation = glm::angleAxis(-offset, glm::vec3(0, 0, 1));
    const auto relative = [](const Space& parent, const Space& child) -> Joint {
        const auto inverse = glm::conjugate(parent.r);
        return {inverse * (child.p - parent.p), glm::normalize(inverse * child.r)};
    };
    std::array<Space, max_bones> original, adjusted;
    const Space origin{};
    for (std::size_t i = 0; i < parents.size(); ++i) {
        const int parent = parents[i];
        const bool parent_turns = parent >= 0 && slots[parent] >= 0;
        if (!needed[i] && !parent_turns) continue;
        const auto& original_parent = parent >= 0 ? original[parent] : origin;
        const auto& adjusted_parent = parent >= 0 ? adjusted[parent] : origin;
        auto& joint = pose.joints[i];
        original[i] = compose(original_parent, joint);
        const int slot = slots[i];
        if (slot < 0) {
            adjusted[i] = original[i];
            if (parent_turns) joint = relative(adjusted_parent, original[i]);
            continue;
        }
        auto key = delta(turn.step, slot);
        if (turn.outgoing_weight > 0) key = mix_joint(key, delta(turn.outgoing, slot), turn.outgoing_weight);
        joint.translation += key.translation;
        joint.rotation = key.rotation * joint.rotation;
        adjusted[i] = compose(adjusted_parent, joint);
        if (!parent_turns) {
            adjusted[i] = {rotation * adjusted[i].p, rotation * adjusted[i].r};
            joint = relative(adjusted_parent, adjusted[i]);
        }
    }
}

void Rig::set_shoulders(Pose& pose, std::string_view agent) const
{
    if (!narrow_shoulders(agent)) return;
    const auto [shoulder, elbow, hand, pole, first, second, third] = support_;
    const bool arms = std::ranges::max(support_) < parents_.size();
    std::array<Space, max_bones> cs;
    const auto pose_spaces = [&] {
        for (std::size_t i = 0; i < parents_.size(); ++i) {
            const int parent = parents_[i];
            cs[i] = compose(parent < 0 ? Space{} : cs[parent], pose.joints[i]);
        }
    };
    // Narrowing moves the gun with the right arm and the left hand the other way.
    Space grip{};
    bool gripping = false;
    if (arms) {
        pose_spaces();
        const auto inverse = glm::inverse(cs[weapon_bone_].r);
        grip = {inverse * (cs[hand].p - cs[weapon_bone_].p), glm::normalize(inverse * cs[hand].r)};
        // Two handed gun holds keep the wrist within 46 cm of the gun, melee holds beyond 55 cm.
        gripping = glm::length(grip.p) < 50.f;
    }
    const glm::vec3 left(narrowShoulderCm[0], narrowShoulderCm[1], narrowShoulderCm[2]);
    if (shoulder < parents_.size()) pose.joints[shoulder].translation = left;
    if (right_shoulder_ < parents_.size()) pose.joints[right_shoulder_].translation = -left;
    if (!gripping) return;
    pose_spaces();
    const auto& gun = cs[weapon_bone_];
    solve_arm(pose, parents_, cs, shoulder, elbow, hand, pole,
              {gun.p + gun.r * grip.p, glm::normalize(gun.r * grip.r)});
}

void Rig::grip_vandal_magazine(Pose& pose) const
{
    const auto [sh, el, hand, pole, first, second, third] = support_;
    if (std::ranges::max(support_) >= parents_.size()) return;
    std::array<Space, max_bones> cs;
    for (std::size_t i = 0; i < parents_.size(); ++i) {
        const int parent = parents_[i];
        cs[i] = compose(parent < 0 ? Space{} : cs[parent], pose.joints[i]);
    }
    // Center the curled finger across the magazine and seat its return segment on
    // Magazine_Main's forward plane (default Vandal, cm in R_WeaponPoint space).
    const auto& gun = cs[weapon_bone_];
    const auto local = [&](unsigned i) { return glm::inverse(gun.r) * (cs[i].p - gun.p); };
    const auto middle = local(second);
    const float lateral = (local(first).x + middle.x) * .5f;
    const float forward = (middle.z + local(third).z) * .5f;
    const auto delta = gun.r * glm::vec3{-lateral, 0.f, 28.281f - forward};
    solve_arm(pose, parents_, cs, sh, el, hand, pole, {cs[hand].p + delta, cs[hand].r});
}

void Locomotion::upper_body(Pose& pose, std::span<const int> parents, std::span<const unsigned> animated,
                            std::span<const LocomotionWeight> sway, double phase, float crouch, float amount,
                            bool hand_ik, const Pose* still_hold) const
{
    const auto& u = ub_;
    const float k = std::clamp(amount, 0.f, 1.f);
    const auto n = std::min<std::size_t>(parents.size(), max_bones);
    if (!u.loaded || k <= 0 || animated.size() < u.stand.size()) return;
    const auto bone = [&](unsigned slot) { return animated[slot]; };

    // IdlePoseUB / CrouchPoseUB (TwoWayBlend_4 by crouch), local space.
    Pose still = pose;
    const float c = std::clamp(crouch, 0.f, 1.f);
    for (std::size_t s = 0; s < u.stand.size(); ++s) {
        if (still_hold) {
            still.joints[animated[s]] = still_hold->joints[animated[s]];
            continue;
        }
        const auto& a = u.stand[s];
        const auto& b = u.crouch[s];
        still.joints[animated[s]] = c <= 0 ? a : c >= 1 ? b
            : Joint{glm::mix(a.translation, b.translation, c), nlerp(a.rotation, b.rotation, c)};
    }
    // ApplyAdditive_6: still pose + NavAdd sway (only Splitter and MasterWeaponAim survive the graph).
    Pose added = still;
    thread_local std::vector<glm::vec3> dt;
    thread_local std::vector<glm::quat> dq;
    if (mix(upper_, sway, phase, dt, dq)) {
        for (std::size_t s = 0; s < upper_.slots.size(); ++s) {
            if (upper_.slots[s] >= animated.size()) continue;
            auto& j = added.joints[animated[upper_.slots[s]]];
            j = {j.translation + dt[s], glm::normalize(dq[s] * j.rotation)};
        }
    }

    const auto spine1 = bone(u.spine1), aim = bone(u.aim), weapon = bone(u.weapon);
    // Only the aim rotation reads the additive hierarchy. Compose its ancestors
    // in the same root-to-leaf order, normalizing at every link.
    std::array<unsigned, max_bones> chain;
    std::size_t depth = 0;
    for (int i = static_cast<int>(aim); static_cast<std::size_t>(i) < n && depth < n; i = parents[i])
        chain[depth++] = static_cast<unsigned>(i);
    glm::quat aim_rotation(1, 0, 0, 0);
    while (depth) aim_rotation = glm::normalize(aim_rotation * added.joints[chain[--depth]].rotation);

    // LayeredBoneBlend_8/9/10 with mesh-space rotation: those bones keep the source pose's component-space
    // rotation under the legs' Splitter, with the source's local translation.
    std::array<Space, max_bones> cs_still, cs{};
    std::array<bool, max_bones> upper{};
    Pose out = pose;
    for (std::size_t i = 0; i < n; ++i) {
        const int parent = parents[i];
        const Space base{};
        cs_still[i] = compose(parent >= 0 ? cs_still[parent] : base, still.joints[i]);
        upper[i] = i == spine1 || i == weapon || (parent >= 0 && upper[parent]);
        const Space& up = parent >= 0 ? cs[parent] : base;
        if (i == aim) {
            out.joints[i] = {added.joints[i].translation, glm::normalize(glm::inverse(up.r) * aim_rotation)};
        } else if (upper[i]) {
            out.joints[i] = {still.joints[i].translation, glm::normalize(glm::inverse(up.r) * cs_still[i].r)};
        }
        cs[i] = compose(up, out.joints[i]);
    }

    // TwoBoneIK_3 / _2: stretch from 98 % up to 110 %, joint toward the IKpv bone, hand rotation from the target.
    // The game moves L_Weapon_HandOffset at runtime from the gun's grip data (13 cm and 76 degrees off the hand in
    // the still pose), so each hand's target is where it sits on MasterWeapon in the still pose.
    const auto arm = [&](const UpperBody::Arm& a) {
        const auto sh = bone(a.shoulder), el = bone(a.elbow), hand = bone(a.hand);
        const auto pole = bone(a.pole);
        const auto inv_still = glm::inverse(cs_still[weapon].r);
        const Space grip{inv_still * (cs_still[hand].p - cs_still[weapon].p), glm::normalize(inv_still * cs_still[hand].r)};
        const Space goal{cs[weapon].p + cs[weapon].r * grip.p, glm::normalize(cs[weapon].r * grip.r)};
        solve_arm(out, parents, cs, sh, el, hand, pole, goal);
    };
    if (hand_ik) {
        arm(u.right);
        arm(u.left);
    }

    for (std::size_t i = 0; i < n; ++i) {
        auto& j = pose.joints[i];
        j = {glm::mix(j.translation, out.joints[i].translation, k), nlerp(j.rotation, out.joints[i].rotation, k)};
    }
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 8172-8195) @f74986c
std::string_view motion(std::string_view base, bool moving, bool running, std::string_view dir)
{
    constexpr std::string_view gaits[3][4] = {
        {"walk", "walkE", "walkW", "walkS"},
        {"run", "runE", "runW", "runS"},
        {"crouchWalk", "crouchWalkE", "crouchWalkW", "crouchWalkS"},
    };
    if (moving) {
        if (base == "stand") {
            base = running ? "run" : "walk";
        } else if (base == "crouch") {
            base = "crouchWalk";
        }
        const unsigned index = dir == "right" ? 1 : dir == "left" ? 2 : dir == "back" ? 3 : 0;
        for (const auto& gait : gaits) {
            if (base == gait[0]) {
                return gait[index];
            }
        }
    }
    return base;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 7033-7046) @f74986c
std::string_view direction(glm::vec2 velocity, float yaw, std::string_view prior)
{
    const auto unit = glm::normalize(velocity);
    const float fwd = glm::dot(unit, glm::vec2(std::sin(yaw), std::cos(yaw)));
    const float right = glm::dot(unit, glm::vec2(-std::cos(yaw), std::sin(yaw)));
    const std::pair<std::string_view, float> components[] = {
        {"forward", fwd}, {"right", right}, {"left", -right}, {"back", -fwd}};
    auto closest = components[0];
    for (const auto& value : components) {
        if (value.first == prior && value.second > .573576436351046f) {
            return prior;
        }
        if (value.second > closest.second) {
            closest = value;
        }
    }
    return closest.first;
}

// Bandit has Compact action clips and uses the shared pistol hold. Blade Storm uses the knife hold.
std::string_view weapon_hold(std::string_view weapon)
{
    // Check specific melee archetypes before generic weapon/skin names so e.g.
    // "champions-2024-jade-sword" or "onimaru-kunitsuna-standard" get the sword hold.
    constexpr std::pair<std::string_view, std::string_view> holds[] = {
        {"champions-2024-blade", "melee_sword"}, {"champions-2024-jade-sword", "melee_sword"},
        {"onimaru", "melee_sword"}, {"kunitsuna", "melee_sword"}, {"ruined-king", "melee_sword"},
        {"naru-kami", "melee_sword"}, {"sword", "melee_sword"},
        {"prime-axe", "melee_aggressive"}, {"soulstrife", "melee_aggressive"},
        {"axe", "melee_aggressive"}, {"crowbar", "melee_aggressive"},
        {"xenohunter", "melee_tactical"}, {"phaseguard-splitter", "melee_tactical"},
        {"karambit", "melee_fury"}, {"butterfly", "melee_fury"}, {"firefly", "melee_fury"},
        {"kunai", "melee_fury"}, {"silkleaf-fan", "melee_fury"}, {"sigil", "melee_fury"},
        // Ability_Melee_Base poses the stock knife with TP_Core_Melee_S0_Tactical.
        {"melee", "melee_tactical"}, {"knife", "melee_tactical"}, {"bladestorm", "melee"},
        {"headhunter", "headhunter"}, {"tourdeforce", "tourdeforce"},
        {"classic", "pistol"}, {"bandit", "pistol"}, {"frenzy", "autopistol"}, {"ghost", "luger"},
        {"sheriff", "revolver"}, {"shorty", "slim"},
        {"phantom", "carbine"}, {"bulldog", "burst"}, {"guardian", "dmr"},
        {"warden", "battlerifle"}, {"spectre", "mp5"}, {"stinger", "vector"},
        {"ares", "lmg"}, {"odin", "hmg"}, {"operator", "boltsniper"},
        {"marshal", "leversniper"}, {"outlaw", "doublesniper"},
        {"bucky", "pumpshotgun"}, {"judge", "autoshotgun"},
        {"vandal", "vandal"}};
    for (const auto& [needle, hold] : holds) {
        if (weapon.find(needle) != weapon.npos) {
            return hold;
        }
    }
    return {};
}

std::string_view resolve_hold(const Rig& rig, std::string_view weapon)
{
    if (weapon.empty()) {
        return {};
    }
    const auto wanted = weapon_hold(weapon);
    if (!wanted.empty() && rig.has_hold(wanted)) {
        return wanted;
    }
    if (wanted.starts_with("melee_") && rig.has_hold("melee")) {
        return "melee";
    }
    if (wanted == "headhunter" && rig.has_hold("revolver")) {
        return "revolver";
    }
    if (wanted == "tourdeforce" && rig.has_hold("boltsniper")) {
        return "boltsniper";
    }
    static std::set<std::string, std::less<>> reported;
    const auto fallback = wanted == "melee" || wanted.starts_with("melee_") || !rig.has_hold("vandal")
        ? std::string_view{} : "vandal";
    if (reported.emplace(std::string(weapon)).second) {
        av::log(av::LogLevel::info, "3P hold for " + std::string(weapon) + " (" +
            (wanted.empty() ? std::string("no clip set for its class") : std::string(wanted) +
            " missing from rig.pack") + "), using " +
            (fallback.empty() ? std::string("the unarmed pose") : std::string(fallback) + " rifle hold"));
    }
    return fallback;
}

std::string_view weapon_action_class(std::string_view weapon)
{
    if (weapon.empty()) {
        return {};
    }
    constexpr std::pair<std::string_view, std::string_view> classes[] = {
        {"vandal", "ak"}, {"phantom", "carbine"}, {"bulldog", "burst"},
        {"guardian", "dmr"}, {"warden", "battlerifle"}, {"classic", "basepistol"},
        {"frenzy", "autopistol"}, {"ghost", "luger"}, {"sheriff", "revolver"}, {"headhunter", "revolver"},
        {"shorty", "slim"}, {"bandit", "compact"}, {"spectre", "mp5"},
        {"stinger", "vector"}, {"ares", "lmg"}, {"odin", "hmg"},
        {"operator", "boltsniper"}, {"tourdeforce", "boltsniper"}, {"marshal", "leversniper"}, {"outlaw", "doublesniper"},
        {"bucky", "pumpshotgun"}, {"judge", "autoshotgun"}, {"melee", "melee"},
        {"knife", "melee"}
    };
    for (const auto& [needle, cls] : classes) {
        if (weapon.find(needle) != weapon.npos) {
            return cls;
        }
    }
    return {};
}

std::string select_reload_clip(const Rig& rig, std::string_view weapon)
{
    const auto cls = weapon_action_class(weapon);
    if (cls.empty() || cls == "melee") {
        return {};
    }
    const auto key = "reload:" + std::string(cls);
    if (rig.has_clip(key)) {
        return key;
    }
    return cls == "ak" && rig.has_clip("reload:vandal") ? std::string("reload:vandal") : std::string{};
}

std::string select_equip_clip(const Rig& rig, std::string_view weapon, bool fast)
{
    const auto cls = weapon_action_class(weapon);
    if (cls.empty()) {
        return {};
    }
    if (fast) {
        const auto fast_class = cls == "compact" ? "luger" : cls == "battlerifle" ? "carbine" : cls;
        const auto key = "equipfast:" + std::string(fast_class);
        if (rig.has_clip(key)) return key;
    }
    const auto key = "equip:" + std::string(cls);
    return rig.has_clip(key) ? key : std::string{};
}

std::string select_melee_attack_clip(const Rig& rig, unsigned combo, bool heavy,
                                     std::string_view skin)
{
    // Melee_Skymage_Lv1 maps its fourth 3P attack to the first swing's montage.
    if (skin.starts_with("suit-of-aeris") && combo % 4u == 3u) combo = 0;
    if (heavy) {
        return rig.has_clip("attack:melee_alt") ? std::string("attack:melee_alt") : std::string{};
    }
    const auto key = "attack:melee" + std::to_string((combo % 4u) + 1u);
    if (rig.has_clip(key)) {
        return key;
    }
    return rig.has_clip("attack:melee1") ? std::string("attack:melee1") : std::string{};
}

std::string select_fire_clip(const Rig& rig, std::string_view weapon, bool zoomed)
{
    const auto cls = fire_action_class(weapon);
    if (cls.empty() || cls == "melee") {
        return {};
    }
    if (zoomed) {
        const auto key = "firezoomed:" + std::string(cls);
        if (rig.has_clip(key)) {
            return key;
        }
    }
    const auto key = "fire:" + std::string(cls);
    return rig.has_clip(key) ? key : std::string{};
}

float action_overlay_weight(double elapsed, double duration, double fade_in, double fade_out)
{
    if (duration <= 0 || elapsed < 0 || fade_in < 0 || fade_out < 0) {
        return 0.f;
    }
    const auto smooth = [](float t) { return t * t * (3 - 2 * t); };
    if (elapsed < fade_in && fade_in > 0) {
        return smooth(float(elapsed / fade_in));
    }
    if (elapsed <= duration) {
        return 1.f;
    }
    if (fade_out <= 0 || elapsed >= duration + fade_out) {
        return 0.f;
    }
    return smooth(float(1 - (elapsed - duration) / fade_out));
}

std::string_view hold_weapon(std::string_view weapon, std::string_view skin, bool skin_matches)
{
    const bool melee = weapon == "melee" || weapon == "knife";
    return melee && skin_matches && !weapon_hold(skin).empty() ? skin : weapon;
}

#include "drawn_motion.inc"

namespace {

void apply_locomotion(BodyAnimation& state, const BodyActor& actor, const Rig& rig,
                      const Locomotion& loco, double seconds, bool eligible, bool sway, bool rifle_still)
{
    const auto reset_blendspaces = [&] {
        for (auto& f : state.loco_filter) f.reset();
        for (auto& w : state.loco_weights) w.reset();
    };
    if (state.loco_born != actor.born || state.loco_at < 0 || seconds < state.loco_at || seconds - state.loco_at > .25) {
        state.loco_born = actor.born;
        state.loco_alpha = 0;
        state.loco_moving = false;
        state.loco_airborne = false;
        state.loco_phase = 0;
        state.loco_at = seconds;
        state.stop_at = state.stop_cut = state.land_at = -1;
        state.fall_speed = 0;
        state.planted_turn.reset(actor.yaw);
        reset_blendspaces();
    }
    const double dt = std::max(0.0, seconds - state.loco_at);
    state.loco_at = seconds;
    glm::vec2 horiz_vel = state.gait.velocity;
    bool vel_moving = state.gait.moving;
    if (actor.has_velocity) {
        const glm::vec2 v{actor.velocity.x, actor.velocity.z};
        const float speed = glm::length(v);
        horiz_vel = speed < 20.f ? v : glm::vec2{};
        vel_moving = !plant_feet(true, v);
    }
    const bool moving = eligible && vel_moving;
    glm::vec2 raw{};
    if (moving) {
        const float yaw = actor.yaw;
        const glm::vec2 forward{std::sin(yaw), std::cos(yaw)};
        const glm::vec2 right{-std::cos(yaw), std::sin(yaw)};
        const float scale = actor.scale > .05f ? actor.scale : 1.f;
        // m/s -> cm/s; a bigger model takes longer strides, so it reads as a slower input.
        raw = glm::vec2(glm::dot(horiz_vel, right), glm::dot(horiz_vel, forward)) * (100.f / scale);
    }
    const auto& blend = loco.blend();
    if (const auto& turns = loco.turn_settings(); turns && !actor.snapshot_turn) {
        state.planted_turn.update(actor.yaw, dt, eligible && !moving, actor.crouch >= .5f, *turns, loco.turn_seconds(),
                                  std::max(blend.exit, 1e-3f));
    }
    if (moving && !state.loco_moving && state.loco_alpha == 0.f && blend.reset_on_enter) {
        // An interrupted exit still has a live Movement pose. Reset after the fade reaches Idle.
        state.loco_phase = 0;
        reset_blendspaces();
    }
    // The stop additive starts when a grounded agent stops moving; moving again cuts it off.
    if (state.loco_moving && !moving && eligible) {
        state.stop_at = seconds;
        state.stop_cut = -1;
    } else if (moving && !state.loco_moving && state.stop_at >= 0) {
        state.stop_cut = seconds;
    }
    state.loco_moving = moving;
    // A runner lands already running. The clip crossfade covers the change from the air pose.
    if (state.loco_airborne && moving) state.loco_alpha = 1;
    state.loco_airborne = !actor.grounded;
    const float rate = moving ? 1.f / std::max(1e-3f, blend.enter) : -1.f / std::max(1e-3f, blend.exit);
    state.loco_alpha = std::clamp(state.loco_alpha + rate * static_cast<float>(dt), 0.f, 1.f);
    if (!eligible) state.loco_alpha = 0;
    if (state.loco_alpha <= 0) return;

    using Layer = Locomotion::Layer;
    const float c = std::clamp(actor.crouch, 0.f, 1.f);
    // Scratch never escapes this synchronous blend. Keep capacity per sampling thread.
    thread_local std::vector<LocomotionWeight> layers[2], target;
    for (auto& layer : layers) layer.clear();
    for (int i = 0; i < 4; ++i) {
        const auto layer = i < 2 ? Layer::legs : Layer::upper;
        const bool crouched = i % 2 == 1;
        const auto& smooth = loco.smoothing(layer, crouched);
        const auto input = state.loco_filter[i].update(seconds, raw, smooth);
        loco.set_weights(layer, crouched, input, target, rig.drawn() && !actor.hitbox_pose);
        const float share = crouched ? c : 1 - c;
        for (const auto& w : state.loco_weights[i].update(target, smooth.weight_speed, dt)) {
            if (share * w.weight > 1e-4f) layers[i / 2].push_back({w.clip, share * w.weight, w.rate});
        }
    }
    const auto& legs = layers[0];
    const auto& upper = layers[1];
    // One phase for both layers (sync group RunBase, led by the legs).
    state.loco_phase += dt * loco.cycle_rate(Layer::legs, legs);
    const float alpha = state.loco_alpha;
    const float a = alpha * alpha * (3 - 2 * alpha); // EAlphaBlendOption::HermiteCubic
    // The held weapon's still pose, before the moving legs replace its lower body.
    std::optional<Pose> held;
    if (sway && !rifle_still) held = state.current;
    loco.apply(Layer::legs, state.current, rig.animated(), legs, state.loco_phase, a);
    // VALORANT's Movement state keeps the weapon's still UB pose in component space, sways only the gun
    // bone and pulls the hands onto it (Locomotion::upper_body).
    if (sway) {
        loco.upper_body(state.current, rig.parents(), rig.animated(), upper, state.loco_phase, actor.crouch, a,
                        true, held ? &*held : nullptr);
    }
}

} // namespace

// port: app/site/next/js/CnrSARj_.js (beautified 5630-5703, 5745-5780) @f74986c
const Pose& animate_body(BodyAnimation& state, const BodyActor& actor, std::string clip,
                         std::string_view hold, const ActionOverlay& action, const Rig& rig, double seconds)
{
    const auto* locomotion = rig.locomotion();
    // Only a pose nothing hit-tests gets the drawn movement.
    const auto* drawn = !actor.hitbox_pose && !actor.rewind_pose && !actor.dead ? rig.drawn() : nullptr;
    const auto base_name = std::string_view(clip).substr(0, clip.find(':'));
    const bool jumping = base_name == "jump" || base_name == "crouchJump";
    const bool falling = base_name == "fall" || base_name == "crouchFall";
    // The game has no landing pose, only additives over the movement it lands into.
    if (drawn && base_name == "land" && drawn->clips.contains("landUpper") &&
        (actor.motion == "stand" || actor.motion == "crouch")) {
        clip = std::string(actor.motion) + clip.substr(base_name.size());
    }
    // Live actors use the authored 3P blendspaces. Offscreen rewind verification can sample
    // the legacy stateless pose directly.
    const bool navigation = locomotion && !actor.rewind_pose && actor.grounded && !actor.dead &&
        (actor.motion == "stand" || actor.motion == "crouch");
    // The class of "run:pistol:ads". The sway is shared by every gun: only the Odin ("hmg") and melee
    // replace RunUpperBody3P in the game's assets, so those keep their own clip.
    std::string_view held = clip;
    const bool ads = held.ends_with(":ads");
    if (ads) held.remove_suffix(4);
    const auto colon = held.find(':');
    held = colon == held.npos ? std::string_view{} : held.substr(colon + 1);
    const bool rifle_still = clip.ends_with(":vandal");
    const Locomotion* own = nullptr;
    if (drawn) {
        if (const auto it = drawn->holds.find(held); it != drawn->holds.end()) own = &it->second;
    }
    const bool drawn_sway = drawn && (own || (!held.empty() && held != "hmg" && !held.starts_with("melee")));
    const bool sway = navigation && locomotion->has_upper_body() && (rifle_still || drawn_sway);
    const std::string weapon_class(held);
    if (sway) clip = rig.clip_for_hold(actor.motion, std::string(held), ads);
    const std::string key = !action.clip.empty() ? clip + "+" + action.clip : clip;
    if (actor.rewind_pose || state.last_draw < 0 || seconds - state.last_draw >= .25) {
        state.fade_start = -1;
    } else if (key != state.clip) {
        const auto fade = navigation_transition_fade(state.clip, key, actor.dead);
        if (fade.duration > 0.f) {
            state.previous = state.current;
            state.fade_start = seconds;
            state.fade_duration = fade.duration;
            state.fade_linear = fade.linear;
        } else {
            state.fade_start = -1;
        }
    }
    if (actor.rewind_pose) {
        if (locomotion && locomotion->turn_settings()) {
            state.planted_turn.reset(actor.yaw);
            state.loco_at = -1;
        }
        state.current = snapshot_pose(rig, actor.velocity, actor.grounded, actor.yaw, actor.crouch,
                                      hold, actor.ads_blend, actor.gait_time, actor.duel_air_time);
    } else {
        // Air and land clips run from takeoff or touchdown, not from the shared gait clock.
        const bool timed = state.gait.air_start >= 0 && (!actor.grounded || clip.starts_with("land"));
        const double air = timed ? seconds - state.gait.air_start : -1.;
        state.current = rig.pose(clip, timed ? air : state.gait.clock, actor.crouch, air);
        if (drawn && timed && !actor.grounded && (jumping || falling)) {
            const auto suffix = clip.substr(clip.find(':') == std::string::npos ? clip.size() : clip.find(':'));
            const auto still = [&](const char* stance) {
                return rig.pose(rig.clip_for_hold(stance, weapon_class, suffix.ends_with(":ads")), 0., 0.f);
            };
            const glm::vec2 forward{std::sin(actor.yaw), std::cos(actor.yaw)};
            const glm::vec2 right{-std::cos(actor.yaw), std::sin(actor.yaw)};
            const glm::vec2 v{actor.velocity.x, actor.velocity.z};
            const auto local = glm::vec2(glm::dot(v, right), glm::dot(v, forward)) * 100.f;
            const auto body = [&](bool low) {
                return rig.air_pose(still(low ? "crouch" : "stand"), jumping, low, weapon_class, local, air);
            };
            const float c = std::clamp(actor.crouch, 0.f, 1.f);
            state.current = c <= 0 ? body(false) : c >= 1 ? body(true)
                : rig.blend(body(false), body(true), c);
        }
    }
    if (locomotion && !actor.rewind_pose) {
        apply_locomotion(state, actor, rig, own ? *own : *locomotion, seconds, navigation, sway,
                         rifle_still && !own);
    }
    if (drawn) {
        // The same fall speed advance_gait asks of a landing. Online players skip its landing clip.
        if (!actor.grounded) {
            state.fall_speed = actor.velocity.y;
            state.land_at = state.stop_at = -1;
        } else {
            if (state.fall_speed < -1.5f) {
                state.land_at = seconds;
                state.land_crouched = actor.crouch >= .5f;
            }
            state.fall_speed = 0;
        }
        // CrouchStop's weight is computed in the game's code, so only the standing stop plays.
        if (state.stop_at >= 0 && actor.crouch < .5f) {
            const float cut = state.stop_cut < 0 ? 1.f : 1.f - smooth01((seconds - state.stop_cut) / .2);
            rig.add_stop(state.current, seconds - state.stop_at, cut);
        }
        if (state.land_at >= 0) rig.add_landing(state.current, seconds - state.land_at, state.land_crouched);
    }
    if (!action.clip.empty() && action.weight > 0) {
        state.current = rig.overlay_upper(std::move(state.current), action.clip,
                                          action.seconds, action.weight);
    }
    if (state.fade_start >= 0) {
        const auto t = float((seconds - state.fade_start) / std::max(1e-4f, state.fade_duration));
        if (t < 1) {
            const float alpha = state.fade_linear ? t : t * t * (3 - 2 * t);
            state.current = rig.blend(state.previous, state.current, alpha);
        } else {
            state.fade_start = -1;
        }
    }
    state.clip = key;
    state.last_draw = seconds;
    return state.current;
}

float snapshot_ads(std::uint16_t ads, unsigned zoom)
{
    // Some snapshots report the zoom level without a blend value.
    return ads == 0 && zoom > 0 ? 1.f : float(ads) / 65535.f;
}

Pose snapshot_pose(const Rig& rig, glm::vec3 velocity, bool grounded, float yaw, float crouch,
                   std::string_view weapon, float ads, double seconds, double air_seconds)
{
    const auto hold = resolve_hold(rig, weapon);
    const auto smooth = [](float value, float from, float to) {
        const float t = std::clamp((value - from) / (to - from), 0.f, 1.f);
        return t * t * (3 - 2 * t);
    };
    const auto body = [&](bool aimed) {
        const auto sample = [&](std::string_view base, double time) {
            return rig.pose(rig.clip_for_hold(base, hold, aimed), time, 0.f);
        };
        if (!grounded) {
            // No takeoff history here, so the legs use the same fixed frame as the upper body.
            const auto air = [&](std::string_view base) {
                return rig.pose(rig.clip_for_hold(base, hold, aimed),
                                air_seconds >= 0 ? air_seconds : seconds, crouch, air_seconds);
            };
            const float rising = smooth(velocity.y, -.6f, .9f);
            if (rising <= 0) return air("fall");
            if (rising >= 1) return air("jump");
            return rig.blend(air("fall"), air("jump"), rising);
        }
        const glm::vec2 horizontal{velocity.x, velocity.z};
        const float speed = glm::length(horizontal);
        const auto legs = [&](std::string_view stance) {
            const bool low = stance == "crouch";
            const float moving = speed < 20.f ? smooth(speed, 0.f, low ? 1.5f : 2.6f) : 0.f;
            if (moving <= 0) return sample(stance, seconds);
            const glm::vec2 unit = horizontal / speed;
            const float forward = glm::dot(unit, glm::vec2(std::sin(yaw), std::cos(yaw)));
            const float right = glm::dot(unit, glm::vec2(-std::cos(yaw), std::sin(yaw)));
            const float sideways = std::atan2(std::abs(right), std::abs(forward)) * 2 /
                std::numbers::pi_v<float>;
            const auto stride = [&](bool running) {
                const auto step = [&](std::string_view direction) {
                    const auto clip = motion(stance, true, running, direction);
                    // Walk and run share one cadence so blending them never crosses the feet.
                    // Their planted feet travel 2.6 m/s over .867 s and 5.8 m/s over .6 s, so
                    // .65 s fits both the 3.2 m/s walk and the 5.4 m/s run.
                    constexpr double cycle = .65;
                    return sample(clip, low ? seconds : seconds / cycle *
                        rig.clip_duration(rig.clip_for_hold(clip, hold, aimed)));
                };
                const auto along = forward >= 0 ? "forward" : "back";
                const auto across = right >= 0 ? "right" : "left";
                if (sideways <= 0) return step(along);
                if (sideways >= 1) return step(across);
                return rig.blend(step(along), step(across), sideways);
            };
            const float run = low ? 0.f : smooth(speed, 3.45f, 5.f);
            auto pose = run <= 0 ? stride(false) : run >= 1 ? stride(true)
                : rig.blend(stride(false), stride(true), run);
            return moving >= 1 ? pose : rig.blend(sample(stance, seconds), std::move(pose), moving);
        };
        if (crouch <= 0) return legs("stand");
        if (crouch >= 1) return legs("crouch");
        return rig.blend(legs("stand"), legs("crouch"), crouch);
    };
    if (ads <= 0) return body(false);
    if (ads >= 1) return body(true);
    return rig.blend(body(false), body(true), ads);
}

std::string advance_gait(GaitState& state, glm::vec3 position, glm::vec3 velocity,
    bool has_velocity, bool grounded, float yaw, float crouch,
    std::string_view base_motion, std::string_view weapon, bool ads,
    bool snapshot_gait, std::uint64_t born, unsigned actor_id, double seconds,
    const Rig& rig, double gait_time)
{
    const double dt = seconds - state.at;
    const bool use_snapshot = snapshot_gait && has_velocity;
    if (use_snapshot && gait_time >= 0) {
        // A rewind has no renderer history. Select the gait from this sample alone.
        const glm::vec2 horizontal{velocity.x, velocity.z};
        const float speed = glm::length(horizontal);
        const bool moving = speed > .2f && speed < 20.f;
        const auto dir = moving ? direction(horizontal, yaw, {}) : "forward";
        const bool rising = velocity.y > .25f;
        const auto base = grounded ? motion(base_motion, moving, speed >= 4.4f, dir)
            : rising ? (crouch >= .5f ? "crouchJump" : "jump")
                     : (crouch >= .5f ? "crouchFall" : "fall");
        if (state.born != born || dt > .25 || dt < -.25) state.air_start = -1;
        if (grounded) state.air_start = -1;
        else if (state.air_start < 0) state.air_start = seconds;
        state.born = born;
        state.clock = gait_time;
        state.at = seconds;
        return rig.clip_for_hold(base, resolve_hold(rig, weapon), ads);
    }
    float speed = 0;
    if (state.born != born || dt < 0 || dt > .25) {
        state = GaitState{};
        state.born = born;
        state.clock = seconds + actor_id * .37;
        state.was_grounded = grounded;
        if (use_snapshot) {
            if (!grounded) state.air_start = seconds;
            const glm::vec2 horiz_vel(velocity.x, velocity.z);
            state.velocity = horiz_vel;
            speed = glm::length(horiz_vel);
            if (speed < 20.f) {
                state.moving = speed > .2f;
                state.running = speed >= 4.4f;
                state.move_direction = state.moving
                    ? direction(horiz_vel, yaw, state.move_direction) : "forward";
            }
            state.last_vertical_velocity = velocity.y;
        }
    } else if (dt > 0) {
        glm::vec2 horiz_vel{};
        float vertical_vel = 0;
        if (use_snapshot) {
            horiz_vel = {velocity.x, velocity.z};
            vertical_vel = velocity.y;
        } else {
            const auto delta = position - state.position;
            horiz_vel = glm::vec2(delta.x, delta.z) / float(dt);
            vertical_vel = delta.y / float(dt);
        }
        speed = glm::length(horiz_vel);
        state.velocity = speed < 20.f ? horiz_vel : glm::vec2{};
        if (speed < 20.f) {
            state.moving = speed > .2f;
            state.running = speed >= (state.running ? 3.8f : 4.4f);
            state.move_direction = state.moving
                ? direction(horiz_vel, yaw, state.move_direction) : "forward";
        }
        if (use_snapshot) {
            if (!grounded) {
                if (state.was_grounded) state.air_start = seconds;
                state.land_until = -1;
            } else if (!state.was_grounded && state.last_vertical_velocity < -1.5f) {
                state.air_start = seconds;
                state.land_until = seconds + .18;
            }
            state.was_grounded = grounded;
            state.last_vertical_velocity = vertical_vel;
        }
        const auto gait = motion(base_motion, state.moving, state.running, state.move_direction);
        double natural_speed = 0;
        if (!use_snapshot || grounded) {
            if (crouch >= .5f && state.moving) {
                natural_speed = 1.62;
            } else {
                natural_speed = gait.starts_with("crouchWalk") ? 1.62
                    : gait.starts_with("walk") ? 2.97 : gait.starts_with("run") ? 5.4 : 0;
            }
        }
        const double want = natural_speed > 0 && speed < 20.f
            ? std::clamp(speed / natural_speed, .1, 1.5) : 1;
        state.rate += (want - state.rate) * std::min(1., dt * 60);
        state.clock += dt * state.rate;
    }
    if (gait_time >= 0) state.clock = gait_time;
    state.position = position;
    state.at = seconds;
    std::string_view base;
    if (use_snapshot && !grounded) {
        base = velocity.y > .25f
            ? (crouch >= .5f ? "crouchJump" : "jump")
            : (crouch >= .5f ? "crouchFall" : "fall");
    } else if (use_snapshot && seconds < state.land_until && speed < 3.5f) {
        base = "land";
    } else {
        base = motion(base_motion, state.moving, state.running, state.move_direction);
    }
    return rig.clip_for_hold(base, resolve_hold(rig, weapon), ads);
}

namespace {

std::string_view base_weapon(std::string_view id)
{
    constexpr std::string_view known[] = {
        "vandal", "phantom", "operator", "tourdeforce", "warden", "guardian", "bulldog", "spectre",
        "stinger", "sheriff", "headhunter", "bladestorm", "bandit", "ghost", "classic", "marshal",
        "outlaw", "ares", "odin", "bucky", "judge", "frenzy", "shorty"
    };
    for (const auto weapon : known) {
        if (!id.empty() && id.find(weapon) != id.npos) {
            return weapon;
        }
    }
    return {};
}

} // namespace

bool skin_matches_slot(std::string_view skin, std::string_view weapon,
                       std::string_view stock_weapon)
{
    if (skin.empty() || skin == "default") {
        return false;
    }
    const auto skin_base = base_weapon(skin);
    const auto slot = !stock_weapon.empty() ? stock_weapon : weapon;
    const auto slot_base = base_weapon(slot);
    if (!skin_base.empty() && skin_base == slot_base) {
        return true;
    }
    return (slot == "melee" || slot == "knife") && skin_base.empty();
}

std::string_view resolve_weapon_pack(const std::set<std::string, std::less<>>& available,
                                     std::string_view weapon,
                                     std::string_view stock_weapon)
{
    if (available.empty()) {
        return {};
    }
    if (weapon.empty() && stock_weapon.empty()) {
        return {};
    }
    if (!weapon.empty() && available.contains(weapon)) {
        return weapon;
    }
    if (!stock_weapon.empty() && available.contains(stock_weapon)) {
        return stock_weapon;
    }
    const auto slot = stock_weapon.empty() ? weapon : stock_weapon;
    if (slot == "melee" || slot == "knife") {
        return available.contains("melee") ? "melee" : std::string_view{};
    }
    const auto base = base_weapon(weapon);
    if (!base.empty() && available.contains(base)) {
        return base;
    }
    if (base == "bladestorm" || stock_weapon == "bladestorm") {
        return {};
    }
    if (available.contains("vandal")) {
        return "vandal";
    }
    if (available.contains("classic")) {
        return "classic";
    }
    return *available.begin();
}

std::string_view resolve_skin_pack(const std::set<std::string, std::less<>>& available,
                                   std::string_view skin, std::string_view weapon,
                                   std::string_view stock_weapon)
{
    if (!skin.empty() && available.contains(skin) && skin_matches_slot(skin, weapon, stock_weapon)) {
        return skin;
    }
    return resolve_weapon_pack(available, weapon, stock_weapon);
}

}
