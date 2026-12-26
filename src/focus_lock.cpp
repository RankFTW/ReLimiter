#include "focus_lock.h"
#include "config.h"
#include "hooks.h"
#include "swapchain_manager.h"
#include "runtime_lifecycle.h"
#include "logger.h"
#include <MinHook.h>
#include <atomic>
#include <mutex>

// Install/remove serialize writers. Window callbacks never take the writer lock.
// Keep detached entries until a quiescent point, including on failed replacement.
struct WndProcSlot {
    std::atomic<HWND> hwnd{nullptr};
    std::atomic<WNDPROC> orig{nullptr};
    std::atomic<bool> in_chain{false};
};

static WndProcSlot s_wndproc_slots[32];
static std::mutex s_focus_lock_mutex;
static std::atomic<unsigned> s_readers{0};
static std::atomic<HWND> s_hwnd{nullptr};

static WndProcSlot* FindSlot(HWND hwnd) noexcept {
    for (auto& slot : s_wndproc_slots)
        if (slot.hwnd.load() == hwnd) return &slot;
    return nullptr;
}

static HWND (WINAPI *s_orig_GetForegroundWindow)() = nullptr;
static HWND (WINAPI *s_orig_GetActiveWindow)() = nullptr;
static HWND (WINAPI *s_orig_GetFocus)() = nullptr;
static BOOL (WINAPI *s_orig_ClipCursor)(const RECT*) = nullptr;

static HWND WINAPI Hook_GetForegroundWindow() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_hwnd.load(std::memory_order_acquire);
    if (!callback.IsStopping() && hwnd)
        return hwnd;
    return s_orig_GetForegroundWindow ? s_orig_GetForegroundWindow() : nullptr;
}

static HWND WINAPI Hook_GetActiveWindow() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_hwnd.load(std::memory_order_acquire);
    if (!callback.IsStopping() && hwnd)
        return hwnd;
    return s_orig_GetActiveWindow ? s_orig_GetActiveWindow() : nullptr;
}

static HWND WINAPI Hook_GetFocus() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_hwnd.load(std::memory_order_acquire);
    if (!callback.IsStopping() && hwnd)
        return hwnd;
    return s_orig_GetFocus ? s_orig_GetFocus() : nullptr;
}

static BOOL WINAPI Hook_ClipCursor(const RECT* lpRect) {
    RuntimeCallbackGuard callback;
    // When focus lock is active and the real foreground window isn't ours,
    // release the cursor clip so the mouse can move to other monitors.
    const HWND hwnd = s_hwnd.load(std::memory_order_acquire);
    if (!callback.IsStopping() && hwnd && s_orig_GetForegroundWindow) {
        HWND real_fg = s_orig_GetForegroundWindow();
        if (real_fg != hwnd) {
            // Window is actually unfocused — release clip
            return s_orig_ClipCursor ? s_orig_ClipCursor(nullptr) : FALSE;
        }
    }
    return s_orig_ClipCursor ? s_orig_ClipCursor(lpRect) : FALSE;
}

static LRESULT CALLBACK FocusLockWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Pin before lifecycle entry. Copy the proc before forwarding, including
    // reentrant calls. Destruction needs the slot until forwarding completes.
    s_readers.fetch_add(1);
    RuntimeCallbackGuard callback;
    WndProcSlot* slot = FindSlot(hwnd);
    const WNDPROC original = slot ? slot->orig.load() : nullptr;
    if (msg != WM_NCDESTROY) s_readers.fetch_sub(1);
    if (!callback.IsStopping() && hwnd == s_hwnd.load()) {
        if (msg == WM_ACTIVATEAPP && wParam == FALSE)
            return 0;
        if (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
            return 0;
        if (msg == WM_KILLFOCUS)
            return 0;
    }
    const LRESULT result = original
        ? CallWindowProcW(original, hwnd, msg, wParam, lParam)
        : DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == WM_NCDESTROY) {
        if (slot) slot->in_chain.store(false);
        s_hwnd.compare_exchange_strong(hwnd, nullptr);
        s_readers.fetch_sub(1);
    }
    return result;
}

void FocusLock_Install(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    // The creates below need the install lock (the batch only takes it at its first enable), so the site holds it
    // as before. One batch: the four hooks are enabled by one MinHook freeze instead of four.
    HookInstallGuard install_lock;
    if (!install_lock) return;
    HookBatch hook_install(HookBatchSite::FocusLock);
    if (!hook_install) return;

    // Shutdown closes hook admission before Remove, which only takes this mutex.
    std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
    if (s_hwnd.load() || !IsWindow(hwnd)) return;
    WndProcSlot* slot = FindSlot(hwnd);
    if (!slot || !slot->in_chain.load()) {
        const auto current = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
        if (!current || current == FocusLockWndProc) {
            LOG_WARN("FocusLock: missing original WndProc on HWND %p", hwnd);
            return;
        }
        if (!slot) slot = FindSlot(nullptr);
        if (!slot) {
            for (auto& candidate : s_wndproc_slots) {
                // Sequential consistency pairs this check with callback entry.
                // Check detachment first, then exclude pre-detach readers.
                if (!candidate.in_chain.load() && !s_readers.load()) {
                    slot = &candidate;
                    break;
                }
            }
        }
        if (!slot || (slot->hwnd.load() && slot->orig.load() != current && s_readers.load())) {
            LOG_WARN("FocusLock: no safe WndProc slot for HWND %p", hwnd);
            return;
        }
        slot->orig.store(current);
        slot->hwnd.store(hwnd);
        slot->in_chain.store(true);
        SetLastError(ERROR_SUCCESS);
        const auto prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(FocusLockWndProc)));
        if (!prev && GetLastError() != ERROR_SUCCESS) {
            slot->in_chain.store(false);
            LOG_WARN("FocusLock: WndProc replacement failed on HWND %p (err=%lu)", hwnd, GetLastError());
            return;
        }
        if (prev && prev != FocusLockWndProc) slot->orig.store(prev);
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

    s_hwnd.store(hwnd);
    // WM_NCDESTROY can run during hook installation.
    if (!slot->in_chain.load()) {
        s_hwnd.store(nullptr);
        return;
    }
    unsigned enabled = 0;
    for (void* target : { target_fg, target_aw, target_gf, target_cc })
        if (target && Hooks_TargetEnabled(target)) ++enabled;
    LOG_INFO("FocusLock: installed on HWND %p (%u of 4 hooks enabled)", hwnd, enabled);
}

void FocusLock_Remove() {
    std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
    const HWND hwnd = s_hwnd.exchange(nullptr);
    if (!hwnd) return;
    WndProcSlot* slot = FindSlot(hwnd);
    // An outer subclass still calls us. Keep forwarding until destruction
    // or until we are again at the head and can restore our predecessor.
    if (slot && slot->in_chain.load() &&
        GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(FocusLockWndProc) &&
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(slot->orig.load())))
        slot->in_chain.store(false);
    LOG_INFO("FocusLock: removed");
}

bool FocusLock_IsActive() {
    return s_hwnd.load(std::memory_order_acquire) != nullptr;
}

HWND FocusLock_RealGetForegroundWindow() {
    if (s_orig_GetForegroundWindow)
        return s_orig_GetForegroundWindow();
    return GetForegroundWindow();
}
