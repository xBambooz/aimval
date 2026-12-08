#pragma once

#include "agents/agent_renderer.hpp"

#include <memory>

namespace av::vfx {

class CorpsePuck {
public:
    CorpsePuck(ID3D11Device*, const std::filesystem::path&);
    ~CorpsePuck();
    [[nodiscard]] bool available() const { return bool(data_); }
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
              unsigned width, unsigned height, const MapCamera&, std::span<const agents::Instance>);
private:
    struct Data;
    std::unique_ptr<Data> data_;
};

}
