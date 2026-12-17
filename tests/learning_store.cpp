#include "history/learning_store.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace voice_tsf_poc;
namespace {
void Check(bool condition, const char *name) {
    if (!condition) { std::cerr << "FAIL " << name << '\n'; std::exit(1); }
}
std::string Read(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Write(const std::filesystem::path &path, const std::string &value) {
    std::ofstream file(path, std::ios::binary); file << value;
}
}
int main() {
    CorrectionCandidate candidate;
    Check(ExtractCorrectionCandidate(u8"飞输", u8"飞书", &candidate) &&
          candidate.before == u8"飞输" && candidate.after == u8"飞书" &&
          candidate.automatic_hotword, "bounded Chinese phrase learns complete word");
    Check(ExtractCorrectionCandidate(u8"请打开，飞输。", u8"请打开，飞书。", &candidate) &&
          candidate.after == u8"飞书", "Chinese punctuation supplies word bounds");
    Check(ExtractCorrectionCandidate(u8"我们在这个很长的句子里面使用飞输处理工作", u8"我们在这个很长的句子里面使用飞书处理工作", &candidate) &&
          candidate.after == u8"书" && !candidate.automatic_hotword,
          "single Chinese scalar in unsegmented sentence is not automatic hotword");
    Check(ExtractCorrectionCandidate("open codx project", "open codex project", &candidate) &&
          candidate.before == "codx" && candidate.after == "codex", "ASCII insertion expands complete word");
    Check(ExtractCorrectionCandidate("open codexx project", "open codex project", &candidate),
          "ASCII internal deletion is correction");
    Check(ExtractCorrectionCandidate(u8"𠀀输", u8"𠀀书", &candidate) && candidate.after == u8"𠀀书",
          "supplementary Unicode scalar preserved");
    Check(!ExtractCorrectionCandidate(u8"内容", u8"内容", &candidate), "no-op ignored");
    Check(!ExtractCorrectionCandidate(u8"内容", "", &candidate), "deletion ignored");
    Check(!ExtractCorrectionCandidate(u8"内容", u8"更多内容", &candidate), "ordinary insertion ignored");
    Check(!ExtractCorrectionCandidate("GPT5", "GPT6", &candidate), "numeric edits ignored");
    Check(!ExtractCorrectionCandidate(u8"我今天很高兴", u8"明天我去工作", &candidate), "sentence rewriting ignored");
    Check(!ExtractCorrectionCandidate(u8"豆包输入法", u8"豆包，输入法", &candidate), "punctuation edits ignored");
    Check(!ExtractCorrectionCandidate(std::string("\xc0\xaf"), "valid", &candidate), "overlong UTF8 rejected");
    Check(!ExtractCorrectionCandidate(std::string("\xed\xa0\x80"), "valid", &candidate), "UTF8 surrogate rejected");
    std::cout << "PASS Unicode diff and conservative word filtering\n";

    const auto root = std::filesystem::temp_directory_path() /
        ("voice-tsf-learning-test-" + std::to_string(std::rand()) + "-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    const auto path = root / "learned.json";
    LearningStore store(path);
    Check(store.Load(), "missing file initializes store");
    Check(store.Observe(101, "test.exe", u8"飞输", u8"飞书"), "first evidence saved");
    const auto id = store.Snapshot().entries.at(0).id;
    Check(store.ActiveHotwords().empty(), "one session not promoted");
    Check(!store.Observe(101, "test.exe", u8"飞输", u8"飞书"), "same session deduplicated");
    Check(store.Observe(102, "test.exe", u8"飞输", u8"飞书"), "second distinct evidence");
    Check(store.ActiveHotwords().empty(), "two sessions not promoted");
    Check(store.Observe(103, "test.exe", u8"飞输", u8"飞书"), "third distinct evidence");
    Check(store.ActiveHotwords() == std::vector<std::string>{u8"飞书"}, "three sessions activate hotword");
    Check(store.UndoLastEvidence(id) && store.ActiveHotwords().empty(), "undo withdraws automatic activation");
    Check(!store.Observe(103, "test.exe", u8"飞输", u8"飞书"), "undone session replay ignored");
    Check(store.SetEntryEnabled(id, true) && !store.ActiveHotwords().empty(), "manual activation");
    Check(store.SetEntryEnabled(id, false) && store.ActiveHotwords().empty(), "disable withdraws hotword");
    Check(!store.Observe(104, "test.exe", u8"飞输", u8"飞书"), "disabled entry cannot relearn itself");
    Check(store.SetEntryEnabled(id, true), "manual re-enable");
    Check(store.SetEnabled(false) && store.ActiveHotwords().empty(), "global disable withdraws learned context");
    Check(!store.Observe(105, "test.exe", u8"飞输", u8"飞书"), "global disable stops evidence collection");
    LearningStore reopened(path);
    Check(reopened.Load() && !reopened.Snapshot().enabled, "global state persisted");
    Check(reopened.Snapshot().entries.at(0).evidence_count == 2, "actual evidence count persisted");
    Check(reopened.SetEnabled(true) && !reopened.ActiveHotwords().empty(), "activation survives restart");
    Check(!reopened.Observe(103, "test.exe", u8"飞输", u8"飞书"), "undo dedup survives restart");
    Check(reopened.DeleteEntry(id) && reopened.Snapshot().entries.empty(), "delete entry");
    std::cout << "PASS independent-session threshold, dedup, undo, disable, persistence\n";

    LearningStore lifecycle(root / "lifecycle.json");Check(lifecycle.Load(), "lifecycle store starts");
    Check(lifecycle.Observe(201,"editor.exe","use Codx here","use Codex here"),"correction evidence recorded");
    Check(!lifecycle.RetractMissing(201,"")&&!lifecycle.RetractMissing(201," \r\n\t"),"clear and blank text are neutral");
    Check(lifecycle.Snapshot().entries.at(0).evidence_count==1,"clear preserves correction evidence");
    Check(lifecycle.RetractMissing(201,"use Codx here"),"explicit correction reversal retracts evidence");
    Check(lifecycle.Snapshot().entries.at(0).evidence_count==0,"reversal persists independently of later clear");
    Check(!lifecycle.RetractMissing(201,""),"clear cannot revive reversed evidence");

    const auto blocked = root / "blocked.json";
    LearningStore blocked_store(blocked);
    Check(blocked_store.Load(), "atomic test initialize");
    std::filesystem::create_directory(blocked);
    std::string error;
    Check(!blocked_store.Observe(1, "test.exe", u8"飞输", u8"飞书", &error) && !error.empty(),
          "atomic replacement failure reported");
    Check(blocked_store.Snapshot().entries.empty() && std::filesystem::is_directory(blocked),
          "failed save leaves memory and destination intact");
    std::filesystem::remove(blocked);
    Check(blocked_store.Observe(1, "test.exe", u8"飞输", u8"飞书"), "failed save can retry same session");
#ifdef _WIN32
    const auto original = Read(blocked);
    HANDLE lock = CreateFileW(blocked.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(lock != INVALID_HANDLE_VALUE, "hold destination without delete sharing");
    Check(!blocked_store.SetEnabled(false), "locked destination prevents atomic replacement");
    CloseHandle(lock);
    Check(Read(blocked) == original && blocked_store.Snapshot().enabled,
          "locked save preserves original bytes and memory");
#endif
    std::atomic<bool> reader_done{false};
    std::atomic<bool> reader_ok{true};
    std::thread reader([&] {
        while (!reader_done.load()) {
            LearningStore snapshot(blocked);
            std::string reason;
            if (!snapshot.Load(&reason)) { std::cerr << "reader: " << reason << '\n'; reader_ok.store(false); break; }
        }
    });
    bool writer_ok = true;
    for (int index = 0; index < 20; ++index) {
        std::string reason;
        if (!blocked_store.SetEnabled(index % 2 == 0, &reason)) { writer_ok = false; std::cerr << "writer: " << reason << '\n'; }
    }
    reader_done.store(true);
    reader.join();
    Check(writer_ok && reader_ok.load(), "settings readers do not block atomic core writes");
    Write(blocked, "{ invalid json");
    const auto corrupted = Read(blocked);
    Check(!blocked_store.Load(), "corrupt file rejected");
    Check(!blocked_store.SetEnabled(false) && Read(blocked) == corrupted,
          "corrupt file never overwritten by new empty state");
    for (const auto &entry : std::filesystem::directory_iterator(root)) {
        Check(entry.path().filename().string().find(".tmp.") == std::string::npos,
              "no temporary files leaked");
    }
    std::filesystem::remove_all(root);
    std::cout << "PASS atomic failure rollback, retry, and corrupt-file preservation\n";
    return 0;
}
