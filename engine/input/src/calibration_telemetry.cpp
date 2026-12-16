#include "av/input/calibration_telemetry.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <iomanip>
#include <locale>

namespace av::calibration {
namespace {
constexpr auto max_time=std::numeric_limits<TimeNs>::max();
std::optional<unsigned> index(Key k) noexcept {
    for(unsigned i=0;i<movement_keys.size();++i) if(movement_keys[i]==k) return i;
    return {};
}
bool movement(Action a) noexcept {
    return a==Action::forward || a==Action::left || a==Action::backward || a==Action::right;
}
bool finite(std::optional<double> x) noexcept { return !x || std::isfinite(*x); }
WeaponCode weapon_code(std::string_view s) noexcept {
    if(s=="vandal") return WeaponCode::vandal;
    if(s=="phantom") return WeaponCode::phantom;
    return WeaponCode::unknown;
}
Record from_sim(const SimSample& s) noexcept {
    Record r{}; r.kind=RecordKind::sim; r.arrival=s.consumed_ns; r.tick=s.tick; r.cue=s.cue_id;
    r.vx=s.velocity_x_mps; r.vz=s.velocity_z_mps; r.speed=s.horizontal_speed_mps;
    r.dx=s.desired_x; r.dz=s.desired_z; r.reference=s.reference_speed_mps;
    r.accuracy=s.accuracy; r.weapon=weapon_code(s.weapon_id); r.stance=s.stance;
    r.ads=s.ads; r.airborne=s.airborne; r.tagged=s.tagged; r.crouched=s.crouched; r.walking=s.walking;
    r.movement_error=s.movement_error_deg; r.recoil=s.recoil_deg;
    r.missing=s.missing || !std::isfinite(r.vx) || !std::isfinite(r.vz) ||
        !std::isfinite(r.speed) || r.speed<0 || !std::isfinite(r.dx) || !std::isfinite(r.dz) ||
        !finite(r.reference) || (r.reference && *r.reference<=0) ||
        !finite(r.movement_error) || !finite(r.recoil);
    if(r.missing) r.accuracy=Accuracy::unknown;
    return r;
}
}
std::optional<TimeNs> QpcEpoch::convert(std::int64_t qpc) const noexcept {
    if(origin<0 || qpc<origin || frequency<=0 || frequency>1'000'000'000) return {};
    const auto delta=static_cast<TimeNs>(qpc-origin), hz=static_cast<TimeNs>(frequency);
    constexpr TimeNs billion=1'000'000'000;
    if(delta/hz>(max_time-origin_ns)/billion) return {};
    const auto whole=delta/hz*billion;
    const auto fraction=(delta%hz)*billion/hz;
    if(fraction>max_time-origin_ns-whole) return {};
    return origin_ns+whole+fraction;
}
Telemetry::Telemetry(unsigned a,unsigned b): input_(std::clamp(a,1u,max_input_samples)),
    sim_(std::clamp(b,1u,max_sim_samples)) {}
bool Telemetry::Ring::push(const Record& r) noexcept {
    const auto t=tail.load(std::memory_order_relaxed);
    const auto next=(t+1)%data.size();
    if(next==head.load(std::memory_order_acquire)) return false;
    data[t]=r;
    tail.store(next,std::memory_order_release);
    return true;
}
std::size_t Telemetry::Ring::drain(std::span<Record> out) noexcept {
    auto h=head.load(std::memory_order_relaxed);
    const auto t=tail.load(std::memory_order_acquire);
    std::size_t n=0;
    while(n<out.size() && h!=t) {
        out[n++]=data[h]; data[h]={}; h=(h+1)%data.size();
    }
    if(n>0) head.store(h,std::memory_order_release);
    return n;
}
void Telemetry::Ring::clear() noexcept {
    std::fill(data.begin(),data.end(),Record{});
    head.store(0,std::memory_order_relaxed);
    tail.store(0,std::memory_order_relaxed);
}
bool Telemetry::begin(const SessionConfig& c) {
    std::scoped_lock lock(config_mutex_,input_mutex_,sim_mutex_);
    if(active() || !c.session || !c.device || !c.offline || !c.focused || !c.mapping_verified ||
       !c.initially_released || !c.consent.local_capture || c.evidence==Evidence::unavailable) return false;
    for(unsigned i=0;i<4;++i) {
        if(!movement(c.actions[i])) return false;
        for(unsigned j=0;j<i;++j) if(c.actions[i]==c.actions[j]) return false;
    }
    input_.clear(); sim_.clear(); config_=c; held_={};
    digital_=analog_=sim_cursor_=shot_cursor_=cue_cursor_=attempt_cursor_={};
    fault_=Fault::none; dropped_=ignored_=repeats_=missing_=gaps_=0;
    active_.store(true,std::memory_order_release); return true;
}
void Telemetry::lose(Fault f) noexcept {
    if(f!=Fault::none) {
        auto expected=Fault::none; fault_.compare_exchange_strong(expected,f);
    }
    active_.store(false,std::memory_order_release);
}
void Telemetry::stop(Fault f) noexcept { lose(f); }
void Telemetry::revoke() {
    lose(Fault::revoked); std::scoped_lock lock(config_mutex_,input_mutex_,sim_mutex_);
    input_.clear(); sim_.clear(); config_={}; held_={};
    digital_=analog_=sim_cursor_=shot_cursor_=cue_cursor_=attempt_cursor_={};
    dropped_=ignored_=repeats_=missing_=gaps_=0;
}
bool Telemetry::check(std::uint64_t s,std::uint64_t d,Key k,Action a,unsigned& i) noexcept {
    if(!active() || s!=config_.session) return false;
    if(d!=config_.device) { ++ignored_; return false; }
    auto n=index(k);
    if(!n || config_.actions[*n]!=a) return false;
    i=*n; return true;
}
bool Telemetry::ordered(Cursor& c,TimeNs t,std::uint64_t seq,bool sequence,bool track_gaps) noexcept {
    if(c.seen && (t<c.arrival || (sequence && seq<=c.seq))) {
        ++missing_; lose(Fault::clock); return false;
    }
    if(c.seen && sequence && track_gaps && seq>c.seq+1) ++gaps_;
    c={true,t,seq}; return true;
}
bool Telemetry::push(Ring& q,const Record& r) noexcept {
    if(!active()) return false;
    if(!q.push(r)) { ++dropped_; lose(Fault::overflow); return false; }
    if(r.missing) ++missing_;
    return true;
}
#define AV_CAPTURE_GUARD(mtx) if(!active()) return false; \
    std::lock_guard lock(mtx); \
    if(!active()) return false
bool Telemetry::edge(const DigitalEdge& e) noexcept {
    if(!index(e.key) || !movement(e.action)) return false;
    AV_CAPTURE_GUARD(input_mutex_);
    unsigned i{}; if(!check(e.session_id,e.session_device_id,e.key,e.action,i)) return false;
    if(!ordered(digital_,e.arrival_ns,e.sequence,true,config_.contiguous_sequence)) return false;
    if(e.missing) { ++missing_; lose(Fault::lost_packet); return false; }
    if(held_[i]==e.down) { ++repeats_; return false; }
    held_[i]=e.down;
    Record r{}; r.kind=RecordKind::edge; r.arrival=e.arrival_ns; r.sequence=e.sequence;
    r.key=e.key; r.action=e.action; r.down=e.down; r.cue=e.cue_id;
    return push(input_,r);
}
bool Telemetry::analog(const InputSample& s,bool verified) noexcept {
    if(!index(s.key) || !movement(s.action)) return false;
    AV_CAPTURE_GUARD(input_mutex_);
    unsigned i{}; if(!check(s.session_id,s.session_device_id,s.key,s.action,i)) return false;
    if(!ordered(analog_,s.arrival_ns,s.sequence,true,config_.contiguous_sequence)) return false;
    Record r{}; r.kind=RecordKind::analog; r.arrival=s.arrival_ns; r.sequence=s.sequence;
    r.key=s.key; r.action=s.action; r.cue=s.cue_id; r.missing=s.missing;
    if(verified && s.sample_ns && *s.sample_ns<=s.arrival_ns) r.sample_time=s.sample_ns;
    if(s.depth_kind!=DepthKind::unavailable && s.normalized_depth &&
        std::isfinite(*s.normalized_depth) && *s.normalized_depth>=0 && *s.normalized_depth<=1) {
        r.normalized=s.normalized_depth; r.depth=DepthKind::normalized;
    }
    if(s.depth_kind==DepthKind::measured_um && s.measured_depth_um &&
        *s.measured_depth_um>=0 && !s.calibration_provenance.empty()) {
        r.depth_um=s.measured_depth_um; r.depth=DepthKind::measured_um;
    }
    if(r.missing || r.depth==DepthKind::unavailable) {
        r.missing=true; r.depth=DepthKind::unavailable; r.normalized.reset(); r.depth_um.reset();
        r.sample_time.reset();
    }
    return push(input_,r);
}
bool Telemetry::sim(const SimSample& s,std::optional<std::uint64_t> consumed) noexcept {
    AV_CAPTURE_GUARD(sim_mutex_);
    if(s.session_id!=config_.session || !ordered(sim_cursor_,s.consumed_ns,s.tick,true,true)) return false;
    auto r=from_sim(s); r.consumed_edge=consumed;
    return push(sim_,r);
}
bool Telemetry::shot(const ShotEvent& s) noexcept {
    AV_CAPTURE_GUARD(sim_mutex_);
    if(s.sim.session_id!=config_.session || !ordered(shot_cursor_,s.sim.consumed_ns,s.sim.tick,false)) return false;
    auto r=from_sim(s.sim); r.kind=RecordKind::shot; r.cue=s.cue_id; r.hit=s.hit;
    r.intended=s.intended_shot; r.base_error=s.base_error_deg; r.movement_error=s.movement_error_deg;
    r.recoil=s.recoil_deg; r.final_spread=s.final_spread_deg;
    if(!finite(r.base_error)||!finite(r.movement_error)||!finite(r.recoil)||!finite(r.final_spread)) {
        r.missing=true; r.accuracy=Accuracy::unknown;
    }
    return push(sim_,r);
}
bool Telemetry::cue(std::uint64_t session,TimeNs arrival,const Cue& c) noexcept {
    AV_CAPTURE_GUARD(sim_mutex_);
    if(session!=config_.session || !ordered(cue_cursor_,arrival,c.id,false)) return false;
    Record r{}; r.kind=RecordKind::cue; r.arrival=arrival; r.cue=c.id; r.action=c.action;
    r.cue_kind=c.kind; return push(sim_,r);
}
bool Telemetry::attempt(std::uint64_t session,TimeNs arrival,const CueAttempt& a) noexcept {
    AV_CAPTURE_GUARD(sim_mutex_);
    if(session!=config_.session || !ordered(attempt_cursor_,arrival,a.cue_id,false)) return false;
    Record r{}; r.kind=RecordKind::attempt; r.arrival=arrival; r.cue=a.cue_id;
    r.invalid=a.invalid; r.valid=a.valid && a.invalid==InvalidReason::none; r.warmup=a.warmup;
    return push(sim_,r);
}
#undef AV_CAPTURE_GUARD
std::size_t Telemetry::drain_input(std::span<Record> out) {
    return input_.drain(out.first(std::min<std::size_t>(out.size(),256)));
}
std::size_t Telemetry::drain_sim(std::span<Record> out) {
    return sim_.drain(out.first(std::min<std::size_t>(out.size(),256)));
}
CaptureStats Telemetry::stats() const noexcept {
    return {dropped_.load(),ignored_.load(),repeats_.load(),missing_.load(),gaps_.load(),fault_.load()};
}
CaptureContext Telemetry::context() const { std::lock_guard lock(config_mutex_); return config_.context; }
Evidence Telemetry::evidence() const { std::lock_guard lock(config_mutex_); return config_.evidence; }
std::optional<double> input_to_sim_ms(const Record& e,const Record& s,const CaptureStats& stats) noexcept {
    if(stats.fault!=Fault::none || stats.dropped || stats.sequence_gaps ||
       e.kind!=RecordKind::edge || s.kind!=RecordKind::sim || e.missing || s.missing ||
       !s.consumed_edge || *s.consumed_edge!=e.sequence || s.arrival<e.arrival) return {};
    return static_cast<double>(s.arrival-e.arrival)/1e6;
}
std::array<KeyDiagnostics,4> diagnose(std::span<const Record> input) noexcept {
    std::array<KeyDiagnostics,4> out{}; std::array<std::optional<TimeNs>,4> prior{};
    std::array<double,4> m2{};
    for(const auto& r:input) {
        auto i=index(r.key); if(!i) continue; auto& d=out[*i];
        if(r.kind==RecordKind::edge) { ++d.edges; continue; }
        if(r.kind!=RecordKind::analog) continue;
        ++d.analog_samples;
        if(r.missing) { ++d.missing; prior[*i].reset(); continue; }
        if(prior[*i] && r.arrival>=*prior[*i]) {
            const double x=static_cast<double>(r.arrival-*prior[*i]);
            ++d.intervals; const double delta=x-d.mean_interval_ns;
            d.mean_interval_ns+=delta/static_cast<double>(d.intervals);
            m2[*i]+=delta*(x-d.mean_interval_ns);
        }
        prior[*i]=r.arrival;
    }
    for(unsigned i=0;i<4;++i) if(out[i].intervals>1)
        out[i].interval_stddev_ns=std::sqrt(std::max(0.0,m2[i]/static_cast<double>(out[i].intervals-1)));
    return out;
}
bool export_local(std::ostream& out,std::span<const Record> input,std::span<const Record> sim,
                  const CaptureStats& stats,Evidence evidence,const CaptureContext& ctx,bool consent) {
    if(!consent || evidence==Evidence::unavailable || stats.fault==Fault::revoked) return false;
    out.imbue(std::locale::classic()); out<<std::setprecision(17);
    auto opt=[&](const auto& v) { if(v) out<<*v; else out<<"null"; out<<'\t'; };
    out<<"aimval-calibration-trace\t1\t"<<static_cast<unsigned>(evidence)<<'\n';
    out<<"stats\t"<<stats.dropped<<'\t'<<stats.ignored_devices<<'\t'<<stats.repeats<<'\t'
       <<stats.missing<<'\t'<<stats.sequence_gaps<<'\t'<<static_cast<unsigned>(stats.fault)<<'\n';
    out<<"context\t"; opt(ctx.report_hz); opt(ctx.fixed_deadzone_um); opt(ctx.quantization_um);
    opt(ctx.fps); out<<ctx.firmware_bucket<<'\n';
    // Arrival is already session-relative; no wall-clock timestamp or raw device identity.
    out<<"lane\tkind\tarrival_ns\tsample_ns\tsequence\ttick\tcue\tconsumed_edge\tkey\taction\tdown\tmissing\tdepth\tnorm\tum\tvx\tvz\tspeed\tdx\tdz\tref\taccuracy\tweapon\tstance\tads\tairborne\ttagged\tcrouched\twalking\tmove_error\trecoil\tbase_error\tspread\thit\tintended\tcue_kind\tinvalid\tvalid\twarmup\n";
    auto lane=[&](char label,std::span<const Record> records) {
        for(const auto& r:records) {
            out<<label<<'\t'<<static_cast<unsigned>(r.kind)<<'\t'<<r.arrival<<'\t';
            opt(r.sample_time); out<<r.sequence<<'\t'<<r.tick<<'\t'; opt(r.cue); opt(r.consumed_edge);
            out<<static_cast<unsigned>(r.key)<<'\t'<<static_cast<unsigned>(r.action)<<'\t'
               <<r.down<<'\t'<<r.missing<<'\t'<<static_cast<unsigned>(r.depth)<<'\t';
            opt(r.normalized); opt(r.depth_um);
            out<<r.vx<<'\t'<<r.vz<<'\t'<<r.speed<<'\t'<<r.dx<<'\t'<<r.dz<<'\t';
            opt(r.reference); out<<static_cast<unsigned>(r.accuracy)<<'\t'<<static_cast<unsigned>(r.weapon)
               <<'\t'<<r.stance<<'\t'<<r.ads<<'\t'<<r.airborne<<'\t'<<r.tagged<<'\t'
               <<r.crouched<<'\t'<<r.walking<<'\t';
            opt(r.movement_error); opt(r.recoil); opt(r.base_error); opt(r.final_spread);
            out<<r.hit<<'\t'<<r.intended<<'\t'<<static_cast<unsigned>(r.cue_kind)<<'\t'
               <<static_cast<unsigned>(r.invalid)<<'\t'<<r.valid<<'\t'<<r.warmup<<'\n';
        }
    };
    lane('I',input); lane('S',sim); return static_cast<bool>(out);
}
} // namespace av::calibration
