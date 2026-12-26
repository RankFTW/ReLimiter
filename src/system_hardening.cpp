#include "system_hardening.h"
#include "logger.h"
#include <Windows.h>
#include <dxgi.h>
#include <atomic>

// ReLimiter uses its own high-resolution waitable timers. Do not intercept
// process-wide timeBeginPeriod/timeEndPeriod calls: games and middleware own
// those balancing semantics, and faking success is a compatibility hazard.
// ReLimiter makes its own balanced request instead (section 1).

// ══════════════════════════════════════════════════════════════
// 1. Timer resolution
//    Request the finest kernel timer resolution (usually 0.5 ms) for the
//    process lifetime, so ReLimiter's waitable timers (owner, pre-Sleep, GPU
//    wait worker) expire on a 0.5 ms tick whatever the game requested. The
//    request is ReLimiter's own (NtSetTimerResolution keeps a per-requester
//    reference); it is released at shutdown and never touches the game's
//    timeBeginPeriod calls. Since Windows 10 2004 it applies to this process
//    only; section 2 keeps it while the window is minimized or occluded.
// ══════════════════════════════════════════════════════════════

using NtQueryTimerResolution_fn = LONG(NTAPI*)(PULONG, PULONG, PULONG);
using NtSetTimerResolution_fn = LONG(NTAPI*)(ULONG, BOOLEAN, PULONG);

static std::atomic<bool> s_timer_resolution_requested{false};
static ULONG s_timer_resolution_requested_100ns = 0;

static void RequestTimerResolution() {
    if (s_timer_resolution_requested.load(std::memory_order_acquire)) return;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return;
    const auto query = reinterpret_cast<NtQueryTimerResolution_fn>(
        GetProcAddress(ntdll, "NtQueryTimerResolution"));
    const auto set = reinterpret_cast<NtSetTimerResolution_fn>(
        GetProcAddress(ntdll, "NtSetTimerResolution"));
    if (!query || !set) {
        LOG_WARN("Hardening: timer resolution API unavailable");
        return;
    }
    // Coarsest, finest and current period in 100 ns units (e.g. 156250, 5000).
    ULONG coarsest = 0, finest = 0, current = 0;
    if (query(&coarsest, &finest, &current) < 0 || finest == 0) {
        LOG_WARN("Hardening: NtQueryTimerResolution failed");
        return;
    }
    ULONG applied = 0;
    const LONG status = set(finest, TRUE, &applied);
    if (status < 0) {
        LOG_WARN("Hardening: NtSetTimerResolution(%lu) failed status=0x%08lX (current %lu)",
            finest, static_cast<unsigned long>(status), current);
        return;
    }
    s_timer_resolution_requested_100ns = finest;
    s_timer_resolution_requested.store(true, std::memory_order_release);
    LOG_INFO("Hardening: timer resolution requested %.3f ms (was %.3f ms, now %.3f ms, range %.3f-%.3f ms)",
        finest / 10000.0, current / 10000.0, applied / 10000.0, finest / 10000.0, coarsest / 10000.0);
}

static void ReleaseTimerResolution() {
    if (!s_timer_resolution_requested.exchange(false, std::memory_order_acq_rel)) return;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return;
    const auto set = reinterpret_cast<NtSetTimerResolution_fn>(
        GetProcAddress(ntdll, "NtSetTimerResolution"));
    ULONG applied = 0;
    if (set) set(s_timer_resolution_requested_100ns, FALSE, &applied);
}

// ══════════════════════════════════════════════════════════════
// 2. Win11 power throttling bypass
//    Prevent Windows 11 from degrading timer resolution on focus loss.
// ══════════════════════════════════════════════════════════════

#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif

static void ApplyPowerThrottlingBypass() {
    // PROCESS_POWER_THROTTLING_STATE
    struct {
        ULONG Version;
        ULONG ControlMask;
        ULONG StateMask;
    } state = {};
    state.Version = 1; // PROCESS_POWER_THROTTLING_CURRENT_VERSION
    state.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    state.StateMask = 0; // 0 = opt OUT of throttling

    if (SetProcessInformation(GetCurrentProcess(),
                               ProcessPowerThrottling,
                               &state, sizeof(state))) {
        LOG_INFO("Hardening: Win11 power throttling bypass applied");
    } else {
        // Expected to fail on Win10 — not an error
        DWORD err = GetLastError();
        if (err != ERROR_INVALID_PARAMETER)
            LOG_WARN("Hardening: SetProcessInformation failed err=%lu", err);
    }
}

// ══════════════════════════════════════════════════════════════
// 3. DWM MMCSS
//    Tell DWM composition thread to use MMCSS scheduling.
// ══════════════════════════════════════════════════════════════

using DwmEnableMMCSS_fn = HRESULT(WINAPI*)(BOOL);

static void ApplyDwmMMCSS() {
    HMODULE dwmapi = GetModuleHandleA("dwmapi.dll");
    if (!dwmapi) dwmapi = LoadLibraryA("dwmapi.dll");
    if (!dwmapi) return;

    auto fn = reinterpret_cast<DwmEnableMMCSS_fn>(
        GetProcAddress(dwmapi, "DwmEnableMMCSS"));
    if (!fn) return;

    HRESULT hr = fn(TRUE);
    if (SUCCEEDED(hr))
        LOG_INFO("Hardening: DWM MMCSS enabled");
    else
        LOG_WARN("Hardening: DwmEnableMMCSS failed hr=0x%08X", hr);
}

// ══════════════════════════════════════════════════════════════
// 4. Process GPU scheduling priority
//    D3DKMTSetProcessSchedulingPriorityClass → HIGH
// ══════════════════════════════════════════════════════════════

// Local enum — don't include d3dkmthk.h
enum D3DKMT_SCHEDULINGPRIORITYCLASS {
    D3DKMT_SCHEDULINGPRIORITYCLASS_IDLE = 0,
    D3DKMT_SCHEDULINGPRIORITYCLASS_BELOW_NORMAL = 1,
    D3DKMT_SCHEDULINGPRIORITYCLASS_NORMAL = 2,
    D3DKMT_SCHEDULINGPRIORITYCLASS_ABOVE_NORMAL = 3,
    D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH = 4,
    D3DKMT_SCHEDULINGPRIORITYCLASS_REALTIME = 5
};

#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif

using D3DKMTSetProcessSchedulingPriorityClass_fn =
    NTSTATUS(WINAPI*)(HANDLE, D3DKMT_SCHEDULINGPRIORITYCLASS);
using D3DKMTGetProcessSchedulingPriorityClass_fn =
    NTSTATUS(WINAPI*)(HANDLE, D3DKMT_SCHEDULINGPRIORITYCLASS*);

static D3DKMT_SCHEDULINGPRIORITYCLASS s_saved_gpu_priority =
    D3DKMT_SCHEDULINGPRIORITYCLASS_NORMAL;
static bool s_gpu_priority_saved = false;

static void ApplyGPUSchedulingPriority() {
    HMODULE gdi32 = GetModuleHandleA("gdi32.dll");
    if (!gdi32) return;

    auto fnGet = reinterpret_cast<D3DKMTGetProcessSchedulingPriorityClass_fn>(
        GetProcAddress(gdi32, "D3DKMTGetProcessSchedulingPriorityClass"));
    auto fnSet = reinterpret_cast<D3DKMTSetProcessSchedulingPriorityClass_fn>(
        GetProcAddress(gdi32, "D3DKMTSetProcessSchedulingPriorityClass"));
    if (!fnGet || !fnSet) return;

    HANDLE proc = GetCurrentProcess();
    if (fnGet(proc, &s_saved_gpu_priority) == 0) {
        s_gpu_priority_saved = true;
        if (fnSet(proc, D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH) == 0)
            LOG_INFO("Hardening: GPU scheduling priority set to HIGH (was %d)",
                     static_cast<int>(s_saved_gpu_priority));
        else
            LOG_WARN("Hardening: D3DKMTSetProcessSchedulingPriorityClass failed");
    }
}

static void RestoreGPUSchedulingPriority() {
    if (!s_gpu_priority_saved) return;
    HMODULE gdi32 = GetModuleHandleA("gdi32.dll");
    if (!gdi32) return;
    auto fnSet = reinterpret_cast<D3DKMTSetProcessSchedulingPriorityClass_fn>(
        GetProcAddress(gdi32, "D3DKMTSetProcessSchedulingPriorityClass"));
    if (fnSet)
        fnSet(GetCurrentProcess(), s_saved_gpu_priority);
}

// ══════════════════════════════════════════════════════════════
// 5. GPU thread priority
//    IDXGIDevice::SetGPUThreadPriority(7)
// ══════════════════════════════════════════════════════════════

static bool s_gpu_thread_priority_set = false;

static void ApplyGPUThreadPriority(void* dxgi_swapchain) {
    if (s_gpu_thread_priority_set || !dxgi_swapchain) return;

    auto* sc = reinterpret_cast<IDXGISwapChain*>(dxgi_swapchain);
    IDXGIDevice* dxgi_device = nullptr;

    // Get the device from the swapchain
    IUnknown* device = nullptr;
    if (FAILED(sc->GetDevice(__uuidof(IUnknown), reinterpret_cast<void**>(&device))) || !device)
        return;

    HRESULT hr = device->QueryInterface(__uuidof(IDXGIDevice),
                                         reinterpret_cast<void**>(&dxgi_device));
    device->Release();
    if (FAILED(hr) || !dxgi_device) return;

    hr = dxgi_device->SetGPUThreadPriority(7);
    dxgi_device->Release();

    if (SUCCEEDED(hr)) {
        s_gpu_thread_priority_set = true;
        LOG_INFO("Hardening: GPU thread priority set to 7");
    } else {
        LOG_WARN("Hardening: SetGPUThreadPriority(7) failed hr=0x%08X", hr);
    }
}

// ══════════════════════════════════════════════════════════════
// 6. MMCSS present thread registration
//    Register the present thread as a "Games" MMCSS task.
// ══════════════════════════════════════════════════════════════

using AvSetMmMaxThreadCharacteristicsA_fn = HANDLE(WINAPI*)(LPCSTR, LPCSTR, LPDWORD);
using AvSetMmThreadPriority_fn = BOOL(WINAPI*)(HANDLE, int);
using AvRevertMmThreadCharacteristics_fn = BOOL(WINAPI*)(HANDLE);

static HANDLE s_mmcss_handle = nullptr;
static std::atomic<DWORD> s_mmcss_thread_id{0};
static std::atomic<bool> s_mmcss_registered{false};

// AVRT_PRIORITY_HIGH = 2
static constexpr int AVRT_PRIORITY_HIGH_VAL = 2;

static void RegisterPresentThreadMMCSS() {
    // Latch the attempt even on failure. This path runs on every Present.
    if (s_mmcss_registered.load(std::memory_order_relaxed)) return;
    if (s_mmcss_registered.exchange(true, std::memory_order_acq_rel)) return;

    HMODULE avrt = GetModuleHandleA("avrt.dll");
    if (!avrt) avrt = LoadLibraryA("avrt.dll");
    if (!avrt) return;

    auto fnSet = reinterpret_cast<AvSetMmMaxThreadCharacteristicsA_fn>(
        GetProcAddress(avrt, "AvSetMmMaxThreadCharacteristicsA"));
    auto fnPri = reinterpret_cast<AvSetMmThreadPriority_fn>(
        GetProcAddress(avrt, "AvSetMmThreadPriority"));
    if (!fnSet || !fnPri) return;

    DWORD task_index = 0;
    HANDLE h = fnSet("Games", "Window Manager", &task_index);
    if (!h) {
        LOG_WARN("Hardening: AvSetMmMaxThreadCharacteristicsA failed err=%lu",
                 GetLastError());
        return;
    }

    fnPri(h, AVRT_PRIORITY_HIGH_VAL);
    s_mmcss_handle = h;
    const DWORD owner = GetCurrentThreadId();
    s_mmcss_thread_id.store(owner, std::memory_order_release);
    LOG_INFO("Hardening: Present thread %lu registered as MMCSS 'Games' (HIGH)",
             owner);
}

static void UnregisterPresentThreadMMCSS() {
    const DWORD owner = s_mmcss_thread_id.load(std::memory_order_acquire);
    if (!owner) return;

    const DWORD current_tid = GetCurrentThreadId();
    if (current_tid != owner) {
        // Microsoft Learn requires AvRevertMmThreadCharacteristics on the registering thread.
        LOG_WARN("Hardening: skipping cross-thread MMCSS revert (owner=%lu, current=%lu)",
                 owner, current_tid);
        return;
    }

    HMODULE avrt = GetModuleHandleA("avrt.dll");
    if (!avrt) return;

    auto fnRevert = reinterpret_cast<AvRevertMmThreadCharacteristics_fn>(
        GetProcAddress(avrt, "AvRevertMmThreadCharacteristics"));
    if (!fnRevert) return;
    if (!fnRevert(s_mmcss_handle)) {
        LOG_WARN("Hardening: AvRevertMmThreadCharacteristics failed err=%lu",
                 GetLastError());
        return;
    }

    s_mmcss_handle = nullptr;
    s_mmcss_thread_id.store(0, std::memory_order_release);
    s_mmcss_registered.store(false, std::memory_order_release);
}

// ══════════════════════════════════════════════════════════════
// Public API
// ══════════════════════════════════════════════════════════════

void Hardening_Init() {
    RequestTimerResolution();
    ApplyPowerThrottlingBypass();
    ApplyDwmMMCSS();
    ApplyGPUSchedulingPriority();
}

void Hardening_OnDevice(void* dxgi_swapchain) {
    __try { ApplyGPUThreadPriority(dxgi_swapchain); }
    __except(EXCEPTION_EXECUTE_HANDLER) {
        LOG_WARN("Hardening: GPU thread-priority path rejected a COM/driver fault");
    }
}

void Hardening_OnFirstPresent() {
    RegisterPresentThreadMMCSS();
}

void Hardening_Shutdown() {
    ReleaseTimerResolution();
    RestoreGPUSchedulingPriority();
    UnregisterPresentThreadMMCSS();
    // GPU thread priority: restore if we still have a swapchain
    // (caller should pass it, but we can't store it safely here)
    // DWM MMCSS: do NOT disable (system-wide, other apps may rely on it)
}
