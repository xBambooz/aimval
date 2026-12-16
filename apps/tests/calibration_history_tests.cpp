// Standalone synthetic tests; no device or network.
#include "../../game/services/calibration/local_history.hpp"
#include "../../game/services/calibration/aggregate_privacy.hpp"
#include <cstdlib>
#include <iostream>
using namespace av::calibration;
using namespace av::calibration::services;
static void check(bool b,const char* expr) {
    if(!b){std::cerr<<"FAIL: "<<expr<<'\n';std::exit(1);}
}
#define CHECK(x) check(bool(x),#x)
int main(){
    Device d;
    MovementProfile original{1500,true,250,250,false};
    MovementProfile candidate{1000,true,200,200,true};
    std::array<MovementProfile,4> originals{original,original,original,original};
    originals[1].ap_um=1600;
    std::array<MovementProfile,4> candidates{candidate,candidate,candidate,candidate};
    ManualCapabilities c{true,true,true,Support::supported,Support::supported,
                         Support::supported,Support::supported,false};
    ManualWorkflow flow(d,c);
    CHECK(!flow.begin(originals,false,true,true));
    CHECK(flow.begin(originals,true,true,true));
    CHECK(flow.request(candidate));
    CHECK(!flow.can_score() && !flow.can_reveal());
    flow.focus(false);
    CHECK(!flow.confirm(candidates,true,true,true));
    flow.focus(true);
    auto wrong=candidates; wrong[2].ap_um=1100;
    CHECK(!flow.confirm(wrong,true,true,true));
    CHECK(!flow.confirm(candidates,false,true,true));
    CHECK(flow.confirm(candidates,true,true,true));
    CHECK(!flow.can_score());
    CHECK(flow.adaptation_done() && flow.can_score());
    CHECK(flow.block_finished());
    flow.finish();
    CHECK(!flow.can_reveal() && flow.restore_pending());
    CHECK(!flow.confirm_restore(candidates,true));
    CHECK(flow.state()==ManualState::recovery_required);
    CHECK(flow.confirm_restore(originals,true) && flow.can_reveal());
    flow.cancel();
    CHECK(flow.state()==ManualState::restored && flow.can_reveal());
    ManualWorkflow abort(d,c);
    CHECK(abort.begin(originals,true,true,true)&&abort.request(candidate));
    CHECK(abort.confirm(candidates,true,true,true)&&abort.adaptation_done());
    abort.focus(false);
    CHECK(abort.restore_pending()&&!abort.can_score());
    abort.focus(true);
    CHECK(abort.confirm_restore(originals,true)&&!abort.can_reveal());
    auto unknown=c; unknown.continuous=Support::unknown;
    ManualWorkflow blocked(d,unknown); CHECK(!blocked.begin(originals,true,true,true));
    auto linked=c; linked.split=Support::unsupported;
    ManualWorkflow linked_flow(d,linked); CHECK(linked_flow.begin(originals,true,true,true));
    auto split=candidate; split.rt_release_um=300;
    CHECK(!linked_flow.request(split));
    ManualWorkflow fixed(d,{});
    CHECK(fixed.begin({},true,true,false)&&fixed.can_benchmark()&&!fixed.request(candidate));
    fixed.finish(); CHECK(fixed.can_reveal());

    auto root=fs::temp_directory_path()/("aimval-history-test-"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(root));
    struct Cleanup{fs::path p; ~Cleanup(){std::error_code ec;fs::remove_all(p,ec);}} cleanup{root};
    LocalHistory history(root);
    TrialResult t; t.plan.phase=Phase::baseline; t.plan.ruleset_id="test-v1";
    t.plan.requested=original; t.evidence=Evidence::manual_self_report;
    t.physical_test=true; t.metrics.score=42; t.metrics.score_interval=Interval{40,44,.95};
    t.metrics.valid_movements=24; t.metrics.rejected_movements=2;
    CHECK(history.append(t)==Status::denied);
    Consent consent; consent.local_history=true;
    ManualWorkflow unrestored(d,c);
    CHECK(unrestored.begin(originals,true,true,true)&&unrestored.request(candidate));
    history.authorize(consent,unrestored,1,Vendor::wooting);
    CHECK(history.append(t)==Status::denied);
    history.authorize(consent,abort,1,Vendor::wooting);
    CHECK(history.append(t)==Status::denied);
    history.authorize(consent,flow,1,Vendor::wooting);
    auto second=t; second.plan.phase=Phase::finalist; second.plan.requested=candidate;
    std::array trials{t,second};
    CHECK(history.save_session(trials)==Status::ok);
    CHECK(history.append(t)==Status::denied);
    auto q=history.query(); CHECK(!q.io_error&&!q.corrupt&&q.sessions.size()==1);
    CHECK(q.sessions.front().size()==2);
    const auto& s=q.sessions.front().front();
    CHECK(s.score==42 && s.interval && s.rifle==Rifle::vandal && s.source==Vendor::wooting);
    CHECK(q.sessions.front()[1].phase==Phase::finalist);
    CHECK(history.recent(1).size()==1);
    auto old=encode_session(q.sessions.front(),1);
    auto migrated=decode_session(old);
    CHECK(migrated && migrated->front().source==Vendor::generic);
    CHECK(migrated->front().phase==Phase::compare && migrated->front().score==42);
    old.back()='x'; CHECK(!decode_session(old));
    {std::ofstream bad(root/"1.avh"); bad<<"broken";}
    auto after=history.query(); CHECK(after.corrupt==1&&after.sessions.size()==1);
    CHECK(history.export_local((root/"report.txt").string())==Status::unavailable);
    CHECK(history.erase(1)==Status::ok);
    CHECK(history.export_local((root/"report.txt").string())==Status::ok);
    CHECK(history.export_local((root/"report.txt").string())==Status::unavailable);
    CHECK(history.erase(s.local_id)==Status::ok && history.query().sessions.empty());
    SessionView view; view.mode=Mode::manual; view.state=SessionState::restore; view.restore=Status::restore_required;
    history.authorize(consent,view,1,Vendor::generic);
    CHECK(history.append(t)==Status::denied);
    view.state=SessionState::results; view.restore=Status::ok;
    history.authorize(consent,view,1,Vendor::generic);
    CHECK(history.append(t)==Status::ok);
    CHECK(history.erase_all()==Status::ok&&history.recent(100).empty());

    AggregatePayload payload; payload.device=CoarseDevice::magnetic;
    payload.sessions=1; payload.trials=15; payload.supported_mask=15;
    payload.ap_bin=distance_bin(1500); payload.rt=true; payload.press_bin=0;
    payload.release_bin=1; payload.continuous=false; payload.delta_bin=2;
    AggregateGate gate; CHECK(!gate.opted_in()&&!gate.queued());
    auto preview=gate.preview(payload); CHECK(preview);
    CHECK(*preview=="{\"version\":1,\"device_class\":2,\"supported_mask\":15,\"session_count\":1,\"trial_count\":15,\"ap_bin\":3,\"rt_press_bin\":0,\"rt_release_bin\":1,\"rt_enabled\":true,\"continuous_rt\":false,\"score_delta_bin\":2}");
    CHECK(!gate.confirm(payload)&&gate.attempt_send()==Status::denied);
    gate.set_consent(true);
    auto changed=payload; changed.trials=16; CHECK(!gate.confirm(changed));
    CHECK(gate.confirm(payload)&&gate.queued()&&gate.attempt_send()==Status::denied);
    gate.revoke(); CHECK(!gate.queued()&&!gate.opted_in()&&!gate.confirm(payload));
    CHECK(gate.attempt_send()==Status::denied);
    auto invalid=payload; invalid.rt=false; CHECK(!gate.preview(invalid));
    CHECK(!distance_bin(-1) && !distance_bin(10001));
    static_assert(!AggregateGate::network_available && !aggregate_network_enabled);
    std::cout<<"Synthetic calibration history/manual/privacy tests passed\n";
}
