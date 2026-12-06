#pragma once
#include <Windows.h>

// External frame limiter (key external_pacing, on by default, set at launch): ReLimiter yields pacing while another
// program limits the game's frame rate, for example a game-streaming host (Sunshine, Apollo, Vibepollo) that applies
// RTSS's or the NVIDIA driver's limiter for the length of a stream. Two limiters fight: ReLimiter's Reflex Sleep
// bypass keeps the driver's Sleep, and with it a Reflex-based external limit, from ever running.
//
// The signal is a named kernel object: while one exists under kExternalPacingSignalName, in the Global\ or the Local\
// namespace, ReLimiter runs as pacing_test_mode reflex_only (it paces nothing; the game's own Reflex calls reach the
// driver) without touching the saved settings. The publisher creates the object (any type; an event is the
// convention) when its limiter takes over and closes its handle when it gives the limit back. Because the object
// lives only as long as a handle to it, a publisher that exits or crashes ends the signal too, and ReLimiter paces
// again. Creating a Global\ object needs SeCreateGlobalPrivilege (services, administrators), so a standard-user
// process cannot raise the global signal; give the object a DACL that lets the game's user open it for SYNCHRONIZE
// (an object that exists but denies access still counts).
//
// A poller thread probes the names every kExternalPacingPollMs (an open and a close, never a handle held across
// polls, so it never keeps the publisher's object alive); the selected presenter's present callback applies a change
// under the config owner lock, as the developer control file's commands do (Config_SetExternalPacing). The present
// callback costs two relaxed loads while nothing changes. A game launched while the signal is up starts yielded.
inline constexpr wchar_t kExternalPacingSignalName[] = L"ReLimiter_ExternalFrameLimiter";
inline constexpr DWORD kExternalPacingPollMs = 250;

bool ExternalPacing_Start() noexcept;     // after LoadConfig, before callbacks are registered; no-op unless external_pacing
bool ExternalPacing_Stop() noexcept;      // false: the join timed out; retain the module
void ExternalPacing_OnPresent() noexcept; // selected presenter's present callback

// One probe of both namespaces (the poller's; exposed for tests): true while an object of that name exists, whether
// or not this process may open it.
bool ExternalPacing_SignalPresent() noexcept;
