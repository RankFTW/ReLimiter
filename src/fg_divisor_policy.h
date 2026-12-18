#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// statement_authority: Streamline's fresh in-band statement decided frame generation's state (streamline_hooks.h,
// FrameGeneration_ResolveState); statement_multiplier is the stated multiplier. A statement of 1 says nothing is
// generated and wins over retained Reflex AI evidence and configured values; a higher DRS override still wins while
// generation runs (the driver generates more than Streamline asked for).
inline int FrameGeneration_SelectDivisor(
    bool smooth_motion_active,
    bool presenting,
    int configured_generated_frames,
    int actual_multiplier,
    bool drs_available,
    int drs_generation_factor,
    bool streamline_has_mode_data,
    int streamline_mode,
    double reflex_ai_frame_time_us,
    bool statement_authority = false,
    int statement_multiplier = 0) noexcept
{
    configured_generated_frames = std::clamp(configured_generated_frames, 0, 5);
    actual_multiplier = std::clamp(actual_multiplier, 0, 6);
    drs_generation_factor = std::clamp(drs_generation_factor, 0, 5);
    streamline_mode = std::clamp(streamline_mode, 0, 3);
    statement_multiplier = std::clamp(statement_multiplier, 0, 6);

    if (smooth_motion_active) {
        return 2;
    }

    if (statement_authority) {
        if (statement_multiplier < 2) return 1;
        if (drs_available && drs_generation_factor > 0 && drs_generation_factor + 1 > statement_multiplier)
            return drs_generation_factor + 1;
        return statement_multiplier;
    }

    if (drs_available && drs_generation_factor > 0 && presenting) {
        const int drs_multiplier = drs_generation_factor + 1;
        if (drs_multiplier > actual_multiplier &&
            drs_multiplier > configured_generated_frames + 1) {
            return drs_multiplier;
        }
    }

    // A valid application mode report supersedes retained GetState and
    // configured Streamline values from the preceding mode lifetime. Driver
    // profile overrides above remain independent authority.
    const bool streamline_explicitly_off =
        streamline_has_mode_data && streamline_mode == 0;
    if (streamline_explicitly_off) {
        return 1;
    }

    if (presenting && actual_multiplier >= 2) {
        return actual_multiplier;
    }
    if (presenting && configured_generated_frames > 0 &&
        streamline_mode > 0) {
        return configured_generated_frames + 1;
    }

    // A completed NvAPI report with positive AI work proves that a generated
    // frame exists, but does not encode multipliers above static 2x. Use it
    // only as the conservative fallback when richer Streamline/DRS evidence
    // is unavailable and Streamline has not explicitly reported FG off.
    if (std::isfinite(reflex_ai_frame_time_us) &&
        reflex_ai_frame_time_us > 0.0) {
        return 2;
    }

    return 1;
}

// Unified OSD display state derived from the single resolved FG divisor
// (g_resolved_fg_divisor) so the FG badge, FPS line, and 1%/0.1% lows agree
// with the scheduler and settings panel instead of applying separate legacy
// Reflex-AI or configured-multiplier gates.
enum class FgOsdMode : uint8_t { Off, SmoothMotion, DynamicPassthrough, Dynamic, Fixed };

struct FgOsdDisplay {
    FgOsdMode mode = FgOsdMode::Off;
    int multiplier = 1; // 2..6 when active, 1 when Off
    bool show_output_fps = false;
    bool scale_lows_by_divisor = false;
};

inline FgOsdDisplay FrameGeneration_ResolveOsdDisplay(
    bool smooth_motion_active,
    bool dmfg_active,
    int resolved_divisor,
    bool streamline_dynamic) noexcept
{
    resolved_divisor = std::clamp(resolved_divisor, 1, 6);
    FgOsdDisplay display{};
    if (smooth_motion_active) {
        display.mode = FgOsdMode::SmoothMotion;
        display.multiplier = 2;
        display.show_output_fps = true;
        display.scale_lows_by_divisor = true;
        return display;
    }
    if (dmfg_active) {
        display.mode = FgOsdMode::DynamicPassthrough;
        display.multiplier = resolved_divisor;
        display.show_output_fps = true;
        display.scale_lows_by_divisor = resolved_divisor >= 2;
        return display;
    }
    if (resolved_divisor >= 2) {
        display.mode = streamline_dynamic ? FgOsdMode::Dynamic : FgOsdMode::Fixed;
        display.multiplier = resolved_divisor;
        display.show_output_fps = true;
        display.scale_lows_by_divisor = true;
        return display;
    }
    return display;
}