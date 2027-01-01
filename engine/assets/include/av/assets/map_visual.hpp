#pragma once

#include <array>
#include <string>
#include <vector>

namespace av::assets {
struct MapVfxLayer {
    std::string texture;
    std::array<float, 2> scale{1, 1};
    std::array<float, 2> speed{};
    bool srgb{};
};

struct MapVfxEmitter {
    std::string mesh;
    std::array<float, 3> position{};
    std::array<float, 3> size{1, 1, 1};
    std::array<float, 3> velocity{};
    // Sprite particles spawn at a hashed point inside this half extent and scale by grow over life.
    std::array<float, 3> spread{};
    std::array<float, 4> color{1, 1, 1, 1};
    std::array<MapVfxLayer, 4> layers;
    float depth_fade{};
    float displacement{};
    float frequency{};
    float rate{};
    float lifetime{};
    float grow{1};
    bool sprite{};
    bool essential{};
    unsigned material_kind{};
};

}
