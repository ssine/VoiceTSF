#pragma once
#include <windows.h>
#include <sddl.h>
#include <exception>
#include <string>
#include <vector>
namespace voice_tsf_poc {
// Generic write also requests FILE_CREATE_PIPE_INSTANCE. Sandboxed clients
// need data/attribute access only, never permission to create server instances.
inline constexpr DWORD kHostPipeAccess = GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES;
inline constexpr DWORD kHostEventPipeAccess = FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE;
// The core only needs to identify a host, never act with the host's privileges.
inline constexpr DWORD kHostPipeFlags = FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION;
inline std::wstring TokenSid(HANDLE token, TOKEN_INFORMATION_CLASS kind) {
    DWORD bytes = 0;
    GetTokenInformation(token, kind, nullptr, 0, &bytes);
    if (!bytes) return {};
    std::vector<BYTE> data(bytes);
    if (!GetTokenInformation(token, kind, data.data(), bytes, &bytes)) return {};
    PSID sid = kind == TokenUser ? reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid
        : reinterpret_cast<TOKEN_APPCONTAINER_INFORMATION*>(data.data())->TokenAppContainer;
    LPWSTR text = nullptr;
    if (!sid || !ConvertSidToStringSidW(sid, &text)) return {};
    std::wstring result(text); LocalFree(text); return result;
}
inline std::wstring CurrentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    auto sid = TokenSid(token, TokenUser); CloseHandle(token); return sid;
}
// Call only after reading the first hello/header. Windows authenticates the
// effective identity of that message, including Sandboxie's thread token;
// Sandboxie's primary process token can legitimately be Anonymous Logon.
inline bool AuthenticateHostPipePeer(HANDLE pipe, DWORD pid, DWORD tid, std::wstring* app_sid = nullptr) {
    if (app_sid) app_sid->clear();
    ULONG peer_pid = 0, pipe_session = 0;
    DWORD peer_session = 0, own_session = 0;
    if (!pid || !tid || !GetNamedPipeClientProcessId(pipe, &peer_pid) || peer_pid != pid ||
        !GetNamedPipeClientSessionId(pipe, &pipe_session) || !ProcessIdToSessionId(pid, &peer_session) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &own_session) ||
        peer_session != own_session || pipe_session != own_session) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), token = nullptr;
    if (!process) return false;
    // Retain the actual process package for the narrowly scoped cancel ACL.
    bool valid = OpenProcessToken(process, TOKEN_QUERY, &token) != FALSE;
    std::wstring package;
    if (valid) {
        if (app_sid) package = TokenSid(token, TokenAppContainerSid);
        CloseHandle(token);
    }
    if (valid) {
        HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
        valid = thread && GetProcessIdOfThread(thread) == pid;
        if (thread) CloseHandle(thread);
    }
    // No allocations or callbacks while impersonating. Revert immediately
    // after acquiring a query-only token; even failure must revert first.
    const auto own = CurrentUserSid();
    token = nullptr;
    if (valid && !own.empty() && ImpersonateNamedPipeClient(pipe)) {
        valid = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token) != FALSE;
        // Continuing under an unknown identity is unsafe if Windows cannot revert.
        if (!RevertToSelf()) std::terminate();
        if (valid) {
            valid = TokenSid(token, TokenUser) == own;
            CloseHandle(token);
        }
    } else valid = false;
    CloseHandle(process);
    if (valid && app_sid) *app_sid = std::move(package);
    return valid;
}
class HostIpcSecurity final {
  public:
    // Empty package for a cancel event means a desktop peer. Pipes accept
    // AppContainers, then authenticate OS-reported peer PID, user and session.
    explicit HostIpcSecurity(bool pipe, const std::wstring& package = {}) {
        const auto user = CurrentUserSid();
        if (user.empty()) return;
        std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;" + user + L")";
        if (pipe) sddl += L"(A;;0x12019b;;;AC)";
        else if (!package.empty()) sddl += L"(A;;0x100002;;;" + package + L")";
        sddl += L"S:(ML;;NW;;;LW)";
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                &descriptor_, nullptr)) attributes_ = {sizeof(attributes_), descriptor_, FALSE};
    }
    ~HostIpcSecurity() { if (descriptor_) LocalFree(descriptor_); }
    bool valid() const { return descriptor_ != nullptr; }
    SECURITY_ATTRIBUTES* get() { return valid() ? &attributes_ : nullptr; }
    HostIpcSecurity(const HostIpcSecurity&) = delete;
    HostIpcSecurity& operator=(const HostIpcSecurity&) = delete;
  private:
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
    SECURITY_ATTRIBUTES attributes_{};
};
}
