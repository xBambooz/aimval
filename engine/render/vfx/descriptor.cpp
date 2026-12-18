#include "descriptor.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>

namespace av::vfx {

float MaterialEffect::strength(float, float, float) const { return base; }
float MaterialMotion::inspect_triangle(float) const { return 0; }
float MaterialMotion::equip_envelope(float) const { return 0; }

bool Motion::moves() const { return false; }
glm::vec3 Motion::offset(float) const { return glm::vec3{0}; }
glm::vec3 Motion::world_offset(float) const { return glm::vec3{0}; }
float Motion::velocity_time(float) const { return 0; }

std::optional<SkinEntry> find_skin(const nlohmann::json&, std::string_view) { return std::nullopt; }
std::optional<MuzzleSpec> find_muzzle_spec(const nlohmann::json&, std::string_view)
{
    return std::nullopt;
}
glm::vec3 blend_muzzle_point(const MuzzleSpec&, float, bool) { return glm::vec3{0}; }
int find_effect_bone(std::span<const std::string>, std::string_view) { return -1; }
EffectBone resolve_effect_bone(std::span<const std::string>, std::string_view) { return {}; }
Descriptor parse_descriptor(const nlohmann::json&, std::string_view) { return {}; }
PackedMesh read_mesh(const nlohmann::json&, std::span<const std::byte>, std::string_view)
{
    return {};
}

glm::quat unreal_rotator(float roll, float pitch, float yaw)
{
    // Port of Unreal's FRotator::Quaternion(), the same math as PreludeChaos-Work's uefx.ue_rotator.
    const auto half = [](float degrees) { return glm::radians(degrees) * .5f; };
    const float sr = std::sin(half(roll)), cr = std::cos(half(roll));
    const float sp = std::sin(half(pitch)), cp = std::cos(half(pitch));
    const float sy = std::sin(half(yaw)), cy = std::cos(half(yaw));
    return {cr * cp * cy + sr * sp * sy,           // w
            cr * sp * sy - sr * cp * cy,           // x
            -cr * sp * cy - sr * cp * sy,          // y
            cr * cp * sy - sr * sp * cy};          // z
}

glm::mat4 local_matrix(const Effect& effect, float, glm::vec3)
{
    if (effect.matrix) return *effect.matrix;
    const glm::mat3 mirror{1, 0, 0, 0, -1, 0, 0, 0, 1};
    const auto angle = effect.rotation;
    const auto rotation = glm::mat3_cast(unreal_rotator(angle.x, angle.y, angle.z));
    auto result = glm::scale(glm::mat4{mirror * rotation * mirror}, effect.size);
    result[3] = glm::vec4{mirror * effect.location, 1};
    return result;
}

}
