#include "dll_exports.h"
// Synthetic COM core for the loader regression executable. This fixture never
// registers COM/TSF, creates a window, opens a device, or contacts a service.
#include <windows.h>
#include <objbase.h>

#include <cwchar>
#include <new>

#ifndef VOICE_TSF_LOADER_FIXTURE_VERSION
#error Build this file only as an explicitly versioned loader fixture.
#endif
#ifndef VOICE_TSF_LOADER_FIXTURE_ABI
#define VOICE_TSF_LOADER_FIXTURE_ABI 1
#endif

namespace voice_tsf_loader_test {
// Shared test ABI, duplicated deliberately to keep the production loader free
// from fixture declarations. These GUIDs are unrelated to the TSF service.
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

volatile LONG module_refs = 0;
volatile LONG export_calls = 0;
volatile LONG unregister_count = 0;
volatile LONG throw_flags = 0;
SRWLOCK path_lock = SRWLOCK_INIT;
wchar_t proxy_path[32768]{};

class ExportCall final {
  public:
    ExportCall() { InterlockedIncrement(&export_calls); }
    ~ExportCall() { InterlockedDecrement(&export_calls); }
};

class Fixture final : public IFixture {
  public:
    Fixture() { InterlockedIncrement(&module_refs); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown) && !IsEqualIID(iid, kFixtureInterface)) return E_NOINTERFACE;
        *object = static_cast<IFixture *>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG count = InterlockedDecrement(&refs_);
        if (!count) delete this;
        return static_cast<ULONG>(count);
    }
    HRESULT STDMETHODCALLTYPE GetVersion(UINT *version) override {
        if (!version) return E_POINTER;
        *version = VOICE_TSF_LOADER_FIXTURE_VERSION; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetProxyPath(wchar_t *path, UINT capacity) override {
        if (!path || !capacity) return E_POINTER;
        AcquireSRWLockShared(&path_lock);
        const auto length = std::wcslen(proxy_path);
        const HRESULT result = capacity > length ? S_OK : HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        if (result == S_OK) std::wmemcpy(path, proxy_path, length + 1);
        ReleaseSRWLockShared(&path_lock); return result;
    }
    HRESULT STDMETHODCALLTYPE GetUnregisterCount(UINT *count) override {
        if (!count) return E_POINTER;
        *count = static_cast<UINT>(InterlockedCompareExchange(&unregister_count, 0, 0)); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetThrowFlags(UINT flags) override {
        InterlockedExchange(&throw_flags, static_cast<LONG>(flags)); return S_OK;
    }
  private:
    ~Fixture() { InterlockedDecrement(&module_refs); }
    volatile LONG refs_ = 1;
};

class Factory final : public IClassFactory {
  public:
    Factory() { InterlockedIncrement(&module_refs); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown) && !IsEqualIID(iid, IID_IClassFactory)) return E_NOINTERFACE;
        *object = static_cast<IClassFactory *>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG count = InterlockedDecrement(&refs_);
        if (!count) delete this;
        return static_cast<ULONG>(count);
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID iid, void **object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        auto *instance = new (std::nothrow) Fixture;
        if (!instance) return E_OUTOFMEMORY;
        const HRESULT result = instance->QueryInterface(iid, object);
        instance->Release(); return result;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&module_refs); else InterlockedDecrement(&module_refs);
        return S_OK;
    }
  private:
    ~Factory() { InterlockedDecrement(&module_refs); }
    volatile LONG refs_ = 1;
};
} // namespace

using namespace voice_tsf_loader_test;

extern "C" VOICE_TSF_EXPORT UINT WINAPI VoiceTsfGetAbiVersion() {
    return VOICE_TSF_LOADER_FIXTURE_ABI;
}

extern "C" VOICE_TSF_EXPORT HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **object) {
    ExportCall call;
    if (!object) return E_POINTER;
    *object = nullptr;
    if (IsEqualCLSID(clsid, kThrowClass)) throw 17;
    if (IsEqualCLSID(clsid, kOutOfMemoryClass)) throw std::bad_alloc();
    if (!IsEqualCLSID(clsid, kFixtureClass)) return CLASS_E_CLASSNOTAVAILABLE;
    // Widen dispatch/load races without any external integration or long wait.
    Sleep(1);
    auto *factory = new (std::nothrow) Factory;
    if (!factory) return E_OUTOFMEMORY;
    const HRESULT result = factory->QueryInterface(iid, object);
    factory->Release(); return result;
}

extern "C" VOICE_TSF_EXPORT HRESULT WINAPI DllCanUnloadNow() {
    if (InterlockedCompareExchange(&throw_flags, 0, 0) & 4) throw 19;
    // A shim which races an export against unload fails deterministically.
    if (InterlockedCompareExchange(&export_calls, 0, 0)) return E_UNEXPECTED;
    return InterlockedCompareExchange(&module_refs, 0, 0) ? S_FALSE : S_OK;
}

extern "C" VOICE_TSF_EXPORT HRESULT WINAPI VoiceTsfRegisterProxy(LPCWSTR path) {
    ExportCall call;
    if (InterlockedCompareExchange(&throw_flags, 0, 0) & 1) throw 23;
    if (!path || std::wcslen(path) >= 32768) return E_INVALIDARG;
    AcquireSRWLockExclusive(&path_lock);
    std::wcscpy(proxy_path, path);
    ReleaseSRWLockExclusive(&path_lock);
    return S_OK; // No registry calls: the test inspects the forwarded path.
}

extern "C" VOICE_TSF_EXPORT HRESULT WINAPI DllUnregisterServer() {
    ExportCall call;
    if (InterlockedCompareExchange(&throw_flags, 0, 0) & 2) throw 29;
    InterlockedIncrement(&unregister_count);
    return S_OK; // No registry calls.
}
