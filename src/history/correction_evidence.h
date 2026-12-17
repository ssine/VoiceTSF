#pragma once
#include <algorithm>
#include <string>

namespace voice_tsf_poc::correction_evidence {
inline bool Space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}
// A cleared editor ends an observation segment. It is neither confirmation
// nor a reversal of a correction made earlier in that segment.
inline bool Blank(const std::string& text) {
    return text.find_first_not_of(" \t\r\n\v\f") == std::string::npos;
}
inline bool WordByte(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
inline bool At(const std::string& text, const std::string& term, std::size_t pos) {
    return !term.empty() && text.compare(pos, term.size(), term) == 0 &&
        (!pos || !WordByte(term.front()) || !WordByte(text[pos - 1])) &&
        (pos + term.size() == text.size() || !WordByte(term.back()) ||
         !WordByte(text[pos + term.size()]));
}
// Latin letters compare case-insensitively: a user who types "codex" or
// "caddy" corrects to the same hotword as "Codex"/"Caddy". Folding only
// ASCII bytes keeps UTF-8 byte offsets identical, so spans stay valid.
inline std::string Fold(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}
inline bool ContainsFolded(const std::string& text, const std::string& term) {
    if (term.empty()) return false;
    for (auto pos = text.find(term); pos != std::string::npos; pos = text.find(term, pos + 1))
        if (At(text, term, pos)) return true;
    return false;
}
inline bool Contains(const std::string& text, const std::string& term) {
    return ContainsFolded(Fold(text), Fold(term));
}
inline std::size_t CountFolded(const std::string& text, const std::string& term) {
    std::size_t count = 0;
    if (term.empty()) return count;
    for (auto pos = text.find(term); pos != std::string::npos; pos = text.find(term, pos + 1))
        if (At(text, term, pos)) ++count;
    return count;
}
// The target must actually be edited, not merely survive an unrelated edit.
// The edit must add an occurrence (another copy elsewhere in the sentence does
// not hide a real correction) and the new occurrence must cover the changed
// span, ignoring IME separator spaces at its edges.
// Byte spans are used only for exact substring comparisons, never slicing
// UTF-16 or identifying Unicode characters.
inline bool Introduces(const std::string& raw_before, const std::string& raw_after,
                       const std::string& raw_target) {
    const auto before = Fold(raw_before), after = Fold(raw_after), target = Fold(raw_target);
    if (Blank(before) || Blank(after) || target.empty() ||
        CountFolded(after, target) <= CountFolded(before, target)) return false;
    std::size_t begin = 0, old_end = before.size(), new_end = after.size();
    while (begin < old_end && begin < new_end && before[begin] == after[begin]) ++begin;
    while (old_end > begin && new_end > begin && before[old_end - 1] == after[new_end - 1]) {
        --old_end; --new_end;
    }
    std::size_t first = begin, last = new_end;
    while (first < last && Space(after[first])) ++first;
    while (last > first && Space(after[last - 1])) --last;
    for (auto pos = after.find(target); pos != std::string::npos; pos = after.find(target, pos + 1)) {
        if (At(after, target, pos) && pos <= first && last <= pos + target.size() &&
            (old_end > begin || pos < begin)) return true;
    }
    return false;
}
// Ignore only whitespace immediately adjacent to the replaced term: an IME
// may add a separating space when committing a Latin word in Chinese text.
inline std::string Prefix(const std::string& text, std::size_t end) {
    while (end && Space(text[end - 1])) --end;
    return text.substr(0, end);
}
inline std::string Suffix(const std::string& text, std::size_t begin) {
    begin = text.find_first_not_of(" \t\r\n\v\f", begin);
    return begin == std::string::npos ? std::string() : text.substr(begin);
}
// A multi-event chain must preserve all surrounding non-whitespace text.
inline bool Replaces(const std::string& raw_before, const std::string& raw_after,
                     const std::string& raw_source, const std::string& raw_target) {
    const auto before = Fold(raw_before), after = Fold(raw_after);
    const auto source = Fold(raw_source), target = Fold(raw_target);
    if (source.empty() || source == target || Blank(before) || Blank(after)) return false;
    for (auto pos = before.find(source); pos != std::string::npos; pos = before.find(source, pos + 1)) {
        if (!At(before, source, pos)) continue;
        for (auto next = after.find(target); next != std::string::npos; next = after.find(target, next + 1)) {
            if (At(after, target, next) && Prefix(before, pos) == Prefix(after, next) &&
                Suffix(before, pos + source.size()) == Suffix(after, next + target.size())) return true;
        }
    }
    return false;
}
}
