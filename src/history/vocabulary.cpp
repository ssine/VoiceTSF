#include "history/vocabulary.h"

#include "text_utils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <sstream>

namespace voice_tsf_poc {
namespace {

enum class Section {
    kNone,
    kHotwords,
    kReplacements,
};

std::vector<std::string> ParseInlineList(std::string value) {
    value = Trim(std::move(value));
    if (value.size() >= 2 && value.front() == '[' && value.back() == ']') {
        value = value.substr(1, value.size() - 2);
    }
    std::vector<std::string> output;
    std::stringstream stream(value);
    std::string item;
    while (std::getline(stream, item, ',')) {
        item = Unquote(item);
        if (!item.empty()) {
            output.push_back(std::move(item));
        }
    }
    return output;
}

std::pair<std::string, std::string> ParseProperty(std::string line) {
    line = Trim(std::move(line));
    if (line.rfind("- ", 0) == 0) {
        line = Trim(line.substr(2));
    }
    const std::size_t colon = line.find(':');
    if (colon == std::string::npos) {
        return {};
    }
    return {Trim(line.substr(0, colon)), Unquote(line.substr(colon + 1))};
}

void ReplaceAll(std::string *text, const std::string &from, const std::string &to) {
    if (text == nullptr || from.empty() || from == to) {
        return;
    }
    std::size_t position = 0;
    while ((position = text->find(from, position)) != std::string::npos) {
        text->replace(position, from.size(), to);
        position += to.size();
    }
}

} // namespace

bool Vocabulary::Load(const std::filesystem::path &path, std::string *error) {
    entries_.clear();
    replacements_.clear();

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        if (error != nullptr) {
            *error = "找不到词库文件：" + WideToUtf8(path.wstring());
        }
        return false;
    }

    Section section = Section::kNone;
    VocabularyEntry current_entry;
    std::pair<std::string, std::string> current_replacement;
    const auto flush_entry = [&] {
        if (!current_entry.text.empty()) {
            entries_.push_back(std::move(current_entry));
            current_entry = {};
        }
    };
    const auto flush_replacement = [&] {
        if (!current_replacement.first.empty() && !current_replacement.second.empty()) {
            replacements_.push_back(std::move(current_replacement));
            current_replacement = {};
        }
    };

    std::string line;
    while (std::getline(input, line)) {
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) {
            line.resize(comment);
        }
        line = Trim(std::move(line));
        if (line.empty()) {
            continue;
        }
        if (line == "hotwords:") {
            flush_replacement();
            section = Section::kHotwords;
            continue;
        }
        if (line == "replacements:") {
            flush_entry();
            section = Section::kReplacements;
            continue;
        }

        const bool starts_item = line.rfind("- ", 0) == 0;
        if (section == Section::kHotwords) {
            if (starts_item) {
                flush_entry();
            }
            const auto [key, value] = ParseProperty(line);
            if (key == "text" || key == "word") {
                current_entry.text = value;
            } else if (key == "aliases") {
                current_entry.aliases = ParseInlineList(value);
            } else if (key == "weight") {
                try {
                    current_entry.weight = std::clamp(std::stoi(value), 1, 10);
                } catch (...) {
                    current_entry.weight = 6;
                }
            } else if (starts_item && key.empty()) {
                current_entry.text = Unquote(Trim(line.substr(2)));
            }
        } else if (section == Section::kReplacements) {
            if (starts_item) {
                flush_replacement();
            }
            const auto [key, value] = ParseProperty(line);
            if (key == "from") {
                current_replacement.first = value;
            } else if (key == "to") {
                current_replacement.second = value;
            }
        }
    }
    flush_entry();
    flush_replacement();

    for (const auto &entry : entries_) {
        for (const auto &alias : entry.aliases) {
            if (!alias.empty() && alias != entry.text) {
                replacements_.emplace_back(alias, entry.text);
            }
        }
    }
    std::sort(replacements_.begin(), replacements_.end(), [](const auto &left, const auto &right) {
        return left.first.size() > right.first.size();
    });
    return true;
}

std::string Vocabulary::Apply(const std::string &text) const {
    std::string output = text;
    for (const auto &[from, to] : replacements_) {
        ReplaceAll(&output, from, to);
    }
    return output;
}

void Vocabulary::AddLearnedHotwords(const std::vector<std::string> &words) {
    for (const auto &word : words) {
        if (word.empty() || word.size() > 96 || entries_.size() >= 4096) continue;
        if (std::none_of(entries_.begin(), entries_.end(), [&](const auto &e) { return e.text == word; }))
            entries_.push_back({word, {}, 7});
    }
}

std::string Vocabulary::BuildDoubaoContext(const std::vector<std::string> &recent, bool second_pass,
    const std::vector<std::string>& priority_words) const {
    // Conservative local estimate, not a claim to know the provider tokenizer.
    // Keep 600 estimated tokens below the documented 800-token second-pass cap.
    const auto cost=[](const std::string& text){std::size_t tokens=0;for(unsigned char c:text){if((c&0xc0)==0x80)continue;tokens+=c<0x80?1:2;}return tokens;};
    const auto prefix=[&](const std::string& text,std::size_t budget){std::string out;for(std::size_t i=0;i<text.size();){const auto c=static_cast<unsigned char>(text[i]);const std::size_t n=c<0x80?1:c<0xe0?2:c<0xf0?3:4;const std::size_t t=c<0x80?1:2;if(t>budget||i+n>text.size())break;out.append(text,i,n);i+=n;budget-=t;}return out;};
    nlohmann::json context=nlohmann::json::object(),hotwords=nlohmann::json::array(),history=nlohmann::json::array();
    std::vector<const VocabularyEntry*> prioritized;
    for(const auto& entry:entries_)prioritized.push_back(&entry);
    std::stable_sort(prioritized.begin(),prioritized.end(),[](auto a,auto b){return a->weight>b->weight;});
    std::vector<std::string> candidates=priority_words;
    for(const auto* entry:prioritized)candidates.push_back(entry->text);
    std::vector<std::string> seen;std::size_t used=0;
    const std::size_t hotword_budget=second_pass?16384:(recent.empty()?90:50);
    for(const auto& word:candidates){
        if(hotwords.size()>=(second_pass?128u:32u))break;
        const auto n=cost(word);if(word.empty()||word.size()>192||used+n>hotword_budget||std::find(seen.begin(),seen.end(),word)!=seen.end())continue;
        hotwords.push_back({{"word",word}});seen.push_back(word);used+=n;
    }
    std::size_t remaining=second_pass?600:(90-used);seen.clear();
    for(const auto& text:recent){
        if(history.size()>=(second_pass?20u:4u)||!remaining)break;
        if(text.empty()||std::find(seen.begin(),seen.end(),text)!=seen.end())continue;
        auto selected=prefix(text,remaining);if(selected.empty())continue;
        history.push_back({{"text",selected}});remaining-=cost(selected);seen.push_back(text);
    }
    if(!hotwords.empty())context["hotwords"]=std::move(hotwords);
    if(!history.empty()){context["context_type"]="dialog_ctx";context["context_data"]=std::move(history);}
    return context.empty()?std::string():context.dump();
}

std::size_t Vocabulary::HotwordCount() const {
    return entries_.size();
}

const std::vector<VocabularyEntry> &Vocabulary::Entries() const {
    return entries_;
}

const std::vector<std::pair<std::string, std::string>> &Vocabulary::Replacements() const {
    return replacements_;
}

} // namespace voice_tsf_poc
