// Production flip_model.cpp tests (C++17, Windows): which DX11 and D3D12 swap effects the Flip
// Model Override replaces with FLIP_DISCARD, the buffer count, tearing flag and fullscreen state it
// writes back, and its Active/Native status. They do not create a swapchain, check the factory's
// tearing support, or prove that a game runs with the upgraded descriptor; that needs a live game.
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

Config g_config;
void Log_Write(LogLevel, const char*, ...) {}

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

struct FakeFactory5 {
    void** vptr;
    static HRESULT STDMETHODCALLTYPE QI(void*, REFIID, void**) { return E_NOINTERFACE; }
    static ULONG STDMETHODCALLTYPE AddRef(void*) { return 1; }
    static ULONG STDMETHODCALLTYPE Release(void*) { return 1; }
    static HRESULT STDMETHODCALLTYPE Stub() { return E_NOTIMPL; }
    static HRESULT STDMETHODCALLTYPE CheckFeatureSupport(void*, DXGI_FEATURE feature, void* data, UINT size) {
        if (feature != DXGI_FEATURE_PRESENT_ALLOW_TEARING || !data || size < sizeof(BOOL)) return E_INVALIDARG;
        *static_cast<BOOL*>(data) = FALSE;
        return S_OK;
    }
};

struct FakeAdapter {
    void** vptr;
    FakeFactory5* factory;
    static HRESULT STDMETHODCALLTYPE QI(void*, REFIID, void**) { return E_NOINTERFACE; }
    static ULONG STDMETHODCALLTYPE AddRef(void*) { return 1; }
    static ULONG STDMETHODCALLTYPE Release(void*) { return 1; }
    static HRESULT STDMETHODCALLTYPE Stub() { return E_NOTIMPL; }
    static HRESULT STDMETHODCALLTYPE GetParent(void* self, REFIID riid, void** out) {
        if (riid == __uuidof(IDXGIFactory5) && out) {
            *out = static_cast<FakeAdapter*>(self)->factory;
            return S_OK;
        }
        return E_NOINTERFACE;
    }
};

struct FakeDxgiDevice {
    void** vptr;
    FakeAdapter* adapter;
    static HRESULT STDMETHODCALLTYPE QI(void*, REFIID, void**) { return E_NOINTERFACE; }
    static ULONG STDMETHODCALLTYPE AddRef(void*) { return 1; }
    static ULONG STDMETHODCALLTYPE Release(void*) { return 1; }
    static HRESULT STDMETHODCALLTYPE Stub() { return E_NOTIMPL; }
    static HRESULT STDMETHODCALLTYPE GetAdapter(void* self, IDXGIAdapter** out) {
        if (!out) return E_POINTER;
        *out = reinterpret_cast<IDXGIAdapter*>(static_cast<FakeDxgiDevice*>(self)->adapter);
        return S_OK;
    }
};

struct FakeSwapChain {
    void** vptr;
    FakeDxgiDevice* device;
    static HRESULT STDMETHODCALLTYPE QI(void*, REFIID, void**) { return E_NOINTERFACE; }
    static ULONG STDMETHODCALLTYPE AddRef(void*) { return 1; }
    static ULONG STDMETHODCALLTYPE Release(void*) { return 1; }
    static HRESULT STDMETHODCALLTYPE Stub() { return E_NOTIMPL; }
    static HRESULT STDMETHODCALLTYPE GetDevice(void* self, REFIID riid, void** out) {
        if (riid == __uuidof(IDXGIDevice) && out) {
            *out = static_cast<FakeSwapChain*>(self)->device;
            return S_OK;
        }
        return E_NOINTERFACE;
    }
};

void TestUnsupportedTearing() {
    // Nullptr must not latch tearing support as checked.
    FlipModel_CheckTearingSupport(nullptr);
    g_config.flip_model_override = true;
    Desc before_latch{DXGI_SWAP_EFFECT_FLIP_DISCARD, 0, 2, true};
    CHECK(Upgrade(&before_latch));
    CHECK((before_latch.flags & kAllowTearing) != 0 && !before_latch.fullscreen);

    // IDXGIFactory5 vtable: slot 25 is CheckFeatureSupport.
    static void* factory_vt[30];
    for (auto& slot : factory_vt) slot = reinterpret_cast<void*>(&FakeFactory5::Stub);
    factory_vt[0] = reinterpret_cast<void*>(&FakeFactory5::QI);
    factory_vt[1] = reinterpret_cast<void*>(&FakeFactory5::AddRef);
    factory_vt[2] = reinterpret_cast<void*>(&FakeFactory5::Release);
    factory_vt[25] = reinterpret_cast<void*>(&FakeFactory5::CheckFeatureSupport);
    FakeFactory5 factory{factory_vt};

    // IDXGIAdapter inherits IDXGIObject: slot 6 is GetParent.
    static void* adapter_vt[12];
    for (auto& slot : adapter_vt) slot = reinterpret_cast<void*>(&FakeAdapter::Stub);
    adapter_vt[0] = reinterpret_cast<void*>(&FakeAdapter::QI);
    adapter_vt[1] = reinterpret_cast<void*>(&FakeAdapter::AddRef);
    adapter_vt[2] = reinterpret_cast<void*>(&FakeAdapter::Release);
    adapter_vt[6] = reinterpret_cast<void*>(&FakeAdapter::GetParent);
    FakeAdapter adapter{adapter_vt, &factory};

    // IDXGIDevice inherits IDXGIObject: slot 7 is GetAdapter.
    static void* device_vt[12];
    for (auto& slot : device_vt) slot = reinterpret_cast<void*>(&FakeDxgiDevice::Stub);
    device_vt[0] = reinterpret_cast<void*>(&FakeDxgiDevice::QI);
    device_vt[1] = reinterpret_cast<void*>(&FakeDxgiDevice::AddRef);
    device_vt[2] = reinterpret_cast<void*>(&FakeDxgiDevice::Release);
    device_vt[7] = reinterpret_cast<void*>(&FakeDxgiDevice::GetAdapter);
    FakeDxgiDevice device{device_vt, &adapter};

    // IDXGISwapChain inherits IDXGIDeviceSubObject: slot 7 is GetDevice.
    static void* sc_vt[18];
    for (auto& slot : sc_vt) slot = reinterpret_cast<void*>(&FakeSwapChain::Stub);
    sc_vt[0] = reinterpret_cast<void*>(&FakeSwapChain::QI);
    sc_vt[1] = reinterpret_cast<void*>(&FakeSwapChain::AddRef);
    sc_vt[2] = reinterpret_cast<void*>(&FakeSwapChain::Release);
    sc_vt[7] = reinterpret_cast<void*>(&FakeSwapChain::GetDevice);
    FakeSwapChain sc{sc_vt, &device};

    FlipModel_CheckTearingSupport(&sc);

    // Native FLIP_DISCARD without ALLOW_TEARING stays untouched (fullscreen kept).
    Desc native{DXGI_SWAP_EFFECT_FLIP_DISCARD, 0, 2, true};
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

int main() {
    TestOffLeavesEverySwapEffect();
    TestBitbltUpgrades();
    TestFlipSequentialUpgrades();  // before the FLIP_DISCARD case: native status is sticky
    TestFlipDiscardIsNative();
    TestD3D12();
    TestIncompatibleBackbuffersSkipped();
    TestUnsupportedTearing();
    std::puts("flip_model: all tests passed");
    return 0;
}
