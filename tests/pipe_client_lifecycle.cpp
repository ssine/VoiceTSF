// Loads a DLL directly without changing its COM registration. Uses the running
// Voice TSF server only for an idle pipe connection; never sends input commands.
#include "tsf/guids.h"
#include "tsf/msctf_compat.h"
#include "ipc/protocol.h"
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: pipe_client_lifecycle DLL [iterations]\n");
        return 2;
    }
    const int iterations = argc > 2 ? _wtoi(argv[2]) : 100;
    if (iterations < 1 || !WaitNamedPipeW(voice_tsf_poc::kCommandPipeName, 2000)) {
        std::fprintf(stderr, "The Voice TSF server must be running for this test.\n");
        return 11;
    }
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 3;
    HMODULE module = LoadLibraryW(argv[1]);
    if (!module) return 4;
    using GetFactory = HRESULT (STDAPICALLTYPE *)(REFCLSID, REFIID, void **);
    const FARPROC address = GetProcAddress(module, "DllGetClassObject");
    GetFactory get_factory = nullptr;
    static_assert(sizeof(get_factory) == sizeof(address));
    std::memcpy(&get_factory, &address, sizeof(get_factory));
    if (!get_factory) return 5;
    Microsoft::WRL::ComPtr<IClassFactory> factory;
    hr = get_factory(voice_tsf_poc::kTextServiceClsid, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return 6;
    Microsoft::WRL::ComPtr<ITfThreadMgr> manager;
    hr = CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(&manager));
    if (FAILED(hr)) return 7;
    ULONGLONG max_ms = 0;
    for (int i = 0; i < iterations; ++i) {
        Microsoft::WRL::ComPtr<ITfTextInputProcessor> service;
        hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&service));
        if (FAILED(hr)) return 8;
        // Do not activate the registered keyboard profile. Only the DLL under
        // test is activated; it can advise the otherwise inactive thread mgr.
        hr = service->Activate(manager.Get(), 1);
        if (FAILED(hr)) {
            std::printf("activate failed: 0x%08lx\n", hr);
            return 9;
        }
        // Alternate idle reads with immediate shutdown to exercise startup
        // and cancellation races as well as the original permanent wait.
        const DWORD delay = i % 3 == 0 ? 80 : static_cast<DWORD>(i % 3 - 1);
        Sleep(delay);
        std::printf("deactivate %d\n", i);
        std::fflush(stdout);
        const ULONGLONG start = GetTickCount64();
        hr = service->Deactivate();
        const ULONGLONG elapsed = GetTickCount64() - start;
        max_ms = std::max(max_ms, elapsed);
        if (FAILED(hr) || elapsed > 2000) return 10;
    }
    std::printf("PASS iterations=%d max_deactivate_ms=%llu\n", iterations, max_ms);
    // A loaded module can still own a registered window class, so leave the
    // library loaded until process exit after the COM references are released.
    manager.Reset();
    factory.Reset();
    CoUninitialize();
    return 0;
}
