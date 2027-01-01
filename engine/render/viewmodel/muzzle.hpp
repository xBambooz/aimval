#pragma once

#include "vfx/system.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace av {

struct ViewmodelInput;
struct StockShell;


class MuzzleFlash {
public:
    static std::unique_ptr<MuzzleFlash> load(ID3D11Device*, const std::filesystem::path& root,
                                             std::string_view weapon, const vfx::TextureLookup&,
                                             bool flash = true);
    ~MuzzleFlash();
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
              unsigned width, unsigned height, const ViewmodelInput&, const glm::mat4& mount,
              glm::vec3 silencer_offset);

private:
    struct Impl;
    explicit MuzzleFlash(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};

}
