// Link the production coordinator against deterministic device/TSF/ASR fakes.
// No microphone, registration, real text store or network is used.
#include "core/voice_core.h"
#include "input/pen_input.h"
#include "build_info.h"
#include <nlohmann/json.hpp>
#include <windows.h>
#include <cassert>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
namespace voice_tsf_poc {
struct VoiceCoreTestAccess {static bool Observe(VoiceCore& core,const ObservationEvent& e){return core.OnObservation(e);}};
struct PenInputTestAccess {
 static void Bind(PenInput& pen, VoiceCore& core, HWND hwnd){pen.core_=&core;pen.window_=hwnd;}
 static void Sample(PenInput& pen,PenSample sample,DWORD t,bool alt=false){pen.Sample(sample,t,alt);}
 static void CheckTime(PenInput& pen,DWORD now){pen.Check(now,false);}
};
namespace fake {
struct Asr {bool ready=true,done=false,ok=false,finishing=false;TranscriptSnapshot latest;std::string error;DoubaoAsrClient::TranscriptCallback callback;};
std::mutex mutex;
std::map<const DoubaoAsrClient*,Asr> asrs;
const DoubaoAsrClient* current=nullptr;
CommandPipeServer::EventCallback event;
std::atomic<int> commits{0},updates{0},cancels{0};
std::atomic<bool> fail_start{false};
std::atomic<bool> block_update{false},block_commit{false},commit_entered{false},commit_wins{false};
std::atomic<std::uint64_t> cancelled{0},sequence{0};
std::string committed;
std::string context_id="123:1",last_context;
std::vector<CommandPipeServer::HostInfo> hosts;
void Emit(const std::string& text,bool final=false,bool ok=true){std::lock_guard<std::mutex>lock(mutex);auto& a=asrs.at(current);a.latest.full_text=text;a.latest.final_packet=final;if(final){a.done=true;a.ok=ok;if(!ok)a.error="synthetic disconnect";}if(a.callback)a.callback(a.latest);}
void Lost(){auto cb=event;ServiceEvent e;e.kind=ServiceEventKind::kSessionLost;e.sequence=sequence.load();if(cb)cb(e);}
void Reset(){fail_start=false;commits=updates=cancels=0;cancelled=sequence=0;block_update=block_commit=commit_entered=commit_wins=false;committed.clear();std::lock_guard<std::mutex>lock(mutex);hosts.clear();}
}
struct CommandPipeServer::Client{};
struct CommandPipeServer::EventReader{};
CommandPipeServer::CommandPipeServer()=default;
CommandPipeServer::~CommandPipeServer()=default;
bool CommandPipeServer::Start(){return true;}
void CommandPipeServer::Stop(){}
void CommandPipeServer::SetEventCallback(EventCallback cb){fake::event=std::move(cb);}
std::size_t CommandPipeServer::ConnectedClients()const{return 1;}
std::vector<CommandPipeServer::HostInfo> CommandPipeServer::HostsSnapshot()const{std::lock_guard<std::mutex>lock(fake::mutex);return fake::hosts;}
CommandPipeServer::HostInfo CommandPipeServer::CurrentHost()const{return {};}
bool CommandPipeServer::Begin(std::uint64_t seq,DWORD,DWORD,HWND){fake::sequence=seq;return fake::cancelled!=seq;}
bool CommandPipeServer::BeginContinuation(std::uint64_t seq){return Begin(seq,0,0,nullptr);}
bool CommandPipeServer::Update(std::uint64_t seq,const std::wstring&){++fake::updates;while(fake::block_update&&fake::cancelled!=seq)Sleep(5);return fake::cancelled!=seq;}
bool CommandPipeServer::Commit(std::uint64_t seq,const std::wstring& text){fake::commit_entered=true;while(fake::block_commit&&fake::cancelled!=seq)Sleep(5);if(fake::cancelled==seq&&!fake::commit_wins)return false;++fake::commits;fake::committed=std::string(text.begin(),text.end());return true;}
bool CommandPipeServer::Cancel(std::uint64_t){++fake::cancels;return true;}
void CommandPipeServer::RequestCancel(std::uint64_t seq){fake::cancelled=seq;}
void CommandPipeServer::EndSession(){}
std::string CommandPipeServer::CurrentContext()const{std::lock_guard<std::mutex> lock(fake::mutex);return fake::context_id;}
struct AudioCapture::Impl {bool running=false;Callback cb;};
AudioCapture::AudioCapture():impl_(std::make_unique<Impl>()){}
AudioCapture::~AudioCapture()=default;
bool AudioCapture::Start(Callback cb){impl_->cb=std::move(cb);impl_->running=true;return true;}
void AudioCapture::Stop(){impl_->running=false;impl_->cb={};}
bool AudioCapture::IsRunning()const{return impl_->running;}
DoubaoAsrClient::DoubaoAsrClient(VoiceConfig c,std::string ctx,TranscriptCallback cb):config_(std::move(c)),vocabulary_context_(std::move(ctx)),transcript_callback_(std::move(cb)){std::lock_guard<std::mutex>lock(fake::mutex);fake::asrs[this]={};fake::asrs[this].callback=transcript_callback_;fake::last_context=vocabulary_context_;fake::current=this;}
DoubaoAsrClient::~DoubaoAsrClient(){std::lock_guard<std::mutex>lock(fake::mutex);fake::asrs.erase(this);if(fake::current==this)fake::current=nullptr;}
bool DoubaoAsrClient::Start(){if(!fake::fail_start)return true;std::lock_guard<std::mutex>lock(fake::mutex);auto&a=fake::asrs[this];a.done=true;a.ok=false;a.error="synthetic startup failure";return false;}
void DoubaoAsrClient::PushFloatSamples(const float*,std::size_t){}
void DoubaoAsrClient::RequestFinish(){std::lock_guard<std::mutex>lock(fake::mutex);fake::asrs[this].finishing=true;}
void DoubaoAsrClient::RequestCancel(){std::lock_guard<std::mutex>lock(fake::mutex);auto&a=fake::asrs[this];a.done=true;a.ok=false;a.error="cancelled";}
bool DoubaoAsrClient::Ready()const{std::lock_guard<std::mutex>lock(fake::mutex);return fake::asrs.at(this).ready;}
bool DoubaoAsrClient::Finished()const{std::lock_guard<std::mutex>lock(fake::mutex);return fake::asrs.at(this).done;}
bool DoubaoAsrClient::Succeeded()const{std::lock_guard<std::mutex>lock(fake::mutex);return fake::asrs.at(this).ok;}
TranscriptSnapshot DoubaoAsrClient::LatestSnapshot()const{std::lock_guard<std::mutex>lock(fake::mutex);return fake::asrs.at(this).latest;}
std::string DoubaoAsrClient::LastError()const{std::lock_guard<std::mutex>lock(fake::mutex);return fake::asrs.at(this).error;}
std::string DoubaoAsrClient::Finish(){std::lock_guard<std::mutex>lock(fake::mutex);auto&a=fake::asrs[this];return a.ok?a.latest.full_text:"";}
void DoubaoAsrClient::Cancel(){RequestCancel();}
}
using namespace voice_tsf_poc;
void Check(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
template<class F> void Wait(F f,const char* msg){auto t=GetTickCount64();while(!f()){if(GetTickCount64()-t>3500)throw std::runtime_error(msg);Sleep(5);}}
void TestUpgrade(const std::filesystem::path &base, HWND hwnd) {
 fake::Reset();VoiceCore core(base);Check(core.Start(),"upgrade core starts");
 Wait([&]{return core.View().initialized;},"local startup health status");
 {
  std::lock_guard<std::mutex> lock(fake::mutex);
  CommandPipeServer::HostInfo current,legacy,incompatible,disconnected;
  current.connected=current.safe_to_begin=current.current=true;current.needs_refresh=false;
  legacy.connected=legacy.safe_to_begin=legacy.legacy=true;
  incompatible.connected=true;
  fake::hosts={current,legacy,incompatible,disconnected};
 }
 Wait([&]{const auto v=core.View();return v.connected_hosts==3&&v.connected_clients==3&&
  v.compatible_old_hosts==1&&v.refresh_hosts==2;},"host diagnostics count connected/compatible-old/refresh accurately");
 constexpr std::uint64_t token=0xfedcba9876543210ull, wrong=0x0123456776543210ull;
 Check(!core.PrepareUpgrade(0)&&!core.ReleaseUpgrade(0)&&!core.ExitForUpgrade(0),"zero upgrade token rejected");
 Check(core.RequestStart(hwnd),"busy fixture queues input");
 Check(!core.PrepareUpgrade(token),"queued/preparing session rejects upgrade hold");
 Wait([&]{return core.View().phase==CorePhase::kListening;},"busy fixture listening");
 const auto sequence=core.View().sequence;
 Check(!core.PrepareUpgrade(token)&&!core.View().upgrading,"listening rejects upgrade hold");
 Sleep(40);
 Check(core.SessionOpen()&&core.Recording()&&core.View().sequence==sequence&&fake::cancelled==0&&fake::cancels==0,
       "rejected upgrade does not cancel dictation or recording");
 Sleep(260);core.RequestStop();
 Wait([&]{return core.View().phase==CorePhase::kProcessing;},"busy fixture processing");
 Check(!core.PrepareUpgrade(token)&&core.SessionOpen()&&fake::cancelled==0,"processing rejects without cancellation");
 fake::Emit("upgrade-busy-completes-normally",true);
 Wait([&]{return !core.SessionOpen();},"busy session commits normally");
 Check(fake::commits==1&&core.View().phase==CorePhase::kSuccess,"upgrade refusal preserves actual commit");
 Check(core.PrepareUpgrade(token)&&core.View().upgrading,"idle upgrade hold accepted");
 Check(!core.RequestStart(hwnd)&&!core.SessionOpen()&&!core.Recording(),"hold rejects new dictation");
 Check(!core.PrepareUpgrade(wrong)&&!core.ReleaseUpgrade(wrong)&&!core.ExitForUpgrade(wrong),
       "token ownership includes upper 32 bits");
 Check(core.PrepareUpgrade(token),"same token renews its hold");
 Check(core.ReleaseUpgrade(token)&&!core.View().upgrading,"matching token releases hold");
 Check(!core.ReleaseUpgrade(token)&&!core.ExitForUpgrade(token),"released token is no longer valid");
 Check(core.RequestStart(hwnd),"release allows input again");
 Wait([&]{return core.View().phase==CorePhase::kListening;},"released session listening");
 core.RequestCancel();Wait([&]{return !core.SessionOpen();},"released fixture cleanup");
 Check(core.PrepareUpgrade(token),"lease hold accepted");
 Wait([&]{return !core.View().upgrading;},"orphaned hold expires at test lease deadline");
 Check(!core.ExitForUpgrade(token)&&!core.ReleaseUpgrade(token),"expired lease cannot release or exit");
 Check(core.RequestStart(hwnd),"expired lease permits normal input");
 Wait([&]{return core.View().phase==CorePhase::kListening;},"expired session listening");
 core.RequestCancel();Wait([&]{return !core.SessionOpen();},"expired fixture cleanup");
 Check(core.PrepareUpgrade(token)&&core.ExitForUpgrade(token),"matching live token authorizes upgrade exit");
 Check(!core.ReleaseUpgrade(token)&&!core.PrepareUpgrade(wrong)&&!core.RequestStart(hwnd),
       "committed upgrade exit cannot be released or accept input");
 Sleep(260);Check(core.View().upgrading,"authorized exit remains held past lease");
 core.Shutdown();
 Check(!core.RequestStart(hwnd)&&!core.PrepareUpgrade(token),"shutdown rejects new work");
}
void TestRevisionContext(const std::filesystem::path& base,HWND hwnd){
 fake::Reset();{std::lock_guard<std::mutex> lock(fake::mutex);fake::context_id="123:1";}
 VoiceCore core(base);Check(core.Start()&&core.RequestStart(hwnd),"context test starts");
 Wait([&]{return core.View().phase==CorePhase::kListening;},"context listening");
 const auto first=core.View().sequence;Sleep(260);core.RequestStop();Wait([&]{return core.View().phase==CorePhase::kProcessing;},"context processing");fake::Emit("use Codx here",true);Wait([&]{return !core.SessionOpen();},"first committed");
 ObservationEvent e;e.instance=123;e.context=1;e.session=first;e.pid=GetCurrentProcessId();e.tid=GetCurrentThreadId();e.source_seq=1;e.kind=ObservationKind::kChanged;e.before=L"use Codx here";e.after=L"use Codex here";e.sampled_ms=GetTickCount64();
 Check(VoiceCoreTestAccess::Observe(core,e),"full edit stored");
 Check(core.RequestStart(hwnd),"second dictation starts");Wait([&]{return core.View().phase==CorePhase::kListening;},"second listening");
 {std::lock_guard<std::mutex> lock(fake::mutex);const auto context=nlohmann::json::parse(fake::last_context);
  Check(context["context_data"][0]["text"]=="use Codex here","latest revision replaces stale context immediately");
  Check(context["hotwords"][0]["word"]=="Codex","single scoped correction is an immediate soft hint");}
 core.RequestCancel();Wait([&]{return !core.SessionOpen();},"second cancelled");
 e.source_seq=2;e.before=e.after;e.after=L"use Codx here";e.sampled_ms=GetTickCount64();Check(VoiceCoreTestAccess::Observe(core,e),"reversion stored");
 Check(core.RequestStart(hwnd),"third starts");Wait([&]{return core.View().phase==CorePhase::kListening;},"third listening");
 {std::lock_guard<std::mutex> lock(fake::mutex);Check(fake::last_context.find("Codex")==std::string::npos,"revert retracts temporary word");}
 core.RequestCancel();Wait([&]{return !core.SessionOpen();},"third cancelled");
 {std::lock_guard<std::mutex> lock(fake::mutex);fake::context_id="123:2";}
 Check(core.RequestStart(hwnd),"other field starts");Wait([&]{return core.View().phase==CorePhase::kListening;},"other field listening");
 {std::lock_guard<std::mutex> lock(fake::mutex);Check(fake::last_context.empty(),"same PID different context does not share recent text");}
 core.RequestCancel();Wait([&]{return !core.SessionOpen();},"other field cancelled");core.Shutdown();
 const auto details=TextHistory::SessionDetails(base,std::to_string(first));Check(details.find("asr_final")!=std::string::npos&&details.find("asr_request")!=std::string::npos&&details.find("external_text_change")!=std::string::npos,"ASR request/text/commit/edits have one session chain");
 {std::lock_guard<std::mutex> lock(fake::mutex);fake::context_id="123:1";}
}

void TestClearLearning(const std::filesystem::path& parent,HWND hwnd,unsigned scenario){
 const auto base=parent/(L"clear-"+std::to_wstring(scenario));std::filesystem::create_directories(base);
 std::filesystem::copy_file(parent/L"config.toml",base/L"config.toml");std::filesystem::copy_file(parent/L"vocabulary.yaml",base/L"vocabulary.yaml");
 fake::Reset();{std::lock_guard<std::mutex> lock(fake::mutex);fake::context_id="123:1";}
 VoiceCore core(base);Check(core.Start()&&core.RequestStart(hwnd),"clear test starts");
 Wait([&]{return core.View().phase==CorePhase::kListening;},"clear listening");
 const auto first=core.View().sequence;Sleep(260);core.RequestStop();Wait([&]{return core.View().phase==CorePhase::kProcessing;},"clear processing");fake::Emit("use Codx here",true);Wait([&]{return !core.SessionOpen();},"clear initial commit");
 ObservationEvent e;e.instance=123;e.context=1;e.session=first;e.pid=GetCurrentProcessId();e.tid=GetCurrentThreadId();e.source_seq=1;e.kind=ObservationKind::kChanged;e.before=L"use Codx here";e.after=L"use Codex here";e.sampled_ms=GetTickCount64();
 if(scenario==2)e.flags=kObservationComposing;
 Check(VoiceCoreTestAccess::Observe(core,e),"clear correction stored");
 if(scenario==1||scenario==2){++e.source_seq;e.kind=ObservationKind::kStable;Check(VoiceCoreTestAccess::Observe(core,e),"stable correction stored");}
 ++e.source_seq;e.kind=ObservationKind::kChanged;e.flags=0;e.before=e.after;e.after=L"";e.sampled_ms=GetTickCount64();Check(VoiceCoreTestAccess::Observe(core,e),"clear stored");
 if(scenario!=2)Wait([&]{const auto learned=core.Learning();return learned.entries.size()==1&&learned.entries[0].evidence_count==1;},"correction survives clear, including before debounce");
 ++e.source_seq;e.before=L"";e.after=L"use Codx here";Check(VoiceCoreTestAccess::Observe(core,e),"stale observer sees next draft");
 ++e.source_seq;e.kind=ObservationKind::kStable;Check(VoiceCoreTestAccess::Observe(core,e),"stale observer checkpoint");
 Check(core.RequestStart(hwnd),"dictation after clear starts");Wait([&]{return core.View().phase==CorePhase::kListening;},"after clear listening");
 {std::lock_guard<std::mutex> lock(fake::mutex);Check(fake::last_context.empty(),"cleared segment supplies no stale context or temporary hints");}
 const auto learned=core.Learning();
 if(scenario==2)Check(learned.entries.empty(),"clear cannot confirm unfinished composition or a stale observer");
 else Check(learned.entries.size()==1&&learned.entries[0].after=="Codex"&&learned.entries[0].evidence_count==1,"later message cannot retract or add old evidence");
 core.RequestCancel();Wait([&]{return !core.SessionOpen();},"clear test cancelled");core.Shutdown();
}
void TestAsrDiagnostics(const std::filesystem::path& base, HWND hwnd) {
 const auto log=base/L"asr-errors.jsonl";
 for(int scenario=0;scenario<4;++scenario){
  fake::Reset();std::filesystem::remove(log);
  if(scenario==0)std::ofstream(log,std::ios::binary)<<std::string(512*1024, 'x');
  if(scenario==1)fake::fail_start=true;
  VoiceCore core(base);Check(core.Start()&&core.RequestStart(hwnd),"diagnostic session starts");
  if(scenario!=1){
   Wait([&]{return core.View().phase==CorePhase::kListening;},"diagnostic session listens");
   if(scenario==2){Sleep(260);core.RequestStop();Wait([&]{return core.View().phase==CorePhase::kProcessing;},"diagnostic processing");}
   if(scenario==3)core.RequestCancel();
   else fake::Emit("fixture-transcript-never-log",true,false);
  }
  Wait([&]{return !core.SessionOpen();},"diagnostic failure ends session");
  const auto view=core.View();
  Check(fake::commits==0&&!core.Recording(),"failed ASR stops audio and cannot commit");
  if(scenario==3){Check(view.phase==CorePhase::kCancelled&&!std::filesystem::exists(log),"normal cancel does not log ASR error");core.Shutdown();continue;}
  const auto expected=scenario==1?"synthetic startup failure":"synthetic disconnect";
  Check(view.phase==CorePhase::kFailure&&view.last_error.find(std::wstring(expected,expected+strlen(expected)))!=std::wstring::npos,
        "ASR error survives recording and startup cleanup");
  std::ifstream input(log);std::string line;std::getline(input,line);const auto record=nlohmann::json::parse(line);
  Check(record.at("error")==expected&&record.at("sequence")==view.sequence&&record.at("build_id")==kBuildId,
        "durable diagnostic records actual error and session/build identity");
  Check(record.at("phase")== (scenario==1?"preparing":scenario==2?"processing":"listening"),"diagnostic retains failure phase");
  Check(line.find("fixture-transcript-never-log")==std::string::npos&&line.find("offline-test")==std::string::npos&&
        !record.contains("raw")&&!record.contains("output")&&!record.contains("config"),"diagnostics exclude text and credentials");
  if(scenario==0)Check(std::filesystem::file_size(base/L"asr-errors.previous.jsonl")==512*1024&&std::filesystem::file_size(log)<4096,
        "diagnostic log rotates before exceeding bounded size");
  core.Shutdown();
 }
}
void TestPen(const std::filesystem::path& base,HWND hwnd){
 fake::Reset();VoiceCore core(base);Check(core.Start(),"pen core start");
 Wait([&]{return core.View().initialized;},"pen startup ready");
 PenInput pen;PenInputTestAccess::Bind(pen,core,hwnd);
 constexpr PenSample hover{true,false,false,false},down{true,true,false,false},away{};
 DWORD t=0;
 auto send=[&](PenSample s,DWORD elapsed,bool alt=false){t+=elapsed;PenInputTestAccess::Sample(pen,s,t,alt);};
 auto start=[&]{
  send(hover,5);send(down,5);send(down,299);
  Check(!core.SessionOpen()&&pen.Pending(),"pen debounce");
  send(down,1);
  Wait([&]{return pen.Active()&&core.Recording()&&core.View().phase==CorePhase::kListening;},"pen started");
 };
 auto idle=[&]{Wait([&]{return !core.SessionOpen();},"pen stopped");};
 for(auto release:{hover,away}){
  start();Sleep(270);send(release,270);
  Wait([&]{return core.View().phase==CorePhase::kProcessing;},"pen stop enters processing");
  fake::Emit("pen",true);idle();Check(core.View().phase==CorePhase::kSuccess,"pen commit");
 }
 Check(fake::commits==2,"one commit per pen hold");
 send(hover,5);send(down,5,true);send(down,400);Check(!core.SessionOpen(),"alt wins pending");
 send(hover,5);send(down,5);Check(core.RequestStart(hwnd),"keyboard starts during debounce");
 send(down,310);send(hover,5);
 Wait([&]{return core.Recording();},"rejected pen does not stop keyboard");
 Sleep(50);Check(core.SessionOpen()&&!pen.Active(),"keyboard retains ownership");
 core.RequestCancel();idle();
 core.SetPaused(true);send(hover,5);send(down,5);core.SetPaused(false);send(down,400);
 Check(!core.SessionOpen(),"held across unpause does not arm");
 start();pen.Cancel();idle();send(down,400);Check(!core.SessionOpen(),"esc ignores held pen");
 start();PenInputTestAccess::CheckTime(pen,t+751);idle();
 start();send({true,true,true,false},5);idle();
 start();PenInputTestAccess::Bind(pen,core,nullptr);PenInputTestAccess::CheckTime(pen,t+1);idle();
 Check(fake::commits==2,"contact, lost signal, focus change or escape never commit");
 core.Shutdown();
}
int main(){
 wchar_t temp[MAX_PATH]{};GetTempPathW(MAX_PATH,temp);auto base=std::filesystem::path(temp)/(L"VoiceTsfCoreTest-"+std::to_wstring(GetCurrentProcessId()));std::filesystem::create_directories(base);
 std::ofstream(base/L"config.toml")<<"[doubao]\napi_key=\"offline-test\"\n[vocabulary]\nfile=\"vocabulary.yaml\"\n";std::ofstream(base/L"vocabulary.yaml")<<"hotwords:\nreplacements:\n";
 HWND hwnd=CreateWindowExW(0,L"STATIC",L"Isolated coordinator target",0,0,0,0,0,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
 try{
 TestPen(base,hwnd);
 TestUpgrade(base,hwnd);
 TestAsrDiagnostics(base,hwnd);
 TestRevisionContext(base,hwnd);
 TestClearLearning(base,hwnd,0);TestClearLearning(base,hwnd,1);TestClearLearning(base,hwnd,2);
 for(int scenario=0;scenario<8;++scenario){
  fake::Reset();VoiceCore core(base);Check(core.Start(),"start");Check(core.RequestStart(hwnd),"request start");
  Wait([&]{return core.View().phase==CorePhase::kListening;},"listening");
  if(scenario==0){
   fake::Emit("preview");Wait([&]{return fake::updates>0;},"preview update");Sleep(260);core.RequestStop();Wait([&]{return core.View().phase==CorePhase::kProcessing;},"processing");fake::Emit("complete",true);Wait([&]{return !core.SessionOpen();},"commit complete");Check(fake::commits==1&&core.View().phase==CorePhase::kSuccess,"success requires one actual commit");
  }else if(scenario==1){
   Sleep(260);core.RequestStop();Wait([&]{return core.View().phase==CorePhase::kProcessing;},"processing cancel");core.RequestCancel();Wait([&]{return !core.SessionOpen();},"cancel ends session");Check(fake::commits==0&&core.View().phase==CorePhase::kCancelled,"processing cancellation");
  }else if(scenario==2){
   fake::block_update=true;fake::Emit("waiting");Wait([&]{return fake::updates>0;},"blocked update");auto t=GetTickCount64();core.RequestCancel();Check(GetTickCount64()-t<100,"cancel is nonblocking");Wait([&]{return !core.SessionOpen();},"cancel interrupts update");Check(fake::commits==0,"late update cannot commit");
  }else if(scenario==3){
   fake::Emit("draft");fake::Lost();Wait([&]{return !core.SessionOpen();},"lost ends session");Check(fake::commits==0&&core.View().phase==CorePhase::kFailure,"loss is not success");Check(std::filesystem::file_size(base/L"drafts.jsonl")>0,"draft persisted");
  }else if(scenario==4||scenario==5){
   Sleep(260);core.RequestStop();Wait([&]{return core.View().phase==CorePhase::kProcessing;},"processing race");fake::block_commit=true;fake::commit_wins=scenario==5;fake::Emit("race",true);Wait([&]{return fake::commit_entered.load();},"commit entered");core.RequestCancel();Wait([&]{return !core.SessionOpen();},"race completes");Check(fake::commits==(scenario==5?1:0),"atomic commit winner");Check(core.View().phase==(scenario==5?CorePhase::kSuccess:CorePhase::kCancelled),"UI reflects actual winner");
  }else if(scenario==6){
   Sleep(260);core.RequestStop();Wait([&]{return core.View().phase==CorePhase::kProcessing;},"processing failure");fake::Emit("partial only",true,false);Wait([&]{return !core.SessionOpen();},"network failure ends");Check(fake::commits==0&&core.View().phase==CorePhase::kFailure,"partial is never normal success");
  }else{
   const auto old=core.View().sequence;core.RequestCancel();Wait([&]{return !core.SessionOpen();},"old session ends");
   Check(core.RequestStart(hwnd),"new session accepted");Wait([&]{return core.View().phase==CorePhase::kListening;},"new session listening");
   ServiceEvent event;event.sequence=old;event.sampled_ms=GetTickCount64();event.revision=99;event.kind=ServiceEventKind::kCaret;fake::event(event);
   event.kind=ServiceEventKind::kSessionLost;fake::event(event);Sleep(50);
   Check(core.SessionOpen()&&!core.View().has_anchor,"old caret/loss cannot affect new session");core.RequestCancel();Wait([&]{return !core.SessionOpen();},"new cleanup");
  }
  core.Shutdown();
 }
 // Real SPSC ring validates backpressure and ordering independently of WinHTTP.
 AudioRing<8> ring;float in[]={1,2,3,4,5,6},out[8]{};Check(ring.Write(in,6),"ring write");Check(!ring.Write(in,3),"ring no overwrite");Check(ring.Read(out,4)==4&&out[3]==4,"ring order");Check(ring.Write(in,6),"ring wrap");Check(ring.Read(out,8)==8&&out[0]==5&&out[7]==6,"ring wrap order");
 DestroyWindow(hwnd);std::filesystem::remove_all(base);std::cout<<"PASS coordinator: upgrade hold/token64/lease/busy safety/host diagnostics, commit/cancel/loss/network/race, durable ASR diagnostics, SPSC backpressure\n";return 0;
 }catch(const std::exception&e){DestroyWindow(hwnd);std::cerr<<"FAIL "<<e.what()<<"\n";return 1;}
}
