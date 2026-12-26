// Direct tests of production blackout_focus_policy.h (C++17, no Windows API).
#include "blackout_focus_policy.h"

#include <cstdio>
#include <cstdlib>

namespace {

void Check(bool cond, const char* expr, int line) {
    if (cond) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::exit(1);
}
#define CHECK(expr) Check(!!(expr), #expr, __LINE__)

void TestShowWhileUnfocusedThenRegainFocus() {
    BlackoutFocusPolicy policy;
    auto r = policy.Step(true, false, false, false);
    CHECK(policy.user_enabled);
    CHECK(!policy.was_focused);
    CHECK(r.destroy_windows && !r.create_windows);
    CHECK(r.active_known && !r.active);

    // Still unfocused: stays hidden.
    r = policy.Step(false, false, false, false);
    CHECK(!r.destroy_windows && !r.create_windows && !r.active_known);

    // Focus returns: windows are created now.
    r = policy.Step(false, false, true, false);
    CHECK(!r.destroy_windows && r.create_windows);
    CHECK(policy.was_focused);
}

void TestShowWhileFocusedLoseAndRegain() {
    BlackoutFocusPolicy policy;
    auto r = policy.Step(true, false, true, false);
    CHECK(policy.user_enabled && policy.was_focused);
    CHECK(r.destroy_windows && r.create_windows);

    // Lose focus with active windows: destroys windows and marks inactive.
    r = policy.Step(false, false, false, true);
    CHECK(r.destroy_windows && !r.create_windows);
    CHECK(r.active_known && !r.active);
    CHECK(!policy.was_focused);

    // Regain focus: recreates windows.
    r = policy.Step(false, false, true, false);
    CHECK(!r.destroy_windows && r.create_windows);
    CHECK(policy.was_focused);
}

void TestUnfocusedWithStaleWindowsStillDestroys() {
    BlackoutFocusPolicy policy;
    policy.user_enabled = true;
    policy.was_focused = false;
    auto r = policy.Step(false, false, false, true);
    CHECK(r.destroy_windows && !r.create_windows);
    CHECK(r.active_known && !r.active);
}

void TestCancelDeferredShow() {
    BlackoutFocusPolicy policy;
    BlackoutRequest request;
    request.Toggle();
    CHECK(!policy.Update(request.Enabled(), false, false).create_windows && policy.user_enabled);
    request.Toggle();
    const auto cancel = policy.Update(request.Enabled(), false, false);
    CHECK(cancel.destroy_windows && !policy.user_enabled);
    CHECK(!policy.Update(request.Enabled(), true, false).create_windows);
    CHECK(request.Set(true));
    CHECK(policy.Update(request.Enabled(), true, false).create_windows);
    CHECK(policy.Update(request.Enabled(), false, true).destroy_windows);
    CHECK(request.Set(false));
    CHECK(policy.Update(request.Enabled(), true, false).destroy_windows && !policy.user_enabled);
    CHECK(!policy.Update(request.Enabled(), true, false).create_windows);
}

void TestHideWinsAndPreventsRegain() {
    BlackoutFocusPolicy policy;
    auto r = policy.Step(true, true, true, true);
    CHECK(!policy.user_enabled);
    CHECK(r.destroy_windows && !r.create_windows);
    CHECK(r.active_known && !r.active);

    // Regaining focus after hide must not recreate windows.
    policy.was_focused = false;
    r = policy.Step(false, false, true, false);
    CHECK(!r.destroy_windows && !r.create_windows && !r.active_known);
}

}  // namespace

int main() {
    TestShowWhileUnfocusedThenRegainFocus();
    TestShowWhileFocusedLoseAndRegain();
    TestUnfocusedWithStaleWindowsStillDestroys();
    TestHideWinsAndPreventsRegain();
    TestCancelDeferredShow();
    std::puts("blackout_focus: all tests passed");
    return 0;
}
