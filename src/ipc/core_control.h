#pragma once

#include "ui/management_window.h"

#include <cstdint>
#include <functional>
#include <string>

namespace voice_tsf_poc {

#ifdef VOICE_TSF_CORE_CONTROL_TEST
inline constexpr wchar_t kCoreControlWindowClass[] = L"VoiceTsf.Test.CoreControl.v1";
#else
inline constexpr wchar_t kCoreControlWindowClass[] = L"VoiceTsf.CoreControl.v1";
#endif

enum class CoreControlCommand : std::uint32_t {
    kQuery = 1,
    kSetPaused = 2,
    kExit = 3,
    kSetLearningEnabled = 4,
    kEnableLearningEntry = 5,
    kDisableLearningEntry = 6,
    kDeleteLearningEntry = 7,
    kUndoLearningEntry = 8,
    kQueryExtended = 9,
    kPrepareUpgrade = 10,
    kReleaseUpgrade = 11,
    kExitForUpgrade = 12,
};

struct CoreControlStatus {
    bool online = false;
    RuntimeSnapshot runtime;
    bool learning_enabled = true;
    bool extended = false, supports_upgrade = false, initialized = false;
    bool session_open = false, upgrading = false;
    std::uint32_t build_id = 0, supervisor_pid = 0;
    std::uint32_t connected_hosts = 0, compatible_old_hosts = 0, refresh_hosts = 0;
};

struct CoreControlCallbacks {
    // Must only copy an already published snapshot; never wait on the worker.
    std::function<CoreControlStatus()> get_status;
    // Return true when the bounded worker queue accepted the command. Completion
    // and file errors are reported in subsequent status snapshots.
    std::function<bool(CoreControlCommand, bool, std::uint64_t)> dispatch;
};

// Call from the core hidden window's WM_COPYDATA handler. Payloads are fixed-size
// and versioned. The client sends a request with a short deadline; no pointers or
// unbounded strings cross process boundaries.
LRESULT HandleCoreControlRequest(WPARAM wparam, LPARAM lparam,
                                 const CoreControlCallbacks &callbacks);

// Settings-owned instance. Must be used on the thread which created it.
class CoreControlClient final {
  public:
    CoreControlClient() = default;
    ~CoreControlClient();
    bool Initialize(HINSTANCE instance);
    CoreControlStatus Query();
    bool Execute(CoreControlCommand command, bool value = false,
                 std::uint64_t entry_id = 0, std::wstring *error = nullptr);

  private:
    bool Send(CoreControlCommand command, bool value, std::uint64_t entry_id);
    static LRESULT CALLBACK WindowProc(HWND window, UINT message,
                                        WPARAM wparam, LPARAM lparam);
    HWND window_ = nullptr;
    HWND expected_core_ = nullptr;
    std::uint64_t sequence_ = 0;
    bool replied_ = false;
    bool accepted_ = false;
    bool extended_available_ = false;
    CoreControlStatus status_;
};

// Launches only the settings executable beside the core; does not start/restart
// the input service. Existing settings process is reused.
bool LaunchSettings(const std::filesystem::path &base_directory,
                    ManagementPage page = ManagementPage::kStatus);

} // namespace voice_tsf_poc
