#pragma once

#include <cstdint>

// ReShade dispatches create_swapchain for ResizeBuffers too. Only init_swapchain
// identifies a successful creation. DXGI then reports the current fullscreen
// state through the same event used for explicit SetFullscreenState requests.
struct BorderlessTransition {
    void* requested_window = nullptr;
    const void* resize_notification = nullptr;

    bool OnInit(bool resize, const void* dxgi_chain, void* window) noexcept {
        resize_notification = resize ? dxgi_chain : nullptr;
        const bool apply = !resize && window && window == requested_window;
        requested_window = nullptr;
        return apply;
    }

    bool ConsumeResizeNotification(const void* chain) noexcept {
        if (!chain || chain != resize_notification) return false;
        resize_notification = nullptr;
        return true;
    }
};

// Flip model override — forces DX11 bitblt and FLIP_SEQUENTIAL swapchains to
// FLIP_DISCARD to enable true VRR operation and eliminate DWM composition latency,
// and D3D12 FLIP_SEQUENTIAL swapchains to FLIP_DISCARD.

// DX11: attempt to upgrade a bitblt or FLIP_SEQUENTIAL swapchain descriptor to FLIP_DISCARD.
// A FLIP_DISCARD swapchain only gets the ALLOW_TEARING flag added when it lacks it.
// Called from the ReShade create_swapchain event before the swapchain is created.
// Parameters are the raw DXGI_SWAP_EFFECT and DXGI_SWAP_CHAIN_FLAG values
// from the swapchain descriptor.
//
// Returns true if the descriptor was modified (caller should apply changes).
bool FlipModel_TryUpgrade(uint32_t& swap_effect, uint32_t& flags,
                           uint32_t& buffer_count, bool& fullscreen_state,
                           uint32_t samples = 1, bool is_srgb = false);

// D3D12: upgrade a FLIP_SEQUENTIAL swapchain descriptor to FLIP_DISCARD.
// Changes the swap effect only; flags, buffer count and fullscreen state are left
// as the game set them. Returns true if the descriptor was modified.
bool FlipModel_TryUpgradeD3D12(uint32_t& swap_effect);

// Returns true if the last swapchain creation was upgraded to FLIP_DISCARD
// (or had ALLOW_TEARING added).
bool FlipModel_WasApplied();

// Returns true if the game's swapchain was already using FLIP_DISCARD natively
// (no swap effect upgrade was needed). Useful for status display.
bool FlipModel_IsNativeFlip();

// Probe whether the DXGI factory supports ALLOW_TEARING without a swapchain.
// Called from D3D11 create_swapchain before ReShade enters the DXGI runtime.
void FlipModel_ProbeTearingSupport();

// Check if the DXGI factory supports ALLOW_TEARING.
// Must be called with a valid IDXGISwapChain* after swapchain creation.
void FlipModel_CheckTearingSupport(void* native_swapchain);
