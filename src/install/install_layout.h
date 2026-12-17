#pragma once
#include <windows.h>
#include <filesystem>
#include <map>
#include <string>
#include <cstdint>
namespace voice_tsf_poc::install {
struct RuntimePaths {
    std::filesystem::path binary, root, data, launcher;
    bool managed = false;
};
RuntimePaths PathsFor(const std::filesystem::path& binary_directory);
std::filesystem::path ModuleDirectory();
bool ValidVersion(const std::string& version);
std::string ReadBounded(const std::filesystem::path& file, std::size_t max_bytes);
void RepairHostAccess(const std::filesystem::path& root);
void GrantAppContainerRead(const std::filesystem::path& path);
void AtomicWrite(const std::filesystem::path& file, const std::string& text);
std::string CurrentVersion(const std::filesystem::path& root);
void SelectVersion(const std::filesystem::path& root, const std::string& version);
std::wstring ProcessPath(DWORD pid);
std::wstring UpgradeReadyEventName(DWORD supervisor, std::uint64_t token);
bool MarkUpgradeReady(DWORD supervisor, std::uint64_t token);
bool SamePath(const std::filesystem::path& a, const std::filesystem::path& b);
std::string Sha256(const std::filesystem::path& file);
struct Manifest {
    std::string version;
    std::uint32_t build_id = 0;
    std::map<std::string, std::string> files;
};
Manifest ValidatePackage(const std::filesystem::path& directory);
Manifest StagePackage(const std::filesystem::path& package, const std::filesystem::path& root);
struct Journal {
    std::string phase, previous, target, error;
    std::uint64_t token = 0;
    bool paused = false;
    bool Pending() const { return phase=="prepared" || phase=="stopped" || phase=="starting"; }
};
Journal ReadJournal(const std::filesystem::path& root);
void WriteJournal(const std::filesystem::path& root, const Journal& journal);
class UpdateLock {
public:
    explicit UpdateLock(const std::filesystem::path& root);
    ~UpdateLock();
    bool Locked() const { return locked_; }
    UpdateLock(const UpdateLock&) = delete;
    UpdateLock& operator=(const UpdateLock&) = delete;
private:
    HANDLE handle_ = nullptr;
    bool locked_ = false;
};
}
