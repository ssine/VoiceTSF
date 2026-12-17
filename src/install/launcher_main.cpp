#include "install/upgrade_engine.h"
#include "text_utils.h"
#include <shellapi.h>
#include <fstream>
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int) {
    using namespace voice_tsf_poc;
    auto root=install::ModuleDirectory().parent_path();bool show=false;
    int argc=0;auto args=CommandLineToArgvW(GetCommandLineW(),&argc);
    for(int i=1;i<argc;++i)if(std::wstring(args[i])==L"--show")show=true;
    LocalFree(args);
    try {install::LaunchManaged(root,show);return 0;}
    catch(const std::exception& e) {
        std::ofstream(root/L"data"/L"recovery.log",std::ios::app)<<"launcher: "<<e.what()<<"\n";
        if(show)MessageBoxW(nullptr,Utf8ToWide(e.what()).c_str(),L"Voice TSF",MB_OK|MB_ICONERROR);
        return 1;
    }
}
