#pragma once

#include <cstdint>

// DX11 flip model override — forces bitblt and FLIP_SEQUENTIAL swapchains to
// FLIP_DISCARD to enable true VRR operation and eliminate DWM composition latency.

// Attempt to upgrade a bitblt or FLIP_SEQUENTIAL swapchain descriptor to FLIP_DISCARD.
// A FLIP_DISCARD swapchain only gets the ALLOW_TEARING flag added when it lacks it.
// Called from the ReShade create_swapchain event before the swapchain is created.
// Parameters are the raw DXGI_SWAP_EFFECT and DXGI_SWAP_CHAIN_FLAG values
// from the swapchain descriptor.
//
// Returns true if the descriptor was modified (caller should apply changes).
bool FlipModel_TryUpgrade(uint32_t& swap_effect, uint32_t& flags,
                           uint32_t& buffer_count, bool& fullscreen_state);

// Returns true if the last swapchain creation was upgraded to FLIP_DISCARD
// (or had ALLOW_TEARING added).
bool FlipModel_WasApplied();

// Returns true if the game's swapchain was already using FLIP_DISCARD natively
// (no swap effect upgrade was needed). Useful for status display.
bool FlipModel_IsNativeFlip();

// Check if the DXGI factory supports ALLOW_TEARING.
// Must be called with a valid IDXGISwapChain* after swapchain creation.
void FlipModel_CheckTearingSupport(void* native_swapchain);
