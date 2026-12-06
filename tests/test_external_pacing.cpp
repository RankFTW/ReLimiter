#include "external_pacing.h"
#include "config.h"
#include "logger.h"
#include "pacing_resolver.h"

#include <Windows.h>
#include <sddl.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>

// External frame limiter (external_pacing.h): the real probe and poller against real named kernel objects in this
// session's Local\ namespace (Global\ needs SeCreateGlobalPrivilege; the probe tries it first with the same rule), and
// the present callback's hand-off to the config owner, with the config functions stubbed. Whether the game's driver
// Sleep then limits to a streaming host's cap needs a live game.

Config g_config;

namespace {
int s_failures = 0;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
            ++s_failures;                                                                                              \
        }                                                                                                              \
    } while (false)

// Config owner stubs: the state the present callback hands its changes to, how often, and whether the lock is free.
std::atomic<bool> s_external{false};
std::atomic<int> s_sets{0};
std::atomic<bool> s_lock_busy{false};
std::atomic<bool> s_locked{false};

constexpr wchar_t kLocalName[] = L"Local\\ReLimiter_ExternalFrameLimiter";

// Calls the present callback until the stub's state equals want or about 3 s (12 polls) passed.
bool PresentUntil(bool want)
{
    for (int i = 0; i < 300; ++i) {
        ExternalPacing_OnPresent();
        if (s_external.load() == want) return true;
        Sleep(10);
    }
    return false;
}
}

void Config_SetExternalPacing(bool active)
{
    CHECK(s_locked.load()); // only the config owner sets it
    s_external.store(active);
    s_sets.fetch_add(1);
}
bool Config_ExternalPacing() noexcept { return s_external.load(); }
void Config_LockOwner() noexcept { s_locked.store(true); }
bool Config_TryLockOwner() noexcept
{
    if (s_lock_busy.load()) return false;
    s_locked.store(true);
    return true;
}
void Config_UnlockOwner() noexcept { s_locked.store(false); }
void Log_Write(LogLevel, const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    std::vprintf(fmt, args);
    va_end(args);
    std::printf("\n");
}

// The owner rule (pure): the signal makes it reflex_only whatever the effective mode; without it nothing changes.
void TestOwnerRule()
{
    static_assert(PacingPipeline_ExternalTestMode(PacingTestMode::Off, true) == PacingTestMode::ReflexOnly);
    static_assert(PacingPipeline_ExternalTestMode(PacingTestMode::DriverLimiter, true) == PacingTestMode::ReflexOnly);
    static_assert(PacingPipeline_ExternalTestMode(PacingTestMode::ReflexOnly, true) == PacingTestMode::ReflexOnly);
    for (const PacingTestMode mode : {PacingTestMode::Off, PacingTestMode::ReflexOnly, PacingTestMode::DriverLimiter})
        CHECK(PacingPipeline_ExternalTestMode(mode, false) == mode);
    // A saved developer mode without developer_settings stays Off, the signal still yields.
    CHECK(PacingPipeline_ExternalTestMode(
              PacingPipeline_EffectiveTestMode(PacingTestMode::DriverLimiter, false), true) == PacingTestMode::ReflexOnly);
}

// The probe: an object of the name is a signal while any handle keeps it, of any type, even one this process may not
// open; closing the last handle ends it.
void TestProbe()
{
    CHECK(!ExternalPacing_SignalPresent());
    HANDLE event = CreateEventW(nullptr, TRUE, TRUE, kLocalName);
    CHECK(event != nullptr);
    CHECK(ExternalPacing_SignalPresent());
    CloseHandle(event);
    CHECK(!ExternalPacing_SignalPresent());

    HANDLE mutex = CreateMutexW(nullptr, FALSE, kLocalName); // another type: the typed open fails, the name exists
    CHECK(mutex != nullptr);
    CHECK(ExternalPacing_SignalPresent());
    CloseHandle(mutex);
    CHECK(!ExternalPacing_SignalPresent());

    // A DACL that grants nothing (D:): the object exists, the open is denied.
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, FALSE};
    CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:", SDDL_REVISION_1,
        &attributes.lpSecurityDescriptor, nullptr));
    HANDLE denied = CreateEventW(&attributes, TRUE, TRUE, kLocalName);
    CHECK(denied != nullptr);
    CHECK(OpenEventW(SYNCHRONIZE, FALSE, kLocalName) == nullptr && GetLastError() == ERROR_ACCESS_DENIED);
    CHECK(ExternalPacing_SignalPresent());
    CloseHandle(denied);
    LocalFree(attributes.lpSecurityDescriptor);
    CHECK(!ExternalPacing_SignalPresent());
}

// Start, the poller and the present callback: raised and cleared signals reach the owner on a present, once each; a
// held owner lock defers the change to a later present; the probe never keeps the publisher's object alive; a signal
// already up at start applies before the first present; with the key off nothing runs.
void TestPollerAndPresent()
{
    g_config.external_pacing = true;
    s_external.store(false);
    s_sets.store(0);
    CHECK(ExternalPacing_Start());
    CHECK(s_sets.load() == 0 && !s_external.load()); // no signal at start: nothing set
    ExternalPacing_OnPresent();
    CHECK(s_sets.load() == 0);

    HANDLE event = CreateEventW(nullptr, TRUE, TRUE, kLocalName);
    CHECK(event != nullptr);
    CHECK(PresentUntil(true));
    CHECK(s_sets.load() == 1);
    for (int i = 0; i < 20; ++i) ExternalPacing_OnPresent(); // steady state: no further publication
    CHECK(s_sets.load() == 1);

    // The publisher goes (as its process would end): the object is gone, the owner paces again.
    CloseHandle(event);
    CHECK(!ExternalPacing_SignalPresent());
    s_lock_busy.store(true); // an OSD frame holds the owner lock: the change waits
    Sleep(kExternalPacingPollMs * 3);
    for (int i = 0; i < 5; ++i) ExternalPacing_OnPresent();
    CHECK(s_external.load() && s_sets.load() == 1);
    s_lock_busy.store(false);
    CHECK(PresentUntil(false));
    CHECK(s_sets.load() == 2);

    // A reconnect raises it again.
    event = CreateEventW(nullptr, TRUE, TRUE, kLocalName);
    CHECK(PresentUntil(true) && s_sets.load() == 3);
    CHECK(ExternalPacing_Stop());
    ExternalPacing_OnPresent(); // stopped: the callback does nothing
    CHECK(s_sets.load() == 3);

    // A game started while the signal is up: applied at Start, before any present (a retained module's restart).
    s_external.store(false);
    s_sets.store(0);
    CHECK(ExternalPacing_Start());
    CHECK(s_external.load() && s_sets.load() == 1 && !s_locked.load());
    CloseHandle(event);
    CHECK(PresentUntil(false) && s_sets.load() == 2);
    CHECK(ExternalPacing_Stop());

    // The key off: no thread, and a state left from an earlier lifetime is cleared at Start.
    g_config.external_pacing = false;
    s_external.store(true);
    event = CreateEventW(nullptr, TRUE, TRUE, kLocalName);
    CHECK(ExternalPacing_Start());
    CHECK(!s_external.load());
    Sleep(kExternalPacingPollMs * 2);
    ExternalPacing_OnPresent();
    CHECK(!s_external.load());
    CHECK(ExternalPacing_Stop());
    CloseHandle(event);
}

int main()
{
    TestOwnerRule();
    TestProbe();
    TestPollerAndPresent();
    if (s_failures) {
        std::fprintf(stderr, "%d failure(s)\n", s_failures);
        return 1;
    }
    std::printf("test_external_pacing: all passed\n");
    return 0;
}
