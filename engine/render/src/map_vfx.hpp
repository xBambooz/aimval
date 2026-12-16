#pragma once

#include "av/assets/map_visual.hpp"
#include "av/assets/pack.hpp"
#include "av/render/vfx_cpu_preparation.hpp"

namespace av::map_detail {

class MapVfxSystem {
public:
    struct Vertex {
        std::array<float, 3> position;
        std::array<float, 2> uv;
    };

    struct Emitter {
        assets::MapVfxEmitter data;
        unsigned start{};
        unsigned count{};
    };

    using Draw = vfx_cpu::MapDraw;

    MapVfxSystem(const assets::Pack&, const std::string& map);
    void update(float seconds, float density, const std::array<float, 3>& eye,
                const std::array<float, 3>& forward);

    std::vector<Vertex> vertices;
    std::vector<unsigned> indices;
    std::vector<Emitter> emitters;
    std::vector<Draw> draws;
};

}
