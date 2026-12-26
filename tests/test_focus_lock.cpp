// Production tests for FocusLock_Install / FocusLock_Remove / FocusLockWndProc
// using real Win32 windows and stubbed MinHook / lifecycle boundaries.
#include <Windows.h>
static bool s_interpose_remove = false;
static WNDPROC s_outer_prev = nullptr;
static LRESULT CALLBACK OuterSubclass(HWND, UINT, WPARAM, LPARAM);
static LONG_PTR TestSetWindowLongPtr(HWND hwnd, int index, LONG_PTR value) {
    if (s_interpose_remove) {
        s_interpose_remove = false;
        s_outer_prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, index, reinterpret_cast<LONG_PTR>(OuterSubclass)));
    }
    return SetWindowLongPtrW(hwnd, index, value);
}
#undef SetWindowLongPtrW
#define SetWindowLongPtrW TestSetWindowLongPtr
#include "../src/focus_lock.cpp"
#undef SetWindowLongPtrW
#ifndef _WIN64
#define SetWindowLongPtrW SetWindowLongW
#endif

#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <thread>

namespace {
void Check(bool passed, const char* expr, int line) {
    if (passed) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::abort();
}
#define CHECK(expr) Check(!!(expr), #expr, __LINE__)

static bool s_allow_install = true;
static bool s_allow_batch = true;
static std::atomic<bool> s_pause_lookup{false};
static std::atomic<bool> s_lookup_entered{false};
static std::atomic<int> s_hook_creates{0};
static std::atomic<int> s_hook_enables{0};
static std::atomic<int> s_win_a_calls{0};
static std::atomic<int> s_win_b_calls{0};
static std::atomic<int> s_outer_calls{0};
static std::atomic<int> s_wrong_window_calls{0};
static HWND s_hwnd_a = nullptr;
static HWND s_hwnd_b = nullptr;
static constexpr UINT kTestMsg = WM_APP + 42;

static LRESULT CALLBACK WndProcA(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KILLFOCUS || msg == WM_ACTIVATEAPP || msg == WM_ACTIVATE) return 17;
    if (msg == kTestMsg) {
        if (hwnd != s_hwnd_a) s_wrong_window_calls.fetch_add(1, std::memory_order_relaxed);
        s_win_a_calls.fetch_add(1, std::memory_order_relaxed);
        return 0xA11;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK WndProcB(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == kTestMsg) {
        if (hwnd != s_hwnd_b) s_wrong_window_calls.fetch_add(1, std::memory_order_relaxed);
        s_win_b_calls.fetch_add(1, std::memory_order_relaxed);
        return 0xB22;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace
static LRESULT CALLBACK OuterSubclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == kTestMsg) s_outer_calls.fetch_add(1, std::memory_order_relaxed);
    return CallWindowProcW(s_outer_prev, hwnd, msg, wp, lp);
}
RuntimeCallbackGuard::RuntimeCallbackGuard() noexcept {
    stopping_ = false;
    if (s_pause_lookup.load()) {
        s_lookup_entered.store(true);
        while (s_pause_lookup.load()) std::this_thread::yield();
    }
}
RuntimeCallbackGuard::~RuntimeCallbackGuard() {}
HookInstallGuard::HookInstallGuard() noexcept { admitted_ = s_allow_install; }
HookInstallGuard::~HookInstallGuard() {}
HookBatch::HookBatch(HookBatchSite site) noexcept : site_(site), admitted_(s_allow_batch), owner_(true), applied_(false) {}
HookBatch::~HookBatch() {}
MH_STATUS HookBatch::Apply() noexcept { applied_ = true; return MH_OK; }
static HWND WINAPI RealForeground() { return s_hwnd_b; }
MH_STATUS Hooks_CreateHook(void*, void* detour, void** original) noexcept {
    if (detour == reinterpret_cast<void*>(Hook_GetForegroundWindow))
        *original = reinterpret_cast<void*>(RealForeground);
    s_hook_creates.fetch_add(1, std::memory_order_relaxed);
    return MH_OK;
}
bool Hooks_PinTargetModule(void*) noexcept { return true; }
MH_STATUS Hooks_EnableOrQueue(void*) noexcept {
    s_hook_enables.fetch_add(1, std::memory_order_relaxed);
    return MH_OK;
}
bool Hooks_TargetEnabled(void*) noexcept { return true; }
bool Log_IsEnabled(LogLevel) noexcept { return false; }
void Log_Write(LogLevel, const char*, ...) {}

static void ResetSlotsForTest() {
    FocusLock_Remove();
    for (auto& slot : s_wndproc_slots) {
        slot.hwnd.store(nullptr, std::memory_order_relaxed);
        slot.orig.store(nullptr, std::memory_order_relaxed);
        slot.in_chain = false;
    }
    s_hook_creates.store(0);
    s_hook_enables.store(0);
    s_win_a_calls.store(0);
    s_win_b_calls.store(0);
    s_outer_calls.store(0);
    s_wrong_window_calls.store(0);
    s_hwnd_a = nullptr;
    s_hwnd_b = nullptr;
    s_outer_prev = nullptr;
}

static void TestInvalidWindowRejected() {
    ResetSlotsForTest();
    FocusLock_Install(nullptr);
    CHECK(!FocusLock_IsActive() && s_hook_creates.load() == 0);
    FocusLock_Install(reinterpret_cast<HWND>(static_cast<uintptr_t>(0x1234)));
    CHECK(!FocusLock_IsActive() && s_hook_creates.load() == 0);
}

static void TestRetargetAndOuterSubclassPreservation() {
    ResetSlotsForTest();
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wcA{};
    wcA.lpfnWndProc = WndProcA;
    wcA.hInstance = inst;
    wcA.lpszClassName = L"ReLimiterFocusLockTestA";
    RegisterClassW(&wcA);

    WNDCLASSW wcB{};
    wcB.lpfnWndProc = WndProcB;
    wcB.hInstance = inst;
    wcB.lpszClassName = L"ReLimiterFocusLockTestB";
    RegisterClassW(&wcB);

    s_hwnd_a = CreateWindowExW(0, wcA.lpszClassName, L"A", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
    s_hwnd_b = CreateWindowExW(0, wcB.lpszClassName, L"B", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
    CHECK(s_hwnd_a && s_hwnd_b);

    const LONG_PTR original = GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC);
    s_allow_install = false;
    FocusLock_Install(s_hwnd_a);
    CHECK(!FocusLock_IsActive() && GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == original);
    s_allow_install = true;
    s_allow_batch = false;
    FocusLock_Install(s_hwnd_a);
    CHECK(!FocusLock_IsActive() && GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == original);
    s_allow_batch = true;
    CHECK(s_hook_creates.load() == 0);
    CHECK(SetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(FocusLockWndProc)) == original);
    FocusLock_Install(s_hwnd_a);
    CHECK(!FocusLock_IsActive());
    SetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC, original);

    // Install on A, swallow WM_KILLFOCUS, forward custom message.
    FocusLock_Install(s_hwnd_a);
    CHECK(FocusLock_IsActive());
    CHECK(Hook_GetForegroundWindow() == s_hwnd_a && FocusLock_RealGetForegroundWindow() == s_hwnd_b);
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 0);
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);

    // A third party below us removes both procedures. A stale in_chain
    // must not make the next install silently skip subclassing.
    FocusLock_Remove();
    const auto saved = SetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(OuterSubclass));
    s_outer_prev = reinterpret_cast<WNDPROC>(saved);
    FocusLock_Install(s_hwnd_a);
    CHECK(SetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC, saved) == reinterpret_cast<LONG_PTR>(FocusLockWndProc));
    FocusLock_Remove();
    FocusLock_Install(s_hwnd_a);
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 0);

    // Inject the outer subclass after the head check but before the restore.
    s_interpose_remove = true;
    FocusLock_Remove();
    CHECK(s_outer_prev == FocusLockWndProc);
    CHECK(!FocusLock_IsActive());
    CHECK(GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(OuterSubclass));
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    CHECK(s_outer_calls.load() == 1 && s_win_a_calls.load() == 2);

    // Retarget onto B while A's pass-through stays behind OuterSubclass: zero cross-window calls.
    FocusLock_Install(s_hwnd_b);
    CHECK(FocusLock_IsActive());
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    CHECK(SendMessageW(s_hwnd_b, kTestMsg, 0, 0) == 0xB22);
    CHECK(s_wrong_window_calls.load() == 0);

    for (UINT msg : {WM_KILLFOCUS, WM_ACTIVATEAPP, WM_ACTIVATE})
        CHECK(SendMessageW(s_hwnd_a, msg, 0, 0) == 17);

    // Clean restore on B when FocusLockWndProc is still at the chain head.
    FocusLock_Remove();
    CHECK(GetWindowLongPtrW(s_hwnd_b, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(WndProcB));

    // Re-activating on A while FocusLockWndProc is still inside its chain must not recurse.
    FocusLock_Install(s_hwnd_a);
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    CHECK(s_outer_calls.load() == 3 && s_wrong_window_calls.load() == 0);

    for (UINT msg : {WM_KILLFOCUS, WM_ACTIVATEAPP, WM_ACTIVATE})
        CHECK(SendMessageW(s_hwnd_a, msg, 0, 0) == 0);

    // Fill every remaining entry with a live outer chain. Reject overflow
    // without losing A's pass-through or recycling B's detached predecessor.
    FocusLock_Remove();
    HWND windows[std::size(s_wndproc_slots) - 2]{};
    for (HWND& window : windows) {
        window = CreateWindowExW(0, wcA.lpszClassName, L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, inst, nullptr);
        CHECK(window);
        FocusLock_Install(window);
        CHECK(FocusLock_IsActive());
        CHECK(SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(OuterSubclass))
              == reinterpret_cast<LONG_PTR>(FocusLockWndProc));
        FocusLock_Remove();
    }
    FocusLock_Install(s_hwnd_b);
    const auto dispatched = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(s_hwnd_b, GWLP_WNDPROC));
    CHECK(dispatched == FocusLockWndProc);
    FocusLock_Remove();
    HWND extra = CreateWindowExW(0, wcA.lpszClassName, L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, inst, nullptr);
    CHECK(extra);
    FocusLock_Install(extra);
    CHECK(dispatched(s_hwnd_b, kTestMsg, 0, 0) == 0xB22);
    CHECK(!FocusLock_IsActive());
    CHECK(SendMessageW(s_hwnd_b, kTestMsg, 0, 0) == 0xB22);
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    FocusLock_Install(s_hwnd_a);
    CHECK(FocusLock_IsActive());
    auto* retired = FindSlot(s_hwnd_a);
    CHECK(retired && retired->in_chain.load());
    CHECK(DestroyWindow(s_hwnd_a));
    CHECK(!FocusLock_IsActive() && !retired->in_chain.load());
    FocusLock_Install(s_hwnd_b);
    CHECK(FocusLock_IsActive() && FindSlot(s_hwnd_b) != retired);
    CHECK(dispatched(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    CHECK(GetWindowLongPtrW(s_hwnd_b, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(FocusLockWndProc));
    s_pause_lookup.store(true);
    std::thread remover([extra] {
        while (!s_lookup_entered.load()) std::this_thread::yield();
        FocusLock_Remove();
        FocusLock_Install(extra);
        CHECK(!FocusLock_IsActive());
        s_pause_lookup.store(false);
    });
    CHECK(SendMessageW(s_hwnd_b, kTestMsg, 0, 0) == 0xB22);
    remover.join();
    FocusLock_Install(extra);
    CHECK(!FocusLock_IsActive() && FindSlot(extra) == nullptr);
    CHECK(DestroyWindow(extra));
    CHECK(DestroyWindow(s_hwnd_b));
    for (HWND window : windows) CHECK(DestroyWindow(window));
    CHECK(!FocusLock_IsActive() && !s_wrong_window_calls.load());
    UnregisterClassW(wcA.lpszClassName, inst);
    UnregisterClassW(wcB.lpszClassName, inst);
}

static void TestCrossThreadRetargetRace() {
    ResetSlotsForTest();
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wcA{};
    wcA.lpfnWndProc = WndProcA;
    wcA.hInstance = inst;
    wcA.lpszClassName = L"ReLimiterFocusLockRaceA";
    RegisterClassW(&wcA);

    WNDCLASSW wcB{};
    wcB.lpfnWndProc = WndProcB;
    wcB.hInstance = inst;
    wcB.lpszClassName = L"ReLimiterFocusLockRaceB";
    RegisterClassW(&wcB);

    s_hwnd_a = CreateWindowExW(0, wcA.lpszClassName, L"A", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
    s_hwnd_b = CreateWindowExW(0, wcB.lpszClassName, L"B", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
    CHECK(s_hwnd_a && s_hwnd_b);

    std::atomic<bool> done{false};
    std::thread installer([&] {
        for (int i = 0; i < 2000; ++i) {
            FocusLock_Install(i % 2 == 0 ? s_hwnd_a : s_hwnd_b);
            CHECK(FocusLock_IsActive());
            FocusLock_Remove();
        }
        done.store(true, std::memory_order_release);
    });

    int sent = 0;
    while (!done.load(std::memory_order_acquire) || sent < 50) {
        CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
        CHECK(SendMessageW(s_hwnd_b, kTestMsg, 0, 0) == 0xB22);
        ++sent;
    }
    installer.join();
    CHECK(s_wrong_window_calls.load() == 0);
    DestroyWindow(s_hwnd_a);
    DestroyWindow(s_hwnd_b);
    UnregisterClassW(wcA.lpszClassName, inst);
    UnregisterClassW(wcB.lpszClassName, inst);
}

int main() {
    TestInvalidWindowRejected();
    TestRetargetAndOuterSubclassPreservation();
    TestCrossThreadRetargetRace();
    std::puts("focus_lock: all tests passed");
    return 0;
}
