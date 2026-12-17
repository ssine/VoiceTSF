#include "history/learning_store.h"
#include "history/correction_evidence.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace voice_tsf_poc {
namespace {
constexpr std::size_t kMaxInputBytes = 16384;
constexpr std::size_t kMaxEntries = 1024;
constexpr std::size_t kMaxEvidence = 64;
constexpr std::size_t kMaxFileBytes = 16 * 1024 * 1024;
constexpr std::uint32_t kThreshold = 3;

bool Decode(const std::string &text, std::u32string *out) {
    out->clear();
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char first = static_cast<unsigned char>(text[i++]);
        char32_t value = first;
        unsigned continuation = 0;
        if (first >= 0xc2 && first <= 0xdf) { value = first & 0x1f; continuation = 1; }
        else if (first >= 0xe0 && first <= 0xef) { value = first & 0x0f; continuation = 2; }
        else if (first >= 0xf0 && first <= 0xf4) { value = first & 0x07; continuation = 3; }
        else if (first >= 0x80) { return false; }
        if (i + continuation > text.size()) { return false; }
        for (unsigned j = 0; j < continuation; ++j) {
            const unsigned char next = static_cast<unsigned char>(text[i++]);
            if ((next & 0xc0) != 0x80) { return false; }
            value = (value << 6) | (next & 0x3f);
        }
        if ((continuation == 1 && value < 0x80) ||
            (continuation == 2 && value < 0x800) ||
            (continuation == 3 && value < 0x10000) || value > 0x10ffff ||
            (value >= 0xd800 && value <= 0xdfff) || value == 0) { return false; }
        out->push_back(value);
    }
    return true;
}

std::string Encode(const std::u32string &text, std::size_t begin, std::size_t end) {
    std::string out;
    for (std::size_t i = begin; i < end; ++i) {
        const char32_t value = text[i];
        if (value < 0x80) { out.push_back(static_cast<char>(value)); }
        else if (value < 0x800) {
            out.push_back(static_cast<char>(0xc0 | (value >> 6)));
            out.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        } else if (value < 0x10000) {
            out.push_back(static_cast<char>(0xe0 | (value >> 12)));
            out.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        } else {
            out.push_back(static_cast<char>(0xf0 | (value >> 18)));
            out.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        }
    }
    return out;
}

bool Latin(char32_t ch) {
    return (ch >= U'a' && ch <= U'z') || (ch >= U'A' && ch <= U'Z');
}
bool Cjk(char32_t ch) {
    return (ch >= 0x3400 && ch <= 0x4dbf) || (ch >= 0x4e00 && ch <= 0x9fff) ||
           (ch >= 0x20000 && ch <= 0x323af);
}
bool Word(char32_t ch) { return Latin(ch) || Cjk(ch); }
bool Boundary(char32_t ch) {
    return ch == U' ' || ch == U'\t' || ch == U'\n' || ch == U'\r' ||
           ch == U',' || ch == U'.' || ch == U'!' || ch == U'?' ||
           ch == U';' || ch == U':' || ch == U'"' || ch == U'\'' ||
           ch == U'(' || ch == U')' || ch == 0x3000 || ch == 0x3001 ||
           ch == 0x3002 || ch == 0xff0c || ch == 0xff01 || ch == 0xff1f ||
           ch == 0xff1a || ch == 0xff1b || ch == 0x201c || ch == 0x201d ||
           ch == 0xff08 || ch == 0xff09;
}

std::string Now() {
    const std::time_t clock = std::time(nullptr);
    std::tm value = {};
#ifdef _WIN32
    gmtime_s(&value, &clock);
#else
    gmtime_r(&clock, &value);
#endif
    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &value);
    return text;
}

bool IsActive(const LearningEntry &entry) {
    return !entry.disabled && (entry.manually_enabled ||
           (entry.automatic_hotword && entry.evidence_count >= kThreshold));
}

#ifdef _WIN32
class LearningFileLock final {
  public:
    explicit LearningFileLock(const std::filesystem::path &path) {
        std::wstring full(32768, L'\0');
        const DWORD length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()),
                                              full.data(), nullptr);
        if (length == 0 || length >= full.size()) { return; }
        full.resize(length);
        CharLowerBuffW(full.data(), static_cast<DWORD>(full.size()));
        std::uint64_t hash = 14695981039346656037ull;
        for (const wchar_t ch : full) { hash ^= static_cast<std::uint16_t>(ch); hash *= 1099511628211ull; }
        const auto name = L"Local\\VoiceTsf.LearningFile.v1." + std::to_wstring(hash);
        handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (handle_ != nullptr) {
            const auto result = WaitForSingleObject(handle_, 250);
            owned_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
        }
    }
    ~LearningFileLock() {
        if (owned_) { ReleaseMutex(handle_); }
        if (handle_ != nullptr) { CloseHandle(handle_); }
    }
    bool Owned() const { return owned_; }
  private:
    HANDLE handle_ = nullptr;
    bool owned_ = false;
};
#endif

std::string ReadLearningText(const std::filesystem::path &path, bool *missing) {
    *missing = false;
#ifdef _WIN32
    // Windows rename can still transiently return ACCESS_DENIED while the old
    // target is open, despite delete sharing. Serialize this short read with
    // the final replacement only; JSON parsing stays outside the named lock.
    LearningFileLock lock(path);
    if (!lock.Owned()) { throw std::runtime_error("Learning data is busy."); }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) { *missing = true; return {}; }
        throw std::runtime_error("Cannot open learning data.");
    }
    struct CloseOnExit { HANDLE handle; ~CloseOnExit() { CloseHandle(handle); } } closer{file};
    LARGE_INTEGER length = {};
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 0 ||
        length.QuadPart > static_cast<LONGLONG>(kMaxFileBytes)) {
        throw std::runtime_error("Invalid learning data size.");
    }
    std::string text(static_cast<std::size_t>(length.QuadPart), '\0');
    DWORD received = 0;
    const bool ok = ReadFile(file, text.data(), static_cast<DWORD>(text.size()),
                             &received, nullptr) && received == text.size();
    if (!ok) { throw std::runtime_error("Cannot read learning data."); }
    return text;
#else
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::error_code error;
        if (!std::filesystem::exists(path, error) && !error) { *missing = true; return {}; }
        throw std::runtime_error("Cannot open learning data.");
    }
    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length < 0 || length > static_cast<std::streamoff>(kMaxFileBytes)) {
        throw std::runtime_error("Invalid learning data size.");
    }
    input.seekg(0, std::ios::beg);
    std::string text(static_cast<std::size_t>(length), '\0');
    input.read(text.data(), length);
    if (!input) { throw std::runtime_error("Cannot read learning data."); }
    return text;
#endif
}

bool WriteAtomic(const std::filesystem::path &path, const std::string &text,
                 std::string *error) {
    static std::atomic<std::uint64_t> serial{0};
    std::error_code ec;
    const auto directory = path.parent_path().empty() ? std::filesystem::path(".")
                                                    : path.parent_path();
    std::filesystem::create_directories(directory, ec);
    if (ec) { *error = "Cannot create learning directory: " + ec.message(); return false; }
#ifdef _WIN32
    const auto process = GetCurrentProcessId();
#else
    const auto process = getpid();
#endif
    auto temporary = path;
    temporary += ".tmp." + std::to_string(process) + "." +
                 std::to_string(++serial);
    bool ok = false;
#ifdef _WIN32
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written,
                       nullptr) && written == text.size() && FlushFileBuffers(file);
        CloseHandle(file);
        if (ok) {
            LearningFileLock lock(path);
            if (!lock.Owned()) { SetLastError(ERROR_TIMEOUT); ok = false; }
            else ok = MoveFileExW(temporary.c_str(), path.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        }
    }
#else
    const int file = open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (file >= 0) {
        std::size_t offset = 0;
        while (offset < text.size()) {
            const auto written = write(file, text.data() + offset, text.size() - offset);
            if (written <= 0) { break; }
            offset += static_cast<std::size_t>(written);
        }
        ok = offset == text.size() && fsync(file) == 0;
        if (close(file) != 0) { ok = false; }
        if (ok) { ok = rename(temporary.c_str(), path.c_str()) == 0; }
        if (ok) {
            const int folder = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
            if (folder >= 0) { fsync(folder); close(folder); }
        }
    }
#endif
    if (!ok) {
#ifdef _WIN32
        const auto native_error = GetLastError();
#endif
        std::filesystem::remove(temporary, ec);
        *error = "Cannot atomically save learning data; previous file was preserved.";
#ifdef _WIN32
        *error += " Windows error " + std::to_string(native_error) + ".";
#endif
    }
    return ok;
}
} // namespace

bool ExtractCorrectionCandidate(const std::string &before, const std::string &after,
                                CorrectionCandidate *candidate) {
    if (candidate == nullptr || before == after || before.empty() || after.empty() ||
        before.size() > kMaxInputBytes || after.size() > kMaxInputBytes) { return false; }
    std::u32string old_text, new_text;
    if (!Decode(before, &old_text) || !Decode(after, &new_text)) { return false; }
    std::size_t prefix = 0;
    while (prefix < old_text.size() && prefix < new_text.size() &&
           old_text[prefix] == new_text[prefix]) { ++prefix; }
    std::size_t old_end = old_text.size(), new_end = new_text.size();
    while (old_end > prefix && new_end > prefix &&
           old_text[old_end - 1] == new_text[new_end - 1]) { --old_end; --new_end; }
    const std::size_t old_changed = old_end - prefix, new_changed = new_end - prefix;
    // Pure insertions/deletions are usually normal editing, not word corrections.
    if (old_changed == 0 || new_changed == 0 || old_changed > 8 || new_changed > 8) {
        // An insertion/deletion inside one ASCII word (codx -> codex) is useful.
        if (std::max(old_changed, new_changed) > 3 || prefix == 0 ||
            !Latin(old_text[prefix - 1]) || !Latin(new_text[prefix - 1]) ||
            (old_end < old_text.size() && !Latin(old_text[old_end]) && !Boundary(old_text[old_end])) ||
            (new_end < new_text.size() && !Latin(new_text[new_end]) && !Boundary(new_text[new_end]))) { return false; }
    }
    for (std::size_t i = prefix; i < old_end; ++i) { if (!Word(old_text[i])) { return false; } }
    for (std::size_t i = prefix; i < new_end; ++i) { if (!Word(new_text[i])) { return false; } }
    if (std::max(old_changed, new_changed) > 3 &&
        (old_changed * 2 > old_text.size() || new_changed * 2 > new_text.size())) {
        return false; // A substantial rewrite of the observed text.
    }

    std::size_t begin = prefix;
    auto extend_latin = [&] {
        while (begin > 0 && Latin(old_text[begin - 1]) && Latin(new_text[begin - 1])) { --begin; }
        while (old_end < old_text.size() && new_end < new_text.size() &&
               Latin(old_text[old_end]) && Latin(new_text[new_end])) { ++old_end; ++new_end; }
    };
    const bool latin_change = (old_changed == 0 ||
        std::all_of(old_text.begin() + prefix, old_text.begin() + old_end, Latin)) &&
        (new_changed == 0 ||
        std::all_of(new_text.begin() + prefix, new_text.begin() + new_end, Latin));
    if (latin_change) {
        extend_latin();
        if (old_end - begin > 32 || new_end - begin > 32 || new_end - begin < 2) { return false; }
    } else {
        // Only expand Chinese context when punctuation/whitespace (or the
        // observed range boundary) actually bounds a short, matching phrase.
        std::size_t bounded_begin = prefix, bounded_old_end = old_end,
                    bounded_new_end = new_end;
        while (bounded_begin > 0 && Cjk(old_text[bounded_begin - 1]) &&
               Cjk(new_text[bounded_begin - 1])) { --bounded_begin; }
        while (bounded_old_end < old_text.size() && bounded_new_end < new_text.size() &&
               Cjk(old_text[bounded_old_end]) && Cjk(new_text[bounded_new_end])) {
            ++bounded_old_end; ++bounded_new_end;
        }
        const bool left_bound = bounded_begin == 0 ||
            (Boundary(old_text[bounded_begin - 1]) && Boundary(new_text[bounded_begin - 1]));
        const bool right_bound = (bounded_old_end == old_text.size() || Boundary(old_text[bounded_old_end])) &&
            (bounded_new_end == new_text.size() || Boundary(new_text[bounded_new_end]));
        if (left_bound && right_bound && bounded_old_end - bounded_begin <= 8 &&
            bounded_new_end - bounded_begin <= 8) {
            begin = bounded_begin; old_end = bounded_old_end; new_end = bounded_new_end;
        }
        if (old_end - begin > 8 || new_end - begin > 8) { return false; }
    }
    candidate->before = Encode(old_text, begin, old_end);
    candidate->after = Encode(new_text, begin, new_end);
    candidate->automatic_hotword = new_end - begin >= 2;
    return !candidate->before.empty() && !candidate->after.empty();
}

LearningStore::LearningStore(std::filesystem::path path) : path_(std::move(path)) {}

bool LearningStore::FailLocked(const std::string &message, std::string *error) {
    state_.last_error = message;
    if (error != nullptr) { *error = message; }
    return false;
}

bool LearningStore::Load(std::string *error) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (error != nullptr) { error->clear(); }
    try {
        bool missing = false;
        const auto text = ReadLearningText(path_, &missing);
        if (missing) { state_ = {}; next_id_ = 1; loaded_ = true; return true; }
        const auto json = nlohmann::json::parse(text);
        if (!json.is_object() || json.at("version") != 1 ||
            !json.at("entries").is_array() || json.at("entries").size() > kMaxEntries) {
            throw std::runtime_error("Unsupported learning data format.");
        }
        LearningSnapshot next;
        next.enabled = json.value("enabled", true);
        std::uint64_t next_id = 1;
        std::set<std::uint64_t> ids;
        std::set<std::pair<std::string, std::string>> pairs;
        for (const auto &item : json.at("entries")) {
            LearningEntry entry;
            entry.id = item.at("id").get<std::uint64_t>();
            entry.before = item.at("before").get<std::string>();
            entry.after = item.at("after").get<std::string>();
            entry.disabled = item.value("disabled", false);
            entry.manually_enabled = item.value("manually_enabled", false);
            entry.automatic_hotword = item.value("automatic_hotword", false);
            entry.last_seen = item.value("last_seen", std::string());
            entry.seen_sessions = item.at("seen_sessions").get<std::vector<std::uint64_t>>();
            std::u32string decoded;
            if (entry.id == 0 || entry.id == std::numeric_limits<std::uint64_t>::max() ||
                !ids.insert(entry.id).second || !pairs.emplace(entry.before, entry.after).second ||
                entry.before.empty() || entry.after.empty() || entry.before.size() > 128 ||
                entry.after.size() > 128 || !Decode(entry.before, &decoded) ||
                !Decode(entry.after, &decoded) || entry.seen_sessions.size() > kMaxEvidence ||
                !item.at("evidence").is_array() || item.at("evidence").size() > kMaxEvidence) {
                throw std::runtime_error("Invalid learning entry.");
            }
            std::set<std::uint64_t> sessions;
            for (const auto &sample : item.at("evidence")) {
                LearningEvidence evidence;
                evidence.session_id = sample.at("session_id").get<std::uint64_t>();
                evidence.app = sample.value("app", std::string());
                evidence.time = sample.value("time", std::string());
                if (evidence.session_id == 0 || !sessions.insert(evidence.session_id).second ||
                    evidence.app.size() > 256 || evidence.time.size() > 64 ||
                    std::find(entry.seen_sessions.begin(), entry.seen_sessions.end(), evidence.session_id)
                        == entry.seen_sessions.end()) { throw std::runtime_error("Invalid learning evidence."); }
                entry.evidence.push_back(std::move(evidence));
            }
            entry.evidence_count = static_cast<std::uint32_t>(entry.evidence.size());
            next_id = std::max(next_id, entry.id + 1);
            next.entries.push_back(std::move(entry));
        }
        next_id = std::max(next_id, json.value("next_id", next_id));
        if (next_id == 0 || next_id == std::numeric_limits<std::uint64_t>::max()) {
            throw std::runtime_error("Invalid learning sequence.");
        }
        state_ = std::move(next); next_id_ = next_id; loaded_ = true; return true;
    } catch (...) {
        loaded_ = false;
        return FailLocked("Learning data is invalid; it was preserved and learning writes are disabled.", error);
    }
}

bool LearningStore::SaveLocked(const LearningSnapshot &next, std::uint64_t next_id,
                              std::string *error) {
    if (!loaded_) { return FailLocked("Load valid learning data before changing it.", error); }
    try {
        nlohmann::json root = {{"version", 1}, {"enabled", next.enabled},
                               {"activation_threshold", kThreshold}, {"next_id", next_id},
                               {"entries", nlohmann::json::array()}};
        for (const auto &entry : next.entries) {
            nlohmann::json evidence = nlohmann::json::array();
            for (const auto &sample : entry.evidence) {
                evidence.push_back({{"session_id", sample.session_id}, {"app", sample.app},
                                    {"time", sample.time}});
            }
            root["entries"].push_back({{"id", entry.id}, {"before", entry.before},
                {"after", entry.after}, {"evidence_count", entry.evidence_count},
                {"disabled", entry.disabled}, {"manually_enabled", entry.manually_enabled},
                {"automatic_hotword", entry.automatic_hotword}, {"last_seen", entry.last_seen},
                {"seen_sessions", entry.seen_sessions}, {"evidence", std::move(evidence)}});
        }
        const auto data = root.dump(2) + "\n";
        if (data.size() > kMaxFileBytes) { return FailLocked("Learning data limit reached.", error); }
        std::string reason;
        if (!WriteAtomic(path_, data, &reason)) { return FailLocked(reason, error); }
        state_ = next; state_.last_error.clear(); next_id_ = next_id;
        if (error != nullptr) { error->clear(); }
        return true;
    } catch (...) { return FailLocked("Cannot serialize learning data; previous state was preserved.", error); }
}

bool LearningStore::Observe(std::uint64_t session_id, const std::string &app,
                            const std::string &before, const std::string &after,
                            std::string *error) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (error != nullptr) { error->clear(); }
    if (!loaded_) { return FailLocked("Learning data was not loaded.", error); }
    if (!state_.enabled || session_id == 0) { return false; }
    CorrectionCandidate candidate;
    if (!ExtractCorrectionCandidate(before, after, &candidate)) { return false; }
    LearningSnapshot next = state_;
    auto found = std::find_if(next.entries.begin(), next.entries.end(), [&](const LearningEntry &entry) {
        return entry.before == candidate.before && entry.after == candidate.after;
    });
    std::uint64_t next_id = next_id_;
    if (found == next.entries.end()) {
        if (next.entries.size() >= kMaxEntries) { return FailLocked("Learning entry limit reached.", error); }
        LearningEntry entry;
        entry.id = next_id++; entry.before = candidate.before; entry.after = candidate.after;
        entry.automatic_hotword = candidate.automatic_hotword;
        next.entries.push_back(std::move(entry)); found = next.entries.end() - 1;
    }
    if (found->disabled || std::find(found->seen_sessions.begin(), found->seen_sessions.end(), session_id)
            != found->seen_sessions.end() || found->seen_sessions.size() >= kMaxEvidence) { return false; }
    std::u32string app_text;
    const std::string safe_app = app.size() <= 256 && Decode(app, &app_text) ? app : std::string();
    found->last_seen = Now();
    found->evidence.push_back({session_id, safe_app, found->last_seen});
    found->seen_sessions.push_back(session_id);
    found->evidence_count = static_cast<std::uint32_t>(found->evidence.size());
    return SaveLocked(next, next_id, error);
}

bool LearningStore::RetractMissing(std::uint64_t session_id,const std::string& latest,std::string* error) {
    if(correction_evidence::Blank(latest))return false; // Ending input does not retract earlier evidence.
    std::lock_guard<std::mutex> guard(mutex_);auto next=state_;bool changed=false;
    for(auto& entry:next.entries){
        if(correction_evidence::Contains(latest,entry.after))continue;
        const auto count=entry.evidence.size();
        entry.evidence.erase(std::remove_if(entry.evidence.begin(),entry.evidence.end(),[&](const auto& evidence){return evidence.session_id==session_id;}),entry.evidence.end());
        if(entry.evidence.size()!=count){entry.evidence_count=static_cast<std::uint32_t>(entry.evidence.size());entry.last_seen=entry.evidence.empty()?std::string():entry.evidence.back().time;changed=true;}
    }
    return changed&&SaveLocked(next,next_id_,error);
}

LearningSnapshot LearningStore::Snapshot() const {
    std::lock_guard<std::mutex> guard(mutex_);
    LearningSnapshot snapshot = state_;
    for (auto &entry : snapshot.entries) { entry.active = snapshot.enabled && IsActive(entry); }
    return snapshot;
}

std::vector<std::string> LearningStore::ActiveHotwords() const {
    const auto snapshot = Snapshot();
    std::vector<std::string> result;
    for (const auto &entry : snapshot.entries) {
        if (entry.active && std::find(result.begin(), result.end(), entry.after) == result.end()) {
            result.push_back(entry.after);
        }
    }
    return result;
}

bool LearningStore::SetEnabled(bool enabled, std::string *error) {
    std::lock_guard<std::mutex> guard(mutex_);
    auto next = state_; next.enabled = enabled;
    return SaveLocked(next, next_id_, error);
}

bool LearningStore::SetEntryEnabled(std::uint64_t id, bool enabled, std::string *error) {
    std::lock_guard<std::mutex> guard(mutex_);
    auto next = state_;
    for (auto &entry : next.entries) {
        if (entry.id != id) { continue; }
        entry.disabled = !enabled; entry.manually_enabled = enabled;
        return SaveLocked(next, next_id_, error);
    }
    return FailLocked("Learning entry no longer exists.", error);
}

bool LearningStore::DeleteEntry(std::uint64_t id, std::string *error) {
    std::lock_guard<std::mutex> guard(mutex_);
    auto next = state_;
    const auto previous = next.entries.size();
    next.entries.erase(std::remove_if(next.entries.begin(), next.entries.end(),
        [id](const LearningEntry &entry) { return entry.id == id; }), next.entries.end());
    if (previous == next.entries.size()) { return FailLocked("Learning entry no longer exists.", error); }
    return SaveLocked(next, next_id_, error);
}

bool LearningStore::UndoLastEvidence(std::uint64_t id, std::string *error) {
    std::lock_guard<std::mutex> guard(mutex_);
    auto next = state_;
    for (auto &entry : next.entries) {
        if (entry.id != id) { continue; }
        if (entry.evidence.empty()) { return FailLocked("No learning evidence remains to undo.", error); }
        entry.evidence.pop_back();
        entry.evidence_count = static_cast<std::uint32_t>(entry.evidence.size());
        entry.manually_enabled = false;
        entry.last_seen = entry.evidence.empty() ? std::string() : entry.evidence.back().time;
        return SaveLocked(next, next_id_, error);
    }
    return FailLocked("Learning entry no longer exists.", error);
}
} // namespace voice_tsf_poc
