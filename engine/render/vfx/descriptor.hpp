#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace av::vfx {

struct MaterialEffect {
    float base{};
    [[nodiscard]] float strength(float, float, float = 0.f) const;
};

struct MaterialMotion {
    [[nodiscard]] float inspect_triangle(float) const;
    [[nodiscard]] float equip_envelope(float) const;
};

struct Motion {
    [[nodiscard]] bool moves() const;
    [[nodiscard]] glm::vec3 offset(float) const;
    [[nodiscard]] glm::vec3 world_offset(float) const;
    [[nodiscard]] float velocity_time(float) const;
};

struct Effect {
    glm::vec3 location{0};
    glm::vec3 rotation{0};
    glm::vec3 size{1};
    std::optional<glm::mat4> matrix;
};

struct Descriptor {
    std::string skin;
    std::vector<std::string> idle_bones;
    std::vector<Effect> effects;
};

struct SkinEntry {
    std::string family;
    std::string chroma;
    std::string vfx;  // descriptor path relative to the data root
    bool via_collection_alias{};
};
[[nodiscard]] std::optional<SkinEntry> find_skin(const nlohmann::json& registry, std::string_view id);

// Upstream per-weapon 1P muzzle positions in camera space (meters), ported from OkAdunfX.js (zh).
struct MuzzleSpec {
    glm::vec3 hip{0};
    glm::vec3 ads{0};
};
[[nodiscard]] std::optional<MuzzleSpec> find_muzzle_spec(const nlohmann::json& doc, std::string_view weapon);
[[nodiscard]] glm::vec3 blend_muzzle_point(const MuzzleSpec& spec, float ads, bool left_handed);

// Resolves an effect's bone index in a gun skeleton. Muzzle effects fall back to MuzzlePoint on
// rigs that only carry that name. Returns -1 when neither exists.
[[nodiscard]] int find_effect_bone(std::span<const std::string> names, std::string_view bone);

// A resolved effect bone plus the socket transform on top of it. VALORANT's 1P arms effects attach
// to FP_Core_Skeleton sockets (L_HandSocket_VFX_Melee sits 11 cm off L_Hand), which the packed
// arms rig does not carry as bones. `socket` is in the mirrored bone frame, like local_matrix.
struct EffectBone {
    int index{-1};
    glm::mat4 socket{1};
};
[[nodiscard]] EffectBone resolve_effect_bone(std::span<const std::string> names, std::string_view bone);

// Reads data/skins/<family>.vfx.json for one chroma key (standard, green, white, blue). Effect
// colors are objects keyed by chroma, or one value for every chroma.
[[nodiscard]] Descriptor parse_descriptor(const nlohmann::json& document, std::string_view chroma);

// FRotator (degrees) to the quaternion Unreal builds from it, in Unreal's left handed frame.
[[nodiscard]] glm::quat unreal_rotator(float roll, float pitch, float yaw);

// Placement in the bone frame of the mirrored gun skeleton (positions have Y negated). A particle
// with Unreal location L, rotation R and size S sits at T(S*L) * (S R S) * diag(size) where S
// mirrors Y. Mesh vertices are already mirrored by the importer.
[[nodiscard]] glm::mat4 local_matrix(const Effect& effect, float particle_seconds = 0,
                                    glm::vec3 mesh_turns = glm::vec3{0});

// One vertex of a packed effect mesh (<id>.vfx.bin). Positions and normals are UE centimeters in
// the mirrored skeleton frame, uv is top-down like Unreal's, and color is the mesh's baked vertex
// color (glTF _UE_COLOR_0); it is white when the source mesh had no vertex color.
struct PackedVertex {
    glm::vec3 position{0};
    glm::vec3 normal{0, 0, 1};
    glm::vec2 uv{0};
    glm::vec2 uv1{0};
    glm::vec4 color{1};
};

struct PackedMesh {
    std::vector<PackedVertex> vertices;
    std::vector<std::uint16_t> indices;
    glm::vec3 bounds_min{0};
    glm::vec3 bounds_span{1};
};

// Reads one mesh from the pack's manifest (`meshes` and `offsets` tables) and binary. A mesh entry
// with `"color": true` carries an RGBA8 vertex color after its uvs.
[[nodiscard]] PackedMesh read_mesh(const nlohmann::json& table, std::span<const std::byte> bytes,
                                   std::string_view name);

}
