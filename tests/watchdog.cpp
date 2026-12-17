// Execute the real supervisor logic with an isolated mutex and a fake core.
// The child never loads TSF, installs startup entries or uses audio/network.
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

void Check(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
int main(int argc,char** argv){
    wchar_t executable[32768]{};GetModuleFileNameW(nullptr,executable,32768);
    auto module=std::filesystem::path(executable);auto base=module.parent_path();
    if(argc>1&&std::string(argv[1])=="--core"){
        int mode=0,count=0;std::ifstream(base/L"mode")>>mode;std::ifstream(base/L"count")>>count;
        std::ofstream(base/L"count")<<++count;
        if(mode==0)return 0;
        if(mode==1)return count<3?23:0;
        return 23;
    }
    wchar_t temp[MAX_PATH]{};GetTempPathW(MAX_PATH,temp);
    auto scratch=std::filesystem::path(temp)/(L"VoiceTsfWatchdogTest-"+std::to_wstring(GetCurrentProcessId()));
    try{
        std::filesystem::create_directories(scratch);
        std::filesystem::copy_file(module,scratch/L"VoiceTsf.exe",std::filesystem::copy_options::overwrite_existing);
        auto fixture=base/L"VoiceTsfWatchdogFixture.exe";
        std::filesystem::copy_file(fixture,scratch/L"watchdog.exe",std::filesystem::copy_options::overwrite_existing);
        for(int mode=0;mode<3;++mode){
            std::ofstream(scratch/L"mode")<<mode;std::ofstream(scratch/L"count")<<0;
            auto app=scratch/L"watchdog.exe";auto command=L"\""+app.wstring()+L"\"";
            STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
            Check(CreateProcessW(app.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,scratch.c_str(),&startup,&process)!=FALSE,"launch isolated watchdog");
            CloseHandle(process.hThread);
            const auto wait=WaitForSingleObject(process.hProcess,22000);
            if(wait!=WAIT_OBJECT_0){TerminateProcess(process.hProcess,99);WaitForSingleObject(process.hProcess,1000);}
            DWORD code=99;GetExitCodeProcess(process.hProcess,&code);CloseHandle(process.hProcess);
            Check(wait==WAIT_OBJECT_0,"watchdog deadline");
            int count=0;std::ifstream(scratch/L"count")>>count;
            Check(count==(mode==0?1:mode==1?3:5),"restart count and crash-loop limit");
            Check(code==(mode==2?23u:0u),"intentional vs abnormal exit");
        }
        std::filesystem::remove_all(scratch);
        std::cout<<"PASS watchdog: normal exit, recovery, backoff and bounded crash loop\n";
    }catch(const std::exception& error){std::cerr<<"FAIL "<<error.what()<<"\n";return 1;}
}
