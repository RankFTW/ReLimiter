#pragma once
#include <Windows.h>

struct StreamlineFactoryStatus {
    const char* outcome = "not_started";
    char foreign_owner[64] = {};
    bool valid = false;
};

#ifdef _WIN64
// D3D12 init_device callback only, outside DllMain. One early attempt per
// retained module lifetime; creates a temporary factory, not a game swapchain.
void StreamlineFactoryProbe_TryEarly() noexcept;
// Existing installer worker only, with its retained module reference. A
// worker attempt follows when the early attempt found no interposer, and one
// more when no attempt produced an anchor before Streamline resolved its
// DLSS-G functions or frame generation presented (streamline_ready): before
// slInit the interposer returns the native factory. When that last attempt
// fails too, the FG input route is marked unavailable with its cause.
void StreamlineFactoryProbe_TryWorker(HMODULE interposer, bool streamline_ready) noexcept;
// Existing installer worker; scalar diagnostics only.
void StreamlineFactoryProbe_Drain(bool final = false) noexcept;
// Latest factory probe status for the OSD (any thread, nonblocking).
void StreamlineFactoryProbe_ReadStatus(StreamlineFactoryStatus* out) noexcept;
#else
inline void StreamlineFactoryProbe_TryEarly() noexcept {}
inline void StreamlineFactoryProbe_TryWorker(HMODULE, bool) noexcept {}
inline void StreamlineFactoryProbe_Drain(bool = false) noexcept {}
inline void StreamlineFactoryProbe_ReadStatus(StreamlineFactoryStatus* out) noexcept { if (out) *out = {}; }
#endif