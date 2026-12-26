#pragma once

#include <atomic>

// The caller changes intent immediately, independent of worker latency and visibility.
class BlackoutRequest {
    std::atomic<unsigned> enabled_{0};
public:
    bool Enabled() const noexcept { return enabled_.load(std::memory_order_relaxed) != 0; }
    void Toggle() noexcept { enabled_.fetch_xor(1u, std::memory_order_relaxed); }
    bool Set(bool active) noexcept {
        return enabled_.exchange(active, std::memory_order_relaxed) != static_cast<unsigned>(active);
    }
};

// Pure blackout show/hide and focus-tracking state machine, separated from Win32
// window creation so alt-tab and unfocused show requests can be unit tested.
struct BlackoutFocusPolicy {
    bool user_enabled = false;
    bool was_focused = true;

    struct StepResult {
        bool destroy_windows = false;
        bool create_windows = false;
        bool active_known = false;
        bool active = false;
    };

    StepResult Update(bool requested, bool focused, bool has_windows) noexcept {
        return Step(requested && !user_enabled, !requested && user_enabled, focused, has_windows);
    }

    StepResult Step(bool request_show, bool request_hide,
                    bool focused, bool has_windows) noexcept {
        StepResult r{};
        if (request_hide) {
            user_enabled = false;
            r.destroy_windows = true;
            r.active_known = true;
            r.active = false;
            return r;
        }
        if (request_show) {
            user_enabled = true;
            r.destroy_windows = true;
            if (focused) {
                r.create_windows = true;
                was_focused = true;
            } else {
                r.active_known = true;
                r.active = false;
                was_focused = false;
            }
            return r;
        }
        if (user_enabled) {
            if (!focused && has_windows) {
                r.destroy_windows = true;
                r.active_known = true;
                r.active = false;
            } else if (focused && !was_focused && !has_windows) {
                r.create_windows = true;
            }
            was_focused = focused;
        }
        return r;
    }
};
