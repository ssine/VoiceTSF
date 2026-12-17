#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace voice_tsf_poc {

struct CorrectionCandidate {
    std::string before;
    std::string after;
    // Chinese single-character diffs are retained as evidence, but are not
    // automatically promoted without a reliable word boundary.
    bool automatic_hotword = false;
};

bool ExtractCorrectionCandidate(const std::string &before,
                                const std::string &after,
                                CorrectionCandidate *candidate);

struct LearningEvidence {
    std::uint64_t session_id = 0;
    std::string app;
    std::string time;
};

struct LearningEntry {
    std::uint64_t id = 0;
    std::string before;
    std::string after;
    std::uint32_t evidence_count = 0;
    bool disabled = false;
    bool manually_enabled = false;
    bool automatic_hotword = false;
    bool active = false; // Derived in Snapshot(); never trusted from disk.
    std::string last_seen;
    std::vector<LearningEvidence> evidence;
    // Includes undone evidence so a repeated event cannot undo the user's undo.
    std::vector<std::uint64_t> seen_sessions;
};

struct LearningSnapshot {
    bool enabled = true;
    std::uint32_t activation_threshold = 3;
    std::vector<LearningEntry> entries;
    std::string last_error;
};

// The core worker is the sole writer. Settings may use a separate, read-only
// instance with Load/Snapshot; atomic replacement prevents partial reads.
class LearningStore final {
  public:
    explicit LearningStore(std::filesystem::path path);
    bool Load(std::string *error = nullptr);
    bool Observe(std::uint64_t session_id, const std::string &app,
                 const std::string &before, const std::string &after,
                 std::string *error = nullptr);
    bool RetractMissing(std::uint64_t session_id,const std::string& latest,std::string* error=nullptr);
    LearningSnapshot Snapshot() const;
    std::vector<std::string> ActiveHotwords() const;
    bool SetEnabled(bool enabled, std::string *error = nullptr);
    bool SetEntryEnabled(std::uint64_t id, bool enabled,
                         std::string *error = nullptr);
    bool DeleteEntry(std::uint64_t id, std::string *error = nullptr);
    bool UndoLastEvidence(std::uint64_t id, std::string *error = nullptr);

  private:
    bool SaveLocked(const LearningSnapshot &next, std::uint64_t next_id,
                    std::string *error);
    bool FailLocked(const std::string &message, std::string *error);
    std::filesystem::path path_;
    mutable std::mutex mutex_;
    LearningSnapshot state_;
    std::uint64_t next_id_ = 1;
    bool loaded_ = false;
};

} // namespace voice_tsf_poc
