#include "av/render/smoke_effect.hpp"

#include "av/core/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <numbers>

namespace av::render {
namespace {

using Json = nlohmann::json;

constexpr float kStep = 1.f / 60.f;
constexpr float kPi = std::numbers::pi_v<float>;

// openVaim converts its Z up world into this pack frame. The inverse puts a pack point back into
// AimVal's Y up world, in metres.
std::array<float, 3> to_world(const std::array<float, 3>& p)
{
    return {p[1] * .01f, p[2] * .01f, -p[0] * .01f};
}

std::array<float, 3> to_world_dir(const std::array<float, 3>& p)
{
    return {p[1], p[2], -p[0]};
}

std::array<float, 3> read_vec3(const Json& j, std::array<float, 3> fallback = {})
{
    if (!j.is_array() || j.size() < 3) return fallback;
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}

float curve_value(const std::vector<std::array<float, 5>>& curve, float t)
{
    if (curve.empty()) return 0;
    if (t <= curve.front()[0]) return curve.front()[1];
    if (t >= curve.back()[0]) return curve.back()[1];
    for (std::size_t i = 0; i + 1 < curve.size(); ++i) {
        const auto& a = curve[i];
        const auto& b = curve[i + 1];
        if (t >= b[0]) continue;
        const float span = b[0] - a[0];
        const float f = span > 0 ? (t - a[0]) / span : 0;
        const float f2 = f * f;
        const float f3 = f2 * f;
        return (2 * f3 - 3 * f2 + 1) * a[1] + (f3 - 2 * f2 + f) * span * a[4]
            + (-2 * f3 + 3 * f2) * b[1] + (f3 - f2) * span * b[3];
    }
    return curve.back()[1];
}

SmokeValue read_value(const Json& j)
{
    SmokeValue value;
    if (!j.is_object()) return value;
    if (j.contains("c") && j.at("c").is_number()) {
        value.constant = j.at("c").get<float>();
        value.hasConstant = true;
        return value;
    }
    if (j.contains("c3") && j.at("c3").is_array() && j.at("c3").size() >= 3) {
        value.components = 3;
        value.values = {j.at("c3")[0].get<float>(), j.at("c3")[1].get<float>(),
                        j.at("c3")[2].get<float>()};
        return value;
    }
    const int op = j.value("op", 1);
    value.op = op == 2 ? SmokeValue::Op::random
        : op == 3 ? SmokeValue::Op::randomBlend : SmokeValue::Op::constant;
    value.components = std::max(1, j.value("st", 1));
    value.sub = j.value("sub", 0);
    value.timeScale = j.value("ts", 1);
    value.timeBias = j.value("tb", 0);
    value.lock = j.value("lock", 0);
    if (j.contains("v") && j.at("v").is_array()) {
        for (const auto& item : j.at("v")) value.values.push_back(item.get<float>());
    }
    if (value.values.empty()) {
        value.hasConstant = true;
    } else if (value.values.size() == 1) {
        value.hasConstant = true;
        value.constant = value.values.front();
    }
    if (j.contains("curve") && j.at("curve").is_array()) {
        for (const auto& key : j.at("curve")) {
            if (!key.is_array() || key.size() < 2) continue;
            std::array<float, 5> v{};
            // openVaim keys are [time, value, interpolation name, in tangent, out tangent]; the
            // name slot is a string, so read only the numeric entries.
            for (std::size_t i = 0; i < 5 && i < key.size(); ++i) {
                if (key[i].is_number()) v[i] = key[i].get<float>();
            }
            value.curve.push_back(v);
        }
    }
    return value;
}

SmokeMod read_mod(const Json& j)
{
    SmokeMod mod;
    if (!j.is_object()) return mod;
    const auto type = j.value("t", "");
    if (type == "life") mod.kind = SmokeMod::Kind::life;
    else if (type == "size") mod.kind = SmokeMod::Kind::size;
    else if (type == "color") mod.kind = SmokeMod::Kind::color;
    else if (type == "col_life") mod.kind = SmokeMod::Kind::colLife;
    else if (type == "colscale_life") mod.kind = SmokeMod::Kind::colScaleLife;
    else if (type == "sizescale") mod.kind = SmokeMod::Kind::sizeLife;
    else if (type == "sml") mod.kind = SmokeMod::Kind::sizeLife;
    else if (type == "subuv") mod.kind = SmokeMod::Kind::subUv;
    else if (type == "vel") mod.kind = SmokeMod::Kind::velocity;
    else if (type == "loc" || type == "locdirect") mod.kind = SmokeMod::Kind::location;
    else if (type == "drag") mod.kind = SmokeMod::Kind::drag;
    else if (type == "accel") mod.kind = SmokeMod::Kind::accel;
    else if (type == "sphere") mod.kind = SmokeMod::Kind::sphere;
    else if (type == "cylinder") mod.kind = SmokeMod::Kind::cylinder;
    else if (type == "rot") mod.kind = SmokeMod::Kind::rotation;
    else if (type == "rotrate") mod.kind = SmokeMod::Kind::rotationRate;
    else if (type == "meshrot") mod.kind = SmokeMod::Kind::meshRotation;
    else if (type == "meshrotrate") mod.kind = SmokeMod::Kind::meshRotationRate;
    else if (type == "orbit") mod.kind = SmokeMod::Kind::orbit;
    else if (type == "dyn") mod.kind = SmokeMod::Kind::dynamic;
    else if (type == "camoff") mod.kind = SmokeMod::Kind::cameraOffset;

    auto take = [&](const char* key, SmokeValue& target, bool* has) {
        if (j.contains(key) && j.at(key).is_object()) {
            target = read_value(j.at(key));
            if (has) *has = true;
        }
    };
    take("d", mod.value, nullptr);
    take("c", mod.color, &mod.hasColor);
    take("a", mod.alpha, &mod.hasAlpha);
    take("r", mod.radius, &mod.hasRadius);
    take("height", mod.height, &mod.hasHeight);
    take("velScale", mod.velocityScale, &mod.hasVelocityScale);
    take("loc", mod.offset, &mod.hasOffset);
    take("rot", mod.rotation, &mod.hasRotation);
    take("rate", mod.rate, &mod.hasRate);
    if (!mod.value.hasConstant && mod.value.values.empty() && mod.value.curve.empty()) {
        mod.value.hasConstant = true;
    }
    mod.x = j.value("x", false);
    mod.y = j.value("y", false);
    mod.z = j.value("z", false);
    mod.surface = j.value("surface", false);
    mod.spawnOnly = j.value("spawnOnly", false);
    mod.realTime = j.value("realTime", false);
    mod.emitterTime = j.value("emitterTime", false);
    mod.hasPositiveX = j.value("px", false);
    mod.hasNegativeX = j.value("nx", false);
    mod.hasPositiveY = j.value("py", false);
    mod.hasNegativeY = j.value("ny", false);
    mod.hasPositiveZ = j.value("pz", false);
    mod.hasNegativeZ = j.value("nz", false);
    if (j.contains("ch") && j.at("ch").is_array()) {
        for (std::size_t i = 0; i < 4; ++i) {
            if (i >= j.at("ch").size()) {
                mod.channels[i].hasConstant = true;
                continue;
            }
            const auto& channel = j.at("ch")[i];
            if (!channel.is_object()) {
                mod.channels[i].hasConstant = true;
                continue;
            }
            mod.channels[i] = channel.contains("d") ? read_value(channel.at("d")) : SmokeValue{};
            mod.channelSpawnOnly[i] = channel.value("spawnOnly", false);
            mod.channelEmitterTime[i] = channel.value("emitterTime", false);
        }
    }
    return mod;
}

SmokeEmitter read_emitter(const Json& j)
{
    SmokeEmitter emitter;
    emitter.index = j.value("i", 0);
    emitter.local = j.value("local", false);
    emitter.delay = j.value("delay", 0.f);
    emitter.duration = j.value("duration", 1.f);
    emitter.loops = j.value("loops", 1);
    emitter.material = j.value("matId", "");
    emitter.mesh = j.value("mesh", "");
    emitter.align = j.value("align", "Square");
    emitter.sort = j.value("sort", "None");
    emitter.interp = j.value("interp", "Linear");
    emitter.maxDraw = j.value("maxDraw", -1);
    emitter.peak = j.value("peak", 0);
    emitter.killOnDeactivate = j.value("killOnDeactivate", false);
    if (j.contains("sub") && j.at("sub").is_array() && j.at("sub").size() >= 2) {
        emitter.subX = std::max(1, j.at("sub")[0].get<int>());
        emitter.subY = std::max(1, j.at("sub")[1].get<int>());
    }
    if (j.contains("pivot") && j.at("pivot").is_array() && j.at("pivot").size() >= 2) {
        emitter.pivotX = j.at("pivot")[0].get<float>();
        emitter.pivotY = j.at("pivot")[1].get<float>();
    }
    if (j.contains("burst") && j.at("burst").is_array()) {
        for (const auto& burst : j.at("burst")) {
            if (!burst.is_array() || burst.size() < 3) continue;
            emitter.bursts.push_back({burst[0].get<float>(), burst[1].get<float>(),
                                      burst[2].get<float>()});
        }
    }
    if (j.contains("burstScale")) emitter.burstScale = read_value(j.at("burstScale"));
    if (j.contains("rate")) emitter.rate = read_value(j.at("rate"));
    if (j.contains("mods") && j.at("mods").is_array()) {
        for (const auto& mod : j.at("mods")) emitter.mods.push_back(read_mod(mod));
    }
    return emitter;
}

SmokeSystem read_system(std::string name, const Json& j)
{
    SmokeSystem system;
    system.name = std::move(name);
    if (j.contains("emitters") && j.at("emitters").is_array()) {
        for (const auto& emitter : j.at("emitters")) {
            system.emitters.push_back(read_emitter(emitter));
        }
    }
    return system;
}

SmokeMaterial read_material(std::string name, const Json& j)
{
    SmokeMaterial material;
    material.name = std::move(name);
    material.blendName = j.value("blend", "Translucent");
    material.blend = material.blendName == "Additive" ? SmokeBlend::additive
        : material.blendName == "Masked" ? SmokeBlend::masked
        : material.blendName == "Modulate" ? SmokeBlend::modulate
        : SmokeBlend::translucent;
    material.twoSided = j.value("twoSided", false);
    if (j.contains("textures") && j.at("textures").is_object()) {
        // Prefer the pixel shader's first asset texture, then any asset texture.
        for (const auto* key : {"fs_t0", "fs_t1", "fs_t2", "fs_t3", "vs_t1", "vs_t2"}) {
            if (!j.at("textures").contains(key)) continue;
            const auto& texture = j.at("textures").at(key);
            if (texture.value("kind", "") != "asset") continue;
            material.image = texture.value("image", -1);
            if (material.image >= 0) break;
        }
    }
    return material;
}

std::vector<std::uint8_t> read_bytes(const std::filesystem::path& file)
{
    std::ifstream stream(file, std::ios::binary);
    if (!stream) return {};
    stream.seekg(0, std::ios::end);
    const auto size = static_cast<std::streamsize>(stream.tellg());
    stream.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max<std::streamsize>(0, size)));
    if (!bytes.empty()) stream.read(reinterpret_cast<char*>(bytes.data()), size);
    return bytes;
}

float read_float(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
    if (offset + 4 > bytes.size()) return 0;
    float value = 0;
    std::memcpy(&value, bytes.data() + offset, 4);
    return value;
}

std::uint32_t read_u32(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
    if (offset + 4 > bytes.size()) return 0;
    std::uint32_t value = 0;
    std::memcpy(&value, bytes.data() + offset, 4);
    return value;
}

SmokeMesh read_mesh(std::string name, const Json& j, const std::vector<std::uint8_t>& bin)
{
    SmokeMesh mesh;
    mesh.name = std::move(name);
    if (!j.is_object()) return mesh;
    const auto vertices = j.value("vertices", 0);
    const auto indices = j.value("indices", 0);
    const auto uvChannels = std::max(0, j.value("uvChannels", 0));
    const std::size_t offset = j.value("offset", 0);
    if (vertices <= 0 || indices <= 0) return mesh;

    const auto positions_offset = offset;
    const auto attribute2_offset = positions_offset + static_cast<std::size_t>(vertices) * 3 * 4;
    const auto normals_offset = attribute2_offset + static_cast<std::size_t>(vertices) * 4 * 4;
    const auto uv_offset = normals_offset + static_cast<std::size_t>(vertices) * 3 * 4;
    const auto index_offset = uv_offset + static_cast<std::size_t>(vertices) * uvChannels * 2 * 4;

    mesh.vertices.reserve(vertices);
    for (int i = 0; i < vertices; ++i) {
        const auto base = static_cast<std::size_t>(i) * 3 * 4;
        const std::array<float, 3> raw{read_float(bin, positions_offset + base),
                                       read_float(bin, positions_offset + base + 4),
                                       read_float(bin, positions_offset + base + 8)};
        const std::array<float, 3> normal{read_float(bin, normals_offset + base),
                                          read_float(bin, normals_offset + base + 4),
                                          read_float(bin, normals_offset + base + 8)};
        std::array<float, 2> uv{};
        if (uvChannels > 0) {
            const auto uv_base = uv_offset + static_cast<std::size_t>(i) * uvChannels * 2 * 4;
            uv = {read_float(bin, uv_base), read_float(bin, uv_base + 4)};
        }
        SmokeMeshVertex vertex;
        vertex.position = to_world(raw);
        vertex.normal = to_world_dir(normal);
        vertex.uv = uv;
        mesh.vertices.push_back(vertex);
    }
    mesh.indices.reserve(indices);
    for (int i = 0; i < indices; ++i) {
        mesh.indices.push_back(read_u32(bin, index_offset + static_cast<std::size_t>(i) * 4));
    }
    return mesh;
}

} // namespace

float SmokeValue::value(float t, float* random_state) const
{
    if (hasConstant) return constant;
    if (!curve.empty()) return curve_value(curve, t);
    if (values.empty()) return 0;
    const int n = std::max(1, static_cast<int>(values.size()) / std::max(1, components));
    float w = (t - float(timeBias)) * float(timeScale);
    w = n > 1 ? std::clamp(w, 0.f, float(n - 1)) : 0.f;
    const int i = static_cast<int>(std::floor(w));
    const int next = std::min(i + 1, n - 1);
    const float frac = w - float(i);
    const int stride = components;
    const int a = i * stride;
    const int b = next * stride;
    const auto at = [&](int index) {
        return values[std::size_t(std::clamp(index, 0, int(values.size()) - 1))];
    };
    if (op == Op::random || op == Op::randomBlend) {
        const float r = random_state ? *random_state : .5f;
        const int subOffset = (op == Op::randomBlend && r > .5f) ? sub * stride : 0;
        const float lo = at(a + subOffset) + (at(b + subOffset) - at(a + subOffset)) * frac;
        const float hi = at(a + subOffset + stride) + (at(b + subOffset + stride) - at(a + subOffset + stride)) * frac;
        return lo + (hi - lo) * r;
    }
    return at(a) + (at(b) - at(a)) * frac;
}

std::array<float, 3> SmokeValue::vector(float t, float* random_state) const
{
    if (hasConstant) return {constant, constant, constant};
    if (!curve.empty()) {
        const float v = curve_value(curve, t);
        return {v, v, v};
    }
    if (values.empty()) return {0, 0, 0};
    const int stride = std::max(1, components);
    const int n = std::max(1, static_cast<int>(values.size()) / stride);
    float w = (t - float(timeBias)) * float(timeScale);
    w = n > 1 ? std::clamp(w, 0.f, float(n - 1)) : 0.f;
    const int i = static_cast<int>(std::floor(w));
    const int next = std::min(i + 1, n - 1);
    const float frac = w - float(i);
    const int a = i * stride;
    const int b = next * stride;
    const auto at = [&](int index) {
        return values[std::size_t(std::clamp(index, 0, int(values.size()) - 1))];
    };
    std::array<float, 3> out{};
    if (op == Op::randomBlend || op == Op::random) {
        const float r = random_state ? *random_state : .5f;
        const int subOffset = (op == Op::randomBlend && r > .5f) ? sub * stride : 0;
        for (int c = 0; c < 3 && c < stride; ++c) {
            out[std::size_t(c)] = at(a + subOffset + c) + (at(b + subOffset + c) - at(a + subOffset + c)) * frac;
        }
        return out;
    }
    for (int c = 0; c < 3 && c < stride; ++c) {
        out[std::size_t(c)] = at(a + c) + (at(b + c) - at(a + c)) * frac;
    }
    return out;
}

const SmokeSystem* SmokePack::system(std::string_view name) const
{
    for (const auto& system : systems) {
        if (system.name == name) return &system;
    }
    return nullptr;
}

const SmokeMaterial* SmokePack::material(std::string_view name) const
{
    for (const auto& material : materials) {
        if (material.name == name) return &material;
    }
    return nullptr;
}

const SmokeMesh* SmokePack::mesh(std::string_view name) const
{
    for (const auto& mesh : meshes) {
        if (mesh.name == name) return &mesh;
    }
    return nullptr;
}

std::optional<SmokePack> load_smoke_pack(const std::filesystem::path& json_file)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(json_file, ec)) return std::nullopt;
    try {
        const auto doc = read_json(json_file);
        SmokePack pack;
        pack.source = json_file.string();
        pack.agent = doc.value("agent", "");
        pack.team = doc.value("team", "");
        pack.telegraphLead = doc.value("telegraphLead", 1.5f);
        pack.lift = doc.value("lift", 65.f) * .01f;
        const auto bin_file = json_file.parent_path() / doc.value("bin", "");
        const auto bin = read_bytes(bin_file);
        if (doc.contains("systems") && doc.at("systems").is_object()) {
            for (auto it = doc.at("systems").begin(); it != doc.at("systems").end(); ++it) {
                pack.systems.push_back(read_system(it.key(), it.value()));
            }
        }
        // import-smokes.mjs writes each embedded image as <index>.<ext>, so keep the image mime
        // beside the pack to name the file the renderer loads.
        std::vector<std::string> image_suffixes;
        if (doc.contains("images") && doc.at("images").is_array()) {
            for (const auto& image : doc.at("images")) {
                const auto mime = image.value("mime", "image/png");
                image_suffixes.push_back(mime == "image/avif" ? ".avif"
                    : mime == "image/webp" ? ".webp" : ".png");
            }
        }
        if (doc.contains("materials") && doc.at("materials").is_object()) {
            for (auto it = doc.at("materials").begin(); it != doc.at("materials").end(); ++it) {
                auto material = read_material(it.key(), it.value());
                if (material.image >= 0) {
                    const auto suffix = std::size_t(material.image) < image_suffixes.size()
                        ? image_suffixes[std::size_t(material.image)] : std::string(".png");
                    material.texture = std::to_string(material.image) + suffix;
                }
                if (it.key().find("Dome") != std::string::npos
                    || it.key().find("airsplit") != std::string::npos) {
                    material.tint = {.07f, .08f, .11f};
                }
                pack.materials.push_back(std::move(material));
            }
        }
        if (doc.contains("meshes") && doc.at("meshes").is_object()) {
            for (auto it = doc.at("meshes").begin(); it != doc.at("meshes").end(); ++it) {
                pack.meshes.push_back(read_mesh(it.key(), it.value(), bin));
            }
        }
        if (doc.contains("phases") && doc.at("phases").is_array()) {
            for (const auto& phase : doc.at("phases")) {
                SmokePhase entry;
                const auto role = phase.value("role", "loop");
                entry.role = role == "telegraph" ? SmokeRole::telegraph
                    : role == "outro" ? SmokeRole::outro
                    : role == "intro" ? SmokeRole::intro
                    : SmokeRole::loop;
                entry.system = phase.value("system", "");
                entry.scale = phase.value("scale", 1.f);
                pack.phases.push_back(std::move(entry));
            }
        }
        return pack;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

float SmokeEffect::Random::next()
{
    // openVaim app/site/next/js/CnrSARj_.js uC(): 32 bit generator.
    state = state + 1831565813u;
    std::uint32_t t = state;
    t = (t ^ (t >> 15)) * (t | 1u);
    t ^= t + ((t ^ (t >> 7)) * (t | 61u));
    return float((t ^ (t >> 14)) / 4294967296.0);
}

SmokeEffect::SmokeEffect(const SmokePack* pack, float duration, float contract, float radius)
    : pack_(pack), duration_(duration), contract_(contract), radius_(radius)
{
    seed_ = 2166136261u;
    for (const char c : pack ? pack->agent : std::string_view{"omen"}) {
        seed_ ^= static_cast<std::uint8_t>(c);
        seed_ *= 16777619u;
    }
    reset();
}

void SmokeEffect::reset()
{
    age_ = -1.f;
    random_.state = seed_;
    draws_.clear();
    if (!pack_) return;
    for (const auto& phase : pack_->phases) {
        const auto* system = pack_->system(phase.system);
        if (!system) continue;
        for (const auto& emitter : system->emitters) {
            SmokeDraw draw;
            draw.emitter = &emitter;
            draw.system = system;
            draw.material = pack_->material(emitter.material);
            if (emitter.mesh.empty()) {
                draw.meshParticle = false;
            } else {
                draw.mesh = pack_->mesh(emitter.mesh);
                draw.meshParticle = draw.mesh != nullptr;
                if (!draw.meshParticle) continue;
            }
            if (!draw.material) continue;
            if (!draw.meshParticle && draw.material->image < 0) continue;
            draw.systemScale = phase.scale * system->scale;
            draw.role = phase.role;
            draw.startTime = phase.role == SmokeRole::telegraph
                ? std::max(0.f, duration_ - pack_->telegraphLead)
                : phase.role == SmokeRole::outro ? duration_ : 0.f;
            draw.stopTime = phase.role == SmokeRole::loop ? duration_ : 1e9f;
            draw.fired.assign(emitter.bursts.size(), false);
            draws_.push_back(std::move(draw));
        }
    }
}

std::size_t SmokeEffect::particle_count() const
{
    std::size_t count = 0;
    for (const auto& draw : draws_) count += draw.particles.size();
    return count;
}

void SmokeEffect::simulate_to(float age)
{
    if (age < 0.f || age < age_ - 1e-9f) reset();
    if (age_ < 0) age_ = 0;
    std::size_t guard = 0;
    while (age_ + 1e-9f < age && guard++ < 60ull * 60ull * 20ull) {
        const float dt = std::min(kStep, age - age_);
        step(dt);
        age_ += dt;
    }
    if (age_ < age) age_ = age;
}

void SmokeEffect::step(float dt)
{
    for (auto& draw : draws_) {
        if (age_ < draw.startTime) continue;
        const auto& emitter = *draw.emitter;

        // Update live particles first, then spawn, like openVaim LF().
        for (auto& particle : draw.particles) {
            particle.ratio += dt * particle.inverseLife;
            update_particle(draw, emitter, particle, dt);
        }
        std::erase_if(draw.particles, [](const SmokeParticle& p) { return p.ratio > 1.f; });

        // The hold ends at the smoke duration even when every emitter already fired its burst:
        // openVaim deactivates the loop systems there, which clears the killOnDeactivate domes.
        if (draw.active && age_ >= draw.stopTime) {
            draw.active = false;
            if (emitter.killOnDeactivate) draw.particles.clear();
        }
        if (!draw.active || draw.spawnDone) continue;
        draw.time += dt;

        const float local = draw.time - emitter.delay;
        if (local < 0) continue;
        const float duration = std::max(emitter.duration, 1e-4f);
        const int loop = static_cast<int>(std::floor(local / duration));
        if (emitter.loops > 0 && loop >= emitter.loops) {
            draw.spawnDone = true;
            continue;
        }
        if (loop != draw.loop) {
            draw.loop = loop;
            std::fill(draw.fired.begin(), draw.fired.end(), false);
        }
        const float loopTime = local - static_cast<float>(loop) * duration;

        for (std::size_t i = 0; i < emitter.bursts.size(); ++i) {
            if (i >= draw.fired.size() || draw.fired[i]) continue;
            const auto& burst = emitter.bursts[i];
            if (loopTime < burst[2] * duration) continue;
            draw.fired[i] = true;
            const float count = burst[1] >= 0
                ? burst[1] + std::floor(random_.next() * (burst[0] - burst[1] + 1))
                : burst[0];
            float scale = 1;
            if (!emitter.burstScale.empty()) scale = emitter.burstScale.value(loopTime, nullptr);
            const int spawnCount = static_cast<int>(std::lround(count * scale));
            for (int n = 0; n < spawnCount; ++n) spawn(draw, {}, draw.systemScale, loopTime);
        }
        if (!emitter.rate.empty()) {
            const float rate = emitter.rate.value(loopTime, nullptr);
            if (rate > 0) {
                draw.accumulator += rate * dt;
                while (draw.accumulator >= 1) {
                    draw.accumulator -= 1;
                    spawn(draw, {}, draw.systemScale, loopTime);
                }
            }
        }
    }
}

void SmokeEffect::spawn(SmokeDraw& draw, std::array<float, 3> origin, float systemScale,
                        float emitterTime)
{
    const auto& emitter = *draw.emitter;
    SmokeParticle particle;
    particle.inverseLife = 1;
    particle.baseSize = {0, 0, 0};
    particle.size = {0, 0, 0};
    particle.baseColor = {1, 1, 1};
    particle.color = {1, 1, 1};
    particle.baseAlpha = 1;
    particle.alpha = 1;
    apply_spawn(draw, emitter, particle, emitterTime);

    if (origin[0] == 0 && origin[1] == 0 && origin[2] == 0 && pack_) {
        origin = {0, pack_->lift, 0};
    }
    particle.position = {origin[0] + particle.position[0] * systemScale * .01f,
                         origin[1] + particle.position[1] * systemScale * .01f,
                         origin[2] + particle.position[2] * systemScale * .01f};
    particle.velocity = {particle.velocity[0] * systemScale * .01f,
                         particle.velocity[1] * systemScale * .01f,
                         particle.velocity[2] * systemScale * .01f};
    // Sprite sizes are centimetres; a mesh particle size is a scale on mesh vertices that are
    // already in metres.
    const float size_unit = draw.meshParticle ? systemScale : systemScale * .01f;
    particle.size = {particle.size[0] * size_unit, particle.size[1] * size_unit,
                     particle.size[2] * size_unit};
    particle.baseSize = particle.size;
    particle.baseVelocity = particle.velocity;
    particle.meshRotation = {particle.meshRotation[0] * kPi / 180.f,
                             particle.meshRotation[1] * kPi / 180.f,
                             particle.meshRotation[2] * kPi / 180.f};
    particle.meshRotationRate = {particle.meshRotationRate[0] * kPi / 180.f,
                                 particle.meshRotationRate[1] * kPi / 180.f,
                                 particle.meshRotationRate[2] * kPi / 180.f};
    draw.particles.push_back(particle);
}

void SmokeEffect::apply_spawn(SmokeDraw& draw, const SmokeEmitter& emitter, SmokeParticle& p,
                              float emitterTime)
{
    (void)draw;
    for (const auto& mod : emitter.mods) {
        switch (mod.kind) {
        case SmokeMod::Kind::life: {
            const float life = mod.value.value(emitterTime, nullptr);
            p.inverseLife = life > 0 ? 1.f / life : 0.f;
            break;
        }
        case SmokeMod::Kind::size: {
            const auto size = mod.value.vector(emitterTime, nullptr);
            for (int i = 0; i < 3; ++i) {
                p.size[std::size_t(i)] += size[std::size_t(i)];
                p.baseSize[std::size_t(i)] += size[std::size_t(i)];
            }
            break;
        }
        case SmokeMod::Kind::color: {
            if (mod.hasColor) {
                const auto c = mod.color.vector(emitterTime, nullptr);
                p.color = c;
                p.baseColor = c;
            }
            if (mod.hasAlpha) p.alpha = p.baseAlpha = mod.alpha.value(emitterTime, nullptr);
            break;
        }
        case SmokeMod::Kind::rotation:
            p.rotation += mod.value.value(emitterTime, nullptr) * 2.f * kPi;
            break;
        case SmokeMod::Kind::rotationRate:
            p.rotationRate += mod.value.value(emitterTime, nullptr) * 2.f * kPi;
            break;
        case SmokeMod::Kind::location: {
            const auto loc = mod.value.vector(emitterTime, nullptr);
            for (int i = 0; i < 3; ++i) p.position[std::size_t(i)] += loc[std::size_t(i)];
            break;
        }
        case SmokeMod::Kind::velocity: {
            const auto velocity = mod.value.vector(emitterTime, nullptr);
            for (int i = 0; i < 3; ++i) {
                p.velocity[std::size_t(i)] += velocity[std::size_t(i)];
            }
            if (mod.hasRadius) {
                const float r = mod.radius.value(emitterTime, nullptr);
                const float length = std::sqrt(p.position[0] * p.position[0]
                                               + p.position[1] * p.position[1]
                                               + p.position[2] * p.position[2]);
                const float inverse = length > 0 ? 1.f / length : 0.f;
                for (int i = 0; i < 3; ++i) {
                    p.velocity[std::size_t(i)] += p.position[std::size_t(i)] * inverse * r;
                }
            }
            break;
        }
        case SmokeMod::Kind::sphere: {
            auto axis = [&](bool positive, bool negative) {
                if (positive && negative) return random_.next() * 2.f - 1.f;
                if (positive) return random_.next();
                if (negative) return -random_.next();
                return 0.f;
            };
            std::array<float, 3> point{axis(mod.hasPositiveX, mod.hasNegativeX),
                                       axis(mod.hasPositiveY, mod.hasNegativeY),
                                       axis(mod.hasPositiveZ, mod.hasNegativeZ)};
            const float length = std::sqrt(point[0] * point[0] + point[1] * point[1]
                                           + point[2] * point[2]);
            if (length > 0) {
                for (auto& v : point) v /= length;
            }
            const float radius = mod.hasRadius ? mod.radius.value(emitterTime, nullptr) : 0.f;
            const auto loc = mod.hasOffset ? mod.offset.vector(emitterTime, nullptr)
                                           : std::array<float, 3>{0, 0, 0};
            for (int i = 0; i < 3; ++i) {
                p.position[std::size_t(i)] += loc[std::size_t(i)] + point[std::size_t(i)] * radius;
            }
            if (mod.hasVelocityScale) {
                const float scale = mod.velocityScale.value(emitterTime, nullptr);
                for (int i = 0; i < 3; ++i) {
                    p.velocity[std::size_t(i)] += point[std::size_t(i)] * scale * radius;
                }
            }
            break;
        }
        case SmokeMod::Kind::cylinder: {
            const float radius = mod.hasRadius ? mod.radius.value(emitterTime, nullptr) : 0.f;
            const float height = mod.hasHeight ? mod.height.value(emitterTime, nullptr) : 0.f;
            const float angle = random_.next() * 2.f * kPi;
            const auto loc = mod.hasOffset ? mod.offset.vector(emitterTime, nullptr)
                                           : std::array<float, 3>{0, 0, 0};
            p.position[0] += loc[0] + std::cos(angle) * radius;
            p.position[1] += loc[1] + std::sin(angle) * radius;
            p.position[2] += loc[2] + (random_.next() - .5f) * height;
            break;
        }
        case SmokeMod::Kind::colLife: {
            const auto c = mod.hasColor ? mod.color.vector(0, nullptr) : p.color;
            p.color = c;
            p.baseColor = c;
            p.alpha = p.baseAlpha = mod.hasAlpha ? mod.alpha.value(0, nullptr) : p.alpha;
            break;
        }
        case SmokeMod::Kind::colScaleLife: {
            const float time = mod.emitterTime ? emitterTime : 0.f;
            if (mod.hasColor) {
                const auto c = mod.color.vector(time, nullptr);
                for (int i = 0; i < 3; ++i) p.color[std::size_t(i)] *= c[std::size_t(i)];
            }
            if (mod.hasAlpha) p.alpha *= mod.alpha.value(time, nullptr);
            break;
        }
        case SmokeMod::Kind::subUv: {
            const int total = emitter.subX * emitter.subY;
            if (emitter.interp == "Random" || emitter.interp == "Random_Blend") {
                p.subU = std::floor(random_.next() * total);
            } else {
                p.subU = std::floor(mod.value.value(0, nullptr));
            }
            break;
        }
        case SmokeMod::Kind::meshRotation: {
            const auto r = mod.value.vector(emitterTime, nullptr);
            for (int i = 0; i < 3; ++i) {
                p.meshRotation[std::size_t(i)] += r[std::size_t(i)] * 360.f;
            }
            break;
        }
        case SmokeMod::Kind::meshRotationRate: {
            const auto r = mod.value.vector(emitterTime, nullptr);
            for (int i = 0; i < 3; ++i) {
                p.meshRotationRate[std::size_t(i)] += r[std::size_t(i)] * 360.f;
            }
            break;
        }
        case SmokeMod::Kind::orbit: {
            p.hasOrbit = true;
            if (mod.hasOffset) p.orbitOffset = mod.offset.vector(emitterTime, nullptr);
            if (mod.hasRotation) {
                const auto r = mod.rotation.vector(emitterTime, nullptr);
                for (int i = 0; i < 3; ++i) p.orbitRotation[std::size_t(i)] = r[std::size_t(i)] * 360.f;
            }
            if (mod.hasRate) {
                const auto r = mod.rate.vector(emitterTime, nullptr);
                for (int i = 0; i < 3; ++i) p.orbitRate[std::size_t(i)] = r[std::size_t(i)] * 360.f;
            }
            break;
        }
        case SmokeMod::Kind::dynamic: {
            for (int i = 0; i < 4; ++i) {
                if (mod.channels[std::size_t(i)].empty()) {
                    p.dynamic[std::size_t(i)] = 1;
                } else {
                    p.dynamic[std::size_t(i)] = mod.channels[std::size_t(i)].value(
                        mod.channelEmitterTime[std::size_t(i)] ? emitterTime : 0, nullptr);
                }
            }
            break;
        }
        case SmokeMod::Kind::cameraOffset:
            if (!mod.spawnOnly) p.cameraOffset = mod.value.value(emitterTime, nullptr);
            break;
        case SmokeMod::Kind::drag:
        case SmokeMod::Kind::accel:
        case SmokeMod::Kind::sizeLife:
            break;
        }
    }
}

void SmokeEffect::update_particle(SmokeDraw& draw, const SmokeEmitter& emitter, SmokeParticle& p,
                                  float dt)
{
    (void)draw;
    p.size = p.baseSize;
    p.color = p.baseColor;
    p.velocity = p.baseVelocity;
    p.alpha = p.baseAlpha;
    bool positioned = false;
    for (const auto& mod : emitter.mods) {
        switch (mod.kind) {
        case SmokeMod::Kind::colLife:
            if (mod.hasColor) p.color = mod.color.vector(p.ratio, nullptr);
            if (mod.hasAlpha) p.alpha = mod.alpha.value(p.ratio, nullptr);
            break;
        case SmokeMod::Kind::colScaleLife: {
            const float time = mod.emitterTime ? draw.time : p.ratio;
            if (mod.hasColor) {
                const auto c = mod.color.vector(time, nullptr);
                for (int i = 0; i < 3; ++i) p.color[std::size_t(i)] *= c[std::size_t(i)];
            }
            if (mod.hasAlpha) p.alpha *= mod.alpha.value(time, nullptr);
            break;
        }
        case SmokeMod::Kind::sizeLife: {
            const auto s = mod.value.vector(p.ratio, nullptr);
            if (mod.x) p.size[0] *= s[0];
            if (mod.y) p.size[1] *= s[1];
            if (mod.z) p.size[2] *= s[2];
            break;
        }
        case SmokeMod::Kind::subUv:
            p.subU = std::floor(mod.value.value(p.ratio, nullptr));
            break;
        case SmokeMod::Kind::drag: {
            const float d = mod.value.value(p.ratio, nullptr);
            const float decay = std::max(0.f, 1.f - d * dt);
            for (int i = 0; i < 3; ++i) p.velocity[std::size_t(i)] *= decay;
            break;
        }
        case SmokeMod::Kind::accel: {
            const auto a = mod.value.vector(p.ratio, nullptr);
            for (int i = 0; i < 3; ++i) {
                p.velocity[std::size_t(i)] += a[std::size_t(i)] * dt * .01f;
            }
            break;
        }
        case SmokeMod::Kind::cameraOffset:
            if (!mod.spawnOnly) p.cameraOffset = mod.value.value(p.ratio, nullptr);
            break;
        case SmokeMod::Kind::dynamic:
            for (int i = 0; i < 4; ++i) {
                if (mod.channelSpawnOnly[std::size_t(i)]
                    || mod.channels[std::size_t(i)].empty()) {
                    continue;
                }
                p.dynamic[std::size_t(i)] = mod.channels[std::size_t(i)].value(
                    mod.channelEmitterTime[std::size_t(i)] ? draw.time : p.ratio, nullptr);
            }
            break;
        case SmokeMod::Kind::location:
            // Locdirect pins pseudo particles; the scene smoke packs do not use it on the dome.
            break;
        default:
            break;
        }
    }
    p.position[0] += p.velocity[0] * dt;
    p.position[1] += p.velocity[1] * dt;
    p.position[2] += p.velocity[2] * dt;
    for (int i = 0; i < 3; ++i) {
        p.meshRotation[std::size_t(i)] += p.meshRotationRate[std::size_t(i)] * dt;
    }
    if (p.hasOrbit) {
        for (int i = 0; i < 3; ++i) {
            p.orbitRotation[std::size_t(i)] += p.orbitRate[std::size_t(i)] * dt;
        }
    }
    p.rotation += p.rotationRate * dt;
    (void)positioned;
}

} // namespace av::render
