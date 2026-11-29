#pragma once
#include <Windows.h>
#include <array>
#include <cstdint>
struct StreamlineComEvidence;
#ifdef _WIN64
void StreamlineQueue_Offer(const StreamlineComEvidence&) noexcept;
// The one owner of the native queue detours (ID3D12CommandQueue slots 10, 14, 15). Idempotent:
// identical methods already installed answer true without touching MinHook, other methods false.
// StreamlineQueue_Offer enables the Streamline observation on top of it; gpu_queue_probe adopts
// the same detours.
bool StreamlineQueue_EnsureHooks(const std::array<uint64_t, 3>& methods) noexcept;
void StreamlineQueue_SetFeatureModule(void* options, void* state) noexcept;
// The original (native) ID3D12CommandQueue::Signal behind the shared detour; null until the hooks are installed. The
// gpu_queue_probe's own Signals call it directly, so they never re-enter the detour (nothing observes them).
struct ID3D12CommandQueue;
struct ID3D12Fence;
using StreamlineQueue_SignalFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, ID3D12Fence*, UINT64);
StreamlineQueue_SignalFn StreamlineQueue_NativeSignal() noexcept;
// The original (native) ID3D12CommandQueue::Wait behind the shared detour (same signature); null until installed.
StreamlineQueue_SignalFn StreamlineQueue_NativeWait() noexcept;
void StreamlineQueue_BlockFeature() noexcept;
void StreamlineQueue_Drain(bool final = false) noexcept;
// Diagnostic state for the OSD (any thread, lock-free).
bool StreamlineQueue_IsReady() noexcept;
bool StreamlineQueue_HasPluginRanges() noexcept;
namespace streamline_queue {
inline thread_local unsigned depth = 0;
}
// The GPU gate's own queue calls (Wait, timestamps, retirement Signal) made
// from a Present hook: inside this scope the queue hooks treat them as nested
// calls and never observe them, as they already do for the gate's calls made
// inside an observed Signal.
struct StreamlineQueueOwnedScope {
    StreamlineQueueOwnedScope() noexcept { ++streamline_queue::depth; }
    ~StreamlineQueueOwnedScope() { --streamline_queue::depth; }
    StreamlineQueueOwnedScope(const StreamlineQueueOwnedScope&) = delete;
    StreamlineQueueOwnedScope& operator=(const StreamlineQueueOwnedScope&) = delete;
};
#else
inline void StreamlineQueue_Offer(const StreamlineComEvidence&) noexcept {}
inline void StreamlineQueue_SetFeatureModule(void*, void*) noexcept {}
inline void StreamlineQueue_BlockFeature() noexcept {}
inline void StreamlineQueue_Drain(bool = false) noexcept {}
inline bool StreamlineQueue_IsReady() noexcept { return false; }
inline bool StreamlineQueue_HasPluginRanges() noexcept { return false; }
struct StreamlineQueueOwnedScope {
    StreamlineQueueOwnedScope() noexcept = default;
    ~StreamlineQueueOwnedScope() = default;
    StreamlineQueueOwnedScope(const StreamlineQueueOwnedScope&) = delete;
    StreamlineQueueOwnedScope& operator=(const StreamlineQueueOwnedScope&) = delete;
};
#endif