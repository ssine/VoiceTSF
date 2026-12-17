// Synthetic coordinator for upgrade_engine integration tests. Uses the real
// fixed-size control protocol, but never loads TSF, records audio or writes data.
#include "ipc/core_control.h"
#include "install/install_layout.h"
#include "build_info.h"
#include <nlohmann/json.hpp>
#include <shellapi.h>
#include <cstdio>

#ifndef VOICE_TSF_CORE_CONTROL_TEST
#error The upgrade service fixture must use the isolated control window class.
#endif

namespace {
using namespace voice_tsf_poc;
constexpr UINT kFixtureControl = WM_APP + 0x711;
struct Fixture {
    bool paused = false, busy = false, initialized = true;
    std::uint32_t build = 0, supervisor = 0;
    std::uint64_t token = 0;
    CoreControlCallbacks callbacks;

    void Configure() {
        callbacks.get_status = [this] {
            CoreControlStatus status;
            status.online = true; status.extended = true; status.supports_upgrade = true;
            status.runtime.process_id = GetCurrentProcessId();
            status.runtime.phase = busy ? RuntimePhase::kListening : paused ? RuntimePhase::kPaused : RuntimePhase::kReady;
            status.build_id = build; status.supervisor_pid = supervisor;
            status.initialized = initialized; status.session_open = busy; status.upgrading = token != 0;
            status.connected_hosts = 3; status.compatible_old_hosts = 2;
            return status;
        };
        callbacks.dispatch = [this](CoreControlCommand command, bool value, std::uint64_t id) {
            switch (command) {
            case CoreControlCommand::kSetPaused: paused = value; return true;
            case CoreControlCommand::kPrepareUpgrade:
                if (!id || busy || (token && token != id)) return false;
                token = id; return true;
            case CoreControlCommand::kReleaseUpgrade:
                if (!id || token != id || busy) return false;
                token = 0; return true;
            case CoreControlCommand::kExitForUpgrade:
                if (!id || token != id || busy) return false;
                PostQuitMessage(static_cast<int>(kUpgradeExitCode)); return true;
            case CoreControlCommand::kExit: PostQuitMessage(0); return true;
            default: return false;
            }
        };
    }
    static LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
        auto *self = reinterpret_cast<Fixture *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Fixture *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self && message == WM_COPYDATA) return HandleCoreControlRequest(wp, lp, self->callbacks);
        if (self && message == kFixtureControl) {
            if (wp == 1) { self->busy = lp != 0; return TRUE; }
            if (wp == 2) { PostQuitMessage(1); return TRUE; }
            return FALSE;
        }
        if (message == WM_CLOSE) { PostQuitMessage(0); return 0; }
        return DefWindowProcW(window, message, wp, lp);
    }
};
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    try {
        Fixture fixture;
        int argc = 0; auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--supervisor-pid" && i + 1 < argc) fixture.supervisor = wcstoul(argv[++i], nullptr, 10);
            else if (arg == L"--upgrade-token" && i + 1 < argc) fixture.token = wcstoull(argv[++i], nullptr, 10);
        }
        LocalFree(argv);
        const auto config = nlohmann::json::parse(install::ReadBounded(install::ModuleDirectory() / L"fixture.json", 4096));
        fixture.build = config.at("build_id").get<std::uint32_t>();
        fixture.initialized = config.value("initialized", true);
        // Only a test-owned candidate job can reach this deliberately silent
        // startup. It has no input target, and the updater must clean it up.
        if (config.value("silent_startup", false)) for (;;) Sleep(30000);
        fixture.Configure();
        WNDCLASSW wc{}; wc.hInstance = instance; wc.lpfnWndProc = Fixture::Proc; wc.lpszClassName = kCoreControlWindowClass;
        if (!RegisterClassW(&wc)) return 41;
        HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"Upgrade test fixture", 0,
            0, 0, 0, 0, nullptr, nullptr, instance, &fixture);
        if (!window) return 42;
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
        DestroyWindow(window);
        return static_cast<int>(message.wParam);
    } catch (const std::exception &error) {
        std::fprintf(stderr, "fixture failed: %s\n", error.what()); return 43;
    }
}
