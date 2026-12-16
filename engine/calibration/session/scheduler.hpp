#pragma once
// Agent 09: deterministic source-only calibration planning. No device or engine I/O.
#include <av/core/calibration_contracts.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace av::calibration::session {
inline constexpr unsigned fixture_extension_limit = 3;
inline constexpr Micrometers maximum_fixture_range_um = 100000;
struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    template<class T> void shuffle(std::vector<T>& xs) {
        for (auto n=xs.size(); n>1; --n) std::swap(xs[n-1],xs[next()%n]);
    }
};
inline bool range(const FeatureCapability& f) {
    return f.support==Support::supported && f.min_um && f.max_um && f.step_um &&
           *f.min_um>0 && *f.max_um>=*f.min_um && *f.max_um<=maximum_fixture_range_um && *f.step_um>0;
}
inline bool on_grid(Micrometers x,const FeatureCapability& f) {
    return range(f) && x>=*f.min_um && x<=*f.max_um && (x-*f.min_um)%*f.step_um==0;
}
inline std::optional<Micrometers> nearest(Micrometers x,const FeatureCapability& f,
                                           const FeatureCapability* linked=nullptr) {
    if (!range(f) || (linked && !range(*linked))) return {};
    std::optional<Micrometers> best;
    auto distance=std::numeric_limits<std::int64_t>::max();
    // Bounds and integer arithmetic protect malformed capability data.
    for (std::int64_t i=*f.min_um;i<=*f.max_um;i+=*f.step_um) {
        auto v=static_cast<Micrometers>(i);
        if (linked && !on_grid(v,*linked)) continue;
        auto d=std::abs(i-static_cast<std::int64_t>(x));
        // Prefer the less aggressive threshold on a tie.
        if (d<=distance) { best=v; distance=d; }
    }
    return best;
}
inline bool capability_ok(const DeviceCapabilities& c) {
    if(c.version!=schema_version || !c.physical_wasd_mapping_verified ||
       c.opposing_key_features!=ConflictState::clear || !range(c.ap) ||
       c.rt_enable.support==Support::unknown) return false;
    if(c.rt_enable.support==Support::unsupported) return true;
    if(!range(c.rt_press)||!range(c.rt_release)||c.split_rt==Support::unknown ||
       c.continuous_rt.support==Support::unknown) return false;
    return c.split_rt==Support::supported || nearest(300,c.rt_press,&c.rt_release).has_value();
}
inline bool compatible(const MovementProfile& p,const DeviceCapabilities& c) {
    if (!capability_ok(c)||!p.ap_um||!on_grid(*p.ap_um,c.ap)||!p.rt_enabled) return false;
    if (!*p.rt_enabled) return p==effective_profile(p);
    if (c.rt_enable.support!=Support::supported||!p.rt_press_um||!p.rt_release_um||
        !on_grid(*p.rt_press_um,c.rt_press)||!on_grid(*p.rt_release_um,c.rt_release)) return false;
    if (c.split_rt!=Support::supported && p.rt_press_um!=p.rt_release_um) return false;
    return c.continuous_rt.support==Support::supported ? p.continuous_rt.has_value() : !p.continuous_rt;
}
inline std::optional<MovementProfile> quantize(const DeviceCapabilities& c,Micrometers ap,
                                               bool rt,Micrometers press,Micrometers release,bool continuous) {
    if(!capability_ok(c)) return {};
    MovementProfile p;
    p.ap_um=nearest(ap,c.ap); p.rt_enabled=rt;
    if(rt) {
        if(c.rt_enable.support!=Support::supported) return {};
        p.rt_press_um=nearest(press,c.rt_press,c.split_rt==Support::supported?nullptr:&c.rt_release);
        p.rt_release_um=c.split_rt==Support::supported?nearest(release,c.rt_release):p.rt_press_um;
        if(c.continuous_rt.support==Support::supported) p.continuous_rt=continuous;
        else if(continuous) return {};
    }
    return compatible(p,c)?std::optional<MovementProfile>{p}:std::nullopt;
}
inline std::vector<Micrometers> axis(const FeatureCapability& f,std::span<const Micrometers> anchors,
                                     const FeatureCapability* linked=nullptr) {
    std::vector<Micrometers> out;
    if(!range(f)) return out;
    auto add=[&](Micrometers v){
        auto q=nearest(v,f,linked);
        if(q&&std::find(out.begin(),out.end(),*q)==out.end()) out.push_back(*q);
    };
    for(auto v:anchors) add(v);
    add(*f.min_um); add(*f.max_um); add(*f.min_um+(*f.max_um-*f.min_um)/2);
    return out;
}
inline std::vector<MovementProfile> pool(const DeviceCapabilities& c) {
    std::vector<MovementProfile> out;
    if(!capability_ok(c)) return out;
    constexpr std::array<Micrometers,6> aps{200,300,500,600,900,1200};
    constexpr std::array<Micrometers,5> rts{200,300,400,600,900};
    auto av=axis(c.ap,aps);
    for(auto a:av) {
        MovementProfile off; off.ap_um=a; off.rt_enabled=false; out.push_back(off);
        if(c.rt_enable.support!=Support::supported) continue;
        const bool split=c.split_rt==Support::supported;
        auto pv=axis(c.rt_press,rts,split?nullptr:&c.rt_release);
        auto rv=split?axis(c.rt_release,rts):std::vector<Micrometers>{};
        for(auto p:pv) {
            auto emit=[&](Micrometers r){
                MovementProfile x{a,true,p,r,{}};
                if(c.continuous_rt.support==Support::supported) x.continuous_rt=false;
                if(compatible(x,c)) out.push_back(x);
                if(c.continuous_rt.support==Support::supported) {
                    x.continuous_rt=true; if(compatible(x,c)) out.push_back(x);
                }
            };
            if(split) for(auto r:rv) emit(r); else emit(p);
        }
    }
    return out; // <= 9 AP * (1+8*8*2) = 1161 candidates.
}
enum class Stage { baseline, broad, adaptive, finalist, extension, compare };
struct Block {
    Stage stage{Stage::baseline};
    // null means restore/verify the exact original four-key snapshot, not a uniform candidate.
    std::optional<MovementProfile> candidate;
    std::uint64_t seed{};
    bool transfer{};
};
struct Observation {
    Block block;
    std::optional<double> synthetic_score;
};
struct Coverage {
    bool rt_on{},rt_off{},continuous_on{},continuous_off{};
    bool complete(const DeviceCapabilities& c) const {
        return (c.rt_enable.support!=Support::supported || (rt_on&&rt_off)) &&
               (c.rt_enable.support!=Support::supported || c.continuous_rt.support!=Support::supported ||
                (continuous_on&&continuous_off));
    }
};
inline double distance(const MovementProfile& a,const MovementProfile& b) {
    double d=std::abs(a.ap_um.value_or(0)-b.ap_um.value_or(0))/1000.0;
    if(a.rt_enabled!=b.rt_enabled) return d+2;
    if(a.rt_enabled==true) {
        d+=(std::abs(a.rt_press_um.value_or(0)-b.rt_press_um.value_or(0))+
            std::abs(a.rt_release_um.value_or(0)-b.rt_release_um.value_or(0)))/1000.0;
        if(a.continuous_rt!=b.continuous_rt) d+=.5;
    }
    return d;
}
class Scheduler {
    DeviceCapabilities caps_;
    std::optional<MovementProfile> original_;
    Rng rng_;
    std::vector<MovementProfile> pool_;
    std::vector<Observation> observations_;
    std::vector<Block> queue_;
    std::optional<Block> pending_;
    std::vector<MovementProfile> finalists_;
    unsigned baseline_n_{}, broad_n_{}, adaptive_n_{};
    bool finals_built_{}, extension_used_{}, compare_{}, initialized_{};
    Coverage coverage_;
    bool seen(const MovementProfile& p) const {
        if(original_ && effective_profile(*original_)==p) return true;
        for(const auto& o:observations_) if(o.block.candidate==p) return true;
        for(const auto& b:queue_) if(b.candidate==p) return true;
        return false;
    }
    bool safe_order(const MovementProfile& p) const {
        // Continuous at shallow AP waits for a previously observed non-continuous trial
        // at that AP. This is a conservative fixture heuristic, not a hardware threshold.
        if(p.continuous_rt!=true || p.ap_um.value_or(0)>500) return true;
        for(const auto& o:observations_) if(o.block.candidate &&
            o.block.candidate->ap_um==p.ap_um && o.block.candidate->rt_enabled==true &&
            o.block.candidate->continuous_rt==false) return true;
        return false;
    }
    std::optional<MovementProfile> choose(const MovementProfile& target) const {
        const MovementProfile* best=nullptr; double cost=std::numeric_limits<double>::infinity();
        for(const auto& p:pool_) if(!seen(p)&&safe_order(p)) {
            double d=distance(p,target);
            if(d<cost) { best=&p; cost=d; }
        }
        return best?std::optional<MovementProfile>{*best}:std::nullopt;
    }
    std::vector<MovementProfile> ranked() const {
        std::vector<std::pair<double,MovementProfile>> v;
        for(const auto& o:observations_) if(o.block.candidate && o.synthetic_score &&
            (o.block.stage==Stage::broad||o.block.stage==Stage::adaptive))
            v.emplace_back(*o.synthetic_score,*o.block.candidate);
        std::stable_sort(v.begin(),v.end(),[](const auto& a,const auto& b){return a.first>b.first;});
        std::vector<MovementProfile> out;
        for(const auto& x:v) if(std::find(out.begin(),out.end(),x.second)==out.end()) out.push_back(x.second);
        return out;
    }
    void final_queue(Stage stage) {
        const auto seed=rng_.next();
        queue_.push_back({stage,{},seed,true});
        for(const auto& p:finalists_) queue_.push_back({stage,p,seed,true});
        while(queue_.size()<finalist_blocks) queue_.push_back({stage,{},seed,true});
        rng_.shuffle(queue_);
    }
    void broad_queue() {
        // Neutral vendor-range anchors only; no unverified pro preset or replay score.
        const std::array<MovementProfile,4> anchors{{
            {400,false,{},{},{}}, {300,true,300,300,false},
            {900,true,400,400,false}, {600,true,300,200,true}}};
        for(const auto& a:anchors) {
            auto p=choose(a);
            if(p) queue_.push_back({Stage::broad,p,rng_.next(),false});
        }
        rng_.shuffle(queue_);
    }
    std::optional<MovementProfile> adaptive() {
        // Coverage before local exploitation, then constrained coarse-to-fine neighbors.
        const std::array<MovementProfile,3> targets{{
            {500,false,{},{},{}},{500,true,300,300,false},{700,true,300,200,true}}};
        if(caps_.rt_enable.support==Support::supported) {
            for(unsigned i=0;i<targets.size();++i) {
                bool needed=i==0?!coverage_.rt_off:i==1?(!coverage_.rt_on ||
                    (caps_.continuous_rt.support==Support::supported&&!coverage_.continuous_off)):
                    caps_.continuous_rt.support==Support::supported&&!coverage_.continuous_on;
                if(!needed) continue;
                auto p=choose(targets[i]);
                if(p && p->rt_enabled==targets[i].rt_enabled &&
                    (i!=2 || p->continuous_rt==true) && (i!=1 || p->continuous_rt!=true)) return p;
            }
        }
        auto r=ranked();
        if(r.empty()) return choose(targets[1]);
        auto t=r.front();
        // Early adaptive moves explore split interactions and AP; later moves refine.
        auto step=adaptive_n_<3?200:100;
        const auto direction=(rng_.next()&1)?1:-1;
        switch(adaptive_n_%3) {
            case 0: t.ap_um=std::max(1,t.ap_um.value_or(500)+direction*step); break;
            case 1: if(t.rt_enabled==true) t.rt_press_um=std::max(1,t.rt_press_um.value_or(300)+direction*step); break;
            default: if(t.rt_enabled==true) t.rt_release_um=std::max(1,t.rt_release_um.value_or(300)+direction*step); break;
        }
        // Add quantized local points not in the coarse grid; no per-key variables.
        auto q=quantize(caps_,t.ap_um.value_or(500),t.rt_enabled.value_or(false),
                        t.rt_press_um.value_or(300),t.rt_release_um.value_or(300),t.continuous_rt.value_or(false));
        if(q&&!seen(*q)&&safe_order(*q)) return q;
        return choose(t);
    }
public:
    Scheduler(DeviceCapabilities caps,std::optional<MovementProfile> original,std::uint64_t seed)
      :caps_(std::move(caps)),original_(std::move(original)),rng_{seed},pool_(pool(caps_)) {}
    bool start_compare(MovementProfile a,MovementProfile b) {
        a=effective_profile(a); b=effective_profile(b);
        if(initialized_||!compatible(a,caps_)||!compatible(b,caps_)||a==b) return false;
        initialized_=compare_=true;
        for(unsigned i=0;i<2;++i) {
            auto seed=rng_.next();
            std::vector<Block> pair{{Stage::compare,a,seed,true},{Stage::compare,b,seed,true}};
            rng_.shuffle(pair); queue_.insert(queue_.end(),pair.begin(),pair.end());
        }
        return true;
    }
    std::optional<Block> next() {
        if(pending_) return pending_;
        initialized_=true;
        if(!compare_ && queue_.empty()) {
            if(baseline_n_<baseline_blocks) queue_.push_back({Stage::baseline,{},rng_.next(),false});
            else if(broad_n_==0 && adaptive_n_==0 && !finals_built_) {
                broad_queue();
                // Exhausted domain: do not manufacture duplicate exploratory candidates.
                if(queue_.empty()) broad_n_=broad_blocks;
            }
            if(queue_.empty() && baseline_n_>=baseline_blocks && !finals_built_) {
                if(adaptive_n_<adaptive_blocks) {
                    auto p=adaptive();
                    if(p) queue_.push_back({Stage::adaptive,p,rng_.next(),false});
                    else adaptive_n_=adaptive_blocks;
                }
                if(queue_.empty()) {
                    auto ranked_candidates=ranked();
                    for(auto& p:ranked_candidates) {
                        if(finalists_.size()==2) break;
                        finalists_.push_back(p);
                    }
                    finals_built_=true; final_queue(Stage::finalist);
                }
            }
        }
        if(queue_.empty()) return {};
        pending_=queue_.front(); queue_.erase(queue_.begin());
        return pending_;
    }
    bool record(std::optional<double> synthetic_score) {
        if(!pending_ || (synthetic_score && (!std::isfinite(*synthetic_score)||*synthetic_score<0||*synthetic_score>1))) return false;
        const auto b=*pending_;
        if(b.stage==Stage::baseline) ++baseline_n_;
        if(b.stage==Stage::broad) ++broad_n_;
        if(b.stage==Stage::adaptive) ++adaptive_n_;
        if(b.candidate) {
            const auto& p=*b.candidate;
            coverage_.rt_on|=p.rt_enabled==true; coverage_.rt_off|=p.rt_enabled==false;
            coverage_.continuous_on|=p.rt_enabled==true&&p.continuous_rt==true;
            coverage_.continuous_off|=p.rt_enabled==true&&p.continuous_rt==false;
        }
        observations_.push_back({b,synthetic_score}); pending_.reset(); return true;
    }
    bool extension_available() const {
        return !compare_ && finals_built_ && !extension_used_ && !finalists_.empty() && queue_.empty()&&!pending_;
    }
    bool extend() {
        if(!extension_available()) return false;
        extension_used_=true; final_queue(Stage::extension); return true;
    }
    unsigned completed() const {return static_cast<unsigned>(observations_.size());}
    const std::vector<Observation>& observations() const {return observations_;}
    Coverage coverage() const {return coverage_;}
    bool coverage_complete() const {return coverage_.complete(caps_);}
    unsigned distinct_candidates() const {
        std::vector<MovementProfile> unique;
        for(const auto& o:observations_) if(o.block.candidate &&
            std::find(unique.begin(),unique.end(),*o.block.candidate)==unique.end()) unique.push_back(*o.block.candidate);
        return static_cast<unsigned>(unique.size());
    }
};
} // namespace av::calibration::session
