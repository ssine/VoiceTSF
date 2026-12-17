#include "history/history_db.h"
#include "text_utils.h"
#include <cstring>
namespace voice_tsf_poc {
SqliteApi::SqliteApi() {
    module=LoadLibraryExW(L"winsqlite3.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!module) throw std::runtime_error("Windows SQLite is unavailable");
#define LOAD_SQLITE(name) {const auto address=GetProcAddress(module,"sqlite3_" #name);static_assert(sizeof(address)==sizeof(name));std::memcpy(&name,&address,sizeof(name));if(!name)throw std::runtime_error("Windows SQLite entry unavailable: " #name);}
    LOAD_SQLITE(open_v2); LOAD_SQLITE(close); LOAD_SQLITE(exec); LOAD_SQLITE(prepare_v2);
    LOAD_SQLITE(finalize); LOAD_SQLITE(step); LOAD_SQLITE(bind_text); LOAD_SQLITE(bind_blob);
    LOAD_SQLITE(bind_int64); LOAD_SQLITE(column_text); LOAD_SQLITE(column_blob);
    LOAD_SQLITE(column_bytes); LOAD_SQLITE(column_int64); LOAD_SQLITE(errmsg);
    LOAD_SQLITE(last_insert_rowid); LOAD_SQLITE(changes); LOAD_SQLITE(busy_timeout);
#undef LOAD_SQLITE
}
SqliteApi& SqliteApi::Get(){static SqliteApi api;return api;}
HistoryDb::HistoryDb(const std::filesystem::path& path,bool readonly):api(SqliteApi::Get()){
    const auto name=WideToUtf8(path.wstring());
    if(api.open_v2(name.c_str(),&db,(readonly?1:6)|0x10000,nullptr)!=0){
        const std::string error=db?api.errmsg(db):"open failed";
        if(db)api.close(db);
        db=nullptr;throw std::runtime_error("Text history: "+error);
    }
    api.busy_timeout(db,2000);
}
HistoryDb::~HistoryDb(){if(db)api.close(db);}
void HistoryDb::Exec(const char* sql){if(api.exec(db,sql,nullptr,nullptr,nullptr)!=0)throw std::runtime_error(api.errmsg(db));}
HistoryStatement::HistoryStatement(HistoryDb& db,const char* sql):db_(db){Check(db.api.prepare_v2(db.db,sql,-1,&stmt_,nullptr));}
HistoryStatement::~HistoryStatement(){if(stmt_)db_.api.finalize(stmt_);}
void HistoryStatement::Check(int code){if(code!=0)throw std::runtime_error(db_.api.errmsg(db_.db));}
void HistoryStatement::Text(int index,const std::string& value){Check(db_.api.bind_text(stmt_,index,value.data(),static_cast<int>(value.size()),reinterpret_cast<void(*)(void*)>(-1)));}
void HistoryStatement::Int(int index,long long value){Check(db_.api.bind_int64(stmt_,index,value));}
void HistoryStatement::Blob(int index,const std::wstring& value){Check(db_.api.bind_blob(stmt_,index,value.data(),static_cast<int>(value.size()*2),reinterpret_cast<void(*)(void*)>(-1)));}
bool HistoryStatement::Row(){const auto r=db_.api.step(stmt_);if(r==100)return true;if(r==101)return false;throw std::runtime_error(db_.api.errmsg(db_.db));}
std::string HistoryStatement::Text(int col) const {const auto p=db_.api.column_text(stmt_,col);const auto size=db_.api.column_bytes(stmt_,col);return p?std::string(reinterpret_cast<const char*>(p),size):std::string();}
long long HistoryStatement::Int(int col) const{return db_.api.column_int64(stmt_,col);}
std::string HistoryStatement::Hex(int col) const {const auto* p=static_cast<const unsigned char*>(db_.api.column_blob(stmt_,col));const int n=db_.api.column_bytes(stmt_,col);std::string out;out.reserve(n*2);const char* h="0123456789abcdef";for(int i=0;i<n;++i){out+=h[p[i]>>4];out+=h[p[i]&15];}return out;}
}
