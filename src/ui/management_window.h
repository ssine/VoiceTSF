#pragma once

#include "history/learning_store.h"

#include <windows.h>

#include <filesystem>
#include <functional>
#include <string>

namespace voice_tsf_poc {

enum class ManagementPage : WPARAM {
    kStatus = 0,
    kVocabulary = 1,
    kHistory = 2,
    kLearning = 3,
};

enum class RuntimePhase {
    kReady,
    kListening,
    kProcessing,
    kPaused,
    kOffline,
};

struct RuntimeSnapshot {
    RuntimePhase phase = RuntimePhase::kReady;
    DWORD process_id = 0;
    bool locked = false;
    std::size_t hotword_count = 0;
    std::wstring last_error;
    std::uint32_t build_id = 0, connected_hosts = 0, compatible_old_hosts = 0, refresh_hosts = 0;
    bool upgrading = false;
};

enum class LearningAction { kEnable, kDisable, kDelete, kUndo };

struct ManagementCallbacks {
    std::function<RuntimeSnapshot()> get_runtime;
    std::function<void(bool)> set_paused;
    std::function<void()> request_exit;
    std::function<LearningSnapshot()> get_learning;
    std::function<void(bool)> set_learning_enabled;
    std::function<void(LearningAction, std::uint64_t)> edit_learning;
};

#ifdef VOICE_TSF_MANAGEMENT_TEST
inline constexpr wchar_t kManagementWindowClass[] = L"VoiceTsf.Test.ManagementWindow";
#else
inline constexpr wchar_t kManagementWindowClass[] = L"VoiceTsf.ManagementWindow";
#endif
inline constexpr UINT kMessageShowManagement = WM_APP + 210;

bool NotifyExistingManagementWindow(ManagementPage page);

class ManagementWindow final {
  public:
    ManagementWindow() = default;
    ~ManagementWindow();

    bool Initialize(HINSTANCE instance,
                    std::filesystem::path base_directory,
                    std::filesystem::path vocabulary_path,
                    std::filesystem::path history_path,
                    ManagementCallbacks callbacks,
                    bool show_tray_icon = true);
    void Show(ManagementPage page = ManagementPage::kStatus);
    void Refresh();
    void Shutdown();

  private:
    bool CreateControls();
    bool AddTrayIcon();
    void RemoveTrayIcon();
    void Layout();
    void ShowSelectedPage(ManagementPage page);
    void RefreshRuntime();
    void RefreshVocabulary();
    void RefreshHistory();
    void CopySelectedHistory();
    void ShowHistoryDetails();
    void ShowAgentPrompt();
    void ShowAgentMemories();
    void RefreshLearning();
    void RefreshLearningEvidence();
    void ShowTrayMenu();
    void HandleCommand(UINT command);
    void OpenPath(const std::filesystem::path &path);
    void ApplyFont(HWND control, HFONT font = nullptr);
    HICON LoadAppIcon(int width, int height);

    static LRESULT CALLBACK WindowProc(HWND window,
                                       UINT message,
                                       WPARAM wparam,
                                       LPARAM lparam);
    LRESULT HandleWindowMessage(UINT message, WPARAM wparam, LPARAM lparam);

    HINSTANCE instance_ = nullptr;
    HWND window_ = nullptr;
    HWND title_ = nullptr;
    HWND summary_ = nullptr;
    HWND tabs_ = nullptr;
    HWND status_panel_ = nullptr;
    HWND status_state_ = nullptr;
    HWND status_details_ = nullptr;
    HWND pause_button_ = nullptr;
    HWND open_folder_button_ = nullptr;
    HWND exit_button_ = nullptr;
    HWND vocabulary_panel_ = nullptr;
    HWND vocabulary_list_ = nullptr;
    HWND vocabulary_hint_ = nullptr;
    HWND edit_vocabulary_button_ = nullptr;
    HWND refresh_vocabulary_button_ = nullptr;
    HWND history_panel_ = nullptr;
    HWND history_list_ = nullptr;
    HWND history_hint_ = nullptr;
    HWND open_history_button_ = nullptr;
    HWND refresh_history_button_ = nullptr;
    HWND copy_history_button_ = nullptr;
    HWND history_details_button_ = nullptr, history_capture_button_ = nullptr;
    std::vector<std::wstring> history_texts_;
    std::vector<std::string> history_sessions_;
    HWND learning_panel_ = nullptr;
    HWND learning_list_ = nullptr;
    HWND learning_hint_ = nullptr;
    HWND learning_evidence_ = nullptr;
    HWND learning_toggle_button_ = nullptr;
    HWND learning_enable_button_ = nullptr;
    HWND learning_disable_button_ = nullptr;
    HWND learning_delete_button_ = nullptr;
    HWND learning_undo_button_ = nullptr;
    HWND agent_prompt_button_ = nullptr, agent_memories_button_ = nullptr;
    LearningSnapshot learning_snapshot_;
    bool tray_enabled_ = true;
    HFONT font_ = nullptr;
    HFONT title_font_ = nullptr;
    HICON large_icon_ = nullptr;
    HICON icon_ = nullptr;
    bool tray_added_ = false;
    UINT taskbar_created_message_ = 0;
    ManagementPage selected_page_ = ManagementPage::kStatus;
    std::filesystem::path base_directory_;
    std::filesystem::path vocabulary_path_;
    std::filesystem::path history_path_;
    ManagementCallbacks callbacks_;
};

} // namespace voice_tsf_poc
