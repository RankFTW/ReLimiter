#include "external_pacing.h"
#include "config.h"
#include "logger.h"
#include <atomic>

namespace {
// Poller -> present callback. The present callback touches only these, never a handle, so a callback still running
// during shutdown cannot use a closed one.
std::atomic<bool> s_active{false};
std::atomic<bool> s_signal{false};

// Start and the poller thread only.
HANDLE s_thread = nullptr;
HANDLE s_stop = nullptr;

// True when an object of this name exists: opened, or present but not ours to open (access denied), or present as
// another object type (the open is typed). Not found, or anything else, is no signal: ReLimiter keeps pacing.
bool NamePresent(const wchar_t* name) noexcept
{
    const HANDLE handle = OpenEventW(SYNCHRONIZE, FALSE, name);
    if (handle) {
        CloseHandle(handle);
        return true;
    }
    const DWORD error = GetLastError();
    return error == ERROR_ACCESS_DENIED || error == ERROR_INVALID_HANDLE;
}

DWORD WINAPI Poller(void*)
{
    for (;;) {
        if (WaitForSingleObject(s_stop, kExternalPacingPollMs) == WAIT_OBJECT_0) break;
        const bool present = ExternalPacing_SignalPresent();
        if (s_signal.exchange(present, std::memory_order_acq_rel) != present)
            LOG_INFO("External frame limiter signal %s", present ? "raised" : "cleared");
    }
    return 0;
}
}

bool ExternalPacing_SignalPresent() noexcept
{
    wchar_t name[96];
    for (const wchar_t* prefix : {L"Global\\", L"Local\\"}) {
        if (swprintf(name, sizeof(name) / sizeof(name[0]), L"%ls%ls", prefix, kExternalPacingSignalName) <= 0) continue;
        if (NamePresent(name)) return true;
    }
    return false;
}

bool ExternalPacing_Start() noexcept
{
    if (s_thread) return true;
    // A retained module restarts here, after the previous lifetime's callbacks and poller are gone: the state is
    // probed again, and with the key off it is cleared, so nothing carries over from the earlier lifetime.
    const bool present = g_config.external_pacing && ExternalPacing_SignalPresent();
    s_signal.store(present, std::memory_order_relaxed);
    if (present != Config_ExternalPacing()) {
        // Before the present callback is registered: nothing else edits g_config, the lock is uncontended.
        ConfigOwnerLock lock;
        Config_SetExternalPacing(present);
    }
    if (!g_config.external_pacing) {
        LOG_INFO("External frame limiter: off (external_pacing=false)");
        return true;
    }
    // Without a poller nothing would ever clear the signal: a failed start paces as usual.
    const auto fail = [present]() noexcept {
        if (present) {
            ConfigOwnerLock lock;
            Config_SetExternalPacing(false);
        }
        return false;
    };
    s_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!s_stop) return fail();
    s_active.store(true, std::memory_order_release);
    s_thread = CreateThread(nullptr, 0, Poller, nullptr, 0, nullptr);
    if (!s_thread) {
        s_active.store(false, std::memory_order_release);
        CloseHandle(s_stop);
        s_stop = nullptr;
        return fail();
    }
    LOG_INFO("External frame limiter: watching %ls (signal %s at start)", kExternalPacingSignalName,
        present ? "raised: ReLimiter yields pacing" : "absent");
    return true;
}

bool ExternalPacing_Stop() noexcept
{
    s_active.store(false, std::memory_order_release);
    if (!s_thread) return true;
    SetEvent(s_stop);
    if (WaitForSingleObject(s_thread, 2000) != WAIT_OBJECT_0) return false;
    CloseHandle(s_thread);
    s_thread = nullptr;
    CloseHandle(s_stop);
    s_stop = nullptr;
    return true;
}

void ExternalPacing_OnPresent() noexcept
{
    if (!s_active.load(std::memory_order_acquire)) return;
    const bool want = s_signal.load(std::memory_order_acquire);
    if (want == Config_ExternalPacing()) return;
    // Only while no OSD callback edits g_config (another runtime's thread): otherwise a later present applies it.
    if (!Config_TryLockOwner()) return;
    if (want != Config_ExternalPacing()) {
        Config_SetExternalPacing(want);
        LOG_INFO(want ? "Streaming host frame limiter active: ReLimiter yields pacing (settings unchanged)"
                      : "Streaming host frame limiter ended: ReLimiter paces again");
    }
    Config_UnlockOwner();
}
