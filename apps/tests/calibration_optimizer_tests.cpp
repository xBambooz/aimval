// SPDX-License-Identifier: MIT
// All observations and evidence-tagged gate inputs here are fabricated fixtures.
// Passing these tests cannot establish physical accuracy or hardware capability.
#include "../../engine/calibration/optimizer/scoring.hpp"
#include <cstdlib>
#include <iostream>
using namespace av::calibration;
using namespace av::calibration::optimizer;
static void check(bool yes,const char* name) {
    if(!yes) { std::cerr<<"FAIL "<<name<<"\n"; std::exit(1); }
}
static Policy policy() {
    Policy p;
    p.version=1; p.preregistered=true;
    p.speed_target_ms=100; p.consistency_scale_ms=10;
    p.reversal_target_ms=100; p.peek_target_m=.1;
    p.min_delta=.01; p.max_missing=.1; p.max_accidental=.1;
    p.max_failure=.2; p.tail_margin_ms=5; p.max_drift=.05;
    p.transfer_margin=.05; p.confidence=.95; p.min_pairs=3;
    p.bootstrap_draws=1000; p.bootstrap_seed=42;
    auto pair=[&](CueKind k,Action a,Action b,unsigned n,bool shoot=true) {
        for(unsigned i=0;i<n;++i) {
            p.slots.push_back({unsigned(p.slots.size()+1),k,a,shoot,k==CueKind::diagonal?Action::left:Action::unbound});
            p.slots.push_back({unsigned(p.slots.size()+1),k,b,shoot,k==CueKind::diagonal?Action::right:Action::unbound});
        }
    };
    for(unsigned i=0;i<6;++i) pair(CueKind::reversal,Action::left,Action::right,1,i%2!=0);
    for(auto k:{CueKind::release_stop,CueKind::micro_peek,CueKind::wide_peek})
        pair(k,Action::left,Action::right,1);
    pair(CueKind::forward_backward,Action::forward,Action::backward,1,false);
    pair(CueKind::diagonal,Action::forward,Action::backward,1,false);
    return p;
}
static Block block(const Policy& p,unsigned latency,std::uint64_t id=1) {
    Block b; b.pair_id=id; b.seed=id+100; b.context="synthetic fixture";
    b.evidence=Evidence::synthetic; b.capture_complete=true; b.final_block=true;
    for(auto s:p.slots) {
        Observation x;
        x.slot=s.id; x.cue_id=s.id; x.invalid=InvalidReason::none;
        x.valid=true; x.expects_shot=s.expects_shot;
        x.kind=s.kind; x.direction=s.direction; x.secondary=s.secondary;
        x.cue_time=TimeNs(s.id)*1'000'000'000;
        x.edge_time=*x.cue_time+10'000'000;
        x.window.entry=*x.edge_time+TimeNs(latency)*1'000'000;
        x.window.exit=*x.window.entry+40'000'000;
        if(s.expects_shot) x.shot_time=*x.window.entry+10'000'000;
        x.shot_eligible=true; x.signed_velocity_mps=0.1;
        x.movement_error_deg=.1; x.weapon_base_error_deg=.2;
        x.reversal_ms=double(latency); x.stopping_distance_m=.05;
        x.overshoot_m=.05; x.hit=true; x.analog_depth_um=100.;
        b.attempts.push_back(x);
    }
    for(unsigned i=0;i<2;++i) {
        Observation control; control.slot=0; control.cue_id=2000+i;
        control.valid=true; control.invalid=InvalidReason::none;
        b.attempts.push_back(control);
    }
    return b;
}
int main() {
    auto p=policy(); check(valid_policy(p),"fixture policy");
    check(!valid_policy(Policy{}),"unfrozen policy blocked");
    auto a=block(p,70),b=block(p,30);
    auto sa=score(a,p),sb=score(b,p);
    check(sa.complete&&sb.complete&&sa.reliable&&sb.reliable,"complete balanced blocks");
    check(sb.score>sa.score&&sb.score==score(b,p).score,"deterministic improvement");
    check(sb.measurements.front().cue_to_entry_ms==40&&
          sb.measurements.front().edge_to_entry_ms==30&&
          sb.measurements.front().window_ms==40&&
          sb.measurements.at(6).shot_from_center_ms==-10,"raw times");
    auto control=b;
    Observation rest; rest.slot=0; rest.cue_id=999; rest.invalid=InvalidReason::accidental_input;
    control.attempts.insert(control.attempts.begin(),rest);
    check(score(control,p).complete&&!score(control,p).reliable,"control failure veto");
    auto mismatched=b; mismatched.attempts.at(p.slots.size()-1).secondary=Action::left;
    check(!score(mismatched,p).complete,"changed diagonal rejected");
    auto noanalog=b;
    for(auto& x:noanalog.attempts) { x.analog_depth_um.reset(); x.hit=false; }
    check(score(noanalog,p).score==sb.score&&score(noanalog,p).analog_available==0,
          "analog and mouse hit do not change digital score");
    auto noShot=b;
    noShot.attempts.at(6).shot_time.reset();
    check(score(noShot,p).score<sb.score,"missing shot does not reward waiting");
    auto late=b;
    late.attempts.at(6).shot_time=late.attempts.at(6).window.exit;
    check(score(late,p).score<sb.score,"exit boundary ineligible");
    auto bad=b; bad.attempts.front().window.censored=true;
    check(!score(bad,p).complete,"missing window blocks completeness");
    bad=b; bad.attempts.push_back(bad.attempts.front());
    check(!score(bad,p).complete,"duplicate slot rejected");
    bad=b; bad.capture_complete=false;
    check(!score(bad,p).complete,"capture loss blocked");
    bad=b; auto failed=bad.attempts.front();
    failed.cue_id=1000; failed.valid=false; failed.invalid=InvalidReason::accidental_input;
    bad.attempts.insert(bad.attempts.begin(),failed);
    auto retry=score(bad,p);
    check(retry.complete&&retry.accidental==1&&retry.score<sb.score,"retry penalty");
    bad.attempts.insert(bad.attempts.begin(),failed);
    check(!score(bad,p).complete,"duplicate cue rejected");
    auto warm=b; auto ignored=warm.attempts.front(); ignored.warmup=true;
    warm.attempts.insert(warm.attempts.begin(),ignored);
    check(score(warm,p).score==sb.score,"warmup excluded");
    auto uneven=p; uneven.slots.pop_back();
    check(!valid_policy(uneven),"opposite direction quota imbalance");
    check(compare({},p).outcome==Outcome::benchmark_only,"benchmark mode");
    std::vector<Paired> pairs;
    std::vector<TransferPair> map,free;
    for(unsigned i=1;i<=3;++i) {
        auto base=block(p,70,i),candidate=block(p,30,i);
        base.profile_id="baseline"; candidate.profile_id="candidate";
        pairs.push_back({base,candidate});
        MapContext context{"map","scenario","bot","rifle",i,1,1};
        map.push_back({i,i,context,context,.5,.55,Evidence::manual_self_report,true,true,"baseline","candidate"});
        free.push_back(map.back());
    }
    check(compare(pairs,p,map,free,Mode::manual).outcome==Outcome::inconclusive,
          "synthetic cannot recommend");
    // Deliberate synthetic gate fixtures; labels only exercise the comparator.
    for(auto& pair:pairs) {
        pair.baseline.evidence=pair.candidate.evidence=Evidence::manual_self_report;
        pair.baseline.physical=pair.candidate.physical=true;
    }
    auto c=compare(pairs,p,map,free,Mode::manual);
    check(c.outcome==Outcome::recommend_candidate&&c.interval&&c.interval->lower>p.min_delta,
          "all comparator gates pass in fabricated fixture");
    auto again=compare(pairs,p,map,free,Mode::manual);
    check(again.interval&&again.interval->lower==c.interval->lower&&
          again.interval->upper==c.interval->upper,"bootstrap deterministic");
    check(compare(pairs,p,{},free,Mode::manual).outcome==Outcome::inconclusive,
          "missing map transfer blocks");
    auto worse=map; for(auto& t:worse) t.candidate=0;
    check(!compare(pairs,p,worse,free,Mode::manual).transfer_pass,"worse transfer veto");
    auto tie=pairs; for(auto& pair:tie) { pair.candidate=pair.baseline; pair.candidate.profile_id="candidate"; }
    check(compare(tie,p,map,free,Mode::manual).outcome==Outcome::inconclusive,"tie no change");
    auto asym=pairs;
    for(auto& pair:asym) {
        for(auto& x:pair.candidate.attempts) {
            if(!x.slot||p.slots.at(x.slot-1).direction!=Action::left) continue;
            *x.window.entry+=90'000'000; *x.window.exit+=90'000'000;
            if(x.shot_time) *x.shot_time+=90'000'000;
        }
    }
    check(!compare(asym,p,map,free,Mode::manual).reliability_pass,"directional tail veto");
    auto drift=pairs; drift[0].baseline=block(p,250,1);
    drift[0].baseline.evidence=Evidence::manual_self_report; drift[0].baseline.physical=true; drift[0].baseline.profile_id="baseline";
    check(!compare(drift,p,map,free,Mode::manual).drift_pass,"drift gate");
    auto unmatched=pairs; ++unmatched[0].candidate.seed;
    check(!compare(unmatched,p,map,free,Mode::manual).interval,"unmatched block blocked");
    std::cout<<"Agent 08 synthetic scoring fixtures PASS\n";
}
