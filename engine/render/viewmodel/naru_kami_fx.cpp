#include "naru_kami_fx.hpp"

namespace av {
struct NaruKamiFx::Impl {};
NaruKamiFx::NaruKamiFx(ID3D11Device*, const assets::Pack&, std::string_view, std::string_view) {}
NaruKamiFx::~NaruKamiFx() = default;
void NaruKamiFx::evaluate(const NaruKamiFrame&) {}
void NaruKamiFx::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, const NaruKamiFrame&) {}
}
