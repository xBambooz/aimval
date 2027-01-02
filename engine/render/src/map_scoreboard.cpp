#include "map_scoreboard.hpp"
#include "map_data.hpp"

#include "av/core/file_layers.hpp"
#include "av/core/log.hpp"

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace av::map_detail {
namespace {

using Microsoft::WRL::ComPtr;
using Spec = StaticMap::RangeScoreboardSpec;

void require_d3d(HRESULT result, const char* op)
{
    if (FAILED(result)) {
        throw std::runtime_error(std::string(op) + " failed (" + std::to_string(result) + ")");
    }
}

std::array<float, 3> add3(std::array<float, 3> a, std::array<float, 3> b)
{
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}

std::array<float, 3> mul3(std::array<float, 3> a, float s)
{
    return {a[0] * s, a[1] * s, a[2] * s};
}

template <typename VertexT>
void append_quad(std::vector<VertexT>& out,
                 std::array<float, 3> center,
                 float width,
                 float height,
                 std::array<float, 4> uv_rect,
                 std::array<float, 4> atlas_rect)
{
    const auto rx = mul3(Spec::screen_right, width * 0.5f);
    const auto uy = mul3(Spec::screen_up, height * 0.5f);
    const auto tl = add3(add3(center, mul3(rx, -1.0f)), uy);
    const auto bl = add3(add3(center, mul3(rx, -1.0f)), mul3(uy, -1.0f));
    const auto br = add3(add3(center, rx), mul3(uy, -1.0f));
    const auto tr = add3(add3(center, rx), uy);
    const auto [u0, v0, u1, v1] = uv_rect;
    const auto [au0, av0, au1, av1] = atlas_rect;

    out.push_back({tl, {u0, v0}, {au0, av0}});
    out.push_back({bl, {u0, v1}, {au0, av1}});
    out.push_back({br, {u1, v1}, {au1, av1}});
    out.push_back({tl, {u0, v0}, {au0, av0}});
    out.push_back({br, {u1, v1}, {au1, av1}});
    out.push_back({tr, {u1, v0}, {au1, av0}});
}

struct RasterizedLabel {
    std::array<float, 4> atlas_rect{};
    float width_m{};
    float height_m{};
};

struct LabelAtlas {
    ComPtr<ID3D11ShaderResourceView> srv;
    RasterizedLabel score;
    RasterizedLabel remaining;
};

std::optional<std::filesystem::path> find_dinnext_font(const std::filesystem::path& pack_path)
{
    if (!pack_path.empty()) {
        if (auto p = FileLayers::upward(pack_path.parent_path()).resolve("ui/fonts/DINNext_Regular.ttf")) {
            return p;
        }
    }
    return FileLayers::upward(std::filesystem::current_path()).resolve("ui/fonts/DINNext_Regular.ttf");
}

LabelAtlas build_label_atlas(ID3D11Device* device, const std::filesystem::path& pack_path)
{
    const auto font_path = find_dinnext_font(pack_path);
    if (!font_path) {
        log(LogLevel::warning, "range scoreboard: ui/fonts/DINNext_Regular.ttf not found");
        return {};
    }
    const auto bytes = assets::read_asset_bytes(*font_path);
    stbtt_fontinfo face{};
    if (bytes.empty() || !stbtt_InitFont(&face, reinterpret_cast<const unsigned char*>(bytes.data()), 0)) {
        log(LogLevel::warning, "range scoreboard: failed to initialize DINNext_Regular.ttf");
        return {};
    }

    constexpr unsigned atlas_w = 1024;
    constexpr unsigned atlas_h = 256;
    constexpr float raster_em = 96.0f;
    const float scale = stbtt_ScaleForPixelHeight(&face, raster_em);
    int ascent = 0, descent = 0, line_gap = 0;
    stbtt_GetFontVMetrics(&face, &ascent, &descent, &line_gap);
    const float meters_per_px = Spec::label_em_height_m / raster_em;

    std::vector<unsigned char> pixels(atlas_w * atlas_h, 0);
    const auto render_word = [&](const char* text, int row_y) -> RasterizedLabel {
        struct GlyphBox {
            int glyph{};
            int adv{};
            int lsb{};
            int x0{}, y0{}, x1{}, y1{};
            float pen_x{};
        };
        std::vector<GlyphBox> glyphs;
        float pen_x = 0.0f;
        int min_x = 1 << 20, min_y = 1 << 20, max_x = -(1 << 20), max_y = -(1 << 20);
        const int baseline = static_cast<int>(std::round(ascent * scale));
        for (int i = 0; text[i] != '\0'; ++i) {
            GlyphBox g{};
            g.glyph = stbtt_FindGlyphIndex(&face, static_cast<unsigned char>(text[i]));
            stbtt_GetGlyphHMetrics(&face, g.glyph, &g.adv, &g.lsb);
            if (i > 0) {
                pen_x += stbtt_GetGlyphKernAdvance(&face, glyphs.back().glyph, g.glyph) * scale;
            }
            const float fx = pen_x - std::floor(pen_x);
            stbtt_GetGlyphBitmapBoxSubpixel(&face, g.glyph, scale, scale, fx, 0.0f,
                                            &g.x0, &g.y0, &g.x1, &g.y1);
            g.pen_x = pen_x;
            const int gx0 = static_cast<int>(std::floor(pen_x)) + g.x0;
            const int gx1 = static_cast<int>(std::floor(pen_x)) + g.x1;
            const int gy0 = baseline + g.y0;
            const int gy1 = baseline + g.y1;
            min_x = std::min(min_x, gx0);
            max_x = std::max(max_x, gx1);
            min_y = std::min(min_y, gy0);
            max_y = std::max(max_y, gy1);
            pen_x += g.adv * scale;
            glyphs.push_back(g);
        }
        constexpr int pad = 4;
        const int box_w = std::max(1, max_x - min_x);
        const int box_h = std::max(1, max_y - min_y);
        const int dst_x0 = pad;
        const int dst_y0 = row_y + pad;
        for (const auto& g : glyphs) {
            const int gw = g.x1 - g.x0;
            const int gh = g.y1 - g.y0;
            if (gw <= 0 || gh <= 0) continue;
            std::vector<unsigned char> gbuf(static_cast<std::size_t>(gw) * gh, 0);
            const float fx = g.pen_x - std::floor(g.pen_x);
            stbtt_MakeGlyphBitmapSubpixel(&face, gbuf.data(), gw, gh, gw, scale, scale, fx, 0.0f, g.glyph);
            const int ox = dst_x0 + (static_cast<int>(std::floor(g.pen_x)) + g.x0 - min_x);
            const int oy = dst_y0 + (baseline + g.y0 - min_y);
            for (int y = 0; y < gh; ++y) {
                for (int x = 0; x < gw; ++x) {
                    const int px = ox + x;
                    const int py = oy + y;
                    if (px >= 0 && px < static_cast<int>(atlas_w) && py >= 0 && py < static_cast<int>(atlas_h)) {
                        auto& dst = pixels[static_cast<std::size_t>(py) * atlas_w + px];
                        dst = std::max(dst, gbuf[static_cast<std::size_t>(y) * gw + x]);
                    }
                }
            }
        }
        RasterizedLabel out;
        out.atlas_rect = {
            static_cast<float>(dst_x0 - 1) / atlas_w,
            static_cast<float>(dst_y0 - 1) / atlas_h,
            static_cast<float>(dst_x0 + box_w + 1) / atlas_w,
            static_cast<float>(dst_y0 + box_h + 1) / atlas_h,
        };
        out.width_m = static_cast<float>(box_w + 2) * meters_per_px;
        out.height_m = static_cast<float>(box_h + 2) * meters_per_px;
        return out;
    };

    LabelAtlas result;
    result.score = render_word("SCORE", 8);
    result.remaining = render_word("REMAINING", 132);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = atlas_w;
    desc.Height = atlas_h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA init{pixels.data(), atlas_w, 0};
    ComPtr<ID3D11Texture2D> texture;
    require_d3d(device->CreateTexture2D(&desc, &init, &texture), "Create scoreboard label atlas");
    require_d3d(device->CreateShaderResourceView(texture.Get(), nullptr, &result.srv),
                "Create scoreboard label atlas SRV");
    return result;
}

template <typename VertexT>
void append_digits(std::vector<VertexT>& out, std::array<float, 3> center, int value)
{
    char text[16]{};
    const int n = std::snprintf(text, sizeof(text), "%02d", std::max(0, value));
    if (n <= 0) return;

    const float meter_per_px = Spec::digit_world_size_m / Spec::biosans_digit_h;
    const float cell_w = Spec::biosans_digit_w * meter_per_px;
    const float cell_h = Spec::digit_world_size_m;
    const float advance = Spec::biosans_digit_advance_px * meter_per_px;

    for (int i = 0; i < n; ++i) {
        if (text[i] < '0' || text[i] > '9') continue;
        const int digit = text[i] - '0';
        const float offset = (static_cast<float>(i) - 0.5f * static_cast<float>(n - 1)) * advance;
        const auto glyph_center = add3(center, mul3(Spec::screen_right, offset));
        const float u0 = (Spec::biosans_digit_u0 + Spec::biosans_digit_step_u * static_cast<float>(digit))
                       / Spec::biosans_atlas_w;
        const float u1 = u0 + Spec::biosans_digit_w / Spec::biosans_atlas_w;
        const float v0 = Spec::biosans_digit_v0 / Spec::biosans_atlas_h;
        const float v1 = (Spec::biosans_digit_v0 + Spec::biosans_digit_h) / Spec::biosans_atlas_h;
        append_quad(out, glyph_center, cell_w, cell_h, {0.0f, 0.0f, 1.0f, 1.0f}, {u0, v0, u1, v1});
    }
}

} // namespace

std::unique_ptr<RangeScoreboard> RangeScoreboard::try_create(
    ID3D11Device* device,
    const assets::Pack& pack,
    const std::filesystem::path& pack_path,
    const CompileShader& compile,
    const UploadTexture& upload)
{
    const auto* screen_df = find_image(pack, "range.scoreboard-screen-df.png");
    const auto* lines_df = find_image(pack, "range.scoreboard-lines-orm.png");
    const auto* lcd_rgb = find_image(pack, "range.scoreboard-lcdrgb.png");
    const auto* biosans = find_image(pack, "range.scoreboard-biosans-orm.png");
    const auto* illumination = find_image(pack, "range.scoreboard-illumination-orm.png");
    const auto* vertmask = find_image(pack, "range.scoreboard-vertmask-orm.png");
    const auto* alpha_scroll = find_image(pack, "range.scoreboard-alphagrad-orm.png");
    if (!screen_df || !lines_df || !lcd_rgb || !biosans || !illumination || !vertmask || !alpha_scroll) {
        return nullptr;
    }

    auto sb = std::make_unique<RangeScoreboard>();
    const auto vs_blob = compile("range_scoreboard_vs", "vs_5_0");
    require_d3d(device->CreateVertexShader(vs_blob.GetBufferPointer(), vs_blob.GetBufferSize(),
                                           nullptr, &sb->vs_),
                "Create range_scoreboard_vs");

    const auto create_ps = [&](const char* entry, ComPtr<ID3D11PixelShader>& out) {
        const auto blob = compile(entry, "ps_5_0");
        require_d3d(device->CreatePixelShader(blob.GetBufferPointer(), blob.GetBufferSize(),
                                              nullptr, &out),
                    entry);
    };
    create_ps("range_scoreboard_lcd_ps", sb->lcd_ps_);
    create_ps("range_scoreboard_label_ps", sb->label_ps_);
    create_ps("range_scoreboard_digit_ps", sb->digit_ps_);

    const D3D11_INPUT_ELEMENT_DESC elements[]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, atlas), D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    require_d3d(device->CreateInputLayout(elements, ARRAYSIZE(elements),
                                          vs_blob.GetBufferPointer(), vs_blob.GetBufferSize(),
                                          &sb->layout_),
                "Create range scoreboard input layout");

    sb->screen_df_ = upload(*screen_df, true);
    sb->lines_df_ = upload(*lines_df, false);
    sb->lcd_rgb_ = upload(*lcd_rgb, true);
    sb->biosans_ = upload(*biosans, false);
    sb->illumination_ = upload(*illumination, false);
    sb->vertmask_ = upload(*vertmask, false);
    sb->alpha_scroll_ = upload(*alpha_scroll, false);

    auto labels = build_label_atlas(device, pack_path);
    sb->label_atlas_ = labels.srv;

    std::vector<Vertex> verts;
    const auto nudge = mul3(Spec::screen_normal, 0.0005f);
    const auto tl = add3(Spec::screen_tl, nudge);
    const auto bl = add3(Spec::screen_bl, nudge);
    const auto br = add3(Spec::screen_br, nudge);
    const auto tr = add3(Spec::screen_tr, nudge);
    sb->lcd_span_.start = 0;
    verts.push_back({tl, {0.0f, 0.0f}, {0.0f, 0.0f}});
    verts.push_back({bl, {0.0f, 1.0f}, {0.0f, 1.0f}});
    verts.push_back({br, {1.0f, 1.0f}, {1.0f, 1.0f}});
    verts.push_back({tl, {0.0f, 0.0f}, {0.0f, 0.0f}});
    verts.push_back({br, {1.0f, 1.0f}, {1.0f, 1.0f}});
    verts.push_back({tr, {1.0f, 0.0f}, {1.0f, 0.0f}});
    sb->lcd_span_.count = 6;

    sb->label_span_.start = static_cast<unsigned>(verts.size());
    if (sb->label_atlas_) {
        append_quad(verts, Spec::score_label, labels.score.width_m, labels.score.height_m,
                    {0.0f, 0.0f, 1.0f, 1.0f}, labels.score.atlas_rect);
        append_quad(verts, Spec::remaining_label, labels.remaining.width_m, labels.remaining.height_m,
                    {0.0f, 0.0f, 1.0f, 1.0f}, labels.remaining.atlas_rect);
    }
    sb->label_span_.count = static_cast<unsigned>(verts.size()) - sb->label_span_.start;
    sb->static_verts_ = static_cast<unsigned>(verts.size());

    D3D11_BUFFER_DESC vb_desc{};
    vb_desc.ByteWidth = static_cast<UINT>(verts.size() * sizeof(Vertex));
    vb_desc.Usage = D3D11_USAGE_IMMUTABLE;
    vb_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    const D3D11_SUBRESOURCE_DATA vb_init{verts.data(), 0, 0};
    require_d3d(device->CreateBuffer(&vb_desc, &vb_init, &sb->static_vb_), "Create scoreboard static VB");

    sb->digit_vb_capacity_ = 16 * 6;
    D3D11_BUFFER_DESC dvb_desc{};
    dvb_desc.ByteWidth = static_cast<UINT>(sb->digit_vb_capacity_ * sizeof(Vertex));
    dvb_desc.Usage = D3D11_USAGE_DYNAMIC;
    dvb_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    dvb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    require_d3d(device->CreateBuffer(&dvb_desc, nullptr, &sb->digit_vb_), "Create scoreboard digit VB");

    sb->set_counts(0, 0);
    return sb;
}

void RangeScoreboard::set_counts(int score, int remaining)
{
    score_ = std::max(0, score);
    remaining_ = std::max(0, remaining);
}

void RangeScoreboard::rebuild_digits(ID3D11DeviceContext* context)
{
    if (drawn_score_ == score_ && drawn_remaining_ == remaining_) return;
    drawn_score_ = score_;
    drawn_remaining_ = remaining_;

    std::vector<Vertex> verts;
    append_digits(verts, Spec::score_digits, score_);
    append_digits(verts, Spec::remaining_digits, remaining_);
    if (verts.size() > digit_vb_capacity_) {
        verts.resize(digit_vb_capacity_);
    }
    digit_verts_ = static_cast<unsigned>(verts.size());
    if (!verts.empty()) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require_d3d(context->Map(digit_vb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped),
                    "Map scoreboard digit VB");
        std::memcpy(mapped.pData, verts.data(), verts.size() * sizeof(Vertex));
        context->Unmap(digit_vb_.Get(), 0);
    }
}

void RangeScoreboard::draw(ID3D11DeviceContext* context,
                           ID3D11RasterizerState* cull_back,
                           ID3D11DepthStencilState* depth_read_only,
                           ID3D11BlendState* blend_opaque,
                           ID3D11BlendState* blend_alpha,
                           ID3D11BlendState* blend_additive,
                           ID3D11SamplerState* linear_clamp,
                           ID3D11SamplerState* linear_wrap)
{
    rebuild_digits(context);

    context->IASetInputLayout(layout_.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->RSSetState(cull_back);
    context->OMSetDepthStencilState(depth_read_only, 0);
    ID3D11SamplerState* samplers[]{linear_clamp, linear_wrap};
    context->PSSetSamplers(5, 2, samplers);

    const UINT stride = sizeof(Vertex);
    const UINT offset = 0;
    ID3D11Buffer* static_vb = static_vb_.Get();
    context->IASetVertexBuffers(0, 1, &static_vb, &stride, &offset);

    if (lcd_span_.count) {
        ID3D11ShaderResourceView* srvs[]{screen_df_.Get(), lines_df_.Get(), lcd_rgb_.Get()};
        context->PSSetShaderResources(0, 3, srvs);
        context->PSSetShader(lcd_ps_.Get(), nullptr, 0);
        context->OMSetBlendState(blend_opaque, nullptr, UINT_MAX);
        context->Draw(lcd_span_.count, lcd_span_.start);
    }
    if (label_span_.count && label_atlas_) {
        ID3D11ShaderResourceView* srvs[]{label_atlas_.Get(), illumination_.Get(), vertmask_.Get()};
        context->PSSetShaderResources(0, 3, srvs);
        context->PSSetShader(label_ps_.Get(), nullptr, 0);
        context->OMSetBlendState(blend_alpha, nullptr, UINT_MAX);
        context->Draw(label_span_.count, label_span_.start);
    }
    if (digit_verts_) {
        ID3D11Buffer* digit_vb = digit_vb_.Get();
        context->IASetVertexBuffers(0, 1, &digit_vb, &stride, &offset);
        ID3D11ShaderResourceView* srvs[]{biosans_.Get(), illumination_.Get(), vertmask_.Get(), alpha_scroll_.Get()};
        context->PSSetShaderResources(0, 4, srvs);
        context->PSSetShader(digit_ps_.Get(), nullptr, 0);
        context->OMSetBlendState(blend_additive, nullptr, UINT_MAX);
        context->Draw(digit_verts_, 0);
    }

    ID3D11ShaderResourceView* unbind[4]{};
    context->PSSetShaderResources(0, 4, unbind);
}

} // namespace av::map_detail
