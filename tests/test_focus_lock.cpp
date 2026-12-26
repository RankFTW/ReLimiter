// Production tests for FocusLock_Install / FocusLock_Remove / FocusLockWndProc
// using real Win32 windows and stubbed MinHook / lifecycle boundaries.
#include <Windows.h>
#include <atomic>
#include <chrono>
static std::atomic<bool> s_stopping{false};
static std::atomic<int> s_mutations{0};
static HANDLE s_inside_exchange, s_release_exchange;
static std::atomic<bool> s_interpose_install{false};
static LONG_PTR InstallOverRetiredOverlay(HWND hwnd, int index, LONG_PTR value);
static bool s_interpose_remove = false;
static WNDPROC s_outer_prev = nullptr;
static LRESULT CALLBACK OuterSubclass(HWND, UINT, WPARAM, LPARAM);
static LONG_PTR TestSetWindowLongPtr(HWND hwnd, int index, LONG_PTR value) {
    ++s_mutations;
    if (s_inside_exchange) {
        SetEvent(s_inside_exchange);
        if (WaitForSingleObject(s_release_exchange, 2000) != WAIT_OBJECT_0) return 0;
    }
    if (s_interpose_install.exchange(false)) return InstallOverRetiredOverlay(hwnd, index, value);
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
enum class ProbeBehavior { Forward, Swallow, DiscardResult };
static ProbeBehavior s_probe_behavior = ProbeBehavior::Forward;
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
    static thread_local unsigned depth = 0;
    if (depth >= 1) return 0xDEAD;
    if (msg == ChainProbeMessage() && s_probe_behavior == ProbeBehavior::Swallow) return 0;
    if (msg == kTestMsg) s_outer_calls.fetch_add(1, std::memory_order_relaxed);
    ++depth;
    const auto result = CallWindowProcW(s_outer_prev, hwnd, msg, wp, lp);
    --depth;
    return msg == ChainProbeMessage() && s_probe_behavior == ProbeBehavior::DiscardResult ? 0 : result;
}
RuntimeCallbackGuard::RuntimeCallbackGuard() noexcept {
    stopping_ = false;
    if (s_pause_lookup.load()) {
        s_lookup_entered.store(true);
        while (s_pause_lookup.load()) std::this_thread::yield();
    }
}
RuntimeCallbackGuard::~RuntimeCallbackGuard() {}
bool RuntimeLifecycle_IsStopping() noexcept { return s_stopping.load(); }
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
    s_probe_behavior = ProbeBehavior::Forward;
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
    CHECK(SetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(kWndProcThunks[0])) == original);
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
    const auto dropped = s_active_slot.load();
    CHECK(SetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC, saved) == reinterpret_cast<LONG_PTR>(kWndProcThunks[dropped]));
    FocusLock_Remove();
    FocusLock_Install(s_hwnd_a);
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 0);

    // Inject the outer subclass after the head check but before the restore.
    const auto restored = s_active_slot.load();
    CHECK(restored != dropped && s_wndproc_slots[dropped].orig.load() == OuterSubclass);
    s_interpose_remove = true;
    FocusLock_Remove();
    CHECK(s_outer_prev == kWndProcThunks[restored]);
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
    HWND windows[std::size(s_wndproc_slots) - 4]{};
    for (HWND& window : windows) {
        window = CreateWindowExW(0, wcA.lpszClassName, L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, inst, nullptr);
        CHECK(window);
        FocusLock_Install(window);
        CHECK(FocusLock_IsActive());
        const auto window_proc = kWndProcThunks[s_active_slot.load()];
        CHECK(SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(OuterSubclass))
              == reinterpret_cast<LONG_PTR>(window_proc));
        FocusLock_Remove();
        SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(window_proc));
    }
    FocusLock_Install(s_hwnd_b);
    const auto dispatched = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(s_hwnd_b, GWLP_WNDPROC));
    CHECK(dispatched == kWndProcThunks[s_active_slot.load()]);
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
    auto* retired = &s_wndproc_slots[s_active_slot.load()];
    CHECK(retired->in_chain.load());
    CHECK(DestroyWindow(s_hwnd_a));
    CHECK(!FocusLock_IsActive() && !retired->in_chain.load());
    FocusLock_Install(s_hwnd_b);
    CHECK(FocusLock_IsActive() && &s_wndproc_slots[s_active_slot.load()] != retired);
    CHECK(kWndProcThunks[restored](s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    CHECK(GetWindowLongPtrW(s_hwnd_b, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(dispatched));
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
    CHECK(!FocusLock_IsActive());
    for (auto& slot : s_wndproc_slots) CHECK(slot.hwnd.load() != extra);
    CHECK(DestroyWindow(extra));
    CHECK(DestroyWindow(s_hwnd_b));
    for (HWND window : windows) CHECK(DestroyWindow(window));
    CHECK(!FocusLock_IsActive() && !s_wrong_window_calls.load());
    UnregisterClassW(wcA.lpszClassName, inst);
    UnregisterClassW(wcB.lpszClassName, inst);
}

static void TestOverlayProbe(ProbeBehavior behavior) {
    ResetSlotsForTest();
    s_probe_behavior = behavior;
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProcA;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ReLimiterFocusLockProbe";
    CHECK(RegisterClassW(&wc));
    s_hwnd_a = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    CHECK(s_hwnd_a);
    FocusLock_Install(s_hwnd_a);
    CHECK(s_active_slot.load() == 0);
    s_outer_prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        s_hwnd_a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(OuterSubclass)));
    CHECK(s_outer_prev == kWndProcThunks[0]);
    FocusLock_Remove();
    FocusLock_Install(s_hwnd_a);
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    CHECK(s_outer_calls.load() == 1 && s_win_a_calls.load() == 1);
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 0);
    CHECK(s_active_slot.load() == (behavior == ProbeBehavior::Swallow ? 1u : 0u));
    CHECK(s_wndproc_slots[0].orig.load() == WndProcA);
    if (behavior == ProbeBehavior::Swallow) {
        CHECK(s_wndproc_slots[1].orig.load() == OuterSubclass);
        CHECK(s_outer_prev(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 17);
    } else {
        CHECK(!s_wndproc_slots[1].hwnd.load());
    }
    FocusLock_Remove();
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    CHECK(s_outer_calls.load() == 2 && s_win_a_calls.load() == 2);
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 17);
    CHECK(SetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(s_outer_prev)) ==
          reinterpret_cast<LONG_PTR>(OuterSubclass));
    FocusLock_Install(s_hwnd_a);
    CHECK(s_active_slot.load() == 0);
    FocusLock_Remove();
    CHECK(DestroyWindow(s_hwnd_a));
    CHECK(UnregisterClassW(wc.lpszClassName, wc.hInstance));
}

static constexpr UINT kRetire = WM_APP + 43;
static std::atomic<bool> s_retired{false};
static std::atomic<int> s_retired_calls{0};
static HANDLE s_exchanged, s_queued, s_received;
static DWORD s_exchange_tid;
static LRESULT s_test_result;

static void CALLBACK ReceiveTestResult(HWND, UINT, ULONG_PTR, LRESULT result) {
    s_test_result = result;
    SetEvent(s_received);
}

static LRESULT CALLBACK RetiringOverlay(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (s_retired.load()) {
        ++s_retired_calls;
        return 0xDEAD;
    }
    if (msg == kRetire) {
        CHECK(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WndProcA)) ==
              reinterpret_cast<LONG_PTR>(RetiringOverlay));
        s_retired.store(true);
        return 1;
    }
    return WndProcA(hwnd, msg, wp, lp);
}

static LONG_PTR InstallOverRetiredOverlay(HWND hwnd, int index, LONG_PTR value) {
    DWORD_PTR retired = 0;
    CHECK(SendMessageTimeoutW(hwnd, kRetire, 0, 0, SMTO_ABORTIFHUNG, 1000, &retired) && retired == 1);
    s_exchange_tid = GetCurrentThreadId();
    const auto prev = SetWindowLongPtrW(hwnd, index, value);
    CHECK(SetEvent(s_exchanged));
    // Queue a real sent message before returning the predecessor. Only a foreign
    // installer can be overtaken by the owner dispatching that message.
    CHECK(WaitForSingleObject(s_queued, 1000) == WAIT_OBJECT_0);
    if (s_exchange_tid != GetWindowThreadProcessId(hwnd, nullptr))
        CHECK(WaitForSingleObject(s_received, 1000) == WAIT_OBJECT_0);
    return prev;
}

static void WaitForOwnerIdle() {
    const auto deadline = GetTickCount64() + 2000;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(s_focus_lock_mutex);
            if (!s_op.token && !s_executing) return;
        }
        CHECK(GetTickCount64() < deadline);
        std::this_thread::yield();
    }
}

enum class CancelAt { Never, BeforePump, DuringExchange };

static void TestDeferredOwner(CancelAt cancel) {
    ResetSlotsForTest();
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE allow_pump = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE pumped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(ready && allow_pump && pumped);
    if (cancel == CancelAt::DuringExchange) {
        s_inside_exchange = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        s_release_exchange = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CHECK(s_inside_exchange && s_release_exchange);
    }
    std::thread owner([=] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WndProcA;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"ReLimiterFocusLockDeferred";
        CHECK(RegisterClassW(&wc));
        s_hwnd_a = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
        CHECK(s_hwnd_a && SetEvent(ready));
        CHECK(WaitForSingleObject(allow_pump, 2000) == WAIT_OBJECT_0);
        MSG msg{};
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
        CHECK(SetEvent(pumped));
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        CHECK(DestroyWindow(s_hwnd_a));
        CHECK(UnregisterClassW(wc.lpszClassName, wc.hInstance));
    });
    CHECK(WaitForSingleObject(ready, 2000) == WAIT_OBJECT_0);
    const DWORD tid = GetWindowThreadProcessId(s_hwnd_a, nullptr);
    s_mutations.store(0);
    const auto start = std::chrono::steady_clock::now();
    FocusLock_Install(s_hwnd_a);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(20));
    CHECK(FocusLock_IsPending() && !FocusLock_IsActive() && !s_mutations.load());
    if (cancel == CancelAt::BeforePump) {
        FocusLock_Remove();
        CHECK(!FocusLock_IsPending() && !FocusLock_IsActive() && !s_op.hook);
    }
    CHECK(SetEvent(allow_pump));
    if (cancel == CancelAt::DuringExchange) {
        CHECK(WaitForSingleObject(s_inside_exchange, 2000) == WAIT_OBJECT_0);
        CHECK(FocusLock_IsPending() && !FocusLock_IsActive());
        FocusLock_Remove();
        CHECK(!FocusLock_IsPending() && !FocusLock_IsActive());
        CHECK(SetEvent(s_release_exchange));
    }
    CHECK(WaitForSingleObject(pumped, 2000) == WAIT_OBJECT_0);
    WaitForOwnerIdle();
    CHECK(!FocusLock_IsPending() && FocusLock_IsActive() == (cancel == CancelAt::Never));
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == (cancel == CancelAt::Never ? 0 : 17));
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11 && s_win_a_calls == 1);
    if (cancel == CancelAt::BeforePump) {
        CHECK(!s_mutations.load());
        CHECK(GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(WndProcA));
    } else {
        if (cancel == CancelAt::DuringExchange) {
            CHECK(s_mutations == 1);
            FocusLock_Install(s_hwnd_a);
            WaitForOwnerIdle();
            CHECK(FocusLock_IsActive() && s_mutations == 1);
        }
        CHECK(s_wndproc_slots[s_active_slot.load()].orig.load() == WndProcA);
        FocusLock_Remove();
        WaitForOwnerIdle();
        CHECK(GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(WndProcA));
    }
    CHECK(PostThreadMessageW(tid, WM_QUIT, 0, 0));
    owner.join();
    for (HANDLE event : {ready, allow_pump, pumped, s_inside_exchange, s_release_exchange})
        if (event) CloseHandle(event);
    s_inside_exchange = s_release_exchange = nullptr;
}

static void TestRetiredOverlayDuringInstall() {
    ResetSlotsForTest();
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s_exchanged = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s_queued = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s_received = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(ready && s_exchanged && s_queued && s_received);
    std::thread owner([ready] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WndProcA;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"ReLimiterFocusLockRetire";
        CHECK(RegisterClassW(&wc));
        s_hwnd_a = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
        CHECK(s_hwnd_a);
        CHECK(SetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(RetiringOverlay)) ==
              reinterpret_cast<LONG_PTR>(WndProcA));
        CHECK(SetEvent(ready));
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        CHECK(DestroyWindow(s_hwnd_a));
        CHECK(UnregisterClassW(wc.lpszClassName, wc.hInstance));
    });
    CHECK(WaitForSingleObject(ready, 2000) == WAIT_OBJECT_0);
    const DWORD tid = GetWindowThreadProcessId(s_hwnd_a, nullptr);
    std::thread sender([] {
        CHECK(WaitForSingleObject(s_exchanged, 2000) == WAIT_OBJECT_0);
        CHECK(SendMessageCallbackW(s_hwnd_a, kTestMsg, 0, 0, ReceiveTestResult, 0));
        CHECK(SetEvent(s_queued));
        MSG msg{};
        const auto deadline = GetTickCount64() + 2000;
        while (WaitForSingleObject(s_received, 0) != WAIT_OBJECT_0) {
            CHECK(GetTickCount64() < deadline);
            PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
        }
    });
    s_interpose_install.store(true);
    FocusLock_Install(s_hwnd_a);
    sender.join();
    CHECK(s_retired && s_retired_calls == 0 && s_win_a_calls == 1 && s_test_result == 0xA11);
    CHECK(s_exchange_tid == tid && FocusLock_IsActive());
    CHECK(s_wndproc_slots[s_active_slot.load()].orig.load() == WndProcA);
    FocusLock_Remove();
    WaitForOwnerIdle();
    CHECK(GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(WndProcA));
    CHECK(PostThreadMessageW(tid, WM_QUIT, 0, 0));
    owner.join();
    for (HANDLE event : {ready, s_exchanged, s_queued, s_received}) CloseHandle(event);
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

    // Shutdown must cancel an undelivered install, then bound any attempt to
    // restore an active subclass on an owner that is no longer pumping.
    std::thread blocked_install([] { FocusLock_Install(s_hwnd_a); });
    blocked_install.join();
    CHECK(FocusLock_IsPending() && !FocusLock_IsActive());
    s_stopping.store(true);
    FocusLock_Remove();
    CHECK(!FocusLock_IsPending() && !s_op.hook);
    MSG pending{};
    PeekMessageW(&pending, nullptr, 0, 0, PM_NOREMOVE);
    CHECK(!FocusLock_IsActive() && Hook_GetForegroundWindow() == s_hwnd_b);
    CHECK(GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(WndProcA));
    s_stopping.store(false);

    // The dispatch hook can disappear if its sender exits before the pump.
    std::thread transient_sender([] { FocusLock_Install(s_hwnd_a); });
    transient_sender.join();
    CHECK(FocusLock_IsPending());
    const int creates = s_hook_creates.load();
    FocusLock_RefreshPending();
    CHECK(!FocusLock_IsPending() && s_hook_creates.load() == creates);
    CHECK(FocusLock_IsActive());
    const auto thunk = GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC);
    s_stopping.store(true);
    std::thread blocked_remove([] { FocusLock_Remove(); });
    blocked_remove.join();
    CHECK(!s_op.token && !s_op.hook);
    s_stopping.store(false);
    PeekMessageW(&pending, nullptr, 0, 0, PM_NOREMOVE);
    CHECK(!FocusLock_IsActive() && Hook_GetForegroundWindow() == s_hwnd_b);
    CHECK(GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == thunk);
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 17);

    // Retarget immediately without pumping the old window's restore. Keep
    // the presenting thread alive while its thread-scoped hook is queued.
    FocusLock_Install(s_hwnd_a);
    HANDLE queued = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(queued);
    std::thread retarget([queued] {
        const auto start = std::chrono::steady_clock::now();
        FocusLock_Remove();
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(20));
        CHECK(!FocusLock_IsActive() && !FocusLock_IsPending());
        FocusLock_Install(s_hwnd_b);
        CHECK(FocusLock_IsPending());
        CHECK(SetEvent(queued));
        WaitForOwnerIdle();
    });
    CHECK(WaitForSingleObject(queued, 2000) == WAIT_OBJECT_0);
    FocusLock_RefreshPending();
    CHECK(FocusLock_IsPending() && !FocusLock_IsActive());
    const auto deadline = GetTickCount64() + 2000;
    while (FocusLock_IsPending()) {
        CHECK(GetTickCount64() < deadline);
        PeekMessageW(&pending, nullptr, 0, 0, PM_NOREMOVE);
    }
    retarget.join();
    CloseHandle(queued);
    CHECK(FocusLock_IsActive() && s_hwnd.load() == s_hwnd_b);
    CHECK(GetWindowLongPtrW(s_hwnd_a, GWLP_WNDPROC) == thunk);
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 17);
    FocusLock_Remove();

    std::atomic<bool> done{false};
    std::thread installer([&] {
        for (int i = 0; i < 2000; ++i) {
            const HWND hwnd = i % 2 == 0 ? s_hwnd_a : s_hwnd_b;
            FocusLock_Install(hwnd);
            WaitForOwnerIdle();
            CHECK(FocusLock_IsActive());
            FocusLock_Remove();
            WaitForOwnerIdle();
            CHECK(GetWindowLongPtrW(hwnd, GWLP_WNDPROC) ==
                  reinterpret_cast<LONG_PTR>(hwnd == s_hwnd_a ? WndProcA : WndProcB));
        }
        done.store(true, std::memory_order_release);
    });

    int sent = 0;
    while (!done.load(std::memory_order_acquire) || sent < 50) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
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
    TestOverlayProbe(ProbeBehavior::Swallow);
    TestOverlayProbe(ProbeBehavior::DiscardResult);
    TestRetargetAndOuterSubclassPreservation();
    TestDeferredOwner(CancelAt::Never);
    TestDeferredOwner(CancelAt::BeforePump);
    TestDeferredOwner(CancelAt::DuringExchange);
    TestRetiredOverlayDuringInstall();
    TestCrossThreadRetargetRace();
    std::puts("focus_lock: all tests passed");
    return 0;
}
