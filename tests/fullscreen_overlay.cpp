// Exercise real layered windows on a private desktop. No browser automation,
// TSF registration, microphone, keyboard input or visible desktop switch.
#include "ui/listening_overlay.h"
#include <cstdio>
#include <stdexcept>
#include <string>

using voice_tsf_poc::ListeningOverlay;

static void Check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
static void Pump(DWORD ms) {
    auto until = GetTickCount64() + ms;
    MSG msg{};
    while (GetTickCount64() < until) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(5);
    }
}
static bool Higher(HWND upper, HWND lower) {
    for (int i=0; lower && i<64; ++i) {
        lower = GetWindow(lower, GW_HWNDPREV);
        if (lower == upper) return true;
    }
    return false;
}
static void Run() {
    MONITORINFO monitor{}; monitor.cbSize = sizeof(monitor);
    Check(GetMonitorInfoW(MonitorFromPoint({0,0}, MONITOR_DEFAULTTOPRIMARY), &monitor), "monitor");
    RECT m=monitor.rcMonitor;
    const int w=m.right-m.left,h=m.bottom-m.top;
    HWND target=CreateWindowExW(0,L"STATIC",L"Test document",WS_POPUP|WS_VISIBLE,
                                m.left,m.top,w,h,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    Check(target!=nullptr,"create fullscreen target");
    SetForegroundWindow(target);
    Pump(50);
    const auto before=GetForegroundWindow();
    ListeningOverlay overlay;
    Check(overlay.Initialize(),"create overlay");
    auto window=FindWindowW(L"VoiceTsf.ListeningOverlay.2B78F506",nullptr);
    Check(window!=nullptr,"find overlay");
    auto visible=[&]() {
        RECT r{};
        return IsWindowVisible(window) && GetWindowRect(window,&r) && r.right>r.left && r.bottom>r.top &&
               m.left<=r.left && m.right>=r.right && m.top<=r.top && m.bottom>=r.bottom;
    };
    overlay.SetFallbackWindow(target);
    overlay.ShowPreparing();
    Pump(160);
    Check(visible() && Higher(window,target),"initial overlay");
    const RECT caret{m.left+w/2,m.top+h/2,m.left+w/2+1,m.top+h/2+25};
    overlay.ApplyAnchor(caret,m,0,ListeningOverlay::AnchorQuality::kExact);
    overlay.ShowListening(false);
    Pump(80);
    Check(visible() && Higher(window,target),"visible at caret");
    const auto ex=GetWindowLongPtrW(window,GWL_EXSTYLE);
    Check((ex & WS_EX_NOACTIVATE) && (ex & WS_EX_TRANSPARENT),"activation styles");
    Check(SendMessageW(window,WM_NCHITTEST,0,0)==HTTRANSPARENT,"hit test");
    const UINT flags=SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE;
    Check(SetWindowPos(target,HWND_TOPMOST,0,0,0,0,flags),"raise fullscreen window");
    Check(Higher(target,window),"fixture did not cover overlay");
    Pump(500);
    Check(visible() && Higher(window,target),"fullscreen covered overlay during listening");
    Check(GetForegroundWindow()==before,"foreground changed");
    Check(SetWindowPos(window,HWND_NOTOPMOST,0,0,0,0,flags),"demote overlay");
    Pump(500);
    Check(visible() && Higher(window,target),"overlay lost topmost");
    overlay.SetReducedMotion(true);
    overlay.ShowProcessing();
    Check(SetWindowPos(target,HWND_TOPMOST,0,0,0,0,flags),"raise again");
    Pump(500);
    Check(visible() && Higher(window,target),"covered during processing");
    RECT stale{m.right+300,m.bottom+100,m.right+600,m.bottom+160};
    overlay.ApplyAnchor({},stale,ListeningOverlay::kLayoutPending,ListeningOverlay::AnchorQuality::kViewFallback);
    Pump(600);
    Check(visible(),"stale browser viewport hid overlay");
    overlay.ApplyAnchor(m,m,0,ListeningOverlay::AnchorQuality::kExact);
    Pump(180);
    Check(visible(),"page-sized caret hid overlay");
    ShowWindow(window,SW_HIDE);
    Pump(470);
    Check(visible(),"unexpected hidden state");
    Check(GetForegroundWindow()==before,"focus stolen on restore");
    overlay.ShowSuccess();
    Pump(550);
    Check(!IsWindowVisible(window),"expired success resurfaced");
    overlay.SetFallbackWindow(target);
    overlay.ShowListening(false);
    Pump(160);
    ShowWindow(target,SW_HIDE);
    Pump(420);
    Check(!IsWindowVisible(window),"hidden target still has overlay");
    ShowWindow(target,SW_SHOWNOACTIVATE);
    Pump(190);
    overlay.RefreshVisibility();
    Pump(100);
    Check(visible() && Higher(window,target),"target returned without overlay");
    overlay.Hide();
    DestroyWindow(target);
}
int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto original=GetThreadDesktop(GetCurrentThreadId());
    auto name=L"VoiceTsfFullscreenTest-"+std::to_wstring(GetCurrentProcessId());
    auto desktop=CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
    if (!desktop || !SetThreadDesktop(desktop)) { std::fprintf(stderr,"desktop error %lu\n",GetLastError());return 2; }
    int result=0;
    try { Run(); std::puts("PASS fullscreen Z order, fallback, click through, no activation, hide"); }
    catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());result=1;}
    SetThreadDesktop(original);
    CloseDesktop(desktop);
    return result;
}
