#include "av/render/smoke_effect.hpp"

namespace av::render {
float SmokeValue::value(float, float*) const { return constant; }
std::array<float, 3> SmokeValue::vector(float, float*) const { return {}; }
const SmokeSystem* SmokePack::system(std::string_view) const { return nullptr; }
const SmokeMaterial* SmokePack::material(std::string_view) const { return nullptr; }
const SmokeMesh* SmokePack::mesh(std::string_view) const { return nullptr; }
std::optional<SmokePack> load_smoke_pack(const std::filesystem::path&) { return std::nullopt; }

SmokeEffect::SmokeEffect(const SmokePack*, float duration, float contract, float radius)
    : duration_(duration), contract_(contract), radius_(radius) {}
void SmokeEffect::reset() { age_ = -1; }
void SmokeEffect::simulate_to(float age) { age_ = age; }
std::size_t SmokeEffect::particle_count() const { return 0; }
}
