#include "agents/pose_batch.hpp"
#include "agents/carried_body_pose.hpp"
#include <array>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::cerr << "failed: " << #x << " line " << __LINE__ << '\n'; std::abort(); } } while(false)
struct Key { unsigned frame, map, skin; bool operator==(const Key&) const = default; };
struct Input { unsigned id; std::uint64_t born; float pose; bool available; };
struct Output { float transform, socket; };
struct Range {
    std::size_t begin, end;
    std::stop_token stop;
    bool stop_requested() const { return stop.stop_requested(); }
};
struct Metrics { bool cancelled; };
struct Dispatch {
    bool parallel;
    template<class F> Metrics operator()(std::size_t n, F&& f, std::stop_token stop) const {
        if (parallel && n > 1) {
            std::jthread worker([&]{ f(Range{0,n/2,stop}); });
            f(Range{n/2,n,stop});
        } else f(Range{0,n,stop});
        return {stop.stop_requested()};
    }
};
// The real key's contents are irrelevant to the presentation policy.
namespace av::agents { struct BodyPoseKey {}; }
int main() {
    {
        av::agents::CarriedBodyPosePolicy policy;
        auto first = std::make_shared<av::agents::BodyPoseKey>();
        auto second = std::make_shared<av::agents::BodyPoseKey>();
        CHECK(policy.allow_shared(false, true, first)); // fresh authoritative action
        CHECK(policy.allow_shared(true, false, first)); // held planted idle
        CHECK(!policy.allow_shared(true, true, first)); // held reload/fire/equip
        CHECK(!policy.allow_shared(true, false, first)); // no stale action pose after fade
        CHECK(!policy.allow_shared(true, false, {})); // temporary movement/local fallback
        CHECK(!policy.allow_shared(true, false, first)); // same held key still invalid
        CHECK(policy.allow_shared(false, true, second)); // fresh authority restores
        CHECK(policy.allow_shared(true, false, second)); // normal idle hold
        CHECK(!policy.allow_shared(true, true, second));
        CHECK(policy.allow_shared(false, false, second)); // death/result hold
        policy.reset();
        CHECK(policy.allow_shared(true, false, second)); // actor life reset
    }
    av::agents::PoseBatch<Key, Input, Output> serial(16), parallel(16);
    std::array<Input, 5> inputs{{{1,1,.5f,true},{2,2,1.f,true},
        {3,1,3.f,false},{4,2,-1.f,true},{5,1,0.f,true}}};
    auto compute = [](const Input& i, Output& o) {
        if (!i.available) return false;
        o = {i.pose * 2.f, i.pose + 1.f}; return true;
    };
    for (unsigned frame=1; frame<=100; ++frame) {
        // Synthetic resolved inputs change across transitions and weapon swaps.
        inputs[0].pose += .125f;
        inputs[1].born = frame;
        Key key{frame, 1 + frame/40, 1 + frame/5};
        auto a = serial.prepare(key, inputs, Dispatch{false}, compute);
        auto b = parallel.prepare(key, inputs, Dispatch{true}, compute);
        CHECK(a.completed == 4 && b.completed == 4 && !b.cancelled);
        auto s=serial.results(key), p=parallel.results(key);
        CHECK(s.size()==5 && p.size()==5);
        for (std::size_t i=0;i<s.size();++i) {
            CHECK(s[i].id==p[i].id && s[i].born==p[i].born && s[i].ready==p[i].ready);
            if (s[i].ready) CHECK(s[i].value.transform==p[i].value.transform &&
                                  s[i].value.socket==p[i].value.socket);
        }
        CHECK(parallel.results(Key{frame, key.map+1,key.skin}).empty());
        CHECK(parallel.results(Key{frame, key.map,key.skin+1}).empty());
        CHECK(parallel.results(Key{frame+1,key.map,key.skin}).empty());
    }
    const Key key{101,4,4};
    CHECK(parallel.prepare(key, std::span<const Input>(inputs).first(1), Dispatch{true}, compute).completed==1);
    CHECK(parallel.results(key).size()==1);
    std::stop_source stop;
    stop.request_stop();
    CHECK(parallel.prepare(key,inputs,Dispatch{true},compute,stop.get_token()).cancelled);
    CHECK(parallel.results(key).empty());
    std::stop_source during;
    auto stop_compute = [&](const Input& i, Output& o) { during.request_stop(); return compute(i,o); };
    CHECK(parallel.prepare(key,inputs,Dispatch{false},stop_compute,during.get_token()).cancelled);
    CHECK(parallel.results(key).empty());
    inputs[1].id=inputs[0].id;
    bool rejected=false;
    try { parallel.prepare(key,inputs,Dispatch{true},compute); }
    catch(const std::invalid_argument&) { rejected=true; }
    CHECK(rejected && parallel.results(key).empty());
    inputs[1].id=2;
    auto fail=[](const Input&,Output&)->bool { throw std::runtime_error("fixture"); };
    rejected=false;
    try { parallel.prepare(key,inputs,Dispatch{false},fail); }
    catch(const std::runtime_error&) { rejected=true; }
    CHECK(rejected && parallel.results(key).empty());
    CHECK(parallel.prepare(key,{},Dispatch{true},compute).completed==0);
    parallel.invalidate();
    CHECK(parallel.results(key).empty());
    std::cout << "Synthetic pose batch checks passed\n";
}
