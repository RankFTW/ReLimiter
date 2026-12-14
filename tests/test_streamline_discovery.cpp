// Actual public resolver implementation; no plugin function is invoked.
#include "../src/streamline_discovery.cpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); std::abort(); } } while (0)
static bool stopping = false, pin_ok = true;
static unsigned resolves = 0, pins = 0, revision_calls = 0, boundaries = 0, implementation = 0, switch_at = 0;
static int options_result = 0, state_result = 0;
static void* published = nullptr;
bool RuntimeLifecycle_IsStopping() noexcept { return stopping; }
bool Hooks_PinTargetModule(void*) noexcept { ++pins; return pin_ok; }
void Log_Write(LogLevel, const char*, ...) {}
void StreamlineQueue_SetFeatureModule(void* options, void*) noexcept { ++revision_calls; published = options; }
void StreamlineHandoff_Boundary(const StreamlineBoundaryEvidence&) noexcept { ++boundaries; }
static int __cdecl Resolve(uint32_t feature, const char* name, void** output) {
    CHECK(feature == 1000); ++resolves;
    const bool is_options = !std::strcmp(name, "slDLSSGSetOptions");
    const bool is_state = !std::strcmp(name, "slDLSSGGetState");
    CHECK(is_options || is_state);
    if (switch_at && resolves >= switch_at) implementation = 1;
    *output = reinterpret_cast<void*>(uintptr_t{100} + implementation * 2 + (is_state ? 1 : 0));
    return is_options ? options_result : state_result;
}
int main() {
    const auto module = GetModuleHandleW(nullptr);
    CHECK(!StreamlineDiscovery_HasDlssG());
    // Both entry points fail -> unavailable, HasDlssG stays false.
    options_result = -1; state_result = -1;
    CHECK(!StreamlineDiscovery_Resolve(module,Resolve).set_options && !published && pins == 0 && revision_calls == 1);
    CHECK(!StreamlineDiscovery_HasDlssG());
    StreamlineDiscovery_Resolve(module,Resolve); CHECK(revision_calls == 1 && !StreamlineDiscovery_HasDlssG());
    // Partial GetState-only wrapper must NOT arm HasDlssG capability.
    options_result = -1; state_result = 0;
    {
        const auto partial = StreamlineDiscovery_Resolve(module, Resolve);
        CHECK(!partial.set_options && partial.get_state == reinterpret_cast<void*>(101));
    }
    CHECK(pins == 1 && revision_calls == 2 && !published && !StreamlineDiscovery_HasDlssG());
    // SetOptions-only resolution arms HasDlssG (matches HookStreamlinePCL readiness).
    options_result = 0; state_result = -1;
    {
        const auto opts_only = StreamlineDiscovery_Resolve(module, Resolve);
        CHECK(opts_only.set_options == reinterpret_cast<void*>(100) && !opts_only.get_state);
    }
    CHECK(pins == 2 && revision_calls == 3 && published == reinterpret_cast<void*>(100) && StreamlineDiscovery_HasDlssG());
    // Both SetOptions and GetState succeed.
    options_result = 0; state_result = 0;
    CHECK(StreamlineDiscovery_Resolve(module,Resolve).set_options == reinterpret_cast<void*>(100));
    CHECK(pins == 4 && revision_calls == 4 && published == reinterpret_cast<void*>(100) && StreamlineDiscovery_HasDlssG());
    StreamlineDiscovery_Resolve(module,Resolve); CHECK(pins == 4 && revision_calls == 4 && StreamlineDiscovery_HasDlssG());
    implementation = 1;
    StreamlineDiscovery_Resolve(module,Resolve); CHECK(revision_calls == 5 && published == reinterpret_cast<void*>(102) && StreamlineDiscovery_HasDlssG());
    implementation = 0; pin_ok = false;
    CHECK(StreamlineDiscovery_Resolve(module,Resolve).options_result == -2 && !published && !StreamlineDiscovery_HasDlssG());
    pin_ok = true; switch_at = resolves + 3;
    CHECK(StreamlineDiscovery_Resolve(module,Resolve).options_result == -2 && !StreamlineDiscovery_HasDlssG());
    switch_at = 0;
    CHECK(StreamlineDiscovery_Resolve(module,Resolve).set_options == reinterpret_cast<void*>(102) && StreamlineDiscovery_HasDlssG());
    // No process budget, dedup, QI, stacks or logs can suppress lifecycle updates.
    for (unsigned i = 0; i < 10000; ++i) StreamlineDiscovery_RecordBoundary({StreamlineBoundaryStage::Present,1,2,3});
    StreamlineDiscovery_RecordBoundary({StreamlineBoundaryStage::DestroyQueue,0,2});
    CHECK(boundaries == 10001);
    stopping = true;
    const auto before = resolves;
    CHECK(!StreamlineDiscovery_Resolve(module,Resolve).set_options && resolves == before && StreamlineDiscovery_HasDlssG());
    StreamlineDiscovery_RecordBoundary({}); CHECK(boundaries == 10001);
    std::puts("Streamline resolver/lifecycle tests passed");
}