#pragma once

// State of the developer measurement instrumentation that more than one
// translation unit reads or writes. Header-only, no Windows or logger
// dependency, so the CSV writer and its test see it without the hooks.

#include <atomic>
#include <cstdint>

// Developer key gpu_queue_probe: what the presenting queue does per frame (gpu_queue_probe.h).
// Published by Config_ApplyPacingPipeline; read on the game's thread.
inline std::atomic<bool> g_gpu_queue_probe{false};

// Developer key unified_queue_law (64-bit): the probe's per-frame records also feed the unified
// pacer's queue law (gpu_queue_law_feed.h). Published by Config_ApplyPacingPipeline; read on
// the probe's completion thread.
inline std::atomic<bool> g_gpu_queue_law_feed{false};

// Developer key unified_queue_upstream (64-bit; 0 on Win32): 0 off, 1 the game's render markers are
// stamped locally (marker_stamps.h). Published by
// Config_ApplyPacingPipeline; read on the threads that call the marker hooks.
inline std::atomic<int> g_unified_queue_upstream{0};

// Developer key gpu_queue_probe_source (64-bit; 0 on Win32): 0 the probe adopts the presenting
// queue (or the frame generation source queue), 1 it follows the per-frame fence dependencies to
// the queue that carries the frame's rendering. Effective only with the probe on. Published by
// Config_ApplyPacingPipeline.
inline std::atomic<int> g_gpu_queue_probe_source{0};

// Developer key unified_queue_margin_end (64-bit; 0 on Win32): 1 the probe's margin scalar is the
// minimum of the per-submission bracket lower ends, 0 the minimum of the midpoints. Published by
// Config_ApplyPacingPipeline (the value is the default until it first runs); read by the probe at
// session start.
inline std::atomic<int> g_unified_queue_margin_end{1};

// Developer A/B switch gpu_wait_late_guard (default off; lead_controller.h, late state): the lead's collision
// guard follows a game that has arrived late for its slot 64 frames running, and the GPU queue wait's executor
// resolves no target past the guard's limit. Published by Config_ApplyPacingPipeline; read by the scheduler
// owner at each plan.
inline std::atomic<bool> g_gpu_wait_late_guard{false};
// Developer key gpu_wait_start_limit (default on, kPacingGpuWaitStartLimitDefault; lead_controller.h, the start
// term): the collision guard's second limit on the lead of the GPU queue wait plans made on present-first ordering,
// and the executor resolves no target past it. Published by Config_ApplyPacingPipeline; read by the scheduler owner
// at each plan. Its own initial value stays false as the present-first switch's does: nothing is limited before
// the configuration is published.
inline std::atomic<bool> g_gpu_wait_start_limit{false};
// Developer keys of the FG input wait's output spacing floor (cadence_grid.h, CadenceGridFloorOptions).
// fg_late_spacing_slack: the divisor of the displayed interval that gives the floor's slack (default 100,
// kPacingFgLateSpacingSlackDefault), 0 for the earlier eighth. fg_late_spacing_commanded (default off): the floor's
// interval is the commanded one where it is the display-side one. Published by Config_ApplyPacingPipeline; read by
// the executor at each resolution of an FG input's target. Their own initial values are the earlier floor, as the
// neighbours' are off: nothing changes before the configuration is published.
inline std::atomic<int> g_fg_late_spacing_slack{0};
inline std::atomic<bool> g_fg_late_spacing_commanded{false};
// Developer keys for Hook_SetFlipConfig: scale DLSS-G's batch time (percent) or replace the frames per batch.
// Config_ApplyPacingPipeline publishes both; zero leaves the corresponding driver input unchanged.
inline std::atomic<int> g_fg_flip_batch_percent{0};
inline std::atomic<int> g_fg_flip_batch_frames{0};
// Developer key lead_queue_correction (default on, kPacingLeadQueueCorrectionDefault; lead_controller.h, the game's
// simulation → render queue): the GPU queue wait's lead samples of frames planned on present-first ordering leave
// out the time a finished frame waited for the game's render thread. Published by Config_ApplyPacingPipeline; read
// by the scheduler owner at each plan, and the lead keeps the word with the frame. Its own initial value stays false
// as the start limit's does: nothing is corrected before the configuration is published.
inline std::atomic<bool> g_lead_queue_correction{false};
// Developer key fg_lead_chain (default on, kPacingFgLeadChainDefault; lead_controller.h, the serial chain): the FG
// input wait's lead samples leave out what the GPU's serial chain did to a frame, and its queue-order verdict stands
// through a few concurrent pairs. Published and read as the switch above; initial value false for the same reason.
inline std::atomic<bool> g_fg_lead_chain{false};
// Developer key unified_service_bound (default on, kPacingUnifiedServiceBoundDefault; unified_pacer.h, the service
// bound). Published by Config_ApplyPacingPipeline; read by the scheduler owner with each invocation's law options.
// Its initial value is the law's own default, so a law that runs before the configuration is published runs as
// shipped.
inline std::atomic<bool> g_unified_service_bound{true};
// Developer switch gpu_wait_present_first (default on, kPacingGpuWaitPresentFirstDefault; gpu_hold_order.h): in a
// game whose render queue is not its presenting queue, the render queue's next frame waits until a held frame's
// Present has become runnable, and the collision guard stands aside for the frames so ordered
// (LeadRequest::ordered). Published and read as the switch above. Its own initial value stays false: nothing is
// ordered before the configuration is published.
inline std::atomic<bool> g_gpu_wait_present_first{false};
// The present-first unit can impose that order on the bound queues (its rule is in Ordering). Written by the
// unit (gpu_hold_order.cpp, any thread); read by the scheduler owner at each plan, which orders a frame only
// while this holds. False wherever the unit is not built.
inline std::atomic<bool> g_gpu_hold_order_able{false};
// Developer key gpu_wait_ab_interleave_s (default 0 = none): the late guard acts only in alternate periods of
// this many seconds (the even ones of the QPC time), and so does the start limit while its key is on: the odd
// periods compute and report it (the rows' plan_start_limit_us and plan_start_applied) without applying it.
// Present-first ordering then follows its own key in every period; with the start limit's key off it
// alternates as the late guard does. In the odd periods the plan is the built one and the frames that meet the
// late state's condition are flagged (up_flags 0x100000): an A/B inside one capture.
inline std::atomic<int> g_gpu_wait_ab_interleave_s{0};

// The newest SetFlipConfig calls that enabled flip metering (nFramesPerBatch >
// 0), for the pacing CSV's flip_config_qpc and flip_time_per_batch_us: a ring
// of the newest FLIP_CONFIG_RING calls, so each row takes the newest call at or
// before its own present start rather than whatever is newest when the
// telemetry worker completes the row. Nonblocking on both sides. Each call
// takes a generation from one fetch_add; that is a ticket, not ownership of
// the slot. The writer then claims the slot with one compare-exchange of its
// sequence from even to odd and drops the call when the claim fails (another
// writer is inside, even one lapped 64 calls ago): only the owner stores the
// payload and publishes, so a payload never pairs fields of two calls. A reader
// skips a slot a writer is inside (odd) or that changed under it (torn), so a
// contended observation is dropped and a row reads empty rather than waiting.
// No allocation. This runs with every developer key off.
constexpr uint32_t FLIP_CONFIG_RING = 64;
struct FlipConfigEntry {
    std::atomic<uint32_t> sequence{0}; // 0 never written, odd while the owner stores
    std::atomic<int64_t> qpc{0};
    std::atomic<uint32_t> time_per_batch_us{0}; // 0 = the call carried no batch time (V1 or <= 0)
    std::atomic<uint32_t> generation{0};        // call order, compared wrap-safe
};
struct FlipConfigState {
    std::atomic<uint32_t> next{0};
    FlipConfigEntry ring[FLIP_CONFIG_RING];
};
inline FlipConfigState g_flip_config;
// QPC of the newest SetFlipConfig call that put two or more frames in a batch, that the driver answered with
// NVAPI_OK and whose feedback names no obstacle (no missing independent flip, no mirroring); 0 none. The ring
// above keeps every call with frames in its batch for the capture, a batch of one and a refused call included;
// this is what says flip metering is spacing generated frames (the telemetry worker's FG input source,
// pacing_telemetry.cpp, and FgFloorOptions, gpu_present_gate_d3d12.cpp). One relaxed store on the caller's thread
// per such call.
inline std::atomic<int64_t> g_flip_metering_accepted_qpc{0};

inline void FlipConfig_Record(int64_t qpc, uint32_t time_per_batch_us) noexcept
{
    const uint32_t generation = g_flip_config.next.fetch_add(1, std::memory_order_relaxed);
    FlipConfigEntry& entry = g_flip_config.ring[generation % FLIP_CONFIG_RING];
    uint32_t sequence = entry.sequence.load(std::memory_order_relaxed);
    if ((sequence & 1u) != 0) return; // another writer owns the slot: drop this call
    if (!entry.sequence.compare_exchange_strong(sequence, sequence + 1u, std::memory_order_acquire,
                                                std::memory_order_relaxed))
        return;
    entry.qpc.store(qpc, std::memory_order_relaxed);
    entry.time_per_batch_us.store(time_per_batch_us, std::memory_order_relaxed);
    entry.generation.store(generation, std::memory_order_relaxed);
    // Wrapping to 0 after 2^31 writes of one slot would read as never written;
    // that skips one slot for one lap and nothing else.
    entry.sequence.store(sequence + 2u, std::memory_order_release);
}

// The newest recorded call whose QPC is at or before at_qpc (the newest call
// when at_qpc <= 0); of calls with the same QPC, the later one. False when there
// is none or every candidate was being written: contention fails open, nothing
// is awaited.
inline bool FlipConfig_ReadAt(int64_t at_qpc, int64_t* qpc, uint32_t* time_per_batch_us) noexcept
{
    bool found = false;
    int64_t best_qpc = 0;
    uint32_t best_us = 0;
    uint32_t best_generation = 0;
    for (const FlipConfigEntry& entry : g_flip_config.ring) {
        const uint32_t before = entry.sequence.load(std::memory_order_acquire);
        if (before == 0 || (before & 1u) != 0) continue;
        const int64_t seen_qpc = entry.qpc.load(std::memory_order_relaxed);
        const uint32_t seen_us = entry.time_per_batch_us.load(std::memory_order_relaxed);
        const uint32_t seen_generation = entry.generation.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (entry.sequence.load(std::memory_order_relaxed) != before) continue;
        if (seen_qpc <= 0 || (at_qpc > 0 && seen_qpc > at_qpc)) continue;
        const bool later = !found || seen_qpc > best_qpc ||
                           (seen_qpc == best_qpc &&
                            static_cast<int32_t>(seen_generation - best_generation) > 0);
        if (later) {
            found = true;
            best_qpc = seen_qpc;
            best_us = seen_us;
            best_generation = seen_generation;
        }
    }
    if (!found) return false;
    *qpc = best_qpc;
    *time_per_batch_us = best_us;
    return true;
}

// The newest call; false when no call that enabled metering was seen.
inline bool FlipConfig_Read(int64_t* qpc, uint32_t* time_per_batch_us) noexcept
{
    return FlipConfig_ReadAt(0, qpc, time_per_batch_us);
}
