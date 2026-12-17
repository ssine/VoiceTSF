#include "input/pen_input.h"
#include "core/voice_core.h"
extern "C" {
#include <hidsdi.h>
}
#include <algorithm>
#include <cwchar>

namespace voice_tsf_poc {
namespace {
constexpr USHORT kDigitizer = 0x0d, kPen = 0x02;
constexpr wchar_t kReadyProperty[] = L"VoiceTsf.SurfacePen.Ready";
// Only accept the Surface digitizer/report layout verified on this device.
constexpr DWORD kReportSize = 23;
constexpr BYTE kReportId = 7;
constexpr LONG kMaxLatencyMs = 150;
}

bool PenInput::Enable(HWND window, VoiceCore* core) {
    if (Enabled()) return true;
    RAWINPUTDEVICE reg{kDigitizer, kPen, RIDEV_INPUTSINK | RIDEV_DEVNOTIFY, window};
    if (!RegisterRawInputDevices(&reg, 1, sizeof(reg))) return false;
    window_ = window;
    core_ = core;
    // Windows also sends GIDC_ARRIVAL for existing devices. Enumerating now
    // makes readiness observable immediately, even before the first hover.
    UINT count = 0;
    if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) == 0 &&
        count > 0 && count <= 4096) {
        std::vector<RAWINPUTDEVICELIST> devices(count);
        const auto got = GetRawInputDeviceList(devices.data(), &count, sizeof(RAWINPUTDEVICELIST));
        if (got != UINT(-1)) {
            for (UINT i = 0; i < got; ++i)
                if (devices[i].dwType == RIM_TYPEHID && Attach(devices[i].hDevice)) break;
        }
    }
    return true;
}

void PenInput::Disable() {
    if (!Enabled()) return;
    Detach();
    RAWINPUTDEVICE reg{kDigitizer, kPen, RIDEV_REMOVE, nullptr};
    RegisterRawInputDevices(&reg, 1, sizeof(reg));
    window_ = nullptr;
    core_ = nullptr;
}

bool PenInput::Attach(HANDLE device) {
    if (!device || device_) return device && device == device_;
    wchar_t path[1024] = {};
    UINT size = 1024;
    if (GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, path, &size) == UINT(-1)) return false;
    CharUpperBuffW(path, lstrlenW(path));
    if (!wcsstr(path, L"#MSHW0585&COL06#")) return false;

    size = 0;
    if (GetRawInputDeviceInfoW(device, RIDI_PREPARSEDDATA, nullptr, &size) == UINT(-1)
        || !size || size > 65536) return false;
    std::vector<BYTE> descriptor(size);
    if (GetRawInputDeviceInfoW(device, RIDI_PREPARSEDDATA, descriptor.data(), &size) == UINT(-1))
        return false;
    HIDP_CAPS caps{};
    if (HidP_GetCaps(reinterpret_cast<PHIDP_PREPARSED_DATA>(descriptor.data()), &caps) != HIDP_STATUS_SUCCESS ||
        caps.UsagePage != kDigitizer || caps.Usage != kPen || caps.InputReportByteLength != kReportSize)
        return false;
    descriptor_.swap(descriptor);
    device_ = device;
    SetPropW(window_, kReadyProperty, reinterpret_cast<HANDLE>(1));
    return true;
}

void PenInput::Detach() {
    Cancel();
    RemovePropW(window_, kReadyProperty);
    device_ = nullptr;
    descriptor_.clear();
}

void PenInput::DeviceChanged(WPARAM change, HANDLE device) {
    if (!Enabled()) return;
    if (change == GIDC_REMOVAL && device == device_) Detach();
    if (change == GIDC_ARRIVAL) Attach(device);
}

void PenInput::Input(HRAWINPUT input, bool alt_down) {
    if (!Enabled()) return;
    alignas(RAWINPUT) BYTE buffer[4096];
    UINT size = sizeof(buffer);
    const UINT bytes = GetRawInputData(input, RID_INPUT, buffer, &size, sizeof(RAWINPUTHEADER));
    constexpr auto header = offsetof(RAWINPUT, data) + offsetof(RAWHID, bRawData);
    if (bytes == UINT(-1) || bytes < header || bytes > sizeof(buffer)) return;
    const auto& raw = *reinterpret_cast<const RAWINPUT*>(buffer);
    if (raw.header.dwType != RIM_TYPEHID || !Attach(raw.header.hDevice)) return;
    auto& hid = raw.data.hid;
    if (hid.dwSizeHid != kReportSize || hid.dwCount > (bytes - header) / kReportSize) return;
    const DWORD stamp = static_cast<DWORD>(GetMessageTime());
    if (static_cast<LONG>(GetTickCount() - stamp) > kMaxLatencyMs) { Cancel(); return; }
    auto descriptor = reinterpret_cast<PHIDP_PREPARSED_DATA>(descriptor_.data());
    for (DWORD i = 0; i < hid.dwCount; ++i) {
        auto report = reinterpret_cast<PCHAR>(buffer + header + i * kReportSize);
        if (report[0] != kReportId) continue;
        USAGE usages[32]{};
        ULONG count = 32;
        if (HidP_GetUsages(HidP_Input, kDigitizer, 0, usages, &count,
                           descriptor, report, kReportSize) != HIDP_STATUS_SUCCESS) {
            Cancel();
            return;
        }
        const auto on = [&](USAGE u) { return std::find(usages, usages + count, u) != usages + count; };
        Sample({on(0x32), on(0x44), on(0x42), on(0x45) || on(0x3c)}, stamp, alt_down);
    }
}

HWND PenInput::Foreground() const {
#ifdef VOICE_TSF_CORE_TEST
    return window_;
#else
    return GetForegroundWindow();
#endif
}

void PenInput::Sample(PenSample sample, DWORD stamp, bool alt_down) {
    using Action = PenHold::Action;
    switch (hold_.Feed(sample, stamp)) {
        case Action::Arm: {
            const auto view = core_->View();
            target_ = Foreground();
            if (!target_ || alt_down || !view.initialized || view.paused || view.upgrading ||
                core_->SessionOpen()) Cancel();
            break;
        }
        case Action::Start:
            if (alt_down || !target_ || target_ != Foreground() || !core_->RequestStart(target_)) {
                // A rejected start never acquires ownership of another session.
                hold_.Reset();
                target_ = nullptr;
            }
            break;
        case Action::Stop:
            if (target_ != Foreground()) core_->RequestCancel();
            else core_->RequestStop();
            target_ = nullptr;
            break;
        case Action::Cancel:
            core_->RequestCancel();
            target_ = nullptr;
            break;
        case Action::None:
            break;
    }
}

void PenInput::Cancel() {
    if (hold_.Reset() == PenHold::Action::Cancel) core_->RequestCancel();
    target_ = nullptr;
}

void PenInput::Check(DWORD now, bool alt_down) {
    if (!hold_.Busy()) return;
    if (hold_.Expired(now) || target_ != Foreground() ||
        (Pending() && (alt_down || core_->SessionOpen())) ||
        (Active() && !core_->SessionOpen())) Cancel();
}

void PenInput::Tick(bool alt_down) {
    if (hold_.Busy()) Check(GetTickCount(), alt_down);
}
} // namespace voice_tsf_poc
