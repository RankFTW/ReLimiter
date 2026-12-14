#pragma once

#include "fg_state_policy.h"
#include <atomic>
#include <cstdint>

// One resolved FG state per frame:
// the raw divisor the scheduler resolved for its newest frame (1 without
// FG). The OSD and frame splitting read it instead of recomputing. Written
// by the scheduler owner; any thread reads.
inline std::atomic<int> g_resolved_fg_divisor{1};

// FG divisor computation with smooth transition.
// ComputeFGDivisorRaw: returns the effective FG multiplier (1 when inactive,
// 2+ when FG is confirmed active), and optionally derives FgOffCapState from
// the exact same atomic snapshot so divisor and cap decisions cannot diverge.
// ComputeFGDivisor: applies SmoothTransition (linear ramp over 50ms wall-clock).

#ifdef _WIN64
int ComputeFGDivisorRaw(
    bool* out_smooth_motion = nullptr,
    FgOffCapState* out_off_cap_state = nullptr);
double ComputeFGDivisor();
#else
inline int ComputeFGDivisorRaw(
    bool* out_smooth_motion = nullptr,
    FgOffCapState* out_off_cap_state = nullptr) {
    if (out_smooth_motion) *out_smooth_motion = false;
    if (out_off_cap_state) *out_off_cap_state = FgOffCapState::Unknown;
    return 1;
}
inline double ComputeFGDivisor() { return 1.0; }
#endif
