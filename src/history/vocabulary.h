#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace voice_tsf_poc {

struct VocabularyEntry {
    std::string text;
    std::vector<std::string> aliases;
    int weight = 6;
};

class Vocabulary final {
  public:
    bool Load(const std::filesystem::path &path, std::string *error);
    std::string Apply(const std::string &text) const;
    void AddLearnedHotwords(const std::vector<std::string> &words);
    std::string BuildDoubaoContext(const std::vector<std::string> &recent = {}, bool second_pass = false,
                                   const std::vector<std::string> &priority_words = {}) const;
    std::size_t HotwordCount() const;
    const std::vector<VocabularyEntry> &Entries() const;
    const std::vector<std::pair<std::string, std::string>> &Replacements() const;

  private:
    std::vector<VocabularyEntry> entries_;
    std::vector<std::pair<std::string, std::string>> replacements_;
};

} // namespace voice_tsf_poc
