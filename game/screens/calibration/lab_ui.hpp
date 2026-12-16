#pragma once
// MIT; Agent 10 isolated presentation. No runtime registration or hardware access.
#include "av/core/calibration_contracts.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <utility>

namespace av::calibration::ui {
enum class Page { hub, dashboard, setup, gameplay, results, compare, history, recovery };
inline constexpr const char* document = "calibration_lab.rml";
inline constexpr const char* stylesheet = "calibration_lab.rcss";
inline constexpr bool production_route_enabled = false;
inline bool restored(const SessionView& v) { return v.restore == Status::ok; }
inline bool reveal(const SessionView& v) {
    return restored(v) && (v.state == SessionState::results || v.state == SessionState::completed);
}
inline std::string evidence(Evidence e) {
    switch(e) {
    case Evidence::native_verified: return "Native verified";
    case Evidence::manual_self_report: return "Self-reported";
    case Evidence::synthetic: return "Synthetic fixture";
    case Evidence::replay_prediction: return "Simulated replay";
    default: return "Unavailable";
    }
}
inline std::string status(Status s) {
    switch(s) {
    case Status::ok: return "OK (controller reported)";
    case Status::denied: return "Denied";
    case Status::invalid: return "Invalid";
    case Status::disconnected: return "Disconnected";
    case Status::mismatch: return "Readback mismatch";
    case Status::restore_required: return "Restore required";
    default: return "Unavailable / unverified";
    }
}
inline std::string support(Support s) {
    return s == Support::supported ? "Supported (reported)" :
        s == Support::unsupported ? "Unsupported" : "Unknown / disabled";
}
inline std::string mode(Mode m) {
    switch(m) {
    case Mode::wooting_verified: return "Wooting automatic (controller-reported; native gate closed)";
    case Mode::manual: return "Universal manual / partially blind";
    default: return "Fixed keyboard / benchmark only";
    }
}
inline std::string number(std::optional<double> n, std::string_view suffix={}) {
    if (!n || !std::isfinite(*n)) return "Unavailable";
    std::ostringstream o; o << std::fixed << std::setprecision(3) << *n << suffix; return o.str();
}
inline std::string distance(std::optional<Micrometers> n) {
    if (!n || *n < 0) return "Unknown";
    return number(static_cast<double>(*n)/1000., " mm");
}
inline std::string flag(std::optional<bool> b) { return !b ? "Unknown" : *b ? "On" : "Off"; }
inline std::string profile(const MovementProfile& p) {
    std::string s = "Shared WASD | AP " + distance(p.ap_um) + " | RT " + flag(p.rt_enabled);
    if (p.rt_enabled == true) s += " | Press " + distance(p.rt_press_um) +
        " | Release " + distance(p.rt_release_um) + " | Continuous " + flag(p.continuous_rt);
    return s;
}
inline std::string count(unsigned a, unsigned b) {
    return std::to_string(a) + " / " + (b ? std::to_string(b) : "not configured");
}
inline std::string quota_text(Quotas a, Quotas b) {
    return "Reversals " + count(a.reversal,b.reversal) + " | Stops / peeks " +
        count(a.stop_peek,b.stop_peek) + " | W/S / diagonals " + count(a.ws_diagonal,b.ws_diagonal);
}
struct Preview {
    Page page{Page::hub};
    std::string device, capabilities, backup, restore, current, notice, phase, trial, quota, invalid,
        instructions, baseline, chosen, metrics, uncertainty, provenance, coverage, cue, rest, block_label, error;
    bool keyboard_locked{true}, sensitivity_locked{true}, may_extend{}, may_apply{}, may_compare{},
        may_pause{}, may_abort{}, may_history{}, may_undo{}, may_start_compare{}, manual_partial{};
};
inline Page page_for(const SessionView& v, Page idle) {
    switch(v.state) {
    case SessionState::backup: case SessionState::setup: return Page::setup;
    case SessionState::practice: case SessionState::testing: case SessionState::map_validation:
    case SessionState::extend_offer: return Page::gameplay;
    case SessionState::restore: case SessionState::recovery_required: return Page::recovery;
    case SessionState::results: case SessionState::completed: return restored(v)?Page::results:Page::recovery;
    case SessionState::aborted: return restored(v)?Page::dashboard:Page::recovery;
    default: return idle;
    }
}
inline std::string metrics_text(const Metrics& m) {
    return "Utility (0–1): " + number(m.score) + " | Eligible shot rate: " + number(m.eligible_shot_rate) +
        " | Cue to edge: " + number(m.cue_to_edge_ms," ms") + " | Edge to consume: " +
        number(m.edge_to_consume_ms," ms") + " | Accuracy entry: " + number(m.eligible_entry_ms," ms") +
        " | Eligible window: " + number(m.eligible_window_ms," ms") + " | Full stop: " +
        number(m.full_stop_ms," ms") + " | Direction p90 stop: " + number(m.p90_stop_ms," ms") +
        " | Consistency: " + number(m.consistency_ms," ms") + " | Distance: " +
        number(m.stopping_distance_m," m") + " | Overshoot: " + number(m.overshoot_m," m") +
        " | Accidental rate: " + number(m.accidental_input_rate) + " | Hit rate (diagnostic): " +
        number(m.hit_rate) + " | Valid: " + std::to_string(m.valid_movements) + " | Rejected: " +
        std::to_string(m.rejected_movements) + " | Missing: " + std::to_string(m.missing_samples) +
        " | Dropped: " + std::to_string(m.dropped_samples);
}
// Versioned supplemental presentation proposal; no inferred cue or countdown from v1 ABI.
struct FixtureCue {
    CueKind kind{CueKind::rest};
    Action direction{Action::unbound};
    std::optional<unsigned> remaining_rest_seconds;
};
inline std::string cue_label(CueKind k,Action a) {
    const char* direction=a==Action::left?"Left":a==Action::right?"Right":a==Action::forward?"Forward":a==Action::backward?"Backward":"Direction unavailable";
    const char* task=k==CueKind::reversal?"Reverse":k==CueKind::release_stop?"Release and stop":
        k==CueKind::micro_peek?"Micro peek":k==CueKind::wide_peek?"Wide peek":
        k==CueKind::forward_backward?"Forward/backward":k==CueKind::diagonal?"Diagonal":
        k==CueKind::rest?"Rest":"Freestyle";
    return std::string(task)+" — "+direction;
}
inline Preview project(const SessionView& v, Page idle=Page::hub, bool mock_fixture=false,
                       std::optional<FixtureCue> fixture_cue={}) {
    Preview p; p.page=page_for(v,idle); p.keyboard_locked=!mock_fixture;
    p.device=mode(v.mode); p.backup=status(v.backup); p.restore=status(v.restore);
    p.notice=mock_fixture?"MOCK PREVIEW — no real device, results or hardware writes":
        "Development only — calibration route disabled; validation gates open";
    p.capabilities="No device capabilities available";
    if (v.capabilities) {
        const auto& c=*v.capabilities;
        p.device += " | Exact model unavailable in v1 view | VID/PID " + std::to_string(c.vid) + "/" + std::to_string(c.pid) +
            " | Firmware " + (c.firmware.empty()?"Unknown":c.firmware) +
            " | Transport " + (c.transport.empty()?"Unknown":c.transport);
        p.capabilities="AP "+support(c.ap.support)+" | RT "+support(c.rt_enable.support)+
            " | Press "+support(c.rt_press.support)+" | Release "+support(c.rt_release.support)+
            " | Continuous "+support(c.continuous_rt.support)+" | Analog "+support(c.analog_read)+
            " | Separate slot "+support(c.separate_slot)+" | Split RT "+support(c.split_rt)+
            " | Rollback "+support(c.rollback)+" | Mapping "+(c.physical_wasd_mapping_verified?"Reported verified":"Unverified");
    }
    if (v.opposing_key_features != ConflictState::clear ||
        (v.capabilities && v.capabilities->opposing_key_features != ConflictState::clear))
        p.notice += " | Resolve opposing-key features in vendor software before core trials.";
    const bool idle_device = v.state==SessionState::disabled || v.state==SessionState::setup;
    if ((idle_device || reveal(v)) && v.current_profile)
        p.current=v.asymmetric_baseline?"Original WASD asymmetric — preserve individually":profile(*v.current_profile);
    else p.current="Not displayed / unknown";
    p.manual_partial=v.mode==Mode::manual && v.blinding==Blinding::manual_partial;
    p.phase=v.paused?"Paused / rest":v.state==SessionState::practice?"Unscored practice":
        v.state==SessionState::map_validation?"Map transfer / deterministic duel":
        v.state==SessionState::extend_offer?"Inconclusive — optional bounded extension":"Guided physical movement";
    p.trial=std::to_string(std::min(v.completed_trials,normal_trial_limit+extension_block_limit))+
        " completed / 15 standard (up to 3 extra only by consent)";
    p.quota=quota_text(v.completed_quotas,v.target_quotas)+" | Total "+count(v.valid_movements,v.quota);
    p.cue="Awaiting verified cue — live bridge unavailable";
    p.rest="Rest / adaptation countdown unavailable";
    p.block_label=v.state==SessionState::practice?"Unscored practice":
        "Blind block "+std::to_string(std::min(v.completed_trials,normal_trial_limit+extension_block_limit-1)+1);
    if(mock_fixture&&fixture_cue&&p.page==Page::gameplay) {
        p.cue=cue_label(fixture_cue->kind,fixture_cue->direction);
        if(fixture_cue->remaining_rest_seconds) p.rest="Rest: "+std::to_string(*fixture_cue->remaining_rest_seconds)+" s (fixture)";
    }
    p.invalid=std::to_string(v.invalid_attempts)+" invalid attempts";
    // Free-form controller instructions are never shown in automatic mode.
    if (p.manual_partial && (v.state==SessionState::testing || v.state==SessionState::practice ||
        v.state==SessionState::backup || v.state==SessionState::setup))
        p.instructions="Manual mode: settings visible in vendor software; scores and ranking hidden.";
    else p.instructions="Follow the physical cue. Settings and ranking hidden during automatic trials.";
    p.may_pause=mock_fixture&&(v.state==SessionState::practice||v.state==SessionState::testing||v.state==SessionState::map_validation);
    p.may_abort=mock_fixture&&(v.state==SessionState::setup||v.state==SessionState::backup||
        v.state==SessionState::practice||v.state==SessionState::testing||v.state==SessionState::map_validation||
        v.state==SessionState::extend_offer);
    p.may_extend=mock_fixture&&v.state==SessionState::extend_offer&&v.outcome==Outcome::inconclusive&&v.may_extend;
    p.may_compare=mock_fixture&&v.may_compare&&(idle_device||reveal(v));
    p.may_history=mock_fixture&&v.history_available&&(idle_device||reveal(v));
    p.baseline=p.chosen=p.metrics=p.uncertainty=p.provenance=p.coverage="Unavailable until original restored and results revealed";
    if (reveal(v)) {
        p.chosen=v.outcome==Outcome::baseline_wins?"Original retained":
            v.outcome==Outcome::benchmark_only?"Benchmark only — no physical tuning":
            v.outcome==Outcome::inconclusive?"Inconclusive — no winner":"No verified recommendation";
        if (v.revealed_result) {
            const auto& r=*v.revealed_result;
            p.provenance=evidence(r.evidence)+(r.physical_test?" | Physical flag reported":" | Not physical");
            if (r.plan.baseline) p.baseline=r.asymmetric_baseline?"Asymmetric original (preserve individual values)":profile(*r.plan.baseline);
            p.metrics=metrics_text(r.metrics);
            if(r.map_duel_metrics) p.metrics+=" | Map duel: "+metrics_text(*r.map_duel_metrics);
            if(r.freestyle_metrics) p.metrics+=" | Freestyle transfer: "+metrics_text(*r.freestyle_metrics);
            if (r.metrics.score_interval) {
                const auto i=*r.metrics.score_interval;
                if (std::isfinite(i.lower)&&std::isfinite(i.upper)&&std::isfinite(i.confidence_level)&&
                    i.lower<=i.upper&&i.confidence_level>0&&i.confidence_level<=1)
                    p.uncertainty=number(i.lower)+" to "+number(i.upper)+" | confidence "+number(i.confidence_level);
            }
            p.coverage=r.coverage_complete?"Controller reports tested coverage complete":"Incomplete / unverified coverage";
            if (v.outcome==Outcome::recommend_candidate&&r.conclusive&&r.physical_test&&r.coverage_complete&&
                (r.evidence==Evidence::native_verified||r.evidence==Evidence::manual_self_report)&&v.profile_preview)
                p.chosen="Controller candidate (not validated for release): "+profile(*v.profile_preview);
            // Apply/undo remain disabled even in this presentation fixture: persistence/undo seam absent.
        }
    }
    return p;
}
// Only in-memory fixture controller: never pass a native controller to the preview.
class MockController final : public SessionController {
public:
    SessionView value;
    SessionView view() const override { return value; }
    Status start(const TrialPlan& t,const Consent& c) override {
        if(!c.local_capture||value.state!=SessionState::disabled) return Status::denied;
        value.state=SessionState::practice; value.rifle=t.rifle; value.restore=Status::unavailable; return Status::ok;
    }
    Status confirm_manual(const MovementProfile&) override { return Status::denied; }
    Status extend(bool yes) override {
        if(!project(value,Page::hub,true).may_extend) return Status::denied;
        value.may_extend=false; value.state=yes?SessionState::testing:SessionState::restore; return Status::ok;
    }
    Status compare() override { return Status::denied; }
    Status start_compare(const MovementProfile& a,const MovementProfile& b,Rifle rifle,const Consent& c) override {
        if(value.state!=SessionState::disabled||!value.may_compare||!c.local_capture||
            !a.ap_um||!b.ap_um||!a.rt_enabled||!b.rt_enabled||effective_profile(a)==effective_profile(b))
            return Status::denied;
        value.state=SessionState::practice;value.rifle=rifle;value.restore=Status::unavailable;
        return Status::ok;
    }
    Status pause(bool yes) override {
        if(!project(value,Page::hub,true).may_pause) return Status::denied;
        value.paused=yes; return Status::ok;
    }
    Status apply(const Consent&) override { return Status::denied; }
    Status abort() override {
        if(!project(value,Page::hub,true).may_abort) return Status::denied;
        value.state=SessionState::restore; value.restore=Status::restore_required; return Status::ok;
    }
};
struct Setup {
    Rifle rifle{Rifle::vandal};
    bool offline{}, local_capture{}, backup_ack{}, conflict_ack{}, history{}, aggregate_preview{};
    std::optional<MovementProfile> compare_a,compare_b;
    Consent consent() const {
        Consent c; c.local_capture=local_capture; c.local_history=history;
        // Aggregate preview is distinct from upload or device permission.
        return c;
    }
};
class MockUi {
    MockController& c_;
public:
    Page idle{Page::hub};
    Setup setup;
    std::optional<FixtureCue> fixture_cue;
    Status last_action{Status::ok};
    explicit MockUi(MockController& c):c_(c){}
    Preview view() const {
        auto p=project(c_.view(),idle,true,fixture_cue);
        p.may_start_compare=p.page==Page::compare&&p.may_compare&&setup.compare_a.has_value()&&setup.compare_b.has_value();
        if(last_action!=Status::ok) p.error="Action blocked: "+status(last_action);
        return p;
    }
    Status navigate(Page p) {
        if(c_.value.state!=SessionState::disabled) {
            if((c_.value.state==SessionState::completed||c_.value.state==SessionState::results||
                c_.value.state==SessionState::aborted)&&restored(c_.value)&&p==Page::dashboard) {
                c_.value.state=SessionState::disabled;c_.value.current_profile.reset();
                c_.value.profile_preview.reset();c_.value.revealed_result.reset();c_.value.outcome=Outcome::pending;
            } else return Status::denied;
        }
        if(p!=Page::hub&&p!=Page::dashboard&&p!=Page::setup&&p!=Page::compare&&p!=Page::history) return Status::denied;
        if(p==Page::compare&&!view().may_compare) return Status::denied;
        if(p==Page::history&&!view().may_history) return Status::denied;
        idle=p; return Status::ok;
    }
    Status start() {
        if(idle!=Page::setup||!setup.offline||!setup.local_capture||!setup.backup_ack||!setup.conflict_ack||
            c_.value.opposing_key_features!=ConflictState::clear||
            (c_.value.capabilities&&c_.value.capabilities->opposing_key_features!=ConflictState::clear))
            return Status::denied;
        TrialPlan t; t.rifle=setup.rifle; return c_.start(t,setup.consent());
    }
    Status start_compare() {
        if(idle!=Page::compare||!setup.offline||!setup.local_capture||!setup.backup_ack||
            !setup.conflict_ack||!setup.compare_a||!setup.compare_b||
            c_.value.opposing_key_features!=ConflictState::clear||
            (c_.value.capabilities&&c_.value.capabilities->opposing_key_features!=ConflictState::clear))
            return Status::denied;
        return c_.start_compare(*setup.compare_a,*setup.compare_b,setup.rifle,setup.consent());
    }
    Status pause(bool v){return c_.pause(v);}
    Status cancel(){return c_.abort();}
    Status extend(bool v){return c_.extend(v);}
    void revoke_aggregate(){setup.aggregate_preview=false;}
};
} // namespace av::calibration::ui
