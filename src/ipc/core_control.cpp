#include "ipc/core_control.h"

#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <iterator>

namespace voice_tsf_poc {
namespace {
constexpr ULONG_PTR kRequestTag = 0x56544351;
constexpr ULONG_PTR kResponseTag = 0x56544352;
constexpr ULONG_PTR kExtendedTag = 0x56544353;
constexpr std::uint32_t kExtendedAvailable = 0x80000000u;
constexpr std::uint32_t kVersion = 1;
constexpr UINT kTimeoutMs = 300;
constexpr wchar_t kReplyWindowClass[] = L"VoiceTsf.SettingsReply.v1";

struct Request {
    std::uint32_t version = kVersion;
    std::uint32_t command = 0;
    std::uint64_t sequence = 0;
    std::uint64_t entry_id = 0;
    std::uint32_t value = 0;
    std::uint32_t reserved = 0;
};
struct Response {
    std::uint32_t version = kVersion;
    std::uint32_t accepted = 0;
    std::uint64_t sequence = 0;
    std::uint32_t phase = 0;
    std::uint32_t process_id = 0;
    std::uint32_t locked = 0;
    std::uint32_t learning_enabled = 0;
    std::uint64_t hotword_count = 0;
    wchar_t last_error[256] = {};
};
struct ExtendedResponse {
    Response base;
    std::uint32_t build_id = 0, supervisor_pid = 0, flags = 0;
    std::uint32_t connected_hosts = 0, compatible_old_hosts = 0, refresh_hosts = 0;
};
static_assert(sizeof(Request) == 32, "Stable cross-process control request");
static_assert(sizeof(Response) <= 1024, "Bound control responses");

bool IsCommand(std::uint32_t value) {
    return value >= static_cast<std::uint32_t>(CoreControlCommand::kQuery) &&
           value <= static_cast<std::uint32_t>(CoreControlCommand::kExitForUpgrade);
}
} // namespace

LRESULT HandleCoreControlRequest(WPARAM wparam, LPARAM lparam,
                                 const CoreControlCallbacks &callbacks) {
    const auto *copy = reinterpret_cast<const COPYDATASTRUCT *>(lparam);
    const HWND reply_window = reinterpret_cast<HWND>(wparam);
    if (copy == nullptr || copy->dwData != kRequestTag || copy->cbData != sizeof(Request) ||
        copy->lpData == nullptr || !IsWindow(reply_window)) { return FALSE; }
    Request request;
    std::memcpy(&request, copy->lpData, sizeof(request));
    if (request.version != kVersion || !IsCommand(request.command) || request.value > 1 ||
        request.reserved != 0 || request.sequence == 0) { return FALSE; }
    // Requiring our reply class prevents accidental delivery to arbitrary UI.
    wchar_t reply_class[64] = {};
    GetClassNameW(reply_window, reply_class, static_cast<int>(std::size(reply_class)));
    if (std::wstring(reply_class) != kReplyWindowClass) { return FALSE; }
    bool accepted = false;
    if (request.command == static_cast<std::uint32_t>(CoreControlCommand::kQuery) ||
        request.command == static_cast<std::uint32_t>(CoreControlCommand::kQueryExtended)) {
        accepted = static_cast<bool>(callbacks.get_status);
    } else if (callbacks.dispatch) {
        accepted = callbacks.dispatch(static_cast<CoreControlCommand>(request.command),
                                       request.value != 0, request.entry_id);
    }
    CoreControlStatus status;
    if (callbacks.get_status) { status = callbacks.get_status(); }
    Response response;
    response.accepted = accepted ? 1u | kExtendedAvailable : 0u;
    response.sequence = request.sequence;
    response.phase = static_cast<std::uint32_t>(status.runtime.phase);
    response.process_id = status.runtime.process_id;
    response.locked = status.runtime.locked ? 1 : 0;
    response.learning_enabled = status.learning_enabled ? 1 : 0;
    response.hotword_count = status.runtime.hotword_count;
    const auto length = std::min(status.runtime.last_error.size(), std::size(response.last_error) - 1);
    std::copy_n(status.runtime.last_error.data(), length, response.last_error);
    ExtendedResponse extended;extended.base = response;
    extended.build_id=status.build_id;extended.supervisor_pid=status.supervisor_pid;
    extended.flags=(status.supports_upgrade?1u:0u)|(status.initialized?2u:0u)|(status.session_open?4u:0u)|(status.upgrading?8u:0u);
    extended.connected_hosts=status.connected_hosts;extended.compatible_old_hosts=status.compatible_old_hosts;extended.refresh_hosts=status.refresh_hosts;
    const bool use_extended=request.command==static_cast<std::uint32_t>(CoreControlCommand::kQueryExtended);
    COPYDATASTRUCT output = use_extended ? COPYDATASTRUCT{kExtendedTag,sizeof(extended),&extended} : COPYDATASTRUCT{kResponseTag,sizeof(response),&response};
    DWORD_PTR result = 0;
    // The sender is pumping sent messages during SendMessageTimeout (SMTO_BLOCK
    // is deliberately absent), so the bounded reply cannot require a second loop.
    const HWND core_window = FindWindowW(kCoreControlWindowClass, nullptr);
    SendMessageTimeoutW(reply_window, WM_COPYDATA, reinterpret_cast<WPARAM>(core_window),
                         reinterpret_cast<LPARAM>(&output), SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT,
                         kTimeoutMs, &result);
    return accepted ? TRUE : FALSE;
}

CoreControlClient::~CoreControlClient() {
    if (window_ != nullptr) { DestroyWindow(window_); }
}

bool CoreControlClient::Initialize(HINSTANCE instance) {
    if (window_ != nullptr) { return true; }
    WNDCLASSW window_class = {};
    window_class.lpfnWndProc = WindowProc;
    window_class.hInstance = instance;
    window_class.lpszClassName = kReplyWindowClass;
    if (RegisterClassW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) { return false; }
    window_ = CreateWindowExW(0, kReplyWindowClass, L"", 0, 0, 0, 0, 0,
                              HWND_MESSAGE, nullptr, instance, this);
    return window_ != nullptr;
}

bool CoreControlClient::Send(CoreControlCommand command, bool value, std::uint64_t entry_id) {
    replied_ = false; accepted_ = false; extended_available_ = false; status_ = {};
    expected_core_ = FindWindowW(kCoreControlWindowClass, nullptr);
    if (window_ == nullptr || expected_core_ == nullptr) { return false; }
    Request request;
    request.command = static_cast<std::uint32_t>(command);
    request.sequence = ++sequence_; request.entry_id = entry_id; request.value = value ? 1 : 0;
    COPYDATASTRUCT copy = {kRequestTag, sizeof(request), &request};
    DWORD_PTR response = 0;
    const bool sent = SendMessageTimeoutW(expected_core_, WM_COPYDATA,
        reinterpret_cast<WPARAM>(window_), reinterpret_cast<LPARAM>(&copy),
        SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, kTimeoutMs, &response) != 0;
    return sent && replied_ && accepted_;
}

CoreControlStatus CoreControlClient::Query() {
    if (!Send(CoreControlCommand::kQuery, false, 0)) return {};
    const auto basic=status_;
    if (extended_available_ && !Send(CoreControlCommand::kQueryExtended,false,0)) return basic;
    return status_;
}

bool CoreControlClient::Execute(CoreControlCommand command, bool value,
                                std::uint64_t entry_id, std::wstring *error) {
    const bool accepted = command != CoreControlCommand::kQuery && command != CoreControlCommand::kQueryExtended && Send(command, value, entry_id);
    if (error != nullptr) {
        *error = accepted ? L"" : L"语音服务未响应或命令队列已满，请稍后重试。";
    }
    return accepted;
}

LRESULT CALLBACK CoreControlClient::WindowProc(HWND window, UINT message,
                                                WPARAM wparam, LPARAM lparam) {
    auto *self = reinterpret_cast<CoreControlClient *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<CREATESTRUCTW *>(lparam);
        self = static_cast<CoreControlClient *>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (message == WM_COPYDATA && self != nullptr &&
        reinterpret_cast<HWND>(wparam) == self->expected_core_) {
        const auto *copy = reinterpret_cast<const COPYDATASTRUCT *>(lparam);
        if (copy == nullptr || copy->lpData == nullptr) return FALSE;
        const bool extended=copy->dwData==kExtendedTag && copy->cbData==sizeof(ExtendedResponse);
        if (!extended && (copy->dwData!=kResponseTag || copy->cbData!=sizeof(Response))) return FALSE;
        Response response;
        std::memcpy(&response, copy->lpData, sizeof(response));
        if (response.version != kVersion || response.sequence != self->sequence_) { return FALSE; }
        DWORD core_process = 0;
        GetWindowThreadProcessId(self->expected_core_, &core_process);
        if (response.process_id != core_process || core_process == 0) { return FALSE; }
        response.last_error[std::size(response.last_error) - 1] = L'\0';
        self->status_.online = true;
        self->status_.runtime.process_id = response.process_id;
        self->status_.runtime.phase = static_cast<RuntimePhase>(response.phase);
        self->status_.runtime.locked = response.locked != 0;
        self->status_.runtime.hotword_count = static_cast<std::size_t>(response.hotword_count);
        self->status_.runtime.last_error = response.last_error;
        self->status_.learning_enabled = response.learning_enabled != 0;
        self->accepted_ = (response.accepted & 1u) != 0;
        self->extended_available_ = (response.accepted & kExtendedAvailable) != 0;
        if (extended) {
            ExtendedResponse extra;std::memcpy(&extra,copy->lpData,sizeof(extra));
            auto& status=self->status_;status.extended=true;status.build_id=extra.build_id;status.supervisor_pid=extra.supervisor_pid;
            status.supports_upgrade=(extra.flags&1u)!=0;status.initialized=(extra.flags&2u)!=0;
            status.session_open=(extra.flags&4u)!=0;status.upgrading=(extra.flags&8u)!=0;
            status.connected_hosts=extra.connected_hosts;status.compatible_old_hosts=extra.compatible_old_hosts;status.refresh_hosts=extra.refresh_hosts;
            status.runtime.build_id=status.build_id;status.runtime.upgrading=status.upgrading;
            status.runtime.connected_hosts=status.connected_hosts;status.runtime.compatible_old_hosts=status.compatible_old_hosts;status.runtime.refresh_hosts=status.refresh_hosts;
        }
        self->replied_ = true;
        return TRUE;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool LaunchSettings(const std::filesystem::path &base_directory, ManagementPage page) {
    const HWND existing = FindWindowW(kManagementWindowClass, nullptr);
    if (existing != nullptr && PostMessageW(existing, kMessageShowManagement, static_cast<WPARAM>(page), 0)) {
        return true;
    }
    const auto executable = base_directory / L"VoiceTsfSettings.exe";
    const std::wstring arguments = L"--page " + std::to_wstring(static_cast<unsigned>(page));
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", executable.c_str(),
        arguments.c_str(), base_directory.c_str(), SW_SHOWNORMAL)) > 32;
}
} // namespace voice_tsf_poc
