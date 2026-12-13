#include "adaptive.hpp"
#include "scheduler.hpp"
#include <chrono>
#include <cstdio>
#define CHECK(x) do { if (!(x)) {std::fprintf(stderr,"failed at line %d: %s\\n", __LINE__, #x); return 1;} } while(0)
int main(){
    using namespace std::chrono_literals;
    using td::range_span;
    constexpr uint64_t mib=1024*1024, total=512*mib;
    CHECK(range_span(total,total,1,0,0)==total);
    CHECK(range_span(total,total,8,100*mib,0.1)==32*mib);
    CHECK(range_span(total,total,8,mib,0.01)<range_span(total,total,8,mib,0.5));
    CHECK(range_span(total,total,8,mib,0.01)<range_span(total,total,8,4*mib,0.01));
    CHECK(range_span(total,2*mib,8,100*mib,0.1)==mib/4);
    CHECK(range_span(total,2*mib,8,100*mib,0.1,1)==2*mib);
    CHECK(range_span(total,100,512,1,0.01)==65536);
    auto now=std::chrono::steady_clock::now();
    td::SourceEstimate path;
    path.observe(8000000,.12,now);
    path.observe(100000,.15,now+1s);
    CHECK(path.bytes_per_second==8000000);
    path.observe(110000,.16,now+2s);
    CHECK(path.bytes_per_second==110000);
    path.observe(4000000,.03,now+30s);
    CHECK(path.bytes_per_second==4000000 && path.startup_seconds==.03);
    td::AdaptiveSlots slots;
    CHECK(slots.update(now,3,0,1,0)==3);
    slots={};
    CHECK(slots.update(now,64,0,1,0)==16);
    CHECK(slots.update(now+1s,64,10*mib,16,0)==24);
    CHECK(slots.update(now+2s,64,19*mib,24,0)==16);
    CHECK(slots.update(now+3s,64,32*mib,16,0)==16);
    CHECK(slots.update(now+8s,64,82*mib,16,0)==24);
    CHECK(slots.update(now+9s,64,92*mib,24,15)==24);
    CHECK(slots.update(now+10s,64,102*mib,24,15)==18);
    CHECK(slots.update(now+11s,3,112*mib,18,0)==3);
    td::Coverage coverage;
    coverage.add(0,100);coverage.add(120,200);
    auto hole=coverage.gap(200,65536);
    CHECK(hole && hole->begin==100 && hole->end==120);
    coverage.add(100,120);
    CHECK(coverage.bytes()==200 && !coverage.gap(200,65536));
}
