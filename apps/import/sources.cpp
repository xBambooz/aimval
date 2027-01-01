#include "sources.hpp"
#include "map_ao.hpp"
#include "pvs_decode.hpp"

#include "av/assets/map_visual.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/skin_family.hpp"
#include "av/core/sight.hpp"

#include <algorithm>
#include <iostream>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <map>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>

#include <zlib.h>


namespace av::import {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using assets::ImageUsage;

#include <apps/import/manifest_keys.inc>

fs::path environment(const char* narrow, const wchar_t* wide)
{
#ifdef _WIN32
    (void)narrow;
    wchar_t* data{};
    std::size_t size{};
    if (_wdupenv_s(&data, &size, wide) != 0) {
        return {};
    }
    const std::unique_ptr<wchar_t, decltype(&std::free)> owned(data, &std::free);
    return owned ? fs::path(owned.get()) : fs::path{};
#else
    (void)wide;
    const auto* value = std::getenv(narrow);
    return value ? fs::path(value) : fs::path{};
#endif
}

bool is_image(const std::string& name)
{
    return name.ends_with(".png") || name.ends_with(".webp") || name.ends_with(".avif") ||
           name.ends_with(".jpg") || name.ends_with(".jpeg") || name.ends_with(".ktx2");
}

assets::Texture read_texture(const assets::SourceFile& source, ImageUsage usage)
{
    const auto bytes = assets::read_asset_bytes(source.path);
    return source.name.ends_with(".ktx2") ? assets::decode_ktx2(bytes, usage)
                                          : assets::decode_image(bytes, source.name, usage);
}

// Calls read for every index and keeps the order. It uses at most four threads because one 8K
// source needs several hundred MB while it decodes.
template<typename Read>
std::vector<assets::Texture> read_textures(std::size_t count, const Read& read)
{
    std::vector<assets::Texture> textures(count);
    std::atomic<std::size_t> next{};
    std::vector<std::future<void>> tasks;
    const std::size_t half = std::max(1u, std::thread::hardware_concurrency() / 2);
    for (std::size_t i = 0; i < std::min({count, half, std::size_t{4}}); ++i) {
        tasks.push_back(std::async(std::launch::async, [&] {
            for (auto index = next++; index < count; index = next++) {
                textures[index] = read(index);
            }
        }));
    }
    for (auto& task : tasks) {
        task.get();
    }
    return textures;
}

std::string encode_bits(const std::vector<unsigned char>& bits)
{
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    result.reserve((bits.size() + 2) / 3 * 4);
    unsigned pending = 0;
    unsigned held = 0;
    for (const auto byte : bits) {
        pending = (pending << 8) | byte;
        held += 8;
        while (held >= 6) {
            held -= 6;
            result.push_back(alphabet[(pending >> held) & 63]);
        }
    }
    if (held > 0) {
        result.push_back(alphabet[(pending << (6 - held)) & 63]);
    }
    while (result.size() % 4 != 0) {
        result.push_back('=');
    }
    return result;
}

ImageUsage usage_for(const std::string& name){
    const auto stem = fs::path(name).stem().string();
    if (stem.ends_with("normal")) {
        return ImageUsage::normal;
    }
    if (stem.ends_with("-ao") || stem.ends_with("-roughness") || stem.ends_with("-metallic") ||
        stem.ends_with("-valorant-ao")) {
        return ImageUsage::red;
    }
    if (stem.ends_with("-orm") || stem.ends_with("-mask") || stem.ends_with("-projector") ||
        stem.ends_with("-mrs")) {
        return ImageUsage::linear;
    }
    return ImageUsage::color;
}

void find_references(const json& data, std::set<std::string>& refs)
{
    if (data.is_string()) {
        const auto& name = data.get_ref<const std::string&>();
        if (is_image(name) || name.ends_with(".bin")) {
            refs.insert(name);
        }
    } else if (data.is_structured()) {
        for (const auto& value : data) {
            find_references(value, refs);
        }
    }
}

void append(Inputs& inputs, assets::SourceFile source, std::string name = {},
            std::optional<ImageUsage> usage = {}, std::uint32_t width = 0,
            std::uint32_t height = 0)
{
    if (name.empty()) {
        name = source.name;
    }
    if (std::ranges::none_of(inputs.files, [&](const ImportFile& file) {
            return file.name == name;
        })) {
        inputs.files.push_back({std::move(source), std::move(name), usage, width, height});
    }
}


// Both unused-index compaction and the exact-map-texture pass must remap
// the same standard and private shader references. Sampler/UV fields stay put.
void remap_material_textures(assets::Scene& scene, std::span<const std::uint32_t> remap)
{
    for (auto& material : scene.materials) {
        for (auto* slot : {&material.base_color_texture, &material.normal_texture,
                           &material.metallic_roughness_texture, &material.occlusion_texture,
                           &material.emissive_texture}) {
            if (slot->texture != assets::no_index) {
                if (slot->texture >= remap.size() || remap[slot->texture] == assets::no_index)
                    throw std::runtime_error("Invalid material texture remap");
                slot->texture = remap[slot->texture];
            }
        }
    }
}

void compact_textures(assets::Scene& scene)
{
    std::set<std::uint32_t> used;
    for (const auto& material : scene.materials) {
        for (const auto* slot : {&material.base_color_texture, &material.normal_texture,
                                 &material.metallic_roughness_texture,
                                 &material.occlusion_texture, &material.emissive_texture}) {
            if (slot->texture != assets::no_index) {
                used.insert(slot->texture);
            }
        }
    }
    if (!used.empty() && *used.rbegin() >= scene.textures.size())
        throw std::runtime_error("Invalid material texture index");
    if (used.size() == scene.textures.size()) return;
    std::vector<std::uint32_t> remap(scene.textures.size(), assets::no_index);
    std::vector<assets::Texture> textures;
    textures.reserve(used.size());
    for (const auto index : used) {
        remap[index] = static_cast<std::uint32_t>(textures.size());
        textures.push_back(std::move(scene.textures[index]));
    }
    remap_material_textures(scene, remap);
    scene.textures = std::move(textures);
}


void merge_extra_scene(assets::Scene& base, assets::Scene extra, const json& extras)
{
    if (const auto removed = extras.find("removedNodes"); removed != extras.end()) {
        if (!removed->is_array()) {
            throw std::runtime_error("removedNodes must be an array of base node names");
        }
        std::map<std::string_view, assets::Node*> by_name;
        for (auto& node : base.nodes) {
            const auto [entry, inserted] = by_name.try_emplace(node.name, &node);
            if (!inserted) {
                entry->second = nullptr;
            }
        }
        for (const auto& value : *removed) {
            const auto& name = value.get_ref<const std::string&>();
            const auto entry = by_name.find(name);
            if (name.empty() || entry == by_name.end()) {
                throw std::runtime_error("removedNodes names an unknown base node: " + name);
            }
            if (!entry->second) {
                throw std::runtime_error("removedNodes names a nonunique base node: " + name);
            }
            // Keep source indices and child transforms for independently keyed sidecars.
            entry->second->mesh = assets::no_index;
        }
    }
    const auto tex_offset = static_cast<std::uint32_t>(base.textures.size());
    const auto mat_offset = static_cast<std::uint32_t>(base.materials.size());
    const auto mesh_offset = static_cast<std::uint32_t>(base.meshes.size());
    const auto node_offset = static_cast<std::uint32_t>(base.nodes.size());

    for (auto& tex : extra.textures) {
        base.textures.push_back(std::move(tex));
    }
    for (auto& mat : extra.materials) {
        for (auto* slot : {&mat.base_color_texture, &mat.normal_texture,
                           &mat.metallic_roughness_texture, &mat.occlusion_texture,
                           &mat.emissive_texture}) {
            if (slot->texture != assets::no_index) {
                slot->texture += tex_offset;
            }
        }
        base.materials.push_back(std::move(mat));
    }
    for (auto& mesh : extra.meshes) {
        for (auto& prim : mesh.primitives) {
            if (prim.material != assets::no_index) {
                prim.material += mat_offset;
            }
        }
        base.meshes.push_back(std::move(mesh));
    }
    for (auto& node : extra.nodes) {
        if (node.mesh != assets::no_index) {
            node.mesh += mesh_offset;
        }
        if (node.parent != assets::no_index) {
            node.parent += node_offset;
        }
        base.nodes.push_back(std::move(node));
    }
    for (const auto root : extra.roots) {
        base.roots.push_back(root + node_offset);
    }
}



}


std::uint64_t Inputs::key() const
{
    std::vector<assets::SourceFile> sources;
    if (glb) {
        sources.push_back(*glb);
    }
    if (extra_glb) {
        sources.push_back(*extra_glb);
    }
    for (const auto& file : files) {
        if (pvs_objects && file.name.ends_with(".pvs.json"))
            pvs_input::check_file_size(file.source.path, pvs_input::max_decoded_bytes);
        sources.push_back(file.source);
    }
    if (pvs_objects)
        pvs_input::check_file_size(pvs_objects->path, pvs_input::max_compressed_bytes);

    sources.insert(sources.end(), dependencies.begin(), dependencies.end());
    auto hash = assets::hash_sources(sources);

    // Invalidate only packs whose encoding policy changed.
    if (std::ranges::any_of(files, &ImportFile::compress_color)) {
        hash ^= 0x7c59f0ade58271b6ULL;
    }
    return hash;
}

std::uint64_t Inputs::pack_key(std::uint64_t source_key) const
{
    // Lighting sidecars have their own cache and use the unmodified source key.
    return glb && glb->name.starts_with("aim-maps/") ? source_key ^ AV_MAP_RECIPE : source_key;
}

assets::SceneCounts Inputs::expected_scene_counts() const
{
    auto counts = assets::read_glb_counts(glb->path);
    if (extra_glb) {
        const auto extra = assets::read_glb_counts(extra_glb->path);
        counts.meshes += extra.meshes;
        counts.nodes += extra.nodes;
        counts.primitives += extra.primitives;
        counts.materials += extra.materials;
    }

    return counts;
}

assets::Pack Inputs::build(std::uint64_t source_key, bool export_lighting,
                           MapTextureDedupStats* map_texture_stats) const
{
    assets::Pack pack;
    pack.source_key = source_key;
    pack.blobs = generated;
    if (glb) {
        pack.scene = assets::load_glb(glb->path);
    }
    if (extra_glb) {
        try {
            std::string metadata;
            auto extra = assets::load_glb(extra_glb->path, &metadata);
            merge_extra_scene(pack.scene, std::move(extra),
                              metadata.empty() ? json::object() : json::parse(metadata));
        } catch (const std::exception& error) {
            throw std::runtime_error(extra_glb->name + ": " + error.what());
        }
    }

    compact_textures(pack.scene);
    std::vector<const ImportFile*> images;
    for (const auto& file : files) {
        if (std::ranges::any_of(generated, [&](const assets::PackedBlob& blob) {
                return blob.name == file.name;
            })) {
            continue;
        }
        if (!file.usage) {
            const bool merge_pvs = pvs_objects && file.name.ends_with(".pvs.json");
            auto bytes = merge_pvs ? pvs_input::read_bounded(file.source.path, pvs_input::max_decoded_bytes)
                                   : assets::read_asset_bytes(file.source.path);
            if (merge_pvs) {
                // Keep the upstream merged batch bits and add a per-object bit and cell set.
                // The merged bake matches only 163 of 357 AimVal group names and merges single
                // instances into clusters, so 88.7 percent of map triangles never received bits;
                // its coarser masks still catch far geometry that the object bake misses. The
                // object bake is per source node, which is exactly what a group or instance is,
                // but it skips thin and see-through parts. Neither bake is complete, so each
                // group takes the union of both.
                if (bytes.empty()) throw std::runtime_error("Empty merged PVS bake");
                const auto* pvs_bytes = reinterpret_cast<const char*>(bytes.data());
                auto pvs = json::parse(pvs_bytes, pvs_bytes + bytes.size());
                const auto bake = json::parse(pvs_input::gunzip(
                    pvs_input::read_bounded(pvs_objects->path, pvs_input::max_compressed_bytes)));
                const auto& batches = pvs.at("batches");
                const auto& lists = bake.at("batchObjects");
                const auto& objects = bake.at("objects");
                if (pvs.is_null()) {
                    throw std::runtime_error(file.name + ": object bake without a merged bake");
                }
                // Upstream does not rebake both files together (1.5.1 Infinity: 662 merged
                // batches, 328 object lists). A bake that does not line up is left out, so the
                // map keeps the merged bits instead of failing the whole content import.
                bool matched = batches.is_array() && objects.is_array() &&
                               lists.is_array() && lists.size() == batches.size();
                const auto object_index = [&](const json& value) -> std::optional<std::size_t> {
                    if (!value.is_number_integer()) return std::nullopt;
                    if (!value.is_number_unsigned() && value.get<std::int64_t>() < 0)
                        return std::nullopt;
                    const auto index = value.get<std::uint64_t>();
                    if (index > objects.size()) return std::nullopt;
                    return static_cast<std::size_t>(index);
                };
                for (std::size_t i = 0; matched && i < lists.size(); ++i) {
                    const auto start = object_index(lists.at(i).at(1));
                    const auto count = object_index(lists.at(i).at(2));
                    matched = lists.at(i).at(0).get<std::string>() == batches.at(i).get<std::string>() &&
                              start && count && *count <= objects.size() - *start;
                }
                for (const auto* key : {"cell", "layer", "eyeOffset"}) {
                    if (bake.contains(key) && pvs.contains(key) && bake.at(key) != pvs.at(key)) {
                        matched = false;
                    }
                }
                if (!matched) {
                    std::cerr << "warning: " << file.name
                              << ": object PVS bake does not match, using the merged bake\n";
                    pack.blobs.push_back({file.name, std::move(bytes)});
                    continue;
                }
                // The bake splits each mesh into see-through peel copies named "node~1", "node~2".
                // AimVal draws those parts under one source node, so every copy folds onto the
                // copy without the suffix; otherwise a group takes only the peel-free bit and
                // hides wherever the visible part is a peel copy.
                const auto canonical = [](const std::string& name) -> std::string {
                    const auto tilde = name.rfind('~');
                    if (tilde == std::string::npos || tilde + 1 == name.size()) {
                        return name;
                    }
                    for (std::size_t i = tilde + 1; i < name.size(); ++i) {
                        if (name[i] < '0' || name[i] > '9') {
                            return name;
                        }
                    }
                    return name.substr(0, tilde);
                };
                if (batches.size() > pvs_input::max_mask_bytes * 8 ||
                    objects.size() > pvs_input::max_mask_bytes * 8 - batches.size()) {
                    throw std::runtime_error("PVS map mask exceeds size limit");
                }
                std::vector<std::size_t> canonical_index(objects.size());
                std::map<std::string, std::size_t> first_of;
                for (std::size_t o = 0; o < objects.size(); ++o) {
                    const auto key = canonical(objects.at(o).get<std::string>());
                    const auto [entry, inserted] = first_of.try_emplace(key, o);
                    canonical_index[o] = inserted ? o : entry->second;
                }
                const auto batch_bits = batches.size();
                const auto cell_bits = batch_bits + objects.size();
                const auto batch_bytes = (batch_bits + 7) / 8;
                const auto cell_bytes = (cell_bits + 7) / 8;
                const auto& merged_cells = pvs.at("cells");
                const auto& object_cells = bake.at("cells");
                if (!merged_cells.is_object() || !object_cells.is_object() ||
                    merged_cells.size() > 100000 || object_cells.size() > 100000 ||
                    merged_cells.size() > pvs_input::max_decoded_bytes / std::max<std::size_t>(cell_bytes, 1) ||
                    object_cells.size() > 250000000u / std::max<std::size_t>(objects.size(), 1)) {
                    throw std::runtime_error("PVS cell count exceeds processing limit");
                }
                std::map<std::string, std::vector<unsigned char>> merged;
                for (const auto& [key, text] : merged_cells.items()) {
                    (void)pvs_input::cell_coords(key);
                    auto& cell = merged[key];
                    cell = pvs_input::decode_bits(text.get_ref<const std::string&>(), batch_bytes);
                    cell.resize(cell_bytes, 0);
                }
                // The object bake ships raw per-cell sets and expects the install to dilate them:
                // its metadata names the radius that covers sub-cell geometry and eye jitter.
                // Its extra cells only exist for its own bake; a cell without the merged batch
                // bits would cull with object bits alone, so a dilated bit only lands on a cell
                // that the merged bake already knows.
                int dilate = 2;
                int dilate_y = 2;
                if (bake.contains("dilation") && bake.at("dilation").is_object()) {
                    const auto& dilation = bake.at("dilation");
                    const auto radius = [&](const char* name) {
                        if (!dilation.contains(name)) return 2;
                        const auto& value = dilation.at(name);
                        if (!value.is_number_integer() ||
                            (value.is_number_unsigned() ? value.get<std::uint64_t>() > 8
                                : value.get<std::int64_t>() < 0 || value.get<std::int64_t>() > 8))
                            throw std::runtime_error("Invalid PVS dilation radius");
                        return value.get<int>();
                    };
                    dilate = radius("radius");
                    dilate_y = radius("radiusY");
                }
                // The 384 px ID bake misses thin floor and roof edges that survive in the
                // client at full resolution. Keep two extra horizontal rings for those views.
                dilate += 2;
                const auto neighbors = static_cast<std::size_t>((2 * dilate + 1) *
                    (2 * dilate + 1) * (2 * dilate_y + 1));
                if (object_cells.size() > 20000000u / neighbors) {
                    throw std::runtime_error("PVS dilation exceeds processing limit");
                }
                std::uint64_t remaining_byte_work = 2000000000u;
                const auto or_into = [&](std::map<std::string, std::vector<unsigned char>>& out,
                                        const std::string& key,
                                        const std::vector<unsigned char>& bits) {
                    const auto found = out.find(key);
                    if (found == out.end()) {
                        return;
                    }
                    if (bits.size() > remaining_byte_work)
                        throw std::runtime_error("PVS dilation exceeds mask processing limit");
                    remaining_byte_work -= bits.size();
                    for (std::size_t byte = 0; byte < bits.size(); ++byte) {
                        found->second[byte] |= bits[byte];
                    }
                };
                for (const auto& [key, text] : object_cells.items()) {
                    const auto object = pvs_input::decode_bits(text.get_ref<const std::string&>(),
                                                    (objects.size() + 7) / 8);
                    std::vector<unsigned char> bits(cell_bytes, 0);
                    for (std::size_t bit = 0; bit < objects.size(); ++bit) {
                        if (object[bit >> 3] & (1u << (bit & 7))) {
                            const auto at = batch_bits + canonical_index[bit];
                            bits[at >> 3] |= static_cast<unsigned char>(1u << (at & 7));
                        }
                    }
                    const auto [cx, cy, cz] = pvs_input::cell_coords(key);
                    for (int dy = -dilate_y; dy <= dilate_y; ++dy) {
                        for (int dz = -dilate; dz <= dilate; ++dz) {
                            for (int dx = -dilate; dx <= dilate; ++dx) {
                                or_into(merged, std::to_string(cx + dx) + "," +
                                                    std::to_string(cy + dy) + "," +
                                                    std::to_string(cz + dz), bits);
                            }
                        }
                    }
                }
                json cells = json::object();
                for (const auto& [key, bits] : merged) {
                    cells[key] = encode_bits(bits);
                }
                json map = json::object();
                for (std::size_t i = 0; i < lists.size(); ++i) {
                    const auto start = lists.at(i).at(1).get<std::size_t>();
                    const auto count = lists.at(i).at(2).get<std::size_t>();
                    for (std::size_t o = start; o < start + count; ++o) {
                        map[canonical(objects.at(o).get<std::string>())].push_back(
                            static_cast<unsigned>(i));
                    }
                }
                auto names = json::array();
                for (const auto& name : batches) {
                    names.push_back(name);
                }
                for (const auto& name : objects) {
                    names.push_back(canonical(name.get<std::string>()));
                }
                pvs["batches"] = std::move(names);
                pvs["cells"] = std::move(cells);
                pvs["objects"] = std::move(map);
                pvs["batchBits"] = batch_bits;
                const auto text = pvs.dump();
                pack.blobs.push_back({file.name,
                    std::vector<std::byte>(reinterpret_cast<const std::byte*>(text.data()),
                                           reinterpret_cast<const std::byte*>(text.data()) +
                                               text.size())});
                continue;
            }
            pack.blobs.push_back({file.name, std::move(bytes)});
            continue;
        }
        // A lighting export throws this pack away, and its bake only adds images.
        if (!export_lighting) {
            images.push_back(&file);
        }
    }
    const auto decode_images = [&] {
        return read_textures(images.size(), [&](std::size_t index) {
            const auto& file = *images[index];
            auto texture = read_texture(file.source, *file.usage);
            const auto& base = texture.mips.front();
            if (file.width && (base.width != file.width || base.height != file.height)) {
                throw std::runtime_error(file.source.name + ": atlas dimensions differ from metadata");
            }
            if (file.compress_color) {
                assets::compress_opaque_color(texture);
            }
            return texture;
        });
    };
    const auto first_image = pack.images.size();
    pack.images.resize(first_image + images.size());
    std::future<std::vector<assets::Texture>> decoded;
    if (map_ao && !images.empty()) {
        // The bake reads the scene and metadata, then appends its own images.
        decoded = std::async(std::launch::async, decode_images);
    }
    if (map_ao) {
        bake_map_ao(pack, map_lighting, export_lighting);
    }
    auto textures = decoded.valid() ? decoded.get() : decode_images();
    for (std::size_t i = 0; i < images.size(); ++i) {
        pack.images[first_image + i] = {images[i]->name, std::move(textures[i])};
    }
    // AO/bake caches include the original material texture indices in their
    // input digest. Deduplicate only the final map scene, after every build and
    // lighting operation; named atlas/other packed images remain untouched.
    if (!export_lighting && glb && glb->name.starts_with("aim-maps/") && glb->name.ends_with(".glb")) {
        auto plan = plan_map_texture_dedup(pack.scene.textures);
        if (map_texture_stats) *map_texture_stats = plan.stats();
        if (plan.representatives.size() != pack.scene.textures.size()) {
            remap_material_textures(pack.scene, plan.remap);
            apply_map_texture_dedup(pack.scene.textures, plan);
        }
    }
    return pack;
}

Sources::Sources(const fs::path& repo, bool compress_color)
    : repo_(repo), layers_(FileLayers::from_content(repo)), compress_color_(compress_color)
{
    auto upstream = environment("AIMVAL_UPSTREAM", L"AIMVAL_UPSTREAM");
    if (upstream.empty()) {
        upstream = repo / ".upstream" / "open-aim";
    }
    roots_ = {repo / "data" / "overrides", environment("AIMVAL_ASSETS", L"AIMVAL_ASSETS"),
              upstream / "app" / "site", upstream / "base"};
}

std::set<std::string> Sources::names(const std::string& folder) const
{
    // Discovery needs the union of names. FileLayers still selects the actual bytes.
    std::set<std::string> entries;
    for (const auto& root : roots_) {
        if (!root.empty() && fs::is_directory(root / folder)) {
            for (const auto& entry : fs::directory_iterator(root / folder)) {
                if (entry.is_regular_file()) {
                    entries.insert(entry.path().filename().string());
                }
            }
        }
    }
    return entries;
}

std::optional<assets::SourceFile> Sources::resolve(const std::string& name) const
{
    auto path = layers_.resolve(fs::path(name));
    if (path) {
        return assets::SourceFile{name, std::move(*path)};
    }
    return std::nullopt;
}

assets::SourceFile Sources::require(const std::string& name) const
{
    if (auto file = resolve(name)) {
        return std::move(*file);
    }
    throw std::runtime_error("missing source " + name);
}

Inputs Sources::map(const std::string& id) const
{
    const std::string dir = "aim-maps/";
    const std::string prefix = dir + id;
    Inputs inputs;
    inputs.glb = require(prefix + ".glb");
    inputs.extra_glb = resolve(prefix + ".extra.glb");

    auto collision = require(prefix + ".collision.json");
    append(inputs, std::move(collision));
    append(inputs, require(prefix + ".pvs.json"));
    // The object-level bake is folded into the packed pvs.json, so it is hashed but never
    // packed on its own.
    if (auto objects = resolve(prefix + ".pvsobj.json.gz")) {
        inputs.dependencies.push_back(*objects);
        inputs.pvs_objects = std::move(objects);
    }
    for (const auto* suffix : {".json", ".surfaces.json", ".ropes.json", ".minimap.json",
                               ".detail.json", ".vcolors.json"}) {
        if (auto file = resolve(prefix + suffix)) {
            append(inputs, std::move(*file));
        }
    }


    return inputs;
}

Inputs Sources::viewmodel(const std::string& id) const
{
    const std::string dir = "aim-viewmodel/";
    Inputs inputs;
    const auto manifest_source = require(dir + id + ".json");
    auto manifest = read_json(manifest_source.path);
    if (const auto unread = unread_manifest_keys(manifest); !unread.empty()) {
        std::string list;
        for (const auto& key : unread) list += " " + key;
        log_once(LogLevel::warning, "import: " + dir + id + ".json has keys no code reads:" + list);
    }
    append(inputs, manifest_source);
    bool manifest_changed = false;
    const auto attach_rule_path = repo_ / "data/render/viewmodel-attach.json";
    if (fs::is_regular_file(attach_rule_path)) {
        inputs.dependencies.push_back(
            assets::SourceFile{"render/viewmodel-attach.json", attach_rule_path});
        const auto rule = read_json(attach_rule_path);
        const auto replaces = rule.value("replaces", std::string{});
        const auto bone = rule.value("bone", std::string{});
        const auto arm_names = json::json_pointer("/arms/skeleton/names");
        if (!replaces.empty() && !bone.empty() && manifest.contains("attach") &&
            manifest.at("attach").value("bone", std::string{}) == replaces &&
            manifest.contains(arm_names) && manifest.at(arm_names).is_array() &&
            std::ranges::any_of(manifest.at(arm_names),
                [&](const json& name) { return name == bone; })) {
            // The exported FP_Core_Skeleton socket WeaponPoint sits on the animated
            // R_WeaponMaster bone. Upstream attaches to its parent MasterWeapon and misses
            // that bone's per animation offset.
            manifest["attach"]["bone"] = bone;
            manifest_changed = true;
        }
    }
    const std::string family(av::skin::shared_stem(id));
    auto bin = resolve(dir + id + ".bin");
    if (!bin && family != id) {
        bin = resolve(dir + family + ".bin");
    }
    if (!bin) bin = require(dir + id + ".bin");
    [[maybe_unused]] const auto bin_path = bin->path;
    append(inputs, std::move(*bin), dir + id + ".bin");
    if (manifest_changed) {
        const auto text = manifest.dump();
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        inputs.generated.push_back({dir + id + ".json", {bytes, bytes + text.size()}});
    }
    for (const auto& name : names("aim-viewmodel")) {
        if (name.starts_with(id + ".") && (name.ends_with(".json") || name.ends_with(".bin"))) {
            append(inputs, require(dir + name));
        }
    }
    if (family != id) {
        for (const auto* extension : {".equip.json", ".equip.bin"}) {
            if (!resolve(dir + id + extension)) {
                if (auto source = resolve(dir + family + extension)) {
                    append(inputs, std::move(*source), dir + id + extension);
                }
            }
        }
    }
    // port: app/site/next/js/DXHU7cEs.js:5 (Nt, melee motion pack) @91eb5be
    // The montage manifest is a separate file from the viewmodel manifest. Pack it beside the
    // viewmodel so the renderer can play the skin specific inspect without the upstream folder.
    if (const auto stem = av::melee::motion_stem(id); !stem.empty()) {
        for (const auto* extension : {".json", ".bin"}) {
            if (auto source = resolve(dir + stem + extension)) {
                append(inputs, std::move(*source));
            }
        }
    }

    std::set<std::string> refs;
    for (const auto& file : inputs.files) {
        if (file.name.ends_with(".json")) {
            find_references(read_json(file.source.path), refs);
        }
    }
    const auto pack_aux = [&](const std::string& aux_id) {
        if (aux_id.empty()) {
            return;
        }
        auto aux_json = resolve(dir + aux_id + ".json");
        auto aux_bin = resolve(dir + aux_id + ".bin");
        if (!aux_json || !aux_bin) {
            return;
        }
        find_references(read_json(aux_json->path), refs);
        append(inputs, std::move(*aux_json));
        append(inputs, std::move(*aux_bin));
    };
    std::set<std::string> base_colors;
    std::set<std::string> other_images;
    const auto classify = [&](const auto& visit, const json& value, std::string_view field,
                              std::string_view parent, bool mesh_spec) -> void {
        if (value.is_string()) {
            const auto& name = value.get_ref<const std::string&>();
            if (!is_image(name)) return;
            // Keep names that can also be bound as linear data on their existing path.
            const auto path = fs::path(name.starts_with('/') ? name.substr(1) : dir + name)
                .lexically_normal().generic_string();
            const bool albedo = (field == "map" && parent == "materialMaps") ||
                field == "colorMap" || (field == "texture" && mesh_spec);
            auto& names = albedo ? base_colors : other_images;
            names.insert(path);
        } else if (value.is_structured()) {
            for (auto it = value.begin(); it != value.end(); ++it) {
                const std::string_view key = value.is_object() ? std::string_view(it.key()) : std::string_view{};
                visit(visit, *it, key, field, value.contains("verts") && value.contains("tris"));
            }
        }
    };
    const auto& vm_json = manifest;
    // The module supplies its default noise path outside the manifest.
    if (const auto fx = vm_json.find("skinFx"); fx != vm_json.end() && fx->is_object() &&
        fx->value("module", "") == "soulstrife-fx.mjs" && !fx->contains("noise")) {
        refs.insert("solarstride-fx-t-noise-1-003.png");
    }
    if (id == "viewmodel" || id == "default-vandal" || id == "phantom") {
        pack_aux("native-held-rifles");
    }
    if (const auto it = vm_json.find("rogueLaser"); it != vm_json.end() && it->is_object()) {
        pack_aux(it->value("glowPack", std::string{}));
    }
    if (const auto it = vm_json.find("solarstrideFx"); it != vm_json.end() && it->is_object()) {
        pack_aux(it->value("pack", std::string{}));
    }
    if (const auto it = vm_json.find("primeKunai"); it != vm_json.end() && it->is_object()) {
        pack_aux(it->value("fx", std::string{}));
    }
    if (id.starts_with("phaseguard-splitter")) {
        pack_aux("prime-kunai-fx");
    }
    if (id == "evori-vandal-pink") {
        pack_aux("evori-familiar");
    }
    if (const auto gun_it = vm_json.find("gun");
        gun_it != vm_json.end() && gun_it->is_object() && gun_it->contains("sigilOutline")) {
        for (const auto* name : {"vct-2026-sigil-outline-scroll.png",
                                 "vct-2026-sigil-outline-smoke.png"}) {
            if (auto tex = resolve(dir + name)) {
                append(inputs, std::move(*tex), {}, usage_for(name));
            }
        }
    }
    if (id == "headhunter") {
        const std::string hh_dir = "aim-ads/reflex/headhunter-sight/";
        if (auto sight_json = resolve(hh_dir + "sight.json")) {
            append(inputs, std::move(*sight_json));
            for (const auto& name : names("aim-ads/reflex/headhunter-sight")) {
                if (is_image(name)) {
                    append(inputs, require(hh_dir + name), {}, usage_for(name));
                }
            }
        }
    }
    for (const auto& ref : refs) {
        const auto name = ref.starts_with('/') ? ref.substr(1) : dir + ref;
        const auto normalized = fs::path(name).lexically_normal().generic_string();
        append(inputs, require(normalized), {},
               is_image(ref) ? std::optional{usage_for(ref)} : std::nullopt);
    }
    if (compress_color_) {
        for (const auto& file : inputs.files) {
            if (file.name.ends_with(".json")) {
                classify(classify, read_json(file.source.path), {}, {}, false);
            }
        }
        for (auto& file : inputs.files) {
            // These legacy materials flip their source rows during upload.
            file.compress_color = file.usage == ImageUsage::color &&
                base_colors.contains(file.name) && !other_images.contains(file.name) &&
                !file.name.starts_with("aim-viewmodel/gaia-vandal-white-") &&
                !file.name.starts_with("aim-viewmodel/damascus-karambit-");
        }
    }
    return inputs;
}

Inputs Sources::skin3p(const std::string& id) const
{
    const std::string dir = "aim-skin3p/";
    Inputs inputs;
    append(inputs, require(dir + id + ".json"), "mesh.json");
    append(inputs, require(dir + id + ".bin"), "mesh.bin");

    std::set<std::string> refs;
    const auto manifest = read_json(inputs.files.front().source.path);
    find_references(manifest, refs);
    std::set<std::string> base_colors;
    if (compress_color_ && manifest.contains("parts")) {
        for (const auto& part : manifest.at("parts")) {
            const auto at = part.find("texture");
            if (at != part.end() && at->is_string()) base_colors.insert(at->get<std::string>());
        }
    }
    for (const auto& ref : refs) {
        if (ref.ends_with(".bin")) {
            continue;
        }
        auto source = resolve(dir + ref);
        if (!source) {
            source = resolve("aim-viewmodel/" + ref);
        }
        if (!source) {
            throw std::runtime_error("missing skin 3P texture " + ref + " for " + id);
        }
        inputs.files.push_back({std::move(*source), ref, usage_for(ref), 0, 0,
                                base_colors.contains(ref) && usage_for(ref) == ImageUsage::color});
    }
    return inputs;
}

bool Sources::has_skin3p(const std::string& id) const
{
    const std::string dir = "aim-skin3p/";
    return layers_.resolve(dir + id + ".json").has_value() &&
           layers_.resolve(dir + id + ".bin").has_value();
}

std::set<std::string> Sources::sights() const
{
    std::set<std::string> result;
    for (const auto& pack : av::sight::device_packs()) {
        if (std::ranges::all_of(pack.files, [&](const std::string& name) {
                return layers_.resolve(name).has_value();
            })) {
            result.insert(pack.id);
        }
    }
    return result;
}

Inputs Sources::sight(const std::string& id) const
{
    for (const auto& pack : av::sight::device_packs()) {
        if (pack.id != id) {
            continue;
        }
        Inputs inputs;
        for (const auto& name : pack.files) {
            append(inputs, require(name), name,
                   is_image(name) ? std::optional{usage_for(name)} : std::nullopt);
        }
        return inputs;
    }
    throw std::runtime_error("unknown sight pack " + id);
}

std::set<std::string> Sources::viewmodels() const
{
    const auto entries = names("aim-viewmodel");
    std::set<std::string> result;
    for (const auto& name : entries) {
        if (!name.ends_with(".bin")) {
            continue;
        }
        const auto id = fs::path(name).stem().string();
        if (id.find('.') == std::string::npos) {
            // A family mesh such as vct-2025-karambit.bin has chroma manifests only.
            const bool family_mesh = !layers_.resolve("aim-viewmodel/" + id + ".json") &&
                std::ranges::any_of(entries, [&](const std::string& other) {
                    return other.starts_with(id + "-") && other.ends_with(".json");
                });
            if (family_mesh) {
                continue;
            }
            (void)require("aim-viewmodel/" + id + ".json");
            result.insert(id);
        }
    }
    // Chromas that ship a manifest but borrow the family mesh get a pack of their own.
    for (const auto& name : entries) {
        if (!name.ends_with(".json")) {
            continue;
        }
        const auto id = fs::path(name).stem().string();
        const std::string family(av::skin::shared_stem(id));
        if (id.find('.') == std::string::npos && family != id && !id.ends_with("-fx") &&
            layers_.resolve("aim-viewmodel/" + family + ".bin") &&
            read_json(require("aim-viewmodel/" + name).path).contains("gun")) {
            result.insert(id);
        }
    }
    if (result.empty()) {
        throw std::runtime_error("missing viewmodels in aim-viewmodel; check AIMVAL_UPSTREAM");
    }
    return result;
}

Inputs Sources::staged_agent(const fs::path& folder, std::string_view id) const
{
    Inputs inputs;
    for (const auto* name : {"mesh.json", "mesh.bin"}) {
        const auto file = folder / name;
        if (!fs::is_regular_file(file)) {
            throw std::runtime_error("missing extracted agent mesh file " + file.string() +
                                     "; run node tools/agents/import-kayo-rig.cjs");
        }
        append(inputs, {name, file}, name);
    }
    const bool lod_manifest = fs::is_regular_file(folder / "body-lods.json");
    const bool lod_geometry = fs::is_regular_file(folder / "body-lods.bin");
    if (lod_manifest != lod_geometry) {
        throw std::runtime_error("Staged agent LODs require both body-lods.json and body-lods.bin");
    }
    if (lod_manifest) {
        for (const auto* name : {"body-lods.json", "body-lods.bin"}) {
            append(inputs, {name, folder / name}, name);
        }
    }
    // The albedo is required. A missing orm or mask falls back to the renderer's flat defaults.
    for (const auto& [suffix, logical, usage, required] :
         {std::tuple{"-albedo.png", "albedo", ImageUsage::color, true},
          std::tuple{"-orm.png", "orm", ImageUsage::linear, false},
          std::tuple{"-mask.png", "mask", ImageUsage::linear, false}}) {
        const auto name = std::string(id) + suffix;
        const auto file = folder / name;
        if (!fs::is_regular_file(file)) {
            if (required) throw std::runtime_error("missing extracted agent texture " + file.string());
            continue;
        }
        inputs.files.push_back({{name, file}, logical, usage, 0, 0,
                                compress_color_ && usage == ImageUsage::color});
    }
    return inputs;
}

}
