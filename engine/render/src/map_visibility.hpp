#pragma once

#include "av/render/render_mt/visibility.hpp"
#include <DirectXCollision.h>
#include <array>

namespace av::map_detail {

// Value-only adapter for the exact DirectXMath operations used in
// StaticMap::draw and render_shadow. No access to Impl or D3D resources.
struct VisibilityCamera {
    DirectX::BoundingFrustum frustum;
    DirectX::XMFLOAT3 eye;
    DirectX::XMFLOAT3 forward;
    std::array<DirectX::XMVECTOR, 6> planes{};
    bool planes_ready{};

    // Same plane rejection/containment fast path used by the serial main
    // camera loop. Prepare once per frame, not once per batch.
    void prepare_frustum() noexcept {
        frustum.GetPlanes(&planes[0], &planes[1], &planes[2],
                          &planes[3], &planes[4], &planes[5]);
        planes_ready = true;
    }
};

// openVaim tiny-cull-v1 projected size: bounding sphere radius in pixels, where
// scale is the render height times the projection's y scale.
inline float tiny_screen_pixels(const DirectX::BoundingBox& box, const DirectX::XMFLOAT3& eye,
                                float scale) {
    using namespace DirectX;
    const float radius = XMVectorGetX(XMVector3Length(XMLoadFloat3(&box.Extents)));
    const float distance = XMVectorGetX(XMVector3Length(XMLoadFloat3(&box.Center) - XMLoadFloat3(&eye)));
    return radius * scale / (std::max)(0.1f, distance - radius);
}

struct NativeVisibilityOps {
    float screen_pixels(const DirectX::BoundingBox& box, const VisibilityCamera& camera,
                        float scale) const {
        return tiny_screen_pixels(box, camera.eye, scale);
    }
    bool near_eye(const DirectX::BoundingBox& box, const VisibilityCamera& camera,
                  float radius) const {
        using namespace DirectX;
        const auto eye = XMLoadFloat3(&camera.eye);
        const auto gap = XMVectorMax(
            XMVectorAbs(XMLoadFloat3(&box.Center) - eye) - XMLoadFloat3(&box.Extents),
            XMVectorZero());
        return XMVectorGetX(XMVector3LengthSq(gap)) <= radius * radius;
    }
    bool frustum_intersects(const DirectX::BoundingBox& box,
                            const VisibilityCamera& camera) const {
        if (camera.planes_ready) {
            const auto& p = camera.planes;
            const auto containment = box.ContainedBy(p[0], p[1], p[2], p[3], p[4], p[5]);
            if (containment == DirectX::DISJOINT) return false;
            if (containment == DirectX::CONTAINS) return true;
        }
        // Exact SAT remains for intersecting boundary boxes and older callers.
        return camera.frustum.Intersects(box);
    }
    float distance(const DirectX::BoundingBox& box, const VisibilityCamera& camera) const {
        using namespace DirectX;
        return XMVectorGetX(XMVector3Dot(XMLoadFloat3(&box.Center) - XMLoadFloat3(&camera.eye),
                                       XMLoadFloat3(&camera.forward)));
    }
    bool caster_intersects(const DirectX::BoundingBox& caster,
                           const DirectX::BoundingBox& light_bound) const {
        return caster.Intersects(light_bound);
    }
};

template<class Batch, class Material>
render_mt::VisibilityBatch<DirectX::BoundingBox> freeze_visibility_batch(
    const Batch& batch, const Material& normal, const Material& visual) {
    const auto flags = [](const Material& m) -> render_mt::VisibilityMaterial {
        return {bool(m.blend), bool(m.mask), bool(m.cast_shadow)};
    };
    return {batch.box, batch.pvs_bits, flags(normal), flags(visual)};
}

} // namespace av::map_detail
