#include "av/input/calibration_telemetry.hpp"
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <thread>
using namespace av::calibration;
#define CHECK(x) do { if(!(x)) { std::cerr<<__LINE__<<": "<<#x<<'\n'; std::exit(1); } } while(false)
SessionConfig config() {
    SessionConfig c{}; c.session=938471; c.device=873928; c.offline=c.focused=c.mapping_verified=c.initially_released=true;
    c.consent.local_capture=true; c.evidence=Evidence::synthetic; return c;
}
DigitalEdge edge(Key k,Action a,bool down,std::uint64_t seq,TimeNs t) {
    DigitalEdge e{}; e.session_id=config().session; e.session_device_id=config().device;
    e.key=k; e.action=a; e.down=down; e.sequence=seq; e.arrival_ns=t; e.missing=false; e.cue_id=42; return e;
}
InputSample analog(std::uint64_t seq,TimeNs t,bool missing=false) {
    InputSample s{}; s.session_id=config().session; s.session_device_id=config().device;
    s.key=Key::a; s.action=Action::left; s.sequence=seq; s.arrival_ns=t; s.missing=missing;
    s.depth_kind=DepthKind::normalized; s.normalized_depth=.25; s.calibration_provenance="PRIVATE"; return s;
}
SimSample sim(std::uint64_t tick,TimeNs t) {
    SimSample s{}; s.session_id=config().session; s.tick=tick; s.consumed_ns=t;
    s.weapon_id="vandal"; s.missing=false; s.accuracy=Accuracy::eligible; s.cue_id=42;
    s.reference_speed_mps=5.4; return s;
}
int main() {
    QpcEpoch epoch{100,10'000'000,200};
    CHECK(epoch.convert(101)==300); CHECK(!epoch.convert(99));
    Telemetry t(16,16); auto c=config(); c.consent.local_capture=false; CHECK(!t.begin(c));
    CHECK(!t.edge(edge(Key::a,Action::left,true,1,100))); CHECK(t.stats().dropped==0);
    c=config(); c.offline=false; CHECK(!t.begin(c)); c=config(); CHECK(t.begin(c));
    auto other=edge(Key::a,Action::left,true,1,100); other.session_device_id++;
    CHECK(!t.edge(other)); CHECK(t.stats().ignored_devices==1);
    CHECK(!t.edge(edge(static_cast<Key>(0x08),Action::left,true,1,100)));
    CHECK(t.edge(edge(Key::a,Action::left,true,1,100)));
    CHECK(t.edge(edge(Key::d,Action::right,true,2,100))); // same arrival, independent ordering
    CHECK(!t.edge(edge(Key::d,Action::right,true,3,100))); // repeat
    CHECK(t.edge(edge(Key::w,Action::forward,true,4,100))); // multi-key overlap
    CHECK(t.edge(edge(Key::a,Action::left,false,5,101)));
    CHECK(t.sim(sim(1,100),2)); CHECK(t.sim(sim(2,7'812'600),5));
    CHECK(t.analog(analog(1,100))); CHECK(t.analog(analog(2,200,true)));
    auto unknown=analog(3,300); unknown.sample_ns=250; unknown.measured_depth_um=1000;
    CHECK(t.analog(unknown)); // normalized only, no unsupported timestamp or mm
    auto known=analog(4,400); known.depth_kind=DepthKind::measured_um; known.measured_depth_um=1100;
    CHECK(t.analog(known));
    CHECK(t.cue(c.session,100,Cue{42,0,Action::left,CueKind::reversal}));
    CHECK(t.attempt(c.session,500,CueAttempt{42,InvalidReason::overlap,false,false}));
    ShotEvent shot{}; shot.sim=sim(2,7'812'600); shot.cue_id=42; shot.target_id=1234567;
    shot.movement_error_deg=0.1; shot.final_spread_deg=0.25; CHECK(t.shot(shot));
    t.stop(); std::array<Record,32> ir{},sr{};
    auto n=t.drain_input(ir),m=t.drain_sim(sr); CHECK(n==8); CHECK(m==5);
    CHECK(ir[0].sequence==1 && ir[1].sequence==2); CHECK(ir[5].missing);
    CHECK(!ir[6].sample_time && !ir[6].depth_um); CHECK(ir[7].depth_um==1100);
    CHECK(input_to_sim_ms(ir[1],sr[0],t.stats())==0);
    CHECK(!input_to_sim_ms(ir[0],sr[0],t.stats()));
    CHECK(sr[3].invalid==InvalidReason::overlap && !sr[3].valid);
    auto d=diagnose(std::span(ir).first(n)); CHECK(d[1].analog_samples==4 && d[1].intervals==1);
    std::ostringstream trace,trace2;
    CHECK(!export_local(trace,std::span(ir).first(n),std::span(sr).first(m),t.stats(),t.evidence(),t.context(),false));
    CHECK(trace.str().empty());
    CHECK(export_local(trace,std::span(ir).first(n),std::span(sr).first(m),t.stats(),t.evidence(),t.context(),true));
    CHECK(export_local(trace2,std::span(ir).first(n),std::span(sr).first(m),t.stats(),t.evidence(),t.context(),true));
    CHECK(trace.str()==trace2.str()); CHECK(trace.str().find("PRIVATE")==std::string::npos);
    CHECK(trace.str().find("873928")==std::string::npos && trace.str().find("938471")==std::string::npos);
    CHECK(trace.str().find("1234567")==std::string::npos);
    CHECK(t.begin(c)); CHECK(t.edge(edge(Key::a,Action::left,true,1,100)));
    t.stop(Fault::focus_loss); CHECK(!t.edge(edge(Key::a,Action::left,false,2,101)));
    CHECK(t.stats().fault==Fault::focus_loss); t.revoke(); CHECK(t.drain_input(ir)==0);
    CHECK(t.begin(c)); CHECK(t.edge(edge(Key::a,Action::left,true,1,100)));
    CHECK(!t.edge(edge(Key::a,Action::left,false,2,99))); CHECK(t.stats().fault==Fault::clock);
    CHECK(t.begin(c)); auto lost=edge(Key::a,Action::left,true,1,100); lost.missing=true;
    CHECK(!t.edge(lost)); CHECK(t.stats().fault==Fault::lost_packet);
    CHECK(t.begin(c)); t.stop(Fault::disconnect); CHECK(!t.analog(analog(1,100)));
    for(unsigned hz:{1000u,8000u}) {
        Telemetry burst(9000,1); CHECK(burst.begin(c));
        const auto period=1'000'000'000ull/hz;
        for(unsigned i=0;i<hz;++i) CHECK(burst.analog(analog(i+1,i*period)));
        burst.stop(); unsigned count=0; while(auto k=burst.drain_input(ir)) count+=static_cast<unsigned>(k);
        CHECK(count==hz && burst.stats().dropped==0);
    }
    Telemetry overflow(1,1); CHECK(overflow.begin(c)); CHECK(overflow.analog(analog(1,1)));
    CHECK(!overflow.analog(analog(2,2))); CHECK(overflow.stats().fault==Fault::overflow);
    CHECK(!overflow.active() && overflow.stats().dropped==1);
    std::cout<<"synthetic telemetry tests passed\n";
}
