// Real x86 loader/TIP talking to an x64 coordinator on isolated test pipes.
// No global registration, user window, microphone, or online API.
#include "ipc/command_pipe_server.h"
#include "ipc/observation_pipe.h"
#include "tsf/guids.h"
#include <msctf.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
using namespace voice_tsf_poc;
using Microsoft::WRL::ComPtr;
#define CHECK(x) do{if(!(x))throw std::runtime_error("line "+std::to_string(__LINE__)+": " #x);}while(0)
constexpr wchar_t kSynthetic[]=L"\u4f01\u4e1a\u5fae\u4fe1 \U0001f642 correction";
void Pump(DWORD ms){auto until=GetTickCount64()+ms;do{MSG m;while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(5);}while(GetTickCount64()<until);}
int Child(const std::filesystem::path& root){
 CHECK(sizeof(void*)==4);CHECK(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)));
 HMODULE dll=LoadLibraryW((root/L"bootstrap"/L"VoiceTsf32.dll").c_str());CHECK(dll);
 using Factory=HRESULT(WINAPI*)(REFCLSID,REFIID,void**);Factory create=nullptr;
 auto raw=GetProcAddress(dll,"DllGetClassObject");std::memcpy(&create,&raw,sizeof(raw));CHECK(create);
 ComPtr<IClassFactory> factory;CHECK(SUCCEEDED(create(kTextServiceClsid,IID_PPV_ARGS(&factory))));
 ComPtr<ITfTextInputProcessor> service;CHECK(SUCCEEDED(factory->CreateInstance(nullptr,IID_PPV_ARGS(&service))));
 ComPtr<ITfThreadMgr> manager;CHECK(SUCCEEDED(CoCreateInstance(CLSID_TF_ThreadMgr,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&manager))));
 CHECK(SUCCEEDED(service->Activate(manager.Get(),1)));
 ObservationClient observations;CHECK(observations.Start(GetCurrentProcessId(),GetCurrentThreadId(),7788));
 ObservationEvent e;e.kind=ObservationKind::kStarted;e.session=88;e.context=99;e.before=L"synthetic";e.after=kSynthetic;
 observations.Queue(e);CHECK(observations.Flush(5000));observations.Stop();
 Pump(2000);service->Deactivate();service.Reset();factory.Reset();manager.Reset();FreeLibrary(dll);CoUninitialize();return 0;
}
int wmain(int argc,wchar_t** argv){try{
 if(argc==3&&wcscmp(argv[1],L"--child")==0)return Child(argv[2]);
 CHECK(argc==4&&sizeof(void*)==8);
 wchar_t temp[MAX_PATH];CHECK(GetTempPathW(MAX_PATH,temp));
 auto root=std::filesystem::path(temp)/(L"VoiceTsfCrossArch-"+std::to_wstring(GetCurrentProcessId()));
 struct Cleanup{std::filesystem::path path;~Cleanup(){std::error_code e;std::filesystem::remove_all(path,e);}} cleanup{root};
 std::filesystem::create_directories(root/L"bootstrap");std::filesystem::create_directories(root/L"versions"/L"test");
 std::filesystem::copy_file(argv[1],root/L"bootstrap"/L"VoiceTsf32.dll");
 std::filesystem::copy_file(argv[2],root/L"versions"/L"test"/L"VoiceTsfCore32.dll");
 {std::ofstream out(root/L"current.version");out<<"test\n";}
 CommandPipeServer server;CHECK(server.Start());std::atomic<unsigned> seen{0};
 ObservationServer observations;CHECK(observations.Start([&](const ObservationEvent& e){if(e.instance==7788&&e.session==88&&e.context==99&&e.before==L"synthetic"&&e.after==kSynthetic)++seen;return true;}));
 auto cmd=L"\""+std::wstring(argv[3])+L"\" --child \""+root.wstring()+L"\"";
 STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};CHECK(CreateProcessW(nullptr,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi));
 bool ready=false,ping=false;auto until=GetTickCount64()+10000;
 while(GetTickCount64()<until&&WaitForSingleObject(pi.hProcess,10)==WAIT_TIMEOUT){
  for(const auto& h:server.HostsSnapshot())if(h.process_id==pi.dwProcessId&&h.current){ready=true;if(!ping)ping=server.ProbeForTest(h.instance_id);}
 }
 bool ended=WaitForSingleObject(pi.hProcess,0)==WAIT_OBJECT_0;DWORD code=1;
 if(ended)GetExitCodeProcess(pi.hProcess,&code);else{TerminateProcess(pi.hProcess,1);WaitForSingleObject(pi.hProcess,2000);}
 CloseHandle(pi.hThread);CloseHandle(pi.hProcess);observations.Stop();server.Stop();
 CHECK(ended&&code==0);CHECK(ready&&ping);CHECK(seen==1);
 std::puts("PASS x86 real loader/TIP to x64 coordinator: capabilities/build, UI-thread ping, UTF-16 Chinese/emoji observation and ACK");return 0;
 }catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 1;}}
