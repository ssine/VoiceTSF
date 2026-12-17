#include "ipc/core_control.h"
#include "install/install_layout.h"
#include "history/learning_store.h"
#include "ui/management_window.h"
#include "core/voice_config.h"

#include <windows.h>
#include <shellapi.h>

#include <filesystem>
#include <string>

namespace voice_tsf_poc {
namespace {
std::filesystem::path Resolve(const std::filesystem::path &base,
                              const std::filesystem::path &path) {
    return path.is_absolute() ? path : base / path;
}

int RunSettings(HINSTANCE instance) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ManagementPage page = ManagementPage::kStatus;
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv != nullptr) {
        if (argc >= 3 && std::wstring(argv[1]) == L"--page") {
            const auto value = wcstoul(argv[2], nullptr, 10);
            if (value <= static_cast<unsigned>(ManagementPage::kLearning)) {
                page = static_cast<ManagementPage>(value);
            }
        }
        LocalFree(argv);
    }
    HANDLE singleton = CreateMutexW(nullptr, TRUE, L"Local\\VoiceTsf.Settings.Singleton.v1");
    if (singleton == nullptr) { return 1; }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        NotifyExistingManagementWindow(page);
        CloseHandle(singleton);
        return 0;
    }
    const auto base = install::PathsFor(ExecutableDirectory()).data;
    VoiceConfig config;
    std::string ignored;
    LoadVoiceConfig(base / L"config.toml", &config, &ignored);
    config.app_key.clear(); config.access_key.clear();
    const auto vocabulary = Resolve(base, config.vocabulary_file);
    const auto history = Resolve(base, config.corrections_file);
    const auto learning = base / L"learned_words.json";
    CoreControlClient control;
    if (!control.Initialize(instance)) { CloseHandle(singleton); return 1; }
    ManagementWindow management;
    std::wstring command_error;
    ManagementCallbacks callbacks;
    callbacks.get_runtime = [&] {
        auto status = control.Query();
        if (!status.online) {
            status.runtime.phase = RuntimePhase::kOffline;
            status.runtime.last_error = L"设置窗口可以独立运行；关闭本窗口不会退出语音服务。";
        }
        if (!command_error.empty()) { status.runtime.last_error = command_error; }
        return status.runtime;
    };
    auto execute = [&](CoreControlCommand command, bool value, std::uint64_t id) {
        if (!control.Execute(command, value, id, &command_error)) {
            MessageBoxW(nullptr, command_error.c_str(), L"Voice TSF", MB_OK | MB_ICONINFORMATION);
        }
    };
    callbacks.set_paused = [&](bool paused) { execute(CoreControlCommand::kSetPaused, paused, 0); };
    callbacks.request_exit = [&] { execute(CoreControlCommand::kExit, false, 0); };
    callbacks.get_learning = [&] {
        LearningStore reader(learning);
        reader.Load();
        return reader.Snapshot();
    };
    callbacks.set_learning_enabled = [&](bool enabled) {
        execute(CoreControlCommand::kSetLearningEnabled, enabled, 0);
    };
    callbacks.edit_learning = [&](LearningAction action, std::uint64_t id) {
        const auto command = action == LearningAction::kEnable ? CoreControlCommand::kEnableLearningEntry :
                             action == LearningAction::kDisable ? CoreControlCommand::kDisableLearningEntry :
                             action == LearningAction::kDelete ? CoreControlCommand::kDeleteLearningEntry :
                                                                    CoreControlCommand::kUndoLearningEntry;
        execute(command, false, id);
    };
    if (!management.Initialize(instance, base, vocabulary, history, std::move(callbacks), false)) {
        ReleaseMutex(singleton); CloseHandle(singleton); return 1;
    }
    management.Show(page);
    MSG message = {};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    management.Shutdown();
    ReleaseMutex(singleton);
    CloseHandle(singleton);
    return 0;
}
} // namespace
} // namespace voice_tsf_poc

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    return voice_tsf_poc::RunSettings(instance);
}
