// Real Windows install/update/rollback orchestration with fake coordinator
// binaries and the real watchdog under its isolated test mutex.
#include "install/upgrade_engine.h"
#include "build_info.h"
#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>

#ifndef VOICE_TSF_CORE_CONTROL_TEST
#error Compile every linked control source with the isolated test window class.
#endif

namespace {
using namespace voice_tsf_poc;
using namespace voice_tsf_poc::install;
using Path = std::filesystem::path;
using Json = nlohmann::json;
constexpr UINT kFixtureControl = WM_APP + 0x711;

void Check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
std::string Reject(const std::function<void()> &call, const char *message) {
    bool failed = false;
    std::string error;
    try { call(); } catch (const std::exception &exception) { failed = true; error = exception.what(); }
    Check(failed, message);
    return error;
}
struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value) CloseHandle(value); }
};

struct Environment {
    Path scratch, root, packages;
    CoreControlClient client;
    explicit Environment() {
        Check(FindWindowW(kCoreControlWindowClass, nullptr) == nullptr, "another isolated control test is running");
        std::array<wchar_t, MAX_PATH> temporary{}, unique{};
        Check(GetTempPathW(static_cast<DWORD>(temporary.size()), temporary.data()) != 0, "temporary base");
        Check(GetTempFileNameW(temporary.data(), L"vtu", 0, unique.data()) != 0, "unique update test root");
        Check(DeleteFileW(unique.data()) != FALSE, "root reservation");
        scratch = unique.data(); root = scratch / L"install"; packages = scratch / L"packages";
        std::filesystem::create_directories(root / L"data");
        std::filesystem::create_directories(root / L"bootstrap");
        std::filesystem::create_directories(packages);
        AtomicWrite(root / L"layout.version", "1\n");
        Check(client.Initialize(GetModuleHandleW(nullptr)), "initialize isolated control client");
    }
    ~Environment() {
        try {
            Stop();
            std::filesystem::remove_all(scratch);
        } catch (...) {
            std::fprintf(stderr, "cleanup incomplete; retained isolated test root: %ls\n", scratch.c_str());
        }
    }
    CoreControlStatus Wait(const std::string &version, DWORD timeout = 6000) {
        const auto until = GetTickCount64() + timeout;
        do {
            auto status = client.Query();
            if (status.online && SamePath(ProcessPath(status.runtime.process_id),
                                         root / L"versions" / version / L"VoiceTsf.exe")) return status;
            Sleep(30);
        } while (GetTickCount64() < until);
        throw std::runtime_error("expected fixture service did not appear");
    }
    void Busy(bool value) {
        HWND window = FindWindowW(kCoreControlWindowClass, nullptr);
        Check(window != nullptr && SendMessageW(window, kFixtureControl, 1, value) != 0, "set synthetic dictation state");
    }
    void CrashAndRecover(const std::string &version) {
        const auto before = client.Query();
        Check(before.online && !before.session_open, "crash only idle synthetic fixture");
        HWND window = FindWindowW(kCoreControlWindowClass, nullptr);
        Check(window && SendMessageW(window, kFixtureControl, 2, 0), "synthetic abnormal exit");
        const auto until = GetTickCount64() + 8000;
        do {
            const auto after = client.Query();
            if (after.online && after.runtime.process_id != before.runtime.process_id &&
                SamePath(ProcessPath(after.runtime.process_id), root / L"versions" / version / L"VoiceTsf.exe")) {
                Check(after.initialized && !after.upgrading && after.supervisor_pid == before.supervisor_pid,
                      "same watchdog restarts upgraded core without stale hold token");
                return;
            }
            Sleep(40);
        } while (GetTickCount64() < until);
        throw std::runtime_error("upgraded watchdog did not recover an abnormal core exit");
    }
    void Stop(bool upgrade = false, std::uint64_t token = 0) {
        const auto status = client.Query();
        if (!status.online) return;
        const auto core_path = Path(ProcessPath(status.runtime.process_id));
        Check(SamePath(core_path.parent_path().parent_path(), root / L"versions"), "cleanup only owns temporary fixture core");
        Handle core, supervisor;
        core.value = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, status.runtime.process_id);
        Check(core.value != nullptr, "open fixture core process");
        if (status.supervisor_pid) {
            Check(SamePath(ProcessPath(status.supervisor_pid), core_path.parent_path() / L"VoiceTsfWatchdog.exe"), "fixture supervisor identity");
            supervisor.value = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, status.supervisor_pid);
            Check(supervisor.value != nullptr, "open fixture watchdog process");
        }
        if (upgrade) Check(client.Execute(CoreControlCommand::kPrepareUpgrade, false, token), "prepare fixture exit");
        Check(client.Execute(upgrade ? CoreControlCommand::kExitForUpgrade : CoreControlCommand::kExit, false, token), "polite fixture shutdown");
        Check(WaitForSingleObject(core.value, 10000) == WAIT_OBJECT_0, "fixture core shutdown");
        if (supervisor.value) Check(WaitForSingleObject(supervisor.value, 5000) == WAIT_OBJECT_0, "watchdog intentional shutdown");
        DWORD exit_code = 0;
        Check(GetExitCodeProcess(core.value, &exit_code) != FALSE && exit_code == (upgrade ? kUpgradeExitCode : 0), "intentional coordinator exit code");
        Check(FindWindowW(kCoreControlWindowClass, nullptr) == nullptr, "intentional exit does not resurrect service");
    }
};

const std::array<const char *, 8> kComponents = {
    "VoiceTsf.exe", "VoiceTsfCore.dll", "VoiceTsfSettings.exe", "VoiceTsfPocCtl.exe",
    "VoiceTsfWatchdog.exe", "VoiceTsfUpdate.exe", "bootstrap/VoiceTsf.dll", "bootstrap/VoiceTsfLauncher.exe"
};

Path Package(const Path &packages, const std::string &folder, const std::string &version,
             unsigned build, const Path &fixture, const Path &watchdog,
             bool initialized = true, bool silent = false, const std::string &stub = "synthetic component\n") {
    const auto directory = packages / folder;
    std::filesystem::create_directories(directory / L"bootstrap");
    for (const auto *file : kComponents) {
        const auto path = directory / file;
        if (std::string(file) == "VoiceTsf.exe") std::filesystem::copy_file(fixture, path);
        else if (std::string(file) == "VoiceTsfWatchdog.exe") std::filesystem::copy_file(watchdog, path);
        else AtomicWrite(path, stub);
    }
    AtomicWrite(directory / L"fixture.json", Json{{"build_id", build}, {"initialized", initialized}, {"silent_startup", silent}}.dump());
    Json files = Json::object();
    for (const auto *file : kComponents) files[file] = Sha256(directory / file);
    files["fixture.json"] = Sha256(directory / L"fixture.json");
    AtomicWrite(directory / L"release.json", Json{{"schema", 1}, {"loader_abi", kLoaderAbi},
        {"wire_version", 2}, {"version", version}, {"build_id", build}, {"files", files}}.dump(2) + "\n");
    return directory;
}

std::map<std::wstring, std::string> Data(const Path &root) {
    std::map<std::wstring, std::string> snapshot;
    for (const auto &entry : std::filesystem::recursive_directory_iterator(root / L"data")) {
        // Crash simulation legitimately appends the supervisor diagnostic log;
        // configuration, dictionaries, history and every other data file remain exact.
        if (entry.path().filename() == L"recovery.log") continue;
        if (entry.is_regular_file()) snapshot[entry.path().lexically_relative(root / L"data").wstring()] = Sha256(entry.path());
    }
    return snapshot;
}

void StartHeld(const Path &root, const std::string &version, std::uint64_t token) {
    const auto binary = root / L"versions" / version;
    const auto executable = binary / L"VoiceTsfWatchdog.exe";
    std::wstring command = L"\"" + executable.wstring() + L"\" --background --upgrade-token " + std::to_wstring(token);
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); PROCESS_INFORMATION process{};
    Check(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                         nullptr, binary.c_str(), &startup, &process) != FALSE, "start held fixture through real watchdog");
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
}

void Run(const Path &fixture, const Path &watchdog) {
    Environment env;
    const auto a = Package(env.packages, "a", "a", 101, fixture, watchdog);
    const auto b = Package(env.packages, "b", "b", 202, fixture, watchdog);
    const auto unhealthy = Package(env.packages, "unhealthy", "unhealthy", 303, fixture, watchdog, false);
    const auto silent = Package(env.packages, "silent", "silent", 404, fixture, watchdog, true, true);
    const auto changed_a = Package(env.packages, "changed-a", "a", 101, fixture, watchdog, true, false, "different immutable bytes\n");
    const auto bad_hash = Package(env.packages, "bad-hash", "bad-hash", 505, fixture, watchdog);
    AtomicWrite(bad_hash / L"VoiceTsfCore.dll", "hash does not match\n");
    Reject([&] { StagePackage(bad_hash, env.root); }, "mismatching hash must fail before staging");
    Check(!std::filesystem::exists(env.root / L"versions" / L"bad-hash"), "bad hash not published");
    const auto traversal = Package(env.packages, "traversal", "traversal", 606, fixture, watchdog);
    auto manifest = Json::parse(ReadBounded(traversal / L"release.json", 65536));
    manifest["files"]["../escape"] = std::string(64, '0');
    AtomicWrite(traversal / L"release.json", manifest.dump());
    Reject([&] { ValidatePackage(traversal); }, "parent traversal rejected");
    const auto partial_x86 = Package(env.packages, "x86-pair", "x86-pair", 707, fixture, watchdog);
    auto x86_meta = Json::parse(ReadBounded(partial_x86 / L"release.json", 65536));
    AtomicWrite(partial_x86 / L"VoiceTsfCore32.dll", "synthetic x86 core\n");
    x86_meta["files"]["VoiceTsfCore32.dll"] = Sha256(partial_x86 / L"VoiceTsfCore32.dll");
    AtomicWrite(partial_x86 / L"release.json", x86_meta.dump());
    Reject([&] { ValidatePackage(partial_x86); }, "x86 core without its loader rejected");
    AtomicWrite(partial_x86 / L"bootstrap" / L"VoiceTsf32.dll", "synthetic x86 loader\n");
    x86_meta["files"]["bootstrap/VoiceTsf32.dll"] = Sha256(partial_x86 / L"bootstrap" / L"VoiceTsf32.dll");
    AtomicWrite(partial_x86 / L"release.json", x86_meta.dump());
    Check(ValidatePackage(partial_x86).files.count("VoiceTsfCore32.dll") == 1, "complete x86 pair accepted");
    StagePackage(partial_x86, env.root);
    Check(std::filesystem::exists(env.root / L"versions" / L"x86-pair" / L"VoiceTsfCore32.dll"), "x86 payload staged with x64 release");
    for (const auto &invalid : {"", ".", "..", "a.", "...", "CON", "aux.txt", "LPT9", "COM1.bin", "a/b", "a\\b"}) {
        Check(!ValidVersion(invalid), "Windows alias and traversal identifiers rejected");
    }
    Check(ValidVersion("2026.10.18-a_1") && ValidVersion(std::string(64, 'v')) && !ValidVersion(std::string(65, 'v')),
          "version alphabet and bounds");
    Check(StagePackage(a, env.root).version == "a", "stage initial version");
    Check(StagePackage(a, env.root).version == "a", "identical version staging is idempotent");
    Reject([&] { StagePackage(changed_a, env.root); }, "same-version different content rejected");
    const auto installed_manifest = env.root / L"versions" / L"a" / L"release.json";
    const auto original_manifest = ReadBounded(installed_manifest, 65536);
    auto misplaced = Json::parse(original_manifest); misplaced["version"] = "wrong-location";
    AtomicWrite(installed_manifest, misplaced.dump());
    Reject([&] { StagePackage(a, env.root); }, "installed directory and manifest version must agree");
    AtomicWrite(installed_manifest, original_manifest);
    // Model the stable bootstrap installed by prepare-managed.ps1.
    std::filesystem::copy_file(a / L"bootstrap" / L"VoiceTsf.dll", env.root / L"bootstrap" / L"VoiceTsf.dll");
    SelectVersion(env.root, "a");
    AtomicWrite(env.root / L"data" / L"config.toml", "private test configuration\n");
    AtomicWrite(env.root / L"data" / L"learned_words.json", "{\"test-word\":\"kept\"}\n");
    AtomicWrite(env.root / L"data" / L"history.jsonl", "{\"synthetic\":true}\n");
    const auto data = Data(env.root);
    const auto paths = PathsFor(env.root / L"versions" / L"a");
    Check(paths.managed && SamePath(paths.data, env.root / L"data") &&
          SamePath(paths.launcher, env.root / L"bootstrap" / L"VoiceTsfLauncher.exe"), "managed data and launcher roots");
    std::atomic<bool> lock_rejected{false};
    {
        UpdateLock held(env.root); Check(held.Locked(), "first update lock");
        std::thread competitor([&] { UpdateLock other(env.root); lock_rejected.store(!other.Locked()); });
        competitor.join();
    }
    Check(lock_rejected.load(), "concurrent update owner rejected");
    std::puts("PASS manifest/hash/traversal/Windows aliases, immutable staging, data roots and update lock");

    LaunchManaged(env.root, false);
    auto original = env.Wait("a");
    Check(original.initialized && original.extended && original.supervisor_pid != 0, "watchdog fixture publishes health and identity");
    env.Busy(true);
    const auto pointer_before = ReadBounded(env.root / L"current.version", 66);
    Reject([&] { ApplyUpdate(env.root, b, 0); }, "busy dictation rejects service switch");
    auto busy = env.client.Query();
    Check(busy.runtime.process_id == original.runtime.process_id && busy.session_open && !busy.upgrading &&
          ReadBounded(env.root / L"current.version", 66) == pointer_before && Data(env.root) == data,
          "busy update preserves active input, selection and user data");
    Check(ValidatePackage(env.root / L"versions" / L"b").build_id == 202, "busy update may stage complete package");
    env.Busy(false);
    Check(env.client.Execute(CoreControlCommand::kSetPaused, true), "pause old fixture");
    Check(ApplyUpdate(env.root, b, 0) == "updated", "healthy update succeeds");
    auto upgraded = env.Wait("b");
    Check(upgraded.runtime.process_id != original.runtime.process_id && upgraded.build_id == 202 &&
          upgraded.runtime.phase == RuntimePhase::kPaused && !upgraded.upgrading && !upgraded.session_open &&
          CurrentVersion(env.root) == "b" && ReadJournal(env.root).phase == "healthy" && Data(env.root) == data,
          "healthy switch restores paused state and preserves data");
    Check(ApplyUpdate(env.root, b, 0) == "already_current", "same current version is a no-op");
    Check(env.client.Query().runtime.process_id == upgraded.runtime.process_id, "no-op does not restart service");
    env.CrashAndRecover("b");
    Check(env.client.Execute(CoreControlCommand::kSetPaused, true), "restore test pause before rollback");
    Check(RollbackUpdate(env.root, 0) == "updated" && env.Wait("a").runtime.phase == RuntimePhase::kPaused,
          "explicit rollback restores previous version and pause state");
    env.CrashAndRecover("a");
    Check(Data(env.root) == data, "rollback keeps all data bytes");
    Check(env.client.Execute(CoreControlCommand::kSetPaused, false), "resume fixture");
    std::puts("PASS busy input preserved, healthy update/no-op, explicit rollback and pause-state restoration");

    for (const auto &candidate : {unhealthy, silent}) {
        const auto started = GetTickCount64();
        const auto error = Reject([&] { ApplyUpdate(env.root, candidate, 0); }, "failed startup reports rollback");
        std::printf("candidate=%s result=%s selected=%s phase=%s\n", candidate.filename().string().c_str(),
                    error.c_str(), CurrentVersion(env.root).c_str(), ReadJournal(env.root).phase.c_str());
        const auto restored = env.Wait("a");
        Check(GetTickCount64() - started < 20000 && restored.initialized && !restored.upgrading &&
              CurrentVersion(env.root) == "a" && ReadJournal(env.root).phase == "rolled_back" && Data(env.root) == data,
              "failed candidate is bounded, previous version is healthy, user data unchanged");
        env.CrashAndRecover("a");
    }
    std::puts("PASS responsive-but-uninitialized and silent candidates automatically roll back");

    Journal journal; journal.previous = "a"; journal.target = "b"; journal.token = 7001; journal.paused = true;
    const auto prepared_pid = env.client.Query().runtime.process_id;
    Check(env.client.Execute(CoreControlCommand::kPrepareUpgrade, false, journal.token), "prepare interrupted upgrade");
    journal.phase = "prepared"; WriteJournal(env.root, journal); LaunchManaged(env.root, false);
    auto recovered = env.Wait("a");
    Check(recovered.runtime.process_id == prepared_pid && !recovered.upgrading &&
          recovered.runtime.phase == RuntimePhase::kPaused && ReadJournal(env.root).phase == "rolled_back",
          "prepared journal recovers in-place and releases its hold");

    journal.token = 7002; journal.paused = false;
    env.Stop(true, journal.token);
    journal.phase = "stopped"; WriteJournal(env.root, journal); LaunchManaged(env.root, false);
    recovered = env.Wait("a");
    Check(!recovered.upgrading && recovered.runtime.phase == RuntimePhase::kReady &&
          CurrentVersion(env.root) == "a" && ReadJournal(env.root).phase == "rolled_back",
          "stopped journal restarts previous version safely");

    journal.token = 7003; env.Stop(true, journal.token); SelectVersion(env.root, "b");
    journal.phase = "starting"; WriteJournal(env.root, journal); LaunchManaged(env.root, false);
    recovered = env.Wait("a");
    Check(!recovered.upgrading && CurrentVersion(env.root) == "a" && ReadJournal(env.root).phase == "rolled_back",
          "starting journal without candidate rolls selection back");

    journal.token = 7004; env.Stop(true, journal.token); SelectVersion(env.root, "b");
    journal.phase = "starting"; WriteJournal(env.root, journal); StartHeld(env.root, "b", journal.token);
    const auto target_pid = env.Wait("b").runtime.process_id;
    LaunchManaged(env.root, false); recovered = env.Wait("b");
    Check(recovered.runtime.process_id == target_pid && !recovered.upgrading &&
          CurrentVersion(env.root) == "b" && ReadJournal(env.root).phase == "healthy",
          "starting journal with healthy candidate completes without restart");

    env.Busy(true); journal.token = 7005; journal.phase = "starting"; WriteJournal(env.root, journal);
    LaunchManaged(env.root, false); recovered = env.Wait("b");
    Check(recovered.runtime.process_id == target_pid && recovered.session_open && ReadJournal(env.root).phase == "healthy",
          "healthy candidate already in use is not interrupted during recovery");
    journal.previous = "b"; journal.target = "a"; journal.token = 7006; journal.phase = "prepared";
    WriteJournal(env.root, journal); LaunchManaged(env.root, false); recovered = env.Wait("b");
    Check(recovered.runtime.process_id == target_pid && recovered.session_open && CurrentVersion(env.root) == "b" &&
          ReadJournal(env.root).phase == "rolled_back", "previous active input survives expired prepared hold recovery");
    env.Busy(false);
    journal.token = 7007; journal.phase = "rolled_back";
    Check(env.client.Execute(CoreControlCommand::kPrepareUpgrade, false, journal.token), "simulate durable rollback before hold release");
    WriteJournal(env.root, journal); LaunchManaged(env.root, false);
    Check(!env.client.Query().upgrading, "terminal rolled-back journal finishes interrupted hold release");
    journal.previous = "a"; journal.target = "b"; journal.token = 7008; journal.phase = "healthy";
    Check(env.client.Execute(CoreControlCommand::kPrepareUpgrade, false, journal.token), "simulate durable healthy journal before hold release");
    WriteJournal(env.root, journal); LaunchManaged(env.root, false);
    Check(!env.client.Query().upgrading, "terminal healthy journal finishes interrupted hold release");
    env.CrashAndRecover("b");
    Check(Data(env.root) == data, "every recovery preserves config, dictionary and history bytes");
    const auto status = Json::parse(UpdateStatus(env.root));
    Check(status.at("online") == true && status.at("selected_version") == "b" && status.at("connected_hosts") == 3,
          "status describes running version and inherited hosts");
    env.Stop();
    std::puts("PASS prepared/stopped/starting crash journals, healthy in-use recovery, data preservation and exit 73");
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 3) { std::fprintf(stderr, "usage: VoiceTsfUpgradeEngineTest SERVICE_FIXTURE WATCHDOG_FIXTURE\n"); return 2; }
    try {
        Run(std::filesystem::absolute(argv[1]), std::filesystem::absolute(argv[2]));
        std::puts("PASS isolated native Windows upgrade engine; no installed service or COM registration touched");
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "FAIL %s (Win32=%lu)\n", error.what(), GetLastError()); return 1;
    }
}
