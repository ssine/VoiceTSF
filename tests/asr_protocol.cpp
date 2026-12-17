#include "asr/asr_protocol.h"

#include <cstdlib>
#include <iostream>
#include <limits>

using namespace voice_tsf_poc;
using namespace voice_tsf_poc::asr_protocol;

namespace {
void Check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

std::vector<std::uint8_t> Response(const std::string &body, bool final = false) {
    return BuildPacket(9, final ? 3 : 1, final ? -2 : 1,
                       reinterpret_cast<const std::uint8_t *>(body.data()), body.size());
}
} // namespace

int main() {
    const auto partial = ParseResponse(Response(R"({"result":{"text":"你好世界","utterances":[{"text":"你好","definite":true},{"text":"世界","definite":false}]}})"));
    Check(partial.valid && partial.has_result && !partial.last && partial.error.empty(), "partial response accepted");
    Check(partial.snapshot.stable_text == "你好" && partial.snapshot.pending_text == "世界", "stable/pending preserved");
    Check(!partial.snapshot.final_packet, "partial never acquires final marker");
    const auto final = ParseResponse(Response(R"({"payload_msg":{"result":[{"text":"最终文本"}]}})", true));
    Check(final.valid && final.last && final.has_result && final.snapshot.full_text == "最终文本", "final wrapper/array parsed");
    Check(ParseResponse(Response(R"({"result":{"text":""}})", true)).valid, "empty final is valid no-speech result");
    Check(ParseResponse(Response(R"({"audio_info":{"duration":20}})")).valid, "intermediate metadata acknowledged");
    // Sanitized shape observed from the live provider before any audio is sent.
    const std::string metadata_body = R"({"result":{"additions":{"log_id":"fixture-log-id"}}})";
    const auto metadata = ParseResponse(BuildPacket(9, 0, 0,
        reinterpret_cast<const std::uint8_t *>(metadata_body.data()), metadata_body.size()));
    Check(metadata.valid && !metadata.has_result && !metadata.last && metadata.error.empty(),
          "provider flags-0 metadata-only result is an acknowledgment");
    Check(!ParseResponse(Response(metadata_body, true)).valid, "metadata-only result cannot finish recognition");
    Check(ParseResponse(Response(R"({"result":{}})")).valid, "empty intermediate result is metadata");
    Check(ParseResponse(Response(R"({"result":{"utterances":[]}})")).valid, "empty intermediate utterances are metadata");
    Check(!ParseResponse(Response(R"({"result":{"utterances":[{"text":"unconfirmed"}]}})")).valid,
          "missing full text with real utterances is not metadata");
    Check(!ParseResponse(Response(R"({"result":{"utterances":{}}})")).valid, "malformed metadata utterances rejected");
    Check(!ParseResponse(Response(R"({"result":{"text":null}})")).valid, "null intermediate text remains invalid");
    Check(!ParseResponse(Response(R"({"result":null})")).valid, "null intermediate result remains invalid");
    Check(!ParseResponse(Response(R"({"audio_info":{"duration":20}})", true)).valid, "final without result rejected");
    Check(!ParseResponse(Response(R"({"result":[]})", true)).valid, "empty final result array rejected");
    Check(!ParseResponse(Response(R"({"result":{"text":123}})", true)).valid, "wrong text type rejected");
    Check(!ParseResponse(Response("not json", true)).valid, "invalid JSON rejected");
    Check(!ParseResponse(Response(R"({"result":{"text":"x","utterances":{}}})")).valid, "malformed utterances rejected");
    Check(!ParseResponse({0x10, 0x90, 0x11, 0}).valid, "zero length header rejected");
    auto truncated = Response(R"({"result":{"text":"x"}})", true);
    truncated.pop_back();
    Check(!ParseResponse(truncated).valid, "truncated payload is not clamped/accepted");
    auto trailing = Response(R"({"result":{"text":"x"}})", true);
    trailing.push_back(0);
    Check(!ParseResponse(trailing).valid, "unexpected trailing bytes rejected");
    auto positive_final_sequence = Response(R"({"result":{"text":"x"}})", true);
    positive_final_sequence[4] = positive_final_sequence[5] = positive_final_sequence[6] = 0;
    positive_final_sequence[7] = 7; // Live provider uses a positive counter even on flags=3.
    const auto positive_final = ParseResponse(positive_final_sequence);
    Check(positive_final.valid && positive_final.last && positive_final.snapshot.full_text == "x",
          "positive server sequence does not invalidate explicit final flag");
    auto negative_nonfinal_sequence = Response(R"({"result":{"text":"x"}})", true);
    negative_nonfinal_sequence[1] = 0x91;
    const auto negative_nonfinal = ParseResponse(negative_nonfinal_sequence);
    Check(negative_nonfinal.valid && !negative_nonfinal.last && !negative_nonfinal.snapshot.final_packet,
          "negative sequence cannot substitute for explicit final flag");
    Check(!ParseResponse({0x11, 0x91, 0x11, 0, 0}).valid, "truncated sequence remains invalid");
    auto wrong_gzip = Response(R"({"result":{"text":"x"}})");
    wrong_gzip[12] = 0;
    Check(!ParseResponse(wrong_gzip).valid, "corrupt gzip rejected");
    const std::string too_big(kMaxMessageBytes + 1, 'a');
    Check(!ParseResponse(Response(too_big)).valid, "decompression bomb bounded");
    std::vector<std::uint8_t> server_error{0x11, 0xf0, 0, 0};
    AppendBigEndian32(&server_error, 45000001);
    AppendBigEndian32(&server_error, 3);
    server_error.insert(server_error.end(), {'b', 'a', 'd'});
    const auto error = ParseResponse(server_error);
    Check(error.valid && error.code == 45000001 && !error.error.empty(), "binary server errors explicit");
    const auto json_error = ParseResponse(Response(R"({"code":45000001,"message":"bad"})"));
    Check(json_error.valid && json_error.code == 45000001 && !json_error.error.empty(), "JSON server errors explicit");
    const auto audio = BuildPacket(2, 3, -1, nullptr, 0);
    Check(audio.size() > 12 && audio[2] == 0x01, "audio payload uses raw serialization and permits empty final");
    const auto capacity = AudioCapacityBytes(false, 10000, 300);
    Check(capacity == 320000 && FitsAudioBudget(capacity - 2, 1, capacity), "streaming budget accepts exact capacity");
    Check(!FitsAudioBudget(capacity, 1, capacity), "streaming overflow fails before allocation");
    Check(!FitsAudioBudget(0, std::numeric_limits<std::size_t>::max(), capacity), "sample byte multiplication cannot overflow");
    Check(AudioCapacityBytes(true, 10000, 300) == 9600000, "whole recording gets separate bounded budget");
    std::cout << "ASR protocol/budget: metadata acknowledgment, strict final validation and budgets passed\n";
}
