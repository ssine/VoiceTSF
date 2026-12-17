#include "dll_exports.h"
#include "build_info.h"
#include "tsf/guids.h"
#include "tsf/module.h"
#include "tsf/registration.h"
#include "tsf/text_service.h"

#include <new>

namespace voice_tsf_poc {

HINSTANCE g_module_instance = nullptr;
namespace {
volatile LONG g_module_ref_count = 0;

class ClassFactory final : public IClassFactory {
  public:
    ClassFactory() {
        ModuleAddRef();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        *object = nullptr;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IClassFactory)) {
            *object = static_cast<IClassFactory *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const LONG count = InterlockedDecrement(&ref_count_);
        if (count == 0) {
            delete this;
        }
        return static_cast<ULONG>(count);
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID iid, void **object) override {
        return VoiceTextService::CreateInstance(outer, iid, object);
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) {
            ModuleAddRef();
        } else {
            ModuleRelease();
        }
        return S_OK;
    }

  private:
    ~ClassFactory() {
        ModuleRelease();
    }
    volatile LONG ref_count_ = 1;
};

} // namespace

void ModuleAddRef() {
    InterlockedIncrement(&g_module_ref_count);
}

void ModuleRelease() {
    InterlockedDecrement(&g_module_ref_count);
}

long ModuleRefCount() {
    return g_module_ref_count;
}

} // namespace voice_tsf_poc

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        voice_tsf_poc::g_module_instance = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

extern "C" VOICE_TSF_EXPORT HRESULT __stdcall DllCanUnloadNow() {
    return voice_tsf_poc::ModuleRefCount() == 0 ? S_OK : S_FALSE;
}

extern "C" VOICE_TSF_EXPORT HRESULT __stdcall DllGetClassObject(REFCLSID clsid,
                                                                     REFIID iid,
                                                                     void **object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (!IsEqualCLSID(clsid, voice_tsf_poc::kTextServiceClsid)) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    auto *factory = new (std::nothrow) voice_tsf_poc::ClassFactory();
    if (factory == nullptr) {
        return E_OUTOFMEMORY;
    }
    const HRESULT result = factory->QueryInterface(iid, object);
    factory->Release();
    return result;
}

extern "C" VOICE_TSF_EXPORT HRESULT __stdcall DllRegisterServer() {
    return voice_tsf_poc::RegisterServer();
}

extern "C" VOICE_TSF_EXPORT HRESULT __stdcall DllUnregisterServer() {
    return voice_tsf_poc::UnregisterServer();
}

extern "C" VOICE_TSF_EXPORT UINT WINAPI VoiceTsfGetAbiVersion() {
    return voice_tsf_poc::kLoaderAbi;
}
extern "C" VOICE_TSF_EXPORT HRESULT WINAPI VoiceTsfRegisterProxy(LPCWSTR proxy_path) {
    if (!proxy_path || !*proxy_path) return E_INVALIDARG;
    return voice_tsf_poc::RegisterServer(proxy_path);
}
