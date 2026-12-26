#include "tsc_cal.h"
#include <Windows.h>
#include <cmath>
#include <intrin.h>

TSCCal g_tsc_cal;

namespace {
class ScopedCalCpuPin {
    GROUP_AFFINITY previous_{};
    bool pinned_ = false;
public:
    ScopedCalCpuPin() noexcept {
        PROCESSOR_NUMBER proc{};
        GetCurrentProcessorNumberEx(&proc);
        if (proc.Number < sizeof(KAFFINITY) * 8) {
            GROUP_AFFINITY next{};
            next.Group = proc.Group;
            next.Mask = static_cast<KAFFINITY>(1) << proc.Number;
            pinned_ = SetThreadGroupAffinity(GetCurrentThread(), &next, &previous_) != FALSE;
        }
    }
    ~ScopedCalCpuPin() noexcept {
        if (pinned_) SetThreadGroupAffinity(GetCurrentThread(), &previous_, nullptr);
    }
    ScopedCalCpuPin(const ScopedCalCpuPin&) = delete;
    ScopedCalCpuPin& operator=(const ScopedCalCpuPin&) = delete;
};
} // namespace

void TSCCal::Calibrate() {
    ScopedCalCpuPin pin;
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    const int64_t min_qpc_span = freq.QuadPart > 0 ? (freq.QuadPart / 2000) : 0; // ~0.5 ms

    struct Sample { uint64_t t; int64_t q; };
    auto sample = []() noexcept -> Sample {
        _mm_lfence();
        const uint64_t t = __rdtsc();
        LARGE_INTEGER li{};
        QueryPerformanceCounter(&li);
        _mm_lfence();
        return Sample{t, li.QuadPart};
    };
    const auto first = sample();
    auto last = first;
    // Target 0.5 ms even on fast QPC implementations. Bound the sample
    // count independently in case the clock stops advancing.
    for (int i = 1; i < 65536; ++i) {
        last = sample();
        if (min_qpc_span <= 0 || last.q - first.q >= min_qpc_span)
            break;
    }

    const int64_t qpc_delta = last.q - first.q;
    const uint64_t tsc_delta = last.t - first.t;
    if (min_qpc_span > 0 && qpc_delta >= min_qpc_span && last.t > first.t) {
        const double ratio = static_cast<double>(tsc_delta) / static_cast<double>(qpc_delta);
        if (std::isfinite(ratio) && ratio > 0.0) {
            tsc_per_qpc = ratio;
            tsc0 = first.t;
            qpc0 = first.q;
            return;
        }
    }
    tsc_per_qpc = 0.0;
    tsc0 = first.t;
    qpc0 = first.q;
}

uint64_t TSCCal::QPCToTSC(int64_t qpc) const {
    if (!std::isfinite(tsc_per_qpc) || tsc_per_qpc <= 0.0 || qpc <= qpc0)
        return tsc0;
    const uint64_t ticks = static_cast<uint64_t>(qpc) - static_cast<uint64_t>(qpc0);
    const double delta = static_cast<double>(ticks) * tsc_per_qpc;
    if (!std::isfinite(delta) || delta >= 0x1p64)
        return tsc0;
    const auto cycles = static_cast<uint64_t>(delta);
    return cycles > UINT64_MAX - tsc0 ? tsc0 : tsc0 + cycles;
}
