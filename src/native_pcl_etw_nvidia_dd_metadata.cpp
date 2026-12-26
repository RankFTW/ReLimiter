#include "native_pcl_etw_nvidia_dd_metadata.h"

#include <tdh.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <limits>
#include <vector>

#include "ETW/Microsoft_Windows_EventMetadata.h"
#include "ETW/NV_DD.h"
#include "TraceConsumer.hpp"

namespace
{
    struct FlipRequestPropertySpec
    {
        const wchar_t* name;
        uint16_t in_type;
        uint16_t out_type;
        uint16_t length;
    };

    // Matches FlipRequestData in deps/presentmon/PresentMon/ddETWExternal.xml.
    // Order matters: EventMetadata walks properties sequentially to sum offsets.
    constexpr std::array<FlipRequestPropertySpec, 8> kFlipRequestProperties = {{
        { L"presentId",     TDH_INTYPE_UINT64,   TDH_OUTTYPE_UNSIGNEDLONG, 8 },
        { L"token",         TDH_INTYPE_UINT32,   TDH_OUTTYPE_UNSIGNEDINT,  4 },
        { L"delay",         TDH_INTYPE_UINT32,   TDH_OUTTYPE_UNSIGNEDINT,  4 },
        { L"ts",            TDH_INTYPE_UINT64,   TDH_OUTTYPE_UNSIGNEDLONG, 8 },
        { L"head",          TDH_INTYPE_UINT32,   TDH_OUTTYPE_UNSIGNEDINT,  4 },
        { L"vidPnSourceId", TDH_INTYPE_UINT32,   TDH_OUTTYPE_UNSIGNEDINT,  4 },
        { L"gpu",           TDH_INTYPE_UINT32,   TDH_OUTTYPE_UNSIGNEDINT,  4 },
        { L"alloc",         TDH_INTYPE_HEXINT64, TDH_OUTTYPE_HEXINT64,     8 },
    }};

    constexpr size_t TotalFlipRequestPayloadBytes() noexcept
    {
        size_t total = 0;
        for (const FlipRequestPropertySpec& property : kFlipRequestProperties) {
            total += property.length;
        }
        return total;
    }

    static_assert(
        TotalFlipRequestPayloadBytes() == kNativePclNvidiaDdFlipRequestPayloadBytes,
        "FlipRequestData property lengths must equal packed payload size");

    bool IsFlipRequestV0(const EVENT_DESCRIPTOR& descriptor) noexcept
    {
        return descriptor.Id == NvidiaDisplayDriver_Events::FlipRequest::Id &&
            descriptor.Version == NvidiaDisplayDriver_Events::FlipRequest::Version;
    }

    bool DescriptorEquals(
        const EVENT_DESCRIPTOR& lhs,
        const EVENT_DESCRIPTOR& rhs) noexcept
    {
        return std::memcmp(&lhs, &rhs, sizeof(EVENT_DESCRIPTOR)) == 0;
    }

    bool IsVariableLengthProperty(const EVENT_PROPERTY_INFO& property) noexcept
    {
        if ((property.Flags & (PropertyStruct | PropertyParamCount | PropertyParamLength)) != 0) {
            return true;
        }
        switch (property.nonStructType.InType) {
        case TDH_INTYPE_UNICODESTRING:
        case TDH_INTYPE_ANSISTRING:
        case TDH_INTYPE_SID:
        case TDH_INTYPE_WBEMSID:
            return true;
        default:
            return false;
        }
    }

    bool IsPointerInType(uint16_t in_type) noexcept
    {
        return in_type == TDH_INTYPE_POINTER || in_type == TDH_INTYPE_SIZET;
    }

    // NVIDIA-DD-External (nvlddmkm.sys) is a kernel driver whose pointer width
    // follows the OS kernel architecture, not a WOW64 user-mode process's.
    uint16_t KernelProbeEventHeaderFlags() noexcept
    {
#if defined(_WIN64)
        return EVENT_HEADER_FLAG_64_BIT_HEADER;
#else
        BOOL is_wow64 = FALSE;
        if (IsWow64Process(GetCurrentProcess(), &is_wow64) && is_wow64) {
            return EVENT_HEADER_FLAG_64_BIT_HEADER;
        }
        return EVENT_HEADER_FLAG_32_BIT_HEADER;
#endif
    }

    // Validates that a TDH TRACE_EVENT_INFO contains the four scalar fields
    // NVTraceConsumer::HandleNvidiaDisplayDriverEvent reads with compatible sizes,
    // and computes the minimum fixed payload length required to read them safely.
    bool ValidateSystemFlipRequestTei(
        const TRACE_EVENT_INFO& tei,
        size_t buffer_size,
        uint16_t header_flags,
        uint16_t* min_payload_bytes) noexcept
    {
        const auto* base = reinterpret_cast<const uint8_t*>(&tei);
        const size_t array_offset = offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray);

        bool found_alloc = false;
        bool found_vid_pn_source_id = false;
        bool found_ts = false;
        bool found_token = false;

        bool fixed_offset_known = true;
        size_t running_offset = 0;
        size_t required_bytes = 0;

        for (ULONG index = 0; index < tei.TopLevelPropertyCount; ++index) {
            const size_t entry_end =
                array_offset + (static_cast<size_t>(index) + 1) * sizeof(EVENT_PROPERTY_INFO);
            if (entry_end > buffer_size) {
                return false;
            }

            const EVENT_PROPERTY_INFO& property = tei.EventPropertyInfoArray[index];
            size_t element_size = 0;
            bool property_size_known = false;
            if (IsVariableLengthProperty(property)) {
                fixed_offset_known = false;
            }
            else if (IsPointerInType(property.nonStructType.InType)) {
                if ((header_flags & (EVENT_HEADER_FLAG_32_BIT_HEADER | EVENT_HEADER_FLAG_64_BIT_HEADER)) != 0) {
                    element_size = (header_flags & EVENT_HEADER_FLAG_64_BIT_HEADER) ? 8 : 4;
                    property_size_known = property.count > 0;
                }
                else {
                    fixed_offset_known = false;
                }
            }
            else if (property.length > 0 && property.count > 0) {
                element_size = property.length;
                property_size_known = true;
            }
            else {
                fixed_offset_known = false;
            }

            const wchar_t* name = nullptr;
            if (property.NameOffset != 0 &&
                property.NameOffset < buffer_size &&
                (property.NameOffset % alignof(wchar_t)) == 0) {
                const size_t max_chars = (buffer_size - property.NameOffset) / sizeof(wchar_t);
                const auto* candidate = reinterpret_cast<const wchar_t*>(base + property.NameOffset);
                if (wcsnlen(candidate, max_chars) < max_chars) {
                    name = candidate;
                }
            }

            const bool scalar = !IsVariableLengthProperty(property) && property.count == 1;
            if (name != nullptr && scalar) {
                bool matched = false;
                size_t matched_size = element_size;
                if (!found_alloc && std::wcscmp(name, L"alloc") == 0) {
                    const bool valid_alloc =
                        property.length == sizeof(uint64_t) ||
                        IsPointerInType(property.nonStructType.InType);
                    if (valid_alloc) {
                        found_alloc = true;
                        matched = true;
                    }
                }
                else if (!found_vid_pn_source_id && std::wcscmp(name, L"vidPnSourceId") == 0) {
                    if (property.length == sizeof(uint32_t)) {
                        found_vid_pn_source_id = true;
                        matched = true;
                    }
                }
                else if (!found_ts && std::wcscmp(name, L"ts") == 0) {
                    if (property.length == sizeof(uint64_t)) {
                        found_ts = true;
                        matched = true;
                    }
                }
                else if (!found_token && std::wcscmp(name, L"token") == 0) {
                    if (property.length == sizeof(uint32_t)) {
                        found_token = true;
                        matched = true;
                    }
                }

                if (matched) {
                    if (!fixed_offset_known || !property_size_known ||
                        matched_size > (std::numeric_limits<size_t>::max)() - running_offset) {
                        return false;
                    }
                    required_bytes = (std::max)(required_bytes, running_offset + matched_size);
                }
            }

            if (fixed_offset_known && property_size_known) {
                if (element_size > 0 &&
                    property.count > (std::numeric_limits<size_t>::max)() / element_size) {
                    return false;
                }
                const size_t prop_bytes = element_size * property.count;
                if (prop_bytes > (std::numeric_limits<size_t>::max)() - running_offset) {
                    return false;
                }
                running_offset += prop_bytes;
            }
            else {
                fixed_offset_known = false;
            }
        }

        if (!(found_alloc && found_vid_pn_source_id && found_ts && found_token)) {
            return false;
        }
        if (required_bytes == 0 || required_bytes > (std::numeric_limits<uint16_t>::max)()) {
            return false;
        }

        if (min_payload_bytes != nullptr) {
            *min_payload_bytes = static_cast<uint16_t>(required_bytes);
        }
        return true;
    }

    bool QuerySystemFlipRequestMetadata(
        const EVENT_RECORD& event_record,
        uint16_t* min_payload_bytes) noexcept
    {
        try {
            EVENT_RECORD probe = event_record;
            ULONG buffer_size = 0;
            ULONG status = TdhGetEventInformation(
                &probe, 0, nullptr, nullptr, &buffer_size);
            if (status != ERROR_INSUFFICIENT_BUFFER ||
                buffer_size < sizeof(TRACE_EVENT_INFO)) {
                return false;
            }

            std::vector<uint8_t> buffer(buffer_size, 0);
            auto* tei = reinterpret_cast<TRACE_EVENT_INFO*>(buffer.data());
            status = TdhGetEventInformation(&probe, 0, nullptr, tei, &buffer_size);
            if (status != ERROR_SUCCESS ||
                buffer_size < sizeof(TRACE_EVENT_INFO) ||
                tei->TopLevelPropertyCount < 4) {
                return false;
            }

            return ValidateSystemFlipRequestTei(
                *tei, buffer_size, probe.EventHeader.Flags, min_payload_bytes);
        }
        catch (...) {
            return false;
        }
    }

    void RememberDescriptor(
        NativePclNvidiaDdDecodeState* state,
        const EVENT_DESCRIPTOR& descriptor,
        uint16_t min_payload_bytes,
        bool ready) noexcept
    {
        for (uint8_t index = 0; index < state->cache_count; ++index) {
            if (DescriptorEquals(state->cache[index].descriptor, descriptor)) {
                state->cache[index].min_payload_bytes = min_payload_bytes;
                state->cache[index].ready = ready;
                return;
            }
        }

        const uint8_t slot = state->cache_count < NativePclNvidiaDdDecodeState::kDescriptorCacheCapacity
            ? state->cache_count++
            : static_cast<uint8_t>(NativePclNvidiaDdDecodeState::kDescriptorCacheCapacity - 1);
        state->cache[slot].descriptor = descriptor;
        state->cache[slot].min_payload_bytes = min_payload_bytes;
        state->cache[slot].ready = ready;
    }
}

EVENT_DESCRIPTOR NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor() noexcept
{
    EVENT_DESCRIPTOR descriptor{};
    descriptor.Id = NvidiaDisplayDriver_Events::FlipRequest::Id;
    descriptor.Version = NvidiaDisplayDriver_Events::FlipRequest::Version;
    descriptor.Channel = NvidiaDisplayDriver_Events::FlipRequest::Channel;
    descriptor.Level = NvidiaDisplayDriver_Events::FlipRequest::Level;
    descriptor.Opcode = NvidiaDisplayDriver_Events::FlipRequest::Opcode;
    descriptor.Task = NvidiaDisplayDriver_Events::FlipRequest::Task;
    descriptor.Keyword = static_cast<ULONGLONG>(
        NvidiaDisplayDriver_Events::FlipRequest::Keyword);
    return descriptor;
}

bool NativePclEtw_HasSystemNvidiaDdFlipRequestMetadata() noexcept
{
    EVENT_RECORD probe{};
    probe.EventHeader.ProviderId = NvidiaDisplayDriver_Events::GUID;
    probe.EventHeader.EventDescriptor =
        NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor();
    probe.EventHeader.Flags = KernelProbeEventHeaderFlags();
    return QuerySystemFlipRequestMetadata(probe, nullptr);
}

bool NativePclEtw_SeedNvidiaDdFlipRequestMetadata(
    EventMetadata* metadata,
    const EVENT_DESCRIPTOR& descriptor) noexcept
{
    // EventMetadata::AddMetadata ignores Channel 0xB (TraceLogging).
    if (metadata == nullptr || !IsFlipRequestV0(descriptor) ||
        descriptor.Channel == 0xB) {
        return false;
    }

    try {
        constexpr size_t kHeaderSize =
            offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray) +
            kFlipRequestProperties.size() * sizeof(EVENT_PROPERTY_INFO);
        constexpr size_t kNameStartOffset =
            (kHeaderSize + alignof(wchar_t) - 1) & ~(alignof(wchar_t) - 1);

        size_t total_size = kNameStartOffset;
        for (const FlipRequestPropertySpec& property : kFlipRequestProperties) {
            total_size += (std::wcslen(property.name) + 1) * sizeof(wchar_t);
        }
        if (total_size > std::numeric_limits<USHORT>::max()) {
            return false;
        }

        std::vector<uint8_t> buffer(total_size, 0);
        auto* tei = reinterpret_cast<TRACE_EVENT_INFO*>(buffer.data());
        tei->ProviderGuid = NvidiaDisplayDriver_Events::GUID;
        tei->EventDescriptor = descriptor;
        tei->DecodingSource = DecodingSourceXMLFile;
        tei->PropertyCount = static_cast<ULONG>(kFlipRequestProperties.size());
        tei->TopLevelPropertyCount = static_cast<ULONG>(kFlipRequestProperties.size());
        tei->Flags = TEMPLATE_EVENT_DATA;

        size_t name_offset = kNameStartOffset;
        for (size_t index = 0; index < kFlipRequestProperties.size(); ++index) {
            const FlipRequestPropertySpec& spec = kFlipRequestProperties[index];
            EVENT_PROPERTY_INFO& property = tei->EventPropertyInfoArray[index];
            property.Flags = static_cast<PROPERTY_FLAGS>(0);
            property.NameOffset = static_cast<ULONG>(name_offset);
            property.nonStructType.InType = spec.in_type;
            property.nonStructType.OutType = spec.out_type;
            property.nonStructType.MapNameOffset = 0;
            property.count = 1;
            property.length = spec.length;
            property.Reserved = 0;

            const size_t name_bytes = (std::wcslen(spec.name) + 1) * sizeof(wchar_t);
            std::memcpy(buffer.data() + name_offset, spec.name, name_bytes);
            name_offset += name_bytes;
        }

        EVENT_RECORD metadata_record{};
        metadata_record.EventHeader.ProviderId = Microsoft_Windows_EventMetadata::GUID;
        metadata_record.EventHeader.EventDescriptor.Opcode =
            Microsoft_Windows_EventMetadata::EventInfo::Opcode;
        metadata_record.UserData = buffer.data();
        metadata_record.UserDataLength = static_cast<USHORT>(buffer.size());

        metadata->AddMetadata(&metadata_record);
        return true;
    }
    catch (...) {
        return false;
    }
}

bool NativePclEtw_ValidateFlipRequestTei(
    const _TRACE_EVENT_INFO* tei,
    size_t buffer_size,
    uint16_t header_flags,
    uint16_t* min_payload_bytes) noexcept
{
    if (tei == nullptr || buffer_size < sizeof(TRACE_EVENT_INFO)) {
        return false;
    }
    return ValidateSystemFlipRequestTei(*tei, buffer_size, header_flags, min_payload_bytes);
}

NativePclNvidiaDdMetadataSource NativePclEtw_InitNvidiaDdDecodeState(
    NativePclNvidiaDdDecodeState* state,
    EventMetadata* metadata) noexcept
{
    if (state != nullptr) {
        *state = {};
    }
    if (metadata == nullptr) {
        return NativePclNvidiaDdMetadataSource::Unavailable;
    }

    const EVENT_DESCRIPTOR canonical =
        NativePclEtw_CanonicalNvidiaDdFlipRequestDescriptor();
    EVENT_RECORD probe{};
    probe.EventHeader.ProviderId = NvidiaDisplayDriver_Events::GUID;
    probe.EventHeader.EventDescriptor = canonical;
    probe.EventHeader.Flags = KernelProbeEventHeaderFlags();

    uint16_t min_payload_bytes = kNativePclNvidiaDdFlipRequestPayloadBytes;
    if (QuerySystemFlipRequestMetadata(probe, &min_payload_bytes)) {
        if (state != nullptr) {
            state->source = NativePclNvidiaDdMetadataSource::SystemTdh;
            RememberDescriptor(state, canonical, min_payload_bytes, true);
        }
        return NativePclNvidiaDdMetadataSource::SystemTdh;
    }

    if (NativePclEtw_SeedNvidiaDdFlipRequestMetadata(metadata, canonical)) {
        if (state != nullptr) {
            state->source = NativePclNvidiaDdMetadataSource::EmbeddedFallback;
            RememberDescriptor(
                state, canonical, kNativePclNvidiaDdFlipRequestPayloadBytes, true);
        }
        return NativePclNvidiaDdMetadataSource::EmbeddedFallback;
    }

    return NativePclNvidiaDdMetadataSource::Unavailable;
}

NativePclNvidiaDdMetadataSource NativePclEtw_PrepareNvidiaDdMetadata(
    EventMetadata* metadata) noexcept
{
    return NativePclEtw_InitNvidiaDdDecodeState(nullptr, metadata);
}

NativePclNvidiaDdEventStatus NativePclEtw_PrepareNvidiaDdEvent(
    EventMetadata* metadata,
    const EVENT_RECORD& event_record,
    NativePclNvidiaDdDecodeState* state) noexcept
{
    const EVENT_DESCRIPTOR& descriptor = event_record.EventHeader.EventDescriptor;
    if (descriptor.Id != NvidiaDisplayDriver_Events::FlipRequest::Id) {
        return NativePclNvidiaDdEventStatus::Ignored;
    }
    if (metadata == nullptr || state == nullptr) {
        return NativePclNvidiaDdEventStatus::MetadataMissing;
    }

    for (uint8_t index = 0; index < state->cache_count; ++index) {
        const NativePclNvidiaDdCachedDescriptor& entry = state->cache[index];
        if (!DescriptorEquals(entry.descriptor, descriptor)) {
            continue;
        }
        if (!entry.ready) {
            return NativePclNvidiaDdEventStatus::MetadataMissing;
        }
        if (event_record.UserData == nullptr ||
            event_record.UserDataLength < entry.min_payload_bytes) {
            return NativePclNvidiaDdEventStatus::PayloadTruncated;
        }
        return NativePclNvidiaDdEventStatus::Ready;
    }

    if (state->source == NativePclNvidiaDdMetadataSource::Unavailable) {
        return NativePclNvidiaDdEventStatus::MetadataMissing;
    }

    bool ready = false;
    uint16_t min_payload_bytes = 0;
    const bool is_v0 = IsFlipRequestV0(descriptor);
    if (state->source == NativePclNvidiaDdMetadataSource::SystemTdh ||
        !is_v0 ||
        descriptor.Channel == 0xB) {
        ready = QuerySystemFlipRequestMetadata(event_record, &min_payload_bytes);
    }

    if (!ready && is_v0 && descriptor.Channel != 0xB) {
        // Avoid polluting EventMetadata with a truncated unknown v0 record.
        if (event_record.UserData == nullptr ||
            event_record.UserDataLength < kNativePclNvidiaDdFlipRequestPayloadBytes) {
            return NativePclNvidiaDdEventStatus::PayloadTruncated;
        }
        if (NativePclEtw_SeedNvidiaDdFlipRequestMetadata(metadata, descriptor)) {
            ready = true;
            min_payload_bytes = kNativePclNvidiaDdFlipRequestPayloadBytes;
        }
    }

    RememberDescriptor(state, descriptor, min_payload_bytes, ready);
    if (!ready) {
        return NativePclNvidiaDdEventStatus::MetadataMissing;
    }
    if (event_record.UserData == nullptr ||
        event_record.UserDataLength < min_payload_bytes) {
        return NativePclNvidiaDdEventStatus::PayloadTruncated;
    }
    return NativePclNvidiaDdEventStatus::Ready;
}
