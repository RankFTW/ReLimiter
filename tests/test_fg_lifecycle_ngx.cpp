// Compiles the real production src/ngx_hooks.cpp so test_fg_lifecycle exercises
// actual role-templated CreateFeature / EvaluateFeature hooks, RR detection,
// split-module / late-dispatcher installation, and generation-gated FG state.
#include "../src/ngx_hooks.cpp"
#include "test_fg_lifecycle.h"

#include <condition_variable>
#include <cstring>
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

// Fake NVSDK_NGX_Parameter with vtable slots [11] (GetI) and [12] (GetUI).
struct FakeNgxParamObject {
    void** vtable = nullptr;
    const FakeNgxParamMap* map = nullptr;
};

NVSDK_NGX_Result __cdecl FakeParamGetI(void* self, const char* name, int* out) {
    if (!self || !name || !out) return 0xBAD00000u;
    const auto* obj = static_cast<const FakeNgxParamObject*>(self);
    if (!obj->map || !obj->map->i) return 0xBAD00005u;
    for (size_t idx = 0; idx < obj->map->i_count; ++idx) {
        if (obj->map->i[idx].key && std::strcmp(obj->map->i[idx].key, name) == 0) {
            *out = obj->map->i[idx].value;
            return 0x1u;
        }
    }
    return 0xBAD00005u;
}

NVSDK_NGX_Result __cdecl FakeParamGetUI(void* self, const char* name, unsigned int* out) {
    if (!self || !name || !out) return 0xBAD00000u;
    const auto* obj = static_cast<const FakeNgxParamObject*>(self);
    if (!obj->map || !obj->map->ui) return 0xBAD00005u;
    for (size_t idx = 0; idx < obj->map->ui_count; ++idx) {
        if (obj->map->ui[idx].key && std::strcmp(obj->map->ui[idx].key, name) == 0) {
            *out = obj->map->ui[idx].value;
            return 0x1u;
        }
    }
    return 0xBAD00005u;
}

void* s_fake_param_vtable[13] = {
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr,
    reinterpret_cast<void*>(&FakeParamGetI),
    reinterpret_cast<void*>(&FakeParamGetUI),
};

FakeNgxParamObject MakeParamObject(const FakeNgxParamMap* map) {
    FakeNgxParamObject obj{};
    obj.vtable = s_fake_param_vtable;
    obj.map = map;
    return obj;
}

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

NVSDK_NGX_Result __cdecl FakeNgxEval(void*, void*, void*, void*) {
    return 0x1u;
}

// ── Split-module / late-dispatcher fake module registry ──
int s_mod_disp_tag = 0;
int s_mod_sr_tag = 0;
int s_mod_rr_tag = 0;

bool s_has_disp = false;
bool s_has_sr = false;
bool s_has_rr = false;
bool s_disp_aliases_sr = false;
bool s_nested_forward = false;
bool s_in_nested_create_forward = false;

size_t s_create_hook_calls = 0;
size_t s_remove_hook_calls = 0;
size_t s_pin_target_calls = 0;
int s_outer_create_calls = 0;
int s_inner_create_calls = 0;
int s_outer_eval_calls = 0;
int s_inner_eval_calls = 0;

int s_inner_sr_handle_dummy = 0x51;
void* s_installed_disp_create_detour = nullptr;
void* s_installed_disp_eval_detour = nullptr;
void* s_installed_sr_create_detour = nullptr;
void* s_installed_sr_eval_detour = nullptr;

NVSDK_NGX_Result __cdecl FakeLeafCreate(void*, unsigned int, void*, NVSDK_NGX_Handle** out_handle) {
    ++s_inner_create_calls;
    if (out_handle) {
        if (s_in_nested_create_forward) {
            *out_handle = reinterpret_cast<NVSDK_NGX_Handle*>(&s_inner_sr_handle_dummy);
        } else {
            *out_handle = reinterpret_cast<NVSDK_NGX_Handle*>(
                s_ngx_handle.load(std::memory_order_acquire));
        }
    }
    return s_ngx_result.load(std::memory_order_acquire);
}

NVSDK_NGX_Result __cdecl FakeLeafEval(void*, void*, void*, void*) {
    ++s_inner_eval_calls;
    return 0x1u;
}

NVSDK_NGX_Result __cdecl FakeDispCreate(
    void* cmd_list, unsigned int /*feature*/, void* /*params*/, NVSDK_NGX_Handle** out_handle) {
    ++s_outer_create_calls;
    if (s_nested_forward && s_installed_sr_create_detour) {
        static const FakeNgxParamMap::UIEntry inner_ui[] = {
            { "Width", 1280u }, { "Height", 720u },
            { "OutWidth", 1920u }, { "OutHeight", 1080u },
        };
        static const FakeNgxParamMap::IEntry inner_i[] = {
            { "PerfQualityValue", 1 },
            { "DLSS.Hint.Render.Preset.Balanced", 11 },
        };
        static const FakeNgxParamMap inner_params{ inner_ui, 4, inner_i, 2 };
        FakeNgxParamObject inner_obj = MakeParamObject(&inner_params);
        NVSDK_NGX_Handle* inner_handle = nullptr;
        auto inner_fn = reinterpret_cast<NGX_D3D12_CreateFeature_fn>(s_installed_sr_create_detour);
        // Simulate _nvngx.dll calling into an already-hooked nvngx_dlss.dll with SR feature=1
        // and distinct SR params/handle so removing t_ngx_create_depth breaks the outer RR state.
        s_in_nested_create_forward = true;
        (void)inner_fn(cmd_list, NGX_Feature_SuperSampling, &inner_obj, &inner_handle);
        s_in_nested_create_forward = false;
    }
    if (out_handle) {
        *out_handle = reinterpret_cast<NVSDK_NGX_Handle*>(
            s_ngx_handle.load(std::memory_order_acquire));
    }
    return s_ngx_result.load(std::memory_order_acquire);
}

NVSDK_NGX_Result __cdecl FakeDispEval(
    void* cmd_list, void* handle, void* /*params*/, void* cb) {
    ++s_outer_eval_calls;
    if (s_nested_forward && s_installed_sr_eval_detour) {
        static const FakeNgxParamMap::UIEntry poison_ui[] = {
            { "DLSS.Render.Subrect.Dimensions.Width", 1280u },
            { "DLSS.Render.Subrect.Dimensions.Height", 720u },
            { "OutWidth", 1920u }, { "OutHeight", 1080u },
        };
        static const FakeNgxParamMap::IEntry poison_i[] = {
            { "PerfQualityValue", 0 },
        };
        static const FakeNgxParamMap poison_params{ poison_ui, 3, poison_i, 1 };
        FakeNgxParamObject poison_obj = MakeParamObject(&poison_params);
        auto inner_fn = reinterpret_cast<NGX_D3D12_EvaluateFeature_fn>(s_installed_sr_eval_detour);
        // Pass the live handle with poisoned dims/quality so removing t_ngx_eval_depth
        // overwrites the tracked RR state.
        (void)inner_fn(cmd_list, handle, &poison_obj, cb);
    }
    return 0x1u;
}

// Unique dummy addresses for the 3 roles x 4 slots.
int s_disp_d3d12_c = 0, s_disp_d3d12_e = 0, s_disp_d3d11_c = 0, s_disp_d3d11_e = 0;
int s_sr_d3d12_c = 0, s_sr_d3d12_e = 0, s_sr_d3d11_c = 0, s_sr_d3d11_e = 0;
int s_rr_d3d12_c = 0, s_rr_d3d12_e = 0, s_rr_d3d11_c = 0, s_rr_d3d11_e = 0;

HMODULE FakeGetModule(const wchar_t* name) {
    if (!name) return nullptr;
    if (s_has_disp && std::wcscmp(name, L"_nvngx.dll") == 0)
        return reinterpret_cast<HMODULE>(&s_mod_disp_tag);
    if (s_has_sr && std::wcscmp(name, L"nvngx_dlss.dll") == 0)
        return reinterpret_cast<HMODULE>(&s_mod_sr_tag);
    if (s_has_rr && std::wcscmp(name, L"nvngx_dlssd.dll") == 0)
        return reinterpret_cast<HMODULE>(&s_mod_rr_tag);
    return nullptr;
}

void* FakeGetProc(HMODULE mod, const char* fn) {
    if (!mod || !fn) return nullptr;
    const bool is_disp = (mod == reinterpret_cast<HMODULE>(&s_mod_disp_tag));
    const bool is_sr = (mod == reinterpret_cast<HMODULE>(&s_mod_sr_tag));
    const bool is_rr = (mod == reinterpret_cast<HMODULE>(&s_mod_rr_tag));
    const bool treat_as_sr = is_sr || (is_disp && s_disp_aliases_sr);

    if (std::strcmp(fn, "NVSDK_NGX_D3D12_CreateFeature") == 0) {
        if (treat_as_sr) return &s_sr_d3d12_c;
        if (is_disp) return &s_disp_d3d12_c;
        if (is_rr) return &s_rr_d3d12_c;
    } else if (std::strcmp(fn, "NVSDK_NGX_D3D12_EvaluateFeature") == 0) {
        if (treat_as_sr) return &s_sr_d3d12_e;
        if (is_disp) return &s_disp_d3d12_e;
        if (is_rr) return &s_rr_d3d12_e;
    } else if (std::strcmp(fn, "NVSDK_NGX_D3D11_CreateFeature") == 0) {
        if (treat_as_sr) return &s_sr_d3d11_c;
        if (is_disp) return &s_disp_d3d11_c;
        if (is_rr) return &s_rr_d3d11_c;
    } else if (std::strcmp(fn, "NVSDK_NGX_D3D11_EvaluateFeature") == 0) {
        if (treat_as_sr) return &s_sr_d3d11_e;
        if (is_disp) return &s_disp_d3d11_e;
        if (is_rr) return &s_rr_d3d11_e;
    }
    return nullptr;
}

void FakeFreeModule(HMODULE) {}

} // namespace

void Ngx_InstallFakeOriginals() {
    const size_t disp = static_cast<size_t>(NGXHookRole::Dispatcher);
    s_orig_d3d12_create[disp].store(&FakeNgxCreate, std::memory_order_release);
    s_orig_d3d12_eval[disp].store(&FakeNgxEval, std::memory_order_release);
    s_orig_d3d11_create[disp].store(&FakeNgxCreate, std::memory_order_release);
    s_orig_d3d11_eval[disp].store(&FakeNgxEval, std::memory_order_release);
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
    const NVSDK_NGX_Result res = Hook_D3D12_Create_Role<NGXHookRole::Dispatcher>(
        nullptr, feature, nullptr, out_handle ? &handle : nullptr);
    if (out_handle) *out_handle = handle;
    return res;
}

unsigned int Ngx_CallD3D11Create(unsigned int feature, void** out_handle) {
    NVSDK_NGX_Handle* handle = nullptr;
    const NVSDK_NGX_Result res = Hook_D3D11_Create_Role<NGXHookRole::Dispatcher>(
        nullptr, feature, nullptr, out_handle ? &handle : nullptr);
    if (out_handle) *out_handle = handle;
    return res;
}

void Ngx_ResetAllState() {
    Ngx_ClearTestModules();
    s_nested_forward = false;
    s_in_nested_create_forward = false;
    s_installed_disp_create_detour = nullptr;
    s_installed_disp_eval_detour = nullptr;
    s_installed_sr_create_detour = nullptr;
    s_installed_sr_eval_detour = nullptr;
    s_create_hook_calls = 0;
    s_remove_hook_calls = 0;
    s_pin_target_calls = 0;
    Ngx_ResetCallCounters();
    (void)NGXHooks_Shutdown();
    for (size_t r = 0; r < kRoleCount; ++r) {
        s_orig_d3d12_create[r].store(nullptr, std::memory_order_release);
        s_orig_d3d12_eval[r].store(nullptr, std::memory_order_release);
        s_orig_d3d11_create[r].store(nullptr, std::memory_order_release);
        s_orig_d3d11_eval[r].store(nullptr, std::memory_order_release);
    }
    NGXHooks_ClearFGCreated();
}

unsigned int Ngx_CallD3D12CreateWithParams(
    unsigned int feature, const FakeNgxParamMap* params, void** out_handle) {
    FakeNgxParamObject obj = MakeParamObject(params);
    NVSDK_NGX_Handle* handle = nullptr;
    const NVSDK_NGX_Result res = Hook_D3D12_Create_Role<NGXHookRole::Dispatcher>(
        nullptr, feature, params ? &obj : nullptr, out_handle ? &handle : nullptr);
    if (out_handle) *out_handle = handle;
    return res;
}

unsigned int Ngx_CallD3D12Eval(void* handle, const FakeNgxParamMap* params) {
    FakeNgxParamObject obj = MakeParamObject(params);
    return Hook_D3D12_Eval_Role<NGXHookRole::Dispatcher>(
        nullptr, handle, params ? &obj : nullptr, nullptr);
}

int Ngx_StubCreateHook(void* target, void* detour, void** out_trampoline) {
    ++s_create_hook_calls;
    if (out_trampoline) {
        if (target == &s_disp_d3d12_c) {
            s_installed_disp_create_detour = detour;
            *out_trampoline = reinterpret_cast<void*>(&FakeDispCreate);
        } else if (target == &s_disp_d3d12_e) {
            s_installed_disp_eval_detour = detour;
            *out_trampoline = reinterpret_cast<void*>(&FakeDispEval);
        } else if (target == &s_sr_d3d12_c) {
            s_installed_sr_create_detour = detour;
            *out_trampoline = reinterpret_cast<void*>(&FakeLeafCreate);
        } else if (target == &s_sr_d3d12_e) {
            s_installed_sr_eval_detour = detour;
            *out_trampoline = reinterpret_cast<void*>(&FakeLeafEval);
        } else if (target == &s_rr_d3d12_c || target == &s_disp_d3d11_c ||
                   target == &s_sr_d3d11_c || target == &s_rr_d3d11_c) {
            *out_trampoline = reinterpret_cast<void*>(&FakeLeafCreate);
        } else {
            *out_trampoline = reinterpret_cast<void*>(&FakeLeafEval);
        }
    }
    return MH_OK;
}

int Ngx_StubRemoveHook(void*) {
    ++s_remove_hook_calls;
    return MH_OK;
}

void Ngx_SetTestModules(
    bool has_dispatcher,
    bool has_sr,
    bool has_rr,
    bool dispatcher_aliases_sr) {
    s_has_disp = has_dispatcher;
    s_has_sr = has_sr;
    s_has_rr = has_rr;
    s_disp_aliases_sr = dispatcher_aliases_sr;
    s_test_get_module = &FakeGetModule;
    s_test_get_proc = &FakeGetProc;
    s_test_free_module = &FakeFreeModule;
}

void Ngx_ClearTestModules() {
    s_has_disp = false;
    s_has_sr = false;
    s_has_rr = false;
    s_disp_aliases_sr = false;
    s_test_get_module = nullptr;
    s_test_get_proc = nullptr;
    s_test_free_module = nullptr;
}

void Ngx_EnableNestedDispatcherForward(bool enable) {
    s_nested_forward = enable;
}

void Ngx_RecordPinTargetCall() {
    ++s_pin_target_calls;
}

NgxHookCounts Ngx_GetHookCounts() {
    NgxHookCounts c{};
    c.hook_count = s_hook_count;
    c.create_hook_calls = s_create_hook_calls;
    c.remove_hook_calls = s_remove_hook_calls;
    c.pin_target_calls = s_pin_target_calls;
    c.dispatcher_installed = NGXHooks_HasInstalled();
    c.sr_role_d3d12_published =
        s_orig_d3d12_create[static_cast<size_t>(NGXHookRole::SR)].load(std::memory_order_acquire) != nullptr;
    c.rr_role_d3d12_published =
        s_orig_d3d12_create[static_cast<size_t>(NGXHookRole::RR)].load(std::memory_order_acquire) != nullptr;
    c.disp_role_d3d12_published =
        s_orig_d3d12_create[static_cast<size_t>(NGXHookRole::Dispatcher)].load(std::memory_order_acquire) != nullptr;
    return c;
}

int Ngx_GetOuterCreateCalls() { return s_outer_create_calls; }
int Ngx_GetInnerCreateCalls() { return s_inner_create_calls; }
int Ngx_GetOuterEvalCalls() { return s_outer_eval_calls; }
int Ngx_GetInnerEvalCalls() { return s_inner_eval_calls; }

void Ngx_ResetCallCounters() {
    s_outer_create_calls = 0;
    s_inner_create_calls = 0;
    s_outer_eval_calls = 0;
    s_inner_eval_calls = 0;
}

unsigned int Ngx_InvokeInstalledDispatcherCreate(
    unsigned int feature, const FakeNgxParamMap* params, void** out_handle) {
    if (!s_installed_disp_create_detour) return 0xBAD00000u;
    FakeNgxParamObject obj = MakeParamObject(params);
    NVSDK_NGX_Handle* handle = nullptr;
    auto fn = reinterpret_cast<NGX_D3D12_CreateFeature_fn>(s_installed_disp_create_detour);
    const NVSDK_NGX_Result res = fn(nullptr, feature, params ? &obj : nullptr, out_handle ? &handle : nullptr);
    if (out_handle) *out_handle = handle;
    return res;
}

unsigned int Ngx_InvokeInstalledDispatcherEval(
    void* handle, const FakeNgxParamMap* params) {
    if (!s_installed_disp_eval_detour) return 0xBAD00000u;
    FakeNgxParamObject obj = MakeParamObject(params);
    auto fn = reinterpret_cast<NGX_D3D12_EvaluateFeature_fn>(s_installed_disp_eval_detour);
    return fn(nullptr, handle, params ? &obj : nullptr, nullptr);
}

} // namespace fg_lifecycle_test
