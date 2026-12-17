#include "install/upgrade_engine.h"
#include "text_utils.h"
#include <nlohmann/json.hpp>
#include <shellapi.h>
#include <stdexcept>
#include <memory>
namespace voice_tsf_poc::install {
namespace {
using Path = std::filesystem::path;
[[noreturn]] void Fail(const char* message) { throw std::runtime_error(message); }
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if(value) CloseHandle(value); }
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
Path Binary(const Path& root, const std::string& version) { return root/L"versions"/version; }
Manifest Installed(const Path& root,const std::string& version) {
    auto manifest=ValidatePackage(Binary(root,version));
    if(manifest.version!=version)Fail("Installed directory and manifest version differ");
    return manifest;
}
bool SupervisorActive() {
#ifdef VOICE_TSF_CORE_CONTROL_TEST
    const auto name=L"Local\\VoiceTsf.Watchdog.IsolatedTest.v2";
#else
    const auto name=L"Local\\VoiceTsf.Watchdog.v2";
#endif
    HANDLE mutex=OpenMutexW(SYNCHRONIZE|MUTEX_MODIFY_STATE,FALSE,name);
    if(!mutex)return GetLastError()!=ERROR_FILE_NOT_FOUND;
    const auto result=WaitForSingleObject(mutex,0);
    if(result==WAIT_OBJECT_0||result==WAIT_ABANDONED)ReleaseMutex(mutex);
    CloseHandle(mutex);return result!=WAIT_OBJECT_0&&result!=WAIT_ABANDONED;
}
void WaitForQuiet() {
    const auto deadline=GetTickCount64()+3000;
    do {
        if(!FindWindowW(kCoreControlWindowClass,nullptr)&&!SupervisorActive())return;
        Sleep(30);
    }while(GetTickCount64()<deadline);
    Fail("Service is still exiting; recovery deferred");
}
void CheckRoot(const Path& root) {
    if(ReadBounded(root/L"layout.version",8)!="1\n") Fail("Unsupported installation layout");
    if(!ValidVersion(CurrentVersion(root))) Fail("No selected version");
}
void Initialize(CoreControlClient& client) {
    if(!client.Initialize(GetModuleHandleW(nullptr))) Fail("Cannot create control client");
}
bool IsVersion(const CoreControlStatus& s,const Path& root,const std::string& version) {
    return s.online && SamePath(ProcessPath(s.runtime.process_id), Binary(root,version)/L"VoiceTsf.exe");
}
void OpenExpected(Handle& handle,DWORD pid,const Path& expected) {
    handle.value=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!handle.value) Fail("Cannot observe service process");
    wchar_t path[32768]{};DWORD size=32768;
    if(!QueryFullProcessImageNameW(handle.value,0,path,&size)||!SamePath(path,expected))
        Fail("Service process identity changed");
}
void StartVersion(const Path& root,const std::string& version,std::uint64_t token,bool show=false,Handle* owned_job=nullptr) {
    const auto binary=Binary(root,version);const auto app=binary/L"VoiceTsfWatchdog.exe";
    std::wstring args=L"\""+app.wstring()+L"\" --background";
    if(token) args+=L" --upgrade-token "+std::to_wstring(token);
    if(show) args+=L" --show";
    STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
    if(owned_job) {
        owned_job->value=CreateJobObjectW(nullptr,nullptr);
        if(!owned_job->value) Fail("Cannot contain candidate service");
    }
    if(!CreateProcessW(app.c_str(),args.data(),nullptr,nullptr,FALSE,owned_job?CREATE_SUSPENDED:0,nullptr,binary.c_str(),&si,&pi))
        Fail("Cannot launch selected version");
    if(owned_job) {
        if(!AssignProcessToJobObject(owned_job->value,pi.hProcess)) {
            TerminateProcess(pi.hProcess,1);WaitForSingleObject(pi.hProcess,3000);
            CloseHandle(pi.hThread);CloseHandle(pi.hProcess);Fail("Cannot contain candidate process tree");
        }
        if(ResumeThread(pi.hThread)==static_cast<DWORD>(-1)) {
            TerminateJobObject(owned_job->value,1);WaitForSingleObject(pi.hProcess,3000);
            CloseHandle(pi.hThread);CloseHandle(pi.hProcess);Fail("Cannot resume candidate process");
        }
    }
    CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
}
CoreControlStatus WaitHealthy(CoreControlClient& client,const Path& root,const Manifest& manifest,std::uint64_t token) {
    const auto start=GetTickCount64();
    do {
        auto s=client.Query();
        if(IsVersion(s,root,manifest.version) && s.extended && s.supports_upgrade &&
           s.build_id==manifest.build_id && s.initialized && !s.session_open && s.upgrading &&
           SamePath(ProcessPath(s.supervisor_pid),Binary(root,manifest.version)/L"VoiceTsfWatchdog.exe") &&
           client.Execute(CoreControlCommand::kPrepareUpgrade,false,token)) return s;
        Sleep(100);
    } while(GetTickCount64()-start<10000);
    Fail("New service did not pass local startup health checks");
}
void StopHeld(CoreControlClient& client,const Path& root,const std::string& version,std::uint64_t token) {
    auto s=client.Query();
    if(!IsVersion(s,root,version)||!s.supports_upgrade||s.session_open||
       !client.Execute(CoreControlCommand::kPrepareUpgrade,false,token)) Fail("Service is busy or cannot be safely stopped");
    Handle core,watchdog;
    OpenExpected(core,s.runtime.process_id,Binary(root,version)/L"VoiceTsf.exe");
    if(s.supervisor_pid) OpenExpected(watchdog,s.supervisor_pid,Binary(root,version)/L"VoiceTsfWatchdog.exe");
    if(!client.Execute(CoreControlCommand::kExitForUpgrade,false,token)) Fail("Service rejected upgrade exit");
    if(WaitForSingleObject(core.value,10000)!=WAIT_OBJECT_0 ||
       (watchdog.value&&WaitForSingleObject(watchdog.value,3000)!=WAIT_OBJECT_0))
        Fail("Service shutdown is incomplete; selected files remain intact");
}
void Release(CoreControlClient& client,const Journal& j) {
    const auto s=client.Query();
    if(s.session_open||!client.Execute(CoreControlCommand::kPrepareUpgrade,false,j.token)) Fail("Cannot restore pause state during dictation or another upgrade");
    MarkUpgradeReady(s.supervisor_pid,j.token);
    if(!client.Execute(CoreControlCommand::kSetPaused,j.paused) ||
       !client.Execute(CoreControlCommand::kReleaseUpgrade,false,j.token))
        Fail("Service did not release upgrade hold");
}
std::uint64_t Token() {
    FILETIME ft{};GetSystemTimeAsFileTime(&ft);
    return ((static_cast<std::uint64_t>(ft.dwHighDateTime)<<32)|ft.dwLowDateTime)^GetCurrentProcessId();
}
void RollBackTransaction(const Path& root,Journal& j,CoreControlClient& client) {
    auto running=client.Query();
    if(running.online && !IsVersion(running,root,j.previous)) {
        if(!IsVersion(running,root,j.target)) Fail("Another installation is running; recovery deferred");
        StopHeld(client,root,j.target,j.token);running=client.Query();
    }
    if(!running.online)WaitForQuiet();
    auto previous=Installed(root,j.previous);
    SelectVersion(root,j.previous);
    running=client.Query();
    if(!running.online) {
        WaitForQuiet();
        StartVersion(root,j.previous,j.token);
        WaitHealthy(client,root,previous,j.token);
        j.phase="rolled_back";WriteJournal(root,j);
        Release(client,j);
    } else if(IsVersion(running,root,j.previous)) {
        // The updater may have died before exiting the previous version. Leave
        // active dictation alone; only undo our own still-live idle hold.
        if(running.upgrading) Release(client,j);
    } else Fail("Unexpected running service during recovery");
    j.phase="rolled_back";WriteJournal(root,j);
}
void Recover(const Path& root,CoreControlClient& client) {
    auto j=ReadJournal(root);
    if(!j.Pending()) {
        const auto selected=j.phase=="healthy"?j.target:j.phase=="rolled_back"?j.previous:std::string{};
        if(!selected.empty()&&CurrentVersion(root)==selected) {
            auto current=client.Query();const auto manifest=Installed(root,selected);
            if(IsVersion(current,root,selected)&&current.initialized&&current.supports_upgrade&&
               current.build_id==manifest.build_id&&SamePath(ProcessPath(current.supervisor_pid),Binary(root,selected)/L"VoiceTsfWatchdog.exe")) {
                if(current.upgrading)Release(client,j);
                else MarkUpgradeReady(current.supervisor_pid,j.token);
            }
        }
        return;
    }
    if(j.previous.empty()||j.target.empty()||!j.token) Fail("Incomplete recovery journal");
    auto s=client.Query();
    if(CurrentVersion(root)==j.target && IsVersion(s,root,j.target)) {
        const auto manifest=Installed(root,j.target);
        if(s.extended&&s.supports_upgrade&&s.initialized&&s.build_id==manifest.build_id&&
           SamePath(ProcessPath(s.supervisor_pid),Binary(root,j.target)/L"VoiceTsfWatchdog.exe")) {
            j.phase="healthy";j.error.clear();WriteJournal(root,j);
            if(s.upgrading) Release(client,j);
            else MarkUpgradeReady(s.supervisor_pid,j.token);
            // After a dead updater's lease expires, a healthy service may already
            // be in use. Finalize without interrupting that input session.
            return;
        }
    }
    j.error="Recovered interrupted upgrade";
    RollBackTransaction(root,j,client);
}
std::string Switch(const Path& root,const Manifest& target,CoreControlClient& client,DWORD wait_ms) {
    const auto previous=CurrentVersion(root);
    if(target.version==previous) return "already_current";
    Installed(root,previous);
    Journal j;j.previous=previous;j.target=target.version;j.token=Token();
    const auto deadline=GetTickCount64()+wait_ms;
    bool held=false;
    do {
        auto s=client.Query();
        if(!s.online) {
            // FindWindow also detects a hung UI that timed out Query. Do not
            // confuse an unresponsive owner with a cleanly stopped service.
            if(FindWindowW(kCoreControlWindowClass,nullptr)||SupervisorActive()) Fail("Service is starting or unresponsive; update was not started");
            break;
        }
        if(!IsVersion(s,root,previous)||!s.extended||!s.supports_upgrade)
            Fail("Running service is not managed by this installation");
        j.paused=s.runtime.phase==RuntimePhase::kPaused;
        if(client.Execute(CoreControlCommand::kPrepareUpgrade,false,j.token)){held=true;break;}
        if(GetTickCount64()>=deadline) Fail("Dictation is still active; update staged without interruption");
        Sleep(200);
    } while(true);
    bool journal_written=false,passed_health=false;Handle candidate_job;
    try {
        j.phase="prepared";WriteJournal(root,j);journal_written=true;
        if(held) StopHeld(client,root,previous,j.token);
        j.phase="stopped";WriteJournal(root,j);
        SelectVersion(root,target.version);
        j.phase="starting";WriteJournal(root,j);
        StartVersion(root,target.version,j.token,false,&candidate_job);
        WaitHealthy(client,root,target,j.token);passed_health=true;
        if(!client.Execute(CoreControlCommand::kSetPaused,j.paused))Fail("Cannot restore pause state");
        // Commit before releasing the hold. Recovery can finish either side of
        // this boundary without discarding the preserved previous version.
        j.phase="healthy";WriteJournal(root,j);
        Release(client,j);
        return "updated";
    } catch(const std::exception& e) {
        j.error=e.what();
        // Only a newly spawned, still-held candidate belongs to this job. It
        // has never been released for input; a hung startup can be rolled back
        // without terminating the old service or any user's application.
        if(candidate_job.value&&!passed_health) {
            TerminateJobObject(candidate_job.value,1);
            const auto until=GetTickCount64()+3000;
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
            while(GetTickCount64()<until) {
                if(QueryInformationJobObject(candidate_job.value,JobObjectBasicAccountingInformation,&accounting,sizeof(accounting),nullptr)&&!accounting.ActiveProcesses)break;
                Sleep(30);
            }
        }
        if(!journal_written){if(held)client.Execute(CoreControlCommand::kReleaseUpgrade,false,j.token);throw;}
        try { RollBackTransaction(root,j,client); }
        catch(const std::exception& recovery) {
            // Keep a pending journal so the stable launcher retries recovery.
            j.phase="starting";j.error+="; recovery deferred: ";j.error+=recovery.what();
            WriteJournal(root,j);
            throw std::runtime_error(j.error);
        }
        throw std::runtime_error(j.error+"; previous version restored");
    }
}
}
std::string ApplyUpdate(const Path& root,const Path& package,DWORD idle_wait_ms) {
    CheckRoot(root);UpdateLock lock(root);if(!lock.Locked()) Fail("Another update or launcher is active");
    auto manifest=StagePackage(package,root);RepairHostAccess(root);CoreControlClient client;Initialize(client);
    Recover(root,client);return Switch(root,manifest,client,idle_wait_ms);
}
std::string RollbackUpdate(const Path& root,DWORD idle_wait_ms) {
    CheckRoot(root);UpdateLock lock(root);if(!lock.Locked()) Fail("Another update or launcher is active");
    CoreControlClient client;Initialize(client);Recover(root,client);auto j=ReadJournal(root);
    if(j.previous.empty()||j.previous==CurrentVersion(root)) Fail("No different previous version is available");
    return Switch(root,Installed(root,j.previous),client,idle_wait_ms);
}
void LaunchManaged(const Path& root,bool show) {
    CheckRoot(root);UpdateLock lock(root);if(!lock.Locked()) return;
    CoreControlClient client;Initialize(client);Recover(root,client);
    auto version=CurrentVersion(root);auto s=client.Query();
    if(s.online) {
        if(!IsVersion(s,root,version)) Fail("A different installation is running");
        if(show) LaunchSettings(Binary(root,version));
        return;
    }
    if(FindWindowW(kCoreControlWindowClass,nullptr)||SupervisorActive()) Fail("Service is starting or unresponsive");
    Installed(root,version);StartVersion(root,version,0,show);
}
std::string UpdateStatus(const Path& root) {
    CheckRoot(root);CoreControlClient client;Initialize(client);const auto s=client.Query();const auto j=ReadJournal(root);
    nlohmann::json out={{"selected_version",CurrentVersion(root)},{"phase",j.phase},{"previous",j.previous},
        {"target",j.target},{"error",j.error},{"online",s.online},{"build_id",s.build_id},
        {"process_id",s.runtime.process_id},{"supervisor_pid",s.supervisor_pid},{"initialized",s.initialized},
        {"session_open",s.session_open},{"upgrade_hold",s.upgrading},{"supports_upgrade",s.supports_upgrade},
        {"connected_hosts",s.connected_hosts},{"compatible_old_hosts",s.compatible_old_hosts},{"refresh_hosts",s.refresh_hosts},
        {"data",WideToUtf8((root/L"data").wstring())}};
    return out.dump(2);
}
}
