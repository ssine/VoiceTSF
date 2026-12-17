// SPDX-License-Identifier: GPL-3.0-only
// Based on MetasequoiaImeServer voice-input. Adapted for VoiceTSF by ssine, 2026-12-18.
// See THIRD_PARTY_NOTICES.md for provenance and changes.
#pragma once
#include "core/voice_config.h"
#include <nlohmann/json.hpp>
#include <algorithm>
namespace voice_tsf_poc {
inline nlohmann::json BuildAsrRequest(const VoiceConfig &config, const std::string &vocabulary_context) {
    nlohmann::json request = {
        {"model_name", "bigmodel"},
        {"enable_nonstream", config.enable_nonstream},
        {"enable_itn", config.enable_itn},
        {"enable_punc", config.enable_punc},
        {"enable_ddc", config.enable_ddc},
        {"show_utterances", true},
        {"result_type", "full"},
        {"ssd_version", "200"},
    };
    if (config.enable_accelerate_text) {
        request["enable_accelerate_text"] = true;
        request["accelerate_score"] = std::clamp(config.accelerate_score, 0, 20);
    }
    if (config.end_window_size_ms > 0) {
        request["end_window_size"] = std::max(config.end_window_size_ms, 200);
    } else if (config.vad_segment_duration_ms > 0) {
        request["vad_segment_duration"] = config.vad_segment_duration_ms;
    }

    nlohmann::json corpus;
    if (!config.boosting_table_id.empty()) {
        corpus["boosting_table_id"] = config.boosting_table_id;
    } else if (!config.boosting_table_name.empty()) {
        corpus["boosting_table_name"] = config.boosting_table_name;
    }
    if (!config.correct_table_id.empty()) {
        corpus["correct_table_id"] = config.correct_table_id;
    } else if (!config.correct_table_name.empty()) {
        corpus["correct_table_name"] = config.correct_table_name;
    }
    if (!vocabulary_context.empty()) {
        corpus["context"] = vocabulary_context;
    }
    if (!corpus.empty()) {
        request["corpus"] = std::move(corpus);
    }

    return {
        {"user", {{"uid", "voice-tsf-local"}}},
        {"audio", {{"format", "pcm"}, {"codec", "raw"}, {"rate", 16000}, {"bits", 16}, {"channel", 1}}},
        {"request", std::move(request)},
    };
}

}
