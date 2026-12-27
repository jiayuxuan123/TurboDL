#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace td {
// Size only newly assigned work. Never move a boundary across accepted data.
// More than one round of work lets fast peers take a larger share, while the
// startup term amortizes Range overhead on high-latency links.
inline uint64_t range_span(uint64_t total, uint64_t remaining, uint32_t slots,
                           double bytes_per_second, double startup_seconds, uint32_t idle=0,
                           uint64_t max_span_limit = 32ULL * 1024 * 1024) {
    constexpr uint64_t min_span = 64 * 1024;
    const uint64_t max_span = std::clamp<uint64_t>(
        max_span_limit ? max_span_limit : (32ULL * 1024 * 1024), min_span, 64ULL * 1024 * 1024);
    if (slots <= 1) return total;
    const auto workers = (total > 16ULL * 1024 * 1024 && slots <= 32 && remaining > (total * 3) / 4)
        ? slots
        : (idle ? idle : slots);
    auto fair = (remaining + workers - 1) / workers;
    // Align large spans (>= 1 MiB) to 4 KiB filesystem pages so parallel Range
    // writes avoid sub-page RMW on ext4/NTFS, while keeping sub-MiB high-fanout
    // divisions exact so all 512 slots stay filled instead of rounding away peers.
    auto align_page = [slots](uint64_t v) noexcept -> uint64_t {
        return slots < 128 && v >= 1048576ULL ? ((v + 4095ULL) & ~4095ULL) : v;
    };
    if (total < 16 * 1024 * 1024) {
        const auto div = (remaining > (total * 3) / 4) ? slots : workers;
        return std::clamp(align_page((remaining + div - 1) / div), min_span, max_span);
    }
    if (bytes_per_second <= 0)
        return std::clamp(align_page(fair), min_span, max_span);
    // Keep ranges agile across WAN/cloud-drive links (matching v0.7.1) without
    // locking multi-second chunks on single sockets or cliff-jumping at 25 ms.
    const double seconds = std::clamp(8.0 * startup_seconds, 1.25, 3.5);
    const auto target = static_cast<uint64_t>(std::min<double>(max_span, bytes_per_second * seconds));
    // No request storm when very slow peers share a constrained link.
    const auto span = std::min(std::max<uint64_t>(target, std::min<uint64_t>(512 * 1024, max_span)), fair);
    return std::clamp((span + min_span - 1) / min_span * min_span, min_span, max_span);
}

// Rate and startup cost have different time scales. Account for consecutive
// slow observations, but don't let a single short, buffered reply dominate.
struct SourceEstimate {
    using Clock=std::chrono::steady_clock;
    double bytes_per_second=0, startup_seconds=0, warm_startup_seconds=0;
    Clock::time_point last_completed_at{};
    unsigned slow_samples=0, sustained_samples=0;

    bool fresh(Clock::time_point now) const {
        return bytes_per_second>0 && now-last_completed_at<=std::chrono::seconds(20);
    }

    bool stalled_start(Clock::time_point since,Clock::time_point now,uint32_t fanout=1) const {
        if(!fresh(now) || last_completed_at<=since)return false;
        // Large fan-outs legitimately queue more TTFB work at the origin/CDN.
        // Give those peers extra grace instead of recycling a healthy wave.
        const double grace=std::min(10.0,
            std::clamp(4.0*startup_seconds,2.5,10.0)+std::clamp(fanout/128.0,0.0,4.0));
        return now-since>=std::chrono::duration<double>(grace);
    }

    void observe(double rate, double startup, Clock::time_point now, uint64_t bytes=0, bool reused=false) {
        if(now-last_completed_at>std::chrono::seconds(20)) *this={};
        last_completed_at=now;
        if(bytes>=512*1024){
            // Do not let a tiny discovery burst bias all subsequent body rates.
            if(!sustained_samples)bytes_per_second=0;
            sustained_samples=std::min(2u,sustained_samples+1);
        }
        startup_seconds=startup_seconds==0?startup:0.8*startup_seconds+0.2*startup;
        if(reused){
            warm_startup_seconds=warm_startup_seconds==0?startup:0.75*warm_startup_seconds+0.25*startup;
        }
        if(bytes_per_second<=0){bytes_per_second=rate;return;}
        if(rate<bytes_per_second*0.25){
            if(++slow_samples<2)return;
            bytes_per_second=rate;
        }else{
            const double gain=rate>bytes_per_second?0.55:0.25;
            bytes_per_second+=gain*(std::min(rate,3*bytes_per_second)-bytes_per_second);
        }
        slow_samples=0;
    }
};

// Limit how much data the first, as yet unmeasured peer owns. A
// single connection should keep streaming; the caller's smaller window
// always wins. Once the range headers arrive, idle peers get full spans.
inline uint64_t discovery_span(uint32_t connections,uint64_t window,uint64_t unlimited){
    if(connections==1)return unlimited;
    return std::min<uint64_t>(window,connections>=8?64ULL*1024:256ULL*1024);
}

// Known-size files still need peer discovery before the first response is
// validated, otherwise one connection can own the whole file. Keep discovery
// useful for small files too by assigning at least 2 MiB per initial peer and
// avoiding a burst of empty sub-megabyte connections on local/fast links.
inline uint64_t discovery_span_for_size(uint64_t total,uint32_t connections,uint64_t window,uint64_t unlimited){
    if(connections<=1||total==0)return unlimited;
    // Explicit high fan-out must not collapse to 16 peers for a 32 MiB
    // object just because the caller supplied the exact length.
    if(connections>=128 && total>=16ULL*1024*1024)
        return std::min(window,std::max<uint64_t>(65536,(total+connections-1)/connections));
    constexpr uint64_t min_chunk=2ULL*1024ULL*1024ULL;
    const uint32_t useful=static_cast<uint32_t>(std::min<uint64_t>(
        connections,std::max<uint64_t>(1,(total+min_chunk-1)/min_chunk)));
    if(useful<=1)return unlimited;
    uint64_t share=(total+useful-1)/useful;
    share=(share+65535ULL)&~65535ULL;
    return std::min({unlimited,total,std::min<uint64_t>(window,std::max<uint64_t>(share,64ULL*1024ULL))});
}

inline uint64_t next_span(uint64_t total,uint64_t occupied,uint32_t ceiling,uint32_t active,
                          const SourceEstimate* sample,SourceEstimate::Clock::time_point now,
                          uint64_t max_span_limit = 32ULL * 1024 * 1024){
    const auto remaining=total-std::min(total,occupied);
    const auto idle=ceiling>active?ceiling-active:0u;
    if(!sample || !sample->fresh(now))return range_span(total,remaining,ceiling,0,0,idle,max_span_limit);
    return range_span(total,remaining,ceiling,sample->bytes_per_second,sample->startup_seconds,idle,max_span_limit);
}

// A configured window is an upper bound. With a few peers, leave work
// unassigned until real payloads demonstrate that long requests are worthwhile.
// Keep the existing one-wave layout for small objects and high fan-out.
inline uint64_t transfer_span(uint64_t total,uint64_t occupied,uint32_t ceiling,uint32_t active,
                              const SourceEstimate* sample,SourceEstimate::Clock::time_point now,
                              uint64_t limit){
    constexpr uint64_t mib=1024*1024;
    if(ceiling>1 && ceiling<=16 && total>=32*mib && limit>8*mib){
        if(!sample || !sample->fresh(now) || sample->sustained_samples<2 || sample->slow_samples){
            limit=8*mib;
        }else if(sample->startup_seconds<0.015){
            // On low-latency links avoid widely scattered writes at little RTT cost.
            limit=std::min<uint64_t>(limit,16*mib);
        }
    }
    return next_span(total,occupied,ceiling,active,sample,now,limit);
}

class AdaptiveSlots {
    using Clock = std::chrono::steady_clock;
    Clock::time_point since_{}, hold_{}, ramp_at_{};
    uint64_t bytes_ = 0;
    uint32_t target_ = 0, previous_ = 0, pressure_ = 0;
    double previous_rate_ = 0;
    bool warming_ = false, probing_up_ = false;
public:
    uint32_t update(Clock::time_point now, uint32_t cap, uint64_t bytes,
                    uint32_t active, uint32_t blocked,
                    uint32_t streaming = UINT32_MAX, double startup_seconds = 0.0,
                    bool slow_start = true, bool adaptive_throughput = true) {
        using namespace std::chrono_literals;
        if (!slow_start && !adaptive_throughput) return cap;
        if (!target_ || bytes < bytes_) {
            target_ = slow_start ? std::min(cap, std::clamp(cap / 2, 4u, 16u)) : cap;
            since_ = now;
            bytes_ = bytes;
            warming_ = slow_start && streaming != UINT32_MAX;
            probing_up_ = false;
            ramp_at_ = now;
        }
        target_ = std::min(target_, cap);
        // After a concurrency ramp, wait until newly opened sockets start
        // delivering bytes (bounded by startup_seconds) before sampling rate.
        if (warming_) {
            const uint32_t ready = std::min(active, streaming);
            const double warm_elapsed = std::chrono::duration<double>(now - ramp_at_).count();
            const double warm_limit = std::clamp(startup_seconds * 2.5, 0.35, 2.0);
            if (ready + 1 < target_ && warm_elapsed < warm_limit) return target_;
            warming_ = false;
            since_ = now;
            bytes_ = bytes;
            return target_;
        }
        const double eval_window = std::clamp(0.8 + startup_seconds * 0.5, 0.8, 1.5);
        const double elapsed = std::chrono::duration<double>(now - since_).count();
        if (elapsed < eval_window) return target_;
        const auto delta = bytes - bytes_;
        since_ = now;
        bytes_ = bytes;
        if (now < hold_) return target_;
        if (active > target_) {
            // Slow connections may remain active well past hold_; re-anchor
            // to active instead of deadlocking below cap indefinitely.
            target_ = std::min(cap, active);
            previous_rate_ = 0;
            probing_up_ = false;
            return target_;
        }
        if (blocked && blocked * 2 >= active) {
            if (++pressure_ >= 2) {
                target_ = std::max(1u, target_ - std::max(1u, target_ / 4));
                hold_ = now + 2s;
                previous_rate_ = 0;
                probing_up_ = false;
                pressure_ = 0;
            }
            return target_;
        }
        pressure_ = 0;
        if (delta < 65536 || active + 1 < target_) return target_;
        if (!adaptive_throughput) {
            // Pure slow-start: ramp smoothly to cap without throttling back down on rate jitter.
            if (target_ < cap) {
                previous_ = target_;
                const uint32_t step = std::max(1u, target_ / 2);
                target_ = std::min(cap, target_ + step);
                if (streaming != UINT32_MAX && target_ > previous_) {
                    warming_ = true;
                    ramp_at_ = now;
                }
            }
            return target_;
        }
        double rate = delta / elapsed;
        const double stay_threshold = probing_up_ ? 1.06 : 0.88;
        if (previous_rate_ > 0 && rate < previous_rate_ * stay_threshold) {
            target_ = std::min(target_, previous_ ? previous_ : std::max(1u, target_ - std::max(1u, target_ / 4)));
            hold_ = now + (rate < previous_rate_ * .88 ? 5s : 3s);
            previous_rate_ = 0; // re-learn after a route or bandwidth change
            probing_up_ = false;
        } else if (target_ < cap) {
            const bool strong_linear = previous_rate_ > 0 && rate >= previous_rate_ * 1.35;
            previous_ = target_;
            previous_rate_ = rate;
            const uint32_t step = strong_linear ? target_ : std::max(1u, target_ / 2);
            target_ = std::min(cap, target_ + step);
            probing_up_ = target_ > previous_;
            if (streaming != UINT32_MAX && target_ > previous_) {
                warming_ = true;
                ramp_at_ = now;
            }
        } else {
            // Holding steady at cap: track baseline without false throttling on flat rate.
            probing_up_ = false;
            previous_ = std::max(1u, target_ - std::max(1u, target_ / 4));
            previous_rate_ = previous_rate_ > 0 ? std::max(previous_rate_, rate) : rate;
        }
        return target_;
    }
};
}
