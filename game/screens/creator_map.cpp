#include "creator_map.hpp"
#include "map_turns.hpp"
#include "ui_map_palette.hpp"
#include "ui_map_cache.hpp"

#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/sim/collision.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <format>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <wincodec.h>
#include <wrl/client.h>

namespace aimval {

std::array<double, 4> creator_map_fit(double stage_width, double stage_height,
    double world_width, double world_depth)
{
    if (stage_width <= 0 || stage_height <= 0 || world_width <= 0 || world_depth <= 0) {
        return {0, 0, 0, 0};
    }
    // port: app/studio/studio.js:983-998, 1687-1694 @91eb5be.
    const double scale = std::min(stage_width / world_width, stage_height / world_depth) * 0.94;
    const double width = world_width * scale;
    const double height = world_depth * scale;
    return {(stage_width - width) / 2, (stage_height - height) / 2, width, height};
}

namespace {

namespace fs = std::filesystem;

fs::path creator_pack(const fs::path& data, std::string_view map_id)
{
    if (map_id.empty() || map_id.size() > 64 ||
        map_id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != map_id.npos) {
        return {};
    }
    for (auto dir = data.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        const auto pack = av::pack_root(dir) / "maps" / (std::string(map_id) + ".pack");
        std::error_code error;
        if (fs::is_regular_file(pack, error)) {
            return pack;
        }
        const auto direct = dir / "content" / "maps" / (std::string(map_id) + ".pack");
        if (fs::is_regular_file(direct, error)) {
            return direct;
        }
        if (dir == dir.root_path()) {
            break;
        }
    }
    return {};
}

#ifdef _WIN32
bool write_png(const fs::path& path, std::uint32_t width, std::uint32_t height,
    const std::vector<std::uint8_t>& bgra)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&factory)))) {
        return false;
    }
    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream))
        || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
        return false;
    }
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))
        || FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        return false;
    }
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> properties;
    if (FAILED(encoder->CreateNewFrame(&frame, &properties))
        || FAILED(frame->Initialize(properties.Get())) || FAILED(frame->SetSize(width, height))) {
        return false;
    }
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&format))
        || FAILED(frame->WritePixels(height, width * 4,
            static_cast<UINT>(bgra.size()), const_cast<BYTE*>(bgra.data())))) {
        return false;
    }
    return SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}
#else
bool write_png(const fs::path& path, std::uint32_t width, std::uint32_t height,
    std::vector<std::uint8_t> pixels)
{
    for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) std::swap(pixels[i], pixels[i + 2]);
    return av::write_png(path, static_cast<int>(width), static_cast<int>(height), pixels);
}
#endif

bool png_signature_ok(const fs::path& path)
{
    static constexpr std::array<std::uint8_t, 8> signature{
        {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a}};
    std::ifstream file(path, std::ios::binary);
    std::array<std::uint8_t, 8> read{};
    if (!file || !file.read(reinterpret_cast<char*>(read.data()), read.size())) {
        return false;
    }
    return read == signature;
}

// Regenerate the backdrop when the map pack is newer than the picture, or when
// the file is not a real PNG (older builds wrote BMP bytes under the .png name).
bool map_png_current(const fs::path& png, const fs::path& pack)
{
    std::error_code error;
    if (!fs::is_regular_file(png, error) || !png_signature_ok(png)) {
        return false;
    }
    const auto image_time = fs::last_write_time(png, error);
    if (error) {
        return false;
    }
    const auto pack_time = fs::last_write_time(pack, error);
    return !error && image_time >= pack_time;
}

// Composite the minimap over the editor paper and encode it as a real PNG for
// the RmlUi image loader. The source minimap has a transparent background.
bool write_map_png(const fs::path& path, const av::assets::Texture& texture, const Theme& theme)
{
    if (texture.format != av::assets::TextureFormat::rgba8 || texture.mips.empty()) {
        return false;
    }
    const auto& mip = texture.mips.front();
    if (mip.width == 0 || mip.height == 0
        || mip.bytes.size() < static_cast<std::size_t>(mip.width) * mip.height * 4) {
        return false;
    }
    const UiMapPalette palette{ui_map_rgb(theme.raised), ui_map_rgb(theme.text), ui_map_rgb(theme.accent)};
    const auto paper = ui_map_rgb(theme.ink);
    std::vector<std::uint8_t> bgra(static_cast<std::size_t>(mip.width) * mip.height * 4);
    for (std::size_t i = 0; i < bgra.size(); i += 4) {
        const auto color = ui_map_over_paper(
            {mip.bytes[i], mip.bytes[i + 1], mip.bytes[i + 2], mip.bytes[i + 3]}, palette, paper);
        bgra[i] = color[2];
        bgra[i + 1] = color[1];
        bgra[i + 2] = color[0];
        bgra[i + 3] = color[3];
    }
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    auto temp = path;
    temp += std::format(L".{}.{}.tmp", GetCurrentProcessId(), GetCurrentThreadId());
    fs::remove(temp, error);
    if (!write_png(temp, mip.width, mip.height, bgra)) {
        fs::remove(temp, error);
        return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(temp, error);
        return png_signature_ok(path);
    }
    return true;
}

} // namespace

std::filesystem::path creator_map_pack(const std::filesystem::path& data, std::string_view map_id)
{
    return creator_pack(data, map_id);
}

fs::path creator_folder()
{
    const auto appdata = _wgetenv(L"APPDATA");
    if (!appdata || !*appdata) {
        return fs::temp_directory_path() / "AimVal" / "creator";
    }
    return fs::path(appdata) / "AimVal" / "creator";
}

nlohmann::json export_creator_scenario(const av::FileLayers& layers, const av::sim::StudioDrill& drill)
{
    av::sim::StudioLevels levels;
    const auto items = drill.find("items");
    if (av::sim::walk_applies(drill) && items != drill.end() && items->is_array()
        && std::ranges::any_of(*items, [](const auto& item) {
            return item.is_object() && item.value("kind", std::string{}) == "bot"
                && item.value("move", std::string{}) == "hunter";
        })) {
        const auto map = drill.value("place", std::string{});
        if (map.size() <= 64 && map.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-")
                == map.npos) {
            const auto collision = layers.resolve(fs::path("aim-maps") / (map + ".collision.json"));
            if (collision) {
                try {
                    levels = av::sim::CollisionWorld::load_studio_levels(*collision);
                } catch (const std::exception& error) {
                    av::log(av::LogLevel::warning, std::string("Creator collision: ") + error.what());
                }
            }
        }
    }
    // Port: app/studio/studio.js:323-344, 909-915 @91eb5be. An unavailable map has no levels.
    return av::sim::export_scenario(drill, 1, {}, levels);
}

CreatorMap load_creator_map(const fs::path& data, std::string_view map_id, const Theme& theme)
{
    CreatorMap map;
    if (map_id.empty() || map_id == "range") {
        return map;
    }
    const auto pack_path = creator_pack(data, map_id);
    if (pack_path.empty()) {
        map.note = "Map pack missing; the outline needs content/maps.";
        return map;
    }
    av::assets::Pack pack;
    try {
        pack = av::assets::read_pack(pack_path);
    } catch (const std::exception& error) {
        map.note = error.what();
        return map;
    }
    for (auto& image : pack.images) {
        if (image.name.ends_with(".minimap.png")) {
            if (image.texture.format != av::assets::TextureFormat::rgba8 || image.texture.mips.empty()) {
                map.note = "Minimap texture is not RGBA8.";
                break;
            }
            auto& mip = image.texture.mips.front();
            if (mip.bytes.size() != std::size_t{mip.width} * mip.height * 4) {
                map.note = "Minimap texture has the wrong size.";
                break;
            }
            map.turns = menu_map_quarter_turns(map_id);
            turn_map_picture(mip, map.turns);
            const UiMapPalette palette{ui_map_rgb(theme.raised), ui_map_rgb(theme.text), ui_map_rgb(theme.accent)};
            const auto fingerprint = ui_map_cache_hash(mip.bytes, mip.width, mip.height, palette, ui_map_rgb(theme.ink));
            const auto name = std::format("creator-map-v3-{}-{:016x}.png", map_id, fingerprint);
            const auto png = ui_map_cache_dir() / name;
            if (!png_signature_ok(png) && !write_map_png(png, image.texture, theme)) {
                map.note = "Could not write the themed minimap.";
                break;
            }
            map.image = true;
            map.source = "/lobby-cache/" + name;
            map.image_width = mip.width;
            map.image_height = mip.height;
            break;
        }
    }
    for (const auto& blob : pack.blobs) {
        if (!blob.name.ends_with(".minimap.json")) {
            continue;
        }
        const std::string text(reinterpret_cast<const char*>(blob.bytes.data()),
            blob.bytes.size());
        const nlohmann::json json = nlohmann::json::parse(text, nullptr, false);
        if (json.is_discarded() || !json.contains("transform")) {
            break;
        }
        const auto& transform = json["transform"];
        map.scale_u = transform.value("scaleU", 1.0);
        map.offset_u = transform.value("offsetU", 0.0);
        map.scale_v = transform.value("scaleV", 1.0);
        map.offset_v = transform.value("offsetV", 0.0);
        break;
    }
    if (map.scale_u == 0.0 || map.scale_v == 0.0) {
        map.scale_u = map.scale_v = 1.0;
    }
    const double ax = (0.0 - map.offset_u) / map.scale_u;
    const double bx = (1.0 - map.offset_u) / map.scale_u;
    const double az = (0.0 - map.offset_v) / map.scale_v;
    const double bz = (1.0 - map.offset_v) / map.scale_v;
    map.x0 = std::min(ax, bx);
    map.x1 = std::max(ax, bx);
    map.z0 = std::min(az, bz);
    map.z1 = std::max(az, bz);
    return map;
}

std::string creator_map_image(const fs::path& data, std::string_view map_id, const Theme& theme)
{
    const auto map = load_creator_map(data, map_id, theme);
    return map.image ? map.source : std::string();
}

bool write_creator_map_png(const fs::path& path, const av::assets::Texture& texture, const Theme& theme)
{
    return write_map_png(path, texture, theme);
}

bool creator_map_png_current(const fs::path& png, const fs::path& pack)
{
    return map_png_current(png, pack);
}

} // namespace aimval
