#include "history/text_history.h"
#include "text_utils.h"
#include <iostream>
#include <filesystem>
#include <stdexcept>
using namespace voice_tsf_poc;
int wmain(int argc,wchar_t** argv){
    try{
        if(argc<2)throw std::runtime_error("Usage: VoiceTsfHistory export|validate|import|status --data-dir PATH [--output NEW_DIR] [--proposal FILE]");
        std::filesystem::path data,output,proposal;const std::wstring command=argv[1];
        for(int i=2;i<argc;i+=2){if(i+1>=argc)throw std::runtime_error("Missing option value");const std::wstring option=argv[i];if(option==L"--data-dir")data=argv[i+1];else if(option==L"--output")output=argv[i+1];else if(option==L"--proposal")proposal=argv[i+1];else throw std::runtime_error("Unknown option");}
        if(data.empty()||!data.is_absolute())throw std::runtime_error("Absolute --data-dir is required");
        if(command==L"export"){
            if(output.empty()){SYSTEMTIME s{};GetSystemTime(&s);wchar_t suffix[80]{};swprintf(suffix,80,L"%04u%02u%02u-%02u%02u%02u-%03u-%lu",s.wYear,s.wMonth,s.wDay,s.wHour,s.wMinute,s.wSecond,s.wMilliseconds,GetCurrentProcessId());output=data/L"agent-exports"/suffix;}
            TextHistory::Export(data,output);std::cout<<HistoryJson{{"ok",true},{"export_directory",WideToUtf8(output.wstring())}}.dump()<<'\n';
        }else if(command==L"validate"||command==L"import"){
            if(proposal.empty())throw std::runtime_error("--proposal required");
            TextHistory::Import(data,proposal,command==L"validate");std::cout<<HistoryJson{{"ok",true},{"imported",command==L"import"}}.dump()<<'\n';
        }else if(command==L"status")std::cout<<TextHistory::State(data).dump(2)<<'\n';
        else throw std::runtime_error("Unknown command");
        return 0;
    }catch(const std::exception& e){std::cerr<<HistoryJson{{"ok",false},{"error",e.what()}}.dump()<<'\n';return 1;}
}
