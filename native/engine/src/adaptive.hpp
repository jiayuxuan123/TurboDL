#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace td {
// Size only newly assigned work. Never move a boundary across accepted data.
// More than one round of work lets fast peers take a larger share, while the
// startup term amortizes Range overhead on high-latency links.
inline uint64_t range_span(uint64_t total, uint64_t remaining, uint32_t slots,
                           double bytes_per_second, double startup_seconds, uint32_t idle=0) {
    constexpr uint64_t min_span = 64 * 1024, max_span = 32 * 1024 * 1024;
    if (slots <= 1) return total;
    const auto workers = idle ? idle : slots;
    auto fair = (remaining + workers - 1) / workers;
    if (total < 16 * 1024 * 1024)
        return std::clamp((total + slots - 1) / slots, min_span, max_span);
    if (bytes_per_second <= 0)
        return std::clamp(fair, min_span, max_span);
    const double seconds = std::clamp(8 * startup_seconds, 1.25, 5.0);
    const auto target = static_cast<uint64_t>(std::min<double>(max_span, bytes_per_second * seconds));
    // No request storm when very slow peers share a constrained link.
    const auto span = std::min(std::max<uint64_t>(target, 512 * 1024), fair);
    return std::clamp((span + min_span - 1) / min_span * min_span, min_span, max_span);
}

// Rate and startup cost have different time scales. Account for consecutive
// slow observations, but don't let a single short, buffered reply dominate.
struct SourceEstimate {
    using Clock=std::chrono::steady_clock;
    double bytes_per_second=0, startup_seconds=0;
    Clock::time_point last_completed_at{};
    unsigned slow_samples=0;

    bool fresh(Clock::time_point now) const {
        return bytes_per_second>0 && now-last_completed_at<=std::chrono::seconds(20);
    }

    void observe(double rate, double startup, Clock::time_point now) {
        if(now-last_completed_at>std::chrono::seconds(20)) *this={};
        last_completed_at=now;
        startup_seconds=startup_seconds==0?startup:0.8*startup_seconds+0.2*startup;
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
    return std::min<uint64_t>(window,connections>=8?64ULL*1024:4ULL*1024*1024);
}

inline uint64_t next_span(uint64_t total,uint64_t occupied,uint32_t ceiling,uint32_t active,
                          const SourceEstimate* sample,SourceEstimate::Clock::time_point now){
    const auto remaining=total-std::min(total,occupied);
    const auto idle=ceiling>active?ceiling-active:0u;
    if(!sample || !sample->fresh(now))return range_span(total,remaining,ceiling,0,0,idle);
    return range_span(total,remaining,ceiling,sample->bytes_per_second,sample->startup_seconds,idle);
}

class AdaptiveSlots {
    using Clock = std::chrono::steady_clock;
    Clock::time_point since_{}, hold_{};
    uint64_t bytes_ = 0;
    uint32_t target_ = 0, previous_ = 0, pressure_ = 0;
    double previous_rate_ = 0;
public:
    uint32_t update(Clock::time_point now, uint32_t cap, uint64_t bytes,
                    uint32_t active, uint32_t blocked) {
        using namespace std::chrono_literals;
        if (!target_ || bytes < bytes_) {
            target_ = std::min(cap, std::clamp(cap / 2, 4u, 16u));
            since_ = now;
            bytes_ = bytes;
        }
        target_ = std::min(target_, cap);
        const double elapsed = std::chrono::duration<double>(now - since_).count();
        if (elapsed < .8) return target_;
        const auto delta = bytes - bytes_;
        since_ = now;
        bytes_ = bytes;
        // A rate collected with more active requests than our new budget
        // cannot be used as evidence to increase that budget.
        if (active > target_ || now < hold_) return target_;
        if (blocked && blocked * 2 >= active) {
            if (++pressure_ >= 2) {
                target_ = std::max(1u, target_ - std::max(1u, target_ / 4));
                hold_ = now + 2s;
                previous_rate_ = 0;
                pressure_ = 0;
            }
            return target_;
        }
        pressure_ = 0;
        if (delta < 65536 || active + 1 < target_) return target_;
        double rate = delta / elapsed;
        if (previous_rate_ > 0 && rate < previous_rate_ * 1.06) {
            target_ = std::min(target_, previous_);
            hold_ = now + (rate < previous_rate_ * .88 ? 5s : 3s);
            previous_rate_ = 0; // re-learn after a route or bandwidth change
        } else if (target_ < cap) {
            previous_ = target_;
            previous_rate_ = rate;
            target_ = std::min(cap, target_ + std::max(1u, target_ / 2));
        } else previous_rate_ = 0;
        return target_;
    }
};
}
