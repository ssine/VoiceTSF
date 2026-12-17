#include "dll_exports.h"
// Stable, registration-facing TSF DLL. The real service lives in an immutable
// versions/<id> directory; current.version is replaced atomically by deployment.
// No module is loaded or unloaded from DllMain.
#include <windows.h>
#include <objbase.h>
#include "host_arch.h"

#include <array>
#include <cstring>
#include <new>
#include <string>

namespace {
using GetAbi = UINT (WINAPI *)();
using GetFactory = HRESULT (WINAPI *)(REFCLSID, REFIID, void **);
using CanUnload = HRESULT (WINAPI *)();
using Unregister = HRESULT (WINAPI *)();
using RegisterProxy = HRESULT (WINAPI *)(LPCWSTR);

struct Core {
    HMODULE module = nullptr;
    GetFactory get_factory = nullptr;
    CanUnload can_unload = nullptr;
    Unregister unregister_server = nullptr;
    RegisterProxy register_proxy = nullptr;
};

HINSTANCE instance = nullptr;
SRWLOCK dispatch_lock = SRWLOCK_INIT;
Core core;

class DispatchGuard final {
  public:
    DispatchGuard() { AcquireSRWLockExclusive(&dispatch_lock); }
    ~DispatchGuard() { ReleaseSRWLockExclusive(&dispatch_lock); }
    DispatchGuard(const DispatchGuard &) = delete;
    DispatchGuard &operator=(const DispatchGuard &) = delete;
};

class FileGuard final {
  public:
    explicit FileGuard(HANDLE value) : value_(value) {}
    ~FileGuard() { if (value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    HANDLE get() const { return value_; }
    FileGuard(const FileGuard &) = delete;
    FileGuard &operator=(const FileGuard &) = delete;
  private:
    HANDLE value_;
};

class ModuleGuard final {
  public:
    explicit ModuleGuard(HMODULE value) : value_(value) {}
    ~ModuleGuard() { if (value_) FreeLibrary(value_); }
    void release() { value_ = nullptr; }
    ModuleGuard(const ModuleGuard &) = delete;
    ModuleGuard &operator=(const ModuleGuard &) = delete;
  private:
    HMODULE value_;
};

HRESULT LastErrorResult(DWORD fallback) {
    const DWORD error = GetLastError();
    return HRESULT_FROM_WIN32(error ? error : fallback);
}

std::wstring FilePath(const std::wstring &path) {
    // Extended paths preserve the validated ID literally: Win32 must not trim
    // trailing dots or reinterpret a DOS device name as a different directory.
    if (path.compare(0, 4, L"\\\\?\\") == 0) return path;
    if (path.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + path.substr(2);
    return L"\\\\?\\" + path;
}

template<class Function> Function Export(HMODULE module, const char *name) {
    const FARPROC address = GetProcAddress(module, name);
    Function function = nullptr;
    static_assert(sizeof(function) == sizeof(address), "Windows function pointer size");
    std::memcpy(&function, &address, sizeof(function));
    return function;
}

HRESULT OwnPaths(std::wstring *shim, std::wstring *root) {
    if (!instance) return E_UNEXPECTED;
    // This is the maximum supported Windows extended path, not MAX_PATH.
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(instance, path.data(),
                                           static_cast<DWORD>(path.size()));
    if (!length) return LastErrorResult(ERROR_BAD_PATHNAME);
    if (length >= path.size()) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    path.resize(length);
    const bool absolute = (path.size() >= 3 && path[1] == L':' && path[2] == L'\\') ||
                          (path.size() >= 3 && path[0] == L'\\' && path[1] == L'\\');
    if (!absolute) return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    const auto file_separator = path.find_last_of(L'\\');
    if (file_separator == std::wstring::npos ||
        _wcsicmp(path.c_str() + file_separator + 1, voice_tsf_poc::kHostLoaderFile) != 0) {
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    }
    const auto directory_separator = path.find_last_of(L'\\', file_separator - 1);
    if (directory_separator == std::wstring::npos ||
        _wcsicmp(path.substr(directory_separator + 1,
                            file_separator - directory_separator - 1).c_str(),
                 L"bootstrap") != 0) {
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    }
    *root = path.substr(0, directory_separator + 1);
    *shim = std::move(path);
    return S_OK;
}

HRESULT ReadVersion(const std::wstring &path, std::wstring *version) {
    // Delete sharing permits rename replacement. Denying write sharing makes an
    // open handle a stable snapshot even if an updater incorrectly writes in place.
    FileGuard file(CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE) return LastErrorResult(ERROR_FILE_NOT_FOUND);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info)) return LastErrorResult(ERROR_READ_FAULT);
    if (GetFileType(file.get()) != FILE_TYPE_DISK ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size)) return LastErrorResult(ERROR_READ_FAULT);
    // At most 64 ASCII bytes plus an optional, single LF or CRLF terminator.
    if (size.QuadPart < 1 || size.QuadPart > 66) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    std::array<char, 67> bytes{};
    DWORD read = 0;
    if (!ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) {
        return LastErrorResult(ERROR_READ_FAULT);
    }
    if (read != static_cast<DWORD>(size.QuadPart)) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    std::size_t length = read;
    if (length && bytes[length - 1] == '\n') {
        --length;
        if (length && bytes[length - 1] == '\r') --length;
    }
    if (!length || length > 64 || bytes[length - 1] == '.' || (length == 1 && bytes[0] == '.') ||
        (length == 2 && bytes[0] == '.' && bytes[1] == '.')) {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    for (std::size_t index = 0; index < length; ++index) {
        const char ch = bytes[index];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-')) {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
    }
    std::string stem(bytes.data(), length);
    stem.resize(stem.find('.') == std::string::npos ? stem.size() : stem.find('.'));
    for (auto &ch : stem) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
        (stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) &&
         stem[3] >= '1' && stem[3] <= '9')) {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    version->assign(bytes.begin(), bytes.begin() + length);
    return S_OK;
}

HRESULT OrdinaryPath(const std::wstring &path, bool directory) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return LastErrorResult(ERROR_FILE_NOT_FOUND);
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory) {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    return S_OK;
}

// Caller holds dispatch_lock for the complete load and subsequent export call.
HRESULT LoadCore() {
    if (core.module) return S_OK;
    std::wstring shim, root, version;
    HRESULT result = OwnPaths(&shim, &root);
    if (FAILED(result)) return result;
    result = ReadVersion(FilePath(root + L"current.version"), &version);
    if (FAILED(result)) return result;
    const std::wstring versions = FilePath(root + L"versions");
    const std::wstring directory = versions + L"\\" + version;
    const std::wstring binary = directory + L"\\" + voice_tsf_poc::kHostCoreFile;
    result = OrdinaryPath(versions, true);
    if (FAILED(result)) return result;
    result = OrdinaryPath(directory, true);
    if (FAILED(result)) return result;
    result = OrdinaryPath(binary, false);
    if (FAILED(result)) return result;

    // Only the selected immutable version and Windows system directory may
    // supply dependencies. Never use the working directory or a PATH fallback.
    HMODULE module = LoadLibraryExW(binary.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return LastErrorResult(ERROR_MOD_NOT_FOUND);
    ModuleGuard candidate(module);
    const auto abi = Export<GetAbi>(module, "VoiceTsfGetAbiVersion");
    Core next;
    next.module = module;
    next.get_factory = Export<GetFactory>(module, "DllGetClassObject");
    next.can_unload = Export<CanUnload>(module, "DllCanUnloadNow");
    next.unregister_server = Export<Unregister>(module, "DllUnregisterServer");
    next.register_proxy = Export<RegisterProxy>(module, "VoiceTsfRegisterProxy");
    if (!abi || !next.get_factory || !next.can_unload ||
        !next.unregister_server || !next.register_proxy) {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    if (abi() != 1) return HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
    core = next;
    candidate.release();
    return S_OK;
}

template<class Action> HRESULT Dispatch(Action action) noexcept {
    try {
        DispatchGuard guard;
        const HRESULT result = LoadCore();
        return FAILED(result) ? result : action();
    } catch (const std::bad_alloc &) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_UNEXPECTED;
    }
}
} // namespace

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        instance = module;
        DisableThreadLibraryCalls(module);
    }
    // On process teardown the OS owns module lifetime. On normal COM unload,
    // DllCanUnloadNow has already released the core when it was safe to do so.
    return TRUE;
}

extern "C" VOICE_TSF_EXPORT HRESULT WINAPI DllGetClassObject(
    REFCLSID clsid, REFIID iid, void **object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    return Dispatch([&] { return core.get_factory(clsid, iid, object); });
}

extern "C" VOICE_TSF_EXPORT HRESULT WINAPI DllRegisterServer() {
    return Dispatch([] {
        std::wstring shim, root;
        const HRESULT result = OwnPaths(&shim, &root);
        return FAILED(result) ? result : core.register_proxy(shim.c_str());
    });
}

extern "C" VOICE_TSF_EXPORT HRESULT WINAPI DllUnregisterServer() {
    return Dispatch([] { return core.unregister_server(); });
}

extern "C" VOICE_TSF_EXPORT HRESULT WINAPI DllCanUnloadNow() {
    try {
        DispatchGuard guard;
        if (!core.module) return S_OK;
        const HRESULT result = core.can_unload();
        if (result != S_OK) return result;
        if (!FreeLibrary(core.module)) return LastErrorResult(ERROR_INVALID_HANDLE);
        core = {};
        return S_OK;
    } catch (const std::bad_alloc &) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_UNEXPECTED;
    }
}
