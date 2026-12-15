#pragma once
// SPDX-License-Identifier: MIT
// Offline-only illustrative model. Not a verified Wooting firmware implementation.
#include <av/core/calibration_contracts.hpp>
#include <av/input/calibration_telemetry.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace av::calibration::replay {
inline constexpr unsigned model_version = 1;
inline constexpr unsigned max_candidates = 256;
enum class Block { none, unverified_model, missing_context, invalid_profile,
                   bad_trace, low_fidelity, no_baseline_edges, mismatch, budget };
struct Context {
    // All distances are calibrated micrometers; not normalized HID values.
    Micrometers travel{}, top{}, bottom{}, quantum{}, noise{}, static_hysteresis{};
    TimeNs max_gap_ns{}, match_ns{};
    unsigned minimum_edges{};
    double min_precision{}, min_recall{};
    TimeNs max_p95_ns{};
    std::uint64_t session{}, device{};
    std::string provenance;
    Evidence source{Evidence::unavailable};
    CaptureStats capture{};
    bool offline{}, consent{}, initially_released{}, mapping_verified{};
    bool conflict_clear{}, calibrated_depth{}, known_context{};
    // Model v1 has only synthetic semantics. No firmware allowlist exists yet.
};
struct Edge { Key key{}; bool down{}; TimeNs arrival{}; std::uint64_t sequence{}; };
struct Prediction {
    Block block{Block::missing_context};
    Evidence evidence{Evidence::unavailable};
    std::vector<Edge> edges;
    TimeNs largest_gap_ns{};
    // Poll-gap resolution bound only; excludes firmware/transport latency.
    Micrometers depth_uncertainty_um{};
    std::array<TimeNs,4> first_arrival{}, last_arrival{};
};
struct Agreement {
    unsigned matched{}, false_edges{}, missed{};
    std::optional<double> precision, recall;
    std::optional<TimeNs> median_abs_ns, p95_abs_ns;
    bool passes{};
};
struct Candidate {
    MovementProfile profile;
    Prediction prediction;
    // Only explicit synthetic target-edge fixtures supply a virtual score.
    std::optional<double> virtual_prior;
    std::size_t predicted_edge_count{};
};
struct Grid {
    Block block{Block::missing_context};
    Agreement baseline;
    std::vector<Candidate> candidates;
    bool neutral_prior{true};
    bool physical_validation_required{true};
};
inline std::optional<unsigned> index(Key k) {
    for (unsigned i=0;i<movement_keys.size();++i) if (movement_keys[i]==k) return i;
    return {};
}
inline Action action(unsigned i) {
    constexpr std::array values{Action::forward,Action::left,Action::backward,Action::right};
    return values[i];
}
inline bool valid_context(const Context& c) {
    return c.offline && c.consent && c.initially_released && c.mapping_verified &&
        c.conflict_clear && c.calibrated_depth && c.known_context &&
        c.session && c.device && !c.provenance.empty() &&
        c.travel>0 && c.top>=0 && c.bottom>=0 &&
        std::int64_t(c.top)+c.bottom<c.travel && c.quantum>0 && c.noise>=0 &&
        c.static_hysteresis>=0 && std::int64_t(c.noise)*2+c.quantum<c.travel && c.max_gap_ns && c.match_ns &&
        c.minimum_edges && c.max_p95_ns<=c.match_ns &&
        c.min_precision>0 && c.min_precision<=1 && c.min_recall>0 && c.min_recall<=1 &&
        c.capture.fault==Fault::none && !c.capture.dropped && !c.capture.missing &&
        !c.capture.sequence_gaps && !c.capture.repeats;
}
inline bool valid_profile(const MovementProfile& p,const Context& c) {
    if (!p.ap_um || !p.rt_enabled || *p.ap_um<=c.top ||
        *p.ap_um>=c.travel-c.bottom) return false;
    const auto noise_floor=std::int64_t(c.noise)*2+c.quantum;
    if (!*p.rt_enabled) return c.static_hysteresis>=noise_floor &&
        std::int64_t(*p.ap_um)-c.static_hysteresis>c.top;
    return p.rt_press_um && p.rt_release_um && p.continuous_rt &&
        *p.rt_press_um>=noise_floor && *p.rt_release_um>=noise_floor &&
        *p.rt_press_um<c.travel-c.top-c.bottom &&
        *p.rt_release_um<c.travel-c.top-c.bottom;
}
struct State {
    bool seen{}, down{}, armed{};
    Micrometers extremum{};
    TimeNs first{}, last{};
};
inline Prediction predict(const Context& c, MovementProfile profile,
                          std::span<const InputSample> samples) {
    Prediction out;
    // Synthetic-only policy is deliberate; an attested real trace is insufficient
    // without an exact firmware state machine and independent native validation.
    if (c.source!=Evidence::synthetic) {out.block=Block::unverified_model;return out;}
    if (!valid_context(c)) return out;
    profile=effective_profile(profile);
    if (!valid_profile(profile,c)) {out.block=Block::invalid_profile;return out;}
    if (samples.empty() || samples.size()>max_input_samples) {
        out.block=Block::budget;return out;
    }
    auto fail=[&](Block b) {out.block=b;out.edges.clear();return out;};
    std::array<State,4> states{};
    TimeNs last{};std::uint64_t sequence{};bool seen{};
    out.edges.reserve(samples.size()/4);
    for (const auto& s:samples) {
        auto k=index(s.key);
        if (!k || s.action!=action(*k) || s.session_id!=c.session ||
            s.session_device_id!=c.device || s.missing ||
            s.depth_kind!=DepthKind::measured_um || !s.measured_depth_um ||
            s.calibration_provenance!=c.provenance ||
            (seen && (s.arrival_ns<last || s.sequence<=sequence)) ||
            *s.measured_depth_um<0 || *s.measured_depth_um>c.travel)
            return fail(Block::bad_trace);
        // Arrival order only; hardware sample_ns is not assumed comparable to
        // OS digital arrival time. No interpolation across polling gaps.
        seen=true;last=s.arrival_ns;sequence=s.sequence;
        auto& st=states[*k];
        auto x=*s.measured_depth_um;
        if (x<=c.top) x=0;
        else if (x>=c.travel-c.bottom) x=c.travel;
        if (!st.seen) {
            if (x!=0) return fail(Block::bad_trace);
            st.seen=true;st.first=st.last=s.arrival_ns;
            continue;
        }
        const auto gap=s.arrival_ns-st.last;
        out.largest_gap_ns=std::max(out.largest_gap_ns,gap);
        if (!gap || gap>c.max_gap_ns) return fail(Block::low_fidelity);
        st.last=s.arrival_ns;
        const auto before=st.down;
        if (x==0) {
            st.down=st.armed=false;st.extremum=0;
        } else if (!*profile.rt_enabled) {
            if (!st.down && x>=*profile.ap_um) st.down=true;
            else if (st.down && x<=*profile.ap_um-c.static_hysteresis) st.down=false;
        } else if (!st.armed) {
            if (x>=*profile.ap_um) {st.armed=st.down=true;st.extremum=x;}
        } else if (!*profile.continuous_rt && x<*profile.ap_um) {
            st.armed=st.down=false;st.extremum=x;
        } else if (st.down) {
            st.extremum=std::max(st.extremum,x);
            if (st.extremum-x>=*profile.rt_release_um) {st.down=false;st.extremum=x;}
        } else {
            st.extremum=std::min(st.extremum,x);
            if (x-st.extremum>=*profile.rt_press_um) {st.down=true;st.extremum=x;}
        }
        if (st.down!=before) out.edges.push_back({s.key,st.down,s.arrival_ns,s.sequence});
    }
    for (const auto& st:states) {
        if (!st.seen || st.last==st.first || st.first-samples.front().arrival_ns>c.max_gap_ns ||
            last-st.last>c.max_gap_ns) return fail(Block::low_fidelity);
    }
    for (unsigned k=0;k<states.size();++k) {
        out.first_arrival[k]=states[k].first;out.last_arrival[k]=states[k].last;
    }
    out.depth_uncertainty_um=static_cast<Micrometers>(std::int64_t(c.noise)*2+c.quantum);
    out.block=Block::none;out.evidence=Evidence::synthetic;
    return out;
}
inline TimeNs distance(TimeNs a,TimeNs b) {return a>b?a-b:b-a;}
inline Agreement compare(const Context& c,const Prediction& prediction,
                         std::span<const DigitalEdge> captured) {
    Agreement a;
    if (prediction.block!=Block::none || captured.empty() ||
        captured.size()>max_input_samples) return a;
    std::array<std::vector<Edge>,4> p,r;
    std::array<bool,4> held{};
    TimeNs last{};std::uint64_t seq{};bool seen{};
    for (const auto& e:captured) {
        auto k=index(e.key);
        if (!k || e.action!=action(*k) || e.session_id!=c.session ||
            e.session_device_id!=c.device || e.missing || held[*k]==e.down ||
            e.arrival_ns<prediction.first_arrival[*k] || e.arrival_ns>prediction.last_arrival[*k] ||
            (seen && (e.arrival_ns<last || e.sequence<=seq))) return a;
        held[*k]=e.down;seen=true;last=e.arrival_ns;seq=e.sequence;
        r[*k].push_back({e.key,e.down,e.arrival_ns,e.sequence});
    }
    for (const auto& e:prediction.edges) {
        auto k=index(e.key);if (!k) return a;
        p[*k].push_back(e);
    }
    std::vector<TimeNs> residual;
    for (unsigned k=0;k<4;++k) {
        std::size_t i=0,j=0;
        // Monotonic one-to-one pairing, no reuse, no cross-key ordering guesses.
        while (i<p[k].size() && j<r[k].size()) {
            auto x=p[k][i],y=r[k][j];
            if (x.down==y.down && distance(x.arrival,y.arrival)<=c.match_ns) {
                residual.push_back(distance(x.arrival,y.arrival));++i;++j;++a.matched;
            } else if (x.arrival<=y.arrival) {++i;++a.false_edges;}
            else {++j;++a.missed;}
        }
        a.false_edges+=static_cast<unsigned>(p[k].size()-i);
        a.missed+=static_cast<unsigned>(r[k].size()-j);
    }
    if (a.matched+a.false_edges) a.precision=double(a.matched)/(a.matched+a.false_edges);
    if (a.matched+a.missed) a.recall=double(a.matched)/(a.matched+a.missed);
    if (!residual.empty()) {
        std::sort(residual.begin(),residual.end());
        const auto n=residual.size();
        a.median_abs_ns=residual[(n-1)/2]+(residual[n/2]-residual[(n-1)/2])/2;
        a.p95_abs_ns=residual[(95*n+99)/100-1];
    }
    a.passes=a.matched>=c.minimum_edges && a.precision && a.recall && a.p95_abs_ns &&
        *a.precision>=c.min_precision && *a.recall>=c.min_recall && *a.p95_abs_ns<=c.max_p95_ns;
    return a;
}
// Targets must be separately constructed synthetic expectations, not physical
// baseline captures masquerading as desired human movement. Candidate replay
// never yields a physical score or a recommendation. No sim inputs are emitted.
inline Grid evaluate(const Context& c,const MovementProfile& baseline,
                     std::span<const InputSample> samples,
                     std::span<const DigitalEdge> captured,
                     std::span<const MovementProfile> candidates,
                     std::span<const DigitalEdge> synthetic_targets={}) {
    Grid out;
    if (candidates.size()>max_candidates) {out.block=Block::budget;return out;}
    auto base=predict(c,baseline,samples);
    out.block=base.block;
    if (base.block!=Block::none) return out;
    if (captured.empty()) {out.block=Block::no_baseline_edges;return out;}
    // Require reference edges to lie within the acquired analog interval.
    for (const auto& e:captured) if (e.arrival_ns<samples.front().arrival_ns ||
        e.arrival_ns>samples.back().arrival_ns) {out.block=Block::bad_trace;return out;}
    out.baseline=compare(c,base,captured);
    if (!out.baseline.passes) {out.block=Block::mismatch;return out;}
    for (auto profile:candidates) {
        profile=effective_profile(profile);
        if (std::any_of(out.candidates.begin(),out.candidates.end(),
            [&](const Candidate& x){return x.profile==profile;})) continue;
        Candidate candidate{profile,predict(c,profile,samples),{},0};
        if (!synthetic_targets.empty() && candidate.prediction.block==Block::none) {
            auto a=compare(c,candidate.prediction,synthetic_targets);
            if (a.precision && a.recall && *a.precision+*a.recall>0)
                candidate.virtual_prior=2*(*a.precision)*(*a.recall)/(*a.precision+*a.recall);
        }
        candidate.predicted_edge_count=candidate.prediction.edges.size();
        // Retain summaries only: O(samples + candidates), not a trace per candidate.
        std::vector<Edge>{}.swap(candidate.prediction.edges);
        out.candidates.push_back(std::move(candidate));
    }
    // Real ranking is intentionally neutral even when illustrative scores exist.
    return out;
}
class GatedPredictor final : public ReplayPredictor {
public:
    TrialResult predict(const TrialPlan& plan,std::span<const InputSample>,
                        std::span<const DigitalEdge>) override {
        TrialResult result;result.plan=plan;
        // Existing shared interface lacks exact model, context and diagnostics.
        // Do not infer them; expose typed offline API above for fixtures only.
        return result;
    }
};
} // namespace av::calibration::replay
