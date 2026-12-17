#pragma once
#include <windows.h>
#include <dbghelp.h>
#include <filesystem>
#include <cstdio>
namespace voice_tsf_poc {
inline wchar_t crash_directory[MAX_PATH]{};
inline LONG WINAPI WriteCrashDump(EXCEPTION_POINTERS* exception){
 wchar_t path[MAX_PATH]{};SYSTEMTIME t{};GetLocalTime(&t);
 swprintf_s(path,L"%ls\\crash-%04u%02u%02u-%02u%02u%02u-%lu.txt",crash_directory,t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,GetCurrentProcessId());
 HANDLE file=CreateFileW(path,GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
 // A minidump includes stack memory, which can contain microphone samples.
 // Retain only exception metadata under the text-only retention policy.
 if(file!=INVALID_HANDLE_VALUE){
  char message[256]{};const auto* record=exception?exception->ExceptionRecord:nullptr;
  const int count=snprintf(message,sizeof(message),"Voice TSF exception metadata\r\nprocess=%lu thread=%lu code=0x%08lx address=%p\r\n",GetCurrentProcessId(),GetCurrentThreadId(),record?record->ExceptionCode:0,record?record->ExceptionAddress:nullptr);
  DWORD written=0;if(count>0)WriteFile(file,message,static_cast<DWORD>(count),&written,nullptr);CloseHandle(file);
 }
 return EXCEPTION_EXECUTE_HANDLER;
}
inline void EnableCrashLog(const std::filesystem::path& base){
 auto folder=base/L"crashes";std::error_code ec;std::filesystem::create_directories(folder,ec);
 if(!ec&&folder.wstring().size()<MAX_PATH){wcscpy_s(crash_directory,folder.c_str());SetUnhandledExceptionFilter(WriteCrashDump);}
}
}
