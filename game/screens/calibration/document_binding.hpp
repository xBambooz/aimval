#pragma once
#include "lab_ui.hpp"

// Duck-typed against Rml::ElementDocument / Rml::Element, permitting a portable
// document double. No RmlUi context creation, route registration or event hook.
namespace av::calibration::ui {
inline std::string escape_rml(std::string_view s) {
    std::string out;
    for(char c:s) {
        switch(c) {
        case '&': out+="&amp;"; break;
        case '<': out+="&lt;"; break;
        case '>': out+="&gt;"; break;
        case '"': out+="&quot;"; break;
        case '\'': out+="&#39;"; break;
        default: out+=c;
        }
    }
    return out;
}
template<class Document> void text(Document& doc,const char* id,std::string_view value) {
    if(auto* e=doc.GetElementById(id)) e->SetInnerRML(escape_rml(value));
}
template<class Document> void enabled(Document& doc,const char* id,bool value) {
    if(auto* e=doc.GetElementById(id)) {
        if(value) e->RemoveAttribute("disabled");
        else e->SetAttribute("disabled","disabled");
    }
}
template<class Document> void visible(Document& doc,const char* id,bool value) {
    if(auto* e=doc.GetElementById(id)) e->SetClass("cal-hidden",!value);
}
template<class Document> void render(Document& doc,const Preview& p,bool advanced=false) {
    const std::array pages{
        std::pair{Page::hub,"cal-hub"},std::pair{Page::dashboard,"cal-dashboard"},
        std::pair{Page::setup,"cal-setup"},std::pair{Page::gameplay,"cal-gameplay"},
        std::pair{Page::results,"cal-results"},std::pair{Page::compare,"cal-compare-page"},
        std::pair{Page::history,"cal-history"},std::pair{Page::recovery,"cal-recovery"}};
    for(auto [page,id]:pages) visible(doc,id,p.page==page);
    text(doc,"cal-notice",p.notice);text(doc,"cal-device",p.device);
    text(doc,"cal-capabilities",p.capabilities);text(doc,"cal-current",p.current);
    text(doc,"cal-backup","Backup: "+p.backup);text(doc,"cal-restore","Restore: "+p.restore);
    text(doc,"cal-error",p.error);text(doc,"cal-cue",p.cue);text(doc,"cal-rest",p.rest);text(doc,"cal-block",p.block_label);
    text(doc,"cal-phase",p.phase);text(doc,"cal-trial",p.trial);text(doc,"cal-quota",p.quota);
    text(doc,"cal-invalid",p.invalid);text(doc,"cal-instructions",p.instructions);
    text(doc,"cal-baseline",p.baseline);text(doc,"cal-chosen",p.chosen);
    text(doc,"cal-provenance",p.provenance);text(doc,"cal-metrics",p.metrics);
    text(doc,"cal-uncertainty",p.uncertainty);text(doc,"cal-coverage",p.coverage);
    visible(doc,"cal-metrics",p.page==Page::results&&advanced);
    const bool fixture=!p.keyboard_locked;
    enabled(doc,"cal-keyboard",fixture&&p.page==Page::hub);
    enabled(doc,"cal-sensitivity",false);
    enabled(doc,"cal-start-setup",fixture&&p.page==Page::dashboard);
    enabled(doc,"cal-recalibrate",fixture&&p.page==Page::dashboard);
    enabled(doc,"cal-back",fixture&&(p.page==Page::dashboard||p.page==Page::setup||
        p.page==Page::compare||p.page==Page::history||p.page==Page::results));
    enabled(doc,"cal-compare",p.may_compare);enabled(doc,"cal-open-history",p.may_history);
    for(const auto* id:{"cal-offline","cal-backup-ack","cal-conflict-ack","cal-capture",
        "cal-save-history","cal-rifle","cal-begin"}) enabled(doc,id,fixture&&p.page==Page::setup);
    enabled(doc,"cal-pause",p.may_pause);enabled(doc,"cal-cancel",p.may_abort);
    enabled(doc,"cal-extend",p.may_extend);enabled(doc,"cal-decline",p.may_extend);
    enabled(doc,"cal-advanced",fixture&&p.page==Page::results);
    enabled(doc,"cal-compare-begin",p.may_start_compare);
    // Native and service seams remain unavailable. No mock-only switch enables writes.
    for(const auto* id:{"cal-aggregate","cal-aggregate-preview","cal-aggregate-revoke",
        "cal-preset-preview","cal-retry-restore","cal-apply","cal-overwrite","cal-undo",
        "cal-history-details","cal-history-export","cal-history-delete",
        "cal-history-clear"}) enabled(doc,id,false);
}
struct MockActions {
    MockUi& ui;
    bool advanced{};
    Status dispatch(std::string_view action, bool pause_requested=false) {
        const auto result=route(action,pause_requested);ui.last_action=result;return result;
    }
private:
    Status route(std::string_view action, bool pause_requested) {
        const auto p=ui.view();
        if(action=="cal-keyboard"&&p.page==Page::hub) return ui.navigate(Page::dashboard);
        if(action=="cal-setup"&&p.page==Page::dashboard) return ui.navigate(Page::setup);
        if(action=="cal-back") {
            if(p.page==Page::dashboard) return ui.navigate(Page::hub);
            if(p.page==Page::setup||p.page==Page::history||p.page==Page::compare||p.page==Page::results) return ui.navigate(Page::dashboard);
        }
        if(action=="cal-compare"&&p.page==Page::dashboard&&p.may_compare) return ui.navigate(Page::compare);
        if(action=="cal-history"&&p.page==Page::dashboard&&p.may_history) return ui.navigate(Page::history);
        if(action=="cal-begin") return ui.start();
        if(action=="cal-compare-begin"&&p.may_start_compare) return ui.start_compare();
        if(action=="cal-pause"&&p.may_pause) return ui.pause(pause_requested);
        if(action=="cal-cancel"&&p.may_abort) return ui.cancel();
        if(action=="cal-extend"&&p.may_extend) return ui.extend(true);
        if(action=="cal-decline"&&p.may_extend) return ui.extend(false);
        if(action=="cal-advanced"&&p.page==Page::results) {advanced=!advanced;return Status::ok;}
        return Status::denied;
    }
};
} // namespace av::calibration::ui
