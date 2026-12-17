#pragma once

#include <filesystem>
#include <string>

namespace voice_tsf_poc {

struct VoiceConfig {
    std::string endpoint = "wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_async";
    std::string final_endpoint = "wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_nostream";
    std::string app_key;
    std::string access_key;
    std::string resource_id = "volc.seedasr.sauc.duration";

    // Transport budgets: exceeding one aborts the session; audio is never dropped.
    int connect_timeout_ms = 10000;
    int send_timeout_ms = 10000;
    int receive_timeout_ms = 30000;
    int final_timeout_ms = 20000;
    int max_audio_queue_ms = 10000;
    int max_whole_session_seconds = 300;
    // Runtime-only: the optional final pass supplies a bounded complete recording.
    bool buffered_audio_input = false;

    bool enable_nonstream = true;
    bool whole_session_final = false;
    bool enable_itn = true;
    bool enable_punc = true;
    bool enable_ddc = true;
    bool enable_history_context = true;
    bool enable_accelerate_text = false;
    int accelerate_score = 0;
    int end_window_size_ms = 0;
    int vad_segment_duration_ms = 3000;

    std::string boosting_table_id;
    std::string boosting_table_name;
    std::string correct_table_id;
    std::string correct_table_name;

    std::filesystem::path vocabulary_file = L"vocabulary.yaml";
    std::filesystem::path corrections_file = L"corrections.jsonl";
};

std::filesystem::path ExecutableDirectory();
bool LoadVoiceConfig(const std::filesystem::path &path,
                     VoiceConfig *config,
                     std::string *error);

} // namespace voice_tsf_poc
