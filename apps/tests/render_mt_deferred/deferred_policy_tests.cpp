#include "av/render/render_mt/deferred_policy.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>
using namespace av::render_mt;
void check(bool ok) { if (!ok) throw std::runtime_error("policy check failed"); }
int main() {
    const DeferredCaps good{true,true,true,false};
    check(!allow_deferred(good,false,true));
    check(!allow_deferred(good,true,false));
    check(allow_deferred(good,true,true));
    check(allow_deferred({true,true,false,false},true,true));
    check(!allow_deferred({true,false,true,false},true,true));
    check(!allow_deferred({false,true,true,false},true,true));
    check(!allow_deferred({true,true,true,true},true,true));
    check(plan_recording(0,1,32).count==0);
    check(plan_recording(127,64,32).count==0);
    check(plan_recording(128,64,1).count==0);
    check(plan_recording(128,0,32).count==0);
    for (auto n : {std::size_t(128),std::size_t(129),std::size_t(10001),
                   std::numeric_limits<std::size_t>::max()}) {
        auto p=plan_recording(n,64,1000);
        check(p.count>=2 && p.count<=max_record_chunks);
        std::size_t end=0;
        for (std::size_t i=0;i<p.count;++i) {
            check(p.chunks[i].begin==end);
            check(p.chunks[i].end-p.chunks[i].begin>=64);
            end=p.chunks[i].end;
        }
        check(end==n);
    }
    auto p=plan_recording(9,2,3);
    check(p.count==3 && p.chunks[0].end==3 && p.chunks[1].end==6 && p.chunks[2].end==9);
    for(bool healthy:{false,true}) for(bool current:{false,true}) for(bool complete:{false,true}) {
        auto result=decide_recording(current,complete,healthy);
        check(may_fallback(result)==(healthy&&current&&!complete));
        check((result==RecordResult::submitted)==(healthy&&current&&complete));
    }
    check(!may_fallback(RecordResult::invalid_owner));
    std::cout<<"deferred policy tests passed\n";
}
