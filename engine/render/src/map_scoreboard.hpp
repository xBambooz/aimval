#pragma once

#include "av/assets/pack.hpp"
#include "av/render/static_map.hpp"
#include "shader_bytecode.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>

namespace av::map_detail {

// World-space scoreboard screen (Tech_1_Scoreboard_2) & floating hologram text
// for VALORANT's Practice Range (range.pack). Self-contained inside av_render.
class RangeScoreboard {
public:
    using CompileShader = std::function<ShaderBlob(const char*, const char*)>;
    using UploadTexture = std::function<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>(const assets::Texture&, bool)>;

    // Returns nullptr if the pack has no scoreboard textures (e.g. non-range or fixture packs).
    [[nodiscard]] static std::unique_ptr<RangeScoreboard> try_create(
        ID3D11Device* device,
        const assets::Pack& pack,
        const std::filesystem::path& pack_path,
        const CompileShader& compile,
        const UploadTexture& upload);

    void set_counts(int score, int remaining = 0);

    // Expects Frame cbuffer (b0), render target, and depth stencil to remain bound by StaticMap::draw.
    void draw(ID3D11DeviceContext* context,
              ID3D11RasterizerState* cull_back,
              ID3D11DepthStencilState* depth_read_only,
              ID3D11BlendState* blend_opaque,
              ID3D11BlendState* blend_alpha,
              ID3D11BlendState* blend_additive,
              ID3D11SamplerState* linear_clamp,
              ID3D11SamplerState* linear_wrap);

private:
    struct Vertex {
        std::array<float, 3> position;
        std::array<float, 2> uv;
        std::array<float, 2> atlas;
    };
    struct QuadSpan {
        unsigned start{};
        unsigned count{};
    };

    void rebuild_digits(ID3D11DeviceContext* context);

    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> lcd_ps_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> label_ps_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> digit_ps_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> layout_;

    Microsoft::WRL::ComPtr<ID3D11Buffer> static_vb_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> digit_vb_;
    unsigned digit_vb_capacity_{};
    unsigned static_verts_{};
    QuadSpan lcd_span_{};
    QuadSpan label_span_{};
    unsigned digit_verts_{};

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> screen_df_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> lines_df_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> lcd_rgb_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> biosans_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> illumination_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> vertmask_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> alpha_scroll_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> label_atlas_;

    int score_{-1};
    int remaining_{-1};
    int drawn_score_{-2};
    int drawn_remaining_{-2};
};

} // namespace av::map_detail
