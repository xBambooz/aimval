#include "lobby_art.hpp"
#include "map_turns.hpp"
#include "menu_theme.hpp"
#include "ui_map_palette.hpp"
#include "ui_map_cache.hpp"
#include "../../apps/client/minimap_site_label.hpp"

#include "av/assets/image.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <unordered_map>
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
namespace {

namespace fs = std::filesystem;

struct Rgba {
    std::uint8_t r{}, g{}, b{}, a{255};
};

struct Canvas {
    int w{};
    int h{};
    std::vector<std::uint8_t> rgba; // w * h * 4

    Canvas(int width, int height, Rgba fill = {11, 13, 17, 255})
        : w(width), h(height), rgba(static_cast<std::size_t>(width) * height * 4)
    {
        for (std::size_t i = 0; i < rgba.size(); i += 4) {
            rgba[i + 0] = fill.r;
            rgba[i + 1] = fill.g;
            rgba[i + 2] = fill.b;
            rgba[i + 3] = fill.a;
        }
    }

    void blend_px(int x, int y, Rgba src, float coverage = 1.f)
    {
        if (x < 0 || y < 0 || x >= w || y >= h || coverage <= 0.f || src.a == 0) {
            return;
        }
        const float sa = (src.a / 255.f) * std::clamp(coverage, 0.f, 1.f);
        auto* p = &rgba[(static_cast<std::size_t>(y) * w + x) * 4];
        const float da = p[3] / 255.f;
        const float out_a = sa + da * (1.f - sa);
        if (out_a <= 1e-5f) {
            p[0] = p[1] = p[2] = p[3] = 0;
            return;
        }
        const float inv = 1.f / out_a;
        p[0] = static_cast<std::uint8_t>(std::clamp((src.r * sa + p[0] * da * (1.f - sa)) * inv, 0.f, 255.f));
        p[1] = static_cast<std::uint8_t>(std::clamp((src.g * sa + p[1] * da * (1.f - sa)) * inv, 0.f, 255.f));
        p[2] = static_cast<std::uint8_t>(std::clamp((src.b * sa + p[2] * da * (1.f - sa)) * inv, 0.f, 255.f));
        p[3] = static_cast<std::uint8_t>(std::clamp(out_a * 255.f, 0.f, 255.f));
    }

    void fill_rect(float x0, float y0, float x1, float y1, Rgba c)
    {
        const int ix0 = std::max(0, static_cast<int>(std::floor(x0)));
        const int iy0 = std::max(0, static_cast<int>(std::floor(y0)));
        const int ix1 = std::min(w, static_cast<int>(std::ceil(x1)));
        const int iy1 = std::min(h, static_cast<int>(std::ceil(y1)));
        for (int y = iy0; y < iy1; ++y) {
            for (int x = ix0; x < ix1; ++x) {
                blend_px(x, y, c, 1.f);
            }
        }
    }

    void draw_line(float x0, float y0, float x1, float y1, float width, Rgba c)
    {
        const float half = std::max(0.5f, width * 0.5f);
        const int minx = std::max(0, static_cast<int>(std::floor(std::min(x0, x1) - half - 1.5f)));
        const int maxx = std::min(w - 1, static_cast<int>(std::ceil(std::max(x0, x1) + half + 1.5f)));
        const int miny = std::max(0, static_cast<int>(std::floor(std::min(y0, y1) - half - 1.5f)));
        const int maxy = std::min(h - 1, static_cast<int>(std::ceil(std::max(y0, y1) + half + 1.5f)));
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float len2 = dx * dx + dy * dy;
        for (int y = miny; y <= maxy; ++y) {
            for (int x = minx; x <= maxx; ++x) {
                const float px = x + 0.5f;
                const float py = y + 0.5f;
                const float t = len2 > 1e-6f ? std::clamp(((px - x0) * dx + (py - y0) * dy) / len2, 0.f, 1.f) : 0.f;
                const float cx = x0 + dx * t;
                const float cy = y0 + dy * t;
                const float dist = std::hypot(px - cx, py - cy);
                const float cov = std::clamp(half + 0.6f - dist, 0.f, 1.f);
                if (cov > 0.f) {
                    blend_px(x, y, c, cov);
                }
            }
        }
    }

    void fill_circle(float cx, float cy, float radius, Rgba c)
    {
        const int minx = std::max(0, static_cast<int>(std::floor(cx - radius - 1.5f)));
        const int maxx = std::min(w - 1, static_cast<int>(std::ceil(cx + radius + 1.5f)));
        const int miny = std::max(0, static_cast<int>(std::floor(cy - radius - 1.5f)));
        const int maxy = std::min(h - 1, static_cast<int>(std::ceil(cy + radius + 1.5f)));
        for (int y = miny; y <= maxy; ++y) {
            for (int x = minx; x <= maxx; ++x) {
                const float dist = std::hypot((x + 0.5f) - cx, (y + 0.5f) - cy);
                const float cov = std::clamp(radius + 0.55f - dist, 0.f, 1.f);
                if (cov > 0.f) {
                    blend_px(x, y, c, cov);
                }
            }
        }
    }

    void stroke_circle(float cx, float cy, float radius, float stroke_w, Rgba c)
    {
        const float half = stroke_w * 0.5f;
        const int minx = std::max(0, static_cast<int>(std::floor(cx - radius - half - 1.5f)));
        const int maxx = std::min(w - 1, static_cast<int>(std::ceil(cx + radius + half + 1.5f)));
        const int miny = std::max(0, static_cast<int>(std::floor(cy - radius - half - 1.5f)));
        const int maxy = std::min(h - 1, static_cast<int>(std::ceil(cy + radius + half + 1.5f)));
        for (int y = miny; y <= maxy; ++y) {
            for (int x = minx; x <= maxx; ++x) {
                const float d = std::abs(std::hypot((x + 0.5f) - cx, (y + 0.5f) - cy) - radius);
                const float cov = std::clamp(half + 0.55f - d, 0.f, 1.f);
                if (cov > 0.f) {
                    blend_px(x, y, c, cov);
                }
            }
        }
    }

    void fill_polygon(std::span<const std::array<float, 2>> poly, Rgba c)
    {
        if (poly.size() < 3) {
            return;
        }
        float minx = poly[0][0], maxx = poly[0][0], miny = poly[0][1], maxy = poly[0][1];
        for (const auto& pt : poly) {
            minx = std::min(minx, pt[0]);
            maxx = std::max(maxx, pt[0]);
            miny = std::min(miny, pt[1]);
            maxy = std::max(maxy, pt[1]);
        }
        const int ix0 = std::max(0, static_cast<int>(std::floor(minx - 1.f)));
        const int ix1 = std::min(w - 1, static_cast<int>(std::ceil(maxx + 1.f)));
        const int iy0 = std::max(0, static_cast<int>(std::floor(miny - 1.f)));
        const int iy1 = std::min(h - 1, static_cast<int>(std::ceil(maxy + 1.f)));
        const std::size_t n = poly.size();
        for (int y = iy0; y <= iy1; ++y) {
            const float py = y + 0.5f;
            for (int x = ix0; x <= ix1; ++x) {
                const float px = x + 0.5f;
                bool inside = false;
                for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
                    const float xi = poly[i][0], yi = poly[i][1];
                    const float xj = poly[j][0], yj = poly[j][1];
                    if (((yi > py) != (yj > py)) && (px < (xj - xi) * (py - yi) / (yj - yi) + xi)) {
                        inside = !inside;
                    }
                }
                if (inside) {
                    blend_px(x, y, c, 1.f);
                }
            }
        }
    }

    void stroke_polygon(std::span<const std::array<float, 2>> poly, float width, Rgba c, bool closed = true)
    {
        if (poly.size() < 2) {
            return;
        }
        for (std::size_t i = 0; i + 1 < poly.size(); ++i) {
            draw_line(poly[i][0], poly[i][1], poly[i + 1][0], poly[i + 1][1], width, c);
        }
        if (closed && poly.size() > 2) {
            draw_line(poly.back()[0], poly.back()[1], poly.front()[0], poly.front()[1], width, c);
        }
    }
};

std::uint64_t fnv1a_bytes(std::string_view sv, std::uint64_t h = 14695981039346656037ULL)
{
    for (unsigned char c : sv) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

template <class T>
std::uint64_t fnv1a_val(const T& v, std::uint64_t h)
{
    return fnv1a_bytes({reinterpret_cast<const char*>(&v), sizeof(T)}, h);
}

bool png_signature_ok(const fs::path& path)
{
    static constexpr std::array<std::uint8_t, 8> sig{{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a}};
    std::ifstream in(path, std::ios::binary);
    std::array<std::uint8_t, 8> buf{};
    return in && in.read(reinterpret_cast<char*>(buf.data()), buf.size()) && buf == sig;
}

bool write_rgba_png(const fs::path& path, int width, int height, const std::vector<std::uint8_t>& rgba)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    auto temp = path;
    temp += std::format(L".{}.{}.tmp", GetCurrentProcessId(), GetCurrentThreadId());

#ifdef _WIN32
    std::vector<std::uint8_t> bgra(rgba.size());
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        bgra[i + 0] = rgba[i + 2];
        bgra[i + 1] = rgba[i + 1];
        bgra[i + 2] = rgba[i + 0];
        bgra[i + 3] = rgba[i + 3];
    }

    using Microsoft::WRL::ComPtr;
    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_owned = SUCCEEDED(com_hr);

    bool ok = false;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> props;
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromFilename(temp.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
            SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame, &props)) &&
            SUCCEEDED(frame->Initialize(props.Get())) &&
            SUCCEEDED(frame->SetSize(static_cast<UINT>(width), static_cast<UINT>(height))) &&
            SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
            SUCCEEDED(frame->WritePixels(static_cast<UINT>(height), static_cast<UINT>(width * 4),
                                         static_cast<UINT>(bgra.size()), bgra.data())) &&
            SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit())) {
            ok = true;
        }
    }
    if (com_owned) {
        CoUninitialize();
    }
#else
    const bool ok = av::write_png(temp, width, height, rgba);
#endif
    if (ok) {
        fs::rename(temp, path, ec);
        if (!ec) return true;
    }
    fs::remove(temp, ec);
    return false;
}

} // namespace

bool crop_square_avatar_png(const fs::path& source, const fs::path& destination, int size)
{
    if (size <= 0 || !fs::is_regular_file(source)) return false;
#ifdef _WIN32
    using Microsoft::WRL::ComPtr;
    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_owned = SUCCEEDED(com_hr);
    std::vector<std::uint8_t> rgba;
    bool decoded = false;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICBitmapClipper> clipper;
        ComPtr<IWICFormatConverter> converter;
        ComPtr<IWICBitmapScaler> scaler;
        UINT width = 0, height = 0;
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(source.c_str(), nullptr, GENERIC_READ,
                                                         WICDecodeMetadataCacheOnLoad, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) &&
            SUCCEEDED(frame->GetSize(&width, &height)) && width > 0 && height > 0) {
            const UINT side = std::min(width, height);
            const WICRect crop{static_cast<INT>((width - side) / 2),
                               static_cast<INT>((height - side) / 2),
                               static_cast<INT>(side), static_cast<INT>(side)};
            if (SUCCEEDED(factory->CreateBitmapClipper(&clipper)) &&
                SUCCEEDED(clipper->Initialize(frame.Get(), &crop)) &&
                SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
                SUCCEEDED(converter->Initialize(clipper.Get(), GUID_WICPixelFormat32bppBGRA,
                                                WICBitmapDitherTypeNone, nullptr, 0.f,
                                                WICBitmapPaletteTypeCustom)) &&
                SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(converter.Get(), static_cast<UINT>(size),
                                             static_cast<UINT>(size),
                                             WICBitmapInterpolationModeFant))) {
                std::vector<std::uint8_t> bgra(static_cast<std::size_t>(size) * size * 4);
                if (SUCCEEDED(scaler->CopyPixels(nullptr, static_cast<UINT>(size * 4),
                                                 static_cast<UINT>(bgra.size()), bgra.data()))) {
                    rgba.resize(bgra.size());
                    for (std::size_t i = 0; i + 3 < bgra.size(); i += 4) {
                        rgba[i + 0] = bgra[i + 2];
                        rgba[i + 1] = bgra[i + 1];
                        rgba[i + 2] = bgra[i + 0];
                        rgba[i + 3] = bgra[i + 3];
                    }
                    decoded = true;
                }
            }
        }
        (void)format;
    }
    if (com_owned) CoUninitialize();
    return decoded && write_rgba_png(destination, size, size, rgba);
#else
    const auto rgba = av::read_square_image(source, size);
    return !rgba.empty() && write_rgba_png(destination, size, size, rgba);
#endif
}

std::string ensure_account_avatar_png(const fs::path& cache_dir, const fs::path& source,
                                      std::string_view key)
{
    std::string safe;
    for (const unsigned char c : key.empty() ? std::string_view("player") : key)
        safe.push_back(std::isalnum(c) || c == '-' || c == '_' ? static_cast<char>(c) : '_');
    std::uint64_t fingerprint = 0;
    std::error_code failure;
    if (!source.empty() && fs::is_regular_file(source, failure)) {
        const auto bytes = fs::file_size(source, failure);
        const auto clock = fs::last_write_time(source, failure).time_since_epoch().count();
        fingerprint = fnv1a_val(bytes, fnv1a_val(clock, 14695981039346656037ULL));
        if (!failure) {
            const std::string fname = std::format("avatar_{}_{:016x}.png", safe, fingerprint);
            const fs::path out = cache_dir / fname;
            if (png_signature_ok(out)) return "lobby-cache/" + fname;
            if (crop_square_avatar_png(source, out, 128)) return "lobby-cache/" + fname;
        }
    }
    const std::string fname = std::format("avatar_{}_default_v1.png", safe);
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) return "lobby-cache/" + fname;
    constexpr int S = 128;
    Canvas cv(S, S, {23, 27, 35, 255});
    const Rgba muted{154, 161, 174, 255};
    cv.fill_rect(0, S - 8, S, S, {255, 70, 85, 255});
    cv.fill_circle(S * 0.5f, S * 0.40f, S * 0.18f, muted);
    std::array<std::array<float, 2>, 8> shoulders{{
        {18.f, 108.f}, {24.f, 76.f}, {44.f, 60.f}, {64.f, 54.f},
        {84.f, 60.f}, {104.f, 76.f}, {110.f, 108.f}, {64.f, 120.f}}};
    cv.fill_polygon(shoulders, muted);
    (void)write_rgba_png(out, S, S, cv.rgba);
    return "lobby-cache/" + fname;
}

namespace {

// Match LayerFiles::resolve_path for loading-preview loose files. Do not open
// or duplicate a full map pack while its real load is in progress.
av::FileLayers loading_preview_layers(const fs::path& data)
{
    std::vector<fs::path> roots{data};
    if (const auto* content = _wgetenv(L"AIMVAL_CONTENT"); content && *content)
        roots.emplace_back(content);
    for (auto dir = data.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        const auto content = av::FileLayers::from_content(dir);
        roots.insert(roots.end(), content.roots().begin(), content.roots().end());
        roots.push_back(av::pack_root(dir));
        if (dir == dir.root_path()) break;
    }
    return av::FileLayers(std::move(roots));
}

std::optional<av::assets::Texture> load_image_from_layers(
    const av::FileLayers& layers, std::string_view rel_path)
{
    const auto resolved = layers.resolve(rel_path);
    if (!resolved) {
        return std::nullopt;
    }
    std::ifstream in(*resolved, std::ios::binary | std::ios::ate);
    if (!in) {
        return std::nullopt;
    }
    const auto end = in.tellg();
    if (end <= 0) return std::nullopt;
    const auto size = static_cast<std::size_t>(end);
    in.seekg(0);
    std::vector<std::byte> bytes(size);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        return std::nullopt;
    }
    try {
        return av::assets::decode_image(bytes, rel_path, av::assets::ImageUsage::color);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

Rgba sample_bilinear(const av::assets::TextureMip& mip, float u, float v)
{
    if (mip.width == 0 || mip.height == 0 || mip.bytes.empty()) {
        return {};
    }
    const float fx = std::clamp(u, 0.f, 1.f) * (mip.width - 1);
    const float fy = std::clamp(v, 0.f, 1.f) * (mip.height - 1);
    const int x0 = static_cast<int>(fx);
    const int y0 = static_cast<int>(fy);
    const int x1 = std::min<int>(static_cast<int>(mip.width) - 1, x0 + 1);
    const int y1 = std::min<int>(static_cast<int>(mip.height) - 1, y0 + 1);
    const float tx = fx - x0;
    const float ty = fy - y0;
    const auto px = [&](int x, int y, int c) -> float {
        return static_cast<float>(mip.bytes[(static_cast<std::size_t>(y) * mip.width + x) * 4 + c]);
    };
    auto lerp = [&](int c) -> std::uint8_t {
        const float top = px(x0, y0, c) * (1.f - tx) + px(x1, y0, c) * tx;
        const float bot = px(x0, y1, c) * (1.f - tx) + px(x1, y1, c) * tx;
        return static_cast<std::uint8_t>(std::clamp(top * (1.f - ty) + bot * ty, 0.f, 255.f));
    };
    return {lerp(0), lerp(1), lerp(2), lerp(3)};
}

std::string map_cover_rel(std::string_view map_id)
{
    if (map_id == "duel") return "local/loading/maps/duel.cover.webp";
    if (map_id == "aimrush1" || map_id == "aimrush2") return "local/loading/maps/aimrush.cover.webp";
    if (map_id == "fastreflex") return "local/loading/maps/fastaim.cover.webp";
    if (map_id == "range" || map_id == "create") return "local/loading/maps/mydrills.cover.webp";
    if (map_id == "all") return "local/loading/maps/triad.cover.webp";
    return std::format("aim-maps/{}.cover.webp", map_id);
}

std::string map_scene_rel(std::string_view map_id)
{
    static constexpr std::array<std::string_view, 10> big_maps{
        "ascent", "bonsai", "duality", "jam", "juliett", "pitt", "plummet", "port", "rook", "triad"
    };
    if (map_id == "all") return "local/loading/maps/triad.cover.webp";
    if (map_id == "create" || map_id == "range") return "local/loading/maps/mydrills.cover.webp";
    if (map_id == "duel") return "local/loading/maps/duel.cover.webp";
    if (map_id == "aimrush1" || map_id == "aimrush2") return "local/loading/maps/aimrush.cover.webp";
    if (map_id == "fastreflex") return "local/loading/maps/fastaim.cover.webp";
    if (std::ranges::find(big_maps, map_id) != big_maps.end()) {
        return std::format("local/loading/maps/{}.cover.webp", map_id);
    }
    return std::format("aim-maps/{}.cover.webp", map_id);
}

std::string safe_key(std::string_view sv)
{
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        if (std::isalnum(c) || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out;
}

void draw_cover_crop(Canvas& dst, const av::assets::TextureMip& src, float obj_y = 0.45f)
{
    const float src_asp = static_cast<float>(src.width) / std::max<std::uint32_t>(1, src.height);
    const float dst_asp = static_cast<float>(dst.w) / std::max(1, dst.h);
    float u0 = 0.f, u1 = 1.f, v0 = 0.f, v1 = 1.f;
    if (src_asp > dst_asp) {
        const float keep = dst_asp / src_asp;
        u0 = (1.f - keep) * 0.5f;
        u1 = u0 + keep;
    } else {
        const float keep = src_asp / dst_asp;
        v0 = (1.f - keep) * obj_y;
        v1 = v0 + keep;
    }
    for (int y = 0; y < dst.h; ++y) {
        const float v = v0 + (v1 - v0) * ((y + 0.5f) / dst.h);
        for (int x = 0; x < dst.w; ++x) {
            const float u = u0 + (u1 - u0) * ((x + 0.5f) / dst.w);
            const Rgba s = sample_bilinear(src, u, v);
            dst.blend_px(x, y, s, 1.f);
        }
    }
}

} // namespace

std::string picker_agent_name(std::string_view map_id)
{
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 12> agents{{
        {"ascent", "astra"}, {"bonsai", "jett"}, {"triad", "sage"}, {"plummet", "sova"},
        {"jam", "viper"}, {"infinity", "omen"}, {"rook", "chamber"}, {"duality", "raze"},
        {"juliett", "neon"}, {"pitt", "harbor"}, {"port", "killjoy"}, {"canyon", "breach"},
    }};
    for (const auto& [k, v] : agents) {
        if (k == map_id) return std::string(v);
    }
    return {};
}

std::string picker_scene_cache_name(std::string_view map_id, std::uint64_t input_hash)
{
    return std::format("scene_{}_{:016x}_v3.png", safe_key(map_id.empty() ? "all" : map_id), input_hash);
}

fs::path lobby_cache_dir()
{
    return ui_map_cache_dir();
}

std::string ensure_loading_minimap_png(std::string_view png, const Theme& theme, int turns)
{
    const auto& surface_theme = theme.name == "Light" ? themes.front() : theme;
    const UiMapPalette palette{ui_map_rgb(surface_theme.raised), ui_map_rgb(surface_theme.text),
        ui_map_rgb(theme.accent)};
    const auto hash = fnv1a_bytes(png, fnv1a_bytes(theme.accent,
        fnv1a_bytes(surface_theme.text, fnv1a_bytes(surface_theme.raised))));
    const auto name = std::format("loading-minimap-v3-{}-{:016x}.png", turns, hash);
    const auto path = lobby_cache_dir() / name;
    if (png_signature_ok(path)) return "lobby-cache/" + name;

    av::assets::Texture texture;
    try {
        texture = av::assets::decode_image(std::as_bytes(std::span(png)), "loading-minimap.png",
                                           av::assets::ImageUsage::color);
    } catch (const std::exception&) {
        return {};
    }
    if (texture.format != av::assets::TextureFormat::rgba8 || texture.mips.empty()) return {};
    auto& mip = texture.mips.front();
    if (mip.width == 0 || mip.height == 0 ||
        mip.bytes.size() != std::size_t{mip.width} * mip.height * 4) return {};
    turn_map_picture(mip, turns);
    for (std::size_t i = 0; i < mip.bytes.size(); i += 4) {
        const auto pixel = ui_map_pixel(
            {mip.bytes[i], mip.bytes[i + 1], mip.bytes[i + 2], mip.bytes[i + 3]}, palette);
        std::copy(pixel.begin(), pixel.end(), mip.bytes.begin() + i);
    }
    if (!write_rgba_png(path, int(mip.width), int(mip.height), mip.bytes) && !png_signature_ok(path)) return {};
    return "lobby-cache/" + name;
}

std::string ensure_loading_map_fallback_png(const fs::path& data, std::string_view map, const Theme& theme)
{
    if (map.empty() || map.size() > 64 ||
        map.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != map.npos) return {};
    const auto layers = loading_preview_layers(data);
    // Plain themed images need no world transform. Try installed source then Lab.
    for (const auto& rel : {"aim-maps/" + std::string(map) + ".minimap.png",
                            "ui/menu/maps/" + std::string(map) + "-minimap.png"}) {
        const auto source = layers.resolve(rel);
        if (!source) continue;
        std::ifstream in(*source, std::ios::binary | std::ios::ate);
        if (!in) continue;
        const auto size = in.tellg();
        if (size <= 0 || size > 32 * 1024 * 1024) continue;
        std::string png(static_cast<std::size_t>(size), '\0');
        in.seekg(0);
        if (!in.read(png.data(), static_cast<std::streamsize>(png.size()))) continue;
        const auto result = ensure_loading_minimap_png(png, theme,
            rel.starts_with("aim-maps/") ? menu_map_quarter_turns(map) : 0);
        if (!result.empty()) return result;
    }
    return {};
}

std::string ensure_drill_plan_png(
    const fs::path& cache_dir,
    const fs::path& data_root,
    const av::sim::DrillPlan& plan,
    std::string_view code,
    bool whole_map, const Theme& theme, bool loading_preview)
{
    std::uint64_t h = fnv1a_bytes(code);
    h = fnv1a_bytes(theme.name, h);
    h = fnv1a_val(whole_map, h);
    h = fnv1a_bytes(loading_preview ? "loading-marks-sites-v4" : "marks-themed-v3", h);
    const auto layers = loading_preview ? loading_preview_layers(data_root) : av::FileLayers::upward(data_root);
    h = fnv1a_bytes(theme.ink, h);
    h = fnv1a_bytes(theme.text, h);
    h = fnv1a_bytes(theme.raised, h);
    h = fnv1a_bytes(theme.accent, h);
    if (plan.map && !plan.map->empty()) {
        const auto layout = layers.resolve("aim-maps/" + *plan.map + ".minimap.json");
        const auto pixels = layers.resolve("aim-maps/" + *plan.map + ".minimap.png");
        // A loading preview must have a coherent image/layout pair; other menu
        // previews retain their existing arena fallback, keyed by available inputs.
        if (loading_preview && (!layout || !pixels || layout->parent_path() != pixels->parent_path())) return {};
        for (const auto& source : {layout, pixels}) {
            if (!source) { h = fnv1a_bytes("missing-map-input", h); continue; }
            const auto identity = source->u8string();
            h = fnv1a_bytes({reinterpret_cast<const char*>(identity.data()), identity.size()}, h);
            std::error_code ec;
            const auto time = fs::last_write_time(*source, ec);
            if (ec) {
                if (loading_preview) return {};
                continue;
            }
            h = fnv1a_val(time.time_since_epoch().count(), h);
            const auto bytes = fs::file_size(*source, ec);
            if (ec) {
                if (loading_preview) return {};
                continue;
            }
            h = fnv1a_val(bytes, h);
        }
    }
    if (plan.map) h = fnv1a_bytes(*plan.map, h);
    // Group boundaries matter. One patrol and two stationary points with
    // identical coordinates draw different previews.
    const auto hash_list = [&](const auto& items) {
        h = fnv1a_val(items.size(), h);
        for (const auto& item : items) h = fnv1a_val(item, h);
    };
    hash_list(plan.starts);
    hash_list(plan.boxes);
    hash_list(plan.floor);
    hash_list(plan.holes);
    h = fnv1a_val(plan.spots > plan.count, h);
    h = fnv1a_val(plan.bots.size(), h);
    for (const auto& bot : plan.bots) hash_list(bot);
    const std::string fname = std::format("plan_{}_{:016x}.png", safe_key(code), h);
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }

    const int W = loading_preview ? 768 : whole_map ? 1024 : 512;
    const int H = W;
    Canvas cv(W, H, {0, 0, 0, 0});
    const auto theme_color = [](std::string_view hex, std::uint8_t alpha = 255) {
        const auto value = std::strtoul(std::string(hex.substr(1)).c_str(), nullptr, 16);
        return Rgba{std::uint8_t(value >> 16), std::uint8_t(value >> 8), std::uint8_t(value), alpha};
    };
    // Light theme text is dark, but loading art always sits on a dark card.
    const bool light_loading = loading_preview && theme.name == "Light";
    const auto ink = theme_color(light_loading ? "#0e0d11" : theme.ink);
    const auto text = theme_color(light_loading ? "#f5f0f2" : theme.text);
    const auto surface = theme_color(light_loading ? "#201c23" : theme.raised);
    const auto accent = theme_color(theme.accent);
    const auto blend = [](Rgba from, Rgba to, float amount, std::uint8_t alpha) {
        const auto channel = [amount](int low, int high) { return std::uint8_t(std::lround(low + (high - low) * amount)); };
        return Rgba{channel(from.r, to.r), channel(from.g, to.g), channel(from.b, to.b), alpha};
    };
    const UiMapPalette map_palette{{surface.r, surface.g, surface.b},
        {text.r, text.g, text.b}, {accent.r, accent.g, accent.b}};

    struct MinimapMeta {
        bool valid = false;
        double scaleU = 0.007, scaleV = 0.007, offsetU = 0.5, offsetV = 0.5;
        float mmW = 1000.f, mmH = 1000.f;
        std::optional<av::assets::Texture> tex;
        struct Site { char letter; double x, z; };
        std::vector<Site> sites;
    } mm;

    if (plan.map && !plan.map->empty()) {
        if (const auto jpath = layers.resolve(std::format("aim-maps/{}.minimap.json", *plan.map))) {
            try {
                const auto j = av::read_json(*jpath);
                if (j.contains("transform")) {
                    const auto& t = j.at("transform");
                    if (loading_preview && (!t.contains("scaleU") || !t["scaleU"].is_number() ||
                        !t.contains("scaleV") || !t["scaleV"].is_number() ||
                        !t.contains("offsetU") || !t["offsetU"].is_number() ||
                        !t.contains("offsetV") || !t["offsetV"].is_number())) return {};
                    mm.scaleU = t.value("scaleU", 0.007);
                    mm.scaleV = t.value("scaleV", 0.007);
                    mm.offsetU = t.value("offsetU", 0.5);
                    mm.offsetV = t.value("offsetV", 0.5);
                    if (loading_preview && (!std::isfinite(mm.scaleU) || !std::isfinite(mm.scaleV) ||
                        !std::isfinite(mm.offsetU) || !std::isfinite(mm.offsetV) ||
                        mm.scaleU == 0 || mm.scaleV == 0)) return {};
                    if (loading_preview) {
                        if (const auto calls = j.find("callouts"); calls != j.end() && calls->is_array()) {
                            for (const auto& call : *calls) {
                                if (!call.is_object() || !call.contains("id") || !call["id"].is_string() ||
                                    !call.contains("name") || !call["name"].is_string() || call["name"].get_ref<const std::string&>().empty() ||
                                    !call.contains("x") || !call["x"].is_number() ||
                                    !call.contains("z") || !call["z"].is_number()) continue;
                                const char letter = minimap_site_letter(call["id"].get_ref<const std::string&>());
                                const double x = call["x"].get<double>(), z = call["z"].get<double>();
                                if (letter && std::isfinite(x) && std::isfinite(z)) mm.sites.push_back({letter, x, z});
                            }
                        }
                    }
                    mm.tex = load_image_from_layers(layers, std::format("aim-maps/{}.minimap.png", *plan.map));
                    if (mm.tex && mm.tex->format == av::assets::TextureFormat::rgba8 &&
                        !mm.tex->mips.empty() && mm.tex->mips.front().width > 0 && mm.tex->mips.front().height > 0) {
                        const auto& mip = mm.tex->mips.front();
                        if (mip.bytes.size() != std::size_t{mip.width} * mip.height * 4) return {};
                        mm.mmH = 1000.f * static_cast<float>(mip.height) / static_cast<float>(mip.width);
                        mm.valid = true;
                    }
                }
            } catch (const std::exception&) {
                mm.valid = false;
            }
        }
    }

    // A real map preview without verified world-to-image projection cannot
    // truthfully draw bot positions or site letters. Keep the plain fallback.
    if (loading_preview && plan.map && !plan.map->empty() && !mm.valid) return {};
    const float per = mm.valid ? static_cast<float>(std::abs(mm.scaleU) * mm.mmW) : 10.f;
    const int turns = mm.valid ? menu_map_quarter_turns(*plan.map) : 0;
    if (mm.valid) {
        turn_map_picture(mm.tex->mips.front(), turns);
        if (turns % 2) std::swap(mm.mmW, mm.mmH);
    }
    // World to picture pixels, turned so the attacker spawn is at the bottom.
    const auto at = [&](double wx, double wz) -> std::array<float, 2> {
        if (!mm.valid) return {static_cast<float>(wx * 10.0), static_cast<float>(wz * 10.0)};
        const auto [u, v] = turn_map_point(wx * mm.scaleU + mm.offsetU, wz * mm.scaleV + mm.offsetV, turns);
        return {static_cast<float>(u * mm.mmW), static_cast<float>(v * mm.mmH)};
    };
    const float turn_angle = static_cast<float>(turns) * std::numbers::pi_v<float> * .5f;

    float x0 = std::numeric_limits<float>::infinity();
    float x1 = -std::numeric_limits<float>::infinity();
    float y0 = std::numeric_limits<float>::infinity();
    float y1 = -std::numeric_limits<float>::infinity();
    auto expand = [&](std::array<float, 2> point) {
        const auto [px, py] = point;
        x0 = std::min(x0, px);
        x1 = std::max(x1, px);
        y0 = std::min(y0, py);
        y1 = std::max(y1, py);
    };
    for (const auto& bot : plan.bots) {
        for (const auto& pt : bot) expand(at(pt[0], pt[1]));
    }
    for (const auto& s : plan.starts) expand(at(s.x, s.z));
    if (!mm.valid) for (const auto& f : plan.floor) expand(at(f[0], f[1]));
    if (!mm.valid) for (const auto& b : plan.boxes) {
        expand(at(b.x - b.w * 0.5, b.z - b.d * 0.5));
        expand(at(b.x + b.w * 0.5, b.z + b.d * 0.5));
    }

    const bool whole = mm.valid && (whole_map || plan.bots.empty());
    if (whole) {
        x0 = 0.f;
        y0 = 0.f;
        x1 = mm.mmW;
        y1 = mm.mmH;
    }
    if (x1 >= x0) {
        const float pad = mm.valid ? 0.f : 3.f * per;
        const float extent = std::max(x1 - x0, y1 - y0) + pad * 2.f;
        const float w = !mm.valid ? std::max(extent, 20.f * per)
            : whole ? extent : std::min(1000.f, std::max(300.f, extent) * 1.25f);
        float L = (x0 + x1) * 0.5f - w * 0.5f;
        float T = (y0 + y1) * 0.5f - w * 0.5f;
        if (mm.valid && !whole) {
            L = std::clamp(L, 0.f, std::max(0.f, mm.mmW - w));
            T = std::clamp(T, 0.f, std::max(0.f, mm.mmH - w));
        }
        const float scale = static_cast<float>(W) / w;

        auto to_sx = [&](float vx) -> float { return (vx - L) * scale; };
        auto to_sy = [&](float vy) -> float { return (vy - T) * scale; };
        const auto on_canvas = [&](double wx, double wz) -> std::array<float, 2> {
            const auto [px, py] = at(wx, wz);
            return {to_sx(px), to_sy(py)};
        };

        if (mm.valid && mm.tex) {
            const auto& mip = mm.tex->mips.front();
            for (int py = 0; py < H; ++py) {
                const float vy = T + ((py + 0.5f) / scale);
                const float v_uv = vy / mm.mmH;
                if (v_uv < 0.f || v_uv > 1.f) continue;
                for (int px = 0; px < W; ++px) {
                    const float vx = L + ((px + 0.5f) / scale);
                    const float u_uv = vx / mm.mmW;
                    if (u_uv < 0.f || u_uv > 1.f) continue;
                    const Rgba s = sample_bilinear(mip, u_uv, v_uv);
                    if (s.a == 0) continue;
                    const auto pixel = ui_map_pixel({s.r, s.g, s.b, s.a}, map_palette);
                    cv.blend_px(px, py, {pixel[0], pixel[1], pixel[2], pixel[3]});
                }
            }
        }

        // Port: arena-plan-v1 colors from app/match-lobby.js:660
        const Rgba kFloor = blend(surface, text, .09f, 255);
        const Rgba kWall = blend(surface, text, .27f, 255);
        const Rgba kThin = blend(surface, text, .17f, 255);
        const Rgba kVoid = ink;
        const float thick_px = 4.5f;
        const float thin_px = 1.8f;

        if (plan.floor.size() > 2 && (!mm.valid || whole_map)) {
            std::vector<std::array<float, 2>> poly;
            poly.reserve(plan.floor.size());
            for (const auto& pt : plan.floor) {
                poly.push_back(on_canvas(pt[0], pt[1]));
            }
            cv.fill_polygon(poly, kFloor);
            cv.stroke_polygon(poly, thick_px, kWall, true);
        }

        if (!mm.valid || whole_map) for (std::size_t i = 0; i < plan.holes.size(); ++i) {
            const auto& r = plan.holes[i];
            const std::array<std::array<float, 2>, 4> rect{{
                on_canvas(r[0], r[1]), on_canvas(r[2], r[1]), on_canvas(r[2], r[3]), on_canvas(r[0], r[3])
            }};
            cv.fill_polygon(rect, (i % 2) ? kFloor : kVoid);
            cv.stroke_polygon(rect, thick_px, kWall, true);
        }

        if (!mm.valid || whole_map) for (const auto& b : plan.boxes) {
            const bool line = std::min(b.w, b.d) < 0.7;
            const bool solid = !line && std::max(b.w, b.d) >= 8.0;
            const auto [cx, cy] = on_canvas(b.x, b.z);
            const float hw = static_cast<float>(b.w * per * scale * 0.5);
            const float hh = static_cast<float>(b.d * per * scale * 0.5);
            const float ang = static_cast<float>(-b.yaw) + turn_angle;
            const float c = std::cos(ang), s = std::sin(ang);
            auto rot = [&](float lx, float ly) -> std::array<float, 2> {
                return {cx + lx * c - ly * s, cy + lx * s + ly * c};
            };
            const std::array<std::array<float, 2>, 4> rect{{
                rot(-hw, -hh), rot(hw, -hh), rot(hw, hh), rot(-hw, hh)
            }};
            cv.fill_polygon(rect, line ? kWall : (solid ? kVoid : kFloor));
            cv.stroke_polygon(rect, solid ? thick_px : thin_px, (line || solid) ? kWall : kThin, true);
        }

        // Site labels use the identical callout-ID convention and world/UV
        // transform as HUD. Draw in composited plan pixels to stay aligned at
        // every responsive UI aspect ratio. Never derive labels from a guessed site.
        if (loading_preview && mm.valid) for (const auto& site : mm.sites) {
            const auto [cx, cy] = on_canvas(site.x, site.z);
            if (!std::isfinite(cx) || !std::isfinite(cy) || cx < 0 || cy < 0 || cx >= W || cy >= H) continue;
            const float gh = W * .046f, gw = gh * .65f;
            const auto line = [&](float ax, float ay, float bx, float by) {
                const float x0 = cx + ax * gw, y0 = cy + ay * gh;
                const float x1 = cx + bx * gw, y1 = cy + by * gh;
                cv.draw_line(x0, y0, x1, y1, gh * .18f, ink);
                cv.draw_line(x0, y0, x1, y1, gh * .10f, text);
            };
            if (site.letter == 'A') {
                line(-.5f,.5f,0,-.5f); line(0,-.5f,.5f,.5f); line(-.31f,.12f,.31f,.12f);
            } else if (site.letter == 'B') {
                line(-.46f,-.5f,-.46f,.5f); line(-.46f,-.5f,.19f,-.5f);
                line(.19f,-.5f,.46f,-.34f); line(.46f,-.34f,.46f,-.15f);
                line(.46f,-.15f,.19f,0); line(.19f,0,-.46f,0);
                line(.19f,0,.46f,.15f); line(.46f,.15f,.46f,.34f);
                line(.46f,.34f,.19f,.5f); line(.19f,.5f,-.46f,.5f);
            } else if (site.letter == 'C') {
                line(.46f,-.34f,.17f,-.5f); line(.17f,-.5f,-.22f,-.5f);
                line(-.22f,-.5f,-.46f,-.29f); line(-.46f,-.29f,-.46f,.29f);
                line(-.46f,.29f,-.22f,.5f); line(-.22f,.5f,.17f,.5f);
                line(.17f,.5f,.46f,.34f);
            }
        }

        // Marks follow the UI Lab's drillMap: hundredths of the picture, smaller on the stage map.
        const float unit = W / 100.f * (whole_map ? .42f : 1.f);
        const Rgba path_col{accent.r, accent.g, accent.b, 153};
        for (const auto& bot : plan.bots) {
            for (std::size_t i = 0; i + 1 < bot.size(); ++i) {
                const auto from = on_canvas(bot[i][0], bot[i][1]);
                const auto to = on_canvas(bot[i + 1][0], bot[i + 1][1]);
                cv.draw_line(from[0], from[1], to[0], to[1], unit, path_col);
            }
        }
        for (const auto& bot : plan.bots) {
            if (bot.empty()) continue;
            const auto [bx, by] = on_canvas(bot[0][0], bot[0][1]);
            cv.fill_circle(bx, by, 2.65f * unit, ink);
            cv.fill_circle(bx, by, 1.95f * unit, accent);
        }
        for (const auto& st : plan.starts) {
            const auto [sx, sy] = on_canvas(st.x, st.z);
            const float ang = static_cast<float>(-st.yaw) + turn_angle;
            const float c = std::cos(ang), s = std::sin(ang);
            const auto rot = [&](float lx, float ly) -> std::array<float, 2> {
                return {sx + (lx * c - ly * s) * unit, sy + (lx * s + ly * c) * unit};
            };
            const std::array<std::array<float, 2>, 4> chevron{{
                rot(0.f, -5.f), rot(3.6f, 3.5f), rot(0.f, 1.6f), rot(-3.6f, 3.5f)
            }};
            cv.fill_polygon(chevron, text);
            cv.stroke_polygon(chevron, .7f * unit, ink);
        }
    }

    if (!whole_map) {
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            const float edge = std::min(1.f, (W - x - .5f) / (W * .10f)) * std::min(1.f, (H - y - .5f) / (H * .08f));
            auto& alpha = cv.rgba[(static_cast<std::size_t>(y) * W + x) * 4 + 3];
            alpha = static_cast<std::uint8_t>(std::lround(alpha * edge));
        }
    }

    if (!write_rgba_png(out, W, H, cv.rgba) && !png_signature_ok(out)) return {};
    return "lobby-cache/" + fname;
}

std::string ensure_stats_chart_png(
    const fs::path& cache_dir,
    std::string_view code,
    const std::vector<av::sim::DrillHistory::RunSummary>& runs,
    bool timed,
    double best_value)
{
    constexpr int scale = 2;
    constexpr int W = 520 * scale;
    constexpr int H = 320 * scale;
    std::uint64_t h = fnv1a_bytes(code);
    h = fnv1a_val(timed, h);
    h = fnv1a_val(best_value, h);
    for (const auto& r : runs) {
        h = fnv1a_val(r.id, h);
        h = fnv1a_val(r.score, h);
        h = fnv1a_val(r.time, h);
    }
    const std::string fname = std::format("chart_{}_{:016x}.png", safe_key(code), h);
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }

    Canvas cv(W, H, {0x0c, 0x0f, 0x14, 255});
    if (!runs.empty()) {
        constexpr float L = 12.f * scale;
        constexpr float R = static_cast<float>(W) - 12.f * scale;
        constexpr float top = 44.f * scale;
        constexpr float low = 262.f * scale;
        auto val_of = [&](const av::sim::DrillHistory::RunSummary& r) {
            return timed ? r.time : r.score;
        };
        double vmax = best_value;
        double vmin = timed ? best_value : 0.0;
        for (const auto& r : runs) {
            const double v = val_of(r);
            vmax = std::max(vmax, v);
            if (timed) vmin = std::min(vmin, v);
        }
        const double span = (vmax - vmin) != 0.0 ? (vmax - vmin) : 1.0;
        auto X = [&](std::size_t i) -> float {
            if (runs.size() <= 1) return W * 0.5f;
            return L + static_cast<float>(i) * (R - L) / static_cast<float>(runs.size() - 1);
        };
        auto Y = [&](double v) -> float {
            const float norm = static_cast<float>((v - vmin) / span);
            return timed ? (top + norm * (low - top)) : (low - norm * (low - top));
        };

        const float by = Y(best_value);
        constexpr Rgba kDash{0x3a, 0x40, 0x4b, 255};
        for (float x = 0.f; x < W; x += 14.f) {
            cv.draw_line(x, by, std::min(static_cast<float>(W), x + 5.f), by, 2.f, kDash);
        }
        if (runs.size() > 1) {
            constexpr Rgba kLine{0xec, 0xee, 0xf1, 255};
            for (std::size_t i = 0; i + 1 < runs.size(); ++i) {
                cv.draw_line(X(i), Y(val_of(runs[i])), X(i + 1), Y(val_of(runs[i + 1])), 4.f, kLine);
            }
        }
        const float r_dot = runs.size() > 12 ? 8.f : 10.f;
        for (std::size_t i = 0; i < runs.size(); ++i) {
            const double v = val_of(runs[i]);
            const bool is_best = std::abs(v - best_value) < 1e-6;
            const float px = X(i);
            const float py = Y(v);
            if (is_best) {
                cv.fill_circle(px, py, r_dot + 1.f, {0xff, 0x46, 0x55, 255});
            } else {
                cv.fill_circle(px, py, r_dot, {0x0c, 0x0f, 0x14, 255});
                cv.stroke_circle(px, py, r_dot, 4.f, {0xec, 0xee, 0xf1, 255});
            }
        }
    }

    (void)write_rgba_png(out, W, H, cv.rgba);
    return "lobby-cache/" + fname;
}

std::string ensure_banner_png(
    const fs::path& cache_dir,
    const fs::path& data_root,
    std::string_view map_id)
{
    const std::string key = safe_key(map_id.empty() ? "all" : map_id);
    const std::string fname = std::format("banner_{}_v1.png", key);
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }

    constexpr int W = 480;
    constexpr int H = 168;
    Canvas cv(W, H, {0x12, 0x16, 0x1d, 255});
    const auto layers = av::FileLayers::upward(data_root);
    if (const auto tex = load_image_from_layers(layers, map_cover_rel(map_id.empty() ? "all" : map_id))) {
        if (!tex->mips.empty()) {
            draw_cover_crop(cv, tex->mips.front(), map_id == "duel" ? 0.15f : 0.45f);
        }
    }
    // Left-to-right dark gradient fade + diagonal bottom 34px chamfer + 4px accent line.
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float tx = static_cast<float>(x) / W;
            const float dark = 0.92f - tx * 0.56f;
            auto* p = &cv.rgba[(static_cast<std::size_t>(y) * W + x) * 4];
            p[0] = static_cast<std::uint8_t>(p[0] * (1.f - dark) + 9 * dark);
            p[1] = static_cast<std::uint8_t>(p[1] * (1.f - dark) + 11 * dark);
            p[2] = static_cast<std::uint8_t>(p[2] * (1.f - dark) + 15 * dark);

            const float edge_y = static_cast<float>(H) - (36.f * tx);
            if (static_cast<float>(y) > edge_y) {
                p[3] = 0;
            } else if (static_cast<float>(y) >= edge_y - 4.5f) {
                p[0] = 0xff;
                p[1] = 0x46;
                p[2] = 0x55;
                p[3] = 255;
            }
        }
    }

    (void)write_rgba_png(out, W, H, cv.rgba);
    return "lobby-cache/" + fname;
}

std::string ensure_map_icon_png(
    const fs::path& cache_dir,
    const fs::path& data_root,
    std::string_view map_id,
    bool red_tint)
{
    const std::string key = safe_key(map_id.empty() ? "all" : map_id);
    const std::string fname = std::format("icon_{}{}_v2.png", key, red_tint ? "_red" : "");
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }

    constexpr int S = 72;
    Canvas cv(S, S, {0, 0, 0, 0});
    const Rgba ink = red_tint ? Rgba{0xff, 0x46, 0x55, 255} : Rgba{0xf4, 0xf5, 0xf7, 255};
    const float sc = S / 24.f;
    auto pt = [&](float x, float y) -> std::array<float, 2> { return {x * sc, y * sc}; };

    bool drawn = true;
    if (key == "all") {
        const std::array<std::array<float, 2>, 4> poly{{pt(12, 3), pt(21, 12), pt(12, 21), pt(3, 12)}};
        cv.stroke_polygon(poly, 2.f * sc, ink, true);
    } else if (key == "aimrush1" || key == "aimrush2") {
        const std::array<std::array<float, 2>, 4> a{{pt(3, 10), pt(11, 10), pt(11, 20), pt(3, 20)}};
        const std::array<std::array<float, 2>, 4> b{{pt(13, 4), pt(21, 4), pt(21, 20), pt(13, 20)}};
        cv.stroke_polygon(a, 2.f * sc, ink, true);
        cv.stroke_polygon(b, 2.f * sc, ink, true);
    } else if (key == "fastreflex") {
        const std::array<std::array<float, 2>, 6> bolt{{
            pt(13, 2), pt(5, 14), pt(11, 14), pt(10, 22), pt(19, 10), pt(13, 10)
        }};
        cv.stroke_polygon(bolt, 2.f * sc, ink, true);
    } else if (key == "duel") {
        cv.draw_line(3 * sc, 6 * sc, 18 * sc, 21 * sc, 2.f * sc, ink);
        cv.draw_line(13 * sc, 19 * sc, 19 * sc, 13 * sc, 2.f * sc, ink);
        cv.draw_line(21 * sc, 6 * sc, 6 * sc, 21 * sc, 2.f * sc, ink);
        cv.draw_line(5 * sc, 13 * sc, 11 * sc, 19 * sc, 2.f * sc, ink);
    } else if (key == "range") {
        cv.stroke_circle(12 * sc, 12 * sc, 9 * sc, 2.f * sc, ink);
        cv.stroke_circle(12 * sc, 12 * sc, 4 * sc, 2.f * sc, ink);
    } else if (key == "create") {
        cv.draw_line(12 * sc, 4 * sc, 12 * sc, 20 * sc, 2.2f * sc, ink);
        cv.draw_line(4 * sc, 12 * sc, 20 * sc, 12 * sc, 2.2f * sc, ink);
    } else if (key == "playlists") {
        cv.draw_line(4 * sc, 6 * sc, 16 * sc, 6 * sc, 2.f * sc, ink);
        cv.draw_line(4 * sc, 11 * sc, 16 * sc, 11 * sc, 2.f * sc, ink);
        cv.draw_line(4 * sc, 16 * sc, 11 * sc, 16 * sc, 2.f * sc, ink);
        const std::array<std::array<float, 2>, 3> tri{{pt(16, 14), pt(21, 17.5f), pt(16, 21)}};
        cv.fill_polygon(tri, ink);
    } else {
        drawn = false;
    }

    if (!drawn) {
        const auto layers = av::FileLayers::upward(data_root);
        if (auto tex = load_image_from_layers(layers, std::format("aim-maps/{}.minimap.png", key))) {
            if (!tex->mips.empty()) {
                auto& mip = tex->mips.front();
                turn_map_picture(mip, menu_map_quarter_turns(key));
                for (int y = 0; y < S; ++y) {
                    const float v = (y + 0.5f) / S;
                    for (int x = 0; x < S; ++x) {
                        const float u = (x + 0.5f) / S;
                        const Rgba s = sample_bilinear(mip, u, v);
                        if (s.a > 0) {
                            cv.blend_px(x, y, {ink.r, ink.g, ink.b, s.a}, 1.f);
                        }
                    }
                }
                drawn = true;
            }
        }
    }
    if (!drawn) {
        const std::array<std::array<float, 2>, 4> poly{{pt(12, 4), pt(20, 12), pt(12, 20), pt(4, 12)}};
        cv.stroke_polygon(poly, 2.f * sc, ink, true);
    }

    (void)write_rgba_png(out, S, S, cv.rgba);
    return "lobby-cache/" + fname;
}

std::string ensure_picker_strip_png(
    const fs::path& cache_dir,
    const fs::path& data_root,
    std::string_view map_id,
    int row_index,
    int total_rows,
    bool active)
{
    const std::string key = safe_key(map_id.empty() ? "all" : map_id);
    const std::string fname = std::format("strip_{}_{}_{}{}_v1.png",
                                          key, row_index, std::max(1, total_rows),
                                          active ? "_on" : "");
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }

    constexpr int W = 480;
    constexpr int H = 56;
    Canvas cv(W, H, {0x17, 0x1b, 0x23, 255});
    if (key == "create") {
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const float t = 1.f - static_cast<float>(x) / W;
                const float a = (active ? 0.34f : 0.18f) * t;
                cv.blend_px(x, y, {0xff, 0x46, 0x55, static_cast<std::uint8_t>(a * 255.f)}, 1.f);
            }
        }
    } else {
        const auto layers = av::FileLayers::upward(data_root);
        if (const auto tex = load_image_from_layers(layers, map_cover_rel(key))) {
            if (!tex->mips.empty()) {
                draw_cover_crop(cv, tex->mips.front(), key == "duel" ? 0.12f : 0.45f);
            }
        }
    }

    // Slanted right-edge mask matching upstream fan polygon (W -> W * 0.56 across full column height).
    const int n = std::max(1, total_rows);
    const float top_norm = static_cast<float>(row_index) / n;
    const float bot_norm = static_cast<float>(row_index + 1) / n;
    const float opacity = active ? 1.f : 0.65f;
    for (int y = 0; y < H; ++y) {
        const float yn = top_norm + (bot_norm - top_norm) * ((y + 0.5f) / H);
        const float edge_x = static_cast<float>(W) * (1.0f - 0.44f * yn);
        for (int x = 0; x < W; ++x) {
            auto* p = &cv.rgba[(static_cast<std::size_t>(y) * W + x) * 4];
            if (static_cast<float>(x) > edge_x) {
                p[3] = 0;
                continue;
            }
            const float tx = static_cast<float>(x) / W;
            const float dark = tx < 0.36f ? (0.95f - (tx / 0.36f) * 0.23f)
                                          : (0.72f - ((tx - 0.36f) / 0.64f) * 0.60f);
            p[0] = static_cast<std::uint8_t>((p[0] * opacity) * (1.f - dark) + 9 * dark);
            p[1] = static_cast<std::uint8_t>((p[1] * opacity) * (1.f - dark) + 11 * dark);
            p[2] = static_cast<std::uint8_t>((p[2] * opacity) * (1.f - dark) + 15 * dark);
            if (active && x < 6) {
                p[0] = 0xff;
                p[1] = 0x46;
                p[2] = 0x55;
            }
        }
    }

    (void)write_rgba_png(out, W, H, cv.rgba);
    return "lobby-cache/" + fname;
}

std::string ensure_picker_scene_png(
    const fs::path& cache_dir,
    const fs::path& data_root,
    std::string_view map_id)
{
    const std::string key = safe_key(map_id.empty() ? "all" : map_id);
    const auto layers = av::FileLayers::upward(data_root);
    const std::string agent = picker_agent_name(key);

    // The composite is invalidated by layout changes and by either source file so a
    // cache written before the foreground existed is rebuilt on the next launch.
    const auto fingerprint = [&layers](std::string_view rel, std::uint64_t h) {
        h = fnv1a_bytes(rel, h);
        const auto resolved = layers.resolve(rel);
        std::error_code error;
        if (!resolved) {
            h = fnv1a_val(std::uint64_t{0}, h);
            h = fnv1a_val(std::int64_t{0}, h);
            return h;
        }
        const auto size = fs::file_size(*resolved, error);
        h = fnv1a_val(error ? std::uint64_t{0} : static_cast<std::uint64_t>(size), h);
        error.clear();
        const auto stamp = fs::last_write_time(*resolved, error);
        h = fnv1a_val(error ? std::int64_t{0}
                            : static_cast<std::int64_t>(stamp.time_since_epoch().count()),
                      h);
        return h;
    };
    std::uint64_t input_hash = fnv1a_bytes("picker-scene-layout-v3", 14695981039346656037ULL);
    input_hash = fingerprint(map_scene_rel(key), input_hash);
    input_hash = agent.empty()
        ? fnv1a_bytes("no-agent", input_hash)
        : fingerprint(std::format("local/loading/agents/{}.webp", agent), input_hash);

    const std::string fname = picker_scene_cache_name(key, input_hash);
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }

    constexpr int W = 1660;
    constexpr int H = 1020;
    Canvas cv(W, H, {0x10, 0x13, 0x1a, 255});
    if (const auto tex = load_image_from_layers(layers, map_scene_rel(key))) {
        if (!tex->mips.empty()) {
            draw_cover_crop(cv, tex->mips.front(), key == "duel" ? 0.15f : 0.48f);
        }
    }
    if (!agent.empty()) {
        if (const auto atex = load_image_from_layers(layers, std::format("local/loading/agents/{}.webp", agent))) {
            if (!atex->mips.empty() && atex->mips.front().height > 0) {
                const auto& mip = atex->mips.front();
                // Upstream .es-ml-scene img: right -12%, bottom -20%, height 112%.
                const float dst_h = H * 1.12f;
                const float dst_w = dst_h * static_cast<float>(mip.width) / static_cast<float>(mip.height);
                const float x0 = W * 1.12f - dst_w;
                const float y0 = H * 1.20f - dst_h;
                const int ix0 = std::max(0, static_cast<int>(std::floor(x0)));
                const int ix1 = std::min(W - 1, static_cast<int>(std::ceil(x0 + dst_w)));
                const int iy0 = std::max(0, static_cast<int>(std::floor(y0)));
                const int iy1 = std::min(H - 1, static_cast<int>(std::ceil(y0 + dst_h)));
                for (int y = iy0; y <= iy1; ++y) {
                    const float v = (y - y0) / dst_h;
                    for (int x = ix0; x <= ix1; ++x) {
                        const float u = (x - x0) / dst_w;
                        const Rgba s = sample_bilinear(mip, u, v);
                        cv.blend_px(x, y, s, 1.f);
                    }
                }
            }
        }
    }
    // Bottom dark scrim gradient matching .es-ml-scene::after.
    for (int y = H / 2; y < H; ++y) {
        const float t = static_cast<float>(y - H / 2) / (H / 2);
        const float alpha = t * 0.86f;
        for (int x = 0; x < W; ++x) {
            cv.blend_px(x, y, {9, 11, 15, static_cast<std::uint8_t>(alpha * 255.f)}, 1.f);
        }
    }

    (void)write_rgba_png(out, W, H, cv.rgba);
    return "lobby-cache/" + fname;
}

std::string ensure_picker_slash_png(const fs::path& cache_dir)
{
    const std::string fname = "picker_slash_v1.png";
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }

    constexpr int W = 240;
    constexpr int H = 1020;
    Canvas cv(W, H, {0, 0, 0, 0});
    cv.draw_line(static_cast<float>(W) - 5.f, 0.f, 5.f, static_cast<float>(H), 7.f, {0xff, 0x46, 0x55, 255});
    (void)write_rgba_png(out, W, H, cv.rgba);
    return "lobby-cache/" + fname;
}

std::string ensure_picker_head_png(const fs::path& cache_dir)
{
    const std::string fname = "picker_head_v1.png";
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }
    constexpr int W = 480;
    constexpr int H = 58;
    Canvas cv(W, H, {0x10, 0x13, 0x1a, 255});
    for (int y = 0; y < H; ++y) {
        const float yn = static_cast<float>(y) / 1020.f;
        const float edge_x = static_cast<float>(W) * (1.f - 0.44f * yn);
        for (int x = 0; x < W; ++x) {
            if (static_cast<float>(x) > edge_x) {
                cv.rgba[(static_cast<std::size_t>(y) * W + x) * 4 + 3] = 0;
            }
        }
    }
    (void)write_rgba_png(out, W, H, cv.rgba);
    return "lobby-cache/" + fname;
}

namespace {
std::string tool_accent = "ff4655";
std::string tool_ink = "c6cbd4";

Rgba hex_rgba(std::string_view hex)
{
    const auto value = std::strtoul(std::string(hex).c_str(), nullptr, 16);
    return {std::uint8_t(value >> 16), std::uint8_t(value >> 8), std::uint8_t(value), 255};
}
}

void set_tool_icon_theme(std::string_view accent, std::string_view text)
{
    tool_accent = accent.substr(1);
    tool_ink = text.substr(1);
}

std::string ensure_tool_icon_png(
    const fs::path& cache_dir,
    std::string_view name,
    bool active)
{
    const std::string key = safe_key(name);
    // These lie on dark photos in every theme.
    const std::string color = key == "star" || key == "star-on" || key == "player" ? "f5f0f2"
        : active ? tool_accent : tool_ink;
    const std::string fname = std::format("tool_{}_{}_v3.png", key, color);
    const fs::path out = cache_dir / fname;
    if (png_signature_ok(out)) {
        return "lobby-cache/" + fname;
    }

    constexpr int S = 32;
    Canvas cv(S, S, {0, 0, 0, 0});
    const Rgba ink = hex_rgba(color);
    const float sc = S / 24.f;
    const auto line = [&](float x0, float y0, float x1, float y1) {
        cv.draw_line(x0, y0, x1, y1, 2.4f, ink);
    };
    if (key == "star" || key == "star-on") {
        std::array<std::array<float, 2>, 10> star{{
            {12.f, 3.f}, {14.8f, 8.7f}, {21.1f, 9.6f}, {16.5f, 14.1f}, {17.6f, 20.4f},
            {12.f, 17.4f}, {6.4f, 20.4f}, {7.5f, 14.1f}, {2.9f, 9.6f}, {9.2f, 8.7f}}};
        for (auto& point : star) for (auto& axis : point) axis *= sc;
        if (key == "star-on") cv.fill_polygon(star, ink);
        cv.stroke_polygon(star, 1.8f * sc, ink);
    } else if (key == "player") {
        cv.stroke_circle(12 * sc, 8 * sc, 5 * sc, 2.2f * sc, ink);
        for (int i = 0; i < 16; ++i) {
            const auto at = [&](int step) {
                const float angle = std::numbers::pi_v<float> * (1.f + step / 16.f);
                return std::array{(12.f + 8.f * std::cos(angle)) * sc, (21.f + 8.f * std::sin(angle)) * sc};
            };
            const auto from = at(i), to = at(i + 1);
            cv.draw_line(from[0], from[1], to[0], to[1], 2.2f * sc, ink);
        }
    } else if (key == "set-general") {
        for (int row = 0; row < 3; ++row) {
            const float y = 7.f + row * 9.f;
            line(4, y, 28, y);
            cv.stroke_circle(row == 1 ? 21.f : 11.f, y, 3.f, 2.4f, ink);
        }
    } else if (key == "set-controls") {
        line(3, 8, 29, 8);
        line(3, 24, 29, 24);
        line(3, 8, 3, 24);
        line(29, 8, 29, 24);
        for (float x : {8.f, 14.f, 20.f}) line(x, 14, x + 3, 14);
        line(10, 19, 22, 19);
    } else if (key == "set-crosshair") {
        cv.stroke_circle(16, 16, 10.f, 2.4f, ink);
        line(16, 2, 16, 11);
        line(16, 21, 16, 30);
        line(2, 16, 11, 16);
        line(21, 16, 30, 16);
    } else if (key == "set-video") {
        line(3, 6, 29, 6);
        line(3, 22, 29, 22);
        line(3, 6, 3, 22);
        line(29, 6, 29, 22);
        line(10, 28, 22, 28);
        line(16, 22, 16, 28);
    } else if (key == "set-chat") {
        line(5, 6, 27, 6);
        line(27, 6, 27, 22);
        line(27, 22, 14, 22);
        line(14, 22, 5, 28);
        line(5, 28, 5, 6);
        line(10, 12, 22, 12);
        line(10, 17, 18, 17);
    } else if (key == "set-audio") {
        line(4, 12, 10, 12);
        line(4, 20, 10, 20);
        line(4, 12, 4, 20);
        line(10, 12, 17, 6);
        line(10, 20, 17, 26);
        line(17, 6, 17, 26);
        line(22, 11, 24, 16);
        line(24, 16, 22, 21);
        line(26, 7, 29, 16);
        line(29, 16, 26, 25);
    } else if (key == "set-language") {
        cv.stroke_circle(16, 16, 12.f, 2.4f, ink);
        line(4, 16, 28, 16);
        line(16, 4, 16, 28);
    } else if (key == "set-appearance") {
        cv.stroke_circle(16, 16, 11.f, 2.4f, ink);
        const std::array<std::array<float, 2>, 7> half{{
            {16.f, 5.f}, {21.5f, 6.5f}, {25.5f, 10.5f}, {27.f, 16.f}, {25.5f, 21.5f}, {21.5f, 25.5f}, {16.f, 27.f}}};
        cv.fill_polygon(half, ink);
    } else if (key == "full") {
        // 4 corners expand icon
        cv.draw_line(15 * sc, 3 * sc, 21 * sc, 3 * sc, 2.f, ink);
        cv.draw_line(21 * sc, 3 * sc, 21 * sc, 9 * sc, 2.f, ink);
        cv.draw_line(14 * sc, 10 * sc, 21 * sc, 3 * sc, 2.f, ink);
        cv.draw_line(9 * sc, 21 * sc, 3 * sc, 21 * sc, 2.f, ink);
        cv.draw_line(3 * sc, 21 * sc, 3 * sc, 15 * sc, 2.f, ink);
        cv.draw_line(10 * sc, 14 * sc, 3 * sc, 21 * sc, 2.f, ink);
    } else if (key == "fav") {
        std::array<std::array<float, 2>, 10> star{};
        for (int i = 0; i < 10; ++i) {
            const float r = (i % 2 == 0) ? 10.f * sc : 4.4f * sc;
            const float a = static_cast<float>(-std::numbers::pi / 2.0 + i * std::numbers::pi / 5.0);
            star[i] = {12.f * sc + r * std::cos(a), 12.f * sc + r * std::sin(a)};
        }
        if (active) {
            cv.fill_polygon(star, ink);
        } else {
            cv.stroke_polygon(star, 2.f, ink, true);
        }
    } else if (key == "stats") {
        cv.draw_line(6 * sc, 19 * sc, 6 * sc, 12 * sc, 3.2f, ink);
        cv.draw_line(12 * sc, 19 * sc, 12 * sc, 5 * sc, 3.2f, ink);
        cv.draw_line(18 * sc, 19 * sc, 18 * sc, 10 * sc, 3.2f, ink);
    } else if (key == "rename") {
        cv.draw_line(5 * sc, 19 * sc, 16 * sc, 6 * sc, 2.4f, ink);
        cv.draw_line(5 * sc, 19 * sc, 8 * sc, 19 * sc, 2.2f, ink);
        cv.draw_line(5 * sc, 19 * sc, 5 * sc, 16 * sc, 2.2f, ink);
    } else if (key == "search") {
        cv.stroke_circle(11 * sc, 11 * sc, 6.2f * sc, 2.f, {0x9a, 0xa1, 0xae, 255});
        cv.draw_line(15.5f * sc, 15.5f * sc, 20.5f * sc, 20.5f * sc, 2.2f, {0x9a, 0xa1, 0xae, 255});
    } else if (key == "close") {
        cv.draw_line(6 * sc, 6 * sc, 18 * sc, 18 * sc, 2.4f, ink);
        cv.draw_line(18 * sc, 6 * sc, 6 * sc, 18 * sc, 2.4f, ink);
    } else if (key == "go") {
        const std::array<std::array<float, 2>, 3> tri{{
            {7.f * sc, 5.f * sc}, {19.f * sc, 12.f * sc}, {7.f * sc, 19.f * sc}
        }};
        cv.fill_polygon(tri, {255, 255, 255, 255});
    } else if (key == "chev-up") {
        cv.draw_line(6 * sc, 15 * sc, 12 * sc, 9 * sc, 2.f, ink);
        cv.draw_line(12 * sc, 9 * sc, 18 * sc, 15 * sc, 2.f, ink);
    } else if (key == "grip") {
        const Rgba grip_col{0x4a, 0x51, 0x60, 255};
        for (int row = 0; row < 3; ++row) {
            const float cy = (6.f + row * 6.f) * sc;
            cv.fill_circle(8.f * sc, cy, 1.6f * sc, grip_col);
            cv.fill_circle(16.f * sc, cy, 1.6f * sc, grip_col);
        }
    } else {
        cv.draw_line(6 * sc, 9 * sc, 12 * sc, 15 * sc, 2.f, ink);
        cv.draw_line(12 * sc, 15 * sc, 18 * sc, 9 * sc, 2.f, ink);
    }

    (void)write_rgba_png(out, S, S, cv.rgba);
    return "lobby-cache/" + fname;
}

} // namespace aimval
