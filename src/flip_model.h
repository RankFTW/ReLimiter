#pragma once

#include <atomic>
#include <cstdint>

// Creation intent follows the creating thread. A later fullscreen request or
// resize may arrive on another thread, so blocked DXGI identities are shared.
class BorderlessTransitionTracker {
public:
    struct Pending {
        void* window = nullptr;
        bool allow_resize = false;
        bool fake = false;

        void OnCreate(void* target, bool d3d9, bool blocked) noexcept {
            window = target;
            allow_resize = d3d9 && blocked; // D3D9 enters fullscreen via Reset.
            fake = blocked;
        }
    };

    bool OnInit(Pending* pending, bool resize, const void* dxgi_chain, void* window) noexcept {
        const Pending request = *pending;
        *pending = {};
        if (!resize) Forget(dxgi_chain);
        if (!window || window != request.window || (resize && !request.allow_resize)) return false;
        if (dxgi_chain && request.fake) Remember(dxgi_chain);
        return true;
    }

    void OnDestroy(const void* chain, bool resize) noexcept {
        if (!resize) Forget(chain);
    }

    template<class IsWindowed>
    bool OnFullscreen(const void* dxgi_chain, bool fullscreen, bool fake, IsWindowed is_windowed) noexcept {
        if (!fullscreen || !fake) {
            Forget(dxgi_chain);
            return false;
        }
        if (!dxgi_chain) return true;
        for (auto& slot : blocked_)
            if (slot.load() == dxgi_chain) return true;
        // ReShade reports the current state after ResizeBuffers too. A real
        // exclusive chain must remain under DXGI's control.
        if (!is_windowed()) return false;
        Remember(dxgi_chain);
        return true;
    }

private:
    // If full, unknown chains still use the native windowed check.
    std::atomic<const void*> blocked_[16]{};

    void Remember(const void* chain) noexcept {
        for (auto& slot : blocked_) {
            const void* empty = nullptr;
            if (slot.compare_exchange_strong(empty, chain) || empty == chain) return;
        }
    }

    void Forget(const void* chain) noexcept {
        if (!chain) return;
        for (auto& slot : blocked_) {
            const void* expected = chain;
            slot.compare_exchange_strong(expected, nullptr);
        }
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
