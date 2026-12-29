// NGX hook system — intercepts DLSS CreateFeature/EvaluateFeature
// Ported from Ultra-Limiter ul_ngx_res.cpp. DX11 + DX12 only.
// Read-only: all calls forwarded to originals unmodified.

#include "ngx_hooks.h"
#include "hooks.h"
#include "streamline_hooks.h"
#include "swapchain_manager.h"
#include "flush.h"
#include "runtime_lifecycle.h"
#include "logger.h"
#include <Windows.h>
#include <MinHook.h>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>

// ── NGX types ──

struct NVSDK_NGX_Handle;
using NVSDK_NGX_Result = unsigned int;
#define NGX_SUCCEED(x) ((x) == 0x1)

// Feature IDs — from nvsdk_ngx_defs.h
static constexpr unsigned int NGX_Feature_SuperSampling = 1;       // DLSS Super Resolution
static constexpr unsigned int NGX_Feature_FrameGeneration = 11;    // DLSS Frame Generation
static constexpr unsigned int NGX_Feature_RayReconstruction = 13;  // DLSS Ray Reconstruction

// ── NVSDK_NGX_Parameter vtable access ──
// Vtable layout (from nvsdk_ngx.h, stable across all NGX versions):
//   [11] Get(const char*, int*)           — __thiscall
//   [12] Get(const char*, unsigned int*)  — __thiscall

static NVSDK_NGX_Result NGX_GetUI(void* params, const char* name, unsigned int* out) {
    if (!params || !name || !out) return 0xBAD00000;
    *out = 0;
    __try {
        void** vtable = *reinterpret_cast<void***>(params);
        using Fn = NVSDK_NGX_Result(__thiscall*)(void*, const char*, unsigned int*);
        auto fn = reinterpret_cast<Fn>(vtable[12]);
        return fn(params, name, out);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return 0xBAD00000;
    }
}

static NVSDK_NGX_Result NGX_GetI(void* params, const char* name, int* out) {
    if (!params || !name || !out) return 0xBAD00000;
    *out = 0;  // Zero-init so failed calls don't leave garbage
    __try {
        void** vtable = *reinterpret_cast<void***>(params);
        using Fn = NVSDK_NGX_Result(__thiscall*)(void*, const char*, int*);
        auto fn = reinterpret_cast<Fn>(vtable[11]);
        return fn(params, name, out);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return 0xBAD00000;
    }
}

// ── State ──

static std::atomic<uint32_t> s_render_w{0};
static std::atomic<uint32_t> s_render_h{0};
static std::atomic<uint32_t> s_out_w{0};
static std::atomic<uint32_t> s_out_h{0};
static std::atomic<int>      s_quality{-1};
static std::atomic<bool>     s_sr_active{false};
static std::atomic<bool>     s_ray_reconstruction{false};

// Preset hints
static std::atomic<int>      s_sr_preset{-1};
static std::atomic<int>      s_rr_preset{-1};

// FG CreateFeature creation & cooldown state — single generation-gated QPC
// timestamp (0 = not created in current lifetime, >0 = created & cooldown start).
// Serialized under s_fg_state_lock only on cold CreateFeature(11) completion
// and full swapchain teardown clear; readers stay lock-free.
static SRWLOCK s_fg_state_lock = SRWLOCK_INIT;
static FgGenerationTimestamp s_fg_create_state;
static constexpr double FG_CREATE_COOLDOWN_US = 3000000.0;  // 3 seconds

// Handle tracking — separate slots for SR and RR so live switching and
// non-SR/RR handle filtering (e.g. FG) work without clobbering either.
static std::atomic<void*> s_dlss_sr_handle{nullptr};
static std::atomic<void*> s_dlss_rr_handle{nullptr};

// Constant-initialized TLS re-entrancy guards so nested Dispatcher -> SR/RR
// calls never double-extract parameters, double-log, or misclassify RR as SR.
static thread_local uint32_t t_ngx_create_depth = 0;
static thread_local uint32_t t_ngx_eval_depth = 0;

struct NgxDepthGuard {
    uint32_t& depth;
    explicit NgxDepthGuard(uint32_t& d) noexcept : depth(d) { ++depth; }
    ~NgxDepthGuard() { --depth; }
};

// ── Frame Generation creation tracking ──

static void RecordFGFeatureCreated(unsigned int feature_id, uint64_t sampled_generation) {
    LARGE_INTEGER qpc_now;
    QueryPerformanceCounter(&qpc_now);
    const int64_t ts = qpc_now.QuadPart > 0 ? qpc_now.QuadPart : 1;

    AcquireSRWLockExclusive(&s_fg_state_lock);
    const bool published = s_fg_create_state.TryPublishLocked(sampled_generation, ts);
    ReleaseSRWLockExclusive(&s_fg_state_lock);
    if (!published) return;

    // Don't set fg_presenting immediately from CreateFeature — doing so
    // before the FG pipeline has initialized can interfere with pacing and
    // prevent FG from ever starting (LEGO Batman, Clair Obscur Steam).
    // Instead, let the deferred inference in streamline_hooks.cpp handle it
    // (the deferred inference promotes after a timeout if GetState never
    // confirms). This preserves Horizon Remastered support (which never
    // calls GetState) while not breaking games that need time to init FG.
    static std::atomic<bool> s_fg_first_create{true};
    if (s_fg_first_create.exchange(false, std::memory_order_relaxed)) {
        LOG_INFO("NGX: DLSS Frame Generation created (feature=%u) — deferring presenting", feature_id);
    }

    // Only log once per second to avoid flooding in games that call
    // CreateFeature(FG) every frame.
    static std::atomic<int64_t> s_last_fg_log_qpc{0};
    static const int64_t freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    const int64_t last_log = s_last_fg_log_qpc.load(std::memory_order_relaxed);
    const double since_last_log = (last_log > 0 && freq > 0)
        ? static_cast<double>(ts - last_log) * 1000.0 /
          static_cast<double>(freq)
        : 999999.0;
    if (since_last_log > 1000.0) {
        s_last_fg_log_qpc.store(ts, std::memory_order_relaxed);
        LOG_INFO("NGX: DLSS Frame Generation created (feature=%u)", feature_id);
    }
}

// ── Shared parameter helpers ──

static const char* QualityModeName(int quality) noexcept {
    switch (quality) {
        case 0:  return "Performance";
        case 1:  return "Balanced";
        case 2:  return "Quality";
        case 3:  return "Ultra Performance";
        case 4:  return "Ultra Quality";
        case 5:  return "DLAA";
        default: return "Unknown";
    }
}

static const char* PresetHintKey(int quality, bool is_rr) noexcept {
    if (is_rr) {
        switch (quality) {
            case 0:  return "RayReconstruction.Hint.Render.Preset.Performance";
            case 1:  return "RayReconstruction.Hint.Render.Preset.Balanced";
            case 2:  return "RayReconstruction.Hint.Render.Preset.Quality";
            case 3:  return "RayReconstruction.Hint.Render.Preset.UltraPerformance";
            case 4:  return "RayReconstruction.Hint.Render.Preset.UltraQuality";
            case 5:  return "RayReconstruction.Hint.Render.Preset.DLAA";
            default: return nullptr;
        }
    }
    switch (quality) {
        case 0:  return "DLSS.Hint.Render.Preset.Performance";
        case 1:  return "DLSS.Hint.Render.Preset.Balanced";
        case 2:  return "DLSS.Hint.Render.Preset.Quality";
        case 3:  return "DLSS.Hint.Render.Preset.UltraPerformance";
        case 4:  return "DLSS.Hint.Render.Preset.UltraQuality";
        case 5:  return "DLSS.Hint.Render.Preset.DLAA";
        default: return nullptr;
    }
}

static int DefaultPresetForQuality(int quality, bool is_rr) noexcept {
    if (is_rr) return 6;  // DLSS 310.9+ RR default fallback: Preset F
    switch (quality) {
        case 0:  return 13;  // Performance -> M
        case 1:  return 11;  // Balanced -> K
        case 2:  return 11;  // Quality -> K
        case 3:  return 12;  // Ultra Performance -> L
        case 4:  return 11;  // Ultra Quality -> K
        case 5:  return 11;  // DLAA -> K
        default: return -1;
    }
}

static int ReadPresetHint(void* params, int quality, bool is_rr, int fallback_existing) {
    int preset = -1;
    const char* preset_key = PresetHintKey(quality, is_rr);
    if (params && preset_key) {
        __try {
            int tmp = 0;
            const NVSDK_NGX_Result r = NGX_GetI(params, preset_key, &tmp);
            // Bit 31 sentinel values (e.g. 0x80000002) read negative via signed GetI
            // and are cleanly ignored here.
            if (NGX_SUCCEED(r) && tmp > 0 && tmp <= 26) {
                preset = tmp;
            }
        } __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (preset > 0) return preset;
    if (is_rr) return fallback_existing > 0 ? fallback_existing : DefaultPresetForQuality(quality, true);
    return DefaultPresetForQuality(quality, false);
}

struct DlssCreateParams {
    bool has_res = false;
    unsigned int w = 0;
    unsigned int h = 0;
    unsigned int ow = 0;
    unsigned int oh = 0;
    int quality = -1;
    int preset = -1;
};

static DlssCreateParams ReadCreateParams(void* params, bool is_rr) {
    DlssCreateParams snap{};
    if (!params) return snap;

    unsigned int w = 0, h = 0, ow = 0, oh = 0;
    int quality = -1;
    bool ok = true;
    __try {
        // Streamline sets Width/Height to output resolution and uses
        // DLSS.Render.Subrect.Dimensions for actual render resolution.
        NGX_GetUI(params, "DLSS.Render.Subrect.Dimensions.Width", &w);
        NGX_GetUI(params, "DLSS.Render.Subrect.Dimensions.Height", &h);

        // Fall back to standard Width/Height on CreateFeature
        if (w == 0 || h == 0) {
            NGX_GetUI(params, "Width", &w);
            NGX_GetUI(params, "Height", &h);
        }

        NGX_GetUI(params, "OutWidth", &ow);
        NGX_GetUI(params, "OutHeight", &oh);
        int tmp_q = -1;
        if (NGX_SUCCEED(NGX_GetI(params, "PerfQualityValue", &tmp_q)))
            quality = tmp_q;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (!ok) {
        LOG_WARN("NGX: exception reading DLSS %s params", is_rr ? "RR" : "SR");
        return snap;
    }

    snap.w = w;
    snap.h = h;
    snap.ow = ow;
    snap.oh = oh;
    snap.quality = quality;
    snap.has_res = (w > 0 && h > 0);
    snap.preset = ReadPresetHint(params, quality, is_rr, 0);
    return snap;
}

static void LogUnknownFeatureOnce(unsigned int feature_id) {
    static std::atomic<uint32_t> s_seen{0};
    if (feature_id < 32) {
        const uint32_t bit = 1u << feature_id;
        if (!(s_seen.fetch_or(bit, std::memory_order_relaxed) & bit)) {
            LOG_INFO("NGX: CreateFeature called with feature=%u", feature_id);
        }
    }
}

static void CommitCreateParams(unsigned int feature_id, const DlssCreateParams& snap, void* handle) {
    if (!handle) return;

    if (feature_id == NGX_Feature_RayReconstruction) {
        // Guard allocator pointer reuse without clearing a live distinct SR handle.
        if (s_dlss_sr_handle.load(std::memory_order_acquire) == handle) {
            s_dlss_sr_handle.store(nullptr, std::memory_order_release);
        }
        s_dlss_rr_handle.store(handle, std::memory_order_release);
        s_ray_reconstruction.store(true, std::memory_order_relaxed);
        s_sr_active.store(false, std::memory_order_relaxed);

        if (snap.has_res) {
            s_render_w.store(snap.w, std::memory_order_relaxed);
            s_render_h.store(snap.h, std::memory_order_relaxed);
            if (snap.ow > 0) s_out_w.store(snap.ow, std::memory_order_relaxed);
            if (snap.oh > 0) s_out_h.store(snap.oh, std::memory_order_relaxed);
            if (snap.quality >= 0) s_quality.store(snap.quality, std::memory_order_relaxed);
        }
        const int rr_preset = snap.preset > 0 ? snap.preset : 6;
        s_rr_preset.store(rr_preset, std::memory_order_relaxed);

        if (snap.has_res) {
            LOG_INFO("NGX: DLSS RR created — %ux%u -> %ux%u (%s, quality=%d, preset=%d)",
                     snap.w, snap.h, snap.ow, snap.oh,
                     QualityModeName(snap.quality), snap.quality, rr_preset);
        } else {
            LOG_INFO("NGX: DLSS Ray Reconstruction created (feature=%u, preset=%d)",
                     feature_id, rr_preset);
        }
        return;
    }

    if (feature_id == NGX_Feature_SuperSampling) {
        // Guard allocator pointer reuse without clearing a live distinct RR handle.
        if (s_dlss_rr_handle.load(std::memory_order_acquire) == handle) {
            s_dlss_rr_handle.store(nullptr, std::memory_order_release);
        }
        s_dlss_sr_handle.store(handle, std::memory_order_release);
        s_ray_reconstruction.store(false, std::memory_order_relaxed);
        s_sr_active.store(true, std::memory_order_relaxed);
        s_rr_preset.store(-1, std::memory_order_relaxed);

        if (snap.has_res) {
            s_render_w.store(snap.w, std::memory_order_relaxed);
            s_render_h.store(snap.h, std::memory_order_relaxed);
            s_out_w.store(snap.ow, std::memory_order_relaxed);
            s_out_h.store(snap.oh, std::memory_order_relaxed);
            s_quality.store(snap.quality, std::memory_order_relaxed);
            s_sr_preset.store(snap.preset, std::memory_order_relaxed);
            LOG_INFO("NGX: DLSS SR created — %ux%u -> %ux%u (%s, quality=%d, preset=%d)",
                     snap.w, snap.h, snap.ow, snap.oh,
                     QualityModeName(snap.quality), snap.quality, snap.preset);
        } else {
            LOG_INFO("NGX: DLSS SR created (feature=%u, no resolution params)", feature_id);
        }
    }
}

// ── EvaluateFeature parameter update ──

static void UpdateDlssParamsFromEval(void* params, void* handle) {
    if (!handle || !params) return;

    void* sr_handle = s_dlss_sr_handle.load(std::memory_order_acquire);
    void* rr_handle = s_dlss_rr_handle.load(std::memory_order_acquire);
    const bool is_rr = (rr_handle && handle == rr_handle);
    const bool is_sr = (sr_handle && handle == sr_handle);
    if (!is_rr && !is_sr) {
        // Ignore FG or unrelated handles when either SR or RR handle is tracked.
        if (sr_handle || rr_handle) return;
    }

    unsigned int w = 0, h = 0, ow = 0, oh = 0;
    int quality = -1;
    bool has_quality = false;

    __try {
        NGX_GetUI(params, "DLSS.Render.Subrect.Dimensions.Width", &w);
        NGX_GetUI(params, "DLSS.Render.Subrect.Dimensions.Height", &h);
        // Don't fall back to Width/Height — in Streamline games those are the
        // OUTPUT resolution, not render. Accepting them causes render==output
        // which triggers false DLAA detection. Only update render when the
        // actual subrect dimensions are present.
        NGX_GetUI(params, "OutWidth", &ow);
        NGX_GetUI(params, "OutHeight", &oh);
        int tmp_q = -1;
        if (NGX_SUCCEED(NGX_GetI(params, "PerfQualityValue", &tmp_q))) {
            quality = tmp_q;
            has_quality = true;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return;
    }

    if (w == 0 || h == 0) {
        // Subrect dimensions not available — still update quality/output if present,
        // but don't touch render resolution.
        if (ow > 0) s_out_w.store(ow, std::memory_order_relaxed);
        if (oh > 0) s_out_h.store(oh, std::memory_order_relaxed);
        if (has_quality && quality >= 0) {
            int prev_q = s_quality.load(std::memory_order_relaxed);
            if (quality != prev_q) {
                s_quality.store(quality, std::memory_order_relaxed);
                LOG_INFO("NGX: DLSS quality updated (no render res) — quality=%d", quality);
            }
        }
        return;
    }

    // Late adoption: if neither handle is known (missed CreateFeature), adopt as SR.
    // Non-zero DLSS.Render.Subrect.Dimensions already filters out FG; allow omitted
    // PerfQualityValue while still rejecting out-of-range values when provided.
    bool adopted_sr = false;
    if (!is_rr && !is_sr) {
        if (!has_quality || (quality >= 0 && quality <= 5)) {
            void* expected = nullptr;
            if (s_dlss_sr_handle.compare_exchange_strong(
                    expected,
                    handle,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                adopted_sr = true;
                LOG_INFO("NGX: DLSS SR handle adopted from EvaluateFeature (late hook)");
            } else {
                return;
            }
        } else {
            return;
        }
    }

    bool mode_changed = false;
    if (is_rr) {
        mode_changed = !s_ray_reconstruction.exchange(true, std::memory_order_relaxed);
        if (mode_changed) {
            s_sr_active.store(false, std::memory_order_relaxed);
        }
    } else if (is_sr || adopted_sr) {
        mode_changed = s_ray_reconstruction.exchange(false, std::memory_order_relaxed);
        const bool was_sr = s_sr_active.exchange(true, std::memory_order_relaxed);
        if (!was_sr) mode_changed = true;
    }

    const uint32_t prev_w = s_render_w.load(std::memory_order_relaxed);
    const uint32_t prev_h = s_render_h.load(std::memory_order_relaxed);
    const int prev_q = s_quality.load(std::memory_order_relaxed);

    const bool res_changed = (w != prev_w || h != prev_h);
    const bool qual_changed = (has_quality && quality >= 0 && quality != prev_q);

    if (!res_changed && !qual_changed && !mode_changed) return;

    s_render_w.store(w, std::memory_order_relaxed);
    s_render_h.store(h, std::memory_order_relaxed);
    if (ow > 0) s_out_w.store(ow, std::memory_order_relaxed);
    if (oh > 0) s_out_h.store(oh, std::memory_order_relaxed);
    if (has_quality && quality >= 0) s_quality.store(quality, std::memory_order_relaxed);

    const int effective_quality = (has_quality && quality >= 0) ? quality : prev_q;
    int preset = -1;
    if (is_rr) {
        preset = ReadPresetHint(params, effective_quality, true, s_rr_preset.load(std::memory_order_relaxed));
        if (preset > 0) {
            s_rr_preset.store(preset, std::memory_order_relaxed);
        }
    } else {
        preset = ReadPresetHint(params, effective_quality, false, 0);
        if (preset > 0) {
            s_sr_preset.store(preset, std::memory_order_relaxed);
        }
    }

    LOG_INFO("NGX: DLSS %s updated — %ux%u -> %ux%u (%s, quality=%d, preset=%d)",
             is_rr ? "RR" : "SR",
             w, h, ow, oh, QualityModeName(effective_quality), effective_quality, preset);
}

// ── Role x Slot tables & detours ──

enum class NGXHookRole : uint8_t {
    Dispatcher = 0,  // _nvngx.dll, nvngx.dll (sees SR=1, FG=11, RR=13)
    SR = 1,          // nvngx_dlss.dll, _nvngx_dlss.dll
    RR = 2,          // nvngx_dlssd.dll, _nvngx_dlssd.dll
    Count = 3,
};

enum class NGXHookSlot : uint8_t {
    D3D12Create = 0,
    D3D12Evaluate = 1,
    D3D11Create = 2,
    D3D11Evaluate = 3,
    Count = 4,
};

static constexpr size_t kRoleCount = static_cast<size_t>(NGXHookRole::Count);

using NGX_D3D12_CreateFeature_fn = NVSDK_NGX_Result(__cdecl*)(
    void* cmd_list, unsigned int feature, void* params, NVSDK_NGX_Handle** handle);
using NGX_D3D12_EvaluateFeature_fn = NVSDK_NGX_Result(__cdecl*)(
    void* cmd_list, void* handle, void* params, void* callback);
using NGX_D3D11_CreateFeature_fn = NVSDK_NGX_Result(__cdecl*)(
    void* dev_ctx, unsigned int feature, void* params, NVSDK_NGX_Handle** handle);
using NGX_D3D11_EvaluateFeature_fn = NVSDK_NGX_Result(__cdecl*)(
    void* dev_ctx, void* handle, void* params, void* callback);

static std::array<std::atomic<NGX_D3D12_CreateFeature_fn>, kRoleCount> s_orig_d3d12_create{};
static std::array<std::atomic<NGX_D3D12_EvaluateFeature_fn>, kRoleCount> s_orig_d3d12_eval{};
static std::array<std::atomic<NGX_D3D11_CreateFeature_fn>, kRoleCount> s_orig_d3d11_create{};
static std::array<std::atomic<NGX_D3D11_EvaluateFeature_fn>, kRoleCount> s_orig_d3d11_eval{};

static NVSDK_NGX_Result InvokeD3D12Create(
    NGX_D3D12_CreateFeature_fn original,
    void* command_list,
    unsigned int feature,
    void* params,
    NVSDK_NGX_Handle** handle) noexcept
{
    __try { return original(command_list, feature, params, handle); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return 0xBAD00000; }
}

static NVSDK_NGX_Result InvokeD3D12Evaluate(
    NGX_D3D12_EvaluateFeature_fn original,
    void* command_list,
    void* handle,
    void* params,
    void* callback) noexcept
{
    __try { return original(command_list, handle, params, callback); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return 0xBAD00000; }
}

static NVSDK_NGX_Result InvokeD3D11Create(
    NGX_D3D11_CreateFeature_fn original,
    void* device_context,
    unsigned int feature,
    void* params,
    NVSDK_NGX_Handle** handle) noexcept
{
    __try { return original(device_context, feature, params, handle); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return 0xBAD00000; }
}

static NVSDK_NGX_Result InvokeD3D11Evaluate(
    NGX_D3D11_EvaluateFeature_fn original,
    void* device_context,
    void* handle,
    void* params,
    void* callback) noexcept
{
    __try { return original(device_context, handle, params, callback); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return 0xBAD00000; }
}

template <NGXHookRole Role>
static NVSDK_NGX_Result __cdecl Hook_D3D12_Create_Role(
    void* cmd_list, unsigned int feature, void* params, NVSDK_NGX_Handle** handle)
{
    RuntimeCallbackGuard callback;
    const NGX_D3D12_CreateFeature_fn original =
        s_orig_d3d12_create[static_cast<size_t>(Role)].load(std::memory_order_acquire);
    if (!original) return 0xBAD00000;
    if (callback.IsStopping() || t_ngx_create_depth > 0)
        return InvokeD3D12Create(original, cmd_list, feature, params, handle);

    NgxDepthGuard depth(t_ngx_create_depth);
    const uint64_t fg_generation =
        (feature == NGX_Feature_FrameGeneration)
            ? s_fg_create_state.BeginObservation()
            : 0;
    DlssCreateParams snap{};
    if (feature == NGX_Feature_SuperSampling) {
        snap = ReadCreateParams(params, false);
    } else if (feature == NGX_Feature_RayReconstruction) {
        snap = ReadCreateParams(params, true);
    } else if (feature != NGX_Feature_FrameGeneration) {
        LogUnknownFeatureOnce(feature);
    }

    const NVSDK_NGX_Result res =
        InvokeD3D12Create(original, cmd_list, feature, params, handle);
    if (NGX_SUCCEED(res) && handle && *handle) {
        if (feature == NGX_Feature_SuperSampling || feature == NGX_Feature_RayReconstruction) {
            CommitCreateParams(feature, snap, *handle);
        } else if (feature == NGX_Feature_FrameGeneration) {
            RecordFGFeatureCreated(feature, fg_generation);
        }
    }
    return res;
}

template <NGXHookRole Role>
static NVSDK_NGX_Result __cdecl Hook_D3D12_Eval_Role(
    void* cmd_list, void* handle, void* params, void* callback_context)
{
    RuntimeCallbackGuard callback;
    const NGX_D3D12_EvaluateFeature_fn original =
        s_orig_d3d12_eval[static_cast<size_t>(Role)].load(std::memory_order_acquire);
    if (!original) return 0xBAD00000;
    if (callback.IsStopping() || t_ngx_eval_depth > 0)
        return InvokeD3D12Evaluate(
            original, cmd_list, handle, params, callback_context);

    NgxDepthGuard depth(t_ngx_eval_depth);
    UpdateDlssParamsFromEval(params, handle);
    return InvokeD3D12Evaluate(
        original, cmd_list, handle, params, callback_context);
}

template <NGXHookRole Role>
static NVSDK_NGX_Result __cdecl Hook_D3D11_Create_Role(
    void* dev_ctx, unsigned int feature, void* params, NVSDK_NGX_Handle** handle)
{
    RuntimeCallbackGuard callback;
    const NGX_D3D11_CreateFeature_fn original =
        s_orig_d3d11_create[static_cast<size_t>(Role)].load(std::memory_order_acquire);
    if (!original) return 0xBAD00000;
    if (callback.IsStopping() || t_ngx_create_depth > 0)
        return InvokeD3D11Create(original, dev_ctx, feature, params, handle);

    NgxDepthGuard depth(t_ngx_create_depth);
    const uint64_t fg_generation =
        (feature == NGX_Feature_FrameGeneration)
            ? s_fg_create_state.BeginObservation()
            : 0;
    DlssCreateParams snap{};
    if (feature == NGX_Feature_SuperSampling) {
        snap = ReadCreateParams(params, false);
    } else if (feature == NGX_Feature_RayReconstruction) {
        snap = ReadCreateParams(params, true);
    } else if (feature != NGX_Feature_FrameGeneration) {
        LogUnknownFeatureOnce(feature);
    }

    const NVSDK_NGX_Result res =
        InvokeD3D11Create(original, dev_ctx, feature, params, handle);
    if (NGX_SUCCEED(res) && handle && *handle) {
        if (feature == NGX_Feature_SuperSampling || feature == NGX_Feature_RayReconstruction) {
            CommitCreateParams(feature, snap, *handle);
        } else if (feature == NGX_Feature_FrameGeneration) {
            RecordFGFeatureCreated(feature, fg_generation);
        }
    }
    return res;
}

template <NGXHookRole Role>
static NVSDK_NGX_Result __cdecl Hook_D3D11_Eval_Role(
    void* dev_ctx, void* handle, void* params, void* callback_context)
{
    RuntimeCallbackGuard callback;
    const NGX_D3D11_EvaluateFeature_fn original =
        s_orig_d3d11_eval[static_cast<size_t>(Role)].load(std::memory_order_acquire);
    if (!original) return 0xBAD00000;
    if (callback.IsStopping() || t_ngx_eval_depth > 0)
        return InvokeD3D11Evaluate(
            original, dev_ctx, handle, params, callback_context);

    NgxDepthGuard depth(t_ngx_eval_depth);
    UpdateDlssParamsFromEval(params, handle);
    return InvokeD3D11Evaluate(
        original, dev_ctx, handle, params, callback_context);
}

static void* DetourFor(NGXHookRole role, NGXHookSlot slot) noexcept {
    switch (role) {
        case NGXHookRole::Dispatcher:
            switch (slot) {
                case NGXHookSlot::D3D12Create:   return reinterpret_cast<void*>(&Hook_D3D12_Create_Role<NGXHookRole::Dispatcher>);
                case NGXHookSlot::D3D12Evaluate: return reinterpret_cast<void*>(&Hook_D3D12_Eval_Role<NGXHookRole::Dispatcher>);
                case NGXHookSlot::D3D11Create:   return reinterpret_cast<void*>(&Hook_D3D11_Create_Role<NGXHookRole::Dispatcher>);
                case NGXHookSlot::D3D11Evaluate: return reinterpret_cast<void*>(&Hook_D3D11_Eval_Role<NGXHookRole::Dispatcher>);
                default: return nullptr;
            }
        case NGXHookRole::SR:
            switch (slot) {
                case NGXHookSlot::D3D12Create:   return reinterpret_cast<void*>(&Hook_D3D12_Create_Role<NGXHookRole::SR>);
                case NGXHookSlot::D3D12Evaluate: return reinterpret_cast<void*>(&Hook_D3D12_Eval_Role<NGXHookRole::SR>);
                case NGXHookSlot::D3D11Create:   return reinterpret_cast<void*>(&Hook_D3D11_Create_Role<NGXHookRole::SR>);
                case NGXHookSlot::D3D11Evaluate: return reinterpret_cast<void*>(&Hook_D3D11_Eval_Role<NGXHookRole::SR>);
                default: return nullptr;
            }
        case NGXHookRole::RR:
            switch (slot) {
                case NGXHookSlot::D3D12Create:   return reinterpret_cast<void*>(&Hook_D3D12_Create_Role<NGXHookRole::RR>);
                case NGXHookSlot::D3D12Evaluate: return reinterpret_cast<void*>(&Hook_D3D12_Eval_Role<NGXHookRole::RR>);
                case NGXHookSlot::D3D11Create:   return reinterpret_cast<void*>(&Hook_D3D11_Create_Role<NGXHookRole::RR>);
                case NGXHookSlot::D3D11Evaluate: return reinterpret_cast<void*>(&Hook_D3D11_Eval_Role<NGXHookRole::RR>);
                default: return nullptr;
            }
        default:
            return nullptr;
    }
}

// ── Hook lifecycle ──

enum class NGXHookState : uint8_t {
    Uninstalled,
    Installing,
    Installed,
    Stopping,
    CleanupRequired,
};

struct NGXHookRecord {
    void* target = nullptr;
    NGXHookRole role = NGXHookRole::Dispatcher;
    NGXHookSlot slot = NGXHookSlot::D3D12Create;
};

struct NGXHookPlan {
    void* target = nullptr;
    void* detour = nullptr;
    void* trampoline = nullptr;
    const wchar_t* module_name = nullptr;
    NGXHookRole role = NGXHookRole::Dispatcher;
    NGXHookSlot slot = NGXHookSlot::D3D12Create;
    bool created = false;
    bool enabled = false;
};

static constexpr size_t kMaxHookTargets = 16;
static constexpr size_t kMaxHookPlans = 12;  // 3 roles x 4 slots
static SRWLOCK s_hook_lifecycle_lock = SRWLOCK_INIT;
static NGXHookState s_hook_state = NGXHookState::Uninstalled;
static std::atomic<bool> s_dispatcher_installed{false};
static std::atomic<bool> s_dispatcher_fully_covered{false};
static std::array<NGXHookRecord, kMaxHookTargets> s_hook_records{};
static size_t s_hook_count = 0;
static std::atomic<bool> s_version_start_allowed{true};
static bool s_ngx_modules_logged = false;

#ifdef RELIMITER_FG_LIFECYCLE_TEST
using NgxTestGetModuleFn = HMODULE(*)(const wchar_t*);
using NgxTestGetProcFn = void*(*)(HMODULE, const char*);
using NgxTestFreeModuleFn = void(*)(HMODULE);
static NgxTestGetModuleFn s_test_get_module = nullptr;
static NgxTestGetProcFn s_test_get_proc = nullptr;
static NgxTestFreeModuleFn s_test_free_module = nullptr;
#endif

static bool StopVersionThread();
static void ClearVersionSnapshot();

static const char* HookRoleName(NGXHookRole role) noexcept {
    switch (role) {
        case NGXHookRole::Dispatcher: return "dispatcher";
        case NGXHookRole::SR:         return "sr";
        case NGXHookRole::RR:         return "rr";
        default:                      return "unknown";
    }
}

static const char* HookSlotName(NGXHookSlot slot) noexcept {
    switch (slot) {
        case NGXHookSlot::D3D12Create:   return "D3D12_CreateFeature";
        case NGXHookSlot::D3D12Evaluate: return "D3D12_EvaluateFeature";
        case NGXHookSlot::D3D11Create:   return "D3D11_CreateFeature";
        case NGXHookSlot::D3D11Evaluate: return "D3D11_EvaluateFeature";
        default:                         return "Unknown";
    }
}

static bool OriginalPublished(NGXHookRole role, NGXHookSlot slot) noexcept {
    const size_t r = static_cast<size_t>(role);
    if (r >= kRoleCount) return false;
    switch (slot) {
        case NGXHookSlot::D3D12Create:
            return s_orig_d3d12_create[r].load(std::memory_order_acquire) != nullptr;
        case NGXHookSlot::D3D12Evaluate:
            return s_orig_d3d12_eval[r].load(std::memory_order_acquire) != nullptr;
        case NGXHookSlot::D3D11Create:
            return s_orig_d3d11_create[r].load(std::memory_order_acquire) != nullptr;
        case NGXHookSlot::D3D11Evaluate:
            return s_orig_d3d11_eval[r].load(std::memory_order_acquire) != nullptr;
        default:
            return false;
    }
}

static void PublishOriginal(NGXHookRole role, NGXHookSlot slot, void* trampoline) noexcept {
    const size_t r = static_cast<size_t>(role);
    if (r >= kRoleCount) return;
    switch (slot) {
        case NGXHookSlot::D3D12Create:
            s_orig_d3d12_create[r].store(
                reinterpret_cast<NGX_D3D12_CreateFeature_fn>(trampoline),
                std::memory_order_release);
            break;
        case NGXHookSlot::D3D12Evaluate:
            s_orig_d3d12_eval[r].store(
                reinterpret_cast<NGX_D3D12_EvaluateFeature_fn>(trampoline),
                std::memory_order_release);
            break;
        case NGXHookSlot::D3D11Create:
            s_orig_d3d11_create[r].store(
                reinterpret_cast<NGX_D3D11_CreateFeature_fn>(trampoline),
                std::memory_order_release);
            break;
        case NGXHookSlot::D3D11Evaluate:
            s_orig_d3d11_eval[r].store(
                reinterpret_cast<NGX_D3D11_EvaluateFeature_fn>(trampoline),
                std::memory_order_release);
            break;
        default:
            break;
    }
}

static void ClearOriginal(NGXHookRole role, NGXHookSlot slot) noexcept {
    PublishOriginal(role, slot, nullptr);
}

static bool PlanContainsRoleSlot(
    const std::array<NGXHookPlan, kMaxHookPlans>& plans,
    size_t plan_count,
    NGXHookRole role,
    NGXHookSlot slot) noexcept {
    for (size_t i = 0; i < plan_count; ++i) {
        if (plans[i].role == role && plans[i].slot == slot) return true;
    }
    return false;
}

static bool PlanContainsTarget(
    const std::array<NGXHookPlan, kMaxHookPlans>& plans,
    size_t plan_count,
    void* target) noexcept {
    for (size_t i = 0; i < plan_count; ++i) {
        if (plans[i].target == target) return true;
    }
    return false;
}

static bool RecordContainsTarget(void* target) noexcept {
    for (size_t i = 0; i < s_hook_count; ++i) {
        if (s_hook_records[i].target == target) return true;
    }
    return false;
}

static void* ResolveProc(HMODULE module, const char* function_name) noexcept {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    if (s_test_get_proc) return s_test_get_proc(module, function_name);
#endif
    return reinterpret_cast<void*>(GetProcAddress(module, function_name));
}

static HMODULE AcquireModuleHandle(const wchar_t* module_name) noexcept {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    if (s_test_get_module) return s_test_get_module(module_name);
#endif
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(0, module_name, &module)) return nullptr;
    return module;
}

static void ReleaseModuleHandle(HMODULE module) noexcept {
#ifdef RELIMITER_FG_LIFECYCLE_TEST
    if (s_test_free_module) {
        s_test_free_module(module);
        return;
    }
#endif
    FreeLibrary(module);
}

static void AddHookPlan(
    std::array<NGXHookPlan, kMaxHookPlans>& plans,
    size_t* plan_count,
    uint32_t* existing_slot_mask,
    HMODULE module,
    const wchar_t* module_name,
    const char* function_name,
    NGXHookRole role,
    NGXHookSlot slot) {
    if (*plan_count >= plans.size() || OriginalPublished(role, slot) ||
        PlanContainsRoleSlot(plans, *plan_count, role, slot)) {
        return;
    }

    void* target = ResolveProc(module, function_name);
    if (!target) return;
    // Skip pinning when this target is already recorded (pinned) or planned.
    if (RecordContainsTarget(target)) {
        if (existing_slot_mask) {
            *existing_slot_mask |= (1u << static_cast<uint32_t>(slot));
        }
        return;
    }
    if (PlanContainsTarget(plans, *plan_count, target)) {
        LOG_WARN("NGX: duplicate target %p for %s (%s) from %ls ignored",
                 target, function_name, HookRoleName(role), module_name);
        return;
    }

    void* detour = DetourFor(role, slot);
    if (!detour) return;

    // module is referenced by AddModulePlans while this address is resolved.
    // Retain its actual image before dropping that temporary module reference.
    if (!Hooks_PinTargetModule(target)) return;

    plans[*plan_count] = {
        target,
        detour,
        nullptr,
        module_name,
        role,
        slot,
        false,
        false,
    };
    ++*plan_count;
}

static size_t AddModulePlans(
    const wchar_t* module_name,
    NGXHookRole role,
    bool allow_d3d12,
    bool allow_d3d11,
    std::array<NGXHookPlan, kMaxHookPlans>& plans,
    size_t* plan_count,
    uint32_t* out_existing_slot_mask) {
    HMODULE module = AcquireModuleHandle(module_name);
    if (!module) return 0;

    const size_t count_before = *plan_count;
    if (allow_d3d12) {
        AddHookPlan(
            plans, plan_count, out_existing_slot_mask, module, module_name,
            "NVSDK_NGX_D3D12_CreateFeature", role, NGXHookSlot::D3D12Create);
        AddHookPlan(
            plans, plan_count, out_existing_slot_mask, module, module_name,
            "NVSDK_NGX_D3D12_EvaluateFeature", role, NGXHookSlot::D3D12Evaluate);
    }
    if (allow_d3d11) {
        AddHookPlan(
            plans, plan_count, out_existing_slot_mask, module, module_name,
            "NVSDK_NGX_D3D11_CreateFeature", role, NGXHookSlot::D3D11Create);
        AddHookPlan(
            plans, plan_count, out_existing_slot_mask, module, module_name,
            "NVSDK_NGX_D3D11_EvaluateFeature", role, NGXHookSlot::D3D11Evaluate);
    }
    ReleaseModuleHandle(module);
    return *plan_count - count_before;
}

static void RetainHookPlan(const NGXHookPlan& plan) noexcept {
    if (s_hook_count < s_hook_records.size()) {
        s_hook_records[s_hook_count++] = { plan.target, plan.role, plan.slot };
    }
}

// MH_DisableHook freezes, so it goes through the hook installer (hooks.h). A MinHook left unusable by the death of
// that thread is not a disabled hook: the status then is a failure IsDisableSuccess does not accept.
static MH_STATUS DisableTarget(void* target) noexcept {
    if (Hooks_MinHookUnusable()) return MH_ERROR_NOT_INITIALIZED;
    const MH_STATUS status = Hooks_DisableHook(target);
    return Hooks_MinHookUnusable() ? MH_ERROR_NOT_INITIALIZED : status;
}

static bool IsDisableSuccess(MH_STATUS status) noexcept {
    return status == MH_OK || status == MH_ERROR_DISABLED ||
        status == MH_ERROR_NOT_CREATED;
}

static bool IsRemoveSuccess(MH_STATUS status) noexcept {
    return status == MH_OK || status == MH_ERROR_NOT_CREATED;
}

static bool CleanupInstallPlans(
    std::array<NGXHookPlan, kMaxHookPlans>& plans,
    size_t plan_count,
    bool originals_published) {
    const size_t previous_hook_count = s_hook_count;
    bool any_enabled = false;
    for (size_t index = 0; index < plan_count; ++index)
        any_enabled = any_enabled || plans[index].enabled;
    if (any_enabled) {
        // Once any target was enabled, a detour may already be executing.
        // Retain every created plan and its trampoline until the process-wide
        // shutdown barrier; immediate rollback removal is not a safe rundown.
        for (size_t index = 0; index < plan_count; ++index) {
            NGXHookPlan& plan = plans[index];
            if (!plan.created) continue;
            if (!originals_published)
                PublishOriginal(plan.role, plan.slot, plan.trampoline);
            RetainHookPlan(plan);
        }
        LOG_ERROR("NGX: partial enabled transaction retained until shutdown");
        return false;
    }

    for (size_t reverse_index = plan_count; reverse_index > 0; --reverse_index) {
        NGXHookPlan& plan = plans[reverse_index - 1];
        if (!plan.created) continue;

        bool removable = true;
        MH_STATUS cleanup_status = MH_OK;
        if (plan.enabled) {
            cleanup_status = DisableTarget(plan.target);
            removable = IsDisableSuccess(cleanup_status);
        }
        if (removable && cleanup_status != MH_ERROR_NOT_CREATED) {
            cleanup_status = Hooks_RemoveHook(plan.target);
            removable = IsRemoveSuccess(cleanup_status);
        }
        if (removable) {
            Hooks_ForgetTarget(plan.target);
            if (originals_published) ClearOriginal(plan.role, plan.slot);
            continue;
        }

        if (!originals_published) PublishOriginal(plan.role, plan.slot, plan.trampoline);
        RetainHookPlan(plan);
        LOG_ERROR("NGX: rollback retained %s (%s) target %p for shutdown retry (status=%d)",
                  HookSlotName(plan.slot), HookRoleName(plan.role), plan.target, cleanup_status);
    }
    return s_hook_count == previous_hook_count;
}

enum class InstallTransactionResult : uint8_t {
    NoTargets,
    Success,
    CleanFailure,
    CleanupRequired,
};

static InstallTransactionResult InstallHookTransaction() {
    std::array<NGXHookPlan, kMaxHookPlans> plans{};
    size_t plan_count = 0;
    uint32_t dispatcher_existing_mask = 0;

    // 1. Prefer the NGX dispatcher (_nvngx.dll / nvngx.dll), which sees SR=1, FG=11, RR=13.
    const wchar_t* dispatcher_modules[] = {
        L"_nvngx.dll",
        L"nvngx.dll",
    };
    for (const wchar_t* module_name : dispatcher_modules) {
        const uint32_t mask_before = dispatcher_existing_mask;
        const size_t added = AddModulePlans(
            module_name, NGXHookRole::Dispatcher, true, true,
            plans, &plan_count, &dispatcher_existing_mask);
        if (added != 0 || dispatcher_existing_mask != mask_before) break;
    }

    auto dispatcherSlotCovered = [&](NGXHookSlot slot) noexcept {
        return OriginalPublished(NGXHookRole::Dispatcher, slot) ||
               PlanContainsRoleSlot(plans, plan_count, NGXHookRole::Dispatcher, slot) ||
               ((dispatcher_existing_mask & (1u << static_cast<uint32_t>(slot))) != 0);
    };
    const bool dispatcher_d3d12 = dispatcherSlotCovered(NGXHookSlot::D3D12Create);
    const bool dispatcher_d3d11 = dispatcherSlotCovered(NGXHookSlot::D3D11Create);
    const bool dispatcher_all_four =
        dispatcher_d3d12 &&
        dispatcherSlotCovered(NGXHookSlot::D3D12Evaluate) &&
        dispatcher_d3d11 &&
        dispatcherSlotCovered(NGXHookSlot::D3D11Evaluate);

    // 2. For any API not yet covered by Dispatcher, hook SR and RR independently so an
    //    early nvngx_dlss.dll load never blocks hooking nvngx_dlssd.dll or late _nvngx.dll.
    if (!dispatcher_d3d12 || !dispatcher_d3d11) {
        const bool need_d3d12 = !dispatcher_d3d12;
        const bool need_d3d11 = !dispatcher_d3d11;
        const wchar_t* sr_modules[] = {
            L"nvngx_dlss.dll",
            L"_nvngx_dlss.dll",
        };
        for (const wchar_t* module_name : sr_modules) {
            uint32_t existing = 0;
            if (AddModulePlans(
                    module_name, NGXHookRole::SR, need_d3d12, need_d3d11,
                    plans, &plan_count, &existing) != 0) {
                break;
            }
        }

        const wchar_t* rr_modules[] = {
            L"nvngx_dlssd.dll",
            L"_nvngx_dlssd.dll",
        };
        for (const wchar_t* module_name : rr_modules) {
            uint32_t existing = 0;
            if (AddModulePlans(
                    module_name, NGXHookRole::RR, need_d3d12, need_d3d11,
                    plans, &plan_count, &existing) != 0) {
                break;
            }
        }
    }

    if (plan_count == 0) {
        if (dispatcher_d3d12 || dispatcher_d3d11) {
            s_dispatcher_installed.store(true, std::memory_order_release);
        }
        if (dispatcher_all_four) {
            s_dispatcher_fully_covered.store(true, std::memory_order_release);
        }
        return InstallTransactionResult::NoTargets;
    }
    if (plan_count > s_hook_records.size() - s_hook_count) {
        LOG_ERROR("NGX: insufficient hook tracking capacity (%zu > %zu)",
                  plan_count, s_hook_records.size() - s_hook_count);
        return InstallTransactionResult::CleanFailure;
    }

    for (size_t i = 0; i < plan_count; ++i) {
        NGXHookPlan& plan = plans[i];
        const MH_STATUS status = Hooks_CreateHook(
            plan.target, plan.detour, &plan.trampoline);
        if (status != MH_OK) {
            LOG_WARN("NGX: failed to create %s (%s) hook from %ls (status=%d)",
                     HookSlotName(plan.slot), HookRoleName(plan.role), plan.module_name, status);
            return CleanupInstallPlans(plans, plan_count, false)
                ? InstallTransactionResult::CleanFailure
                : InstallTransactionResult::CleanupRequired;
        }
        plan.created = true;
    }

    // Publish every exact typed trampoline before any target can enter a detour.
    for (size_t i = 0; i < plan_count; ++i) {
        PublishOriginal(plans[i].role, plans[i].slot, plans[i].trampoline);
    }

    // Queue every target in the install batch (NGXHooks_TryInstall opens it, or runs inside the caller's).
    bool all_enabled = true;
    for (size_t i = 0; i < plan_count; ++i) {
        NGXHookPlan& plan = plans[i];
        const MH_STATUS status = Hooks_EnableOrQueue(plan.target);
        if (status != MH_OK && status != MH_ERROR_ENABLED) {
            LOG_WARN("NGX: failed to queue %s (%s) hook from %ls (status=%d)",
                     HookSlotName(plan.slot), HookRoleName(plan.role), plan.module_name, status);
            all_enabled = false;
            break;
        }
    }
    Hooks_FlushBatch();
    for (size_t i = 0; i < plan_count; ++i) {
        NGXHookPlan& plan = plans[i];
        plan.enabled = Hooks_TargetEnabled(plan.target);
        if (plan.enabled || !all_enabled) continue;
        all_enabled = false;
        LOG_WARN("NGX: failed to enable %s (%s) hook from %ls",
                 HookSlotName(plan.slot), HookRoleName(plan.role), plan.module_name);
    }
    if (!all_enabled) {
        return CleanupInstallPlans(plans, plan_count, true)
            ? InstallTransactionResult::CleanFailure
            : InstallTransactionResult::CleanupRequired;
    }

    for (size_t i = 0; i < plan_count; ++i) {
        RetainHookPlan(plans[i]);
        LOG_INFO("NGX: %s (%s) hooked from %ls at %p",
                 HookSlotName(plans[i].slot),
                 HookRoleName(plans[i].role),
                 plans[i].module_name,
                 plans[i].target);
    }
    if (dispatcher_d3d12 || dispatcher_d3d11) {
        s_dispatcher_installed.store(true, std::memory_order_release);
    }
    if (dispatcher_all_four) {
        s_dispatcher_fully_covered.store(true, std::memory_order_release);
    }
    return InstallTransactionResult::Success;
}

static bool RemoveOwnedHooksAfterRundown() {
    std::array<NGXHookRecord, kMaxHookTargets> retained{};
    size_t retained_count = 0;

    for (size_t i = 0; i < s_hook_count; ++i) {
        const NGXHookRecord record = s_hook_records[i];
        const MH_STATUS disable_status = DisableTarget(record.target);
        if (!IsDisableSuccess(disable_status)) {
            retained[retained_count++] = record;
            LOG_ERROR("NGX: failed to disable %s (%s) target %p (status=%d)",
                      HookSlotName(record.slot), HookRoleName(record.role), record.target, disable_status);
            continue;
        }

        const MH_STATUS remove_status = disable_status == MH_ERROR_NOT_CREATED
            ? MH_ERROR_NOT_CREATED
            : Hooks_RemoveHook(record.target);
        if (!IsRemoveSuccess(remove_status)) {
            retained[retained_count++] = record;
            LOG_ERROR("NGX: failed to remove %s (%s) target %p (status=%d)",
                      HookSlotName(record.slot), HookRoleName(record.role), record.target, remove_status);
            continue;
        }

        Hooks_ForgetTarget(record.target);
        ClearOriginal(record.role, record.slot);
    }

    s_hook_records = retained;
    s_hook_count = retained_count;
    return retained_count == 0;
}

static void LogLoadedNGXModulesOnce() {
    if (s_ngx_modules_logged) return;
    s_ngx_modules_logged = true;

    auto check = [](const wchar_t* name) {
        if (GetModuleHandleW(name)) LOG_INFO("NGX: %ls loaded", name);
    };
    check(L"_nvngx.dll"); check(L"nvngx.dll");
    check(L"nvngx_dlss.dll"); check(L"_nvngx_dlss.dll");
    check(L"nvngx_dlssd.dll"); check(L"_nvngx_dlssd.dll");
    check(L"nvngx_dlssg.dll"); check(L"_nvngx_dlssg.dll");
    check(L"sl.dlss.dll"); check(L"sl.dlss_g.dll"); check(L"sl.common.dll");
}

// ── Public API ──

void NGXHooks_TryInstall() {
    if (s_dispatcher_fully_covered.load(std::memory_order_acquire)) return;
    // The transaction creates hooks itself, so it holds the install lock for its whole run (taken before the
    // lifecycle lock, as ever). The batch is the caller's when there is one (the init batch, a loader scan),
    // otherwise its own; the transaction applies it before it retains or rolls back (InstallHookTransaction).
    HookInstallGuard install_lock;
    if (!install_lock) return;
    HookBatch hook_install(HookBatchSite::LoaderScan);
    if (!hook_install) return;
    AcquireSRWLockExclusive(&s_hook_lifecycle_lock);
    if (s_hook_state != NGXHookState::Uninstalled &&
        s_hook_state != NGXHookState::Installed) {
        ReleaseSRWLockExclusive(&s_hook_lifecycle_lock);
        return;
    }

    const NGXHookState previous_state = s_hook_state;
    s_hook_state = NGXHookState::Installing;
    const InstallTransactionResult result = InstallHookTransaction();
    switch (result) {
        case InstallTransactionResult::Success:
            s_hook_state = NGXHookState::Installed;
            LogLoadedNGXModulesOnce();
            break;
        case InstallTransactionResult::CleanupRequired:
            s_hook_state = NGXHookState::CleanupRequired;
            s_version_start_allowed.store(false, std::memory_order_release);
            break;
        case InstallTransactionResult::NoTargets:
        case InstallTransactionResult::CleanFailure:
        default:
            s_hook_state = previous_state;
            break;
    }
    ReleaseSRWLockExclusive(&s_hook_lifecycle_lock);
}

bool NGXHooks_HasInstalled() {
    return s_dispatcher_installed.load(std::memory_order_acquire);
}

void NGXHooks_Init() {
    AcquireSRWLockExclusive(&s_hook_lifecycle_lock);
    if (s_hook_state == NGXHookState::Stopping) {
        s_hook_state = s_hook_count > 0
            ? NGXHookState::Installed
            : NGXHookState::Uninstalled;
    }
    if (s_hook_state == NGXHookState::Uninstalled ||
        s_hook_state == NGXHookState::Installed) {
        s_version_start_allowed.store(true, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&s_hook_lifecycle_lock);
    NGXHooks_TryInstall();
}

bool NGXHooks_BeginShutdown() {
    AcquireSRWLockExclusive(&s_hook_lifecycle_lock);
    const bool hooks_reusable =
        s_hook_state != NGXHookState::CleanupRequired;
    if (hooks_reusable) s_hook_state = NGXHookState::Stopping;
    s_version_start_allowed.store(false, std::memory_order_release);
    ReleaseSRWLockExclusive(&s_hook_lifecycle_lock);

    return StopVersionThread() && hooks_reusable;
}

bool NGXHooks_Shutdown() {
    // PRECONDITION: the caller has already disabled new hook entry and drained
    // all callbacks. Removal here can free MinHook trampoline storage.
    if (!NGXHooks_BeginShutdown()) return false;

    AcquireSRWLockExclusive(&s_hook_lifecycle_lock);
    const bool removed_all = RemoveOwnedHooksAfterRundown();
    if (removed_all) {
        s_hook_state = NGXHookState::Uninstalled;
        s_dispatcher_installed.store(false, std::memory_order_release);
        s_dispatcher_fully_covered.store(false, std::memory_order_release);
        s_dlss_sr_handle.store(nullptr, std::memory_order_release);
        s_dlss_rr_handle.store(nullptr, std::memory_order_release);
        s_sr_active.store(false, std::memory_order_relaxed);
        s_ray_reconstruction.store(false, std::memory_order_relaxed);
        s_render_w.store(0, std::memory_order_relaxed);
        s_render_h.store(0, std::memory_order_relaxed);
        s_out_w.store(0, std::memory_order_relaxed);
        s_out_h.store(0, std::memory_order_relaxed);
        s_quality.store(-1, std::memory_order_relaxed);
        s_sr_preset.store(-1, std::memory_order_relaxed);
        s_rr_preset.store(-1, std::memory_order_relaxed);
        s_ngx_modules_logged = false;
        ClearVersionSnapshot();
    } else {
        s_hook_state = NGXHookState::CleanupRequired;
    }
    ReleaseSRWLockExclusive(&s_hook_lifecycle_lock);
    return removed_all;
}

bool NGXHooks_IsFGCreated() {
    return s_fg_create_state.IsPublished();
}

void NGXHooks_ClearFGCreated() {
    AcquireSRWLockExclusive(&s_fg_state_lock);
    s_fg_create_state.ClearLocked();
    ReleaseSRWLockExclusive(&s_fg_state_lock);
}

bool NGXHooks_InFGCreateCooldown() {
    const int64_t fg_create_qpc = s_fg_create_state.CurrentTimestamp();
    if (fg_create_qpc <= 0) return false;
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (freq.QuadPart <= 0 || now.QuadPart < fg_create_qpc) return false;
    const double elapsed_us = static_cast<double>(now.QuadPart - fg_create_qpc) *
                              1000000.0 / static_cast<double>(freq.QuadPart);
    return elapsed_us < FG_CREATE_COOLDOWN_US;
}

// ── DLL version reading ──
// Reads file versions on an owned, interruptible worker. Snapshot publication
// is synchronized and contains no file I/O on the reader thread.

struct NGXVersionSnapshot {
    char sr[24] = {};
    char rr[24] = {};
    char fg[24] = {};
    char sl[24] = {};
};

// A published field is immutable until post-rundown cleanup. Readers only
// copy fields whose release-published bit they observed; no render-thread lock.
enum : unsigned { VersionSR = 1, VersionRR = 2, VersionFG = 4, VersionSL = 8 };
static std::atomic<unsigned> s_version_ready{0};
static NGXVersionSnapshot s_version_snapshot;
static std::mutex s_version_lifecycle_mutex;
static constexpr unsigned kStopVersions = ~0u;
static std::atomic<unsigned> s_requested_features{0};
static HANDLE s_version_thread = nullptr;

static void ClearVersionSnapshot() {
    s_version_snapshot = {};
    s_version_ready.store(0, std::memory_order_release);
}

// Function pointer types for version.dll (loaded dynamically to avoid import table bloat)
using pGetFileVersionInfoSizeW = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
using pGetFileVersionInfoW = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
using pVerQueryValueW = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);

static bool ReadDllVersionBG(pGetFileVersionInfoSizeW fnSize,
                              pGetFileVersionInfoW fnInfo,
                              pVerQueryValueW fnQuery,
                              const wchar_t* dll_name, char* out, size_t out_size) {
    HMODULE mod = GetModuleHandleW(dll_name);
    if (!mod) return false;

    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(mod, path, MAX_PATH)) return false;

    DWORD dummy = 0;
    DWORD size = fnSize(path, &dummy);
    if (size == 0) return false;

    auto* data = new (std::nothrow) BYTE[size];
    if (!data) return false;

    bool ok = false;
    if (fnInfo(path, 0, size, data)) {
        VS_FIXEDFILEINFO* ffi = nullptr;
        UINT ffi_len = 0;
        if (fnQuery(data, L"\\", reinterpret_cast<void**>(&ffi), &ffi_len) && ffi) {
            snprintf(out, out_size, "%u.%u.%u.%u",
                     HIWORD(ffi->dwFileVersionMS), LOWORD(ffi->dwFileVersionMS),
                     HIWORD(ffi->dwFileVersionLS), LOWORD(ffi->dwFileVersionLS));
            ok = true;
        }
    }
    delete[] data;
    return ok;
}

static void VersionPollThreadImpl() {
    HMODULE version_module = LoadLibraryW(L"version.dll");
    if (!version_module) return;

    auto fnSize = reinterpret_cast<pGetFileVersionInfoSizeW>(
        GetProcAddress(version_module, "GetFileVersionInfoSizeW"));
    auto fnInfo = reinterpret_cast<pGetFileVersionInfoW>(
        GetProcAddress(version_module, "GetFileVersionInfoW"));
    auto fnQuery = reinterpret_cast<pVerQueryValueW>(
        GetProcAddress(version_module, "VerQueryValueW"));
    if (!fnSize || !fnInfo || !fnQuery) {
        FreeLibrary(version_module);
        return;
    }

    unsigned processed = 0;
    for (;;) {
        unsigned requested = s_requested_features.load(std::memory_order_acquire);
        if (requested == kStopVersions) break;
        if (requested == processed) {
            WaitOnAddress(&s_requested_features, &requested, sizeof(requested), INFINITE);
            continue;
        }
        processed = requested;
        const unsigned previous = s_version_ready.load(std::memory_order_relaxed);
        unsigned ready = previous;
        auto discover = [&](unsigned bit, char (&out)[24], const wchar_t* first, const wchar_t* second) {
            if (!(ready & bit) && (ReadDllVersionBG(fnSize, fnInfo, fnQuery, first, out, sizeof(out)) ||
                                  ReadDllVersionBG(fnSize, fnInfo, fnQuery, second, out, sizeof(out))))
                ready |= bit;
        };
        auto& v = s_version_snapshot;
        discover(VersionSR, v.sr, L"nvngx_dlss.dll", L"_nvngx_dlss.dll");
        discover(VersionRR, v.rr, L"nvngx_dlssd.dll", L"_nvngx_dlssd.dll");
        discover(VersionFG, v.fg, L"nvngx_dlssg.dll", L"_nvngx_dlssg.dll");
        discover(VersionSL, v.sl, L"sl.interposer.dll", L"sl.common.dll");
        if (ready != previous) {
            s_version_ready.store(ready, std::memory_order_release);
            LOG_INFO("NGX versions: SR=%s RR=%s FG=%s SL=%s", v.sr[0] ? v.sr : "-",
                     v.rr[0] ? v.rr : "-", v.fg[0] ? v.fg : "-", v.sl[0] ? v.sl : "-");
        }
        if (ready == (VersionSR | VersionRR | VersionFG | VersionSL)) break;
    }

    FreeLibrary(version_module);
}

static DWORD WINAPI VersionPollThread(LPVOID) noexcept {
    try {
        VersionPollThreadImpl();
    }
    catch (...) {
        OutputDebugStringA("ReLimiter: NGX version worker rejected an exception.\n");
    }
    return 0;
}

static void RequestVersions(unsigned features) {
    if (s_requested_features.load(std::memory_order_relaxed) == features ||
        !s_version_start_allowed.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lifecycle_lock(s_version_lifecycle_mutex);
    if (!s_version_start_allowed.load(std::memory_order_acquire) ||
        s_requested_features.load(std::memory_order_relaxed) == features) return;
    s_requested_features.store(features, std::memory_order_release);
    if (s_version_thread) {
        WakeByAddressSingle(&s_requested_features);
    } else {
        s_version_thread = CreateThread(nullptr, 0, VersionPollThread, nullptr, 0, nullptr);
        if (!s_version_thread)
            LOG_ERROR("NGX: failed to start version worker (%lu)", GetLastError());
    }
}

static bool StopVersionThread() {
    std::lock_guard<std::mutex> lifecycle_lock(s_version_lifecycle_mutex);
    s_requested_features.store(kStopVersions, std::memory_order_release);
    WakeByAddressSingle(&s_requested_features);
    if (s_version_thread) {
        if (WaitForSingleObject(s_version_thread, 2500) != WAIT_OBJECT_0) {
            OutputDebugStringA(
                "ReLimiter: NGX version worker did not stop; state retained.\n");
            return false;
        }
        CloseHandle(s_version_thread);
        s_version_thread = nullptr;
    }
    s_requested_features.store(0, std::memory_order_release);
    return true;
}

NGXDLSSInfo NGXHooks_GetInfo(bool include_versions) {
    NGXDLSSInfo info = {};
    info.render_width  = s_render_w.load(std::memory_order_relaxed);
    info.render_height = s_render_h.load(std::memory_order_relaxed);
    info.output_width  = s_out_w.load(std::memory_order_relaxed);
    info.output_height = s_out_h.load(std::memory_order_relaxed);
    info.quality_level = s_quality.load(std::memory_order_relaxed);
    info.sr_preset     = s_sr_preset.load(std::memory_order_relaxed);
    info.rr_preset     = s_rr_preset.load(std::memory_order_relaxed);
    info.sr_active     = s_sr_active.load(std::memory_order_relaxed);
    info.rr_active     = s_ray_reconstruction.load(std::memory_order_relaxed);
    info.fg_active     = NGXHooks_IsFGCreated();
    info.available     = (info.sr_active || info.rr_active) &&
                         info.render_width > 0 && info.render_height > 0;

    if (include_versions && info.available) {
        const unsigned ready = s_version_ready.load(std::memory_order_acquire);
        if (ready != (VersionSR | VersionRR | VersionFG | VersionSL)) {
            // One scan on first demand, then on feature changes (e.g. enabling
            // FG loads another DLL). No scans/timers while the UI is hidden.
            RequestVersions((info.sr_active ? VersionSR : 0u) |
                            (info.rr_active ? VersionRR : 0u) |
                            (info.fg_active ? VersionFG : 0u));
        }
        if (ready & VersionSR) memcpy(info.sr_version, s_version_snapshot.sr, sizeof(info.sr_version));
        if (ready & VersionRR) memcpy(info.rr_version, s_version_snapshot.rr, sizeof(info.rr_version));
        if (ready & VersionFG) memcpy(info.fg_version, s_version_snapshot.fg, sizeof(info.fg_version));
        if (ready & VersionSL) memcpy(info.sl_version, s_version_snapshot.sl, sizeof(info.sl_version));
    }

    // Output resolution fallback: if CreateFeature was missed (hooks installed
    // late) and EvaluateFeature doesn't provide OutWidth/OutHeight, use the
    // swapchain window's client rect as output resolution.
    if (info.output_width == 0 && info.render_width > 0) {
        HWND hwnd = SwapMgr_GetHWND();
        if (hwnd) {
            RECT rc = {};
            GetClientRect(hwnd, &rc);
            if (rc.right > 0 && rc.bottom > 0) {
                info.output_width  = static_cast<unsigned int>(rc.right);
                info.output_height = static_cast<unsigned int>(rc.bottom);
            }
        }
    }

    // DLAA detection: quality==5 explicitly, OR render==output (regardless of quality value)
    int q = info.quality_level;
    if (q == 5) {
        info.dlaa = true;
    } else if (info.render_width > 0 &&
               info.render_width == info.output_width &&
               info.render_height == info.output_height) {
        info.dlaa = true;
    }

    return info;
}
