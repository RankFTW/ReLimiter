// Directly tests the embedded NVIDIA-DD-External::FlipRequest metadata
// builder/seeder and runtime decode guard (src/native_pcl_etw_nvidia_dd_metadata.cpp)
// against PresentMon's real EventMetadata and NVTraceConsumer decoders
// (deps/presentmon/PresentData/TraceConsumer.cpp, NvidiaTraceConsumer.cpp).
// Proves that FlipRequest v0 payloads decode cleanly without a system-registered
// ddETWExternal manifest, rejects unsupported versions and truncated payloads
// before PresentMon can cache empty schemas or read out of bounds, and checks
// exact schema parity against Windows TDH when a system manifest is installed.
// Live driver emission and PresentMon FlipDelay attachment still require a live
// game capture.

#include "native_pcl_etw_nvidia_dd_metadata.h"

#include <Windows.h>
#include <tdh.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iostream>
#include <vector>

#include "ETW/NV_DD.h"
#include "PresentMonTraceConsumer.hpp"
#include "TraceConsumer.hpp"

// Exercise both TDH calls in the production session and event paths. Keep
// embedded-layout fixtures independent of the host's installed manifest.
static const std::vector<uint8_t>* s_schema = nullptr;
static bool s_use_system = false;
static ULONG TestEventInformation(EVENT_RECORD* record, ULONG count, TDH_CONTEXT* context,
                                  TRACE_EVENT_INFO* info, ULONG* size) {
    if (s_use_system) return TdhGetEventInformation(record, count, context, info, size);
    if (!s_schema) return ERROR_NOT_FOUND;
    const ULONG bytes = static_cast<ULONG>(s_schema->size());
    if (!info || *size < bytes) {
        *size = bytes;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    std::memcpy(info, s_schema->data(), bytes);
    *size = bytes;
    return ERROR_SUCCESS;
}
#define TdhGetEventInformation TestEventInformation
#include "../src/native_pcl_etw_nvidia_dd_metadata.cpp"
#undef TdhGetEventInformation

namespace
{
int g_failures = 0;

void Check(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

#pragma pack(push, 1)
struct FlipRequestWirePayload
{
    uint64_t present_id;
    uint32_t token;
    uint32_t delay;
    uint64_t ts;
    uint32_t head;
    uint32_t vid_pn_source_id;
    uint32_t gpu;
    uint64_t alloc;
};
#pragma pack(pop)

static_assert(
    sizeof(FlipRequestWirePayload) == kNativePclNvidiaDdFlipRequestPayloadBytes,
    "FlipRequest wire payload must be packed to 44 bytes");

EVENT_RECORD MakeFlipRequestRecord(
    const EVENT_DESCRIPTOR& descriptor,
    FlipRequestWirePayload* payload,
    uint16_t payload_size = sizeof(FlipRequestWirePayload))
{
    EVENT_RECORD record{};
    record.EventHeader.ProviderId = NvidiaDisplayDriver_Events::GUID;
    record.EventHeader.EventDescriptor = descriptor;
    record.UserData = payload;
    record.UserDataLength = payload_size;
    return record;
}

NativePclNvidiaDdDecodeState MakeEmbeddedFallbackState(
    EventMetadata* metadata,
    const EVENT_DESCRIPTOR& canonical)
{
    NativePclNvidiaDdDecodeState state{};
    state.source = NativePclNvidiaDdMetadataSource::EmbeddedFallback;
    if (metadata != nullptr &&
        NativePclEtw_SeedNvidiaDdFlipRequestMetadata(metadata, canonical)) {
        state.cache_count = 1;
        state.cache[0].descriptor = canonical;
        state.cache[0].min_payload_bytes = kNativePclNvidiaDdFlipRequestPayloadBytes;
        state.cache[0].ready = true;
    }
    return state;
}

void TestSeededMetadataDecodesAllFlipRequestFields()
{
    EventMetadata metadata;
    const EVENT_DESCRIPTOR canonical =
        NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor();

    Check(NativePclEtw_SeedNvidiaDdFlipRequestMetadata(&metadata, canonical),
          "seeding canonical FlipRequest metadata succeeds");
    Check(metadata.metadata_.size() == 1,
          "canonical metadata entry is stored in EventMetadata");

    EventMetadataKey key{};
    key.guid_ = NvidiaDisplayDriver_Events::GUID;
    key.desc_ = canonical;
    const auto it = metadata.metadata_.find(key);
    Check(it != metadata.metadata_.end(),
          "canonical key exists before decoding (TDH will not be queried)");
    if (it != metadata.metadata_.end()) {
        const auto* tei = reinterpret_cast<const TRACE_EVENT_INFO*>(it->second.data());
        Check(tei->TopLevelPropertyCount == 8, "seeded TEI has 8 properties");
        Check(tei->ProviderNameOffset == 0, "seeded TEI came from embedded builder");
    }

    FlipRequestWirePayload payload{};
    payload.present_id = 0x1122334455667788ull;
    payload.token = 0x99AABBCCu;
    payload.delay = 0x12345678u;
    payload.ts = 0x0102030405060708ull;
    payload.head = 0x00000002u;
    payload.vid_pn_source_id = 0x00000003u;
    payload.gpu = 0x00000004u;
    payload.alloc = 0xFEDCBA9876543210ull;

    EVENT_RECORD record = MakeFlipRequestRecord(canonical, &payload);
    Check(metadata.GetEventData<uint64_t>(&record, L"presentId") == payload.present_id,
          "presentId decoded at offset 0");
    Check(metadata.GetEventData<uint32_t>(&record, L"token") == payload.token,
          "token decoded at offset 8");
    Check(metadata.GetEventData<uint32_t>(&record, L"delay") == payload.delay,
          "delay decoded at offset 12");
    Check(metadata.GetEventData<uint64_t>(&record, L"ts") == payload.ts,
          "ts decoded at offset 16");
    Check(metadata.GetEventData<uint32_t>(&record, L"head") == payload.head,
          "head decoded at offset 24");
    Check(metadata.GetEventData<uint32_t>(&record, L"vidPnSourceId") == payload.vid_pn_source_id,
          "vidPnSourceId decoded at offset 28");
    Check(metadata.GetEventData<uint32_t>(&record, L"gpu") == payload.gpu,
          "gpu decoded at offset 32");
    Check(metadata.GetEventData<uint64_t>(&record, L"alloc") == payload.alloc,
          "alloc decoded at offset 36");
    Check(metadata.metadata_.size() == 1,
          "decoding reused seeded metadata without extra TDH insertions");
}

void TestPrepareEventEmbeddedFallbackAndNonCanonicalDescriptors()
{
    EventMetadata metadata;
    const EVENT_DESCRIPTOR canonical =
        NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor();
    NativePclNvidiaDdDecodeState state =
        MakeEmbeddedFallbackState(&metadata, canonical);
    Check(state.cache_count == 1 && metadata.metadata_.size() == 1,
          "embedded fallback state pre-seeds canonical descriptor");

    FlipRequestWirePayload payload{};
    payload.token = 42u;
    payload.ts = 5'000'000'000ull;
    payload.vid_pn_source_id = 1u;
    payload.alloc = 0ull;

    // Fast path: canonical descriptor hits cache slot 0 without mutating EventMetadata.
    EVENT_RECORD canonical_record = MakeFlipRequestRecord(canonical, &payload);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, canonical_record, &state) ==
              NativePclNvidiaDdEventStatus::Ready,
          "canonical v0 FlipRequest hits fast path");
    Check(metadata.metadata_.size() == 1 && state.cache_count == 1,
          "fast path adds no duplicate metadata or cache entries");

    // Non-canonical v0 descriptor (extra keyword bit): seeded and cached on demand.
    EVENT_DESCRIPTOR variant = canonical;
    variant.Keyword |= 0x1ull;
    EVENT_RECORD variant_record = MakeFlipRequestRecord(variant, &payload);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, variant_record, &state) ==
              NativePclNvidiaDdEventStatus::Ready,
          "non-canonical v0 descriptor is seeded on demand");
    Check(metadata.metadata_.size() == 2 && state.cache_count == 2,
          "variant descriptor added to EventMetadata and descriptor cache");
    Check(metadata.GetEventData<uint32_t>(&variant_record, L"token") == 42u &&
              metadata.GetEventData<uint64_t>(&variant_record, L"ts") == 5'000'000'000ull &&
              metadata.GetEventData<uint32_t>(&variant_record, L"vidPnSourceId") == 1u &&
              metadata.GetEventData<uint64_t>(&variant_record, L"alloc") == 0ull,
          "variant v0 FlipRequest decodes NVTraceConsumer fields");

    // Exceeding cache capacity keeps slot 0 pinned and handles additional variants safely.
    for (uint64_t bit = 2; bit <= 5; ++bit) {
        EVENT_DESCRIPTOR extra = canonical;
        extra.Keyword |= (1ull << bit);
        EVENT_RECORD extra_record = MakeFlipRequestRecord(extra, &payload);
        Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, extra_record, &state) ==
                  NativePclNvidiaDdEventStatus::Ready,
              "additional v0 descriptor variant prepares cleanly when cache is full");
    }
    Check(state.cache_count == NativePclNvidiaDdDecodeState::kDescriptorCacheCapacity,
          "descriptor cache stays bounded at capacity");
    Check(std::memcmp(&state.cache[0].descriptor, &canonical, sizeof(EVENT_DESCRIPTOR)) == 0,
          "canonical descriptor remains pinned in cache slot 0");
}

void TestRuntimeDecodeGuardRejectsInvalidSchemasAndTruncatedPayloads()
{
    EventMetadata metadata;
    const EVENT_DESCRIPTOR canonical =
        NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor();

    Check(!NativePclEtw_SeedNvidiaDdFlipRequestMetadata(nullptr, canonical),
          "null EventMetadata is rejected");

    EVENT_DESCRIPTOR v1 = canonical;
    v1.Version = 1;
    Check(!NativePclEtw_SeedNvidiaDdFlipRequestMetadata(&metadata, v1),
          "non-v0 FlipRequest is not seeded with v0 layout");

    EVENT_DESCRIPTOR flip_notify = canonical;
    flip_notify.Id = 2;
    Check(!NativePclEtw_SeedNvidiaDdFlipRequestMetadata(&metadata, flip_notify),
          "non-FlipRequest event ID is rejected");

    EVENT_DESCRIPTOR tlg_channel = canonical;
    tlg_channel.Channel = 0xB;
    Check(!NativePclEtw_SeedNvidiaDdFlipRequestMetadata(&metadata, tlg_channel),
          "TraceLogging channel 0xB is rejected");

    Check(metadata.metadata_.empty(), "rejected descriptors leave EventMetadata empty");

    NativePclNvidiaDdDecodeState state =
        MakeEmbeddedFallbackState(&metadata, canonical);
    FlipRequestWirePayload payload{};

    // Non-FlipRequest events are ignored even with short payloads or unavailable state.
    EVENT_RECORD other_event = MakeFlipRequestRecord(flip_notify, &payload, 12);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, other_event, &state) ==
              NativePclNvidiaDdEventStatus::Ignored,
          "non-FlipRequest event returns Ignored");

    NativePclNvidiaDdDecodeState unavailable{};
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, other_event, &unavailable) ==
              NativePclNvidiaDdEventStatus::Ignored,
          "non-FlipRequest event returns Ignored even when state is Unavailable");

    // Unavailable state rejects FlipRequest without mutating metadata.
    EVENT_RECORD full = MakeFlipRequestRecord(canonical, &payload);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, full, &unavailable) ==
              NativePclNvidiaDdEventStatus::MetadataMissing,
          "Unavailable state rejects FlipRequest as MetadataMissing");
    Check(NativePclEtw_PrepareNvidiaDdEvent(nullptr, full, &state) ==
              NativePclNvidiaDdEventStatus::MetadataMissing,
          "null EventMetadata returns MetadataMissing");
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, full, nullptr) ==
              NativePclNvidiaDdEventStatus::MetadataMissing,
          "null decode state returns MetadataMissing");

    // Truncated and null payloads on cached canonical v0 return PayloadTruncated.
    EVENT_RECORD truncated = MakeFlipRequestRecord(
        canonical, &payload, kNativePclNvidiaDdFlipRequestPayloadBytes - 1);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, truncated, &state) ==
              NativePclNvidiaDdEventStatus::PayloadTruncated,
          "truncated cached v0 FlipRequest returns PayloadTruncated");

    EVENT_RECORD null_payload = MakeFlipRequestRecord(
        canonical, nullptr, kNativePclNvidiaDdFlipRequestPayloadBytes);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, null_payload, &state) ==
              NativePclNvidiaDdEventStatus::PayloadTruncated,
          "null UserData on v0 FlipRequest returns PayloadTruncated");

    // Recovery: a subsequent full v0 FlipRequest returns Ready.
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, full, &state) ==
              NativePclNvidiaDdEventStatus::Ready,
          "full v0 FlipRequest recovers to Ready after truncated record");

    // Truncated payload on an uncached non-canonical v0 descriptor does not pollute EventMetadata.
    EVENT_DESCRIPTOR uncached_v0 = canonical;
    uncached_v0.Keyword |= 0x40ull;
    EVENT_RECORD truncated_uncached = MakeFlipRequestRecord(
        uncached_v0, &payload, kNativePclNvidiaDdFlipRequestPayloadBytes - 1);
    const size_t metadata_before = metadata.metadata_.size();
    const uint8_t cache_before = state.cache_count;
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, truncated_uncached, &state) ==
              NativePclNvidiaDdEventStatus::PayloadTruncated,
          "truncated uncached v0 FlipRequest returns PayloadTruncated");
    Check(metadata.metadata_.size() == metadata_before && state.cache_count == cache_before,
          "truncated uncached v0 FlipRequest leaves EventMetadata and cache untouched");

    // Unsupported future version (v99): TDH lacks a manifest -> MetadataMissing, cached negatively.
    EVENT_DESCRIPTOR unsupported_v99 = canonical;
    unsupported_v99.Version = 99;
    EVENT_RECORD v99_record = MakeFlipRequestRecord(unsupported_v99, &payload);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, v99_record, &state) ==
              NativePclNvidiaDdEventStatus::MetadataMissing,
          "unsupported FlipRequest version returns MetadataMissing");
    Check(metadata.metadata_.size() == metadata_before,
          "unsupported FlipRequest version does not seed EventMetadata");
    Check(state.cache_count == cache_before + 1 && !state.cache[cache_before].ready,
          "unsupported FlipRequest version is negatively cached");
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, v99_record, &state) ==
              NativePclNvidiaDdEventStatus::MetadataMissing,
          "repeated unsupported FlipRequest version hits negative cache");
    Check(state.cache_count == cache_before + 1,
          "negative cache hit adds no duplicate cache entry");

    // TraceLogging channel 0xB without TDH metadata also fails cleanly as MetadataMissing.
    EVENT_RECORD tlg_record = MakeFlipRequestRecord(tlg_channel, &payload);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, tlg_record, &state) ==
              NativePclNvidiaDdEventStatus::MetadataMissing,
          "unsupported TraceLogging FlipRequest returns MetadataMissing");
    Check(metadata.metadata_.size() == metadata_before,
          "TraceLogging channel 0xB does not seed EventMetadata");
}

void TestEndToEndNvTraceConsumerFlipDelay()
{
    PMTraceConsumer consumer;
    const EVENT_DESCRIPTOR canonical =
        NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor();
    NativePclNvidiaDdDecodeState state =
        MakeEmbeddedFallbackState(&consumer.mMetadata, canonical);
    Check(state.cache_count == 1, "seeding PMTraceConsumer decode state succeeds");

    constexpr uint32_t kThreadId = 4242;
    constexpr uint64_t kEventQpc = 10'000'000'000ull;
    constexpr uint64_t kProposedFlipQpc = kEventQpc + 85'000ull; // +8.5 ms at 10 MHz

    FlipRequestWirePayload payload{};
    payload.present_id = 1001ull;
    payload.token = 77u;
    payload.delay = 0u; // driver leaves manifest delay=0; PresentMon computes ts - event_qpc
    payload.ts = kProposedFlipQpc;
    payload.head = 0u;
    payload.vid_pn_source_id = 1u;
    payload.gpu = 0u;
    payload.alloc = 0ull;

    EVENT_RECORD record = MakeFlipRequestRecord(canonical, &payload);
    record.EventHeader.ThreadId = kThreadId;
    record.EventHeader.TimeStamp.QuadPart = static_cast<LONGLONG>(kEventQpc);

    Check(NativePclEtw_PrepareNvidiaDdEvent(&consumer.mMetadata, record, &state) ==
              NativePclNvidiaDdEventStatus::Ready,
          "end-to-end FlipRequest passes runtime guard");
    consumer.HandleNvidiaDisplayDriverEvent(&record);

    PresentEvent present{};
    consumer.mNvTraceConsumer.ApplyFlipDelay(&present, kThreadId);
    Check(present.FlipDelay == 85'000ull,
          "NVTraceConsumer computes exact FlipDelay from seeded metadata");
    Check(present.FlipToken == 77u,
          "NVTraceConsumer attaches exact FlipToken from seeded metadata");

    // Duplicate token is ignored by NVTraceConsumer.
    consumer.HandleNvidiaDisplayDriverEvent(&record);
    PresentEvent duplicate{};
    consumer.mNvTraceConsumer.ApplyFlipDelay(&duplicate, kThreadId);
    Check(duplicate.FlipDelay == 0ull && duplicate.FlipToken == 0u,
          "duplicate FlipRequest token does not attach a second FlipDelay");

    // Non-zero alloc produces zero delay while still recording the request.
    payload.token = 78u;
    payload.ts = kEventQpc + 90'000ull;
    payload.alloc = 0xDEADBEEFull;
    record.EventHeader.TimeStamp.QuadPart = static_cast<LONGLONG>(kEventQpc + 10'000ull);
    Check(NativePclEtw_PrepareNvidiaDdEvent(&consumer.mMetadata, record, &state) ==
              NativePclNvidiaDdEventStatus::Ready,
          "second FlipRequest passes runtime guard");
    consumer.HandleNvidiaDisplayDriverEvent(&record);
    PresentEvent alloc_present{};
    consumer.mNvTraceConsumer.ApplyFlipDelay(&alloc_present, kThreadId);
    Check(alloc_present.FlipDelay == 0ull && alloc_present.FlipToken == 78u,
          "non-zero alloc decoded at offset 36 yields zero FlipDelay and attaches FlipToken");
}

void TestPrepareAndOptionalSystemTdhParity()
{
    NativePclNvidiaDdDecodeState null_state{};
    Check(NativePclEtw_InitNvidiaDdDecodeState(&null_state, nullptr) ==
              NativePclNvidiaDdMetadataSource::Unavailable &&
              null_state.source == NativePclNvidiaDdMetadataSource::Unavailable,
          "Init with null metadata returns Unavailable");
    Check(NativePclEtw_PrepareNvidiaDdMetadata(nullptr) ==
              NativePclNvidiaDdMetadataSource::Unavailable,
          "Prepare with null metadata returns Unavailable");

    EventMetadata prepared;
    NativePclNvidiaDdDecodeState state{};
    const NativePclNvidiaDdMetadataSource source =
        NativePclEtw_InitNvidiaDdDecodeState(&state, &prepared);
    const bool has_system = NativePclEtw_HasSystemNvidiaDdFlipRequestMetadata();
    const EVENT_DESCRIPTOR canonical =
        NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor();

    Check(state.source == source, "Init stores active metadata source in decode state");
    if (source == NativePclNvidiaDdMetadataSource::Unavailable) {
        Check(!has_system && state.cache_count == 0 && prepared.metadata_.empty(),
              "unusable TDH metadata leaves both caches empty");
        return;
    }
    Check(state.cache_count == 1 && state.cache[0].ready &&
              DescriptorEquals(state.cache[0].descriptor, canonical),
          "Init caches the ready canonical descriptor");
    const auto minimum = state.cache[0].min_payload_bytes;
    if (source == NativePclNvidiaDdMetadataSource::EmbeddedFallback) {
        Check(!has_system && minimum == kNativePclNvidiaDdFlipRequestPayloadBytes,
              "embedded fallback requires the canonical 44-byte payload");
        Check(prepared.metadata_.size() == 1,
              "Init seeded canonical FlipRequest metadata");

        FlipRequestWirePayload payload{};
        payload.token = 7u;
        payload.ts = 123'456'789ull;
        payload.vid_pn_source_id = 0u;
        payload.alloc = 0ull;
        EVENT_RECORD record = MakeFlipRequestRecord(canonical, &payload);
        Check(NativePclEtw_PrepareNvidiaDdEvent(&prepared, record, &state) ==
                  NativePclNvidiaDdEventStatus::Ready,
              "Initialized fallback state admits canonical FlipRequest");
        Check(prepared.GetEventData<uint32_t>(&record, L"token") == 7u &&
                  prepared.GetEventData<uint64_t>(&record, L"ts") == 123'456'789ull,
              "Prepared fallback decodes FlipRequest without system manifest");
        return;
    }

    Check(has_system && source == NativePclNvidiaDdMetadataSource::SystemTdh &&
              (minimum == 40 || minimum == 44), "system layout uses a supported payload width");
    Check(prepared.metadata_.empty(),
          "SystemTdh path leaves EventMetadata unseeded");

    // Compare our embedded TRACE_EVENT_INFO property-by-property against the
    // system TDH manifest installed on this machine.
    EVENT_RECORD probe{};
    probe.EventHeader.ProviderId = NvidiaDisplayDriver_Events::GUID;
    probe.EventHeader.EventDescriptor = canonical;
    probe.EventHeader.Flags = KernelProbeEventHeaderFlags();
    ULONG sys_size = 0;
    Check(TdhGetEventInformation(&probe, 0, nullptr, nullptr, &sys_size) ==
              ERROR_INSUFFICIENT_BUFFER,
          "system TDH size query succeeds");
    std::vector<uint8_t> sys_buf(sys_size, 0);
    auto* sys_tei = reinterpret_cast<TRACE_EVENT_INFO*>(sys_buf.data());
    Check(TdhGetEventInformation(&probe, 0, nullptr, sys_tei, &sys_size) ==
              ERROR_SUCCESS,
          "system TDH metadata fetch succeeds");

    EventMetadata embedded;
    Check(NativePclEtw_SeedNvidiaDdFlipRequestMetadata(&embedded, canonical),
          "embedded seed succeeds for parity check");
    EventMetadataKey key{};
    key.guid_ = NvidiaDisplayDriver_Events::GUID;
    key.desc_ = canonical;
    auto* emb_tei =
        reinterpret_cast<TRACE_EVENT_INFO*>(embedded.metadata_.at(key).data());

    Check(emb_tei->TopLevelPropertyCount == sys_tei->TopLevelPropertyCount,
          "embedded property count matches system TDH");
    if (emb_tei->TopLevelPropertyCount == sys_tei->TopLevelPropertyCount) {
        for (ULONG i = 0; i < sys_tei->TopLevelPropertyCount; ++i) {
            EVENT_PROPERTY_INFO& emb = emb_tei->EventPropertyInfoArray[i];
            EVENT_PROPERTY_INFO& sys = sys_tei->EventPropertyInfoArray[i];
            const wchar_t* emb_name = TEI_PROPERTY_NAME(emb_tei, &emb);
            const wchar_t* sys_name = TEI_PROPERTY_NAME(sys_tei, &sys);
            Check(emb_name != nullptr && sys_name != nullptr &&
                      std::wcscmp(emb_name, sys_name) == 0,
                  "property name matches system TDH");
            Check(emb.Flags == sys.Flags, "property flags match system TDH");
            if (emb_name && std::wcscmp(emb_name, L"alloc") == 0 && IsPointerInType(sys.nonStructType.InType)) {
                const bool wide = (probe.EventHeader.Flags & EVENT_HEADER_FLAG_64_BIT_HEADER) != 0;
                Check(sys.count == 1 && minimum == (wide ? 44 : 40),
                      "system pointer allocation follows the kernel header width");
                continue;
            }
            if (emb_name && std::wcscmp(emb_name, L"alloc") == 0)
                Check(minimum == 44, "fixed allocation uses the full payload");
            Check(emb.nonStructType.InType == sys.nonStructType.InType,
                  "property InType matches system TDH");
            Check(emb.nonStructType.OutType == sys.nonStructType.OutType,
                  "property OutType matches system TDH");
            Check(emb.length == sys.length, "property length matches system TDH");
            Check(emb.count == sys.count, "property count matches system TDH");
        }
    }
}

struct SyntheticProp {
    const wchar_t* name;
    uint16_t in_type;
    uint16_t length;
    uint16_t count;
    ULONG flags;
};

std::vector<uint8_t> BuildSyntheticTei(const std::vector<SyntheticProp>& props)
{
    const size_t array_offset = offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray);
    size_t size = array_offset + props.size() * sizeof(EVENT_PROPERTY_INFO);
    std::vector<size_t> name_offsets(props.size(), 0);
    for (size_t i = 0; i < props.size(); ++i) {
        if (props[i].name != nullptr) {
            name_offsets[i] = size;
            size += (std::wcslen(props[i].name) + 1) * sizeof(wchar_t);
        }
    }
    std::vector<uint8_t> buf(size, 0);
    auto* tei = reinterpret_cast<TRACE_EVENT_INFO*>(buf.data());
    tei->TopLevelPropertyCount = static_cast<ULONG>(props.size());
    tei->PropertyCount = static_cast<ULONG>(props.size());
    for (size_t i = 0; i < props.size(); ++i) {
        EVENT_PROPERTY_INFO& p = tei->EventPropertyInfoArray[i];
        p.Flags = static_cast<PROPERTY_FLAGS>(props[i].flags);
        p.NameOffset = static_cast<ULONG>(name_offsets[i]);
        p.nonStructType.InType = props[i].in_type;
        p.length = props[i].length;
        p.count = props[i].count;
        if (props[i].name != nullptr) {
            const size_t bytes = (std::wcslen(props[i].name) + 1) * sizeof(wchar_t);
            std::memcpy(buf.data() + name_offsets[i], props[i].name, bytes);
        }
    }
    return buf;
}

void TestValidateFlipRequestTeiEdgeCases()
{
    const std::vector<SyntheticProp> canonical = {
        {L"presentId", TDH_INTYPE_UINT64, 8, 1, 0},
        {L"token", TDH_INTYPE_UINT32, 4, 1, 0},
        {L"delay", TDH_INTYPE_UINT32, 4, 1, 0},
        {L"ts", TDH_INTYPE_UINT64, 8, 1, 0},
        {L"head", TDH_INTYPE_UINT32, 4, 1, 0},
        {L"vidPnSourceId", TDH_INTYPE_UINT32, 4, 1, 0},
        {L"gpu", TDH_INTYPE_UINT32, 4, 1, 0},
        {L"alloc", TDH_INTYPE_UINT64, 8, 1, 0},
    };
    {
        uint16_t min_bytes = 0;
        Check(!NativePclEtw_ValidateFlipRequestTei(
                  nullptr, sizeof(TRACE_EVENT_INFO), EVENT_HEADER_FLAG_64_BIT_HEADER, &min_bytes),
              "null TEI is rejected");
        auto buf = BuildSyntheticTei(canonical);
        Check(!NativePclEtw_ValidateFlipRequestTei(
                  reinterpret_cast<const TRACE_EVENT_INFO*>(buf.data()),
                  sizeof(TRACE_EVENT_INFO) - 1, EVENT_HEADER_FLAG_64_BIT_HEADER, &min_bytes),
              "undersized TEI buffer is rejected");
        Check(NativePclEtw_ValidateFlipRequestTei(
                  reinterpret_cast<const TRACE_EVENT_INFO*>(buf.data()),
                  buf.size(), EVENT_HEADER_FLAG_64_BIT_HEADER, &min_bytes) &&
                  min_bytes == kNativePclNvidiaDdFlipRequestPayloadBytes,
              "canonical TEI validates to 44 bytes");
    }
    for (const auto index : {1, 3, 5}) {
        for (const auto type : {TDH_INTYPE_POINTER, TDH_INTYPE_SIZET}) {
            auto fields = canonical;
            fields[index].in_type = static_cast<uint16_t>(type);
            const auto bytes = BuildSyntheticTei(fields);
            Check(!NativePclEtw_ValidateFlipRequestTei(reinterpret_cast<const TRACE_EVENT_INFO*>(bytes.data()),
                  bytes.size(), EVENT_HEADER_FLAG_64_BIT_HEADER, nullptr), "pointer in a fixed scalar is incompatible");
        }
    }
    {
        auto fields = canonical;
        fields.insert(fields.begin(), {L"token", TDH_INTYPE_UINT64, 8, 1, 0});
        auto bytes = BuildSyntheticTei(fields);
        Check(!NativePclEtw_ValidateFlipRequestTei(reinterpret_cast<const TRACE_EVENT_INFO*>(bytes.data()),
              bytes.size(), EVENT_HEADER_FLAG_64_BIT_HEADER, nullptr), "wide first token cannot be skipped");
        EventMetadata metadata;
        NativePclNvidiaDdDecodeState state{};
        s_schema = &bytes;
        Check(NativePclEtw_InitNvidiaDdDecodeState(&state, &metadata) == NativePclNvidiaDdMetadataSource::Unavailable &&
              !state.cache_count && metadata.metadata_.empty(), "incompatible schema does not seed v0");
        s_schema = nullptr;
        Check(NativePclEtw_InitNvidiaDdDecodeState(&state, &metadata) == NativePclNvidiaDdMetadataSource::EmbeddedFallback &&
              state.cache_count == 1 && metadata.metadata_.size() == 1, "absent system schema seeds v0");
        auto variant = NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor();
        variant.Keyword |= 1;
        FlipRequestWirePayload payload{};
        s_schema = &bytes;
        Check(NativePclEtw_PrepareNvidiaDdEvent(&metadata, MakeFlipRequestRecord(variant, &payload), &state) ==
              NativePclNvidiaDdEventStatus::MetadataMissing && metadata.metadata_.size() == 1,
              "incompatible new descriptor never receives embedded metadata");
        fields.front() = canonical[1];
        bytes = BuildSyntheticTei(fields);
        Check(!NativePclEtw_ValidateFlipRequestTei(reinterpret_cast<const TRACE_EVENT_INFO*>(bytes.data()),
              bytes.size(), EVENT_HEADER_FLAG_64_BIT_HEADER, nullptr), "duplicate valid token rejected");
        bytes = BuildSyntheticTei(canonical);
        EventMetadata valid;
        Check(NativePclEtw_InitNvidiaDdDecodeState(&state, &valid) == NativePclNvidiaDdMetadataSource::SystemTdh &&
              state.cache_count == 1 && valid.metadata_.empty(), "compatible TDH schema takes precedence");
        s_schema = nullptr;
    }
    {
        auto var_props = canonical;
        var_props.insert(var_props.begin(), {L"prefix", TDH_INTYPE_UNICODESTRING, 0, 1, 0});
        auto buf = BuildSyntheticTei(var_props);
        uint16_t min_bytes = 0;
        Check(!NativePclEtw_ValidateFlipRequestTei(
                  reinterpret_cast<const TRACE_EVENT_INFO*>(buf.data()),
                  buf.size(), EVENT_HEADER_FLAG_64_BIT_HEADER, &min_bytes),
              "variable-length field before required fields is rejected");
    }
    {
        auto big_props = canonical;
        big_props.insert(big_props.begin(), {L"pad", TDH_INTYPE_UINT8, 1024, 65, 0});
        auto buf = BuildSyntheticTei(big_props);
        uint16_t min_bytes = 0;
        Check(!NativePclEtw_ValidateFlipRequestTei(
                  reinterpret_cast<const TRACE_EVENT_INFO*>(buf.data()),
                  buf.size(), EVENT_HEADER_FLAG_64_BIT_HEADER, &min_bytes),
              "required offset exceeding UINT16_MAX is rejected");
    }
    {
        auto ptr_props = canonical;
        ptr_props.back() = {L"alloc", TDH_INTYPE_POINTER, 0, 1, 0};
        auto buf = BuildSyntheticTei(ptr_props);
        uint16_t min_bytes = 0;
        Check(!NativePclEtw_ValidateFlipRequestTei(
                  reinterpret_cast<const TRACE_EVENT_INFO*>(buf.data()),
                  buf.size(), 0, &min_bytes),
              "pointer alloc with header_flags==0 is rejected");
        min_bytes = 0;
        Check(NativePclEtw_ValidateFlipRequestTei(
                  reinterpret_cast<const TRACE_EVENT_INFO*>(buf.data()),
                  buf.size(), EVENT_HEADER_FLAG_64_BIT_HEADER, &min_bytes) &&
                  min_bytes == kNativePclNvidiaDdFlipRequestPayloadBytes,
              "pointer alloc with 64-bit header flag validates to 44 bytes");
        min_bytes = 0;
        Check(NativePclEtw_ValidateFlipRequestTei(
                  reinterpret_cast<const TRACE_EVENT_INFO*>(buf.data()),
                  buf.size(), EVENT_HEADER_FLAG_32_BIT_HEADER, &min_bytes) &&
                  min_bytes == kNativePclNvidiaDdFlipRequestPayloadBytes - 4,
              "pointer alloc with 32-bit header flag validates to 40 bytes");
    }
}
} // namespace

int main()
{
    TestSeededMetadataDecodesAllFlipRequestFields();
    TestPrepareEventEmbeddedFallbackAndNonCanonicalDescriptors();
    TestRuntimeDecodeGuardRejectsInvalidSchemasAndTruncatedPayloads();
    TestEndToEndNvTraceConsumerFlipDelay();
    s_use_system = true;
    TestPrepareAndOptionalSystemTdhParity();
    s_use_system = false;
    TestValidateFlipRequestTeiEdgeCases();
    if (g_failures != 0) {
        std::cerr << g_failures << " native PCL NVIDIA-DD metadata checks failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "native PCL NVIDIA-DD metadata tests passed\n";
    return EXIT_SUCCESS;
}
