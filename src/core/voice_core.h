#pragma once
#include "asr/audio_capture.h"
#include "asr/audio_ring.h"
#include "ipc/command_pipe_server.h"
#include "asr/doubao_asr_client.h"
#include "history/learning_store.h"
#include "history/vocabulary.h"
#include "history/text_history.h"
#include "ipc/observation_pipe.h"
#include <map>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <memory>
namespace voice_tsf_poc {
enum class CorePhase { kIdle,kPreparing,kListening,kProcessing,kCommitting,kSuccess,kCancelled,kFailure };
struct CoreView {
 CorePhase phase=CorePhase::kIdle;
 std::uint64_t sequence=0,revision=0,anchor_revision=0;
 bool locked=false,paused=false,has_anchor=false,learning_enabled=true;
 bool initialized=false,upgrading=false;
 HWND target_window=nullptr;
 ServiceEventHeader anchor;
 std::size_t hotword_count=0,connected_clients=0;
 std::uint32_t connected_hosts=0,compatible_old_hosts=0,refresh_hosts=0;
 std::wstring message,last_error;
};
enum class CoreLearningAction { kEnable,kDisable,kEnableEntry,kDisableEntry,kDeleteEntry,kUndoEvidence };
class VoiceCore final {
 public:
  explicit VoiceCore(std::filesystem::path base);
  ~VoiceCore();
  bool Start();
  void Shutdown();
  bool RequestStart(HWND target);
  void RequestStop();
  void RequestCancel();
  void SetLocked(bool value);
  void SetPaused(bool value);
  bool PrepareUpgrade(std::uint64_t token);
  bool ReleaseUpgrade(std::uint64_t token);
  bool ExitForUpgrade(std::uint64_t token);
  bool RequestLearning(CoreLearningAction action,std::uint64_t id=0);
  CoreView View() const;
  LearningSnapshot Learning() const;
  bool SessionOpen() const {return active_.load()!=0;}
  bool Recording() const {return recording_.load();}
  float AudioRms() const {return rms_.load();}
 private:
#ifdef VOICE_TSF_CORE_TEST
  friend struct VoiceCoreTestAccess;
#endif
  struct StartTarget{HWND window;DWORD pid,tid;std::uint64_t sequence;};
  struct LearnedCommand{CoreLearningAction action;std::uint64_t id;};
  struct CommitRecord { std::uint64_t sequence; DWORD pid; std::string app,text; ULONGLONG time;
    std::string context,baseline;bool observable=true;std::vector<std::string> temporary_words;bool learning_closed=false,learning_composing=false; };
  void Run(); void Begin(const StartTarget&); void Tick(); void StopAudio();
  void FinishSuccess(const std::string&); void End(bool cancelled,const std::wstring& reason);
  void ProcessEvents(); void DrainAudio(); void Publish(CorePhase,const std::wstring& message={});
  void RefreshLearning(); void OnEvent(const ServiceEvent&); void Fail(const std::wstring&);
  void FailAsr(const std::wstring& fallback);
  bool OnObservation(const ObservationEvent&);
  void Log(const std::string&,HistoryJson,std::uint64_t sequence=0);
  void LogRequest(const VoiceConfig&,const std::string& pass);
  DoubaoAsrClient::TranscriptCallback HistoryCallback(std::uint64_t,const std::string& pass);
  bool SaveRecord(const std::filesystem::path&,const std::string&,const std::string&,const std::string&);
  std::filesystem::path base_; CommandPipeServer pipe_; AudioCapture audio_;
  LearningStore learning_; Vocabulary vocabulary_; VoiceConfig config_;
  TextHistory history_; ObservationServer observation_server_;
  std::deque<ObservationEvent> observations_pending_;
  std::map<std::uint64_t,std::uint64_t> observation_seen_;
  std::map<std::uint64_t,std::string> session_apps_;
  std::uint64_t observed_begin_=0;
  std::string context_id_;
  HistoryJson request_sources_=HistoryJson::array();
  std::shared_ptr<DoubaoAsrClient> asr_,published_asr_;
  AudioRing<16000*4> audio_ring_; std::atomic<float> rms_{0};
  std::atomic<bool> shutdown_{false},recording_{false},stop_requested_{false},cancel_requested_{false},lost_{false},audio_overflow_{false};
  std::atomic<std::uint64_t> active_{0},next_sequence_{0};
  mutable std::mutex mutex_; std::condition_variable wake_; std::thread worker_;
  CoreView view_; LearningSnapshot learning_view_;
  std::deque<StartTarget> starts_; std::deque<ServiceEvent> events_; std::deque<LearnedCommand> learning_commands_;
  bool event_overflow_=false; std::wstring lost_reason_;
  std::deque<CommitRecord> commits_;
  std::vector<float> recorded_; std::string live_raw_,app_,context_;
  DWORD target_pid_=0; ULONGLONG started_=0,last_preview_=0,terminal_time_=0;
  bool final_pass_=false,pending_final_=false,begin_attempted_=false;
  std::uint64_t upgrade_token_=0;
  ULONGLONG upgrade_deadline_=0;
  bool upgrade_exiting_=false;
};
}
