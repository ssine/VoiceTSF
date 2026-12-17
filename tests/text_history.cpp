#include "history/text_history.h"
#include "history/history_db.h"
#include "ipc/observation_pipe.h"
#include "text_utils.h"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <atomic>
using namespace voice_tsf_poc;
namespace {
void Check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
HistoryJson Read(const std::filesystem::path& path){std::ifstream f(path);HistoryJson j;f>>j;return j;}
void Write(const std::filesystem::path& path,const HistoryJson& j){std::ofstream f(path);f<<j.dump(2);}
HistoryRecord Record(const std::string& key,const std::string& kind,HistoryJson data,const std::string& session="s1"){
    HistoryRecord r;r.key=key;r.kind=kind;r.session=session;r.data=std::move(data);return r;
}
long long EventId(const std::filesystem::path& data,const std::string& key){HistoryDb db(TextHistory::DatabasePath(data),true);HistoryStatement q(db,"SELECT id FROM events WHERE event_key=?");q.Text(1,key);Check(q.Row(),"event exists");return q.Int(0);}
template<class F>void Reject(F f,const char* why){bool failed=false;try{f();}catch(...){failed=true;}Check(failed,why);}
void Storage(const std::filesystem::path& data){
    TextHistory history(data);Check(history.Start(),"Windows SQLite opens");
    Check(history.RecordDurable(Record("start","session_started",{{"app","editor.exe"},{"audio_retained",false}})),"durable start");
    Check(history.RecordDurable(Record("commit","commit_confirmed",{{"output","使用 Codx。"}})),"durable commit");
    auto edit=Record("e1","external_text_change",{{"before","使用 Codx。"},{"after","使用 Codex。"},{"context_id","1:1"}});
    edit.has_utf16=true;edit.before_utf16=L"使用 Codx。";edit.after_utf16=L"使用 Codex。";
    Check(history.RecordDurable(edit),"durable correction");const auto count=TextHistory::State(data)["event_count"];
    Check(history.RecordDurable(edit)&&TextHistory::State(data)["event_count"]==count,"ACK replay deduplicates");
    Check(history.RecordDurable(Record("e2","external_text_change",{{"before","使用 Codex。"},{"after","使用 Codex，追加要求。"}})),"rapid insertion stored");
    Check(history.RecordDurable(Record("e3","external_text_change",{{"before","使用 Codex，追加要求。"},{"after","使用 Codex。"}})),"rapid revert stored");
    Check(history.RecordDurable(Record("late-ack","commit_confirmed",{{"output","使用 Codx。"}})),"late commit ACK stored");
    Check(TextHistory::Recent(data).at(0).text=="使用 Codex。","late commit cannot overwrite observed edit");
    const auto details=TextHistory::SessionDetails(data,"s1");Check(details.find("追加要求")!=std::string::npos,"transient edits survive stable checkpoint");
    auto exact=Record("exact","external_text_change",{{"before",""},{"after",""}},"exact");exact.has_utf16=true;exact.after_utf16={L'A',static_cast<wchar_t>(0xd800),L'Z'};
    Check(history.RecordDurable(exact),"unpaired UTF16 preserved in blob");
    const auto before=TextHistory::State(data)["event_count"].get<long long>();TextHistory::SetEnabled(data,false);
    Check(history.RecordDurable(Record("disabled","external_text_change",{{"after","must-not-store"}})),"disabled capture acknowledged");
    Check(TextHistory::State(data)["event_count"].get<long long>()==before+1,"disabled capture adds only policy event");TextHistory::SetEnabled(data,true);
    Check(history.Flush(),"writer flush");
    TextHistory::Export(data,data/L"export");const auto manifest=Read(data/L"export/manifest.json");Check(manifest["complete"]==true&&manifest["audio_retained"]==false,"consistent text-only manifest");
    std::ifstream snapshots(data/L"export/snapshots.jsonl");std::string line;bool raw=false;while(std::getline(snapshots,line)){auto j=HistoryJson::parse(line);raw|=j["utf16le_hex"]=="410000d85a00";}Check(raw,"exact UTF16 exported independently of UTF8 rendering");
    Check(!std::filesystem::exists(data/L"export/config.toml"),"credentials not exported");
    Reject([&]{TextHistory::Export(data,data/L"export");},"existing export never overwritten");
    history.Stop();
}
void Legacy(const std::filesystem::path& data){
    std::filesystem::create_directories(data);
    {std::ofstream f(data/L"corrections.jsonl");f<<HistoryJson{{"time","2026-01-01"},{"app","old.exe"},{"raw","original"},{"output","processed"}}.dump()<<'\n';}
    TextHistory first(data);Check(first.Start()&&first.Flush(),"legacy migration completes");
    Check(TextHistory::State(data)["event_count"]==1,"legacy record imported once");
    const auto row=TextHistory::Recent(data).at(0);Check(row.time=="2026-01-01"&&row.status=="legacy_unobserved","legacy time and missing-edit semantics preserved");first.Stop();
    {std::ofstream f(data/L"corrections.jsonl",std::ios::app);f<<HistoryJson{{"time","2026-01-02"},{"raw","second"},{"output","second"}}.dump()<<'\n';}
    TextHistory second(data);Check(second.Start()&&second.Flush(),"legacy incremental migration completes");Check(TextHistory::State(data)["event_count"]==2,"legacy cursor does not duplicate earlier records");second.Stop();
    {std::ofstream f(data/L"corrections.jsonl",std::ios::app);f<<HistoryJson{{"time",7},{"app",nullptr},{"output",42},{"observation_id",false},{"extra","preserve me"}}.dump()<<'\n';}
    TextHistory third(data);Check(third.Start()&&third.Flush(),"malformed legacy fields do not stop capture");
    Check(TextHistory::State(data)["event_count"]==3,"malformed legacy object preserved");
    const auto malformed=TextHistory::Recent(data).at(0);
    Check(TextHistory::SessionDetails(data,malformed.session).find("preserve me")!=std::string::npos,"all original legacy fields retained");
    Check(third.RecordDurable(Record("after-malformed","session_started",{{"app","new.exe"}})),"modern capture survives malformed legacy data");third.Stop();
}

void AgentImport(const std::filesystem::path& data){
    TextHistory seed(data);Check(seed.Start(),"agent test starts independently");
    Check(seed.RecordDurable(Record("start","session_started",{{"app","editor.exe"}})),"agent start");
    Check(seed.RecordDurable(Record("commit","commit_confirmed",{{"output","使用 Codx。"}})),"agent commit");
    Check(seed.RecordDurable(Record("e1","external_text_change",{{"before","使用 Codx。"},{"after","使用 Codex。"},{"context_id","1:1"}})),"agent correction");seed.Stop();
    const auto state=TextHistory::State(data);auto proposal=HistoryJson{{"schema_version",1},{"database_id",state["database_id"]},{"base_memory_revision",state["memory_revision"]},{"reviewed_through_event_id",state["last_event_id"]},
      {"items",HistoryJson::array({{{"id","codex"},{"kind","correction"},{"text","Codex"},{"source_form","Codx"},{"scope",{{"type","app"},{"key","editor.exe"}}},{"status","active"},{"evidence_event_ids",HistoryJson::array({EventId(data,"e1")})},{"reason","matching observed correction"}}})},{"disable_ids",HistoryJson::array()}};
    const auto path=data/L"proposal.json";Write(path,proposal);TextHistory::Import(data,path,true);Check(TextHistory::Memories(data).empty(),"validate rolls back changes");
    const auto invalid=[&](HistoryJson bad,const char* why){Write(path,bad);Reject([&]{TextHistory::Import(data,path,false);},why);Check(TextHistory::Memories(data).empty(),"invalid import is atomic");};
    auto bad=proposal;bad["database_id"]="another database";invalid(bad,"foreign database rejected");
    bad=proposal;bad["items"][0]["evidence_event_ids"]=HistoryJson::array({99999});invalid(bad,"unknown evidence rejected");
    bad=proposal;bad["items"][0]["scope"]["key"]="other.exe";invalid(bad,"cross-app active evidence rejected");
    bad=proposal;bad["items"][0]["scope"]={{"type","global"},{"key",""}};invalid(bad,"single session cannot activate global memory");
    bad=proposal;bad["items"][0]["kind"]="style";invalid(bad,"style cannot activate ASR hint");
    bad=proposal;bad["items"][0]["source_form"]="";invalid(bad,"empty correction source rejected");
    bad=proposal;bad["items"][0]["evidence_event_ids"]=HistoryJson::array({EventId(data,"commit")});invalid(bad,"program commit is not independent user evidence");
    Write(path,proposal);TextHistory::Import(data,path,false);auto memories=TextHistory::Memories(data);Check(memories.size()==1&&memories[0]["force_replace"]==false,"import produces only soft hint");
    Reject([&]{TextHistory::Import(data,path,false);},"stale import cannot overwrite new version");
    TextHistory edits(data);Check(edits.Start(),"late edit writer starts");
    Check(edits.RecordDurable(Record("after-import-revert","external_text_change",{{"before","使用 Codex。"},{"after","使用 Codx。"}})),"later negative evidence persisted");
    Check(!TextHistory::Memories(data)[0]["effective_active"].get<bool>(),"later revert suspends previously imported ASR hint");edits.Stop();

    auto disable=proposal;disable["base_memory_revision"]=TextHistory::State(data)["memory_revision"];disable["items"]=HistoryJson::array();disable["disable_ids"]=HistoryJson::array({"codex"});Write(path,disable);TextHistory::Import(data,path,false);Check(TextHistory::Memories(data)[0]["status"]=="disabled","retraction persisted");
    const auto prompt=TextHistory::AgentPrompt(data,data/L"VoiceTsfHistory.exe");Check(prompt.find(L"export --data-dir")!=std::wstring::npos&&prompt.find(L"validate --data-dir")!=std::wstring::npos&&prompt.find(L"import --data-dir")!=std::wstring::npos,"portable prompt covers complete workflow");
    Check(prompt.find(data.wstring())!=std::wstring::npos&&prompt.find(L"config.toml")!=std::wstring::npos,"prompt binds local data and credential exclusion");
    Check(prompt.find(L"user_confirmed")!=std::wstring::npos&&prompt.find(L"user_statement")!=std::wstring::npos,"prompt documents explicit user confirmation");

    // Explicit user confirmation: no edit chain or two-session rule, recorded verbatim, withdrawn only by disabling.
    auto confirmed=proposal;confirmed["base_memory_revision"]=TextHistory::State(data)["memory_revision"];confirmed["reviewed_through_event_id"]=TextHistory::State(data)["last_event_id"];
    confirmed["items"]=HistoryJson::array({{{"id","user-codex"},{"kind","term"},{"text","codex"},{"source_form",""},{"scope",{{"type","global"},{"key",""}}},{"status","active"},
        {"evidence_event_ids",HistoryJson::array({EventId(data,"commit")})},{"reason","user asked for lowercase"},{"user_confirmed",true},{"user_statement","统一成 codex"}}});
    const auto confirm_invalid=[&](HistoryJson bad,const char* why){Write(path,bad);Reject([&]{TextHistory::Import(data,path,false);},why);};
    bad=confirmed;bad["items"][0].erase("user_statement");confirm_invalid(bad,"user confirmation needs the user's statement");
    bad=confirmed;bad["items"][0]["user_statement"]="  ";confirm_invalid(bad,"blank user statement rejected");
    bad=confirmed;bad["items"][0]["kind"]="style";confirm_invalid(bad,"style cannot be confirmed into an ASR hint");
    bad=confirmed;bad["items"][0]["user_confirmed"]="yes";confirm_invalid(bad,"confirmation flag must be boolean");
    bad=confirmed;bad["items"][0].erase("user_confirmed");confirm_invalid(bad,"statement alone does not bypass evidence");
    Write(path,confirmed);TextHistory::Import(data,path,false);
    const auto find=[&](const char* id){for(const auto& m:TextHistory::Memories(data))if(m["id"]==id)return m;throw std::runtime_error("memory missing");};
    auto user=find("user-codex");
    Check(user["effective_active"].get<bool>()&&user["activation_reason"]=="user_confirmed"&&user["origin"]=="user_confirmed"&&user["user_statement"]=="统一成 codex","explicit user confirmation activates a global hint");
    {TextHistory late(data);Check(late.Start(),"confirmed writer starts");Check(late.RecordDurable(Record("after-confirm-revert","external_text_change",{{"before","使用 codex。"},{"after","使用 Codx。"}})),"later edit stored");late.Stop();}
    Check(find("user-codex")["effective_active"].get<bool>(),"later edits do not suspend a user-confirmed hint");
    auto agent_update=confirmed;agent_update["base_memory_revision"]=TextHistory::State(data)["memory_revision"];agent_update["items"][0].erase("user_confirmed");agent_update["items"][0].erase("user_statement");
    Write(path,agent_update);Reject([&]{TextHistory::Import(data,path,false);},"agent update without confirmation is re-validated");
    Check(find("user-codex")["origin"]=="user_confirmed","rejected update leaves confirmation intact");
    auto withdraw=confirmed;withdraw["base_memory_revision"]=TextHistory::State(data)["memory_revision"];withdraw["items"]=HistoryJson::array();withdraw["disable_ids"]=HistoryJson::array({"user-codex"});
    Write(path,withdraw);TextHistory::Import(data,path,false);Check(!find("user-codex")["effective_active"].get<bool>(),"disabling withdraws a user-confirmed hint");
}
void CorrectionLifecycle(const std::filesystem::path& root) {
    struct Edit {std::string before, after, kind="external_text_change";bool cited=true,composing=false;};
    unsigned number=0;
    const auto run=[&](const char* name,std::vector<Edit> edits,bool expected,
                       const std::string& kind="correction",const std::string& source="PE",const std::string& target="P1") {
        const auto data=root/std::to_string(++number);TextHistory history(data);Check(history.Start(),"lifecycle history starts");
        Check(history.RecordDurable(Record("start","session_started",{{"app","editor.exe"}})),"lifecycle session starts");
        HistoryJson refs=HistoryJson::array();unsigned index=0;
        for(const auto& edit:edits) {
            const auto key="edit"+std::to_string(++index);
            Check(history.RecordDurable(Record(key,edit.kind,{{"before",edit.before},{"after",edit.after},{"context_id","1:1"},{"composing",edit.composing}})),"lifecycle event stored");
            if(edit.cited)refs.push_back(EventId(data,key));
        }
        const auto state=TextHistory::State(data);
        const auto item=HistoryJson{{"id","hint"},{"kind",kind},{"source_form",source},{"text",target},
            {"scope",{{"type","app"},{"key","editor.exe"}}},{"status","active"},{"evidence_event_ids",refs},{"reason","isolated correction lifecycle"}};
        auto proposal=HistoryJson{{"schema_version",1},{"database_id",state["database_id"]},{"base_memory_revision",0},
            {"reviewed_through_event_id",state["last_event_id"]},{"items",HistoryJson::array({item})},{"disable_ids",HistoryJson::array()}};
        const auto path=data/L"proposal.json";Write(path,proposal);
        bool accepted=true;try{TextHistory::Import(data,path,true);}catch(...){accepted=false;}
        if(accepted!=expected)throw std::runtime_error(std::string("lifecycle: ")+name);
        if(expected) {
            TextHistory::Import(data,path,false);
            Check(TextHistory::Memories(data).at(0)["effective_active"],"import and runtime use the same correction chain");
        } else {
            proposal["items"][0]["status"]="candidate";Write(path,proposal);TextHistory::Import(data,path,false);
            TextHistory::Export(data,data/L"review");
            const auto reviewed=Read(data/L"review/memories.json");
            Check(!reviewed[0]["activation_eligible"].get<bool>()&&!reviewed[0]["activation_reason"].get<std::string>().empty(),"candidate exports explain ineligible evidence");
        }
        history.Stop();
    };
    run("direct correction survives clearing",{{"use PE here","use P1 here"},{"use P1 here",""}},true);
    run("multi-step deletion/insertion survives clearing",{{"use PE here","use P here"},{"use P here","use P1 here"},{"use P1 here",""}},true);
    run("unrelated corroborating edits are not required to contain source",{{"use PE here","use P1 here"},{"use P1 here","use P1 here "},{"use P1 here ",""}},true);
    run("clear then new message cannot withdraw old support",{{"use PE here","use P1 here"},{"use P1 here",""},{"","unrelated message"}},true);
    run("reversal before clear remains a reversal",{{"use PE here","use P1 here"},{"use P1 here","use PE here"},{"use PE here",""}},false);
    run("replacement by another spelling withdraws support",{{"use PE here","use P1 here"},{"use P1 here","use P2 here"}},false);
    run("clear before correction cannot join messages",{{"use PE here",""},{"","use P1 here"}},false);
    run("missing cited middle edit cannot form source chain",{{"use PE here","use P here"},{"use P here","use Q here","external_text_change",false},{"use Q here","use P1 here"}},false);
    run("capture gap breaks the positive chain",{{"use PE here","use P here"},{"","","capture_gap",false},{"use P here","use P1 here"}},false);
    run("program changes are not external correction links",{{"use PE here","use P here"},{"use P here","use Q here","program_text_change",false},{"use Q here","use P1 here"}},false);
    run("unchanged target in whitespace edit is not correction",{{"use P1 here","use P1 here "}},false,"term","");
    run("ordinary newly appended word is not correction",{{"use tools","use tools P1"}},false,"term","");
    run("partial ASCII word does not support target",{{"use PE here","use P10 here"}},false,"term","");
    run("term insertion inside edited word is evidence",{{"use Claud here","use Claude here"},{"use Claude here",""}},true,"term","","Claude");
    run("delete word then insert correction in same nonempty field",{{"use Codx here","use  here"},{"use  here","use Codex here"}},true,"term","","Codex");
    run("Chinese multistep composition endpoints",{{"当前组织上也是。","当前上也是。"},{"当前上也是。","当前zhuji上也是。","external_text_change",true,true},{"当前zhuji上也是。","当前主机上也是。"},{"当前主机上也是。",""}},true,"correction","组织","主机");
    run("IME separating space around corrected name",{{"给蓝星 UI配置","给 UI配置"},{"给 UI配置","给 Nova UI配置"},{"给 Nova UI配置",""}},true,"correction","蓝星 UI","Nova UI");
    run("adjacent spacing does not permit unrelated context rewrite",{{"给蓝星 UI配置","给 Nova UI删除"}},false,"correction","蓝星 UI","Nova UI");
    run("unfinished composition cannot activate",{{"use PE here","use P1 here","external_text_change",true,true}},false);
    run("clear cannot confirm unfinished composition",{{"use PE here","use P1 here","external_text_change",true,true},{"use P1 here",""}},false);
    run("observation end retains corrected text",{{"use PE here","use P1 here"},{"","","observation_ended",false}},true);
    run("Latin target matches case-insensitively",{{"use 开迪 here","use caddy here"}},true,"term","","Caddy");
    run("Latin correction matches case-insensitively",{{"use typescale here","use tailscale here"}},true,"correction","TypeScale","Tailscale");
    run("same target elsewhere does not hide a real correction",{{"暂定卡不卡吧，不过 Kafka 方案","暂定 Kafka 吧，不过 Kafka 方案"}},true,"term","","Kafka");
    run("same target elsewhere does not turn an unrelated edit into evidence",{{"暂定卡不卡吧，不过 Kafka 方案","暂定卡不卡吧，不过 Kafka 方案吗"}},false,"term","","Kafka");
    run("case-only change is not a correction",{{"use codex here","use Codex here"}},false,"term","","Codex");

    const auto data=root/L"late";TextHistory history(data);Check(history.Start(),"late history starts");
    Check(history.RecordDurable(Record("start","session_started",{{"app","editor.exe"}})),"late start");
    Check(history.RecordDurable(Record("edit","external_text_change",{{"before","use PE here"},{"after","use P1 here"}})),"late correction");
    const auto state=TextHistory::State(data);auto proposal=HistoryJson{{"schema_version",1},{"database_id",state["database_id"]},{"base_memory_revision",0},{"reviewed_through_event_id",state["last_event_id"]},
        {"items",HistoryJson::array({{{"id","hint"},{"kind","correction"},{"text","P1"},{"source_form","PE"},{"scope",{{"type","app"},{"key","editor.exe"}}},{"status","active"},{"evidence_event_ids",HistoryJson::array({EventId(data,"edit")})},{"reason","late clear"}}})},{"disable_ids",HistoryJson::array()}};
    Write(data/L"proposal.json",proposal);TextHistory::Import(data,data/L"proposal.json",false);
    Check(history.RecordDurable(Record("clear","external_text_change",{{"before","use P1 here"},{"after"," \r\n"}})),"late clear stored");
    Check(TextHistory::Memories(data)[0]["effective_active"],"already active hint survives later clear");
    Check(history.RecordDurable(Record("next","external_text_change",{{"before",""},{"after","use PE here"}})),"new message observed by stale observer");
    Check(TextHistory::Memories(data)[0]["effective_active"],"new message does not retract prior correction");
    Check(history.RecordDurable(Record("start2","session_started",{{"app","editor.exe"}},"s2")),"independent session starts");
    Check(history.RecordDurable(Record("edit2","external_text_change",{{"before","use PE here"},{"after","use P1 here"}},"s2")),"independent correction");
    proposal["base_memory_revision"]=1;proposal["reviewed_through_event_id"]=TextHistory::State(data)["last_event_id"];
    proposal["items"][0]["scope"]={{"type","global"},{"key",""}};proposal["items"][0]["evidence_event_ids"].push_back(EventId(data,"edit2"));
    Write(data/L"global.json",proposal);TextHistory::Import(data,data/L"global.json",false);
    Check(TextHistory::Memories(data)[0]["effective_active"],"global hint accepts two independent corrections despite first clear");
    Check(history.RecordDurable(Record("revert2","external_text_change",{{"before","use P1 here"},{"after","use PE here"}},"s2")),"second session reverts");
    Check(!TextHistory::Memories(data)[0]["effective_active"].get<bool>(),"global threshold recalculated when one actual correction reverses");history.Stop();
    std::cout<<"PASS correction lifecycle: neutral clear/end, reviewed edit chains, true reversals, boundaries, candidate reasons\n";
}
void Pipe(const std::filesystem::path& data){
    TextHistory history(data);Check(history.Start(),"pipe history starts");ObservationServer server;std::atomic<unsigned> deliveries{0},ended{0};
    Check(server.Start([&](const ObservationEvent& e){
        if(!e.source_seq){Check(e.kind==ObservationKind::kEnded&&e.reason==ObservationReason::kPipeLost,"disconnect records unknown final read");++ended;return true;}
        Check(e.after.size()==70000&&e.after.front()==L'中'&&e.after.back()==L'尾',"large UTF16 reassembled");
        auto r=Record("pipe-"+std::to_string(e.source_seq),"external_text_change",{{"before",WideToUtf8(e.before)},{"after",WideToUtf8(e.after)}});
        Check(history.RecordDurable(std::move(r)),"ACK follows durable write");return ++deliveries!=1; // First ACK is deliberately lost.
    }),"observation server starts");
    ObservationClient client;Check(client.Start(GetCurrentProcessId(),GetCurrentThreadId(),1234),"observation client starts");ObservationEvent e;e.session=9;e.context=3;e.after.assign(70000,L'中');e.after.back()=L'尾';client.Queue(e);
    Check(client.Flush(5000)&&deliveries>=2,"failed ACK replays until durable confirmation");
    const auto rows=TextHistory::State(data)["event_count"].get<long long>();Check(rows==1,"replayed large event stored once");
    client.Stop();server.Stop();Check(ended>=1,"abrupt observer closure ends open coverage");history.Stop();
    ObservationClient bounded;for(unsigned i=0;i<300;++i){ObservationEvent x;x.after=L"test";bounded.Queue(std::move(x));}Check(bounded.SnapshotForTest().size()==256,"host observation memory bounded");bounded.Stop();
}
}
int main(){auto data=std::filesystem::temp_directory_path()/(L"VoiceTsfHistoryTest-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    try{std::filesystem::create_directories(data);Storage(data/L"records");AgentImport(data/L"agent");Legacy(data/L"legacy");CorrectionLifecycle(data/L"lifecycle");Pipe(data/L"pipe");std::filesystem::remove_all(data);std::cout<<"PASS text history: durable snapshots, rapid edits/revert, UTF16 fidelity, late ACK projection, retention toggle, consistent export, evidence/scope/version validation, chunked replay/dedup, bounded host queue\n";return 0;}
    catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<"\n";return 1;}
}
