#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace av::render {

// A scene smoke effect ported from openVaim's aim-viewmodel smoke packs. The pack format is the
// one openVaim ships (phase list, emitter modules, meshes and textures in one JSON + bin); the
// loader reads it as data and the simulation below reproduces openVaim's particle update.
//
// Pack space is Z up and centimetres, the frame openVaim converts its Z up world into. The
// public particle state below is already converted to AimVal world space in metres (Y up).

struct SmokeValue {
    enum class Op { constant, random, randomBlend };
    Op op = Op::constant;
    std::vector<float> values;
    int components = 1;
    int sub = 0;
    float timeScale = 1;
    float timeBias = 0;
    int lock = 0;
    float constant = 0;
    bool hasConstant = false;
    std::vector<std::array<float, 5>> curve;

    [[nodiscard]] float value(float t, float* random_state) const;
    [[nodiscard]] std::array<float, 3> vector(float t, float* random_state) const;
    [[nodiscard]] bool empty() const { return !hasConstant && values.empty() && curve.empty(); }
};

struct SmokeMod {
    enum class Kind {
        life, size, color, colLife, colScaleLife, sizeLife, subUv, velocity, location, drag, accel,
        sphere, cylinder, rotation, rotationRate, meshRotation, meshRotationRate, orbit, dynamic,
        cameraOffset
    };
    Kind kind = Kind::life;
    SmokeValue value;
    SmokeValue color;
    SmokeValue alpha;
    SmokeValue radius;
    SmokeValue height;
    SmokeValue velocityScale;
    SmokeValue offset;
    SmokeValue rotation;
    SmokeValue rate;
    std::array<SmokeValue, 4> channels;
    std::array<bool, 4> channelSpawnOnly{};
    std::array<bool, 4> channelEmitterTime{};
    bool x = false, y = false, z = false;
    bool surface = false;
    bool spawnOnly = false;
    bool realTime = false;
    bool emitterTime = false;
    bool hasColor = false, hasAlpha = false, hasRadius = false, hasHeight = false;
    bool hasVelocityScale = false, hasOffset = false, hasRotation = false, hasRate = false;
    bool hasPositiveX = false, hasNegativeX = false;
    bool hasPositiveY = false, hasNegativeY = false;
    bool hasPositiveZ = false, hasNegativeZ = false;
};

struct SmokeEmitter {
    int index = 0;
    bool local = false;
    float delay = 0, duration = 1;
    int loops = 1;
    std::vector<std::array<float, 3>> bursts; // count, min count or -1, time fraction
    SmokeValue burstScale;
    SmokeValue rate;
    std::vector<SmokeMod> mods;
    std::string material;
    std::string mesh;
    std::string align = "Square";
    std::string sort = "None";
    std::string interp = "Linear";
    int subX = 1, subY = 1;
    float randomImageTime = 0;
    float pivotX = 0, pivotY = 0;
    int maxDraw = -1;
    int peak = 0;
    bool killOnDeactivate = false;
};

struct SmokeSystem {
    std::string name;
    float scale = 1;
    std::vector<SmokeEmitter> emitters;
};

enum class SmokeBlend { translucent, additive, masked, modulate };

struct SmokeMaterial {
    std::string name;
    std::string blendName = "Translucent";
    SmokeBlend blend = SmokeBlend::translucent;
    bool twoSided = false;
    std::string texture; // relative image next to the pack JSON
    int image = -1;
    // The dome materials are mask shaders with small authored colour constants. AimVal draws the
    // emitter colour through this tint instead of porting those shaders, so the dome reads as the
    // dark Omen smoke rather than the raw mask texture.
    std::array<float, 3> tint{1, 1, 1};
};

enum class SmokeRole { loop, telegraph, outro, intro };

struct SmokePhase {
    SmokeRole role = SmokeRole::loop;
    std::string system;
    float scale = 1;
};

struct SmokeMeshVertex {
    std::array<float, 3> position{}; // metres, AimVal world space
    std::array<float, 3> normal{};
    std::array<float, 2> uv{};
};

struct SmokeMesh {
    std::string name;
    std::vector<SmokeMeshVertex> vertices;
    std::vector<std::uint32_t> indices;
};

struct SmokePack {
    std::string agent;
    std::string team;
    float telegraphLead = 1.5f;
    float lift = 0.65f; // metres
    float radius = 4.1f; // metres, fallback when the pack has no dome
    std::vector<SmokePhase> phases;
    std::vector<SmokeSystem> systems;
    std::vector<SmokeMaterial> materials;
    std::vector<SmokeMesh> meshes;
    std::string source;

    [[nodiscard]] const SmokeSystem* system(std::string_view name) const;
    [[nodiscard]] const SmokeMaterial* material(std::string_view name) const;
    [[nodiscard]] const SmokeMesh* mesh(std::string_view name) const;
};

// Loads `<pack directory>/<file>.json` and the `.bin` the JSON names. Images are `<image>.<ext>`
// beside the JSON, written by tools/effects/import-smokes.mjs. Returns nullopt when absent.
[[nodiscard]] std::optional<SmokePack> load_smoke_pack(const std::filesystem::path& json_file);

struct SmokeParticle {
    std::array<float, 3> position{}; // metres, AimVal world space
    std::array<float, 3> velocity{};
    std::array<float, 3> baseVelocity{};
    std::array<float, 3> size{1, 1, 1}; // metres
    std::array<float, 3> baseSize{1, 1, 1};
    std::array<float, 3> color{1, 1, 1};
    std::array<float, 3> baseColor{1, 1, 1};
    float alpha = 1, baseAlpha = 1;
    float ratio = 0; // life fraction 0..1
    float inverseLife = 0;
    int subFrame = 0;
    int subNextFrame = 0;
    float subBlend = 0;
    float subElapsed = 0;
    float cameraOffset = 0;
    float rotation = 0, rotationRate = 0;
    std::array<float, 3> meshRotation{};
    std::array<float, 3> meshRotationRate{};
    std::array<float, 4> dynamic{1, 1, 1, 1};
    bool worldSpace = false;
    bool hasOrbit = false;
    std::array<float, 3> orbitOffset{};
    std::array<float, 3> orbitRotation{};
    std::array<float, 3> orbitRate{};
};

// One emitter with its live particles and the material it draws with.
struct SmokeDraw {
    const SmokeEmitter* emitter = nullptr;
    const SmokeMaterial* material = nullptr;
    const SmokeMesh* mesh = nullptr;
    const SmokeSystem* system = nullptr;
    bool meshParticle = false;
    float systemScale = 1;
    SmokeRole role = SmokeRole::loop;
    float time = 0;
    float startTime = 0;
    float stopTime = 1e9f;
    std::vector<SmokeParticle> particles;
    std::vector<bool> fired;
    float accumulator = 0;
    int loop = 0;
    bool spawnDone = false;
    bool active = true;
};

// One placed smoke. reset() when the smoke first forms, then simulate_to() with its age.
class SmokeEffect {
public:
    SmokeEffect() = default;
    SmokeEffect(const SmokePack* pack, float duration, float contract, float radius);

    void reset();
    // Steps the simulation in openVaim's 1/60 s fixed steps up to `age` seconds since the form
    // started. A smaller age than the current one restarts from zero.
    void simulate_to(float age);
    void advance(float dt) { simulate_to(age_ + dt); }

    [[nodiscard]] float age() const { return age_; }
    [[nodiscard]] float duration() const { return duration_; }
    [[nodiscard]] float contract() const { return contract_; }
    [[nodiscard]] float gone() const { return duration_ + contract_ + 6.f; }
    [[nodiscard]] bool live() const { return age_ >= 0 && age_ < gone(); }
    [[nodiscard]] const std::vector<SmokeDraw>& draws() const { return draws_; }
    [[nodiscard]] const SmokePack* pack() const { return pack_; }
    [[nodiscard]] std::size_t particle_count() const;

private:
    void step(float dt);
    void spawn(SmokeDraw& draw, std::array<float, 3> origin, float systemScale, float emitterTime);
    void update_particle(SmokeDraw& draw, const SmokeEmitter& emitter, SmokeParticle& particle,
                         float dt);
    void apply_spawn(SmokeDraw& draw, const SmokeEmitter& emitter, SmokeParticle& particle,
                     float emitterTime);

    const SmokePack* pack_ = nullptr;
    float duration_ = 14.7f, contract_ = 1.f, radius_ = 4.1f;
    float age_ = -1.f;
    std::uint32_t seed_ = 0;
    struct Random {
        std::uint32_t state = 0;
        float next();
    } random_;
    std::vector<SmokeDraw> draws_;
};

} // namespace av::render
