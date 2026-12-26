#pragma once

#include <Windows.h>
#include <evntcons.h>

#include <cstddef>
#include <cstdint>

struct EventMetadata;
struct _TRACE_EVENT_INFO;

enum class NativePclNvidiaDdMetadataSource : uint8_t
{
    SystemTdh = 0,
    EmbeddedFallback = 1,
    Unavailable = 2,
};

enum class NativePclNvidiaDdEventStatus : uint8_t
{
    Ignored = 0,          // Non-FlipRequest NVIDIA-DD-External event
    Ready = 1,            // Metadata verified/seeded and payload meets required size
    MetadataMissing = 2,  // Unsupported schema/version without valid TDH or fallback metadata
    PayloadTruncated = 3, // Metadata valid, but UserData is null or shorter than required
};

// Packed payload size of NVIDIA-DD-External::FlipRequest (v0, FlipRequestData):
// presentId(8) + token(4) + delay(4) + ts(8) + head(4) + vidPnSourceId(4) +
// gpu(4) + alloc(8) = 44 bytes.
constexpr uint16_t kNativePclNvidiaDdFlipRequestPayloadBytes = 44;

struct NativePclNvidiaDdCachedDescriptor
{
    EVENT_DESCRIPTOR descriptor{};
    uint16_t min_payload_bytes = 0;
    bool ready = false;
};

// Per-session decode cache owned by the ETW collector: initialized before
// ProcessTrace starts, then touched only on the single ProcessTrace callback thread.
struct NativePclNvidiaDdDecodeState
{
    static constexpr uint8_t kDescriptorCacheCapacity = 4;

    NativePclNvidiaDdMetadataSource source =
        NativePclNvidiaDdMetadataSource::Unavailable;
    uint8_t cache_count = 0;
    NativePclNvidiaDdCachedDescriptor cache[kDescriptorCacheCapacity]{};
};

// Canonical EVENT_DESCRIPTOR for NVIDIA-DD-External::FlipRequest (v0),
// matching deps/presentmon/PresentData/ETW/NV_DD.h and ddETWExternal.xml.
EVENT_DESCRIPTOR NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor() noexcept;

// Returns true iff Windows TDH already resolves the canonical
// NVIDIA-DD-External::FlipRequest schema with the fields PresentMon reads.
bool NativePclEtw_HasSystemNvidiaDdFlipRequestMetadata() noexcept;

// Seeds EventMetadata with the embedded v0 FlipRequestData TRACE_EVENT_INFO
// under the supplied EVENT_DESCRIPTOR via EventMetadata::AddMetadata().
bool NativePclEtw_SeedNvidiaDdFlipRequestMetadata(
    EventMetadata* metadata,
    const EVENT_DESCRIPTOR& descriptor) noexcept;

// Prepares a collector session's EventMetadata before ProcessTrace starts:
// keeps Windows TDH when the system already has a valid NVIDIA-DD-External
// manifest, otherwise seeds the canonical v0 FlipRequest schema in-process.
NativePclNvidiaDdMetadataSource NativePclEtw_PrepareNvidiaDdMetadata(
    EventMetadata* metadata) noexcept;

// Validates that a TDH TRACE_EVENT_INFO contains the required scalar FlipRequest
// fields at known fixed offsets within UINT16_MAX payload bytes.
bool NativePclEtw_ValidateFlipRequestTei(
    const struct _TRACE_EVENT_INFO* tei,
    size_t buffer_size,
    uint16_t header_flags,
    uint16_t* min_payload_bytes) noexcept;

// Initializes per-session NVIDIA-DD-External decode state and seeds fallback
// metadata into EventMetadata when system TDH lacks a valid manifest.
NativePclNvidiaDdMetadataSource NativePclEtw_InitNvidiaDdDecodeState(
    NativePclNvidiaDdDecodeState* state,
    EventMetadata* metadata) noexcept;

// Callback-time gate before PresentMon's NVTraceConsumer decodes an
// NVIDIA-DD-External event. Uses a tiny descriptor cache so normal v0 events
// never invoke TDH or mutate EventMetadata; probes TDH once for unseen
// versions/descriptors and seeds embedded v0 metadata for non-canonical v0
// descriptors when needed.
NativePclNvidiaDdEventStatus NativePclEtw_PrepareNvidiaDdEvent(
    EventMetadata* metadata,
    const EVENT_RECORD& event_record,
    NativePclNvidiaDdDecodeState* state) noexcept;
