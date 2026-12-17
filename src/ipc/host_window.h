#pragma once
#include <windows.h>
namespace voice_tsf_poc {
// A hosted editor (e.g. a UWP CoreWindow inside ApplicationFrameHost) may
// belong to another process. Only descendants of this exact foreground root
// qualify; TSF independently verifies thread focus and context at edit time.
inline bool WindowHostsProcess(HWND root, DWORD pid) {
    if (!root || !pid || !IsWindow(root)) return false;
    DWORD owner = 0;
    GetWindowThreadProcessId(root, &owner);
    if (owner == pid) return true;
    struct Search {
        HWND root; DWORD pid; bool found;
        static BOOL CALLBACK Visit(HWND child, LPARAM value) {
            auto& s = *reinterpret_cast<Search*>(value);
            DWORD process = 0;
            GetWindowThreadProcessId(child, &process);
            if (process == s.pid && GetAncestor(child, GA_ROOT) == s.root) {
                s.found = true; return FALSE;
            }
            return TRUE;
        }
    } search{root, pid, false};
    EnumChildWindows(root, Search::Visit, reinterpret_cast<LPARAM>(&search));
    return search.found;
}
}
