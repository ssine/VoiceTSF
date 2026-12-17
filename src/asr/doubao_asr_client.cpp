// SPDX-License-Identifier: GPL-3.0-only
// Based on MetasequoiaImeServer voice-input. Adapted for VoiceTSF by ssine, 2026-12-18.
// See THIRD_PARTY_NOTICES.md for provenance and changes.
#include "asr/doubao_asr_client.h"
#include "asr/asr_request.h"

#include "text_utils.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <random>
#include <sstream>
#include <utility>

namespace voice_tsf_poc {
namespace {

using namespace asr_protocol;

std::string HttpError(const char *operation, DWORD error) {
    return std::string(operation) + "（WinHTTP " + std::to_string(error) + "）。";
}

std::string MakeRequestId() {
    std::array<std::uint8_t, 16> bytes = {};
    std::random_device random;
    for (auto &byte : bytes) {
        byte = static_cast<std::uint8_t>(random());
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3f) | 0x80);

    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        if (index == 4 || index == 6 || index == 8 || index == 10) {
            output << '-';
        }
        output << std::setw(2) << static_cast<unsigned>(bytes[index]);
    }
    return output.str();
}


} // namespace

// WinHTTP is asynchronous at the API boundary. The worker waits for completion
// events; cancellation closes only asynchronous handles. API entry and close are
// serialized, and each callback context/buffer survives HANDLE_CLOSING.
struct DoubaoAsrClient::Transport {
    struct AsyncState : std::enable_shared_from_this<AsyncState> {
        HINTERNET handle = nullptr; // Protected by Transport::api_mutex.
        std::mutex mutex;
        std::condition_variable cv;
        std::shared_ptr<AsyncState> callback_lifetime;
        bool canceled = false;
        bool closed = false;
        bool request_sent = false;
        bool headers_available = false;
        bool write_complete = false;
        bool read_complete = false;
        DWORD error = NO_ERROR;
        DWORD received = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE received_type = WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE;
    };

    std::mutex api_mutex;
    HINTERNET session = nullptr;
    HINTERNET connection = nullptr;
    std::shared_ptr<AsyncState> request;
    std::shared_ptr<AsyncState> websocket;
    bool aborted = false;

    ~Transport() { Close(); }

    static void CALLBACK StatusCallback(HINTERNET, DWORD_PTR context, DWORD status,
                                         LPVOID information, DWORD information_size) noexcept {
        if (context == 0) {
            return; // Parent session/connection handles have no per-I/O state.
        }
        try {
            // The self-reference is released only in the final WinHTTP callback.
            // This local owner also protects the last callback's own return path.
            auto state = reinterpret_cast<AsyncState *>(context)->shared_from_this();
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                switch (status) {
                case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
                    state->request_sent = true;
                    break;
                case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
                    state->headers_available = true;
                    break;
                case WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE:
                    state->write_complete = true;
                    break;
                case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
                    if (information != nullptr && information_size >= sizeof(WINHTTP_WEB_SOCKET_STATUS)) {
                        const auto *result = static_cast<const WINHTTP_WEB_SOCKET_STATUS *>(information);
                        state->received = result->dwBytesTransferred;
                        state->received_type = result->eBufferType;
                        state->read_complete = true;
                    } else {
                        state->error = ERROR_INVALID_DATA;
                    }
                    break;
                case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
                    state->error = information != nullptr && information_size >= sizeof(WINHTTP_ASYNC_RESULT)
                                       ? static_cast<const WINHTTP_ASYNC_RESULT *>(information)->dwError
                                       : ERROR_INVALID_DATA;
                    if (state->error == NO_ERROR) {
                        state->error = ERROR_INVALID_DATA;
                    }
                    break;
                case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
                    state->closed = true;
                    state->callback_lifetime.reset();
                    break;
                default:
                    break;
                }
            }
            state->cv.notify_all();
        } catch (...) {
            // No C++ exception may unwind across the WinHTTP callback ABI.
        }
    }

    static void WaitClosed(const std::shared_ptr<AsyncState> &state) {
        if (state == nullptr) {
            return;
        }
        std::unique_lock<std::mutex> lock(state->mutex);
        state->cv.wait(lock, [&] { return state->closed; });
    }

    // api_mutex is held. No callback takes this mutex, including inline callbacks.
    static void CloseState(const std::shared_ptr<AsyncState> &state, bool canceled) {
        if (state != nullptr && state->handle != nullptr) {
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->canceled = canceled;
            }
            const auto handle = std::exchange(state->handle, nullptr);
            WinHttpCloseHandle(handle);
        }
    }

    void Abort() {
        std::lock_guard<std::mutex> lock(api_mutex);
        aborted = true;
        CloseState(websocket, true);
        CloseState(request, true);
    }

    void Close() {
        Abort();
        // Parent handles and callback contexts outlive every outstanding operation.
        WaitClosed(websocket);
        WaitClosed(request);
        std::lock_guard<std::mutex> lock(api_mutex);
        if (connection != nullptr) {
            WinHttpCloseHandle(std::exchange(connection, nullptr));
        }
        if (session != nullptr) {
            WinHttpCloseHandle(std::exchange(session, nullptr));
        }
    }

    DWORD Wait(const std::shared_ptr<AsyncState> &state, bool AsyncState::*completion) {
        std::unique_lock<std::mutex> lock(state->mutex);
        state->cv.wait(lock, [&] { return state.get()->*completion || state->error != NO_ERROR || state->closed; });
        const auto error = state->error;
        const bool canceled = state->canceled || state->closed;
        lock.unlock();
        if (error != NO_ERROR || canceled) {
            // A receive error must also finish any concurrent send before its
            // caller releases the send buffer (and vice versa).
            Abort();
            WaitClosed(state);
            return error != NO_ERROR ? error : ERROR_OPERATION_ABORTED;
        }
        return NO_ERROR;
    }

    DWORD Send(const std::vector<std::uint8_t> &packet) {
        std::shared_ptr<AsyncState> state;
        DWORD status = NO_ERROR;
        {
            std::lock_guard<std::mutex> lock(api_mutex);
            state = websocket;
            if (aborted || state == nullptr || state->handle == nullptr) {
                return ERROR_OPERATION_ABORTED;
            }
            {
                std::lock_guard<std::mutex> state_lock(state->mutex);
                state->write_complete = false;
            }
            status = WinHttpWebSocketSend(state->handle, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                                           const_cast<std::uint8_t *>(packet.data()),
                                           static_cast<DWORD>(packet.size()));
        }
        if (status != NO_ERROR && status != ERROR_IO_PENDING) {
            return status;
        }
        return Wait(state, &AsyncState::write_complete);
    }

    DWORD Receive(void *buffer, DWORD capacity, DWORD *received, WINHTTP_WEB_SOCKET_BUFFER_TYPE *type) {
        std::shared_ptr<AsyncState> state;
        DWORD status = NO_ERROR;
        {
            std::lock_guard<std::mutex> lock(api_mutex);
            state = websocket;
            if (aborted || state == nullptr || state->handle == nullptr) {
                return ERROR_OPERATION_ABORTED;
            }
            {
                std::lock_guard<std::mutex> state_lock(state->mutex);
                state->read_complete = false;
            }
            // In async mode these two output parameters MUST be null: completion
            // metadata arrives as WINHTTP_WEB_SOCKET_STATUS in the callback.
            status = WinHttpWebSocketReceive(state->handle, buffer, capacity, nullptr, nullptr);
        }
        if (status != NO_ERROR && status != ERROR_IO_PENDING) {
            return status;
        }
        status = Wait(state, &AsyncState::read_complete);
        if (status == NO_ERROR) {
            std::lock_guard<std::mutex> lock(state->mutex);
            *received = state->received;
            *type = state->received_type;
        }
        return status;
    }

    bool Connect(const VoiceConfig &config, std::string *error) {
        std::string endpoint = config.endpoint;
        if (endpoint.rfind("wss://", 0) != 0) {
            *error = "语音识别 endpoint 必须使用 wss://。";
            return false;
        }
        endpoint.replace(0, 6, "https://");
        const auto url = Utf8ToWide(endpoint);
        URL_COMPONENTS parts = {};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts)) {
            *error = "语音识别 endpoint 格式无效。";
            return false;
        }
        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (parts.dwExtraInfoLength != 0) {
            path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        }
        const auto fail = [&](const char *operation, DWORD status) {
            *error = HttpError(operation, status);
            return false;
        };
        const auto id = Utf8ToWide(MakeRequestId());
        std::wstring headers;
        if (config.app_key.empty()) {
            headers = L"X-Api-Key: " + Utf8ToWide(config.access_key) + L"\r\n";
        } else {
            headers = L"X-Api-App-Key: " + Utf8ToWide(config.app_key) + L"\r\n" +
                      L"X-Api-Access-Key: " + Utf8ToWide(config.access_key) + L"\r\n";
        }
        headers += L"X-Api-Resource-Id: " + Utf8ToWide(config.resource_id) + L"\r\n" +
                   L"X-Api-Request-Id: " + id + L"\r\n" + L"X-Api-Connect-Id: " + id + L"\r\n";
        DWORD status = NO_ERROR;
        {
            std::lock_guard<std::mutex> lock(api_mutex);
            if (aborted) {
                return fail("语音识别连接已取消", ERROR_OPERATION_ABORTED);
            }
            session = WinHttpOpen(L"VoiceTsf/2.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
            if (session == nullptr) {
                return fail("无法创建语音识别网络会话", GetLastError());
            }
            // Children inherit this callback. Parent handles use context 0.
            if (WinHttpSetStatusCallback(session, StatusCallback,
                                          WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                          0) == WINHTTP_INVALID_STATUS_CALLBACK ||
                !WinHttpSetTimeouts(session, config.connect_timeout_ms, config.connect_timeout_ms,
                                    config.send_timeout_ms, config.receive_timeout_ms)) {
                return fail("无法设置语音识别异步网络会话", GetLastError());
            }
            connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
            if (connection == nullptr) {
                return fail("无法创建语音识别连接", GetLastError());
            }
            auto state = std::make_shared<AsyncState>();
            state->handle = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
                                                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
            if (state->handle == nullptr) {
                return fail("无法创建语音识别握手请求", GetLastError());
            }
            const DWORD_PTR context = reinterpret_cast<DWORD_PTR>(state.get());
            if (!WinHttpSetOption(state->handle, WINHTTP_OPTION_CONTEXT_VALUE,
                                  const_cast<DWORD_PTR *>(&context), sizeof(context))) {
                const auto code = GetLastError();
                // Context was never installed; closing callback has context 0.
                WinHttpCloseHandle(state->handle);
                return fail("无法绑定语音识别回调", code);
            }
            state->callback_lifetime = state;
            request = state;
            if (!WinHttpSetOption(state->handle, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) ||
                !WinHttpAddRequestHeaders(state->handle, headers.c_str(), static_cast<DWORD>(-1),
                                          WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
                return fail("无法配置语音识别握手", GetLastError());
            }
            if (!WinHttpSendRequest(state->handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                     WINHTTP_NO_REQUEST_DATA, 0, 0, context)) {
                status = GetLastError();
            }
        }
        if (status != NO_ERROR && status != ERROR_IO_PENDING) {
            return fail("语音识别握手发送失败", status);
        }
        status = Wait(request, &AsyncState::request_sent);
        if (status != NO_ERROR) {
            return fail("语音识别握手发送失败", status);
        }
        {
            std::lock_guard<std::mutex> lock(api_mutex);
            if (aborted || request->handle == nullptr) {
                return fail("语音识别连接已取消", ERROR_OPERATION_ABORTED);
            }
            if (!WinHttpReceiveResponse(request->handle, nullptr)) {
                status = GetLastError();
            }
        }
        if (status != NO_ERROR && status != ERROR_IO_PENDING) {
            return fail("语音识别握手响应失败", status);
        }
        status = Wait(request, &AsyncState::headers_available);
        if (status != NO_ERROR) {
            return fail("语音识别握手响应失败", status);
        }
        {
            std::lock_guard<std::mutex> lock(api_mutex);
            if (aborted || request->handle == nullptr) {
                return fail("语音识别连接已取消", ERROR_OPERATION_ABORTED);
            }
            DWORD http_status = 0;
            DWORD status_size = sizeof(http_status);
            if (!WinHttpQueryHeaders(request->handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                     WINHTTP_HEADER_NAME_BY_INDEX, &http_status, &status_size, WINHTTP_NO_HEADER_INDEX)) {
                return fail("无法读取语音识别握手状态", GetLastError());
            }
            if (http_status != 101) {
                *error = "语音识别握手被拒绝（HTTP " + std::to_string(http_status) + "）。";
                return false;
            }
            auto socket = std::make_shared<AsyncState>();
            socket->callback_lifetime = socket;
            socket->handle = WinHttpWebSocketCompleteUpgrade(request->handle,
                                                              reinterpret_cast<DWORD_PTR>(socket.get()));
            if (socket->handle == nullptr) {
                socket->callback_lifetime.reset();
                return fail("无法完成语音识别 WebSocket 握手", GetLastError());
            }
            websocket = std::move(socket);
            CloseState(request, false);
        }
        return true;
    }
};

DoubaoAsrClient::DoubaoAsrClient(VoiceConfig config, std::string vocabulary_context,
                                 TranscriptCallback transcript_callback)
    : config_(std::move(config)), vocabulary_context_(std::move(vocabulary_context)),
      transcript_callback_(std::move(transcript_callback)), transport_(std::make_shared<Transport>()) {
    config_.connect_timeout_ms = std::clamp(config_.connect_timeout_ms, 1000, 120000);
    config_.send_timeout_ms = std::clamp(config_.send_timeout_ms, 1000, 120000);
    config_.receive_timeout_ms = std::clamp(config_.receive_timeout_ms, 1000, 300000);
    config_.final_timeout_ms = std::clamp(config_.final_timeout_ms, 1000, 120000);
}

DoubaoAsrClient::~DoubaoAsrClient() { Cancel(); }

bool DoubaoAsrClient::Start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_ || canceled_) {
        return false;
    }
    if (config_.endpoint.empty() || config_.access_key.empty() || config_.resource_id.empty()) {
        error_ = "语音识别配置缺少 endpoint、API Key 或 Resource ID。";
        finished_ = true;
        return false;
    }
    started_ = true;
    connect_deadline_ = Clock::now() + std::chrono::milliseconds(config_.connect_timeout_ms);
    try {
        worker_ = std::thread(&DoubaoAsrClient::Run, this);
    } catch (...) {
        error_ = "无法启动语音识别工作线程。";
        finished_ = true;
        return false;
    }
    return true;
}

void DoubaoAsrClient::PushFloatSamples(const float *samples, std::size_t count) {
    if (samples == nullptr || count == 0) {
        return;
    }
    bool overflow = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_ || finishing_ || canceled_ || finished_ || !error_.empty()) {
            return;
        }
        const auto capacity = AudioCapacityBytes(config_.buffered_audio_input,
                                                 config_.max_audio_queue_ms,
                                                 config_.max_whole_session_seconds);
        const auto used = config_.buffered_audio_input ? total_audio_bytes_ : pending_audio_bytes_;
        overflow = !FitsAudioBudget(used, count, capacity);
        if (!overflow) {
            // Reserve before allocation, including concurrent producers and in-flight sends.
            pending_audio_bytes_ += count * 2;
            total_audio_bytes_ += count * 2;
            ++active_pushes_;
        }
    }
    if (overflow) {
        Fail(config_.buffered_audio_input ? "整段录音超出长度限制，本次识别已停止。"
                                         : "语音发送积压超出限制，本次识别已停止，未丢弃音频继续输入。");
        return;
    }
    bool allocation_failed = false;
    try {
        // Whole-session conversion can be large. It must not hold the state lock
        // needed by RequestCancel or the deadline monitor.
        std::vector<std::uint8_t> pcm(count * 2);
        for (std::size_t index = 0; index < count; ++index) {
            const float sample = std::isfinite(samples[index]) ? samples[index] : 0.0f;
            const auto value = static_cast<std::int16_t>(std::clamp(sample, -1.0f, 1.0f) * 32767.0f);
            pcm[2 * index] = static_cast<std::uint8_t>(value);
            pcm[2 * index + 1] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(value) >> 8);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (!canceled_ && !finished_ && error_.empty()) {
            audio_queue_.push_back(std::move(pcm));
        }
    } catch (...) {
        allocation_failed = true;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        --active_pushes_;
        // Failure is visible before a waiting sender may send a premature final.
        if (allocation_failed && !canceled_ && error_.empty()) {
            error_ = "无法为语音识别分配音频缓冲区。";
        }
    }
    if (allocation_failed) {
        Fail("无法为语音识别分配音频缓冲区。");
    }
    cv_.notify_all();
}

void DoubaoAsrClient::RequestFinish() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (finishing_ || finished_ || canceled_) {
            return;
        }
        finishing_ = true;
        // Covers queue drainage and the final response, not just the last Receive call.
        final_deadline_ = Clock::now() + std::chrono::milliseconds(config_.final_timeout_ms);
    }
    cv_.notify_all();
}

void DoubaoAsrClient::RequestCancel() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!finished_) {
            canceled_ = true;
            ready_ = false;
            result_.clear();
            if (!started_) {
                finished_ = true;
            }
        }
    }
    cv_.notify_all();
    transport_->Abort();
}

void DoubaoAsrClient::Join() {
    std::lock_guard<std::mutex> lock(join_mutex_);
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
}

std::string DoubaoAsrClient::Finish() {
    RequestFinish();
    Join();
    std::lock_guard<std::mutex> lock(mutex_);
    return succeeded_ ? result_ : std::string();
}

void DoubaoAsrClient::Cancel() { RequestCancel(); Join(); }

bool DoubaoAsrClient::Ready() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ready_ && !finished_ && !canceled_ && error_.empty();
}

bool DoubaoAsrClient::Finished() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return finished_;
}

bool DoubaoAsrClient::Succeeded() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return finished_ && succeeded_;
}

TranscriptSnapshot DoubaoAsrClient::LatestSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return latest_snapshot_;
}

std::string DoubaoAsrClient::LastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_;
}

bool DoubaoAsrClient::Stopping() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return canceled_ || !error_.empty();
}

void DoubaoAsrClient::Fail(std::string error) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!canceled_ && error_.empty()) {
            error_ = std::move(error);
        }
        ready_ = false;
        result_.clear();
    }
    cv_.notify_all();
    transport_->Abort();
}

void DoubaoAsrClient::MonitorDeadlines() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!monitor_stop_ && !canceled_ && error_.empty()) {
        const auto now = Clock::now();
        const char *error = nullptr;
        if (now >= connect_deadline_) {
            error = "语音识别连接超时。";
        } else if (now >= send_deadline_) {
            error = "语音识别发送超时。";
        } else if (now >= final_deadline_) {
            error = "等待语音识别最终结果超时；临时文本未作为成功结果提交。";
        } else if (now >= receive_deadline_) {
            error = "语音识别接收超时；连接长时间没有有效响应。";
        }
        if (error != nullptr) {
            // Publish failure while holding the same lock used to accept final results.
            error_ = error;
            ready_ = false;
            result_.clear();
            lock.unlock();
            cv_.notify_all();
            transport_->Abort();
            return;
        }
        cv_.wait_until(lock, std::min({connect_deadline_, send_deadline_,
                                      receive_deadline_, final_deadline_}));
    }
}

void DoubaoAsrClient::Run() {
    std::thread monitor;
    std::thread receiver;
    try {
        monitor = std::thread(&DoubaoAsrClient::MonitorDeadlines, this);
        const auto send = [&](const std::vector<std::uint8_t> &packet) {
            if (Stopping()) {
                return false;
            }
            if (packet.empty()) {
                Fail("语音识别请求压缩失败。");
                return false;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                send_deadline_ = Clock::now() + std::chrono::milliseconds(config_.send_timeout_ms);
            }
            cv_.notify_all();
            const DWORD status = transport_->Send(packet);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                send_deadline_ = Clock::time_point::max();
            }
            cv_.notify_all();
            if (status != NO_ERROR) {
                Fail(HttpError("语音识别发送失败", status));
                return false;
            }
            return !Stopping();
        };
        const auto run_connection = [&] {
            if (Stopping()) {
                return;
            }
            std::string connect_error;
            if (!transport_->Connect(config_, &connect_error)) {
                Fail(std::move(connect_error));
                return;
            }
            const auto request = BuildAsrRequest(config_, vocabulary_context_).dump();
            std::int32_t sequence = 1;
            if (!send(BuildPacket(1, 1, sequence++, reinterpret_cast<const std::uint8_t *>(request.data()),
                                   request.size()))) {
                return;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ready_ = true;
                connect_deadline_ = Clock::time_point::max();
                receive_deadline_ = Clock::now() + std::chrono::milliseconds(config_.receive_timeout_ms);
            }
            cv_.notify_all();
            receiver = std::thread([this] {
                try {
                    std::vector<std::uint8_t> message;
                    std::array<std::uint8_t, 8192> buffer = {};

                    while (!Stopping()) {
                        DWORD received = 0;
                        WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE;
                        const auto status = transport_->Receive(buffer.data(), static_cast<DWORD>(buffer.size()),
                                                                 &received, &type);
                        if (status != NO_ERROR) {
                            if (!Stopping()) {
                                Fail(HttpError("语音识别连接中断，未收到最终结果", status));
                            }
                            return;
                        }
                        if (type != WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE &&
                            type != WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
                            Fail(type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE
                                     ? "语音识别服务在最终结果前关闭了连接。" : "语音识别返回了非二进制消息。");
                            return;
                        }
                        if (received > kMaxMessageBytes - message.size()) {
                            Fail("语音识别响应超出大小限制。");
                            return;
                        }
                        message.insert(message.end(), buffer.begin(), buffer.begin() + received);
                        if (type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
                            continue; // A fragment cannot extend the complete-message deadline.
                        }
                        const auto response = ParseResponse(message);
                        message.clear();
                        if (!response.valid || !response.error.empty()) {
                            Fail(response.error.empty() ? "语音识别响应格式错误。" : response.error);
                            return;
                        }
                        bool premature_final = false;
                        {
                            std::lock_guard<std::mutex> lock(mutex_);
                            if (canceled_ || !error_.empty()) {
                                return;
                            }
                            premature_final = response.last && !final_sending_;
                            if (!premature_final) {
                                receive_deadline_ = Clock::now() + std::chrono::milliseconds(config_.receive_timeout_ms);
                                if (response.has_result) {
                                    latest_snapshot_ = response.snapshot;
                                }
                                if (response.last) {
                                    final_received_ = true;
                                    result_ = response.snapshot.full_text;
                                    receive_deadline_ = final_deadline_ = Clock::time_point::max();
                                }
                            }
                        }
                        cv_.notify_all();
                        if (premature_final) {
                            Fail("语音识别服务在录音结束前提前结束了会话。");
                            return;
                        }
                        if (response.has_result) {
                            if (transcript_callback_ && !Stopping()) {
                                transcript_callback_(response.snapshot);
                            }
                        }
                        if (response.last) {
                            return;
                        }
                    }
                } catch (...) {
                    Fail("语音识别响应处理失败。");
                }
            });

            std::vector<std::uint8_t> pending;
            pending.reserve(kPcmChunkBytes);
            for (;;) {
                bool finishing = false;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    cv_.wait(lock, [&] { return canceled_ || !error_.empty() || (finishing_ && active_pushes_ == 0) || !audio_queue_.empty(); });
                    if (canceled_ || !error_.empty()) {
                        return;
                    }
                    // Drain at most one queued block; queued + local audio shares one budget.
                    if (!audio_queue_.empty()) {
                        auto chunk = std::move(audio_queue_.front());
                        audio_queue_.pop_front();
                        pending.insert(pending.end(), chunk.begin(), chunk.end());
                    }
                    finishing = finishing_ && audio_queue_.empty() && active_pushes_ == 0;
                }
                std::size_t consumed = 0;
                while (pending.size() - consumed >= kPcmChunkBytes &&
                       (!finishing || pending.size() - consumed > kPcmChunkBytes)) {
                    if (!send(BuildPacket(2, 1, sequence++, pending.data() + consumed, kPcmChunkBytes))) {
                        return;
                    }
                    consumed += kPcmChunkBytes;
                    std::lock_guard<std::mutex> lock(mutex_);
                    pending_audio_bytes_ -= kPcmChunkBytes;
                }
                if (consumed != 0) {
                    pending.erase(pending.begin(), pending.begin() + consumed);
                }
                if (!finishing) {
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    final_sending_ = true;
                }
                if (!send(BuildPacket(2, 3, -sequence, pending.data(), pending.size()))) {
                    return;
                }
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    pending_audio_bytes_ -= pending.size();
                    final_sent_ = true;
                    cv_.wait(lock, [&] { return canceled_ || !error_.empty() || final_received_; });
                }
                return;
            }
        };
        run_connection();
    } catch (...) {
        Fail("语音识别工作线程发生异常。");
    }

    transport_->Abort();
    if (receiver.joinable()) {
        receiver.join();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        monitor_stop_ = true;
    }
    cv_.notify_all();
    if (monitor.joinable()) {
        monitor.join();
    }
    transport_->Close();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        succeeded_ = !canceled_ && error_.empty() && final_sent_ && final_received_;
        if (!succeeded_) {
            result_.clear();
            if (!canceled_ && error_.empty()) {
                error_ = "语音识别未完成，缺少最终结果。";
            }
        }
        ready_ = false;
        audio_queue_.clear();
        pending_audio_bytes_ = 0;
        finished_ = true;
    }
    cv_.notify_all();
}

} // namespace voice_tsf_poc
