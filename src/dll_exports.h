#pragma once

// Windows SDK already declares the COM entry points without dllexport.
// MSVC exports them through CMake linker aliases (including x86 stdcall).
#ifdef _MSC_VER
#define VOICE_TSF_EXPORT
#else
#define VOICE_TSF_EXPORT __declspec(dllexport)
#endif
