#include "host_arch.h"
// Direct-load regression for the stable shim and explicitly synthetic cores.
// No COM registration, TSF activation, production DLL, microphone or network.
#include <windows.h>
#include <objbase.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef VOICE_TSF_LOADER_ISOLATED_TEST
#error Enable the isolated loader test explicitly; supply only the fake cores.
#endif

namespace voice_tsf_loader_test {
constexpr GUID kFixtureClass = {0x1614d937, 0x99f2, 0x42b1, {0x9c,0xe2,0xde,0x0c,0xd5,0x52,0x47,0x75}};
constexpr GUID kFixtureInterface = {0x22de09c1, 0x5c3b, 0x45ef, {0x9b,0x87,0xa1,0x2e,0x5a,0x07,0x79,0xe8}};
constexpr GUID kThrowClass = {0x6a50c1df, 0xbc86, 0x411a, {0x93,0x67,0x0d,0x81,0xf9,0xd4,0x88,0x47}};
constexpr GUID kOutOfMemoryClass = {0x3bb59cf8, 0xd3bd, 0x4aa7, {0x80,0x1c,0xdf,0xda,0x47,0xdb,0x31,0x4d}};
struct IFixture : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetVersion(UINT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProxyPath(wchar_t *, UINT) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetUnregisterCount(UINT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetThrowFlags(UINT) = 0;
};
} // namespace voice_tsf_loader_test

namespace {
using namespace voice_tsf_loader_test;
using GetFactory = HRESULT (WINAPI *)(REFCLSID, REFIID, void **);
using Entry = HRESULT (WINAPI *)();

void Check(bool value, const char *name) {
    if (!value) throw std::runtime_error(name);
}

template<class Function> Function Export(HMODULE module, const char *name) {
    const FARPROC address = GetProcAddress(module, name);
    Function function = nullptr;
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(function));
    Check(function != nullptr, name); return function;
}

template<class Interface> class Com final {
  public:
    Com() = default;
    ~Com() { reset(); }
    Com(Com &&other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    Com &operator=(Com &&other) noexcept {
        if (this != &other) { reset(); value_ = std::exchange(other.value_, nullptr); }
        return *this;
    }
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    Interface *operator->() const { return value_; }
    explicit operator bool() const { return value_ != nullptr; }
    void **put() { reset(); return reinterpret_cast<void **>(&value_); }
    void reset() { if (value_) std::exchange(value_, nullptr)->Release(); }
  private:
    Interface *value_ = nullptr;
};

class TemporaryRoot final {
  public:
    TemporaryRoot() {
        std::array<wchar_t, 32768> temporary{};
        const DWORD length = GetTempPathW(static_cast<DWORD>(temporary.size()), temporary.data());
        Check(length && length < temporary.size(), "temporary base path");
        std::array<wchar_t, 32768> unique{};
        Check(GetTempFileNameW(temporary.data(), L"vtl", 0, unique.data()) != 0, "unique test root");
        Check(DeleteFileW(unique.data()) != FALSE, "remove root reservation");
        path = unique.data();
        std::filesystem::create_directory(path);
        std::filesystem::create_directory(path / L"bootstrap");
        std::filesystem::create_directory(path / L"versions");
    }
    ~TemporaryRoot() { std::error_code error; std::filesystem::remove_all(path, error); }
    std::filesystem::path path;
};

void PutVersion(const std::filesystem::path &root, const std::string &bytes) {
    const auto temporary = root / L"current.version.next";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(file != INVALID_HANDLE_VALUE, "open version replacement");
    DWORD written = 0;
    const bool complete = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
                                    &written, nullptr) != FALSE && written == bytes.size() &&
                          FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    Check(complete, "write complete version replacement");
    Check(MoveFileExW(temporary.c_str(), (root / L"current.version").c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE,
          "atomically replace version pointer");
}

void PutCore(const std::filesystem::path &root, const std::wstring &id,
             const std::filesystem::path &fixture) {
    const auto directory = root / L"versions" / id;
    std::filesystem::create_directory(directory);
    std::filesystem::copy_file(fixture, directory / voice_tsf_poc::kHostCoreFile);
}

class Shim final {
  public:
    explicit Shim(const std::filesystem::path &path) {
        module_ = LoadLibraryExW(path.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        Check(module_ != nullptr, "load test shim");
        get = Export<GetFactory>(module_, "DllGetClassObject");
        can_unload = Export<Entry>(module_, "DllCanUnloadNow");
        register_server = Export<Entry>(module_, "DllRegisterServer");
        unregister_server = Export<Entry>(module_, "DllUnregisterServer");
    }
    ~Shim() {
        // Never force an in-use core out of the test process, even on failure.
        if (module_ && can_unload && can_unload() == S_OK) FreeLibrary(module_);
    }
    Shim(const Shim &) = delete;
    Shim &operator=(const Shim &) = delete;
    GetFactory get = nullptr;
    Entry can_unload = nullptr, register_server = nullptr, unregister_server = nullptr;
  private:
    HMODULE module_ = nullptr;
};

Com<IClassFactory> Factory(const Shim &shim) {
    Com<IClassFactory> factory;
    Check(shim.get(kFixtureClass, IID_IClassFactory, factory.put()) == S_OK && factory,
          "get synthetic class factory");
    return factory;
}

Com<IFixture> Object(const Shim &shim, UINT expected) {
    auto factory = Factory(shim);
    Com<IFixture> object;
    Check(factory->CreateInstance(nullptr, kFixtureInterface, object.put()) == S_OK && object,
          "create synthetic object");
    UINT version = 0;
    Check(object->GetVersion(&version) == S_OK && version == expected, "selected core version");
    return object;
}

void Unload(const Shim &shim) {
    Check(shim.can_unload() == S_OK, "unreferenced core can unload");
    Check(GetModuleHandleW(voice_tsf_poc::kHostCoreFile) == nullptr, "core module actually released");
}

void Rejected(const Shim &shim, HRESULT expected = E_FAIL) {
    void *object = reinterpret_cast<void *>(1);
    const HRESULT result = shim.get(kFixtureClass, IID_IClassFactory, &object);
    Check(FAILED(result) && (expected == E_FAIL || result == expected) && object == nullptr,
          "invalid selection rejected without a factory");
    Unload(shim);
}

void ConcurrentFactories(const Shim &shim, UINT expected) {
    std::atomic<bool> go{false};
    std::atomic<unsigned> failures{0};
    std::vector<std::thread> workers;
    for (unsigned worker = 0; worker < 12; ++worker) {
        workers.emplace_back([&] {
            while (!go.load()) Sleep(0);
            for (unsigned repeat = 0; repeat < 30; ++repeat) {
                try { auto object = Object(shim, expected); }
                catch (...) { ++failures; }
            }
        });
    }
    go.store(true);
    for (auto &worker : workers) worker.join();
    Check(failures.load() == 0, "concurrent factory creation and initial load");
}

void Run(const std::filesystem::path &shim_source, const std::filesystem::path &fixture_one,
         const std::filesystem::path &fixture_two, const std::filesystem::path &bad_abi) {
    TemporaryRoot temporary;
    const auto &root = temporary.path;
    const auto shim_path = root / L"bootstrap" / voice_tsf_poc::kHostLoaderFile;
    std::filesystem::copy_file(shim_source, shim_path);
    PutCore(root, L"v1", fixture_one);
    PutCore(root, L"v2", fixture_two);
    PutCore(root, L"bad-abi", bad_abi);
    PutCore(root, L"missing-exports", shim_source);
    const std::string longest(64, 'a');
    PutCore(root, std::wstring(longest.begin(), longest.end()), fixture_one);
    // Deliberate decoys prove the loader never falls back to bootstrap/root.
    std::filesystem::copy_file(fixture_one, root / voice_tsf_poc::kHostCoreFile);
    std::filesystem::copy_file(fixture_one, root / L"bootstrap" / voice_tsf_poc::kHostCoreFile);
    Shim shim(shim_path);

    Check(shim.get(kFixtureClass, IID_IClassFactory, nullptr) == E_POINTER, "null output pointer");
    Rejected(shim); // Missing current.version.
    const std::vector<std::string> invalid = {
        "", ".", "..", "...", "v1.", "CON", "con.txt", "aux", "PrN", "NuL", "COM1", "LPT9.rev",
        "../v1", "..\\v1", "/v1", "C:\\v1", "v1:stream", "v1/v2", "v1\\v2",
        " v1", "v1 ", "v1\t", "v1\r", "\nv1", "v1\n\n", "v1\r\n\n", "v1\nv2", "\r\n",
        std::string("v1\0ignored", 10), std::string("\xEF\xBB\xBF") + "v1",
        std::string("v\x80", 2), std::string(65, 'a'), std::string(4096, 'a')
    };
    for (const auto &value : invalid) { PutVersion(root, value); Rejected(shim, HRESULT_FROM_WIN32(ERROR_INVALID_DATA)); }
    PutVersion(root, "absent-version\n"); Rejected(shim);
    std::filesystem::create_directory(root / L"versions" / L"missing-core");
    PutVersion(root, "missing-core"); Rejected(shim);
    PutVersion(root, "bad-abi\n"); Rejected(shim, HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH));
    PutVersion(root, "missing-exports\n"); Rejected(shim, HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND));
    for (const auto &valid : {std::string("v1"), std::string("v1\n"), std::string("v1\r\n"), longest + "\r\n"}) {
        PutVersion(root, valid); { auto object = Object(shim, 1); } Unload(shim);
    }
    std::puts("PASS strict pointer, bounded reads, missing core/exports, ABI, no fallback");

    PutVersion(root, "v1\n");
    auto original_factory = Factory(shim);
    auto original = Object(shim, 1);
    Check(shim.can_unload() == S_FALSE, "held factory and object prevent unload");
    PutVersion(root, "v2\n");
    auto still_old = Object(shim, 1);
    Check(shim.register_server() == S_OK && shim.unregister_server() == S_OK, "registration export forwarding");
    std::array<wchar_t, 32768> registered{};
    Check(still_old->GetProxyPath(registered.data(), static_cast<UINT>(registered.size())) == S_OK &&
          _wcsicmp(registered.data(), shim_path.c_str()) == 0,
          "registration receives absolute stable shim path");
    UINT unregistered = 0;
    Check(still_old->GetUnregisterCount(&unregistered) == S_OK && unregistered == 1,
          "unregister dispatch reaches cached core");
    original.reset(); original_factory.reset();
    Check(shim.can_unload() == S_FALSE, "last object alone retains old version");
    still_old.reset(); Unload(shim);
    { auto upgraded = Object(shim, 2); } Unload(shim);

    auto locked = Factory(shim);
    Check(locked->LockServer(TRUE) == S_OK, "lock synthetic COM server");
    locked.reset(); PutVersion(root, "v1\n");
    Check(shim.can_unload() == S_FALSE, "server lock retains old version");
    { auto still_two = Object(shim, 2); }
    locked = Factory(shim);
    Check(locked->LockServer(FALSE) == S_OK, "unlock synthetic COM server");
    locked.reset(); Unload(shim);
    { auto downgraded = Object(shim, 1); } Unload(shim);

    auto retained = Object(shim, 1);
    PutVersion(root, "../invalid");
    { auto same = Object(shim, 1); }
    retained.reset(); Unload(shim); Rejected(shim);
    std::puts("PASS live references, server locks, atomic upgrade/rollback, stable registration path");

    PutVersion(root, "v1\n");
    void *failed = reinterpret_cast<void *>(1);
    Check(shim.get(kThrowClass, IID_IClassFactory, &failed) == E_UNEXPECTED && !failed,
          "foreign C++ exception contained");
    Check(shim.get(kOutOfMemoryClass, IID_IClassFactory, &failed) == E_OUTOFMEMORY && !failed,
          "allocation exception contained");
    auto throwing = Object(shim, 1);
    throwing->SetThrowFlags(7);
    Check(shim.register_server() == E_UNEXPECTED && shim.unregister_server() == E_UNEXPECTED &&
          shim.can_unload() == E_UNEXPECTED, "all exported exception barriers");
    throwing->SetThrowFlags(0);
    Check(shim.can_unload() == S_FALSE, "failed unload preserves live core");
    throwing.reset(); Unload(shim);
    std::puts("PASS C++ exception barriers and usable core after rejected unload");

    ConcurrentFactories(shim, 1); Unload(shim);
    auto keeper = Object(shim, 1);
    PutVersion(root, "v2\n");
    std::atomic<bool> stop{false};
    std::atomic<unsigned> unload_failures{0};
    std::thread observer([&] {
        while (!stop.load()) {
            if (shim.can_unload() != S_FALSE) ++unload_failures;
            Sleep(0);
        }
    });
    try { ConcurrentFactories(shim, 1); }
    catch (...) { stop.store(true); observer.join(); throw; }
    stop.store(true); observer.join();
    Check(unload_failures.load() == 0, "exports and unload synchronized while core is retained");
    keeper.reset(); Unload(shim);
    ConcurrentFactories(shim, 2); Unload(shim);
    std::puts("PASS 1,080 concurrent factory creations, unload arbitration, version transition");

    // A renamed or misplaced shim must not derive an arbitrary parent root.
    std::filesystem::create_directory(root / L"wrong-layout");
    const auto wrong_path = root / L"wrong-layout" / voice_tsf_poc::kHostLoaderFile;
    std::filesystem::copy_file(shim_source, wrong_path);
    { Shim wrong(wrong_path); Rejected(wrong, HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME)); }
    std::puts("PASS wrong installation layout rejected; isolated files removed on exit");
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: VoiceTsfLoaderTest SHIM FIXTURE_V1 FIXTURE_V2 FIXTURE_BAD_ABI\n");
        return 2;
    }
    try {
        Run(std::filesystem::absolute(argv[1]), std::filesystem::absolute(argv[2]),
            std::filesystem::absolute(argv[3]), std::filesystem::absolute(argv[4]));
        std::puts("PASS isolated TSF loader regression; no COM registration or production core used");
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "FAIL %s (Win32=%lu)\n", error.what(), GetLastError());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "FAIL unexpected test exception\n"); return 1;
    }
}
