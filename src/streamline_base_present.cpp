#include "streamline_base_present.h"
#ifdef _WIN64
#include "streamline_proxy_probe.h"
#include "streamline_gpu_handoff.h"
#include "swapchain_manager.h"
#include "vsync_control.h"
#include "logger.h"
#include <Windows.h>
#include <dxgi1_2.h>
#include <d3d12.h>
#include <atomic>
#include <array>
#include <cstdio>
#include <cwchar>

std::atomic<uint64_t> g_streamline_base_publication{0};

namespace streamline_base_present {
// Even address reuse cannot give a reader a new queue with an old alias: each publication has a unique revision.
std::atomic<uint64_t> base{0}, alias{0}, proxy_id{0}, device{0}, queue{0};
using GetNativeInterface = int(__cdecl*)(void*, void**);
constexpr GUID kStreamlineBase{0xadec44e2, 0x61f0, 0x45c3, {0xad, 0x9f, 0x1b, 0x37, 0x37, 0x92, 0x84, 0xff}};
enum class QueryBaseStatus : uint8_t { Found, NotSupported, Invalid };
GetNativeInterface get_native_override = nullptr; // white-box test seam
std::atomic<ULONGLONG> next_try{0}; // class probe at the ReShade event; proxy identity is checked under the vtable lock
std::atomic<uint64_t> warn_export_proxy{0}, warn_missing_export_proxy{0}, warn_invalid_proxy{0};
std::atomic<uint64_t> warn_not_installed_proxy{0}, warn_not_installed_base{0}, warn_fallback_err_proxy{0};
std::atomic<uint64_t> last_queue_log_object{0}, last_queue_log_game{0}, last_queue_log_chosen{0};
std::atomic<int> warn_fallback_err_code{0};
struct OpenEvent {
    uint64_t native, device, queue;
    bool carried, inside_proxy;
    uint64_t pending;
};
// A missing or migrated finish must not grow the Present thread's storage. The stack contains
// distinct native identities; a new event for an existing identity abandons that event and its children.
struct OpenEvents {
    std::array<OpenEvent, 4> entries{};
    size_t depth = 0;
    size_t Find(uint64_t native) const noexcept {
        for (size_t i = depth; i; --i) if (entries[i - 1].native == native) return i - 1;
        return depth;
    }
    void Truncate(size_t keep) noexcept {
        while (depth > keep) {
            const auto pending = entries[--depth].pending;
            if (pending && VSync_AbandonOutputAlias(pending)) next_try.store(0, std::memory_order_relaxed);
        }
    }
    void Push(const OpenEvent& e) noexcept {
        const auto index = Find(e.native);
        if (index != depth) Truncate(index);
        else if (depth == entries.size()) Truncate(depth - 1);
        entries[depth++] = e;
    }
};
thread_local OpenEvents events{};
uintptr_t ReadWord(uintptr_t address) noexcept {
    __try { return *reinterpret_cast<const uintptr_t*>(address); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void GuardedRelease(IUnknown* object) noexcept {
    if (!object) return;
    __try { object->Release(); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
QueryBaseStatus GuardedQueryBase(IUnknown* object, IUnknown** out) noexcept {
    *out = nullptr;
    if (!object) return QueryBaseStatus::Invalid;
    HRESULT hr = E_FAIL;
    IUnknown* base_obj = nullptr;
    __try { hr = object->QueryInterface(kStreamlineBase, reinterpret_cast<void**>(&base_obj)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return QueryBaseStatus::Invalid; }
    if (hr == S_OK && base_obj) {
        *out = base_obj;
        return QueryBaseStatus::Found;
    }
    if (base_obj) GuardedRelease(base_obj);
    return hr == E_NOINTERFACE ? QueryBaseStatus::NotSupported : QueryBaseStatus::Invalid;
}
int GuardedGetNativeInterface(GetNativeInterface fn, void* proxy, void** out, bool* faulted) noexcept {
    *out = nullptr;
    *faulted = false;
    if (!fn || !proxy) return -1;
    __try { return fn(proxy, out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { *out = nullptr; *faulted = true; return -1; }
}
bool GuardedIsSameQueue(uintptr_t word) noexcept {
    ID3D12CommandQueue* candidate = nullptr;
    __try {
        if (FAILED(reinterpret_cast<IUnknown*>(word)->QueryInterface(
                __uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&candidate))) || !candidate)
            return false;
        const bool same = reinterpret_cast<uintptr_t>(candidate) == word;
        candidate->Release();
        return same;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool OwnedBy(const void* address, HMODULE expected) noexcept {
    if (!address || !expected) return false;
    HMODULE owner = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address), &owner) || !owner)
        return false;
    return owner == expected;
}
void OwnerName(const void* address, char* out, size_t size) noexcept {
    if (!out || !size) return;
    HMODULE owner = nullptr;
    if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(address), &owner) || !owner) {
        std::snprintf(out, size, "unknown");
        return;
    }
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(owner, path, MAX_PATH);
    FreeLibrary(owner);
    if (!len || len >= MAX_PATH) {
        std::snprintf(out, size, "unknown");
        return;
    }
    path[len] = L'\0';
    const wchar_t* name = std::wcsrchr(path, L'\\');
    std::snprintf(out, size, "%ls", name ? name + 1 : path);
}
// Consumes `initial`'s owned COM ref on every exit; returns an owned +1 ref on success.
IUnknown* PeelBaseLayers(IUnknown* initial, uint64_t proxy, uint64_t native, uint32_t* hops_out, bool* invalid_out) noexcept {
    *hops_out = 0;
    *invalid_out = false;
    if (!initial) return nullptr;
    const uint64_t initial_id = reinterpret_cast<uint64_t>(initial);
    if (initial_id == proxy || (native && initial_id == native)) {
        GuardedRelease(initial);
        *invalid_out = true;
        return nullptr;
    }
    constexpr size_t kMaxLayers = 4;
    uint64_t visited[kMaxLayers]{};
    visited[0] = initial_id;
    size_t count = 1;
    IUnknown* current = initial;
    for (;;) {
        IUnknown* next = nullptr;
        const QueryBaseStatus status = GuardedQueryBase(current, &next);
        if (status == QueryBaseStatus::NotSupported) {
            *hops_out = static_cast<uint32_t>(count);
            return current;
        }
        if (status == QueryBaseStatus::Invalid) {
            GuardedRelease(current);
            *invalid_out = true;
            return nullptr;
        }
        const uint64_t next_id = reinterpret_cast<uint64_t>(next);
        bool cycle = next_id == proxy || (native && next_id == native);
        for (size_t i = 0; i < count && !cycle; ++i) cycle = visited[i] == next_id;
        if (cycle || count >= kMaxLayers) {
            GuardedRelease(next);
            GuardedRelease(current);
            *invalid_out = true;
            return nullptr;
        }
        visited[count++] = next_id;
        GuardedRelease(current);
        current = next;
    }
}
// The queue the base swap chain presents on. DXGI keeps it in the swap chain object (GetDevice answers with the device
// only): the pointers in the object's first 4 KB whose vptr is the class vtable of a known D3D12 command queue and that
// answer QueryInterface for ID3D12CommandQueue. One distinct queue is taken; with several, the first that is not the
// game's (ReShade's) queue, logged.
uint64_t FindQueue(uintptr_t object, uint64_t game_queue) noexcept {
    const uintptr_t queue_vptr = ReadWord(static_cast<uintptr_t>(game_queue));
    if (!queue_vptr) return 0;
    uintptr_t found[4]{};
    size_t count = 0;
    for (size_t offset = 0; offset < 0x1000 && count < 4; offset += sizeof(uintptr_t)) {
        const uintptr_t word = ReadWord(object + offset);
        if (!word || (word & 7) || word == object) continue;
        if (ReadWord(word) != queue_vptr) continue;
        bool seen = false;
        for (size_t i = 0; i < count; ++i) seen |= found[i] == word;
        if (seen) continue;
        if (GuardedIsSameQueue(word)) found[count++] = word;
    }
    uint64_t chosen = 0;
    for (size_t i = 0; i < count && !chosen; ++i) if (found[i] != game_queue) chosen = found[i];
    if (!chosen && count) chosen = found[0];
    const uint64_t object_id = static_cast<uint64_t>(object);
    if (last_queue_log_object.load(std::memory_order_relaxed) != object_id ||
        last_queue_log_game.load(std::memory_order_relaxed) != game_queue ||
        last_queue_log_chosen.load(std::memory_order_relaxed) != chosen) {
        last_queue_log_object.store(object_id, std::memory_order_relaxed);
        last_queue_log_game.store(game_queue, std::memory_order_relaxed);
        last_queue_log_chosen.store(chosen, std::memory_order_relaxed);
        LOG_INFO("Streamline base present: queues in base swap chain 0x%llX: %zu (0x%llX 0x%llX 0x%llX 0x%llX), game queue 0x%llX, taken 0x%llX",
            static_cast<unsigned long long>(object), count, static_cast<unsigned long long>(found[0]), static_cast<unsigned long long>(found[1]),
            static_cast<unsigned long long>(found[2]), static_cast<unsigned long long>(found[3]), static_cast<unsigned long long>(game_queue),
            static_cast<unsigned long long>(chosen));
    }
    return chosen;
}
}

void StreamlineBase_PublishLocked(const StreamlineBaseBinding& b) noexcept {
    using namespace streamline_base_present;
    g_streamline_base_publication.store(0, std::memory_order_relaxed);
    if (!b.base) return;
    // A reader that sees ANY new field must also see the invalidation when it rechecks the revision.
    std::atomic_thread_fence(std::memory_order_release);
    base.store(b.base, std::memory_order_relaxed);
    alias.store(b.alias, std::memory_order_relaxed);
    proxy_id.store(b.proxy, std::memory_order_relaxed);
    queue.store(b.queue, std::memory_order_relaxed);
    device.store(b.device, std::memory_order_relaxed);
    g_streamline_base_publication.store(b.revision, std::memory_order_release);
}

StreamlineBaseBinding StreamlineBase_Read(uint64_t publication) noexcept {
    using namespace streamline_base_present;
    std::atomic_thread_fence(std::memory_order_acquire); // pairs with publication of all five fields
    const StreamlineBaseBinding b{base.load(std::memory_order_relaxed), alias.load(std::memory_order_relaxed),
        proxy_id.load(std::memory_order_relaxed), queue.load(std::memory_order_relaxed), device.load(std::memory_order_relaxed), publication};
    std::atomic_thread_fence(std::memory_order_acquire);
    return publication == g_streamline_base_publication.load(std::memory_order_relaxed) ? b : StreamlineBaseBinding{};
}

static uint64_t ReserveProxyForEvent(uint64_t proxy, OutputAliasRefused* refused = nullptr) noexcept {
    using namespace streamline_base_present;
    if (!events.depth || !proxy) return 0;
    auto& event = events.entries[events.depth - 1];
    if (event.inside_proxy) return 0;
    const auto b = StreamlineBase_Current();
    if (b.alias == event.native && b.proxy == proxy) return 0; // steady state needs no lock or clock
    const uint64_t ticket = VSync_BeginOutputAlias(event.native, proxy, GetTickCount64(), refused);
    // Attach the ticket before calling any external code: an intervening event can abandon this resolver too.
    if (ticket) event.pending = ticket;
    return ticket;
}

// The base swap chain of Streamline's proxy `proxy`, which the native swap chain `native` is or wraps: its queue is
// found and its Present entries are put on it. The game's thread, with `proxy` alive (ReShade's present event of a
// native that is the proxy, or the proxy's own Present).
static void Resolve(uint64_t proxy) noexcept {
    using namespace streamline_base_present;
    OutputAliasRefused refused{};
    const uint64_t ticket = ReserveProxyForEvent(proxy, &refused);
    if (!ticket) return;
    const auto& event = events.entries[events.depth - 1];
    const uint64_t native = event.native, native_device = event.device, game_queue = event.queue;

    IUnknown* queried = nullptr;
    bool saw_invalid = false;
    const char* source = "kStreamlineBase";
    const QueryBaseStatus qi_status = GuardedQueryBase(reinterpret_cast<IUnknown*>(static_cast<uintptr_t>(proxy)), &queried);
    if (qi_status == QueryBaseStatus::Invalid) {
        saw_invalid = true;
    } else if (qi_status == QueryBaseStatus::NotSupported) {
        source = "slGetNativeInterface";
        if (get_native_override != nullptr) {
            void* raw = nullptr;
            bool faulted = false;
            const int result = GuardedGetNativeInterface(get_native_override,
                reinterpret_cast<void*>(static_cast<uintptr_t>(proxy)), &raw, &faulted);
            if (faulted) saw_invalid = true;
            else if (result == 0 && raw) queried = static_cast<IUnknown*>(raw);
            else if (result != 0 &&
                     (warn_fallback_err_proxy.load(std::memory_order_relaxed) != proxy ||
                      warn_fallback_err_code.load(std::memory_order_relaxed) != result)) {
                warn_fallback_err_proxy.store(proxy, std::memory_order_relaxed);
                warn_fallback_err_code.store(result, std::memory_order_relaxed);
                LOG_WARN("Streamline base present: slGetNativeInterface(0x%llX) = %d (kStreamlineBase unsupported)",
                    static_cast<unsigned long long>(proxy), result);
            }
        } else {
            HMODULE interposer = nullptr;
            if (GetModuleHandleExW(0, L"sl.interposer.dll", &interposer) && interposer) {
                const auto get_native = reinterpret_cast<GetNativeInterface>(GetProcAddress(interposer, "slGetNativeInterface"));
                if (!get_native) {
                    if (warn_missing_export_proxy.exchange(proxy, std::memory_order_relaxed) != proxy)
                        LOG_WARN("Streamline base present: proxy 0x%llX did not answer kStreamlineBase and "
                                 "sl.interposer.dll exports no slGetNativeInterface",
                            static_cast<unsigned long long>(proxy));
                } else if (!OwnedBy(reinterpret_cast<const void*>(get_native), interposer)) {
                    saw_invalid = true;
                    if (warn_export_proxy.exchange(proxy, std::memory_order_relaxed) != proxy) {
                        char owner[128]{};
                        OwnerName(reinterpret_cast<const void*>(get_native), owner, sizeof(owner));
                        LOG_WARN("Streamline base present: ignoring slGetNativeInterface for proxy 0x%llX: "
                                 "export_owner=%s is not sl.interposer.dll",
                            static_cast<unsigned long long>(proxy), owner);
                    }
                } else {
                    void* raw = nullptr;
                    bool faulted = false;
                    const int result = GuardedGetNativeInterface(get_native,
                        reinterpret_cast<void*>(static_cast<uintptr_t>(proxy)), &raw, &faulted);
                    if (faulted) saw_invalid = true;
                    else if (result == 0 && raw) queried = static_cast<IUnknown*>(raw);
                    else if (result != 0 &&
                             (warn_fallback_err_proxy.load(std::memory_order_relaxed) != proxy ||
                              warn_fallback_err_code.load(std::memory_order_relaxed) != result)) {
                        warn_fallback_err_proxy.store(proxy, std::memory_order_relaxed);
                        warn_fallback_err_code.store(result, std::memory_order_relaxed);
                        LOG_WARN("Streamline base present: slGetNativeInterface(0x%llX) = %d (kStreamlineBase unsupported)",
                            static_cast<unsigned long long>(proxy), result);
                    }
                }
                FreeLibrary(interposer);
            }
        }
    }

    uint32_t hops = 0;
    bool peel_invalid = false;
    IUnknown* const resolved_base = queried ? PeelBaseLayers(queried, proxy, native, &hops, &peel_invalid) : nullptr;
    saw_invalid = saw_invalid || peel_invalid;
    if (!resolved_base) {
        // Complete this resolution even on failure. Never cancel a newer proxy's ticket.
        VSync_BindOutputAlias(ticket, {0, native, proxy}, saw_invalid);
        if (saw_invalid && warn_invalid_proxy.exchange(proxy, std::memory_order_relaxed) != proxy)
            LOG_WARN("Streamline base present: rejected invalid base swap chain for proxy 0x%llX via %s",
                static_cast<unsigned long long>(proxy), source);
        return;
    }
    const uint64_t base_id = reinterpret_cast<uint64_t>(resolved_base);
    if (refused.Contains(base_id)) {
        VSync_BindOutputAlias(ticket, {0, native, proxy}, false);
        GuardedRelease(resolved_base);
        return;
    }
    const uint64_t present_queue = game_queue ? FindQueue(static_cast<uintptr_t>(base_id), game_queue) : 0;
    const bool installed = VSync_BindOutputAlias(ticket, {base_id, native, proxy, present_queue, native_device}, false);
    if (installed ||
        warn_not_installed_proxy.load(std::memory_order_relaxed) != proxy ||
        warn_not_installed_base.load(std::memory_order_relaxed) != base_id) {
        if (!installed) {
            warn_not_installed_proxy.store(proxy, std::memory_order_relaxed);
            warn_not_installed_base.store(base_id, std::memory_order_relaxed);
        }
        if (native == proxy)
            LOG_INFO("Streamline base present: native 0x%llX is Streamline's proxy; base swap chain 0x%llX via %s (%u hop%s) queue 0x%llX: %s",
                static_cast<unsigned long long>(native), static_cast<unsigned long long>(base_id), source,
                hops, hops == 1 ? "" : "s", static_cast<unsigned long long>(present_queue),
                installed ? "base entry pending event finish" : "not installed");
        else
            LOG_INFO("Streamline base present: native 0x%llX wraps Streamline's proxy 0x%llX (another module's swap chain "
                     "between ReShade and Streamline); base swap chain 0x%llX via %s (%u hop%s) queue 0x%llX: %s",
                static_cast<unsigned long long>(native), static_cast<unsigned long long>(proxy),
                static_cast<unsigned long long>(base_id), source,
                hops, hops == 1 ? "" : "s", static_cast<unsigned long long>(present_queue),
                installed ? "base entry pending event finish" : "not installed");
    }
    GuardedRelease(resolved_base);
}

bool StreamlineBase_NoteGamePresent(uint64_t native, uint64_t native_device, uint64_t game_queue) {
    using namespace streamline_base_present;
    if (!native) return false;
    // A ReShade event already INSIDE Streamline is never evidence that its caller is below it,
    // including when ReShade delays finish_present across a DO_NOT_WAIT retry.
    const bool inside_proxy = StreamlineInputScope::Current() != nullptr;
    // No output binding: one relaxed load and a compare, reused for the event's routing decision.
    const bool carried = StreamlineBase_Carries(native);
    events.Push({native, native_device, game_queue, carried, inside_proxy, 0});
    if (!carried && !inside_proxy && native == SwapMgr_GetNativeHandle()) {
        const ULONGLONG now = GetTickCount64();
        if (now >= next_try.load(std::memory_order_relaxed)) {
            next_try.store(now + 1000, std::memory_order_relaxed);
            if (StreamlineProxy_IsProxyClass(ReadWord(static_cast<uintptr_t>(native)))) {
                Resolve(native);
            }
        }
    }
    return carried;
}

bool StreamlineBase_EventCarried(uint64_t native) noexcept {
    using namespace streamline_base_present;
    const auto index = events.Find(native);
    return index != events.depth ? events.entries[index].carried : StreamlineBase_Carries(native);
}

bool StreamlineBase_NoteGamePresentDone(uint64_t native) noexcept {
    using namespace streamline_base_present;
    const auto index = events.Find(native);
    if (index == events.depth) return false;
    events.Truncate(index + 1); // a finish out of order abandons all children, never publishes them
    const auto& finished = events.entries[--events.depth];
    const bool carried = finished.carried;
    if (finished.pending) VSync_ActivateOutputAlias(finished.pending, native);
    return carried;
}

// A Present of Streamline's proxy (streamline_proxy_probe.cpp, in front of the forward). Inside ReShade's present
// event of a native swap chain that is not the proxy, that native is another module's swap chain wrapping the proxy
// (Kingdom Come: Deliverance II with KCD2FrameGeneration: ReShade, the mod's swap chain, Streamline's proxy, DXGI),
// and the proxy's base swap chain is where DLSS-G's worker presents. Resolved here because the proxy is alive here.
void StreamlineBase_NoteProxyPresent(uint64_t proxy) noexcept {
    if (StreamlineInputScope::Current() != nullptr) return; // nested Streamline proxy must not supersede the outer proxy
    Resolve(proxy); // pending and published replacements supersede before throttling
}

void StreamlineBase_OnDestroyed(uint64_t native) noexcept {
    using namespace streamline_base_present;
    // Also cancels a resolution that has not published yet. No external COM call holds the vtable lock.
    if (!VSync_UnbindOutputAlias(native)) return;
    last_queue_log_object.store(0, std::memory_order_relaxed);
    warn_not_installed_proxy.store(0, std::memory_order_relaxed);
    warn_not_installed_base.store(0, std::memory_order_relaxed);
    next_try.store(0, std::memory_order_relaxed);
}
#endif
