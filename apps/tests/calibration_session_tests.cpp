#include "../../engine/calibration/session/controller.hpp"
#include <cstdlib>
#include <iostream>
#include <set>

using namespace av::calibration;
using namespace av::calibration::session;

#define CHECK(expr) do { if (!(expr)) { std::cerr << "failed line " << __LINE__ << ": " << #expr << '\n'; std::abort(); } } while(false)

FeatureCapability feature(int lo,int hi,int step) {
    FeatureCapability f;f.support=Support::supported;f.min_um=lo;f.max_um=hi;f.step_um=step;return f;
}
DeviceCapabilities caps() {
    DeviceCapabilities c;c.mode=Mode::wooting_verified;c.physical_wasd_mapping_verified=true;
    c.opposing_key_features=ConflictState::clear;c.ap=feature(100,2000,100);
    c.rt_enable.support=Support::supported;c.rt_press=feature(100,900,100);
    c.rt_release=c.rt_press;c.split_rt=Support::supported;c.continuous_rt.support=Support::supported;
    return c; // all invented capability values; not an allowlist.
}
MovementProfile profile(int a=500,int p=300,int r=300,bool continuous=false) {
    return {a,true,p,r,continuous};
}
Snapshot snapshot() {
    Snapshot s;s.complete=true;s.original_slot=1;s.local_integrity_hash="fixture-hash";s.local_recovery_token="fixture-token";
    s.original_keys.fill(profile());s.original_keys[1]=profile(700);return s;
}
TrialPlan setup() {
    TrialPlan p;p.seed=42;p.weapon_id="vandal";p.scenario_id="fixture-arena";p.ruleset_id="fixture-rules";
    p.quotas={12,6,4};p.valid_movement_quota=22;
    p.validation=MapContext{"fixture-map","fixture-duel","fixture-bot","fixture-loadout",0,1,0};
    return p;
}
Consent consent() {Consent c;c.local_capture=true;return c;}
Readback readback(const TrialPlan& p,const Snapshot& s) {
    Readback r;r.complete=true;r.keys=s.original_keys;
    if(p.requested.ap_um) r.keys.fill(p.requested);
    return r;
}
Readback original(const Snapshot& s) {return {s.original_keys,true};}
Metrics metrics(double score=.6) {
    Metrics m;m.score=score;m.valid_movements=22;m.completed_quotas={12,6,4};return m;
}
TrialResult result(const TrialPlan& p,const Snapshot& s,double score=.6) {
    TrialResult r;r.plan=p;r.readback=readback(p,s);r.evidence=Evidence::synthetic;
    r.conclusive=true;r.metrics=metrics(score);return r;
}
double landscape(const Block& b) {
    if(!b.candidate) return .5;
    const auto& p=*b.candidate;
    return 1.0/(1.0+std::abs(p.ap_um.value_or(0)-600)/1000.0+
        std::abs(p.rt_press_um.value_or(300)-300)/1000.0+
        std::abs(p.rt_release_um.value_or(200)-200)/1000.0);
}
void scheduler_tests() {
    auto c=caps();
    CHECK(capability_ok(c));
    CHECK(quantize(c,250,true,250,350,false)==profile(300,300,400));
    auto linked=c;linked.split_rt=Support::unsupported;linked.rt_press=feature(100,900,200);
    linked.rt_release=feature(300,900,300);
    auto q=quantize(linked,500,true,400,800,false);
    CHECK(q&&q->rt_press_um==300&&q->rt_release_um==300);
    linked.rt_release=feature(200,800,200);CHECK(!capability_ok(linked));
    auto unknown=c;unknown.opposing_key_features=ConflictState::unknown;CHECK(pool(unknown).empty());
    auto malformed=c;malformed.ap.step_um=0;CHECK(pool(malformed).empty());
    auto p=profile();p.rt_enabled=false;CHECK(!compatible(p,c));CHECK(compatible(effective_profile(p),c));
    Scheduler a(c,{},123),b(c,{},123);
    std::vector<MovementProfile> searched;
    unsigned baselines=0,broad=0,adaptive=0,finals=0,final_baselines=0;
    std::optional<std::uint64_t> final_seed;
    while(auto x=a.next()) {
        auto y=b.next();CHECK(y&&x->stage==y->stage&&x->seed==y->seed&&x->candidate==y->candidate);
        CHECK(a.next()->seed==x->seed);
        if(x->stage==Stage::baseline) {++baselines;CHECK(!x->candidate);}
        if(x->stage==Stage::broad||x->stage==Stage::adaptive) {
            CHECK(x->candidate&&compatible(*x->candidate,c));
            CHECK(std::find(searched.begin(),searched.end(),*x->candidate)==searched.end());
            searched.push_back(*x->candidate);
            if(x->stage==Stage::broad) ++broad;else ++adaptive;
        }
        if(x->stage==Stage::finalist) {
            ++finals;CHECK(x->transfer);
            if(!final_seed) final_seed=x->seed;
            CHECK(x->seed==*final_seed);
            if(!x->candidate) ++final_baselines;
            else CHECK(std::find(searched.begin(),searched.end(),*x->candidate)!=searched.end());
        }
        auto score=landscape(*x);CHECK(a.record(score));CHECK(b.record(score));
    }
    CHECK(!b.next()&&baselines==2&&broad==4&&adaptive==6&&finals==3&&final_baselines==1);
    CHECK(a.completed()==15&&a.distinct_candidates()==10&&a.coverage_complete());
    CHECK(a.extend());unsigned extra=0;
    while(auto x=a.next()) {CHECK(x->stage==Stage::extension&&x->seed!=*final_seed);++extra;CHECK(a.record(.5));}
    CHECK(extra==3&&a.completed()==18&&!a.extend());
    // Domain exhaustion: no duplicate candidate counted as exploration.
    auto limited=c;limited.ap=feature(500,500,100);limited.rt_enable.support=Support::unsupported;
    MovementProfile off;off.ap_um=500;off.rt_enabled=false;
    Scheduler tiny(limited,off,1);
    unsigned n=0;while(auto x=tiny.next()) {CHECK(!x->candidate);CHECK(tiny.record(.5));++n;}
    CHECK(n==5&&tiny.distinct_candidates()==0&&!tiny.extension_available());
    // No reliable synthetic scores: no finalist manufactured from replay or missing data.
    Scheduler noisy(c,{},5);while(auto x=noisy.next()) {CHECK(noisy.record({}));}
    CHECK(!noisy.extension_available());
    Scheduler ab(c,{},7);CHECK(ab.start_compare(profile(),profile(800)));
    for(unsigned pair=0;pair<2;++pair) {
        auto x=ab.next();CHECK(x&&x->stage==Stage::compare);CHECK(ab.record(.5));
        auto y=ab.next();CHECK(y&&x->seed==y->seed&&x->candidate!=y->candidate);CHECK(ab.record(.4));
    }
    CHECK(!ab.next()&&!ab.extension_available());
}
void blind(const FixtureSession& c) {
    auto v=c.view();CHECK(v.blind&&!v.current_profile&&!v.profile_preview&&!v.revealed_result&&!v.may_apply);
    CHECK(v.outcome==Outcome::pending&&!c.fixture_summary());
}
void prepare(FixtureSession& c,const Snapshot& s) {
    CHECK(c.start(setup(),consent())==Status::ok);blind(c);
    CHECK(c.accept_snapshot(123,s)==Status::ok);CHECK(c.finish_practice()==Status::ok);
}
void execute_block(FixtureSession& c,const Snapshot& s) {
    blind(c);auto p=c.fixture_plan();CHECK(p);
    if(c.view().mode==Mode::manual&&p->requested.ap_um) CHECK(c.confirm_manual(p->requested)==Status::ok);
    CHECK(c.confirm_readback(123,readback(*p,s))==Status::ok);
    CHECK(c.finish_adaptation()==Status::ok);
    CHECK(c.fixture_progress({12,6,4},0)==Status::ok);
    // Deliberate baseline drift/noise fixture: never produces a physical recommendation.
    const double score=p->phase==Phase::baseline?(c.view().completed_trials==0?.85:.35):.6;
    auto status=c.submit_core(result(*p,s,score));
    CHECK(status==Status::ok||status==Status::restore_required);
    if(p->validation) {
        CHECK(c.fixture_step()==FixtureStep::map);blind(c);
        CHECK(c.submit_transfer(Phase::map_validation,*p->validation,metrics(),Evidence::synthetic)==Status::ok);
        CHECK(c.fixture_step()==FixtureStep::freestyle);blind(c);
        status=c.submit_transfer(Phase::freestyle,*p->validation,metrics(),Evidence::synthetic);
        CHECK(status==Status::ok||status==Status::restore_required);
    }
}
void controller_tests() {
    auto s=snapshot();
    Device d{123,caps()};DisabledController gated;
    CHECK(gated.start(setup(),consent())==Status::denied&&gated.view().state==SessionState::disabled);
    FixtureSession c(d);prepare(c,s);CHECK(c.view().asymmetric_baseline);
    while(c.fixture_step()==FixtureStep::apply_or_restore) execute_block(c,s);
    CHECK(c.view().state==SessionState::restore&&c.view().completed_trials==15);blind(c);
    CHECK(c.confirm_restoration(123,s,original(s))==Status::ok);
    CHECK(c.view().state==SessionState::extend_offer&&c.view().may_extend&&!c.view().may_apply);
    auto summary=c.fixture_summary();CHECK(summary&&summary->completed==15&&summary->distinct_candidates==10&&summary->coverage_complete);
    CHECK(summary->asymmetric_baseline&&summary->outcome==Outcome::inconclusive&&summary->evidence==Evidence::synthetic);
    CHECK(summary->baseline_score_drift&&std::abs(*summary->baseline_score_drift-.5)<1e-9);
    CHECK(c.extend(true)==Status::ok);blind(c);
    CHECK(c.accept_snapshot(123,s)==Status::ok);
    while(c.fixture_step()==FixtureStep::apply_or_restore) execute_block(c,s);
    CHECK(c.view().completed_trials==18);blind(c);
    CHECK(c.confirm_restoration(123,s,original(s))==Status::ok);
    CHECK(c.view().state==SessionState::results&&!c.view().may_extend&&c.apply(consent())==Status::denied);
    FixtureSession ab(d,setup());
    CHECK(ab.start_compare(profile(),profile(800),Rifle::phantom,consent())==Status::ok);
    CHECK(ab.accept_snapshot(123,s)==Status::ok&&ab.finish_practice()==Status::ok);
    while(ab.fixture_step()==FixtureStep::apply_or_restore) execute_block(ab,s);
    CHECK(ab.view().completed_trials==4);blind(ab);
    CHECK(ab.confirm_restoration(123,s,original(s))==Status::ok);
    CHECK(ab.fixture_summary()->compare&&!ab.view().may_extend&&!ab.view().may_apply);
    auto manual=d;manual.capabilities.mode=Mode::manual;manual.capabilities.analog_read=Support::unsupported;
    FixtureSession m(manual);prepare(m,s);CHECK(m.view().blinding==Blinding::manual_partial);
    execute_block(m,s);execute_block(m,s);auto p=m.fixture_plan();CHECK(p&&p->requested.ap_um);
    CHECK(m.confirm_readback(123,readback(*p,s))==Status::restore_required);
    CHECK(m.confirm_restoration(123,s,original(s))==Status::ok&&m.view().state==SessionState::aborted);
}
void failure_tests() {
    auto s=snapshot();Device d{123,caps()};
    FixtureSession denied(d);CHECK(denied.start(setup(),{})==Status::invalid);
    FixtureSession bad_snap(d);CHECK(bad_snap.start(setup(),consent())==Status::ok);
    auto incomplete=s;incomplete.original_keys[2].ap_um.reset();
    CHECK(bad_snap.accept_snapshot(123,incomplete)==Status::restore_required);
    CHECK(bad_snap.view().state==SessionState::aborted);
    FixtureSession no_snapshot(d);CHECK(no_snapshot.start(setup(),consent())==Status::ok);
    CHECK(no_snapshot.abort()==Status::restore_required&&no_snapshot.view().state==SessionState::aborted);
    for(unsigned stop=0;stop<5;++stop) {
        FixtureSession c(d);CHECK(c.start(setup(),consent())==Status::ok);
        CHECK(c.accept_snapshot(123,s)==Status::ok);
        if(stop>=1) CHECK(c.finish_practice()==Status::ok);
        if(stop>=2) CHECK(c.confirm_readback(123,original(s))==Status::ok);
        if(stop>=3) CHECK(c.finish_adaptation()==Status::ok);
        if(stop>=4) CHECK(c.fixture_progress({3,1,1},1)==Status::ok);
        CHECK(c.interrupt(Interrupt::fatigue)==Status::restore_required);
        CHECK(c.fixture_interrupt()==Interrupt::fatigue);
        CHECK(c.pause(false)==Status::denied);blind(c);
        CHECK(c.confirm_restoration(999,s,original(s))==Status::restore_required);
        CHECK(c.view().state==SessionState::recovery_required&&!c.fixture_summary());
        CHECK(c.confirm_restoration(123,s,original(s))==Status::ok);
        CHECK(c.view().state==SessionState::aborted&&!c.view().may_apply);
    }
    for(unsigned fault=0;fault<4;++fault) {
        FixtureSession c(d);prepare(c,s);
        CHECK(c.confirm_readback(123,original(s))==Status::ok);
        CHECK(c.finish_adaptation()==Status::ok);
        if(fault!=0) CHECK(c.fixture_progress({12,6,4},0)==Status::ok);
        auto r=result(*c.fixture_plan(),s);
        if(fault==1) r.evidence=Evidence::native_verified;
        if(fault==2) r.metrics.dropped_samples=1;
        if(fault==3) r.plan.seed++;
        CHECK(c.submit_core(r)==Status::restore_required);blind(c);
        CHECK(c.confirm_restoration(123,s,original(s))==Status::ok&&c.view().state==SessionState::aborted);
    }
    // Map and freestyle cancellation, no result leak.
    for(unsigned stage=0;stage<2;++stage) {
        FixtureSession c(d,setup());CHECK(c.start_compare(profile(),profile(800),Rifle::vandal,consent())==Status::ok);
        CHECK(c.accept_snapshot(123,s)==Status::ok&&c.finish_practice()==Status::ok);
        auto p=c.fixture_plan();CHECK(p&&p->validation);
        CHECK(c.confirm_readback(123,readback(*p,s))==Status::ok);
        CHECK(c.finish_adaptation()==Status::ok&&c.fixture_progress({12,6,4},0)==Status::ok);
        CHECK(c.submit_core(result(*p,s))==Status::ok);
        if(stage) CHECK(c.submit_transfer(Phase::map_validation,*p->validation,metrics(),Evidence::synthetic)==Status::ok);
        CHECK(c.abort()==Status::restore_required);blind(c);
        auto changed=s;changed.original_keys[1]=profile(900);
        CHECK(c.confirm_restoration(123,changed,original(changed))==Status::restore_required);
        CHECK(c.confirm_restoration(123,s,original(s))==Status::ok&&c.view().state==SessionState::aborted);
    }
}
int main() {
    scheduler_tests();controller_tests();failure_tests();
    std::cout<<"Agent 09 synthetic fixture tests completed; no native evidence\n";
}
