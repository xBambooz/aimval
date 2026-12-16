// Standalone synthetic UI-state fixtures; no RmlUi renderer or physical evidence.
#include "../../game/screens/calibration/service_preview.hpp"
#include <map>
#include <cstdlib>
#include <iostream>
using namespace av::calibration;
using namespace av::calibration::ui;
static void require(bool b,const char* m){if(!b){std::cerr<<m<<'\n';std::exit(1);}}
struct ElementDouble {
    std::string inner;
    bool disabled{},hidden{};
    void SetInnerRML(const std::string& s){inner=s;}
    void RemoveAttribute(const char*){disabled=false;}
    void SetAttribute(const char*,const char*){disabled=true;}
    void SetClass(const char*,bool v){hidden=v;}
};
struct DocumentDouble {
    std::map<std::string,ElementDouble> elements;
    ElementDouble* GetElementById(const char* id){return &elements[id];}
};
int main(){
    DocumentDouble doc;
    render(doc,project(SessionView{}));
    require(doc.elements["cal-keyboard"].disabled&&doc.elements["cal-sensitivity"].disabled,"document locked");
    require(doc.elements["cal-hub"].hidden==false&&doc.elements["cal-results"].hidden,"one screen visible");
    require(escape_rml("<&>\"")=="&lt;&amp;&gt;&quot;","untrusted text escaped");
    SessionView v;
    require(project(v).keyboard_locked&&project(v).sensitivity_locked,"runtime locked");
    require(!production_route_enabled&&!lab_enabled&&!aggregate_network_enabled,"release gates");
    MockController controller; MockUi ui(controller);
    require(ui.navigate(Page::setup)==Status::ok,"setup navigation");
    require(ui.start()==Status::denied,"consent required");
    ui.setup.offline=ui.setup.local_capture=ui.setup.backup_ack=ui.setup.conflict_ack=true;
    require(ui.start()==Status::denied,"unknown conflict denied");
    controller.value.opposing_key_features=ConflictState::clear;
    ui.setup.aggregate_preview=true;
    require(!ui.setup.consent().anonymous_aggregate&&!ui.setup.consent().volatile_write,"separate preview no write/upload");
    ui.revoke_aggregate(); require(!ui.setup.aggregate_preview,"revoke");
    require(ui.start()==Status::ok&&ui.view().page==Page::gameplay,"practice");
    require(ui.pause(true)==Status::ok&&controller.value.paused,"pause");
    controller.value.state=SessionState::testing;
    MovementProfile secret; secret.ap_um=1234;secret.rt_enabled=true;secret.rt_press_um=321;
    controller.value.current_profile=secret;controller.value.profile_preview=secret;
    controller.value.manual_instructions="secret 1.234";
    TrialResult result;result.metrics.score=.987;result.plan.baseline=secret;result.evidence=Evidence::synthetic;
    controller.value.revealed_result=result;
    auto p=ui.view();
    require(p.current.find("1.234")==std::string::npos&&p.chosen.find("1.234")==std::string::npos&&p.instructions.find("secret")==std::string::npos&&p.metrics.find("0.987")==std::string::npos,"blind projection");
    controller.value.completed_quotas={5,2,1};controller.value.target_quotas={12,6,4};
    require(ui.view().quota.find("5 / 12")!=std::string::npos,"quota");
    controller.value.state=SessionState::extend_offer;controller.value.outcome=Outcome::inconclusive;controller.value.may_extend=true;
    require(ui.view().may_extend&&ui.extend(false)==Status::ok,"decline extension");
    require(ui.view().page==Page::recovery,"restore before reveal");
    controller.value.state=SessionState::results;controller.value.restore=Status::mismatch;
    require(ui.view().page==Page::recovery&&ui.view().metrics.find("0.987")==std::string::npos,"mismatch blocks");
    controller.value.restore=Status::ok;
    require(ui.view().page==Page::results&&ui.view().metrics.find("0.987")!=std::string::npos,"restored fixture results");
    require(ui.view().chosen.find("Inconclusive")!=std::string::npos&&!ui.view().may_apply,"no forced change");
    controller.value.outcome=Outcome::recommend_candidate;
    require(ui.view().chosen.find("No verified recommendation")!=std::string::npos,"synthetic never recommendation");
    controller.value.state=SessionState::testing;
    require(ui.cancel()==Status::ok&&ui.view().page==Page::recovery,"cancel restore");
    controller.value.state=SessionState::recovery_required;controller.value.restore=Status::disconnected;
    require(ui.view().restore=="Disconnected","disconnect visible");
    controller.value.mode=Mode::manual;controller.value.blinding=Blinding::manual_partial;
    require(ui.view().manual_partial,"manual partial blind");
    controller.value.state=SessionState::disabled;
    require(ui.navigate(Page::history)==Status::denied&&ui.navigate(Page::compare)==Status::denied,"no nonexistent history/compare");
    controller.value.history_available=true;controller.value.may_compare=true;
    require(ui.navigate(Page::history)==Status::ok&&ui.navigate(Page::compare)==Status::ok,"fixture navigation");
    require(controller.apply({})==Status::denied,"persistence denied");
    controller.value.opposing_key_features=ConflictState::clear;
    require(ui.start_compare()==Status::denied,"missing A/B profiles");
    ui.setup.compare_a=secret; auto other=secret;other.ap_um=1500;ui.setup.compare_b=other;
    require(ui.start_compare()==Status::ok,"A/B mock practice");
    render(doc,ui.view(),true);
    require(doc.elements["cal-gameplay"].hidden==false&&doc.elements["cal-results"].hidden,"gameplay only");
    require(doc.elements["cal-apply"].disabled&&doc.elements["cal-aggregate-preview"].disabled,"native side effects locked");
    require(doc.elements["cal-current"].inner.find("1.234")==std::string::npos,"DOM has no hidden candidate");
    MockActions actions{ui};require(actions.dispatch("cal-apply")==Status::denied,"unrecognized native action denied");
    controller.value.state=SessionState::extend_offer;controller.value.outcome=Outcome::inconclusive;controller.value.may_extend=true;
    require(actions.dispatch("cal-extend")==Status::ok&&controller.value.state==SessionState::testing,"explicit extension");
    controller.value.capabilities=DeviceCapabilities{};
    require(ui.view().capabilities.find("Analog Unknown / disabled")!=std::string::npos,"unknown analog visible");
    controller.value.capabilities->analog_read=Support::unsupported;
    require(ui.view().capabilities.find("Analog Unsupported")!=std::string::npos,"unsupported analog distinct");
    ui.fixture_cue=FixtureCue{CueKind::reversal,Action::left,5};
    require(ui.view().cue=="Reverse — Left"&&ui.view().rest.find("5 s")!=std::string::npos,"typed fixture cue");
    ServiceFixture svc;
    services::Summary row;row.local_id=1;row.unix_seconds=1;row.scoring_version=1;row.ruleset="fixture";
    row.evidence=Evidence::synthetic;row.phase=Phase::baseline;
    svc.history.sessions={{row}};svc.selected_history=1;
    require(svc.details().find("Synthetic fixture")!=std::string::npos,"history evidence label");
    require(svc.export_selected()==Status::ok&&!svc.export_preview.empty(),"fixture export preview");
    svc.history.corrupt=1;require(svc.export_selected()==Status::denied,"corrupt history export denied");
    require(svc.erase_selected()==Status::denied,"delete requires confirmation");
    svc.delete_confirmed=true;require(svc.erase_selected()==Status::ok&&svc.history.sessions.empty(),"mock deletion");
    services::AggregatePayload payload;payload.sessions=1;payload.trials=1;
    svc.aggregate_payload=payload;
    require(svc.preview_aggregate()==Status::denied,"aggregate off by default");
    svc.gate.set_consent(true);require(svc.preview_aggregate()==Status::ok&&!svc.aggregate_bytes.empty(),"typed aggregate preview");
    require(svc.gate.attempt_send()==Status::denied,"aggregate cannot send");
    svc.revoke();require(svc.aggregate_bytes.empty()&&!svc.gate.opted_in(),"aggregate revoke clears preview");
    render_services(doc,project(SessionView{},Page::setup,false),svc);
    require(doc.elements["cal-aggregate"].disabled,"production preview controls locked");
    std::cout<<"Synthetic UI state fixtures passed\n";
}
