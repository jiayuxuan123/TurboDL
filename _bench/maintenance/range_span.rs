//! Benchmark-only implementation of the C++ span policy. No runtime or allocator.
#![no_std]

#[no_mangle]
pub extern "C" fn rust_range_span(total: u64, remaining: u64, slots: u32, bps: f64, startup: f64) -> u64 {
    if slots <= 1 { return total; }
    const MIN: u64 = 64 * 1024;
    const MAX: u64 = 32 * 1024 * 1024;
    let n = slots as u64;
    if total < 16 * 1024 * 1024 || bps <= 0.0 {
        return ((total + n - 1) / n).clamp(MIN, MAX);
    }
    let fair = (remaining + n - 1) / n;
    let seconds = (8.0 * startup).clamp(1.25, 5.0);
    let target = (bps * seconds).min(MAX as f64) as u64;
    let span = target.max(512 * 1024).min(fair);
    ((span + MIN - 1) / MIN * MIN).clamp(MIN, MAX)
}
