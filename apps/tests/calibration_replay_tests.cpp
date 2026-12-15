// SPDX-License-Identifier: MIT
#include "../../engine/calibration/replay/virtual_rt.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
using namespace av::calibration;
using namespace av::calibration::replay;
namespace {
void check(bool value,const char* message) {
    if (!value) {std::cerr<<message<<'\n';std::exit(1);}
}
Context context() {
    Context c;
    c.travel=4000;c.top=100;c.bottom=100;c.quantum=10;c.noise=10;
    c.static_hysteresis=100;c.max_gap_ns=2'000'000;c.match_ns=1'000'000;
    c.minimum_edges=2;c.min_precision=0.9;c.min_recall=0.9;c.max_p95_ns=500'000;
    c.session=1;c.device=2;c.provenance="synthetic-um-v1";c.source=Evidence::synthetic;
    c.offline=c.consent=c.initially_released=c.mapping_verified=true;
    c.conflict_clear=c.calibrated_depth=c.known_context=true;
    return c;
}
MovementProfile profile(bool rt=true,bool continuous=true) {
    return {1000,rt,200,200,continuous};
}
std::vector<InputSample> trace(const std::vector<std::array<Micrometers,4>>& rows) {
    std::vector<InputSample> v;std::uint64_t seq=0;
    for (std::size_t t=0;t<rows.size();++t) for (unsigned k=0;k<4;++k) {
        InputSample s;
        s.arrival_ns=t*1'000'000;s.session_id=1;s.session_device_id=2;s.sequence=++seq;
        s.key=movement_keys[k];s.action=action(k);s.depth_kind=DepthKind::measured_um;
        s.measured_depth_um=rows[t][k];s.calibration_provenance="synthetic-um-v1";s.missing=false;
        v.push_back(s);
    }
    return v;
}
std::vector<DigitalEdge> reference(const std::vector<std::pair<unsigned,bool>>& times) {
    std::vector<DigitalEdge> out;std::uint64_t seq=0;
    for(auto [t,down]:times) {
        DigitalEdge e;e.arrival_ns=t*1'000'000ULL;e.session_id=1;e.session_device_id=2;
        e.sequence=++seq;e.key=Key::a;e.action=Action::left;e.down=down;e.missing=false;
        out.push_back(e);
    }
    return out;
}
}
int main() {
    auto c=context();
    auto samples=trace({{0,0,0,0},{0,500,0,0},{0,1100,0,0},{0,1300,0,0},
        {0,1250,0,0},{0,1090,0,0},{0,800,0,0},{0,1010,0,0},
        {0,990,0,0},{0,500,0,0},{0,0,0,0},{0,600,0,0},{0,0,0,0}});
    auto expected=reference({{2,true},{5,false},{7,true},{9,false}});
    auto p=predict(c,profile(),samples);
    check(p.block==Block::none && p.edges.size()==4,"continuous edges");
    auto a=compare(c,p,expected);
    check(a.passes && a.matched==4 && a.p95_abs_ns==0,"independent expected edges");
    auto noncontinuous=predict(c,profile(true,false),samples);
    check(noncontinuous.edges.size()==4 && noncontinuous.edges[3].arrival==8'000'000,
          "noncontinuous resets below AP");
    auto stat=predict(c,profile(false),samples);
    check(stat.edges.size()==4 && stat.edges[1].arrival==6'000'000 &&
          stat.edges[3].arrival==9'000'000,"static hysteresis");
    auto other=trace({{0,0,0,0},{0,4000,0,4000},{0,3950,0,3950},
        {0,3700,0,3700},{0,3900,0,3900},{0,100,0,100}});
    auto both=predict(c,profile(),other);
    check(both.edges.size()==8 && both.edges[0].key==Key::a && both.edges[1].key==Key::d &&
          both.edges[0].down && both.edges[1].down,"opposing keys independent, saturation");
    auto held=trace({{0,0,0,0},{0,1500,0,0},{0,1510,0,0},{0,1490,0,0}});
    check(predict(c,profile(),held).edges.size()==1,"hold and tiny oscillation");
    auto broken=samples;broken[5].depth_kind=DepthKind::normalized;
    check(predict(c,profile(),broken).block==Block::bad_trace,"normalized rejected");
    broken=samples;broken[5].calibration_provenance="";
    check(predict(c,profile(),broken).block==Block::bad_trace,"missing provenance");
    broken=samples;broken[5].sequence=broken[4].sequence;
    check(predict(c,profile(),broken).block==Block::bad_trace,"ordering");
    broken=samples;broken.erase(broken.begin()+4,broken.begin()+16);
    check(predict(c,profile(),broken).block==Block::low_fidelity,"poll gap");
    auto native=c;native.source=Evidence::native_verified;
    check(predict(native,profile(),samples).block==Block::unverified_model,"no native activation");
    auto loss=c;loss.capture.dropped=1;
    check(predict(loss,profile(),samples).block!=Block::none,"loss fail closed");
    auto shifted=expected;for(auto& e:shifted)e.arrival_ns+=800'000;
    check(!compare(c,p,shifted).passes,"residual quality gate");
    auto missed=expected;missed.resize(2);
    check(!compare(c,p,missed).passes,"false and missed edges gate");
    auto missing=evaluate(c,profile(),samples,{},std::array{profile()});
    check(missing.block==Block::no_baseline_edges && missing.neutral_prior,"neutral without baseline");
    auto disabled=profile(false);disabled.rt_press_um=999;
    auto grid=evaluate(c,profile(),samples,expected,
        std::array{profile(),profile(false),disabled},expected);
    check(grid.block==Block::none && grid.candidates.size()==2 && grid.neutral_prior &&
        grid.physical_validation_required && grid.candidates[0].virtual_prior==1.0 &&
        grid.candidates[0].predicted_edge_count==4 && grid.candidates[0].prediction.edges.empty(),
        "canonicalization, synthetic-only prior and bounded storage");
    std::vector<MovementProfile> large(max_candidates+1,profile());
    check(evaluate(c,profile(),samples,expected,large).block==Block::budget,"candidate cap");
    std::vector<std::array<Micrometers,4>> rows(4096);
    for(unsigned i=0;i<rows.size();++i) rows[i][1]=(i%4==1 || i%4==2)?1500:0;
    auto long_trace=trace(rows);
    std::vector<std::pair<unsigned,bool>> times;
    for(unsigned i=1;i<rows.size();i+=4) {times.emplace_back(i,true);times.emplace_back(i+2,false);}
    auto long_ref=reference(times);
    std::vector<MovementProfile> candidates;
    for(int i=0;i<256;++i) candidates.push_back({1000,true,200+i,200,true});
    const auto start=std::chrono::steady_clock::now();
    auto result=evaluate(c,profile(),long_trace,long_ref,candidates);
    const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    check(result.block==Block::none && result.candidates.size()==256,"bounded grid benchmark");
    std::cout<<"Synthetic grid 256 x "<<long_trace.size()<<" samples: "<<ms<<" ms\n";
    GatedPredictor gated;TrialPlan plan;
    auto neutral=gated.predict(plan,samples,expected);
    check(!neutral.conclusive && !neutral.physical_test && !neutral.metrics.score,"shared adapter neutral");
}
