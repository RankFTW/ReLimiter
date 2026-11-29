#pragma once

// Pure, allocation-free diagnosis for why the FG input wait (fg_input_wait) has
// not qualified yet while frame generation is presenting. Pure C++17: no
// Windows, ImGui, logger or config dependencies.

#include "fg_state_policy.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

inline constexpr int64_t kFgPendingGraceSeconds = 5;

struct FgPendingFacts {
    // Permanent gate / interface failure
    bool gpu_gate_failed = false;
    const char* gpu_gate_failure = nullptr;

    // Streamline / D3D12 hook attachment state
    bool interposer_loaded = false;
    bool proxy_installed = false;
    const char* factory_outcome = "not_started";
    char factory_foreign_owner[64] = {};
    bool inner_queue_seen = false;
    bool queue_hooks_ready = false;
    bool has_plugin_ranges = false;

    // Streamline & NativeGate context state
    FgRouteRejection route_rejection = FgRouteRejection::None;
    bool context_supported = false;
    bool vrr_active = true;
    bool dx12_active = true;
    bool nvapi_route_active = true;
    bool pcl_flowing = false;
    bool reflex_inject_active = false;
    bool streamline_compat = false;
    bool rtss_markers_active = false;

    // Developer switches that can block separate-presenter qualification
    bool fg_present_order = true;
    bool fg_separate_presenter_hold = true;

    // Streamline handoff runtime state
    bool handoff_qualified = false;
    bool handoff_tracking = false;
    bool handoff_faulted = false;
    bool awaiting_chain_proof = false;
    const char* last_rejection = "none";

    uint64_t marker_seen = 0;
    uint64_t marker_accepted = 0;
    uint64_t marker_consecutive_failures = 0;
    const char* marker_last_failure = "none";

    uint64_t present_seen = 0;
    uint64_t present_accepted = 0;
    uint64_t present_consecutive_failures = 0;
    const char* present_last_failure = "none";

    uint64_t fence_seen = 0;
    uint64_t fence_accepted = 0;
    uint64_t fence_consecutive_failures = 0;
    const char* fence_last_failure = "none";

    // GPU gate FG route admission counters
    uint64_t fg_route_seen = 0;
    uint64_t fg_route_queue_missing = 0;
    uint64_t fg_route_queue_unready = 0;
    uint64_t fg_route_fg_unready = 0;
    uint64_t fg_route_identity = 0;
    uint64_t fg_route_stale_binding = 0;
};

namespace fg_pending_detail {

inline bool SameText(const char* text, const char* expected) noexcept {
    return text != nullptr && expected != nullptr && std::strcmp(text, expected) == 0;
}

inline bool HasText(const char* text) noexcept {
    return text != nullptr && text[0] != '\0' && std::strcmp(text, "none") != 0;
}

inline bool IsMarkerMatchingPresentFailure(const char* reason) noexcept {
    return SameText(reason, "missing_same_thread_marker") ||
        SameText(reason, "inband_frame_absent") ||
        SameText(reason, "inband_frame_unknown") ||
        SameText(reason, "inband_frame_late");
}

inline bool FormatPresentFailure(const char* reason, bool rtss_markers_active, char* out, size_t size) noexcept {
    if (!HasText(reason)) return false;
    if (SameText(reason, "proxy_vtable_mismatch")) {
        std::snprintf(out, size,
            "Streamline's swap chain was wrapped or modified by another mod or overlay");
        return true;
    }
    if (IsMarkerMatchingPresentFailure(reason)) {
        if (rtss_markers_active) {
            std::snprintf(out, size,
                "RTSS (RivaTuner) Reflex latency markers are interfering with NVIDIA Reflex markers; "
                "disable Reflex markers in RTSS and restart");
        } else {
            std::snprintf(out, size,
                "Game Presents could not be matched to NVIDIA Reflex markers (in-band frame ID missing or mismatched)");
        }
        return true;
    }
    if (SameText(reason, "stale_marker_release")) {
        std::snprintf(out, size, "NVIDIA Reflex markers arrived too long before Present (>250 ms)");
        return true;
    }
    if (SameText(reason, "special_present_flags")) {
        std::snprintf(out, size, "Game is presenting with DXGI_PRESENT_DO_NOT_WAIT flags");
        return true;
    }
    if (SameText(reason, "invalid_sync_interval")) {
        std::snprintf(out, size, "Game is presenting with an unsupported DXGI sync interval");
        return true;
    }
    if (SameText(reason, "nested_present")) {
        std::snprintf(out, size, "Nested Present calls were detected on Streamline's swap chain");
        return true;
    }
    if (SameText(reason, "unsupported_multiplier")) {
        std::snprintf(out, size, "Frame generation multiplier is outside the supported 2x-6x range");
        return true;
    }
    std::snprintf(out, size, "Streamline Presents were rejected (%s)", reason);
    return true;
}

inline bool FormatMarkerFailure(const char* reason, bool rtss_markers_active, char* out, size_t size) noexcept {
    if (rtss_markers_active && (!HasText(reason) || SameText(reason, "nonmonotonic_marker") ||
            SameText(reason, "marker_inside_proxy_scope") || SameText(reason, "invalid_marker_key"))) {
        std::snprintf(out, size,
            "RTSS (RivaTuner) Reflex latency markers are interfering with NVIDIA Reflex markers; "
            "disable Reflex markers in RTSS and restart");
        return true;
    }
    if (!HasText(reason)) return false;
    if (SameText(reason, "marker_inside_proxy_scope")) {
        std::snprintf(out, size, "NVIDIA Reflex markers are arriving inside Present instead of before it");
        return true;
    }
    if (SameText(reason, "nonmonotonic_marker")) {
        std::snprintf(out, size, "NVIDIA Reflex marker frame IDs are not advancing");
        return true;
    }
    if (SameText(reason, "fg_context_not_observable")) {
        std::snprintf(out, size, "Frame generation context was not observable when Reflex markers arrived");
        return true;
    }
    std::snprintf(out, size, "NVIDIA Reflex markers were rejected (%s)", reason);
    return true;
}

inline bool IsTransientRejection(const char* reason) noexcept {
    return !HasText(reason) ||
        SameText(reason, "explicit_invalidation") ||
        SameText(reason, "swapchain_created") ||
        SameText(reason, "swapchain_initialized") ||
        SameText(reason, "swapchain_destroyed") ||
        SameText(reason, "queue_destroyed") ||
        SameText(reason, "fg_multiplier_changed") ||
        SameText(reason, "gpu_deadline_off") ||
        SameText(reason, "fg_not_presenting") ||
        SameText(reason, "mode_off") ||
        SameText(reason, "binding_epoch_changed") ||
        SameText(reason, "controller_changed") ||
        SameText(reason, "native_swapchain_changed") ||
        SameText(reason, "swapchain_generation_changed") ||
        SameText(reason, "marker_producer_changed") ||
        SameText(reason, "observer_settings_changed") ||
        SameText(reason, "prediction_epoch_changed");
}

} // namespace fg_pending_detail

// True for permanent process-lifetime failures that should leave "Getting ready..."
// immediately rather than waiting out the startup grace window.
inline bool FgPending_IsImmediateFailure(const FgPendingFacts& facts) noexcept {
    return facts.gpu_gate_failed || facts.handoff_faulted ||
        fg_pending_detail::SameText(facts.last_rejection, "retained_com_fault");
}

// Formats a plain-language, actionable explanation of why fg_input_wait has not
// qualified yet into `out`. Never leaves `out` empty when `size > 1`.
inline void FgPending_FormatCause(const FgPendingFacts& facts, char* out, size_t size) noexcept {
    using namespace fg_pending_detail;
    if (!out || size == 0) return;
    out[0] = '\0';

    if (facts.gpu_gate_failed) {
        if (HasText(facts.gpu_gate_failure)) {
            std::snprintf(out, size,
                "DirectX 12 GPU timing gate stopped after an error (%s); restart the game",
                facts.gpu_gate_failure);
        } else {
            std::snprintf(out, size,
                "DirectX 12 GPU timing gate stopped after an error; restart the game");
        }
        return;
    }

    if (facts.handoff_faulted || SameText(facts.last_rejection, "retained_com_fault")) {
        std::snprintf(out, size,
            "A DirectX 12 or Streamline interface faulted during frame generation handoff; restart the game");
        return;
    }

    if (!facts.interposer_loaded) {
        std::snprintf(out, size,
            "NVIDIA Streamline (sl.interposer.dll) is not loaded; only DLSS Frame Generation via Streamline can be held");
        return;
    }

    if (!facts.proxy_installed) {
        if (facts.factory_foreign_owner[0] != '\0' && !SameText(facts.factory_foreign_owner, "unknown")) {
            std::snprintf(out, size,
                "Streamline's DXGI factory is hooked by %s (another mod or overlay)",
                facts.factory_foreign_owner);
        } else if (HasText(facts.factory_outcome) &&
                   !SameText(facts.factory_outcome, "not_started") &&
                   !SameText(facts.factory_outcome, "anchor_ready") &&
                   !SameText(facts.factory_outcome, "streamline_initialized")) {
            std::snprintf(out, size,
                "Streamline swap chain hooks have not attached (%s)",
                facts.factory_outcome);
        } else {
            std::snprintf(out, size, "Waiting for Streamline's swap chain hooks to attach");
        }
        return;
    }

    if (!facts.queue_hooks_ready) {
        if (!facts.inner_queue_seen) {
            std::snprintf(out, size, "Waiting for the game's DirectX 12 command queue to be observed");
        } else {
            std::snprintf(out, size,
                "DirectX 12 command queue hooks are not active (another mod or overlay may be wrapping D3D12)");
        }
        return;
    }

    if (facts.route_rejection != FgRouteRejection::None) {
        switch (facts.route_rejection) {
        case FgRouteRejection::UnsupportedMultiplier:
            std::snprintf(out, size, "Frame generation multiplier is outside the supported 2x-6x range");
            return;
        case FgRouteRejection::Off:
            std::snprintf(out, size,
                "Streamline reports frame generation is Off while another source reports generated frames");
            return;
        case FgRouteRejection::Dynamic:
            std::snprintf(out, size, "Streamline reports Dynamic frame generation mode");
            return;
        case FgRouteRejection::Dmfg:
            std::snprintf(out, size, "Dynamic Multi Frame Generation passthrough is active");
            return;
        case FgRouteRejection::NotPresenting:
            if (facts.streamline_compat) {
                std::snprintf(out, size,
                    "Streamline has not confirmed frame generation is presenting yet "
                    "(try enabling Proactive Streamline Hooks in Advanced settings if FG is on)");
            } else {
                std::snprintf(out, size,
                    "Streamline reports frame generation is not presenting yet "
                    "(a non-Streamline FG mod or menu state may be active)");
            }
            return;
        case FgRouteRejection::None:
            break;
        }
    }

    if (!facts.context_supported) {
        if (!facts.dx12_active) {
            std::snprintf(out, size, "Frame generation pacing needs DirectX 12");
        } else if (!facts.vrr_active) {
            std::snprintf(out, size, "Frame generation pacing needs VRR / G-Sync");
        } else if (facts.reflex_inject_active) {
            std::snprintf(out, size,
                "Turn off Reflex Injection in Advanced settings — frame generation pacing needs native NVIDIA Reflex");
        } else if (facts.pcl_flowing || !facts.nvapi_route_active) {
            std::snprintf(out, size, "Frame generation pacing needs native DirectX 12 NVIDIA Reflex markers");
        } else {
            std::snprintf(out, size, "Native DirectX 12 pacing context is not active");
        }
        return;
    }

    if (facts.marker_seen == 0) {
        if (facts.rtss_markers_active) {
            std::snprintf(out, size,
                "RTSS (RivaTuner) Reflex latency markers are active and blocking NVIDIA Reflex markers; "
                "disable Reflex markers in RTSS and restart");
        } else {
            std::snprintf(out, size,
                "No NVIDIA Reflex PRESENT_START markers are reaching the frame generation route");
        }
        return;
    }

    if (facts.marker_accepted == 0 || facts.marker_consecutive_failures > 0) {
        if (FormatMarkerFailure(facts.marker_last_failure, facts.rtss_markers_active, out, size)) return;
    }

    if (facts.present_seen == 0) {
        if (facts.rtss_markers_active) {
            std::snprintf(out, size,
                "Game Presents are not reaching Streamline's swap chain "
                "(RTSS Reflex markers or overlay hooks may be intercepting Present)");
        } else {
            std::snprintf(out, size,
                "Game Presents are not reaching Streamline's swap chain "
                "(another mod, overlay, or DXGI wrapper may be intercepting Present)");
        }
        return;
    }

    if (facts.present_accepted == 0 || facts.present_consecutive_failures > 0) {
        if (FormatPresentFailure(facts.present_last_failure, facts.rtss_markers_active, out, size)) return;
    }

    if (!facts.has_plugin_ranges) {
        std::snprintf(out, size,
            "Streamline DLSS Frame Generation plugin was not identified "
            "(a third-party FG replacement mod may be active)");
        return;
    }

    if (facts.fence_seen == 0) {
        std::snprintf(out, size,
            "No DLSS Frame Generation fence handoff was observed on the DirectX 12 queue "
            "(another mod or wrapper may bypass D3D12)");
        return;
    }

    if (facts.fence_accepted == 0 || facts.fence_consecutive_failures > 0) {
        if (SameText(facts.fence_last_failure, "queue_vtable_methods_mismatch")) {
            std::snprintf(out, size,
                "DirectX 12 command queue was wrapped or modified by another mod or overlay");
            return;
        }
        if (SameText(facts.fence_last_failure, "selected_plugin_site_missing")) {
            std::snprintf(out, size,
                "DLSS Frame Generation fence calls came from an unrecognized module "
                "(third-party FG mod or wrapper)");
            return;
        }
        if (HasText(facts.fence_last_failure)) {
            std::snprintf(out, size, "DirectX 12 fence calls were rejected (%s)", facts.fence_last_failure);
            return;
        }
    }

    if (facts.awaiting_chain_proof) {
        std::snprintf(out, size,
            "Waiting to verify fence ordering between frame generation's worker and presenting queues");
        return;
    }

    if (!facts.handoff_qualified) {
        const char* reason = facts.last_rejection;
        if (SameText(reason, "ineligible_present") &&
            FormatPresentFailure(facts.present_last_failure, facts.rtss_markers_active, out, size)) {
            return;
        }
        if (SameText(reason, "worker_signal_before_present")) {
            if (!facts.fg_present_order) {
                std::snprintf(out, size,
                    "Developer setting fg_present_order is off "
                    "(needed when frame generation presents from its own queue)");
            } else if (!facts.fg_separate_presenter_hold) {
                std::snprintf(out, size, "Developer setting fg_separate_presenter_hold is off");
            } else {
                std::snprintf(out, size,
                    "Frame generation signaled completion without a matching worker Present");
            }
            return;
        }
        if (SameText(reason, "device_validation_failed")) {
            std::snprintf(out, size,
                "Frame generation queues or fences belong to a different DirectX 12 device than the game swap chain");
            return;
        }
        if (SameText(reason, "queue_vtable_methods_mismatch")) {
            std::snprintf(out, size,
                "DirectX 12 command queue was wrapped or modified by another mod or overlay");
            return;
        }
        if (SameText(reason, "worker_wait_site_missing") ||
            SameText(reason, "worker_signal_site_missing") ||
            SameText(reason, "source_fence_args_invalid")) {
            std::snprintf(out, size,
                "DLSS Frame Generation fence calls came from an unrecognized module "
                "(third-party FG mod or wrapper)");
            return;
        }
        if (SameText(reason, "source_frame_not_newer") && facts.rtss_markers_active) {
            std::snprintf(out, size,
                "RTSS (RivaTuner) Reflex latency markers are interfering with frame IDs; "
                "disable Reflex markers in RTSS and restart");
            return;
        }
        if (SameText(reason, "incomplete_cycle_timeout") ||
            SameText(reason, "worker_cycles_behind") ||
            SameText(reason, "worker_cycle_out_of_order")) {
            std::snprintf(out, size,
                "Frame generation handoff cycles did not complete in order (%s)", reason);
            return;
        }
        if (SameText(reason, "sync_interval_changed") ||
            SameText(reason, "route_policy_mismatch") ||
            SameText(reason, "source_policy_changed") ||
            SameText(reason, "input_policy_changed")) {
            std::snprintf(out, size,
                "Display or frame generation settings keep changing before qualification finishes (%s)", reason);
            return;
        }
        if (SameText(reason, "fence_before_lock_busy") ||
            SameText(reason, "fence_after_lock_busy") ||
            SameText(reason, "worker_present_lock_busy")) {
            std::snprintf(out, size,
                "Contention on the frame generation handoff paused qualification (%s)", reason);
            return;
        }
        if (facts.rtss_markers_active && IsTransientRejection(reason)) {
            std::snprintf(out, size,
                "RTSS (RivaTuner) Reflex latency markers are active and may be preventing qualification; "
                "disable Reflex markers in RTSS and restart");
            return;
        }
        if (HasText(reason)) {
            std::snprintf(out, size,
                "Frame generation handoff did not complete qualification (%s)", reason);
            return;
        }
    } else {
        if (facts.fg_route_queue_missing > 0) {
            std::snprintf(out, size,
                "GPU timing gate could not register frame generation's command queue");
            return;
        }
        if (facts.fg_route_queue_unready > 0 || facts.fg_route_fg_unready > 0) {
            std::snprintf(out, size,
                "GPU timing gate is initializing fences on frame generation's command queue");
            return;
        }
        if (facts.fg_route_identity > 0) {
            std::snprintf(out, size,
                "Frame generation's command queue is bound to a different swap chain or generation");
            return;
        }
        if (facts.fg_route_stale_binding > 0) {
            std::snprintf(out, size,
                "Frame generation binding changed before the GPU timing gate received an input");
            return;
        }
        std::snprintf(out, size,
            "Frame generation handoff qualified, waiting for an input to reach the GPU timing gate");
        return;
    }

    if (facts.rtss_markers_active) {
        std::snprintf(out, size,
            "RTSS (RivaTuner) Reflex latency markers are active; disable Reflex markers in RTSS and restart");
        return;
    }
    std::snprintf(out, size,
        "Frame generation handoff has not qualified yet (check relimiter.log for Streamline GPU lines)");
}
