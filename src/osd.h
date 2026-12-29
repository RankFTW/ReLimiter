#pragma once

// ImGui must be included BEFORE reshade.hpp so that reshade_overlay.hpp
// can provide inline function table wrappers that replace ImGui declarations.
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include "window_mode_policy.h"

// OSD rendering via ReShade + ImGui.
void RegisterOSD();
void StopOSD();

// Move clockwise to the next exact screen corner and persist the position.
void OSD_CyclePosition();

// Apply window style and placement on a background worker (never blocks Present/UI).
// When center_only is true with WindowMode::Default, only centers smaller-than-monitor
// windows without modifying window styles or shrinking native borderless windows.
void WindowMode_ApplyAsync(HWND hwnd, WindowMode mode, bool center_window,
                           int delay_ms = 0, const RECT* target_monitor_rc = nullptr,
                           bool center_only = false);

// Last observed swapchain backbuffer dimensions (0 if unavailable).
void WindowMode_GetBackBufferSize(int* out_width, int* out_height) noexcept;
