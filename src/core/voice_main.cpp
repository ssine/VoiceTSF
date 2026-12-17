#include "core/voice_core.h"
#include "build_info.h"
#include "install/install_layout.h"
#include "ui/listening_overlay.h"
#include "ipc/core_control.h"
#include "core/startup_integration.h"
#include "input/hotkey_state.h"
#include "input/pen_input.h"
#include "core/crash_log.h"
#include "text_utils.h"
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <string>
#include <stdexcept>
#include <thread>
#include <memory>
namespace voice_tsf_poc { namespace {
constexpr UINT kMessageStart = WM_APP + 1;
constexpr UINT kMessageStop = WM_APP + 2;
constexpr UINT kMessageCancel = WM_APP + 3;
constexpr UINT kMessageFinish = WM_APP + 4;
constexpr UINT kMessageLocked = WM_APP + 5;
constexpr UINT kMessageReleaseAlt = WM_APP + 20;
constexpr ULONGLONG kMinimumRecordingMs = 250;

DWORD g_main_thread_id = 0;
std::atomic<bool> g_ralt_pressed{false};
std::atomic<bool> g_recording{false};
std::atomic<bool> g_pen_pending{false};
std::atomic<bool> g_locked{false};
std::atomic<bool> g_hotkey_enabled{true};
RightAltState g_alt_state;
bool g_space_owned = false;
bool g_escape_owned = false;
VoiceCore* g_core = nullptr;
constexpr ULONG_PTR kRecoveryInput = 0x5654534652454CULL;

LRESULT CALLBACK KeyboardHookProc(int code, WPARAM message, LPARAM parameter) {
    if (code != HC_ACTION) {
        return CallNextHookEx(nullptr, code, message, parameter);
    }
    const auto *key = reinterpret_cast<const KBDLLHOOKSTRUCT *>(parameter);
    if (key == nullptr) {
        return CallNextHookEx(nullptr, code, message, parameter);
    }
    const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    const bool up = message == WM_KEYUP || message == WM_SYSKEYUP;

    // Never turn synthesized input (including our own recovery) into recording.
    if ((key->flags & LLKHF_INJECTED) || key->dwExtraInfo == kRecoveryInput) {
        return CallNextHookEx(nullptr, code, message, parameter);
    }

    if (key->vkCode == VK_RMENU) {
        const bool swallow = down ? g_alt_state.Down(g_hotkey_enabled.load(), false)
                                  : up && g_alt_state.Up(false);
        if (!swallow) return CallNextHookEx(nullptr, code, message, parameter);
        if (down && !g_ralt_pressed.exchange(true)) {
            if (g_locked.exchange(false)) {
                PostThreadMessageW(g_main_thread_id, kMessageStop, 0, 0);
            } else {
                PostThreadMessageW(g_main_thread_id, kMessageStart, reinterpret_cast<WPARAM>(GetForegroundWindow()), 0);
            }
        } else if (up && g_ralt_pressed.exchange(false) && !g_locked.load()) {
            PostThreadMessageW(g_main_thread_id, kMessageStop, 0, 0);
        }
        if (up) PostThreadMessageW(GetCurrentThreadId(), kMessageReleaseAlt, 0, 0);
        return 1;
    }
    if (key->vkCode == VK_SPACE && (g_space_owned ||
        (down && g_ralt_pressed.load() && g_recording.load()))) {
        g_space_owned = down;
        if (down) {
            g_locked.store(true);
            PostThreadMessageW(g_main_thread_id, kMessageLocked, 0, 0);
        }
        return 1;
    }
    if (key->vkCode == VK_ESCAPE && (g_escape_owned || (down && (g_pen_pending.load() || (g_core && g_core->SessionOpen()))))) {
        g_escape_owned = down;
        if (down) PostThreadMessageW(g_main_thread_id, kMessageCancel, 0, 0);
        return 1;
    }
    return CallNextHookEx(nullptr, code, message, parameter);
}

class KeyboardHookThread final {
  public:
    ~KeyboardHookThread() {
        Stop();
    }

    bool Start() {
        if (thread_.joinable()) {
            return started_.load();
        }
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (ready == nullptr) {
            return false;
        }
        try {
            thread_ = std::thread([this, ready] {
                MSG message = {};
                PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
                thread_id_ = GetCurrentThreadId();
                g_alt_state.Start((GetAsyncKeyState(VK_RMENU) & 0x8000) != 0);
                g_ralt_pressed.store(false);
                g_space_owned = g_escape_owned = false;
                HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL,
                                               KeyboardHookProc,
                                               GetModuleHandleW(nullptr),
                                               0);
                started_.store(hook != nullptr);
                SetEvent(ready);
                if (hook == nullptr) {
                    return;
                }
                while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                    if (message.message == kMessageReleaseAlt) {
                        INPUT release = {};
                        release.type = INPUT_KEYBOARD;
                        release.ki.wVk = VK_RMENU;
                        release.ki.dwFlags = KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY;
                        release.ki.dwExtraInfo = kRecoveryInput;
                        SendInput(1, &release, sizeof(release));
                        continue;
                    }
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                UnhookWindowsHookEx(hook);
                if (g_alt_state.Owned()) {
                    INPUT release = {};
                    release.type = INPUT_KEYBOARD;
                    release.ki.wVk = VK_RMENU;
                    release.ki.dwFlags = KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY;
                    release.ki.dwExtraInfo = kRecoveryInput;
                    SendInput(1, &release, sizeof(release));
                }
                g_ralt_pressed.store(false);
                g_locked.store(false);
            });
        } catch (...) {
            CloseHandle(ready);
            return false;
        }
        WaitForSingleObject(ready, INFINITE);
        CloseHandle(ready);
        if (!started_.load() && thread_.joinable()) {
            thread_.join();
        }
        return started_.load();
    }

    void Stop() {
        if (!thread_.joinable()) {
            return;
        }
        if (thread_id_ != 0) {
            PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
        }
        thread_.join();
        thread_id_ = 0;
        started_.store(false);
    }

  private:
    std::thread thread_;
    DWORD thread_id_ = 0;
    std::atomic<bool> started_{false};
};

constexpr UINT kUiTimer=1,kTrayEvent=WM_APP+211;
struct CoreWindow {
 VoiceCore* core=nullptr;
 ListeningOverlay overlay;
 PenInput pen;
 std::filesystem::path pen_setting;
 bool pen_available=false;
 void InitPen(HWND hwnd, const std::filesystem::path& data) {
  pen_setting=data/L"surface-pen.enabled";
  try {
   // Per-installation opt-in. Other installations do not register for pen input.
   if(!std::filesystem::is_regular_file(pen_setting))return;
   const auto setting=install::ReadBounded(pen_setting,16);
   pen_available=true;
   if(setting=="on")pen.Enable(hwnd,core);
  } catch(const std::exception&) { pen.Disable(); }
 }
 void TogglePen(HWND hwnd) {
  const bool enable=!pen.Enabled();
  try {
   if(enable&&!pen.Enable(hwnd,core))throw std::runtime_error("pen registration failed");
   install::AtomicWrite(pen_setting,enable?"on":"off");
   if(!enable)pen.Disable();
  } catch(const std::exception&) {
   if(enable)pen.Disable();
   MessageBoxW(hwnd,L"无法更改笔侧键听写设置，请检查设备和数据目录。",L"Voice TSF",MB_OK|MB_ICONWARNING);
  }
 }
 CoreControlCallbacks callbacks;
 std::filesystem::path base;
 CorePhase shown_phase=CorePhase::kIdle;
 std::uint64_t shown_sequence=0,anchor_revision=0;
 bool shown_locked=false,tray=false;
 HICON icon=nullptr;
 UINT taskbar_message=0;
 void Tick(){
  auto v=core->View();
  if(v.paused||v.upgrading)pen.Cancel();
  else pen.Tick(g_ralt_pressed.load());
  g_pen_pending.store(pen.Pending());
  g_recording.store(!pen.Active() && core->Recording());
  g_hotkey_enabled.store(!v.paused&&!v.upgrading);
  if(!core->SessionOpen())g_locked.store(false);
  // A fullscreen transition can briefly hide the target. Only an active
  // session should resume when it becomes visible again.
  if(!v.target_window||!IsWindowVisible(v.target_window)||IsIconic(v.target_window)){
   if(overlay.CurrentState()!=ListeningOverlay::State::kHidden)overlay.Hide();
   const bool active=v.phase==CorePhase::kPreparing||v.phase==CorePhase::kListening||
                     v.phase==CorePhase::kProcessing||v.phase==CorePhase::kCommitting;
   shown_sequence=active?0:v.sequence;
   shown_phase=v.phase;
   return;
  }
  if(v.sequence!=shown_sequence){overlay.Hide();overlay.ClearAnchor();overlay.SetFallbackWindow(v.target_window);shown_sequence=v.sequence;anchor_revision=0;shown_phase=CorePhase::kIdle;}
  if(v.anchor_revision!=anchor_revision){
   if(v.has_anchor)overlay.ApplyAnchor(v.anchor.caret_rect,v.anchor.view_rect,v.anchor.flags,static_cast<ListeningOverlay::AnchorQuality>(v.anchor.quality));
   else {overlay.ClearAnchor();overlay.SetFallbackWindow(v.target_window);}
   anchor_revision=v.anchor_revision;
  }
  overlay.SetAudioRms(core->AudioRms());
  if(v.phase!=shown_phase){
   switch(v.phase){
    case CorePhase::kPreparing:overlay.ShowPreparing();break;
    case CorePhase::kListening:overlay.ShowListening(v.locked);break;
    case CorePhase::kProcessing:overlay.ShowProcessing();break;
    case CorePhase::kCommitting:overlay.ShowCommitting();break;
    case CorePhase::kSuccess:overlay.ShowSuccess();break;
    case CorePhase::kCancelled:overlay.ShowCancelled();break;
    case CorePhase::kFailure:overlay.ShowFailure(v.message);break;
    default:overlay.Hide();break;
   }shown_phase=v.phase;
  }
  if(v.locked!=shown_locked){shown_locked=v.locked;overlay.SetLocked(v.locked);}
  overlay.RefreshVisibility();
 }
 void AddTray(HWND hwnd){NOTIFYICONDATAW n{};n.cbSize=sizeof(n);n.hWnd=hwnd;n.uID=1;n.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP;n.uCallbackMessage=kTrayEvent;n.hIcon=icon;wcscpy_s(n.szTip,L"Voice TSF · 右 Alt 语音输入");tray=Shell_NotifyIconW(NIM_ADD,&n)!=FALSE;}
 void Menu(HWND hwnd){auto m=CreatePopupMenu();AppendMenuW(m,MF_STRING,1,L"打开设置");AppendMenuW(m,MF_STRING,2,L"词库与纠错学习");AppendMenuW(m,MF_STRING,3,core->View().paused?L"恢复语音输入":L"暂停语音输入");if(pen_available)AppendMenuW(m,MF_STRING|(pen.Enabled()?MF_CHECKED:0),5,
      pen.Enabled()&&!pen.Ready()?L"笔侧键听写（等待设备）":L"悬停按住笔侧键听写");
  AppendMenuW(m,MF_SEPARATOR,0,nullptr);AppendMenuW(m,MF_STRING,4,L"退出");POINT p{};GetCursorPos(&p);SetForegroundWindow(hwnd);auto id=TrackPopupMenu(m,TPM_RETURNCMD|TPM_NONOTIFY,p.x,p.y,0,hwnd,nullptr);DestroyMenu(m);PostMessageW(hwnd,WM_NULL,0,0);
  if(id==1)LaunchSettings(base);
  if(id==2)LaunchSettings(base,ManagementPage::kLearning);
  if(id==3)core->SetPaused(!core->View().paused);
  if(id==4)PostQuitMessage(0);
  if(id==5)TogglePen(hwnd);
 }
 static LRESULT CALLBACK Proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp){
  auto self=reinterpret_cast<CoreWindow*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
  if(msg==WM_NCCREATE){self=static_cast<CoreWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
  if(!self)return DefWindowProcW(hwnd,msg,wp,lp);
  if(msg==WM_INPUT){
   self->pen.Input(reinterpret_cast<HRAWINPUT>(lp),g_ralt_pressed.load());
   g_pen_pending.store(self->pen.Pending());
   return DefWindowProcW(hwnd,msg,wp,lp);
  }
  if(msg==WM_INPUT_DEVICE_CHANGE){
   self->pen.DeviceChanged(wp,reinterpret_cast<HANDLE>(lp));
   return 0;
  }
  if((msg==WM_POWERBROADCAST && wp==PBT_APMSUSPEND) || msg==WM_ENDSESSION)self->pen.Cancel();
  if(msg==WM_COPYDATA)return HandleCoreControlRequest(wp,lp,self->callbacks);
  if(msg==WM_TIMER){self->Tick();return 0;}
  if(msg==self->taskbar_message){self->AddTray(hwnd);return 0;}
  if(msg==kTrayEvent){if(lp==WM_LBUTTONUP)LaunchSettings(self->base);if(lp==WM_RBUTTONUP)self->Menu(hwnd);return 0;}
  if(msg==WM_CLOSE){PostQuitMessage(0);return 0;}
  return DefWindowProcW(hwnd,msg,wp,lp);
 }
};
// A diagnostics-only overlay preview: it never records or contacts the ASR.
int PipeDemo(bool cancel,DWORD delay){
 // A demo must not compete with the running coordinator for TSF clients.
 HANDLE singleton=CreateMutexW(nullptr,TRUE,L"Local\\VoiceTsf.Controller.Singleton.2B78F5063DC849E3");
 if(!singleton)return 1;
 if(GetLastError()==ERROR_ALREADY_EXISTS){CloseHandle(singleton);return 5;}
 int result=1;
 {
  CommandPipeServer pipe;
  if(pipe.Start()){
   Sleep(delay);const auto window=GetForegroundWindow();DWORD pid=0;
   const auto tid=GetWindowThreadProcessId(window,&pid);const auto seq=GetTickCount64();
   result=2;
   if(pipe.Begin(seq,pid,tid,window)){
    bool ok=pipe.Update(seq,L"你好");Sleep(500);
    ok=ok&&pipe.Update(seq,L"你好世界，这是命名管道语音输入测试");Sleep(700);
    if(ok)ok=cancel?pipe.Cancel(seq):pipe.Commit(seq,L"你好世界，这是命名管道语音输入测试。");
    if(!ok)pipe.Cancel(seq);
    pipe.EndSession();result=ok?0:3;
   }
  }
 }
 ReleaseMutex(singleton);CloseHandle(singleton);return result;
}
int OverlayDemo(){ListeningOverlay overlay;if(!overlay.Initialize())return 1;RECT work{};SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);RECT caret{(work.left+work.right)/2,(work.top+work.bottom)/2,0,0};caret.right=caret.left+2;caret.bottom=caret.top+22;overlay.ApplyAnchor(caret,work,0,ListeningOverlay::AnchorQuality::kExact);overlay.ShowListening(false);const auto start=GetTickCount64();MSG m{};while(GetTickCount64()-start<5000){while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}overlay.SetAudioLevel(.65f);Sleep(10);}return 0;}
} }
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int){
 using namespace voice_tsf_poc;
 SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
 int argc=0;auto argv=CommandLineToArgvW(GetCommandLineW(),&argc);bool core_mode=false,show=argc<2,demo=false;DWORD supervisor=0;std::uint64_t upgrade_token=0;
 if(argc>=2&&(std::wstring(argv[1])==L"pipe-demo"||std::wstring(argv[1])==L"pipe-cancel-demo")){
  const bool cancel=std::wstring(argv[1])==L"pipe-cancel-demo";
  const DWORD delay=argc>=3?std::clamp<DWORD>(wcstoul(argv[2],nullptr,10),500,30000):3500;
  LocalFree(argv);return PipeDemo(cancel,delay);
 }
 if(argc>=2&&std::wstring(argv[1])==L"hook-block-demo"){
  LocalFree(argv);g_main_thread_id=GetCurrentThreadId();MSG message{};PeekMessageW(&message,nullptr,WM_USER,WM_USER,PM_NOREMOVE);
  KeyboardHookThread hook;if(!hook.Start())return 1;Sleep(5000);hook.Stop();return 0;
 }
 for(int i=1;i<argc;++i){std::wstring a=argv[i];core_mode|=a==L"--core";show|=a==L"--show";demo|=a==L"overlay-demo";if(a==L"--supervisor-pid"&&i+1<argc)supervisor=wcstoul(argv[++i],nullptr,10);else if(a==L"--upgrade-token"&&i+1<argc)upgrade_token=wcstoull(argv[++i],nullptr,10);}LocalFree(argv);
 const auto base=ExecutableDirectory();const auto paths=install::PathsFor(base);EnableCrashLog(paths.data);
 if(demo)return OverlayDemo();
 if(!core_mode){auto result=ShellExecuteW(nullptr,L"open",paths.launcher.c_str(),show?L"--show":nullptr,base.c_str(),SW_HIDE);return reinterpret_cast<INT_PTR>(result)>32?0:1;}
 HANDLE singleton=CreateMutexW(nullptr,TRUE,L"Local\\VoiceTsf.Controller.Singleton.2B78F5063DC849E3");if(!singleton)return 1;
 if(GetLastError()==ERROR_ALREADY_EXISTS){if(show)LaunchSettings(base);CloseHandle(singleton);return 0;}
 const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
 g_main_thread_id=GetCurrentThreadId();MSG message{};PeekMessageW(&message,nullptr,WM_USER,WM_USER,PM_NOREMOVE);
 VoiceCore core(paths.data);g_core=&core;
 if(upgrade_token&&!core.PrepareUpgrade(upgrade_token)){CloseHandle(singleton);return 6;}
 g_hotkey_enabled.store(!upgrade_token);
 if(!core.Start()){CloseHandle(singleton);return 2;}
 std::string startup_error;EnsureStartupIntegration(paths.launcher,&startup_error);
 CoreWindow ui;ui.core=&core;ui.base=base;ui.taskbar_message=RegisterWindowMessageW(L"TaskbarCreated");
 ui.callbacks.get_status=[&]{auto v=core.View();CoreControlStatus s;s.online=true;s.runtime.process_id=GetCurrentProcessId();s.runtime.locked=v.locked;s.runtime.hotword_count=v.hotword_count;s.runtime.last_error=v.last_error;
  if(v.paused)s.runtime.phase=RuntimePhase::kPaused;else if(v.phase==CorePhase::kListening||v.phase==CorePhase::kPreparing)s.runtime.phase=RuntimePhase::kListening;else if(v.phase==CorePhase::kProcessing||v.phase==CorePhase::kCommitting)s.runtime.phase=RuntimePhase::kProcessing;else s.runtime.phase=RuntimePhase::kReady;
  s.learning_enabled=v.learning_enabled;s.extended=true;s.supports_upgrade=true;s.initialized=v.initialized;s.session_open=core.SessionOpen();s.upgrading=v.upgrading;s.build_id=kBuildId;s.supervisor_pid=supervisor;s.connected_hosts=v.connected_hosts;s.compatible_old_hosts=v.compatible_old_hosts;s.refresh_hosts=v.refresh_hosts;return s;};
 ui.callbacks.dispatch=[&](CoreControlCommand cmd,bool value,std::uint64_t id){
  switch(cmd){
   case CoreControlCommand::kSetPaused:core.SetPaused(value);break;
   case CoreControlCommand::kExit:if(core.View().upgrading)return false;PostQuitMessage(0);break;
   case CoreControlCommand::kPrepareUpgrade:{const bool ok=core.PrepareUpgrade(id);if(ok)g_hotkey_enabled.store(false);return ok;}
   case CoreControlCommand::kReleaseUpgrade:return core.ReleaseUpgrade(id);
   case CoreControlCommand::kExitForUpgrade:if(!core.ExitForUpgrade(id))return false;PostQuitMessage(kUpgradeExitCode);return true;
   case CoreControlCommand::kSetLearningEnabled:return core.RequestLearning(value?CoreLearningAction::kEnable:CoreLearningAction::kDisable);
   case CoreControlCommand::kEnableLearningEntry:return core.RequestLearning(CoreLearningAction::kEnableEntry,id);
   case CoreControlCommand::kDisableLearningEntry:return core.RequestLearning(CoreLearningAction::kDisableEntry,id);
   case CoreControlCommand::kDeleteLearningEntry:return core.RequestLearning(CoreLearningAction::kDeleteEntry,id);
   case CoreControlCommand::kUndoLearningEntry:return core.RequestLearning(CoreLearningAction::kUndoEvidence,id);
   default:return false;
  }return true;};
 WNDCLASSW wc{};wc.lpfnWndProc=CoreWindow::Proc;wc.hInstance=instance;wc.lpszClassName=kCoreControlWindowClass;RegisterClassW(&wc);
 HWND hwnd=CreateWindowExW(WS_EX_TOOLWINDOW,kCoreControlWindowClass,L"Voice TSF Core",0,0,0,0,0,nullptr,nullptr,instance,&ui);
 if(!hwnd){core.Shutdown();CloseHandle(singleton);return 3;}
 ui.InitPen(hwnd,paths.data);
 ui.icon=LoadIconW(instance,MAKEINTRESOURCEW(101));if(!ui.icon)ui.icon=LoadIconW(nullptr,IDI_APPLICATION);ui.AddTray(hwnd);ui.overlay.Initialize();SetTimer(hwnd,kUiTimer,20,nullptr);
 KeyboardHookThread hook;if(!hook.Start()){core.Shutdown();DestroyWindow(hwnd);CloseHandle(singleton);return 4;}
 if(show)LaunchSettings(base);
 while(GetMessageW(&message,nullptr,0,0)>0){
  switch(message.message){
   case kMessageStart:
    if(!ui.pen.Active()){
     if(ui.pen.Pending())ui.pen.Cancel();
     core.RequestStart(reinterpret_cast<HWND>(message.wParam));
    }
    break;
   case kMessageStop:
    if(!ui.pen.Active()){core.SetLocked(false);core.RequestStop();}
    break;
   case kMessageCancel:
    core.SetLocked(false);
    if(ui.pen.Active()||ui.pen.Pending())ui.pen.Cancel();
    else core.RequestCancel();
    break;
   case kMessageLocked:if(!ui.pen.Active())core.SetLocked(true);break;
   default:TranslateMessage(&message);DispatchMessageW(&message);break;
  }
 }
 hook.Stop();ui.pen.Disable();core.Shutdown();g_core=nullptr;KillTimer(hwnd,kUiTimer);ui.overlay.Hide();
 if(ui.tray){NOTIFYICONDATAW n{};n.cbSize=sizeof(n);n.hWnd=hwnd;n.uID=1;Shell_NotifyIconW(NIM_DELETE,&n);}
 DestroyWindow(hwnd);ReleaseMutex(singleton);CloseHandle(singleton);if(SUCCEEDED(com))CoUninitialize();return static_cast<int>(message.wParam);
}
