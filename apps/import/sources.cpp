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

bool is_map_albedo_placeholder(const ImportFile& file)
{
    return file.usage == assets::ImageUsage::color && file.name.ends_with("/Albedo_DF.ktx2");
}

bool is_map_normal_placeholder(const ImportFile& file)
{
    return file.usage == assets::ImageUsage::normal && file.name.ends_with("/Normal_NM.ktx2");
}
using nlohmann::json;
using assets::ImageUsage;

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

std::string visual_image(const json& entry, const char* key)
{
    const auto name = assets::visual_image_name(entry, key);
    if (!is_image(name)) {
        throw std::runtime_error("Invalid map visual image name " + name);
    }
    return "aim-maps/" + name;
}

const json& visual_entries(const json& visual, const char* key)
{
    static const json empty = json::array();
    if (!visual.is_object()) {
        throw std::runtime_error("Map visual sidecar must be an object");
    }
    if (!visual.contains(key)) {
        return empty;
    }
    const auto& entries = visual.at(key);
    if (!entries.is_array() || !std::ranges::all_of(entries, &json::is_object)) {
        throw std::runtime_error(std::string("Map visual entries must be objects in ") + key);
    }
    return entries;
}

ImageUsage visual_usage(assets::TextureSlot assets::Material::* slot)
{
    if (slot == &assets::Material::normal_texture) {
        return ImageUsage::normal;
    }
    return slot == &assets::Material::metallic_roughness_texture ? ImageUsage::linear :
                                                                 ImageUsage::color;
}

void merge_visual(assets::Scene& scene, const json& sidecar,
                  const std::map<std::pair<std::string, ImageUsage>, std::uint32_t>& textures)
{
    std::set<std::string> names;
    for (auto visual : visual_entries(sidecar, "materials")) {
        const auto name = visual.at("name").get<std::string>();
        if (name.empty() || !names.insert(name).second) {
            throw std::runtime_error("Invalid or duplicate map visual material " + name);
        }
        bool matched = false;
        visual.erase("name");
        for (const auto& [key, slot] : assets::visual_slots) {
            if (visual.contains(key)) {
                visual[key] = textures.at({visual_image(visual, key), visual_usage(slot)});
            }
        }
        std::set<std::string> panned;
        for (const auto& pan : visual_entries(visual, "panner")) {
            const auto channel = pan.at("map").get<std::string>();
            if (std::ranges::find(assets::visual_channels, channel) ==
                    assets::visual_channels.end() || !panned.insert(channel).second) {
                throw std::runtime_error("Invalid or duplicate map panner channel " + channel);
            }
            (void)assets::visual_number(pan, "u", 0, -100, 100);
            (void)assets::visual_number(pan, "v", 0, -100, 100);
        }
        (void)assets::visual_number(visual, "emissiveGain", 1, 0, 1000);
        for (auto& material : scene.materials) {
            if (material.name != name) {
                continue;
            }
            (void)assets::visual_material(material, visual);
            auto extras = json::parse(material.extras, nullptr, false);
            if (!extras.is_object()) {
                extras = json::object();
            }
            extras["aimvalVisual"] = visual;
            material.extras = extras.dump();
            matched = true;
        }
        if (!matched) {
            throw std::runtime_error("Unknown map visual material " + name);
        }
    }
}

void apply_hires_textures(assets::Scene& scene, const json& manifest,
                          const std::map<std::string, std::uint32_t>& textures)
{
    if (!manifest.is_object() || !manifest.contains("materials") ||
        !manifest.at("materials").is_object()) {
        throw std::runtime_error("map hires manifest must hold a materials object");
    }
    for (const auto& [name, entry] : manifest.at("materials").items()) {
        if (!entry.is_object()) {
            throw std::runtime_error("map hires entry must be an object: " + name);
        }
        for (const auto* key : {"baseColor", "normal", "layerColor", "layerNormal", "overlayColor"}) {
            if (entry.contains(key) && !entry.at(key).is_string()) {
                throw std::runtime_error(std::string("map hires ") + key +
                                         " must be a string: " + name);
            }
        }
        // The source material's blend mode. The upstream GLB drops it for many glass, puddle and decal materials.
        const auto alpha_mode = entry.value("alphaMode", std::string{});
        if (!alpha_mode.empty() && alpha_mode != "MASK" && alpha_mode != "BLEND") {
            throw std::runtime_error("map hires alphaMode must be MASK or BLEND: " + name);
        }
        const float alpha_cutoff = entry.value("alphaCutoff", 0.5f);
        if (!std::isfinite(alpha_cutoff) || alpha_cutoff < 0 || alpha_cutoff > 1) {
            throw std::runtime_error("Invalid map hires alphaCutoff: " + name);
        }
        const bool use_alpha = entry.value("useLayerAlpha", false);
        const float power = entry.value("maskPower", 1.f);
        if (use_alpha && (!std::isfinite(power) || power <= 0)) {
            throw std::runtime_error("Invalid layer mask power: " + name);
        }
        for (auto& material : scene.materials) {
            if (material.name != name) {
                continue;
            }
            if (alpha_mode == "BLEND") {
                material.alpha_mode = assets::AlphaMode::blend;
            } else if (alpha_mode == "MASK" && material.alpha_mode != assets::AlphaMode::blend) {
                material.alpha_mode = assets::AlphaMode::mask;
                material.alpha_cutoff = alpha_cutoff;
            }
            if (use_alpha && name.ends_with("__VB") && !entry.contains("layerColor")) {
                auto extras = json::parse(material.extras, nullptr, false);
                if (!extras.is_object()) extras = json::object();
                extras["aimvalOverlayMaskPower"] = power;
                material.extras = extras.dump();
            }
            if (entry.contains("baseColor")) {
                const auto found = textures.find(entry.at("baseColor").get<std::string>());
                if (found == textures.end()) {
                    throw std::runtime_error("map hires base color is not an input: " +
                                             entry.at("baseColor").get<std::string>());
                }
                material.base_color_texture.texture = found->second;
            }
            if (entry.contains("baseTint") && entry.at("baseTint").is_array() &&
                entry.at("baseTint").size() >= 3) {
                material.base_color[0] = entry.at("baseTint")[0].get<float>();
                material.base_color[1] = entry.at("baseTint")[1].get<float>();
                material.base_color[2] = entry.at("baseTint")[2].get<float>();
            }
            if (entry.contains("normal")) {
                const auto found = textures.find(entry.at("normal").get<std::string>());
                if (found == textures.end()) {
                    throw std::runtime_error("map hires normal is not an input: " +
                                             entry.at("normal").get<std::string>());
                }
                auto slot = material.base_color_texture.texture == assets::no_index
                    ? assets::TextureSlot{} : material.base_color_texture;
                slot.texture = found->second;
                material.normal_texture = slot;
                material.normal_scale = entry.value("normalStrength", 1.f);
                if (!std::isfinite(material.normal_scale) || material.normal_scale < 0) {
                    throw std::runtime_error("Invalid map hires normalStrength: " + name);
                }
            }
            if (entry.contains("layerColor")) {
                const auto found = textures.find(entry.at("layerColor").get<std::string>());
                if (found == textures.end()) {
                    throw std::runtime_error("map hires layerColor is not an input: " +
                                             entry.at("layerColor").get<std::string>());
                }
                auto extras = json::parse(material.extras, nullptr, false);
                if (!extras.is_object()) {
                    extras = json::object();
                }
                json blend = json::object();
                blend["layerColor"] = found->second;
                if (entry.contains("layerNormal")) {
                    const auto nfound = textures.find(entry.at("layerNormal").get<std::string>());
                    if (nfound == textures.end()) {
                        throw std::runtime_error("map hires layerNormal is not an input: " +
                                                 entry.at("layerNormal").get<std::string>());
                    }
                    blend["layerNormal"] = nfound->second;
                }
                if (entry.contains("layerTint") && entry.at("layerTint").is_array() &&
                    entry.at("layerTint").size() >= 3) {
                    blend["layerTint"] = {entry.at("layerTint")[0].get<float>(),
                                          entry.at("layerTint")[1].get<float>(),
                                          entry.at("layerTint")[2].get<float>()};
                }
                blend["layerScale"] = entry.value("layerScale", 1.0f);
                if (entry.contains("worldTextureScale")) {
                    const float cm = entry.at("worldTextureScale").get<float>();
                    if (!std::isfinite(cm) || cm <= 0) {
                        throw std::runtime_error("Invalid world texture scale: " + name);
                    }
                    blend["worldTextureScale"] = cm;
                }
                const auto ch = entry.value("blendChannel", std::string{"r"});
                blend["channel"] = ch == "g" ? 1 : ch == "b" ? 2 : ch == "a" ? 3 : 0;
                blend["invert"] = entry.value("blendInvert", true);
                if (entry.value("paintBlend", false)) {
                    blend["paintBlend"] = true;
                    if (entry.value("flatBlendInvert", false)) blend["flatBlendInvert"] = true;
                    if (entry.contains("overlayColor")) {
                        const auto overlay = textures.find(entry.at("overlayColor").get<std::string>());
                        if (overlay == textures.end()) throw std::runtime_error("Unknown overlay: " + name);
                        blend["overlayColor"] = overlay->second;
                    }
                    for (auto key : {"vertexMix", "vertexBlend", "opacityB", "overlayA", "overlayB",
                                     "flatBlendPower", "flatBlendMask"}) {
                        if (entry.contains(key)) {
                            const float value = entry.at(key).get<float>();
                            if (!std::isfinite(value)) throw std::runtime_error("Invalid paint setting: " + name);
                            blend[key] = value;
                        }
                    }
                    blend["useLayerAlpha"] = use_alpha;
                } else if (use_alpha) {
                    blend["maskPower"] = power;
                }
                extras["aimvalBlend"] = std::move(blend);
                material.extras = extras.dump();
            }
            if (entry.contains("emissive")) {
                const auto& glow = entry.at("emissive");
                if (!glow.is_array() || glow.size() != 3) {
                    throw std::runtime_error("map hires emissive must hold three numbers: " + name);
                }
                for (int i = 0; i < 3; ++i) {
                    const float value = glow[i].get<float>();
                    if (!std::isfinite(value) || value < 0) {
                        throw std::runtime_error("Invalid map hires emissive: " + name);
                    }
                    material.emissive[i] = value;
                }
            }
            const float opacity_power = entry.value("opacityPower", 0.f);
            const bool unlit = entry.value("unlit", false);
            const bool emissive_from_alpha = entry.value("emissiveFromAlpha", false);
            if (!std::isfinite(opacity_power) || opacity_power < 0) {
                throw std::runtime_error("Invalid map hires opacityPower: " + name);
            }
            if (unlit || emissive_from_alpha || opacity_power > 0) {
                auto extras = json::parse(material.extras, nullptr, false);
                if (!extras.is_object()) {
                    extras = json::object();
                }
                if (unlit) extras["aimvalUnlit"] = true;
                if (emissive_from_alpha) extras["aimvalEmissiveFromAlpha"] = true;
                if (opacity_power > 0) extras["aimvalOpacityPower"] = opacity_power;
                material.extras = extras.dump();
            }
            if (entry.value("ignoreVertexColor", false)) {
                auto extras = json::parse(material.extras, nullptr, false);
                if (!extras.is_object()) {
                    extras = json::object();
                }
                extras["aimvalIgnoreVertexColor"] = true;
                material.extras = extras.dump();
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
        const auto extras = json::parse(material.extras, nullptr, false);
        if (extras.is_object() && extras.contains("aimvalVisual") &&
            extras.at("aimvalVisual").is_object()) {
            const auto& visual = extras.at("aimvalVisual");
            for (const auto& [key, slot] : assets::visual_slots) {
                (void)slot;
                if (visual.contains(key) && visual.at(key).is_number_unsigned()) {
                    used.insert(visual.at(key).get<std::uint32_t>());
                }
            }
        }
        if (extras.is_object() && extras.contains("aimvalBlend") &&
            extras.at("aimvalBlend").is_object()) {
            const auto& blend = extras.at("aimvalBlend");
            for (const auto* key : {"layerColor", "layerNormal", "overlayColor"}) {
                if (blend.contains(key) && blend.at(key).is_number_unsigned()) {
                    used.insert(blend.at(key).get<std::uint32_t>());
                }
            }
        }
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
        auto extras = json::parse(material.extras, nullptr, false);
        bool extras_changed = false;
        if (extras.is_object() && extras.contains("aimvalVisual") &&
            extras.at("aimvalVisual").is_object()) {
            auto& visual = extras.at("aimvalVisual");
            for (const auto& [key, slot] : assets::visual_slots) {
                (void)slot;
                if (visual.contains(key) && visual.at(key).is_number_unsigned()) {
                    const auto index = visual.at(key).get<std::uint32_t>();
                    if (index < remap.size() && remap[index] != assets::no_index) {
                        visual[key] = remap[index];
                    }
                }
            }
            extras_changed = true;
        }
        if (extras.is_object() && extras.contains("aimvalBlend") &&
            extras.at("aimvalBlend").is_object()) {
            auto& blend = extras.at("aimvalBlend");
            for (const auto* key : {"layerColor", "layerNormal", "overlayColor"}) {
                if (blend.contains(key) && blend.at(key).is_number_unsigned()) {
                    const auto index = blend.at(key).get<std::uint32_t>();
                    if (index < remap.size() && remap[index] != assets::no_index) {
                        blend[key] = remap[index];
                    }
                }
            }
            extras_changed = true;
        }
        if (extras_changed) {
            material.extras = extras.dump();
        }
    }
}

std::array<float, 16> door_matrix(const json& entry)
{
    std::array<float, 16> out{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (entry.contains("matrix")) {
        const auto m = entry.at("matrix").get<std::array<double, 12>>();
        // glb (gx, gy, gz) -> collision local cm (gx*100, gz*100, gy*100) -> world.
        out = {
            static_cast<float>(m[0] * 100), static_cast<float>(m[4] * 100), static_cast<float>(m[8] * 100), 0,
            static_cast<float>(m[2] * 100), static_cast<float>(m[6] * 100), static_cast<float>(m[10] * 100), 0,
            static_cast<float>(m[1] * 100), static_cast<float>(m[5] * 100), static_cast<float>(m[9] * 100), 0,
            static_cast<float>(m[3]), static_cast<float>(m[7]), static_cast<float>(m[11]), 1};
    } else {
        const auto center = entry.at("center").get<std::array<double, 3>>();
        const double yaw = entry.value("yaw", 0.0) * 3.14159265358979323846 / 180.0;
        const float s = static_cast<float>(std::sin(yaw));
        const float c = static_cast<float>(std::cos(yaw));
        out = {
            s, 0, -c, 0,
            0, 1, 0, 0,
            c, 0, s, 0,
            static_cast<float>(center[0]), static_cast<float>(center[1]),
            static_cast<float>(center[2]), 1};
    }
    return out;
}

std::array<float, 16> multiply_column_major(const std::array<float, 16>& a,
                                            const std::array<float, 16>& b)
{
    std::array<float, 16> out{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0;
            for (int k = 0; k < 4; ++k) sum += a[k * 4 + row] * b[col * 4 + k];
            out[col * 4 + row] = sum;
        }
    }
    return out;
}

void merge_door_models(assets::Scene& scene, const json& entries,
                       const std::vector<assets::SourceFile>& models)
{
    unsigned index = 0;
    for (const auto& entry : entries) {
        const auto model = entry.at("model").get<std::string>();
        const auto id = entry.at("id").get<std::string>();
        const auto found = std::ranges::find(models, "aim-maps/" + model, &assets::SourceFile::name);
        if (found == models.end()) continue;
        auto door = assets::load_glb(found->path);
        const auto textureBase = static_cast<std::uint32_t>(scene.textures.size());
        const auto materialBase = static_cast<std::uint32_t>(scene.materials.size());
        const auto meshBase = static_cast<std::uint32_t>(scene.meshes.size());
        for (auto& texture : door.textures) scene.textures.push_back(std::move(texture));
        for (auto& material : door.materials) {
            for (auto* slot : {&material.base_color_texture, &material.normal_texture,
                               &material.metallic_roughness_texture, &material.occlusion_texture,
                               &material.emissive_texture}) {
                if (slot->texture != assets::no_index) {
                    slot->texture += textureBase;
                }
            }
            scene.materials.push_back(std::move(material));
        }
        for (auto& mesh : door.meshes) {
            for (auto& primitive : mesh.primitives) {
                if (primitive.material != assets::no_index) {
                    primitive.material += materialBase;
                }
            }
            scene.meshes.push_back(std::move(mesh));
        }
        const auto placement = door_matrix(entry);
        for (std::size_t i = 0; i < door.nodes.size(); ++i) {
            const auto& node = door.nodes[i];
            if (node.mesh == assets::no_index) continue;
            assets::Node added;
            added.name = "AimValDoor:" + id + ":" + std::to_string(index++);
            added.mesh = node.mesh + meshBase;
            added.world = multiply_column_major(placement, node.world);
            added.local = added.world;
            scene.roots.push_back(static_cast<std::uint32_t>(scene.nodes.size()));
            scene.nodes.push_back(std::move(added));
        }
    }
}

void add_visual_floors(assets::Scene& scene, const json& sidecar)
{
    constexpr std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (const auto& floor : visual_entries(sidecar, "floors")) {
        const auto low = floor.at("min").get<std::array<float, 2>>();
        const auto high = floor.at("max").get<std::array<float, 2>>();
        const float height = floor.at("height");
        const auto name = floor.at("material").get<std::string>();
        const auto material = std::ranges::find(scene.materials, name, &assets::Material::name);
        if (!std::isfinite(height) || !std::ranges::all_of(low, [](float x) { return std::isfinite(x); }) ||
            !std::ranges::all_of(high, [](float x) { return std::isfinite(x); }) ||
            low[0] >= high[0] || low[1] >= high[1] || material == scene.materials.end()) {
            throw std::runtime_error("Invalid map visual floor using " + name);
        }
        assets::Primitive primitive;
        primitive.material = static_cast<std::uint32_t>(material - scene.materials.begin());
        primitive.indices = {0, 1, 2, 0, 2, 3};
        for (const auto& [x, z] : {low, std::array{low[0], high[1]}, high, std::array{high[0], low[1]}}) {
            primitive.vertices.push_back({{x, height, z}, {0, 1, 0}, {1, 0, 0, -1}, {x, z}});
        }
        const auto mesh = static_cast<std::uint32_t>(scene.meshes.size());
        const auto node = static_cast<std::uint32_t>(scene.nodes.size());
        auto id = "AimValFloor" + std::to_string(node);
        if (floor.contains("lightmapInstance")) {
            // Reuse a single baked sample from the adjoining floor for this unbaked patch.
            id += '#' + std::to_string(floor.at("lightmapInstance").get<unsigned>());
            for (auto& vertex : primitive.vertices) vertex.uv1 = {.5f, .5f};
        }
        scene.meshes.push_back({id, {std::move(primitive)}});
        scene.nodes.push_back({id, mesh, assets::no_index, identity, identity, {}});
        scene.roots.push_back(node);
    }
}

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

void add_projected_decals(assets::Scene& scene, const json& decal_doc,
                          const std::map<std::string, std::uint32_t>& textures)
{
    if (!decal_doc.is_object() || !decal_doc.contains("decals") ||
        !decal_doc.at("decals").is_array()) {
        return;
    }
    struct Vec3 { float x, y, z; };
    auto sub = [](Vec3 a, Vec3 b) -> Vec3 { return {a.x - b.x, a.y - b.y, a.z - b.z}; };
    auto add = [](Vec3 a, Vec3 b) -> Vec3 { return {a.x + b.x, a.y + b.y, a.z + b.z}; };
    auto mul = [](Vec3 a, float s) -> Vec3 { return {a.x * s, a.y * s, a.z * s}; };
    auto dot = [](Vec3 a, Vec3 b) -> float { return a.x * b.x + a.y * b.y + a.z * b.z; };
    auto cross = [](Vec3 a, Vec3 b) -> Vec3 {
        return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    };
    auto norm = [&](Vec3 a) -> Vec3 {
        const float len = std::sqrt(dot(a, a));
        return len > 1e-6f ? mul(a, 1.0f / len) : Vec3{0, 1, 0};
    };
    auto xform = [](const std::array<float, 16>& m, const std::array<float, 3>& p) -> Vec3 {
        return {m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12],
                m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13],
                m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14]};
    };
    auto clip_plane = [&](const std::vector<Vec3>& poly, Vec3 origin, Vec3 axis, float limit) {
        std::vector<Vec3> out;
        if (poly.empty()) {
            return out;
        }
        auto dist = [&](Vec3 p) { return limit - dot(sub(p, origin), axis); };
        Vec3 prev = poly.back();
        float dprev = dist(prev);
        for (const auto cur : poly) {
            const float dcur = dist(cur);
            if (dcur >= 0) {
                if (dprev < 0) {
                    const float t = dprev / (dprev - dcur);
                    out.push_back(add(prev, mul(sub(cur, prev), t)));
                }
                out.push_back(cur);
            } else if (dprev >= 0) {
                const float t = dprev / (dprev - dcur);
                out.push_back(add(prev, mul(sub(cur, prev), t)));
            }
            prev = cur;
            dprev = dcur;
        }
        return out;
    };

    // Collect world-space opaque triangles once.
    struct WorldTri { Vec3 a, b, c, n, lo, hi; };
    std::vector<WorldTri> tris;
    const auto base_node_count = scene.nodes.size();
    for (std::size_t ni = 0; ni < base_node_count; ++ni) {
        const auto& node = scene.nodes[ni];
        if (node.mesh >= scene.meshes.size()) {
            continue;
        }
        const auto& mesh = scene.meshes[node.mesh];
        for (const auto& prim : mesh.primitives) {
            if (prim.mode != 4 || prim.indices.size() < 3) {
                continue;
            }
            if (prim.material < scene.materials.size() &&
                scene.materials[prim.material].alpha_mode != assets::AlphaMode::opaque) {
                continue;
            }
            for (std::size_t i = 0; i + 2 < prim.indices.size(); i += 3) {
                const auto a = xform(node.world, prim.vertices[prim.indices[i]].position);
                const auto b = xform(node.world, prim.vertices[prim.indices[i + 1]].position);
                const auto c = xform(node.world, prim.vertices[prim.indices[i + 2]].position);
                const auto n = norm(cross(sub(b, a), sub(c, a)));
                const Vec3 lo{std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y}),
                              std::min({a.z, b.z, c.z})};
                const Vec3 hi{std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y}),
                              std::max({a.z, b.z, c.z})};
                tris.push_back({a, b, c, n, lo, hi});
            }
        }
    }

    constexpr std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (const auto& entry : decal_doc.at("decals")) {
        const auto name = entry.at("name").get<std::string>();
        const auto tex_name = entry.at("texture").get<std::string>();
        const auto found = textures.find(tex_name);
        if (found == textures.end()) {
            throw std::runtime_error("Map decal texture is not an input: " + tex_name);
        }
        auto read_v3 = [](const json& v) -> Vec3 {
            return {v.at(0).get<float>(), v.at(1).get<float>(), v.at(2).get<float>()};
        };
        const Vec3 center = read_v3(entry.at("center"));
        const Vec3 right = norm(read_v3(entry.at("right")));
        const Vec3 up = norm(read_v3(entry.at("up")));
        const Vec3 fwd = norm(read_v3(entry.at("forward")));
        const Vec3 ext = read_v3(entry.at("halfExtents"));
        const float radius = std::sqrt(ext.x * ext.x + ext.y * ext.y + ext.z * ext.z);

        assets::Material mat;
        mat.name = name.starts_with("Decal_") ? name : "Decal_" + name;
        mat.alpha_mode = assets::AlphaMode::blend;
        mat.double_sided = true;
        mat.base_color_texture.texture = found->second;
        if (entry.contains("tint") && entry.at("tint").is_array() &&
            entry.at("tint").size() >= 4) {
            for (int c = 0; c < 4; ++c) {
                mat.base_color[c] = entry.at("tint")[c].get<float>();
            }
        }
        const auto mat_idx = static_cast<std::uint32_t>(scene.materials.size());
        scene.materials.push_back(std::move(mat));

        assets::Primitive prim;
        prim.material = mat_idx;
        for (const auto& tri : tris) {
            if (tri.hi.x < center.x - radius || tri.lo.x > center.x + radius ||
                tri.hi.y < center.y - radius || tri.lo.y > center.y + radius ||
                tri.hi.z < center.z - radius || tri.lo.z > center.z + radius) {
                continue;
            }
            const float facing = dot(tri.n, mul(fwd, -1.0f));
            if (facing < 0.25f) {
                continue;
            }
            std::vector<Vec3> poly{tri.a, tri.b, tri.c};
            poly = clip_plane(poly, center, right, ext.x);
            poly = clip_plane(poly, center, mul(right, -1.0f), ext.x);
            poly = clip_plane(poly, center, up, ext.y);
            poly = clip_plane(poly, center, mul(up, -1.0f), ext.y);
            poly = clip_plane(poly, center, fwd, ext.z);
            poly = clip_plane(poly, center, mul(fwd, -1.0f), ext.z);
            if (poly.size() < 3) {
                continue;
            }
            const auto base_v = static_cast<std::uint32_t>(prim.vertices.size());
            for (const auto p : poly) {
                const Vec3 lifted = add(p, mul(tri.n, 0.003f));
                const Vec3 rel = sub(p, center);
                const float u = dot(rel, right) / (2.0f * std::max(ext.x, 1e-4f)) + 0.5f;
                const float v = 0.5f - dot(rel, up) / (2.0f * std::max(ext.y, 1e-4f));
                assets::Vertex vtx;
                vtx.position = {lifted.x, lifted.y, lifted.z};
                vtx.normal = {tri.n.x, tri.n.y, tri.n.z};
                vtx.tangent = {right.x, right.y, right.z, 1.0f};
                vtx.uv0 = {u, v};
                prim.vertices.push_back(vtx);
            }
            for (std::size_t k = 1; k + 1 < poly.size(); ++k) {
                prim.indices.push_back(base_v);
                prim.indices.push_back(base_v + static_cast<std::uint32_t>(k));
                prim.indices.push_back(base_v + static_cast<std::uint32_t>(k + 1));
            }
        }
        const auto mesh_idx = static_cast<std::uint32_t>(scene.meshes.size());
        const auto node_idx = static_cast<std::uint32_t>(scene.nodes.size());
        scene.meshes.push_back({name, {std::move(prim)}});
        scene.nodes.push_back({name, mesh_idx, assets::no_index, identity, identity, {}});
        scene.roots.push_back(node_idx);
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
        sources.push_back(file.source);
    }
    if (map_visual) {
        sources.push_back(*map_visual);
    }
    sources.insert(sources.end(), map_door_models.begin(), map_door_models.end());
    for (const auto& file : map_visual_textures) {
        sources.push_back(file.source);
    }
    if (map_hires) {
        sources.push_back(*map_hires);
    }
    for (const auto& file : map_hires_textures) {
        sources.push_back(file.source);
    }
    if (map_decals) {
        sources.push_back(*map_decals);
    }
    for (const auto& file : map_decal_textures) {
        sources.push_back(file.source);
    }
    sources.insert(sources.end(), dependencies.begin(), dependencies.end());
    auto hash = assets::hash_sources(sources);
    if (std::ranges::any_of(map_hires_textures, is_map_albedo_placeholder)) {
        hash ^= 0x5ba1d0f34079c28eULL;
    }
    if (std::ranges::any_of(map_hires_textures, is_map_normal_placeholder)) {
        hash ^= 0x914f640bfda53e23ULL;
    }
    if (map_ao) {
        hash ^= 0x9e3779b97f4a7c15ULL * static_cast<std::uint64_t>(map_ao_version);
    }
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
    if (map_visual) {
        const auto sidecar = read_json(map_visual->path);
        const auto floors = visual_entries(sidecar, "floors").size();
        counts.nodes += floors;
        counts.meshes += floors;
        counts.primitives += floors;
    }
    for (const auto& entry : map_doors) {
        const auto model = entry.at("model").get<std::string>();
        const auto found = std::ranges::find(map_door_models, "aim-maps/" + model,
                                             &assets::SourceFile::name);
        if (found == map_door_models.end()) continue;
        const auto door = assets::read_glb_counts(found->path);
        counts.meshes += door.meshes;
        counts.nodes += door.nodes;
        counts.primitives += door.primitives;
        counts.materials += door.materials;
    }
    if (map_decals) {
        const auto decal_doc = read_json(map_decals->path);
        if (decal_doc.is_object() && decal_doc.contains("decals") &&
            decal_doc.at("decals").is_array()) {
            const auto decals = decal_doc.at("decals").size();
            counts.nodes += decals;
            counts.meshes += decals;
            counts.primitives += decals;
            counts.materials += decals;
        }
    }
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
    if (map_hires) {
        std::map<std::string, std::uint32_t> textures;
        for (const auto& file : map_hires_textures) {
            if (!file.usage || !file.name.ends_with(".ktx2")) {
                throw std::runtime_error("map hires texture must be a KTX2 image: " + file.name);
            }
            textures.emplace(file.name, static_cast<std::uint32_t>(pack.scene.textures.size()));
            if (is_map_albedo_placeholder(file)) {
                // The authored tint supplies the color for layers using this debug swatch.
                pack.scene.textures.push_back({assets::TextureFormat::rgba8, true,
                                               {{1, 1, {255, 255, 255, 255}}}});
            } else if (is_map_normal_placeholder(file)) {
                pack.scene.textures.push_back({assets::TextureFormat::rgba8, false,
                                               {{1, 1, {128, 128, 255, 255}}}});
            } else {
                auto bytes = assets::read_asset_bytes(file.source.path);
                pack.scene.textures.push_back(assets::decode_ktx2(bytes, *file.usage));
            }
        }
        apply_hires_textures(pack.scene, read_json(map_hires->path), textures);
    }
    if (map_visual) {
        std::map<std::pair<std::string, ImageUsage>, std::uint32_t> textures;
        for (const auto& file : map_visual_textures) {
            auto bytes = assets::read_asset_bytes(file.source.path);
            textures.emplace(std::pair{file.name, *file.usage},
                             static_cast<std::uint32_t>(pack.scene.textures.size()));
            pack.scene.textures.push_back(file.name.ends_with(".ktx2")
                ? assets::decode_ktx2(bytes, *file.usage)
                : assets::decode_image(bytes, file.name, *file.usage));
        }
        const auto sidecar = read_json(map_visual->path);
        merge_visual(pack.scene, sidecar, textures);
        add_visual_floors(pack.scene, sidecar);
        merge_door_models(pack.scene, map_doors, map_door_models);
        for (const auto& emitter : assets::read_map_emitters(sidecar)) {
            if (!emitter.mesh.empty() &&
                std::ranges::count(pack.scene.meshes, emitter.mesh, &assets::Mesh::name) != 1) {
                throw std::runtime_error("Map VFX mesh must be unique: " + emitter.mesh);
            }
            for (const auto& layer : emitter.layers) {
                if (!layer.texture.empty() && std::ranges::none_of(files, [&](const auto& file) {
                        return file.name == "aim-maps/" + layer.texture && file.usage.has_value();
                    })) {
                    throw std::runtime_error("Missing map VFX image " + layer.texture);
                }
            }
        }
        pack.blobs.push_back({map_visual->name, assets::read_asset_bytes(map_visual->path)});
    }
    if (map_decals) {
        std::map<std::string, std::uint32_t> textures;
        for (const auto& file : map_decal_textures) {
            auto bytes = assets::read_asset_bytes(file.source.path);
            textures.emplace(file.name, static_cast<std::uint32_t>(pack.scene.textures.size()));
            pack.scene.textures.push_back(file.name.ends_with(".ktx2")
                ? assets::decode_ktx2(bytes, ImageUsage::color)
                : assets::decode_image(bytes, file.name, ImageUsage::color));
        }
        add_projected_decals(pack.scene, read_json(map_decals->path), textures);
    }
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
    if (auto manifest = resolve("aim-maps-hires/" + id + ".textures.json")) {
        inputs.map_hires = std::move(*manifest);
        const auto data = read_json(inputs.map_hires->path);
        if (!data.is_object() || !data.contains("materials") ||
            !data.at("materials").is_object()) {
            throw std::runtime_error("map hires manifest must hold a materials object: " + id);
        }
        for (const auto& [material, entry] : data.at("materials").items()) {
            (void)material;
            if (!entry.is_object()) {
                throw std::runtime_error("map hires entry must be an object in " + id);
            }
            for (const auto* key : {"baseColor", "normal", "layerColor", "layerNormal", "overlayColor"}) {
                if (!entry.contains(key)) {
                    continue;
                }
                if (!entry.at(key).is_string()) {
                    throw std::runtime_error(std::string("map hires ") + key +
                                             " must be a string in " + id);
                }
                const auto name = entry.at(key).get<std::string>();
                if (!name.starts_with("aim-maps-hires/")) {
                    throw std::runtime_error("map hires texture is outside its folder: " + name);
                }
                const auto usage = (key == std::string("normal") ||
                                    key == std::string("layerNormal"))
                    ? ImageUsage::normal : ImageUsage::color;
                if (std::ranges::none_of(inputs.map_hires_textures, [&](const auto& file) {
                        return file.name == name;
                    })) {
                    inputs.map_hires_textures.push_back({require(name), name, usage});
                }
            }
        }
    }
    if (auto decals = resolve(prefix + ".decals.json")) {
        inputs.map_decals = std::move(*decals);
        const auto data = read_json(inputs.map_decals->path);
        if (data.is_object() && data.contains("decals") && data.at("decals").is_array()) {
            for (const auto& entry : data.at("decals")) {
                if (!entry.is_object() || !entry.contains("texture")) {
                    continue;
                }
                const auto name = entry.at("texture").get<std::string>();
                if (std::ranges::none_of(inputs.map_decal_textures, [&](const auto& file) {
                        return file.name == name;
                    })) {
                    inputs.map_decal_textures.push_back({require(name), name, ImageUsage::color});
                }
            }
        }
    }
    inputs.map_visual = resolve(prefix + ".visual.json");
    std::set<std::pair<std::string, ImageUsage>> visual_textures;
    if (inputs.map_visual) {
        const auto sidecar = read_json(inputs.map_visual->path);
        if (sidecar.is_object() && sidecar.contains("doors")) {
            const auto& doors = sidecar.at("doors");
            if (!doors.is_array()) {
                throw std::runtime_error("Map visual doors must be an array");
            }
            inputs.map_doors = doors;
            for (const auto& entry : doors) {
                const auto model = "aim-maps/" + entry.at("model").get<std::string>();
                if (auto file = resolve(model)) {
                    inputs.map_door_models.push_back(std::move(*file));
                }
            }
        }
        for (const auto& material : visual_entries(sidecar, "materials")) {
            for (const auto& [key, slot] : assets::visual_slots) {
                if (material.contains(key)) {
                    visual_textures.emplace(visual_image(material, key), visual_usage(slot));
                }
            }
        }
        for (const auto& [name, usage] : visual_textures) {
            inputs.map_visual_textures.push_back({require(name), name, usage});
        }
        for (const auto& emitter : assets::read_map_emitters(sidecar)) {
            for (const auto& layer : emitter.layers) {
                if (!layer.texture.empty()) {
                    const auto name = dir + layer.texture;
                    if (!is_image(name)) {
                        throw std::runtime_error("Unsupported map VFX image " + name);
                    }
                    append(inputs, require(name), {}, ImageUsage::linear);
                }
            }
        }
    }
    for (const auto* suffix : {".collision.json", ".lightmaps.json", ".lights.json", ".pvs.json"}) {
        append(inputs, require(prefix + suffix));
    }
    // The object-level bake is folded into the packed pvs.json, so it is hashed but never
    // packed on its own.
    if (auto objects = resolve(prefix + ".pvsobj.json.gz")) {
        inputs.dependencies.push_back(*objects);
        inputs.pvs_objects = std::move(objects);
    }
    for (const auto* suffix : {".json", ".surfaces.json", ".ropes.json", ".minimap.json",
                               ".detail.json", ".vcolors.json", ".paint.json"}) {
        if (auto file = resolve(prefix + suffix)) {
            append(inputs, std::move(*file));
        }
    }

    const auto metadata = read_json(require(prefix + ".lightmaps.json").path);
    if (!metadata.is_null() && metadata.contains("atlases")) {
        const auto usage = metadata.value("encoding", "") == "packed-exponent-alpha-v1"
                         ? ImageUsage::packed_lightmap : ImageUsage::linear;
        for (const auto& atlas : metadata.at("atlases")) {
            for (const auto* band : {"irr", "sh"}) {
                const auto canonical = dir + atlas.at(band).get<std::string>();
                auto source = resolve(canonical);
                // Abyss metadata at f74986c names PNGs with alternate AVIF files.
                if (!source && atlas.contains("avif") && atlas["avif"].contains(band)) {
                    source = resolve(dir + atlas["avif"].at(band).get<std::string>());
                }
                if (!source) {
                    throw std::runtime_error("cannot resolve atlas " + canonical);
                }
                append(inputs, std::move(*source), canonical, usage,
                       atlas.at("w").get<std::uint32_t>(), atlas.at("h").get<std::uint32_t>());
            }
        }
    }

    for (const auto& name : names("aim-maps")) {
        if (name.starts_with(id + ".") && is_image(name) &&
            name.find(".lightmap.") == std::string::npos &&
            std::ranges::none_of(visual_textures, [&](const auto& entry) {
                return entry.first == dir + name;
            })) {
            append(inputs, require(dir + name), {}, usage_for(name));
        }
    }
    inputs.map_ao = true;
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
