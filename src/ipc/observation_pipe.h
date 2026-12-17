#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <deque>
#include <thread>
#include <mutex>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>
namespace voice_tsf_poc {
#if defined(VOICE_TSF_ISOLATED_TEST) || defined(VOICE_TSF_CORE_TEST)
inline constexpr wchar_t kObservationPipe[]=L"\\\\.\\pipe\\VoiceTsf.Test.Observations.v1";
#else
inline constexpr wchar_t kObservationPipe[]=L"\\\\.\\pipe\\VoiceTsf.Observations.2B78F506.v1";
#endif
enum class ObservationKind:std::uint32_t {kSessionBegin=1,kStarted=2,kChanged=3,kStable=4,kEnded=5,kGap=6,kProgramChange=7};
enum class ObservationReason:std::uint32_t {kNone=0,kFocusChanged=1,kContextChanged=2,kDeactivated=3,kReadFailed=4,kPrivate=5,kCapacity=6,kSuperseded=7,kPipeLost=8,kQueueOverflow=9};
enum ObservationFlags:std::uint32_t {kObservationComposing=1,kObservationFinalRead=2};
inline constexpr std::uint32_t kObservationMaxUnits=1024*1024;
struct ObservationHeader {
    std::uint32_t magic=0x4f425331,version=1;
    ObservationKind kind=ObservationKind::kChanged;
    ObservationReason reason=ObservationReason::kNone;
    std::uint32_t pid=0,tid=0;
    std::uint64_t instance=0,source_seq=0,session=0,context=0,sampled_ms=0;
    std::uint32_t before_units=0,after_units=0,flags=0,reserved=0;
    std::uint64_t dropped_count=0;
};
static_assert(sizeof(ObservationHeader)==88,"Observation v1 fixed header");
struct ObservationEvent:ObservationHeader {std::wstring before,after;};
struct ObservationAck {std::uint32_t magic=0x4f424131,status=0;std::uint64_t source_seq=0;};
class ObservationClient {
 public:
    ~ObservationClient();
    bool Start(DWORD pid,DWORD tid,std::uint64_t instance);
    void Stop();
    void Queue(ObservationEvent event);
    bool Flush(DWORD timeout_ms);
#ifdef VOICE_TSF_ISOLATED_TEST
    std::vector<ObservationEvent> SnapshotForTest();
#endif
 private:
    void Run();
    void AddGapLocked();
    std::mutex mutex_;
    std::deque<ObservationEvent> queue_;
    std::size_t bytes_=0;
    std::uint64_t next_=0,dropped_=0,instance_=0;
    DWORD pid_=0,tid_=0;
    HANDLE stop_=nullptr,ready_=nullptr;
    std::thread worker_;
};
class ObservationServer {
 public:
    using Callback=std::function<bool(const ObservationEvent&)>;
    ~ObservationServer();
    bool Start(Callback callback);
    void Stop();
 private:
    struct Reader {std::thread thread;std::atomic<bool> done{false};};
    void Accept();
    void Read(HANDLE pipe);
    HANDLE stop_=nullptr;
    std::thread accept_;
    std::vector<std::unique_ptr<Reader>> readers_;
    Callback callback_;
};
}
