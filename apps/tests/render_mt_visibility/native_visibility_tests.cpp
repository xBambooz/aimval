#include "../../../engine/render/src/map_visibility.hpp"
#include <array>
#include <iostream>
#include <random>
#include <stdexcept>

using namespace av::map_detail;
using namespace av::render_mt;
using namespace DirectX;

void check(bool valid) { if (!valid) throw std::runtime_error("native visibility fixture failed"); }

int main() {
    try {
        NativeVisibilityOps ops;
        VisibilityCamera camera{};
        BoundingFrustum::CreateFromMatrix(camera.frustum,
            XMMatrixPerspectiveFovLH(XM_PIDIV2, 1.f, 0.1f, 100.f));
        camera.eye = {0,0,0};
        camera.forward = {0,0,1};
        BoundingBox near{{0,0,2},{0.5f,0.5f,0.5f}};
        BoundingBox outside{{100,0,2},{0.5f,0.5f,0.5f}};
        check(ops.near_eye(near,camera,1.5f));
        check(!ops.near_eye(near,camera,1.49f));
        check(ops.frustum_intersects(near,camera));
        check(!ops.frustum_intersects(outside,camera));
        check(ops.distance(near,camera)==2.f);
        camera.prepare_frustum();
        check(ops.frustum_intersects(near,camera));
        check(!ops.frustum_intersects(outside,camera));
        // Compare the plane fast path to exact SAT in the existing native
        // geometry implementation, including transformed camera frusta.
        std::mt19937 rng(20261229);
        std::uniform_real_distribution<float> p(-200.f,200.f), e(.01f,40.f);
        for (unsigned camera_index=0;camera_index<5;++camera_index) {
            BoundingFrustum local;
            BoundingFrustum::CreateFromMatrix(local,
                XMMatrixPerspectiveFovLH(XM_PIDIV2,1.6f,.1f,120.f));
            local.Transform(camera.frustum,1.f,
                XMQuaternionRotationRollPitchYaw(.11f*camera_index,.3f*camera_index,0),
                XMVectorSet(5.f*camera_index,3.f,-4.f,0));
            camera.prepare_frustum();
            for (int n=0;n<20000;++n) {
                BoundingBox test{{p(rng),p(rng),p(rng)},{e(rng),e(rng),e(rng)}};
                check(ops.frustum_intersects(test,camera)==camera.frustum.Intersects(test));
            }
        }
        BoundingFrustum::CreateFromMatrix(camera.frustum,
            XMMatrixPerspectiveFovLH(XM_PIDIV2,1.f,.1f,100.f));
        camera.prepare_frustum();
        check(!ops.caster_intersects(near,outside));
        std::vector<VisibilityBatch<BoundingBox>> batches{
            {near,{1},{false,false,true},{false,false,true}},
            {outside,{0},{false,true,true},{false,true,true}}
        };
        std::array<unsigned char,1> mask{1};
        VisibilityInput<unsigned,BoundingBox,VisibilityCamera> input{
            1,batches,mask,camera,1.5f,-1,false,true,nullptr,{}};
        VisibilityWorkspace<unsigned> workspace;
        const auto& result=workspace.serial(input,ops);
        check(result.complete && result.opaque==std::vector<unsigned>({0}));
        check(result.counts.near_eye==1 && result.counts.frustum_hidden==1);
        check(result.shadow_all==std::vector<unsigned>({0,1}));
        return 0;
    } catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
