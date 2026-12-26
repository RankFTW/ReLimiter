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

// Install/remove serialize writers. Window callbacks never take the writer lock.
// Windows may already have dispatched a call that has not entered our proc.
// Even a detached slot therefore belongs to its HWND for the module lifetime.
struct WndProcSlot {
    std::atomic<HWND> hwnd{nullptr};
    std::atomic<WNDPROC> orig{nullptr};
    std::atomic<bool> in_chain{false};
};

static constexpr size_t kMaxWndProcSlots = 64, kNoSlot = kMaxWndProcSlots;
static WndProcSlot s_wndproc_slots[kMaxWndProcSlots];
// The sentinel is the uninstalled state, published with the active index.
static std::atomic<size_t> s_active_slot{kNoSlot};
static std::atomic<WPARAM> s_next_probe{1}, s_expected_probe{0}, s_probe_hit_token{0};
static std::atomic<size_t> s_probe_hit_slot{kNoSlot};
static std::mutex s_focus_lock_mutex;
static std::atomic<HWND> s_hwnd{nullptr};
static constexpr LRESULT kProbeMagic = 0x524C464C;

static UINT ChainProbeMessage() {
    static const UINT message = RegisterWindowMessageW(L"ReLimiter_FocusLock_Probe");
    return message;
}

static std::atomic<decltype(&GetForegroundWindow)> s_orig_GetForegroundWindow{nullptr};
static HWND (WINAPI *s_orig_GetActiveWindow)() = nullptr;
static HWND (WINAPI *s_orig_GetFocus)() = nullptr;
static BOOL (WINAPI *s_orig_ClipCursor)(const RECT*) = nullptr;

static HWND WINAPI Hook_GetForegroundWindow() {
    RuntimeCallbackGuard callback;
    const HWND hwnd = s_hwnd.load(std::memory_order_acquire);
    if (!callback.IsStopping() && hwnd)
        return hwnd;
    const auto original = s_orig_GetForegroundWindow.load(std::memory_order_acquire);
    return original ? original() : nullptr;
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
    const auto foreground = s_orig_GetForegroundWindow.load(std::memory_order_acquire);
    if (!callback.IsStopping() && hwnd && foreground) {
        HWND real_fg = foreground();
        if (real_fg != hwnd) {
            // Window is actually unfocused — release clip
            return s_orig_ClipCursor ? s_orig_ClipCursor(nullptr) : FALSE;
        }
    }
    return s_orig_ClipCursor ? s_orig_ClipCursor(lpRect) : FALSE;
}

template<size_t Index>
static LRESULT CALLBACK FocusLockWndProcSlot(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    RuntimeCallbackGuard callback;
    auto& slot = s_wndproc_slots[Index];
    if (hwnd != slot.hwnd.load()) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg && msg == ChainProbeMessage() && wParam && wParam == s_expected_probe.load()) {
        // The outer proc can discard our return value. Publish the hit directly.
        s_probe_hit_slot.store(Index, std::memory_order_release);
        s_probe_hit_token.store(wParam, std::memory_order_release);
        return kProbeMagic;
    }
    if (!callback.IsStopping() && Index == s_active_slot.load(std::memory_order_acquire) &&
        hwnd == s_hwnd.load(std::memory_order_acquire)) {
        if (msg == WM_ACTIVATEAPP && wParam == FALSE)
            return 0;
        if (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
            return 0;
        if (msg == WM_KILLFOCUS)
            return 0;
    }
    const LRESULT result = CallWindowProcW(slot.orig.load(), hwnd, msg, wParam, lParam);
    if (msg == WM_NCDESTROY) {
        slot.in_chain.store(false);
        size_t active = Index;
        if (s_active_slot.compare_exchange_strong(active, kNoSlot))
            s_hwnd.compare_exchange_strong(hwnd, nullptr);
    }
    return result;
}

template<size_t... Indices>
static constexpr auto MakeWndProcThunks(std::index_sequence<Indices...>) {
    return std::array<WNDPROC, sizeof...(Indices)>{ &FocusLockWndProcSlot<Indices>... };
}
static constexpr auto kWndProcThunks = MakeWndProcThunks(std::make_index_sequence<kMaxWndProcSlots>{});

void FocusLock_Install(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || s_hwnd.load()) return;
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
    // Probe outside both installer locks. A missed probe is never evidence
    // that a saved predecessor can be overwritten.
    if (index == kNoSlot && probe_needed) {
        const UINT message = ChainProbeMessage();
        WPARAM token = s_next_probe.fetch_add(1);
        if (!token) token = s_next_probe.fetch_add(1);
        WPARAM idle = 0;
        if (!message || !s_expected_probe.compare_exchange_strong(idle, token)) return;
        DWORD_PTR reply = 0;
        const auto sent = SendMessageTimeoutW(hwnd, message, token, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 20, &reply);
        if (s_probe_hit_token.load(std::memory_order_acquire) == token)
            index = s_probe_hit_slot.load(std::memory_order_acquire);
        s_expected_probe.store(0);
        if (!sent && index == kNoSlot) return;
    }
    // The creates below need the install lock (the batch only takes it at its first enable), so the site holds it
    // as before. One batch: the four hooks are enabled by one MinHook freeze instead of four.
    HookInstallGuard install_lock;
    if (!install_lock) return;
    HookBatch hook_install(HookBatchSite::FocusLock);
    if (!hook_install) return;

    // Shutdown closes hook admission before Remove, which only takes this mutex.
    std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
    if (s_hwnd.load() || !IsWindow(hwnd)) return;
    const auto current = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
    if (!current || current != head) return;
    if (index != kNoSlot) {
        auto& slot = s_wndproc_slots[index];
        if (slot.hwnd.load() != hwnd || !slot.orig.load()) return;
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
            return;
        }
        auto& slot = s_wndproc_slots[index];
        if (fresh) {
            slot.orig.store(current);
            slot.hwnd.store(hwnd);
        }
        slot.in_chain.store(true);
        const auto thunk = kWndProcThunks[index];
        const auto prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(thunk)));
        if (!prev) {
            slot.in_chain.store(false);
            LOG_WARN("FocusLock: WndProc replacement failed on HWND %p (err=%lu)", hwnd, GetLastError());
            return;
        }
        if (prev != current && prev != thunk) {
            if (fresh) {
                slot.orig.store(prev);
            } else {
                // Never repoint an already published thunk at a racing overlay.
                const auto displaced = SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(prev));
                if (displaced == reinterpret_cast<LONG_PTR>(thunk)) slot.in_chain.store(false);
                else if (displaced) SetWindowLongPtrW(hwnd, GWLP_WNDPROC, displaced);
                return;
            }
        }
    }

    void* target_fg = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetForegroundWindow");
    void* target_aw = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetActiveWindow");
    void* target_gf = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetFocus");

    void* foreground = nullptr;
    if (target_fg && Hooks_CreateHook(target_fg, reinterpret_cast<void*>(Hook_GetForegroundWindow),
                                      &foreground) == MH_OK && foreground)
        s_orig_GetForegroundWindow.store(reinterpret_cast<decltype(&GetForegroundWindow)>(foreground),
                                         std::memory_order_release);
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
    s_active_slot.store(index, std::memory_order_release);
    // WM_NCDESTROY can run during hook installation.
    if (!s_wndproc_slots[index].in_chain.load()) {
        s_active_slot.store(kNoSlot);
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
    const size_t index = s_active_slot.exchange(kNoSlot);
    const HWND hwnd = s_hwnd.exchange(nullptr);
    if (!hwnd || index == kNoSlot) return;
    auto& slot = s_wndproc_slots[index];
    const auto thunk = reinterpret_cast<LONG_PTR>(kWndProcThunks[index]);
    if (slot.in_chain.load() && GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == thunk) {
        const auto prev = SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(slot.orig.load()));
        if (prev == thunk)
            slot.in_chain.store(false);
        else if (prev)
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, prev); // raced an outer subclass, restore its head
    }
    LOG_INFO("FocusLock: removed");
}

bool FocusLock_IsActive() {
    return s_active_slot.load(std::memory_order_acquire) != kNoSlot;
}

HWND FocusLock_RealGetForegroundWindow() {
    const auto original = s_orig_GetForegroundWindow.load(std::memory_order_acquire);
    return original ? original() : GetForegroundWindow();
}
