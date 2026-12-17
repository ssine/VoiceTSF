#include "ipc/core_control.h"
#include "build_info.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <cstring>

#ifndef VOICE_TSF_CORE_CONTROL_TEST
#error Core control tests must use their isolated test window class.
#endif
using namespace voice_tsf_poc;
namespace {
std::atomic<unsigned> dispatched{0};
std::atomic<bool> paused{false};
std::atomic<bool> accept{true};
std::atomic<std::uint64_t> entry{0};
std::atomic<unsigned> last_command{0}, legacy_extended_queries{0};
std::atomic<bool> legacy_wire{false}, advertise_then_reject{false};
HANDLE blocking = nullptr;
// Frozen v1 fixture, independent of the current handler. Old cores return the
// original 552-byte response and do not advertise an extended status query.
struct LegacyRequest {
    std::uint32_t version, command;
    std::uint64_t sequence, entry_id;
    std::uint32_t value, reserved;
};
struct LegacyResponse {
    std::uint32_t version = 1, accepted = 1;
    std::uint64_t sequence = 0;
    std::uint32_t phase = 0, process_id = 0, locked = 0, learning_enabled = 1;
    std::uint64_t hotword_count = 23;
    wchar_t last_error[256] = {};
};
static_assert(sizeof(LegacyRequest) == 32 && sizeof(LegacyResponse) == 552);
void Check(bool value, const char *name) {
    if (!value) { std::fprintf(stderr, "FAIL %s\n", name); std::exit(1); }
}
LRESULT CALLBACK FakeCore(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_COPYDATA) {
        if (legacy_wire.load() || advertise_then_reject.load()) {
            const auto *copy = reinterpret_cast<const COPYDATASTRUCT *>(lparam);
            if (!copy || copy->dwData != 0x56544351 || copy->cbData != sizeof(LegacyRequest)) return FALSE;
            LegacyRequest request{};
            std::memcpy(&request, copy->lpData, sizeof(request));
            if (request.command == 9) { ++legacy_extended_queries; return FALSE; }
            if (request.command != 1) return FALSE;
            LegacyResponse response;
            response.sequence = request.sequence;
            response.process_id = GetCurrentProcessId();
            response.phase = static_cast<unsigned>(RuntimePhase::kReady);
            if (advertise_then_reject) response.accepted |= 0x80000000u;
            wcscpy_s(response.last_error, L"legacy-v1-status");
            COPYDATASTRUCT output{0x56544352, sizeof(response), &response};
            DWORD_PTR reply = 0;
            SendMessageTimeoutW(reinterpret_cast<HWND>(wparam), WM_COPYDATA,
                reinterpret_cast<WPARAM>(window), reinterpret_cast<LPARAM>(&output),
                SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 300, &reply);
            return TRUE;
        }
        CoreControlCallbacks callbacks;
        callbacks.get_status = [] {
            CoreControlStatus status;
            status.online = true;
            status.runtime.process_id = GetCurrentProcessId();
            status.runtime.phase = paused.load() ? RuntimePhase::kPaused : RuntimePhase::kReady;
            status.runtime.hotword_count = 42;
            status.runtime.last_error = L"synthetic-test-status";
            status.learning_enabled = true;
            status.supports_upgrade = status.initialized = true;
            status.session_open = status.upgrading = true;
            status.build_id = kBuildId;
            status.supervisor_pid = 12345;
            status.connected_hosts = 12; status.compatible_old_hosts = 5; status.refresh_hosts = 7;
            return status;
        };
        callbacks.dispatch = [](CoreControlCommand command, bool value, std::uint64_t id) {
            if (!accept.load()) { return false; }
            ++dispatched;
            if (command == CoreControlCommand::kSetPaused) { paused.store(value); }
            entry.store(id);
            last_command.store(static_cast<unsigned>(command));
            return true;
        };
        return HandleCoreControlRequest(wparam, lparam, callbacks);
    }
    if (message == WM_APP + 1) { SetEvent(blocking); Sleep(700); return 0; }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(window, message, wparam, lparam);
}
}
int main() {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    blocking = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Check(ready != nullptr && blocking != nullptr, "events");
    HWND fake = nullptr;
    std::thread server([&] {
        WNDCLASSW window_class = {};
        window_class.hInstance = instance; window_class.lpfnWndProc = FakeCore;
        window_class.lpszClassName = kCoreControlWindowClass;
        RegisterClassW(&window_class);
        fake = CreateWindowExW(0, kCoreControlWindowClass, L"", 0, 0, 0, 0, 0,
                               nullptr, nullptr, instance, nullptr);
        SetEvent(ready);
        MSG message = {};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) { DispatchMessageW(&message); }
    });
    Check(WaitForSingleObject(ready, 2000) == WAIT_OBJECT_0 && fake != nullptr, "fake core ready");
    {
        CoreControlClient client;
        Check(client.Initialize(instance), "reply window");
        const auto status = client.Query();
        Check(status.online && status.runtime.process_id == GetCurrentProcessId() &&
              status.runtime.hotword_count == 42 && status.learning_enabled &&
              status.runtime.last_error == L"synthetic-test-status", "fixed status round trip");
        Check(status.extended && status.supports_upgrade && status.initialized &&
              status.session_open && status.upgrading && status.build_id == kBuildId &&
              status.supervisor_pid == 12345 && status.connected_hosts == 12 &&
              status.compatible_old_hosts == 5 && status.refresh_hosts == 7,
              "extended upgrade state and host counters round trip");
        Check(status.runtime.build_id == kBuildId && status.runtime.upgrading &&
              status.runtime.connected_hosts == 12 && status.runtime.compatible_old_hosts == 5 &&
              status.runtime.refresh_hosts == 7, "runtime snapshot receives extended state");
        Check(client.Execute(CoreControlCommand::kSetPaused, true) &&
              client.Query().runtime.phase == RuntimePhase::kPaused, "pause control");
        Check(client.Execute(CoreControlCommand::kDisableLearningEntry, false, 0x100000002ull) &&
              entry.load() == 0x100000002ull, "64-bit entry id preserved");
        for (const auto command : {CoreControlCommand::kPrepareUpgrade,
                                  CoreControlCommand::kReleaseUpgrade,
                                  CoreControlCommand::kExitForUpgrade}) {
            Check(client.Execute(command, false, 0xfedcba9876543210ull) &&
                  entry.load() == 0xfedcba9876543210ull &&
                  last_command.load() == static_cast<unsigned>(command), "64-bit upgrade token preserved");
        }
        legacy_wire = true;
        auto old_status = client.Query();
        Check(old_status.online && old_status.runtime.hotword_count == 23 &&
              old_status.runtime.last_error == L"legacy-v1-status" && !old_status.extended &&
              !old_status.supports_upgrade && old_status.build_id == 0 && old_status.connected_hosts == 0 &&
              legacy_extended_queries == 0, "old v1 response remains online without an extension probe");
        legacy_wire = false; advertise_then_reject = true;
        old_status = client.Query();
        Check(old_status.online && !old_status.extended && old_status.runtime.hotword_count == 23 &&
              legacy_extended_queries == 1, "rejected optional status falls back to valid basic response");
        advertise_then_reject = false;
        const auto count = dispatched.load();
        Check(!client.Execute(static_cast<CoreControlCommand>(999)), "unknown command rejected");
        Check(dispatched.load() == count, "rejected command not dispatched");
        accept.store(false);
        Check(!client.Execute(CoreControlCommand::kExit) && dispatched.load() == count,
              "full worker queue rejection reaches settings");
        accept.store(true);
        PostMessageW(fake, WM_APP + 1, 0, 0);
        Check(WaitForSingleObject(blocking, 2000) == WAIT_OBJECT_0, "blocked server started");
        const ULONGLONG start = GetTickCount64();
        Check(!client.Query().online && GetTickCount64() - start < 600,
              "unresponsive core bounded by settings timeout");
        Sleep(850);
        Check(client.Query().online, "client recovers after core resumes");
        PostMessageW(fake, WM_CLOSE, 0, 0);
        server.join();
        Check(!client.Query().online, "core disappearance reports offline");
    }
    CloseHandle(ready); CloseHandle(blocking);
    std::puts("PASS isolated core/settings status, upgrade extension/token64, legacy v1, rejection, timeout, disappearance");
    return 0;
}
