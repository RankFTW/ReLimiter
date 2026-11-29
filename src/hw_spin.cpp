#include "hw_spin.h"
#include "tsc_cal.h"
#include "wake_guard.h"
#include "runtime_lifecycle.h"
#include <Windows.h>
#include <intrin.h>
#include <immintrin.h>
#include <algorithm>
#include <cmath>

static SpinMethod g_spin_method = SpinMethod::RDTSC;

// Dedicated cache line for MWAITX monitor address so unrelated writes never cause spurious wakes.
alignas(64) static volatile uint8_t g_dummy = 0;

void DetectSpinMethod() {
    int cpuInfo[4] = {};

    // Check TPAUSE: CPUID.7.0.ECX bit 5
    __cpuidex(cpuInfo, 7, 0);
    if (cpuInfo[2] & (1 << 5)) {
        g_spin_method = SpinMethod::TPAUSE;
        return;
    }

    // Check MWAITX: CPUID.80000001.ECX bit 29
    __cpuid(cpuInfo, 0x80000001);
    if (cpuInfo[2] & (1 << 29)) {
        g_spin_method = SpinMethod::MWAITX;
        return;
    }

    g_spin_method = SpinMethod::RDTSC;
}

SpinMethod GetSpinMethod() { return g_spin_method; }

const char* GetSpinMethodName() {
    switch (g_spin_method) {
    case SpinMethod::TPAUSE: return "TPAUSE";
    case SpinMethod::MWAITX: return "MWAITX";
    case SpinMethod::RDTSC:  return "RDTSC";
    }
    return "unknown";
}

// QPC is the authoritative clock. TSC is used only as a fast inner-loop
// hint between QPC checks. Every N iterations we verify against QPC to
// prevent TSC calibration drift from causing unbounded spins.
//
// The old implementation used TSC as the sole termination condition,
// which caused multi-second stalls when tsc_per_qpc drifted 17% from
// the startup calibration (AMD Zen boost-state dependent).

void HWSpinUntilOr(int64_t target_qpc, const std::atomic<uint64_t>* wake_seq, uint64_t expected_seq) {
    if (RuntimeLifecycle_IsStopping()) return;
    const auto woken = [&]() noexcept {
        return wake_seq && wake_seq->load(std::memory_order_acquire) != expected_seq;
    };
    if (woken()) return;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (now.QuadPart >= target_qpc) return;
    const int64_t qpc_freq = GetQPCFrequency();
    if (qpc_freq <= 0) return;
    const int64_t target_delta_qpc = target_qpc - now.QuadPart;
    const int64_t max_spin_qpc = qpc_freq / 2; // 500 ms hard ceiling
    if (target_delta_qpc <= 0 || target_delta_qpc > max_spin_qpc) return;
    if (!std::isfinite(g_tsc_cal.tsc_per_qpc) ||
        g_tsc_cal.tsc_per_qpc <= 0.0) {
        while (!RuntimeLifecycle_IsStopping() && !woken()) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= target_qpc) break;
            _mm_pause();
        }
        return;
    }

    const double tsc_per_qpc = g_tsc_cal.tsc_per_qpc;

    switch (g_spin_method) {
    case SpinMethod::TPAUSE:
        // TPAUSE: keep the core in C0.2 down to a 20 us tight-spin tail using a
        // 3/4 geometric approach so moderate TSC drift cannot overshoot and the
        // core is fully awake at C0 boost before the deadline's kernel Signal.
        {
            const int64_t tail_qpc = (std::max)(int64_t{1}, qpc_freq * 20 / 1'000'000);
            const int64_t max_nap_qpc = (std::max)(int64_t{1}, qpc_freq * (wake_seq ? 50 : 200) / 1'000'000);

            while (!RuntimeLifecycle_IsStopping() && !woken()) {
                QueryPerformanceCounter(&now);
                const int64_t rem_qpc = target_qpc - now.QuadPart;
                if (rem_qpc <= 0) break;

                if (rem_qpc > tail_qpc) {
                    const int64_t safe_nap_qpc = ((rem_qpc - tail_qpc) * 3) / 4;
                    const int64_t nap_qpc = (std::min)((std::max)(int64_t{1}, safe_nap_qpc), max_nap_qpc);
                    const uint64_t nap_tsc = static_cast<uint64_t>(static_cast<double>(nap_qpc) * tsc_per_qpc);
                    if (nap_tsc >= 500) {
                        _tpause(0, __rdtsc() + nap_tsc);
                        continue;
                    }
                }
                _mm_pause();
            }
        }
        break;

    case SpinMethod::MWAITX:
        // MWAITX as power-efficient QPC-gated spin. Geometric C1 naps (up to 80 us,
        // 3/4 of remaining headroom above the 20 us tail so 25% TSC drift cannot
        // overshoot and the core exits C1 well ahead of deadline Signal calls).
        // When wake_seq is provided, MONITORX watches its cache line directly so
        // any producer write wakes C1 in hardware immediately.
        {
            const int64_t tail_qpc = (std::max)(int64_t{1}, qpc_freq * 20 / 1'000'000);
            const int64_t max_nap_qpc = (std::max)(int64_t{1}, qpc_freq * 80 / 1'000'000);
            void* const monitor_addr = wake_seq
                ? const_cast<void*>(static_cast<const void*>(wake_seq))
                : const_cast<void*>(static_cast<const void*>(const_cast<uint8_t*>(&g_dummy)));

            while (!RuntimeLifecycle_IsStopping() && !woken()) {
                QueryPerformanceCounter(&now);
                const int64_t rem_qpc = target_qpc - now.QuadPart;
                if (rem_qpc <= 0) break;

                if (rem_qpc > tail_qpc) {
                    const int64_t safe_nap_qpc = ((rem_qpc - tail_qpc) * 3) / 4;
                    const int64_t nap_qpc = (std::min)((std::max)(int64_t{1}, safe_nap_qpc), max_nap_qpc);
                    uint64_t ticks = static_cast<uint64_t>(static_cast<double>(nap_qpc) * tsc_per_qpc);
                    if (ticks < 500) ticks = 500;
                    if (ticks > 500'000) ticks = 500'000;
                    _mm_monitorx(monitor_addr, 0, 0);
                    // Re-check after arming MONITORX so a concurrent store cannot be missed.
                    if (woken() || RuntimeLifecycle_IsStopping()) break;
                    _mm_mwaitx(2, 0, static_cast<uint32_t>(ticks));
                } else {
                    // Final approach — integer QPC tight spin to deadline (no FP conversion).
                    _mm_pause();
                }
            }
        }
        break;

    case SpinMethod::RDTSC:
        // RDTSC-gated QPC polling with a 20 us tight-spin tail so the coarse TSC gate
        // never overshoots the deadline.
        {
            const int64_t tail_qpc = (std::max)(int64_t{1}, qpc_freq * 20 / 1'000'000);
            const int64_t max_nap_qpc = (std::max)(int64_t{1}, qpc_freq * 80 / 1'000'000);

            while (!RuntimeLifecycle_IsStopping() && !woken()) {
                QueryPerformanceCounter(&now);
                const int64_t rem_qpc = target_qpc - now.QuadPart;
                if (rem_qpc <= 0) break;
                if (rem_qpc > tail_qpc) {
                    const int64_t safe_nap_qpc = ((rem_qpc - tail_qpc) * 3) / 4;
                    const int64_t nap_qpc = (std::min)((std::max)(int64_t{1}, safe_nap_qpc), max_nap_qpc);
                    uint64_t ticks = static_cast<uint64_t>(static_cast<double>(nap_qpc) * tsc_per_qpc);
                    if (ticks < 500) ticks = 500;
                    if (ticks > 500'000) ticks = 500'000;
                    const uint64_t tsc_gate = __rdtsc() + ticks;
                    while (__rdtsc() < tsc_gate && !woken())
                        _mm_pause();
                } else {
                    _mm_pause();
                }
            }
        }
        break;
    }
}

void HWSpin(int64_t target_qpc) {
    HWSpinUntilOr(target_qpc, nullptr, 0);
}
