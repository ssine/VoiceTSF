#include "core/voice_core.h"
#include "history/correction_evidence.h"
#include "build_info.h"
#include "text_utils.h"
#include "asr/asr_request.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
namespace voice_tsf_poc {
namespace {
std::filesystem::path Resolve(const std::filesystem::path& base,const std::filesystem::path& p){return p.is_absolute()?p:base/p;}
std::string AppName(DWORD pid){HANDLE h=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);if(!h)return "Unknown";std::wstring path(32768,0);DWORD n=static_cast<DWORD>(path.size());bool ok=QueryFullProcessImageNameW(h,0,path.data(),&n)!=FALSE;CloseHandle(h);if(!ok)return "Unknown";path.resize(n);return WideToUtf8(std::filesystem::path(path).filename().wstring());}
std::string Stamp(){SYSTEMTIME s{};GetLocalTime(&s);char b[40]{};snprintf(b,sizeof(b),"%04u-%02u-%02uT%02u:%02u:%02u.%03u",s.wYear,s.wMonth,s.wDay,s.wHour,s.wMinute,s.wSecond,s.wMilliseconds);return b;}
}
VoiceCore::VoiceCore(std::filesystem::path base):base_(std::move(base)),learning_(base_/L"learned_words.json"),history_(base_){
 FILETIME ft{};GetSystemTimeAsFileTime(&ft);next_sequence_.store((static_cast<std::uint64_t>(ft.dwHighDateTime)<<32)|ft.dwLowDateTime);
}
VoiceCore::~VoiceCore(){Shutdown();}
bool VoiceCore::Start(){
 if(worker_.joinable())return true;
 pipe_.SetEventCallback([this](const ServiceEvent& event){OnEvent(event);});
 if(!history_.Start())return false;
 if(!observation_server_.Start([this](const ObservationEvent& event){return OnObservation(event);}))return false;
 if(!pipe_.Start())return false;
 worker_=std::thread([this]{Run();});return true;
}
void VoiceCore::Shutdown(){
 if(!worker_.joinable())return;
 shutdown_.store(true);RequestCancel();wake_.notify_all();worker_.join();pipe_.SetEventCallback({});pipe_.Stop();observation_server_.Stop();history_.Stop();
}
bool VoiceCore::RequestStart(HWND target){
 if(!target || shutdown_.load())return false;
 std::lock_guard<std::mutex> lock(mutex_);
 if(view_.paused||view_.upgrading||active_.load()!=0||!starts_.empty())return false;
 DWORD pid=0;DWORD tid=GetWindowThreadProcessId(target,&pid);if(!pid||!tid)return false;
 const auto seq=++next_sequence_;
 cancel_requested_.store(false);lost_.store(false);stop_requested_.store(false);audio_overflow_.store(false);
 active_.store(seq);view_.sequence=seq;view_.has_anchor=false;view_.anchor_revision=0;view_.target_window=target;
 view_.locked=false;view_.phase=CorePhase::kPreparing;view_.message=L"正在准备";++view_.revision;
 starts_.push_back({target,pid,tid,seq});wake_.notify_one();return true;
}
void VoiceCore::RequestStop(){if(active_.load()){stop_requested_.store(true);wake_.notify_one();}}
void VoiceCore::RequestCancel(){
 std::uint64_t seq=0;std::shared_ptr<DoubaoAsrClient> client;
 {std::lock_guard<std::mutex>lock(mutex_);seq=active_.load();if(!seq)return;
  cancel_requested_.store(true);client=std::atomic_load(&published_asr_);}
 // Capture the client under the same session gate. A delayed cancel must never
 // look up and abort the next session's newly published network client.
 pipe_.RequestCancel(seq);if(client)client->RequestCancel();wake_.notify_one();
}
void VoiceCore::SetLocked(bool value){std::lock_guard<std::mutex>lock(mutex_);view_.locked=value;++view_.revision;}
void VoiceCore::SetPaused(bool value){{std::lock_guard<std::mutex>lock(mutex_);view_.paused=value;++view_.revision;}if(value)RequestCancel();}
bool VoiceCore::PrepareUpgrade(std::uint64_t token){
 std::lock_guard<std::mutex> lock(mutex_);
 if(!token||active_.load()||!starts_.empty()||!learning_commands_.empty()||shutdown_.load()||upgrade_exiting_)return false;
 if(upgrade_token_&&upgrade_token_!=token&&GetTickCount64()<upgrade_deadline_)return false;
 upgrade_token_=token;
#ifdef VOICE_TSF_CORE_TEST
 upgrade_deadline_=GetTickCount64()+200;
#else
 upgrade_deadline_=GetTickCount64()+30000;
#endif
 view_.upgrading=true;++view_.revision;return true;
}
bool VoiceCore::ReleaseUpgrade(std::uint64_t token){
 std::lock_guard<std::mutex> lock(mutex_);
 if(!token||token!=upgrade_token_||upgrade_exiting_)return false;
 upgrade_token_=0;view_.upgrading=false;++view_.revision;return true;
}
bool VoiceCore::ExitForUpgrade(std::uint64_t token){
 std::lock_guard<std::mutex> lock(mutex_);
 if(!token||token!=upgrade_token_||!view_.upgrading||active_.load()||GetTickCount64()>=upgrade_deadline_)return false;
 upgrade_exiting_=true;return true;
}
bool VoiceCore::RequestLearning(CoreLearningAction action,std::uint64_t id){
 std::lock_guard<std::mutex>lock(mutex_);if(learning_commands_.size()<64)learning_commands_.push_back({action,id});
 else {view_.last_error=L"词库操作过多，请稍后重试。";++view_.revision;return false;}wake_.notify_one();return true;
}
CoreView VoiceCore::View()const{std::lock_guard<std::mutex>lock(mutex_);return view_;}
LearningSnapshot VoiceCore::Learning()const{std::lock_guard<std::mutex>lock(mutex_);return learning_view_;}
void VoiceCore::Publish(CorePhase phase,const std::wstring& message){
 std::lock_guard<std::mutex>lock(mutex_);view_.phase=phase;view_.message=message;
 if(phase==CorePhase::kFailure)view_.last_error=message;
 if(phase==CorePhase::kSuccess)view_.last_error.clear();
 ++view_.revision;
}
void VoiceCore::RefreshLearning(){auto snapshot=learning_.Snapshot();std::lock_guard<std::mutex>lock(mutex_);learning_view_=std::move(snapshot);view_.learning_enabled=learning_view_.enabled;++view_.revision;}
void VoiceCore::OnEvent(const ServiceEvent& event){
 if(shutdown_.load())return;
 std::shared_ptr<DoubaoAsrClient> cancel_client;bool cancel_session=false;
 {
  std::lock_guard<std::mutex>lock(mutex_);
  const bool current=event.sequence!=0&&event.sequence==active_.load()&&event.sequence==view_.sequence;
  if(event.kind==ServiceEventKind::kCaret){
   if(!current||event.sampled_ms+1000<GetTickCount64())return;
   if(view_.has_anchor&&event.revision<=view_.anchor.revision)return;
   view_.anchor=event;view_.has_anchor=true;++view_.anchor_revision;return;
  }
  if(event.kind==ServiceEventKind::kSessionLost&&current){
   lost_reason_=(event.flags&kTextConflict)?L"输入位置或文字已改变，本次输入已停止。":L"原输入框已失去焦点，本次输入已停止。";
   view_.has_anchor=false;view_.target_window=nullptr;++view_.anchor_revision;
   lost_.store(true);cancel_requested_.store(true);cancel_session=true;cancel_client=std::atomic_load(&published_asr_);
  }
  if(event.kind==ServiceEventKind::kUserCorrection){if(events_.size()<64)events_.push_back(event);else event_overflow_=true;}
 }
 if(cancel_session){pipe_.RequestCancel(event.sequence);if(cancel_client)cancel_client->RequestCancel();}
 wake_.notify_one();
}
void VoiceCore::Run(){
 std::string error;learning_.Load(&error);RefreshLearning();
 // Startup health checks are local; no microphone or remote ASR is opened.
 std::string config_error;
 const bool configured=LoadVoiceConfig(base_/L"config.toml",&config_,&config_error)&&
     vocabulary_.Load(Resolve(base_,config_.vocabulary_file),&config_error);
 if(configured)vocabulary_.AddLearnedHotwords(learning_.ActiveHotwords());
 {std::lock_guard<std::mutex>lock(mutex_);view_.initialized=configured&&error.empty();view_.hotword_count=vocabulary_.HotwordCount();
  if(!configured)view_.last_error=Utf8ToWide(config_error);}
 if(!error.empty()){std::lock_guard<std::mutex>lock(mutex_);view_.last_error=Utf8ToWide(error);}
 while(!shutdown_.load()){
  try{
   StartTarget target{};bool have_start=false;
   {std::unique_lock<std::mutex>lock(mutex_);wake_.wait_for(lock,std::chrono::milliseconds(15));
    if(!starts_.empty()){target=starts_.front();starts_.pop_front();have_start=true;}}
   if(shutdown_.load())break;
   ProcessEvents();
   if(have_start)Begin(target);
   ProcessEvents();Tick();
   {const auto error=history_.Error();if(!error.empty()){std::lock_guard<std::mutex>lock(mutex_);view_.last_error=Utf8ToWide(error);}}
   {const auto hosts=pipe_.HostsSnapshot();std::uint32_t connected=0,old=0,refresh=0;
    for(const auto& h:hosts)if(h.connected){++connected;if(h.safe_to_begin&&!h.current)++old;if(h.needs_refresh)++refresh;}
    std::lock_guard<std::mutex>lock(mutex_);view_.connected_clients=connected;view_.connected_hosts=connected;view_.compatible_old_hosts=old;view_.refresh_hosts=refresh;}
  }catch(const std::exception& e){Fail(L"输入服务异常："+Utf8ToWide(e.what()));}
 }
 if(active_.load())End(true,L"服务已退出");
 StopAudio();if(asr_){asr_->RequestCancel();asr_->Cancel();asr_.reset();}
 std::atomic_store(&published_asr_,std::shared_ptr<DoubaoAsrClient>{});
}
void VoiceCore::Begin(const StartTarget& target){
 live_raw_.clear();recorded_.clear();audio_ring_.Reset();rms_.store(0);final_pass_=pending_final_=begin_attempted_=false;
 target_pid_=target.pid;app_=AppName(target.pid);started_=GetTickCount64();last_preview_=0;context_id_.clear();request_sources_=HistoryJson::array();
 {std::lock_guard<std::mutex> lock(mutex_);session_apps_[target.sequence]=app_;while(session_apps_.size()>1024)session_apps_.erase(session_apps_.begin());}
 Log("session_started",{{"app",app_},{"pid",target.pid},{"tid",target.tid},{"audio_retained",false},{"build_id",kBuildId}},target.sequence);
 if(cancel_requested_.load()){End(true,L"已取消");return;}
 config_=VoiceConfig{};std::string error;
 if(!LoadVoiceConfig(base_/L"config.toml",&config_,&error)){Fail(Utf8ToWide(error));return;}
 if(!vocabulary_.Load(Resolve(base_,config_.vocabulary_file),&error)){Fail(Utf8ToWide(error));return;}
 vocabulary_.AddLearnedHotwords(learning_.ActiveHotwords());
 {std::lock_guard<std::mutex>lock(mutex_);view_.hotword_count=vocabulary_.HotwordCount();}
 #ifndef VOICE_TSF_CORE_TEST
 if(!IsWindow(target.window)||GetForegroundWindow()!=target.window){
  {std::lock_guard<std::mutex>lock(mutex_);view_.target_window=nullptr;view_.has_anchor=false;++view_.anchor_revision;}
  Fail(L"开始输入前目标窗口已改变，请重新按键。");return;}
#endif
 begin_attempted_=true;
 if(!pipe_.Begin(target.sequence,target.pid,target.tid,target.window)){
  if(cancel_requested_.load())End(true,L"已取消");
  else Fail(L"当前输入框没有可用的新版 Voice TSF 实例，请重新打开目标应用。");
  return;
 }
 if(cancel_requested_.load()){End(true,L"已取消");return;}
 const auto bound_host=pipe_.CurrentHost();
 if(bound_host.process_id){
  target_pid_=bound_host.process_id;app_=AppName(target_pid_);
  {std::lock_guard<std::mutex> lock(mutex_);session_apps_[target.sequence]=app_;}
  Log("session_bound",{{"app",app_},{"pid",target_pid_},{"tid",bound_host.thread_id},{"foreground_pid",target.pid}},target.sequence);
 }
 context_id_=pipe_.CurrentContext();
 // A capable host enqueues its latest observation before acknowledging Begin.
 // Await that ordered observation stream briefly, before opening the microphone.
 if(!context_id_.empty()){
  std::unique_lock<std::mutex> lock(mutex_);
  wake_.wait_for(lock,std::chrono::milliseconds(180),[&]{return observed_begin_==target.sequence||cancel_requested_.load();});
 }
 ProcessEvents();
 std::vector<std::string> recent,priority;
 std::vector<const CommitRecord*> relevant;
 if(!context_id_.empty())for(const auto& r:commits_)if(r.observable&&r.context==context_id_&&GetTickCount64()-r.time<300000)relevant.push_back(&r);
 std::sort(relevant.begin(),relevant.end(),[](const auto* a,const auto* b){return a->time>b->time;});
 for(const auto* r:relevant){
  if(config_.enable_history_context){recent.push_back(r->text);request_sources_.push_back({{"session_id",std::to_string(r->sequence)},{"text",r->text},{"source","latest_observed"}});}
  if(learning_.Snapshot().enabled)priority.insert(priority.end(),r->temporary_words.begin(),r->temporary_words.end());
 }
 if(learning_.Snapshot().enabled){
  HistoryJson memories=HistoryJson::array();
  try{memories=TextHistory::Memories(base_);}catch(const std::exception& e){std::lock_guard<std::mutex> lock(mutex_);view_.last_error=L"Agent 词库暂时无法读取："+Utf8ToWide(e.what());}
  for(const auto& memory:memories){
   if(memory.value("status",std::string())!="active"||!memory.value("effective_active",false))continue;
   const auto learned=learning_.Snapshot();
   if(std::any_of(learned.entries.begin(),learned.entries.end(),[&](const auto& entry){return entry.disabled&&entry.after==memory.value("text",std::string());}))continue;
   const auto& scope=memory.at("scope");const auto type=scope.value("type",std::string()),key=scope.value("key",std::string());
   if(type=="global"||(type=="app"&&key==app_)||(type=="context"&&!context_id_.empty()&&key==context_id_)){
    priority.push_back(memory.at("text").get<std::string>());
    request_sources_.push_back({{"memory_id",memory.at("id")},{"text",memory.at("text")},{"source","agent_memory"}});
   }
  }
 }
 // Do not start the network or microphone after release during TSF preparation.
 if(stop_requested_.load()||cancel_requested_.load()){End(true,L"已取消");return;}
 context_=vocabulary_.BuildDoubaoContext(recent,config_.enable_nonstream,priority);
 LogRequest(config_,"stream");
 asr_=std::make_shared<DoubaoAsrClient>(config_,context_,HistoryCallback(target.sequence,"stream"));
 std::atomic_store(&published_asr_,asr_);
 if(!asr_->Start()){if(cancel_requested_.load())End(true,L"已取消");else FailAsr(L"识别服务无法启动，请检查配置。");return;}
 if(config_.whole_session_final)recorded_.reserve(static_cast<std::size_t>(config_.max_whole_session_seconds)*16000);
 if(stop_requested_.load()||cancel_requested_.load()){End(true,L"已取消");return;}
 if(!audio_.Start([this](const float* samples,std::size_t count){
   if(stop_requested_.load()||cancel_requested_.load()||shutdown_.load())return;
   double sum=0;for(std::size_t i=0;i<count;++i)sum+=samples[i]*samples[i];
   rms_.store(count?static_cast<float>(std::sqrt(sum/count)):0);
   if(!audio_ring_.Write(samples,count))audio_overflow_.store(true);
 })) {Fail(L"无法打开录音设备。");return;}
 recording_.store(true);started_=GetTickCount64();
 // Audio starts promptly and is bounded while the connection is preparing.
 // The overlay changes to Listening only when the network handshake is ready.
 if(cancel_requested_.load())End(true,L"已取消");
}
void VoiceCore::DrainAudio(){
 if(!asr_)return;
 std::array<float,4096> buffer{};std::size_t n=0;
 while((n=audio_ring_.Read(buffer.data(),buffer.size()))){
  if(config_.whole_session_final){
   const auto limit=static_cast<std::size_t>(config_.max_whole_session_seconds)*16000;
   if(recorded_.size()+n>limit){audio_overflow_.store(true);return;}
   recorded_.insert(recorded_.end(),buffer.data(),buffer.data()+n);
  }
  asr_->PushFloatSamples(buffer.data(),n);
 }
}
void VoiceCore::StopAudio(){audio_.Stop();recording_.store(false);rms_.store(0);}
void VoiceCore::Tick(){
 {std::lock_guard<std::mutex>lock(mutex_);
  if(view_.upgrading&&!upgrade_exiting_&&GetTickCount64()>=upgrade_deadline_){upgrade_token_=0;view_.upgrading=false;++view_.revision;}}
 if(!active_.load()){
  if(terminal_time_ && GetTickCount64()-terminal_time_>1300){terminal_time_=0;Publish(CorePhase::kIdle);}
  return;
 }
 if(cancel_requested_.load()){
  std::wstring reason=L"已取消";if(lost_.load()){std::lock_guard<std::mutex>lock(mutex_);reason=lost_reason_;}
  End(!lost_.load(),reason);return;
 }
 if(!asr_)return;
 DrainAudio();
 if(audio_overflow_.load()){Fail(L"音频积压或录音时长超过上限，已停止并保留可恢复文字。");return;}
 if(recording_.load() && asr_->Ready() && View().phase==CorePhase::kPreparing)Publish(CorePhase::kListening);
 if(recording_.load() && GetTickCount64()-started_>1800000){Fail(L"录音达到30分钟上限，已停止。");return;}
 if(recording_.load()&&stop_requested_.exchange(false)){
  StopAudio();DrainAudio();
  if(GetTickCount64()-started_<250){End(true,L"录音时间过短，已取消");return;}
  Publish(CorePhase::kProcessing,L"正在整理");
  if(config_.whole_session_final){pending_final_=true;asr_->RequestCancel();}else asr_->RequestFinish();
 }
 if(pending_final_){
  if(!asr_->Finished())return;
  asr_->Cancel();VoiceConfig final_config=config_;final_config.endpoint=config_.final_endpoint;
  final_config.enable_nonstream=false;final_config.buffered_audio_input=true;
  LogRequest(final_config,"whole_session_final");
  asr_=std::make_shared<DoubaoAsrClient>(final_config,context_,HistoryCallback(active_.load(),"whole_session_final"));
  std::atomic_store(&published_asr_,asr_);pending_final_=false;final_pass_=true;
  if(cancel_requested_.load()){End(true,L"已取消");return;}
  if(!asr_->Start()){if(cancel_requested_.load())End(true,L"已取消");else FailAsr(L"无法启动整段最终识别。");return;}
  asr_->PushFloatSamples(recorded_.data(),recorded_.size());recorded_.clear();asr_->RequestFinish();return;
 }
 const auto latest=asr_->LatestSnapshot();
 const std::string text=latest.full_text.empty()?latest.stable_text+latest.pending_text:latest.full_text;
 if(!final_pass_&&!text.empty()&&text!=live_raw_&&GetTickCount64()-last_preview_>=45){
  live_raw_=text;last_preview_=GetTickCount64();
  Log("preview_transform",{{"raw",text},{"output",vocabulary_.Apply(text)},{"generated_by","local_rules"}});
  if(!pipe_.Update(active_.load(),Utf8ToWide(vocabulary_.Apply(text)))){
   if(cancel_requested_.load())return;
   Fail(L"原输入框暂时无法写入，本次输入已停止。");return;
  }
 }
 if(!asr_->Finished())return;
 if(recording_.load()){FailAsr(L"识别连接提前结束，本次内容已停止写入。");return;}
 if(!asr_->Succeeded()){
  FailAsr(L"未收到完整的最终识别结果。");return;
 }
 const auto final=asr_->Finish();
 if(final.empty()){Fail(L"最终识别没有返回文本。");return;}
 if(cancel_requested_.load())return;
 FinishSuccess(final);
}
void VoiceCore::FinishSuccess(const std::string& raw){
 const auto seq=active_.load();const auto output=vocabulary_.Apply(raw);
 Log("final_transform",{{"raw",raw},{"output",output},{"generated_by","local_rules"}},seq);
 Publish(CorePhase::kCommitting,L"正在写入");
 // The DLL arbitrates cancellation against actual edit execution. A successful
 // commit wins even if Escape arrives after the atomic insertion already ran.
 const bool applied=pipe_.Commit(seq,Utf8ToWide(output));
 if(!applied){if(cancel_requested_.load())End(!lost_.load(),L"输入已结束");else Fail(L"最终文本未能确认写入，已保留草稿。");return;}
 pipe_.EndSession();recording_.store(false);
 bool saved=SaveRecord(Resolve(base_,config_.corrections_file),raw,output,"committed");
 Log("commit_confirmed",{{"app",app_},{"raw",raw},{"output",output},{"context_id",context_id_},{"user_confirmed",false}},seq);
 CommitRecord record{seq,target_pid_,app_,output,GetTickCount64(),context_id_,output,true,{}};
 commits_.push_back(std::move(record));while(commits_.size()>256)commits_.pop_front();
 asr_.reset();std::atomic_store(&published_asr_,std::shared_ptr<DoubaoAsrClient>{});recorded_.clear();
 {std::lock_guard<std::mutex>lock(mutex_);view_.locked=false;}
 Publish(CorePhase::kSuccess,saved?L"已输入":L"已输入，历史保存失败");
 if(!saved){std::lock_guard<std::mutex>lock(mutex_);view_.last_error=L"文本已输入，但历史记录未能写入。";}
 terminal_time_=GetTickCount64();active_.store(0);
}
void VoiceCore::Fail(const std::wstring& message){End(false,message);}
void VoiceCore::FailAsr(const std::wstring& fallback){
 // Capture before End() cancels/releases the client. LastError is constructed
 // locally by the ASR client (numeric HTTP/provider codes, no response bodies).
 const auto error=asr_?asr_->LastError():std::string();
 const auto message=error.empty()?fallback:Utf8ToWide(error);
 try{
  const auto view=View();
  const char* phase=view.phase==CorePhase::kPreparing?"preparing":
      view.phase==CorePhase::kListening?"listening":"processing";
  const auto record=nlohmann::json{{"time",Stamp()},{"version",kReleaseVersion},{"build_id",kBuildId},
      {"sequence",view.sequence},{"phase",phase},{"elapsed_ms",GetTickCount64()-started_},
      {"final_pass",final_pass_},{"error",WideToUtf8(message)}}.dump()+"\n";
  const auto path=base_/L"asr-errors.jsonl";
  constexpr std::uintmax_t limit=512*1024;
  std::error_code ec;const auto size=std::filesystem::file_size(path,ec);
  bool writable=record.size()<=limit;
  if(writable&&!ec&&size+record.size()>limit){
   writable=MoveFileExW(path.c_str(),(base_/L"asr-errors.previous.jsonl").c_str(),MOVEFILE_REPLACE_EXISTING)!=FALSE;
  }
  if(writable){
   HANDLE file=CreateFileW(path.c_str(),FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
   if(file!=INVALID_HANDLE_VALUE){DWORD written=0;WriteFile(file,record.data(),static_cast<DWORD>(record.size()),&written,nullptr);FlushFileBuffers(file);CloseHandle(file);}
  }
 }catch(...){/* Diagnostic storage must never prevent session cleanup. */}
 Fail(message);
}
void VoiceCore::End(bool cancelled,const std::wstring& reason){
 const auto seq=active_.load();StopAudio();
 auto client=asr_;if(client){client->RequestCancel();const auto snap=client->LatestSnapshot();if(!snap.full_text.empty())live_raw_=snap.full_text;}
 pipe_.RequestCancel(seq);bool restored=(seq&&begin_attempted_)?pipe_.Cancel(seq):true;pipe_.EndSession();
 std::atomic_store(&published_asr_,std::shared_ptr<DoubaoAsrClient>{});
 if(client)client->Cancel();
 asr_.reset();recorded_.clear();audio_ring_.Reset();
 Log(cancelled?"session_cancelled":"session_failed",{{"text",live_raw_},{"reason",WideToUtf8(reason)},{"restoration_ack",restored}},seq);
 std::wstring message=reason;
 if((!cancelled||!restored)&&!live_raw_.empty()){
  bool saved=SaveRecord(base_/L"drafts.jsonl",live_raw_,vocabulary_.Apply(live_raw_),restored?"draft":"unconfirmed");
  message+=saved?L" 草稿已保留。":L" 草稿保存失败。";
  if(!restored)message+=L" 原文恢复未确认，请检查原输入框。";
 }
 {std::lock_guard<std::mutex>lock(mutex_);view_.locked=false;}
 Publish(cancelled&&restored?CorePhase::kCancelled:CorePhase::kFailure,message);terminal_time_=GetTickCount64();active_.store(0);
}
bool VoiceCore::SaveRecord(const std::filesystem::path& path,const std::string& raw,const std::string& output,const std::string& status){
 try{
  if(!TextHistory::Enabled(base_))return true;
  auto record=nlohmann::json{{"time",Stamp()},{"sequence",View().sequence},{"app",app_},{"raw",raw},{"output",output},{"status",status},{"hotword_count",vocabulary_.HotwordCount()}}.dump()+"\n";
  HANDLE file=CreateFileW(path.c_str(),FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
  if(file==INVALID_HANDLE_VALUE)return false;
  DWORD written=0;
  bool ok=WriteFile(file,record.data(),static_cast<DWORD>(record.size()),&written,nullptr)&&written==record.size()&&FlushFileBuffers(file);CloseHandle(file);return ok;
 }catch(...){return false;}
}
void VoiceCore::ProcessEvents(){
 std::deque<ServiceEvent> events;std::deque<LearnedCommand> commands;std::deque<ObservationEvent> observations;bool overflow=false;
 {std::lock_guard<std::mutex>lock(mutex_);events.swap(events_);commands.swap(learning_commands_);observations.swap(observations_pending_);overflow=event_overflow_;event_overflow_=false;}
 if(overflow){std::lock_guard<std::mutex>lock(mutex_);view_.last_error=L"纠错事件过多，部分学习已跳过；输入不受影响。";++view_.revision;}
 bool changed=false;std::string error;
 for(const auto& event:observations){
  if(event.kind==ObservationKind::kGap&&!event.session){
   const auto prefix=std::to_string(event.instance)+":";
   for(auto& record:commits_)if(record.context.compare(0,prefix.size(),prefix)==0){record.observable=false;record.learning_closed=true;record.temporary_words.clear();}
   continue;
  }
  auto it=std::find_if(commits_.begin(),commits_.end(),[&](const auto& r){return r.sequence==event.session;});
  if(it==commits_.end())continue;
  if(event.kind==ObservationKind::kEnded||event.kind==ObservationKind::kGap){it->observable=false;it->learning_closed=true;it->temporary_words.clear();continue;}
  if(it->learning_closed)continue;
  if(event.kind!=ObservationKind::kChanged&&event.kind!=ObservationKind::kStable&&event.kind!=ObservationKind::kProgramChange)continue;
  it->observable=true;
  const auto after=WideToUtf8(event.after);
  if(!event.after.empty()&&after.empty()){it->temporary_words.clear();continue;}
  if(!(event.flags&kObservationComposing)&&correction_evidence::Blank(after)){
   // A rapid send may clear before the debounce checkpoint. Only retain a
   // correction whose preceding external snapshot was actually observed.
   if(event.kind==ObservationKind::kChanged&&!it->learning_composing&&it->text==WideToUtf8(event.before))
    changed|=learning_.Observe(event.session,it->app,it->baseline,it->text,&error);
   it->text.clear();it->temporary_words.clear();it->observable=false;it->learning_closed=true;continue;
  }
  it->text=after;it->time=event.sampled_ms;it->temporary_words.clear();it->learning_composing=(event.flags&kObservationComposing)!=0;
  if(event.kind==ObservationKind::kProgramChange)it->baseline=after;
  if(event.kind!=ObservationKind::kProgramChange&&!(event.flags&kObservationComposing)&&after!=it->baseline){
   CorrectionCandidate candidate;
   if(ExtractCorrectionCandidate(it->baseline,after,&candidate)&&candidate.automatic_hotword){
    const auto learned=learning_.Snapshot();
    if(std::none_of(learned.entries.begin(),learned.entries.end(),[&](const auto& entry){return entry.disabled&&entry.after==candidate.after;}))it->temporary_words.push_back(candidate.after);
   }
  }
  if(event.kind==ObservationKind::kChanged&&!(event.flags&kObservationComposing))changed|=learning_.RetractMissing(event.session,after,&error);
  if(event.kind==ObservationKind::kStable&&!it->learning_composing)changed|=learning_.Observe(event.session,it->app,it->baseline,after,&error);
 }
 for(const auto& event:events){
  auto it=std::find_if(commits_.begin(),commits_.end(),[&](const auto& record){return record.sequence==event.sequence;});
  if(it==commits_.end()||GetTickCount64()-it->time>300000)continue;
  Log("legacy_external_change",{{"app",it->app},{"before",WideToUtf8(event.before)},{"after",WideToUtf8(event.after)},{"coverage","legacy_debounced_single_range"},{"actor","unknown_external"}},event.sequence);
  if(it->learning_closed)continue;
  it->text=WideToUtf8(event.after);it->time=GetTickCount64();
  if(correction_evidence::Blank(it->text)){it->observable=false;it->learning_closed=true;it->temporary_words.clear();continue;}
  changed|=learning_.RetractMissing(event.sequence,it->text,&error);
  changed|=learning_.Observe(event.sequence,it->app,WideToUtf8(event.before),it->text,&error);
 }
 for(const auto& cmd:commands){
  Log("learning_feedback",{{"action",static_cast<int>(cmd.action)},{"entry_id",cmd.id}});
  if(cmd.action==CoreLearningAction::kDisableEntry||cmd.action==CoreLearningAction::kDeleteEntry||cmd.action==CoreLearningAction::kUndoEvidence){
    for(const auto& entry:learning_.Snapshot().entries)if(entry.id==cmd.id)for(auto& record:commits_)
      record.temporary_words.erase(std::remove(record.temporary_words.begin(),record.temporary_words.end(),entry.after),record.temporary_words.end());
  }
  switch(cmd.action){
   case CoreLearningAction::kEnable:changed|=learning_.SetEnabled(true,&error);break;
   case CoreLearningAction::kDisable:changed|=learning_.SetEnabled(false,&error);break;
   case CoreLearningAction::kEnableEntry:changed|=learning_.SetEntryEnabled(cmd.id,true,&error);break;
   case CoreLearningAction::kDisableEntry:changed|=learning_.SetEntryEnabled(cmd.id,false,&error);break;
   case CoreLearningAction::kDeleteEntry:changed|=learning_.DeleteEntry(cmd.id,&error);break;
   case CoreLearningAction::kUndoEvidence:changed|=learning_.UndoLastEvidence(cmd.id,&error);break;
  }
 }
 if(changed||!commands.empty())RefreshLearning();
 if(!error.empty()){std::lock_guard<std::mutex>lock(mutex_);view_.last_error=Utf8ToWide(error);++view_.revision;}
}
void VoiceCore::Log(const std::string& kind,HistoryJson data,std::uint64_t sequence){
 try{
  HistoryRecord record;record.session=std::to_string(sequence?sequence:active_.load());record.kind=kind;record.data=std::move(data);
  if(record.session=="0")record.session.clear();
  history_.Enqueue(std::move(record));
 }catch(...){std::lock_guard<std::mutex> lock(mutex_);view_.last_error=L"文本历史未能保存，输入仍可继续。";}
}
void VoiceCore::LogRequest(const VoiceConfig& config,const std::string& pass){
 HistoryJson revision=nullptr;
 try{revision=TextHistory::State(base_).value("memory_revision",0LL);}catch(...){}
 Log("asr_request",{{"pass",pass},{"body",BuildAsrRequest(config,context_)},{"resource_id",config.resource_id},
   {"context_id",context_id_},{"selection_candidates",request_sources_},{"selection_version","context-v1-conservative-600"},{"memory_revision",revision}});
}
DoubaoAsrClient::TranscriptCallback VoiceCore::HistoryCallback(std::uint64_t sequence,const std::string& pass){
 return [this,sequence,pass](const TranscriptSnapshot& snapshot){
  try{Log(snapshot.final_packet?"asr_final":"asr_partial",{{"text",snapshot.full_text},{"stable_text",snapshot.stable_text},{"pending_text",snapshot.pending_text},
   {"provider_result_json",snapshot.provider_result_json},{"pass",pass},{"generated_by","asr"}},sequence);}catch(...){}
 };
}
bool VoiceCore::OnObservation(const ObservationEvent& event){
 static const char* kinds[]={"invalid","tsf_session_begin","observation_started","external_text_change","stable_checkpoint","observation_ended","capture_gap","program_text_change"};
 const auto index=static_cast<std::size_t>(event.kind);if(index>=std::size(kinds))return false;
 const auto context=std::to_string(event.instance)+":"+std::to_string(event.context);
 HistoryRecord record;if(event.source_seq)record.key="tsf:"+std::to_string(event.instance)+":"+std::to_string(event.source_seq);record.kind=kinds[index];record.sampled_ms=event.sampled_ms;
 if(event.session)record.session=std::to_string(event.session);
 record.data={{"source_instance",event.instance},{"source_seq",event.source_seq},{"pid",event.pid},{"tid",event.tid},{"context_id",context},
  {"reason_code",static_cast<unsigned>(event.reason)},{"composing",(event.flags&kObservationComposing)!=0},{"final_read_succeeded",(event.flags&kObservationFinalRead)!=0},
  {"dropped_count",event.dropped_count},{"utf16_display_lossy",(!event.before.empty()&&WideToUtf8(event.before).empty())||(!event.after.empty()&&WideToUtf8(event.after).empty())},{"actor",event.kind==ObservationKind::kChanged?"unknown_external":"program"}};
 if(event.kind!=ObservationKind::kGap&&event.kind!=ObservationKind::kSessionBegin)record.data["observation_id"]=std::to_string(event.instance)+":"+std::to_string(event.session);
 if(event.kind==ObservationKind::kChanged||event.kind==ObservationKind::kProgramChange){record.data["before"]=WideToUtf8(event.before);record.data["after"]=WideToUtf8(event.after);record.has_utf16=true;record.before_utf16=event.before;record.after_utf16=event.after;}
 else if(event.kind!=ObservationKind::kGap&&event.source_seq){record.data["after"]=WideToUtf8(event.after);record.has_utf16=true;record.after_utf16=event.after;}
 {std::lock_guard<std::mutex> lock(mutex_);const auto app=session_apps_.find(event.session);if(app!=session_apps_.end())record.data["app"]=app->second;}
 if(!history_.RecordDurable(std::move(record)))return false;
 {std::lock_guard<std::mutex> lock(mutex_);
  if(event.source_seq&&event.source_seq<=observation_seen_[event.instance])return true;
  if(event.source_seq)observation_seen_[event.instance]=event.source_seq;
  if(event.kind==ObservationKind::kSessionBegin)observed_begin_=event.session;
  if(observations_pending_.size()<512)observations_pending_.push_back(event);else event_overflow_=true;
 }
 wake_.notify_all();return true;
}

}
