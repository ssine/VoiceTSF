#include "tsf/guids.h"
#include "tsf/msctf_compat.h"
#include "ipc/protocol.h"

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace voice_tsf_poc {
namespace {

struct CommandTargets {
    std::vector<HWND> windows;
};

struct WatchState {
    std::size_t event_count = 0;
};

std::wstring GetProcessName(DWORD process_id) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (process == nullptr) {
        return L"?";
    }

    wchar_t path[32768] = {};
    DWORD path_length = ARRAYSIZE(path);
    if (!QueryFullProcessImageNameW(process, 0, path, &path_length)) {
        CloseHandle(process);
        return L"?";
    }
    CloseHandle(process);
    const std::wstring full_path(path, path_length);
    const std::size_t separator = full_path.find_last_of(L"\\/");
    return separator == std::wstring::npos ? full_path : full_path.substr(separator + 1);
}

LRESULT CALLBACK EditEventWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto *state = reinterpret_cast<WatchState *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        state = static_cast<WatchState *>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    }
    if (message == WM_COPYDATA && state != nullptr) {
        const auto *copy_data = reinterpret_cast<const COPYDATASTRUCT *>(lparam);
        if (copy_data == nullptr || copy_data->dwData != kEditEventCopyDataMagic ||
            copy_data->lpData == nullptr || copy_data->cbData < sizeof(EditEventHeader)) {
            return FALSE;
        }

        EditEventHeader header = {};
        std::memcpy(&header, copy_data->lpData, sizeof(header));
        if (header.version != kProtocolVersion || header.range_count > kMaxEditEventRanges) {
            return FALSE;
        }
        const std::size_t expected_size = sizeof(EditEventHeader) +
                                          static_cast<std::size_t>(header.range_count) *
                                              sizeof(EditEventRange);
        if (copy_data->cbData != expected_size) {
            return FALSE;
        }

        const auto *ranges = reinterpret_cast<const EditEventRange *>(
            static_cast<const std::byte *>(copy_data->lpData) + sizeof(EditEventHeader));
        SYSTEMTIME time = {};
        GetLocalTime(&time);
        wchar_t timestamp[32] = {};
        wsprintfW(timestamp,
                  L"%02u:%02u:%02u.%03u",
                  time.wHour,
                  time.wMinute,
                  time.wSecond,
                  time.wMilliseconds);

        std::wcout << L"[" << timestamp << L"] text-edit"
                   << L" process=" << GetProcessName(header.process_id)
                   << L" pid=" << header.process_id
                   << L" tid=" << header.thread_id
                   << L" seq=" << header.sequence
                   << L" composition="
                   << ((header.flags & kEditEventCompositionActive) != 0 ? L"yes" : L"no")
                   << L" ranges=";
        for (std::uint32_t index = 0; index < header.range_count; ++index) {
            if (index != 0) {
                std::wcout << L",";
            }
            if (ranges[index].start < 0) {
                std::wcout << L"?";
            } else {
                std::wcout << ranges[index].start << L":" << ranges[index].length;
            }
        }
        std::wcout << L"\n";
        std::wcout.flush();
        ++state->event_count;
        return TRUE;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

BOOL CALLBACK CollectCommandWindows(HWND window, LPARAM parameter) {
    wchar_t class_name[128] = {};
    if (GetClassNameW(window, class_name, ARRAYSIZE(class_name)) == 0) {
        return TRUE;
    }
    if (wcscmp(class_name, kCommandWindowClass) == 0) {
        auto *targets = reinterpret_cast<CommandTargets *>(parameter);
        targets->windows.push_back(window);
    }
    return TRUE;
}

CommandTargets FindCommandWindows() {
    CommandTargets targets;
    EnumWindows(CollectCommandWindows, reinterpret_cast<LPARAM>(&targets));
    return targets;
}

struct SendResult {
    struct Rejection {
        HRESULT result = E_FAIL;
        std::size_t count = 0;
    };

    std::size_t discovered = 0;
    std::size_t accepted = 0;
    DWORD foreground_process_id = 0;
    DWORD foreground_thread_id = 0;
    LANGID foreground_language_id = 0;
    std::wstring foreground_process_name;
    std::size_t foreground_discovered = 0;
    std::size_t foreground_accepted = 0;
    std::size_t foreground_thread_discovered = 0;
    std::size_t foreground_thread_accepted = 0;
    std::vector<Rejection> rejections;
};

void RecordRejection(SendResult *result, HRESULT rejection) {
    for (auto &entry : result->rejections) {
        if (entry.result == rejection) {
            ++entry.count;
            return;
        }
    }
    result->rejections.push_back({rejection, 1});
}

SendResult SendCommand(Command command, const std::wstring &text, std::uint64_t sequence) {
    DWORD target_process_id = 0;
    const DWORD target_thread_id =
        GetWindowThreadProcessId(GetForegroundWindow(), &target_process_id);
    const std::size_t text_bytes = text.size() * sizeof(wchar_t);
    std::vector<std::byte> payload(sizeof(CommandHeader) + text_bytes);
    CommandHeader header = {};
    header.version = kProtocolVersion;
    header.command = static_cast<std::uint32_t>(command);
    header.text_code_units = static_cast<std::uint32_t>(text.size());
    header.reserved = target_process_id;
    header.sequence = sequence;
    std::memcpy(payload.data(), &header, sizeof(header));
    if (!text.empty()) {
        std::memcpy(payload.data() + sizeof(header), text.data(), text_bytes);
    }

    COPYDATASTRUCT copy_data = {};
    copy_data.dwData = kCopyDataMagic;
    copy_data.cbData = static_cast<DWORD>(payload.size());
    copy_data.lpData = payload.data();

    CommandTargets targets = FindCommandWindows();
    SendResult result;
    result.discovered = targets.windows.size();
    result.foreground_process_id = target_process_id;
    result.foreground_thread_id = target_thread_id;
    result.foreground_language_id =
        LOWORD(reinterpret_cast<ULONG_PTR>(GetKeyboardLayout(target_thread_id)));
    result.foreground_process_name = GetProcessName(result.foreground_process_id);
    for (HWND window : targets.windows) {
        DWORD process_id = 0;
        const DWORD window_thread_id = GetWindowThreadProcessId(window, &process_id);
        const bool belongs_to_foreground = process_id == result.foreground_process_id;
        const bool belongs_to_foreground_thread =
            window_thread_id == result.foreground_thread_id;
        if (belongs_to_foreground) {
            ++result.foreground_discovered;
        }
        if (belongs_to_foreground_thread) {
            ++result.foreground_thread_discovered;
        }
        if (command == Command::kBegin && !belongs_to_foreground) {
            continue;
        }
        DWORD_PTR response = FALSE;
        if (SendMessageTimeoutW(window,
                                WM_COPYDATA,
                                0,
                                reinterpret_cast<LPARAM>(&copy_data),
                                SMTO_ABORTIFHUNG | SMTO_BLOCK,
                                500,
                                &response) != 0) {
            if (response == TRUE) {
                ++result.accepted;
                if (belongs_to_foreground) {
                    ++result.foreground_accepted;
                }
                if (belongs_to_foreground_thread) {
                    ++result.foreground_thread_accepted;
                }
                if (command == Command::kBegin) {
                    break;
                }
            } else if ((response & kCommandRejectedMask) == kCommandRejectedPrefix) {
                RecordRejection(&result,
                                static_cast<HRESULT>(static_cast<std::uint32_t>(response)));
            }
        }
    }
    return result;
}

HRESULT SetProfileActive(bool active) {
    Microsoft::WRL::ComPtr<ITfInputProcessorProfiles> profiles;
    HRESULT result = CoCreateInstance(CLSID_TF_InputProcessorProfiles,
                                      nullptr,
                                      CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&profiles));
    if (FAILED(result)) {
        return result;
    }
    if (active) {
        for (const auto &profile : kLanguageProfiles) {
            result = profiles->EnableLanguageProfile(kTextServiceClsid,
                                                     profile.language_id,
                                                     profile.profile_guid,
                                                     TRUE);
            if (FAILED(result)) {
                return result;
            }
            result = profiles->SetDefaultLanguageProfile(profile.language_id,
                                                         kTextServiceClsid,
                                                         profile.profile_guid);
            if (FAILED(result)) {
                return result;
            }
        }
    }

    Microsoft::WRL::ComPtr<ITfInputProcessorProfileMgr> profile_manager;
    result = CoCreateInstance(CLSID_TF_InputProcessorProfiles,
                              nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&profile_manager));
    if (FAILED(result)) {
        return result;
    }
    const DWORD flags = TF_IPPMF_FORSESSION | TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE |
                        (active ? TF_IPPMF_ENABLEPROFILE : 0);
    if (active) {
        for (const auto &profile : kLanguageProfiles) {
            result = profile_manager->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR,
                                                      profile.language_id,
                                                      kTextServiceClsid,
                                                      profile.profile_guid,
                                                      nullptr,
                                                      flags);
            if (result != S_OK) {
                return result;
            }
        }
        return S_OK;
    }
    for (const auto &profile : kLanguageProfiles) {
        result = profile_manager->DeactivateProfile(TF_PROFILETYPE_INPUTPROCESSOR,
                                                    profile.language_id,
                                                    kTextServiceClsid,
                                                    profile.profile_guid,
                                                    nullptr,
                                                    TF_IPPMF_FORSESSION);
        if (FAILED(result)) {
            return result;
        }
    }
    return S_OK;
}

bool IsProfileActive() {
    Microsoft::WRL::ComPtr<ITfInputProcessorProfiles> profiles;
    if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles,
                                nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&profiles)))) {
        return false;
    }
    LANGID language_id = 0;
    GUID profile_guid = GUID_NULL;
    const HRESULT result = profiles->GetActiveLanguageProfile(kTextServiceClsid,
                                                               &language_id,
                                                               &profile_guid);
    return result == S_OK && IsSupportedLanguageProfile(language_id, profile_guid);
}

bool IsProfileEnabled(const LanguageProfileConfig &profile) {
    Microsoft::WRL::ComPtr<ITfInputProcessorProfiles> profiles;
    if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles,
                                nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&profiles)))) {
        return false;
    }
    BOOL enabled = FALSE;
    return profiles->IsEnabledLanguageProfile(kTextServiceClsid,
                                              profile.language_id,
                                              profile.profile_guid,
                                              &enabled) == S_OK &&
           enabled != FALSE;
}

bool IsProfileRegistered(const LanguageProfileConfig &profile) {
    Microsoft::WRL::ComPtr<ITfInputProcessorProfileMgr> profile_manager;
    if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles,
                                nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&profile_manager)))) {
        return false;
    }
    TF_INPUTPROCESSORPROFILE details = {};
    return profile_manager->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR,
                                       profile.language_id,
                                       kTextServiceClsid,
                                       profile.profile_guid,
                                       nullptr,
                                       &details) == S_OK;
}

bool IsProfileReady(const LanguageProfileConfig &profile) {
    return IsProfileRegistered(profile) && IsProfileEnabled(profile);
}

void PrintUsage() {
    std::wcout << L"VoiceTsfPocCtl commands:\n"
               << L"  activate                 Enable and activate the Speech TIP for this session\n"
               << L"  deactivate               Deactivate the Speech TIP for this session\n"
               << L"  status                   Show profile and loaded-instance status\n"
               << L"  begin                    Begin an empty composition in the focused control\n"
               << L"  update <text>             Replace the live composition snapshot\n"
               << L"  commit [final-text]       Commit the current composition\n"
               << L"  cancel                   Delete and end the current composition\n"
               << L"  demo [initial-delay-ms]   Run the scripted coexistence test\n"
               << L"  cancel-demo [delay] [hold] Run begin/update/cancel without changing focus\n"
               << L"  watch [seconds]           Print focused-context text edit events\n";
}

int PrintCommandResult(const wchar_t *name, const SendResult &result) {
    wchar_t language_id[16] = {};
    wsprintfW(language_id, L"0x%04X", result.foreground_language_id);
    std::wcout << name << L": loaded instances=" << result.discovered
               << L", accepted=" << result.accepted
               << L", foreground=" << result.foreground_process_name
               << L" (pid=" << result.foreground_process_id
               << L", tid=" << result.foreground_thread_id
               << L", input-language=" << language_id << L")"
               << L", foreground instances=" << result.foreground_discovered
               << L", foreground accepted=" << result.foreground_accepted
               << L", foreground-thread instances=" << result.foreground_thread_discovered
               << L", foreground-thread accepted=" << result.foreground_thread_accepted << L"\n";
    if (result.discovered == 0) {
        std::wcerr << L"No TSF instance is loaded. Activate the profile, then restart the target app.\n";
        return 2;
    }
    if (result.accepted == 0) {
        std::wcerr << L"No instance accepted the command. Put the caret in a TSF-aware text box.\n";
        for (const auto &rejection : result.rejections) {
            wchar_t code[16] = {};
            wsprintfW(code, L"0x%08X", static_cast<std::uint32_t>(rejection.result));
            std::wcerr << L"Rejected with " << code << L" by " << rejection.count
                       << L" instance(s).\n";
        }
        if (result.foreground_discovered == 0) {
            if (!IsSupportedLanguage(result.foreground_language_id)) {
                std::wcerr
                    << L"The Speech profile is registered for Simplified Chinese (0x0804) and "
                       L"English (0x0409), "
                       L"but the foreground input language is "
                    << language_id
                    << L". Use Win+Space to select a supported input language, then run the demo again.\n";
            } else {
                std::wcerr << L"The foreground process has no loaded VoiceTsfPoc instance. "
                              L"Restart that application after activating the profile.\n";
            }
        }
        return 3;
    }
    return 0;
}

int RunDemo(DWORD initial_delay) {
    std::wcout << L"Demo starts in " << initial_delay
               << L" ms. Switch to Notepad/Chrome/VS Code, select a Chinese or English "
                  L"input method, and place the caret in a text box.\n";
    Sleep(initial_delay);
    const std::uint64_t sequence = GetTickCount64();
    SendResult result = SendCommand(Command::kBegin, L"", sequence);
    int status = PrintCommandResult(L"begin", result);
    if (status != 0) {
        return status;
    }

    constexpr const wchar_t *snapshots[] = {
        L"你好",
        L"你好世界",
        L"你好世界，这是",
        L"你好世界，这是语音输入共存测试",
    };
    for (const wchar_t *snapshot : snapshots) {
        Sleep(650);
        result = SendCommand(Command::kUpdate, snapshot, sequence);
        status = PrintCommandResult(L"update", result);
        if (status != 0) {
            SendCommand(Command::kCancel, L"", sequence);
            return status;
        }
    }
    Sleep(900);
    result = SendCommand(Command::kCommit, L"你好世界，这是语音输入共存测试。", sequence);
    return PrintCommandResult(L"commit", result);
}

int RunCancelDemo(DWORD initial_delay, DWORD hold_duration) {
    std::wcout << L"Cancel demo starts in " << initial_delay
               << L" ms. Switch to a target text box and keep it focused. The temporary "
                  L"composition will remain visible for "
               << hold_duration << L" ms before it is cancelled.\n";
    Sleep(initial_delay);

    const std::uint64_t sequence = GetTickCount64();
    SendResult result = SendCommand(Command::kBegin, L"", sequence);
    int status = PrintCommandResult(L"begin", result);
    if (status != 0) {
        return status;
    }

    Sleep(500);
    result = SendCommand(Command::kUpdate, L"这段临时文字应该在取消后完全消失", sequence);
    status = PrintCommandResult(L"update", result);
    if (status != 0) {
        SendCommand(Command::kCancel, L"", sequence);
        return status;
    }

    Sleep(hold_duration);
    result = SendCommand(Command::kCancel, L"", sequence);
    return PrintCommandResult(L"cancel", result);
}

int RunWatch(DWORD duration_seconds) {
    WNDCLASSEXW window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = EditEventWindowProc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = kEditEventWindowClass;
    if (RegisterClassExW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        std::wcerr << L"Could not register the edit-event listener window: " << GetLastError()
                   << L"\n";
        return 1;
    }

    WatchState state;
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                  kEditEventWindowClass,
                                  L"",
                                  WS_POPUP,
                                  0,
                                  0,
                                  0,
                                  0,
                                  nullptr,
                                  nullptr,
                                  window_class.hInstance,
                                  &state);
    if (window == nullptr) {
        std::wcerr << L"Could not create the edit-event listener window: " << GetLastError()
                   << L"\n";
        return 1;
    }

    std::wcout << L"Watching focused-context text edits for " << duration_seconds
               << L" seconds. Switch to a target text box and type, delete, paste, or run the demo.\n";
    std::wcout.flush();

    const ULONGLONG deadline = GetTickCount64() +
                               static_cast<ULONGLONG>(duration_seconds) * 1000;
    bool quit = false;
    while (!quit) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            break;
        }
        const ULONGLONG remaining = deadline - now;
        const DWORD wait_time = static_cast<DWORD>(std::min<ULONGLONG>(remaining, 250));
        MsgWaitForMultipleObjects(0, nullptr, FALSE, wait_time, QS_ALLINPUT);

        MSG message = {};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                quit = true;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    if (IsWindow(window)) {
        DestroyWindow(window);
    }
    std::wcout << L"Watch complete. Observed text edit events: " << state.event_count << L"\n";
    return 0;
}

} // namespace
} // namespace voice_tsf_poc

int wmain(int argc, wchar_t **argv) {
    using namespace voice_tsf_poc;

    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com_result)) {
        std::wcerr << L"COM initialization failed: 0x" << std::hex << com_result << L"\n";
        return 1;
    }

    int exit_code = 0;
    if (argc < 2) {
        PrintUsage();
        exit_code = 1;
    } else {
        const std::wstring command = argv[1];
        if (command == L"activate" || command == L"deactivate") {
            const bool active = command == L"activate";
            const HRESULT result = SetProfileActive(active);
            if (FAILED(result) || (active && result != S_OK)) {
                std::wcerr << command << L" failed: 0x" << std::hex << result << L"\n";
                exit_code = 1;
            } else if (active && !IsProfileActive()) {
                std::wcout
                    << L"Speech profile enabled. It is pending because the current input language "
                       L"is neither Simplified Chinese (0x0804) nor English (0x0409). Use "
                       L"Win+Space to select a supported input language in the target application.\n";
            } else {
                std::wcout << command << L" succeeded. Restart target apps so they load the updated profile.\n";
            }
        } else if (command == L"status") {
            const SendResult result = SendCommand(Command::kPing, L"", GetTickCount64());
            wchar_t language_id[16] = {};
            wsprintfW(language_id, L"0x%04X", result.foreground_language_id);
            std::wcout << L"Speech profile active: " << (IsProfileActive() ? L"yes" : L"no") << L"\n"
                       << L"Simplified Chinese profile ready: "
                       << (IsProfileReady(kLanguageProfiles[0]) ? L"yes" : L"no") << L"\n"
                       << L"English profile ready: "
                       << (IsProfileReady(kLanguageProfiles[1]) ? L"yes" : L"no") << L"\n"
                       << L"Loaded TSF instances: " << result.discovered << L"\n"
                       << L"Foreground: " << result.foreground_process_name
                       << L" (pid=" << result.foreground_process_id
                       << L", tid=" << result.foreground_thread_id
                       << L", input-language=" << language_id << L")\n";
        } else if (command == L"demo") {
            DWORD delay = 3500;
            if (argc >= 3) {
                delay = std::clamp<DWORD>(wcstoul(argv[2], nullptr, 10), 500, 30000);
            }
            exit_code = RunDemo(delay);
        } else if (command == L"cancel-demo") {
            DWORD delay = 5000;
            DWORD hold_duration = 3000;
            if (argc >= 3) {
                delay = std::clamp<DWORD>(wcstoul(argv[2], nullptr, 10), 500, 30000);
            }
            if (argc >= 4) {
                hold_duration =
                    std::clamp<DWORD>(wcstoul(argv[3], nullptr, 10), 500, 30000);
            }
            exit_code = RunCancelDemo(delay, hold_duration);
        } else if (command == L"watch") {
            DWORD seconds = 30;
            if (argc >= 3) {
                seconds = std::clamp<DWORD>(wcstoul(argv[2], nullptr, 10), 1, 3600);
            }
            exit_code = RunWatch(seconds);
        } else {
            Command protocol_command;
            std::wstring text;
            if (command == L"begin") {
                protocol_command = Command::kBegin;
            } else if (command == L"update" && argc >= 3) {
                protocol_command = Command::kUpdate;
                text = argv[2];
            } else if (command == L"commit") {
                protocol_command = Command::kCommit;
                if (argc >= 3) {
                    text = argv[2];
                }
            } else if (command == L"cancel") {
                protocol_command = Command::kCancel;
            } else {
                PrintUsage();
                CoUninitialize();
                return 1;
            }
            exit_code = PrintCommandResult(command.c_str(),
                                           SendCommand(protocol_command, text, GetTickCount64()));
        }
    }

    CoUninitialize();
    return exit_code;
}
