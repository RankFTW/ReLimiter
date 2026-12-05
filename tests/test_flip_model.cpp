// Production flip_model.cpp tests (C++17, Windows): which DX11 and D3D12 swap effects the Flip
// Model Override replaces with FLIP_DISCARD, the buffer count, tearing flag and fullscreen state it
// writes back, and its Active/Native status. They do not create a swapchain, check the factory's
// tearing support, or prove that a game runs with the upgraded descriptor; that needs a live game.
#include "flip_model.h"
#include "config.h"
#include "logger.h"

#include <Windows.h>
#include <dxgi.h>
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

bool Upgrade(Desc* d) {
    return FlipModel_TryUpgrade(d->swap_effect, d->flags, d->buffers, d->fullscreen);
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

}  // namespace

int main() {
    TestOffLeavesEverySwapEffect();
    TestBitbltUpgrades();
    TestFlipSequentialUpgrades();  // before the FLIP_DISCARD case: native status is sticky
    TestFlipDiscardIsNative();
    TestD3D12();
    std::puts("flip_model: all tests passed");
    return 0;
}
