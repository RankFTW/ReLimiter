#include "window_mode_policy.h"

#include <cstdio>
#include <cstring>

static int g_failures = 0;

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #expr, __FILE__, __LINE__); \
            ++g_failures;                                                           \
        }                                                                           \
    } while (0)

static void TestParseAndFormat() {
    CHECK(ParseWindowMode("default") == WindowMode::Default);
    CHECK(ParseWindowMode("borderless") == WindowMode::Borderless);
    CHECK(ParseWindowMode("borderless_windowed") == WindowMode::BorderlessWindowed);
    CHECK(ParseWindowMode("fullscreen") == WindowMode::Fullscreen);
    CHECK(ParseWindowMode("unknown") == WindowMode::Default);
    CHECK(ParseWindowMode(nullptr) == WindowMode::Default);

    CHECK(std::strcmp(WindowModeToString(WindowMode::Default), "default") == 0);
    CHECK(std::strcmp(WindowModeToString(WindowMode::Borderless), "borderless") == 0);
    CHECK(std::strcmp(WindowModeToString(WindowMode::BorderlessWindowed), "borderless_windowed") == 0);
    CHECK(std::strcmp(WindowModeToString(WindowMode::Fullscreen), "fullscreen") == 0);
}

static void TestBorderlessWindowed1440pOn4KCentered() {
    const WindowBox monitor{ 0, 0, 3840, 2160 };
    // Window initially at (100, 80) with classic chrome around a 2560x1440 client area.
    const WindowBox window{ 100, 80, 100 + 2576, 80 + 1479 };

    const WindowPlacement centered = ComputeWindowPlacement(
        WindowMode::BorderlessWindowed, true, monitor, window, 2560, 1440);
    CHECK(centered.x == 640);
    CHECK(centered.y == 360);
    CHECK(centered.width == 2560);
    CHECK(centered.height == 1440);

    const WindowPlacement uncentered = ComputeWindowPlacement(
        WindowMode::BorderlessWindowed, false, monitor, window, 2560, 1440);
    CHECK(uncentered.x == 100);
    CHECK(uncentered.y == 80);
    CHECK(uncentered.width == 2560);
    CHECK(uncentered.height == 1440);
}

static void TestNegativeOriginSecondaryMonitorCentering() {
    const WindowBox left_monitor{ -3840, 0, 0, 2160 };
    const WindowBox window{ -3700, 50, -3700 + 2560, 50 + 1440 };

    const WindowPlacement centered = ComputeWindowPlacement(
        WindowMode::BorderlessWindowed, true, left_monitor, window, 2560, 1440);
    CHECK(centered.x == -3200);
    CHECK(centered.y == 360);
    CHECK(centered.width == 2560);
    CHECK(centered.height == 1440);
}

static void TestBorderlessAndFullscreenFillMonitor() {
    const WindowBox monitor{ 1920, 0, 5760, 2160 };
    const WindowBox window{ 2000, 100, 4560, 1540 };

    const WindowPlacement borderless = ComputeWindowPlacement(
        WindowMode::Borderless, true, monitor, window, 2560, 1440);
    CHECK(borderless.x == 1920);
    CHECK(borderless.y == 0);
    CHECK(borderless.width == 3840);
    CHECK(borderless.height == 2160);

    const WindowPlacement fullscreen = ComputeWindowPlacement(
        WindowMode::Fullscreen, false, monitor, window, 2560, 1440);
    CHECK(fullscreen.x == 1920);
    CHECK(fullscreen.y == 0);
    CHECK(fullscreen.width == 3840);
    CHECK(fullscreen.height == 2160);
}

static void TestDefaultModeWithAndWithoutCentering() {
    const WindowBox monitor{ 0, 0, 3840, 2160 };
    const WindowBox small_window{ 50, 50, 50 + 1920, 50 + 1080 };

    const WindowPlacement centered = ComputeWindowPlacement(
        WindowMode::Default, true, monitor, small_window, 1920, 1080);
    CHECK(centered.x == 960);
    CHECK(centered.y == 540);
    CHECK(centered.width == 1920);
    CHECK(centered.height == 1080);

    const WindowBox fullscreen_window{ 0, 0, 3840, 2160 };
    const WindowPlacement restored = ComputeWindowPlacement(
        WindowMode::Default, false, monitor, fullscreen_window, 3840, 2160);
    CHECK(restored.x == 20);
    CHECK(restored.y == 20);
    CHECK(restored.width == 3800);
    CHECK(restored.height == 2120);
}

static void TestStyleMasks() {
    const uint32_t normal_style = 0x10CF0000u; // WS_VISIBLE | WS_OVERLAPPEDWINDOW
    const uint32_t stripped = StripBorderlessStyle(normal_style);
    CHECK((stripped & kWindowBorderStyleMask) == 0u);
    CHECK((stripped & 0x10000000u) != 0u); // WS_VISIBLE preserved
    CHECK((RestoreDefaultStyle(stripped) & kWindowBorderStyleMask) == kWindowBorderStyleMask);

    const uint32_t ex = 0x00040301u; // WS_EX_APPWINDOW | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME
    const uint32_t ex_stripped = StripBorderlessExStyle(ex);
    CHECK((ex_stripped & kWindowBorderExStyleMask) == 0u);
    CHECK((ex_stripped & 0x00040000u) != 0u); // WS_EX_APPWINDOW preserved
}

static void TestCenterOnlySkipsFullMonitorAndCentersSmallerWindow() {
    const WindowBox monitor{ 0, 0, 3840, 2160 };
    WindowPlacement out{};

    const WindowBox native_borderless{ 0, 0, 3840, 2160 };
    CHECK(!ComputeCenterOnlyPlacement(monitor, native_borderless, &out));

    const WindowBox smaller{ 100, 80, 100 + 2560, 80 + 1440 };
    CHECK(ComputeCenterOnlyPlacement(monitor, smaller, &out));
    CHECK(out.x == 640);
    CHECK(out.y == 360);
    CHECK(out.width == 2560);
    CHECK(out.height == 1440);
}

int main() {
    TestParseAndFormat();
    TestBorderlessWindowed1440pOn4KCentered();
    TestNegativeOriginSecondaryMonitorCentering();
    TestBorderlessAndFullscreenFillMonitor();
    TestDefaultModeWithAndWithoutCentering();
    TestStyleMasks();
    TestCenterOnlySkipsFullMonitorAndCentersSmallerWindow();

    if (g_failures > 0) {
        std::fprintf(stderr, "window_mode_policy: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("window_mode_policy: all tests passed\n");
    return 0;
}
