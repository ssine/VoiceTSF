#include "core/startup_integration.h"

#include "text_utils.h"

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <string>

namespace voice_tsf_poc {
namespace {

bool WriteStartupRegistryValue(const std::filesystem::path &executable,
                               std::string *error) {
    HKEY run_key = nullptr;
    const LONG create_result = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        0,
        nullptr,
        REG_OPTION_NON_VOLATILE,
        KEY_SET_VALUE,
        nullptr,
        &run_key,
        nullptr);
    if (create_result != ERROR_SUCCESS) {
        if (error != nullptr) {
            *error = "无法写入当前用户的开机启动项。";
        }
        return false;
    }
    const std::wstring command = L"\"" + executable.wstring() + L"\" --background";
    const DWORD bytes = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    const LONG set_result = RegSetValueExW(
        run_key,
        L"VoiceTsf",
        0,
        REG_SZ,
        reinterpret_cast<const BYTE *>(command.c_str()),
        bytes);
    RegCloseKey(run_key);
    if (set_result != ERROR_SUCCESS) {
        if (error != nullptr) {
            *error = "无法保存当前用户的开机启动项。";
        }
        return false;
    }
    return true;
}

bool WriteStartMenuShortcut(const std::filesystem::path &executable,
                            std::string *error) {
    PWSTR programs_path = nullptr;
    HRESULT result = SHGetKnownFolderPath(FOLDERID_Programs,
                                          KF_FLAG_CREATE,
                                          nullptr,
                                          &programs_path);
    if (FAILED(result) || programs_path == nullptr) {
        if (error != nullptr) {
            *error = "无法找到开始菜单目录。";
        }
        return false;
    }
    const std::filesystem::path shortcut_path =
        std::filesystem::path(programs_path) / L"Voice TSF.lnk";
    CoTaskMemFree(programs_path);

    Microsoft::WRL::ComPtr<IShellLinkW> shell_link;
    result = CoCreateInstance(CLSID_ShellLink,
                              nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&shell_link));
    if (SUCCEEDED(result)) {
        result = shell_link->SetPath(executable.c_str());
    }
    if (SUCCEEDED(result)) {
        result = shell_link->SetArguments(L"--show");
    }
    if (SUCCEEDED(result)) {
        result = shell_link->SetDescription(L"打开 Voice TSF 管理界面");
    }
    if (SUCCEEDED(result)) {
        result = shell_link->SetIconLocation(executable.c_str(), 0);
    }
    if (SUCCEEDED(result)) {
        result = shell_link->SetWorkingDirectory(executable.parent_path().c_str());
    }
    if (SUCCEEDED(result)) {
        Microsoft::WRL::ComPtr<IPersistFile> persist_file;
        result = shell_link.As(&persist_file);
        if (SUCCEEDED(result)) {
            result = persist_file->Save(shortcut_path.c_str(), TRUE);
        }
    }
    if (FAILED(result)) {
        if (error != nullptr) {
            *error = "无法创建开始菜单快捷方式。";
        }
        return false;
    }
    return true;
}

} // namespace

bool EnsureStartupIntegration(const std::filesystem::path &executable,
                              std::string *error) {
    const bool startup_ok = WriteStartupRegistryValue(executable, error);
    const bool shortcut_ok = WriteStartMenuShortcut(executable, error);
    return startup_ok && shortcut_ok;
}

} // namespace voice_tsf_poc
