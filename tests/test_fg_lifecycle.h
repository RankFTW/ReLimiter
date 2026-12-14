#pragma once

#include <Windows.h>
#include <cstdint>

// Shared test-harness entry points across the real production units compiled
// into test_fg_lifecycle (streamline_hooks.cpp, ngx_hooks.cpp, feedback.cpp,
// fg_divisor.cpp).

struct FakeFeedbackReport {
    uint64_t frame_id = 0;
    uint32_t gpu_frame_time_us = 8000;
    uint32_t ai_frame_time_us = 0;
    uint32_t sim_duration_us = 1000;
};

namespace fg_lifecycle_test {

// Shared fake environment toggles (owned by test_fg_lifecycle.cpp).
extern bool g_fake_fg_runtime_loaded;
extern bool g_fake_smooth_motion;
extern bool g_fake_discovery_dlssg;
extern bool g_fake_drs_available;
extern int g_fake_drs_mfg_mode;
extern int g_fake_drs_mfg_factor;
extern uint32_t g_fake_nvapi_epoch;

// NGX production unit helpers (test_fg_lifecycle_ngx.cpp).
void Ngx_InstallFakeOriginals();
void Ngx_SetBehavior(unsigned int result, void* handle_value, bool throw_seh);
void Ngx_EnableBlockingGate();
void Ngx_WaitUntilEnteredOriginal();
void Ngx_ReleaseBlockingGate();
unsigned int Ngx_CallD3D12Create(unsigned int feature, void** out_handle);
unsigned int Ngx_CallD3D11Create(unsigned int feature, void** out_handle);

// Feedback production unit helpers (test_fg_lifecycle_feedback.cpp).
void Feedback_InstallFakeGetLatency();
void Feedback_SetRing(const FakeFeedbackReport* reports, size_t count);
void Feedback_ClearRing();
uint64_t Feedback_PollCount();
void Feedback_ResetPollCount();
uint64_t Feedback_CurrentAiResetGen();
void Feedback_SimulateDelayedAiSampleStore(
    uint64_t stale_reset_gen,
    uint32_t producer_epoch,
    uint64_t frame_id,
    double ai_us);
void Feedback_SetResetInsideGetLatency(bool enable);
size_t Feedback_DrainAdaptationSamples();

} // namespace fg_lifecycle_test
