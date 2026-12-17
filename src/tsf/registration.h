#pragma once

#include <windows.h>

namespace voice_tsf_poc {

HRESULT RegisterServer(LPCWSTR proxy_path = nullptr);
HRESULT UnregisterServer();

} // namespace voice_tsf_poc
