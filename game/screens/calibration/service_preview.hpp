#pragma once
#include "document_binding.hpp"
#include "../../services/calibration/aggregate_privacy.hpp"
#include "../../services/calibration/local_history.hpp"

namespace av::calibration::ui {
// Data-only projection over Agent 06 typed records. The fixture has no
// filesystem root, device adapter, network client or production action sink.
inline std::string preset_text(const std::vector<ProPreset>& presets) {
    if(presets.empty()) return "No sourced presets loaded.";
    std::string out;
    for(const auto& p:presets) {
        if(!out.empty()) out+=" | ";
        out+=p.display_name+" | "+(p.source_date.empty()?"Date unknown":p.source_date)+
            " | "+(p.source_url.empty()?"Source unknown":p.source_url)+
            " | "+(p.verified&&p.compatible?"Reported compatible":"Browse only / unverified or incompatible")+
            " | "+p.compatibility_note+" | "+p.transformation_note+" | "+profile(p.profile);
    }
    return out;
}
inline std::string summary_text(const services::Summary& s) {
    return "Session "+std::to_string(s.local_id)+" | "+(s.rifle==Rifle::vandal?"Vandal":"Phantom")+
        " | Unix time "+std::to_string(s.unix_seconds)+" | "+evidence(s.evidence)+
        " | "+(s.asymmetric?"Asymmetric original":profile(s.profile))+
        " | Utility "+number(s.score)+" | Valid "+std::to_string(s.valid)+
        " | Invalid "+std::to_string(s.invalid)+" | Ruleset "+s.ruleset+
        (s.interval?" | Interval "+number(s.interval->lower)+" to "+number(s.interval->upper):" | Interval unavailable");
}
struct ServiceFixture {
    services::HistoryQuery history;
    std::vector<ProPreset> presets;
    std::optional<std::uint64_t> selected_history;
    std::optional<services::AggregatePayload> aggregate_payload;
    services::AggregateGate gate;
    std::string aggregate_bytes, history_notice, export_preview;
    bool delete_confirmed{}, details_open{};
    std::string history_list() const {
        std::string out;
        for(const auto& group:history.sessions) {
            if(group.empty()) continue;
            if(!out.empty()) out+=" | ";
            out+=summary_text(group.front())+" | "+std::to_string(group.size())+" summarized blocks";
        }
        return out.empty()?"No fixture history records":out;
    }
    std::string history_errors() const {
        return std::string(history.io_error?"History I/O error":"No I/O error reported")+
            " | Corrupt or unknown records: "+std::to_string(history.corrupt)+
            (history_notice.empty()?"":" | "+history_notice);
    }
    const std::vector<services::Summary>* selected() const {
        if(!selected_history) return nullptr;
        for(const auto& group:history.sessions)
            if(!group.empty()&&group.front().local_id==*selected_history) return &group;
        return nullptr;
    }
    std::string details() const {
        std::string out;
        if(const auto* rows=selected()) for(const auto& s:*rows) {
            if(!out.empty()) out+=" | ";
            out+=summary_text(s);
        }
        return out.empty()?"Select a fixture history record":out;
    }
    Status export_selected() {
        export_preview.clear();
        if(history.io_error||history.corrupt||!selected()) return Status::denied;
        export_preview=services::encode_session(*selected());
        if(export_preview.empty()) return Status::invalid;
        history_notice="Fixture export preview only; no file created.";return Status::ok;
    }
    Status erase_selected() {
        if(!delete_confirmed||!selected()) return Status::denied;
        const auto id=*selected_history;
        std::erase_if(history.sessions,[id](const auto& rows){return !rows.empty()&&rows.front().local_id==id;});
        selected_history.reset();delete_confirmed=false;export_preview.clear();
        history_notice="Fixture record removed; no disk operation.";return Status::ok;
    }
    Status erase_all() {
        if(!delete_confirmed) return Status::denied;
        history={};selected_history.reset();delete_confirmed=false;export_preview.clear();
        history_notice="Fixture records cleared; no disk operation.";return Status::ok;
    }
    Status preview_aggregate() {
        aggregate_bytes.clear();
        if(!gate.opted_in()||!aggregate_payload) return Status::denied;
        auto bytes=gate.preview(*aggregate_payload);
        if(!bytes) return Status::invalid;
        aggregate_bytes=*bytes;return Status::ok;
    }
    void revoke() {gate.revoke();aggregate_bytes.clear();}
};
inline Status service_action(const Preview& p,ServiceFixture& s,std::string_view action) {
    if(p.keyboard_locked) return Status::denied;
    if(p.page==Page::setup) {
        if(action=="cal-aggregate-preview") return s.preview_aggregate();
        if(action=="cal-revoke"){s.revoke();return Status::ok;}
    }
    if(p.page==Page::history) {
        if(action=="cal-history-details"&&s.selected()){s.details_open=!s.details_open;return Status::ok;}
        if(action=="cal-history-export") return s.export_selected();
        if(action=="cal-history-delete") return s.erase_selected();
        if(action=="cal-history-clear") return s.erase_all();
    }
    return Status::denied;
}
template<class Document> void render_services(Document& doc,const Preview& p,const ServiceFixture& s) {
    const bool fixture=!p.keyboard_locked;
    const bool history=fixture&&p.page==Page::history;
    const bool dashboard=fixture&&p.page==Page::dashboard;
    const bool setup=fixture&&p.page==Page::setup;
    text(doc,"cal-presets",dashboard?preset_text(s.presets):"No sourced presets loaded");
    text(doc,"cal-history-list",history?s.history_list():"History not connected");
    text(doc,"cal-history-error",history?s.history_errors():"No history status available");
    text(doc,"cal-history-detail",history&&s.details_open?s.details():"Details unavailable");
    text(doc,"cal-history-export-preview",history?s.export_preview:"");
    text(doc,"cal-aggregate-bytes",setup?s.aggregate_bytes:"");
    if(auto* e=doc.GetElementById("cal-history-choice")) {
        std::string options="<option value=\"\">Select record</option>";
        if(history) for(const auto& group:s.history.sessions) if(!group.empty()) {
            const auto id=std::to_string(group.front().local_id);
            options+="<option value=\""+id+"\""+(s.selected_history==group.front().local_id?" selected=\"selected\"":"")+">Session "+id+"</option>";
        }
        e->SetInnerRML(options);
    }
    enabled(doc,"cal-history-choice",history&&!s.history.sessions.empty());
    enabled(doc,"cal-delete-confirm",history);
    enabled(doc,"cal-history-details",history&&s.selected());
    enabled(doc,"cal-history-export",history&&s.selected()&&!s.history.io_error&&!s.history.corrupt);
    enabled(doc,"cal-history-delete",history&&s.selected()&&s.delete_confirmed);
    enabled(doc,"cal-history-clear",history&&s.delete_confirmed);
    enabled(doc,"cal-aggregate",setup);
    enabled(doc,"cal-aggregate-preview",setup&&s.gate.opted_in()&&s.aggregate_payload.has_value());
    enabled(doc,"cal-aggregate-revoke",setup&&s.gate.opted_in());
}
} // namespace av::calibration::ui
