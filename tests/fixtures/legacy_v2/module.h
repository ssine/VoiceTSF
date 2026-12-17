#pragma once

#include <windows.h>

namespace voice_tsf_poc {

extern HINSTANCE g_module_instance;

void ModuleAddRef();
void ModuleRelease();
long ModuleRefCount();

} // namespace voice_tsf_poc

