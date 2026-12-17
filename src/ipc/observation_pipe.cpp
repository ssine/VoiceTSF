#include "ipc/observation_pipe.h"
#include "ipc/pipe_io.h"
#include "ipc/ipc_security.h"
#include <algorithm>
#include <cstring>
#include <map>
namespace voice_tsf_poc {
namespace {
bool Transfer(HANDLE pipe,HANDLE stop,bool write,void* data,DWORD size,DWORD timeout){DWORD done=0;return PipeTransfer(pipe,stop,write,data,size,&done,timeout)&&done==size;}
bool TextTransfer(HANDLE pipe,HANDLE stop,bool write,std::wstring& text,std::uint32_t units){
    if(!write)text.resize(units);
    auto* p=reinterpret_cast<unsigned char*>(text.data());std::size_t offset=0,bytes=static_cast<std::size_t>(units)*2;
    while(offset<bytes){const auto n=static_cast<DWORD>(std::min<std::size_t>(32768,bytes-offset));if(!Transfer(pipe,stop,write,p+offset,n,3000))return false;offset+=n;}return true;
}
std::size_t Size(const ObservationEvent& e){return sizeof(e)+2*(e.before.size()+e.after.size());}
}
ObservationClient::~ObservationClient(){Stop();}
bool ObservationClient::Start(DWORD pid,DWORD tid,std::uint64_t instance){
    if(worker_.joinable())return true;
    pid_=pid;tid_=tid;instance_=instance;
    stop_=CreateEventW(nullptr,TRUE,FALSE,nullptr);ready_=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if(!stop_||!ready_){Stop();return false;}
    try{worker_=std::thread([this]{Run();});}catch(...){Stop();return false;}return true;
}
void ObservationClient::Stop(){if(stop_)SetEvent(stop_);if(worker_.joinable())worker_.join();if(stop_)CloseHandle(stop_);if(ready_)CloseHandle(ready_);stop_=ready_=nullptr;std::lock_guard<std::mutex> lock(mutex_);queue_.clear();bytes_=0;dropped_=0;}
void ObservationClient::AddGapLocked(){if(!dropped_)return;ObservationEvent gap;gap.kind=ObservationKind::kGap;gap.reason=ObservationReason::kQueueOverflow;gap.dropped_count=dropped_;gap.pid=pid_;gap.tid=tid_;gap.instance=instance_;gap.source_seq=++next_;gap.sampled_ms=GetTickCount64();queue_.push_back(gap);bytes_+=Size(gap);dropped_=0;}
void ObservationClient::Queue(ObservationEvent event){
    std::lock_guard<std::mutex> lock(mutex_);
    if(event.before.size()>kObservationMaxUnits||event.after.size()>kObservationMaxUnits||queue_.size()>=256||bytes_+Size(event)>16*1024*1024){++dropped_;if(ready_)SetEvent(ready_);return;}
    AddGapLocked();event.pid=pid_;event.tid=tid_;event.instance=instance_;event.source_seq=++next_;event.sampled_ms=GetTickCount64();event.before_units=static_cast<std::uint32_t>(event.before.size());event.after_units=static_cast<std::uint32_t>(event.after.size());bytes_+=Size(event);queue_.push_back(std::move(event));if(ready_)SetEvent(ready_);
}
bool ObservationClient::Flush(DWORD timeout){const auto start=GetTickCount64();for(;;){{std::lock_guard<std::mutex> lock(mutex_);if(queue_.empty()&&!dropped_)return true;}if(GetTickCount64()-start>=timeout)return false;Sleep(5);}}
#ifdef VOICE_TSF_ISOLATED_TEST
std::vector<ObservationEvent> ObservationClient::SnapshotForTest(){std::lock_guard<std::mutex> lock(mutex_);return {queue_.begin(),queue_.end()};}
#endif
void ObservationClient::Run(){
    while(WaitForSingleObject(stop_,0)==WAIT_TIMEOUT){
        HANDLE pipe=CreateFileW(kObservationPipe,kHostPipeAccess,0,nullptr,OPEN_EXISTING,kHostPipeFlags,nullptr);
        if(pipe==INVALID_HANDLE_VALUE){WaitForSingleObject(stop_,250);continue;}
        DWORD mode=PIPE_READMODE_MESSAGE;bool connected=SetNamedPipeHandleState(pipe,&mode,nullptr,nullptr)!=FALSE;
        while(connected&&WaitForSingleObject(stop_,0)==WAIT_TIMEOUT){
            ObservationEvent event;bool have=false;
            {std::lock_guard<std::mutex> lock(mutex_);if(queue_.empty())AddGapLocked();if(!queue_.empty()){event=queue_.front();have=true;}}
            if(!have){HANDLE waits[]={stop_,ready_};if(WaitForMultipleObjects(2,waits,FALSE,INFINITE)!=WAIT_OBJECT_0+1)break;continue;}
            connected=Transfer(pipe,stop_,true,static_cast<ObservationHeader*>(&event),sizeof(ObservationHeader),3000)&&TextTransfer(pipe,stop_,true,event.before,event.before_units)&&TextTransfer(pipe,stop_,true,event.after,event.after_units);
            ObservationAck ack;
            connected=connected&&Transfer(pipe,stop_,false,&ack,sizeof(ack),6000)&&ack.magic==0x4f424131&&ack.source_seq==event.source_seq&&ack.status==0;
            if(connected){std::lock_guard<std::mutex> lock(mutex_);if(!queue_.empty()&&queue_.front().source_seq==event.source_seq){bytes_-=Size(queue_.front());queue_.pop_front();}}
        }
        CloseHandle(pipe);if(!connected)WaitForSingleObject(stop_,250);
    }
}
ObservationServer::~ObservationServer(){Stop();}
bool ObservationServer::Start(Callback callback){if(accept_.joinable())return true;callback_=std::move(callback);stop_=CreateEventW(nullptr,TRUE,FALSE,nullptr);if(!stop_)return false;try{accept_=std::thread([this]{Accept();});}catch(...){Stop();return false;}return true;}
void ObservationServer::Stop(){if(stop_)SetEvent(stop_);if(accept_.joinable())accept_.join();for(auto& r:readers_)if(r->thread.joinable())r->thread.join();readers_.clear();if(stop_)CloseHandle(stop_);stop_=nullptr;callback_={};}
void ObservationServer::Accept(){
    HostIpcSecurity security(true);if(!security.valid())return;
    while(WaitForSingleObject(stop_,0)==WAIT_TIMEOUT){
        for(auto it=readers_.begin();it!=readers_.end();){if((*it)->done.load()){(*it)->thread.join();it=readers_.erase(it);}else ++it;}
        HANDLE pipe=CreateNamedPipeW(kObservationPipe,PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,PIPE_UNLIMITED_INSTANCES,65536,65536,500,security.get());
        if(pipe==INVALID_HANDLE_VALUE){WaitForSingleObject(stop_,250);continue;}
        if(!PipeConnect(pipe,stop_)||readers_.size()>=128){CloseHandle(pipe);continue;}
        auto reader=std::make_unique<Reader>();auto* state=reader.get();
        try{state->thread=std::thread([this,pipe,state]{try{Read(pipe);}catch(...){}CloseHandle(pipe);state->done.store(true);});readers_.push_back(std::move(reader));}catch(...){CloseHandle(pipe);}
    }
}
void ObservationServer::Read(HANDLE pipe){
    ULONG pid=0;if(!GetNamedPipeClientProcessId(pipe,&pid)||!pid)return;
    std::uint64_t instance=0;DWORD tid=0;
    std::map<std::uint64_t,std::uint64_t> open_ranges;
    struct CloseRanges {
        Callback& callback;ULONG pid;std::uint64_t& instance;DWORD& tid;
        std::map<std::uint64_t,std::uint64_t>& ranges;
        ~CloseRanges(){for(const auto& [session,context]:ranges){
            ObservationEvent end;end.kind=ObservationKind::kEnded;end.reason=ObservationReason::kPipeLost;
            end.pid=pid;end.tid=tid;end.instance=instance;end.session=session;end.context=context;end.sampled_ms=GetTickCount64();
            // source_seq=0 is server-only lifecycle metadata, never a client packet.
            try{if(callback)callback(end);}catch(...){}
        }}
    } close{callback_,pid,instance,tid,open_ranges};
    while(WaitForSingleObject(stop_,0)==WAIT_TIMEOUT){
        ObservationEvent e;if(!Transfer(pipe,stop_,false,static_cast<ObservationHeader*>(&e),sizeof(ObservationHeader),INFINITE))return;
        if(e.magic!=0x4f425331||e.version!=1||e.pid!=pid||!e.instance||!e.tid||!e.source_seq||e.kind<ObservationKind::kSessionBegin||e.kind>ObservationKind::kProgramChange||e.before_units>kObservationMaxUnits||e.after_units>kObservationMaxUnits)return;
        if(instance&&(instance!=e.instance||tid!=e.tid))return;
        if(!instance&&!AuthenticateHostPipePeer(pipe,pid,e.tid))return;
        instance=e.instance;tid=e.tid;
        if(!TextTransfer(pipe,stop_,false,e.before,e.before_units)||!TextTransfer(pipe,stop_,false,e.after,e.after_units))return;
        ObservationAck ack;ack.source_seq=e.source_seq;ack.status=callback_&&callback_(e)?0:1;
        if(!ack.status){
            if(e.kind==ObservationKind::kEnded)open_ranges.erase(e.session);
            else if(e.kind==ObservationKind::kStarted||e.kind==ObservationKind::kChanged||e.kind==ObservationKind::kStable||e.kind==ObservationKind::kProgramChange)open_ranges[e.session]=e.context;
        }
        if(!Transfer(pipe,stop_,true,&ack,sizeof(ack),3000))return;
        if(ack.status)return;
    }
}
}
