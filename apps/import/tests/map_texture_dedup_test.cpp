// Exact dedup and locality model, standalone from the importer/GLTF decoder.
#include "../map_pack_audit.hpp"
#include <cassert>
#include <cstdio>
#include <random>

using namespace av;
int main()
{
    std::mt19937 rng(491);
    for (int rep = 0; rep < 100; ++rep) {
        std::vector<assets::Texture> textures;
        for (unsigned i=0; i<55; ++i) {
            if (i && i % 3 == 0) {
                textures.push_back(textures[rng() % textures.size()]);
            } else {
                assets::Texture t;
                t.srgb = (i % 2) != 0;
                t.format = i % 2 ? assets::TextureFormat::rgba8 : assets::TextureFormat::bc7;
                assets::TextureMip m{4,4,std::vector<std::uint8_t>(64)};
                for (auto& b:m.bytes) b = static_cast<std::uint8_t>(rng());
                t.mips.push_back(m);
                t.mips.push_back({2,2,std::vector<std::uint8_t>(16,static_cast<std::uint8_t>(i))});
                textures.push_back(t);
            }
        }
        const auto old = textures;
        const auto plan = import::plan_map_texture_dedup(textures);
        for (std::size_t i=0; i<old.size(); ++i) {
            const auto found = plan.representatives.at(plan.remap.at(i));
            assert(found <= i && import::exact_texture_equal(old[i], old[found]));
            for (std::size_t j=0; j<found; ++j) assert(!import::exact_texture_equal(old[i], old[j]));
        }
        assert(plan.payload_after < plan.payload_before);
        import::apply_map_texture_dedup(textures, plan);
        for (std::size_t i=0;i<old.size();++i)
            assert(import::exact_texture_equal(textures.at(plan.remap[i]),old[i]));
    }
    assets::Scene scene;
    scene.materials.emplace_back();
    scene.meshes.emplace_back();
    auto& p = scene.meshes.back().primitives.emplace_back();
    p.vertices.resize(4); p.indices={0,1,2,2,1,3}; p.material=0;
    auto a = import::audit_map_geometry(scene);
    assert(a.triangles==2 && a.referenced_vertices==4 && a.cache16_misses==4 && a.cache32_misses==4);
    std::puts("100 randomized exact texture-remap trials and geometry locality PASS");
}
