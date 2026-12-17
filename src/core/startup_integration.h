#pragma once

#include <filesystem>
#include <string>

namespace voice_tsf_poc {

bool EnsureStartupIntegration(const std::filesystem::path &executable,
                              std::string *error);

} // namespace voice_tsf_poc
