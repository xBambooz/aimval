#include "agent_data.hpp"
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
    if (const auto configured = _wgetenv(L"AIMVAL_CONTENT")) {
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

std::vector<Joint> joints(Bytes pos, Bytes rot)
{
    require(pos.size() % 6 == 0 && rot.size() % 8 == 0 && pos.size() / 6 == rot.size() / 8,
            "Invalid agent joint arrays");
    std::vector<Joint> result;
    for (unsigned i = 0; i < pos.size() / 6; ++i) {
        const auto q = vector<std::int16_t, 4>(rot, i, 32767);
        result.push_back({vector<std::int16_t, 3>(pos, i, 1), {q.w, q.x, q.y, q.z}});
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

}

// port: app/site/next/js/CnrSARj_.js (beautified 4529-4549, 5463-5487) @f74986c
Rig::Rig(const std::filesystem::path& file)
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
    constexpr std::pair<std::string_view, float> pitch_chain[] = {
        {"Spine2", 0.15f}, {"Spine3", 0.20f}, {"Spine4", 0.25f}, {"Neck", 0.20f}, {"Head", 0.20f}
    };
    float weight_sum = 0;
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
        weight_sum += weight;
        pitch_bones_.push_back(std::move(pb));
    }
    if (weight_sum > 0) {
        for (auto& pb : pitch_bones_) {
            pb.weight /= weight_sum;
        }
        std::ranges::sort(pitch_bones_, {}, &PitchBone::index);
    }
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
        auto pose = joints(field_bytes(base, "t", decoded_t), field_bytes(base, "q", decoded_q));
        require(pose.size() == animated_.size(), "Invalid agent base pose size");
        bases_.emplace(name, std::move(pose));
    }
    for (const auto& [name, track] : description.at("tracks").items()) {
        auto moving = track.at("moving").get<std::vector<unsigned>>();
        for (const auto bone : moving) {
            require(bone < animated_.size(), "Invalid agent track bone");
        }
        std::vector<std::byte> decoded_t, decoded_q;
        auto samples = joints(field_bytes(track, "t", decoded_t),
                              field_bytes(track, "q", decoded_q));
        tracks_.emplace(name, Track{std::move(moving), std::move(samples)});
    }
    for (const auto& [name, clip] : description.at("clips").items()) {
        const auto track_name = clip.value("track", std::string{});
        const auto* track = track_name.empty() ? nullptr : &tracks_.at(track_name);
        const auto frames = clip.at("frames").get<unsigned>();
        require(!track || track->frames.size() == std::size_t(frames) * track->moving.size(),
                "Invalid agent track size");
        clips_.emplace(name, Clip{frames, clip.at("duration"), clip.at("ground"),
                                  &bases_.at(clip.at("base").get<std::string>()), track,
                                  clip.value("once", false)});
    }
    fallback_ = {{"phoenix", description.at("phoenix")}, {"bot", description.at("bot")}};
}

void Rig::add_clips(const nlohmann::json& pack)
{
    for (const auto& [name, clip] : pack.at("clips").items()) {
        const auto key = "death:" + name;
        require(!clips_.contains(key), "Duplicate death clip");
        const auto& base = clip.at("base");
        auto pose = joints(base64(base.at("t")), base64(base.at("q")));
        require(pose.size() == animated_.size(), "Invalid death base pose size");
        auto moving = clip.at("moving").get<std::vector<unsigned>>();
        for (const auto bone : moving) {
            require(bone < animated_.size(), "Invalid death track bone");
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
        auto& stored_base = bases_.emplace(key, std::move(pose)).first->second;
        auto& stored_track = tracks_.emplace(key, Track{std::move(moving), std::move(samples)}).first->second;
        clips_.emplace(key, Clip{frames, duration, 0, &stored_base, &stored_track, true});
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

// port: app/site/next/js/CnrSARj_.js (beautified 4514-4528, 5210-5228, 5036-5050) @f74986c
Mesh Rig::mesh(const std::filesystem::path& file) const
{
    auto pack = assets::read_pack(file);
    const auto agent = parse(blob(pack, "mesh.json").bytes);
    Mesh result;
    Bytes pos, nrm, uv, joints, weights, indices;
    bool phoenix = false;
    if (agent.contains("layout")) {
        const auto data = Bytes(blob(pack, "mesh.bin").bytes);
        const auto at = agent.at("layout").get<std::array<unsigned, 7>>();
        const auto count = agent.at("verts").get<unsigned>();
        const auto tris = agent.at("tris").get<unsigned>();
        require(count <= 65536 && tris <= data.size() / 6 &&
                data.size() == at[6] + inverse_bind_.size() * 64, "Invalid agent mesh size");
        pos = range(data, at[0], count * 6);
        nrm = range(data, at[1], count * 3);
        uv = range(data, at[2], count * 4);
        joints = range(data, at[3], count * 4);
        weights = range(data, at[4], count * 4);
        indices = range(data, at[5], tris * 6);
        for (unsigned i = 0; i < inverse_bind_.size(); ++i) {
            result.inverse_bind.push_back(read<glm::mat4>(data.subspan(at[6]), i));
        }
    } else {
        const auto id = agent.at("mesh").get<std::string>();
        phoenix = id == "phoenix";
        const auto& desc = fallback_.at(id);
        pos = part(model_bytes_, desc.at("pos"));
        nrm = part(model_bytes_, desc.at("nrm"));
        uv = part(model_bytes_, desc.at("uv"));
        joints = part(model_bytes_, desc.at("skinIndex"));
        weights = part(model_bytes_, desc.at("skinWeight"));
        indices = part(model_bytes_, desc.at("idx"));
        result.inverse_bind = inverse_bind_;
    }
    const auto count = pos.size() / 6;
    require(count > 0 && indices.size() % 6 == 0, "Invalid agent vertex or index count");
    result.vertices.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        const auto bones = read<std::array<std::uint8_t, 4>>(joints, i);
        for (const auto bone : bones) {
            require(bone < inverse_bind_.size(), "Invalid agent skin joint");
        }
        result.vertices.push_back({vector<std::int16_t, 3>(pos, i, phoenix ? 1.f : 10.f),
            phoenix ? vector<std::int16_t, 3>(nrm, i, 32767)
                    : vector<std::int8_t, 3>(nrm, i, 127),
            vector<std::uint16_t, 2>(uv, i, 65535), bones,
            vector<std::uint8_t, 4>(weights, i, 255)});
    }
    result.indices.reserve(indices.size() / 2);
    // port: app/site/next/js/CnrSARj_.js (beautified 5421-5427) @f74986c
    for (unsigned i = 0; i < indices.size() / 2; i += 3) {
        for (const unsigned corner : {0, 2, 1}) {
            const auto index = read<std::uint16_t>(indices, i + corner);
            require(index < count, "Invalid agent triangle index");
            result.indices.push_back(index);
        }
    }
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

std::vector<Mesh> Rig::weapon(const std::filesystem::path& file) const
{
    auto pack = assets::read_pack(file);
    const auto description = parse(blob(pack, "mesh.json").bytes);
    const auto& attach = description.at("attach");
    const auto q = attach.at("q").get<std::array<float, 4>>();
    const auto t = attach.at("t").get<std::array<float, 3>>();
    const glm::quat rotation{q[3], q[0], q[1], q[2]};
    const glm::vec3 translation{t[0], t[1], t[2]};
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

// port: app/site/next/js/CnrSARj_.js (beautified 4539-4579) @f74986c
Pose Rig::sample(const Clip& clip, double seconds) const
{
    auto pose = bind_;
    pose.ground = clip.ground;
    for (unsigned i = 0; i < animated_.size(); ++i) {
        pose.joints[animated_[i]] = (*clip.base)[i];
    }
    if (clip.track && clip.frames > 1 && clip.duration > 0) {
        const double frame = clip.once
            ? std::clamp(seconds / clip.duration * clip.frames, 0., double(clip.frames - 1))
            : (seconds / clip.duration - std::floor(seconds / clip.duration)) * clip.frames;
        const auto index = static_cast<unsigned>(frame) % clip.frames;
        const auto next = clip.once ? std::min(index + 1, clip.frames - 1) : (index + 1) % clip.frames;
        const auto fraction = static_cast<float>(frame - std::floor(frame));
        const auto& [moving, samples] = *clip.track;
        for (unsigned i = 0; i < moving.size(); ++i) {
            const auto& a = samples[index * moving.size() + i];
            const auto& b = samples[next * moving.size() + i];
            pose.joints[animated_[moving[i]]] = {glm::mix(a.translation, b.translation, fraction),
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

Pose Rig::overlay_upper(Pose base, std::string_view clip_name, double seconds, float weight) const
{
    const auto found = clips_.find(clip_name);
    if (found == clips_.end() || weight <= 0.f) {
        return base;
    }
    const auto upper = sample(found->second, seconds);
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
Pose Rig::pose(std::string_view name, double seconds, float crouch) const
{
    const auto found = clips_.find(name);
    require(found != clips_.end(), "Unknown agent clip");
    const auto& standing = found->second;
    if (crouch <= 0) {
        return sample(standing, seconds);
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
    auto low = sample(clips_.at(key), seconds);
    return crouch >= 1 ? low : blend(sample(standing, seconds), low, crouch);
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

void Rig::matrices(const Pose& pose, std::span<glm::mat4> out) const
{
    for (unsigned i = 0; i < parents_.size(); ++i) {
        const auto& joint = pose.joints[i];
        const auto transform = glm::translate(glm::mat4(1), joint.translation) *
                               glm::mat4_cast(joint.rotation);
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

// 3P hold sets by weapon, from the game's per class 3P animations: Classic uses BasePistol,
// Frenzy AutoPistol, Ghost Luger, Sheriff Revolver, Shorty Slim, the knife its own idle. Only the
// Vandal (AK) rifle hold ships, so every other class falls back to it with a log line.
std::string_view weapon_hold(std::string_view weapon)
{
    constexpr std::pair<std::string_view, std::string_view> holds[] = {
        {"melee", "melee"}, {"knife", "melee"}, {"classic", "pistol"}, {"frenzy", "autopistol"},
        {"ghost", "luger"}, {"sheriff", "revolver"}, {"shorty", "slim"}, {"vandal", "vandal"}};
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
    static std::set<std::string, std::less<>> reported;
    const auto fallback = wanted == "melee" || !rig.has_hold("vandal") ? std::string_view{} : "vandal";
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
        {"frenzy", "autopistol"}, {"ghost", "luger"}, {"sheriff", "revolver"},
        {"shorty", "slim"}, {"bandit", "compact"}, {"spectre", "mp5"},
        {"stinger", "vector"}, {"ares", "lmg"}, {"odin", "hmg"},
        {"operator", "boltsniper"}, {"marshal", "leversniper"}, {"outlaw", "doublesniper"},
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
    if (cls == "melee") {
        return {};
    }
    if (!cls.empty() && rig.has_clip("reload:" + std::string(cls))) {
        return "reload:" + std::string(cls);
    }
    if (rig.has_clip("reload:ak")) {
        return "reload:ak";
    }
    return rig.has_clip("reload:vandal") ? std::string("reload:vandal") : std::string{};
}

std::string select_equip_clip(const Rig& rig, std::string_view weapon, bool fast)
{
    const auto cls = weapon_action_class(weapon);
    if (fast && !cls.empty()) {
        if (rig.has_clip("equipfast:" + std::string(cls))) {
            return "equipfast:" + std::string(cls);
        }
    }
    if (!cls.empty() && rig.has_clip("equip:" + std::string(cls))) {
        return "equip:" + std::string(cls);
    }
    if (rig.has_clip("equip:ak")) {
        return "equip:ak";
    }
    return {};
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

std::string advance_gait(GaitState& state, glm::vec3 position, glm::vec3 velocity,
    bool has_velocity, bool grounded, float yaw, float crouch,
    std::string_view base_motion, std::string_view weapon, bool ads,
    bool snapshot_gait, std::uint64_t born, unsigned actor_id, double seconds,
    const Rig& rig, double gait_time)
{
    const double dt = seconds - state.at;
    const bool use_snapshot = snapshot_gait && has_velocity;
    float speed = 0;
    if (state.born != born || dt < 0 || dt > .25) {
        state = GaitState{};
        state.born = born;
        state.clock = seconds + actor_id * .37;
        state.was_grounded = grounded;
        if (use_snapshot) {
            const glm::vec2 horiz_vel(velocity.x, velocity.z);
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
        if (speed < 20.f) {
            state.moving = speed > .2f;
            state.running = speed >= (state.running ? 3.8f : 4.4f);
            state.move_direction = state.moving
                ? direction(horiz_vel, yaw, state.move_direction) : "forward";
        }
        if (use_snapshot) {
            if (!grounded) {
                state.land_until = -1;
            } else if (!state.was_grounded && state.last_vertical_velocity < -1.5f) {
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
    // Remote players share the sim's tick clock, so the model plays the same clip frame as the
    // hit shapes the server tests.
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
        "vandal", "phantom", "operator", "warden", "guardian", "bulldog", "spectre", "stinger",
        "sheriff", "bandit", "ghost", "classic", "marshal", "outlaw", "ares", "odin",
        "bucky", "judge", "frenzy", "shorty"
    };
    for (const auto weapon : known) {
        if (!id.empty() && id.find(weapon) != id.npos) {
            return weapon;
        }
    }
    return {};
}

} // namespace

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
    if (const auto base = base_weapon(weapon); !base.empty() && available.contains(base)) {
        return base;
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
    if (!skin.empty() && available.contains(skin)) {
        const auto skin_base = base_weapon(skin);
        const auto slot = !stock_weapon.empty() ? stock_weapon : weapon;
        const auto slot_base = base_weapon(slot);
        if ((!skin_base.empty() && skin_base == slot_base) || (slot == "melee" && skin == weapon)) {
            return skin;
        }
    }
    return resolve_weapon_pack(available, weapon, stock_weapon);
}

}
