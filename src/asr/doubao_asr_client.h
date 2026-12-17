// SPDX-License-Identifier: GPL-3.0-only
// Based on MetasequoiaImeServer voice-input. Adapted for VoiceTSF by ssine, 2026-12-18.
// See THIRD_PARTY_NOTICES.md for provenance and changes.
#pragma once

#include "asr/asr_protocol.h"
#include "core/voice_config.h"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace voice_tsf_poc {

class DoubaoAsrClient final {
  public:
    // Runs on the receive worker: publish a snapshot only, never wait for TSF/UI here.
    using TranscriptCallback = std::function<void(const TranscriptSnapshot &)>;

    DoubaoAsrClient(VoiceConfig config,
                    std::string vocabulary_context,
                    TranscriptCallback transcript_callback);
    ~DoubaoAsrClient();

    DoubaoAsrClient(const DoubaoAsrClient &) = delete;
    DoubaoAsrClient &operator=(const DoubaoAsrClient &) = delete;

    bool Start();
    void PushFloatSamples(const float *samples, std::size_t count);
    void RequestFinish();
    void RequestCancel(); // Aborts pending WinHTTP I/O; does not join any thread.
    bool Ready() const;
    bool Finished() const;
    bool Succeeded() const;
    TranscriptSnapshot LatestSnapshot() const;
    std::string LastError() const;
    // Join operations belong on a coordinator/cleanup worker, never the UI/audio thread.
    std::string Finish(); // Returns text ONLY after a valid final packet; empty on any failure.
    void Cancel();

  private:
    struct Transport;
    using Clock = std::chrono::steady_clock;
    void Run();
    void MonitorDeadlines();
    void Fail(std::string error);
    void Join();
    bool Stopping() const;

    VoiceConfig config_;
    std::string vocabulary_context_;
    TranscriptCallback transcript_callback_;
    std::shared_ptr<Transport> transport_;
    mutable std::mutex mutex_;
    std::mutex join_mutex_;
    std::condition_variable cv_;
    std::deque<std::vector<std::uint8_t>> audio_queue_;
    std::size_t pending_audio_bytes_ = 0;
    std::size_t total_audio_bytes_ = 0;
    std::size_t active_pushes_ = 0;
    bool finishing_ = false;
    bool canceled_ = false;
    bool started_ = false;
    bool ready_ = false;
    bool finished_ = false;
    bool succeeded_ = false;
    bool final_sending_ = false;
    bool final_sent_ = false;
    bool final_received_ = false;
    bool monitor_stop_ = false;
    Clock::time_point connect_deadline_ = Clock::time_point::max();
    Clock::time_point send_deadline_ = Clock::time_point::max();
    Clock::time_point receive_deadline_ = Clock::time_point::max();
    Clock::time_point final_deadline_ = Clock::time_point::max();
    std::thread worker_;
    TranscriptSnapshot latest_snapshot_;
    std::string result_;
    std::string error_;
};

} // namespace voice_tsf_poc
