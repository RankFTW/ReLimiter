// Pure unit tests for src/fg_pending_diagnosis.h: every blocker that can leave
// fg_input_wait unqualified, priority ordering, immediate-failure detection,
// RTSS Reflex marker interference, developer switch callouts, consecutive vs
// stale admission failures, and GPU gate route diagnostics.

#include "fg_pending_diagnosis.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

int s_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,        \
                         #condition);                                           \
            ++s_failures;                                                       \
        }                                                                       \
    } while (false)

FgPendingFacts HealthyBaseline() {
    FgPendingFacts facts{};
    facts.interposer_loaded = true;
    facts.proxy_installed = true;
    facts.factory_outcome = "anchor_ready";
    facts.inner_queue_seen = true;
    facts.queue_hooks_ready = true;
    facts.has_plugin_ranges = true;
    facts.route_rejection = FgRouteRejection::None;
    facts.context_supported = true;
    facts.vrr_active = true;
    facts.dx12_active = true;
    facts.nvapi_route_active = true;
    facts.marker_seen = 10;
    facts.marker_accepted = 10;
    facts.present_seen = 10;
    facts.present_accepted = 10;
    facts.fence_seen = 40;
    facts.fence_accepted = 40;
    return facts;
}

std::string CauseOf(const FgPendingFacts& facts) {
    char buf[256] = {};
    FgPending_FormatCause(facts, buf, sizeof(buf));
    return std::string(buf);
}

bool Contains(const std::string& haystack, const char* needle) {
    return haystack.find(needle) != std::string::npos;
}

void TestImmediateFailures() {
    FgPendingFacts facts = HealthyBaseline();
    CHECK(!FgPending_IsImmediateFailure(facts));

    facts.gpu_gate_failed = true;
    facts.gpu_gate_failure = "FG prefix submission";
    CHECK(FgPending_IsImmediateFailure(facts));
    CHECK(Contains(CauseOf(facts), "FG prefix submission"));
    CHECK(Contains(CauseOf(facts), "restart"));

    facts = HealthyBaseline();
    facts.gpu_gate_failed = true;
    CHECK(FgPending_IsImmediateFailure(facts));
    CHECK(Contains(CauseOf(facts), "GPU timing gate stopped"));

    facts = HealthyBaseline();
    facts.handoff_faulted = true;
    CHECK(FgPending_IsImmediateFailure(facts));
    CHECK(Contains(CauseOf(facts), "faulted"));

    facts = HealthyBaseline();
    facts.last_rejection = "retained_com_fault";
    CHECK(FgPending_IsImmediateFailure(facts));
    CHECK(Contains(CauseOf(facts), "faulted"));
}

void TestHookAndModulePrerequisites() {
    // No sl.interposer.dll (FSR/XeSS/non-Streamline FG)
    FgPendingFacts facts = HealthyBaseline();
    facts.interposer_loaded = false;
    CHECK(Contains(CauseOf(facts), "sl.interposer.dll"));

    // Factory hooked by foreign module (e.g., overlay or another mod)
    facts = HealthyBaseline();
    facts.proxy_installed = false;
    facts.factory_outcome = "export_rejected";
    std::snprintf(facts.factory_foreign_owner, sizeof(facts.factory_foreign_owner), "RTSSHooks64.dll");
    CHECK(Contains(CauseOf(facts), "RTSSHooks64.dll"));

    // Factory failed without known owner
    facts = HealthyBaseline();
    facts.proxy_installed = false;
    facts.factory_outcome = "methods_aliased";
    CHECK(Contains(CauseOf(facts), "methods_aliased"));

    // Proxy not installed yet, no failure outcome
    facts = HealthyBaseline();
    facts.proxy_installed = false;
    facts.factory_outcome = "not_started";
    CHECK(Contains(CauseOf(facts), "Waiting for Streamline's swap chain hooks"));

    // Queue hooks not ready before/after inner queue observed
    facts = HealthyBaseline();
    facts.queue_hooks_ready = false;
    facts.inner_queue_seen = false;
    CHECK(Contains(CauseOf(facts), "Waiting for the game's DirectX 12 command queue"));
    facts.inner_queue_seen = true;
    CHECK(Contains(CauseOf(facts), "another mod or overlay"));
}

void TestRouteRejectionAndContext() {
    FgPendingFacts facts = HealthyBaseline();
    facts.route_rejection = FgRouteRejection::UnsupportedMultiplier;
    CHECK(Contains(CauseOf(facts), "2x-6x"));

    facts.route_rejection = FgRouteRejection::Off;
    CHECK(Contains(CauseOf(facts), "Off"));

    facts.route_rejection = FgRouteRejection::NotPresenting;
    facts.streamline_compat = true;
    CHECK(Contains(CauseOf(facts), "Proactive Streamline Hooks"));
    facts.streamline_compat = false;
    CHECK(Contains(CauseOf(facts), "not presenting yet"));

    // Context unsupported specifics
    facts = HealthyBaseline();
    facts.context_supported = false;
    facts.vrr_active = false;
    CHECK(Contains(CauseOf(facts), "VRR / G-Sync"));

    facts = HealthyBaseline();
    facts.context_supported = false;
    facts.reflex_inject_active = true;
    CHECK(Contains(CauseOf(facts), "Reflex Injection"));

    facts = HealthyBaseline();
    facts.context_supported = false;
    facts.pcl_flowing = true;
    CHECK(Contains(CauseOf(facts), "native DirectX 12 NVIDIA Reflex"));

    facts = HealthyBaseline();
    facts.context_supported = false;
    facts.dx12_active = false;
    CHECK(Contains(CauseOf(facts), "DirectX 12"));
}

void TestRtssReflexMarkersDiagnosis() {
    // Case 1: RTSS hooks/injects Reflex markers so direct PRESENT_START never arrives
    FgPendingFacts facts = HealthyBaseline();
    facts.marker_seen = 0;
    facts.marker_accepted = 0;
    facts.rtss_markers_active = true;
    CHECK(Contains(CauseOf(facts), "RTSS"));
    CHECK(Contains(CauseOf(facts), "Reflex"));

    // Without RTSS, missing markers still gets a clear generic marker message
    facts.rtss_markers_active = false;
    CHECK(Contains(CauseOf(facts), "PRESENT_START"));
    CHECK(!Contains(CauseOf(facts), "RTSS"));

    // Case 2: RTSS breaks Present-to-Reflex marker matching (inband/same-thread mismatch)
    facts = HealthyBaseline();
    facts.present_accepted = 0;
    facts.present_last_failure = "inband_frame_unknown";
    facts.rtss_markers_active = true;
    CHECK(Contains(CauseOf(facts), "RTSS"));

    // Case 3: Previously accepted Presents, now failing consecutively after RTSS/mod interference
    facts = HealthyBaseline();
    facts.present_consecutive_failures = 5;
    facts.present_last_failure = "missing_same_thread_marker";
    facts.rtss_markers_active = true;
    CHECK(Contains(CauseOf(facts), "RTSS"));

    // Case 4: Historical failure long ago (consecutive_failures == 0, accepted > 0) must NOT fire!
    facts = HealthyBaseline();
    facts.present_consecutive_failures = 0;
    facts.present_last_failure = "special_present_flags";
    facts.last_rejection = "device_validation_failed";
    CHECK(Contains(CauseOf(facts), "different DirectX 12 device"));

    // Case 5: RTSS interferes with frame IDs (source_frame_not_newer)
    facts = HealthyBaseline();
    facts.last_rejection = "source_frame_not_newer";
    facts.rtss_markers_active = true;
    CHECK(Contains(CauseOf(facts), "RTSS"));

    // Case 6: RTSS active with only transient invalidation left in last_rejection
    facts = HealthyBaseline();
    facts.last_rejection = "swapchain_destroyed";
    facts.rtss_markers_active = true;
    CHECK(Contains(CauseOf(facts), "RTSS"));
}

void TestPresentFenceAndCycleRejections() {
    // Presents not reaching Streamline's proxy
    FgPendingFacts facts = HealthyBaseline();
    facts.present_seen = 0;
    facts.present_accepted = 0;
    CHECK(Contains(CauseOf(facts), "not reaching Streamline's swap chain"));

    // Present rejections
    facts = HealthyBaseline();
    facts.present_accepted = 0;
    facts.present_last_failure = "proxy_vtable_mismatch";
    CHECK(Contains(CauseOf(facts), "swap chain was wrapped"));

    facts.present_last_failure = "special_present_flags";
    CHECK(Contains(CauseOf(facts), "DXGI_PRESENT_DO_NOT_WAIT"));

    facts.present_last_failure = "inband_frame_absent";
    CHECK(Contains(CauseOf(facts), "could not be matched to NVIDIA Reflex markers"));

    // Plugin & fence attribution
    facts = HealthyBaseline();
    facts.has_plugin_ranges = false;
    CHECK(Contains(CauseOf(facts), "plugin was not identified"));

    facts = HealthyBaseline();
    facts.fence_seen = 0;
    facts.fence_accepted = 0;
    CHECK(Contains(CauseOf(facts), "No DLSS Frame Generation fence handoff"));

    facts = HealthyBaseline();
    facts.fence_accepted = 0;
    facts.fence_last_failure = "queue_vtable_methods_mismatch";
    CHECK(Contains(CauseOf(facts), "command queue was wrapped"));

    facts.fence_last_failure = "selected_plugin_site_missing";
    CHECK(Contains(CauseOf(facts), "unrecognized module"));

    // Separate presenter awaiting fence-chain proof
    facts = HealthyBaseline();
    facts.awaiting_chain_proof = true;
    CHECK(Contains(CauseOf(facts), "fence ordering"));

    // Developer switch disabled causes worker_signal_before_present
    facts = HealthyBaseline();
    facts.last_rejection = "worker_signal_before_present";
    facts.fg_present_order = false;
    CHECK(Contains(CauseOf(facts), "fg_present_order"));
    facts.fg_present_order = true;
    facts.fg_separate_presenter_hold = false;
    CHECK(Contains(CauseOf(facts), "fg_separate_presenter_hold"));
    facts.fg_separate_presenter_hold = true;
    CHECK(Contains(CauseOf(facts), "without a matching worker Present"));

    // Ineligible present delegates to present_last_failure
    facts = HealthyBaseline();
    facts.last_rejection = "ineligible_present";
    facts.present_last_failure = "invalid_sync_interval";
    CHECK(Contains(CauseOf(facts), "sync interval"));

    // Cycle order timeout
    facts = HealthyBaseline();
    facts.last_rejection = "incomplete_cycle_timeout";
    CHECK(Contains(CauseOf(facts), "incomplete_cycle_timeout"));
}

void TestQualifiedAwaitingGpuGateAndFallback() {
    // Once handoff IS qualified, an old last_rejection is ignored and GPU gate route diagnostics apply
    FgPendingFacts facts = HealthyBaseline();
    facts.handoff_qualified = true;
    facts.last_rejection = "incomplete_cycle_timeout";
    facts.fg_route_fg_unready = 3;
    CHECK(Contains(CauseOf(facts), "initializing fences"));

    facts.fg_route_fg_unready = 0;
    facts.fg_route_queue_missing = 2;
    CHECK(Contains(CauseOf(facts), "could not register"));

    facts.fg_route_queue_missing = 0;
    facts.fg_route_identity = 4;
    CHECK(Contains(CauseOf(facts), "different swap chain"));

    facts.fg_route_identity = 0;
    CHECK(Contains(CauseOf(facts), "qualified, waiting for an input"));

    // Fallback when nothing specific failed yet
    facts = HealthyBaseline();
    CHECK(Contains(CauseOf(facts), "relimiter.log"));

    // Null / zero buffer safety
    FgPending_FormatCause(facts, nullptr, 0);
    char tiny[1] = {'x'};
    FgPending_FormatCause(facts, tiny, 0);
    CHECK(tiny[0] == 'x');
}

} // namespace

int main() {
    TestImmediateFailures();
    TestHookAndModulePrerequisites();
    TestRouteRejectionAndContext();
    TestRtssReflexMarkersDiagnosis();
    TestPresentFenceAndCycleRejections();
    TestQualifiedAwaitingGpuGateAndFallback();
    if (s_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", s_failures);
        return 1;
    }
    std::puts("fg_pending_diagnosis: all tests passed");
    return 0;
}
