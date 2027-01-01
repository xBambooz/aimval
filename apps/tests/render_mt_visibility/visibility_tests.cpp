#include "av/render/render_mt/visibility.hpp"
#include "../../../engine/render/src/map_lit_runs.hpp"
#include <limits>
#if __has_include("av/render/render_mt/render_jobs.hpp")
#include "av/render/render_mt/render_jobs.hpp"
#define HAS_PHASE02 1
#endif
#if __has_include("av/render/render_mt/contracts.hpp")
#include "av/render/render_mt/contracts.hpp"
#define HAS_PHASE00 1
#endif
#include <array>
#include <cmath>
#include <iostream>
#include <random>
#include <source_location>
#include <string>
#include <stdexcept>
#include <thread>

using namespace av::render_mt;
#ifdef HAS_PHASE00
using Key = FrameKey;
Key key(unsigned n) { return {n, {1, 2, 3}}; }
#else
using Key = unsigned;
Key key(unsigned n) { return n; }
#endif

void check(bool valid, std::source_location at = std::source_location::current()) {
    if (!valid) throw std::runtime_error("visibility check failed at line " + std::to_string(at.line()));
}
struct Box { std::array<float, 3> center, extent; };
struct Camera { std::array<float, 3> eye; Box frustum; };
struct Ops {
    bool caster_intersects(const Box& a, const Box& b) const {
        for (int i=0;i<3;++i)
            if (std::abs(a.center[i]-b.center[i]) > a.extent[i]+b.extent[i]) return false;
        return true;
    }
    bool near_eye(const Box& b,const Camera& c,float r) const {
        float s=0;
        for (int i=0;i<3;++i) {
            float d=std::max(0.f,std::abs(b.center[i]-c.eye[i])-b.extent[i]);
            s+=d*d;
        }
        return s<=r*r;
    }
    bool frustum_intersects(const Box& b,const Camera& c) const {
        return caster_intersects(b,c.frustum);
    }
    float distance(const Box& b,const Camera& c) const { return b.center[2]-c.eye[2]; }
};
// Adds the tiny-cull-v1 hook: projected size is scale * extent.x / distance.
struct TinyOps : Ops {
    float screen_pixels(const Box& b,const Camera& c,float scale) const {
        float s=0;
        for (int i=0;i<3;++i) { const float d=b.center[i]-c.eye[i]; s+=d*d; }
        return scale*b.extent[0]/std::max(0.1f,std::sqrt(s));
    }
};

// Test-only dispatcher: reverse completion order and genuinely concurrent
// disjoint ranges; never used by runtime. Phase 02 pool gets its own sweep
// automatically when its header is present on the integration branch.
struct ReverseRanges {
    struct Metrics { bool cancelled; };
    struct Range {
        std::size_t begin,end;
        std::stop_token token;
        bool stop_requested() const { return token.stop_requested(); }
    };
    template<class F> Metrics parallel_for(std::size_t n,F f,std::stop_token token) {
        std::vector<std::jthread> lanes;
        for (std::size_t end=n;end;) {
            auto begin=end>64?end-64:0;
            lanes.emplace_back([=,&f]{ f(Range{begin,end,token}); });
            end=begin;
        }
        lanes.clear();
        return {token.stop_requested()};
    }
};
struct CancelAfterFirstRange {
    std::stop_source source;
    template<class F> ReverseRanges::Metrics parallel_for(std::size_t n,F f,std::stop_token token) {
        f(ReverseRanges::Range{0,std::min<std::size_t>(n,1),token});
        source.request_stop();
        return {true};
    }
};
using Batch=VisibilityBatch<Box>;
using Input=VisibilityInput<Key,Box,Camera>;

void equal(const VisibilityResult<Key>& a,const VisibilityResult<Key>& b) {
    check(a.complete && b.complete && a.key==b.key);
    check(a.opaque==b.opaque && a.solid_depth==b.solid_depth &&
          a.cutout_depth==b.cutout_depth && a.transparent==b.transparent &&
          a.shadow_all==b.shadow_all && a.shadow_solid==b.shadow_solid &&
          a.shadow_cutout==b.shadow_cutout);
    check(a.counts.pvs_hidden==b.counts.pvs_hidden &&
          a.counts.frustum_hidden==b.counts.frustum_hidden &&
          a.counts.near_eye==b.counts.near_eye &&
          a.counts.color_candidates==b.counts.color_candidates &&
          a.counts.shadow_candidates==b.counts.shadow_candidates &&
          a.counts.tiny_hidden==b.counts.tiny_hidden);
}
Batch batch(float x,float y,float z,std::vector<unsigned> bits,VisibilityMaterial m) {
    return {{{x,y,z},{1,1,1}},std::move(bits),m,m};
}

void lit_runs_fixture() {
    using namespace av::map_detail;
    const std::vector<LitBatch> batches{
        {0,3,1,true}, {3,6,1,true}, {9,3,2,true}, {12,3,2,false},
        {15,3,2,true}, {21,3,2,true}, {24,4,2,true}, {28,0,2,true},
        {28,3,2,true}, {31,3,2,true},
        {(std::numeric_limits<unsigned>::max)()-2,3,2,true}
    };
    std::vector<unsigned> order;
    for (unsigned i=0;i<batches.size();++i) order.push_back(i);
    std::vector<LitRun> runs;
    submit_lit_runs(order,[&](unsigned i){return batches[i];},
        [&](const LitRun& r){runs.push_back(r);});
    check(runs.size()==9);
    check(runs[0].start==0 && runs[0].count==9 && runs[0].logical_batches==2);
    check(runs[1].material==2 && runs[1].logical_batches==1);
    check(runs[2].first_batch==3 && runs[2].logical_batches==1);
    check(runs[3].first_batch==4 && runs[4].first_batch==5);
    check(runs[5].count==4 && runs[6].count==0);
    check(runs[7].start==28 && runs[7].count==6 && runs[7].logical_batches==2);
    check(runs[8].first_batch==10 && runs[8].logical_batches==1);

    std::mt19937 rng(7319);
    // Exact index/material sequence differential: no culling gaps, order changes
    // or barriers may be crossed by an aggregated DrawIndexed.
    for (unsigned trial=0;trial<200;++trial) {
        std::vector<LitBatch> input;
        std::vector<unsigned> indices;
        unsigned start=0;
        for (unsigned i=0;i<512;++i) {
            const unsigned count=3*(1+rng()%8);
            input.push_back({start,count,i/16,rng()%7!=0});
            if (rng()%4!=0) indices.push_back(i);
            start+=count;
        }
        std::vector<std::pair<unsigned,unsigned>> expected,actual;
        for (auto i:indices)
            for (unsigned k=0;k<input[i].count;++k)
                expected.emplace_back(input[i].start+k,input[i].material);
        unsigned logical=0;
        submit_lit_runs(indices,[&](unsigned i){return input[i];},[&](const LitRun& run){
            logical+=run.logical_batches;
            for (unsigned k=0;k<run.count;++k) actual.emplace_back(run.start+k,run.material);
        });
        check(logical==indices.size() && actual==expected);
    }
}

int main() {
    try {
        lit_runs_fixture();
        Ops ops;
        VisibilityWorkspace<Key> serial, parallel;
        ReverseRanges reverse;
        std::array<unsigned char,1> mask{1};
        VisibilityMaterial solid{false,false,true},cutout{false,true,true},blend{true,false,false};
        std::vector<Batch> batches{
            batch(0,3,0,{1},solid), // eye-height conservative override, exact radius boundary
            batch(5,3,0,{1},solid), // PVS hidden, independent shadow
            batch(5,0,0,{1},solid), // forced extra
            batch(11,0,0,{0},solid), // frustum edge inclusive
            batch(12,0,0,{0},solid), // outside frustum
            batch(3,0,4,{},blend), // no bits
            batch(3,0,4,{99},cutout), // unknown bit
            batch(3,0,4,{},blend) // equal transparent depth
        };
        Box caster{{0,0,0},{100,100,100}};
        std::vector<Box> light; for (const auto& b:batches) light.push_back(b.box);
        Input in{key(1),batches,mask,{{0,0,0},{{0,0,0},{10,10,10}}},2,2,false,true,&caster,light};
        auto a=serial.serial(in,ops);
        check(a.complete && a.opaque==std::vector<unsigned>({0,2,3,6}));
        check(a.solid_depth==std::vector<unsigned>({0,2,3}));
        check(a.cutout_depth==std::vector<unsigned>({6}));
        check(a.transparent==std::vector<std::pair<float,unsigned>>({{4.f,5},{4.f,7}}));
        check(a.shadow_all==std::vector<unsigned>({0,1,2,3,4,6}));
        check(a.counts.pvs_hidden==1 && a.counts.frustum_hidden==1 && a.counts.near_eye==1);
        equal(a,parallel.parallel(reverse,in,ops));
        in.extra_batch=4; // forced bypasses PVS, not frustum
        a=serial.serial(in,ops); check(a.counts.frustum_hidden==1);
        in.mask={}; a=serial.serial(in,ops);
        check(a.counts.pvs_hidden==0 && a.counts.near_eye==0);
        in.visual_enabled=true; batches[6].visual=blend;
        a=serial.serial(in,ops); check(a.cutout_depth.empty() && a.transparent.size()==3);
        in.caster_box=&caster; in.light_bounds={};
        check(!serial.serial(in,ops).complete);
        in.light_bounds=light;
        CancelAfterFirstRange interrupted;
        const auto& cancelled=parallel.parallel(interrupted,in,ops,interrupted.source.get_token());
        check(!cancelled.complete && cancelled.opaque.empty() && cancelled.shadow_all.empty());
        Box narrow{{0,3,0},{1,1,1}};
        in.caster_box=&narrow;
        a=serial.serial(in,ops);
        check(a.shadow_all==std::vector<unsigned>({0}));
        in.caster_box=&caster;
        std::stop_source stop; stop.request_stop();
        check(!parallel.parallel(reverse,in,ops,stop.get_token()).complete);
        in.batches={}; in.light_bounds={};
        check(serial.serial(in,ops).complete && serial.serial(in,ops).opaque.empty());
        std::mt19937 rng(1337);
        std::uniform_real_distribution<float> pos(-50,50);
        batches.clear(); light.clear();
        for (unsigned i=0;i<1024;++i) {
            batches.push_back(batch(pos(rng),pos(rng),pos(rng),{i%11},i%3==0?blend:i%3==1?cutout:solid));
            light.push_back(batches.back().box);
        }
        serial.reserve(batches.size()); parallel.reserve(batches.size());
        in.batches=batches; in.light_bounds=light; in.mask=mask;
#ifdef HAS_PHASE02
        JobPoolConfig cfg; cfg.workers=3; cfg.inline_threshold=32;
        RenderJobPool pool(cfg);
#endif
        for (unsigned n=0;n<128;++n) {
            in.key=key(n+2);
            in.camera.eye={pos(rng),pos(rng),pos(rng)};
            in.camera.frustum.center=in.camera.eye;
            in.extra_batch=int(n);
            in.shadow_requested=n%2==0;
            in.visual_enabled=n%3==0;
            a=serial.serial(in,ops);
            equal(a,parallel.parallel(reverse,in,ops));
#ifdef HAS_PHASE02
            equal(a,parallel.parallel(pool,in,ops));
#endif
        }
        // Camera-only live workspace drops duplicate depth lists and transfers
        // the ordered camera output by swap, with the same classifications.
        in.shadow_requested=false;
        in.caster_box=nullptr;
        in.camera_lists_only=false;
        a=serial.serial(in,ops);
        in.camera_lists_only=true;
        VisibilityWorkspace<Key> compact;
        compact.reserve(batches.size(), true);
        std::vector<unsigned> moved_opaque{(std::numeric_limits<unsigned>::max)()};
        std::vector<std::pair<float,unsigned>> moved_transparent{{0.f,UINT_MAX}};
        for (unsigned n=0;n<4;++n) {
            const auto& result=compact.parallel(reverse,in,ops);
            check(result.complete && result.opaque==a.opaque && result.transparent==a.transparent);
            check(result.solid_depth.empty() && result.cutout_depth.empty() && result.shadow_all.empty());
            check(result.counts.color_candidates==a.counts.color_candidates);
            check(!compact.take_camera(key(9999),moved_opaque,moved_transparent));
            check(compact.take_camera(in.key,moved_opaque,moved_transparent));
            check(!result.complete && moved_opaque==a.opaque && moved_transparent==a.transparent);
            check(!compact.take_camera(in.key,moved_opaque,moved_transparent));
        }
        in.shadow_requested=true;
        check(!compact.serial(in,ops).complete); // camera-only must not drop requested shadows.
        in.camera_lists_only=false;
        // tiny-cull-v1: hide under 5 px, show again at 6.5 px, never the forced batch.
        {
            TinyOps tiny;
            std::vector<Batch> one{batch(0,0,4,{},solid)};
            std::vector<std::uint8_t> state(1);
            Input t{key(900),one,{},{{0,0,0},{{0,0,0},{10,10,10}}},0,-1,false,false,nullptr,{},state,0};
            const auto run=[&](float px) { t.tiny_scale=px*4; return serial.serial(t,tiny); };
            check(run(5.5f).opaque.size()==1);
            check(run(4.f).counts.tiny_hidden==1 && state[0]==1);
            check(run(5.5f).counts.tiny_hidden==1);
            check(run(7.f).opaque.size()==1 && state[0]==0);
            t.extra_batch=0; check(run(1.f).opaque.size()==1);
            t.extra_batch=-1; t.tiny_state={}; check(run(1.f).opaque.size()==1);
            std::vector<std::uint8_t> serial_state(batches.size()), job_state(batches.size());
            in.shadow_requested=false; in.caster_box=nullptr;
            std::size_t tiny_total=0, drawn_total=0;
            for (unsigned n=0;n<64;++n) {
                in.key=key(1000+n);
                in.camera.eye={pos(rng),pos(rng),pos(rng)};
                in.camera.frustum.center=in.camera.eye;
                in.extra_batch=int(n);
                in.tiny_scale=20.f+float(n%8)*15.f;
                in.tiny_state=serial_state; a=serial.serial(in,tiny);
                const std::vector<std::uint8_t> before=job_state;
                in.tiny_state=job_state; equal(a,parallel.parallel(reverse,in,tiny));
                check(serial_state==job_state);
                tiny_total+=a.counts.tiny_hidden; drawn_total+=a.counts.color_candidates;
#ifdef HAS_PHASE02
                std::vector<std::uint8_t> pooled_state=before;
                in.tiny_state=pooled_state; const auto& pooled=parallel.parallel(pool,in,tiny);
                equal(a,pooled); check(pooled_state==job_state);
#endif
            }
            check(tiny_total>0 && drawn_total>0);
            in.tiny_state={};
        }
#ifdef HAS_PHASE00
        FrameCancellation lifetime(in.key);
        check(can_publish(lifetime,a.key,in.key));
        auto stale=in.key; ++stale.generation.map;
        check(!can_publish(lifetime,a.key,stale));
        lifetime.cancel(); check(!can_publish(lifetime,a.key,in.key));
#endif
        std::cout<<"visibility fixtures passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
