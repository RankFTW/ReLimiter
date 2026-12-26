// Production tests for FocusLock_Install / FocusLock_Remove / FocusLockWndProc
// using real Win32 windows and stubbed MinHook / lifecycle boundaries.
#include "../src/focus_lock.cpp"

#include <cstdio>
#include <cstdlib>
#include <future>
#include <thread>

namespace {
void Check(bool passed, const char* expr, int line) {
    if (passed) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::abort();
}
#define CHECK(expr) Check(!!(expr), #expr, __LINE__)

static std::atomic<int> s_hook_creates{0};
static std::atomic<int> s_hook_enables{0};
static std::atomic<int> s_win_a_calls{0};
static std::atomic<int> s_win_b_calls{0};
static std::atomic<int> s_outer_calls{0};
static std::atomic<int> s_wrong_window_calls{0};
static HWND s_hwnd_a = nullptr;
static HWND s_hwnd_b = nullptr;
static WNDPROC s_outer_prev = nullptr;
static constexpr UINT kTestMsg = WM_APP + 42;

static LRESULT CALLBACK WndProcA(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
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

static LRESULT CALLBACK OuterSubclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == kTestMsg) s_outer_calls.fetch_add(1, std::memory_order_relaxed);
    return CallWindowProcW(s_outer_prev, hwnd, msg, wp, lp);
}
} // namespace

RuntimeCallbackGuard::RuntimeCallbackGuard() noexcept { stopping_ = false; }
RuntimeCallbackGuard::~RuntimeCallbackGuard() {}
HookInstallGuard::HookInstallGuard() noexcept { admitted_ = true; }
HookInstallGuard::~HookInstallGuard() {}
HookBatch::HookBatch(HookBatchSite site) noexcept : site_(site), admitted_(true), owner_(true), applied_(false) {}
HookBatch::~HookBatch() {}
MH_STATUS HookBatch::Apply() noexcept { applied_ = true; return MH_OK; }
MH_STATUS Hooks_CreateHook(void*, void*, void**) noexcept {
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

    // Install on A, swallow WM_KILLFOCUS, forward custom message.
    FocusLock_Install(s_hwnd_a);
    CHECK(FocusLock_IsActive());
    CHECK(SendMessageW(s_hwnd_a, WM_KILLFOCUS, 0, 0) == 0);
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);

    // Push an outer subclass on top of FocusLockWndProc; FocusLock_Remove must leave it intact.
    s_outer_prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        s_hwnd_a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(OuterSubclass)));
    CHECK(s_outer_prev == FocusLockWndProc);

    FocusLock_Remove();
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

    // Clean restore on B when FocusLockWndProc is still at the chain head.
    FocusLock_Remove();
    CHECK(GetWindowLongPtrW(s_hwnd_b, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(WndProcB));

    // Re-activating on A while FocusLockWndProc is still inside its chain must not recurse.
    FocusLock_Install(s_hwnd_a);
    CHECK(SendMessageW(s_hwnd_a, kTestMsg, 0, 0) == 0xA11);
    CHECK(s_outer_calls.load() == 3 && s_wrong_window_calls.load() == 0);

    // Destroyed window teardown must be safe.
    DestroyWindow(s_hwnd_a);
    FocusLock_Remove();
    CHECK(!FocusLock_IsActive());

    DestroyWindow(s_hwnd_b);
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
        for (int i = 0; i < 200; ++i) {
            FocusLock_Install(i % 2 == 0 ? s_hwnd_a : s_hwnd_b);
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
