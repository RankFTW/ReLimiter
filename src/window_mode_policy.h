#pragma once

#include <cstdint>
#include <cstring>

// Pure window-mode layout policy (no Win32 UI calls; tested standalone in C++17).

enum class WindowMode : uint8_t {
    Default = 0,
    Borderless = 1,
    BorderlessWindowed = 2,
    Fullscreen = 3,
};

struct WindowBox {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    int Width() const noexcept { return right - left; }
    int Height() const noexcept { return bottom - top; }
};

struct WindowPlacement {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

// Standard Win32 style bits mirrored as constants so this header stays Win32-free.
constexpr uint32_t kWindowStyleCaption      = 0x00C00000u; // WS_CAPTION
constexpr uint32_t kWindowStyleThickFrame   = 0x00040000u; // WS_THICKFRAME
constexpr uint32_t kWindowStyleBorder       = 0x00800000u; // WS_BORDER
constexpr uint32_t kWindowBorderStyleMask   = kWindowStyleCaption | kWindowStyleThickFrame | kWindowStyleBorder;

constexpr uint32_t kWindowExDlgModalFrame   = 0x00000001u; // WS_EX_DLGMODALFRAME
constexpr uint32_t kWindowExWindowEdge      = 0x00000100u; // WS_EX_WINDOWEDGE
constexpr uint32_t kWindowExClientEdge      = 0x00000200u; // WS_EX_CLIENTEDGE
constexpr uint32_t kWindowExStaticEdge      = 0x00020000u; // WS_EX_STATICEDGE
constexpr uint32_t kWindowBorderExStyleMask =
    kWindowExDlgModalFrame | kWindowExWindowEdge | kWindowExClientEdge | kWindowExStaticEdge;

inline WindowMode ParseWindowMode(const char* name) noexcept {
    if (!name) return WindowMode::Default;
    if (std::strcmp(name, "borderless") == 0) return WindowMode::Borderless;
    if (std::strcmp(name, "borderless_windowed") == 0) return WindowMode::BorderlessWindowed;
    if (std::strcmp(name, "fullscreen") == 0) return WindowMode::Fullscreen;
    return WindowMode::Default;
}

inline const char* WindowModeToString(WindowMode mode) noexcept {
    switch (mode) {
        case WindowMode::Borderless:         return "borderless";
        case WindowMode::BorderlessWindowed: return "borderless_windowed";
        case WindowMode::Fullscreen:         return "fullscreen";
        case WindowMode::Default:
        default:                             return "default";
    }
}

inline uint32_t StripBorderlessStyle(uint32_t style) noexcept {
    return style & ~kWindowBorderStyleMask;
}

inline uint32_t StripBorderlessExStyle(uint32_t ex_style) noexcept {
    return ex_style & ~kWindowBorderExStyleMask;
}

inline uint32_t RestoreDefaultStyle(uint32_t style) noexcept {
    return style | kWindowBorderStyleMask;
}

inline WindowPlacement ComputeWindowPlacement(
    WindowMode mode,
    bool center_window,
    const WindowBox& monitor_rc,
    const WindowBox& window_rc,
    int client_width,
    int client_height) noexcept
{
    const int mon_w = monitor_rc.Width();
    const int mon_h = monitor_rc.Height();

    if (mode == WindowMode::Borderless || mode == WindowMode::Fullscreen) {
        return { monitor_rc.left, monitor_rc.top, mon_w, mon_h };
    }

    if (mode == WindowMode::BorderlessWindowed) {
        // Prefer the client-area dimensions so stripping the titlebar/borders
        // keeps the exact rendered resolution (e.g., 2560x1440 on a 4K display).
        int w = (client_width > 0) ? client_width : window_rc.Width();
        int h = (client_height > 0) ? client_height : window_rc.Height();
        if (w <= 0) w = mon_w;
        if (h <= 0) h = mon_h;

        if (center_window) {
            return {
                monitor_rc.left + (mon_w - w) / 2,
                monitor_rc.top  + (mon_h - h) / 2,
                w,
                h
            };
        }
        return { window_rc.left, window_rc.top, w, h };
    }

    // WindowMode::Default
    int w = window_rc.Width();
    int h = window_rc.Height();
    if (w <= 0 || h <= 0 || (w >= mon_w && h >= mon_h)) {
        w = (mon_w > 40) ? (mon_w - 40) : mon_w;
        h = (mon_h > 40) ? (mon_h - 40) : mon_h;
    }
    if (center_window) {
        return {
            monitor_rc.left + (mon_w - w) / 2,
            monitor_rc.top  + (mon_h - h) / 2,
            w,
            h
        };
    }
    return { monitor_rc.left + 20, monitor_rc.top + 20, w, h };
}

// Center an existing smaller-than-monitor window without altering its size or style.
// Returns false if the window is invalid or already fills the monitor (e.g. native borderless).
inline bool ComputeCenterOnlyPlacement(
    const WindowBox& monitor_rc,
    const WindowBox& window_rc,
    WindowPlacement* out_placement) noexcept
{
    if (!out_placement) return false;
    const int mon_w = monitor_rc.Width();
    const int mon_h = monitor_rc.Height();
    const int w = window_rc.Width();
    const int h = window_rc.Height();
    if (w <= 0 || h <= 0 || mon_w <= 0 || mon_h <= 0) return false;
    if (w >= mon_w && h >= mon_h) return false;
    *out_placement = {
        monitor_rc.left + (mon_w - w) / 2,
        monitor_rc.top  + (mon_h - h) / 2,
        w,
        h
    };
    return true;
}
