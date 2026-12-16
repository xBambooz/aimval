#pragma once
// SPDX-License-Identifier: MIT
// Offline scoring of preclassified, matched cue attempts. No native activation.
#include <av/core/calibration_contracts.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <vector>
#include <limits>
#include <utility>

namespace av::calibration::optimizer {
struct Window {
    std::optional<TimeNs> entry, exit; // authoritative predicate, not fixed duration
    bool censored{};
};
struct Observation {
    unsigned slot{}; // stable quota slot, reused for retries
    std::uint64_t cue_id{};
    InvalidReason invalid{InvalidReason::missing_data};
    bool warmup{}, valid{}, expects_shot{}, accidental_press{}, accidental_release{}, overlap{};
    std::optional<TimeNs> cue_time, edge_time, shot_time;
    Window window;
    std::optional<double> signed_velocity_mps, movement_error_deg, weapon_base_error_deg;
    std::optional<double> reversal_ms, stopping_distance_m, overshoot_m;
    std::optional<bool> hit, shot_eligible; // actual sim predicate at first intended shot
    std::optional<double> analog_depth_um; // diagnostic only
    Action direction{Action::unbound}, secondary{Action::unbound};
    CueKind kind{CueKind::rest};
};
struct Raw {
    std::optional<double> cue_to_entry_ms, edge_to_entry_ms, window_ms, shot_from_center_ms,
        shot_from_entry_ms, shot_from_exit_ms, signed_velocity_mps, movement_error_deg,
        weapon_base_error_deg, reversal_ms, stopping_distance_m, overshoot_m;
};
inline double delta_ms(TimeNs a, TimeNs b) {
    return a >= b ? double(a-b)/1e6 : -double(b-a)/1e6;
}
inline bool finite(double x) { return std::isfinite(x); }
inline bool nonnegative(std::optional<double> x) { return x && finite(*x) && *x>=0; }
inline Raw raw(const Observation& x) {
    Raw r;
    r.signed_velocity_mps=x.signed_velocity_mps; r.movement_error_deg=x.movement_error_deg;
    r.weapon_base_error_deg=x.weapon_base_error_deg; r.reversal_ms=x.reversal_ms;
    r.stopping_distance_m=x.stopping_distance_m; r.overshoot_m=x.overshoot_m;
    if (x.window.censored || !x.window.entry) return r;
    auto e=*x.window.entry;
    if (x.cue_time) r.cue_to_entry_ms=delta_ms(e,*x.cue_time);
    if (x.edge_time) r.edge_to_entry_ms=delta_ms(e,*x.edge_time);
    if (x.shot_time) r.shot_from_entry_ms=delta_ms(*x.shot_time,e);
    if (x.window.exit && *x.window.exit>=e) {
        auto end=*x.window.exit;
        r.window_ms=delta_ms(end,e);
        if (x.shot_time) {
            r.shot_from_center_ms=delta_ms(*x.shot_time,e)-*r.window_ms/2;
            r.shot_from_exit_ms=delta_ms(*x.shot_time,end);
        }
    }
    return r;
}
struct Slot {
    unsigned id{};
    CueKind kind{CueKind::rest};
    Action direction{Action::unbound};
    bool expects_shot{};
    Action secondary{Action::unbound}; // diagonal schedule must be frozen
    bool operator==(const Slot&) const = default;
};
struct Policy {
    unsigned version{}; // 0 blocked; coordinator must freeze after feasibility/noise study
    std::vector<Slot> slots; // identical across paired blocks
    double speed_target_ms{}, consistency_scale_ms{}, reversal_target_ms{}, peek_target_m{};
    double min_delta{}, max_missing{}, max_accidental{}, max_failure{}, tail_margin_ms{},
        max_drift{}, transfer_margin{}, confidence{},
        failure_margin{}, accidental_margin{};
    unsigned min_pairs{}, bootstrap_draws{};
    std::uint64_t bootstrap_seed{};
    bool preregistered{};
};
inline bool fraction(double x) { return finite(x) && x>=0 && x<=1; }
inline bool reversal(CueKind k) { return k==CueKind::reversal; }
inline bool peek(CueKind k) { return k==CueKind::micro_peek || k==CueKind::wide_peek || k==CueKind::release_stop; }
inline bool ws(CueKind k) { return k==CueKind::forward_backward || k==CueKind::diagonal; }
inline bool valid_policy(const Policy& p) {
    if (!p.preregistered || !p.version || p.min_pairs<2 || p.bootstrap_draws<100 ||
        p.bootstrap_draws>100000 || !finite(p.confidence) || p.confidence<=0 || p.confidence>=1)
        return false;
    for(double v:{p.speed_target_ms,p.consistency_scale_ms,p.reversal_target_ms,p.peek_target_m,p.min_delta})
        if(!finite(v)||v<=0) return false;
    for(double v:{p.max_missing,p.max_accidental,p.max_failure,p.max_drift,p.transfer_margin,p.failure_margin,p.accidental_margin})
        if(!fraction(v)) return false;
    if(!finite(p.tail_margin_ms)||p.tail_margin_ms<0||p.min_delta>1) return false;
    std::set<unsigned> ids;
    std::map<std::pair<CueKind,Action>,unsigned> counts, shot_counts;
    unsigned diag_left=0,diag_right=0,diag_forward=0,diag_backward=0;
    std::array<unsigned,3> quota{};
    bool shot=false;
    for(auto s:p.slots) {
        if(!s.id || !ids.insert(s.id).second || s.direction==Action::unbound) return false;
        if(s.kind==CueKind::diagonal) {
            bool lateral=s.direction==Action::left||s.direction==Action::right;
            bool secondary_lateral=s.secondary==Action::left||s.secondary==Action::right;
            if(s.secondary==Action::unbound||lateral==secondary_lateral) return false;
        } else if(s.secondary!=Action::unbound) return false;
        if(reversal(s.kind)) ++quota[0]; else if(peek(s.kind)) ++quota[1];
        else if(ws(s.kind)) ++quota[2]; else return false;
        if(s.kind==CueKind::diagonal) {
            diag_left+=s.secondary==Action::left; diag_right+=s.secondary==Action::right;
            diag_forward+=s.secondary==Action::forward; diag_backward+=s.secondary==Action::backward;
        }
        ++counts[{s.kind,s.direction}];
        if(s.expects_shot) ++shot_counts[{s.kind,s.direction}];
        shot|=s.expects_shot;
    }
    for(auto [key,n]:counts) {
        auto [kind,d]=key;
        Action opposite=Action::unbound;
        switch(d) {
            case Action::left: opposite=Action::right; break;
            case Action::right: opposite=Action::left; break;
            case Action::forward: opposite=Action::backward; break;
            case Action::backward: opposite=Action::forward; break;
            default: return false;
        }
        auto it=counts.find({kind,opposite});
        if(it==counts.end()||it->second!=n||shot_counts[key]!=shot_counts[{kind,opposite}]) return false;
    }
    return shot && diag_left==diag_right && diag_forward==diag_backward && quota[0]>=12 && quota[1]>=6 && quota[2]>=4 &&
        counts.contains({CueKind::reversal,Action::left}) &&
        counts.contains({CueKind::micro_peek,Action::left}) &&
        counts.contains({CueKind::wide_peek,Action::left}) &&
        counts.contains({CueKind::release_stop,Action::left}) &&
        counts.contains({CueKind::forward_backward,Action::forward}) &&
        (counts.contains({CueKind::diagonal,Action::left}) || counts.contains({CueKind::diagonal,Action::forward}));
}
inline double quantile(std::vector<double> xs,double q) {
    if(xs.empty()) return std::numeric_limits<double>::quiet_NaN();
    std::sort(xs.begin(),xs.end());
    double pos=q*double(xs.size()-1);
    auto i=static_cast<std::size_t>(pos);
    return xs[i]+(xs[std::min(i+1,xs.size()-1)]-xs[i])*(pos-double(i));
}
inline double median(const std::vector<double>& xs) { return quantile(xs,.5); }
inline double mad(const std::vector<double>& xs) {
    std::vector<double> d; double m=median(xs);
    for(double x:xs) d.push_back(std::abs(x-m));
    return median(d);
}
inline double utility(double x,double scale) { return 1.0/(1.0+x/scale); }
struct Block {
    std::uint64_t pair_id{}, seed{};
    std::string context; // frozen equivalent rifle/ruleset/schedule/context fingerprint
    std::string profile_id; // local controller-validated identity, never uploaded
    Evidence evidence{Evidence::unavailable};
    bool physical{}, capture_complete{}, final_block{};
    std::vector<Observation> attempts;
};
struct Summary {
    bool complete{}, reliable{};
    unsigned valid{}, attempts{}, rejected{}, missing{}, accidental{}, missed{}, overlaps{};
    unsigned analog_available{}, hits{}, shots{}, consistency_strata{};
    double score{}, failure_rate{}, missing_rate{}, accidental_rate{}, p90_ms{};
    double median_ms{}, mad_ms{}, eligible_rate{};
    std::map<std::pair<CueKind,Action>,double> directional_p90_ms;
    std::map<std::pair<CueKind,Action>,double> directional_failure;
    std::array<double,6> components{};
    std::vector<Raw> measurements;
};
struct Group {
    unsigned attempts{}, valid{}, shots{}, eligible{};
    double speed_sum{}, reversal_sum{}, peek_sum{};
    std::vector<double> latency;
};
inline Summary score(const Block& b,const Policy& p) {
    Summary out;
    if(!valid_policy(p)||!b.capture_complete||b.context.empty()||!b.pair_id||
       b.evidence==Evidence::unavailable||b.attempts.size()>4096) return out;
    std::map<unsigned,Slot> slots;
    for(auto s:p.slots) slots.emplace(s.id,s);
    std::set<unsigned> completed;
    std::set<std::uint64_t> cue_ids;
    std::map<std::pair<CueKind,Action>,Group> groups;
    std::vector<double> latencies;
    unsigned control_attempts=0, control_failures=0;
    for(const auto& a:b.attempts) {
        if(a.warmup) continue;
        if(!a.cue_id||!cue_ids.insert(a.cue_id).second) return {};
        if(a.slot==0) { // Agent 04 rest/travel controls: no quota credit
            ++out.attempts; ++control_attempts;
            bool accident=a.accidental_press||a.accidental_release||a.invalid==InvalidReason::accidental_input;
            bool overlap=a.overlap||a.invalid==InvalidReason::overlap;
            out.accidental+=accident; out.overlaps+=overlap;
            out.missing+=a.invalid==InvalidReason::missing_data;
            out.missed+=a.invalid==InvalidReason::missed_cue;
            if(!a.valid||a.invalid!=InvalidReason::none||accident||overlap||a.shot_time||a.expects_shot) {
                ++out.rejected; ++control_failures;
            }
            continue;
        }
        auto it=slots.find(a.slot);
        if(it==slots.end()||
           completed.contains(a.slot)||a.expects_shot!=it->second.expects_shot) return {};
        auto s=it->second;
        if(a.direction!=s.direction||a.kind!=s.kind||a.secondary!=s.secondary) return {};
        auto& g=groups[{s.kind,s.direction}];
        ++out.attempts; ++g.attempts;
        bool accident=a.accidental_press||a.accidental_release||a.invalid==InvalidReason::accidental_input;
        bool overlap=a.overlap||a.invalid==InvalidReason::overlap;
        out.accidental+=accident; out.overlaps+=overlap;
        out.missed+=a.invalid==InvalidReason::missed_cue;
        auto r=raw(a);
        bool missing=a.invalid==InvalidReason::missing_data;
        if(a.valid && a.invalid==InvalidReason::none) {
            missing |= !a.cue_time||!a.edge_time||!nonnegative(r.cue_to_entry_ms)||
                !nonnegative(r.edge_to_entry_ms)||!nonnegative(r.window_ms)||
                (a.cue_time&&a.edge_time&&*a.edge_time<*a.cue_time)||
                (reversal(s.kind)&&!nonnegative(a.reversal_ms))||
                (peek(s.kind)&&(!nonnegative(a.overshoot_m)||!nonnegative(a.stopping_distance_m)))||
                (s.expects_shot&&a.shot_time&&(!a.shot_eligible||!a.signed_velocity_mps||
                    !finite(*a.signed_velocity_mps)||!nonnegative(a.movement_error_deg)||
                    (a.cue_time&&*a.shot_time<*a.cue_time)));
        }
        out.missing+=missing;
        if(!a.valid||a.invalid!=InvalidReason::none||missing||accident||overlap||(!s.expects_shot&&a.shot_time)) { ++out.rejected; continue; }
        completed.insert(a.slot); ++g.valid; ++out.valid;
        out.measurements.push_back(r);
        out.analog_available+=nonnegative(a.analog_depth_um);
        g.latency.push_back(*r.edge_to_entry_ms); latencies.push_back(*r.edge_to_entry_ms);
        if(s.expects_shot) {
            ++g.shots;
            if(a.shot_time) { ++out.shots; out.hits+=a.hit.value_or(false); }
            if(a.shot_time&&a.shot_eligible==true&&*a.shot_time>=*a.window.entry&&
               *a.shot_time<*a.window.exit) {
                ++g.eligible;
                g.speed_sum+=utility(delta_ms(*a.shot_time,*a.cue_time),p.speed_target_ms);
            }
        }
        if(reversal(s.kind)) g.reversal_sum+=utility(*a.reversal_ms,p.reversal_target_ms);
        if(peek(s.kind)) g.peek_sum+=utility(*a.overshoot_m,p.peek_target_m);
    }
    if(!out.attempts) return out;
    out.failure_rate=double(out.rejected)/out.attempts;
    out.missing_rate=double(out.missing)/out.attempts;
    out.accidental_rate=double(out.accidental)/out.attempts;
    if(completed.size()!=slots.size()||control_attempts<2) return out;
    std::array<unsigned,6> n{};
    for(const auto& [key,g]:groups) {
        if(!g.valid) return out;
        out.directional_p90_ms[key]=quantile(g.latency,.9);
        out.directional_failure[key]=1.-double(g.valid)/g.attempts;
        auto add=[&](unsigned i,double x){out.components[i]+=x;++n[i];};
        if(g.shots) { add(0,double(g.eligible)/g.shots); add(1,g.speed_sum/g.shots); }
        if(g.latency.size()>=2) {
            add(2,utility(mad(g.latency),p.consistency_scale_ms)); ++out.consistency_strata;
        }
        if(reversal(key.first)) add(3,g.reversal_sum/g.valid);
        add(4,double(g.valid)/g.attempts);
        if(peek(key.first)) add(5,g.peek_sum/g.valid);
    }
    if(control_attempts) {
        out.components[4]+=1.-double(control_failures)/control_attempts; ++n[4];
    }
    for(unsigned i=0;i<6;++i) {
        if(!n[i]) return out;
        out.components[i]/=n[i];
        out.score+=out.components[i]*proposed_score_weights[i]/100.;
    }
    out.eligible_rate=out.components[0];
    out.median_ms=median(latencies); out.mad_ms=mad(latencies); out.p90_ms=quantile(latencies,.9);
    out.complete=true;
    out.reliable=out.failure_rate<=p.max_failure&&out.missing_rate<=p.max_missing&&
        out.accidental_rate<=p.max_accidental&&
        (!control_attempts||double(control_failures)/control_attempts<=p.max_failure);
    for(const auto& [key,rate]:out.directional_failure) {
        (void)key; out.reliable &= rate<=p.max_failure;
    }
    return out;
}
struct Paired {
    Block baseline,candidate;
};
struct Comparison {
    Outcome outcome{Outcome::inconclusive};
    std::optional<double> delta;
    std::optional<Interval> interval;
    unsigned pairs{};
    bool reliability_pass{}, drift_pass{}, transfer_pass{};
};
inline Interval bootstrap(const std::vector<double>& values,const Policy& p) {
    if(values.empty()||!valid_policy(p)) return {};
    std::mt19937_64 rng(p.bootstrap_seed);
    std::vector<double> draws; draws.reserve(p.bootstrap_draws);
    // Rejection mapping is deterministic across standard library implementations.
    auto count=static_cast<std::uint64_t>(values.size());
    auto limit=std::numeric_limits<std::uint64_t>::max()-
        std::numeric_limits<std::uint64_t>::max()%count;
    for(unsigned i=0;i<p.bootstrap_draws;++i) {
        double total=0;
        for(std::size_t j=0;j<values.size();++j) {
            auto r=rng(); while(r>=limit) r=rng();
            total+=values[static_cast<std::size_t>(r%count)];
        }
        draws.push_back(total/double(values.size()));
    }
    double alpha=(1-p.confidence)/2;
    return {quantile(draws,alpha),quantile(draws,1-alpha),p.confidence};
}
// Transfer deltas are separate paired block summaries on the same frozen [0,1]
// utility scale; require separate map and freestyle intervals. No pooled composite.
struct TransferPair {
    std::uint64_t pair_id{}, seed{};
    MapContext baseline_context,candidate_context;
    double baseline{}, candidate{};
    Evidence evidence{Evidence::unavailable};
    bool physical{}, complete{};
    std::string baseline_profile_id,candidate_profile_id;
};
inline bool same_context(const MapContext& a,const MapContext& b) {
    return a.map_id==b.map_id&&a.scenario_id==b.scenario_id&&a.bot_policy==b.bot_policy&&
        a.loadout_id==b.loadout_id&&a.seed==b.seed&&a.difficulty==b.difficulty&&a.spawn_order==b.spawn_order;
}
inline bool physical_evidence(Evidence e) { return e==Evidence::manual_self_report||e==Evidence::native_verified; }
inline bool transfer_ok(std::span<const TransferPair> pairs,const Policy& p,Evidence evidence,
                        const std::string& baseline_id,const std::string& candidate_id) {
    if(pairs.size()<p.min_pairs) return false;
    std::set<std::uint64_t> ids,seeds; std::vector<double> d;
    for(const auto& t:pairs) {
        if(!t.pair_id||!ids.insert(t.pair_id).second||!seeds.insert(t.seed).second||!t.complete||!t.physical||
           t.evidence!=evidence||!physical_evidence(t.evidence)||
           t.baseline_profile_id!=baseline_id||t.candidate_profile_id!=candidate_id||
           !same_context(t.baseline_context,t.candidate_context)||t.baseline_context.map_id.empty()||
           t.baseline_context.scenario_id.empty()||t.baseline_context.bot_policy.empty()||
           t.baseline_context.loadout_id.empty()||t.seed!=t.baseline_context.seed||
           !fraction(t.baseline)||!fraction(t.candidate)) return false;
        d.push_back(t.candidate-t.baseline);
    }
    return bootstrap(d,p).lower>=-p.transfer_margin;
}
inline Comparison compare(std::span<const Paired> pairs,const Policy& p,
                          std::span<const TransferPair> map={},std::span<const TransferPair> freestyle={},
                          Mode mode=Mode::benchmark_only) {
    Comparison c;
    if(!valid_policy(p)) return c;
    if(mode==Mode::benchmark_only) { c.outcome=Outcome::benchmark_only; return c; }
    if(pairs.size()<p.min_pairs) return c;
    Evidence required=mode==Mode::manual?Evidence::manual_self_report:Evidence::native_verified;
    std::set<std::uint64_t> ids,seeds;
    std::vector<double> d,bases;
    const auto& baseline_id=pairs.front().baseline.profile_id;
    const auto& candidate_id=pairs.front().candidate.profile_id;
    if(baseline_id.empty()||candidate_id.empty()||baseline_id==candidate_id) return c;
    c.reliability_pass=true;
    for(const auto& pair:pairs) {
        const auto& b=pair.baseline; const auto& a=pair.candidate;
        if(!b.pair_id||b.pair_id!=a.pair_id||!ids.insert(b.pair_id).second||
           b.seed!=a.seed||!seeds.insert(b.seed).second||b.context!=a.context||
           b.profile_id!=baseline_id||a.profile_id!=candidate_id||b.evidence!=required||a.evidence!=required||
           !b.physical||!a.physical||!b.final_block||!a.final_block) return {};
        auto bs=score(b,p),as=score(a,p);
        if(!bs.complete||!as.complete) return {};
        c.reliability_pass &= bs.reliable&&as.reliable&&as.p90_ms<=bs.p90_ms+p.tail_margin_ms&&
            as.failure_rate<=bs.failure_rate+p.failure_margin&&
            as.accidental_rate<=bs.accidental_rate+p.accidental_margin;
        for(const auto& [key,tail]:as.directional_p90_ms)
            c.reliability_pass &= tail<=bs.directional_p90_ms.at(key)+p.tail_margin_ms&&
                as.directional_failure.at(key)<=bs.directional_failure.at(key)+p.failure_margin;
        d.push_back(as.score-bs.score); bases.push_back(bs.score);
    }
    c.pairs=static_cast<unsigned>(d.size());
    c.delta=std::accumulate(d.begin(),d.end(),0.)/double(d.size());
    c.interval=bootstrap(d,p);
    auto [lo,hi]=std::minmax_element(bases.begin(),bases.end());
    c.drift_pass=*hi-*lo<=p.max_drift;
    c.transfer_pass=transfer_ok(map,p,required,baseline_id,candidate_id)&&
        transfer_ok(freestyle,p,required,baseline_id,candidate_id);
    if(!c.drift_pass||!c.reliability_pass) return c;
    if(c.interval->upper < -p.min_delta) c.outcome=Outcome::baseline_wins;
    else if(c.transfer_pass&&c.interval->lower>p.min_delta) c.outcome=Outcome::recommend_candidate;
    return c;
}
} // namespace av::calibration::optimizer
