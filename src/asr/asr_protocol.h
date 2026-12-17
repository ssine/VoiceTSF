// SPDX-License-Identifier: GPL-3.0-only
// Based on MetasequoiaImeServer voice-input. Adapted for VoiceTSF by ssine, 2026-12-18.
// See THIRD_PARTY_NOTICES.md for provenance and changes.
#pragma once

#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace voice_tsf_poc {

struct TranscriptSnapshot {
    std::string full_text;
    std::string stable_text;
    std::string pending_text;
    bool final_packet = false;
    std::string provider_result_json;
};

namespace asr_protocol {

constexpr std::size_t kMaxMessageBytes = 2 * 1024 * 1024;
constexpr std::size_t kPcmChunkBytes = 6400; // 200 ms of 16 kHz, signed 16-bit mono.

inline std::size_t AudioCapacityBytes(bool buffered, int queue_ms, int whole_seconds) {
    return buffered ? static_cast<std::size_t>(std::clamp(whole_seconds, 10, 1800)) * 32000
                    : static_cast<std::size_t>(std::clamp(queue_ms, 1000, 30000)) * 32;
}

inline bool FitsAudioBudget(std::size_t buffered_bytes, std::size_t samples, std::size_t capacity) {
    return buffered_bytes <= capacity && samples <= (capacity - buffered_bytes) / 2;
}

inline void AppendBigEndian32(std::vector<std::uint8_t> *output, std::int32_t value) {
    const auto converted = static_cast<std::uint32_t>(value);
    for (const unsigned shift : {24u, 16u, 8u, 0u}) {
        output->push_back(static_cast<std::uint8_t>(converted >> shift));
    }
}

inline std::uint32_t ReadBigEndian32(const std::uint8_t *data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) | data[3];
}

inline std::vector<std::uint8_t> GzipCompress(const std::uint8_t *data, std::size_t size) {
    z_stream stream = {};
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16,
                     8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return {};
    }
    std::vector<std::uint8_t> output(std::max(std::size_t{64},
                                            static_cast<std::size_t>(compressBound(size)) + 32));
    stream.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(data));
    stream.avail_in = static_cast<uInt>(size);
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    const int status = deflate(&stream, Z_FINISH);
    output.resize(stream.total_out);
    deflateEnd(&stream);
    return status == Z_STREAM_END ? output : std::vector<std::uint8_t>{};
}

inline bool GzipDecompress(const std::uint8_t *data, std::size_t size,
                           std::vector<std::uint8_t> *output) {
    z_stream stream = {};
    if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK) {
        return false;
    }
    stream.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(data));
    stream.avail_in = static_cast<uInt>(size);
    output->clear();
    std::array<std::uint8_t, 8192> buffer = {};
    int status = Z_OK;
    while (status == Z_OK) {
        stream.next_out = buffer.data();
        stream.avail_out = static_cast<uInt>(buffer.size());
        status = inflate(&stream, Z_NO_FLUSH);
        const auto bytes = buffer.size() - stream.avail_out;
        if (bytes > kMaxMessageBytes - output->size()) {
            inflateEnd(&stream);
            output->clear();
            return false;
        }
        output->insert(output->end(), buffer.begin(), buffer.begin() + bytes);
    }
    const bool complete = status == Z_STREAM_END && stream.avail_in == 0;
    inflateEnd(&stream);
    return complete;
}

inline std::vector<std::uint8_t> BuildPacket(std::uint8_t message_type,
                                             std::uint8_t flags,
                                             std::int32_t sequence,
                                             const std::uint8_t *payload,
                                             std::size_t payload_size) {
    const auto compressed = GzipCompress(payload, payload_size);
    if (compressed.empty()) {
        return {};
    }
    std::vector<std::uint8_t> packet{0x11, static_cast<std::uint8_t>((message_type << 4) | flags),
                                   static_cast<std::uint8_t>(message_type == 0x02 ? 0x01 : 0x11), 0};
    if ((flags & 1) != 0) {
        AppendBigEndian32(&packet, sequence);
    }
    AppendBigEndian32(&packet, static_cast<std::int32_t>(compressed.size()));
    packet.insert(packet.end(), compressed.begin(), compressed.end());
    return packet;
}

struct ParsedResponse {
    bool valid = false;
    bool last = false;
    bool has_result = false;
    std::uint32_t code = 0;
    std::string error;
    TranscriptSnapshot snapshot;
};

inline ParsedResponse ParseResponse(const std::vector<std::uint8_t> &message) {
    ParsedResponse response;
    const auto bad = [&](const char *reason) {
        response.error = reason;
        response.valid = false;
        return response;
    };
    if (message.size() < 4 || message.size() > kMaxMessageBytes || (message[0] >> 4) != 1) {
        return bad("识别响应的协议头无效。");
    }
    const std::size_t header_size = (message[0] & 0x0f) * 4;
    const auto type = message[1] >> 4;
    const auto flags = message[1] & 0x0f;
    const auto serialization = message[2] >> 4;
    const auto compression = message[2] & 0x0f;
    if (header_size < 4 || header_size > message.size() || flags > 3 || compression > 1 ||
        (type != 9 && type != 15)) {
        return bad("识别响应使用了不支持的协议格式。");
    }
    response.last = (flags & 2) != 0;
    response.snapshot.final_packet = response.last;
    std::size_t offset = header_size;
    if ((flags & 1) != 0) {
        if (message.size() - offset < 4) {
            return bad("识别响应缺少序列号。");
        }
        // Server responses may keep a positive counter on the final packet
        // (observed flags=3, sequence=7). The explicit last flag is authoritative;
        // sequence sign alone must never create or reject a final result.
        offset += 4;
    }
    if (type == 15) {
        if (message.size() - offset < 4) {
            return bad("识别错误响应缺少错误码。");
        }
        response.code = ReadBigEndian32(message.data() + offset);
        offset += 4;
    }
    if (message.size() - offset < 4) {
        return bad("识别响应缺少负载长度。");
    }
    const auto payload_size = ReadBigEndian32(message.data() + offset);
    offset += 4;
    if (payload_size != message.size() - offset) {
        return bad("识别响应负载长度不一致。");
    }
    std::vector<std::uint8_t> payload(message.begin() + offset, message.end());
    if (compression == 1) {
        std::vector<std::uint8_t> decoded;
        if (!GzipDecompress(payload.data(), payload.size(), &decoded)) {
            return bad("识别响应解压失败或超出大小限制。");
        }
        payload = std::move(decoded);
    }
    if (type == 15) {
        response.error = "语音识别服务返回错误（code " + std::to_string(response.code) + "）。";
        response.valid = true;
        return response;
    }
    if (serialization != 1) {
        return bad("识别响应没有使用 JSON 序列化。");
    }
    try {
        const auto root = nlohmann::json::parse(payload.begin(), payload.end());
        const auto &body = root.contains("payload_msg") ? root.at("payload_msg") : root;
        if (!body.is_object()) {
            return bad("识别响应 JSON 不是对象。");
        }
        for (const auto *object : {&root, &body}) {
            if (object->contains("code")) {
                const auto code = object->at("code").get<std::int64_t>();
                if (code != 0 && code != 20000000) {
                    response.code = static_cast<std::uint32_t>(code);
                    response.error = "语音识别服务返回错误（code " + std::to_string(code) + "）。";
                    response.valid = true;
                    return response;
                }
            }
        }
        if (!body.contains("result") || (body.at("result").is_array() && body.at("result").empty())) {
            if (response.last) {
                return bad("识别最终响应缺少结果。");
            }
            response.valid = true; // Metadata/acknowledgment; never substitutes for a final result.
            return response;
        }
        const auto &result_value = body.at("result");
        const auto &result = result_value.is_array() ? result_value.back() : result_value;
        if (!result.is_object()) {
            return bad("识别结果缺少有效文本字段。");
        }
        if (!result.contains("text")) {
            // The provider sends result.additions.log_id before any audio/text.
            // An intermediate metadata result is an ACK, not a transcript: it
            // must neither clear the latest snapshot nor satisfy the final gate.
            const bool metadata_only = !result.contains("utterances") ||
                (result.at("utterances").is_array() && result.at("utterances").empty());
            if (!response.last && metadata_only) {
                response.valid = true;
                return response;
            }
            return bad("识别结果缺少有效文本字段。");
        }
        if (!result.at("text").is_string()) {
            return bad("识别结果缺少有效文本字段。");
        }
        response.has_result = true;
        response.snapshot.full_text = result.at("text").get<std::string>();
        response.snapshot.provider_result_json = result.dump();
        if (result.contains("utterances")) {
            if (!result.at("utterances").is_array()) {
                return bad("识别分句格式无效。");
            }
            for (const auto &utterance : result.at("utterances")) {
                if (!utterance.is_object()) {
                    return bad("识别分句格式无效。");
                }
                const auto text = utterance.value("text", std::string());
                (utterance.value("definite", false) ? response.snapshot.stable_text
                                                     : response.snapshot.pending_text) += text;
            }
        } else {
            response.snapshot.pending_text = response.snapshot.full_text;
        }
    } catch (const nlohmann::json::exception &) {
        return bad("识别响应 JSON 无法解析或字段类型无效。");
    }
    response.valid = true;
    return response;
}

} // namespace asr_protocol
} // namespace voice_tsf_poc
