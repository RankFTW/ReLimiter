// Production-backed x64 FG lifecycle integration tests.
// Compiles the real streamline_hooks.cpp, ngx_hooks.cpp, feedback.cpp, and
// fg_divisor.cpp together with deterministic fake driver/hook boundaries.
#include "../src/streamline_hooks.cpp"
#include "fg_divisor.h"
#include "fg_divisor_policy.h"
#include "frame_timeline.h"
#include "nvapi_hooks.h"
#include "pacing_telemetry.h"
#include "reflex_clock_map.h"
#include "test_fg_lifecycle.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::abort(); } } while (0)

// ── Shared fake globals & minimal stubs for unlinked subsystems ──
Config g_config;

namespace fg_lifecycle_test {
bool g_fake_fg_runtime_loaded = false;
bool g_fake_smooth_motion = false;
bool g_fake_discovery_dlssg = false;
bool g_fake_drs_available = false;
int g_fake_drs_mfg_mode = 0;
int g_fake_drs_mfg_factor = 0;
uint32_t g_fake_nvapi_epoch = 1;
} // namespace fg_lifecycle_test

static int s_fake_device_dummy = 0;
static std::atomic<uint32_t> s_controller_gen{1};
static std::atomic<bool> s_reset_handoff_entered{false};
static bool s_on_fg_state_change_flushes = false;

void Log_Write(LogLevel, const char*, ...) {}
bool Log_IsEnabled(LogLevel) noexcept { return false; }

bool RuntimeLifecycle_EnterCallback() noexcept { return false; }
void RuntimeLifecycle_LeaveCallback() noexcept {}
bool RuntimeLifecycle_IsStopping() noexcept { return false; }
RuntimeCallbackGuard::RuntimeCallbackGuard() noexcept : stopping_(false), slot_(nullptr) {}
RuntimeCallbackGuard::~RuntimeCallbackGuard() = default;

HookInstallGuard::HookInstallGuard() noexcept : admitted_(true) {}
HookInstallGuard::~HookInstallGuard() = default;
HookBatch::HookBatch(HookBatchSite site) noexcept : site_(site), admitted_(true) {}
HookBatch::~HookBatch() = default;
MH_STATUS HookBatch::Apply() noexcept { return MH_OK; }
bool Hooks_PinTargetModule(void*) noexcept {
    fg_lifecycle_test::Ngx_RecordPinTargetCall();
    return true;
}
MH_STATUS InstallHookPublished(void*, void*, void*, HookOriginalPublisher) { return MH_OK; }
MH_STATUS Hooks_FlushBatch() noexcept { return MH_OK; }
bool Hooks_TargetEnabled(void*) noexcept { return true; }
MH_STATUS Hooks_CreateHook(void* target, void* detour, void** trampoline) noexcept {
    return static_cast<MH_STATUS>(fg_lifecycle_test::Ngx_StubCreateHook(target, detour, trampoline));
}
MH_STATUS Hooks_EnableOrQueue(void*) noexcept { return MH_OK; }
MH_STATUS Hooks_DisableHook(void*) noexcept { return MH_OK; }
MH_STATUS Hooks_RemoveHook(void* target) noexcept {
    return static_cast<MH_STATUS>(fg_lifecycle_test::Ngx_StubRemoveHook(target));
}
void Hooks_ForgetTarget(void*) noexcept {}
bool Hooks_MinHookUnusable() noexcept { return false; }

void LoadLibraryHooks_RequestInstall() noexcept {}
bool ModulePresence_FrameGenerationRuntime() noexcept { return fg_lifecycle_test::g_fake_fg_runtime_loaded; }
bool ModulePresence_SmoothMotion() noexcept { return fg_lifecycle_test::g_fake_smooth_motion; }
StreamlineResolvedFeatures StreamlineDiscovery_Resolve(HMODULE, StreamlineFeatureResolver) noexcept { return {}; }
bool StreamlineDiscovery_HasDlssG() noexcept { return fg_lifecycle_test::g_fake_discovery_dlssg; }
static std::atomic<uint32_t> s_fg_multiplier_changed_invalidations{0};
void StreamlineHandoff_Invalidate(const char* reason, uint64_t) noexcept {
    if (!reason) return;
    if (std::strcmp(reason, "streamline_lifetime_reset") == 0) {
        s_reset_handoff_entered.store(true, std::memory_order_release);
    } else if (std::strcmp(reason, "fg_multiplier_changed") == 0) {
        s_fg_multiplier_changed_invalidations.fetch_add(1, std::memory_order_relaxed);
    }
}
void StreamlineQueue_BlockFeature() noexcept {}
void OnFGStateChange() {
    if (s_on_fg_state_change_flushes) {
        ResetFeedbackAccumulators();
    }
}
ActiveAPI SwapMgr_GetActiveAPI() { return ActiveAPI::DX12; }
HWND SwapMgr_GetHWND() { return nullptr; }

DLSSPresets DLSSPresets_Get() {
    DLSSPresets p{};
    p.available = fg_lifecycle_test::g_fake_drs_available;
    p.mfg_mode_override = fg_lifecycle_test::g_fake_drs_mfg_mode;
    p.mfg_generation_factor = fg_lifecycle_test::g_fake_drs_mfg_factor;
    return p;
}

int64_t GetQPCFrequency() {
    static const int64_t freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    return freq;
}
double qpc_to_us(int64_t delta) {
    const int64_t freq = GetQPCFrequency();
    return freq > 0 ? static_cast<double>(delta) * 1'000'000.0 / static_cast<double>(freq) : 0.0;
}

uint32_t FrameTimeline_CurrentProducerEpoch(FrameIdentityDomain domain) noexcept {
    return domain == FrameIdentityDomain::NvApiFrame ? fg_lifecycle_test::g_fake_nvapi_epoch : 1;
}
uint32_t FrameTimeline_CurrentControllerGeneration() noexcept {
    return s_controller_gen.load(std::memory_order_acquire);
}

NvAPIFeedbackDevice NvAPI_AcquireFeedbackDevice() noexcept {
    NvAPIFeedbackDevice d{};
    d.device = reinterpret_cast<IUnknown*>(&s_fake_device_dummy);
    d.producer_epoch = fg_lifecycle_test::g_fake_nvapi_epoch;
    return d;
}
bool NvAPI_IsFeedbackDeviceCurrent(const NvAPIFeedbackDevice& d) noexcept {
    return d.device == reinterpret_cast<IUnknown*>(&s_fake_device_dummy) &&
        d.producer_epoch == fg_lifecycle_test::g_fake_nvapi_epoch;
}
void NvAPI_ReleaseFeedbackDevice(IUnknown*) noexcept {}
void NvAPI_ClearFeedbackDevice(const NvAPIFeedbackDevice&) noexcept {}

void PacingTelemetry_PushReflex(const PacingReflexRecord&) noexcept {}

namespace {

struct FakeViewport {
    uint8_t base[32] = {};
    uint32_t id = 1;
};
struct FakeOptions {
    uint8_t base[32] = {};
    uint32_t mode = 0;
    int num_frames = 0;
};

static sl_Result __cdecl FakeSetOptionsOrig(const void*, const void*) { return sl_eOk; }

void ResetAllTestState() {
    g_config = {};
    fg_lifecycle_test::g_fake_fg_runtime_loaded = false;
    fg_lifecycle_test::g_fake_smooth_motion = false;
    fg_lifecycle_test::g_fake_discovery_dlssg = false;
    fg_lifecycle_test::g_fake_drs_available = false;
    fg_lifecycle_test::g_fake_drs_mfg_mode = 0;
    fg_lifecycle_test::g_fake_drs_mfg_factor = 0;
    fg_lifecycle_test::g_fake_nvapi_epoch = 1;
    s_on_fg_state_change_flushes = false;
    s_reset_handoff_entered.store(false, std::memory_order_release);
    s_fg_multiplier_changed_invalidations.store(0, std::memory_order_relaxed);
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    g_test_publish_locked_pause_hook = nullptr;
#endif
    s_orig_SetOptions.store(&FakeSetOptionsOrig, std::memory_order_release);
    s_orig_GetState.store(nullptr, std::memory_order_release);
    fg_lifecycle_test::Ngx_InstallFakeOriginals();
    fg_lifecycle_test::Feedback_InstallFakeGetLatency();
    fg_lifecycle_test::Feedback_ClearRing();
    fg_lifecycle_test::Feedback_ResetPollCount();
    fg_lifecycle_test::Feedback_SetResetInsideGetLatency(false);
    Streamline_ResetLifetime();
    ResetFeedbackProducerLifecycle();
    ApplyFeedbackResetRequests();
    fg_lifecycle_test::Feedback_DrainAdaptationSamples();
}

void CheckDivisorAndCap(int expected_divisor, FgOffCapState expected_cap) {
    FgOffCapState cap{};
    const int divisor = ComputeFGDivisorRaw(nullptr, &cap);
    if (divisor != expected_divisor || cap != expected_cap) {
        std::fprintf(stderr, "Expected %dx %s, got %dx %s (compat=%d, inferred=%d)\n",
                     expected_divisor, FgOffCapState_Text(expected_cap), divisor, FgOffCapState_Text(cap),
                     g_config.streamline_compat ? 1 : 0, s_legacy_presenting.load() ? 1 : 0);
        std::abort();
    }
    CHECK(FrameGeneration_ShouldApplyOffCap(60, cap) == (expected_cap == FgOffCapState::Off));
}

// 1. NGX CreateFeature(11) failure/null/SEH rejection and multi-threaded teardown race.
void TestNgxCreationAndTeardownRace() {
    ResetAllTestState();
    int dummy_handle = 1;
    void* out = nullptr;

    // Failed return code does not mark FG created or start cooldown.
    fg_lifecycle_test::Ngx_SetBehavior(0xBAD00001u, &dummy_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 0xBAD00001u);
    CHECK(!NGXHooks_IsFGCreated() && !NGXHooks_InFGCreateCooldown());

    // Success with null handle does not mark FG created.
    fg_lifecycle_test::Ngx_SetBehavior(1u, nullptr, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D11Create(11, &out) == 1u);
    CHECK(!NGXHooks_IsFGCreated() && !NGXHooks_InFGCreateCooldown());

    // Exception inside CreateFeature does not mark FG created.
    fg_lifecycle_test::Ngx_SetBehavior(1u, &dummy_handle, true);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 0xBAD00000u);
    CHECK(!NGXHooks_IsFGCreated() && !NGXHooks_InFGCreateCooldown());

    // Blocking CreateFeature(11) overlapping full teardown must NOT contaminate the new lifetime.
    fg_lifecycle_test::Ngx_SetBehavior(1u, &dummy_handle, false);
    fg_lifecycle_test::Ngx_EnableBlockingGate();
    std::thread create_thread([&] {
        void* thread_handle = nullptr;
        const unsigned int res = fg_lifecycle_test::Ngx_CallD3D12Create(11, &thread_handle);
        CHECK(res == 1u && thread_handle == &dummy_handle);
    });
    fg_lifecycle_test::Ngx_WaitUntilEnteredOriginal();
    Streamline_ResetLifetime(); // calls NGXHooks_ClearFGCreated() while CreateFeature is blocked
    fg_lifecycle_test::Ngx_ReleaseBlockingGate();
    create_thread.join();
    CHECK(!NGXHooks_IsFGCreated() && !NGXHooks_InFGCreateCooldown());

    // A fresh CreateFeature(11) in the new lifetime succeeds and clears cleanly on teardown.
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 1u && out == &dummy_handle);
    CHECK(NGXHooks_IsFGCreated() && NGXHooks_InFGCreateCooldown());
    Streamline_ResetLifetime();
    CHECK(!NGXHooks_IsFGCreated() && !NGXHooks_InFGCreateCooldown());
}

// 2. AI-only FG-Off cap recovery, one-poll invariant, and lost vs fresh-zero AI evidence
//    in both VRR (vrr=true) and Fixed-refresh (vrr=false) modes with reports supplied only on poll.
void TestAiOnlyFgOffRecoveryAndLostEvidence(bool vrr) {
    ResetAllTestState();
    // Non-Streamline game with no recognized FG DLL name.
    CHECK(!IsFGDllLoaded());

    uint64_t next_fid = 1;
    const auto run_scheduler_frame = [&](int fg_off_cap, const FakeFeedbackReport* next_ring, size_t ring_count) {
        if (next_ring) fg_lifecycle_test::Feedback_SetRing(next_ring, ring_count);
        else fg_lifecycle_test::Feedback_ClearRing();

        const uint64_t polls_before = fg_lifecycle_test::Feedback_PollCount();
        uint64_t fg_lifetime = Streamline_CurrentLifetimeGeneration();
        bool fg_sm = false;
        FgOffCapState state = FgOffCapState::Unknown;
        int fg_div = ComputeFGDivisorRaw(&fg_sm, &state);
        const bool fg_loaded = IsFGDllLoaded();
        const bool ever = FrameGeneration_EverPresentingInLifetime();
        const bool pre_poll = FrameGeneration_ShouldPrePollReflex(fg_loaded, ever, fg_div, vrr);
        if (pre_poll) {
            PollReflexLatencyReport(16666.7);
            fg_lifetime = Streamline_CurrentLifetimeGeneration();
            fg_div = ComputeFGDivisorRaw(&fg_sm, &state);
        }
        FrameGeneration_NotePresentingDivisor(fg_lifetime, fg_div, fg_sm);
        const bool capped = FrameGeneration_ShouldApplyOffCap(fg_off_cap, state);
        const uint64_t fid = next_fid++;
        if (!vrr && !capped && !pre_poll) {
            // Fixed-refresh normal path polls before RunPlanned (scheduler.cpp:2083).
            PollReflexLatencyReport(16666.7);
        }
        PublishReflexOwnedSleep(fid, fg_lifecycle_test::g_fake_nvapi_epoch, PacingSourceMarker::SimulationStart, 0.0);
        if (vrr && !capped && !pre_poll) {
            // VRR normal path polls after RunPlanned (scheduler.cpp:2159).
            PollReflexLatencyReport(16666.7);
        }
        const uint64_t polls_delta = fg_lifecycle_test::Feedback_PollCount() - polls_before;
        // Exact one-poll-per-frame invariant whenever FG is active or tracked in this lifetime.
        CHECK(polls_delta == 1);
        return std::pair<FgOffCapState, bool>{state, capped};
    };

    // Frame 1: bootstrap release (no report yet) -> Unknown, uncapped.
    auto r = run_scheduler_frame(60, nullptr, 0);
    CHECK(r.first == FgOffCapState::Unknown && !r.second);
    // Frame 2: completed report for frame 1 with positive AI (3200 us) arrives on poll.
    FakeFeedbackReport rep_pos{1, 8000, 3200};
    r = run_scheduler_frame(60, &rep_pos, 1);
    // Frame 3: sees 2x, latches ever_presenting -> Presenting, not capped.
    r = run_scheduler_frame(60, nullptr, 0);
    CHECK(r.first == FgOffCapState::Presenting && !r.second);
    CHECK(FrameGeneration_EverPresentingInLifetime());

    // Frame 4: completed zero-AI menu report for frame 3 arrives on poll.
    FakeFeedbackReport rep_zero{3, 8000, 0};
    r = run_scheduler_frame(60, &rep_zero, 1);
    // Frame 5: divisor drops to 1 with FreshZero -> FgOffCap activates!
    // Pre-poll runs even though IsFGDllLoaded() is false.
    const uint64_t polls_before_cap = fg_lifecycle_test::Feedback_PollCount();
    r = run_scheduler_frame(60, nullptr, 0);
    CHECK(r.first == FgOffCapState::Off && r.second);
    CHECK(fg_lifecycle_test::Feedback_PollCount() == polls_before_cap + 1);

    // Frame 6: gameplay resumes! Positive AI report for frame 5 arrives ONLY on poll.
    // Because pre-poll ran, FG-Off cap MUST exit immediately on this very frame!
    FakeFeedbackReport rep_resume{5, 8000, 2900};
    r = run_scheduler_frame(60, &rep_resume, 1);
    CHECK(r.first == FgOffCapState::Presenting && !r.second);

    // Lost telemetry (256 frames without a new driver report): AI evidence expires to
    // Unavailable rather than FreshZero, so the session must NOT lock into FgOffCap.
    for (int i = 0; i < 260; ++i) {
        r = run_scheduler_frame(60, nullptr, 0);
    }
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CHECK(r.first == FgOffCapState::Unknown && !r.second);
    // Pre-poll still runs at 1x with ever_presenting so positive AI recovers immediately.
    FakeFeedbackReport rep_back{next_fid - 1, 8000, 3100};
    r = run_scheduler_frame(60, &rep_back, 1);
    CHECK(r.first == FgOffCapState::Presenting && !r.second);
}

// 2b. DMFG cold passthrough publishes zero-sleep NvAPI releases so AI-only history bootstraps.
void TestDmfgColdPassthroughAiBootstrap() {
    ResetAllTestState();
    g_config.dynamic_mfg_passthrough = true;
    CHECK(IsDmfgActive());
    const uint32_t epoch = fg_lifecycle_test::g_fake_nvapi_epoch;

    // Frame 1: cold DMFG passthrough publishes release with 0.0 owned sleep.
    PollReflexLatencyReport(16666.7);
    PublishReflexOwnedSleep(1, epoch, PacingSourceMarker::SimulationStart, 0.0);
    CHECK(!FrameGeneration_EverPresentingInLifetime());

    // Frame 2: driver report for frame 1 reports positive AI -> divisor becomes 2x and latches history.
    FakeFeedbackReport dmfg_pos{1, 8000, 2600};
    fg_lifecycle_test::Feedback_SetRing(&dmfg_pos, 1);
    PollReflexLatencyReport(16666.7);
    const uint64_t lt = Streamline_CurrentLifetimeGeneration();
    bool sm = false;
    const int div = ComputeFGDivisorRaw(&sm);
    CHECK(div == 2 && !sm);
    FrameGeneration_NotePresentingDivisor(lt, div, sm);
    CHECK(FrameGeneration_EverPresentingInLifetime());
    PublishReflexOwnedSleep(2, epoch, PacingSourceMarker::SimulationStart, 0.0);

    // Frame 3: menu zero-AI report for frame 2 -> DmfgFgOffCap activates cleanly.
    FakeFeedbackReport dmfg_zero{2, 8000, 0};
    fg_lifecycle_test::Feedback_SetRing(&dmfg_zero, 1);
    PollReflexLatencyReport(16666.7);
    CheckDivisorAndCap(1, FgOffCapState::Off);
}

// 3. Full swapchain teardown on SAME NvAPI device rejects delayed old AI reports,
//    plus pause-across-teardown and single-capture Smooth Motion races.
void TestTeardownIsolationAndSmoothMotionCapture() {
    ResetAllTestState();
    const uint32_t same_epoch = fg_lifecycle_test::g_fake_nvapi_epoch;

    // Swapchain 1 releases frames 10..12 and observes positive AI on frame 10.
    PublishReflexOwnedSleep(10, same_epoch, PacingSourceMarker::SimulationStart, 0.0);
    PublishReflexOwnedSleep(11, same_epoch, PacingSourceMarker::SimulationStart, 0.0);
    PublishReflexOwnedSleep(12, same_epoch, PacingSourceMarker::SimulationStart, 0.0);
    FakeFeedbackReport old_pos{10, 8000, 3500};
    fg_lifecycle_test::Feedback_SetRing(&old_pos, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);

    // Sample lifetime & 2x BEFORE teardown (simulating a paused marker thread).
    const uint64_t paused_lifetime = Streamline_CurrentLifetimeGeneration();
    bool paused_sm = false;
    const int paused_div = ComputeFGDivisorRaw(&paused_sm);
    CHECK(paused_div == 2 && !paused_sm);

    // Full swapchain teardown on SAME device (producer_epoch unchanged!).
    Streamline_ResetLifetime();
    s_controller_gen.fetch_add(1, std::memory_order_acq_rel);
    ResetFeedbackAccumulators();
    ApplyFeedbackResetRequests();

    // Immediately after teardown (before polling), old 2x AI must be gone!
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CHECK(!GetCurrentReflexAiSample().positive_seen);
    CHECK(ComputeFGDivisorRaw() == 1);
    CHECK(!FrameGeneration_EverPresentingInLifetime());

    // Paused marker thread resumes and attempts to commit its stale 2x sample.
    FrameGeneration_NotePresentingDivisor(paused_lifetime, paused_div, paused_sm);
    CHECK(!FrameGeneration_EverPresentingInLifetime());

    // Delayed driver reports from Swapchain 1 (frames 11 and 12 with positive AI) arrive
    // in Swapchain 2 on the SAME producer epoch -> MUST BE REJECTED by floor + reset!
    FakeFeedbackReport delayed_old[2] = {{11, 8000, 3500}, {12, 8000, 3500}};
    fg_lifecycle_test::Feedback_SetRing(delayed_old, 2);
    PublishReflexOwnedSleep(13, same_epoch, PacingSourceMarker::SimulationStart, 0.0);
    PollReflexLatencyReport(16666.7);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CHECK(ComputeFGDivisorRaw() == 1);
    CHECK(!FrameGeneration_EverPresentingInLifetime());

    // Swapchain 2 frame 13 completes with zero AI -> accepted as FreshZero, but
    // Swapchain 2 never presented, so state stays Unknown (ordinary pacing preserved).
    FakeFeedbackReport new_zero{13, 8000, 0};
    fg_lifecycle_test::Feedback_SetRing(&new_zero, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
    CheckDivisorAndCap(1, FgOffCapState::Unknown);

    // Single-capture Smooth Motion race: SM unloads between ComputeFGDivisorRaw and NotePresentingDivisor.
    fg_lifecycle_test::g_fake_smooth_motion = true;
    const uint64_t sm_lifetime = Streamline_CurrentLifetimeGeneration();
    bool captured_sm = false;
    const int sm_div = ComputeFGDivisorRaw(&captured_sm);
    CHECK(sm_div == 2 && captured_sm);
    fg_lifecycle_test::g_fake_smooth_motion = false; // concurrent unload!
    FrameGeneration_NotePresentingDivisor(sm_lifetime, sm_div, captured_sm);
    CHECK(!FrameGeneration_EverPresentingInLifetime());
}

// 4. Manual DMFG (dynamic_mfg_passthrough=true) preserves explicit startup SetOptions(Off).
void TestManualDmfgStartupOff() {
    ResetAllTestState();
    g_config.dynamic_mfg_passthrough = true;
    CHECK(IsDmfgActive());

    FakeViewport vp{};
    FakeOptions opts_off{};
    opts_off.mode = 0;
    opts_off.num_frames = 0;

    // Normal SetOptions detour.
    CHECK(Detour_SetOptions(&vp, &opts_off) == sl_eOk);
    CHECK(Streamline_HasModeData());
    CHECK(g_fg_mode.load(std::memory_order_acquire) == 0);
    CheckDivisorAndCap(1, FgOffCapState::Off);

    // Compat SetOptions detour after lifetime reset.
    Streamline_ResetLifetime();
    CHECK(!Streamline_HasModeData());
    CHECK(Detour_SetOptions_Compat(&vp, &opts_off) == sl_eOk);
    CHECK(Streamline_HasModeData());
    CHECK(g_fg_mode.load(std::memory_order_acquire) == 0);
    CheckDivisorAndCap(1, FgOffCapState::Off);
}

// 5. Compatibility mode: late NGX CreateFeature(11) success after 3-second window
//    re-arms deferred inference on Present without immediate presentation.
void TestCompatLateNgxInferenceRearm() {
    ResetAllTestState();
    g_config.streamline_compat = true;

    FakeViewport vp{};
    FakeOptions opts_on{};
    opts_on.mode = 1;
    opts_on.num_frames = 1;
    CHECK(Detour_SetOptions_Compat(&vp, &opts_on) == sl_eOk);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    CHECK(s_fg_inference_pending.load(std::memory_order_acquire));

    // Expire initial 3-second confirmation window with no passive evidence yet.
    const int64_t four_sec_ticks = GetQPCFrequency() * 4;
    s_fg_inference_start_qpc.fetch_sub(four_sec_ticks, std::memory_order_acq_rel);
    FrameGeneration_OnPresent();
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    CHECK(!s_fg_inference_pending.load(std::memory_order_acquire));
    CHECK(s_fg_inference_awaiting_evidence.load(std::memory_order_acquire));

    // Late valid NGX CreateFeature(11) succeeds -> Present re-arms deferred inference
    // WITHOUT enabling immediate presentation.
    int dummy_handle = 42;
    void* out = nullptr;
    fg_lifecycle_test::Ngx_SetBehavior(1u, &dummy_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 1u);
    CHECK(NGXHooks_IsFGCreated());

    FrameGeneration_OnPresent();
    CHECK(!g_fg_presenting.load(std::memory_order_acquire)); // immediate presentation stays disabled!
    CHECK(s_fg_inference_pending.load(std::memory_order_acquire));
    CHECK(!s_fg_inference_awaiting_evidence.load(std::memory_order_acquire));

    // After the re-armed confirmation window completes, Present promotes presenting.
    s_fg_inference_start_qpc.fetch_sub(four_sec_ticks, std::memory_order_acq_rel);
    FrameGeneration_OnPresent();
    CHECK(g_fg_presenting.load(std::memory_order_acquire));
    CHECK(ComputeFGDivisorRaw() == 2);
}

// Helper matching fg_review.cpp's poll + observe cycle.
void PublishAndPollFrame(uint64_t id, uint32_t gpu_us, uint32_t ai_us, bool* out_cadence = nullptr) {
    PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                            PacingSourceMarker::SimulationStart, 0.0);
    FakeFeedbackReport rep{id, gpu_us, ai_us};
    fg_lifecycle_test::Feedback_SetRing(&rep, 1);
    const bool cadence = PollReflexLatencyReport(16666.7);
    if (out_cadence) *out_cadence = cadence;
    const uint64_t lt = Streamline_CurrentLifetimeGeneration();
    bool sm = false;
    const int div = ComputeFGDivisorRaw(&sm);
    FrameGeneration_NotePresentingDivisor(lt, div, sm);
}

// 6. Case A: CPU-only partial report (zero GPU duration) must NOT emit FreshZero/Off,
//    and later GPU+AI completion of the SAME frame ID updates AI without duplicating adaptation.
void TestCaseA_CpuOnlyReportThenSameFrameGpuCompletion() {
    ResetAllTestState();
    bool cadence = false;

    // Frame 1: completed GPU + positive AI -> Positive, 2x, Presenting.
    PublishAndPollFrame(1, 8000, 3000, &cadence);
    CHECK(cadence);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 1);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
    CheckDivisorAndCap(2, FgOffCapState::Presenting);

    // Frame 2 partial CPU-only report (gpu_us=0, ai_us=0): adaptation ingests CPU demand once,
    // cadence is false, and AI evidence MUST NOT flip to FreshZero/Off.
    PublishAndPollFrame(2, 0, 0, &cadence);
    CHECK(!cadence);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 1);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
    CheckDivisorAndCap(2, FgOffCapState::Presenting);

    // Frame 2 completes on the SAME frame ID with 8000 us GPU + 3000 us AI ->
    // AI stays Positive (2x) and adaptation is NOT duplicated (0 new samples).
    FakeFeedbackReport completed_pos{2, 8000, 3000};
    fg_lifecycle_test::Feedback_SetRing(&completed_pos, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
    CheckDivisorAndCap(2, FgOffCapState::Presenting);

    // Frame 3 partial CPU-only report -> still Positive, then SAME frame ID completes
    // with 8000 us GPU + 0 us AI -> flips to FreshZero/Off without duplicating adaptation!
    PublishAndPollFrame(3, 0, 0, &cadence);
    CHECK(!cadence);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 1);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);

    FakeFeedbackReport completed_zero{3, 8000, 0};
    fg_lifecycle_test::Feedback_SetRing(&completed_zero, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
    CheckDivisorAndCap(1, FgOffCapState::Off);

    // Frame 4 resumes positive AI cleanly.
    PublishAndPollFrame(4, 8000, 3000, &cadence);
    CHECK(cadence);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 1);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
    CheckDivisorAndCap(2, FgOffCapState::Presenting);
}

// 7. Case B: Teardown generation ordering (both sides of the odd/even transition).
//    A marker sampling before, during (writer held / odd generation), or after
//    Streamline_ResetLifetime() can NEVER carry old 2x state into the new lifetime.
void TestCaseB_TeardownGenerationOrderingBothSides() {
    ResetAllTestState();
    Streamline_RecordReflexSyncStatement(2, false);
    Streamline_RecordReflexSyncStatement(2, false);
    FrameGeneration_OnPresent();
    CHECK(ComputeFGDivisorRaw() == 2);
    CHECK(FrameGeneration_EverPresentingInLifetime());

    // Side 1: hold options writer while another thread enters Streamline_ResetLifetime().
    const uint64_t w = BeginOptionsStateWrite();
    const uint64_t before = Streamline_CurrentLifetimeGeneration();
    CHECK(FgLifetime_IsActive(before));
    s_reset_handoff_entered.store(false, std::memory_order_release);
    s_fg_multiplier_changed_invalidations.store(0, std::memory_order_relaxed);
    std::thread reset([] { Streamline_ResetLifetime(); });
    // Deterministic handshake: wait until reset thread has entered Streamline_ResetLifetime()
    // and is blocking on BeginOptionsStateWrite() without any wall-clock sleep.
    while (!s_reset_handoff_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    // Generation MUST NOT advance to the new lifetime while the writer still holds old state!
    const uint64_t during_blocked_writer = Streamline_CurrentLifetimeGeneration();
    CHECK(during_blocked_writer == before);
    bool sm = false;
    // ComputeFGDivisorRaw uses non-blocking TryBeginOptionsStateWrite so calling it while
    // the options writer is held never deadlocks.
    const int raw_while_held = ComputeFGDivisorRaw(&sm);
    CHECK(raw_while_held == 2);
    FrameGeneration_NotePresentingDivisor(during_blocked_writer, raw_while_held, sm);
    // Odd in-progress generation tag must also be rejected unconditionally.
    FrameGeneration_NotePresentingDivisor(before + 1, 2, false);
    EndOptionsStateWrite(w);
    reset.join();

    // After reset: generation advanced by 2 (next even), payload and history are clean.
    const uint64_t after = Streamline_CurrentLifetimeGeneration();
    CHECK(after == before + 2 && FgLifetime_IsActive(after));
    CHECK(!FrameGeneration_EverPresentingInLifetime());
    CHECK(!Streamline_HasModeData());
    CheckDivisorAndCap(1, FgOffCapState::Unknown);

    // Side 2: sampling immediately after reset sees raw=1; first matched zero-AI in
    // the new lifetime stays Unknown (must NOT activate FG-Off cap).
    ResetFeedbackAccumulators();
    ApplyFeedbackResetRequests();
    PublishAndPollFrame(4, 8000, 0);
    CHECK(!FrameGeneration_EverPresentingInLifetime());
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
    CheckDivisorAndCap(1, FgOffCapState::Unknown);
}

// 8. Overlapping feedback.cpp commit across ResetReflexAiEvidence() AND delayed
//    owned pre-reset report arriving BEFORE owned-sleep slots are cleared.
void TestFeedbackOverlappingCommitAndPreClearDelayedReport() {
    ResetAllTestState();
    const uint32_t epoch = fg_lifecycle_test::g_fake_nvapi_epoch;

    // Part 1: owned delayed report BEFORE ApplyFeedbackResetRequests() clears slots.
    PublishReflexOwnedSleep(20, epoch, PacingSourceMarker::SimulationStart, 0.0);
    PublishReflexOwnedSleep(21, epoch, PacingSourceMarker::SimulationStart, 0.0);
    FakeFeedbackReport rep20{20, 8000, 3500};
    fg_lifecycle_test::Feedback_SetRing(&rep20, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);

    // Call ResetReflexAiEvidence() WITHOUT clearing s_reflex_owned_sleep (slot 21 stays live!).
    ResetReflexAiEvidence();
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);

    FakeFeedbackReport delayed21{21, 8000, 3500};
    fg_lifecycle_test::Feedback_SetRing(&delayed21, 1);
    PollReflexLatencyReport(16666.7);
    // Slot 21 matched, yet floor_fid=21 MUST reject delayed pre-reset frame 21!
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CHECK(ComputeFGDivisorRaw() == 1);

    // Post-reset frame 22 (> floor 21) is accepted normally.
    PublishReflexOwnedSleep(22, epoch, PacingSourceMarker::SimulationStart, 0.0);
    FakeFeedbackReport fresh22{22, 8000, 0};
    fg_lifecycle_test::Feedback_SetRing(&fresh22, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);

    // Part 2: paused matched poll resuming its seqlock sample write AFTER ResetReflexAiEvidence().
    PublishReflexOwnedSleep(30, epoch, PacingSourceMarker::SimulationStart, 0.0);
    const uint64_t stale_gen = fg_lifecycle_test::Feedback_CurrentAiResetGen();
    ResetReflexAiEvidence();
    CHECK(fg_lifecycle_test::Feedback_CurrentAiResetGen() == stale_gen + 2);
    // Simulate the paused poll writing its stale-generation sample after reset finished.
    fg_lifecycle_test::Feedback_SimulateDelayedAiSampleStore(stale_gen, epoch, 30, 3500.0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CHECK(ComputeFGDivisorRaw() == 1);

    // Part 3: real mid-poll ResetReflexAiEvidence() firing inside GetLatency().
    PublishReflexOwnedSleep(31, epoch, PacingSourceMarker::SimulationStart, 0.0);
    FakeFeedbackReport rep31{31, 8000, 3500};
    fg_lifecycle_test::Feedback_SetRing(&rep31, 1);
    fg_lifecycle_test::Feedback_SetResetInsideGetLatency(true);
    CHECK(!PollReflexLatencyReport(16666.7));
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CHECK(ComputeFGDivisorRaw() == 1);
}

// 9. Cases C & D: compat mode with SetOptions(On) and AI-only presentation:
//    - Case C: 257 report gaps (Unavailable AI) must resolve Unknown, NOT Off.
//    - Case D: positive AI after expired 3s window must NOT rearm/latch sticky
//      s_legacy_presenting, so later zero-AI pauses cleanly enter Off and resume 2x.
void TestCaseCD_CompatAiOnlyMissingReportsAndPause() {
    // Case C
    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    FakeViewport vp{};
    FakeOptions on{};
    on.mode = 1;
    on.num_frames = 1;
    CHECK(Detour_SetOptions_Compat(&vp, &on) == sl_eOk);
    ResetFeedbackAccumulators();
    ApplyFeedbackResetRequests();
    PublishAndPollFrame(1, 8000, 3000);
    CHECK(FrameGeneration_EverPresentingInLifetime());
    CheckDivisorAndCap(2, FgOffCapState::Presenting);

    fg_lifecycle_test::Feedback_ClearRing();
    for (uint64_t id = 2; id <= 258; ++id) {
        PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                PacingSourceMarker::SimulationStart, 0.0);
        PollReflexLatencyReport(16666.7);
    }
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CheckDivisorAndCap(1, FgOffCapState::Unknown);
    CHECK(Streamline_HasModeData());
    CHECK(FrameGeneration_EverPresentingInLifetime());

    // Case D
    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    CHECK(Detour_SetOptions_Compat(&vp, &on) == sl_eOk);
    ResetFeedbackAccumulators();
    ApplyFeedbackResetRequests();

    const int64_t four_sec_ticks = GetQPCFrequency() * 4;
    s_fg_inference_start_qpc.fetch_sub(four_sec_ticks, std::memory_order_acq_rel);
    FrameGeneration_OnPresent();
    CHECK(s_fg_inference_awaiting_evidence.load(std::memory_order_acquire));
    CHECK(!s_legacy_presenting.load(std::memory_order_acquire));

    // Positive Reflex AI arrives without NGX creation: drives 2x dynamically without
    // re-arming or promoting sticky s_legacy_presenting!
    PublishAndPollFrame(1, 8000, 3000);
    FrameGeneration_OnPresent();
    CHECK(!s_fg_inference_pending.load(std::memory_order_acquire));
    CHECK(!s_legacy_presenting.load(std::memory_order_acquire));
    CheckDivisorAndCap(2, FgOffCapState::Presenting);

    PublishAndPollFrame(2, 8000, 3000);
    FrameGeneration_OnPresent();
    CHECK(!s_legacy_presenting.load(std::memory_order_acquire));
    CHECK(ComputeFGDivisorRaw() == 2);

    // Pause / menu with completed zero-AI reports while mode stays On -> Off!
    ResetFeedbackAccumulators();
    ApplyFeedbackResetRequests();
    PublishAndPollFrame(3, 8000, 0);
    FrameGeneration_OnPresent();
    PublishAndPollFrame(4, 8000, 0);
    FrameGeneration_OnPresent();
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
    CheckDivisorAndCap(1, FgOffCapState::Off);

    // Resume gameplay -> positive AI returns immediately to 2x / Presenting!
    PublishAndPollFrame(5, 8000, 3000);
    FrameGeneration_OnPresent();
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
    CheckDivisorAndCap(2, FgOffCapState::Presenting);
}

// 10. Case E: Forza-like explicit Off, On 2x, explicit Off, On 2x, mode-preserving 1x and 2x.
void TestCaseE_ForzaLikeSequence() {
    ResetAllTestState();
    g_config.streamline_compat = false;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    FakeViewport vp{};
    FakeOptions off{};
    off.mode = 0;
    off.num_frames = 1;
    FakeOptions on{};
    on.mode = 1;
    on.num_frames = 1;

    const auto statement = [](uint32_t n) {
        Streamline_RecordReflexSyncStatement(n, false);
        Streamline_RecordReflexSyncStatement(n, false);
        FrameGeneration_OnPresent();
    };
    const auto verify = [](FgOffCapState expected) {
        CheckDivisorAndCap(expected == FgOffCapState::Presenting ? 2 : 1, expected);
        CHECK(!FrameGeneration_ShouldApplyOffCap(0, expected));
    };

    statement(1);
    verify(FgOffCapState::Unknown);
    CHECK(Detour_SetOptions(&vp, &off) == sl_eOk);
    verify(FgOffCapState::Off);
    CHECK(Detour_SetOptions(&vp, &on) == sl_eOk);
    statement(2);
    verify(FgOffCapState::Presenting);
    CHECK(Detour_SetOptions(&vp, &off) == sl_eOk);
    verify(FgOffCapState::Off);
    CHECK(Detour_SetOptions(&vp, &on) == sl_eOk);
    statement(2);
    verify(FgOffCapState::Presenting);
    statement(1);
    verify(FgOffCapState::Off);
    statement(2);
    verify(FgOffCapState::Presenting);
}

// 11. Fixed driver_limiter failure fallback single-poll invariant with real Reflex polling.
void TestFixedDriverLimiterFallbackSinglePoll() {
    ResetAllTestState();
    // No recognized FG DLL, AI-only history at raw 2x, Fixed refresh (vrr=false).
    CHECK(!IsFGDllLoaded());
    PublishAndPollFrame(1, 8000, 3000);
    CHECK(FrameGeneration_EverPresentingInLifetime());
    CHECK(ComputeFGDivisorRaw() == 2);

    const uint64_t polls_before = fg_lifecycle_test::Feedback_PollCount();
    const bool fg_loaded = IsFGDllLoaded();
    const bool ever = FrameGeneration_EverPresentingInLifetime();
    const bool fg_poll_candidate = fg_loaded || ever;
    const int fg_div = ComputeFGDivisorRaw();
    ReflexPollGuard reflex_poll;
    if (FrameGeneration_ShouldPrePollReflex(fg_loaded, ever, fg_div, /*vrr=*/false)) {
        reflex_poll.PollOnce([&] { PollReflexLatencyReport(16666.7); });
    }
    CHECK(!reflex_poll.polled); // raw=2 without DLL does not pre-poll on Fixed
    // Fixed branch polls before ApplyDriverLimiter.
    reflex_poll.PollOnce([&] { PollReflexLatencyReport(16666.7); });
    // ApplyDriverLimiter fails and falls back to run_test_passthrough -> must NOT poll again!
    if (fg_poll_candidate) {
        reflex_poll.PollOnce([&] { PollReflexLatencyReport(16666.7); });
    }
    CHECK(fg_lifecycle_test::Feedback_PollCount() - polls_before == 1);
}

// 12. Compat mode configured 4x, DRS-forced 4x, and 2x with live Reflex AI (and real
//     OnFGStateChange soft-flush): positive -> zero -> positive -> missing reports, plus
//     earlier NGX creation suspended by confirmed zero-AI pause.
void TestCompatLiveAiMultipliersAndRouteEligibility() {
    struct CaseSpec {
        int num_frames;
        bool drs;
        int drs_factor;
        bool earlier_ngx;
        int expected_mult;
    };
    const CaseSpec cases[] = {
        {3, false, 0, false, 4}, // configured 4x, no NGX
        {1, true,  3, false, 4}, // DRS-forced 4x, no NGX
        {1, false, 0, false, 2}, // configured 2x, no NGX
        {1, false, 0, true,  2}, // earlier NGX creation + live AI pause
    };

    for (const CaseSpec& c : cases) {
        ResetAllTestState();
        // Exercise real soft-flush behavior (OnFGStateChange -> ResetFeedbackAccumulators)
        // to prove AI-driven state transitions never invalidate their own AI evidence.
        s_on_fg_state_change_flushes = true;
        g_config.streamline_compat = true;
        fg_lifecycle_test::g_fake_discovery_dlssg = true;
        if (c.drs) {
            fg_lifecycle_test::g_fake_drs_available = true;
            fg_lifecycle_test::g_fake_drs_mfg_mode = 2;
            fg_lifecycle_test::g_fake_drs_mfg_factor = c.drs_factor;
        }
        int dummy_handle = 42;
        void* out = nullptr;
        if (c.earlier_ngx) {
            fg_lifecycle_test::Ngx_SetBehavior(1u, &dummy_handle, false);
            CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 1u);
            CHECK(NGXHooks_IsFGCreated());
        }

        FakeViewport vp{};
        FakeOptions on{};
        on.mode = 1;
        on.num_frames = c.num_frames;
        CHECK(Detour_SetOptions_Compat(&vp, &on) == sl_eOk);
        ResetFeedbackAccumulators();
        ApplyFeedbackResetRequests();

        // Live positive AI before the 3s window expires -> presenting=true, full multiplier, route eligible.
        PublishAndPollFrame(1, 8000, 3000);
        CHECK(g_fg_presenting.load(std::memory_order_acquire));
        CHECK(Streamline_RouteRejection() == FgRouteRejection::None);
        CheckDivisorAndCap(c.expected_mult, FgOffCapState::Presenting);

        // Expire 3s confirmation window and keep positive AI -> full multiplier and route remain intact.
        const int64_t four_sec_ticks = GetQPCFrequency() * 4;
        s_fg_inference_start_qpc.fetch_sub(four_sec_ticks, std::memory_order_acq_rel);
        FrameGeneration_OnPresent();
        PublishAndPollFrame(2, 8000, 3000);
        CHECK(s_legacy_presenting.load(std::memory_order_acquire) == c.earlier_ngx);
        CHECK(g_fg_presenting.load(std::memory_order_acquire));
        CHECK(Streamline_RouteRejection() == FgRouteRejection::None);
        CHECK(ComputeFGDivisorRaw() == c.expected_mult);

        // Menu pause: completed FreshZero AI drops to 1x / Off (even when earlier NGX promoted legacy!).
        PublishAndPollFrame(3, 8000, 0);
        FrameGeneration_OnPresent();
        PublishAndPollFrame(4, 8000, 0);
        FrameGeneration_OnPresent();
        CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
        CHECK(!g_fg_presenting.load(std::memory_order_acquire));
        CheckDivisorAndCap(1, FgOffCapState::Off);

        // Gameplay resumes: positive AI immediately restores full multiplier and route eligibility.
        PublishAndPollFrame(5, 8000, 3000);
        FrameGeneration_OnPresent();
        CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
        CHECK(g_fg_presenting.load(std::memory_order_acquire));
        CHECK(Streamline_RouteRejection() == FgRouteRejection::None);
        CheckDivisorAndCap(c.expected_mult, FgOffCapState::Presenting);

        // For non-NGX compat cases, 257 releases without reports (Unavailable AI) must resolve Unknown.
        if (!c.earlier_ngx) {
            fg_lifecycle_test::Feedback_ClearRing();
            for (uint64_t id = 6; id <= 263; ++id) {
                PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                        PacingSourceMarker::SimulationStart, 0.0);
                PollReflexLatencyReport(16666.7);
            }
            FrameGeneration_OnPresent();
            CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
            CHECK(!g_fg_presenting.load(std::memory_order_acquire));
            CheckDivisorAndCap(1, FgOffCapState::Unknown);
        }
    }
}

// 13. Late NGX CreateFeature(11) during a confirmed zero-AI pause after prior positive AI
//     must NOT cancel the menu cap while zero-AI reports continue, and must resume cleanly.
void TestCompatLateNgxDuringZeroAiPause() {
    ResetAllTestState();
    s_on_fg_state_change_flushes = true;
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;

    FakeViewport vp{};
    FakeOptions on{};
    on.mode = 1;
    on.num_frames = 3; // configured 4x
    CHECK(Detour_SetOptions_Compat(&vp, &on) == sl_eOk);
    ResetFeedbackAccumulators();
    ApplyFeedbackResetRequests();

    // Positive AI in the first confirmation window establishes ai_seen_in_lifetime.
    PublishAndPollFrame(1, 8000, 3000);
    CHECK(g_fg_presenting.load(std::memory_order_acquire));
    CHECK(ComputeFGDivisorRaw() == 4);
    const int64_t four_sec_ticks = GetQPCFrequency() * 4;
    s_fg_inference_start_qpc.fetch_sub(four_sec_ticks, std::memory_order_acq_rel);
    FrameGeneration_OnPresent();

    // Enter menu pause with completed zero-AI -> Off.
    PublishAndPollFrame(2, 8000, 0);
    FrameGeneration_OnPresent();
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
    CheckDivisorAndCap(1, FgOffCapState::Off);

    // Late CreateFeature(11) succeeds during the pause and completes its confirmation window.
    int dummy_handle = 42;
    void* out = nullptr;
    fg_lifecycle_test::Ngx_SetBehavior(1u, &dummy_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 1u);
    FrameGeneration_OnPresent();
    CHECK(s_fg_inference_pending.load(std::memory_order_acquire));

    PublishAndPollFrame(3, 8000, 0);
    s_fg_inference_start_qpc.fetch_sub(four_sec_ticks, std::memory_order_acq_rel);
    FrameGeneration_OnPresent();
    PublishAndPollFrame(4, 8000, 0);
    FrameGeneration_OnPresent();

    // Continued zero-AI reports MUST keep the menu cap active (FreshZero suspends NGX-only legacy).
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    CheckDivisorAndCap(1, FgOffCapState::Off);

    // Resuming gameplay with positive AI immediately restores 4x + eligible route.
    PublishAndPollFrame(5, 8000, 3000);
    FrameGeneration_OnPresent();
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
    CHECK(g_fg_presenting.load(std::memory_order_acquire));
    CHECK(Streamline_RouteRejection() == FgRouteRejection::None);
    CheckDivisorAndCap(4, FgOffCapState::Presenting);
}

// No statements or GetState. Toggling Off -> On in a menu restarts inference,
// but only a producer that has never reported positive AI can rely on NGX alone.
void TestNgxInferenceAcrossModeToggle(bool compat, bool prior_positive) {
    ResetAllTestState();
    s_on_fg_state_change_flushes = true;
    g_config.streamline_compat = compat;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    FakeViewport vp{};
    FakeOptions opts{};
    opts.num_frames = 1;
    const auto set_mode = [&](uint32_t mode, bool expected_history) {
        opts.mode = mode;
        CHECK((compat ? Detour_SetOptions_Compat(&vp, &opts) : Detour_SetOptions(&vp, &opts)) == sl_eOk);
        ApplyFeedbackResetRequests();
        const ReflexAiSample sample = GetCurrentReflexAiSample();
        CHECK(sample.evidence == ReflexAiEvidence::Unavailable && sample.frame_time_us == 0.0);
        CHECK(sample.positive_seen == expected_history);
    };
    const auto frame = [](uint64_t id, uint32_t ai_us) {
        ApplyFeedbackResetRequests();
        fg_lifecycle_test::Feedback_DrainAdaptationSamples();
        PublishAndPollFrame(id, 8000, ai_us);
        FrameGeneration_OnPresent();
        CHECK(GetCurrentReflexAiEvidence() ==
              (ai_us ? ReflexAiEvidence::Positive : ReflexAiEvidence::FreshZero));
    };

    set_mode(1, false);
    int handle = 42;
    void* out = nullptr;
    fg_lifecycle_test::Ngx_SetBehavior(1u, &handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 1u && NGXHooks_IsFGCreated());
    const auto paused = prior_positive ? FgOffCapState::Off : FgOffCapState::Unknown;
    frame(1, prior_positive ? 3000u : 0u);
    CheckDivisorAndCap(prior_positive ? 2 : 1, prior_positive ? FgOffCapState::Presenting : paused);
    frame(2, 0);
    CheckDivisorAndCap(1, paused);
    set_mode(0, prior_positive);
    frame(3, 0);
    CheckDivisorAndCap(1, FgOffCapState::Off);
    set_mode(1, prior_positive);
    frame(4, 0);
    CHECK(s_fg_inference_pending.load() && !s_legacy_presenting.load());
    CheckDivisorAndCap(1, paused);

    // Move only the inference clock just past three seconds. Keep each report fresh.
    s_fg_inference_start_qpc.fetch_sub(3 * GetQPCFrequency() + 1);
    for (uint64_t id = 5; id <= 8; ++id) {
        frame(id, 0);
        CHECK(!s_fg_inference_pending.load() && s_legacy_presenting.load());
        CheckDivisorAndCap(prior_positive ? 1 : 2,
                           prior_positive ? FgOffCapState::Off : FgOffCapState::Presenting);
        CHECK(GetCurrentReflexAiSample().positive_seen == prior_positive);
        CHECK(g_fg_presenting.load() == !prior_positive);
    }
    if (prior_positive) {
        frame(9, 3000);
        CheckDivisorAndCap(2, FgOffCapState::Presenting);
        CHECK(g_fg_presenting.load() && Streamline_RouteRejection() == FgRouteRejection::None);
        set_mode(0, true);
        ResetFeedbackProducerLifecycle();
        ApplyFeedbackResetRequests();
        set_mode(1, false);
    }
}

// 14. Feedback edge probes: zero -> CPU-only partial -> positive completion with zero
//     duplicate adaptation, plus independent generation vs floor rejection.
void TestFeedbackZeroPartialPositiveAndGenFloorIndependence() {
    // Zero -> partial CPU-only -> positive completion on same frame ID.
    ResetAllTestState();
    PublishAndPollFrame(1, 8000, 0);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 1);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);

    PublishAndPollFrame(2, 0, 0);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 1);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);

    FakeFeedbackReport complete2{2, 8000, 4500};
    fg_lifecycle_test::Feedback_SetRing(&complete2, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(fg_lifecycle_test::Feedback_DrainAdaptationSamples() == 0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
    CHECK(GetCurrentReflexAiFrameTimeUs() == 4500.0);
    CHECK(ComputeFGDivisorRaw() == 2);

    // Independent generation vs floor rejection:
    // 1. Old generation with above-floor frame ID -> rejected by generation check.
    // 2. Current generation with at-floor frame ID -> rejected by floor check.
    // 3. Current generation with above-floor frame ID -> accepted.
    ResetAllTestState();
    const uint32_t epoch = fg_lifecycle_test::g_fake_nvapi_epoch;
    PublishAndPollFrame(20, 8000, 3000);
    const uint64_t gen = fg_lifecycle_test::Feedback_CurrentAiResetGen();
    ResetReflexAiEvidence(); // floor_fid = 20, reset_gen = gen + 2
    PublishReflexOwnedSleep(21, epoch, PacingSourceMarker::SimulationStart, 0.0);

    fg_lifecycle_test::Feedback_SimulateDelayedAiSampleStore(gen, epoch, 21, 3500.0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);

    fg_lifecycle_test::Feedback_SimulateDelayedAiSampleStore(gen + 2, epoch, 20, 3500.0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);

    fg_lifecycle_test::Feedback_SimulateDelayedAiSampleStore(gen + 2, epoch, 21, 3500.0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
}

// 15. ng.cpp probe: compat mode with configured 4x, positive AI -> confirmed zero-AI pause ->
//     258 empty releases (Missing AI) must remain 1x / Unknown across no NGX, early NGX, and
//     late NGX (NEVER resurrecting stale NGX-only 4x), then resume 4x / eligible on positive AI.
void TestCompatNgxMissingAiAfterPauseDoesNotResurrect() {
    for (unsigned created : {0u, 1u, 2u}) {
        ResetAllTestState();
        s_on_fg_state_change_flushes = true;
        g_config.streamline_compat = true;
        fg_lifecycle_test::g_fake_discovery_dlssg = true;

        FakeViewport vp{};
        FakeOptions opts{};
        opts.mode = 1;
        opts.num_frames = 3; // configured 4x
        CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
        ApplyFeedbackResetRequests();

        int dummy_handle = 42;
        void* out = nullptr;
        if (created == 1u) {
            fg_lifecycle_test::Ngx_SetBehavior(1u, &dummy_handle, false);
            CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 1u);
        }

        // Gameplay with positive AI -> 4x, Presenting, route eligible.
        PublishAndPollFrame(1, 8000, 3000);
        CHECK(ComputeFGDivisorRaw() == 4);
        CHECK(g_fg_presenting.load(std::memory_order_acquire));
        CHECK(Streamline_RouteRejection() == FgRouteRejection::None);

        const int64_t four_sec_ticks = GetQPCFrequency() * 4;
        s_fg_inference_start_qpc.fetch_sub(four_sec_ticks, std::memory_order_acq_rel);
        FrameGeneration_OnPresent();

        // Confirmed zero-AI menu pause -> 1x, Off.
        PublishAndPollFrame(2, 8000, 0);
        FrameGeneration_OnPresent();
        CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
        CheckDivisorAndCap(1, FgOffCapState::Off);

        if (created == 2u) {
            fg_lifecycle_test::Ngx_SetBehavior(1u, &dummy_handle, false);
            CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 1u);
            FrameGeneration_OnPresent();
            CHECK(s_fg_inference_pending.load(std::memory_order_acquire));
            s_fg_inference_start_qpc.fetch_sub(four_sec_ticks, std::memory_order_acq_rel);
            FrameGeneration_OnPresent();
            CHECK(s_legacy_presenting.load(std::memory_order_acquire));
            CheckDivisorAndCap(1, FgOffCapState::Off);
        }

        // 258 releases with empty driver ring -> AI expires to Unavailable (Missing).
        // Must stay 1x / Unknown / fg_not_presenting (NEVER resurrect 4x from stale NGX!).
        fg_lifecycle_test::Feedback_ClearRing();
        for (uint64_t id = 3; id <= 260; ++id) {
            PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                    PacingSourceMarker::SimulationStart, 0.0);
            PollReflexLatencyReport(16666.7);
            FrameGeneration_OnPresent();
        }
        CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
        CHECK(!g_fg_presenting.load(std::memory_order_acquire));
        CheckDivisorAndCap(1, FgOffCapState::Unknown);
        CHECK(Streamline_RouteRejection() == FgRouteRejection::NotPresenting);

        // Positive AI returns -> immediately restores 4x, Presenting, route eligible.
        PublishAndPollFrame(261, 8000, 3000);
        CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
        CHECK(g_fg_presenting.load(std::memory_order_acquire));
        CheckDivisorAndCap(4, FgOffCapState::Presenting);
        CHECK(Streamline_RouteRejection() == FgRouteRejection::None);
    }
}

// 16. edges.cpp Cases J & K:
//     - Case J: while options writer is busy, ComputeFGDivisorRaw resolves locally through
//       FrameGeneration_ResolveState so FreshZero returns 1 (not 4) and resumed Positive AI
//       with configured 4x returns 4 (not 2).
//     - Case K: Present / PublishLocked never blocks solely for AI sync and revalidates live AI
//       inside publication so a producer-epoch hard reset cannot publish stale Positive AI.
void TestAiPublicationRevalidationAndContendedResolution() {
    const auto poll_only = [](uint64_t id, uint32_t ai_us) {
        PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                PacingSourceMarker::SimulationStart, 0.0);
        FakeFeedbackReport r{id, 8000, ai_us};
        fg_lifecycle_test::Feedback_SetRing(&r, 1);
        PollReflexLatencyReport(16666.7);
    };

    // Case J: coherent local resolution while options writer is held.
    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    FakeViewport vp{};
    FakeOptions opts{};
    opts.mode = 1;
    opts.num_frames = 3; // configured 4x
    CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();

    PublishAndPollFrame(1, 8000, 3000);
    CHECK(ComputeFGDivisorRaw() == 4);
    CHECK(g_fg_presenting.load(std::memory_order_acquire));

    poll_only(2, 0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
    uint64_t seq = BeginOptionsStateWrite();
    // Writer busy: FreshZero MUST resolve to 1 / Off (never stale published 4x!).
    CheckDivisorAndCap(1, FgOffCapState::Off);
    EndOptionsStateWrite(seq);
    CheckDivisorAndCap(1, FgOffCapState::Off);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));

    poll_only(3, 3000);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);
    seq = BeginOptionsStateWrite();
    // Writer busy: resumed Positive AI with configured 4x MUST resolve to 4 / Presenting (never 2x!).
    CheckDivisorAndCap(4, FgOffCapState::Presenting);
    EndOptionsStateWrite(seq);
    CHECK(ComputeFGDivisorRaw() == 4);
    CHECK(g_fg_presenting.load(std::memory_order_acquire));
    CHECK(Streamline_RouteRejection() == FgRouteRejection::None);

    // Case K1: FrameGeneration_OnPresent while options writer is held must NOT block on writer
    // and must NOT publish stale Positive AI after a producer-epoch hard reset.
    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();

    poll_only(1, 3000);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    seq = BeginOptionsStateWrite();
    // Must complete immediately without deadlocking on the held writer on the SAME thread!
    FrameGeneration_OnPresent();
    CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == ReflexAiEvidence::Unavailable);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    ++fg_lifecycle_test::g_fake_nvapi_epoch;
    ResetFeedbackProducerLifecycle();
    ApplyFeedbackResetRequests();
    EndOptionsStateWrite(seq);
    FrameGeneration_OnPresent();
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == ReflexAiEvidence::Unavailable);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    CHECK(Streamline_RouteRejection() == FgRouteRejection::NotPresenting);
    CHECK(ComputeFGDivisorRaw() == 1);

    // Case K2: even when a blocking PublishIfChanged/PublishLocked waits behind a held writer
    // while Positive AI was previously cached, PublishLocked revalidates live AI inside the write
    // sequence after a producer-epoch hard reset and publishes Unavailable / not presenting.
    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();
    PublishAndPollFrame(1, 8000, 3000);
    CHECK(g_fg_presenting.load(std::memory_order_acquire));
    CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == ReflexAiEvidence::Positive);

    seq = BeginOptionsStateWrite();
    ++fg_lifecycle_test::g_fake_nvapi_epoch;
    ResetFeedbackProducerLifecycle();
    ApplyFeedbackResetRequests();
    // Trigger a state change (dmfg toggle) so PublishIfChanged acquires BeginOptionsStateWrite().
    g_config.dynamic_mfg_passthrough = true;
    std::atomic<bool> present_started{false};
    std::thread presenting([&] {
        present_started.store(true, std::memory_order_release);
        FrameGeneration_OnPresent();
    });
    while (!present_started.load(std::memory_order_acquire)) std::this_thread::yield();
    EndOptionsStateWrite(seq);
    presenting.join();
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
    CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == ReflexAiEvidence::Unavailable);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    CHECK(ComputeFGDivisorRaw() == 1);
}

// 17. paired.cpp probe: soft reset preserves post-request controller residence and gate hold
//     slots alongside the post-request sleep slot (both normal and marker_forward_order=after_wait),
//     while still clearing pre-request slots and clearing everything on hard reset.
void TestSoftResetPreservesPostRequestDurationSlots() {
    for (bool after_wait : {false, true}) {
        double baseline_cpu_stage = 0.0;
        double baseline_gate_hold = 0.0;
        double baseline_cpu_active = 0.0;
        double baseline_workload = 0.0;

        for (bool soft_reset_pending : {false, true}) {
            ResetAllTestState();
            const uint32_t epoch = fg_lifecycle_test::g_fake_nvapi_epoch;
            // Pre-request slot on frame 5 must still be cleared when soft reset is pending.
            PublishReflexOwnedSleep(5, epoch, PacingSourceMarker::SimulationStart, 777.0);
            PublishReflexControllerResidence(5, epoch, 555.0);
            PublishReflexGateHold(5, epoch, 333.0);

            if (soft_reset_pending) {
                ResetFeedbackAccumulators();
            }

            // Post-request release + controller residence + gate hold for frame 1.
            PublishReflexOwnedSleep(1, epoch, PacingSourceMarker::SimulationStart, after_wait ? 2300.0 : 100.0);
            PublishReflexControllerResidence(1, epoch, after_wait ? 0.0 : 2200.0);
            PublishReflexGateHold(1, epoch, 150.0);

            FakeFeedbackReport r{1, 950, 400, 3200};
            fg_lifecycle_test::Feedback_SetRing(&r, 1);
            PollReflexLatencyReport(16666.7);

            ReflexFrameTimeSample frame{};
            CHECK(ConsumeReflexFrameTimeSample(&frame));
            CHECK(GetCurrentReflexAiFrameTimeUs() == 400.0);
            CHECK(frame.owned_cpu_stage_us == (after_wait ? 0.0 : 2200.0));
            CHECK(frame.owned_gate_hold_us == 150.0);
            CHECK(frame.cpu_active_us == (after_wait ? 3200.0 : 1000.0));
            CHECK(frame.workload_demand_us == (after_wait ? 3200.0 : 1350.0));

            if (!soft_reset_pending) {
                baseline_cpu_stage = frame.owned_cpu_stage_us;
                baseline_gate_hold = frame.owned_gate_hold_us;
                baseline_cpu_active = frame.cpu_active_us;
                baseline_workload = frame.workload_demand_us;
            } else {
                CHECK(frame.owned_cpu_stage_us == baseline_cpu_stage);
                CHECK(frame.owned_gate_hold_us == baseline_gate_hold);
                CHECK(frame.cpu_active_us == baseline_cpu_active);
                CHECK(frame.workload_demand_us == baseline_workload);

                // Verify pre-request frame 5 duration slots were cleared by the soft reset!
                FakeFeedbackReport pre_req{5, 950, 0, 3200};
                fg_lifecycle_test::Feedback_SetRing(&pre_req, 1);
                PollReflexLatencyReport(16666.7);
                ReflexFrameTimeSample frame5{};
                CHECK(ConsumeReflexFrameTimeSample(&frame5));
                CHECK(frame5.owned_cpu_stage_us == 0.0);
                CHECK(frame5.owned_gate_hold_us == 0.0);
            }
        }
    }
}

struct FakeGetStatePayload {
    uint8_t pad1[24]{};
    size_t version = 1;
    uint8_t pad2[8]{};
    int status = 0;
    uint32_t pad3 = 0;
    uint32_t presented = 1;
};
static_assert(offsetof(FakeGetStatePayload, presented) == 48);
static sl_Result __cdecl FakeGetStateSuccess(const void*, void*, const void*) { return sl_eOk; }

// 18. getstate.cpp probe: normal hooks (streamline_compat=false), SetOptions(On, 3),
//     GetState 4x, positive AI -> completed zero -> 258 missing reports -> 3 consecutive
//     GetState 1x calls outside cooldown with no in-band statement must preserve actual=1
//     and activate the 60 FPS FG-Off cap (Off, not Unknown).
void TestGetState1xPreservedAfterAiExpiry() {
    for (bool history : {false, true}) {
        ResetAllTestState();
        g_config.streamline_compat = false;
        fg_lifecycle_test::g_fake_discovery_dlssg = true;
        s_orig_GetState.store(&FakeGetStateSuccess, std::memory_order_release);

        FakeViewport vp{};
        FakeOptions opts{};
        opts.mode = 1;
        opts.num_frames = 3;
        CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
        ApplyFeedbackResetRequests();

        FakeGetStatePayload state{};
        state.presented = 4;
        CHECK(Detour_GetState(&vp, &state, nullptr) == sl_eOk);
        if (history) PublishAndPollFrame(1, 8000, 3000);
        FrameGeneration_OnPresent();
        CHECK(ComputeFGDivisorRaw() == 4);

        if (history) {
            PublishAndPollFrame(2, 8000, 0);
            fg_lifecycle_test::Feedback_ClearRing();
            for (uint64_t id = 3; id <= 260; ++id) {
                PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                        PacingSourceMarker::SimulationStart, 0.0);
                PollReflexLatencyReport(16666.7);
            }
        }

        state.presented = 1;
        for (int i = 0; i < 3; ++i) {
            CHECK(Detour_GetState(&vp, &state, nullptr) == sl_eOk);
            FrameGeneration_OnPresent();
        }
        CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);
        CHECK(!g_fg_presenting.load(std::memory_order_acquire));
        CHECK(g_fg_actual_multiplier.load(std::memory_order_acquire) == 1);
        CheckDivisorAndCap(1, FgOffCapState::Off);
    }
}

#ifdef RELIMITER_FG_LIFECYCLE_TEST
static std::atomic<int> s_barrier_target_stage{-1};
static std::atomic<int> s_barrier_state{0}; // 0=armed, 1=paused, 2=released
static thread_local bool s_barrier_thread_enabled = false;

static void DeterministicPublishPauseHook(int stage) {
    if (!s_barrier_thread_enabled) return;
    if (stage != s_barrier_target_stage.load(std::memory_order_acquire)) return;
    int expected = 0;
    if (s_barrier_state.compare_exchange_strong(
            expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
        while (s_barrier_state.load(std::memory_order_acquire) == 1) {
            std::this_thread::yield();
        }
    }
}
#endif

// 19. concurrent.cpp probe: deterministically pause Present mid-PublishLocked (after
//     reading live AI and while s_options_publication_sequence is odd,
//     before the cache, globals and s_committed_facts_word are written) and assert
//     ComputeFGDivisorRaw on another thread returns 1 for FreshZero and 4 for resumed 4x.
void TestConcurrentPublishLockedMidWriteCoherence() {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    const auto poll_only = [](uint64_t id, uint32_t ai_us) {
        PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                PacingSourceMarker::SimulationStart, 0.0);
        FakeFeedbackReport r{id, 8000, ai_us};
        fg_lifecycle_test::Feedback_SetRing(&r, 1);
        PollReflexLatencyReport(16666.7);
    };

    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    FakeViewport vp{};
    FakeOptions opts{};
    opts.mode = 1;
    opts.num_frames = 3; // configured 4x
    CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();
    PublishAndPollFrame(1, 8000, 3000);
    CHECK(ComputeFGDivisorRaw() == 4);

    for (int id : {2, 3}) {
        const bool resuming = (id == 3);
        poll_only(static_cast<uint64_t>(id), resuming ? 3000u : 0u);
        s_barrier_target_stage.store(1, std::memory_order_release);
        s_barrier_state.store(0, std::memory_order_release);
        g_test_publish_locked_pause_hook = &DeterministicPublishPauseHook;

        std::thread presenter([&] {
            s_barrier_thread_enabled = true;
            FrameGeneration_OnPresent();
            s_barrier_thread_enabled = false;
        });
        while (s_barrier_state.load(std::memory_order_acquire) == 0) {
            std::this_thread::yield();
        }
        CHECK(s_barrier_state.load(std::memory_order_acquire) == 1);
        CHECK((s_options_publication_sequence.load(std::memory_order_acquire) & 1u) != 0);
        CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) ==
              (resuming ? ReflexAiEvidence::FreshZero : ReflexAiEvidence::Positive));
        CHECK(g_fg_presenting.load(std::memory_order_acquire) != resuming);

        // Concurrent marker read during unfinished PublishLocked must stay coherent!
        CheckDivisorAndCap(resuming ? 4 : 1, resuming ? FgOffCapState::Presenting : FgOffCapState::Off);

        s_barrier_state.store(2, std::memory_order_release);
        presenter.join();
        g_test_publish_locked_pause_hook = nullptr;

        CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == GetCurrentReflexAiSample().evidence);
        CheckDivisorAndCap(resuming ? 4 : 1, resuming ? FgOffCapState::Presenting : FgOffCapState::Off);
        CHECK(g_fg_presenting.load(std::memory_order_acquire) == resuming);
    }
#endif
}

// 20. producer.cpp probe: deterministically pause ComputeFGDivisorRaw inside
//     SyncAiEvidenceNonBlocking -> PublishLocked, advance NvAPI producer epoch and
//     request hard reset, and assert ComputeFGDivisorRaw returns 1 (never 2x from
//     mixing old positive AI microseconds with Unavailable state).
void TestProducerResetDuringDivisorSyncCoherence() {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    FakeViewport vp{};
    FakeOptions opts{};
    opts.mode = 1;
    opts.num_frames = 3; // configured 4x
    CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();

    PublishReflexOwnedSleep(1, fg_lifecycle_test::g_fake_nvapi_epoch,
                            PacingSourceMarker::SimulationStart, 0.0);
    FakeFeedbackReport r{1, 8000, 3000};
    fg_lifecycle_test::Feedback_SetRing(&r, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(GetCurrentReflexAiSample().evidence == ReflexAiEvidence::Positive);

    s_barrier_target_stage.store(0, std::memory_order_release);
    s_barrier_state.store(0, std::memory_order_release);
    g_test_publish_locked_pause_hook = &DeterministicPublishPauseHook;

    int observed_div = 0;
    std::thread marker([&] {
        s_barrier_thread_enabled = true;
        observed_div = ComputeFGDivisorRaw();
        s_barrier_thread_enabled = false;
    });
    while (s_barrier_state.load(std::memory_order_acquire) == 0) {
        std::this_thread::yield();
    }
    CHECK(s_barrier_state.load(std::memory_order_acquire) == 1);
    CHECK((s_options_publication_sequence.load(std::memory_order_acquire) & 1u) != 0);

    ++fg_lifecycle_test::g_fake_nvapi_epoch;
    ResetFeedbackProducerLifecycle();
    const ReflexAiSample post_reset_sample = GetCurrentReflexAiSample();
    CHECK(post_reset_sample.evidence == ReflexAiEvidence::Unavailable &&
          post_reset_sample.frame_time_us == 0.0);

    s_barrier_state.store(2, std::memory_order_release);
    marker.join();
    g_test_publish_locked_pause_hook = nullptr;

    // Must return 1 (NEVER 2x) and leave published state clean!
    CHECK(observed_div == 1);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == ReflexAiEvidence::Unavailable);
    CHECK(ComputeFGDivisorRaw() == 1);
#endif
}

// 21. expiry.cpp Case 1: confirmed GetState 1x arriving BEFORE positive AI expires
//     must commit into s_committed_facts_word even though effective output is unchanged,
//     so AI expiry under a paused repeated SetOptions still yields 1x Off.
void TestGetState1xBeforeAiExpiryCommitsPackedFacts() {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    ResetAllTestState();
    g_config.streamline_compat = false;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    s_orig_GetState.store(&FakeGetStateSuccess, std::memory_order_release);

    FakeViewport vp{};
    FakeOptions opts{};
    opts.mode = 1;
    opts.num_frames = 3; // configured 4x
    CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();
    PublishAndPollFrame(1, 8000, 3000);
    CHECK(ComputeFGDivisorRaw() == 4);

    // Three successful GetState 1x readings while positive AI is still active:
    // effective output stays presenting=true, yet packed facts MUST commit legacy_actual=1.
    FakeGetStatePayload st{};
    st.presented = 1;
    for (int i = 0; i < 3; ++i) {
        CHECK(Detour_GetState(&vp, &st, nullptr) == sl_eOk);
        FrameGeneration_OnPresent();
    }
    FgFacts committed{};
    CHECK(FgCommittedFacts_Unpack(
        s_committed_facts_word.load(std::memory_order_acquire),
        Streamline_CurrentLifetimeGeneration(), &committed));
    CHECK(committed.legacy_actual == 1 && !committed.legacy_presenting);

    // Expire positive AI over 256 releases (255 Presents).
    fg_lifecycle_test::Feedback_ClearRing();
    for (uint64_t id = 2; id <= 257; ++id) {
        PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                PacingSourceMarker::SimulationStart, 0.0);
        PollReflexLatencyReport(16666.7);
        if (id < 257) FrameGeneration_OnPresent();
    }
    CHECK(GetCurrentReflexAiSample().evidence == ReflexAiEvidence::Unavailable);
    CHECK(FgCommittedFacts_Unpack(
        s_committed_facts_word.load(std::memory_order_acquire),
        Streamline_CurrentLifetimeGeneration(), &committed));
    CHECK(committed.legacy_actual == 1);

    // Pause repeated unchanged SetOptions at stage 1: divisor & cap MUST stay 1 / Off!
    s_barrier_target_stage.store(1, std::memory_order_release);
    s_barrier_state.store(0, std::memory_order_release);
    g_test_publish_locked_pause_hook = &DeterministicPublishPauseHook;
    std::thread repeated([&] {
        s_barrier_thread_enabled = true;
        CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
        s_barrier_thread_enabled = false;
    });
    while (s_barrier_state.load(std::memory_order_acquire) == 0) {
        std::this_thread::yield();
    }
    CHECK(s_barrier_state.load(std::memory_order_acquire) == 1);
    CHECK((s_options_publication_sequence.load(std::memory_order_acquire) & 1u) != 0);

    FgOffCapState during_cap = FgOffCapState::Unknown;
    const int during_div = ComputeFGDivisorRaw(nullptr, &during_cap);
    CHECK(during_div == 1);
    CHECK(during_cap == FgOffCapState::Off);
    CHECK(FrameGeneration_ShouldApplyOffCap(60, during_cap));

    s_barrier_state.store(2, std::memory_order_release);
    repeated.join();
    g_test_publish_locked_pause_hook = nullptr;

    FgOffCapState after_cap = FgOffCapState::Unknown;
    const int after_div = ComputeFGDivisorRaw(nullptr, &after_cap);
    CHECK(after_div == 1 && after_cap == FgOffCapState::Off);
#endif
}

// 22. expiry.cpp Case 2: a newly accepted 2x in-band statement arriving between reads
//     must NEVER yield FgOffCapState::Off on either paired read.
void TestNew2xStatementNeverTriggersFgOffCap() {
    ResetAllTestState();
    g_config.streamline_compat = false;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    FakeViewport vp{};
    FakeOptions opts{};
    opts.mode = 1;
    opts.num_frames = 3;
    CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();

    Streamline_RecordReflexSyncStatement(2, false);
    FrameGeneration_OnPresent();
    FgOffCapState first_cap = FgOffCapState::Off;
    const int first_div = ComputeFGDivisorRaw(nullptr, &first_cap);
    CHECK(first_div == 1 && first_cap == FgOffCapState::Unknown);

    // Second agreeing 2x statement accepted by Present before the next paired read.
    Streamline_RecordReflexSyncStatement(2, false);
    std::thread presenter([] { FrameGeneration_OnPresent(); });
    presenter.join();
    CHECK(Streamline_StatementAuthority());
    CHECK(g_fg_actual_multiplier.load(std::memory_order_acquire) == 2);

    CHECK(!FrameGeneration_ShouldApplyOffCap(60, first_cap));
    CheckDivisorAndCap(2, FgOffCapState::Presenting);
}

// 23. late_route.cpp probe: producer epoch advance + hard reset at stage 1 inside
//     PublishLocked (after sampling live AI) must reconcile before
//     PublishLocked returns, leaving presenting=false, route=fg_not_presenting,
//     ever=false, and cached AI=Unavailable immediately upon return.
void TestLateStage1ProducerResetReconcilesRouteAndCache() {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_discovery_dlssg = true;
    FakeViewport vp{};
    FakeOptions opts{};
    opts.mode = 1;
    opts.num_frames = 3;
    CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();

    PublishReflexOwnedSleep(1, fg_lifecycle_test::g_fake_nvapi_epoch,
                            PacingSourceMarker::SimulationStart, 0.0);
    FakeFeedbackReport r{1, 8000, 3000};
    fg_lifecycle_test::Feedback_SetRing(&r, 1);
    PollReflexLatencyReport(16666.7);
    CHECK(GetCurrentReflexAiSample().evidence == ReflexAiEvidence::Positive);

    s_barrier_target_stage.store(1, std::memory_order_release);
    s_barrier_state.store(0, std::memory_order_release);
    g_test_publish_locked_pause_hook = &DeterministicPublishPauseHook;

    int observed_div = 0;
    std::thread marker([&] {
        s_barrier_thread_enabled = true;
        observed_div = ComputeFGDivisorRaw();
        s_barrier_thread_enabled = false;
    });
    while (s_barrier_state.load(std::memory_order_acquire) == 0) {
        std::this_thread::yield();
    }
    CHECK(s_barrier_state.load(std::memory_order_acquire) == 1);
    CHECK((s_options_publication_sequence.load(std::memory_order_acquire) & 1u) != 0);
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);

    ++fg_lifecycle_test::g_fake_nvapi_epoch;
    ResetFeedbackProducerLifecycle();
    CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Unavailable);

    s_barrier_state.store(2, std::memory_order_release);
    marker.join();
    g_test_publish_locked_pause_hook = nullptr;

    // Immediately upon return (before any subsequent sync): ALL consumers see clean state!
    CHECK(observed_div == 1);
    CHECK(!g_fg_presenting.load(std::memory_order_acquire));
    CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == ReflexAiEvidence::Unavailable);
    CHECK(Streamline_RouteRejection() == FgRouteRejection::NotPresenting);
    CHECK(!FrameGeneration_EverPresentingInLifetime());
    CHECK(ComputeFGDivisorRaw() == 1);
#endif
}

// 24. Same-producer Positive-to-FreshZero during PublishLocked pause: in compat
//     mode with NGX legacy_presenting, if the same producer's first positive AI
//     sample is followed by a completed zero while Present is paused inside
//     PublishLocked (stage 1), feedback's producer-scoped positive_seen
//     MUST survive into PublishLocked so subsequent completed zeros enter 1x Off
//     and 258 missing reports stay 1x Unknown (never stuck at 4x Presenting).
void TestSameProducerPositiveThenZeroPreservesAiHistory() {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    const auto poll_only = [](uint64_t id, uint32_t ai_us) {
        PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                PacingSourceMarker::SimulationStart, 0.0);
        FakeFeedbackReport rep{id, 8000, ai_us};
        fg_lifecycle_test::Feedback_SetRing(&rep, 1);
        PollReflexLatencyReport(16666.7);
    };
    for (const bool concurrent : {false, true}) {
        ResetAllTestState();
        g_config.streamline_compat = true;
        fg_lifecycle_test::g_fake_discovery_dlssg = true;
        FakeViewport vp{};
        FakeOptions opts{};
        opts.mode = 1;
        opts.num_frames = 3; // configured 4x
        CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
        ApplyFeedbackResetRequests();

        int dummy_handle = 42;
        void* out = nullptr;
        fg_lifecycle_test::Ngx_SetBehavior(1u, &dummy_handle, false);
        CHECK(fg_lifecycle_test::Ngx_CallD3D12Create(11, &out) == 1u);
        s_fg_inference_start_qpc.fetch_sub(4 * GetQPCFrequency(), std::memory_order_relaxed);
        FrameGeneration_OnPresent();
        CHECK(s_legacy_presenting.load(std::memory_order_acquire));
        CHECK(!CurrentFacts().ai_seen_in_lifetime);
        CHECK(ComputeFGDivisorRaw() == 4);

        poll_only(1, 3000);
        const ReflexAiSample pos_sample = GetCurrentReflexAiSample();
        CHECK(pos_sample.evidence == ReflexAiEvidence::Positive && pos_sample.positive_seen);

        s_barrier_target_stage.store(1, std::memory_order_release);
        s_barrier_state.store(0, std::memory_order_release);
        g_test_publish_locked_pause_hook = &DeterministicPublishPauseHook;
        std::thread presenter([&] {
            s_barrier_thread_enabled = true;
            FrameGeneration_OnPresent();
            s_barrier_thread_enabled = false;
        });
        while (s_barrier_state.load(std::memory_order_acquire) == 0) {
            std::this_thread::yield();
        }
        CHECK(s_barrier_state.load(std::memory_order_acquire) == 1);
        CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == ReflexAiEvidence::Unavailable);
        if (!concurrent) {
            s_barrier_state.store(2, std::memory_order_release);
            presenter.join();
        }

        FgOffCapState cap = FgOffCapState::Unknown;
        bool sm = false;
        const uint64_t lt = Streamline_CurrentLifetimeGeneration();
        int d = ComputeFGDivisorRaw(&sm, &cap);
        FrameGeneration_NotePresentingDivisor(lt, d, sm);
        CHECK(d == 4 && cap == FgOffCapState::Presenting);

        // Same producer commits completed zero AI before (concurrent) or after Present finishes.
        poll_only(2, 0);
        const ReflexAiSample zero_sample = GetCurrentReflexAiSample();
        CHECK(zero_sample.evidence == ReflexAiEvidence::FreshZero && zero_sample.positive_seen);
        if (concurrent) {
            s_barrier_state.store(2, std::memory_order_release);
            presenter.join();
        }
        g_test_publish_locked_pause_hook = nullptr;

        for (uint64_t id = 3; id <= 8; ++id) {
            poll_only(id, 0);
            FrameGeneration_OnPresent();
            d = ComputeFGDivisorRaw(nullptr, &cap);
            CHECK(CurrentFacts().ai_seen_in_lifetime);
            CHECK(d == 1);
            CHECK(cap == FgOffCapState::Off);
            CHECK(FrameGeneration_ShouldApplyOffCap(60, cap));
            CHECK(Streamline_RouteRejection() == FgRouteRejection::NotPresenting);
        }

        // Expire over 258 empty releases: positive_seen persists in the same reset_gen
        // so NGX legacy_presenting stays suspended and state is 1x Unknown.
        fg_lifecycle_test::Feedback_ClearRing();
        for (uint64_t id = 9; id <= 266; ++id) {
            PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                    PacingSourceMarker::SimulationStart, 0.0);
            PollReflexLatencyReport(16666.7);
            FrameGeneration_OnPresent();
        }
        const ReflexAiSample expired = GetCurrentReflexAiSample();
        CHECK(expired.evidence == ReflexAiEvidence::Unavailable && expired.positive_seen);
        d = ComputeFGDivisorRaw(nullptr, &cap);
        CHECK(CurrentFacts().ai_seen_in_lifetime);
        CHECK(d == 1);
        CHECK(cap == FgOffCapState::Unknown);
        CHECK(!FrameGeneration_ShouldApplyOffCap(60, cap));
        CHECK(Streamline_RouteRejection() == FgRouteRejection::NotPresenting);
    }
#endif
}

// 25. Producer reset during PublishLocked reconciliation: producer epoch advance
//     plus hard reset both at stage 1 (after sampling) and at stage 2 (after
//     resolving the candidate, before validation) MUST NOT latch ever_presenting or ai_seen_in_lifetime,
//     so the new producer's completed zeros stay 1x Unknown with apply60=false.
void TestPostVerifyProducerResetDoesNotLatchHistory() {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    const auto poll_only = [](uint64_t id, uint32_t ai_us) {
        PublishReflexOwnedSleep(id, fg_lifecycle_test::g_fake_nvapi_epoch,
                                PacingSourceMarker::SimulationStart, 0.0);
        FakeFeedbackReport rep{id, 8000, ai_us};
        fg_lifecycle_test::Feedback_SetRing(&rep, 1);
        PollReflexLatencyReport(16666.7);
    };
    for (const int pause_stage : {1, 2}) {
        ResetAllTestState();
        g_config.streamline_compat = true;
        fg_lifecycle_test::g_fake_discovery_dlssg = true;
        FakeViewport vp{};
        FakeOptions opts{};
        opts.mode = 1;
        opts.num_frames = 3;
        CHECK(Detour_SetOptions_Compat(&vp, &opts) == sl_eOk);
        ApplyFeedbackResetRequests();

        poll_only(1, 3000);
        CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);

        s_barrier_target_stage.store(pause_stage, std::memory_order_release);
        s_barrier_state.store(0, std::memory_order_release);
        g_test_publish_locked_pause_hook = &DeterministicPublishPauseHook;

        int d = 0;
        FgOffCapState cap = FgOffCapState::Off;
        std::thread marker([&] {
            s_barrier_thread_enabled = true;
            d = ComputeFGDivisorRaw(nullptr, &cap);
            s_barrier_thread_enabled = false;
        });
        while (s_barrier_state.load(std::memory_order_acquire) == 0) {
            std::this_thread::yield();
        }
        CHECK(s_barrier_state.load(std::memory_order_acquire) == 1);
        CHECK((s_options_publication_sequence.load(std::memory_order_acquire) & 1u) != 0);
        CHECK(!FrameGeneration_EverPresentingInLifetime());
        CHECK(!CurrentFacts().ai_seen_in_lifetime);
        CHECK(!g_fg_presenting.load(std::memory_order_acquire));
        CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::Positive);

        ++fg_lifecycle_test::g_fake_nvapi_epoch;
        ResetFeedbackProducerLifecycle();
        const ReflexAiSample reset_sample = GetCurrentReflexAiSample();
        CHECK(reset_sample.evidence == ReflexAiEvidence::Unavailable && !reset_sample.positive_seen);

        s_barrier_state.store(2, std::memory_order_release);
        marker.join();
        g_test_publish_locked_pause_hook = nullptr;

        CHECK(d == 1);
        CHECK(cap == FgOffCapState::Unknown);
        CHECK(!g_fg_presenting.load(std::memory_order_acquire));
        CHECK(s_ai_evidence_cached.load(std::memory_order_acquire) == ReflexAiEvidence::Unavailable);
        CHECK(Streamline_RouteRejection() == FgRouteRejection::NotPresenting);
        CHECK(!FrameGeneration_EverPresentingInLifetime());
        CHECK(!CurrentFacts().ai_seen_in_lifetime);

        ApplyFeedbackResetRequests();
        for (uint64_t id = 2; id <= 6; ++id) {
            poll_only(id, 0);
            FgOffCapState new_cap = FgOffCapState::Off;
            const int new_div = ComputeFGDivisorRaw(nullptr, &new_cap);
            CHECK(GetCurrentReflexAiEvidence() == ReflexAiEvidence::FreshZero);
            CHECK(!GetCurrentReflexAiSample().positive_seen);
            CHECK(new_div == 1);
            CHECK(new_cap == FgOffCapState::Unknown);
            CHECK(!FrameGeneration_ShouldApplyOffCap(60, new_cap));
        }
    }
#endif
}

// A different report at each validation must neither expose the intermediate
// positive candidate nor latch presentation until a later stable publication.
void TestBoundedAiValidation() {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    ResetAllTestState();
    FakeViewport vp{};
    FakeOptions opts{};
    opts.mode = 1;
    opts.num_frames = 1;
    CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
    ApplyFeedbackResetRequests();
    static uint64_t checks;
    checks = 0;
    g_test_publish_locked_pause_hook = [](int stage) {
        if (stage != 2) return;
        CHECK(++checks <= 2);
        CHECK(!g_fg_presenting.load() && !FrameGeneration_EverPresentingInLifetime());
        CHECK(s_ai_evidence_cached.load() == ReflexAiEvidence::Unavailable);
        PublishReflexOwnedSleep(checks, fg_lifecycle_test::g_fake_nvapi_epoch,
                                PacingSourceMarker::SimulationStart, 0.0);
        FakeFeedbackReport report{checks, 8000, checks == 1 ? 3000u : 0u};
        fg_lifecycle_test::Feedback_SetRing(&report, 1);
        PollReflexLatencyReport(16666.7);
    };
    CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
    g_test_publish_locked_pause_hook = nullptr;
    CHECK(checks == 2);
    CHECK(s_ai_evidence_cached.load() == ReflexAiEvidence::FreshZero);
    CHECK(!g_fg_presenting.load() && !FrameGeneration_EverPresentingInLifetime());
    CheckDivisorAndCap(1, FgOffCapState::Off);
    CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
    CHECK(FrameGeneration_EverPresentingInLifetime());
#endif
}

// 26. Packed-only fact refresh under writer contention: when effective output is
//     unchanged and only packed input facts differ (e.g. GetState 1x arrived
//     under active positive AI), FrameGeneration_OnPresent() must stay
//     non-blocking while another writer holds the options publication sequence,
//     completing BEFORE the writer exits.
void TestPackedOnlyFactUpdateDoesNotBlockPresent() {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    for (const bool hidden : {false, true}) {
        ResetAllTestState();
        g_config.streamline_compat = false;
        fg_lifecycle_test::g_fake_discovery_dlssg = true;
        s_orig_GetState.store(&FakeGetStateSuccess, std::memory_order_release);

        FakeViewport vp{};
        FakeOptions opts{};
        opts.mode = 1;
        opts.num_frames = 3;
        CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
        ApplyFeedbackResetRequests();
        PublishAndPollFrame(1, 8000, 3000);
        CHECK(ComputeFGDivisorRaw() == 4);
        FrameGeneration_OnPresent();

        if (hidden) {
            FakeGetStatePayload st{};
            st.presented = 1;
            CHECK(Detour_GetState(&vp, &st, nullptr) == sl_eOk);
        }

        s_barrier_target_stage.store(1, std::memory_order_release);
        s_barrier_state.store(0, std::memory_order_release);
        g_test_publish_locked_pause_hook = &DeterministicPublishPauseHook;
        std::thread repeat([&] {
            s_barrier_thread_enabled = true;
            CHECK(Detour_SetOptions(&vp, &opts) == sl_eOk);
            s_barrier_thread_enabled = false;
        });
        while (s_barrier_state.load(std::memory_order_acquire) == 0) {
            std::this_thread::yield();
        }
        CHECK(s_barrier_state.load(std::memory_order_acquire) == 1);

        const FgFacts f = CurrentFacts();
        const FgEffective eff = FrameGeneration_ResolveState(f);
        CHECK(PublishedOutputEquals(
            eff,
            FrameGeneration_RouteRejection(f.dmfg, f.mode_known, f.mode, eff.presenting, eff.generated)));
        const bool pack_differs = !PublishedPackedEquals(f, Streamline_CurrentLifetimeGeneration());
        CHECK(pack_differs == hidden);

        std::atomic<bool> present_done{false};
        std::thread present([&] {
            FrameGeneration_OnPresent();
            present_done.store(true, std::memory_order_release);
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!present_done.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        const bool finished_before_writer = present_done.load(std::memory_order_acquire);

        s_barrier_state.store(2, std::memory_order_release);
        repeat.join();
        present.join();
        g_test_publish_locked_pause_hook = nullptr;

        CHECK(finished_before_writer);
        if (hidden) {
            FgFacts committed{};
            CHECK(FgCommittedFacts_Unpack(
                s_committed_facts_word.load(std::memory_order_acquire),
                Streamline_CurrentLifetimeGeneration(), &committed));
            CHECK(committed.legacy_actual == 1);
        }
    }
#endif
}

// 27. Off -> On in compatibility mode clears stale Off-era 1x in-band statement
//     so g_fg_multiplier does not bounce 1 -> 0 -> 1 or emit spurious
//     fg_multiplier_changed invalidations; confirming 2x in-band cancels pending
//     deferred inference; a genuine 2x -> 3x change still invalidates.
void TestCompatModeToggleClearsStaleStatementAndCancelsDeferredInference() {
    ResetAllTestState();
    g_config.streamline_compat = true;
    fg_lifecycle_test::g_fake_fg_runtime_loaded = true;

    FakeViewport vp{};
    vp.id = 1;
    FakeOptions off{};
    off.mode = 0;
    off.num_frames = 1;
    FakeOptions on{};
    on.mode = 1;
    on.num_frames = 1;

    const auto send_statement = [](uint32_t n) {
        Streamline_RecordReflexSyncStatement(n, false);
        Streamline_RecordReflexSyncStatement(n, false);
        FrameGeneration_OnPresent();
    };

    // Start in Off with configured=1 (2x) and active Off-era 1x statements.
    CHECK(Detour_SetOptions_Compat(&vp, &off) == sl_eOk);
    send_statement(1);
    CheckDivisorAndCap(1, FgOffCapState::Off);
    CHECK(g_fg_multiplier.load(std::memory_order_relaxed) == 1);

    // Toggle Off -> On with same configured=1 (2x): stale 1x statement must be
    // cleared immediately, keeping g_fg_multiplier == 1 (no 1 -> 0 bounce) and
    // zero fg_multiplier_changed invalidations.
    s_fg_multiplier_changed_invalidations.store(0, std::memory_order_relaxed);
    CHECK(Detour_SetOptions_Compat(&vp, &on) == sl_eOk);
    CHECK(g_fg_multiplier.load(std::memory_order_relaxed) == 1);
    CHECK(!g_fg_presenting.load(std::memory_order_relaxed));
    CHECK(!Streamline_StatementAuthority());
    CHECK(s_fg_multiplier_changed_invalidations.load(std::memory_order_relaxed) == 0);
    CHECK(s_fg_inference_pending.load(std::memory_order_acquire));
    CheckDivisorAndCap(1, FgOffCapState::Unknown);

    // Two agreeing 2x in-band statements confirm presentation without bouncing
    // g_fg_multiplier and cancel pending deferred inference (so no redundant
    // 3s promotion occurs later).
    send_statement(2);
    CHECK(g_fg_presenting.load(std::memory_order_relaxed));
    CHECK(g_fg_actual_multiplier.load(std::memory_order_relaxed) == 2);
    CHECK(g_fg_multiplier.load(std::memory_order_relaxed) == 1);
    CHECK(Streamline_StatementAuthority());
    CHECK(!s_fg_inference_pending.load(std::memory_order_acquire));
    CHECK(s_fg_multiplier_changed_invalidations.load(std::memory_order_relaxed) == 0);
    CheckDivisorAndCap(2, FgOffCapState::Presenting);

    // Even when live Reflex AI is zero/unavailable (e.g. mode-change floor or
    // driver zero-AI frame), the resolved divisor and OSD display stay at 2x.
    const FgOsdDisplay osd = FrameGeneration_ResolveOsdDisplay(
        false, false, ComputeFGDivisorRaw(),
        Streamline_RouteRejection() == FgRouteRejection::Dynamic);
    CHECK(osd.mode == FgOsdMode::Fixed && osd.multiplier == 2 &&
          osd.show_output_fps && osd.scale_lows_by_divisor);

    // Genuine 2x -> 3x statement change still updates g_fg_multiplier (1 -> 2)
    // and invalidates the FG input binding with fg_multiplier_changed.
    send_statement(3);
    CHECK(g_fg_actual_multiplier.load(std::memory_order_relaxed) == 3);
    CHECK(g_fg_multiplier.load(std::memory_order_relaxed) == 2);
    CHECK(s_fg_multiplier_changed_invalidations.load(std::memory_order_relaxed) == 1);
    CheckDivisorAndCap(3, FgOffCapState::Presenting);
}

// 28. RR-only CreateFeature(13): bit-31 sentinel (0x80000002) defaults to Preset F (6),
//     explicit hint overrides, and failed/null CreateFeature leaves state intact.
using fg_lifecycle_test::FakeNgxParamMap;
using fg_lifecycle_test::NgxHookCounts;

void TestNgxRrOnlyCreateAndGetInfo() {
    ResetAllTestState();
    fg_lifecycle_test::Ngx_ResetAllState();
    fg_lifecycle_test::Ngx_InstallFakeOriginals();

    int rr_handle = 0x13;
    void* out = nullptr;

    const FakeNgxParamMap::UIEntry rr_ui[] = {
        { "Width", 2228u },
        { "Height", 1253u },
        { "OutWidth", 3840u },
        { "OutHeight", 2160u },
    };
    const FakeNgxParamMap::IEntry rr_i_sentinel[] = {
        { "PerfQualityValue", 1 },
        { "RayReconstruction.Hint.Render.Preset.Balanced", static_cast<int>(0x80000002u) },
    };
    const FakeNgxParamMap params_sentinel{ rr_ui, 4, rr_i_sentinel, 2 };

    // Failed return code leaves state untouched.
    fg_lifecycle_test::Ngx_SetBehavior(0xBAD0000Cu, &rr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &params_sentinel, &out) == 0xBAD0000Cu);
    NGXDLSSInfo info = NGXHooks_GetInfo(false);
    CHECK(!info.available && !info.rr_active && !info.sr_active);

    // Success with null handle leaves state untouched.
    fg_lifecycle_test::Ngx_SetBehavior(1u, nullptr, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &params_sentinel, &out) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(!info.available && !info.rr_active && !info.sr_active);

    // CreateFeature(13) without resolution keeps available=false until dimensions arrive.
    const FakeNgxParamMap empty_params{};
    fg_lifecycle_test::Ngx_SetBehavior(1u, &rr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &empty_params, &out) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && !info.sr_active && !info.available && info.render_width == 0u && info.rr_preset == 6);

    // Valid RR-only CreateFeature(13) with 0x80000002 sentinel -> Preset F (6).
    fg_lifecycle_test::Ngx_SetBehavior(1u, &rr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &params_sentinel, &out) == 1u);
    CHECK(out == &rr_handle);
    info = NGXHooks_GetInfo(false);
    CHECK(info.available && info.rr_active && !info.sr_active);
    CHECK(info.render_width == 2228u && info.render_height == 1253u);
    CHECK(info.output_width == 3840u && info.output_height == 2160u);
    CHECK(info.quality_level == 1 && info.rr_preset == 6);

    // Explicit preset hint (e.g. 4 = Preset D) overrides default F.
    const FakeNgxParamMap::IEntry rr_i_explicit[] = {
        { "PerfQualityValue", 1 },
        { "RayReconstruction.Hint.Render.Preset.Balanced", 4 },
    };
    const FakeNgxParamMap params_explicit{ rr_ui, 4, rr_i_explicit, 2 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &params_explicit, &out) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && info.rr_preset == 4);

    // Failed CreateFeature(13) after valid RR leaves prior RR state untouched.
    fg_lifecycle_test::Ngx_SetBehavior(0xBAD0000Cu, &rr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &params_sentinel, &out) == 0xBAD0000Cu);
    info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && info.rr_preset == 4);
}

// 29. RR EvaluateFeature updates subrect resolution without OutWidth/OutHeight/PerfQualityValue,
//     avoids false DLAA when subrect is omitted, ignores FG handle, and preserves sr_preset.
void TestNgxRrEvaluateUpdatesResAndPreservesSrPreset() {
    ResetAllTestState();
    fg_lifecycle_test::Ngx_ResetAllState();
    fg_lifecycle_test::Ngx_InstallFakeOriginals();

    int sr_handle = 0x01;
    int rr_handle = 0x13;
    int fg_handle = 0x11;
    void* out = nullptr;

    const FakeNgxParamMap::UIEntry sr_ui[] = {
        { "Width", 1920u }, { "Height", 823u },
        { "OutWidth", 3840u }, { "OutHeight", 1646u },
    };
    const FakeNgxParamMap::IEntry sr_i[] = {
        { "PerfQualityValue", 0 },
        { "DLSS.Hint.Render.Preset.Performance", 13 },
    };
    const FakeNgxParamMap sr_params{ sr_ui, 4, sr_i, 2 };
    fg_lifecycle_test::Ngx_SetBehavior(1u, &sr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(1, &sr_params, &out) == 1u);

    const FakeNgxParamMap::UIEntry rr_ui[] = {
        { "Width", 2228u }, { "Height", 1253u },
        { "OutWidth", 3840u }, { "OutHeight", 2160u },
    };
    const FakeNgxParamMap::IEntry rr_i[] = {
        { "PerfQualityValue", 1 },
        { "RayReconstruction.Hint.Render.Preset.Balanced", static_cast<int>(0x80000002u) },
    };
    const FakeNgxParamMap rr_params{ rr_ui, 4, rr_i, 2 };
    fg_lifecycle_test::Ngx_SetBehavior(1u, &rr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &rr_params, &out) == 1u);

    // EvaluateFeature(rr_handle) with subrect only (no OutWidth/OutHeight/PerfQualityValue).
    const FakeNgxParamMap::UIEntry eval_subrect_ui[] = {
        { "DLSS.Render.Subrect.Dimensions.Width", 1920u },
        { "DLSS.Render.Subrect.Dimensions.Height", 1080u },
    };
    const FakeNgxParamMap eval_subrect{ eval_subrect_ui, 2, nullptr, 0 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&rr_handle, &eval_subrect) == 1u);
    NGXDLSSInfo info = NGXHooks_GetInfo(false);
    CHECK(info.available && info.rr_active && !info.sr_active);
    CHECK(info.render_width == 1920u && info.render_height == 1080u);
    CHECK(info.output_width == 3840u && info.output_height == 2160u);
    CHECK(info.quality_level == 1 && info.rr_preset == 6 && info.sr_preset == 13);

    // Missing subrect with Width/Height=3840x2160 must NOT trigger false DLAA.
    const FakeNgxParamMap::UIEntry eval_no_subrect_ui[] = {
        { "Width", 3840u }, { "Height", 2160u },
    };
    const FakeNgxParamMap eval_no_subrect{ eval_no_subrect_ui, 2, nullptr, 0 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&rr_handle, &eval_no_subrect) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.render_width == 1920u && info.render_height == 1080u && !info.dlaa);

    // Unrelated FG handle EvaluateFeature must be ignored.
    const FakeNgxParamMap::UIEntry fg_ui[] = {
        { "DLSS.Render.Subrect.Dimensions.Width", 640u },
        { "DLSS.Render.Subrect.Dimensions.Height", 360u },
    };
    const FakeNgxParamMap fg_eval{ fg_ui, 2, nullptr, 0 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&fg_handle, &fg_eval) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && info.render_width == 1920u && info.render_height == 1080u);
    CHECK(info.rr_preset == 6 && info.sr_preset == 13);
}

// 30. Live SR <-> RR <-> SR switching at identical resolution & quality plus pointer reuse.
void TestNgxSwitchSrRrSrLive() {
    ResetAllTestState();
    fg_lifecycle_test::Ngx_ResetAllState();
    fg_lifecycle_test::Ngx_InstallFakeOriginals();

    int sr_handle = 0x01;
    int rr_handle = 0x13;
    void* out = nullptr;

    const FakeNgxParamMap::UIEntry ui[] = {
        { "Width", 2228u }, { "Height", 1253u },
        { "OutWidth", 3840u }, { "OutHeight", 2160u },
        { "DLSS.Render.Subrect.Dimensions.Width", 2228u },
        { "DLSS.Render.Subrect.Dimensions.Height", 1253u },
    };
    const FakeNgxParamMap::IEntry sr_i[] = {
        { "PerfQualityValue", 1 },
        { "DLSS.Hint.Render.Preset.Balanced", 11 },
    };
    const FakeNgxParamMap::IEntry rr_i[] = {
        { "PerfQualityValue", 1 },
        { "RayReconstruction.Hint.Render.Preset.Balanced", static_cast<int>(0x80000002u) },
    };
    const FakeNgxParamMap sr_params{ ui, 6, sr_i, 2 };
    const FakeNgxParamMap rr_params{ ui, 6, rr_i, 2 };

    fg_lifecycle_test::Ngx_SetBehavior(1u, &sr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(1, &sr_params, &out) == 1u);
    fg_lifecycle_test::Ngx_SetBehavior(1u, &rr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &rr_params, &out) == 1u);
    NGXDLSSInfo info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && !info.sr_active && info.rr_preset == 6 && info.sr_preset == 11);

    // Evaluate SR handle at identical 2228x1253 Balanced -> switches back to SR.
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&sr_handle, &sr_params) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(!info.rr_active && info.sr_active && info.sr_preset == 11);

    // Evaluate RR handle at identical 2228x1253 Balanced -> switches back to RR.
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&rr_handle, &rr_params) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && !info.sr_active && info.rr_preset == 6 && info.sr_preset == 11);

    // Pointer reuse: CreateFeature(13) returning same address as sr_handle stays classified as RR.
    fg_lifecycle_test::Ngx_SetBehavior(1u, &sr_handle, false);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(13, &rr_params, &out) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && !info.sr_active);
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&sr_handle, &sr_params) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && !info.sr_active);

    // Pointer reuse reversed: CreateFeature(1) returning same address reclassifies as SR.
    CHECK(fg_lifecycle_test::Ngx_CallD3D12CreateWithParams(1, &sr_params, &out) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(!info.rr_active && info.sr_active);
}

// 31. Split-module (SR -> RR -> late Dispatcher) install, nested re-entrancy guard,
//     duplicate-target handling, and NGXHooks_Shutdown() full reset.
void TestNgxSplitModuleAndLateDispatcherInstall() {
    ResetAllTestState();
    fg_lifecycle_test::Ngx_ResetAllState();
    NGXHooks_Init();

    // Phase 1: only nvngx_dlss.dll present -> hooks SR (4 targets), HasInstalled() == false.
    fg_lifecycle_test::Ngx_SetTestModules(false, true, false, false);
    NGXHooks_TryInstall();
    NgxHookCounts c = fg_lifecycle_test::Ngx_GetHookCounts();
    CHECK(c.hook_count == 4 && c.sr_role_d3d12_published && !c.rr_role_d3d12_published && !c.disp_role_d3d12_published);
    CHECK(!c.dispatcher_installed);

    // Phase 2: nvngx_dlssd.dll loads -> hooks RR (8 total), HasInstalled() == false.
    fg_lifecycle_test::Ngx_SetTestModules(false, true, true, false);
    NGXHooks_TryInstall();
    c = fg_lifecycle_test::Ngx_GetHookCounts();
    CHECK(c.hook_count == 8 && c.sr_role_d3d12_published && c.rr_role_d3d12_published && !c.disp_role_d3d12_published);
    CHECK(!c.dispatcher_installed);

    // Phase 3: _nvngx.dll loads -> hooks Dispatcher (12 total), HasInstalled() == true.
    fg_lifecycle_test::Ngx_SetTestModules(true, true, true, false);
    NGXHooks_TryInstall();
    c = fg_lifecycle_test::Ngx_GetHookCounts();
    CHECK(c.hook_count == 12 && c.disp_role_d3d12_published && c.dispatcher_installed);

    // Phase 4: nested Dispatcher -> SR calls must NOT double-extract or flip RR back to SR.
    int rr_handle = 0x13;
    void* out = nullptr;
    const FakeNgxParamMap::UIEntry rr_ui[] = {
        { "Width", 2228u }, { "Height", 1253u },
        { "OutWidth", 3840u }, { "OutHeight", 2160u },
        { "DLSS.Render.Subrect.Dimensions.Width", 2228u },
        { "DLSS.Render.Subrect.Dimensions.Height", 1253u },
    };
    const FakeNgxParamMap::IEntry rr_i[] = {
        { "PerfQualityValue", 1 },
        { "RayReconstruction.Hint.Render.Preset.Balanced", static_cast<int>(0x80000002u) },
    };
    const FakeNgxParamMap rr_params{ rr_ui, 6, rr_i, 2 };
    fg_lifecycle_test::Ngx_SetBehavior(1u, &rr_handle, false);
    fg_lifecycle_test::Ngx_EnableNestedDispatcherForward(true);
    fg_lifecycle_test::Ngx_ResetCallCounters();

    CHECK(fg_lifecycle_test::Ngx_InvokeInstalledDispatcherCreate(13, &rr_params, &out) == 1u);
    CHECK(fg_lifecycle_test::Ngx_GetOuterCreateCalls() == 1 && fg_lifecycle_test::Ngx_GetInnerCreateCalls() == 1);
    NGXDLSSInfo info = NGXHooks_GetInfo(false);
    CHECK(info.available && info.rr_active && !info.sr_active && info.rr_preset == 6 && info.sr_preset == -1);
    CHECK(info.render_width == 2228u && info.render_height == 1253u);

    CHECK(fg_lifecycle_test::Ngx_InvokeInstalledDispatcherEval(&rr_handle, &rr_params) == 1u);
    CHECK(fg_lifecycle_test::Ngx_GetOuterEvalCalls() == 1 && fg_lifecycle_test::Ngx_GetInnerEvalCalls() == 1);
    info = NGXHooks_GetInfo(false);
    CHECK(info.rr_active && !info.sr_active && info.rr_preset == 6 && info.sr_preset == -1);
    CHECK(info.render_width == 2228u && info.render_height == 1253u && info.quality_level == 1);

    // Phase 6: full shutdown removes all 12 hooks and clears all state.
    CHECK(NGXHooks_Shutdown());
    c = fg_lifecycle_test::Ngx_GetHookCounts();
    CHECK(c.hook_count == 0 && c.remove_hook_calls == 12 && !c.dispatcher_installed);
    CHECK(!c.sr_role_d3d12_published && !c.rr_role_d3d12_published && !c.disp_role_d3d12_published);
    info = NGXHooks_GetInfo(false);
    CHECK(!info.available && !info.rr_active && !info.sr_active && info.render_width == 0 && info.rr_preset == -1);

    // Phase 5: duplicate-target case where _nvngx.dll aliases SR's addresses.
    fg_lifecycle_test::Ngx_ResetAllState();
    NGXHooks_Init();
    fg_lifecycle_test::Ngx_SetTestModules(false, true, false, false);
    NGXHooks_TryInstall();
    c = fg_lifecycle_test::Ngx_GetHookCounts();
    CHECK(c.hook_count == 4 && c.create_hook_calls == 4 && c.pin_target_calls == 4 && !c.dispatcher_installed);

    fg_lifecycle_test::Ngx_SetTestModules(true, true, false, true);
    NGXHooks_TryInstall();
    c = fg_lifecycle_test::Ngx_GetHookCounts();
    CHECK(c.hook_count == 4 && c.create_hook_calls == 4 && c.pin_target_calls == 4 && c.dispatcher_installed);

    // Repeated 250 ms worker tick must not re-pin already-covered targets.
    NGXHooks_TryInstall();
    c = fg_lifecycle_test::Ngx_GetHookCounts();
    CHECK(c.hook_count == 4 && c.create_hook_calls == 4 && c.pin_target_calls == 4 && c.dispatcher_installed);

    fg_lifecycle_test::Ngx_ResetAllState();
    fg_lifecycle_test::Ngx_InstallFakeOriginals();
}

// 32. Late-hook EvaluateFeature adopts SR and updates resolution even when PerfQualityValue
//     is omitted, while still filtering FG (0x0 subrect) and out-of-range quality values.
void TestNgxLateHookEvalWithoutQuality() {
    ResetAllTestState();
    fg_lifecycle_test::Ngx_ResetAllState();
    fg_lifecycle_test::Ngx_InstallFakeOriginals();

    int sr_handle = 0x21;
    int other_handle = 0x22;

    const FakeNgxParamMap::UIEntry eval1_ui[] = {
        { "DLSS.Render.Subrect.Dimensions.Width", 1920u },
        { "DLSS.Render.Subrect.Dimensions.Height", 1080u },
        { "OutWidth", 3840u },
        { "OutHeight", 2160u },
    };
    const FakeNgxParamMap eval1{ eval1_ui, 4, nullptr, 0 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&sr_handle, &eval1) == 1u);
    NGXDLSSInfo info = NGXHooks_GetInfo(false);
    CHECK(info.available && info.sr_active && !info.rr_active);
    CHECK(info.render_width == 1920u && info.render_height == 1080u);
    CHECK(info.output_width == 3840u && info.output_height == 2160u);
    CHECK(info.quality_level == -1);

    // Second EvaluateFeature on the same handle updates resolution without clobbering quality.
    const FakeNgxParamMap::UIEntry eval2_ui[] = {
        { "DLSS.Render.Subrect.Dimensions.Width", 2560u },
        { "DLSS.Render.Subrect.Dimensions.Height", 1440u },
    };
    const FakeNgxParamMap eval2{ eval2_ui, 2, nullptr, 0 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&sr_handle, &eval2) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.available && info.sr_active && !info.rr_active);
    CHECK(info.render_width == 2560u && info.render_height == 1440u && info.quality_level == -1);

    // Unrelated handle is ignored once sr_handle is adopted.
    const FakeNgxParamMap::UIEntry other_ui[] = {
        { "DLSS.Render.Subrect.Dimensions.Width", 640u },
        { "DLSS.Render.Subrect.Dimensions.Height", 360u },
    };
    const FakeNgxParamMap::IEntry other_i[] = { { "PerfQualityValue", 0 } };
    const FakeNgxParamMap other_eval{ other_ui, 2, other_i, 1 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&other_handle, &other_eval) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(info.render_width == 2560u && info.render_height == 1440u && info.quality_level == -1);

    // Fresh state: FG-like 0x0 subrect must NOT adopt.
    fg_lifecycle_test::Ngx_ResetAllState();
    fg_lifecycle_test::Ngx_InstallFakeOriginals();
    const FakeNgxParamMap::UIEntry fg_ui[] = {
        { "Width", 3840u }, { "Height", 2160u },
    };
    const FakeNgxParamMap fg_eval{ fg_ui, 2, nullptr, 0 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&other_handle, &fg_eval) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(!info.available && !info.sr_active && !info.rr_active);

    // Fresh state: out-of-range PerfQualityValue must NOT adopt.
    const FakeNgxParamMap::IEntry bad_q_i[] = { { "PerfQualityValue", 99 } };
    const FakeNgxParamMap bad_q_eval{ eval1_ui, 4, bad_q_i, 1 };
    CHECK(fg_lifecycle_test::Ngx_CallD3D12Eval(&other_handle, &bad_q_eval) == 1u);
    info = NGXHooks_GetInfo(false);
    CHECK(!info.available && !info.sr_active && !info.rr_active);
}

} // namespace

int main() {
    TestNgxCreationAndTeardownRace();
    TestAiOnlyFgOffRecoveryAndLostEvidence(true);  // VRR
    TestAiOnlyFgOffRecoveryAndLostEvidence(false); // Fixed refresh
    TestDmfgColdPassthroughAiBootstrap();
    TestTeardownIsolationAndSmoothMotionCapture();
    TestManualDmfgStartupOff();
    TestCompatLateNgxInferenceRearm();
    TestCaseA_CpuOnlyReportThenSameFrameGpuCompletion();
    TestCaseB_TeardownGenerationOrderingBothSides();
    TestFeedbackOverlappingCommitAndPreClearDelayedReport();
    TestCaseCD_CompatAiOnlyMissingReportsAndPause();
    TestCaseE_ForzaLikeSequence();
    TestFixedDriverLimiterFallbackSinglePoll();
    TestCompatLiveAiMultipliersAndRouteEligibility();
    TestCompatLateNgxDuringZeroAiPause();
    for (bool compat : {false, true}) {
        TestNgxInferenceAcrossModeToggle(compat, false);
        TestNgxInferenceAcrossModeToggle(compat, true);
    }
    TestFeedbackZeroPartialPositiveAndGenFloorIndependence();
    TestCompatNgxMissingAiAfterPauseDoesNotResurrect();
    TestAiPublicationRevalidationAndContendedResolution();
    TestSoftResetPreservesPostRequestDurationSlots();
    TestGetState1xPreservedAfterAiExpiry();
    TestConcurrentPublishLockedMidWriteCoherence();
    TestProducerResetDuringDivisorSyncCoherence();
    TestGetState1xBeforeAiExpiryCommitsPackedFacts();
    TestNew2xStatementNeverTriggersFgOffCap();
    TestLateStage1ProducerResetReconcilesRouteAndCache();
    TestSameProducerPositiveThenZeroPreservesAiHistory();
    TestPostVerifyProducerResetDoesNotLatchHistory();
    TestBoundedAiValidation();
    TestPackedOnlyFactUpdateDoesNotBlockPresent();
    TestCompatModeToggleClearsStaleStatementAndCancelsDeferredInference();
    TestNgxRrOnlyCreateAndGetInfo();
    TestNgxRrEvaluateUpdatesResAndPreservesSrPreset();
    TestNgxSwitchSrRrSrLive();
    TestNgxSplitModuleAndLateDispatcherInstall();
    TestNgxLateHookEvalWithoutQuality();
    std::puts("FG lifecycle production integration tests passed");
    return 0;
}
