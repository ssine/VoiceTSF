// Real Windows WinHTTP cancellation regression against a loopback-only TCP sink.
// The sink never completes TLS, so no HTTP request or credential leaves localhost.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "asr/doubao_asr_client.h"

#include <atomic>
#include <cstdlib>
#include <iostream>

using namespace voice_tsf_poc;

namespace {
void Check(bool ok, const char *description) {
    if (!ok) { std::cerr << "FAIL: " << description << '\n'; std::exit(1); }
}
class LoopbackSink {
 public:
    LoopbackSink() {
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        Check(listener_ != INVALID_SOCKET, "create loopback socket");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Check(bind(listener_, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0, "bind loopback");
        int size = sizeof(address);
        Check(getsockname(listener_, reinterpret_cast<sockaddr *>(&address), &size) == 0, "get loopback port");
        port = ntohs(address.sin_port);
        Check(listen(listener_, 1) == 0, "listen on loopback");
        worker_ = std::thread([this] {
            const auto connection = accept(listener_, nullptr, nullptr);
            if (connection != INVALID_SOCKET) {
                accepted.store(true);
                while (!stop_.load()) { Sleep(5); }
                closesocket(connection);
            }
        });
    }
    ~LoopbackSink() { stop_.store(true); closesocket(listener_); worker_.join(); }
    unsigned short port = 0;
    std::atomic<bool> accepted{false};
 private:
    SOCKET listener_ = INVALID_SOCKET;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};
bool WaitUntil(const std::function<bool()> &predicate, int milliseconds = 4000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (!predicate() && std::chrono::steady_clock::now() < end) { Sleep(5); }
    return predicate();
}
VoiceConfig Config(unsigned short port) {
    VoiceConfig config;
    config.endpoint = "wss://127.0.0.1:" + std::to_string(port) + "/offline-test";
    config.access_key = "offline-localhost-test";
    config.connect_timeout_ms = 1000;
    return config;
}
}

int main() {
    WSADATA data{};
    Check(WSAStartup(MAKEWORD(2, 2), &data) == 0, "initialize Winsock");
    {
        LoopbackSink sink;
        DoubaoAsrClient client(Config(sink.port), {}, {});
        Check(client.Start(), "start real WinHTTP handshake");
        Check(WaitUntil([&] { return client.Finished(); }), "deadline closes real pending request");
        Check(sink.accepted.load(), "request reached localhost only");
        Check(!client.Succeeded() && !client.LastError().empty(), "real WinHTTP timeout reports failure");
        client.Cancel();
    }
    {
        LoopbackSink sink;
        auto config = Config(sink.port); config.connect_timeout_ms = 30000;
        DoubaoAsrClient client(config, {}, {});
        Check(client.Start(), "start cancel regression");
        Check(WaitUntil([&] { return sink.accepted.load(); }), "real TLS handshake is pending");
        const auto start = std::chrono::steady_clock::now();
        client.RequestCancel();
        Check(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100), "real RequestCancel returns promptly");
        Check(WaitUntil([&] { return client.Finished(); }), "cancellation receives HANDLE_CLOSING");
        Check(!client.Succeeded(), "cancellation cannot succeed");
        client.Cancel();
    }
    WSACleanup();
    std::cout << "Real async WinHTTP: loopback TLS timeout and cancellation passed; no remote API used\n";
}
