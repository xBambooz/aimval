// Portable synthetic test: c++ -std=c++20 -O2 -Iengine/render/include apps/tests/spatial_lighting_probe_standalone.cpp -o probe-test && ./probe-test
#include "av/render/spatial_lighting.hpp"
#include <cassert>
#include <limits>

int main() {
    using namespace av;
    using P = std::array<float, 3>;
    SpatialLightingIndex index;
    auto add = [&](P p, P color) {
        SpatialLightingSample s;
        s.position=p; s.irradiance=color; s.valid=true; s.confidence=1;
        s.provenance=SpatialLightingProvenance::baked_surface_approximation;
        index.add(s);
    };
    for (float z : {-1.f, 1.f}) {
        add({-.8f, 1.f, z}, {1,0,0});
        add({.8f, 1.f, z}, {0,0,1});
    }
    // Ideal thin opaque wall at x=0; open doorway at z>2.
    auto visible = [](P a, P b) {
        if ((a[0]<0)==(b[0]<0)) return true;
        const float t=-a[0]/(b[0]-a[0]);
        return a[2]+t*(b[2]-a[2])>2.f;
    };
    const auto n=index.cell_count();
    for (int i=0; i<10000; ++i) {
        auto left=index.sample({-.05f,1,0},visible);
        auto right=index.sample({.05f,1,0},visible);
        assert(left.valid && right.valid);
        assert(left.irradiance[2] <= 1e-6f && right.irradiance[0] <= 1e-6f);
        assert(left.irradiance[0] == 1 && right.irradiance[2] == 1);
        assert((left.position == P{-.05f,1,0}));
        assert(!index.sample({100,100,100},visible).valid);
        assert(!index.sample({std::numeric_limits<float>::quiet_NaN(),0,0},visible).valid);
        assert(!index.sample({-.05f,1,0},[](P,P){return false;}).valid);
    }
    assert(index.cell_count()==n);
    SpatialLightingIndex ramp;
    auto put=[&](float x,float red){
        SpatialLightingSample s; s.position={x,0,0}; s.irradiance={red,0,0};
        s.valid=true; s.confidence=1; s.provenance=SpatialLightingProvenance::baked_surface_approximation;
        ramp.add(s);
    };
    put(-1,0); put(1,1);
    auto clear=[](P,P){return true;};
    auto a=ramp.sample({-.01f,0,0},clear), b=ramp.sample({.01f,0,0},clear);
    assert(a.valid && b.valid && b.irradiance[0]>a.irradiance[0]);
    assert(b.irradiance[0]-a.irradiance[0]<.03f);
    assert(!a.sky_occlusion.has_value());
}
