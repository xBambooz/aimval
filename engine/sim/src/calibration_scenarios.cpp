// SPDX-License-Identifier: MIT
#include <av/sim/calibration_scenarios.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace av::calibration::scenarios {
namespace {
constexpr TimeNs second = 1'000'000'000ULL;
TimeNs add(TimeNs a, TimeNs b) {
    return b > std::numeric_limits<TimeNs>::max()-a ? std::numeric_limits<TimeNs>::max() : a+b;
}
bool safe(Gate g) { return g.offline && g.focused && g.capture_allowed && !g.device_writing; }
Action opposite(Action a) {
    switch(a) {
    case Action::left: return Action::right;
    case Action::right: return Action::left;
    case Action::forward: return Action::backward;
    case Action::backward: return Action::forward;
    default: return Action::unbound;
    }
}
struct Rng {
    std::uint64_t x;
    std::uint64_t next() {
        auto z = (x += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
};
unsigned total(const Quotas& q) { return q.reversal+q.stop_peek+q.ws_diagonal; }
}
bool valid_policy(const CorePolicy& p) noexcept {
    const auto q = p.quotas;
    return q.reversal >= 12 && q.reversal <= 60 && q.reversal%4==0 &&
           q.stop_peek >= 6 && q.stop_peek <= 60 && q.stop_peek%6==0 &&
           q.ws_diagonal >= 4 && q.ws_diagonal <= 60 && q.ws_diagonal%4==0 &&
           p.settling_ns >= 5*second && p.settling_ns <= 10*second &&
           p.min_gap_ns > 0 && p.min_gap_ns <= p.max_gap_ns && p.max_gap_ns <= 10*second &&
           p.attempt_timeout_ns > 0 && p.attempt_timeout_ns <= 60*second &&
           p.safety_timeout_ns > p.settling_ns && p.safety_timeout_ns <= 900*second &&
           p.max_attempts >= total(q)+2 && p.max_attempts <= 4096;
}
std::vector<ScheduledCue> core_round(std::uint64_t seed, unsigned round, const CorePolicy& p) {
    if (!valid_policy(p) || round >= p.max_attempts) throw std::invalid_argument("invalid calibration policy or round");
    Rng rng{seed ^ (std::uint64_t(round)*0x9e3779b97f4a7c15ULL)};
    std::vector<ScheduledCue> scored;
    unsigned bucket=0;
    auto make = [&](Task t, CueKind k, Action a, Action init, Action extra, bool shoot) {
        return ScheduledCue{Cue{0,0,a,k},t,init,extra,shoot,Context::standing,++bucket};
    };
    const auto q=p.quotas;
    for(unsigned i=0;i<q.reversal;++i) {
        const auto a=i%2==0 ? Action::left : Action::right;
        scored.push_back(make(Task::reversal,CueKind::reversal,a,opposite(a),Action::unbound,(i/2)%2!=0));
    }
    for(unsigned i=0;i<q.stop_peek;++i) {
        const auto a=i%2==0 ? Action::left : Action::right;
        const auto kind=(i/2)%3;
        scored.push_back(make(kind==0?Task::release_stop:kind==1?Task::micro_peek:Task::wide_peek,
            kind==0?CueKind::release_stop:kind==1?CueKind::micro_peek:CueKind::wide_peek,
            a,kind==0?a:Action::unbound,Action::unbound,true));
    }
    for(unsigned i=0;i<q.ws_diagonal;++i) {
        const auto a=i%2==0?Action::forward:Action::backward;
        const bool diagonal=(i/2)%2!=0;
        // Alternate diagonal secondary direction on repeat groups.
        const auto extra=(i%2==0) != ((i/4)%2!=0) ? Action::left:Action::right;
        scored.push_back(make(diagonal?Task::diagonal:Task::forward_backward,
             diagonal?CueKind::diagonal:CueKind::forward_backward,a,opposite(a),
             diagonal?extra:Action::unbound,false));
    }
    for(std::size_t i=scored.size();i>1;--i) std::swap(scored[i-1],scored[rng.next()%i]);
    std::vector<ScheduledCue> result{
        {Cue{0,0,Action::unbound,CueKind::rest},Task::rest},
        {Cue{0,0,round%2==0?Action::left:Action::right,CueKind::release_stop},Task::travel_release}
    };
    result.insert(result.end(),scored.begin(),scored.end());
    for(std::size_t i=0;i<result.size();++i) {
        result[i].cue.id=(std::uint64_t(round)<<32)|(i+1);
        result[i].cue.offset_ns=p.min_gap_ns+rng.next()%(p.max_gap_ns-p.min_gap_ns+1);
    }
    return result;
}
CoreTrial::CoreTrial(std::uint64_t seed, CorePolicy policy, bool warmup)
    : policy_(policy),seed_(seed),warmup_(warmup) {
    if(!valid_policy(policy_)) throw std::invalid_argument("invalid calibration policy");
    queue_=core_round(seed_,0,policy_);
    fulfilled_.resize(total(policy_.quotas)+1);
    ready_at_=add(policy_.settling_ns,queue_.front().cue.offset_ns);
    deadline_=policy_.safety_timeout_ns;
}
std::optional<ScheduledCue> CoreTrial::next(TimeNs elapsed, Gate gate) {
    if(state_==State::complete || state_==State::aborted || state_==State::paused) return {};
    if(elapsed<last_ || !safe(gate)) {
        pause(last_,elapsed<last_?InvalidReason::missing_data:!gate.focused?InvalidReason::focus_loss:InvalidReason::wrong_context);
        return {};
    }
    last_=elapsed;
    if(elapsed>=deadline_) { pause(elapsed,InvalidReason::timeout); return {}; }
    if(active_) {
        if(elapsed-started_>=policy_.attempt_timeout_ns) pause(elapsed,InvalidReason::timeout);
        return {};
    }
    if(attempts_.size()>=policy_.max_attempts) { state_=State::aborted; return {}; }
    if(elapsed<ready_at_) return {};
    state_=State::ready;
    while(index_<queue_.size() && queue_[index_].bucket!=0 && fulfilled_[queue_[index_].bucket]) ++index_;
    if(index_==queue_.size()) {
        if(++round_>=policy_.max_attempts) { state_=State::aborted; return {}; }
        queue_=core_round(seed_,round_,policy_); index_=0;
        ready_at_=add(elapsed,queue_.front().cue.offset_ns);
        return {};
    }
    active_=queue_[index_++]; started_=elapsed; state_=State::active;
    return active_;
}
void CoreTrial::close(InvalidReason reason, TimeNs elapsed) {
    if(!active_) return;
    const auto b=active_->bucket;
    const bool valid=reason==InvalidReason::none;
    attempts_.push_back({active_->cue.id,reason,valid,warmup_});
    if(valid && b!=0 && !fulfilled_[b]) {
        fulfilled_[b]=true;
        if(b<=policy_.quotas.reversal) ++completed_.reversal;
        else if(b<=policy_.quotas.reversal+policy_.quotas.stop_peek) ++completed_.stop_peek;
        else ++completed_.ws_diagonal;
    }
    active_.reset();
    last_=elapsed;
    if(total(completed_)==total(policy_.quotas)) state_=State::complete;
    else {
        state_=State::ready;
        ready_at_=add(elapsed,index_<queue_.size()?queue_[index_].cue.offset_ns:policy_.min_gap_ns);
    }
}
bool CoreTrial::finish(std::uint64_t id, InvalidReason reason, TimeNs elapsed) {
    if(state_!=State::active || !active_ || active_->cue.id!=id || elapsed<last_) return false;
    if(elapsed>=deadline_ || elapsed-started_>=policy_.attempt_timeout_ns) {
        pause(elapsed,InvalidReason::timeout); return false;
    }
    close(reason,elapsed);
    return true;
}
void CoreTrial::pause(TimeNs elapsed, InvalidReason reason) {
    if(state_==State::complete || state_==State::aborted || state_==State::paused) return;
    elapsed=std::max(last_,elapsed);
    close(reason==InvalidReason::none?InvalidReason::wrong_context:reason,elapsed);
    last_=elapsed; state_=State::paused;
}
bool CoreTrial::resume(TimeNs elapsed, Gate gate) {
    if(state_!=State::paused || elapsed<last_ || !safe(gate)) return false;
    last_=elapsed;
    ready_at_=add(elapsed,policy_.settling_ns);
    deadline_=add(elapsed,policy_.safety_timeout_ns);
    state_=State::settling; return true;
}
void CoreTrial::abort(TimeNs elapsed) {
    if(state_==State::complete || state_==State::aborted) return;
    close(InvalidReason::wrong_context,std::max(last_,elapsed)); state_=State::aborted;
}
Window measure_window(std::span<const SimSample> samples, TimeNs edge,
                      double ax, double az, double eps) {
    auto unavailable=[] { Window w; w.missing=true; return w; };
    if(samples.size()<2 || !std::isfinite(ax) || !std::isfinite(az) ||
       std::abs(std::hypot(ax,az)-1)>1e-6 || !std::isfinite(eps) || eps<0 ||
       samples.front().consumed_ns>edge || samples.back().consumed_ns<=edge) return unavailable();
    const auto session=samples.front().session_id;
    const auto cue=samples.front().cue_id;
    const auto weapon=samples.front().weapon_id;
    if(!cue || weapon.empty()) return unavailable();
    for(std::size_t i=0;i<samples.size();++i) {
        const auto& s=samples[i];
        if(s.missing || s.accuracy==Accuracy::unknown || s.session_id!=session || s.cue_id!=cue ||
           s.weapon_id!=weapon || !std::isfinite(s.velocity_x_mps) || !std::isfinite(s.velocity_z_mps) ||
           !std::isfinite(s.horizontal_speed_mps) || s.horizontal_speed_mps<0 ||
           (i>0 && (s.consumed_ns<=samples[i-1].consumed_ns || s.tick<=samples[i-1].tick ||
                    s.tick-samples[i-1].tick!=1))) return unavailable();
    }
    Window w;
    auto before=std::upper_bound(samples.begin(),samples.end(),edge,
        [](TimeNs t,const SimSample& s){return t<s.consumed_ns;})-1;
    bool inside=before->accuracy==Accuracy::eligible;
    w.left_censored=inside;
    double signed_pos=0, distance=0, overshoot=0, max_pos=0;
    auto prev=before;
    for(auto it=before+1;it!=samples.end();++it) {
        const auto& s=*it;
        const auto start=std::max(edge,prev->consumed_ns);
        const double dt=double(s.consumed_ns-start)/double(second);
        const double f=double(start-prev->consumed_ns)/double(s.consumed_ns-prev->consumed_ns);
        const auto vx=prev->velocity_x_mps+f*(s.velocity_x_mps-prev->velocity_x_mps);
        const auto vz=prev->velocity_z_mps+f*(s.velocity_z_mps-prev->velocity_z_mps);
        signed_pos+=dt*0.5*((vx+s.velocity_x_mps)*ax+(vz+s.velocity_z_mps)*az);
        max_pos=std::max(max_pos,signed_pos);
        overshoot=std::max(overshoot,max_pos-signed_pos);
        if(!w.full_stop_ns) {
            distance+=dt*0.5*(std::hypot(vx,vz)+s.horizontal_speed_mps);
            if(s.horizontal_speed_mps<=eps) { w.full_stop_ns=s.consumed_ns; w.stopping_distance_m=distance; }
        }
        if(!w.exit_ns) {
            if(!inside && s.accuracy==Accuracy::eligible) {
                if(!w.entry_ns && !w.left_censored) w.entry_ns=s.consumed_ns;
                inside=true;
            } else if(inside && s.accuracy==Accuracy::ineligible) { w.exit_ns=s.consumed_ns; inside=false; }
        }
        prev=it;
    }
    w.right_censored=inside && !w.exit_ns;
    w.signed_displacement_m=signed_pos; w.overshoot_m=overshoot;
    return w;
}
bool same_map_context(const MapContext& a,const MapContext& b) noexcept {
    return !a.map_id.empty() && !a.scenario_id.empty() && !a.bot_policy.empty() && !a.loadout_id.empty() &&
        a.map_id==b.map_id && a.scenario_id==b.scenario_id && a.bot_policy==b.bot_policy &&
        a.loadout_id==b.loadout_id && a.seed==b.seed && a.difficulty==b.difficulty && a.spawn_order==b.spawn_order;
}
} // namespace av::calibration::scenarios
