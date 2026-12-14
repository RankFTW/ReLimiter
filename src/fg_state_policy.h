#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

// Repeated options must not overwrite a later GetState status. A new
// configuration (including first publication after reset) may infer activity,
// but never proves presentation or supplies frame identity.
inline bool FrameGeneration_ConfiguredActivity(
    bool previous_active, bool configuration_changed,
    uint32_t mode, int generated_frames) noexcept {
    if (!configuration_changed) return previous_active;
    return (mode == 1 || mode == 2) && generated_frames > 0;
}

// ── Streamline's in-band statement (NvAPI_D3D_SetReflexSync, fgMultiplier) ──
// DLSS-G's own module states on every real frame the multiplier it tells the driver to use: 1 while nothing is
// generated, N with N-times generation; 0 means "the driver auto-detects" and states nothing, and so does a disable
// call. The fold keeps the newest stated value, how many calls in a row stated it (saturating) and the Streamline
// lifetime it belongs to in ONE 64-bit word, so a reader never combines two publications. A value is accepted once
// kFgStatementAgreement calls in a row stated it: one call cannot change the state (a one-frame value, as GetState
// shows in a game that creates the feature every frame).
struct FgStatementWord {
    uint32_t value = 0;    // the newest stated multiplier, 1 to kFgStatementMaxValue; 0 = none in this lifetime
    uint32_t run = 0;      // calls in a row that stated it, saturating at 255
    uint64_t lifetime = 0; // the Streamline lifetime generation, low 40 bits
};
inline constexpr uint32_t kFgStatementAgreement = 2;
inline constexpr uint32_t kFgStatementMaxValue = 15;
inline constexpr uint64_t kFgStatementLifetimeMask = (uint64_t{1} << 40) - 1;

inline uint64_t FgStatement_Pack(const FgStatementWord& word) noexcept {
    return (uint64_t{word.value} & 0xFFu) | ((uint64_t{std::min<uint32_t>(word.run, 255u)} & 0xFFu) << 8) |
        ((word.lifetime & kFgStatementLifetimeMask) << 16);
}
inline FgStatementWord FgStatement_Unpack(uint64_t raw) noexcept {
    FgStatementWord word;
    word.value = static_cast<uint32_t>(raw & 0xFFu);
    word.run = static_cast<uint32_t>((raw >> 8) & 0xFFu);
    word.lifetime = (raw >> 16) & kFgStatementLifetimeMask;
    return word;
}
// Whether one call states a multiplier at all.
inline bool FgStatement_States(uint32_t stated, bool disable) noexcept {
    return !disable && stated >= 1 && stated <= kFgStatementMaxValue;
}
// One call that states a multiplier, folded into the word (callers skip calls that state nothing). A call of another
// lifetime starts that lifetime's run.
inline uint64_t FgStatement_Fold(uint64_t raw, uint32_t stated, uint64_t lifetime) noexcept {
    FgStatementWord word = FgStatement_Unpack(raw);
    lifetime &= kFgStatementLifetimeMask;
    if (word.lifetime != lifetime || word.value != stated) {
        word.value = stated;
        word.run = 1;
        word.lifetime = lifetime;
    } else if (word.run < 255) {
        ++word.run;
    }
    return FgStatement_Pack(word);
}
// The accepted value after reading `raw` in `lifetime`: the word's value once its run reaches the agreement, otherwise
// the value accepted before in the same lifetime (0 = none).
inline uint32_t FgStatement_Accept(uint64_t raw, uint64_t lifetime, uint32_t previous_accepted,
    uint64_t previous_lifetime) noexcept {
    const FgStatementWord word = FgStatement_Unpack(raw);
    lifetime &= kFgStatementLifetimeMask;
    if (word.lifetime != lifetime || word.value == 0) return 0;
    if (word.run >= kFgStatementAgreement) return word.value;
    return (previous_lifetime & kFgStatementLifetimeMask) == lifetime ? previous_accepted : 0;
}

// Freshness-aware Reflex AI report evidence (feedback.h/.cpp). Distinguishes a
// completed current-epoch zero-AI report (FreshZero) from lost/expired/unowned
// telemetry (Unavailable) so missing driver reports cannot trap an AI-only
// session in FgOffCap and live AI evidence can feed the single FG authority.
enum class ReflexAiEvidence : uint8_t { Unavailable, FreshZero, Positive };

// ── One authority for frame generation's state ──
// The facts of each source, kept apart: Streamline's options (SetOptions: mode, configured generated frames), the
// legacy evidence (GetState vs NGX/deferred inference: presenting, actual multiplier), the in-band statement while it
// is fresh, live Reflex AI evidence (plus whether this lifetime has ever demonstrated working positive AI), and
// Dynamic MFG (DRS override or the passthrough setting). The resolver decides; consumers read only its result (the
// published globals in streamline_hooks.h).
struct FgFacts {
    bool mode_known = false;              // SetOptions was seen in this Streamline lifetime
    uint32_t mode = 0;                    // its DLSSGMode: 0 off, 1 on, 2 auto, 3 dynamic
    int configured_generated = 0;         // its numFramesToGenerate
    bool legacy_presenting = false;       // GetState or deferred-inference presenting
    bool legacy_getstate_confirmed = false; // true only when live GetState confirmed presenting (not NGX/deferred-only)
    int legacy_actual = 0;                // GetState's numFramesActuallyPresented
    bool statement_fresh = false;         // the accepted in-band statement is current
    uint32_t statement = 0;               // the accepted stated multiplier
    bool dmfg = false;                    // Dynamic MFG passthrough
    ReflexAiEvidence ai_evidence = ReflexAiEvidence::Unavailable; // live Reflex AI report state
    bool ai_seen_in_lifetime = false;     // true once Positive AI was observed in this lifetime
};
struct FgEffective {
    bool presenting = false;          // generated frames are presented
    int actual = 0;                   // the multiplier (output frames per real frame) when known, else 0
    int generated = 0;                // generated frames per real frame (the route and the present order key on it)
    bool statement_authority = false; // the in-band statement decided
};
// Priority order:
// 1. Explicit Streamline Off always wins.
// 2. Fresh in-band statement decides unless Dynamic MFG or Streamline Dynamic stands aside.
// 3. Live Positive Reflex AI confirms active presentation dynamically (without latching
//    legacy_presenting), preserving configured (e.g. 4x) and DRS-forced multipliers,
//    FG input route eligibility, and OSD readout.
// 4. Once this lifetime has demonstrated working positive AI reporting,
//    suspend inferred (NGX/deferred-only) presenting states across both
//    FreshZero (pause -> Off) and Unavailable/missing AI (expired telemetry ->
//    Unknown), so stale NGX creation never resurrects 4x without positive AI,
//    while preserving confirmed non-presenting GetState 1x (legacy_presenting
//    already false, legacy_actual == 1) and live GetState presenting.
// 5. Legacy fallback (GetState, NGX/deferred inference for games without AI, or Vulkan).
inline FgEffective FrameGeneration_ResolveState(const FgFacts& facts) noexcept {
    FgEffective effective;
    const int configured = std::clamp(facts.configured_generated, 0, 5);
    if (facts.mode_known && facts.mode == 0) {
        effective.generated = configured;
        return effective;
    }
    const bool stand_aside = facts.dmfg || (facts.mode_known && facts.mode == 3);
    if (facts.statement_fresh && facts.statement >= 1 && !stand_aside) {
        effective.statement_authority = true;
        if (facts.statement >= 2) {
            const int multiplier = static_cast<int>(std::min<uint32_t>(facts.statement, 6u));
            effective.presenting = true;
            effective.actual = multiplier;
            effective.generated = multiplier - 1;
        } else {
            effective.actual = 1; // Streamline states that nothing is generated
        }
        return effective;
    }
    if (facts.ai_evidence == ReflexAiEvidence::Positive) {
        effective.presenting = true;
        effective.actual = facts.legacy_actual >= 2 ? std::clamp(facts.legacy_actual, 0, 6) : 0;
        effective.generated = configured;
        return effective;
    }
    if (facts.ai_seen_in_lifetime && facts.legacy_presenting && !facts.legacy_getstate_confirmed) {
        effective.presenting = false;
        effective.actual = 0;
        effective.generated = configured;
        return effective;
    }
    effective.presenting = facts.legacy_presenting;
    effective.actual = std::clamp(facts.legacy_actual, 0, 6);
    effective.generated = configured;
    return effective;
}

// The most generated frames per real frame the FG input route takes: 5, frame generation up to 6x (the state above
// never resolves more). The route's rules for more than one generated frame were measured at 3x and 4x (N.165)
// and apply unchanged to 5x and 6x.
constexpr int kFgRouteMostGenerated = 5;

// Why the FG input route cannot take frames. Auto (2) and an unobserved mode
// are accepted; the route keys each input to a multiplier of 2x to 6x.
enum class FgRouteRejection : uint8_t { None, Dmfg, Off, Dynamic, NotPresenting, UnsupportedMultiplier };

inline FgRouteRejection FrameGeneration_RouteRejection(bool dmfg, bool mode_known, uint32_t mode,
    bool presenting, int generated) noexcept {
    if (dmfg) return FgRouteRejection::Dmfg;
    if (mode_known && mode == 0) return FgRouteRejection::Off;
    if (mode == 3) return FgRouteRejection::Dynamic;
    if (!presenting) return FgRouteRejection::NotPresenting;
    if (generated < 1 || generated > kFgRouteMostGenerated) return FgRouteRejection::UnsupportedMultiplier;
    return FgRouteRejection::None;
}

inline const char* FgRouteRejection_Text(FgRouteRejection reason) noexcept {
    switch (reason) {
        case FgRouteRejection::None: return "eligible";
        case FgRouteRejection::Dmfg: return "dmfg_passthrough";
        case FgRouteRejection::Off: return "mode_off";
        case FgRouteRejection::Dynamic: return "mode_dynamic";
        case FgRouteRejection::NotPresenting: return "fg_not_presenting";
        case FgRouteRejection::UnsupportedMultiplier: return "unsupported_multiplier";
    }
    return "unknown";
}

// Current-lifetime evidence for the FG-Off FPS cap. Broad runtime capability
// (a loaded DLL or discovered plugin) is not enough on its own: a Reflex-only
// session that never configures or presents FG stays Unknown and preserves
// ordinary pacing.
enum class FgOffCapState : uint8_t { Unknown, Off, Presenting };

inline FgOffCapState FrameGeneration_ResolveOffCapState(
    int fg_divisor_raw,
    bool mode_known,
    uint32_t mode,
    bool statement_authority,
    int actual_multiplier,
    bool ever_presenting_in_lifetime,
    ReflexAiEvidence ai_evidence = ReflexAiEvidence::Unavailable) noexcept {
    if (fg_divisor_raw > 1) return FgOffCapState::Presenting;
    if (mode_known && mode == 0) return FgOffCapState::Off;
    // Statement authority covers 1x..6x; only actual_multiplier == 1 confirms
    // Off (a newly accepted >=2x statement must never yield Off).
    if (statement_authority && actual_multiplier != 1) return FgOffCapState::Unknown;
    const bool confirmed_one_x = actual_multiplier == 1;
    if (mode_known && confirmed_one_x) return FgOffCapState::Off;
    if (ever_presenting_in_lifetime &&
        (confirmed_one_x || ai_evidence == ReflexAiEvidence::FreshZero)) {
        return FgOffCapState::Off;
    }
    return FgOffCapState::Unknown;
}

inline bool FrameGeneration_ShouldApplyOffCap(int fg_off_cap, FgOffCapState state) noexcept {
    return fg_off_cap > 0 && state == FgOffCapState::Off;
}

// Pre-poll Reflex latency reports before routing whenever FG runtime capability
// is present or the current lifetime already observed FG presentation and the
// divisor is currently 1x (or on fixed refresh with capability). Preserves the
// one-poll-per-frame invariant while letting an AI-only FG-Off cap observe
// resuming positive AI reports and exit Idle.
inline bool FrameGeneration_ShouldPrePollReflex(
    bool fg_loaded,
    bool ever_presenting_in_lifetime,
    int fg_divisor_raw,
    bool vrr) noexcept {
    if (fg_loaded) return fg_divisor_raw == 1 || !vrr;
    return ever_presenting_in_lifetime && fg_divisor_raw == 1;
}

// Enforces the one-poll-per-frame invariant across all branches of one
// scheduler invocation (pre-poll, Fixed/VRR polls, and fallback passthrough).
struct ReflexPollGuard {
    bool polled = false;

    template <typename Fn>
    bool PollOnce(Fn&& poll_fn) noexcept {
        if (polled) return false;
        polled = true;
        poll_fn();
        return true;
    }
};

// Odd/even lifetime generation predicate: even non-zero generations denote a
// stable active lifetime; odd generations denote teardown in progress.
inline bool FgLifetime_IsActive(uint64_t generation) noexcept {
    return generation != 0 && (generation & 1u) == 0;
}

// Single-word atomic snapshot of all committed non-AI FgFacts fields plus the
// low 40 bits of the active lifetime generation (18 + 40 = 58 bits). Published
// LAST inside PublishLocked so lock-free readers never observe half-written
// effective globals or torn configuration fields while a writer is active.
inline uint64_t FgCommittedFacts_Pack(const FgFacts& facts, uint64_t lifetime) noexcept {
    const uint64_t mode = static_cast<uint64_t>(std::min<uint32_t>(facts.mode, 3u));
    const uint64_t configured = static_cast<uint64_t>(std::clamp(facts.configured_generated, 0, 5));
    const uint64_t actual = static_cast<uint64_t>(std::clamp(facts.legacy_actual, 0, 6));
    const uint64_t statement = static_cast<uint64_t>(std::min<uint32_t>(facts.statement, 15u));
    return (facts.mode_known ? 1ull : 0ull) |
        (mode << 1) |
        (configured << 3) |
        ((facts.legacy_presenting ? 1ull : 0ull) << 6) |
        ((facts.legacy_getstate_confirmed ? 1ull : 0ull) << 7) |
        (actual << 8) |
        ((facts.statement_fresh ? 1ull : 0ull) << 11) |
        (statement << 12) |
        ((facts.dmfg ? 1ull : 0ull) << 16) |
        ((facts.ai_seen_in_lifetime ? 1ull : 0ull) << 17) |
        ((lifetime & kFgStatementLifetimeMask) << 18);
}

inline bool FgCommittedFacts_Unpack(
    uint64_t word,
    uint64_t expected_lifetime,
    FgFacts* out_facts) noexcept {
    if (!out_facts) return false;
    *out_facts = FgFacts{};
    if (!FgLifetime_IsActive(expected_lifetime)) return false;
    const uint64_t stored_lifetime = (word >> 18) & kFgStatementLifetimeMask;
    if (stored_lifetime != (expected_lifetime & kFgStatementLifetimeMask)) return false;
    out_facts->mode_known = (word & 1ull) != 0;
    out_facts->mode = static_cast<uint32_t>((word >> 1) & 3ull);
    out_facts->configured_generated = static_cast<int>(std::min<uint64_t>((word >> 3) & 7ull, 5ull));
    out_facts->legacy_presenting = ((word >> 6) & 1ull) != 0;
    out_facts->legacy_getstate_confirmed = ((word >> 7) & 1ull) != 0;
    out_facts->legacy_actual = static_cast<int>(std::min<uint64_t>((word >> 8) & 7ull, 6ull));
    out_facts->statement_fresh = ((word >> 11) & 1ull) != 0;
    out_facts->statement = static_cast<uint32_t>((word >> 12) & 15ull);
    out_facts->dmfg = ((word >> 16) & 1ull) != 0;
    out_facts->ai_seen_in_lifetime = ((word >> 17) & 1ull) != 0;
    return true;
}

// Lock-free monotonic lifetime-generation latch. Callers sample
// `current_generation` BEFORE reading FG evidence; committing
// `sampled_generation` rejects odd (in-progress teardown) generations and
// advances `latched_generation` up to `sampled_generation` only while
// `current_generation` matches. Because teardown transitions even G -> odd G+1
// (clear payload) -> even G+2, a paused reader from G or G+1 can never match G+2.
inline bool FgLifetimeLatch_Mark(
    std::atomic<uint64_t>* latched_generation,
    const std::atomic<uint64_t>& current_generation,
    uint64_t sampled_generation) noexcept {
    if (!latched_generation || !FgLifetime_IsActive(sampled_generation)) return false;
    if (current_generation.load(std::memory_order_acquire) != sampled_generation) return false;
    uint64_t prev = latched_generation->load(std::memory_order_acquire);
    while (prev < sampled_generation) {
        if (current_generation.load(std::memory_order_acquire) != sampled_generation) return false;
        if (latched_generation->compare_exchange_weak(
                prev, sampled_generation, std::memory_order_acq_rel, std::memory_order_acquire)) {
            return current_generation.load(std::memory_order_acquire) == sampled_generation;
        }
    }
    return prev == sampled_generation &&
        current_generation.load(std::memory_order_acquire) == sampled_generation;
}

inline bool FgLifetimeLatch_IsSet(
    const std::atomic<uint64_t>& latched_generation,
    const std::atomic<uint64_t>& current_generation) noexcept {
    const uint64_t current = current_generation.load(std::memory_order_acquire);
    return FgLifetime_IsActive(current) &&
        latched_generation.load(std::memory_order_acquire) == current;
}

// Single-timestamp generation-gated publication (used by NGX CreateFeature(11)
// under its cold lifecycle lock so an in-flight creation returning after
// teardown cannot repopulate the new lifetime). Readers only load `timestamp`.
struct FgGenerationTimestamp {
    std::atomic<uint64_t> generation{1};
    std::atomic<int64_t> timestamp{0};

    uint64_t BeginObservation() const noexcept {
        return generation.load(std::memory_order_acquire);
    }
    bool TryPublishLocked(uint64_t sampled_generation, int64_t qpc_now) noexcept {
        if (sampled_generation == 0 ||
            generation.load(std::memory_order_relaxed) != sampled_generation) {
            return false;
        }
        timestamp.store(qpc_now > 0 ? qpc_now : 1, std::memory_order_release);
        return true;
    }
    void ClearLocked() noexcept {
        generation.fetch_add(1, std::memory_order_acq_rel);
        timestamp.store(0, std::memory_order_release);
    }
    int64_t CurrentTimestamp() const noexcept {
        return timestamp.load(std::memory_order_acquire);
    }
    bool IsPublished() const noexcept {
        return CurrentTimestamp() > 0;
    }
};

// Compatibility-mode deferred inference re-arming predicate: when an earlier
// 3-second confirmation window expired without NGX FG creation, a later valid
// NGX CreateFeature(11) for the same configured viewport re-arms the deferred
// confirmation window on Present (never setting immediate presentation).
// Live Reflex AI frame time alone MUST NOT re-arm sticky legacy presentation,
// because FrameGeneration_SelectDivisor already responds dynamically to live
// positive/zero AI reports without locking pauses at 2x.
inline bool FrameGeneration_ShouldRearmCompatInference(
    bool compat_mode,
    bool awaiting_evidence,
    bool inference_pending,
    bool legacy_presenting,
    bool mode_known,
    uint32_t mode,
    int configured_generated,
    uint64_t awaiting_viewport,
    uint64_t configured_viewport,
    bool ngx_fg_created) noexcept {
    return compat_mode &&
        awaiting_evidence &&
        !inference_pending &&
        !legacy_presenting &&
        (!mode_known || mode != 0) &&
        configured_generated > 0 &&
        awaiting_viewport != 0 &&
        awaiting_viewport == configured_viewport &&
        ngx_fg_created;
}

inline const char* FgOffCapState_Text(FgOffCapState state) noexcept {
    switch (state) {
        case FgOffCapState::Unknown: return "unknown";
        case FgOffCapState::Off: return "off";
        case FgOffCapState::Presenting: return "presenting";
    }
    return "unknown";
}
