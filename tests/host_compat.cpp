#include "host_arch.h"
// Real Windows AppContainer and cross-process child-window regression.
// Uses isolated pipes, synthetic text only, no registration or microphone.
#include "ipc/command_pipe_server.h"
#include "ipc/observation_pipe.h"
#include "ipc/host_window.h"
#include "ipc/ipc_security.h"
#include "ipc/pipe_io.h"
#include "install/install_layout.h"
#include "tsf/guids.h"
#include <userenv.h>
#include <msctf.h>
#include <cstring>
#include <wrl/client.h>
#include <cstdio>
#include <stdexcept>
#include <filesystem>
#include <thread>
using namespace voice_tsf_poc;
using Microsoft::WRL::ComPtr;
#define CHECK(x) do{if(!(x))throw std::runtime_error("line "+std::to_string(__LINE__)+": " #x " error="+std::to_string(GetLastError()));}while(0)
void Pump(DWORD ms){auto end=GetTickCount64()+ms;do{MSG m;while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(5);}while(GetTickCount64()<end);}
void PipeIdentity(DWORD flags,bool expected,DWORD foreign_thread){
 auto name=L"\\\\.\\pipe\\VoiceTsf.IsolatedIdentity."+std::to_wstring(GetCurrentProcessId());
 HostIpcSecurity security(true);CHECK(security.valid());
 HANDLE stop=CreateEventW(nullptr,TRUE,FALSE,nullptr),release=CreateEventW(nullptr,TRUE,FALSE,nullptr);
 HANDLE pipe=CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_REJECT_REMOTE_CLIENTS,1,4096,4096,0,security.get());CHECK(pipe!=INVALID_HANDLE_VALUE);
 std::atomic<bool> sent{false};
 std::thread client([&]{
  HANDLE h=CreateFileW(name.c_str(),kHostPipeAccess,0,nullptr,OPEN_EXISTING,flags,nullptr);
  if(h!=INVALID_HANDLE_VALUE){PipeHello hello{kPipeHelloMagic,kProtocolVersion,GetCurrentProcessId(),GetCurrentThreadId(),123};DWORD n=0;
   sent=PipeTransfer(h,stop,true,&hello,sizeof(hello),&n,2000)&&n==sizeof(hello);
   if(sent)WaitForSingleObject(release,5000);
   CloseHandle(h);
  }else SetEvent(stop);
 });
 bool accepted=false,spoof_rejected=false,reverted=false;std::wstring package;
 PipeHello hello{};DWORD n=0;
 if(PipeConnect(pipe,stop)&&PipeTransfer(pipe,stop,false,&hello,sizeof(hello),&n,2000)&&n==sizeof(hello)){
  spoof_rejected=!AuthenticateHostPipePeer(pipe,0,hello.thread_id)&&
   !AuthenticateHostPipePeer(pipe,hello.process_id+1,hello.thread_id)&&
   !AuthenticateHostPipePeer(pipe,hello.process_id,0)&&
   !AuthenticateHostPipePeer(pipe,hello.process_id,foreign_thread);
  accepted=AuthenticateHostPipePeer(pipe,hello.process_id,hello.thread_id,&package);
  HANDLE token=nullptr;BOOL opened=OpenThreadToken(GetCurrentThread(),TOKEN_QUERY,TRUE,&token);
  reverted=!opened&&GetLastError()==ERROR_NO_TOKEN;if(token)CloseHandle(token);
 }
 SetEvent(release);client.join();CloseHandle(pipe);CloseHandle(stop);CloseHandle(release);
 CHECK(sent);CHECK(spoof_rejected);CHECK(accepted==expected);CHECK(reverted);CHECK(package.empty());
}
int Child(const std::filesystem::path& root){
 HANDLE token=nullptr;DWORD ac=0,bytes=0;CHECK(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token));CHECK(GetTokenInformation(token,TokenIsAppContainer,&ac,sizeof(ac),&bytes));CloseHandle(token);CHECK(ac==1);
 auto private_file=root/L"data"/L"private.txt";
 HANDLE file=CreateFileW(private_file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);CHECK(file==INVALID_HANDLE_VALUE && GetLastError()==ERROR_ACCESS_DENIED);
 HANDLE event=OpenEventW(SYNCHRONIZE|EVENT_MODIFY_STATE,FALSE,L"Local\\VoiceTsf.IsolatedHost.Cancel");CHECK(event);CHECK(SetEvent(event));CloseHandle(event);
 // Granting pipe data access must not grant permission to impersonate a server.
 HANDLE rogue=CreateNamedPipeW(kCommandPipeName,PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE,PIPE_UNLIMITED_INSTANCES,4096,4096,0,nullptr);CHECK(rogue==INVALID_HANDLE_VALUE && GetLastError()==ERROR_ACCESS_DENIED);
 CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
 auto dll=LoadLibraryW((root/L"bootstrap"/voice_tsf_poc::kHostLoaderFile).c_str());CHECK(dll);
 using Factory=HRESULT(WINAPI*)(REFCLSID,REFIID,void**);Factory factory_fn=nullptr;auto raw=GetProcAddress(dll,"DllGetClassObject");std::memcpy(&factory_fn,&raw,sizeof(raw));CHECK(factory_fn);
 ComPtr<IClassFactory> factory;CHECK(SUCCEEDED(factory_fn(kTextServiceClsid,IID_PPV_ARGS(&factory))));
 ComPtr<ITfTextInputProcessor> service;CHECK(SUCCEEDED(factory->CreateInstance(nullptr,IID_PPV_ARGS(&service))));
 ComPtr<ITfThreadMgr> manager;CHECK(SUCCEEDED(CoCreateInstance(CLSID_TF_ThreadMgr,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&manager))));
 CHECK(SUCCEEDED(service->Activate(manager.Get(),1)));
 // Observation ACK path is also exercised inside the sandbox.
 ObservationClient observations;CHECK(observations.Start(GetCurrentProcessId(),GetCurrentThreadId(),7788));
 ObservationEvent e;e.kind=ObservationKind::kStarted;e.session=88;e.context=99;e.after=L"synthetic";observations.Queue(e);CHECK(observations.Flush(5000));observations.Stop();
 Pump(2000);service->Deactivate();service.Reset();factory.Reset();manager.Reset();FreeLibrary(dll);CoUninitialize();
 std::puts("PASS AppContainer: real loader/TIP handshake, observation ACK, cancel, private data denied, rogue server denied");return 0;
}
int wmain(int argc,wchar_t** argv){try{
 if(argc==3 && wcscmp(argv[1],L"--child")==0)return Child(argv[2]);
 if(argc==3 && wcscmp(argv[1],L"--window")==0){HWND root=reinterpret_cast<HWND>(wcstoull(argv[2],nullptr,10));HWND child=CreateWindowExW(0,L"STATIC",L"",WS_CHILD,0,0,10,10,root,nullptr,GetModuleHandleW(nullptr),nullptr);CHECK(child);Pump(1500);DestroyWindow(child);return 0;}
 if(argc==2 && wcscmp(argv[1],L"--identity-peer")==0){Sleep(10000);return 0;}
 CHECK(argc==3);
 wchar_t temp[MAX_PATH],exe[32768];GetTempPathW(MAX_PATH,temp);GetModuleFileNameW(nullptr,exe,32768);
 // A desktop primary token must not authorize an anonymous effective pipe
 // identity. Also keep legacy clients and identification-only clients working.
 STARTUPINFOW identity_si{};identity_si.cb=sizeof(identity_si);PROCESS_INFORMATION identity_pi{};
 auto identity_cmd=L"\""+std::wstring(exe)+L"\" --identity-peer";
 CHECK(CreateProcessW(nullptr,identity_cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&identity_si,&identity_pi));
 struct IdentityCleanup{PROCESS_INFORMATION& pi;~IdentityCleanup(){TerminateProcess(pi.hProcess,0);WaitForSingleObject(pi.hProcess,2000);CloseHandle(pi.hProcess);CloseHandle(pi.hThread);}} identity_cleanup{identity_pi};
 PipeIdentity(FILE_FLAG_OVERLAPPED,true,identity_pi.dwThreadId);
 PipeIdentity(kHostPipeFlags,true,identity_pi.dwThreadId);
 PipeIdentity(FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,false,identity_pi.dwThreadId);
 std::puts("PASS pipe identity: legacy and identification accepted; anonymous, spoofed PID and foreign thread rejected; impersonation always reverted");
 auto root=std::filesystem::path(temp)/(L"VoiceTsfHostTest-"+std::to_wstring(GetCurrentProcessId()));
 struct Cleanup{std::filesystem::path root;std::wstring profile;PSID sid=nullptr;~Cleanup(){if(sid)FreeSid(sid);if(!profile.empty())DeleteAppContainerProfile(profile.c_str());std::error_code ec;std::filesystem::remove_all(root,ec);}}cleanup{root,L"VoiceTsf.HostTest."+std::to_wstring(GetCurrentProcessId())};
 std::filesystem::create_directories(root/L"bootstrap");std::filesystem::create_directories(root/L"versions"/L"test");std::filesystem::create_directories(root/L"data");
 std::filesystem::copy_file(exe,root/L"probe.exe");std::filesystem::copy_file(argv[1],root/L"bootstrap"/voice_tsf_poc::kHostLoaderFile);std::filesystem::copy_file(argv[2],root/L"versions"/L"test"/voice_tsf_poc::kHostCoreFile);
 install::AtomicWrite(root/L"data"/L"private.txt","synthetic private text");install::SelectVersion(root,"test");install::RepairHostAccess(root);install::SelectVersion(root,"test"); // replacement keeps read ACL
 install::GrantAppContainerRead(root/L"probe.exe");
 CHECK(SUCCEEDED(CreateAppContainerProfile(cleanup.profile.c_str(),L"Voice TSF regression",L"Disposable test",nullptr,0,&cleanup.sid)));
 LPWSTR sid_text=nullptr;CHECK(ConvertSidToStringSidW(cleanup.sid,&sid_text));HostIpcSecurity security(false,sid_text);LocalFree(sid_text);CHECK(security.valid());
 HANDLE cancel=CreateEventW(security.get(),TRUE,FALSE,L"Local\\VoiceTsf.IsolatedHost.Cancel");CHECK(cancel);
 CommandPipeServer server;CHECK(server.Start());std::atomic<unsigned> observations{0};ObservationServer obs;CHECK(obs.Start([&](const ObservationEvent& e){if(e.after==L"synthetic")++observations;return true;}));
 SECURITY_CAPABILITIES cap{};cap.AppContainerSid=cleanup.sid;SIZE_T bytes=0;InitializeProcThreadAttributeList(nullptr,1,0,&bytes);std::vector<BYTE> attrs(bytes);STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());CHECK(InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&bytes));CHECK(UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,&cap,sizeof(cap),nullptr,nullptr));
 si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;si.StartupInfo.hStdInput=GetStdHandle(STD_INPUT_HANDLE);si.StartupInfo.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);si.StartupInfo.hStdError=GetStdHandle(STD_ERROR_HANDLE);
 auto cmd=L"\""+(root/L"probe.exe").wstring()+L"\" --child \""+root.wstring()+L"\"";PROCESS_INFORMATION pi{};CHECK(CreateProcessW(nullptr,cmd.data(),nullptr,nullptr,TRUE,EXTENDED_STARTUPINFO_PRESENT,nullptr,L"C:\\Windows\\System32",&si.StartupInfo,&pi));DeleteProcThreadAttributeList(si.lpAttributeList);
 bool connected=false;auto until=GetTickCount64()+10000;while(GetTickCount64()<until&&WaitForSingleObject(pi.hProcess,10)==WAIT_TIMEOUT){for(const auto& h:server.HostsSnapshot())if(h.process_id==pi.dwProcessId&&h.current)connected=true;}
 CHECK(WaitForSingleObject(pi.hProcess,0)==WAIT_OBJECT_0);DWORD code=0;GetExitCodeProcess(pi.hProcess,&code);CloseHandle(pi.hProcess);CloseHandle(pi.hThread);CHECK(code==0);CHECK(connected);CHECK(observations==1);CHECK(WaitForSingleObject(cancel,0)==WAIT_OBJECT_0);CloseHandle(cancel);obs.Stop();server.Stop();
 // A child process qualifies only inside its exact parent root. Owned popups
 // and unrelated top-level windows do not qualify. No focus is changed.
 HWND frame=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,0,0,10,10,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr),other=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,0,0,10,10,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);CHECK(frame&&other);
 STARTUPINFOW basic{};basic.cb=sizeof(basic);cmd=L"\""+std::wstring(exe)+L"\" --window "+std::to_wstring(reinterpret_cast<ULONG_PTR>(frame));CHECK(CreateProcessW(nullptr,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&basic,&pi));
 bool hosted=false;until=GetTickCount64()+3000;while(GetTickCount64()<until && WaitForSingleObject(pi.hProcess,10)==WAIT_TIMEOUT){if(WindowHostsProcess(frame,pi.dwProcessId))hosted=true;CHECK(!WindowHostsProcess(other,pi.dwProcessId));Pump(5);}CHECK(hosted);CHECK(!WindowHostsProcess(nullptr,pi.dwProcessId));CHECK(!WindowHostsProcess(frame,pi.dwProcessId));CloseHandle(pi.hProcess);CloseHandle(pi.hThread);DestroyWindow(other);DestroyWindow(frame);
 std::puts("PASS hosted-window identity: cross-process child accepted, unrelated root and detached child rejected");return 0;
 }catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 1;}}
