#pragma once

#include "ipc/protocol.h"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace voice_tsf_poc {

class CommandPipeServer final {
  public:
    CommandPipeServer();
    ~CommandPipeServer();

    CommandPipeServer(const CommandPipeServer &) = delete;
    CommandPipeServer &operator=(const CommandPipeServer &) = delete;

    bool Start();
    void Stop();

    bool Begin(std::uint64_t sequence, DWORD expected_pid = 0, DWORD expected_tid = 0,
               HWND expected_window = nullptr);
    bool BeginContinuation(std::uint64_t sequence);
    bool Update(std::uint64_t sequence, const std::wstring &text);
    bool Commit(std::uint64_t sequence, const std::wstring &text);
    bool Cancel(std::uint64_t sequence);
    // Nonblocking cancellation gate, safe while Begin/Commit waits on TSF.
    void RequestCancel(std::uint64_t sequence);
    using EventCallback = std::function<void(const ServiceEvent &)>;
    void SetEventCallback(EventCallback callback);
    void EndSession();
    std::string CurrentContext() const;
    std::size_t ConnectedClients() const;
    struct HostInfo {
        DWORD process_id = 0, thread_id = 0;
        std::uint64_t instance_id = 0;
        std::uint32_t build_id = 0, capabilities = 0;
        bool connected = false, capabilities_known = false;
        bool current = false, legacy = false, needs_refresh = true, safe_to_begin = false;
        HRESULT last_probe_result = E_PENDING;
    };
    std::vector<HostInfo> HostsSnapshot() const;
    HostInfo CurrentHost() const;
#ifdef VOICE_TSF_ISOLATED_TEST
    bool ProbeForTest(std::uint64_t instance_id = 0);
#endif

  private:
    struct Client;

    void AcceptLoop();
    void AcceptEventsLoop();
    void ProbeLoop();
    void ProbeClient(const std::shared_ptr<Client> &client);
    void ReadEvents(HANDLE pipe, PipeHello hello);
    bool Send(const std::shared_ptr<Client> &client,
              Command command,
              std::uint64_t sequence,
              std::uint32_t target_process_id,
              const std::wstring &text,
              HRESULT *result, HWND expected_window = nullptr);
    bool SendActive(Command command,
                    std::uint64_t sequence,
                    const std::wstring &text,
                    bool clear_after);
    void RemoveDeadClients();

    std::atomic<bool> stop_{false};
    HANDLE stop_event_ = nullptr;
    std::thread accept_thread_;
    std::thread event_accept_thread_;
    std::thread probe_thread_;
    struct EventReader;
    std::vector<std::unique_ptr<EventReader>> event_readers_;
    std::mutex callback_mutex_;
    EventCallback event_callback_;
    mutable std::mutex clients_mutex_;
    std::vector<std::shared_ptr<Client>> clients_;
    std::shared_ptr<Client> active_client_;
    std::shared_ptr<Client> session_client_;
    std::uint64_t requested_sequence_ = 0;
    std::uint64_t cancelled_sequence_ = 0;
    std::uint64_t cancelled_applied_sequence_ = 0;
};

} // namespace voice_tsf_poc
