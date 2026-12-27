#include "focus_lock.h"
#include "config.h"
#include "hooks.h"
#include "swapchain_manager.h"
#include "runtime_lifecycle.h"
#include "logger.h"
#include <MinHook.h>
#include <atomic>
#include <mutex>
#include <array>
#include <utility>

// Only the window owner mutates its subclass chain.
// Windows may already have dispatched a call that has not entered our proc.
// Even a detached slot therefore belongs to its HWND for the module lifetime.
struct WndProcSlot {
    std::atomic<HWND> hwnd{nullptr};
    std::atomic<WNDPROC> orig{nullptr};
    std::atomic<bool> in_chain{false};
};

static constexpr size_t kMaxWndProcSlots = 64, kNoSlot = kMaxWndProcSlots;
static WndProcSlot s_wndproc_slots[kMaxWndProcSlots];
static std::atomic<bool> s_installed{false};
static std::atomic<size_t> s_active_slot{kNoSlot};
static std::atomic<WPARAM> s_next_probe{1}, s_expected_probe{0}, s_probe_hit_token{0};
static std::atomic<size_t> s_probe_hit_slot{kNoSlot};
static std::mutex s_focus_lock_mutex;
static std::atomic<HWND> s_hwnd{nullptr};
static constexpr LRESULT kProbeMagic = 0x524C464C;

static UINT OwnerOpMessage() {
    static const UINT message = RegisterWindowMessageW(L"ReLimiter_FocusLock_OwnerOp");
    return message;
}

static UINT ChainProbeMessage() {
    static const UINT message = RegisterWindowMessageW(L"ReLimiter_FocusLock_Probe");
    return message;
}

static std::atomic<decltype(&GetForegroundWindow)> s_orig_GetForegroundWindow{nullptr};
static std::atomic<decltype(&GetActiveWindow)> s_orig_GetActiveWindow{nullptr};
static std::atomic<decltype(&GetFocus)> s_orig_GetFocus{nullptr};
static std::atomic<decltype(&ClipCursor)> s_orig_ClipCursor{nullptr};

static HWND WINAPI Hook_GetForegroundWindow() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_installed.load() ? s_hwnd.load() : nullptr;
    if (!callback.IsStopping() && hwnd)
        return hwnd;
    const auto original = s_orig_GetForegroundWindow.load(std::memory_order_acquire);
    return original ? original() : nullptr;
}

static HWND WINAPI Hook_GetActiveWindow() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_installed.load() ? s_hwnd.load() : nullptr;
    if (!callback.IsStopping() && hwnd)
        return hwnd;
    const auto original = s_orig_GetActiveWindow.load();
    return original ? original() : nullptr;
}

static HWND WINAPI Hook_GetFocus() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_installed.load() ? s_hwnd.load() : nullptr;
    if (!callback.IsStopping() && hwnd)
        return hwnd;
    const auto original = s_orig_GetFocus.load();
    return original ? original() : nullptr;
}

static BOOL WINAPI Hook_ClipCursor(const RECT* lpRect) {
    RuntimeCallbackGuard callback;
    // When focus lock is active and the real foreground window isn't ours,
    // release the cursor clip so the mouse can move to other monitors.
    const HWND hwnd = s_installed.load() ? s_hwnd.load() : nullptr;
    const auto original = s_orig_ClipCursor.load();
    const auto foreground = s_orig_GetForegroundWindow.load(std::memory_order_acquire);
    if (!callback.IsStopping() && hwnd && foreground) {
        HWND real_fg = foreground();
        if (real_fg != hwnd) {
            // Window is actually unfocused — release clip
            return original ? original(nullptr) : FALSE;
        }
    }
    return original ? original(lpRect) : FALSE;
}

template<size_t Index>
static LRESULT CALLBACK FocusLockWndProcSlot(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    RuntimeCallbackGuard callback;
    auto& slot = s_wndproc_slots[Index];
    if (hwnd != slot.hwnd.load()) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg && msg == OwnerOpMessage()) return 0;
    if (msg && msg == ChainProbeMessage() && wParam && wParam == s_expected_probe.load()) {
        // The outer proc can discard our return value. Publish the hit directly.
        s_probe_hit_slot.store(Index, std::memory_order_release);
        s_probe_hit_token.store(wParam, std::memory_order_release);
        return kProbeMagic;
    }
    if (!callback.IsStopping() && s_installed.load() && Index == s_active_slot.load(std::memory_order_acquire) &&
        hwnd == s_hwnd.load(std::memory_order_acquire)) {
        if ((msg == WM_ACTIVATEAPP && wParam == FALSE) ||
            (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) ||
            msg == WM_KILLFOCUS) {
            // Release any active cursor clip when the user actually Alt-Tabs away;
            // swallowing the focus-loss message otherwise leaves the game's clip active.
            if (const auto original_clip = s_orig_ClipCursor.load(std::memory_order_acquire))
                original_clip(nullptr);
            else
                ClipCursor(nullptr);
            return 0;
        }
    }
    const LRESULT result = CallWindowProcW(slot.orig.load(), hwnd, msg, wParam, lParam);
    if (msg == WM_NCDESTROY) {
        slot.in_chain.store(false);
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        if (s_active_slot.load() == Index) {
            s_installed.store(false);
            s_active_slot.store(kNoSlot);
            s_hwnd.store(nullptr);
        }
    }
    return result;
}

template<size_t... Indices>
static constexpr auto MakeWndProcThunks(std::index_sequence<Indices...>) {
    return std::array<WNDPROC, sizeof...(Indices)>{ &FocusLockWndProcSlot<Indices>... };
}
static constexpr auto kWndProcThunks = MakeWndProcThunks(std::make_index_sequence<kMaxWndProcSlots>{});

static bool PrepareUserHooks() {
    HookInstallGuard install_lock;
    if (!install_lock) return false;
    HookBatch batch(HookBatchSite::FocusLock);
    if (!batch) return false;

    const auto prepare = [](const char* name, auto detour, auto* original) {
        void* target = GetProcAddress(GetModuleHandleW(L"user32.dll"), name);
        void* trampoline = nullptr;
        if (target && Hooks_CreateHook(target, reinterpret_cast<void*>(detour), &trampoline) == MH_OK && trampoline)
            original->store(reinterpret_cast<decltype(detour)>(trampoline));
        if (target) Hooks_PinTargetModule(target);
        return target;
    };
    void* targets[] = {
        prepare("GetForegroundWindow", Hook_GetForegroundWindow, &s_orig_GetForegroundWindow),
        prepare("GetActiveWindow", Hook_GetActiveWindow, &s_orig_GetActiveWindow),
        prepare("GetFocus", Hook_GetFocus, &s_orig_GetFocus),
        prepare("ClipCursor", Hook_ClipCursor, &s_orig_ClipCursor)
    };
    for (auto* target : targets)
        if (target) Hooks_EnableOrQueue(target);
    batch.Apply();
    unsigned enabled = 0;
    for (auto* target : targets)
        if (target && Hooks_TargetEnabled(target)) ++enabled;
    LOG_INFO("FocusLock: %u of 4 hooks enabled", enabled);
    return true;
}

static void RestoreOnOwner(HWND hwnd, size_t index) {
    auto& slot = s_wndproc_slots[index];
    const auto thunk = reinterpret_cast<LONG_PTR>(kWndProcThunks[index]);
    if (slot.in_chain.load() && GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == thunk) {
        const auto prev = SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(slot.orig.load()));
        if (prev == thunk)
            slot.in_chain.store(false);
        else if (prev)
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, prev); // raced an outer subclass, restore its head
    }
}

static size_t InstallOnOwner(HWND hwnd) {
    const auto head = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
    size_t index = kNoSlot;
    bool probe_needed = false;
    for (size_t i = 0; i < kMaxWndProcSlots; ++i) {
        if (head == kWndProcThunks[i]) {
            index = i;
            break;
        }
        const auto& slot = s_wndproc_slots[i];
        if (slot.hwnd.load() == hwnd && slot.in_chain.load()) probe_needed = true;
    }
    // Already on the owner thread. An overlay may swallow the probe or discard its result.
    if (index == kNoSlot && probe_needed) {
        const UINT message = ChainProbeMessage();
        WPARAM token = s_next_probe.fetch_add(1);
        if (!token) token = s_next_probe.fetch_add(1);
        WPARAM idle = 0;
        if (!message || !s_expected_probe.compare_exchange_strong(idle, token)) return kNoSlot;
        SendMessageW(hwnd, message, token, 0);
        if (s_probe_hit_token.load(std::memory_order_acquire) == token)
            index = s_probe_hit_slot.load(std::memory_order_acquire);
        s_expected_probe.store(0);
    }
    if (RuntimeLifecycle_IsStopping() || !IsWindow(hwnd)) return kNoSlot;
    const auto current = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
    if (!current || current != head) return kNoSlot;
    if (index != kNoSlot) {
        auto& slot = s_wndproc_slots[index];
        if (slot.hwnd.load() != hwnd || !slot.orig.load()) return kNoSlot;
        if (current == kWndProcThunks[index]) slot.in_chain.store(true);
    } else {
        // After a clean detach the same HWND and predecessor can use their
        // original thunk again. An unacknowledged chain always gets a fresh one.
        size_t vacant = kNoSlot;
        for (size_t i = 0; i < kMaxWndProcSlots; ++i) {
            auto& candidate = s_wndproc_slots[i];
            if (!candidate.hwnd.load()) {
                vacant = i;
                break;
            }
            if (!probe_needed && candidate.hwnd.load() == hwnd && !candidate.in_chain.load() &&
                candidate.orig.load() == current) {
                index = i;
                break;
            }
        }
        const bool fresh = index == kNoSlot;
        if (fresh) index = vacant;
        if (index == kNoSlot) {
            LOG_WARN("FocusLock: no safe WndProc slot for HWND %p", hwnd);
            return kNoSlot;
        }
        auto& slot = s_wndproc_slots[index];
        const auto thunk = kWndProcThunks[index];
        SetLastError(ERROR_SUCCESS);
        const auto prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(thunk)));
        if (!prev) {
            const DWORD error = GetLastError();
            // Never restore a stale pre-read, even for a malformed null chain.
            if (error == ERROR_SUCCESS)
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(DefWindowProcW));
            LOG_WARN("FocusLock: missing WndProc predecessor on HWND %p (err=%lu)", hwnd, error);
            return kNoSlot;
        }
        if (prev == thunk) return kNoSlot;
        // No message pump or foreign calls between the exchange and publication.
        if (fresh) {
            slot.orig.store(prev);
            slot.hwnd.store(hwnd);
        } else if (prev != slot.orig.load()) {
            const auto displaced = SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(prev));
            if (displaced && displaced != reinterpret_cast<LONG_PTR>(thunk)) {
                slot.in_chain.store(true);
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, displaced);
            }
            return kNoSlot;
        }
        slot.in_chain.store(true);
    }
    return index;
}

// One owner may mutate the slot table at a time. Keep the latest request
// separate so a retarget can supersede even a restore already in progress.
// The mutex protects handoff and activation, never message dispatch.
struct OwnerOp {
    HWND hwnd = nullptr;
    WPARAM token = 0;
    size_t remove_slot = kNoSlot;
    HHOOK hook = nullptr;
    HANDLE sender = nullptr;
    bool deferred = false;
};
static OwnerOp s_op;
static WPARAM s_next_op = 0;
static bool s_executing = false;
static bool s_activate_on_completion = false;

static OwnerOp ReserveLocked(HWND hwnd, size_t remove_slot = kNoSlot) {
    if (!++s_next_op) ++s_next_op;
    s_op = {hwnd, s_next_op, remove_slot};
    return s_op;
}

static DWORD WindowOwner(HWND hwnd) {
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    return pid == GetCurrentProcessId() ? tid : 0;
}

// Called with s_focus_lock_mutex held. A zero token means no pending work.
static HHOOK CancelPendingLocked() {
    s_activate_on_completion = false;
    const HHOOK hook = s_op.hook;
    if (s_op.sender) CloseHandle(s_op.sender);
    s_op = {};
    return hook;
}

static void RunOnWindowOwnerThread(const OwnerOp& request);

static void ExecuteOnOwner(HWND hwnd, WPARAM token) {
    if (WindowOwner(hwnd) != GetCurrentThreadId()) return;
    OwnerOp request;
    {
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        if (!token || s_op.token != token || s_op.hwnd != hwnd || s_executing) return;
        request = s_op;
        s_op = {};
        s_executing = true;
        s_activate_on_completion = request.remove_slot == kNoSlot;
    }
    if (request.hook) UnhookWindowsHookEx(request.hook);
    if (request.sender) CloseHandle(request.sender);

    size_t installed = kNoSlot;
    if (request.remove_slot != kNoSlot)
        RestoreOnOwner(hwnd, request.remove_slot);
    else if (!RuntimeLifecycle_IsStopping())
        installed = InstallOnOwner(hwnd);

    OwnerOp next;
    bool refused = false;
    {
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        if (s_activate_on_completion && !RuntimeLifecycle_IsStopping()) {
            if (installed != kNoSlot) {
                s_hwnd.store(hwnd);
                s_active_slot.store(installed);
                s_installed.store(true);
            } else {
                refused = true;
            }
        }
        s_activate_on_completion = false;
        s_executing = false;
        if (s_op.deferred) next = s_op;
    }
    if (refused) LOG_WARN("FocusLock: owner declined subclass for HWND %p", hwnd);
    if (next.token) RunOnWindowOwnerThread(next);
}

static LRESULT CALLBACK OwnerDispatchHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto* message = reinterpret_cast<const CWPSTRUCT*>(lp);
        if (message->message && message->message == OwnerOpMessage()) {
            RuntimeCallbackGuard callback;
            ExecuteOnOwner(message->hwnd, message->wParam);
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static void RunOnWindowOwnerThread(const OwnerOp& request) {
    const DWORD owner = WindowOwner(request.hwnd);
    const bool local = owner == GetCurrentThreadId();
    const UINT message = local ? 0 : OwnerOpMessage();
    bool hooked = false;
    {
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        if (s_op.token != request.token) return;
        if (request.remove_slot == kNoSlot && RuntimeLifecycle_IsStopping()) {
            s_op = {};
            return;
        }
        if (s_executing) {
            s_op.deferred = true;
            return;
        }
        if (owner && message)
            s_op.hook = SetWindowsHookExW(WH_CALLWNDPROC, OwnerDispatchHook, nullptr, owner);
        hooked = s_op.hook != nullptr;
        if (hooked && request.remove_slot == kNoSlot)
            s_op.sender = OpenThread(SYNCHRONIZE, FALSE, GetCurrentThreadId());
        if (!local && !hooked) s_op = {};
    }
    if (local) {
        ExecuteOnOwner(request.hwnd, request.token);
        return;
    }
    if (!hooked) {
        LOG_WARN("FocusLock: owner hook unavailable for HWND %p", request.hwnd);
        return;
    }
    // A window thread may be waiting for this very Present to return.
    if (request.remove_slot != kNoSlot && RuntimeLifecycle_IsStopping()) {
        DWORD_PTR result = 0;
        SendMessageTimeoutW(request.hwnd, message, request.token, 0,
                            SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &result);
    } else if (SendNotifyMessageW(request.hwnd, message, request.token, 0)) {
        return; // The owner takes and unhooks the request upon delivery.
    }
    HHOOK hook;
    {
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        if (s_op.token != request.token) return;
        hook = CancelPendingLocked();
    }
    if (hook) UnhookWindowsHookEx(hook);
    LOG_WARN("FocusLock: owner notification failed for HWND %p", request.hwnd);
}

void FocusLock_RefreshPending() {
    // Windows drops a thread hook when its installer exits. A replacement
    // render thread can resume the same request without enabling hooks again.
    OwnerOp request;
    HHOOK old_hook;
    {
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        if (!s_op.sender || WaitForSingleObject(s_op.sender, 0) != WAIT_OBJECT_0) return;
        const HWND hwnd = s_op.hwnd;
        old_hook = CancelPendingLocked();
        request = ReserveLocked(hwnd);
    }
    if (old_hook) UnhookWindowsHookEx(old_hook);
    RunOnWindowOwnerThread(request);
}

void FocusLock_Install(HWND hwnd) {
    if (RuntimeLifecycle_IsStopping() || !hwnd || !IsWindow(hwnd) || !WindowOwner(hwnd)) return;
    OwnerOp request;
    HHOOK old_hook;
    {
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        if (s_installed.load()) return;
        old_hook = CancelPendingLocked();
        request = ReserveLocked(hwnd);
    }
    if (old_hook) UnhookWindowsHookEx(old_hook);
    if (!PrepareUserHooks()) {
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        if (s_op.token == request.token) s_op = {};
        return;
    }
    RunOnWindowOwnerThread(request);
}

void FocusLock_Remove() {
    OwnerOp request;
    HHOOK old_hook;
    {
        std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
        old_hook = CancelPendingLocked();
        s_installed.store(false);
        const size_t index = s_active_slot.exchange(kNoSlot);
        const HWND hwnd = s_hwnd.exchange(nullptr);
        if (hwnd && index != kNoSlot) request = ReserveLocked(hwnd, index);
    }
    if (old_hook) UnhookWindowsHookEx(old_hook);
    if (request.token) RunOnWindowOwnerThread(request);
}

bool FocusLock_IsActive() {
    return s_installed.load();
}

bool FocusLock_IsPending() {
    std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
    return s_activate_on_completion || (s_op.token && s_op.remove_slot == kNoSlot);
}

HWND FocusLock_RealGetForegroundWindow() {
    const auto original = s_orig_GetForegroundWindow.load(std::memory_order_acquire);
    return original ? original() : GetForegroundWindow();
}
