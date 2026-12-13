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
    if (total < 16 * 1024 * 1024 || bytes_per_second <= 0)
        return std::clamp((total + slots - 1) / slots, min_span, max_span);
    const double seconds = std::clamp(8 * startup_seconds, 1.25, 5.0);
    const auto target = static_cast<uint64_t>(std::min<double>(max_span, bytes_per_second * seconds));
    // No request storm when very slow peers share a constrained link.
    const auto span = std::min(std::max<uint64_t>(target, 512 * 1024), fair);
    return std::clamp((span + min_span - 1) / min_span * min_span, min_span, max_span);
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
