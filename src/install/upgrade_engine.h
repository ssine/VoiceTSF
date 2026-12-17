#pragma once
#include "install/install_layout.h"
#include "ipc/core_control.h"
namespace voice_tsf_poc::install {
// All mutations serialize on a per-install, per-session mutex. No application
// process is terminated: only the coordinator's atomic idle gate authorizes exit.
std::string ApplyUpdate(const std::filesystem::path& root, const std::filesystem::path& package,
                        DWORD idle_wait_ms = 120000);
std::string RollbackUpdate(const std::filesystem::path& root, DWORD idle_wait_ms = 120000);
void LaunchManaged(const std::filesystem::path& root, bool show);
std::string UpdateStatus(const std::filesystem::path& root);
}
