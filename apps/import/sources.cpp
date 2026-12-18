#include "sources.hpp"
#include "map_ao.hpp"

#include "av/assets/map_visual.hpp"
#include "av/core/json.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/skin_family.hpp"
#include "av/core/sight.hpp"

#include <algorithm>
#include <iostream>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

#include <zlib.h>

namespace av::import {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using assets::ImageUsage;

#if AV_PRIVATE_VISUALS
#include <apps/import/map_placeholder.inc>
#endif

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

// Upstream ships the object-level bake as <map>.pvsobj.json.gz. Inflate it so the import can
// keep the object to baked batch mapping beside the cells.
std::string gunzip(const std::vector<std::byte>& source)
{
    z_stream stream{};
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(source.data()));
    stream.avail_in = static_cast<uInt>(source.size());
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
        throw std::runtime_error("Cannot start gzip inflate for the PVS object bake");
    }
    std::array<unsigned char, 1 << 15> chunk{};
    std::string text;
    int code = Z_OK;
    while (code == Z_OK) {
        stream.next_out = chunk.data();
        stream.avail_out = static_cast<uInt>(chunk.size());
        code = inflate(&stream, Z_NO_FLUSH);
        text.append(reinterpret_cast<const char*>(chunk.data()), chunk.size() - stream.avail_out);
    }
    inflateEnd(&stream);
    if (code != Z_STREAM_END) {
        throw std::runtime_error("Truncated or invalid PVS object bake");
    }
    return text;
}

// PVS cells are base64 bitmasks, one bit per baked batch or per object. The merged pack keeps
// both sets side by side, so each cell needs decode and re-encode across a bit offset.
std::vector<unsigned char> decode_bits(std::string_view text, std::size_t bytes)
{
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<unsigned char> result;
    result.reserve(bytes);
    unsigned pending = 0;
    unsigned held = 0;
    for (const char ch : text) {
        if (ch == '=') {
            break;
        }
        const auto digit = alphabet.find(ch);
        if (digit == alphabet.npos) {
            throw std::runtime_error("Invalid base64 in a PVS cell");
        }
        pending = (pending << 6) | static_cast<unsigned>(digit);
        held += 6;
        if (held >= 8) {
            held -= 8;
            result.push_back(static_cast<unsigned char>(pending >> held));
        }
    }
    if (result.size() != bytes) {
        throw std::runtime_error("PVS cell has another bit count");
    }
    return result;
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
    if (stem.ends_with("-ao") || stem.ends_with("-roughness") || stem.ends_with("-metallic")) {
        return ImageUsage::red;
    }
    if (stem.ends_with("-orm") || stem.ends_with("-mask") || stem.ends_with("-projector")) {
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

#if AV_PRIVATE_VISUALS
#include <apps/import/map_material_conversion.inc>
#endif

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
#if AV_PRIVATE_VISUALS
#include <apps/import/map_extra_texture_indices.inc>
#endif

    }
    if (used.size() == scene.textures.size()) {
        return;
    }
    std::vector<std::uint32_t> remap(scene.textures.size(), assets::no_index);
    std::vector<assets::Texture> textures;
    textures.reserve(used.size());
    for (const auto index : used) {
        remap[index] = static_cast<std::uint32_t>(textures.size());
        textures.push_back(std::move(scene.textures[index]));
    }
    scene.textures = std::move(textures);
    for (auto& material : scene.materials) {
        for (auto* slot : {&material.base_color_texture, &material.normal_texture,
                           &material.metallic_roughness_texture, &material.occlusion_texture,
                           &material.emissive_texture}) {
            if (slot->texture != assets::no_index) {
                slot->texture = remap[slot->texture];
            }
        }
#if AV_PRIVATE_VISUALS
#include <apps/import/map_extra_texture_remap.inc>
#endif

    }
}

#if AV_PRIVATE_VISUALS
#include <apps/import/map_door_conversion.inc>
#endif

void merge_extra_scene(assets::Scene& base, assets::Scene extra)
{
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

#if AV_PRIVATE_VISUALS
#include <apps/import/map_decal_conversion.inc>
#endif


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
        sources.push_back(file.source);
    }
#if AV_PRIVATE_VISUALS
#include <apps/import/map_visual_key.inc>
#endif

    sources.insert(sources.end(), dependencies.begin(), dependencies.end());
    auto hash = assets::hash_sources(sources);
#if AV_PRIVATE_VISUALS
#include <apps/import/map_visual_salt.inc>
#endif

    return hash;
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
#if AV_PRIVATE_VISUALS
#include <apps/import/map_visual_counts.inc>
#endif

    return counts;
}

assets::Pack Inputs::build(std::uint64_t source_key) const
{
    assets::Pack pack;
    pack.source_key = source_key;
    pack.blobs = generated;
    if (glb) {
        pack.scene = assets::load_glb(glb->path);
    }
    if (extra_glb) {
        merge_extra_scene(pack.scene, assets::load_glb(extra_glb->path));
    }
#if AV_PRIVATE_VISUALS
#include <apps/import/map_build_visual.inc>
#endif

    compact_textures(pack.scene);
    for (const auto& file : files) {
        if (std::ranges::any_of(generated, [&](const assets::PackedBlob& blob) {
                return blob.name == file.name;
            })) {
            continue;
        }
        auto bytes = assets::read_asset_bytes(file.source.path);
        if (!file.usage) {
            if (pvs_objects && file.name.ends_with(".pvs.json")) {
                // Keep the upstream merged batch bits and add a per-object bit and cell set.
                // The merged bake matches only 163 of 357 AimVal group names and merges single
                // instances into clusters, so 88.7 percent of map triangles never received bits;
                // its coarser masks still catch far geometry that the object bake misses. The
                // object bake is per source node, which is exactly what a group or instance is,
                // but it skips thin and see-through parts. Neither bake is complete, so each
                // group takes the union of both.
                const auto* pvs_bytes = reinterpret_cast<const char*>(bytes.data());
                auto pvs = json::parse(pvs_bytes, pvs_bytes + bytes.size());
                const auto bake = json::parse(gunzip(
                    assets::read_asset_bytes(pvs_objects->path)));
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
                for (std::size_t i = 0; matched && i < lists.size(); ++i) {
                    matched = lists.at(i).at(0).get<std::string>() == batches.at(i).get<std::string>() &&
                              lists.at(i).at(1).get<std::size_t>() +
                                      lists.at(i).at(2).get<std::size_t>() <= objects.size();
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
                std::map<std::string, std::vector<unsigned char>> merged;
                for (const auto& [key, text] : pvs.at("cells").items()) {
                    auto& cell = merged[key];
                    cell = decode_bits(text.get_ref<const std::string&>(), batch_bytes);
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
                    if (dilation.contains("radius") && dilation.at("radius").is_number_integer()) {
                        dilate = dilation.at("radius").get<int>();
                    }
                    if (dilation.contains("radiusY") && dilation.at("radiusY").is_number_integer()) {
                        dilate_y = dilation.at("radiusY").get<int>();
                    }
                }
                // The 384 px ID bake misses thin floor and roof edges that survive in the
                // client at full resolution. Keep two extra horizontal rings for those views.
                dilate += 2;
                const auto or_into = [](std::map<std::string, std::vector<unsigned char>>& out,
                                        const std::string& key,
                                        const std::vector<unsigned char>& bits) {
                    const auto found = out.find(key);
                    if (found == out.end()) {
                        return;
                    }
                    for (std::size_t byte = 0; byte < bits.size(); ++byte) {
                        found->second[byte] |= bits[byte];
                    }
                };
                for (const auto& [key, text] : bake.at("cells").items()) {
                    const auto object = decode_bits(text.get_ref<const std::string&>(),
                                                    (objects.size() + 7) / 8);
                    std::vector<unsigned char> bits(cell_bytes, 0);
                    for (std::size_t bit = 0; bit < objects.size(); ++bit) {
                        if (object[bit >> 3] & (1u << (bit & 7))) {
                            const auto at = batch_bits + canonical_index[bit];
                            bits[at >> 3] |= static_cast<unsigned char>(1u << (at & 7));
                        }
                    }
                    int cx = 0;
                    int cy = 0;
                    int cz = 0;
                    if (std::sscanf(key.c_str(), "%d,%d,%d", &cx, &cy, &cz) != 3) {
                        throw std::runtime_error(file.name + ": PVS cell key is not x,y,z: " + key);
                    }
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
        auto texture = file.source.name.ends_with(".ktx2")
            ? assets::decode_ktx2(bytes, *file.usage)
            : assets::decode_image(bytes, file.source.name, *file.usage);
        const auto& base = texture.mips.front();
        if (file.width && (base.width != file.width || base.height != file.height)) {
            throw std::runtime_error(file.source.name + ": atlas dimensions differ from metadata");
        }
        pack.images.push_back({file.name, std::move(texture)});
    }
    if (map_ao) {
        bake_map_ao(pack);
    }
    return pack;
}

Sources::Sources(const fs::path& repo) : repo_(repo), layers_(FileLayers::from_content(repo))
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
#if AV_PRIVATE_VISUALS
#include <apps/import/map_visual_sources.inc>
#endif

    for (const auto* suffix : {".collision.json", ".pvs.json"}) {
        append(inputs, require(prefix + suffix));
    }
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

#if AV_PRIVATE_VISUALS
#include <apps/import/map_lightmap_sources.inc>
#endif

    return inputs;
}

Inputs Sources::viewmodel(const std::string& id) const
{
    const std::string dir = "aim-viewmodel/";
    Inputs inputs;
    const auto manifest_source = require(dir + id + ".json");
    auto manifest = read_json(manifest_source.path);
    append(inputs, manifest_source);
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
            auto text = manifest.dump();
            inputs.generated.push_back(
                {dir + id + ".json",
                 std::vector<std::byte>(reinterpret_cast<const std::byte*>(text.data()),
                                        reinterpret_cast<const std::byte*>(text.data()) +
                                            text.size())});
        }
    }
    const std::string family(av::skin::shared_stem(id));
    auto bin = resolve(dir + id + ".bin");
    if (!bin && family != id) {
        bin = resolve(dir + family + ".bin");
    }
    append(inputs, bin ? std::move(*bin) : require(dir + id + ".bin"), dir + id + ".bin");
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
    return inputs;
}

Inputs Sources::skin3p(const std::string& id) const
{
    const std::string dir = "aim-skin3p/";
    Inputs inputs;
    append(inputs, require(dir + id + ".json"), "mesh.json");
    append(inputs, require(dir + id + ".bin"), "mesh.bin");

    std::set<std::string> refs;
    find_references(read_json(require(dir + id + ".json").path), refs);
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
        append(inputs, std::move(*source), ref, usage_for(ref));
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
        append(inputs, {name, file}, logical, usage);
    }
    return inputs;
}

}
