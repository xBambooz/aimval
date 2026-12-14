#include "../../engine/render/vfx/render_features.hpp"
#include <cassert>
#include <limits>
using namespace av::vfx::features;
int main() {
    const auto close = [](float a, float b) { assert(std::abs(a-b) < 0.001f); };
    for (bool reverse : {false, true}) {
        const auto p = perspective(.01f, 20.f, reverse);
        const auto depth = [&](float m) { return p.a + p.b / m; };
        close(p.metres(depth(2.f)), 2.f);
        close(soft_fade(p, depth(2), 1.75f, .5f), .5f);
        close(soft_fade(p, depth(2), 2.1f, .5f), 0.f);
        close(soft_fade(p, depth(2), 1.f, .5f), 1.f);
        close(soft_fade(p, depth(2), 1.f, 100.f), .01f);
        close(soft_fade(p, depth(2), 2.f, 0.f), 1.f);
        close(soft_fade(p, -1.f, 2.f, .5f), 0.f);
        close(soft_fade(p, depth(2), 0.f, .5f), 0.f);
    }
    close(soft_fade({}, .5f, 1.f, 1.f), 0.f);
    close(soft_fade({}, .5f, 1.f, 0.f), 1.f);
    close(soft_fade({}, .5f, 1.f, std::numeric_limits<float>::quiet_NaN()), 0.f);
    assert(!perspective(1, 1).valid());
    close(refract_uv(.5f, -100.f, 8.f, 100), .005f);
    close(refract_uv(99.5f, 100.f, 8.f, 100), .995f);
    close(refract_uv(50.5f, 100.f, 8.f, 100), .585f);
    close(refract_uv(50.5f, 0.f, 0.f, 100), .505f);
    close(refract_uv(.5f, 100.f, 8.f, 1), .5f);
    close(refract_uv(.5f, 0.f, 0.f, 0), 0.f);
}
