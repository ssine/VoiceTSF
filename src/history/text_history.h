#pragma once
#include <nlohmann/json.hpp>
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <future>
#include <mutex>
#include <thread>
#include <string>
#include <vector>
namespace voice_tsf_poc {
using HistoryJson=nlohmann::json;
struct HistoryRecord {
    std::string key, session, kind;
    HistoryJson data=HistoryJson::object();
    std::wstring before_utf16,after_utf16;
    bool has_utf16=false;
    std::uint64_t sampled_ms=GetTickCount64();
};
struct TextHistoryRow {std::string session,time,app,status,text;};
class TextHistory {
 public:
    explicit TextHistory(std::filesystem::path data);
    ~TextHistory();
    bool Start();
    void Stop();
    bool Enqueue(HistoryRecord record);
    bool RecordDurable(HistoryRecord record);
    bool Flush(unsigned timeout_ms=5000);
    std::string Error() const;
    static std::filesystem::path DatabasePath(const std::filesystem::path& data);
    static void Initialize(const std::filesystem::path& data);
    static bool Enabled(const std::filesystem::path& data);
    static void SetEnabled(const std::filesystem::path& data,bool enabled);
    static std::vector<TextHistoryRow> Recent(const std::filesystem::path& data,unsigned limit=300);
    static std::string SessionDetails(const std::filesystem::path& data,const std::string& session);
    static HistoryJson State(const std::filesystem::path& data);
    static void Export(const std::filesystem::path& data,const std::filesystem::path& output);
    static HistoryJson Memories(const std::filesystem::path& data);
    static void Import(const std::filesystem::path& data,const std::filesystem::path& proposal,bool dry_run);
    static std::wstring AgentPrompt(const std::filesystem::path& data,const std::filesystem::path& tool);
 private:
    struct Work {HistoryRecord record; std::shared_ptr<std::promise<bool>> ack;std::size_t bytes=0;};
    bool Queue(HistoryRecord,std::shared_ptr<std::promise<bool>> ack);
    void Run();
    std::filesystem::path data_;
    mutable std::mutex mutex_;
    std::condition_variable wake_,flushed_;
    std::deque<Work> queue_;
    std::thread worker_;
    bool stopping_=false,busy_=false,ready_=false;
    std::size_t bytes_=0;
    std::uint64_t dropped_=0;
    std::string error_;
};
}
