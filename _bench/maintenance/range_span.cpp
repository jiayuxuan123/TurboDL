#include "../../native/engine/src/adaptive.hpp"
#include <array>
#include <chrono>
#include <cstdio>
#include <random>
// MSVC Rust objects expect this CRT marker when linked with MinGW.
#if defined(_WIN32) && defined(__MINGW32__)
extern "C" { int _fltused = 0x9875; }
#endif
extern "C" uint64_t rust_range_span(uint64_t,uint64_t,uint32_t,double,double);
#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline))
#endif
uint64_t cpp_range_span(uint64_t t,uint64_t r,uint32_t c,double b,double s){
    return td::range_span(t,r,c,b,s);
}
int main(){
    struct Input{uint64_t total,remaining;uint32_t slots;double speed,delay;};
    static std::array<Input,16384> data;
    std::mt19937_64 rng(1213);
    for(auto& x:data){
        const uint64_t t=1+rng()%(1024ULL*1024*1024);
        x={t,rng()%t,static_cast<uint32_t>(1+rng()%512),double(rng()%20000000),double(rng()%500)/1000};
        if(cpp_range_span(x.total,x.remaining,x.slots,x.speed,x.delay)!=
           rust_range_span(x.total,x.remaining,x.slots,x.speed,x.delay))return 1;
    }
    auto run=[](auto f){
        const auto start=std::chrono::steady_clock::now();
        uint64_t sum=0;
        for(int i=0;i<128;i++)for(const auto& x:data)sum+=f(x.total,x.remaining,x.slots,x.speed,x.delay);
        double ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start).count();
        std::printf("%.3f,%llu",ns/(128*data.size()),static_cast<unsigned long long>(sum));
    };
    std::puts("pair,language,ns,checksum");
    for(int i=0;i<9;i++)for(int j=0;j<2;j++){
        bool rust=(i+j)%2;
        std::printf("%d,%s,",i,rust?"Rust":"C++");
        run(rust?rust_range_span:cpp_range_span);
        std::puts("");
    }
}
