// Production tests for TSCCal guards/calibration and VBlank EMA/backoff helpers.
#include "../src/tsc_cal.cpp"
#include "../src/vblank_thread.cpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {
void Check(bool passed, const char* expr, int line) {
    if (passed) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::abort();
}
#define CHECK(expr) Check(!!(expr), #expr, __LINE__)
} // namespace

// Stubs required by vblank_thread.cpp (not linked against swapchain/display/lifecycle).
std::atomic<double> g_ceiling_interval_us{6944.444};
std::atomic<double> g_estimated_refresh_us{6944.444};
static int64_t s_qpc_freq = 10'000'000;
double qpc_to_us(int64_t ticks) {
    return static_cast<double>(ticks) * 1'000'000.0 / static_cast<double>(s_qpc_freq);
}
HWND SwapMgr_GetHWND() { return nullptr; }
bool RuntimeLifecycle_IsStopping() noexcept { return false; }

static void TestTscCalGuards() {
    TSCCal cal;
    cal.tsc0 = 123456789ull;
    cal.qpc0 = 1000;

    // Non-finite, zero, negative, backward QPC, and overflow deltas must return tsc0 safely.
    for (double bad : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(),
                       std::numeric_limits<double>::infinity(),
                       -std::numeric_limits<double>::infinity()}) {
        cal.tsc_per_qpc = bad;
        CHECK(cal.QPCToTSC(2000) == cal.tsc0);
    }
    cal.tsc_per_qpc = 300.0;
    CHECK(cal.QPCToTSC(999) == cal.tsc0);
    CHECK(cal.QPCToTSC(1000) == cal.tsc0);
    CHECK(cal.QPCToTSC(1010) == cal.tsc0 + 3000ull);
    cal.tsc_per_qpc = 1e20;
    CHECK(cal.QPCToTSC(2000) == cal.tsc0);
    cal.tsc_per_qpc = 1.0;
    cal.tsc0 = UINT64_MAX - 5;
    CHECK(cal.QPCToTSC(1005) == UINT64_MAX);
    CHECK(cal.QPCToTSC(1006) == cal.tsc0);
    cal.qpc0 = INT64_MIN;
    cal.tsc_per_qpc = 0.5;
    cal.tsc0 = 0;
    CHECK(cal.QPCToTSC(0) == (1ull << 62));

    // Real calibration on this machine must succeed with a positive finite ratio.
    GROUP_AFFINITY before{}, after{};
    CHECK(GetThreadGroupAffinity(GetCurrentThread(), &before));
    LARGE_INTEGER start{}, end{}, freq{};
    CHECK(QueryPerformanceFrequency(&freq));
    QueryPerformanceCounter(&start);
    cal.Calibrate();
    QueryPerformanceCounter(&end);
    CHECK(GetThreadGroupAffinity(GetCurrentThread(), &after));
    CHECK(before.Group == after.Group && before.Mask == after.Mask);
    CHECK(end.QuadPart - start.QuadPart >= freq.QuadPart / 2000);
    std::printf("Calibration %.3f ms, ratio %.6f\n",
                1000.0 * static_cast<double>(end.QuadPart - start.QuadPart) /
                static_cast<double>(freq.QuadPart), cal.tsc_per_qpc);
    CHECK(std::isfinite(cal.tsc_per_qpc) && cal.tsc_per_qpc > 0.0);
    CHECK(cal.QPCToTSC(cal.qpc0 + 100) > cal.tsc0);
}

static void TestVBlankEmaAndBackoff() {
    g_estimated_refresh_us.store(6944.444, std::memory_order_relaxed);
    s_last_vblank_qpc = 0;

    const int64_t step_144hz = static_cast<int64_t>(6944.444 * 10.0);
    OnVBlank(1'000'000);
    OnVBlank(1'000'000 + step_144hz);
    const double baseline = g_estimated_refresh_us.load(std::memory_order_relaxed);
    CHECK(std::fabs(baseline - 6944.444) < 1.0);

    // Inject 100 ms, 500 ms, and 10 s gaps — none may poison g_estimated_refresh_us.
    int64_t ts = 1'000'000 + step_144hz;
    for (int64_t gap_us : {100'000LL, 500'000LL, 10'000'000LL, 500LL}) {
        ts += gap_us * 10;
        OnVBlank(ts);
        CHECK(std::fabs(g_estimated_refresh_us.load(std::memory_order_relaxed) - baseline) < 0.001);
    }

    // Both endpoints must update the EMA. A frozen estimator also rejects gaps.
    double expected = baseline;
    for (int64_t us : {2000LL, 50000LL}) {
        ts += us * 10;
        OnVBlank(ts);
        expected += 0.02 * (static_cast<double>(us) - expected);
        CHECK(std::fabs(g_estimated_refresh_us.load() - expected) < 0.001);
    }

    // Backoff schedule grows cleanly and caps at 250 ms.
    CHECK(NextVBlankBackoffMs(0) == 10);
    CHECK(NextVBlankBackoffMs(10) == 20);
    CHECK(NextVBlankBackoffMs(20) == 50);
    CHECK(NextVBlankBackoffMs(50) == 100);
    CHECK(NextVBlankBackoffMs(100) == 250);
    CHECK(NextVBlankBackoffMs(250) == 250);

    s_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK(s_stop_event);
    const ULONGLONG idle = GetTickCount64();
    WaitVBlankBackoff(50);
    CHECK(GetTickCount64() - idle >= 25);
    CHECK(SetEvent(s_stop_event));
    const ULONGLONG start = GetTickCount64();
    WaitVBlankBackoff(250);
    CHECK(GetTickCount64() - start < 100);
    VBlankThreadImpl(); // Stubbed SwapMgr_GetHWND forces an early exit.
    CHECK(s_last_vblank_qpc == 0);
    CHECK(StopVBlankThread());
    CHECK(!s_stop_event && s_last_vblank_qpc == 0);
}

int main() {
    TestTscCalGuards();
    TestVBlankEmaAndBackoff();
    std::puts("vblank_and_tsc: all tests passed");
    return 0;
}
