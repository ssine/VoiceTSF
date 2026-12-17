#pragma once
#include "input/pen_hold.h"
#include <windows.h>
#include <vector>

namespace voice_tsf_poc {
class VoiceCore;

// All methods run on the coordinator's window thread. The keyboard hook
// never parses HID reports or calls into this object.
class PenInput final {
public:
    bool Enable(HWND window, VoiceCore* core);
    void Disable();
    void DeviceChanged(WPARAM change, HANDLE device);
    void Input(HRAWINPUT input, bool alt_down);
    void Tick(bool alt_down);
    void Cancel();
    bool Enabled() const { return window_ != nullptr; }
    bool Active() const { return hold_.Active(); }
    bool Pending() const { return hold_.Pending(); }
    bool Ready() const { return device_ != nullptr; }

private:
#ifdef VOICE_TSF_CORE_TEST
    friend struct PenInputTestAccess;
#endif
    bool Attach(HANDLE device);
    void Detach();
    void Sample(PenSample sample, DWORD stamp, bool alt_down);
    void Check(DWORD now, bool alt_down);
    HWND Foreground() const;
    HWND window_ = nullptr, target_ = nullptr;
    VoiceCore* core_ = nullptr;
    HANDLE device_ = nullptr;
    std::vector<BYTE> descriptor_;
    PenHold hold_;
};
}
