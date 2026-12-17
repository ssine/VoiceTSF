#include "history/vocabulary.h"
#include <windows.h>
#include <nlohmann/json.hpp>
#include <cassert>
#include <fstream>
#include <iostream>
#include <set>
using namespace voice_tsf_poc;
int main() {
    wchar_t temp[MAX_PATH]{}; GetTempPathW(MAX_PATH,temp);
    auto path=std::filesystem::path(temp)/(L"VoiceTsfVocabulary-"+std::to_wstring(GetCurrentProcessId())+L".yaml");
    {
        std::ofstream file(path);
        file << "hotwords:\n  - text: \"优先词\"\n    weight: 10\n    aliases: [\"错误词\"]\n";
        for(int i=0;i<40;++i) file << "  - text: \"测试词" << i << "\"\n    weight: 2\n";
        file << "replacements:\n  - from: \"错字\"\n    to: \"正字\"\n";
    }
    Vocabulary vocabulary;std::string error;
    assert(vocabulary.Load(path,&error));
    vocabulary.AddLearnedHotwords({"飞书","飞书",""});
    assert(vocabulary.HotwordCount()==42);
    // Learning never introduces a deterministic replacement.
    assert(vocabulary.Apply("飞输 错误词 错字")=="飞输 优先词 正字");
    auto payload=nlohmann::json::parse(vocabulary.BuildDoubaoContext({"最新","较早","第三","第四","第五"}));
    assert(payload["hotwords"][0]["word"]=="优先词");
    std::set<std::string> unique;std::size_t bytes=0;
    for(const auto& entry:payload["hotwords"]){auto text=entry["word"].get<std::string>();bytes+=text.size();assert(unique.insert(text).second);}
    assert(bytes<=150&&unique.count("飞书"));
    assert(!payload.contains("correct_words"));
    assert(payload["context_type"]=="dialog_ctx"&&payload["context_data"].size()==4);
    assert(payload["context_data"][0]["text"]=="最新");
    payload=nlohmann::json::parse(vocabulary.BuildDoubaoContext({std::string(601,'a'),std::string(599,'b'),"超出"}));
    assert(payload["context_data"].size()==1 && payload["context_data"][0]["text"].get<std::string>().size()<100);
    payload=nlohmann::json::parse(vocabulary.BuildDoubaoContext({"最新","较早","第三","第四","第五"},true,{"即时纠正"}));
    assert(payload["hotwords"][0]["word"]=="即时纠正");
    assert(payload["hotwords"].size()>20 && payload["context_data"].size()==5);
    payload=nlohmann::json::parse(vocabulary.BuildDoubaoContext({std::string(1500,'a')},true));
    assert(payload["context_data"][0]["text"].get<std::string>().size()==600);
    payload=nlohmann::json::parse(vocabulary.BuildDoubaoContext());
    assert(!payload.contains("context_type")&&!payload.contains("context_data"));
    Vocabulary empty;assert(empty.BuildDoubaoContext().empty());
    std::filesystem::remove(path);
    std::cout << "PASS vocabulary: UTF-8 budgets, priority, deduplication, context order, local-only replacements\n";
}
