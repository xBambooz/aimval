#include "av/render/vfx_cpu_preparation.hpp"
#include <cstdlib>
#include <iostream>
#include <thread>

using namespace av::vfx_cpu;
static void check(bool condition) {
    if (!condition) { std::cerr << "VFX CPU fixture failed\n"; std::abort(); }
}
static bool equal(const MapDraw& a, const MapDraw& b) {
    return a.position == b.position && a.age == b.age &&
           a.depth == b.depth && a.emitter == b.emitter;
}
static std::vector<MapDraw> reference(const std::vector<MapEmitter>& emitters,
                                     float seconds, float density, Point eye, Point forward) {
    std::vector<MapDraw> draws;
    if (!(density > 0)) return draws;
    for (unsigned i = 0; i < emitters.size(); ++i) {
        const auto& data = emitters[i];
        const auto append = [&](float age) {
            MapDraw draw{data.position, age, 0, i};
            for (std::size_t axis = 0; axis < 3; ++axis) {
                draw.position[axis] += data.velocity[axis] * age;
                draw.depth += (draw.position[axis] - eye[axis]) * forward[axis];
            }
            draws.push_back(draw);
        };
        if (data.card) append(0);
        else {
            const float period = 1 / (data.rate * (std::min)(density, 1.0f));
            const float first_age = std::fmod(seconds, period);
            for (float age = first_age; age < data.lifetime; age += period) append(age);
        }
    }
    std::stable_sort(draws.begin(), draws.end(), [](auto a, auto b){return a.depth > b.depth;});
    return draws;
}
static std::vector<MapDraw> split(const std::vector<MapEmitter>& emitters,
                                  float seconds, float density, Point eye, Point forward) {
    std::vector<MapDraw> a,b;
    const auto mid = emitters.size()/2;
    auto range = [&](std::size_t begin, std::size_t end, auto& out){
        for (auto i = begin; i < end; ++i)
            append_map_emitter(emitters[i], static_cast<unsigned>(i), seconds, density, eye, forward, out);
    };
    std::thread worker([&]{range(mid,emitters.size(),b);});
    range(0,mid,a);
    worker.join();
    a.insert(a.end(),b.begin(),b.end());
    sort_map_draws(a);
    return a;
}
int main() {
    const MapEmitter card{{1,2,3},{},0,0,true};
    const MapEmitter mesh{{1,2,3},{0,0,1},4,2,false};
    std::vector<MapEmitter> many{card,card,mesh,mesh};
    for (int i=0; i<64; ++i) many.push_back(i%2?card:mesh);
    for (auto emitters : {std::vector<MapEmitter>{}, std::vector<MapEmitter>{mesh},many})
        for (float density : {0.f, .25f, 1.f, 2.f, 0.f, 1.f})
            for (float seconds : {0.f,.125f,17.f}) {
                auto a=reference(emitters,seconds,density,{1,0,0},{0,0,1});
                auto b=split(emitters,seconds,density,{1,0,0},{0,0,1});
                check(a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),equal));
            }
    auto ties=split({card,card},0,1,{},{0,0,1});
    check(ties.size()==2 && ties[0].emitter==0 && ties[1].emitter==1);
    // New map input must replace previous data, not append stale draws.
    check(split({},0,1,{},{0,0,1}).empty());
    check(ground_caster({64,0,0},2,false,{}).has_value());
    check(!ground_caster({64.01f,0,0},2,false,{}));
    check(!ground_caster({1,0,0},2,true,{}));
    check(ground_caster({1,2,3},.5f,false,{}).value()==std::array<float,4>{1,2,3,.5f});
    ParticleInput p{{1,2,3},{2,4,6},.5f,1.f,-8.f,2.f,4.f,{1,1,1,1},1,2,.375f,4};
    auto d=prepare_particle(p);
    check(d.position==Point{2,3,6} && d.size==3 && d.spin==2 && d.life==.5f && d.seed==.375f && d.tint[3]==1);
    p.mode=1; d=prepare_particle(p);
    check(d.seed==0 && d.life==1 && d.tint[3]==.25f);
    p.age=p.life; check(prepare_particle(p).tint[3]==0);
    p.life=0; check(prepare_particle(p).tint[3]==0);
    av::SpatialLightingIndex index;
    av::SpatialLightingSample s;
    s.position={0,0,0}; s.valid=true; s.confidence=1;
    s.irradiance={1,2,3}; s.provenance=av::SpatialLightingProvenance::baked_surface_approximation;
    index.add(s);
    const auto visible=[](const Point&,const Point&){return true;};
    const std::array<Point,3> positions{{{0,0,0},{1,0,0},{100,0,0}}};
    std::array<av::SpatialLightingSample,3> out{};
    auto input=std::span<const Point>(positions);
    auto output=std::span<av::SpatialLightingSample>(out);
    std::thread worker([&]{sample_lighting_range(index,input.subspan(1),output.subspan(1),visible);});
    sample_lighting_range(index,input.first(1),output.first(1),visible);
    worker.join();
    for (std::size_t i=0;i<positions.size();++i) {
        auto expected=index.sample(positions[i],visible);
        check(out[i].valid==expected.valid && out[i].irradiance==expected.irradiance &&
              out[i].confidence==expected.confidence && out[i].position==expected.position);
    }
    check(out[0].valid && out[1].valid && !out[2].valid);
    std::cout << "phase 06 CPU fixtures passed\n";
}
