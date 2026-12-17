#include "core/voice_config.h"

#include "text_utils.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <unordered_map>

namespace voice_tsf_poc {
namespace {

std::string StripComment(const std::string &line) {
    bool quoted = false;
    char quote = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if ((ch == '"' || ch == '\'') && (i == 0 || line[i - 1] != '\\')) {
            if (!quoted) {
                quoted = true;
                quote = ch;
            } else if (quote == ch) {
                quoted = false;
            }
        } else if (ch == '#' && !quoted) {
            return line.substr(0, i);
        }
    }
    return line;
}

bool ParseBool(const std::string &value, bool fallback) {
    if (value == "true") {
        return true;
    }
    if (value == "false") {
        return false;
    }
    return fallback;
}

int ParseInt(const std::string &value, int fallback) {
    try {
        return std::stoi(value);
    } catch (...) {
        return fallback;
    }
}

} // namespace

std::filesystem::path ExecutableDirectory() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr,
                                            buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return std::filesystem::current_path();
    }
    buffer.resize(length);
    return std::filesystem::path(buffer).parent_path();
}

bool LoadVoiceConfig(const std::filesystem::path &path,
                     VoiceConfig *config,
                     std::string *error) {
    if (config == nullptr) {
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        if (error != nullptr) {
            *error = "找不到配置文件：" + WideToUtf8(path.wstring());
        }
        return false;
    }

    std::unordered_map<std::string, std::string> values;
    std::string section;
    std::string line;
    while (std::getline(input, line)) {
        line = Trim(StripComment(line));
        if (line.empty()) {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            section = Trim(line.substr(1, line.size() - 2));
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const std::string key = Trim(line.substr(0, equals));
        values[section + "." + key] = Unquote(line.substr(equals + 1));
    }

    const auto get = [&values](const char *key, const std::string &fallback = {}) {
        const auto found = values.find(key);
        return found == values.end() ? fallback : found->second;
    };

    config->endpoint = get("doubao.endpoint", config->endpoint);
    config->final_endpoint = get("doubao.final_endpoint", config->final_endpoint);
    config->app_key = get("doubao.app_key", config->app_key);
    config->access_key = get("doubao.access_key", config->access_key);
    const std::string api_key = get("doubao.api_key");
    if (!api_key.empty()) {
        config->app_key.clear();
        config->access_key = api_key;
    }
    config->resource_id = get("doubao.resource_id", config->resource_id);
    const auto budget = [&](const char *key, int fallback, int minimum, int maximum) {
        return std::clamp(ParseInt(get(key), fallback), minimum, maximum);
    };
    config->connect_timeout_ms = budget("doubao.connect_timeout_ms", config->connect_timeout_ms, 1000, 120000);
    config->send_timeout_ms = budget("doubao.send_timeout_ms", config->send_timeout_ms, 1000, 120000);
    config->receive_timeout_ms = budget("doubao.receive_timeout_ms", config->receive_timeout_ms, 1000, 300000);
    config->final_timeout_ms = budget("doubao.final_timeout_ms", config->final_timeout_ms, 1000, 120000);
    config->max_audio_queue_ms = budget("doubao.max_audio_queue_ms", config->max_audio_queue_ms, 1000, 30000);
    config->max_whole_session_seconds = budget("doubao.max_whole_session_seconds", config->max_whole_session_seconds, 10, 1800);
    config->enable_nonstream = ParseBool(get("doubao.enable_nonstream"), config->enable_nonstream);
    config->whole_session_final =
        ParseBool(get("doubao.whole_session_final"), config->whole_session_final);
    config->enable_itn = ParseBool(get("doubao.enable_itn"), config->enable_itn);
    config->enable_punc = ParseBool(get("doubao.enable_punc"), config->enable_punc);
    config->enable_ddc = ParseBool(get("doubao.enable_ddc"), config->enable_ddc);
    config->enable_history_context = ParseBool(get("doubao.enable_history_context"), config->enable_history_context);
    config->enable_accelerate_text =
        ParseBool(get("doubao.enable_accelerate_text"), config->enable_accelerate_text);
    config->accelerate_score = ParseInt(get("doubao.accelerate_score"), config->accelerate_score);
    config->end_window_size_ms =
        ParseInt(get("doubao.end_window_size_ms"), config->end_window_size_ms);
    config->vad_segment_duration_ms =
        ParseInt(get("doubao.vad_segment_duration_ms"), config->vad_segment_duration_ms);
    config->boosting_table_id = get("doubao.boosting_table_id");
    config->boosting_table_name = get("doubao.boosting_table_name");
    config->correct_table_id = get("doubao.correct_table_id");
    config->correct_table_name = get("doubao.correct_table_name");

    const std::string vocabulary = get("vocabulary.file");
    if (!vocabulary.empty()) {
        config->vocabulary_file = Utf8ToWide(vocabulary);
    }
    const std::string corrections = get("vocabulary.corrections_file");
    if (!corrections.empty()) {
        config->corrections_file = Utf8ToWide(corrections);
    }

    if (config->endpoint.empty() ||
        (config->whole_session_final && config->final_endpoint.empty()) ||
        config->access_key.empty() || config->resource_id.empty()) {
        if (error != nullptr) {
            *error = "请在 config.toml 中填写 doubao.api_key（新版控制台），或者 app_key + access_key（旧版控制台），并确认 resource_id。";
        }
        return false;
    }
    return true;
}

} // namespace voice_tsf_poc
