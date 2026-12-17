#include "ipc/command_pipe_server.h"
#include "input/hotkey_state.h"
#include "ipc/pipe_io.h"
#include "tsf/guids.h"
#include "tsf/msctf_compat.h"
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

using namespace voice_tsf_poc;
void Check(bool ok, const char *what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s error=%lu\n", what, GetLastError()); std::exit(1); }
}
ULONGLONG CpuTime() {
    FILETIME a,b,k,u;
    Check(GetProcessTimes(GetCurrentProcess(), &a,&b,&k,&u), "CPU time");
    ULARGE_INTEGER kt,ut;
    kt.LowPart=k.dwLowDateTime; kt.HighPart=k.dwHighDateTime;
    ut.LowPart=u.dwLowDateTime; ut.HighPart=u.dwHighDateTime;
    return (kt.QuadPart+ut.QuadPart)/10000;
}
HANDLE ConnectClient() {
    for (int i=0;i<100;++i) {
        HANDLE h=CreateFileW(kCommandPipeName, GENERIC_READ|GENERIC_WRITE,0,nullptr,
                              OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
        if(h!=INVALID_HANDLE_VALUE) return h;
        Sleep(20);
    }
    Check(false,"connect test pipe"); return INVALID_HANDLE_VALUE;
}
int wmain(int argc,wchar_t **argv) {
    Check(argc==2,"DLL argument");
    RightAltState alt;
    alt.Start(true);
    Check(!alt.Down(true,false) && !alt.Up(false),"inherited Alt pair passes");
    Check(alt.Down(true,false) && alt.Down(true,false),"capture and repeat");
    Check(!alt.Up(true) && alt.Owned(),"injected release bypasses ownership");
    Check(alt.Up(false) && !alt.Owned() && !alt.Up(false),"matched and orphan release");
    Check(!alt.Down(false,false) && !alt.Down(true,false) && !alt.Up(false),"pause/resume mid-key");
    Check(alt.Down(true,false) && alt.Up(false),"capture after resume");
    std::puts("PASS hotkey ownership");

    CommandPipeServer server;
    Check(server.Start(),"server start");
    HANDLE client=ConnectClient(); // Deliberately never send the greeting.
    Sleep(30);
    ULONGLONG start=GetTickCount64();
    server.Stop();
    Check(GetTickCount64()-start<1000,"stop while greeting blocked");
    CloseHandle(client);
    Check(server.Start(),"restart server");
    client=ConnectClient();
    HANDLE stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    PipeHello hello={kPipeHelloMagic,kProtocolVersion,GetCurrentProcessId(),GetCurrentThreadId(),1};
    DWORD bytes=0;
    Check(PipeTransfer(client,stop,true,&hello,sizeof(hello),&bytes,500),"greeting");
    for(int i=0;i<100 && server.ConnectedClients()==0;++i) Sleep(10);
    start=GetTickCount64();
    Check(!server.ProbeForTest(),"nonresponsive client deadline");
    Check(GetTickCount64()-start<3000,"response deadline duration");
    CommandHeader ignored_command={};
    Check(PipeTransfer(client,stop,false,&ignored_command,sizeof(ignored_command),&bytes,500),"drain unanswered ping");
    char byte;
    start=GetTickCount64();
    Check(!PipeTransfer(client,stop,false,&byte,1,&bytes,100) && GetLastError()==ERROR_TIMEOUT,"read deadline");
    Check(GetTickCount64()-start<1000,"read deadline duration");
    std::thread cancel([stop]{Sleep(50);SetEvent(stop);});
    start=GetTickCount64();
    Check(!PipeTransfer(client,stop,false,&byte,1,&bytes,INFINITE),"idle read cancelled");
    cancel.join();
    Check(GetTickCount64()-start<1000,"cancellation duration");
    CloseHandle(client); CloseHandle(stop); server.Stop();
    std::puts("PASS pipe timeout, cancellation, blocked handshake and restart");

    Check(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)),"COM");
    HMODULE module=LoadLibraryW(argv[1]); Check(module!=nullptr,"load DLL");
    using GetFactory=HRESULT(STDAPICALLTYPE*)(REFCLSID,REFIID,void**);
    FARPROC address=GetProcAddress(module,"DllGetClassObject");
    GetFactory get_factory=nullptr; std::memcpy(&get_factory,&address,sizeof(address));
    Check(get_factory!=nullptr,"factory entry");
    Microsoft::WRL::ComPtr<IClassFactory> factory;
    Check(SUCCEEDED(get_factory(kTextServiceClsid,IID_PPV_ARGS(&factory))),"factory");
    Microsoft::WRL::ComPtr<ITfThreadMgr> manager;
    Check(SUCCEEDED(CoCreateInstance(CLSID_TF_ThreadMgr,nullptr,CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&manager))),"thread manager");
    Microsoft::WRL::ComPtr<ITfTextInputProcessor> service;
    Check(SUCCEEDED(factory->CreateInstance(nullptr,IID_PPV_ARGS(&service))),"text service");
    Check(SUCCEEDED(service->Activate(manager.Get(),1)),"activate without server");
    ULONGLONG cpu=CpuTime(); Sleep(2200);
    ULONGLONG absent_cpu=CpuTime()-cpu;
    Check(absent_cpu<250,"absent server must not spin");
    Check(server.Start(),"server appears");
    for(int i=0;i<150 && server.ConnectedClients()==0;++i) Sleep(20);
    Check(server.ConnectedClients()>0,"client reconnects");
    std::atomic<bool> positive_done{false};
    bool positive_result=false;
    std::thread positive([&]{positive_result=server.ProbeForTest();positive_done.store(true);});
    start=GetTickCount64();
    while(!positive_done.load() && GetTickCount64()-start<3000) {
        MSG message={};
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&message);
        Sleep(1);
    }
    positive.join();
    Check(positive_result,"normal queued command response");
    std::puts("PASS normal UI command round trip");
    // Ping is read-only. Do not pump the UI, so the queued request must time out.
    bool ping_result=true;
    std::thread ping([&]{ping_result=server.ProbeForTest();});
    ping.join();
    Check(!ping_result,"unresponsive UI request expires");
    MSG pending={};
    while(PeekMessageW(&pending,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&pending);
    std::puts("PASS expired UI request discarded safely");
    server.Stop();
    cpu=CpuTime(); Sleep(2200);
    Check(CpuTime()-cpu<250,"stopped server must not spin");
    start=GetTickCount64(); service->Deactivate();
    Check(GetTickCount64()-start<1000,"deactivate during backoff");
    service.Reset();
    Check(server.Start(),"lifecycle server");
    Check(SUCCEEDED(factory->CreateInstance(nullptr,IID_PPV_ARGS(&service))),"queued create");
    Check(SUCCEEDED(service->Activate(manager.Get(),1)),"queued activate");
    for(int i=0;i<150 && server.ConnectedClients()==0;++i) Sleep(20);
    Check(server.ConnectedClients()>0,"queued connection");
    std::thread queued([&]{server.ProbeForTest();});
    Sleep(80);
    start=GetTickCount64();
    service->Deactivate();
    Check(GetTickCount64()-start<1000,"shutdown with queued UI command");
    queued.join(); service.Reset();
    std::puts("PASS shutdown with pending UI command");
    ULONGLONG maximum=0;
    for(int i=0;i<300;++i) {
        Check(SUCCEEDED(factory->CreateInstance(nullptr,IID_PPV_ARGS(&service))),"lifecycle create");
        Check(SUCCEEDED(service->Activate(manager.Get(),1)),"lifecycle activate");
        Sleep(i%3==0 ? 20 : i%3-1);
        start=GetTickCount64();
        Check(SUCCEEDED(service->Deactivate()),"lifecycle deactivate");
        ULONGLONG elapsed=GetTickCount64()-start;
        if(elapsed>maximum) maximum=elapsed;
        Check(elapsed<1000,"lifecycle deadline");
        service.Reset();
        if(i%30==0) { server.Stop(); Check(server.Start(),"repeated restart"); }
    }
    server.Stop(); manager.Reset(); factory.Reset(); CoUninitialize();
    std::printf("PASS absent CPU=%llu ms; 300 lifecycles, max shutdown=%llu ms\n",absent_cpu,maximum);
    return 0;
}
