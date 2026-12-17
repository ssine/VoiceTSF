#include "ui/management_window.h"

#include <commctrl.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#ifndef VOICE_TSF_MANAGEMENT_TEST
#error Settings test must use an isolated window class.
#endif
using namespace voice_tsf_poc;
namespace {
void Check(bool value, const char *name) {
    if (!value) { std::fprintf(stderr, "FAIL %s\n", name); std::exit(1); }
}
struct FindText { const wchar_t *name; HWND found = nullptr; };
BOOL CALLBACK FindControl(HWND control, LPARAM value) {
    auto *request = reinterpret_cast<FindText *>(value);
    wchar_t text[128] = {};
    GetWindowTextW(control, text, 128);
    if (std::wstring(text) == request->name) { request->found = control; return FALSE; }
    return TRUE;
}
HWND Control(HWND window, const wchar_t *name) {
    FindText request{name};
    EnumChildWindows(window, FindControl, reinterpret_cast<LPARAM>(&request));
    return request.found;
}
void Page(HWND window, int index) {
    const HWND tabs = FindWindowExW(window, nullptr, WC_TABCONTROLW, nullptr);
    Check(tabs != nullptr, "tab control");
    TabCtrl_SetCurSel(tabs, index);
    NMHDR change = {tabs, 1100, TCN_SELCHANGE};
    SendMessageW(window, WM_NOTIFY, 1100, reinterpret_cast<LPARAM>(&change));
}
void Click(HWND window, const wchar_t *name) {
    const HWND button = Control(window, name);
    Check(button != nullptr, "button exists");
    SendMessageW(GetParent(button), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(button), BN_CLICKED),
                 reinterpret_cast<LPARAM>(button));
}
}
int main() {
    const auto root = std::filesystem::temp_directory_path() /
        (L"VoiceTsfSettingsTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root);
    { std::ofstream file(root / "vocabulary.yaml"); file << "hotwords:\n  - text: SyntheticWord\n"; }
    { std::ofstream file(root / "history.jsonl"); file << "{\"time\":\"2026-01-01T01:00:00Z\",\"status\":\"committed\",\"app\":\"test.exe\",\"output\":\"synthetic committed\"}\n"; }
    { std::ofstream file(root / "drafts.jsonl");
      file << "{\"time\":\"2026-01-01T02:00:00Z\",\"status\":\"draft\",\"app\":\"test.exe\",\"output\":\"synthetic draft\"}\n"
              "{\"time\":\"2026-01-01T03:00:00Z\",\"status\":\"unconfirmed\",\"app\":\"test.exe\",\"output\":\"synthetic unconfirmed\"}\n"
              "{ unfinished append"; }
    unsigned paused = 0, exits = 0, toggles = 0, edits = 0;
    ManagementCallbacks callbacks;
    callbacks.get_runtime = [] { RuntimeSnapshot value; value.process_id = GetCurrentProcessId(); return value; };
    callbacks.set_paused = [&](bool value) { Check(value, "pause value"); ++paused; };
    callbacks.request_exit = [&] { ++exits; };
    callbacks.get_learning = [] {
        LearningSnapshot value; LearningEntry entry;
        entry.id = 42; entry.before = "syntheticold"; entry.after = "syntheticnew";
        entry.evidence_count = 1; entry.automatic_hotword = true;
        entry.evidence.push_back({11, "test.exe", "2026-01-01"}); value.entries.push_back(entry);
        return value;
    };
    callbacks.set_learning_enabled = [&](bool value) { Check(!value, "learning toggle value"); ++toggles; };
    callbacks.edit_learning = [&](LearningAction action, std::uint64_t id) {
        Check(action == LearningAction::kEnable && id == 42, "selected learning entry control"); ++edits;
    };
    ManagementWindow management;
    Check(management.Initialize(GetModuleHandleW(nullptr), root, root / "vocabulary.yaml",
                                root / "history.jsonl", callbacks, false), "settings initialize without tray");
    const HWND window = FindWindowW(kManagementWindowClass, nullptr);
    Check(window != nullptr && !IsWindowVisible(window), "test window remains hidden");
    Click(window, L"暂停语音输入");
    Check(paused == 1, "panel forwards pause button");
    Click(window, L"退出语音服务");
    Check(exits == 1, "explicit core exit control");
    Page(window, 3);
    Check(Control(window,L"复制整理 Prompt…")!=nullptr && Control(window,L"查看 Agent 整理结果")!=nullptr,"agent workflow controls exist without modifying clipboard");
    Click(window, L"关闭学习");
    Check(toggles == 1, "learning page forwards toggle");
    const HWND enable = Control(window, L"启用热词");
    const HWND learn_list = FindWindowExW(GetParent(enable), nullptr, WC_LISTVIEWW, nullptr);
    Check(ListView_GetItemCount(learn_list) == 1, "learning snapshot rendered");
    ListView_SetItemState(learn_list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    Click(window, L"启用热词");
    Check(edits == 1, "selected learning button routed");
    Page(window, 2);
    const HWND copy = Control(window, L"复制选中内容");
    const HWND history = FindWindowExW(GetParent(copy), nullptr, WC_LISTVIEWW, nullptr);
    Check(ListView_GetItemCount(history) == 3, "commits and drafts merged; partial JSON ignored");
    wchar_t label[128] = {};
    ListView_GetItemText(history, 0, 1, label, 128);
    Check(std::wstring(label) == L"恢复未确认", "latest unconfirmed draft clearly marked");
    Check(!IsWindowEnabled(copy), "copy requires selection");
    ListView_SetItemState(history, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    Check(IsWindowEnabled(copy), "selected draft can be explicitly copied");
    // Do not click copy: tests must preserve the user's clipboard.
    SendMessageW(window, WM_CLOSE, 0, 0);
    Check(!IsWindow(window) && exits == 1, "closing settings leaves core untouched");
    management.Shutdown();
    std::filesystem::remove_all(root);
    std::puts("PASS isolated settings panel commands, learning selection, draft history, independent close");
    return 0;
}
