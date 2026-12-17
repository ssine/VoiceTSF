#pragma once

#include "tsf/msctf_compat.h"
#include "ipc/protocol.h"
#include "ipc/observation_pipe.h"

#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Windows SDK 10.0.22621 msctf.h ABI; MinGW omits this interface.
#if defined(__MINGW32__) && !defined(__ITfTextLayoutSink_INTERFACE_DEFINED__)
#define __ITfTextLayoutSink_INTERFACE_DEFINED__
enum TfLayoutCode { TF_LC_CREATE = 0, TF_LC_CHANGE = 1, TF_LC_DESTROY = 2 };
inline constexpr IID IID_ITfTextLayoutSink = {0x2af2d06a,0xdd5b,0x4927,{0xa0,0xb4,0x54,0xf1,0x9c,0x91,0xfa,0xde}};
struct ITfTextLayoutSink : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE OnLayoutChange(ITfContext *, TfLayoutCode, ITfContextView *) = 0;
};
#endif

namespace voice_tsf_poc {
struct PendingCommand {
    CommandHeader header = {};
    std::wstring text;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<bool> cancelled{false};
    std::atomic<bool> completion_started{false};
    HRESULT result = E_ABORT;
    std::uint32_t response_value = 0;
    void Complete(HRESULT value) {
        if (completion_started.exchange(true)) return;
        result = value;
        SetEvent(done);
    }
    ~PendingCommand() { if (done) CloseHandle(done); }
};

enum class EditOperation {
    kBegin,
    kUpdate,
    kCommit,
    kCancel,
};

class VoiceTextService final : public ITfTextInputProcessorEx,
                               public ITfThreadMgrEventSink,
                               public ITfThreadFocusSink,
                               public ITfTextEditSink,
                               public ITfTextLayoutSink,
                               public ITfUIElementSink,
                               public ITfCompositionSink,
                               public ITfDisplayAttributeProvider {
  public:
    VoiceTextService();

    static HRESULT CreateInstance(IUnknown *outer, REFIID iid, void **object);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE Activate(ITfThreadMgr *thread_manager, TfClientId client_id) override;
    HRESULT STDMETHODCALLTYPE ActivateEx(ITfThreadMgr *thread_manager, TfClientId client_id, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE Deactivate() override;

    HRESULT STDMETHODCALLTYPE OnInitDocumentMgr(ITfDocumentMgr *document_manager) override;
    HRESULT STDMETHODCALLTYPE OnUninitDocumentMgr(ITfDocumentMgr *document_manager) override;
    HRESULT STDMETHODCALLTYPE OnSetFocus(ITfDocumentMgr *focused, ITfDocumentMgr *previous) override;
    HRESULT STDMETHODCALLTYPE OnPushContext(ITfContext *context) override;
    HRESULT STDMETHODCALLTYPE OnPopContext(ITfContext *context) override;

    HRESULT STDMETHODCALLTYPE OnSetThreadFocus() override;
    HRESULT STDMETHODCALLTYPE OnKillThreadFocus() override;

    HRESULT STDMETHODCALLTYPE OnEndEdit(ITfContext *context,
                                        TfEditCookie edit_cookie,
                                        ITfEditRecord *edit_record) override;
    HRESULT STDMETHODCALLTYPE OnLayoutChange(ITfContext *, TfLayoutCode, ITfContextView *) override;
    HRESULT STDMETHODCALLTYPE BeginUIElement(DWORD, BOOL *) override;
    HRESULT STDMETHODCALLTYPE UpdateUIElement(DWORD) override;
    HRESULT STDMETHODCALLTYPE EndUIElement(DWORD) override;

    HRESULT STDMETHODCALLTYPE OnCompositionTerminated(TfEditCookie edit_cookie,
                                                      ITfComposition *composition) override;

    HRESULT STDMETHODCALLTYPE EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo **enumerator) override;
    HRESULT STDMETHODCALLTYPE GetDisplayAttributeInfo(REFGUID guid,
                                                      ITfDisplayAttributeInfo **info) override;

    HRESULT ExecuteEditOperation(TfEditCookie edit_cookie,
                                 ITfContext *context,
                                 EditOperation operation,
                                 const std::wstring &text);
    HRESULT ExecuteCheckedEdit(TfEditCookie, ITfContext *, EditOperation,
                               const std::wstring &, std::uint64_t generation,
                               const std::shared_ptr<PendingCommand> &);
    HRESULT SampleAnchor(TfEditCookie, ITfContext *, std::uint64_t generation);

  private:
#ifdef VOICE_TSF_ISOLATED_TEST
    friend struct TsfTestAccess;
#endif
    ~VoiceTextService();

    HRESULT AdviseSinks();
    void UnadviseSinks();
    HRESULT AdviseTextEditSink(ITfContext *context);
    void UnadviseTextEditSink();
    HRESULT RefreshTextEditSink(ITfDocumentMgr *document_manager = nullptr);
    void PublishTextEditEvent(const std::vector<EditEventRange> &ranges);
    HRESULT CreateCommandWindow();
    void DestroyCommandWindow();
    HRESULT StartPipeClient();
    void StopPipeClient();
    void PipeClientLoop();
    void EventClientLoop();
    static unsigned __stdcall EventClientThread(void *);
    void QueueEvent(ServiceEvent event);
    ServiceEvent NewEvent(ServiceEventKind kind) const;
    void ScheduleAnchor();
    void LoseSession(HRESULT reason);
    void ClearCorrectionTracking(ObservationReason reason = ObservationReason::kContextChanged);
    void SampleObservations(TfEditCookie, ITfContext *, bool stable, bool force_checkpoint=false);
    void EndObservation(std::size_t, ObservationReason, bool final_read=false);
    void ObserveEvent(ObservationKind, std::uint64_t, const std::wstring&, const std::wstring&,
                      ObservationReason reason=ObservationReason::kNone, std::uint32_t flags=0);
    static unsigned __stdcall PipeClientThread(void *context);
    HRESULT InitializeDisplayAttribute();

    HRESULT HandleCopyData(const COPYDATASTRUCT &copy_data);
    HRESULT HandleCommand(Command command,
                          const std::wstring &text,
                          std::uint64_t sequence,
                          std::uint32_t target_process_id,
                          const std::shared_ptr<PendingCommand> &pending = {},
                          std::uint64_t expected_window = 0);
    HRESULT GetFocusedContext(Microsoft::WRL::ComPtr<ITfContext> *context);
    HRESULT RequestOperation(ITfContext *context, EditOperation operation, const std::wstring &text,
                             const std::shared_ptr<PendingCommand> &pending = {});
    void CancelActiveComposition();

    HRESULT BeginComposition(TfEditCookie edit_cookie, ITfContext *context);
    HRESULT UpdateComposition(TfEditCookie edit_cookie, ITfContext *context, const std::wstring &text);
    HRESULT CommitComposition(TfEditCookie edit_cookie, ITfContext *context, const std::wstring &text);
    HRESULT CancelComposition(TfEditCookie edit_cookie, ITfContext *context);
    HRESULT SetCompositionText(TfEditCookie edit_cookie, ITfContext *context, const std::wstring &text);
    HRESULT SetDisplayAttribute(TfEditCookie edit_cookie, ITfContext *context, ITfRange *range);
    void ClearDisplayAttribute(TfEditCookie edit_cookie, ITfContext *context, ITfRange *range);
    void ClearCompositionState();

    static LRESULT CALLBACK CommandWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

    volatile LONG ref_count_ = 1;
    Microsoft::WRL::ComPtr<ITfThreadMgr> thread_manager_;
    TfClientId client_id_ = TF_CLIENTID_NULL;
    DWORD thread_manager_sink_cookie_ = TF_INVALID_COOKIE;
    DWORD thread_focus_sink_cookie_ = TF_INVALID_COOKIE;
    DWORD text_edit_sink_cookie_ = TF_INVALID_COOKIE;
    DWORD layout_sink_cookie_ = TF_INVALID_COOKIE;
    DWORD ui_element_sink_cookie_ = TF_INVALID_COOKIE;
    std::vector<DWORD> candidate_ui_;
    Microsoft::WRL::ComPtr<ITfContext> text_edit_sink_context_;
    HWND command_window_ = nullptr;
    bool command_class_acquired_ = false;
    std::atomic<bool> pipe_stop_{false};
    HANDLE pipe_thread_ = nullptr;
    HANDLE pipe_stop_event_ = nullptr;
    HANDLE event_thread_ = nullptr;
    HANDLE event_ready_ = nullptr;
    std::mutex event_mutex_;
    std::deque<ServiceEvent> event_queue_;
    std::deque<std::vector<std::byte>> legacy_events_;
    std::uint64_t instance_id_ = 0, context_token_ = 0, generation_ = 0;
    std::uint64_t event_revision_ = 0;
    bool anchor_pending_ = false, own_edit_ = false, losing_session_ = false;
    HANDLE session_cancel_event_ = nullptr;
    std::wstring initial_text_, owned_text_;
    TF_SELECTIONSTYLE initial_selection_style_ = {};
    struct TrackedText {
        Microsoft::WRL::ComPtr<ITfRange> range;
        std::wstring text;
        std::uint64_t sequence=0,last_change=0;
        bool stable=false;
    };
    std::vector<TrackedText> tracked_;
    ObservationClient observations_;
    bool observation_module_ref_=false;
    std::uint64_t last_terminal_sequence_ = 0;
    EditOperation last_terminal_operation_ = EditOperation::kCancel;
    HRESULT last_terminal_result_ = E_ABORT;
    TfGuidAtom display_attribute_atom_ = TF_INVALID_GUIDATOM;
    std::uint64_t edit_event_sequence_ = 0;

    Microsoft::WRL::ComPtr<ITfContext> composition_context_;
    Microsoft::WRL::ComPtr<ITfComposition> composition_;
    Microsoft::WRL::ComPtr<ITfRange> expected_selection_;
    bool session_active_ = false;
    std::uint64_t active_sequence_ = 0;
};

} // namespace voice_tsf_poc
