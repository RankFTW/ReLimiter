// Compiles the real production src/ngx_hooks.cpp so test_fg_lifecycle exercises
// actual Hook_D3D12_CreateFeature / Hook_D3D11_CreateFeature and generation-gated
// NGXHooks_IsFGCreated / NGXHooks_InFGCreateCooldown / NGXHooks_ClearFGCreated.
#include "../src/ngx_hooks.cpp"
#include "test_fg_lifecycle.h"

#include <condition_variable>
#include <mutex>

namespace fg_lifecycle_test {
namespace {

std::mutex s_gate_mutex;
std::condition_variable s_gate_cv;
bool s_gate_enabled = false;
bool s_gate_entered = false;
bool s_gate_released = false;

std::atomic<unsigned int> s_ngx_result{1};
std::atomic<void*> s_ngx_handle{nullptr};
std::atomic<bool> s_ngx_throw_seh{false};

NVSDK_NGX_Result __cdecl FakeNgxCreate(
    void*, unsigned int, void*, NVSDK_NGX_Handle** out_handle) {
    {
        std::unique_lock<std::mutex> lock(s_gate_mutex);
        if (s_gate_enabled) {
            s_gate_entered = true;
            s_gate_cv.notify_all();
            s_gate_cv.wait(lock, [] { return s_gate_released; });
        }
    }
    if (s_ngx_throw_seh.load(std::memory_order_acquire)) {
        RaiseException(0xE0000001u, 0, 0, nullptr);
    }
    if (out_handle) {
        *out_handle = reinterpret_cast<NVSDK_NGX_Handle*>(
            s_ngx_handle.load(std::memory_order_acquire));
    }
    return s_ngx_result.load(std::memory_order_acquire);
}

} // namespace

void Ngx_InstallFakeOriginals() {
    s_orig_d3d12_create.store(&FakeNgxCreate, std::memory_order_release);
    s_orig_d3d11_create.store(&FakeNgxCreate, std::memory_order_release);
}

void Ngx_SetBehavior(unsigned int result, void* handle_value, bool throw_seh) {
    s_ngx_result.store(result, std::memory_order_release);
    s_ngx_handle.store(handle_value, std::memory_order_release);
    s_ngx_throw_seh.store(throw_seh, std::memory_order_release);
}

void Ngx_EnableBlockingGate() {
    std::lock_guard<std::mutex> lock(s_gate_mutex);
    s_gate_enabled = true;
    s_gate_entered = false;
    s_gate_released = false;
}

void Ngx_WaitUntilEnteredOriginal() {
    std::unique_lock<std::mutex> lock(s_gate_mutex);
    s_gate_cv.wait(lock, [] { return s_gate_entered; });
}

void Ngx_ReleaseBlockingGate() {
    std::lock_guard<std::mutex> lock(s_gate_mutex);
    s_gate_released = true;
    s_gate_enabled = false;
    s_gate_cv.notify_all();
}

unsigned int Ngx_CallD3D12Create(unsigned int feature, void** out_handle) {
    NVSDK_NGX_Handle* handle = nullptr;
    const NVSDK_NGX_Result res = Hook_D3D12_CreateFeature(
        nullptr, feature, nullptr, out_handle ? &handle : nullptr);
    if (out_handle) *out_handle = handle;
    return res;
}

unsigned int Ngx_CallD3D11Create(unsigned int feature, void** out_handle) {
    NVSDK_NGX_Handle* handle = nullptr;
    const NVSDK_NGX_Result res = Hook_D3D11_CreateFeature(
        nullptr, feature, nullptr, out_handle ? &handle : nullptr);
    if (out_handle) *out_handle = handle;
    return res;
}

} // namespace fg_lifecycle_test
