#include "install/install_layout.h"
#include "build_info.h"
#include <windows.h>
#include <shellapi.h>
#include <filesystem>
#include <fstream>
#include <string>
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int){
 int argc=0;auto args=CommandLineToArgvW(GetCommandLineW(),&argc);bool show=false;std::uint64_t token=0;
 for(int i=1;i<argc;++i){if(std::wstring(args[i])==L"--show")show=true;else if(std::wstring(args[i])==L"--upgrade-token"&&i+1<argc)token=wcstoull(args[++i],nullptr,10);}
 LocalFree(args);
 wchar_t exe[32768]{};GetModuleFileNameW(nullptr,exe,32768);auto base=std::filesystem::path(exe).parent_path();auto paths=voice_tsf_poc::install::PathsFor(base);
#ifdef VOICE_TSF_WATCHDOG_TEST
 HANDLE singleton=CreateMutexW(nullptr,TRUE,L"Local\\VoiceTsf.Watchdog.IsolatedTest.v2");
#else
 HANDLE singleton=CreateMutexW(nullptr,TRUE,L"Local\\VoiceTsf.Watchdog.v2");
#endif
 if(!singleton)return 1;
 if(GetLastError()==ERROR_ALREADY_EXISTS){
  if(show)ShellExecuteW(nullptr,L"open",(base/L"VoiceTsfSettings.exe").c_str(),nullptr,base.c_str(),SW_SHOWNORMAL);
  CloseHandle(singleton);return 0;
 }
 unsigned failures=0;DWORD exit_code=0;
 for(;;){
  auto app=base/L"VoiceTsf.exe";std::wstring cmd=L"\""+app.wstring()+L"\" --core"+(show?L" --show":L"")+L" --supervisor-pid "+std::to_wstring(GetCurrentProcessId())+(token?L" --upgrade-token "+std::to_wstring(token):L"");
  STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};const auto start=GetTickCount64();
  HANDLE ready_event=token?CreateEventW(nullptr,TRUE,FALSE,voice_tsf_poc::install::UpgradeReadyEventName(GetCurrentProcessId(),token).c_str()):nullptr;
  if(token&&!ready_event){exit_code=1;break;}
  if(!CreateProcessW(app.c_str(),cmd.data(),nullptr,nullptr,FALSE,0,nullptr,base.c_str(),&si,&pi)){exit_code=GetLastError();if(ready_event)CloseHandle(ready_event);break;}
  CloseHandle(pi.hThread);
  if(ready_event){
   HANDLE waits[]={pi.hProcess,ready_event};
   if(WaitForMultipleObjects(2,waits,FALSE,INFINITE)==WAIT_OBJECT_0+1)token=0;
   // Both can signal together. Read the event even when process exit won.
   if(WaitForSingleObject(ready_event,0)==WAIT_OBJECT_0)token=0;
   CloseHandle(ready_event);
  }
  WaitForSingleObject(pi.hProcess,INFINITE);GetExitCodeProcess(pi.hProcess,&exit_code);CloseHandle(pi.hProcess);
  if(exit_code==0||exit_code==voice_tsf_poc::kUpgradeExitCode||token)break; // Intentional exit must never resurrect the service.
  {std::ofstream log(paths.data/L"recovery.log",std::ios::app);log<<"core_exit="<<exit_code<<" uptime_ms="<<(GetTickCount64()-start)<<"\n";}
  if(GetTickCount64()-start>300000)failures=0;
  if(++failures>=5)break; // Stop a crash loop; manual relaunch remains possible.
  Sleep(1000u<<(failures-1));show=false;
 }
 ReleaseMutex(singleton);CloseHandle(singleton);return static_cast<int>(exit_code);
}
