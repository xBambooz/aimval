#pragma once
// Agent 09 source-only fixture controller. Deliberately no adapter, telemetry or native I/O.
#include "scheduler.hpp"

namespace av::calibration::session {
inline bool snapshot_valid(const Snapshot& s) {
    if(!s.complete||s.local_recovery_token.empty()||s.local_integrity_hash.empty()) return false;
    for(const auto& k:s.original_keys) if(!k.ap_um||!k.rt_enabled) return false;
    return true;
}
inline bool same_snapshot(const Snapshot& a,const Snapshot& b) {
    return snapshot_valid(a)&&snapshot_valid(b)&&
           a.local_recovery_token==b.local_recovery_token&&a.local_integrity_hash==b.local_integrity_hash&&
           a.original_slot==b.original_slot&&a.original_keys==b.original_keys;
}
inline bool original_readback(const Readback& r,const Snapshot& s) {
    // Preserve inactive fields and asymmetric original values exactly.
    return r.complete&&s.complete&&r.keys==s.original_keys;
}
inline std::optional<MovementProfile> uniform_original(const Snapshot& s) {
    if(!s.complete) return {};
    for(const auto& k:s.original_keys) if(k!=s.original_keys.front()) return {};
    return s.original_keys.front();
}
inline bool same_quotas(const Quotas& a,const Quotas& b) {
    return a.reversal==b.reversal&&a.stop_peek==b.stop_peek&&a.ws_diagonal==b.ws_diagonal;
}
inline bool fulfills(const Metrics& m,const Quotas& q) {
    return m.completed_quotas.reversal>=q.reversal&&m.completed_quotas.stop_peek>=q.stop_peek&&
           m.completed_quotas.ws_diagonal>=q.ws_diagonal&&m.valid_movements>=q.reversal+q.stop_peek+q.ws_diagonal;
}
inline bool same_map(const std::optional<MapContext>& a,const std::optional<MapContext>& b) {
    if(a.has_value()!=b.has_value()) return false;
    if(!a) return true;
    return a->map_id==b->map_id&&a->scenario_id==b->scenario_id&&a->bot_policy==b->bot_policy&&
           a->loadout_id==b->loadout_id&&a->seed==b->seed&&a->difficulty==b->difficulty&&a->spawn_order==b->spawn_order;
}
enum class FixtureStep { idle, snapshot, practice, apply_or_restore, settle, core, map, freestyle,
                         restore, extension_offer, results, aborted, recovery };
struct FixtureSummary {
    unsigned completed{},distinct_candidates{};
    bool coverage_complete{},asymmetric_baseline{},compare{};
    Outcome outcome{Outcome::inconclusive};
    Evidence evidence{Evidence::synthetic};
    std::optional<double> baseline_score_drift; // absolute difference, fixture only; no threshold frozen.
};
enum class Interrupt { focus_loss, device_error, quality_loss, sleep, conflict, fatigue, timeout, consent_revoked };

// Public production gate. Only this disabled controller may be exposed until 00/11
// implement the authenticated device and scoring seams. FixtureSession is test-only.
class DisabledController final : public SessionController {
public:
    SessionView view() const override {return {};}
    Status start(const TrialPlan&,const Consent&) override {return Status::denied;}
    Status confirm_manual(const MovementProfile&) override {return Status::denied;}
    Status extend(bool) override {return Status::denied;}
    Status compare() override {return Status::denied;}
    Status start_compare(const MovementProfile&,const MovementProfile&,Rifle,const Consent&) override {return Status::denied;}
    Status pause(bool) override {return Status::denied;}
    Status apply(const Consent&) override {return Status::denied;}
    Status abort() override {return Status::denied;}
};

// Explicitly synthetic state-machine harness; all callbacks are synthetic evidence.
// It cannot construct, invoke, or persist through a DeviceAdapter, HistoryStore or ScoreEngine.
class FixtureSession final : public SessionController {
    Device device_;
    TrialPlan template_;
    FixtureStep step_{FixtureStep::idle};
    std::optional<Snapshot> original_;
    std::optional<Scheduler> schedule_;
    std::optional<Block> block_;
    std::optional<TrialPlan> plan_;
    std::optional<TrialResult> core_;
    std::optional<Metrics> map_;
    std::optional<std::pair<MovementProfile,MovementProfile>> comparison_;
    Status restored_{Status::unavailable};
    bool aborting_{},extension_pending_{},manual_confirmed_{},paused_{};
    std::optional<Interrupt> interrupt_;
    unsigned valid_{},invalid_{};
    Quotas completed_quotas_;
    Status enter_restore(bool aborting) {
        aborting_|=aborting; step_=FixtureStep::restore; restored_=Status::restore_required;
        block_.reset(); plan_.reset(); core_.reset(); map_.reset(); manual_confirmed_=false;
        valid_=invalid_=0; completed_quotas_={};
        if(!original_) {step_=FixtureStep::aborted; restored_=Status::unavailable;}
        return Status::restore_required;
    }
    bool setup_valid(const TrialPlan& p,const Consent& c) const {
        return c.local_capture && p.version==schema_version && device_.session_device_id!=0 &&
               capability_ok(device_.capabilities) && device_.capabilities.mode!=Mode::benchmark_only &&
               device_.capabilities.rt_enable.support==Support::supported &&
               p.blind && p.exclude_warmup && !p.scenario_id.empty()&&!p.ruleset_id.empty() &&
               ((p.rifle==Rifle::vandal&&p.weapon_id=="vandal")||(p.rifle==Rifle::phantom&&p.weapon_id=="phantom")) &&
               same_quotas(p.quotas,Quotas{12,6,4}) && p.valid_movement_quota==22 &&
               p.validation && !p.validation->map_id.empty()&&!p.validation->scenario_id.empty()&&
               !p.validation->bot_policy.empty()&&!p.validation->loadout_id.empty();
    }
    Status start_impl(const TrialPlan& p,const Consent& c) {
        if(step_!=FixtureStep::idle) return Status::denied;
        if(!setup_valid(p,c)) return Status::invalid;
        template_=p; template_.cues.clear(); // actual cue construction is an unimplemented shared seam.
        step_=FixtureStep::snapshot; return Status::ok;
    }
    Status next_block() {
        if(!schedule_) return enter_restore(true);
        block_=schedule_->next();
        if(!block_) return enter_restore(false);
        plan_=template_;
        plan_->seed=block_->seed;
        plan_->requested=block_->candidate.value_or(MovementProfile{});
        plan_->baseline=uniform_original(*original_);
        switch(block_->stage) {
            case Stage::baseline: plan_->phase=Phase::baseline; break;
            case Stage::broad: case Stage::adaptive: plan_->phase=Phase::candidate; break;
            case Stage::compare: plan_->phase=Phase::compare; break;
            default: plan_->phase=Phase::finalist; break;
        }
        if(block_->transfer) plan_->validation->seed=block_->seed;
        else plan_->validation.reset();
        valid_=invalid_=0; completed_quotas_={}; manual_confirmed_=false;
        core_.reset(); map_.reset(); restored_=Status::restore_required;
        step_=FixtureStep::apply_or_restore; return Status::ok;
    }
    bool result_valid(const TrialResult& r) const {
        if(!plan_ || r.version!=schema_version || r.evidence!=Evidence::synthetic || r.physical_test ||
           !r.conclusive || r.plan.version!=schema_version || r.plan.seed!=plan_->seed ||
           r.plan.phase!=plan_->phase || r.plan.rifle!=plan_->rifle ||
           r.plan.weapon_id!=plan_->weapon_id || r.plan.scenario_id!=plan_->scenario_id ||
           r.plan.ruleset_id!=plan_->ruleset_id || r.plan.requested!=plan_->requested ||
           r.plan.baseline!=plan_->baseline || !same_map(r.plan.validation,plan_->validation) ||
           !r.plan.blind || !r.plan.exclude_warmup || !same_quotas(r.plan.quotas,plan_->quotas) ||
           r.plan.valid_movement_quota!=plan_->valid_movement_quota ||
           !fulfills(r.metrics,plan_->quotas) || r.metrics.missing_samples || r.metrics.dropped_samples ||
           !r.metrics.score || !std::isfinite(*r.metrics.score)||*r.metrics.score<0||*r.metrics.score>1 ||
           !r.readback || !block_) return false;
        return block_->candidate?r.readback->matches(*block_->candidate):original_readback(*r.readback,*original_);
    }
    static bool transfer_metric(const Metrics& m) {
        return m.valid_movements>0 && !m.missing_samples&&!m.dropped_samples && m.score&&
               std::isfinite(*m.score)&&*m.score>=0&&*m.score<=1;
    }
    Status finish_block() {
        if(!core_||!schedule_->record(core_->metrics.score)) return enter_restore(true);
        // Do not publish per-candidate score through the frozen view.
        core_.reset(); return next_block();
    }
public:
    explicit FixtureSession(Device device,TrialPlan compare_template={})
        :device_(std::move(device)),template_(std::move(compare_template)) {}
    FixtureStep fixture_step() const {return step_;}
    // Internal fixture seam; never pass this to UI. Deliberately not a live TrialPlan producer.
    std::optional<TrialPlan> fixture_plan() const {return plan_;}
    Status start(const TrialPlan& p,const Consent& c) override {return start_impl(p,c);}
    Status start_compare(const MovementProfile& a,const MovementProfile& b,Rifle rifle,const Consent& c) override {
        auto aa=effective_profile(a),bb=effective_profile(b);
        if(!compatible(aa,device_.capabilities)||!compatible(bb,device_.capabilities)||aa==bb) return Status::invalid;
        auto p=template_; p.rifle=rifle; p.weapon_id=rifle==Rifle::vandal?"vandal":"phantom";
        auto status=start_impl(p,c);
        if(status==Status::ok) comparison_=std::make_pair(aa,bb);
        return status;
    }
    Status compare() override {return Status::denied;} // no implicit comparison profiles.
    Status accept_snapshot(std::uint64_t id,const Snapshot& s) {
        if(step_!=FixtureStep::snapshot) return Status::denied;
        if(id!=device_.session_device_id||!snapshot_valid(s)) {
            if(extension_pending_) {step_=FixtureStep::recovery;restored_=Status::restore_required;return Status::restore_required;}
            return enter_restore(true);
        }
        if(extension_pending_) {
            if(!original_||!same_snapshot(*original_,s)) {
                step_=FixtureStep::recovery;restored_=Status::restore_required;return Status::restore_required;
            }
            extension_pending_=false; return next_block();
        }
        // The snapshot is opaque and complete in fixtures; retain exact original fields.
        original_=s; schedule_.emplace(device_.capabilities,uniform_original(s),template_.seed);
        if(comparison_&&!schedule_->start_compare(comparison_->first,comparison_->second)) return enter_restore(true);
        step_=FixtureStep::practice; return Status::ok;
    }
    Status finish_practice() {
        if(step_!=FixtureStep::practice) return Status::denied;
        return next_block();
    }
    Status confirm_manual(const MovementProfile& p) override {
        if(step_!=FixtureStep::apply_or_restore||device_.capabilities.mode!=Mode::manual||!block_||!block_->candidate) return Status::denied;
        if(p!=*block_->candidate) return enter_restore(true);
        manual_confirmed_=true; return Status::ok;
    }
    Status confirm_readback(std::uint64_t id,const Readback& r) {
        if(step_!=FixtureStep::apply_or_restore||!block_||!original_) return Status::denied;
        bool matches=block_->candidate?r.matches(*block_->candidate):original_readback(r,*original_);
        if(id!=device_.session_device_id||!matches||
           (device_.capabilities.mode==Mode::manual&&block_->candidate&&!manual_confirmed_)) return enter_restore(true);
        step_=FixtureStep::settle; return Status::ok;
    }
    Status finish_adaptation() {
        if(step_!=FixtureStep::settle) return Status::denied;
        step_=FixtureStep::core; return Status::ok;
    }
    Status fixture_progress(Quotas q,unsigned invalid) {
        if(step_!=FixtureStep::core||!plan_) return Status::denied;
        if(q.reversal<completed_quotas_.reversal||q.stop_peek<completed_quotas_.stop_peek||
           q.ws_diagonal<completed_quotas_.ws_diagonal||invalid<invalid_||
           q.reversal>plan_->quotas.reversal||q.stop_peek>plan_->quotas.stop_peek||q.ws_diagonal>plan_->quotas.ws_diagonal)
            return enter_restore(true);
        completed_quotas_=q;valid_=q.reversal+q.stop_peek+q.ws_diagonal;invalid_=invalid;
        return Status::ok;
    }
    Status submit_core(const TrialResult& r) {
        if(step_!=FixtureStep::core||!block_) return Status::denied;
        if(!result_valid(r)||valid_<template_.valid_movement_quota||
           r.metrics.rejected_movements<invalid_||r.map_duel_metrics||r.freestyle_metrics)
            return enter_restore(true);
        core_=r;
        if(block_->transfer) {step_=FixtureStep::map; return Status::ok;}
        return finish_block();
    }
    Status submit_transfer(Phase phase,const MapContext& context,const Metrics& m,Evidence e) {
        if(!plan_||!core_||!(step_==FixtureStep::map||step_==FixtureStep::freestyle)) return Status::denied;
        if(e!=Evidence::synthetic || !same_map(plan_->validation,std::optional<MapContext>{context}) || !transfer_metric(m))
            return enter_restore(true);
        if(step_==FixtureStep::map&&phase==Phase::map_validation) {
            map_=m;step_=FixtureStep::freestyle;return Status::ok;
        }
        if(step_==FixtureStep::freestyle&&phase==Phase::freestyle&&map_) {
            core_->map_duel_metrics=map_;core_->freestyle_metrics=m;return finish_block();
        }
        return enter_restore(true);
    }
    Status confirm_restoration(std::uint64_t id,const Snapshot& s,const Readback& r) {
        if(step_!=FixtureStep::restore&&step_!=FixtureStep::recovery) return Status::denied;
        if(!original_||id!=device_.session_device_id||!same_snapshot(*original_,s)||!original_readback(r,*original_)) {
            restored_=Status::restore_required;step_=FixtureStep::recovery;aborting_=true;return Status::restore_required;
        }
        restored_=Status::ok;
        if(aborting_) step_=FixtureStep::aborted;
        else if(schedule_&&schedule_->extension_available()) step_=FixtureStep::extension_offer;
        else step_=FixtureStep::results;
        return Status::ok;
    }
    Status extend(bool accept) override {
        if(step_!=FixtureStep::extension_offer||restored_!=Status::ok||!schedule_) return Status::denied;
        if(!accept) {step_=FixtureStep::results;return Status::ok;}
        if(!schedule_->extend()) return Status::denied;
        extension_pending_=true;step_=FixtureStep::snapshot;restored_=Status::unavailable;
        return Status::ok;
    }
    Status interrupt(Interrupt reason) {
        if(step_==FixtureStep::idle||step_==FixtureStep::results||step_==FixtureStep::aborted||
           step_==FixtureStep::recovery||step_==FixtureStep::extension_offer) return Status::denied;
        interrupt_=reason;paused_=true;return enter_restore(true); // no stale writes or implicit resume.
    }
    std::optional<Interrupt> fixture_interrupt() const {return interrupt_;}
    Status pause(bool value) override {return value?interrupt(Interrupt::focus_loss):Status::denied;}
    Status abort() override {
        if(step_==FixtureStep::recovery) return Status::restore_required;
        if(step_==FixtureStep::aborted) return Status::ok;
        if(step_==FixtureStep::idle) {step_=FixtureStep::aborted;return Status::ok;}
        if(step_==FixtureStep::results||step_==FixtureStep::extension_offer) {step_=FixtureStep::aborted;return Status::ok;}
        return enter_restore(true);
    }
    Status apply(const Consent&) override {return Status::denied;} // no actual recommendation or persistence.
    std::optional<FixtureSummary> fixture_summary() const {
        if((step_!=FixtureStep::results&&step_!=FixtureStep::extension_offer)||restored_!=Status::ok||!schedule_) return {};
        std::optional<double> first, drift;
        for(const auto& o:schedule_->observations()) if(o.block.stage==Stage::baseline&&o.synthetic_score) {
            if(!first) first=o.synthetic_score; else drift=std::abs(*first-*o.synthetic_score);
        }
        return FixtureSummary{schedule_->completed(),schedule_->distinct_candidates(),schedule_->coverage_complete(),
                              !uniform_original(*original_),comparison_.has_value(),Outcome::inconclusive,Evidence::synthetic,drift};
    }
    SessionView view() const override {
        SessionView v;
        v.mode=device_.capabilities.mode; v.capabilities=device_.capabilities;
        v.blinding=v.mode==Mode::manual?Blinding::manual_partial:Blinding::automatic_full;
        v.opposing_key_features=device_.capabilities.opposing_key_features;
        v.weapon_id=template_.weapon_id;v.rifle=template_.rifle;
        v.backup=original_?Status::ok:Status::unavailable;v.restore=restored_;
        v.completed_trials=schedule_?schedule_->completed():0;v.valid_movements=valid_;v.invalid_attempts=invalid_;
        v.quota=template_.valid_movement_quota;v.completed_quotas=completed_quotas_;v.target_quotas=template_.quotas;
        v.asymmetric_baseline=original_&&!uniform_original(*original_);v.paused=paused_;
        switch(step_) {
            case FixtureStep::idle:v.state=SessionState::setup;break;
            case FixtureStep::snapshot:v.state=SessionState::backup;break;
            case FixtureStep::practice:v.state=SessionState::practice;break;
            case FixtureStep::apply_or_restore:case FixtureStep::settle:case FixtureStep::core:v.state=SessionState::testing;break;
            case FixtureStep::map:case FixtureStep::freestyle:v.state=SessionState::map_validation;break;
            case FixtureStep::restore:v.state=SessionState::restore;break;
            case FixtureStep::extension_offer:v.state=SessionState::extend_offer;break;
            case FixtureStep::results:v.state=SessionState::results;break;
            case FixtureStep::aborted:v.state=SessionState::aborted;break;
            case FixtureStep::recovery:v.state=SessionState::recovery_required;break;
        }
        if(v.mode==Mode::manual&&step_==FixtureStep::apply_or_restore)
            v.manual_instructions="Fixture only: confirm requested shared WASD settings or restore original; partial blinding.";
        if(fixture_summary()) {
            v.blind=false;v.outcome=Outcome::inconclusive;v.may_extend=step_==FixtureStep::extension_offer;
        }
        // current_profile, profile_preview, revealed_result and may_apply remain absent/false.
        return v;
    }
};
} // namespace av::calibration::session
