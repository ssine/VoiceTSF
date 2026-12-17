#pragma once

#include "build_info.h"

#include <cstdint>
#include <string>
#include <windows.h>

namespace voice_tsf_poc {

inline constexpr wchar_t kCommandWindowClass[] = L"VoiceTsfPoc.CommandWindow.2B78F506";
inline constexpr wchar_t kEditEventWindowClass[] = L"VoiceTsfPoc.EditEventWindow.2B78F506";
#ifdef VOICE_TSF_ISOLATED_TEST
inline constexpr wchar_t kCommandPipeName[] = L"\\\\.\\pipe\\VoiceTsf.IsolatedRegression.v2";
inline constexpr wchar_t kEventPipeName[] = L"\\\\.\\pipe\\VoiceTsf.IsolatedEvents.v2";
#else
inline constexpr wchar_t kCommandPipeName[] = L"\\\\.\\pipe\\VoiceTsf.Command.2B78F506.v2";
inline constexpr wchar_t kEventPipeName[] = L"\\\\.\\pipe\\VoiceTsf.Events.2B78F506.v2";
#endif
inline constexpr ULONG_PTR kCopyDataMagic = 0x56545346; // "VTSF"
inline constexpr ULONG_PTR kEditEventCopyDataMagic = 0x56544545; // "VTEE"
inline constexpr std::uint32_t kPipeHelloMagic = 0x56485043; // "VHPC"
inline constexpr std::uint32_t kPipeResponseMagic = 0x56525043; // "VRPC"
inline constexpr std::uint64_t kCommandRejectedPrefix = 0x5654000000000000ULL;
inline constexpr std::uint64_t kCommandRejectedMask = 0xFFFF000000000000ULL;
inline constexpr std::uint32_t kProtocolVersion = 2;
inline constexpr std::uint32_t kMaxTextCodeUnits = 32768;
inline constexpr std::uint32_t kMaxEditEventRanges = 64;
inline constexpr UINT kPipeDispatchMessage = WM_APP + 0x506;
inline constexpr UINT kSampleAnchorMessage = WM_APP + 0x507;
inline constexpr UINT kPipeLostMessage = WM_APP + 0x508;

enum class Command : std::uint32_t {
    kPing = 0,
    kBegin = 1,
    kUpdate = 2,
    kCommit = 3,
    kCancel = 4,
    // Optional v2 queries. Never change framing or send an active sequence.
    kQueryCapabilities = 5,
    kQueryBuild = 6,
};

enum HostCapability : std::uint32_t {
    kCapabilityEditAppliedAck = 1u << 0,
    kCapabilityCancelGate = 1u << 1,
    kCapabilityContextBinding = 1u << 2,
    kCapabilityCaretEvents = 1u << 3,
    kCapabilityCorrectionEvents = 1u << 4,
    kCapabilityDiagnostics = 1u << 5,
    kCapabilitySafeUnload = 1u << 6,
    kCapabilityTextHistory = 1u << 7,
};
// Deployed v2 already provides this contract. A deterministic refusal of an
// optional query identifies that baseline; it is not an incompatible host.
inline constexpr std::uint32_t kV2BaselineCapabilities =
    kCapabilityEditAppliedAck | kCapabilityCancelGate | kCapabilityContextBinding |
    kCapabilityCaretEvents | kCapabilityCorrectionEvents;
inline constexpr std::uint32_t kRequiredHostCapabilities = kV2BaselineCapabilities;
inline constexpr std::uint32_t kCurrentHostCapabilities = kV2BaselineCapabilities |
    kCapabilityDiagnostics | kCapabilitySafeUnload | kCapabilityTextHistory;
inline constexpr bool HasRequiredHostCapabilities(std::uint32_t capabilities) {
    return (capabilities & kRequiredHostCapabilities) == kRequiredHostCapabilities;
}

struct CommandHeader {
    std::uint32_t version;
    std::uint32_t command;
    std::uint32_t text_code_units;
    std::uint32_t reserved;
    std::uint64_t sequence;
    std::uint64_t expected_foreground_window = 0;
};

static_assert(sizeof(CommandHeader) == 32, "Version 2 binds the originating window.");

struct PipeHello {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t process_id;
    std::uint32_t thread_id;
    std::uint64_t instance_id;
};

struct PipeResponse {
    std::uint32_t magic;
    std::uint32_t version;
    std::int32_t result;
    std::uint32_t reserved;
};

static_assert(sizeof(PipeHello) == 24, "Version 2 instance binding.");
static_assert(sizeof(PipeResponse) == 16, "The named-pipe response must remain stable.");

enum EditEventFlags : std::uint32_t {
    kEditEventCompositionActive = 1u << 0,
};

struct EditEventHeader {
    std::uint32_t version;
    std::uint32_t process_id;
    std::uint32_t thread_id;
    std::uint32_t range_count;
    std::uint64_t sequence;
    std::uint32_t flags;
    std::uint32_t reserved;
};

struct EditEventRange {
    std::int32_t start;
    std::int32_t length;
};

static_assert(sizeof(EditEventHeader) == 32, "The edit-event protocol must remain stable.");
static_assert(sizeof(EditEventRange) == 8, "The edit-range protocol must remain stable.");

enum class ServiceEventKind : std::uint32_t {
    kCaret = 1, kSessionLost = 2, kEditApplied = 3, kUserCorrection = 4,
};
enum class AnchorQuality : std::uint32_t {
    kUnavailable = 0, kExact = 1, kApproximate = 2, kViewFallback = 3,
};
enum ServiceEventFlags : std::uint32_t {
    kCandidateVisible = 1u << 0, kLayoutPending = 1u << 1,
    kClipped = 1u << 2, kTextConflict = 1u << 3,
};
// No pointers or architecture-dependent fields on the wire. Coordinates are
// signed virtual-desktop physical pixels. Strings follow as UTF-16 code units.
struct ServiceEventHeader {
    std::uint32_t version = kProtocolVersion;
    ServiceEventKind kind = ServiceEventKind::kCaret;
    std::uint32_t process_id = 0, thread_id = 0;
    std::uint64_t instance_id = 0, sequence = 0, context_token = 0;
    std::uint64_t generation = 0, revision = 0, sampled_ms = 0;
    std::uint64_t source_hwnd = 0;
    RECT caret_rect = {}, view_rect = {};
    AnchorQuality quality = AnchorQuality::kUnavailable;
    std::uint32_t flags = 0, source_dpi = 96;
    std::int32_t result = S_OK;
    std::uint32_t command = 0, before_units = 0, after_units = 0, reserved = 0;
};
static_assert(sizeof(ServiceEventHeader) == 136, "Event v2 wire layout.");
struct ServiceEvent : ServiceEventHeader {
    std::wstring before, after;
};
inline std::wstring SessionCancelEventName(std::uint64_t instance, std::uint64_t sequence) {
    return L"Local\\VoiceTsf.Cancel.v2." + std::to_wstring(instance) + L"." +
           std::to_wstring(sequence);
}

} // namespace voice_tsf_poc
