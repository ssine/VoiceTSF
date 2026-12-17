// Isolated IPC/DLL upgrade regression. Never registers a TIP, activates a
// keyboard profile, records audio, changes focus, or touches production pipes.
#ifndef VOICE_TSF_ISOLATED_TEST
#error This test must use the isolated v2 pipe names.
#endif
#include "ipc/command_pipe_server.h"
#include "tsf/guids.h"
#include "tsf/msctf_compat.h"
#include "ipc/pipe_io.h"
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <future>
#include <thread>
#include <vector>

using namespace voice_tsf_poc;
using Microsoft::WRL::ComPtr;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s error=%lu\n", __LINE__, #x, GetLastError()); throw 1; } } while (0)

bool WaitUntil(const std::function<bool()> &predicate, DWORD timeout = 7000, bool pump = true) {
    const auto start = GetTickCount64();
    do {
        if (pump) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message); DispatchMessageW(&message);
            }
        }
        if (predicate()) return true;
        Sleep(5);
    } while (GetTickCount64() - start < timeout);
    return false;
}
CommandPipeServer::HostInfo Host(CommandPipeServer &server, std::uint64_t id) {
    for (const auto &host : server.HostsSnapshot()) if (host.instance_id == id) return host;
    return {};
}

struct FakePeer {
    std::uint64_t id;
    HRESULT capabilities_result;
    std::uint32_t capabilities;
    DWORD delay;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<unsigned> pings{0}, unexpected{0}, queries{0};
    std::thread thread;
    FakePeer(std::uint64_t instance, HRESULT result, std::uint32_t caps, DWORD delay_ms = 0)
        : id(instance), capabilities_result(result), capabilities(caps), delay(delay_ms),
          thread([this] { Run(); }) {}
    ~FakePeer() { SetEvent(stop); if (thread.joinable()) thread.join(); CloseHandle(stop); }
    void Run() {
        HANDLE pipe = INVALID_HANDLE_VALUE;
        while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
            pipe = CreateFileW(kCommandPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (pipe != INVALID_HANDLE_VALUE) break;
            WaitForSingleObject(stop, 5);
        }
        if (pipe == INVALID_HANDLE_VALUE) return;
        DWORD mode = PIPE_READMODE_MESSAGE, bytes = 0;
        SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
        PipeHello hello{kPipeHelloMagic, kProtocolVersion, GetCurrentProcessId(), GetCurrentThreadId(), id};
        if (!PipeTransfer(pipe, stop, true, &hello, sizeof(hello), &bytes, 1000)) { CloseHandle(pipe); return; }
        while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
            CommandHeader command{};
            if (!PipeTransfer(pipe, stop, false, &command, sizeof(command), &bytes, INFINITE)) break;
            if (bytes != sizeof(command) || command.sequence || command.text_code_units ||
                command.expected_foreground_window) ++unexpected;
            PipeResponse response{kPipeResponseMagic, kProtocolVersion, S_OK, 0};
            switch (static_cast<Command>(command.command)) {
            case Command::kQueryCapabilities:
                ++queries;
                if (WaitForSingleObject(stop, delay) != WAIT_TIMEOUT) { CloseHandle(pipe); return; }
                response.result = capabilities_result;
                response.reserved = capabilities;
                break;
            case Command::kQueryBuild: ++queries; response.reserved = kBuildId; break;
            case Command::kPing: ++pings; break;
            default: ++unexpected; response.result = E_INVALIDARG; break;
            }
            if (!PipeTransfer(pipe, stop, true, &response, sizeof(response), &bytes, 1000)) break;
        }
        CloseHandle(pipe);
    }
};

void TestCompatibility() {
    CommandPipeServer server;
    CHECK(server.Start());
    FakePeer stalled(100, S_OK, kCurrentHostCapabilities, 15000);
    CHECK(WaitUntil([&] { return stalled.queries.load() == 1; }));
    const auto fast_start = GetTickCount64();
    FakePeer current(101, S_OK, kCurrentHostCapabilities);
    CHECK(WaitUntil([&] { return Host(server, 101).current; }, 1200));
    CHECK(GetTickCount64() - fast_start < 1200);
    CHECK(Host(server, 100).connected && !Host(server, 100).safe_to_begin);
    FakePeer legacy_invalid(102, E_INVALIDARG, 0);
    FakePeer legacy_abort(103, E_ABORT, 0);
    FakePeer legacy_false(104, S_FALSE, 0);
    FakePeer missing(105, S_OK, kCurrentHostCapabilities & ~kCapabilityCancelGate);
    FakePeer unknown(106, E_UNEXPECTED, 0);
    FakePeer late(107, S_OK, kCurrentHostCapabilities, 2500);
    CHECK(WaitUntil([&] { return Host(server, 102).legacy && Host(server, 103).legacy &&
                                Host(server, 104).legacy && Host(server, 105).build_id == kBuildId &&
                                Host(server, 106).last_probe_result == E_UNEXPECTED; }));
    for (auto id : {102ull, 103ull, 104ull}) {
        const auto host = Host(server, id);
        CHECK(host.connected && host.safe_to_begin && host.capabilities_known && host.needs_refresh);
        CHECK(!host.current && host.build_id == 0 && host.capabilities == kV2BaselineCapabilities);
        CHECK(server.ProbeForTest(id));
    }
    CHECK(Host(server, 105).capabilities_known && !Host(server, 105).safe_to_begin);
    CHECK(Host(server, 105).connected && !Host(server, 105).current);
    CHECK(!Host(server, 106).capabilities_known && !Host(server, 106).safe_to_begin);
    CHECK(Host(server, 106).connected);
    CHECK(WaitUntil([&] { return Host(server, 107).last_probe_result == HRESULT_FROM_WIN32(ERROR_TIMEOUT); }, 2300));
    CHECK(!Host(server, 107).safe_to_begin);
    CHECK(!server.ProbeForTest(107)); // Must not write Ping into an undrained stream.
    CHECK(late.pings == 0 && Host(server, 107).connected);
    CHECK(WaitUntil([&] { return Host(server, 107).current; }));
    CHECK(server.ProbeForTest(107));
    CHECK(late.pings == 1 && late.queries == 2 && late.unexpected == 0);
    CHECK(current.unexpected == 0 && missing.unexpected == 0 && unknown.unexpected == 0);
    CHECK(legacy_invalid.unexpected == 0 && legacy_abort.unexpected == 0 && legacy_false.unexpected == 0);
    CHECK(legacy_invalid.queries == 1 && legacy_abort.queries == 1 && legacy_false.queries == 1);
    server.Stop();
    std::puts("PASS compatibility: current, deployed v2, missing/unknown caps, delayed response, concurrent handshakes");
}

// Refuse an accidentally supplied production DLL before LoadLibrary can start
// any worker. All Windows UTF-16 pipe literals must be isolated.
bool IsIsolatedDll(const wchar_t *path) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(file); return false;
    }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    const bool ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size();
    CloseHandle(file);
    const auto contains = [&](const wchar_t *value) {
        auto first = reinterpret_cast<const unsigned char *>(value);
        auto last = first + wcslen(value) * sizeof(wchar_t);
        return std::search(bytes.begin(), bytes.end(), first, last) != bytes.end();
    };
    return ok && contains(kCommandPipeName) && contains(kEventPipeName) &&
        !contains(L"\\\\.\\pipe\\VoiceTsf.Command.2B78F506.v2") &&
        !contains(L"\\\\.\\pipe\\VoiceTsf.Events.2B78F506.v2");
}

template<class T> T Export(HMODULE module, const char *name) {
    const FARPROC raw = GetProcAddress(module, name);
    T result{}; static_assert(sizeof(result) == sizeof(raw));
    std::memcpy(&result, &raw, sizeof(result)); return result;
}

void TestDll(const wchar_t *path, bool legacy) {
    CHECK(IsIsolatedDll(path));
    HMODULE module = LoadLibraryW(path);
    CHECK(module);
    using GetFactory = HRESULT (STDAPICALLTYPE *)(REFCLSID, REFIID, void **);
    using CanUnload = HRESULT (STDAPICALLTYPE *)();
    const auto factory_fn = Export<GetFactory>(module, "DllGetClassObject");
    const auto can_unload = Export<CanUnload>(module, "DllCanUnloadNow");
    CHECK(factory_fn && can_unload && can_unload() == S_OK);
    ComPtr<IClassFactory> factory;
    CHECK(SUCCEEDED(factory_fn(kTextServiceClsid, IID_PPV_ARGS(&factory))));
    ComPtr<ITfThreadMgr> manager;
    CHECK(SUCCEEDED(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&manager))));
    ComPtr<ITfTextInputProcessor> service;
    CHECK(SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&service))));
    CommandPipeServer server;
    CHECK(server.Start());
    CHECK(SUCCEEDED(service->Activate(manager.Get(), 1)));
    CHECK(can_unload() == S_FALSE);
    auto ready = [&] {
        const auto hosts = server.HostsSnapshot();
        return hosts.size() == 1 && hosts.front().safe_to_begin;
    };
    // Current DLL answers metadata without pumping its TSF/UI thread.
    CHECK(WaitUntil(ready, 7000, legacy));
    auto host = server.HostsSnapshot().front();
    CHECK(host.legacy == legacy && host.current == !legacy);
    CHECK(host.process_id == GetCurrentProcessId() && host.thread_id == GetCurrentThreadId());
    CHECK(host.build_id == (legacy ? 0 : kBuildId));
    const auto instance = host.instance_id;
    for (unsigned restart = 0; restart < 3; ++restart) {
        server.Stop();
        CHECK(server.ConnectedClients() == 0);
        CHECK(server.Start());
        CHECK(WaitUntil(ready));
        host = server.HostsSnapshot().front();
        CHECK(host.instance_id == instance && host.legacy == legacy && host.safe_to_begin);
        auto ping = std::async(std::launch::async, [&] { return server.ProbeForTest(instance); });
        CHECK(WaitUntil([&] { return ping.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; }));
        CHECK(ping.get());
    }
    ComPtr<ITfTextInputProcessor> second;
    if (!legacy) {
        CHECK(SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&second))));
        CHECK(SUCCEEDED(second->Activate(manager.Get(), 1)));
        CHECK(WaitUntil([&] { return server.ConnectedClients() == 2; }));
    }
    CHECK(SUCCEEDED(service->Deactivate()));
    service.Reset();
    WNDCLASSEXW window_class{}; window_class.cbSize = sizeof(window_class);
    if (!legacy) {
        CHECK(GetClassInfoExW(module, kCommandWindowClass, &window_class));
        CHECK(can_unload() == S_FALSE);
        CHECK(SUCCEEDED(second->Deactivate()));
        second.Reset();
        CHECK(!GetClassInfoExW(module, kCommandWindowClass, &window_class));
    }
    server.Stop();
    manager.Reset(); factory.Reset();
    CHECK(can_unload() == S_OK);
    if (!legacy) {
        CHECK(FreeLibrary(module));
        CHECK(GetModuleHandleW(path) == nullptr);
    } // Baseline v2 leaves a registered class: keep it mapped until process exit.
    std::printf("PASS real %s DLL: same instance across 3 server restarts%s\n", legacy ? "baseline-v2" : "current",
                legacy ? " (baseline stays mapped)" : ", last-window class unregister and FreeLibrary");
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: upgrade_reconnect CURRENT_ISOLATED_DLL BASELINE_V2_ISOLATED_DLL\n"); return 2; }
    try {
        CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
        TestCompatibility();
        TestDll(argv[1], false);
        TestDll(argv[1], false); // Reload after actual FreeLibrary.
        TestDll(argv[2], true);
        CoUninitialize();
        std::puts("PASS upgrade reconnect regression");
        return 0;
    } catch (...) { return 1; }
}
