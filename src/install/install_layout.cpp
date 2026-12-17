#include "install/install_layout.h"
#include "build_info.h"
#include "text_utils.h"
#include <bcrypt.h>
#include <aclapi.h>
#include <sddl.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <stdexcept>
#include <cwctype>
namespace voice_tsf_poc::install {
namespace {
[[noreturn]] void Error(const std::string& text) { throw std::runtime_error(text); }
std::wstring Normalize(const std::filesystem::path& p) {
    auto text=std::filesystem::absolute(p).lexically_normal().wstring();
    std::transform(text.begin(),text.end(),text.begin(),[](wchar_t c){return static_cast<wchar_t>(std::towlower(c));});
    return text;
}
bool SafeRelative(const std::string& text) {
    if(text.empty() || text.size()>160 || text.find('\\')!=std::string::npos || text.find(':')!=std::string::npos)return false;
    auto path=std::filesystem::path(text);
    if(path.is_absolute())return false;
    for(const auto& part:path)if(!ValidVersion(part.string()))return false;
    return true;
}
void NoReparse(const std::filesystem::path& root,const std::filesystem::path& relative) {
    auto path=root;
    for(const auto& part:relative){
        path/=part;const auto attributes=GetFileAttributesW(path.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES || (attributes&FILE_ATTRIBUTE_REPARSE_POINT))Error("Missing file or reparse point in package");
    }
}
}
// Grant AppContainers read/execute on the small public loader surface only.
// Never inherit these ACEs into data (credentials and text history).
void GrantAppContainerRead(const std::filesystem::path& path) {
    const auto attrs=GetFileAttributesW(path.c_str());
    if(attrs==INVALID_FILE_ATTRIBUTES || (attrs&FILE_ATTRIBUTE_REPARSE_POINT))Error("Invalid public component path");
    PACL old_acl=nullptr, next_acl=nullptr;PSECURITY_DESCRIPTOR sd=nullptr;PSID apps=nullptr;
    if(!ConvertStringSidToSidW(L"S-1-15-2-1",&apps))Error("Cannot build application SID");
    DWORD status=GetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,&old_acl,nullptr,&sd);
    if(status==ERROR_SUCCESS){
        EXPLICIT_ACCESSW entry{};entry.grfAccessPermissions=FILE_GENERIC_READ|FILE_GENERIC_EXECUTE;
        entry.grfAccessMode=GRANT_ACCESS;entry.grfInheritance=NO_INHERITANCE;
        entry.Trustee.TrusteeForm=TRUSTEE_IS_SID;entry.Trustee.TrusteeType=TRUSTEE_IS_WELL_KNOWN_GROUP;entry.Trustee.ptstrName=static_cast<LPWSTR>(apps);
        status=SetEntriesInAclW(1,&entry,old_acl,&next_acl);
        if(status==ERROR_SUCCESS)status=SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,next_acl,nullptr);
    }
    if(next_acl)LocalFree(next_acl);
    if(sd)LocalFree(sd);
    LocalFree(apps);
    if(status!=ERROR_SUCCESS)Error("Cannot grant application read access: "+std::to_string(status));
}
void RepairHostAccess(const std::filesystem::path& root) {
    const auto version=CurrentVersion(root);
    if(version.empty())Error("Installation has no active version");
    for(const auto& path:{root,root/L"bootstrap",root/L"bootstrap"/L"VoiceTsf.dll",root/L"current.version",root/L"versions",root/L"versions"/version,root/L"versions"/version/L"VoiceTsfCore.dll"})GrantAppContainerRead(path);
    for(const auto& path:{root/L"bootstrap"/L"VoiceTsf32.dll",root/L"versions"/version/L"VoiceTsfCore32.dll"})
        if(std::filesystem::exists(path))GrantAppContainerRead(path);
}
std::filesystem::path ModuleDirectory(){
    std::wstring value(32768,0);auto n=GetModuleFileNameW(nullptr,value.data(),static_cast<DWORD>(value.size()));
    if(!n || n>=value.size())Error("Cannot locate executable");
    value.resize(n);return std::filesystem::path(value).parent_path();
}
RuntimePaths PathsFor(const std::filesystem::path& binary_directory){
    RuntimePaths p;p.binary=std::filesystem::absolute(binary_directory);p.data=p.binary;p.launcher=p.binary/L"VoiceTsfWatchdog.exe";
    if(p.binary.parent_path().filename()==L"versions")p.root=p.binary.parent_path().parent_path();
    else if(p.binary.filename()==L"bootstrap")p.root=p.binary.parent_path();
    if(!p.root.empty() && std::filesystem::exists(p.root/L"layout.version")){
        if(ReadBounded(p.root/L"layout.version",8)!="1\n")Error("Unsupported managed layout");
        p.managed=true;p.data=p.root/L"data";p.launcher=p.root/L"bootstrap"/L"VoiceTsfLauncher.exe";
    }
    if(!p.managed)p.root.clear();
    return p;
}
bool ValidVersion(const std::string& version){
    if(version.empty()||version.size()>64||version=="."||version==".."||version.back()=='.')return false;
    auto stem=version.substr(0,version.find('.'));
    std::transform(stem.begin(),stem.end(),stem.begin(),[](unsigned char c){return static_cast<char>(std::toupper(c));});
    if(stem=="CON"||stem=="PRN"||stem=="AUX"||stem=="NUL"||
       (stem.size()==4&&(stem.substr(0,3)=="COM"||stem.substr(0,3)=="LPT")&&stem[3]>='1'&&stem[3]<='9'))return false;
    return std::all_of(version.begin(),version.end(),[](unsigned char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-';});
}
std::string ReadBounded(const std::filesystem::path& file,std::size_t max_bytes){
    HANDLE h=CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)Error("Cannot read "+WideToUtf8(file.filename().wstring()));
    LARGE_INTEGER size{};if(!GetFileSizeEx(h,&size)||size.QuadPart<0||static_cast<unsigned long long>(size.QuadPart)>max_bytes){CloseHandle(h);Error("File exceeds read limit");}
    std::string data(static_cast<std::size_t>(size.QuadPart),0);DWORD n=0;bool ok=ReadFile(h,data.data(),static_cast<DWORD>(data.size()),&n,nullptr)&&n==data.size();CloseHandle(h);
    if(!ok)Error("Incomplete file read");
    return data;
}
void AtomicWrite(const std::filesystem::path& file,const std::string& text){
    static std::atomic<unsigned> serial{0};
    auto temporary=file;temporary+=L".tmp-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(++serial);
    HANDLE h=CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)Error("Cannot create atomic update file");
    DWORD n=0;bool ok=WriteFile(h,text.data(),static_cast<DWORD>(text.size()),&n,nullptr)&&n==text.size()&&FlushFileBuffers(h);CloseHandle(h);
    // The replacement inode must be readable before publishing the pointer.
    // Other atomic files (journals, settings) remain private.
    if(ok && file.filename()==L"current.version") {
        try{GrantAppContainerRead(temporary);}catch(...){DeleteFileW(temporary.c_str());throw;}
    }
    if(ok)ok=MoveFileExW(temporary.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE;
    if(!ok){DeleteFileW(temporary.c_str());Error("Cannot commit atomic update file");}
}
std::string CurrentVersion(const std::filesystem::path& root){
    if(!std::filesystem::exists(root/L"current.version"))return {};
    auto text=ReadBounded(root/L"current.version",66);
    if(!text.empty()&&text.back()=='\n'){text.pop_back();if(!text.empty()&&text.back()=='\r')text.pop_back();}
    if(!ValidVersion(text))Error("Invalid current version pointer");
    return text;
}
void SelectVersion(const std::filesystem::path& root,const std::string& version){
    if(!ValidVersion(version))Error("Invalid version identifier");
    AtomicWrite(root/L"current.version",version+"\n");
}
std::wstring UpgradeReadyEventName(DWORD supervisor,std::uint64_t token) {
    return L"Local\\VoiceTsf.UpgradeReady."+std::to_wstring(supervisor)+L"."+std::to_wstring(token);
}
bool MarkUpgradeReady(DWORD supervisor,std::uint64_t token) {
    HANDLE event=OpenEventW(EVENT_MODIFY_STATE,FALSE,UpgradeReadyEventName(supervisor,token).c_str());
    if(!event)return false;
    const bool ok=SetEvent(event)!=FALSE;CloseHandle(event);return ok;
}
std::wstring ProcessPath(DWORD pid){
    HANDLE h=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);if(!h)return {};
    std::wstring path(32768,0);DWORD size=static_cast<DWORD>(path.size());bool ok=QueryFullProcessImageNameW(h,0,path.data(),&size)!=FALSE;CloseHandle(h);
    if(!ok)return {};
    path.resize(size);return path;
}
bool SamePath(const std::filesystem::path& a,const std::filesystem::path& b){return !a.empty()&&!b.empty()&&Normalize(a)==Normalize(b);}
std::string Sha256(const std::filesystem::path& file){
    BCRYPT_ALG_HANDLE alg=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;HANDLE input=INVALID_HANDLE_VALUE;std::string output;
    try{
        if(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)Error("SHA256 provider unavailable");
        if(BCryptCreateHash(alg,&hash,nullptr,0,nullptr,0,0)<0)Error("SHA256 create failed");
        input=CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(input==INVALID_HANDLE_VALUE)Error("Cannot open package file for verification");
        LARGE_INTEGER size{};if(!GetFileSizeEx(input,&size)||size.QuadPart<0||size.QuadPart>512ll*1024*1024)Error("Package file exceeds size limit");
        std::array<unsigned char,65536> bytes{};DWORD count=0;
        for(;;){if(!ReadFile(input,bytes.data(),static_cast<DWORD>(bytes.size()),&count,nullptr))Error("Package file read failed");if(!count)break;if(BCryptHashData(hash,bytes.data(),count,0)<0)Error("Package hash failed");}
        std::array<unsigned char,32> digest{};if(BCryptFinishHash(hash,digest.data(),32,0)<0)Error("Package hash finish failed");
        static const char digits[]="0123456789abcdef";for(auto b:digest){output+=digits[b>>4];output+=digits[b&15];}
    }catch(...){if(input!=INVALID_HANDLE_VALUE)CloseHandle(input);if(hash)BCryptDestroyHash(hash);if(alg)BCryptCloseAlgorithmProvider(alg,0);throw;}
    CloseHandle(input);BCryptDestroyHash(hash);BCryptCloseAlgorithmProvider(alg,0);return output;
}
Manifest ValidatePackage(const std::filesystem::path& directory){
    const auto meta=nlohmann::json::parse(ReadBounded(directory/L"release.json",65536));
    if(meta.value("schema",0)!=1||meta.value("loader_abi",0)!=kLoaderAbi||meta.value("wire_version",0)!=2)Error("Package requires an incompatible loader or protocol");
    Manifest m;m.version=meta.at("version").get<std::string>();m.build_id=meta.at("build_id").get<std::uint32_t>();
    if(!ValidVersion(m.version)||!m.build_id||!meta.at("files").is_object()||meta.at("files").size()>24)Error("Invalid release manifest");
    for(auto it=meta.at("files").begin();it!=meta.at("files").end();++it){
        const auto hash=it.value().get<std::string>();if(!SafeRelative(it.key())||hash.size()!=64||!std::all_of(hash.begin(),hash.end(),[](char c){return(c>='0'&&c<='9')||(c>='a'&&c<='f');}))Error("Invalid package path or hash");
        NoReparse(directory,std::filesystem::path(it.key()));if(Sha256(directory/std::filesystem::path(it.key()))!=hash)Error("Package hash mismatch: "+it.key());m.files[it.key()]=hash;
    }
    for(const auto* name:{"VoiceTsf.exe","VoiceTsfCore.dll","VoiceTsfSettings.exe","VoiceTsfPocCtl.exe","VoiceTsfWatchdog.exe","VoiceTsfUpdate.exe","bootstrap/VoiceTsf.dll","bootstrap/VoiceTsfLauncher.exe"})
        if(!m.files.count(name))Error(std::string("Missing package component: ")+name);
    if(m.files.count("VoiceTsfCore32.dll")!=m.files.count("bootstrap/VoiceTsf32.dll"))
        Error("32-bit host package requires both loader and core");
    return m;
}
Manifest StagePackage(const std::filesystem::path& package,const std::filesystem::path& root){
    auto m=ValidatePackage(package);std::filesystem::create_directories(root/L"versions");auto destination=root/L"versions"/m.version;
    if(std::filesystem::exists(destination)){
        const auto existing=ValidatePackage(destination);
        if(existing.version!=m.version||existing.files!=m.files||existing.build_id!=m.build_id)Error("Version already exists with different contents");
        GrantAppContainerRead(root);GrantAppContainerRead(root/L"versions");
        GrantAppContainerRead(destination);GrantAppContainerRead(destination/L"VoiceTsfCore.dll");
        if(m.files.count("VoiceTsfCore32.dll"))GrantAppContainerRead(destination/L"VoiceTsfCore32.dll");
        return m;
    }
    auto temporary=root/L"versions"/(L".staging-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    try{
        std::filesystem::create_directory(temporary);
        for(const auto& pair:m.files){auto target=temporary/std::filesystem::path(pair.first);std::filesystem::create_directories(target.parent_path());std::filesystem::copy_file(package/std::filesystem::path(pair.first),target);}
        std::filesystem::copy_file(package/L"release.json",temporary/L"release.json");ValidatePackage(temporary);
        GrantAppContainerRead(root);GrantAppContainerRead(root/L"versions");
        GrantAppContainerRead(temporary);GrantAppContainerRead(temporary/L"VoiceTsfCore.dll");
        if(m.files.count("VoiceTsfCore32.dll"))GrantAppContainerRead(temporary/L"VoiceTsfCore32.dll");
        if(!MoveFileExW(temporary.c_str(),destination.c_str(),MOVEFILE_WRITE_THROUGH))Error("Cannot publish version directory");
    }catch(...){std::error_code ignored;std::filesystem::remove_all(temporary,ignored);throw;}
    return m;
}
Journal ReadJournal(const std::filesystem::path& root){
    if(!std::filesystem::exists(root/L"update-state.json"))return {};
    auto data=nlohmann::json::parse(ReadBounded(root/L"update-state.json",16384));
    if(data.value("schema",0)!=1)Error("Unknown update journal schema");
    Journal j;
    j.phase=data.at("phase").get<std::string>();j.previous=data.value("previous","");j.target=data.value("target","");j.error=data.value("error","");j.token=data.value("token",std::uint64_t{0});j.paused=data.value("paused",false);
    if((!j.previous.empty()&&!ValidVersion(j.previous))||(!j.target.empty()&&!ValidVersion(j.target)))Error("Invalid journal version");
    if(j.phase!="prepared"&&j.phase!="stopped"&&j.phase!="starting"&&j.phase!="healthy"&&j.phase!="rolled_back"&&j.phase!="failed")Error("Invalid update state");
    return j;
}
void WriteJournal(const std::filesystem::path& root,const Journal& j){
    nlohmann::json data={{"schema",1},{"phase",j.phase},{"previous",j.previous},{"target",j.target},{"error",j.error},{"token",j.token},{"paused",j.paused}};
    AtomicWrite(root/L"update-state.json",data.dump(2)+"\n");
}
UpdateLock::UpdateLock(const std::filesystem::path& root){
    std::uint64_t hash=14695981039346656037ull;for(wchar_t c:Normalize(root)){hash^=static_cast<unsigned>(c);hash*=1099511628211ull;}
    auto name=L"Local\\VoiceTsf.Update."+std::to_wstring(hash);handle_=CreateMutexW(nullptr,FALSE,name.c_str());
    if(handle_){const auto result=WaitForSingleObject(handle_,0);locked_=result==WAIT_OBJECT_0||result==WAIT_ABANDONED;}
}
UpdateLock::~UpdateLock(){if(locked_)ReleaseMutex(handle_);if(handle_)CloseHandle(handle_);}
}
