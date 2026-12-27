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
    td::SourceEstimate start_grace;
    start_grace.observe(1024*1024,.05,now);
    CHECK(start_grace.stalled_start(now-3s,now,4));
    CHECK(!start_grace.stalled_start(now-3s,now,512));
    CHECK(start_grace.stalled_start(now-7s,now,512));
    CHECK(td::discovery_span(1,mib,total)==total);
    CHECK(td::discovery_span(8,mib,total)==64*1024);
    CHECK(td::discovery_span(512,8192,total)==8192);
    // Remaining bytes after discovery span divide cleanly across idle peers in one wave
    CHECK(td::next_span(16*mib,64*1024,8,1,nullptr,now)*7 >= 16*mib-64*1024);
    // 64/150/169/300 MiB with 512 slots must fill all 511 idle peers instead of rounding away slots
    for (const uint64_t sz : {64*mib, 150*mib, 169*mib, 300*mib, 513*mib, 1025*mib}) {
        const auto known=td::discovery_span_for_size(sz,512,16*mib,sz);
        CHECK(known*512>=sz && known*511<sz);
        const auto span512 = td::next_span(sz,64*1024,512,1,nullptr,now);
        CHECK(span512*511 >= sz-64*1024 && span512*510 < sz-64*1024);
    }
    CHECK(td::next_span(total,0,8,3,&path,now+31s)<32*mib);
    CHECK(td::next_span(total,0,8,3,&path,now+51s)==32*mib);
    // YG-2.8.14-020: dynamic split must honor caller's max_span_limit (1..64 MiB)
    CHECK(range_span(total,total,8,100*mib,0.1,0,4*mib)==4*mib);
    CHECK(td::next_span(total,0,8,3,&path,now+51s,4*mib)==4*mib);
    CHECK(td::next_span(total,0,8,3,&path,now+51s,64*mib)==64*mib);
    // Discovery and a single buffered burst are not evidence of a stable path.
    td::SourceEstimate trial;
    trial.observe(60*mib,0.045,now,256*1024);
    CHECK(td::transfer_span(64*mib,256*1024,4,1,&trial,now,32*mib)<=8*mib);
    CHECK(td::transfer_span(64*mib,256*1024,4,1,&trial,now,2*mib)<=2*mib);
    CHECK(td::transfer_span(total,0,1,0,nullptr,now,4*mib)==total);
    trial.observe(24*mib,0.045,now+1s,8*mib);
    trial.observe(24*mib,0.045,now+2s,8*mib);
    CHECK(td::transfer_span(total,32*mib,4,0,&trial,now+2s,32*mib)>8*mib);
    CHECK(td::transfer_span(total,32*mib,4,0,&trial,now+23s,32*mib)<=8*mib);
    // No range-size cliff when startup time passes 25 ms.
    CHECK(range_span(total,total,4,mib,0.025)<=range_span(total,total,4,mib,0.024)+65536);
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
    // YG-2.8.14-019: Pure slow-start ramps to cap without throttling back down on flat throughput
    td::AdaptiveSlots slowOnly;
    CHECK(slowOnly.update(now,32,0,1,0,UINT32_MAX,0.0,true,false)==16);
    CHECK(slowOnly.update(now+1s,32,10*mib,16,0,UINT32_MAX,0.0,true,false)==24);
    CHECK(slowOnly.update(now+2s,32,18*mib,24,0,UINT32_MAX,0.0,true,false)==32);
    CHECK(slowOnly.update(now+3s,32,25*mib,32,0,UINT32_MAX,0.0,true,false)==32);
    // YG-2.8.14-019: Pure throughput-adaptive starts at full cap (no slow-start) and scales down if rate drops
    td::AdaptiveSlots adaptOnly;
    CHECK(adaptOnly.update(now,32,0,1,0,UINT32_MAX,0.0,false,true)==32);
    CHECK(adaptOnly.update(now+1s,32,20*mib,32,0,UINT32_MAX,0.0,false,true)==32);
    CHECK(adaptOnly.update(now+2s,32,30*mib,32,0,UINT32_MAX,0.0,false,true)==24);
    // High-TTFB per-connection throttled link: wait for new sockets to warm up,
    // double on linear throughput scaling, and recover if active > target after hold.
    td::AdaptiveSlots wan;
    CHECK(wan.update(now,512,0,1,0,0,0.6)==16);
    // Still warming up while only 4 of 16 sockets received first byte
    CHECK(wan.update(now+500ms,512,64*1024,16,0,4,0.6)==16);
    // Warmup complete once sockets stream; baseline resets without premature drop
    CHECK(wan.update(now+700ms,512,128*1024,16,0,16,0.6)==16);
    CHECK(wan.update(now+2s,512,128*1024+320*1024,16,0,16,0.6)==24);
    // Wait for 24 sockets to stream, then measure linear 1.5x gain -> double to 48
    CHECK(wan.update(now+2700ms,512,128*1024+480*1024,24,0,24,0.6)==24);
    CHECK(wan.update(now+4s,512,128*1024+480*1024+480*1024,24,0,24,0.6)==48);
    // If active stays above target after hold_ expires, re-anchor instead of deadlocking
    CHECK(wan.update(now+4700ms,512,128*1024+1060*1024,48,0,48,0.6)==48);
    CHECK(wan.update(now+6s,512,128*1024+1060*1024+200*1024,48,0,48,0.6)==24);
    CHECK(wan.update(now+12s,512,128*1024+1060*1024+900*1024,48,0,48,0.6)==48);
    td::Coverage coverage;
    coverage.add(0,100);coverage.add(120,200);
    auto hole=coverage.gap(200,65536);
    CHECK(hole && hole->begin==100 && hole->end==120);
    coverage.add(100,120);
    CHECK(coverage.bytes()==200 && !coverage.gap(200,65536));
}
