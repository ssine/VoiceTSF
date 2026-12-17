#include "tsf/registration.h"

#include "tsf/guids.h"
#include "tsf/msctf_compat.h"
#include "tsf/module.h"

#include <wrl/client.h>

#include <string>
#include <filesystem>

namespace voice_tsf_poc {
namespace {

HRESULT SetStringValue(HKEY key, const wchar_t *name, const wchar_t *value) {
    const DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    return HRESULT_FROM_WIN32(RegSetValueExW(key,
                                            name,
                                            0,
                                            REG_SZ,
                                            reinterpret_cast<const BYTE *>(value),
                                            bytes));
}

HRESULT RegisterComClass(LPCWSTR proxy_path) {
    wchar_t clsid_text[64] = {};
    if (StringFromGUID2(kTextServiceClsid, clsid_text, ARRAYSIZE(clsid_text)) == 0) {
        return E_FAIL;
    }
    wchar_t module_path[32768] = {};
    const DWORD path_length = proxy_path ? static_cast<DWORD>(wcslen(proxy_path)) : GetModuleFileNameW(g_module_instance, module_path, ARRAYSIZE(module_path));
    if (path_length == 0 || path_length >= ARRAYSIZE(module_path)) {
        return path_length == 0 ? HRESULT_FROM_WIN32(GetLastError())
                                : HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    if(proxy_path) wcscpy_s(module_path, proxy_path);
    const std::wstring class_path = std::wstring(L"CLSID\\") + clsid_text;
    HKEY class_key = nullptr;
    LONG status = RegCreateKeyExW(HKEY_CLASSES_ROOT,
                                  class_path.c_str(),
                                  0,
                                  nullptr,
                                  REG_OPTION_NON_VOLATILE,
                                  KEY_WRITE,
                                  nullptr,
                                  &class_key,
                                  nullptr);
    if (status != ERROR_SUCCESS) {
        return HRESULT_FROM_WIN32(status);
    }
    HRESULT result = SetStringValue(class_key, nullptr, kServiceDescription);

    HKEY server_key = nullptr;
    if (SUCCEEDED(result)) {
        status = RegCreateKeyExW(class_key,
                                 L"InprocServer32",
                                 0,
                                 nullptr,
                                 REG_OPTION_NON_VOLATILE,
                                 KEY_WRITE,
                                 nullptr,
                                 &server_key,
                                 nullptr);
        result = status == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(status);
    }
    if (SUCCEEDED(result)) {
        result = SetStringValue(server_key, nullptr, module_path);
    }
    if (SUCCEEDED(result)) {
        result = SetStringValue(server_key, L"ThreadingModel", L"Apartment");
    }
    if (server_key != nullptr) {
        RegCloseKey(server_key);
    }
    RegCloseKey(class_key);
    return result;
}

void UnregisterComClass() {
    wchar_t clsid_text[64] = {};
    if (StringFromGUID2(kTextServiceClsid, clsid_text, ARRAYSIZE(clsid_text)) == 0) {
        return;
    }
    const std::wstring class_path = std::wstring(L"CLSID\\") + clsid_text;
    RegDeleteTreeW(HKEY_CLASSES_ROOT, class_path.c_str());
}

HRESULT RegisterProfiles(LPCWSTR proxy_path) {
    Microsoft::WRL::ComPtr<ITfInputProcessorProfileMgr> profile_manager;
    HRESULT result = CoCreateInstance(CLSID_TF_InputProcessorProfiles,
                                      nullptr,
                                      CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&profile_manager));
    if (FAILED(result)) {
        return result;
    }
    wchar_t module_path[32768] = {};
    const DWORD path_length = proxy_path ? static_cast<DWORD>(wcslen(proxy_path)) : GetModuleFileNameW(g_module_instance, module_path, ARRAYSIZE(module_path));
    if (path_length == 0 || path_length >= ARRAYSIZE(module_path)) {
        return path_length == 0 ? HRESULT_FROM_WIN32(GetLastError())
                                : HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    if(proxy_path) wcscpy_s(module_path, proxy_path);
    for (const auto &profile : kLanguageProfiles) {
        result = profile_manager->RegisterProfile(
            kTextServiceClsid,
            profile.language_id,
            profile.profile_guid,
            kServiceDescription,
            static_cast<ULONG>(wcslen(kServiceDescription)),
            module_path,
            path_length,
            0,
            nullptr,
            0,
            TRUE,
            0);
        if (FAILED(result)) {
            return result;
        }
    }
    return S_OK;
}

void UnregisterProfiles() {
    Microsoft::WRL::ComPtr<ITfInputProcessorProfileMgr> profile_manager;
    if (SUCCEEDED(CoCreateInstance(CLSID_TF_InputProcessorProfiles,
                                   nullptr,
                                   CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&profile_manager)))) {
        for (const auto &profile : kLanguageProfiles) {
            profile_manager->UnregisterProfile(kTextServiceClsid,
                                               profile.language_id,
                                               profile.profile_guid,
                                               0);
        }
    }
}

HRESULT RegisterCategories() {
    Microsoft::WRL::ComPtr<ITfCategoryMgr> category_manager;
    HRESULT result = CoCreateInstance(CLSID_TF_CategoryMgr,
                                      nullptr,
                                      CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&category_manager));
    if (FAILED(result)) {
        return result;
    }
    const GUID *categories[] = {
        &GUID_TFCAT_TIP_SPEECH,
        &GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
        &kTipCapImmersiveSupportGuid,
        &kTipCapSystraySupportGuid,
    };
    for (const GUID *category : categories) {
        result = category_manager->RegisterCategory(kTextServiceClsid, *category, kTextServiceClsid);
        if (FAILED(result)) {
            return result;
        }
    }
    return S_OK;
}

void UnregisterCategories() {
    Microsoft::WRL::ComPtr<ITfCategoryMgr> category_manager;
    if (FAILED(CoCreateInstance(CLSID_TF_CategoryMgr,
                                nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&category_manager)))) {
        return;
    }
    const GUID *categories[] = {
        &GUID_TFCAT_TIP_SPEECH,
        &GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
        &kTipCapImmersiveSupportGuid,
        &kTipCapSystraySupportGuid,
    };
    for (const GUID *category : categories) {
        category_manager->UnregisterCategory(kTextServiceClsid, *category, kTextServiceClsid);
    }
}

class ScopedCom final {
  public:
    ScopedCom() : result_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ScopedCom() {
        if (SUCCEEDED(result_)) {
            CoUninitialize();
        }
    }
    HRESULT result() const {
        return result_ == RPC_E_CHANGED_MODE ? S_OK : result_;
    }

  private:
    HRESULT result_;
};

} // namespace

HRESULT RegisterServer(LPCWSTR proxy_path) {
    if(proxy_path && !std::filesystem::path(proxy_path).is_absolute()) return E_INVALIDARG;
    ScopedCom com;
    if (FAILED(com.result())) {
        return com.result();
    }
    HRESULT result = RegisterComClass(proxy_path);
    if (SUCCEEDED(result)) {
        result = RegisterProfiles(proxy_path);
    }
    if (SUCCEEDED(result)) {
        result = RegisterCategories();
    }
    if (FAILED(result)) {
        UnregisterCategories();
        UnregisterProfiles();
        UnregisterComClass();
    }
    return result;
}

HRESULT UnregisterServer() {
    ScopedCom com;
    if (FAILED(com.result())) {
        return com.result();
    }
    UnregisterCategories();
    UnregisterProfiles();
    UnregisterComClass();
    return S_OK;
}

} // namespace voice_tsf_poc
