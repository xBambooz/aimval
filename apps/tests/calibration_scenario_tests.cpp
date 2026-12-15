#include <cmath>
// SPDX-License-Identifier: MIT
// Synthetic fixtures only. No engine input injection, native or hardware evidence.
#include <av/sim/calibration_scenarios.hpp>
#include <stdexcept>
#include <iostream>
using namespace av::calibration;
using namespace av::calibration::scenarios;
namespace {
void require(bool condition) { if(!condition) throw std::runtime_error("scenario assertion failed"); }
constexpr TimeNs sec=1'000'000'000ULL;
constexpr Gate safe_gate{true,true,true,false};
void determinism() {
    CorePolicy p;
    const auto a=core_round(42,0,p), b=core_round(42,0,p);
    require(a.size()==24 && b.size()==a.size());
    unsigned left=0,right=0,fire=0,forward=0,back=0;
    for(std::size_t i=0;i<a.size();++i) {
        require(a[i].cue.id==b[i].cue.id && a[i].cue.offset_ns==b[i].cue.offset_ns &&
                a[i].bucket==b[i].bucket && a[i].task==b[i].task && a[i].cue.action==b[i].cue.action);
        require(a[i].cue.offset_ns>=p.min_gap_ns && a[i].cue.offset_ns<=p.max_gap_ns);
        if(a[i].task==Task::reversal) {
            left+=a[i].cue.action==Action::left; right+=a[i].cue.action==Action::right; fire+=a[i].shoot;
        }
        if(a[i].task==Task::forward_backward || a[i].task==Task::diagonal) {
            forward+=a[i].cue.action==Action::forward; back+=a[i].cue.action==Action::backward;
        }
    }
    require(left==6 && right==6 && fire==6 && forward==2 && back==2);
    require(core_round(42,1,p).front().cue.id!=a.front().cue.id);
    p.quotas.reversal=13;
    require(!valid_policy(p));
    try { (void)core_round(42,0,p); } catch(const std::invalid_argument&) { return; }
    require(false);
}
void progress() {
    CorePolicy p;
    CoreTrial trial(7,p);
    require(!trial.next(0,safe_gate));
    bool rejected=false;
    for(TimeNs t=sec;t<220*sec;t+=sec) {
        const auto c=trial.next(t,safe_gate);
        if(c) {
            if(c->bucket!=0 && !rejected) {
                require(trial.finish(c->cue.id,InvalidReason::accidental_input,t)); rejected=true;
            } else require(trial.finish(c->cue.id,InvalidReason::none,t));
            require(!trial.finish(c->cue.id,InvalidReason::none,t));
        }
        if(trial.state()==State::complete) break;
    }
    require(trial.state()==State::complete);
    require(trial.completed().reversal==12 && trial.completed().stop_peek==6 && trial.completed().ws_diagonal==4);
    unsigned failures=0;
    for(const auto& a:trial.attempts()) failures+=!a.valid;
    require(rejected && failures==1 && trial.attempts().size()>24);
    CoreTrial interrupted(7,p,true);
    require(!interrupted.next(0,{true,true,true,true}));
    require(interrupted.state()==State::paused);
    require(!interrupted.resume(1,{false,true,true,false}));
    require(interrupted.resume(sec,safe_gate));
    const auto c=interrupted.next(10*sec,safe_gate);
    require(c.has_value());
    require(!interrupted.next(11*sec,{true,false,true,false}));
    require(interrupted.state()==State::paused && interrupted.attempts().size()==1);
    require(!interrupted.attempts().front().valid && interrupted.attempts().front().warmup);
    interrupted.abort(12*sec); require(interrupted.state()==State::aborted);
    CoreTrial timeout(1,p);
    auto cue=timeout.next(10*sec,safe_gate); require(cue.has_value());
    require(!timeout.finish(cue->cue.id,InvalidReason::none,22*sec));
    require(timeout.state()==State::paused && timeout.attempts().front().invalid==InvalidReason::timeout);
    CoreTrial safety(2,p);
    require(!safety.next(p.safety_timeout_ns,safe_gate)); require(safety.state()==State::paused);
}
void windows() {
    std::array<SimSample,5> s;
    for(unsigned i=0;i<s.size();++i) {
        s[i].tick=i; s[i].consumed_ns=i*10'000'000ULL; s[i].session_id=1;
        s[i].cue_id=5; s[i].weapon_id="vandal"; s[i].missing=false;
        s[i].velocity_x_mps=2.0-double(i); s[i].horizontal_speed_mps=std::abs(s[i].velocity_x_mps);
        s[i].accuracy=(i>=1 && i<=3)?Accuracy::eligible:Accuracy::ineligible;
    }
    const auto w=measure_window(s,0,1,0,0.01);
    require(!w.missing && w.entry_ns==10'000'000ULL && w.exit_ns==40'000'000ULL &&
            w.full_stop_ns==20'000'000ULL && !w.left_censored && !w.right_censored);
    require(w.stopping_distance_m && w.overshoot_m);
    for(auto& sample:s) sample.velocity_x_mps=-sample.velocity_x_mps;
    const auto mirror=measure_window(s,0,-1,0,0.01);
    require(mirror.entry_ns==w.entry_ns && mirror.stopping_distance_m==w.stopping_distance_m &&
            mirror.overshoot_m==w.overshoot_m);
    require(measure_window(std::span(s).first(4),0,-1,0,0.01).right_censored);
    require(measure_window(s,10'000'000ULL,-1,0,0.01).left_censored);
    s[2].accuracy=Accuracy::unknown;
    require(measure_window(s,0,-1,0,0.01).missing);
    s[2].accuracy=Accuracy::eligible; ++s[2].tick;
    require(measure_window(s,0,-1,0,0.01).missing);
    MapContext a{"map","scenario","fixed","rifle",9,2,1}, b=a;
    require(same_map_context(a,b)); ++b.seed; require(!same_map_context(a,b));
}
}
int main() {
    try { determinism(); progress(); windows(); }
    catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
    std::cout<<"calibration scenario synthetic fixtures passed\n";
}
