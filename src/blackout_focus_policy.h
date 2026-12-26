#pragma once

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
