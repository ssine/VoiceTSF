#include "ipc/command_pipe_server.h"
#include "ipc/pipe_io.h"
#include "ipc/ipc_security.h"
#include "ipc/host_window.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace voice_tsf_poc {

struct CommandPipeServer::Client {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD process_id = 0;
    DWORD thread_id = 0;
    std::wstring app_sid;
    std::uint64_t instance_id = 0, sequence = 0, event_revision = 0;
    std::uint64_t context_token = 0, generation = 0;
    HANDLE cancel_event = nullptr;
    HWND target_window = nullptr;
    std::atomic<bool> alive{true};
    std::mutex io_mutex;
    // Wire state is protected by io_mutex. A late optional-query response must
    // be drained before any edit command can use this connection.
    Command probe_command = Command::kQueryCapabilities;
    bool probe_pending = false;
    std::uint64_t probe_started_ms = 0;
    // Snapshot state is protected by clients_mutex_. No I/O under that lock.
    HostInfo host;
    bool probe_complete = false;

    ~Client() {
        if (cancel_event) CloseHandle(cancel_event);
        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
        }
    }
};

struct CommandPipeServer::EventReader {
    std::thread thread;
    std::atomic<bool> done{false};
};
CommandPipeServer::HostInfo CommandPipeServer::CurrentHost() const {
    std::lock_guard<std::mutex> lock(clients_mutex_);
    return active_client_ ? active_client_->host : HostInfo{};
}

CommandPipeServer::CommandPipeServer() = default;

void CommandPipeServer::SetEventCallback(EventCallback callback) {
    std::lock_guard<std::mutex> lock(callback_mutex_);
    event_callback_ = std::move(callback);
}

void CommandPipeServer::RequestCancel(std::uint64_t sequence) {
    std::lock_guard<std::mutex> lock(clients_mutex_);
    cancelled_sequence_ = sequence;
    for (const auto &client : clients_) {
        if (client->sequence == sequence && client->cancel_event) SetEvent(client->cancel_event);
    }
}

CommandPipeServer::~CommandPipeServer() {
    Stop();
}

#ifdef VOICE_TSF_ISOLATED_TEST
bool CommandPipeServer::ProbeForTest(std::uint64_t instance_id) {
    std::shared_ptr<Client> client;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        for (auto it = clients_.rbegin(); it != clients_.rend(); ++it) {
            if ((*it)->alive.load() && (!instance_id || (*it)->instance_id == instance_id)) {
                client = *it; break;
            }
        }
        if (!client) return false;
    }
    HRESULT result = E_FAIL;
    return Send(client, Command::kPing, 0, client->process_id, L"", &result) && result == S_OK;
}
#endif

bool CommandPipeServer::Start() {
    if (accept_thread_.joinable()) {
        return true;
    }
    stop_.store(false);
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event_) return false;
    try {
        event_readers_.reserve(128);
        accept_thread_ = std::thread(&CommandPipeServer::AcceptLoop, this);
        event_accept_thread_ = std::thread(&CommandPipeServer::AcceptEventsLoop, this);
        probe_thread_ = std::thread(&CommandPipeServer::ProbeLoop, this);
    } catch (...) {
        Stop();
        return false;
    }
    return true;
}

void CommandPipeServer::Stop() {
    stop_.store(true);
    if (stop_event_) SetEvent(stop_event_);
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    if (event_accept_thread_.joinable()) event_accept_thread_.join();
    if (probe_thread_.joinable()) probe_thread_.join();
    for (auto &reader : event_readers_) if (reader->thread.joinable()) reader->thread.join();
    event_readers_.clear();

    std::vector<std::shared_ptr<Client>> clients;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        clients.swap(clients_);
        active_client_.reset();
        session_client_.reset();
        requested_sequence_ = cancelled_sequence_ = cancelled_applied_sequence_ = 0;
    }
    for (const auto &client : clients) {
        std::lock_guard<std::mutex> io_lock(client->io_mutex);
        client->alive.store(false);
        if (client->pipe != INVALID_HANDLE_VALUE) {
            DisconnectNamedPipe(client->pipe);
            CloseHandle(client->pipe);
            client->pipe = INVALID_HANDLE_VALUE;
        }
    }
    if (stop_event_) CloseHandle(stop_event_);
    stop_event_ = nullptr;
}

void CommandPipeServer::AcceptLoop() {
    HostIpcSecurity security(true);
    if (!security.valid()) return;
    while (!stop_.load()) {
        DWORD pipe_mode = PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT;
#ifdef PIPE_REJECT_REMOTE_CLIENTS
        pipe_mode |= PIPE_REJECT_REMOTE_CLIENTS;
#endif
        HANDLE pipe = CreateNamedPipeW(kCommandPipeName,
                                       PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                       pipe_mode,
                                       PIPE_UNLIMITED_INSTANCES,
                                       65536,
                                       65536,
                                       500,
                                       security.get());
        if (pipe == INVALID_HANDLE_VALUE) {
            WaitForSingleObject(stop_event_, 250);
            continue;
        }

        const bool connected = PipeConnect(pipe, stop_event_);
        if (!connected || stop_.load()) {
            CloseHandle(pipe);
            continue;
        }

        PipeHello hello = {};
        DWORD bytes_read = 0;
        if (!PipeTransfer(pipe, stop_event_, false, &hello, sizeof(hello), &bytes_read, 2000) ||
            bytes_read != sizeof(hello) || hello.magic != kPipeHelloMagic ||
            hello.version != kProtocolVersion || hello.process_id == 0 || hello.thread_id == 0 ||
            hello.instance_id == 0) {
            CloseHandle(pipe);
            continue;
        }
        std::wstring app_sid;
        if (!AuthenticateHostPipePeer(pipe, hello.process_id, hello.thread_id, &app_sid)) {
            CloseHandle(pipe);
            continue;
        }

        auto client = std::make_shared<Client>();
        client->pipe = pipe;
        client->app_sid = std::move(app_sid);
        client->process_id = hello.process_id;
        client->thread_id = hello.thread_id;
        client->instance_id = hello.instance_id;
        client->host.process_id = hello.process_id;
        client->host.thread_id = hello.thread_id;
        client->host.instance_id = hello.instance_id;
        std::lock_guard<std::mutex> lock(clients_mutex_);
        clients_.erase(std::remove_if(clients_.begin(), clients_.end(), [](const auto &old) {
            if (!old->alive.load()) return true;
            DWORD available = 0;
            if (!PeekNamedPipe(old->pipe, nullptr, 0, nullptr, &available, nullptr)) {
                old->alive.store(false); return true;
            }
            return false;
        }), clients_.end());
        if (clients_.size() >= 512) continue;
        clients_.push_back(std::move(client));
    }
}

void CommandPipeServer::ProbeLoop() {
    std::size_t cursor = 0;
    while (!stop_.load()) {
        std::vector<std::shared_ptr<Client>> clients;
        { std::lock_guard<std::mutex> lock(clients_mutex_); clients = clients_; }
        // Only a small round-robin batch can issue a bounded write. Peeking at
        // an unresponsive peer never waits for its UI or blocks new handshakes.
        if (!clients.empty()) {
            const auto count = std::min<std::size_t>(8, clients.size());
            for (std::size_t n = 0; n < count && !stop_.load(); ++n) {
                ProbeClient(clients[cursor++ % clients.size()]);
            }
        }
        WaitForSingleObject(stop_event_, 20);
    }
}

void CommandPipeServer::ProbeClient(const std::shared_ptr<Client> &client) {
    std::unique_lock<std::mutex> io_lock(client->io_mutex, std::try_to_lock);
    if (!io_lock || !client->alive.load()) return;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        if (client->probe_complete || active_client_ == client || session_client_ == client) return;
    }
    if (!client->probe_pending) {
        CommandHeader header{kProtocolVersion, static_cast<std::uint32_t>(client->probe_command),
                             0, client->process_id, 0, 0};
        DWORD written = 0;
        if (!PipeTransfer(client->pipe, stop_event_, true, &header, sizeof(header), &written, 25) ||
            written != sizeof(header)) {
            // A partially written message has unknown framing and cannot carry
            // edits. A query rejection below does not take this transport path.
            client->alive.store(false);
            return;
        }
        client->probe_pending = true;
        client->probe_started_ms = GetTickCount64();
    }
    DWORD available = 0, message_bytes = 0;
    if (!PeekNamedPipe(client->pipe, nullptr, 0, nullptr, &available, &message_bytes)) {
        client->alive.store(false);
        return;
    }
    if (!available) {
        if (GetTickCount64() - client->probe_started_ms >= 2000) {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            client->host.last_probe_result = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        // Keep the outstanding response on this stream. Cancelling a read or
        // starting Begin here could misinterpret the late response as an ACK.
        return;
    }
    PipeResponse response{};
    DWORD read = 0;
    if (message_bytes != sizeof(response) ||
        !PipeTransfer(client->pipe, stop_event_, false, &response, sizeof(response), &read, 25) ||
        read != sizeof(response) || response.magic != kPipeResponseMagic ||
        response.version != kProtocolVersion) {
        client->alive.store(false);
        return;
    }
    client->probe_pending = false;
    const HRESULT result = static_cast<HRESULT>(response.result);
    const bool legacy_refusal = result == S_FALSE || result == E_INVALIDARG ||
        result == E_ABORT || result == E_NOTIMPL || result == E_NOINTERFACE;
    std::lock_guard<std::mutex> lock(clients_mutex_);
    client->host.last_probe_result = result;
    if (client->probe_command == Command::kQueryCapabilities) {
        if (result == S_OK) {
            client->host.capabilities = response.reserved;
            client->host.capabilities_known = true;
            client->probe_command = Command::kQueryBuild;
            return;
        }
        if (legacy_refusal) {
            client->host.capabilities = kV2BaselineCapabilities;
            client->host.capabilities_known = true;
            client->host.legacy = true;
        }
        // Non-deterministic failures remain unknown and cannot receive Begin.
    } else if (result == S_OK) {
        client->host.build_id = response.reserved;
    }
    client->probe_complete = true;
}

void CommandPipeServer::AcceptEventsLoop() {
    HostIpcSecurity security(true);
    if (!security.valid()) return;
    while (!stop_.load()) {
        for (auto it = event_readers_.begin(); it != event_readers_.end();) {
            if ((*it)->done.load()) {
                (*it)->thread.join();
                it = event_readers_.erase(it);
            } else ++it;
        }
        HANDLE pipe = CreateNamedPipeW(kEventPipeName,
            PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES, 65536, 262144, 500, security.get());
        if (pipe == INVALID_HANDLE_VALUE) {
            WaitForSingleObject(stop_event_, 250);
            continue;
        }
        PipeHello hello = {};
        DWORD read = 0;
        if (!PipeConnect(pipe, stop_event_) ||
            !PipeTransfer(pipe, stop_event_, false, &hello, sizeof(hello), &read, 2000) ||
            read != sizeof(hello) || hello.magic != kPipeHelloMagic ||
            hello.version != kProtocolVersion || !hello.instance_id ||
            !AuthenticateHostPipePeer(pipe, hello.process_id, hello.thread_id) ||
            event_readers_.size() >= 128) {
            CloseHandle(pipe);
            continue;
        }
        auto reader = std::make_unique<EventReader>();
        auto *state = reader.get();
        try {
            state->thread = std::thread([this, pipe, hello, state] {
                ReadEvents(pipe, hello);
                CloseHandle(pipe);
                state->done.store(true);
            });
            event_readers_.push_back(std::move(reader));
        } catch (...) {
            CloseHandle(pipe);
        }
    }
}

void CommandPipeServer::ReadEvents(HANDLE pipe, PipeHello hello) {
    std::vector<std::byte> buffer(sizeof(ServiceEventHeader) + 4 * kMaxTextCodeUnits);
    while (!stop_.load()) {
        DWORD bytes = 0;
        if (!PipeTransfer(pipe, stop_event_, false, buffer.data(),
            static_cast<DWORD>(buffer.size()), &bytes, INFINITE) || bytes < sizeof(ServiceEventHeader)) break;
        ServiceEvent event;
        std::memcpy(static_cast<ServiceEventHeader *>(&event), buffer.data(), sizeof(ServiceEventHeader));
        if (event.version != kProtocolVersion || event.instance_id != hello.instance_id ||
            event.process_id != hello.process_id || event.thread_id != hello.thread_id ||
            event.before_units > kMaxTextCodeUnits || event.after_units > kMaxTextCodeUnits ||
            bytes != sizeof(ServiceEventHeader) + 2 * (event.before_units + event.after_units) ||
            event.kind < ServiceEventKind::kCaret || event.kind > ServiceEventKind::kUserCorrection) break;
        bool accepted = false;
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            for (const auto &client : clients_) {
                if (client->alive.load() && client->instance_id == hello.instance_id &&
                    client->process_id == hello.process_id && client->thread_id == hello.thread_id &&
                    client->sequence == event.sequence && event.revision > client->event_revision &&
                    (!client->generation || (client->generation == event.generation &&
                        client->context_token == event.context_token))) {
                    client->event_revision = event.revision;
                    client->context_token = event.context_token;
                    client->generation = event.generation;
                    accepted = true;
                    break;
                }
            }
        }
        if (!accepted) continue;
        const auto *strings = reinterpret_cast<const wchar_t *>(buffer.data() + sizeof(ServiceEventHeader));
        event.before.assign(strings, event.before_units);
        event.after.assign(strings + event.before_units, event.after_units);
        EventCallback callback;
        { std::lock_guard<std::mutex> lock(callback_mutex_); callback = event_callback_; }
        if (callback) { try { callback(event); } catch (...) {} }
    }
}

bool CommandPipeServer::Send(const std::shared_ptr<Client> &client,
                             Command command,
                             std::uint64_t sequence,
                             std::uint32_t target_process_id,
                             const std::wstring &text,
                             HRESULT *result, HWND expected_window) {
    if (client == nullptr || !client->alive.load() || text.size() > kMaxTextCodeUnits) {
        return false;
    }

    const std::size_t text_bytes = text.size() * sizeof(wchar_t);
    std::vector<std::byte> payload(sizeof(CommandHeader) + text_bytes);
    const CommandHeader header = {
        kProtocolVersion,
        static_cast<std::uint32_t>(command),
        static_cast<std::uint32_t>(text.size()),
        target_process_id,
        sequence,
        reinterpret_cast<std::uint64_t>(expected_window),
    };
    std::memcpy(payload.data(), &header, sizeof(header));
    if (!text.empty()) {
        std::memcpy(payload.data() + sizeof(header), text.data(), text_bytes);
    }

    std::lock_guard<std::mutex> io_lock(client->io_mutex);
    if (client->probe_pending) return false;
    DWORD written = 0;
    if (!client->alive.load() ||
        !PipeTransfer(client->pipe, stop_event_, true, payload.data(),
                      static_cast<DWORD>(payload.size()), &written, 2000) ||
        written != payload.size()) {
        client->alive.store(false);
        return false;
    }

    PipeResponse response = {};
    DWORD bytes_read = 0;
    if (!PipeTransfer(client->pipe, stop_event_, false, &response, sizeof(response), &bytes_read,
        command == Command::kPing ? 2000 : 6000) ||
        bytes_read != sizeof(response) || response.magic != kPipeResponseMagic ||
        response.version != kProtocolVersion) {
        client->alive.store(false);
        return false;
    }
    if (result != nullptr) {
        *result = static_cast<HRESULT>(response.result);
    }
    if(command==Command::kBegin && response.result==S_OK && response.reserved) {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        if(client->host.capabilities & kCapabilityTextHistory) client->context_token=response.reserved;
    }
    return true;
}

std::string CommandPipeServer::CurrentContext() const {
    std::lock_guard<std::mutex> lock(clients_mutex_);
    const auto c=session_client_;
    if(!c || !c->context_token) return {};
    return std::to_string(c->instance_id)+":"+std::to_string(c->context_token);
}

bool CommandPipeServer::Begin(std::uint64_t sequence, DWORD expected_pid, DWORD expected_tid, HWND expected_window) {
    const HWND originating_window = expected_window ? expected_window : GetForegroundWindow();
    DWORD process_id = 0;
    const DWORD thread_id = GetWindowThreadProcessId(GetForegroundWindow(), &process_id);
    if (process_id == 0 || thread_id == 0) {
        return false;
    }
    if (GetForegroundWindow() != originating_window || (expected_pid && expected_pid != process_id) ||
        (expected_tid && expected_tid != thread_id)) return false;

    std::vector<std::shared_ptr<Client>> candidates;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        requested_sequence_ = sequence;
        active_client_.reset();
        session_client_.reset();
        for (const auto &client : clients_) {
            if (client->alive.load() && WindowHostsProcess(originating_window, client->process_id) &&
                client->probe_complete && client->host.capabilities_known &&
                HasRequiredHostCapabilities(client->host.capabilities)) {
                candidates.push_back(client);
            }
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(), [thread_id](const auto &left, const auto &right) {
        return left->thread_id == thread_id && right->thread_id != thread_id;
    });

    for (const auto &client : candidates) {
        if (GetForegroundWindow() != originating_window) return false;
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            if (client->cancel_event) CloseHandle(client->cancel_event);
            HostIpcSecurity cancel_security(false, client->app_sid);
            client->cancel_event = cancel_security.valid() ? CreateEventW(cancel_security.get(), TRUE, cancelled_sequence_ == sequence,
                SessionCancelEventName(client->instance_id, sequence).c_str()) : nullptr;
            client->sequence = sequence;
            client->target_window = originating_window;
            client->context_token = client->generation = 0;
            session_client_ = client;
            if (!client->cancel_event) continue;
        }
        HRESULT result = E_FAIL;
        if (Send(client, Command::kBegin, sequence, client->process_id, L"", &result, originating_window) && result == S_OK) {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            active_client_ = client;
            session_client_ = client;
            return true;
        }
    }
    RemoveDeadClients();
    return false;
}

bool CommandPipeServer::BeginContinuation(std::uint64_t sequence) {
    std::shared_ptr<Client> client;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        client = session_client_;
        if (client && (!client->probe_complete || !client->host.capabilities_known ||
            !HasRequiredHostCapabilities(client->host.capabilities))) return false;
    }
    if (client == nullptr || !client->alive.load()) {
        return false;
    }

    if (!WindowHostsProcess(client->target_window, client->process_id) || !client->target_window ||
        GetForegroundWindow() != client->target_window) {
        EndSession();
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        if (client->cancel_event) CloseHandle(client->cancel_event);
        HostIpcSecurity cancel_security(false, client->app_sid);
        client->cancel_event = cancel_security.valid() ? CreateEventW(cancel_security.get(), TRUE, cancelled_sequence_ == sequence,
            SessionCancelEventName(client->instance_id, sequence).c_str()) : nullptr;
        client->sequence = sequence;
        client->context_token = client->generation = 0;
        if (!client->cancel_event) return false;
    }

    HRESULT result = E_FAIL;
    const bool accepted = Send(client,
                               Command::kBegin,
                               sequence,
                               client->process_id,
                               L"",
                               &result, client->target_window) &&
                          result == S_OK;
    std::lock_guard<std::mutex> lock(clients_mutex_);
    if (accepted) {
        active_client_ = client;
    } else {
        active_client_.reset();
        session_client_.reset();
    }
    return accepted;
}

bool CommandPipeServer::SendActive(Command command,
                                   std::uint64_t sequence,
                                   const std::wstring &text,
                                   bool clear_after) {
    std::shared_ptr<Client> client;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        client = active_client_;
    }
    if (client == nullptr) {
        return false;
    }

    HRESULT result = E_FAIL;
    const bool sent = Send(client, command, sequence, client->process_id, text, &result, client->target_window);
    const bool accepted = sent && result == S_OK;
    if (clear_after || !accepted) {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        if (active_client_ == client) {
            active_client_.reset();
        }
        // Retain a connected failed session so Cancel can obtain a real rollback
        // acknowledgement. A transport failure remains an unknown outcome.
    }
    if (!sent) {
        RemoveDeadClients();
    }
    return accepted;
}

bool CommandPipeServer::Update(std::uint64_t sequence, const std::wstring &text) {
    return SendActive(Command::kUpdate, sequence, text, false);
}

bool CommandPipeServer::Commit(std::uint64_t sequence, const std::wstring &text) {
    return SendActive(Command::kCommit, sequence, text, true);
}

bool CommandPipeServer::Cancel(std::uint64_t sequence) {
    RequestCancel(sequence);
    std::shared_ptr<Client> client;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        if (active_client_ == nullptr && session_client_ == nullptr) {
            return cancelled_applied_sequence_ == sequence;
        }
        client = active_client_ ? active_client_ : session_client_;
        active_client_.reset();
        session_client_.reset();
    }

    HRESULT result = E_FAIL;
    const bool sent = Send(client, Command::kCancel, sequence, client->process_id, L"", &result);
    if (!sent) {
        RemoveDeadClients();
    }
    const bool applied = sent && result == S_OK;
    if (applied) { std::lock_guard<std::mutex> lock(clients_mutex_); cancelled_applied_sequence_ = sequence; }
    return applied;
}

void CommandPipeServer::EndSession() {
    std::lock_guard<std::mutex> lock(clients_mutex_);
    active_client_.reset();
    session_client_.reset();
}

void CommandPipeServer::RemoveDeadClients() {
    std::lock_guard<std::mutex> lock(clients_mutex_);
    if (active_client_ != nullptr && !active_client_->alive.load()) {
        active_client_.reset();
    }
    if (session_client_ != nullptr && !session_client_->alive.load()) {
        session_client_.reset();
    }
    clients_.erase(std::remove_if(clients_.begin(),
                                  clients_.end(),
                                  [](const auto &client) { return !client->alive.load(); }),
                   clients_.end());
}

std::size_t CommandPipeServer::ConnectedClients() const {
    std::lock_guard<std::mutex> lock(clients_mutex_);
    return static_cast<std::size_t>(std::count_if(clients_.begin(),
                                                  clients_.end(),
                                                  [](const auto &client) {
                                                      return client->alive.load();
                                                  }));
}

std::vector<CommandPipeServer::HostInfo> CommandPipeServer::HostsSnapshot() const {
    std::lock_guard<std::mutex> lock(clients_mutex_);
    std::vector<HostInfo> hosts;
    hosts.reserve(clients_.size());
    for (const auto &client : clients_) {
        auto host = client->host;
        host.connected = client->alive.load();
        host.safe_to_begin = host.connected && client->probe_complete &&
            host.capabilities_known && HasRequiredHostCapabilities(host.capabilities);
        host.current = host.safe_to_begin && !host.legacy && host.build_id == kBuildId;
        host.needs_refresh = !host.current;
        hosts.push_back(host);
    }
    return hosts;
}

} // namespace voice_tsf_poc
