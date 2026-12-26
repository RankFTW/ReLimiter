// Production flip_model.cpp tests (C++17, Windows): which DX11 and D3D12 swap effects the Flip
// Model Override replaces with FLIP_DISCARD, the buffer count, tearing flag and fullscreen state it
// writes back, and its Active/Native status. Fake DXGI interfaces exercise the tearing cache.
#include "flip_model.h"
#include "config.h"
#include "logger.h"

#include <Windows.h>
#include <dxgi.h>
#include <dxgi1_5.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <process.h>

Config g_config;
void Log_Write(LogLevel, const char*, ...) {}

static unsigned create_calls = 0;
extern "C" HRESULT WINAPI CreateDXGIFactory1(REFIID iid, void** out) {
    ++create_calls;
    *out = nullptr;
    return iid == __uuidof(IDXGIFactory5) ? E_NOINTERFACE : E_FAIL;
}

namespace {

void Check(bool condition, const char* expression, int line) {
    if (condition) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    std::exit(1);
}
#define CHECK(expression) Check(!!(expression), #expression, __LINE__)

constexpr uint32_t kAllowTearing = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

struct Desc {
    uint32_t swap_effect;
    uint32_t flags;
    uint32_t buffers;
    bool fullscreen;
};

bool Upgrade(Desc* d, uint32_t samples = 1, bool is_srgb = false) {
    return FlipModel_TryUpgrade(d->swap_effect, d->flags, d->buffers, d->fullscreen, samples, is_srgb);
}

void TestBorderlessTransition() {
    int window, other, chain, second;
    BorderlessTransitionTracker tracker;
    BorderlessTransitionTracker::Pending pending;
    const auto exclusive = [] { return false; };
    const auto windowed = [] { return true; };

    // D3D9 Reset consumes a fake fullscreen request exactly once.
    pending.OnCreate(&window, true, true);
    CHECK(tracker.OnInit(&pending, true, nullptr, &window));
    CHECK(!tracker.OnInit(&pending, true, nullptr, &window));

    // DXGI flip-only conversion only changes the window at creation.
    pending.OnCreate(&window, false, false);
    CHECK(!tracker.OnInit(&pending, true, &chain, &window));
    CHECK(!tracker.OnInit(&pending, false, &chain, &window));
    pending.OnCreate(&window, false, false);
    CHECK(!tracker.OnInit(&pending, false, &chain, &other));
    CHECK(!tracker.OnInit(&pending, false, &chain, &window));
    pending.OnCreate(&window, false, false);
    CHECK(tracker.OnInit(&pending, false, &chain, &window));
    CHECK(!tracker.OnFullscreen(&chain, true, false, windowed));

    // Turning on fake fullscreen during real exclusive mode must not claim a resize.
    pending.OnCreate(&window, false, true);
    CHECK(!tracker.OnInit(&pending, true, &chain, &window));
    CHECK(!tracker.OnFullscreen(&chain, true, true, exclusive));

    // A skipped notification cannot suppress the next explicit transition.
    CHECK(!tracker.OnInit(&pending, true, &chain, &window));
    CHECK(tracker.OnFullscreen(&chain, true, true, windowed));
    tracker.OnDestroy(&chain, true);
    CHECK(!tracker.OnInit(&pending, true, &chain, &window));
    CHECK(tracker.OnFullscreen(&chain, true, true, exclusive)); // spoofed, refill monitor
    CHECK(!tracker.OnFullscreen(&second, true, true, exclusive));
    CHECK(!tracker.OnFullscreen(&chain, false, true, windowed));
    CHECK(!tracker.OnFullscreen(&chain, true, true, exclusive));

    pending.OnCreate(&window, false, true);
    CHECK(tracker.OnInit(&pending, false, &chain, &window));
    CHECK(tracker.OnFullscreen(&chain, true, true, exclusive));
    tracker.OnDestroy(&chain, false);
    CHECK(!tracker.OnFullscreen(&chain, true, true, exclusive));
}

void TestOffLeavesEverySwapEffect() {
    g_config.flip_model_override = false;
    for (uint32_t effect : {0u, 1u, 3u, 4u}) {
        Desc d{effect, 0, 1, true};
        CHECK(!Upgrade(&d));
        CHECK(d.swap_effect == effect && d.flags == 0 && d.buffers == 1 && d.fullscreen);
        CHECK(!FlipModel_WasApplied());
    }
}

void TestBitbltUpgrades() {
    g_config.flip_model_override = true;
    for (uint32_t effect : {uint32_t(DXGI_SWAP_EFFECT_DISCARD), uint32_t(DXGI_SWAP_EFFECT_SEQUENTIAL)}) {
        Desc d{effect, 0x2, 1, true};
        CHECK(Upgrade(&d));
        CHECK(d.swap_effect == DXGI_SWAP_EFFECT_FLIP_DISCARD);
        CHECK(d.buffers == 2);
        CHECK(d.flags == (0x2u | kAllowTearing));
        CHECK(!d.fullscreen);
        CHECK(FlipModel_WasApplied());
    }
}

void TestFlipSequentialUpgrades() {
    g_config.flip_model_override = true;
    Desc d{DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, 0x2, 3, false};
    CHECK(Upgrade(&d));
    CHECK(d.swap_effect == DXGI_SWAP_EFFECT_FLIP_DISCARD);
    CHECK(d.buffers == 3);
    CHECK(d.flags == (0x2u | kAllowTearing));
    CHECK(!d.fullscreen);
    CHECK(FlipModel_WasApplied());

    // Already tearing-capable: the swap effect is still upgraded.
    Desc tearing{DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, kAllowTearing, 2, true};
    CHECK(Upgrade(&tearing));
    CHECK(tearing.swap_effect == DXGI_SWAP_EFFECT_FLIP_DISCARD);
    CHECK(tearing.buffers == 2 && tearing.flags == kAllowTearing && !tearing.fullscreen);
    CHECK(FlipModel_WasApplied());
    CHECK(!FlipModel_IsNativeFlip());
}

void TestFlipDiscardIsNative() {
    g_config.flip_model_override = true;
    Desc tearing{DXGI_SWAP_EFFECT_FLIP_DISCARD, kAllowTearing, 2, false};
    CHECK(!Upgrade(&tearing));
    CHECK(tearing.swap_effect == DXGI_SWAP_EFFECT_FLIP_DISCARD && tearing.flags == kAllowTearing);
    CHECK(!FlipModel_WasApplied());
    CHECK(FlipModel_IsNativeFlip());

    // Missing tearing flag: added, swap effect and buffers kept, exclusive fullscreen dropped.
    Desc plain{DXGI_SWAP_EFFECT_FLIP_DISCARD, 0, 2, true};
    CHECK(Upgrade(&plain));
    CHECK(plain.swap_effect == DXGI_SWAP_EFFECT_FLIP_DISCARD);
    CHECK(plain.buffers == 2 && plain.flags == kAllowTearing && !plain.fullscreen);
    CHECK(FlipModel_WasApplied());
}

void TestD3D12() {
    g_config.flip_model_override = false;
    uint32_t off = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    CHECK(!FlipModel_TryUpgradeD3D12(off));
    CHECK(off == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL);

    g_config.flip_model_override = true;
    Desc reset{DXGI_SWAP_EFFECT_FLIP_DISCARD, kAllowTearing, 2, false};  // clears the applied status
    CHECK(!Upgrade(&reset));
    CHECK(!FlipModel_WasApplied());

    uint32_t sequential = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    CHECK(FlipModel_TryUpgradeD3D12(sequential));
    CHECK(sequential == DXGI_SWAP_EFFECT_FLIP_DISCARD);
    CHECK(FlipModel_WasApplied());

    // ResizeBuffers re-enters with the upgraded swap effect: unchanged, still reported as applied.
    uint32_t resized = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    CHECK(!FlipModel_TryUpgradeD3D12(resized));
    CHECK(resized == DXGI_SWAP_EFFECT_FLIP_DISCARD);
    CHECK(FlipModel_WasApplied());
    CHECK(FlipModel_IsNativeFlip());
}

void TestIncompatibleBackbuffersSkipped() {
    g_config.flip_model_override = true;
    Desc msaa{DXGI_SWAP_EFFECT_DISCARD, 0x2, 1, true};
    CHECK(!Upgrade(&msaa, 4, false));
    CHECK(msaa.swap_effect == DXGI_SWAP_EFFECT_DISCARD && msaa.flags == 0x2 && msaa.buffers == 1 && msaa.fullscreen);
    CHECK(!FlipModel_WasApplied());

    Desc srgb{DXGI_SWAP_EFFECT_SEQUENTIAL, 0x0, 2, true};
    CHECK(!Upgrade(&srgb, 1, true));
    CHECK(srgb.swap_effect == DXGI_SWAP_EFFECT_SEQUENTIAL && srgb.flags == 0x0 && srgb.buffers == 2 && srgb.fullscreen);
    CHECK(!FlipModel_WasApplied());
}

static unsigned releases = 0;
static ULONG STDMETHODCALLTYPE ReleaseFake(void*) { ++releases; return 1; }

struct FakeFactory5 {
    void** vptr;
    BOOL allow_tearing;
    unsigned calls = 0;
    static HRESULT STDMETHODCALLTYPE CheckFeatureSupport(void* self, DXGI_FEATURE feature, void* data, UINT size) {
        CHECK(feature == DXGI_FEATURE_PRESENT_ALLOW_TEARING && data && size == sizeof(BOOL));
        auto* factory = static_cast<FakeFactory5*>(self);
        ++factory->calls;
        *static_cast<BOOL*>(data) = factory->allow_tearing;
        return S_OK;
    }
};

struct FakeAdapter {
    void** vptr;
    FakeFactory5* factory;
    HRESULT result = E_FAIL;
    unsigned calls = 0;
    static HRESULT STDMETHODCALLTYPE GetParent(void* self, REFIID riid, void** out) {
        if (riid == __uuidof(IDXGIFactory5) && out) {
            auto* adapter = static_cast<FakeAdapter*>(self);
            ++adapter->calls;
            *out = SUCCEEDED(adapter->result) ? adapter->factory : nullptr;
            return adapter->result;
        }
        return E_NOINTERFACE;
    }
};

struct FakeDxgiDevice {
    void** vptr;
    FakeAdapter* adapter;
    static HRESULT STDMETHODCALLTYPE GetAdapter(void* self, IDXGIAdapter** out) {
        if (!out) return E_POINTER;
        *out = reinterpret_cast<IDXGIAdapter*>(static_cast<FakeDxgiDevice*>(self)->adapter);
        return S_OK;
    }
};

struct FakeSwapChain {
    void** vptr;
    FakeDxgiDevice* device;
    static HRESULT STDMETHODCALLTYPE GetDevice(void* self, REFIID riid, void** out) {
        if (riid == __uuidof(IDXGIDevice) && out) {
            *out = static_cast<FakeSwapChain*>(self)->device;
            return S_OK;
        }
        return E_NOINTERFACE;
    }
};

void TestTearing(bool supported, bool missing, bool probe) {
    g_config.flip_model_override = false;
    FlipModel_ProbeTearingSupport();
    CHECK(create_calls == 0);
    // Nullptr must not latch tearing support as checked.
    FlipModel_CheckTearingSupport(nullptr);
    g_config.flip_model_override = true;
    Desc before_latch{DXGI_SWAP_EFFECT_FLIP_DISCARD, 0, 2, true};
    CHECK(Upgrade(&before_latch));
    CHECK((before_latch.flags & kAllowTearing) != 0 && !before_latch.fullscreen);

    // dxgi1_5.h: GetCreationFlags is slot 25, followed by two Factory4 methods.
    void* factory_vt[29]{};
    factory_vt[2] = reinterpret_cast<void*>(&ReleaseFake);
    factory_vt[28] = reinterpret_cast<void*>(&FakeFactory5::CheckFeatureSupport);
    FakeFactory5 factory{factory_vt, supported ? TRUE : FALSE};

    // IDXGIAdapter inherits IDXGIObject: slot 6 is GetParent.
    void* adapter_vt[12]{};
    adapter_vt[2] = reinterpret_cast<void*>(&ReleaseFake);
    adapter_vt[6] = reinterpret_cast<void*>(&FakeAdapter::GetParent);
    FakeAdapter adapter{adapter_vt, &factory};

    // IDXGIDevice inherits IDXGIObject: slot 7 is GetAdapter.
    void* device_vt[12]{};
    device_vt[2] = reinterpret_cast<void*>(&ReleaseFake);
    device_vt[7] = reinterpret_cast<void*>(&FakeDxgiDevice::GetAdapter);
    FakeDxgiDevice device{device_vt, &adapter};

    // IDXGISwapChain inherits IDXGIDeviceSubObject: slot 7 is GetDevice.
    void* sc_vt[18]{};
    sc_vt[2] = reinterpret_cast<void*>(&ReleaseFake);
    sc_vt[7] = reinterpret_cast<void*>(&FakeSwapChain::GetDevice);
    FakeSwapChain sc{sc_vt, &device};

    FlipModel_CheckTearingSupport(&sc); // transient GetParent failure
    CHECK(adapter.calls == 1 && factory.calls == 0);
    adapter.result = missing ? E_NOINTERFACE : S_OK;
    if (probe) FlipModel_ProbeTearingSupport();
    FlipModel_CheckTearingSupport(&sc);
    FlipModel_CheckTearingSupport(&sc);
    FlipModel_ProbeTearingSupport();
    CHECK(create_calls == (probe ? 1u : 0u));
    CHECK(adapter.calls == (probe ? 1u : 2u));
    if (missing || probe)
        CHECK(factory.calls == 0);
    else
        CHECK(factory.calls == 1);
    CHECK(releases == 2 * adapter.calls + factory.calls);

    // Native FLIP_DISCARD without ALLOW_TEARING stays untouched (fullscreen kept).
    Desc native{DXGI_SWAP_EFFECT_FLIP_DISCARD, 0, 2, true};
    if (supported) {
        CHECK(Upgrade(&native));
        CHECK(native.flags == kAllowTearing && !native.fullscreen && FlipModel_WasApplied());
        return;
    }
    CHECK(!Upgrade(&native));
    CHECK(native.flags == 0 && native.fullscreen && !FlipModel_WasApplied());

    // DISCARD still upgrades to FLIP_DISCARD, without adding ALLOW_TEARING.
    Desc upgraded{DXGI_SWAP_EFFECT_DISCARD, 0x2, 1, true};
    CHECK(Upgrade(&upgraded));
    CHECK(upgraded.swap_effect == DXGI_SWAP_EFFECT_FLIP_DISCARD);
    CHECK(upgraded.buffers == 2 && upgraded.flags == 0x2 && !upgraded.fullscreen);
    CHECK(FlipModel_WasApplied());
}

}  // namespace

int main(int argc, char** argv) {
    // Each definitive result lasts for the module lifetime. Isolate cases
    // without adding a production reset path.
    if (argc == 2) {
        TestTearing(!std::strcmp(argv[1], "supported"), !std::strcmp(argv[1], "missing"),
                    !std::strcmp(argv[1], "probe"));
        return 0;
    }
    TestBorderlessTransition();
    TestOffLeavesEverySwapEffect();
    TestBitbltUpgrades();
    TestFlipSequentialUpgrades();  // before the FLIP_DISCARD case: native status is sticky
    TestFlipDiscardIsNative();
    TestD3D12();
    TestIncompatibleBackbuffersSkipped();
    TestTearing(false, false, false);
    CHECK(_spawnl(_P_WAIT, argv[0], "flip_model", "supported", nullptr) == 0);
    CHECK(_spawnl(_P_WAIT, argv[0], "flip_model", "missing", nullptr) == 0);
    CHECK(_spawnl(_P_WAIT, argv[0], "flip_model", "probe", nullptr) == 0);
    std::puts("flip_model: all tests passed");
    return 0;
}
