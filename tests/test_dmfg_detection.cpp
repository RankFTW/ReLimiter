/**
 * Tests for the platform-independent parts of current DMFG detection and
 * frame-generation divisor source selection. Hook state acquisition and
 * runtime transitions still require live validation.
 */

#include <cstdint>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

#include "fg_divisor_policy.h"
#include "fg_state_policy.h"

static bool run_fg_state_tests() {
    for (uint32_t mode = 0; mode <= 3; ++mode) {
        for (int frames = 0; frames <= 5; ++frames) {
            for (bool previous : {false, true}) {
                if (FrameGeneration_ConfiguredActivity(previous, false, mode, frames) != previous)
                    return false; // unchanged SetOptions preserves later GetState status
                if (FrameGeneration_ConfiguredActivity(previous, true, mode, frames) !=
                    ((mode == 1 || mode == 2) && frames > 0)) return false;
            }
        }
    }
    // Off -> On with the same multiplier, first report after lifetime reset,
    // and compatibility configuration all use this same transition policy.
    bool active = FrameGeneration_ConfiguredActivity(true, true, 0, 1);
    if (active) return false;
    active = FrameGeneration_ConfiguredActivity(active, true, 1, 1);
    if (!active) return false;
    return true;
}

// Streamline's in-band statement and the one authority for frame generation's state (fg_state_policy.h,
// fg_divisor_policy.h).
static bool run_fg_authority_tests() {
    bool ok = true;
    const auto fail = [&ok](const char* what) { std::printf("FAIL: %s\n", what); ok = false; };

    // Fold and acceptance: one differing call changes nothing, two agreeing calls do, a call of another lifetime is
    // not accepted, and a call that states nothing (0, a disable call, an out-of-range value) is not folded.
    const uint64_t life = 7;
    uint64_t word = 0;
    uint32_t accepted = 0;
    const auto call = [&](uint32_t stated) {
        word = FgStatement_Fold(word, stated, life);
        accepted = FgStatement_Accept(word, life, accepted, life);
    };
    call(3);
    if (accepted != 0) fail("one call accepted a statement");
    call(3);
    if (accepted != 3) fail("two agreeing calls were not accepted");
    call(1);
    if (accepted != 3) fail("one differing call changed the accepted statement");
    call(3);
    call(3);
    call(1);
    call(1);
    if (accepted != 1) fail("two agreeing calls of a new value were not accepted");
    if (FgStatement_States(0, false) || FgStatement_States(2, true) || FgStatement_States(16, false) ||
        !FgStatement_States(4, false)) fail("which calls state a multiplier");
    if (FgStatement_Accept(word, life + 1, 1, life) != 0) fail("a statement of an older lifetime was accepted");
    for (int i = 0; i < 300; ++i) word = FgStatement_Fold(word, 2, life);
    const FgStatementWord unpacked = FgStatement_Unpack(word);
    if (unpacked.value != 2 || unpacked.run != 255 || unpacked.lifetime != life) fail("the run did not saturate");

    // No statement: the legacy evidence decides as before.
    FgFacts legacy;
    legacy.mode_known = true;
    legacy.mode = 1;
    legacy.configured_generated = 1;
    legacy.legacy_presenting = true;
    legacy.legacy_actual = 2;
    FgEffective e = FrameGeneration_ResolveState(legacy);
    if (!e.presenting || e.actual != 2 || e.generated != 1 || e.statement_authority) fail("legacy evidence");
    // Fatekeeper: SetOptions never seen, Streamline states 3x: presenting, 2 generated, the route takes it, divisor 3.
    FgFacts unknown;
    unknown.statement_fresh = true;
    unknown.statement = 3;
    e = FrameGeneration_ResolveState(unknown);
    if (!e.presenting || e.actual != 3 || e.generated != 2 || !e.statement_authority) fail("unobserved mode, 3x");
    if (FrameGeneration_RouteRejection(false, false, 0, e.presenting, e.generated) != FgRouteRejection::None)
        fail("the route refused an unobserved mode at 3x");
    if (FrameGeneration_SelectDivisor(false, e.presenting, e.generated, e.actual, false, 0, false, 0, 3200.0, true,
            e.actual) != 3) fail("divisor of a 3x statement");
    // Auto with a fresh statement: the route takes it.
    FgFacts automatic = unknown;
    automatic.mode_known = true;
    automatic.mode = 2;
    e = FrameGeneration_ResolveState(automatic);
    if (!e.presenting || FrameGeneration_RouteRejection(false, true, 2, e.presenting, e.generated) != FgRouteRejection::None)
        fail("Auto with a fresh statement");
    // Explicit Off wins over a fresh statement.
    FgFacts off = unknown;
    off.mode_known = true;
    off.mode = 0;
    e = FrameGeneration_ResolveState(off);
    if (e.presenting || e.statement_authority) fail("explicit Off against a statement");
    // A statement of 1: nothing is generated, divisor 1 despite legacy presenting and Reflex AI evidence.
    FgFacts one = legacy;
    one.statement_fresh = true;
    one.statement = 1;
    e = FrameGeneration_ResolveState(one);
    if (e.presenting || e.actual != 1 || e.generated != 0 || !e.statement_authority) fail("a 1x statement");
    if (FrameGeneration_SelectDivisor(false, e.presenting, e.generated, e.actual, false, 0, true, 1, 3200.0, true,
            e.actual) != 1) fail("divisor of a 1x statement with AI evidence");
    // A stale statement decides nothing: the legacy evidence, or off without any.
    FgFacts stale = legacy;
    stale.statement = 3;
    e = FrameGeneration_ResolveState(stale);
    if (e.statement_authority || e.actual != 2) fail("a stale statement decided");
    FgFacts stale_alone;
    stale_alone.statement = 3;
    e = FrameGeneration_ResolveState(stale_alone);
    if (e.presenting || e.statement_authority) fail("a stale statement kept presenting without evidence");
    // Dynamic MFG and Streamline's dynamic mode stand aside.
    FgFacts dmfg = unknown;
    dmfg.dmfg = true;
    if (FrameGeneration_ResolveState(dmfg).statement_authority) fail("Dynamic MFG took the statement");
    FgFacts dynamic = unknown;
    dynamic.mode_known = true;
    dynamic.mode = 3;
    dynamic.legacy_presenting = true;
    dynamic.configured_generated = 1;
    e = FrameGeneration_ResolveState(dynamic);
    if (e.statement_authority || !e.presenting || e.actual != 0 || e.generated != 1)
        fail("Dynamic mode changed the inferred state or took a static multiplier");
    if (FrameGeneration_SelectDivisor(false, e.presenting, e.generated, e.actual, false, 0, true, 3, 0.0,
            e.statement_authority, e.actual) != 2) fail("Dynamic render cap with one configured generated frame");
    // A higher DRS override still wins while the statement says generation runs.
    if (FrameGeneration_SelectDivisor(false, true, 1, 2, true, 3, true, 1, 0.0, true, 2) != 4)
        fail("a higher DRS override under a 2x statement");

    // Live Reflex AI in the single FG authority:
    // - Positive AI dynamically confirms presentation for configured 4x and DRS 4x + route eligibility.
    {
        FgFacts ai_cfg4;
        ai_cfg4.mode_known = true;
        ai_cfg4.mode = 1;
        ai_cfg4.configured_generated = 3;
        ai_cfg4.ai_evidence = ReflexAiEvidence::Positive;
        ai_cfg4.ai_seen_in_lifetime = true;
        e = FrameGeneration_ResolveState(ai_cfg4);
        if (!e.presenting || e.generated != 3 || e.actual != 0 || e.statement_authority ||
            FrameGeneration_RouteRejection(false, true, 1, e.presenting, e.generated) != FgRouteRejection::None ||
            FrameGeneration_SelectDivisor(false, e.presenting, e.generated, e.actual, false, 0, true, 1, 3000.0) != 4)
            fail("live positive AI configured 4x and route eligibility");

        FgFacts ai_drs4;
        ai_drs4.mode_known = true;
        ai_drs4.mode = 1;
        ai_drs4.configured_generated = 1;
        ai_drs4.ai_evidence = ReflexAiEvidence::Positive;
        ai_drs4.ai_seen_in_lifetime = true;
        e = FrameGeneration_ResolveState(ai_drs4);
        if (!e.presenting || e.generated != 1 ||
            FrameGeneration_RouteRejection(false, true, 1, e.presenting, e.generated) != FgRouteRejection::None ||
            FrameGeneration_SelectDivisor(false, e.presenting, e.generated, e.actual, true, 3, true, 1, 3000.0) != 4)
            fail("live positive AI DRS-forced 4x and route eligibility");

        // Explicit Off and fresh 1x statement still outrank live Positive AI.
        FgFacts ai_explicit_off = ai_cfg4;
        ai_explicit_off.mode = 0;
        if (FrameGeneration_ResolveState(ai_explicit_off).presenting)
            fail("explicit Off must outrank live Positive AI");

        FgFacts ai_stmt_one = ai_cfg4;
        ai_stmt_one.statement_fresh = true;
        ai_stmt_one.statement = 1;
        e = FrameGeneration_ResolveState(ai_stmt_one);
        if (e.presenting || !e.statement_authority || e.actual != 1)
            fail("fresh 1x statement must outrank live Positive AI");

        // FreshZero suspends NGX/deferred-only legacy_presenting once AI has been seen in this lifetime,
        // while preserving live GetState confirmation and NGX fallback when AI was never seen.
        FgFacts ngx_pause;
        ngx_pause.mode_known = true;
        ngx_pause.mode = 1;
        ngx_pause.configured_generated = 1;
        ngx_pause.legacy_presenting = true;
        ngx_pause.legacy_getstate_confirmed = false;
        ngx_pause.ai_evidence = ReflexAiEvidence::FreshZero;
        ngx_pause.ai_seen_in_lifetime = true;
        if (FrameGeneration_ResolveState(ngx_pause).presenting)
            fail("FreshZero AI must suspend NGX-only legacy_presenting after prior positive AI");

        // Missing AI (Unavailable) also keeps NGX-only legacy_presenting suspended once
        // positive AI has been seen in this lifetime (never resurrects 4x without positive AI).
        FgFacts ngx_missing = ngx_pause;
        ngx_missing.ai_evidence = ReflexAiEvidence::Unavailable;
        if (FrameGeneration_ResolveState(ngx_missing).presenting)
            fail("Unavailable AI must keep NGX-only legacy_presenting suspended after prior positive AI");

        // Live GetState confirmation still survives both FreshZero and Unavailable AI.
        FgFacts getstate_active = ngx_pause;
        getstate_active.legacy_getstate_confirmed = true;
        getstate_active.legacy_actual = 2;
        if (!FrameGeneration_ResolveState(getstate_active).presenting)
            fail("live GetState confirmation must not be suspended by FreshZero");
        FgFacts getstate_missing = getstate_active;
        getstate_missing.ai_evidence = ReflexAiEvidence::Unavailable;
        if (!FrameGeneration_ResolveState(getstate_missing).presenting)
            fail("live GetState confirmation must not be suspended by Unavailable AI");

        FgFacts ngx_no_ai = ngx_pause;
        ngx_no_ai.ai_seen_in_lifetime = false;
        if (!FrameGeneration_ResolveState(ngx_no_ai).presenting)
            fail("NGX fallback must stay active for games that never report positive AI");
        FgFacts ngx_no_ai_missing = ngx_no_ai;
        ngx_no_ai_missing.ai_evidence = ReflexAiEvidence::Unavailable;
        if (!FrameGeneration_ResolveState(ngx_no_ai_missing).presenting)
            fail("NGX fallback must stay active with Unavailable AI when positive AI was never seen");

        // Missing AI (Unavailable) without legacy_presenting resolves not presenting,
        // while preserving confirmed non-presenting GetState 1x (legacy_actual == 1).
        FgFacts ai_missing = ai_cfg4;
        ai_missing.ai_evidence = ReflexAiEvidence::Unavailable;
        if (FrameGeneration_ResolveState(ai_missing).presenting)
            fail("missing AI without legacy_presenting must not present");

        FgFacts getstate_one = ai_missing;
        getstate_one.legacy_presenting = false;
        getstate_one.legacy_getstate_confirmed = false;
        getstate_one.legacy_actual = 1;
        e = FrameGeneration_ResolveState(getstate_one);
        if (e.presenting || e.actual != 1 || e.generated != 3 ||
            FrameGeneration_ResolveOffCapState(1, getstate_one.mode_known, getstate_one.mode,
                e.statement_authority, e.actual, true, ReflexAiEvidence::Unavailable) != FgOffCapState::Off)
            fail("confirmed non-presenting GetState 1x must be preserved after AI expiry");

        // Single-word FgCommittedFacts_Pack / FgCommittedFacts_Unpack boundary round-trip.
        const uint64_t high_even_life = (uint64_t{1} << 40) - 2ull;
        FgFacts max_facts;
        max_facts.mode_known = true;
        max_facts.mode = 3;
        max_facts.configured_generated = 5;
        max_facts.legacy_presenting = true;
        max_facts.legacy_getstate_confirmed = true;
        max_facts.legacy_actual = 6;
        max_facts.statement_fresh = true;
        max_facts.statement = 15;
        max_facts.dmfg = true;
        const uint64_t packed = FgCommittedFacts_Pack(max_facts, high_even_life);
        max_facts.ai_evidence = ReflexAiEvidence::Positive;
        max_facts.ai_seen_in_lifetime = true;
        if (FgCommittedFacts_Pack(max_facts, high_even_life) != packed)
            fail("committed facts must exclude live Reflex AI and producer history");
        FgFacts unpacked{};
        if (!FgCommittedFacts_Unpack(packed, high_even_life, &unpacked) ||
            !unpacked.mode_known || unpacked.mode != 3 || unpacked.configured_generated != 5 ||
            !unpacked.legacy_presenting || !unpacked.legacy_getstate_confirmed ||
            unpacked.legacy_actual != 6 || !unpacked.statement_fresh || unpacked.statement != 15 ||
            !unpacked.dmfg || unpacked.ai_seen_in_lifetime ||
            unpacked.ai_evidence != ReflexAiEvidence::Unavailable)
            fail("FgCommittedFacts_Pack/Unpack boundary round-trip");
        // Mismatched, zero, or odd lifetimes must fail unpack and yield empty facts.
        if (FgCommittedFacts_Unpack(packed, high_even_life + 2, &unpacked) || unpacked.mode_known ||
            FgCommittedFacts_Unpack(packed, high_even_life + 1, &unpacked) || unpacked.mode_known ||
            FgCommittedFacts_Unpack(packed, 0, &unpacked) || unpacked.mode_known ||
            FgCommittedFacts_Unpack(0, 2, &unpacked) || unpacked.mode_known)
            fail("FgCommittedFacts_Unpack must reject mismatched/odd/zero lifetimes");
    }

    // The route predicate, in its order.
    if (FrameGeneration_RouteRejection(true, true, 0, false, 0) != FgRouteRejection::Dmfg ||
        FrameGeneration_RouteRejection(false, true, 0, true, 1) != FgRouteRejection::Off ||
        FrameGeneration_RouteRejection(false, true, 3, true, 1) != FgRouteRejection::Dynamic ||
        FrameGeneration_RouteRejection(false, true, 1, false, 1) != FgRouteRejection::NotPresenting ||
        FrameGeneration_RouteRejection(false, true, 1, true, 6) != FgRouteRejection::UnsupportedMultiplier ||
        FrameGeneration_RouteRejection(false, false, 0, true, 0) != FgRouteRejection::UnsupportedMultiplier ||
        FrameGeneration_RouteRejection(false, true, 1, true, 1) != FgRouteRejection::None ||
        FrameGeneration_RouteRejection(false, true, 2, true, 3) != FgRouteRejection::None ||
        FrameGeneration_RouteRejection(false, true, 1, true, 5) != FgRouteRejection::None)
        fail("the route predicate");
    return ok;
}

static bool run_fg_off_cap_state_tests() {
    bool ok = true;
    const auto fail = [&ok](const char* what) { std::printf("FAIL: %s\n", what); ok = false; };

    // Unknown / Reflex-only: no SetOptions, never presented, divisor 1 -> Unknown, cap must NOT apply.
    {
        const FgOffCapState s = FrameGeneration_ResolveOffCapState(1, false, 0, false, 0, false);
        if (s != FgOffCapState::Unknown || FrameGeneration_ShouldApplyOffCap(60, s))
            fail("Reflex-only / unknown state should not apply FG-Off cap");
    }
    // Without SetOptions and without ever presenting, even stale/stray 1x fields stay Unknown.
    {
        const FgOffCapState s = FrameGeneration_ResolveOffCapState(1, false, 0, true, 1, false);
        if (s != FgOffCapState::Unknown || FrameGeneration_ShouldApplyOffCap(60, s))
            fail("unconfigured session with no presentation must stay Unknown");
    }
    // Explicit SetOptions(mode=0) before any On (e.g. startup menus) -> Off, cap applies immediately.
    {
        const FgOffCapState s = FrameGeneration_ResolveOffCapState(1, true, 0, false, 0, false);
        if (s != FgOffCapState::Off || !FrameGeneration_ShouldApplyOffCap(60, s))
            fail("explicit SetOptions(mode=0) should apply FG-Off cap");
    }
    // SetOptions(mode=1/2/3) while initializing (actual==0, !statement_authority, !ever_presenting) -> Unknown.
    for (uint32_t mode : {1u, 2u, 3u}) {
        const FgOffCapState s = FrameGeneration_ResolveOffCapState(1, true, mode, false, 0, false);
        if (s != FgOffCapState::Unknown || FrameGeneration_ShouldApplyOffCap(60, s))
            fail("initializing FG mode must stay Unknown and not cap prematurely");
    }
    // SetOptions(mode=1) with GetState actual==1 (non-FG menu while FG enabled in settings) -> Off, cap applies.
    {
        const FgOffCapState s = FrameGeneration_ResolveOffCapState(1, true, 1, false, 1, false);
        if (s != FgOffCapState::Off || !FrameGeneration_ShouldApplyOffCap(60, s))
            fail("SetOptions(mode=1) with actual==1 should apply FG-Off cap");
    }
    // SetOptions(mode=1) with fresh in-band 1x statement -> Off, cap applies.
    {
        const FgOffCapState s = FrameGeneration_ResolveOffCapState(1, true, 1, true, 1, false);
        if (s != FgOffCapState::Off || !FrameGeneration_ShouldApplyOffCap(60, s))
            fail("SetOptions(mode=1) with fresh statement_authority 1x should apply FG-Off cap");
    }
    // Fresh >=2x (or 0) statement_authority must NEVER resolve Off even if paired with stale raw=1.
    {
        if (FrameGeneration_ResolveOffCapState(1, true, 1, true, 2, false) != FgOffCapState::Unknown ||
            FrameGeneration_ResolveOffCapState(1, true, 1, true, 2, true, ReflexAiEvidence::FreshZero) != FgOffCapState::Unknown ||
            FrameGeneration_ResolveOffCapState(1, true, 1, true, 0, true, ReflexAiEvidence::FreshZero) != FgOffCapState::Unknown)
            fail("non-1x statement_authority must never resolve Off");
    }
    // Active generation (divisor 2..6) -> Presenting, cap must NOT apply even if ever_presenting or mode==0.
    for (int divisor = 2; divisor <= 6; ++divisor) {
        for (bool mode_known : {false, true}) {
            for (bool ever : {false, true}) {
                const FgOffCapState s = FrameGeneration_ResolveOffCapState(divisor, mode_known, 0, true, 1, ever);
                if (s != FgOffCapState::Presenting || FrameGeneration_ShouldApplyOffCap(60, s))
                    fail("active FG divisor > 1 must resolve to Presenting without FG-Off cap");
            }
        }
    }
    // Transition 2x -> 1x -> 2x with Streamline mode_known=true (mode=1) and ever_presenting=true:
    // - Streamline 1x confirmation (statement_authority or actual==1) or completed zero-AI -> Off.
    // - Missing AI evidence without Streamline 1x confirmation (Case C: 257 report gaps) -> Unknown.
    {
        const FgOffCapState s1 = FrameGeneration_ResolveOffCapState(2, true, 1, false, 2, true);
        const FgOffCapState s_missing = FrameGeneration_ResolveOffCapState(
            1, true, 1, false, 0, true, ReflexAiEvidence::Unavailable);
        const FgOffCapState s_zero = FrameGeneration_ResolveOffCapState(
            1, true, 1, false, 0, true, ReflexAiEvidence::FreshZero);
        const FgOffCapState s_stmt = FrameGeneration_ResolveOffCapState(
            1, true, 1, true, 1, true, ReflexAiEvidence::Unavailable);
        const FgOffCapState s_getstate = FrameGeneration_ResolveOffCapState(
            1, true, 1, false, 1, true, ReflexAiEvidence::Unavailable);
        const FgOffCapState s3 = FrameGeneration_ResolveOffCapState(2, true, 1, false, 2, true);
        if (s1 != FgOffCapState::Presenting || FrameGeneration_ShouldApplyOffCap(60, s1) ||
            s_missing != FgOffCapState::Unknown || FrameGeneration_ShouldApplyOffCap(60, s_missing) ||
            s_zero != FgOffCapState::Off || !FrameGeneration_ShouldApplyOffCap(60, s_zero) ||
            s_stmt != FgOffCapState::Off || !FrameGeneration_ShouldApplyOffCap(60, s_stmt) ||
            s_getstate != FgOffCapState::Off || !FrameGeneration_ShouldApplyOffCap(60, s_getstate) ||
            s3 != FgOffCapState::Presenting || FrameGeneration_ShouldApplyOffCap(60, s3))
            fail("Streamline mode_known=true 2x -> missing/zero/1x -> 2x transition");
    }
    // Transition 2x -> 1x -> 2x without Streamline (mode_known=false, ever_presenting=true):
    // Fresh zero AI report confirms Off; lost/unavailable AI report stays Unknown so
    // missing telemetry cannot trap the session at the FG-Off cap.
    {
        const FgOffCapState s1 = FrameGeneration_ResolveOffCapState(
            2, false, 0, false, 0, true, ReflexAiEvidence::Positive);
        const FgOffCapState s_lost = FrameGeneration_ResolveOffCapState(
            1, false, 0, false, 0, true, ReflexAiEvidence::Unavailable);
        const FgOffCapState s_zero = FrameGeneration_ResolveOffCapState(
            1, false, 0, false, 0, true, ReflexAiEvidence::FreshZero);
        const FgOffCapState s3 = FrameGeneration_ResolveOffCapState(
            2, false, 0, false, 0, true, ReflexAiEvidence::Positive);
        if (s1 != FgOffCapState::Presenting || FrameGeneration_ShouldApplyOffCap(60, s1) ||
            s_lost != FgOffCapState::Unknown || FrameGeneration_ShouldApplyOffCap(60, s_lost) ||
            s_zero != FgOffCapState::Off || !FrameGeneration_ShouldApplyOffCap(60, s_zero) ||
            s3 != FgOffCapState::Presenting || FrameGeneration_ShouldApplyOffCap(60, s3))
            fail("non-Streamline 2x -> lost/zero -> 2x transition");
    }
    // Reflex-only game with fresh zero AI report (never presented, no SetOptions) stays Unknown.
    {
        const FgOffCapState s = FrameGeneration_ResolveOffCapState(
            1, false, 0, false, 0, false, ReflexAiEvidence::FreshZero);
        if (s != FgOffCapState::Unknown || FrameGeneration_ShouldApplyOffCap(60, s))
            fail("Reflex-only fresh zero AI must stay Unknown");
    }
    // Pre-poll policy: preserves one-poll-per-frame while guaranteeing AI-only FG-Off
    // sessions still pre-poll at 1x even when fg_loaded is false.
    {
        if (!FrameGeneration_ShouldPrePollReflex(false, true, 1, true) ||
            !FrameGeneration_ShouldPrePollReflex(false, true, 1, false) ||
            FrameGeneration_ShouldPrePollReflex(false, true, 2, true) ||
            FrameGeneration_ShouldPrePollReflex(false, true, 2, false) ||
            FrameGeneration_ShouldPrePollReflex(false, false, 1, true) ||
            FrameGeneration_ShouldPrePollReflex(false, false, 1, false) ||
            !FrameGeneration_ShouldPrePollReflex(true, false, 1, true) ||
            !FrameGeneration_ShouldPrePollReflex(true, false, 2, false) ||
            FrameGeneration_ShouldPrePollReflex(true, false, 2, true))
            fail("FrameGeneration_ShouldPrePollReflex");
    }
    // ReflexPollGuard: enforces single poll per invocation including Fixed driver_limiter
    // failure falling back to run_test_passthrough when pre-poll did not run.
    {
        int poll_count = 0;
        ReflexPollGuard guard;
        const bool pre_poll = FrameGeneration_ShouldPrePollReflex(false, true, 2, false);
        if (pre_poll) fail("AI-only 2x Fixed without DLL should not pre-poll");
        // Fixed mode polls once before DrainReflexReports / ApplyDriverLimiter.
        if (!guard.PollOnce([&] { ++poll_count; })) fail("Fixed first poll should run");
        // Driver limiter fails and falls back to run_test_passthrough -> must NOT poll again.
        if (guard.PollOnce([&] { ++poll_count; }) || poll_count != 1)
            fail("Fixed driver_limiter fallback must not poll Reflex twice");

        int pre_poll_count = 0;
        ReflexPollGuard pre_guard;
        if (!FrameGeneration_ShouldPrePollReflex(false, true, 1, false))
            fail("AI-only 1x Fixed should pre-poll");
        if (!pre_guard.PollOnce([&] { ++pre_poll_count; }) ||
            pre_guard.PollOnce([&] { ++pre_poll_count; }) ||
            pre_poll_count != 1)
            fail("Pre-polled frame must not poll Reflex a second time");
    }
    // Odd/even generation-tagged lifetime latch: rejects 0 and odd (teardown-in-progress)
    // generations, and prevents a paused reader from G or G+1 from arming G+2.
    {
        std::atomic<uint64_t> current_gen{2};
        std::atomic<uint64_t> latched{0};
        if (FgLifetime_IsActive(0) || FgLifetime_IsActive(1) || FgLifetime_IsActive(3) ||
            !FgLifetime_IsActive(2) || !FgLifetime_IsActive(4))
            fail("FgLifetime_IsActive parity");
        if (FgLifetimeLatch_IsSet(latched, current_gen))
            fail("latch should start unset");
        if (!FgLifetimeLatch_Mark(&latched, current_gen, 2) ||
            !FgLifetimeLatch_IsSet(latched, current_gen))
            fail("latch should mark in even generation 2");
        // Teardown begins: 2 -> 3 (odd).
        current_gen.fetch_add(1, std::memory_order_acq_rel);
        if (FgLifetimeLatch_IsSet(latched, current_gen))
            fail("odd teardown generation must read unset");
        if (FgLifetimeLatch_Mark(&latched, current_gen, 3) ||
            FgLifetimeLatch_IsSet(latched, current_gen))
            fail("odd teardown generation must reject marks");
        // Teardown finishes: 3 -> 4 (even).
        current_gen.fetch_add(1, std::memory_order_acq_rel);
        if (FgLifetimeLatch_IsSet(latched, current_gen))
            fail("new even generation 4 must start unset");
        if (FgLifetimeLatch_Mark(&latched, current_gen, 2) ||
            FgLifetimeLatch_IsSet(latched, current_gen))
            fail("stale generation 2 commit must not arm generation 4");
        // Even if a mid-commit race wrote 2 while current_gen moved to 4, 2 != 4 stays false.
        latched.store(2, std::memory_order_release);
        if (FgLifetimeLatch_IsSet(latched, current_gen))
            fail("mid-commit write of G must not read as set in G+2");
        if (!FgLifetimeLatch_Mark(&latched, current_gen, 4) ||
            !FgLifetimeLatch_IsSet(latched, current_gen))
            fail("latch should mark in even generation 4");
        if (FgLifetimeLatch_Mark(&latched, current_gen, 2) ||
            latched.load(std::memory_order_acquire) != 4)
            fail("stale generation 2 must not downgrade generation 4");
    }
    // Single-timestamp generation-gated NGX creation publication.
    {
        FgGenerationTimestamp ts;
        if (ts.IsPublished() || ts.CurrentTimestamp() != 0)
            fail("FgGenerationTimestamp initial state");
        const uint64_t gen1 = ts.BeginObservation();
        ts.ClearLocked(); // teardown while CreateFeature is in flight
        if (ts.TryPublishLocked(gen1, 12345) || ts.IsPublished() || ts.CurrentTimestamp() != 0)
            fail("stale NGX creation must not publish after teardown");
        const uint64_t gen2 = ts.BeginObservation();
        if (!ts.TryPublishLocked(gen2, 54321) || !ts.IsPublished() || ts.CurrentTimestamp() != 54321)
            fail("fresh NGX creation should publish");
        ts.ClearLocked();
        if (ts.IsPublished() || ts.CurrentTimestamp() != 0)
            fail("ClearLocked must clear NGX creation and timestamp");
    }
    // Compatibility-mode late passive evidence re-arming predicate.
    {
        if (!FrameGeneration_ShouldRearmCompatInference(true, true, false, false, true, 1, 1, 7, 7, true))
            fail("compat late evidence should re-arm deferred inference");
        if (FrameGeneration_ShouldRearmCompatInference(false, true, false, false, true, 1, 1, 7, 7, true) ||
            FrameGeneration_ShouldRearmCompatInference(true, false, false, false, true, 1, 1, 7, 7, true) ||
            FrameGeneration_ShouldRearmCompatInference(true, true, true, false, true, 1, 1, 7, 7, true) ||
            FrameGeneration_ShouldRearmCompatInference(true, true, false, true, true, 1, 1, 7, 7, true) ||
            FrameGeneration_ShouldRearmCompatInference(true, true, false, false, true, 0, 1, 7, 7, true) ||
            FrameGeneration_ShouldRearmCompatInference(true, true, false, false, true, 1, 0, 7, 7, true) ||
            FrameGeneration_ShouldRearmCompatInference(true, true, false, false, true, 1, 1, 7, 8, true) ||
            FrameGeneration_ShouldRearmCompatInference(true, true, false, false, true, 1, 1, 7, 7, false))
            fail("compat late evidence guards");
    }
    // Disabled cap (<= 0) never applies even in Off.
    if (FrameGeneration_ShouldApplyOffCap(0, FgOffCapState::Off) ||
        FrameGeneration_ShouldApplyOffCap(-30, FgOffCapState::Off))
        fail("fg_off_cap <= 0 must never apply");
    // Text mapping.
    if (std::strcmp(FgOffCapState_Text(FgOffCapState::Unknown), "unknown") != 0 ||
        std::strcmp(FgOffCapState_Text(FgOffCapState::Off), "off") != 0 ||
        std::strcmp(FgOffCapState_Text(FgOffCapState::Presenting), "presenting") != 0 ||
        std::strcmp(FgOffCapState_Text(static_cast<FgOffCapState>(99)), "unknown") != 0)
        fail("FgOffCapState_Text");

    return ok;
}

// ── Testable pure-logic version (no Windows API calls) ──

bool IsDmfgSession_Pure(uint32_t game_requested_latency, bool fg_dll_loaded) {
    return game_requested_latency >= 4 && !fg_dll_loaded;
}

bool IsDmfgActive_Pure(
    bool drs_available,
    int mfg_mode_override,
    bool manual_passthrough) {
    return (drs_available && mfg_mode_override == 4) || manual_passthrough;
}

// ── Property 1: IsDmfgSession correctness ──
// For any (latency: 0–10, dll_loaded: bool),
// result == (latency >= 4 && !dll_loaded)

static bool run_property_IsDmfgSession(unsigned seed, int iterations) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<uint32_t> latency_dist(0, 10);
    std::uniform_int_distribution<int> bool_dist(0, 1);

    for (int i = 0; i < iterations; ++i) {
        uint32_t latency = latency_dist(rng);
        bool dll_loaded = bool_dist(rng) != 0;

        bool actual = IsDmfgSession_Pure(latency, dll_loaded);
        bool expected = (latency >= 4) && !dll_loaded;

        if (actual != expected) {
            std::printf("FAIL [iteration %d]: latency=%u, dll_loaded=%s => "
                        "expected %s, got %s\n",
                        i, latency,
                        dll_loaded ? "true" : "false",
                        expected ? "true" : "false",
                        actual ? "true" : "false");
            return false;
        }
    }
    return true;
}

// ── Property 2: IsDmfgActive correctness ──
// For any profile availability, mode override, and manual setting, the DRS
// Dynamic-MFG override or manual passthrough independently activates DMFG.

static bool run_property_IsDmfgActive(unsigned seed, int iterations) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> mode_dist(0, 6);
    std::uniform_int_distribution<int> bool_dist(0, 1);

    for (int i = 0; i < iterations; ++i) {
        const bool drs_available = bool_dist(rng) != 0;
        const int mode_override = mode_dist(rng);
        const bool manual_passthrough = bool_dist(rng) != 0;

        const bool actual = IsDmfgActive_Pure(
            drs_available,
            mode_override,
            manual_passthrough);
        const bool expected =
            (drs_available && mode_override == 4) || manual_passthrough;

        if (actual != expected) {
            std::printf("FAIL [iteration %d]: drs_available=%s, "
                        "mode_override=%d, manual_passthrough=%s => "
                        "expected %s, got %s\n",
                        i,
                        drs_available ? "true" : "false",
                        mode_override,
                        manual_passthrough ? "true" : "false",
                        expected ? "true" : "false",
                        actual ? "true" : "false");
            return false;
        }
    }
    return true;
}

static bool run_divisor_source_priority_tests() {
    if (FrameGeneration_SelectDivisor(
            true, true, 5, 6, true, 5, true, 2, 1434.0) != 2) {
        std::printf("FAIL: Smooth Motion did not select its fixed 2x divisor\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, true, 1, 3, true, 4, true, 1, 1434.0) != 5) {
        std::printf("FAIL: higher DRS multiplier did not win\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, true, 1, 4, false, 0, true, 1, 1434.0) != 4) {
        std::printf("FAIL: GetState actual multiplier did not win\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, true, 2, 0, false, 0, true, 1, 1434.0) != 3) {
        std::printf("FAIL: configured presenting multiplier did not win\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, false, 0, 0, false, 0, false, 0, 1434.0) != 2) {
        std::printf("FAIL: positive Reflex AI evidence did not select static 2x\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, false, 0, 0, false, 0, true, 0, 1434.0) != 1) {
        std::printf("FAIL: explicit Streamline-off state did not veto stale AI evidence\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, true, 2, 4, false, 0, true, 0, 1434.0) != 1) {
        std::printf("FAIL: explicit Streamline-off state did not veto stale runtime state\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, false, 0, 0, false, 0, false, 0, NAN) != 1) {
        std::printf("FAIL: nonfinite AI evidence selected FG\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, false, 0, 0, false, 0, false, 0, 0.0) != 1) {
        std::printf("FAIL: absent FG evidence did not select 1x\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, true, INT_MAX, INT_MAX, true, INT_MAX, true, INT_MAX,
            0.0) != 6) {
        std::printf("FAIL: oversized FG inputs were not clamped to 6x\n");
        return false;
    }
    if (FrameGeneration_SelectDivisor(
            false, true, INT_MIN, INT_MIN, true, INT_MIN, true, INT_MIN,
            0.0) != 1) {
        std::printf("FAIL: negative FG inputs were not clamped safely\n");
        return false;
    }
    return true;
}

static bool run_fg_osd_display_tests() {
    bool ok = true;
    const auto fail = [&ok](const char* what) { std::printf("FAIL: %s\n", what); ok = false; };

    // Inactive FG (divisor <= 1, no SM, no DMFG).
    for (int d : {INT_MIN, 0, 1}) {
        const FgOsdDisplay off = FrameGeneration_ResolveOsdDisplay(false, false, d, false);
        if (off.mode != FgOsdMode::Off || off.multiplier != 1 ||
            off.show_output_fps || off.scale_lows_by_divisor)
            fail("inactive FG must resolve Off");
        // Streamline dynamic flag must not light up OSD when divisor == 1.
        const FgOsdDisplay dyn_off = FrameGeneration_ResolveOsdDisplay(false, false, d, true);
        if (dyn_off.mode != FgOsdMode::Off || dyn_off.show_output_fps)
            fail("streamline dynamic with divisor 1 must resolve Off");
    }

    // Active fixed FG (2x..6x, including AI-only / statement / DRS-forced divisors)
    // and oversized divisor clamping.
    for (int d = 2; d <= 6; ++d) {
        const FgOsdDisplay fixed = FrameGeneration_ResolveOsdDisplay(false, false, d, false);
        if (fixed.mode != FgOsdMode::Fixed || fixed.multiplier != d ||
            !fixed.show_output_fps || !fixed.scale_lows_by_divisor)
            fail("active fixed FG divisor must show Nx, output FPS, and scaled lows");
    }
    {
        const FgOsdDisplay clamped = FrameGeneration_ResolveOsdDisplay(false, false, 99, false);
        if (clamped.mode != FgOsdMode::Fixed || clamped.multiplier != 6)
            fail("oversized resolved divisor must clamp to 6x");
    }

    // Streamline Dynamic mode (mode == 3) while presenting (divisor >= 2).
    {
        const FgOsdDisplay dyn = FrameGeneration_ResolveOsdDisplay(false, false, 2, true);
        if (dyn.mode != FgOsdMode::Dynamic || dyn.multiplier != 2 ||
            !dyn.show_output_fps || !dyn.scale_lows_by_divisor)
            fail("streamline dynamic with divisor >= 2 must resolve Dynamic");
    }

    // Smooth Motion always takes precedence at 2x.
    {
        const FgOsdDisplay sm = FrameGeneration_ResolveOsdDisplay(true, true, 1, true);
        if (sm.mode != FgOsdMode::SmoothMotion || sm.multiplier != 2 ||
            !sm.show_output_fps || !sm.scale_lows_by_divisor)
            fail("Smooth Motion must resolve SmoothMotion at 2x");
    }

    // Dynamic MFG passthrough shows output FPS, scales lows only when divisor >= 2.
    {
        const FgOsdDisplay dmfg1 = FrameGeneration_ResolveOsdDisplay(false, true, 1, false);
        if (dmfg1.mode != FgOsdMode::DynamicPassthrough || dmfg1.multiplier != 1 ||
            !dmfg1.show_output_fps || dmfg1.scale_lows_by_divisor)
            fail("DMFG at divisor 1 must not scale lows");
        const FgOsdDisplay dmfg4 = FrameGeneration_ResolveOsdDisplay(false, true, 4, false);
        if (dmfg4.mode != FgOsdMode::DynamicPassthrough || dmfg4.multiplier != 4 ||
            !dmfg4.show_output_fps || !dmfg4.scale_lows_by_divisor)
            fail("DMFG at divisor 4 must scale lows by 4");
    }
    return ok;
}

int main() {
    constexpr int ITERATIONS = 200;
    constexpr unsigned seed = 0x524C4D54u;
    int failures = 0;

    std::printf("=== Property 1: IsDmfgSession correctness ===\n");
    std::printf("Iterations: %d | Seed: %u\n", ITERATIONS, seed);

    bool p1 = run_property_IsDmfgSession(seed, ITERATIONS);
    if (p1) {
        std::printf("PASSED: All %d iterations verified.\n\n", ITERATIONS);
    } else {
        std::printf("FAILED: Property violated.\n\n");
        ++failures;
    }

    std::printf("=== Property 2: IsDmfgActive correctness ===\n");
    std::printf("Iterations: %d | Seed: %u\n", ITERATIONS, seed);

    bool p2 = run_property_IsDmfgActive(seed, ITERATIONS);
    if (p2) {
        std::printf("PASSED: All %d iterations verified.\n\n", ITERATIONS);
    } else {
        std::printf("FAILED: Property violated.\n\n");
        ++failures;
    }

    std::printf("=== FG divisor source priority ===\n");
    bool p3 = run_divisor_source_priority_tests();
    if (p3) {
        std::printf("PASSED: current source priority and AI fallback verified.\n\n");
    } else {
        std::printf("FAILED: divisor source priority violated.\n\n");
        ++failures;
    }

    if (!run_fg_state_tests()) {
        std::printf("FAILED: configured activity policy\n");
        ++failures;
    }
    std::printf("=== FG state authority (in-band statement, resolver, route predicate) ===\n");
    if (!run_fg_authority_tests()) {
        std::printf("FAILED: FG state authority\n");
        ++failures;
    }
    std::printf("=== FG-Off cap state policy ===\n");
    if (!run_fg_off_cap_state_tests()) {
        std::printf("FAILED: FG-Off cap state policy\n");
        ++failures;
    }
    std::printf("=== OSD FG display policy ===\n");
    if (!run_fg_osd_display_tests()) {
        std::printf("FAILED: OSD FG display policy\n");
        ++failures;
    }
    std::printf("=== Summary: %d/7 test groups passed ===\n", 7 - failures);
    return failures > 0 ? 1 : 0;
}
