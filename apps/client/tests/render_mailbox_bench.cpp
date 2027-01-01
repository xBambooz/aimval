#include "../render_mailbox.hpp"
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <memory>
#include <atomic>
static std::atomic<std::size_t> allocs{};
void* operator new(std::size_t n){allocs++; if(auto p=std::malloc(n))return p;throw std::bad_alloc();}
void operator delete(void* p) noexcept {std::free(p);} void operator delete(void* p,std::size_t) noexcept {std::free(p);}
struct BigFrame{unsigned id{};std::array<unsigned,1024> data{};};
struct MoveFrame{unsigned id{};std::unique_ptr<unsigned> data;};
int main(){aimval::RenderMailbox<MoveFrame> q(1);for(unsigned i=0;i<1000;++i){q.push_back({i,std::make_unique<unsigned>(i)});assert(q.front().id==i&&*q.back().data==i);q.pop_front();}assert(q.empty()&&q.ring_pushes()==1000&&!q.overflow_pushes());for(unsigned i=0;i<8;++i)q.push_back({i,std::make_unique<unsigned>(i)});q.pop_front();q.pop_front();q.push_back({8,std::make_unique<unsigned>(8)});for(unsigned i=2;i<=8;++i){assert(q.front().id==i&&*q.front().data==i);q.pop_front();}assert(q.empty()&&q.overflow_pushes()==6);q.push_back({9,std::make_unique<unsigned>(9)});assert(q.ring_pushes()==1004);
 constexpr unsigned N=100000; std::deque<BigFrame> old; aimval::RenderMailbox<BigFrame> fresh(1); auto run=[&](auto& queue){auto a=allocs.load();auto start=std::chrono::steady_clock::now();for(unsigned i=0;i<N;i++){BigFrame f;f.id=i;queue.push_back(std::move(f));assert(queue.front().id==i);queue.pop_front();}return std::pair{allocs.load()-a,std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()};};auto [oa,ot]=run(old);auto [na,nt]=run(fresh);assert(oa>0&&na==0);std::printf("100k large frame queue handoffs: deque allocations=%zu %.3fms; reusable=%zu %.3fms\n",oa,ot,na,nt);std::puts("FIFO/overflow/move-only/operation-count PASS");}
