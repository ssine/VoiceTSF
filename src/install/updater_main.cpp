#include "install/upgrade_engine.h"
#include "text_utils.h"
#include <iostream>
int wmain(int argc,wchar_t** argv) {
    using namespace voice_tsf_poc::install;
    try {
        auto paths=PathsFor(ModuleDirectory());
        std::filesystem::path root=paths.root,package;
        std::wstring command;DWORD wait_ms=120000;
        for(int i=1;i<argc;++i) {
            std::wstring arg=argv[i];
            if(arg==L"--root"&&i+1<argc)root=std::filesystem::absolute(argv[++i]);
            else if(arg==L"--wait-seconds"&&i+1<argc) {
                const std::wstring value=argv[++i];std::size_t used=0;
                const auto seconds=std::stoul(value,&used);
                if(used!=value.size()||seconds>3600)throw std::runtime_error("Invalid wait timeout");
                wait_ms=static_cast<DWORD>(seconds*1000);
            } else if(command.empty())command=arg;
            else if(package.empty())package=std::filesystem::absolute(arg);
            else throw std::runtime_error("Unknown argument");
        }
        if(root.empty())throw std::runtime_error("Specify --root for an unpacked updater");
        if(command==L"status")std::cout<<UpdateStatus(root)<<"\n";
        else if(command==L"repair-host-access") {RepairHostAccess(root);std::cout<<"Host access repaired\n";}
        else if(command==L"apply"&&!package.empty())std::cout<<ApplyUpdate(root,package,wait_ms)<<"\n";
        else if(command==L"rollback")std::cout<<RollbackUpdate(root,wait_ms)<<"\n";
        else if(command==L"recover") {LaunchManaged(root,false);std::cout<<UpdateStatus(root)<<"\n";}
        else if(command==L"stage"&&!package.empty()) {
            UpdateLock lock(root);if(!lock.Locked())throw std::runtime_error("Another update is active");
            std::cout<<StagePackage(package,root).version<<"\n";
        } else throw std::runtime_error("Usage: VoiceTsfUpdate [--root DIR] status|apply PACKAGE|rollback|recover|stage PACKAGE|repair-host-access [--wait-seconds N]");
        return 0;
    } catch(const std::exception& e) {std::cerr<<"Voice TSF update: "<<e.what()<<"\n";return 1;}
}
