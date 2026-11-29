#pragma once

#include <atomic>
#include <cstdint>

// Hardware spin tiers detected at startup via CPUID.
// TPAUSE: CPUID.7.0.ECX bit 5 (Intel 12th gen+ / WAITPKG)
// MWAITX: CPUID.80000001.ECX bit 29 (AMD Zen+)
// Fallback: RDTSC spin (universal)

enum class SpinMethod { TPAUSE, MWAITX, RDTSC };

void DetectSpinMethod();
SpinMethod GetSpinMethod();

// QPC-based spin with TSC acceleration and QPC bailout.
// Dispatches to TPAUSE/MWAITX/RDTSC based on detected method.
void HWSpin(int64_t target_qpc);

// Like HWSpin, but exits early as soon as *wake_seq differs from expected_seq.
// On MWAITX CPUs, monitors wake_seq's cache line directly (caller should align
// wake_seq to 64 bytes) so producers wake the core from C1 in hardware.
void HWSpinUntilOr(int64_t target_qpc, const std::atomic<uint64_t>* wake_seq, uint64_t expected_seq);

// Name string for logging
const char* GetSpinMethodName();
