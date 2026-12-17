#pragma once
namespace voice_tsf_poc {
#ifdef _WIN64
inline constexpr wchar_t kHostLoaderFile[] = L"VoiceTsf.dll";
inline constexpr wchar_t kHostCoreFile[] = L"VoiceTsfCore.dll";
#else
inline constexpr wchar_t kHostLoaderFile[] = L"VoiceTsf32.dll";
inline constexpr wchar_t kHostCoreFile[] = L"VoiceTsfCore32.dll";
#endif
}
