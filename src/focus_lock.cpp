#include "focus_lock.h"
#include "config.h"
#include "hooks.h"
#include "swapchain_manager.h"
#include "runtime_lifecycle.h"
#include "logger.h"
#include <MinHook.h>
#include <atomic>

struct WndProcSlot {
    std::atomic<HWND> hwnd{nullptr};
    std::atomic<WNDPROC> orig{nullptr};
    bool in_chain = false;
};

static constexpr size_t kMaxWndProcSlots = 16;
static WndProcSlot s_wndproc_slots[kMaxWndProcSlots];
static SRWLOCK s_focus_lock_mutex = SRWLOCK_INIT;

class FocusLockMutexGuard {
public:
    FocusLockMutexGuard() noexcept { AcquireSRWLockExclusive(&s_focus_lock_mutex); }
    ~FocusLockMutexGuard() noexcept { ReleaseSRWLockExclusive(&s_focus_lock_mutex); }
    FocusLockMutexGuard(const FocusLockMutexGuard&) = delete;
    FocusLockMutexGuard& operator=(const FocusLockMutexGuard&) = delete;
};

static std::atomic<HWND> s_hwnd{nullptr};
static std::atomic<bool> s_installed{false};

static WNDPROC LookupOrigWndProc(HWND hwnd) noexcept {
    for (const auto& slot : s_wndproc_slots) {
        if (slot.hwnd.load(std::memory_order_acquire) == hwnd)
            return slot.orig.load(std::memory_order_acquire);
    }
    return nullptr;
}

static WndProcSlot* FindSlotLocked(HWND hwnd) noexcept {
    for (auto& slot : s_wndproc_slots) {
        if (slot.hwnd.load(std::memory_order_relaxed) == hwnd)
            return &slot;
    }
    return nullptr;
}

static WndProcSlot* FindEmptySlotLocked() noexcept {
    for (auto& slot : s_wndproc_slots) {
        if (slot.hwnd.load(std::memory_order_relaxed) == nullptr)
            return &slot;
    }
    return nullptr;
}

static HWND (WINAPI *s_orig_GetForegroundWindow)() = nullptr;
static HWND (WINAPI *s_orig_GetActiveWindow)() = nullptr;
static HWND (WINAPI *s_orig_GetFocus)() = nullptr;
static BOOL (WINAPI *s_orig_ClipCursor)(const RECT*) = nullptr;

static HWND WINAPI Hook_GetForegroundWindow() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_hwnd.load(std::memory_order_acquire);
    if (!callback.IsStopping() &&
        s_installed.load(std::memory_order_acquire) && hwnd)
        return hwnd;
    return s_orig_GetForegroundWindow ? s_orig_GetForegroundWindow() : nullptr;
}

static HWND WINAPI Hook_GetActiveWindow() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_hwnd.load(std::memory_order_acquire);
    if (!callback.IsStopping() &&
        s_installed.load(std::memory_order_acquire) && hwnd)
        return hwnd;
    return s_orig_GetActiveWindow ? s_orig_GetActiveWindow() : nullptr;
}

static HWND WINAPI Hook_GetFocus() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_hwnd.load(std::memory_order_acquire);
    if (!callback.IsStopping() &&
        s_installed.load(std::memory_order_acquire) && hwnd)
        return hwnd;
    return s_orig_GetFocus ? s_orig_GetFocus() : nullptr;
}

static BOOL WINAPI Hook_ClipCursor(const RECT* lpRect) {
    RuntimeCallbackGuard callback;
    // When focus lock is active and the real foreground window isn't ours,
    // release the cursor clip so the mouse can move to other monitors.
    if (!callback.IsStopping() &&
        s_installed.load(std::memory_order_acquire) &&
        s_orig_GetForegroundWindow) {
        HWND real_fg = s_orig_GetForegroundWindow();
        if (real_fg != s_hwnd.load(std::memory_order_acquire)) {
            // Window is actually unfocused — release clip
            return s_orig_ClipCursor ? s_orig_ClipCursor(nullptr) : FALSE;
        }
    }
    return s_orig_ClipCursor ? s_orig_ClipCursor(lpRect) : FALSE;
}

static LRESULT CALLBACK FocusLockWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    RuntimeCallbackGuard callback;
    const WNDPROC original = LookupOrigWndProc(hwnd);
    if (!callback.IsStopping() &&
        s_installed.load(std::memory_order_acquire) &&
        hwnd == s_hwnd.load(std::memory_order_acquire)) {
        if (msg == WM_ACTIVATEAPP && wParam == FALSE)
            return 0;
        if (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
            return 0;
        if (msg == WM_KILLFOCUS)
            return 0;
    }
    return original
        ? CallWindowProcW(original, hwnd, msg, wParam, lParam)
        : DefWindowProcW(hwnd, msg, wParam, lParam);
}

void FocusLock_Install(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    FocusLockMutexGuard mutex_guard;
    if (s_installed.load(std::memory_order_relaxed)) return;

    WndProcSlot* slot = FindSlotLocked(hwnd);
    if (slot && slot->in_chain) {
        // Already sitting inside this window's subclass chain (kept as pass-through behind an outer subclass).
        // Re-activate without replacing GWLP_WNDPROC again, which would form a recursion cycle.
        s_hwnd.store(hwnd, std::memory_order_release);
    } else {
        if (!slot) slot = FindEmptySlotLocked();
        if (!slot) {
            LOG_WARN("FocusLock: no free WndProc slot for HWND %p", hwnd);
            return;
        }
        const LONG_PTR current_proc = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
        if (current_proc == 0) {
            LOG_WARN("FocusLock: GetWindowLongPtrW failed on HWND %p (err=%lu)", hwnd, GetLastError());
            return;
        }
        if (current_proc != reinterpret_cast<LONG_PTR>(FocusLockWndProc)) {
            slot->orig.store(reinterpret_cast<WNDPROC>(current_proc), std::memory_order_release);
            slot->hwnd.store(hwnd, std::memory_order_release);

            SetLastError(0);
            const LONG_PTR prev = SetWindowLongPtrW(
                hwnd,
                GWLP_WNDPROC,
                reinterpret_cast<LONG_PTR>(FocusLockWndProc));
            const DWORD err = GetLastError();
            if (prev == 0 && err != 0) {
                slot->hwnd.store(nullptr, std::memory_order_release);
                slot->orig.store(nullptr, std::memory_order_release);
                LOG_WARN("FocusLock: SetWindowLongPtrW failed on HWND %p (err=%lu)", hwnd, err);
                return;
            }
            if (prev != 0 && prev != reinterpret_cast<LONG_PTR>(FocusLockWndProc))
                slot->orig.store(reinterpret_cast<WNDPROC>(prev), std::memory_order_release);
        } else {
            slot->hwnd.store(hwnd, std::memory_order_release);
        }
        slot->in_chain = true;
        s_hwnd.store(hwnd, std::memory_order_release);
    }

    // The creates below need the install lock (the batch only takes it at its first enable), so the site holds it
    // as before. One batch: the four hooks are enabled by one MinHook freeze instead of four.
    HookInstallGuard install_lock;
    if (!install_lock) {
        s_hwnd.store(nullptr, std::memory_order_release);
        return;
    }
    HookBatch hook_install(HookBatchSite::FocusLock);
    if (!hook_install) {
        s_hwnd.store(nullptr, std::memory_order_release);
        return;
    }

    void* target_fg = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetForegroundWindow");
    void* target_aw = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetActiveWindow");
    void* target_gf = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetFocus");

    if (target_fg)
        Hooks_CreateHook(target_fg, reinterpret_cast<void*>(Hook_GetForegroundWindow),
                         reinterpret_cast<void**>(&s_orig_GetForegroundWindow));
    if (target_aw)
        Hooks_CreateHook(target_aw, reinterpret_cast<void*>(Hook_GetActiveWindow),
                         reinterpret_cast<void**>(&s_orig_GetActiveWindow));
    if (target_gf)
        Hooks_CreateHook(target_gf, reinterpret_cast<void*>(Hook_GetFocus),
                         reinterpret_cast<void**>(&s_orig_GetFocus));

    void* target_cc = GetProcAddress(GetModuleHandleW(L"user32.dll"), "ClipCursor");
    Hooks_PinTargetModule(target_fg);
    Hooks_PinTargetModule(target_aw);
    Hooks_PinTargetModule(target_gf);
    Hooks_PinTargetModule(target_cc);
    if (target_cc)
        Hooks_CreateHook(target_cc, reinterpret_cast<void*>(Hook_ClipCursor),
                         reinterpret_cast<void**>(&s_orig_ClipCursor));

    if (target_fg) Hooks_EnableOrQueue(target_fg);
    if (target_aw) Hooks_EnableOrQueue(target_aw);
    if (target_gf) Hooks_EnableOrQueue(target_gf);
    if (target_cc) Hooks_EnableOrQueue(target_cc);
    hook_install.Apply();

    s_installed.store(true, std::memory_order_release);
    unsigned enabled = 0;
    for (void* target : { target_fg, target_aw, target_gf, target_cc })
        if (target && Hooks_TargetEnabled(target)) ++enabled;
    LOG_INFO("FocusLock: installed on HWND %p (%u of 4 hooks enabled)", hwnd, enabled);
}

void FocusLock_Remove() {
    FocusLockMutexGuard mutex_guard;
    if (!s_installed.exchange(false, std::memory_order_acq_rel)) return;
    const HWND hwnd = s_hwnd.exchange(nullptr, std::memory_order_acq_rel);
    if (!hwnd) return;
    WndProcSlot* slot = FindSlotLocked(hwnd);
    if (!IsWindow(hwnd)) {
        if (slot) {
            slot->in_chain = false;
            slot->hwnd.store(nullptr, std::memory_order_release);
            slot->orig.store(nullptr, std::memory_order_release);
        }
        LOG_INFO("FocusLock: removed (window already destroyed)");
        return;
    }
    if (slot) {
        const WNDPROC original = slot->orig.load(std::memory_order_acquire);
        if (original &&
            GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(FocusLockWndProc)) {
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(original));
            slot->in_chain = false;
        }
        // If another subclass sits above FocusLockWndProc, keep slot->hwnd/slot->orig/in_chain intact so
        // FocusLockWndProc remains a safe per-HWND pass-through without severing outer subclasses.
    }
    LOG_INFO("FocusLock: removed");
}

bool FocusLock_IsActive() {
    return s_installed.load(std::memory_order_acquire);
}

HWND FocusLock_RealGetForegroundWindow() {
    if (s_orig_GetForegroundWindow)
        return s_orig_GetForegroundWindow();
    return GetForegroundWindow();
}
