#pragma once

#include "av/assets/image.hpp"
#include "map_texture_dedup.hpp"
#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <set>
#include <string_view>

namespace av::import {


struct ImportFile {
    assets::SourceFile source;
    std::string name;
    std::optional<assets::ImageUsage> usage;
    std::uint32_t width{};
    std::uint32_t height{};
    bool compress_color{};
};

struct Inputs {
    std::optional<assets::SourceFile> glb;
    // Optional supplemental GLB (missing DM_Low Vista, Skybox, and in-map props).
    std::optional<assets::SourceFile> extra_glb;
    std::vector<ImportFile> files;
    std::vector<assets::PackedBlob> generated;
    std::vector<assets::SourceFile> dependencies;
    std::optional<assets::SourceFile> map_visual;
    std::optional<assets::SourceFile> material_rules;  // lost level material overrides
    std::vector<ImportFile> map_visual_textures;
    // Source-size map textures extracted from the game by tools/map/import-map-textures.py.
    std::optional<assets::SourceFile> map_hires;
    std::vector<ImportFile> map_hires_textures;
    // Optional DM_Low projected DecalComponent definitions clipped onto static map geometry.
    std::optional<assets::SourceFile> map_decals;
    std::vector<ImportFile> map_decal_textures;
    // Upstream object-level bake (gzipped). build() folds its object to baked batch lists
    // into <map>.pvs.json so the renderer can map its own batches onto the baked bits.
    std::optional<assets::SourceFile> pvs_objects;
    // Map packs bake an offline AO atlas into the pack from the map render geometry.
    bool map_ao{};
    std::filesystem::path map_lighting;
    // Optional moving door model GLBs (FModel exports staged under aim-maps).
    nlohmann::json map_doors = nlohmann::json::array();
    std::vector<assets::SourceFile> map_door_models;

    [[nodiscard]] std::uint64_t key() const;
    [[nodiscard]] std::uint64_t pack_key(std::uint64_t source_key) const;
    [[nodiscard]] assets::Pack build(std::uint64_t source_key, bool export_lighting = false,
                                     MapTextureDedupStats* map_texture_stats = nullptr) const;
    [[nodiscard]] assets::SceneCounts expected_scene_counts() const;
};

class Sources {
public:
    explicit Sources(const std::filesystem::path& repo, bool compress_color = true);

    [[nodiscard]] Inputs map(const std::string& id) const;
    [[nodiscard]] Inputs viewmodel(const std::string& id) const;
    [[nodiscard]] std::set<std::string> viewmodels() const;
    [[nodiscard]] Inputs agent(const std::string& id) const;
    [[nodiscard]] std::set<std::string> agents() const;
    // Third-person weapon mesh and materials staged by a local skin import. Textures may live
    // beside the descriptor or in aim-viewmodel, so a skin pack never duplicates them.
    [[nodiscard]] Inputs skin3p(const std::string& id) const;
    [[nodiscard]] bool has_skin3p(const std::string& id) const;
    // Local-only extracted mesh staging: tools/agents/import-kayo-rig.cjs writes these blobs.
    // Optional body-lods files carry the shared bind-space sphere and reduced meshes for the same look.
    [[nodiscard]] Inputs staged_agent(const std::filesystem::path& folder, std::string_view id = "kayo") const;
    // Collection sight device packs (content/sights/<id>.pack). Every file a routed device
    // needs is copied into its own pack so the renderer never reads the upstream folder.
    [[nodiscard]] std::set<std::string> sights() const;
    [[nodiscard]] Inputs sight(const std::string& id) const;

private:
    [[nodiscard]] std::set<std::string> names(const std::string& folder) const;
    [[nodiscard]] std::optional<assets::SourceFile> resolve(const std::string& name) const;
    [[nodiscard]] assets::SourceFile require(const std::string& name) const;

    std::filesystem::path repo_;
    FileLayers layers_;
    bool compress_color_;
    std::vector<std::filesystem::path> roots_;
};

}
