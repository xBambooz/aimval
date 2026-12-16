#include "av/render/render_mt/mesh_packets.hpp"
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <limits>
#include <thread>
#if __has_include("av/render/render_mt/contracts.hpp")
#include "av/render/render_mt/contracts.hpp"
#define AV_PACKET_CONTRACTS 1
#endif
#if __has_include("av/render/render_mt/render_jobs.hpp")
#include "av/render/render_mt/render_jobs.hpp"
#define AV_PACKET_POOL 1
#endif
#if __has_include("av/render/render_mt/visibility.hpp")
#include "av/render/render_mt/visibility.hpp"
#define AV_PACKET_VISIBILITY 1
#endif
using namespace av::render_mt;
struct Key { unsigned frame{}, generation{}; bool operator==(const Key&) const = default; };
struct Visible {
    Key key;
    bool complete{true};
    std::vector<unsigned> opaque, solid_depth, cutout_depth, shadow_all, shadow_solid, shadow_cutout;
    std::vector<std::pair<float,unsigned>> transparent;
};
#define CHECK(x) do { if (!(x)) { std::cerr << #x << " line " << __LINE__ << '\n'; std::abort(); } } while(false)
struct TestPool {
    struct Range { std::size_t begin,end; std::stop_token stop; bool stop_requested() const { return stop.stop_requested(); } };
    struct Metrics { bool cancelled; };
    template<class F> Metrics parallel_for(std::size_t n, F f, std::stop_token s) {
        // Deliberately reversed completion order and disjoint writes.
        std::jthread t([&]{ f(Range{n/2,n,s}); });
        f(Range{0,n/2,s});
        t.join();
        return {s.stop_requested()};
    }
};
int main() {
    MeshPacketCache<unsigned> cache;
    MeshPacketWorkspace<Key,unsigned> w;
    Key key{7,1};
    PacketMaterial solid{1,0,2,false,false,true}, cut{2,0,3,true,true,true},
                   blend{3,1,0,false,false,false}, decal{4,0,5,true,false,true};
    std::vector<MeshDescriptor> meshes{
        {0,3,42,solid,solid},{3,6,42,cut,cut},{9,9,42,blend,blend},
        {18,12,42,decal,decal},{30,15,42,blend,blend},{45,3,42,solid,cut}};
    struct NativeBatchShape { unsigned start, count; };
    struct NativeMaterialShape { unsigned blend, bias; bool two_sided, mask, cast_shadow; };
    auto frozen=freeze_map_meshes(std::vector<NativeBatchShape>{{0,3}},
        std::vector<unsigned>{0},std::vector<unsigned>{1},
        std::vector<NativeMaterialShape>{{0,2,false,false,true},{0,3,true,true,true}},42);
    CHECK(frozen.size()==1 && frozen[0].visual.mask && !frozen[0].normal.mask);
    cache.publish(1,0,meshes);
    auto pin=cache.find(1,0);
    meshes[0].count=999; // cache has no mutable alias
    CHECK(pin->meshes[0].count==3);
    Visible v{key,true,{0,1,3,5},{0,3,5},{1},{0,1,3,5},{0,3,5},{1},{{5.f,2},{5.f,4}}};
    PacketOptions o{false,false,true,true,true,true,0};
    auto check=[&](MeshPass pass,std::vector<unsigned> expected) {
        const auto& r=w.serial(cache,key,v,pass,o);
        CHECK(r.complete && r.metrics.draws==expected.size() && r.metrics.cache_hits==1);
        for(std::size_t i=0;i<expected.size();++i) {
            CHECK(r.packets[i].batch==expected[i] && r.packets[i].ordinal==i);
            CHECK(r.packets[i].start==pin->meshes[expected[i]].start);
            CHECK(r.packets[i].count==pin->meshes[expected[i]].count);
            CHECK(r.packets[i].geometry==42);
        }
        auto reference=r.packets;
        TestPool pool;
        for(int i=0;i<20;++i) {
            auto& p=w.parallel(pool,cache,key,v,pass,o);
            CHECK(p.complete && p.packets==reference);
        }
    };
    check(MeshPass::ssao_depth,{0,3,5,1});
    auto& ssao=w.serial(cache,key,v,MeshPass::ssao_depth,o);
    CHECK(ssao.packets[0].state.stream==PacketStream::positions);
    CHECK(ssao.packets[3].state.shader==PacketShader::shadow_cutout);
    CHECK(ssao.packets[3].state.stream==PacketStream::full);
    check(MeshPass::prepass,{0,3,5});
    check(MeshPass::opaque,{0,1,3,5}); // decal order is not material-sorted
    check(MeshPass::transparent,{4,2});
    check(MeshPass::shadow,{0,3,5,1});
    o.depth_stream=false; o.depth_lean=false;
    check(MeshPass::ssao_depth,{0,1,3,5});
    check(MeshPass::shadow,{0,1,3,5});
    o.depth_lean=true; check(MeshPass::ssao_depth,{0,3,5,1});
    o.ssao=false; check(MeshPass::ssao_depth,{});
    o.prepass=false; check(MeshPass::prepass,{});
    o.visual=true; o.valorant=true;
    auto& visual=w.serial(cache,key,v,MeshPass::opaque,o);
    CHECK(visual.complete && visual.packets.back().material==2 &&
          visual.packets.back().state.valorant);
    o.visual=false; o.valorant=false;
    std::stop_source stop; stop.request_stop();
    CHECK(!w.serial(cache,key,v,MeshPass::opaque,o,stop.get_token()).complete);
    v.complete=false;
    CHECK(!w.serial(cache,key,v,MeshPass::opaque,o).complete);
    v.complete=true;
    CHECK(!w.serial(cache,Key{8,1},v,MeshPass::opaque,o).complete);
    v.opaque.push_back(9999);
    CHECK(!w.serial(cache,key,v,MeshPass::opaque,o).complete);
    v.opaque.pop_back();
    v.transparent.emplace_back(std::numeric_limits<float>::quiet_NaN(),2);
    CHECK(!w.serial(cache,key,v,MeshPass::transparent,o).complete);
    v.transparent.pop_back();
    o.revision=1;
    CHECK(w.serial(cache,key,v,MeshPass::opaque,o).metrics.cache_misses==1);
    o.revision=0;
    cache.invalidate();
    CHECK(!cache.current(pin) && pin->meshes.size()==6);
    CHECK(!w.serial(cache,key,v,MeshPass::opaque,o).complete);
    // New map generation and large map exercise deterministic slot reuse.
    key={8,2}; v=Visible{key}; meshes.assign(10001,{0,3,43,solid,solid});
    v.opaque.resize(meshes.size()); std::iota(v.opaque.begin(),v.opaque.end(),0);
    cache.publish(2,0,meshes); w.reserve(meshes.size());
    auto reference=w.serial(cache,key,v,MeshPass::opaque,o).packets;
    TestPool pool;
    auto& big=w.parallel(pool,cache,key,v,MeshPass::opaque,o);
    CHECK(big.complete && big.packets==reference && big.metrics.state_runs==1);
#if defined(AV_PACKET_POOL)
    JobPoolConfig cfg;
    cfg.workers=2; cfg.min_grain=64; cfg.inline_threshold=0;
    RenderJobPool real_pool(cfg);
    auto& actual=w.parallel(real_pool,cache,key,v,MeshPass::opaque,o);
    CHECK(actual.complete && actual.packets==reference);
#endif
#if defined(AV_PACKET_CONTRACTS) && defined(AV_PACKET_VISIBILITY)
    FrameKey frame{9,{1,2,3}};
    FrameCancellation lifetime(frame);
    MeshPacketCache<Generation> actual_cache;
    actual_cache.publish(frame.generation,0,meshes);
    MeshPacketWorkspace<FrameKey,Generation> actual_workspace;
    VisibilityResult<FrameKey> actual_visibility;
    actual_visibility.key=frame;
    actual_visibility.complete=true;
    actual_visibility.opaque=v.opaque;
    const auto& result=actual_workspace.serial(actual_cache,frame,actual_visibility,
        MeshPass::opaque,o,lifetime.token());
    CHECK(result.complete && can_publish(lifetime,result.key,frame));
    CHECK(result.packets==reference);
    lifetime.cancel();
    CHECK(!can_publish(lifetime,result.key,frame));
#endif
    v.opaque.clear();
    CHECK(w.parallel(pool,cache,key,v,MeshPass::opaque,o).complete);
    std::cout << "mesh packet fixtures passed\n";
}
