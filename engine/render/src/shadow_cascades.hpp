#pragma once

#include <DirectXCollision.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace av::map_detail {

using namespace DirectX;

inline constexpr unsigned cascade_size = 2048;
inline constexpr float camera_near = .1f;
inline constexpr std::array cascade_splits{8.f, 24.f, 60.f};

struct ShadowCascade {
    XMFLOAT4X4 matrix;
    BoundingBox casters;
};

}
