#include "history/text_history.h"
#include "core/voice_config.h"
#include "ui/management_window.h"

#include "resource.h"
#include "text_utils.h"
#include "history/vocabulary.h"

#include <nlohmann/json.hpp>

#include <commctrl.h>
#include <shellapi.h>
#include <strsafe.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

namespace voice_tsf_poc {
namespace {

constexpr UINT kTrayIconId = 1;
constexpr UINT kTrayCallbackMessage = WM_APP + 211;
constexpr UINT_PTR kRefreshTimerId = 1;

constexpr UINT kCommandOpen = 1001;
constexpr UINT kCommandPause = 1002;
constexpr UINT kCommandVocabulary = 1003;
constexpr UINT kCommandHistory = 1004;
constexpr UINT kCommandExit = 1005;
constexpr UINT kCommandOpenFolder = 1006;
constexpr UINT kCommandEditVocabulary = 1007;
constexpr UINT kCommandRefreshVocabulary = 1008;
constexpr UINT kCommandOpenHistory = 1009;
constexpr UINT kCommandRefreshHistory = 1010;
constexpr UINT kCommandLearningToggle = 1011;
constexpr UINT kCommandLearningEnable = 1012;
constexpr UINT kCommandLearningDisable = 1013;
constexpr UINT kCommandLearningDelete = 1014;
constexpr UINT kCommandLearningUndo = 1015;
bool CopyText(HWND owner,const std::wstring& text) {
    HGLOBAL memory=GlobalAlloc(GMEM_MOVEABLE,(text.size()+1)*sizeof(wchar_t));if(!memory)return false;
    auto* buffer=static_cast<wchar_t*>(GlobalLock(memory));if(!buffer){GlobalFree(memory);return false;}
    memcpy(buffer,text.c_str(),(text.size()+1)*sizeof(wchar_t));GlobalUnlock(memory);
    bool copied=false;if(OpenClipboard(owner)){if(EmptyClipboard())copied=SetClipboardData(CF_UNICODETEXT,memory)!=nullptr;CloseClipboard();}
    if(!copied)GlobalFree(memory);
    return copied;
}
struct DetailWindow {std::wstring text;HWND edit=nullptr,copy=nullptr;};
LRESULT CALLBACK DetailProc(HWND window,UINT message,WPARAM wparam,LPARAM lparam){
    auto* data=reinterpret_cast<DetailWindow*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if(message==WM_NCCREATE){data=static_cast<DetailWindow*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(data));}
    if(message==WM_CREATE&&data){
        data->edit=CreateWindowExW(WS_EX_CLIENTEDGE,L"EDIT",data->text.c_str(),WS_CHILD|WS_VISIBLE|WS_VSCROLL|WS_HSCROLL|ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL|ES_AUTOHSCROLL,0,0,0,0,window,nullptr,GetModuleHandleW(nullptr),nullptr);
        SendMessageW(data->edit,WM_SETFONT,reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),TRUE);
        data->copy=CreateWindowExW(0,L"BUTTON",L"复制全部内容",WS_CHILD|WS_VISIBLE|WS_TABSTOP,0,0,0,0,window,reinterpret_cast<HMENU>(1),GetModuleHandleW(nullptr),nullptr);
    }
    if(message==WM_SIZE&&data){const int w=LOWORD(lparam),h=HIWORD(lparam);MoveWindow(data->edit,12,12,std::max(1,w-24),std::max(1,h-66),TRUE);MoveWindow(data->copy,12,h-44,150,32,TRUE);return 0;}
    if(message==WM_COMMAND&&LOWORD(wparam)==1&&data){SetWindowTextW(data->copy,CopyText(window,data->text)?L"已复制":L"复制失败，请重试");return 0;}
    if(message==WM_NCDESTROY){SetWindowLongPtrW(window,GWLP_USERDATA,0);delete data;}
    return DefWindowProcW(window,message,wparam,lparam);
}
void ShowDetail(HWND owner,const wchar_t* title,std::wstring text){
    WNDCLASSW cls{};cls.lpfnWndProc=DetailProc;cls.hInstance=GetModuleHandleW(nullptr);cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);cls.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_WINDOW+1);cls.lpszClassName=L"VoiceTsf.TextDetails.v1";
    RegisterClassW(&cls);
    auto* data=new DetailWindow{std::move(text)};
    HWND window=CreateWindowExW(WS_EX_DLGMODALFRAME,cls.lpszClassName,title,WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,900,660,owner,nullptr,cls.hInstance,data);
    if(window){ShowWindow(window,SW_SHOW);SetForegroundWindow(window);}
}
constexpr UINT kCommandCopyHistory = 1016;
constexpr UINT kCommandHistoryDetails = 1017;
constexpr UINT kCommandCaptureToggle = 1018;
constexpr UINT kCommandAgentPrompt = 1019;
constexpr UINT kCommandAgentMemories = 1020;

constexpr UINT kTabControlId = 1100;

const wchar_t *PhaseText(const RuntimeSnapshot &snapshot) {
    switch (snapshot.phase) {
    case RuntimePhase::kOffline:
        return L"语音服务未运行或暂时无响应";
    case RuntimePhase::kListening:
        return snapshot.locked ? L"正在持续听写" : L"正在听写";
    case RuntimePhase::kProcessing:
        return L"正在整理文本";
    case RuntimePhase::kPaused:
        return L"语音输入已暂停";
    case RuntimePhase::kReady:
    default:
        return L"运行中，等待右 Alt";
    }
}

std::wstring JoinAliases(const std::vector<std::string> &aliases) {
    std::wstring output;
    for (const auto &alias : aliases) {
        if (!output.empty()) {
            output += L"、";
        }
        output += Utf8ToWide(alias);
    }
    return output.empty() ? L"—" : output;
}

void AddListColumn(HWND list, int index, int width, const wchar_t *text) {
    LVCOLUMNW column = {};
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    column.iSubItem = index;
    column.cx = width;
    column.pszText = const_cast<wchar_t *>(text);
    ListView_InsertColumn(list, index, &column);
}

void SetListCell(HWND list, int row, int column, const std::wstring &text) {
    if (column == 0) {
        LVITEMW item = {};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.iSubItem = 0;
        item.pszText = const_cast<wchar_t *>(text.c_str());
        ListView_InsertItem(list, &item);
        return;
    }
    ListView_SetItemText(list,
                         row,
                         column,
                         const_cast<wchar_t *>(text.c_str()));
}

LRESULT CALLBACK PanelProc(HWND window, UINT message, WPARAM wparam,
                            LPARAM lparam, UINT_PTR, DWORD_PTR) {
    // Buttons/list views belong to page panels. Forward their notifications to
    // the management window instead of losing them in STATIC's default proc.
    if (message == WM_COMMAND || message == WM_NOTIFY) {
        return SendMessageW(GetParent(window), message, wparam, lparam);
    }
    return DefSubclassProc(window, message, wparam, lparam);
}

} // namespace

bool NotifyExistingManagementWindow(ManagementPage page) {
    const HWND window = FindWindowW(kManagementWindowClass, nullptr);
    if (window == nullptr) {
        return false;
    }
    return PostMessageW(window,
                        kMessageShowManagement,
                        static_cast<WPARAM>(page),
                        0) != FALSE;
}

ManagementWindow::~ManagementWindow() {
    Shutdown();
}

bool ManagementWindow::Initialize(HINSTANCE instance,
                                  std::filesystem::path base_directory,
                                  std::filesystem::path vocabulary_path,
                                  std::filesystem::path history_path,
                                  ManagementCallbacks callbacks,
                                  bool show_tray_icon) {
    if (window_ != nullptr) {
        return true;
    }
    instance_ = instance;
    base_directory_ = std::move(base_directory);
    vocabulary_path_ = std::move(vocabulary_path);
    history_path_ = std::move(history_path);
    callbacks_ = std::move(callbacks);
    tray_enabled_ = show_tray_icon;
    large_icon_ = LoadAppIcon(GetSystemMetrics(SM_CXICON),
                              GetSystemMetrics(SM_CYICON));
    icon_ = LoadAppIcon(GetSystemMetrics(SM_CXSMICON),
                        GetSystemMetrics(SM_CYSMICON));
    taskbar_created_message_ = RegisterWindowMessageW(L"TaskbarCreated");

    INITCOMMONCONTROLSEX common_controls = {};
    common_controls.dwSize = sizeof(common_controls);
    common_controls.dwICC = ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&common_controls);

    WNDCLASSEXW window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = WindowProc;
    window_class.hInstance = instance_;
    window_class.hIcon = large_icon_;
    window_class.hIconSm = icon_;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    window_class.lpszClassName = kManagementWindowClass;
    if (RegisterClassExW(&window_class) == 0 &&
        GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    NONCLIENTMETRICSW metrics = {};
    metrics.cbSize = sizeof(metrics);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS,
                              sizeof(metrics),
                              &metrics,
                              0)) {
        font_ = CreateFontIndirectW(&metrics.lfMessageFont);
        LOGFONTW title_font = metrics.lfMessageFont;
        title_font.lfHeight = -26;
        title_font.lfWeight = FW_SEMIBOLD;
        title_font_ = CreateFontIndirectW(&title_font);
    }

    const int width = 920;
    const int height = 640;
    const int x = std::max(0, (GetSystemMetrics(SM_CXSCREEN) - width) / 2);
    const int y = std::max(0, (GetSystemMetrics(SM_CYSCREEN) - height) / 2);
    window_ = CreateWindowExW(WS_EX_APPWINDOW,
                              kManagementWindowClass,
                              L"Voice TSF 管理",
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              x,
                              y,
                              width,
                              height,
                              nullptr,
                              nullptr,
                              instance_,
                              this);
    if (window_ == nullptr) {
        Shutdown();
        return false;
    }
    if (tray_enabled_ && !AddTrayIcon()) {
        Shutdown();
        return false;
    }
    SetTimer(window_, kRefreshTimerId, 1000, nullptr);
    Refresh();
    return true;
}

bool ManagementWindow::CreateControls() {
    title_ = CreateWindowExW(0,
                             L"STATIC",
                             L"Voice TSF",
                             WS_CHILD | WS_VISIBLE,
                             0,
                             0,
                             0,
                             0,
                             window_,
                             nullptr,
                             instance_,
                             nullptr);
    summary_ = CreateWindowExW(0,
                               L"STATIC",
                               L"",
                               WS_CHILD | WS_VISIBLE,
                               0,
                               0,
                               0,
                               0,
                               window_,
                               nullptr,
                               instance_,
                               nullptr);
    tabs_ = CreateWindowExW(0,
                            WC_TABCONTROLW,
                            L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                            0,
                            0,
                            0,
                            0,
                            window_,
                            reinterpret_cast<HMENU>(kTabControlId),
                            instance_,
                            nullptr);
    if (title_ == nullptr || summary_ == nullptr || tabs_ == nullptr) {
        return false;
    }

    const wchar_t *tab_names[] = {L"状态", L"词库", L"历史", L"纠错学习"};
    for (int index = 0; index < 4; ++index) {
        TCITEMW item = {};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t *>(tab_names[index]);
        TabCtrl_InsertItem(tabs_, index, &item);
    }

    const DWORD panel_style = WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN;
    status_panel_ = CreateWindowExW(0,
                                    L"STATIC",
                                    L"",
                                    panel_style,
                                    0,
                                    0,
                                    0,
                                    0,
                                    window_,
                                    nullptr,
                                    instance_,
                                    nullptr);
    vocabulary_panel_ = CreateWindowExW(0,
                                        L"STATIC",
                                        L"",
                                        panel_style,
                                        0,
                                        0,
                                        0,
                                        0,
                                        window_,
                                        nullptr,
                                        instance_,
                                        nullptr);
    history_panel_ = CreateWindowExW(0,
                                     L"STATIC",
                                     L"",
                                     panel_style,
                                     0,
                                     0,
                                     0,
                                     0,
                                     window_,
                                     nullptr,
                                     instance_,
                                     nullptr);

    status_state_ = CreateWindowExW(0,
                                    L"STATIC",
                                    L"",
                                    WS_CHILD | WS_VISIBLE,
                                    0,
                                    0,
                                    0,
                                    0,
                                    status_panel_,
                                    nullptr,
                                    instance_,
                                    nullptr);
    status_details_ = CreateWindowExW(0,
                                      L"STATIC",
                                      L"",
                                      WS_CHILD | WS_VISIBLE,
                                      0,
                                      0,
                                      0,
                                      0,
                                      status_panel_,
                                      nullptr,
                                      instance_,
                                      nullptr);
    pause_button_ = CreateWindowExW(0,
                                    L"BUTTON",
                                    L"暂停语音输入",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                    0,
                                    0,
                                    0,
                                    0,
                                    status_panel_,
                                    reinterpret_cast<HMENU>(kCommandPause),
                                    instance_,
                                    nullptr);
    open_folder_button_ = CreateWindowExW(0,
                                          L"BUTTON",
                                          L"打开配置目录",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                          0,
                                          0,
                                          0,
                                          0,
                                          status_panel_,
                                          reinterpret_cast<HMENU>(kCommandOpenFolder),
                                          instance_,
                                          nullptr);

    exit_button_ = CreateWindowExW(0, L"BUTTON", L"退出语音服务",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0,
        status_panel_, reinterpret_cast<HMENU>(kCommandExit), instance_, nullptr);

    vocabulary_hint_ = CreateWindowExW(0,
                                       L"STATIC",
                                       L"每次开始录音都会重新读取词库，修改后无需重启。",
                                       WS_CHILD | WS_VISIBLE,
                                       0,
                                       0,
                                       0,
                                       0,
                                       vocabulary_panel_,
                                       nullptr,
                                       instance_,
                                       nullptr);
    vocabulary_list_ = CreateWindowExW(WS_EX_CLIENTEDGE,
                                       WC_LISTVIEWW,
                                       L"",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                           LVS_REPORT | LVS_SHOWSELALWAYS,
                                       0,
                                       0,
                                       0,
                                       0,
                                       vocabulary_panel_,
                                       nullptr,
                                       instance_,
                                       nullptr);
    edit_vocabulary_button_ = CreateWindowExW(0,
                                              L"BUTTON",
                                              L"编辑词库文件",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                              0,
                                              0,
                                              0,
                                              0,
                                              vocabulary_panel_,
                                              reinterpret_cast<HMENU>(kCommandEditVocabulary),
                                              instance_,
                                              nullptr);
    refresh_vocabulary_button_ = CreateWindowExW(0,
                                                 L"BUTTON",
                                                 L"刷新",
                                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                                 0,
                                                 0,
                                                 0,
                                                 0,
                                                 vocabulary_panel_,
                                                 reinterpret_cast<HMENU>(kCommandRefreshVocabulary),
                                                 instance_,
                                                 nullptr);

    history_hint_ = CreateWindowExW(0,
                                    L"STATIC",
                                    L"最近的语音输入记录保存在本机，最新记录显示在最上方。",
                                    WS_CHILD | WS_VISIBLE,
                                    0,
                                    0,
                                    0,
                                    0,
                                    history_panel_,
                                    nullptr,
                                    instance_,
                                    nullptr);
    history_list_ = CreateWindowExW(WS_EX_CLIENTEDGE,
                                    WC_LISTVIEWW,
                                    L"",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                        LVS_REPORT | LVS_SHOWSELALWAYS,
                                    0,
                                    0,
                                    0,
                                    0,
                                    history_panel_,
                                    nullptr,
                                    instance_,
                                    nullptr);
    open_history_button_ = CreateWindowExW(0,
                                           L"BUTTON",
                                           L"打开记录文件",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                           0,
                                           0,
                                           0,
                                           0,
                                           history_panel_,
                                           reinterpret_cast<HMENU>(kCommandOpenHistory),
                                           instance_,
                                           nullptr);
    refresh_history_button_ = CreateWindowExW(0,
                                              L"BUTTON",
                                              L"刷新",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                              0,
                                              0,
                                              0,
                                              0,
                                              history_panel_,
                                              reinterpret_cast<HMENU>(kCommandRefreshHistory),
                                              instance_,
                                              nullptr);

    copy_history_button_ = CreateWindowExW(0, L"BUTTON", L"复制选中内容",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0,
        history_panel_, reinterpret_cast<HMENU>(kCommandCopyHistory), instance_, nullptr);

    history_details_button_=CreateWindowExW(0,L"BUTTON",L"查看修改记录",WS_CHILD|WS_VISIBLE|WS_TABSTOP,0,0,0,0,history_panel_,reinterpret_cast<HMENU>(kCommandHistoryDetails),instance_,nullptr);
    history_capture_button_=CreateWindowExW(0,L"BUTTON",L"保存文本：开",WS_CHILD|WS_VISIBLE|WS_TABSTOP,0,0,0,0,history_panel_,reinterpret_cast<HMENU>(kCommandCaptureToggle),instance_,nullptr);
    learning_panel_ = CreateWindowExW(0, L"STATIC", L"", panel_style,
        0, 0, 0, 0, window_, nullptr, instance_, nullptr);
    auto learning_control = [&](DWORD extended, const wchar_t *kind,
                                const wchar_t *text, DWORD style, UINT id) {
        return CreateWindowExW(extended, kind, text, WS_CHILD | WS_VISIBLE | style,
            0, 0, 0, 0, learning_panel_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
            instance_, nullptr);
    };
    learning_hint_ = learning_control(0, L"STATIC", L"", 0, 0);
    learning_list_ = learning_control(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 1200);
    learning_evidence_ = learning_control(WS_EX_CLIENTEDGE, L"EDIT", L"选择词条查看证据。",
        ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 0);
    learning_toggle_button_ = learning_control(0, L"BUTTON", L"关闭学习",
        WS_TABSTOP | BS_PUSHBUTTON, kCommandLearningToggle);
    learning_enable_button_ = learning_control(0, L"BUTTON", L"启用热词",
        WS_TABSTOP | BS_PUSHBUTTON, kCommandLearningEnable);
    learning_disable_button_ = learning_control(0, L"BUTTON", L"停用",
        WS_TABSTOP | BS_PUSHBUTTON, kCommandLearningDisable);
    learning_delete_button_ = learning_control(0, L"BUTTON", L"删除",
        WS_TABSTOP | BS_PUSHBUTTON, kCommandLearningDelete);
    learning_undo_button_ = learning_control(0, L"BUTTON", L"撤销最近一次学习",
        WS_TABSTOP | BS_PUSHBUTTON, kCommandLearningUndo);
    agent_prompt_button_=learning_control(0,L"BUTTON",L"复制整理 Prompt…",WS_TABSTOP|BS_PUSHBUTTON,kCommandAgentPrompt);
    agent_memories_button_=learning_control(0,L"BUTTON",L"查看 Agent 整理结果",WS_TABSTOP|BS_PUSHBUTTON,kCommandAgentMemories);
    for (HWND panel : {status_panel_, vocabulary_panel_, history_panel_, learning_panel_}) {
        SetWindowSubclass(panel, PanelProc, 1, 0);
    }

    if (status_panel_ == nullptr || vocabulary_panel_ == nullptr ||
        history_panel_ == nullptr || vocabulary_list_ == nullptr ||
        history_list_ == nullptr || learning_panel_ == nullptr ||
        learning_list_ == nullptr || learning_evidence_ == nullptr) {
        return false;
    }

    ApplyFont(title_, title_font_);
    const HWND controls[] = {
        summary_, tabs_, status_state_, status_details_, pause_button_,
        open_folder_button_, exit_button_, vocabulary_hint_, vocabulary_list_,
        edit_vocabulary_button_, refresh_vocabulary_button_, history_hint_,
        history_list_, open_history_button_, refresh_history_button_, copy_history_button_,
        learning_hint_, learning_list_, learning_evidence_, learning_toggle_button_,
        learning_enable_button_, learning_disable_button_, learning_delete_button_, learning_undo_button_,
        agent_prompt_button_,agent_memories_button_,history_details_button_,history_capture_button_,
    };
    for (HWND control : controls) {
        ApplyFont(control);
    }

    ListView_SetExtendedListViewStyle(vocabulary_list_,
                                      LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES |
                                          LVS_EX_DOUBLEBUFFER);
    AddListColumn(vocabulary_list_, 0, 250, L"词条");
    AddListColumn(vocabulary_list_, 1, 450, L"别名 / 常见误识别");
    AddListColumn(vocabulary_list_, 2, 90, L"权重");

    ListView_SetExtendedListViewStyle(history_list_,
                                      LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES |
                                          LVS_EX_DOUBLEBUFFER);
    AddListColumn(history_list_, 0, 180, L"时间");
    AddListColumn(history_list_, 1, 110, L"状态");
    AddListColumn(history_list_, 2, 130, L"应用");
    AddListColumn(history_list_, 3, 420, L"输入内容");

    ListView_SetExtendedListViewStyle(learning_list_,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    AddListColumn(learning_list_, 0, 155, L"原识别词");
    AddListColumn(learning_list_, 1, 155, L"修正词");
    AddListColumn(learning_list_, 2, 85, L"独立听写次数");
    AddListColumn(learning_list_, 3, 180, L"状态");
    AddListColumn(learning_list_, 4, 180, L"最近来源");

    ShowSelectedPage(ManagementPage::kStatus);
    return true;
}

bool ManagementWindow::AddTrayIcon() {
    if (window_ == nullptr || icon_ == nullptr) {
        return false;
    }
    NOTIFYICONDATAW icon_data = {};
    icon_data.cbSize = sizeof(icon_data);
    icon_data.hWnd = window_;
    icon_data.uID = kTrayIconId;
    icon_data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    icon_data.uCallbackMessage = kTrayCallbackMessage;
    icon_data.hIcon = icon_;
    StringCchCopyW(icon_data.szTip, ARRAYSIZE(icon_data.szTip), L"Voice TSF · 运行中");
    tray_added_ = Shell_NotifyIconW(NIM_ADD, &icon_data) != FALSE;
    return tray_added_;
}

void ManagementWindow::RemoveTrayIcon() {
    if (!tray_added_ || window_ == nullptr) {
        return;
    }
    NOTIFYICONDATAW icon_data = {};
    icon_data.cbSize = sizeof(icon_data);
    icon_data.hWnd = window_;
    icon_data.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &icon_data);
    tray_added_ = false;
}

void ManagementWindow::Show(ManagementPage page) {
    if (window_ == nullptr) {
        return;
    }
    ShowSelectedPage(page);
    Refresh();
    ShowWindow(window_, SW_SHOWNORMAL);
    SetForegroundWindow(window_);
}

void ManagementWindow::Refresh() {
    RefreshRuntime();
    if (selected_page_ == ManagementPage::kVocabulary) {
        RefreshVocabulary();
    } else if (selected_page_ == ManagementPage::kHistory) {
        RefreshHistory();
    } else if (selected_page_ == ManagementPage::kLearning) {
        RefreshLearning();
    }
}

void ManagementWindow::Shutdown() {
    if (window_ != nullptr) {
        KillTimer(window_, kRefreshTimerId);
        RemoveTrayIcon();
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    if (title_font_ != nullptr) {
        DeleteObject(title_font_);
        title_font_ = nullptr;
    }
    if (icon_ != nullptr) {
        DestroyIcon(icon_);
        icon_ = nullptr;
    }
    if (large_icon_ != nullptr) {
        DestroyIcon(large_icon_);
        large_icon_ = nullptr;
    }
}

void ManagementWindow::Layout() {
    if (window_ == nullptr || tabs_ == nullptr) {
        return;
    }
    RECT client = {};
    GetClientRect(window_, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    const int margin = 22;
    MoveWindow(title_, margin, 16, width - margin * 2, 34, TRUE);
    MoveWindow(summary_, margin, 54, width - margin * 2, 24, TRUE);
    MoveWindow(tabs_, margin, 92, width - margin * 2, height - 112, TRUE);

    RECT page = {margin, 92, width - margin, height - 20};
    TabCtrl_AdjustRect(tabs_, FALSE, &page);
    const int page_width = std::max(0L, page.right - page.left);
    const int page_height = std::max(0L, page.bottom - page.top);
    const HWND panels[] = {status_panel_, vocabulary_panel_, history_panel_, learning_panel_};
    for (HWND panel : panels) {
        MoveWindow(panel, page.left, page.top, page_width, page_height, TRUE);
    }

    MoveWindow(status_state_, 20, 20, page_width - 40, 34, TRUE);
    MoveWindow(status_details_, 20, 72, page_width - 40, page_height - 145, TRUE);
    MoveWindow(pause_button_, 20, page_height - 56, 150, 34, TRUE);
    MoveWindow(open_folder_button_, 184, page_height - 56, 150, 34, TRUE);
    MoveWindow(exit_button_, 348, page_height - 56, 150, 34, TRUE);

    MoveWindow(vocabulary_hint_, 12, 12, page_width - 24, 24, TRUE);
    MoveWindow(vocabulary_list_, 12, 44, page_width - 24, page_height - 100, TRUE);
    MoveWindow(edit_vocabulary_button_, 12, page_height - 46, 150, 32, TRUE);
    MoveWindow(refresh_vocabulary_button_, 174, page_height - 46, 90, 32, TRUE);

    MoveWindow(history_hint_, 12, 12, page_width - 24, 24, TRUE);
    MoveWindow(history_list_, 12, 44, page_width - 24, page_height - 100, TRUE);
    MoveWindow(open_history_button_, 12, page_height - 46, 150, 32, TRUE);
    MoveWindow(refresh_history_button_, 174, page_height - 46, 90, 32, TRUE);
    MoveWindow(copy_history_button_, 278, page_height - 46, 150, 32, TRUE);

    MoveWindow(history_details_button_,440,page_height-46,125,32,TRUE);
    MoveWindow(history_capture_button_,577,page_height-46,140,32,TRUE);
    MoveWindow(agent_prompt_button_,12,page_height-88,170,32,TRUE);
    MoveWindow(agent_memories_button_,194,page_height-88,180,32,TRUE);
    MoveWindow(learning_hint_, 12, 12, page_width - 24, 42, TRUE);
    MoveWindow(learning_list_, 12, 58, page_width - 24, std::max(50, page_height - 278), TRUE);
    MoveWindow(learning_evidence_, 12, page_height - 212, page_width - 24, 112, TRUE);
    MoveWindow(learning_toggle_button_, 12, page_height - 46, 115, 32, TRUE);
    MoveWindow(learning_enable_button_, 139, page_height - 46, 100, 32, TRUE);
    MoveWindow(learning_disable_button_, 251, page_height - 46, 80, 32, TRUE);
    MoveWindow(learning_delete_button_, 343, page_height - 46, 80, 32, TRUE);
    MoveWindow(learning_undo_button_, 435, page_height - 46, 160, 32, TRUE);
}

void ManagementWindow::ShowSelectedPage(ManagementPage page) {
    if (static_cast<WPARAM>(page) > static_cast<WPARAM>(ManagementPage::kLearning)) {
        page = ManagementPage::kStatus;
    }
    selected_page_ = page;
    if (tabs_ != nullptr) {
        TabCtrl_SetCurSel(tabs_, static_cast<int>(page));
    }
    ShowWindow(status_panel_, page == ManagementPage::kStatus ? SW_SHOW : SW_HIDE);
    ShowWindow(vocabulary_panel_, page == ManagementPage::kVocabulary ? SW_SHOW : SW_HIDE);
    ShowWindow(history_panel_, page == ManagementPage::kHistory ? SW_SHOW : SW_HIDE);
    ShowWindow(learning_panel_, page == ManagementPage::kLearning ? SW_SHOW : SW_HIDE);
    if (page == ManagementPage::kVocabulary) {
        RefreshVocabulary();
    } else if (page == ManagementPage::kHistory) {
        RefreshHistory();
    } else if (page == ManagementPage::kLearning) {
        RefreshLearning();
    }
}

void ManagementWindow::RefreshRuntime() {
    if (!callbacks_.get_runtime) {
        return;
    }
    const RuntimeSnapshot snapshot = callbacks_.get_runtime();
    const std::wstring phase = PhaseText(snapshot);
    SetWindowTextW(summary_, phase.c_str());
    SetWindowTextW(status_state_, (L"●  " + phase).c_str());
    SetWindowTextW(pause_button_,
                   snapshot.phase == RuntimePhase::kPaused
                       ? L"恢复语音输入"
                       : L"暂停语音输入");

    std::wostringstream details;
    EnableWindow(pause_button_, snapshot.phase != RuntimePhase::kOffline);
    EnableWindow(exit_button_, snapshot.phase != RuntimePhase::kOffline);
    details << (snapshot.phase == RuntimePhase::kOffline ? L"进程状态：离线 / 未响应\r\n"
                                                      : L"进程状态：正常运行\r\n")
            << L"进程 ID：" << snapshot.process_id << L"\r\n"
            << L"服务版本：" << snapshot.build_id << (snapshot.upgrading ? L"（正在安全升级）" : L"") << L"\r\n"
            << L"已连接：" << snapshot.connected_hosts << L"；兼容旧实例：" << snapshot.compatible_old_hosts << L"；待刷新：" << snapshot.refresh_hosts << L"\r\n"
            << L"当前词库：" << snapshot.hotword_count << L" 个热词\r\n\r\n"
            << L"长按右 Alt 开始听写，松开后整理并上屏。\r\n"
            << L"右 Alt + Space 锁定持续录音，Esc 取消。\r\n\r\n"
            << L"配置目录：" << base_directory_.wstring();
    if (!snapshot.last_error.empty()) {
        details << L"\r\n\r\n最近错误：" << snapshot.last_error;
    }
    SetWindowTextW(status_details_, details.str().c_str());

    if (tray_added_) {
        NOTIFYICONDATAW icon_data = {};
        icon_data.cbSize = sizeof(icon_data);
        icon_data.hWnd = window_;
        icon_data.uID = kTrayIconId;
        icon_data.uFlags = NIF_TIP;
        const std::wstring tooltip = L"Voice TSF · " + phase;
        StringCchCopyW(icon_data.szTip,
                       ARRAYSIZE(icon_data.szTip),
                       tooltip.c_str());
        Shell_NotifyIconW(NIM_MODIFY, &icon_data);
    }
}

void ManagementWindow::RefreshVocabulary() {
    if (vocabulary_list_ == nullptr) {
        return;
    }
    ListView_DeleteAllItems(vocabulary_list_);
    Vocabulary vocabulary;
    std::string error;
    if (!vocabulary.Load(vocabulary_path_, &error)) {
        SetWindowTextW(vocabulary_hint_, Utf8ToWide(error).c_str());
        return;
    }
    const auto &entries = vocabulary.Entries();
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const auto &entry = entries[index];
        SetListCell(vocabulary_list_,
                    static_cast<int>(index),
                    0,
                    Utf8ToWide(entry.text));
        SetListCell(vocabulary_list_,
                    static_cast<int>(index),
                    1,
                    JoinAliases(entry.aliases));
        SetListCell(vocabulary_list_,
                    static_cast<int>(index),
                    2,
                    std::to_wstring(entry.weight));
    }
    const std::wstring hint = L"已加载 " + std::to_wstring(entries.size()) +
                              L" 个热词；每次录音开始前都会自动重读。";
    SetWindowTextW(vocabulary_hint_, hint.c_str());
}

void ManagementWindow::RefreshHistory() {
    if (history_list_ == nullptr) { return; }
    ListView_DeleteAllItems(history_list_);
    history_texts_.clear();
    history_sessions_.clear();
    std::wstring history_error;
    std::vector<nlohmann::json> records;
    const auto append_tail = [&](const std::filesystem::path &path) {
        std::ifstream input(path, std::ios::binary);
        if (!input) { return; }
        // Keep work bounded after months of use, and skip a leading partial line.
        constexpr std::streamoff kTailBytes = 512 * 1024;
        input.seekg(0, std::ios::end);
        const std::streamoff size = input.tellg();
        const bool tail_only = size > kTailBytes;
        input.seekg(tail_only ? size - kTailBytes : std::streamoff(0), std::ios::beg);
        std::string line;
        if (tail_only) { std::getline(input, line); }
        while (std::getline(input, line)) {
            try {
                auto record = nlohmann::json::parse(line);
                if (record.is_object()) { records.push_back(std::move(record)); }
            } catch (...) { /* A concurrent append may leave one unfinished line. */ }
        }
    };
    append_tail(history_path_);
    // Drafts are owned by the core alongside its executable/configuration,
    // independently of an optional custom committed-history path.
    const auto drafts_path = base_directory_ / L"drafts.jsonl";
    if (drafts_path != history_path_) { append_tail(drafts_path); }
    try {
        const auto modern=TextHistory::Recent(base_directory_);
        if(!modern.empty())records.clear();
        for(const auto& row:modern){
            records.erase(std::remove_if(records.begin(),records.end(),[&row](const nlohmann::json& old)->bool{return old.contains("sequence")&&old["sequence"].is_number_unsigned()&&std::to_string(old["sequence"].get<std::uint64_t>())==row.session;}),records.end());
            records.push_back({{"session_id",row.session},{"time",row.time},{"app",row.app},{"status",row.status},{"output",row.text}});
        }
        SetWindowTextW(history_capture_button_,TextHistory::Enabled(base_directory_)?L"保存文本：开":L"保存文本：关");
    }catch(const std::exception& e){history_error=L"读取文本历史失败："+Utf8ToWide(e.what());}
    const auto value = [](const nlohmann::json &record, const char *key) -> std::string {
        const auto found = record.find(key);
        return found != record.end() && found->is_string() ? found->get<std::string>() : std::string();
    };
    std::stable_sort(records.begin(), records.end(), [&](const auto &left, const auto &right) {
        if(left.contains("session_id")!=right.contains("session_id"))return left.contains("session_id");
        return value(left, "time") > value(right, "time");
    });
    if (records.size() > 500) { records.resize(500); }
    for (std::size_t index = 0; index < records.size(); ++index) {
        const auto &record = records[index];
        const auto status = value(record, "status");
        const wchar_t *label = status == "draft" ? L"未插入" :
                               status == "unconfirmed" ? L"恢复未确认" :
                               status == "committed" ? L"已输入" :
                               status == "latest_observed" ? L"观察到修改" :
                               status == "session_failed" ? L"失败草稿" :
                               status == "session_cancelled" ? L"已取消" : L"历史记录";
        const auto output = value(record, "output");
        const auto text = Utf8ToWide(output.empty() ? value(record, "raw") : output);
        history_texts_.push_back(text);
        history_sessions_.push_back(value(record,"session_id"));
        const int row = static_cast<int>(index);
        SetListCell(history_list_, row, 0, Utf8ToWide(value(record, "time")));
        SetListCell(history_list_, row, 1, label);
        SetListCell(history_list_, row, 2, Utf8ToWide(value(record, "app")));
        SetListCell(history_list_, row, 3, text);
    }
    const auto hint = records.empty() ? std::wstring(L"还没有语音输入历史或待恢复草稿。") :
        L"最近 " + std::to_wstring(records.size()) + L" 条；仅保存文本和修改。新记录可查看修改过程，历史不会按显示条数删除。";
    SetWindowTextW(history_hint_, history_error.empty()?hint.c_str():history_error.c_str());
    EnableWindow(copy_history_button_, FALSE);
    EnableWindow(history_details_button_,FALSE);
}

void ManagementWindow::ShowHistoryDetails(){
    const int row=ListView_GetNextItem(history_list_,-1,LVNI_SELECTED);
    if(row<0||static_cast<std::size_t>(row)>=history_sessions_.size())return;
    try{ShowDetail(window_,L"文本与修改记录",history_sessions_[row].empty()?L"这是一条旧格式历史，没有保存后续修改。\r\n\r\n"+history_texts_[row]:Utf8ToWide(TextHistory::SessionDetails(base_directory_,history_sessions_[row])));}
    catch(const std::exception& e){MessageBoxW(window_,Utf8ToWide(e.what()).c_str(),L"读取记录失败",MB_OK|MB_ICONERROR);}
}
void ManagementWindow::ShowAgentPrompt(){
    const auto prompt=TextHistory::AgentPrompt(base_directory_,ExecutableDirectory()/L"VoiceTsfHistory.exe");
    const bool copied=CopyText(window_,prompt);
    ShowDetail(window_,copied?L"整理 Prompt（已复制，可贴给本地 Agent）":L"整理 Prompt",prompt);
}
void ManagementWindow::ShowAgentMemories(){
    try{std::wostringstream text;text<<L"导入的 active 术语在下次听写作为热词提示。candidate 仅保存供后续整理。\r\n\r\n";
        for(const auto& item:TextHistory::Memories(base_directory_)){text<<Utf8ToWide(item.value("text",std::string()))<<L"  ["<<Utf8ToWide(item.value("status",std::string()))<<L"]"<<(item.value("status",std::string())=="active"&&!item.value("effective_active",false)?L"（依据已回退，暂停使用）":L"")<<(item.value("origin",std::string())=="user_confirmed"?L"（用户确认）":L"")<<L"\r\n"<<L"范围："<<Utf8ToWide(item["scope"].dump())<<L"\r\n"<<Utf8ToWide(item.value("reason",std::string()))<<L"\r\n\r\n";}
        ShowDetail(window_,L"Agent 整理结果",text.str());}
    catch(const std::exception& e){MessageBoxW(window_,Utf8ToWide(e.what()).c_str(),L"读取整理结果失败",MB_OK|MB_ICONERROR);}
}

void ManagementWindow::CopySelectedHistory() {
    const int row = ListView_GetNextItem(history_list_, -1, LVNI_SELECTED);
    if (row < 0 || static_cast<std::size_t>(row) >= history_texts_.size()) { return; }
    const auto &text = history_texts_[row];
    const auto bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory == nullptr) { return; }
    void *data = GlobalLock(memory);
    if (data == nullptr) { GlobalFree(memory); return; }
    std::memcpy(data, text.c_str(), bytes);
    GlobalUnlock(memory);
    bool copied = false;
    if (OpenClipboard(window_)) {
        if (EmptyClipboard()) { copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr; }
        CloseClipboard();
    }
    if (!copied) { GlobalFree(memory); }
    SetWindowTextW(history_hint_, copied ? L"已复制选中的内容，可粘贴到你选择的输入框。" :
                                         L"剪贴板暂时不可用，请稍后重试。" );
}

void ManagementWindow::RefreshLearning() {
    if (learning_list_ == nullptr || !callbacks_.get_learning) { return; }
    const int selected = ListView_GetNextItem(learning_list_, -1, LVNI_SELECTED);
    const auto selected_id = selected >= 0 && static_cast<std::size_t>(selected) < learning_snapshot_.entries.size()
        ? learning_snapshot_.entries[selected].id : 0;
    const int top = ListView_GetTopIndex(learning_list_);
    learning_snapshot_ = callbacks_.get_learning();
    SendMessageW(learning_list_, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(learning_list_);
    for (std::size_t index = 0; index < learning_snapshot_.entries.size(); ++index) {
        const auto &entry = learning_snapshot_.entries[index];
        const int row = static_cast<int>(index);
        const std::wstring state = entry.disabled ? L"已停用" :
            entry.active ? (entry.manually_enabled ? L"手动热词" : L"自动热词") :
            !learning_snapshot_.enabled ? L"学习已关闭" :
            !entry.automatic_hotword ? L"需确认词边界" : L"等待重复纠错";
        SetListCell(learning_list_, row, 0, Utf8ToWide(entry.before));
        SetListCell(learning_list_, row, 1, Utf8ToWide(entry.after));
        SetListCell(learning_list_, row, 2, std::to_wstring(entry.evidence_count));
        SetListCell(learning_list_, row, 3, state);
        SetListCell(learning_list_, row, 4, entry.evidence.empty() ? L"—" : Utf8ToWide(entry.evidence.back().app));
        if (entry.id == selected_id) {
            ListView_SetItemState(learning_list_, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }
    if (top >= 0 && top < static_cast<int>(learning_snapshot_.entries.size())) {
        ListView_EnsureVisible(learning_list_, top, FALSE);
    }
    SendMessageW(learning_list_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(learning_list_, nullptr, FALSE);
    SetWindowTextW(learning_toggle_button_, learning_snapshot_.enabled ? L"关闭学习" : L"开启学习");
    std::wstring hint = L"局部修订可及时用于当前输入框；记录与学习分别控制。\r\n可复制 Prompt 交给本地 Agent 整理；软件不自动调用文本大模型。";
    if (!learning_snapshot_.last_error.empty()) { hint += L"\r\n" + Utf8ToWide(learning_snapshot_.last_error); }
    SetWindowTextW(learning_hint_, hint.c_str());
    RefreshLearningEvidence();
}

void ManagementWindow::RefreshLearningEvidence() {
    const int row = ListView_GetNextItem(learning_list_, -1, LVNI_SELECTED);
    const bool selected = row >= 0 && static_cast<std::size_t>(row) < learning_snapshot_.entries.size();
    for (HWND button : {learning_enable_button_, learning_disable_button_, learning_delete_button_, learning_undo_button_}) {
        EnableWindow(button, selected);
    }
    if (!selected) { SetWindowTextW(learning_evidence_, L"选择词条查看本机保存的纠错证据。关闭学习也会停止使用这里的热词。"); return; }
    const auto &entry = learning_snapshot_.entries[row];
    std::wostringstream text;
    text << Utf8ToWide(entry.before) << L" → " << Utf8ToWide(entry.after)
         << L"    独立听写证据：" << entry.evidence_count << L"\r\n";
    for (auto evidence = entry.evidence.rbegin(); evidence != entry.evidence.rend(); ++evidence) {
        text << Utf8ToWide(evidence->time) << L"   " << Utf8ToWide(evidence->app) << L"\r\n";
    }
    SetWindowTextW(learning_evidence_, text.str().c_str());
    EnableWindow(learning_undo_button_, !entry.evidence.empty());
}

void ManagementWindow::ShowTrayMenu() {
    if (window_ == nullptr || !callbacks_.get_runtime) {
        return;
    }
    const RuntimeSnapshot snapshot = callbacks_.get_runtime();
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    const std::wstring status = L"Voice TSF · " + std::wstring(PhaseText(snapshot));
    AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, status.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCommandOpen, L"打开管理界面");
    AppendMenuW(menu,
                MF_STRING,
                kCommandPause,
                snapshot.phase == RuntimePhase::kPaused
                    ? L"恢复语音输入"
                    : L"暂停语音输入");
    AppendMenuW(menu, MF_STRING, kCommandVocabulary, L"词库");
    AppendMenuW(menu, MF_STRING, kCommandHistory, L"历史");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCommandExit, L"退出 Voice TSF");

    POINT cursor = {};
    GetCursorPos(&cursor);
    SetForegroundWindow(window_);
    const UINT command = TrackPopupMenu(menu,
                                        TPM_RETURNCMD | TPM_RIGHTBUTTON |
                                            TPM_NONOTIFY,
                                        cursor.x,
                                        cursor.y,
                                        0,
                                        window_,
                                        nullptr);
    DestroyMenu(menu);
    if (command != 0) {
        HandleCommand(command);
    }
}

void ManagementWindow::HandleCommand(UINT command) {
    switch (command) {
    case kCommandOpen:
        Show(ManagementPage::kStatus);
        break;
    case kCommandPause:
        if (callbacks_.get_runtime && callbacks_.set_paused) {
            const RuntimeSnapshot snapshot = callbacks_.get_runtime();
            callbacks_.set_paused(snapshot.phase != RuntimePhase::kPaused);
            RefreshRuntime();
        }
        break;
    case kCommandVocabulary:
        Show(ManagementPage::kVocabulary);
        break;
    case kCommandHistory:
        Show(ManagementPage::kHistory);
        break;
    case kCommandExit:
        if (callbacks_.request_exit) {
            callbacks_.request_exit();
        }
        break;
    case kCommandOpenFolder:
        OpenPath(base_directory_);
        break;
    case kCommandEditVocabulary:
        OpenPath(vocabulary_path_);
        break;
    case kCommandRefreshVocabulary:
        RefreshVocabulary();
        break;
    case kCommandOpenHistory:
        OpenPath(history_path_);
        break;
    case kCommandRefreshHistory:
        RefreshHistory();
        break;
    case kCommandAgentPrompt: ShowAgentPrompt(); break;
    case kCommandAgentMemories: ShowAgentMemories(); break;
    case kCommandHistoryDetails: ShowHistoryDetails(); break;
    case kCommandCaptureToggle:
        try{TextHistory::SetEnabled(base_directory_,!TextHistory::Enabled(base_directory_));RefreshHistory();}
        catch(const std::exception& e){MessageBoxW(window_,Utf8ToWide(e.what()).c_str(),L"无法修改记录设置",MB_OK|MB_ICONERROR);}break;
    case kCommandCopyHistory:
        CopySelectedHistory();
        break;
    case kCommandLearningToggle:
        if (callbacks_.set_learning_enabled) {
            callbacks_.set_learning_enabled(!learning_snapshot_.enabled);
        }
        break;
    case kCommandLearningEnable:
    case kCommandLearningDisable:
    case kCommandLearningDelete:
    case kCommandLearningUndo: {
        const int row = ListView_GetNextItem(learning_list_, -1, LVNI_SELECTED);
        if (row >= 0 && static_cast<std::size_t>(row) < learning_snapshot_.entries.size() &&
            callbacks_.edit_learning) {
            const auto action = command == kCommandLearningEnable ? LearningAction::kEnable :
                                command == kCommandLearningDisable ? LearningAction::kDisable :
                                command == kCommandLearningDelete ? LearningAction::kDelete : LearningAction::kUndo;
            callbacks_.edit_learning(action, learning_snapshot_.entries[row].id);
        }
        break;
    }
    default:
        break;
    }
}

void ManagementWindow::OpenPath(const std::filesystem::path &path) {
    ShellExecuteW(window_,
                  L"open",
                  path.c_str(),
                  nullptr,
                  base_directory_.c_str(),
                  SW_SHOWNORMAL);
}

void ManagementWindow::ApplyFont(HWND control, HFONT font) {
    if (control != nullptr) {
        SendMessageW(control,
                     WM_SETFONT,
                     reinterpret_cast<WPARAM>(font != nullptr ? font : font_),
                     TRUE);
    }
}

HICON ManagementWindow::LoadAppIcon(int width, int height) {
    HICON icon = static_cast<HICON>(LoadImageW(instance_,
                                              MAKEINTRESOURCEW(IDI_VOICE_TSF),
                                              IMAGE_ICON,
                                              width,
                                              height,
                                              LR_DEFAULTCOLOR));
    if (icon != nullptr) {
        return icon;
    }
    return CopyIcon(LoadIconW(nullptr, IDI_APPLICATION));
}

LRESULT CALLBACK ManagementWindow::WindowProc(HWND window,
                                               UINT message,
                                               WPARAM wparam,
                                               LPARAM lparam) {
    auto *self = reinterpret_cast<ManagementWindow *>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        self = static_cast<ManagementWindow *>(create->lpCreateParams);
        if (self != nullptr) {
            self->window_ = window;
            SetWindowLongPtrW(window,
                              GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(self));
        }
    }
    if (self != nullptr) {
        return self->HandleWindowMessage(message, wparam, lparam);
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT ManagementWindow::HandleWindowMessage(UINT message,
                                               WPARAM wparam,
                                               LPARAM lparam) {
    if (message == taskbar_created_message_ && taskbar_created_message_ != 0) {
        tray_added_ = false;
        if (tray_enabled_) { AddTrayIcon(); }
        RefreshRuntime();
        return 0;
    }
    switch (message) {
    case WM_CREATE:
        return CreateControls() ? 0 : -1;
    case WM_SIZE:
        Layout();
        return 0;
    case WM_CLOSE:
        if (tray_enabled_) { ShowWindow(window_, SW_HIDE); }
        else { DestroyWindow(window_); PostQuitMessage(0); }
        return 0;
    case WM_GETMINMAXINFO: {
        auto *limits = reinterpret_cast<MINMAXINFO *>(lparam);
        limits->ptMinTrackSize = {740, 580};
        return 0;
    }
    case WM_COMMAND:
        HandleCommand(LOWORD(wparam));
        return 0;
    case WM_NOTIFY: {
        const auto *notification = reinterpret_cast<const NMHDR *>(lparam);
        if (notification != nullptr && notification->hwndFrom == tabs_ &&
            notification->code == TCN_SELCHANGE) {
            const int selected = TabCtrl_GetCurSel(tabs_);
            if (selected >= 0 && selected <= 3) {
                ShowSelectedPage(static_cast<ManagementPage>(selected));
            }
        }
        if (notification != nullptr && notification->hwndFrom == history_list_ &&
            notification->code == LVN_ITEMCHANGED) {
            EnableWindow(copy_history_button_, ListView_GetNextItem(history_list_, -1, LVNI_SELECTED) >= 0);
            EnableWindow(history_details_button_,ListView_GetNextItem(history_list_,-1,LVNI_SELECTED)>=0);
        }
        if (notification != nullptr && notification->hwndFrom == learning_list_ &&
            notification->code == LVN_ITEMCHANGED) { RefreshLearningEvidence(); }
        return 0;
    }
    case WM_TIMER:
        if (wparam == kRefreshTimerId) {
            RefreshRuntime();
            if (selected_page_ == ManagementPage::kLearning) { RefreshLearning(); }
        }
        return 0;
    case kMessageShowManagement:
        Show(static_cast<ManagementPage>(wparam));
        return 0;
    case kTrayCallbackMessage:
        if (lparam == WM_LBUTTONUP) {
            Show(ManagementPage::kStatus);
        } else if (lparam == WM_RBUTTONUP || lparam == WM_CONTEXTMENU) {
            ShowTrayMenu();
        }
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wparam);
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_NCDESTROY: {
        const HWND old_window = window_;
        SetWindowLongPtrW(old_window, GWLP_USERDATA, 0);
        window_ = nullptr;
        return DefWindowProcW(old_window, message, wparam, lparam);
    }
    default:
        return DefWindowProcW(window_, message, wparam, lparam);
    }
}

} // namespace voice_tsf_poc
