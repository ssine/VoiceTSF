#pragma once
// Small adapter for Windows 10+'s system SQLite. No database runs in the TSF DLL.
#include <windows.h>
#include <filesystem>
#include <string>
#include <stdexcept>

namespace voice_tsf_poc {
struct sqlite3;
struct sqlite3_stmt;
struct SqliteApi {
    HMODULE module = nullptr;
    int (*open_v2)(const char*, sqlite3**, int, const char*) = nullptr;
    int (*close)(sqlite3*) = nullptr;
    int (*exec)(sqlite3*, const char*, int(*)(void*,int,char**,char**), void*, char**) = nullptr;
    int (*prepare_v2)(sqlite3*, const char*, int, sqlite3_stmt**, const char**) = nullptr;
    int (*finalize)(sqlite3_stmt*) = nullptr;
    int (*step)(sqlite3_stmt*) = nullptr;
    int (*bind_text)(sqlite3_stmt*,int,const char*,int,void(*)(void*)) = nullptr;
    int (*bind_blob)(sqlite3_stmt*,int,const void*,int,void(*)(void*)) = nullptr;
    int (*bind_int64)(sqlite3_stmt*,int,long long) = nullptr;
    const unsigned char* (*column_text)(sqlite3_stmt*,int) = nullptr;
    const void* (*column_blob)(sqlite3_stmt*,int) = nullptr;
    int (*column_bytes)(sqlite3_stmt*,int) = nullptr;
    long long (*column_int64)(sqlite3_stmt*,int) = nullptr;
    const char* (*errmsg)(sqlite3*) = nullptr;
    long long (*last_insert_rowid)(sqlite3*) = nullptr;
    int (*changes)(sqlite3*) = nullptr;
    int (*busy_timeout)(sqlite3*,int) = nullptr;
    SqliteApi();
    static SqliteApi& Get();
};
class HistoryDb {
 public:
    explicit HistoryDb(const std::filesystem::path&, bool readonly=false);
    ~HistoryDb();
    HistoryDb(const HistoryDb&)=delete;
    void Exec(const char*);
    sqlite3* db=nullptr;
    SqliteApi& api;
};
class HistoryStatement {
 public:
    HistoryStatement(HistoryDb&,const char*);
    ~HistoryStatement();
    void Text(int,const std::string&);
    void Int(int,long long);
    void Blob(int,const std::wstring&);
    bool Row();
    std::string Text(int) const;
    long long Int(int) const;
    std::string Hex(int) const;
 private:
    void Check(int);
    HistoryDb& db_;
    sqlite3_stmt* stmt_=nullptr;
};
}
