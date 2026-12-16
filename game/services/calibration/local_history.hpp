#pragma once
// Local summaries only; no raw trace, account, device identity or profile blob.
#include "manual_workflow.hpp"
#include <chrono>
#include <cmath>
#include <locale>
#include <system_error>

namespace av::calibration::services {
namespace fs = std::filesystem;
struct Summary {
    std::uint64_t local_id{}, unix_seconds{};
    unsigned scoring_version{};
    Mode mode{Mode::benchmark_only};
    Rifle rifle{Rifle::vandal};
    Evidence evidence{Evidence::unavailable};
    std::string ruleset; // restricted internal token
    Phase phase{Phase::compare};
    Vendor source{Vendor::generic}; // resolves to static documentation, not user URL
    MovementProfile profile;
    bool asymmetric{}, conclusive{}, physical{};
    unsigned valid{}, invalid{};
    std::optional<double> score;
    std::optional<Interval> interval;
};
inline bool safe_token(std::string_view s) {
    if(s.empty() || s.size()>96) return false;
    for(unsigned char c:s) if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
        (c>='0'&&c<='9')||c=='-'||c=='_'||c=='.')) return false;
    return true;
}
inline bool valid_summary(const Summary& s) {
    if(!s.local_id || !s.unix_seconds || !s.scoring_version || !safe_token(s.ruleset) ||
       static_cast<unsigned>(s.mode)>2 || static_cast<unsigned>(s.rifle)>1 ||
       static_cast<unsigned>(s.evidence)>4 || static_cast<unsigned>(s.source)>7 ||
       static_cast<unsigned>(s.phase)>8 || s.phase==Phase::setup || s.phase==Phase::practice || s.phase==Phase::adaptation ||
       !nonnegative(s.profile) || (s.asymmetric && s.profile!=MovementProfile{}) ||
       (s.score && !std::isfinite(*s.score)) ||
       (s.physical && s.evidence!=Evidence::manual_self_report && s.evidence!=Evidence::native_verified) ||
       (s.mode==Mode::manual && s.evidence==Evidence::native_verified) ||
       (s.mode==Mode::wooting_verified && s.evidence==Evidence::manual_self_report)) return false;
    if(s.interval && (!s.score || !std::isfinite(s.interval->lower) ||
        !std::isfinite(s.interval->upper) || !std::isfinite(s.interval->confidence_level) ||
        s.interval->lower>*s.score || s.interval->upper<*s.score ||
        s.interval->confidence_level<=0 || s.interval->confidence_level>=1)) return false;
    return true;
}
// Each file is one completed session, multiple summarized trial configurations.
// v1 = same fields without source vendor or phase; v2 adds both. v1 migration in memory.
inline std::string encode_session(const std::vector<Summary>& rows, unsigned version=2) {
    if(rows.empty() || rows.size()>32 || (version!=1 && version!=2)) return {};
    std::ostringstream o; o.imbue(std::locale::classic());
    o << std::setprecision(std::numeric_limits<double>::max_digits10)
      << "AVH " << version << ' ' << rows.size() << '\n';
    for(const auto& s:rows) {
        if(!valid_summary(s) || s.local_id!=rows.front().local_id ||
           s.unix_seconds!=rows.front().unix_seconds || s.rifle!=rows.front().rifle ||
           s.scoring_version!=rows.front().scoring_version || s.ruleset!=rows.front().ruleset ||
           s.mode!=rows.front().mode) return {};
        o << s.local_id << ' ' << s.unix_seconds << ' ' << s.scoring_version << ' '
          << static_cast<unsigned>(s.mode) << ' ' << static_cast<unsigned>(s.rifle) << ' '
          << static_cast<unsigned>(s.evidence) << ' ' << std::quoted(s.ruleset) << ' ';
        if(version==2) o << static_cast<unsigned>(s.source) << ' ' << static_cast<unsigned>(s.phase) << ' ';
        o << s.asymmetric << ' ' << s.conclusive << ' ' << s.physical << ' ' << s.valid << ' ' << s.invalid << ' ';
        device::put(o,s.profile.ap_um); device::put(o,s.profile.rt_enabled);
        device::put(o,s.profile.rt_press_um); device::put(o,s.profile.rt_release_um);
        device::put(o,s.profile.continuous_rt); device::put(o,s.score);
        o << bool(s.interval) << ' ';
        if(s.interval) o << s.interval->lower << ' ' << s.interval->upper << ' ' << s.interval->confidence_level;
        o << '\n';
    }
    const auto body=o.str();
    return std::to_string(device::checksum(body))+"\n"+body;
}
inline std::optional<std::vector<Summary>> decode_session(const std::string& bytes) {
    if(bytes.size()>65536) return {};
    const auto eol=bytes.find('\n'); if(eol==std::string::npos) return {};
    const auto body=bytes.substr(eol+1);
    if(bytes.substr(0,eol)!=std::to_string(device::checksum(body))) return {};
    std::istringstream i(body); i.imbue(std::locale::classic());
    std::string magic; unsigned version{}, count{};
    if(!(i>>magic>>version>>count) || magic!="AVH" || (version!=1&&version!=2) || !count || count>32) return {};
    std::vector<Summary> rows;
    for(unsigned n=0;n<count;++n) {
        Summary s; unsigned mode{}, rifle{}, evidence{}, source{}, phase{static_cast<unsigned>(Phase::compare)};
        if(!(i>>s.local_id>>s.unix_seconds>>s.scoring_version>>mode>>rifle>>evidence>>std::quoted(s.ruleset))) return {};
        if(version==2 && !(i>>source>>phase)) return {};
        if(mode>2||rifle>1||evidence>4||source>7||phase>8) return {};
        s.mode=static_cast<Mode>(mode); s.rifle=static_cast<Rifle>(rifle);
        s.evidence=static_cast<Evidence>(evidence); s.source=static_cast<Vendor>(source); s.phase=static_cast<Phase>(phase);
        if(!(i>>s.asymmetric>>s.conclusive>>s.physical>>s.valid>>s.invalid) ||
            !device::get(i,s.profile.ap_um)||!device::get(i,s.profile.rt_enabled)||
            !device::get(i,s.profile.rt_press_um)||!device::get(i,s.profile.rt_release_um)||
            !device::get(i,s.profile.continuous_rt)||!device::get(i,s.score)) return {};
        bool has{}; if(!(i>>has)) return {};
        if(has){Interval v; if(!(i>>v.lower>>v.upper>>v.confidence_level)) return {}; s.interval=v;}
        rows.push_back(std::move(s));
    }
    i>>std::ws;
    if(!i.eof() || encode_session(rows,version).empty()) return {};
    return rows;
}
struct HistoryQuery {
    std::vector<std::vector<Summary>> sessions;
    unsigned corrupt{};
    bool io_error{};
};
// Caller supplies pre-created private exclusive directory and serializes calls.
// Immutable records use atomic no-replace hard-link publication. No power-loss
// durability or ACL/reparse protection claim; native integration must verify.
class LocalHistory final : public HistoryStore {
    fs::path root_;
    bool consent_{}, restored_{};
    unsigned scoring_version_{};
    Mode mode_{Mode::benchmark_only};
    Vendor source_{Vendor::generic};
    static bool record_name(const fs::path& p) {
        if(p.extension()!=".avh") return false;
        const auto name=p.stem().string();
        return !name.empty() && name.size()<=20 &&
            std::all_of(name.begin(),name.end(),[](char c){return c>='0'&&c<='9';});
    }
    bool root_ok() const {return !fs::is_symlink(root_) && fs::is_directory(root_);}
    static std::optional<std::vector<Summary>> read(const fs::path& p) {
        if(fs::is_symlink(p)||!fs::is_regular_file(p)||fs::file_size(p)>65536) return {};
        std::ifstream in(p,std::ios::binary); if(!in) return {};
        std::ostringstream buf; buf<<in.rdbuf(); if(in.bad()||buf.bad()) return {};
        return decode_session(buf.str());
    }
    static bool publish(const fs::path& target,const std::string& bytes) {
        // Caller owns destination parent. Exclusive temporary directory.
        auto stage=target; stage += ".stage";
        if(!fs::create_directory(stage)) return false;
        bool ok=false;
        try {
            const auto tmp=stage/"data";
            std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
            out<<bytes; out.flush(); out.close();
            if(out) { fs::create_hard_link(tmp,target); ok=true; }
        } catch(...) {}
        std::error_code ec; fs::remove(stage/"data",ec); fs::remove(stage,ec);
        return ok;
    }
public:
    explicit LocalHistory(fs::path root):root_(std::move(root)){}
    // Attest finished restoration from a verified workflow or controller view
    // plus explicit local history consent. Cleared per save.
    void authorize(const Consent& c,const ManualWorkflow& workflow,unsigned scoring,Vendor source) {
        consent_=c.local_history;
        restored_=workflow.can_reveal() && !workflow.restore_pending();
        scoring_version_=scoring; mode_=workflow.mode(); source_=source;
    }
    void authorize(const Consent& c,const SessionView& view,unsigned scoring,Vendor source) {
        consent_=c.local_history;
        restored_=view.restore==Status::ok &&
            (view.state==SessionState::results || view.state==SessionState::extend_offer);
        scoring_version_=scoring; mode_=view.mode; source_=source;
    }
    Status save_session(std::span<const TrialResult> trials) {
        const bool allowed=consent_&&restored_&&scoring_version_;
        consent_=restored_=false;
        if(!allowed) return Status::denied;
        if(trials.empty()||trials.size()>32) return Status::invalid;
        try {
            if(!root_ok()) return Status::unavailable;
            const auto now=std::chrono::system_clock::now().time_since_epoch();
            const auto sec=std::chrono::duration_cast<std::chrono::seconds>(now).count();
            const auto ticks=std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
            if(sec<=0||ticks<=0) return Status::unavailable;
            const auto id=static_cast<std::uint64_t>(ticks);
            std::vector<Summary> rows;
            for(const auto& t:trials) {
                if(t.version!=schema_version || t.plan.version!=schema_version ||
                   t.plan.phase==Phase::practice || t.plan.phase==Phase::adaptation ||
                   t.plan.phase==Phase::setup) return Status::invalid;
                Summary s; s.local_id=id; s.unix_seconds=static_cast<std::uint64_t>(sec);
                s.scoring_version=scoring_version_; s.mode=mode_; s.rifle=t.plan.rifle;
                s.phase=t.plan.phase; s.evidence=t.evidence; s.ruleset=t.plan.ruleset_id; s.source=source_;
                s.asymmetric=t.asymmetric_baseline; s.conclusive=t.conclusive; s.physical=t.physical_test;
                if(!s.asymmetric && mode_!=Mode::benchmark_only) s.profile=effective_profile(t.plan.requested);
                s.valid=t.metrics.valid_movements; s.invalid=t.metrics.rejected_movements;
                s.score=t.metrics.score; s.interval=t.metrics.score_interval;
                rows.push_back(std::move(s));
            }
            const auto bytes=encode_session(rows);
            if(bytes.empty()) return Status::invalid;
            return publish(root_/(std::to_string(id)+".avh"),bytes)?Status::ok:Status::unavailable;
        } catch(...) {return Status::unavailable;}
    }
    Status append(const TrialResult& t) override {return save_session(std::span<const TrialResult>(&t,1));}
    HistoryQuery query() const {
        HistoryQuery q;
        try {
            if(!root_ok()){q.io_error=true;return q;}
            for(const auto& entry:fs::directory_iterator(root_)) {
                if(!record_name(entry.path())) continue;
                try {
                    auto r=read(entry.path());
                    if(r && entry.path().stem().string()==std::to_string(r->front().local_id))
                        q.sessions.push_back(std::move(*r));
                    else ++q.corrupt;
                } catch(...) {++q.corrupt;}
            }
            std::sort(q.sessions.begin(),q.sessions.end(),[](const auto& a,const auto& b){
                return a.front().local_id>b.front().local_id;
            });
        } catch(...) {q.io_error=true;}
        return q;
    }
    std::vector<TrialResult> recent(unsigned limit) override {
        // Legacy interface deliberately reconstructs summaries, not full trials.
        std::vector<TrialResult> out;
        for(const auto& session:query().sessions) for(const auto& s:session) {
            if(out.size()>=limit) return out;
            TrialResult t; t.plan.rifle=s.rifle; t.plan.phase=s.phase; t.plan.ruleset_id=s.ruleset; t.plan.requested=s.profile;
            t.evidence=s.evidence; t.asymmetric_baseline=s.asymmetric; t.conclusive=s.conclusive;
            t.physical_test=s.physical; t.metrics.valid_movements=s.valid; t.metrics.rejected_movements=s.invalid;
            t.metrics.score=s.score; t.metrics.score_interval=s.interval;
            out.push_back(std::move(t));
        }
        return out;
    }
    Status erase(std::uint64_t id) {
        try {
            if(!root_ok()) return Status::unavailable;
            return fs::remove(root_/(std::to_string(id)+".avh"))?Status::ok:Status::unavailable;
        } catch(...) {return Status::unavailable;}
    }
    Status erase_all() override {
        try {
            if(!root_ok()) return Status::unavailable;
            for(const auto& e:fs::directory_iterator(root_)) {
                if(record_name(e.path())) {if(!fs::remove(e.path())) return Status::unavailable;}
                else if(e.path().extension()==".stage" && record_name(e.path().stem())) {
                    if(fs::is_symlink(e.path())||!fs::is_directory(e.path())) return Status::unavailable;
                    fs::remove(e.path()/"data");
                    if(!fs::remove(e.path())) return Status::unavailable;
                }
            }
            return Status::ok;
        } catch(...) {return Status::unavailable;}
    }
    Status export_local(std::string_view destination) override {
        try {
            const auto q=query(); if(q.io_error||q.corrupt) return Status::unavailable;
            std::ostringstream o; o<<"AimVal local calibration summaries v2\n";
            for(const auto& s:q.sessions) o<<encode_session(s)<<"\n";
            const fs::path dest{std::string(destination)};
            if(dest.empty()||dest.filename().empty()) return Status::invalid;
            return publish(dest,o.str())?Status::ok:Status::unavailable;
        } catch(...) {return Status::unavailable;}
    }
};
} // namespace av::calibration::services
