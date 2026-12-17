// Offline fault injection for the production client. Build with MinGW and
// _WINHTTP_INTERNAL_: every WinHTTP symbol below is a local fake, no network API
// is linked. Windows kernel string conversion and timing APIs remain real.
#include "asr/doubao_asr_client.h"

#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <memory>

using namespace voice_tsf_poc;
using namespace voice_tsf_poc::asr_protocol;

namespace {
enum class Mode { Success, MetadataThenSuccess, PrematureFinal, CloseWithoutFinal, ConnectStall, SendStall, ReadStall, Malformed, ServerError, HttpRejected, AsyncReadError };
struct Handle {
    bool closed = false;
    WINHTTP_STATUS_CALLBACK callback = nullptr;
    DWORD_PTR context = 0;
    void *receive_buffer = nullptr;
    DWORD receive_capacity = 0;
};
std::mutex fake_mutex;
std::condition_variable fake_cv;
std::vector<std::unique_ptr<Handle>> handles;
std::deque<std::vector<std::uint8_t>> messages;
Mode mode = Mode::Success;
bool close_from_peer = false;
int double_close = 0;
int in_handshake = 0;
int delivered_messages = 0;
std::vector<std::thread> closing_callbacks;

void Check(bool ok, const char *description) {
    if (!ok) { std::cerr << "FAIL: " << description << '\n'; std::exit(1); }
}
HINTERNET NewHandle(HINTERNET parent = nullptr, DWORD_PTR context = 0) {
    std::lock_guard<std::mutex> lock(fake_mutex);
    auto h = std::make_unique<Handle>();
    if (parent != nullptr) { h->callback = static_cast<Handle *>(parent)->callback; }
    h->context = context;
    handles.push_back(std::move(h));
    return handles.back().get();
}
void Reset(Mode next) {
    // HANDLE_CLOSING is delivered after CloseHandle has already returned.
    for (auto &thread : closing_callbacks) { thread.join(); }
    closing_callbacks.clear();
    std::lock_guard<std::mutex> lock(fake_mutex);
    for (const auto &handle : handles) { Check(handle->closed, "all fake handles closed"); }
    Check(double_close == 0, "no handle closed twice");
    handles.clear(); messages.clear(); mode = next; close_from_peer = false; in_handshake = 0; delivered_messages = 0;
}
void Notify(Handle *h, DWORD status, void *info = nullptr, DWORD length = 0) {
    if (h->callback != nullptr) { h->callback(h, h->context, status, info, length); }
}
void Deliver(Handle *h) {
    if (h->receive_buffer == nullptr || (messages.empty() && !close_from_peer)) { return; }
    WINHTTP_WEB_SOCKET_STATUS result{};
    if (messages.empty()) {
        result.eBufferType = WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE;
    } else {
        auto message = std::move(messages.front()); messages.pop_front(); ++delivered_messages;
        Check(message.size() <= h->receive_capacity, "fake response fits frame");
        std::copy(message.begin(), message.end(), static_cast<std::uint8_t *>(h->receive_buffer));
        result.dwBytesTransferred = static_cast<DWORD>(message.size());
        result.eBufferType = WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE;
    }
    h->receive_buffer = nullptr;
    Notify(h, WINHTTP_CALLBACK_STATUS_READ_COMPLETE, &result, sizeof(result));
}
void Queue(const std::string &json, bool final) {
    messages.push_back(BuildPacket(9, final ? 3 : 1, final ? -2 : 1,
                                   reinterpret_cast<const std::uint8_t *>(json.data()), json.size()));
}
void QueueMetadata() {
    const std::string json = R"({"result":{"additions":{"log_id":"fixture-log-id"}}})";
    messages.push_back(BuildPacket(9, 0, 0, reinterpret_cast<const std::uint8_t *>(json.data()), json.size()));
}
void QueuePositiveFinal() {
    const std::string json = R"({"result":{"text":"final"}})";
    messages.push_back(BuildPacket(9, 3, 7, reinterpret_cast<const std::uint8_t *>(json.data()), json.size()));
}
VoiceConfig Config() {
    VoiceConfig c;
    c.access_key = "offline-test-not-a-credential";
    c.connect_timeout_ms = c.send_timeout_ms = c.receive_timeout_ms = c.final_timeout_ms = 1000;
    return c;
}
bool WaitUntil(const std::function<bool()> &predicate, int timeout_ms = 3000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!predicate() && std::chrono::steady_clock::now() < end) { Sleep(5); }
    return predicate();
}
}

extern "C" {
WINBOOL WINAPI WinHttpCrackUrl(LPCWSTR url, DWORD, DWORD, LPURL_COMPONENTS parts) {
    parts->lpszHostName = const_cast<LPWSTR>(url + 8); parts->dwHostNameLength = 4;
    parts->lpszUrlPath = const_cast<LPWSTR>(url + 12); parts->dwUrlPathLength = 1;
    parts->lpszExtraInfo = const_cast<LPWSTR>(url); parts->dwExtraInfoLength = 0;
    parts->nPort = 443; return TRUE;
}
HINTERNET WINAPI WinHttpOpen(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD flags) {
    Check((flags & WINHTTP_FLAG_ASYNC) != 0, "transport uses async handles"); return NewHandle();
}
HINTERNET WINAPI WinHttpConnect(HINTERNET parent, LPCWSTR, INTERNET_PORT, DWORD) { return NewHandle(parent); }
HINTERNET WINAPI WinHttpOpenRequest(HINTERNET parent, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD) { return NewHandle(parent); }
WINHTTP_STATUS_CALLBACK WINAPI WinHttpSetStatusCallback(HINTERNET handle, WINHTTP_STATUS_CALLBACK callback, DWORD, DWORD_PTR) {
    auto *h = static_cast<Handle *>(handle); auto previous = h->callback; h->callback = callback; return previous;
}
WINBOOL WINAPI WinHttpSetOption(HINTERNET handle, DWORD option, LPVOID value, DWORD) {
    if (option == WINHTTP_OPTION_CONTEXT_VALUE) { static_cast<Handle *>(handle)->context = *static_cast<DWORD_PTR *>(value); }
    return TRUE;
}
WINBOOL WINAPI WinHttpSetTimeouts(HINTERNET, int, int, int, int) { return TRUE; }
WINBOOL WINAPI WinHttpAddRequestHeaders(HINTERNET, LPCWSTR, DWORD, DWORD) { return TRUE; }
WINBOOL WINAPI WinHttpSendRequest(HINTERNET handle, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR context) {
    std::lock_guard<std::mutex> lock(fake_mutex);
    ++in_handshake; auto *h = static_cast<Handle *>(handle); h->context = context;
    if (mode != Mode::ConnectStall) { Notify(h, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE); }
    return TRUE;
}
WINBOOL WINAPI WinHttpReceiveResponse(HINTERNET handle, LPVOID) {
    Notify(static_cast<Handle *>(handle), WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE); return TRUE;
}
WINBOOL WINAPI WinHttpQueryHeaders(HINTERNET, DWORD, LPCWSTR, LPVOID status, LPDWORD, LPDWORD) {
    *static_cast<DWORD *>(status) = mode == Mode::HttpRejected ? 403 : 101; return TRUE;
}
HINTERNET WINAPI WinHttpWebSocketCompleteUpgrade(HINTERNET parent, DWORD_PTR context) { return NewHandle(parent, context); }
WINBOOL WINAPI WinHttpCloseHandle(HINTERNET handle) {
    std::lock_guard<std::mutex> lock(fake_mutex);
    auto *h = static_cast<Handle *>(handle);
    if (h->closed) { ++double_close; }
    h->closed = true; h->receive_buffer = nullptr;
    if (h->context != 0) {
        closing_callbacks.emplace_back([h] {
            Sleep(10);
            Notify(h, WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING);
        });
    }
    return TRUE;
}
DWORD WINAPI WinHttpWebSocketSend(HINTERNET handle, WINHTTP_WEB_SOCKET_BUFFER_TYPE, void *buffer, DWORD size) {
    std::lock_guard<std::mutex> lock(fake_mutex);
    auto *h = static_cast<Handle *>(handle);
    if (h->closed) { return ERROR_OPERATION_ABORTED; }
    if (mode == Mode::SendStall) { return NO_ERROR; }
    const auto *bytes = static_cast<const std::uint8_t *>(buffer);
    if (size > 4 && (bytes[1] >> 4) == 1 && mode != Mode::ReadStall) {
        if (mode == Mode::MetadataThenSuccess) QueueMetadata();
        else if (mode == Mode::PrematureFinal) QueuePositiveFinal();
        else Queue(R"({"result":{"text":"partial"}})", false);
    }
    if (size > 4 && (bytes[1] >> 4) == 2 && (bytes[1] & 2) == 0 && mode == Mode::MetadataThenSuccess) {
        Queue(R"({"result":{"text":"partial"}})", false);
        QueueMetadata(); // Metadata must not erase an existing transcript either.
    }
    if (size > 4 && (bytes[1] & 2) != 0) {
        switch (mode) {
        case Mode::MetadataThenSuccess: QueuePositiveFinal(); break;
        case Mode::Success: Queue(R"({"result":{"text":"final"}})", true); break;
        case Mode::CloseWithoutFinal: close_from_peer = true; break;
        case Mode::Malformed: messages.push_back({0x11, 0x93, 0x11, 0}); break;
        case Mode::ServerError: Queue(R"({"code":45000001})", true); break;
        default: break;
        }
    }
    WINHTTP_WEB_SOCKET_STATUS result{size, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE};
    Notify(h, WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE, &result, sizeof(result));
    Deliver(h); return NO_ERROR;
}
DWORD WINAPI WinHttpWebSocketReceive(HINTERNET handle, void *buffer, DWORD size, DWORD *bytes,
                                      WINHTTP_WEB_SOCKET_BUFFER_TYPE *type) {
    std::lock_guard<std::mutex> lock(fake_mutex);
    auto *h = static_cast<Handle *>(handle);
    Check(bytes == nullptr && type == nullptr, "async receive requires null out parameters");
    if (h->closed) { return ERROR_OPERATION_ABORTED; }
    Check(h->receive_buffer == nullptr, "only one receive may be outstanding");
    if (mode == Mode::AsyncReadError) {
        WINHTTP_WEB_SOCKET_ASYNC_RESULT error{};
        error.AsyncResult.dwError = ERROR_WINHTTP_CONNECTION_ERROR;
        error.Operation = WINHTTP_WEB_SOCKET_RECEIVE_OPERATION;
        Notify(h, WINHTTP_CALLBACK_STATUS_REQUEST_ERROR, &error, sizeof(error));
        return NO_ERROR;
    }
    h->receive_buffer = buffer; h->receive_capacity = size;
    Deliver(h); return NO_ERROR;
}
}

int main() {
    Reset(Mode::Success);
    {
        DoubaoAsrClient client(Config(), {}, {});
        client.RequestCancel();
        Check(client.Finished() && !client.Start() && !client.Succeeded(), "cancel before Start is a terminal session");
    }
    Reset(Mode::Success);
    {
        DoubaoAsrClient client(Config(), {}, {});
        Check(client.Start(), "start succeeds");
        std::array<float, 1600> audio{};
        client.PushFloatSamples(audio.data(), audio.size());
        Check(client.Finish() == "final" && client.Succeeded() && client.Finished(), "only real final succeeds");
        Check(client.LastError().empty() && client.LatestSnapshot().final_packet, "successful final state");
    }
    Reset(Mode::MetadataThenSuccess);
    {
        std::atomic<int> notifications{0};
        DoubaoAsrClient client(Config(), {}, [&](const TranscriptSnapshot &) { ++notifications; });
        Check(client.Start(), "metadata session starts");
        Check(WaitUntil([] { std::lock_guard<std::mutex> lock(fake_mutex); return delivered_messages >= 1; }), "provider startup metadata received");
        Sleep(50);
        Check(client.Ready() && !client.Finished() && client.LastError().empty() && notifications == 0,
              "metadata-only startup keeps listening without publishing text");
        std::array<float, 3200> audio{};
        client.PushFloatSamples(audio.data(), audio.size());
        Check(WaitUntil([] { std::lock_guard<std::mutex> lock(fake_mutex); return delivered_messages >= 3; }), "partial followed by metadata received");
        Sleep(50);
        Check(client.LatestSnapshot().full_text == "partial" && notifications == 1 && !client.Finished(),
              "later metadata preserves partial transcript and does not notify");
        Check(client.Finish() == "final" && client.Succeeded() && notifications == 2,
              "metadata then audio still requires and accepts real final");
    }
    Reset(Mode::PrematureFinal);
    {
        DoubaoAsrClient client(Config(), {}, {});client.Start();
        Check(WaitUntil([&] { return client.Finished(); }), "premature positive-sequence final terminates");
        Check(!client.Succeeded() && client.Finish().empty() && !client.LastError().empty(),
              "explicit server final still cannot succeed before local audio finish");
    }
    for (const auto failure : {Mode::CloseWithoutFinal, Mode::Malformed, Mode::ServerError}) {
        Reset(failure);
        DoubaoAsrClient client(Config(), {}, {});
        client.Start();
        Check(WaitUntil([&] { return client.LatestSnapshot().full_text == "partial"; }), "partial available before fault");
        Check(client.Finish().empty() && !client.Succeeded(), "fault cannot return partial as success");
        Check(!client.LastError().empty() && client.LatestSnapshot().full_text == "partial", "failure reason and draft preserved");
    }
    for (const auto stalled : {Mode::ConnectStall, Mode::SendStall, Mode::ReadStall}) {
        Reset(stalled);
        DoubaoAsrClient client(Config(), {}, {});
        client.Start();
        const auto start = std::chrono::steady_clock::now();
        Check(WaitUntil([&] { return client.Finished(); }), "deadline interrupts blocking I/O");
        Check(std::chrono::steady_clock::now() - start < std::chrono::seconds(3), "deadline is bounded");
        Check(!client.LastError().empty() && !client.Succeeded(), "timeout explicit");
        client.Cancel();
    }
    Reset(Mode::ReadStall);
    {
        auto config = Config(); config.receive_timeout_ms = 30000;
        DoubaoAsrClient client(config, {}, {}); client.Start();
        Check(client.Finish().empty() && !client.LastError().empty(), "final deadline overrides long read budget");
    }
    Reset(Mode::ConnectStall);
    {
        DoubaoAsrClient client(Config(), {}, {}); client.Start();
        Check(WaitUntil([] { std::lock_guard<std::mutex> lock(fake_mutex); return in_handshake > 0; }), "handshake active");
        const auto start = std::chrono::steady_clock::now();
        client.RequestCancel();
        Check(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100), "RequestCancel does not join");
        Check(WaitUntil([&] { return client.Finished(); }), "cancel wakes handshake worker");
        client.Cancel(); Check(!client.Succeeded(), "canceled request cannot succeed");
    }
    Reset(Mode::ReadStall);
    {
        DoubaoAsrClient client(Config(), {}, {}); client.Start();
        Check(WaitUntil([&] { return client.Ready(); }), "connected client ready");
        std::thread finisher([&] { client.Finish(); });
        client.RequestCancel(); client.Cancel(); finisher.join();
        Check(client.Finished() && !client.Succeeded(), "concurrent finish/cancel safely join once");
    }
    Reset(Mode::ConnectStall);
    {
        auto config = Config(); config.max_audio_queue_ms = 1000;
        DoubaoAsrClient client(config, {}, {}); client.Start();
        std::vector<float> audio(16001);
        client.PushFloatSamples(audio.data(), audio.size());
        Check(WaitUntil([&] { return client.Finished(); }) && !client.LastError().empty(), "queue overflow aborts entire session");
        Check(client.Finish().empty(), "overflow never returns successful text");
    }
    Reset(Mode::Success);
    {
        auto config = Config(); config.buffered_audio_input = true;
        DoubaoAsrClient client(config, {}, {}); client.Start();
        std::vector<float> audio(16000 * 11);
        client.PushFloatSamples(audio.data(), audio.size());
        Check(client.Finish() == "final", "bounded whole-session input may exceed live queue budget");
    }
    Reset(Mode::Success);
    {
        DoubaoAsrClient client(Config(), {}, [](const TranscriptSnapshot &) { throw 1; });
        client.Start();
        Check(WaitUntil([&] { return client.Finished(); }) && !client.LastError().empty(), "callback exceptions become session failure");
    }
    for (auto failure : {Mode::HttpRejected, Mode::AsyncReadError}) {
        Reset(failure);
        DoubaoAsrClient client(Config(), {}, {}); client.Start();
        Check(WaitUntil([&] { return client.Finished(); }) && !client.LastError().empty(), "HTTP and async callback errors explicit");
        Check(!client.Succeeded(), "HTTP and async errors cannot succeed");
    }
    for (int iteration = 0; iteration < 60; ++iteration) {
        Reset(Mode::Success);
        DoubaoAsrClient client(Config(), {}, {}); client.Start();
        // Exercise cancellation before/during request and callback publication.
        if ((iteration % 3) == 0) { std::this_thread::yield(); }
        client.RequestCancel();
        Check(WaitUntil([&] { return client.Finished(); }), "repeated startup cancellation finishes");
        client.Cancel();
        Check(!client.Succeeded(), "startup cancellation cannot succeed");
    }
    Reset(Mode::Success);
    std::cout << "ASR transport: success, partial/final failures, deadlines, cancel races, audio limits passed; no network used\n";
}
