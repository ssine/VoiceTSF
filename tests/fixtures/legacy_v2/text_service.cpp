#include "text_service.h"

#include "display_attribute.h"
#include "guids.h"
#include "module.h"
#include "pipe_io.h"

#include <cstddef>
#include <cstring>
#include <new>
#include <memory>
#include <algorithm>
#include <process.h>
#include <inputscope.h>
#include <utility>
#include <vector>

namespace voice_tsf_poc {
namespace {
inline constexpr GUID kInputScopeProperty = {0x1713dd5a,0x68e7,0x4a5b,{0x9a,0xf6,0x59,0x2a,0x59,0x5c,0x77,0x8d}};
inline constexpr IID kCandidateUiIid = {0xea1ea138,0x19df,0x11d7,{0xa6,0xd2,0x00,0x06,0x5b,0x84,0x43,0x5c}};

void Trace(const wchar_t *event, HRESULT result) {
    wchar_t buffer[256] = {};
    wsprintfW(buffer, L"[VoiceTsfPoc] %s hr=0x%08X\n", event, static_cast<unsigned>(result));
    OutputDebugStringW(buffer);
}

struct EditEventBroadcast {
    COPYDATASTRUCT copy_data = {};
    const std::atomic<bool> *stop = nullptr;
};

using PipeDispatch = PendingCommand;

bool ReadRange(ITfRange *range, TfEditCookie cookie, std::wstring *text) {
    if (!range || !text) return false;
    Microsoft::WRL::ComPtr<ITfRange> copy;
    if (FAILED(range->Clone(&copy))) return false;
    text->clear();
    wchar_t buffer[1024];
    for (;;) {
        ULONG read = 0;
        if (FAILED(copy->GetText(cookie, TF_TF_MOVESTART, buffer, 1024, &read))) return false;
        if (text->size() + read > kMaxTextCodeUnits) return false;
        text->append(buffer, read);
        if (!read) return true;
    }
}

bool IsPrivateInput(ITfContext *context, ITfRange *range, TfEditCookie cookie) {
    Microsoft::WRL::ComPtr<ITfProperty> property;
    VARIANT value = {};
    if (FAILED(context->GetProperty(kInputScopeProperty, &property)) || !property ||
        FAILED(property->GetValue(cookie, range, &value))) return false;
    bool private_input = false;
    if (value.vt == VT_UNKNOWN && value.punkVal) {
        Microsoft::WRL::ComPtr<ITfInputScope> scope;
        if (SUCCEEDED(value.punkVal->QueryInterface(IID_PPV_ARGS(&scope)))) {
            InputScope *scopes = nullptr;
            UINT count = 0;
            if (SUCCEEDED(scope->GetInputScopes(&scopes, &count))) {
                for (UINT i = 0; i < count; ++i) if (scopes[i] == IS_PASSWORD) private_input = true;
                CoTaskMemFree(scopes);
            }
        }
    }
    VariantClear(&value);
    return private_input;
}

BOOL CALLBACK BroadcastEditEvent(HWND window, LPARAM parameter) {
    const auto *broadcast = reinterpret_cast<const EditEventBroadcast *>(parameter);
    if (broadcast->stop && broadcast->stop->load()) return FALSE;
    wchar_t class_name[128] = {};
    if (GetClassNameW(window, class_name, ARRAYSIZE(class_name)) == 0 ||
        wcscmp(class_name, kEditEventWindowClass) != 0) {
        return TRUE;
    }

    DWORD_PTR response = FALSE;
    SendMessageTimeoutW(window,
                        WM_COPYDATA,
                        0,
                        reinterpret_cast<LPARAM>(&broadcast->copy_data),
                        SMTO_ABORTIFHUNG | SMTO_BLOCK,
                        50,
                        &response);
    return TRUE;
}

class EditSession final : public ITfEditSession {
  public:
    EditSession(VoiceTextService *service,
                ITfContext *context,
                EditOperation operation,
                std::wstring text, std::uint64_t generation,
                std::shared_ptr<PendingCommand> pending)
        : service_(service), context_(context), operation_(operation), text_(std::move(text)),
          generation_(generation), pending_(std::move(pending)) {
        service_->AddRef();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        *object = nullptr;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_ITfEditSession)) {
            *object = static_cast<ITfEditSession *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const LONG count = InterlockedDecrement(&ref_count_);
        if (count == 0) {
            delete this;
        }
        return static_cast<ULONG>(count);
    }

    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie edit_cookie) override {
        const HRESULT result = service_->ExecuteCheckedEdit(edit_cookie, context_.Get(),
            operation_, text_, generation_, pending_);
        if (pending_) pending_->Complete(result);
        return result;
    }

  private:
    ~EditSession() {
        service_->Release();
    }

    volatile LONG ref_count_ = 1;
    VoiceTextService *service_;
    Microsoft::WRL::ComPtr<ITfContext> context_;
    EditOperation operation_;
    std::wstring text_;
    std::uint64_t generation_;
    std::shared_ptr<PendingCommand> pending_;
};

class AnchorSession final : public ITfEditSession {
  public:
    AnchorSession(VoiceTextService *service, ITfContext *context, std::uint64_t generation)
        : service_(service), context_(context), generation_(generation) { service_->AddRef(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_ITfEditSession) {
            *out = static_cast<ITfEditSession *>(this); AddRef(); return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG n = InterlockedDecrement(&refs_); if (!n) delete this; return n;
    }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override {
        return service_->SampleAnchor(cookie, context_.Get(), generation_);
    }
  private:
    ~AnchorSession() { service_->Release(); }
    LONG refs_ = 1;
    VoiceTextService *service_;
    Microsoft::WRL::ComPtr<ITfContext> context_;
    std::uint64_t generation_;
};

} // namespace

VoiceTextService::VoiceTextService() {
    static std::atomic<std::uint64_t> next{1};
    instance_id_ = (GetTickCount64() << 20) ^ (static_cast<std::uint64_t>(GetCurrentProcessId()) << 4) ^ next++;
    ModuleAddRef();
}

VoiceTextService::~VoiceTextService() {
    Deactivate();
    ModuleRelease();
}

HRESULT VoiceTextService::CreateInstance(IUnknown *outer, REFIID iid, void **object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (outer != nullptr) {
        return CLASS_E_NOAGGREGATION;
    }
    auto *service = new (std::nothrow) VoiceTextService();
    if (service == nullptr) {
        return E_OUTOFMEMORY;
    }
    const HRESULT result = service->QueryInterface(iid, object);
    service->Release();
    return result;
}

HRESULT VoiceTextService::QueryInterface(REFIID iid, void **object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_ITfTextInputProcessor) ||
        IsEqualIID(iid, IID_ITfTextInputProcessorEx)) {
        *object = static_cast<ITfTextInputProcessorEx *>(this);
    } else if (IsEqualIID(iid, IID_ITfThreadMgrEventSink)) {
        *object = static_cast<ITfThreadMgrEventSink *>(this);
    } else if (IsEqualIID(iid, IID_ITfThreadFocusSink)) {
        *object = static_cast<ITfThreadFocusSink *>(this);
    } else if (IsEqualIID(iid, IID_ITfTextEditSink)) {
        *object = static_cast<ITfTextEditSink *>(this);
    } else if (IsEqualIID(iid, IID_ITfTextLayoutSink)) {
        *object = static_cast<ITfTextLayoutSink *>(this);
    } else if (IsEqualIID(iid, IID_ITfUIElementSink)) {
        *object = static_cast<ITfUIElementSink *>(this);
    } else if (IsEqualIID(iid, IID_ITfCompositionSink)) {
        *object = static_cast<ITfCompositionSink *>(this);
    } else if (IsEqualIID(iid, IID_ITfDisplayAttributeProvider)) {
        *object = static_cast<ITfDisplayAttributeProvider *>(this);
    }
    if (*object == nullptr) {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

ULONG VoiceTextService::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
}

ULONG VoiceTextService::Release() {
    const LONG count = InterlockedDecrement(&ref_count_);
    if (count == 0) {
        delete this;
    }
    return static_cast<ULONG>(count);
}

HRESULT VoiceTextService::Activate(ITfThreadMgr *thread_manager, TfClientId client_id) {
    return ActivateEx(thread_manager, client_id, 0);
}

HRESULT VoiceTextService::ActivateEx(ITfThreadMgr *thread_manager, TfClientId client_id, DWORD flags) {
    if (flags & TF_TMAE_SECUREMODE) return E_ACCESSDENIED;
    if (thread_manager == nullptr || client_id == TF_CLIENTID_NULL) {
        return E_INVALIDARG;
    }
    if (thread_manager_ != nullptr) {
        return S_FALSE;
    }
    thread_manager_ = thread_manager;
    client_id_ = client_id;

    HRESULT result = AdviseSinks();
    if (SUCCEEDED(result)) {
        result = InitializeDisplayAttribute();
    }
    if (SUCCEEDED(result)) {
        result = CreateCommandWindow();
    }
    if (SUCCEEDED(result)) {
        result = StartPipeClient();
    }
    if (FAILED(result)) {
        Trace(L"activate-failed", result);
        Deactivate();
        return result;
    }
    const HRESULT edit_sink_result = RefreshTextEditSink();
    if (FAILED(edit_sink_result)) {
        Trace(L"advise-text-edit-sink", edit_sink_result);
    }
    Trace(L"activate", S_OK);
    return S_OK;
}

HRESULT VoiceTextService::Deactivate() {
    if (thread_manager_ == nullptr) {
        return S_OK;
    }
    CancelActiveComposition();
    ClearCorrectionTracking();
    UnadviseTextEditSink();
    StopPipeClient();
    DestroyCommandWindow();
    UnadviseSinks();
    ClearCompositionState();
    ++generation_;
    client_id_ = TF_CLIENTID_NULL;
    thread_manager_.Reset();
    Trace(L"deactivate", S_OK);
    return S_OK;
}

HRESULT VoiceTextService::AdviseSinks() {
    Microsoft::WRL::ComPtr<ITfSource> source;
    HRESULT result = thread_manager_.As(&source);
    if (FAILED(result)) {
        return result;
    }
    result = source->AdviseSink(IID_ITfThreadMgrEventSink,
                                static_cast<ITfThreadMgrEventSink *>(this),
                                &thread_manager_sink_cookie_);
    if (FAILED(result)) {
        return result;
    }
    result = source->AdviseSink(IID_ITfThreadFocusSink,
                                static_cast<ITfThreadFocusSink *>(this),
                                &thread_focus_sink_cookie_);
    if (FAILED(result)) {
        source->UnadviseSink(thread_manager_sink_cookie_);
        thread_manager_sink_cookie_ = TF_INVALID_COOKIE;
    }
    if (SUCCEEDED(result)) source->AdviseSink(IID_ITfUIElementSink,
        static_cast<ITfUIElementSink *>(this), &ui_element_sink_cookie_);
    return result;
}

void VoiceTextService::UnadviseSinks() {
    Microsoft::WRL::ComPtr<ITfSource> source;
    if (thread_manager_ == nullptr || FAILED(thread_manager_.As(&source))) {
        thread_manager_sink_cookie_ = TF_INVALID_COOKIE;
        thread_focus_sink_cookie_ = TF_INVALID_COOKIE;
        return;
    }
    if (thread_focus_sink_cookie_ != TF_INVALID_COOKIE) {
        source->UnadviseSink(thread_focus_sink_cookie_);
        thread_focus_sink_cookie_ = TF_INVALID_COOKIE;
    }
    if (ui_element_sink_cookie_ != TF_INVALID_COOKIE) {
        source->UnadviseSink(ui_element_sink_cookie_);
        ui_element_sink_cookie_ = TF_INVALID_COOKIE;
    }
    candidate_ui_.clear();
    if (thread_manager_sink_cookie_ != TF_INVALID_COOKIE) {
        source->UnadviseSink(thread_manager_sink_cookie_);
        thread_manager_sink_cookie_ = TF_INVALID_COOKIE;
    }
}

HRESULT VoiceTextService::AdviseTextEditSink(ITfContext *context) {
    if (context == text_edit_sink_context_.Get() && text_edit_sink_cookie_ != TF_INVALID_COOKIE) {
        return S_OK;
    }
    ClearCorrectionTracking();
    UnadviseTextEditSink();
    if (context == nullptr) {
        return S_OK;
    }

    Microsoft::WRL::ComPtr<ITfSource> source;
    HRESULT result = context->QueryInterface(IID_PPV_ARGS(&source));
    if (FAILED(result)) {
        return result;
    }
    result = source->AdviseSink(IID_ITfTextEditSink,
                                static_cast<ITfTextEditSink *>(this),
                                &text_edit_sink_cookie_);
    if (SUCCEEDED(result)) {
        text_edit_sink_context_ = context;
        ++context_token_;
        source->AdviseSink(IID_ITfTextLayoutSink, static_cast<ITfTextLayoutSink *>(this), &layout_sink_cookie_);
    } else {
        text_edit_sink_cookie_ = TF_INVALID_COOKIE;
    }
    return result;
}

void VoiceTextService::UnadviseTextEditSink() {
    if (text_edit_sink_context_ != nullptr && text_edit_sink_cookie_ != TF_INVALID_COOKIE) {
        Microsoft::WRL::ComPtr<ITfSource> source;
        if (SUCCEEDED(text_edit_sink_context_.As(&source))) {
            source->UnadviseSink(text_edit_sink_cookie_);
            if (layout_sink_cookie_ != TF_INVALID_COOKIE) source->UnadviseSink(layout_sink_cookie_);
        }
    }
    text_edit_sink_cookie_ = TF_INVALID_COOKIE;
    layout_sink_cookie_ = TF_INVALID_COOKIE;
    text_edit_sink_context_.Reset();
}

HRESULT VoiceTextService::RefreshTextEditSink(ITfDocumentMgr *document_manager) {
    Microsoft::WRL::ComPtr<ITfDocumentMgr> focused_document;
    if (document_manager != nullptr) {
        focused_document = document_manager;
    } else if (thread_manager_ != nullptr) {
        const HRESULT focus_result = thread_manager_->GetFocus(&focused_document);
        if (FAILED(focus_result)) {
            UnadviseTextEditSink();
            return focus_result;
        }
    }

    if (focused_document == nullptr) {
        UnadviseTextEditSink();
        return S_OK;
    }

    Microsoft::WRL::ComPtr<ITfContext> context;
    const HRESULT result = focused_document->GetTop(&context);
    if (FAILED(result) || context == nullptr) {
        UnadviseTextEditSink();
        return FAILED(result) ? result : S_OK;
    }
    return AdviseTextEditSink(context.Get());
}

void VoiceTextService::PublishTextEditEvent(const std::vector<EditEventRange> &ranges) {
    if (ranges.empty()) {
        return;
    }

    const std::size_t payload_size = sizeof(EditEventHeader) +
                                     ranges.size() * sizeof(EditEventRange);
    std::vector<std::byte> payload(payload_size);
    EditEventHeader header = {};
    header.version = kProtocolVersion;
    header.process_id = GetCurrentProcessId();
    header.thread_id = GetCurrentThreadId();
    header.range_count = static_cast<std::uint32_t>(ranges.size());
    header.sequence = ++edit_event_sequence_;
    header.flags = session_active_ ? static_cast<std::uint32_t>(kEditEventCompositionActive) : 0u;
    std::memcpy(payload.data(), &header, sizeof(header));
    std::memcpy(payload.data() + sizeof(header),
                ranges.data(),
                ranges.size() * sizeof(EditEventRange));

    {
        std::lock_guard<std::mutex> lock(event_mutex_);
        if (legacy_events_.size() >= 8) legacy_events_.pop_front();
        legacy_events_.push_back(std::move(payload));
    }
    if (event_ready_) SetEvent(event_ready_);
}

HRESULT VoiceTextService::InitializeDisplayAttribute() {
    Microsoft::WRL::ComPtr<ITfCategoryMgr> category_manager;
    HRESULT result = CoCreateInstance(CLSID_TF_CategoryMgr,
                                      nullptr,
                                      CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&category_manager));
    if (FAILED(result)) {
        return result;
    }
    return category_manager->RegisterGUID(kDisplayAttributeGuid, &display_attribute_atom_);
}

HRESULT VoiceTextService::CreateCommandWindow() {
    WNDCLASSEXW window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = CommandWindowProc;
    window_class.hInstance = g_module_instance;
    window_class.lpszClassName = kCommandWindowClass;
    if (RegisterClassExW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    command_window_ = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                      kCommandWindowClass,
                                      L"",
                                      WS_POPUP,
                                      0,
                                      0,
                                      0,
                                      0,
                                      nullptr,
                                      nullptr,
                                      g_module_instance,
                                      this);
    return command_window_ == nullptr ? HRESULT_FROM_WIN32(GetLastError()) : S_OK;
}

void VoiceTextService::DestroyCommandWindow() {
    if (command_window_ != nullptr) {
        DestroyWindow(command_window_);
        command_window_ = nullptr;
    }
}

HRESULT VoiceTextService::StartPipeClient() {
    if (pipe_thread_ != nullptr) return S_FALSE;
    pipe_stop_.store(false);
    pipe_stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!pipe_stop_event_) return E_FAIL;
    event_ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_ready_) { CloseHandle(pipe_stop_event_); pipe_stop_event_ = nullptr; return E_FAIL; }
    pipe_thread_ = reinterpret_cast<HANDLE>(
        _beginthreadex(nullptr, 0, PipeClientThread, this, 0, nullptr));
    if (!pipe_thread_) {
        CloseHandle(event_ready_); event_ready_ = nullptr;
        CloseHandle(pipe_stop_event_);
        pipe_stop_event_ = nullptr;
        return E_FAIL;
    }
    event_thread_ = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, EventClientThread, this, 0, nullptr));
    if (!event_thread_) { StopPipeClient(); return E_FAIL; }
    return S_OK;
}

void VoiceTextService::StopPipeClient() {
    pipe_stop_.store(true);
    if (!pipe_thread_) return;
    SetEvent(pipe_stop_event_);
    // The worker only waits on cancellable I/O/events, never on the UI.
    // Keep its owner alive until cancelled operations have completed.
    WaitForSingleObject(pipe_thread_, INFINITE);
    if (event_thread_) { WaitForSingleObject(event_thread_, INFINITE); CloseHandle(event_thread_); }
    event_thread_ = nullptr;
    CloseHandle(pipe_thread_);
    CloseHandle(pipe_stop_event_);
    pipe_thread_ = nullptr;
    pipe_stop_event_ = nullptr;
    CloseHandle(event_ready_); event_ready_ = nullptr;
    { std::lock_guard<std::mutex> lock(event_mutex_); event_queue_.clear(); legacy_events_.clear(); }
    MSG message = {};
    while (PeekMessageW(&message, command_window_, kPipeDispatchMessage,
                        kPipeDispatchMessage, PM_REMOVE)) {
        delete reinterpret_cast<std::shared_ptr<PipeDispatch> *>(message.lParam);
    }
}

unsigned __stdcall VoiceTextService::PipeClientThread(void *context) {
    static_cast<VoiceTextService *>(context)->PipeClientLoop();
    return 0;
}

void VoiceTextService::PipeClientLoop() {
    const DWORD process_id = GetCurrentProcessId();
    const DWORD thread_id = GetWindowThreadProcessId(command_window_, nullptr);
    std::vector<std::byte> buffer(sizeof(CommandHeader) +
        static_cast<std::size_t>(kMaxTextCodeUnits) * sizeof(wchar_t));
    DWORD backoff = 250;
    while (!pipe_stop_.load()) {
        HANDLE pipe = CreateFileW(kCommandPipeName, GENERIC_READ | GENERIC_WRITE,
                                  0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            // WaitNamedPipe returns immediately when the server does not exist.
            if (WaitForSingleObject(pipe_stop_event_, backoff) != WAIT_TIMEOUT) break;
            backoff = std::min<DWORD>(backoff * 2, 2000);
            continue;
        }
        DWORD read_mode = PIPE_READMODE_MESSAGE;
        if (!SetNamedPipeHandleState(pipe, &read_mode, nullptr, nullptr)) {
            CloseHandle(pipe);
            if (WaitForSingleObject(pipe_stop_event_, backoff) != WAIT_TIMEOUT) break;
            continue;
        }
        PipeHello hello = {kPipeHelloMagic, kProtocolVersion, process_id, thread_id, instance_id_};
        DWORD written = 0;
        if (!PipeTransfer(pipe, pipe_stop_event_, true, &hello, sizeof(hello),
                          &written, 2000) || written != sizeof(hello)) {
            CloseHandle(pipe);
            if (WaitForSingleObject(pipe_stop_event_, backoff) != WAIT_TIMEOUT) break;
            continue;
        }
        backoff = 250;
        while (!pipe_stop_.load()) {
            DWORD bytes_read = 0;
            if (!PipeTransfer(pipe, pipe_stop_event_, false, buffer.data(),
                              static_cast<DWORD>(buffer.size()), &bytes_read, INFINITE) ||
                bytes_read < sizeof(CommandHeader)) break;
            auto dispatch = std::make_shared<PipeDispatch>();
            std::memcpy(&dispatch->header, buffer.data(), sizeof(CommandHeader));
            const std::size_t expected = sizeof(CommandHeader) +
                static_cast<std::size_t>(dispatch->header.text_code_units) * sizeof(wchar_t);
            HRESULT result = E_INVALIDARG;
            if (dispatch->done && dispatch->header.version == kProtocolVersion &&
                dispatch->header.text_code_units <= kMaxTextCodeUnits && bytes_read == expected) {
                dispatch->text.assign(reinterpret_cast<const wchar_t *>(
                    buffer.data() + sizeof(CommandHeader)), dispatch->header.text_code_units);
                auto *message = new std::shared_ptr<PipeDispatch>(dispatch);
                if (PostMessageW(command_window_, kPipeDispatchMessage, 0,
                                 reinterpret_cast<LPARAM>(message))) {
                    HANDLE events[] = {pipe_stop_event_, dispatch->done};
                    const DWORD deadline = dispatch->header.command == static_cast<std::uint32_t>(Command::kPing) ? 1500 : 4000;
                    if (WaitForMultipleObjects(2, events, FALSE, deadline) == WAIT_OBJECT_0 + 1) {
                        result = dispatch->result;
                    } else {
                        dispatch->cancelled.store(true);
                        HANDLE gate = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                            SessionCancelEventName(instance_id_, dispatch->header.sequence).c_str());
                        if (gate) { SetEvent(gate); CloseHandle(gate); }
                        // Close the connection on a timeout: no later commands may
                        // overtake an edit that the UI has already started.
                        break;
                    }
                } else {
                    delete message;
                    result = HRESULT_FROM_WIN32(GetLastError());
                }
            }
            PipeResponse response = {kPipeResponseMagic, kProtocolVersion,
                                     static_cast<std::int32_t>(result), 0};
            if (!PipeTransfer(pipe, pipe_stop_event_, true, &response, sizeof(response),
                              &written, 2000) || written != sizeof(response)) break;
        }
        CloseHandle(pipe);
        if (!pipe_stop_.load()) PostMessageW(command_window_, kPipeLostMessage, 0, 0);
        if (WaitForSingleObject(pipe_stop_event_, backoff) != WAIT_TIMEOUT) break;
    }
}

unsigned __stdcall VoiceTextService::EventClientThread(void *context) {
    static_cast<VoiceTextService *>(context)->EventClientLoop(); return 0;
}

void VoiceTextService::QueueEvent(ServiceEvent event) {
    event.revision = ++event_revision_;
    event.sampled_ms = GetTickCount64();
    event.before_units = static_cast<std::uint32_t>(event.before.size());
    event.after_units = static_cast<std::uint32_t>(event.after.size());
    if (event.before_units > kMaxTextCodeUnits || event.after_units > kMaxTextCodeUnits) return;
    std::lock_guard<std::mutex> lock(event_mutex_);
    if (event.kind == ServiceEventKind::kCaret) {
        event_queue_.erase(std::remove_if(event_queue_.begin(), event_queue_.end(),
            [](const auto &e) { return e.kind == ServiceEventKind::kCaret; }), event_queue_.end());
    } else if (event.kind == ServiceEventKind::kEditApplied || event.kind == ServiceEventKind::kSessionLost) {
        // Applied events are observations; the authoritative ACK has its own
        // command channel. Repeated updates must not fill the control queue.
        event_queue_.erase(std::remove_if(event_queue_.begin(), event_queue_.end(),
            [&event](const auto &queued) {
                if (queued.kind != event.kind || queued.sequence != event.sequence ||
                    queued.generation != event.generation || queued.context_token != event.context_token)
                    return false;
                if (event.kind == ServiceEventKind::kEditApplied) return queued.command == event.command;
                event.flags |= queued.flags;
                return true;
            }), event_queue_.end());
    }
    const auto priority = [](ServiceEventKind kind) {
        switch (kind) {
        case ServiceEventKind::kCaret: return 0;
        case ServiceEventKind::kEditApplied: return 1;
        case ServiceEventKind::kUserCorrection: return 2;
        case ServiceEventKind::kSessionLost: return 3;
        }
        return 0;
    };
    // Never let observations evict session loss. If all entries are loss
    // controls, only an older session's control may give way to another loss.
    if (event_queue_.size() >= 16) {
        auto victim = event_queue_.end();
        for (auto it = event_queue_.begin(); it != event_queue_.end(); ++it) {
            if (it->kind == ServiceEventKind::kSessionLost || priority(it->kind) > priority(event.kind)) continue;
            if (victim == event_queue_.end() || priority(it->kind) < priority(victim->kind)) victim = it;
        }
        if (victim == event_queue_.end() && event.kind == ServiceEventKind::kSessionLost) {
            victim = std::find_if(event_queue_.begin(), event_queue_.end(), [this](const auto &queued) {
                return queued.sequence != active_sequence_ || queued.generation != generation_;
            });
        }
        if (victim == event_queue_.end()) return;
        event_queue_.erase(victim);
    }
    event_queue_.push_back(std::move(event));
    if (event_ready_) SetEvent(event_ready_);
}

ServiceEvent VoiceTextService::NewEvent(ServiceEventKind kind) const {
    ServiceEvent event;
    event.kind = kind; event.process_id = GetCurrentProcessId();
    event.thread_id = GetWindowThreadProcessId(command_window_, nullptr);
    event.instance_id = instance_id_; event.sequence = active_sequence_;
    event.context_token = context_token_; event.generation = generation_;
    return event;
}

void VoiceTextService::EventClientLoop() {
    const auto broadcast_legacy = [this] {
        std::vector<std::byte> payload;
        {
            std::lock_guard<std::mutex> lock(event_mutex_);
            if (legacy_events_.empty()) return false;
            payload = std::move(legacy_events_.front()); legacy_events_.pop_front();
        }
        EditEventBroadcast broadcast;
        broadcast.stop = &pipe_stop_;
        broadcast.copy_data.dwData = kEditEventCopyDataMagic;
        broadcast.copy_data.cbData = static_cast<DWORD>(payload.size());
        broadcast.copy_data.lpData = payload.data();
        EnumWindows(BroadcastEditEvent, reinterpret_cast<LPARAM>(&broadcast));
        return true;
    };
    while (!pipe_stop_.load()) {
        broadcast_legacy();
        HANDLE pipe = CreateFileW(kEventPipeName, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(pipe_stop_event_, 500) != WAIT_TIMEOUT) break;
            continue;
        }
        PipeHello hello = {kPipeHelloMagic, kProtocolVersion, GetCurrentProcessId(),
            GetWindowThreadProcessId(command_window_, nullptr), instance_id_};
        DWORD written = 0;
        bool connected = PipeTransfer(pipe, pipe_stop_event_, true, &hello, sizeof(hello), &written, 1000);
        while (connected && !pipe_stop_.load()) {
            const bool broadcasted = broadcast_legacy();
            ServiceEvent event;
            bool available = false;
            {
                std::lock_guard<std::mutex> lock(event_mutex_);
                if (!event_queue_.empty()) { event = std::move(event_queue_.front()); event_queue_.pop_front(); available = true; }
            }
            if (!available) {
                if (broadcasted) continue;
                HANDLE waits[] = {pipe_stop_event_, event_ready_};
                if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
                continue;
            }
            std::vector<std::byte> payload(sizeof(ServiceEventHeader) + 2 * (event.before.size() + event.after.size()));
            std::memcpy(payload.data(), static_cast<const ServiceEventHeader *>(&event), sizeof(ServiceEventHeader));
            std::memcpy(payload.data() + sizeof(ServiceEventHeader), event.before.data(), event.before.size() * 2);
            std::memcpy(payload.data() + sizeof(ServiceEventHeader) + event.before.size() * 2, event.after.data(), event.after.size() * 2);
            connected = PipeTransfer(pipe, pipe_stop_event_, true, payload.data(),
                static_cast<DWORD>(payload.size()), &written, 1000);
        }
        CloseHandle(pipe);
    }
}

LRESULT CALLBACK VoiceTextService::CommandWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto *service = reinterpret_cast<VoiceTextService *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        service = static_cast<VoiceTextService *>(create->lpCreateParams);
        if (service != nullptr) {
            service->AddRef();
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(service));
        }
    }
    if (message == WM_COPYDATA && service != nullptr) {
        const auto *copy_data = reinterpret_cast<const COPYDATASTRUCT *>(lparam);
        if (copy_data == nullptr) {
            return FALSE;
        }
        const HRESULT result = service->HandleCopyData(*copy_data);
        if (result == S_OK) {
            return TRUE;
        }
        return static_cast<LRESULT>(kCommandRejectedPrefix |
                                    static_cast<std::uint32_t>(result));
    }
    if (message == kPipeDispatchMessage) {
        std::unique_ptr<std::shared_ptr<PipeDispatch>> owner(
            reinterpret_cast<std::shared_ptr<PipeDispatch> *>(lparam));
        if (!owner || !*owner) return 0;
        const auto &dispatch = *owner;
        if (service && !service->pipe_stop_.load() && !dispatch->cancelled.load()) {
            const HRESULT result = service->HandleCommand(
                static_cast<Command>(dispatch->header.command), dispatch->text,
                dispatch->header.sequence, dispatch->header.reserved, dispatch,
                dispatch->header.expected_foreground_window);
            if (result != E_PENDING) dispatch->Complete(result);
        } else {
            dispatch->Complete(E_ABORT);
        }
        return 0;
    }
    if (service && message == kPipeLostMessage) { service->LoseSession(TF_E_DISCONNECTED); return 0; }
    if (service && message == kSampleAnchorMessage) {
        service->anchor_pending_ = false;
        auto context = service->composition_context_;
        if (context && service->session_active_) {
            auto *sample = new (std::nothrow) AnchorSession(service, context.Get(), service->generation_);
            if (sample) {
                HRESULT ignored = E_FAIL;
                context->RequestEditSession(service->client_id_, sample, TF_ES_ASYNC | TF_ES_READ, &ignored);
                sample->Release();
            }
        }
        return 0;
    }
    if (service && message == WM_TIMER && wparam == 0x508) {
        KillTimer(window, 0x508);
        auto context = service->correction_context_;
        if (context && !service->session_active_) {
            auto *sample = new (std::nothrow) AnchorSession(service, context.Get(), service->generation_);
            if (sample) {
                HRESULT ignored = E_FAIL;
                context->RequestEditSession(service->client_id_, sample, TF_ES_ASYNC | TF_ES_READ, &ignored);
                sample->Release();
            }
        }
        return 0;
    }
    if (service && message == WM_TIMER && wparam == 0x509) {
        service->ClearCorrectionTracking(); return 0;
    }
    if (message == WM_NCDESTROY && service != nullptr) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        service->Release();
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

HRESULT VoiceTextService::HandleCopyData(const COPYDATASTRUCT &copy_data) {
    if (copy_data.dwData != kCopyDataMagic || copy_data.lpData == nullptr ||
        copy_data.cbData < sizeof(CommandHeader)) {
        return E_INVALIDARG;
    }
    CommandHeader header = {};
    std::memcpy(&header, copy_data.lpData, sizeof(header));
    if (header.version != kProtocolVersion || header.text_code_units > kMaxTextCodeUnits) {
        return E_INVALIDARG;
    }
    const std::size_t expected = sizeof(CommandHeader) +
                                 static_cast<std::size_t>(header.text_code_units) * sizeof(wchar_t);
    if (expected != copy_data.cbData) {
        return E_INVALIDARG;
    }
    const auto *text_begin = reinterpret_cast<const wchar_t *>(
        static_cast<const std::byte *>(copy_data.lpData) + sizeof(CommandHeader));
    const std::wstring text(text_begin, text_begin + header.text_code_units);
    return HandleCommand(static_cast<Command>(header.command),
                         text,
                         header.sequence,
                         header.reserved, {}, header.expected_foreground_window);
}

HRESULT VoiceTextService::HandleCommand(Command command,
                                        const std::wstring &text,
                                        std::uint64_t sequence,
                                        std::uint32_t target_process_id,
                                        const std::shared_ptr<PendingCommand> &pending,
                                        std::uint64_t expected_window) {
    if (command == Command::kPing) {
        return S_OK;
    }
    if (thread_manager_ == nullptr) {
        return E_UNEXPECTED;
    }

    BOOL has_thread_focus = FALSE;
    const HRESULT focus_result = thread_manager_->IsThreadFocus(&has_thread_focus);
    if (FAILED(focus_result)) {
        return focus_result;
    }

    if (command == Command::kBegin) {
        const bool is_target_process = target_process_id != 0 &&
                                       target_process_id == GetCurrentProcessId();
        DWORD foreground_process_id = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &foreground_process_id);
        if (!is_target_process || foreground_process_id != GetCurrentProcessId() || !has_thread_focus ||
            (expected_window && reinterpret_cast<std::uint64_t>(GetForegroundWindow()) != expected_window)) {
            return S_FALSE;
        }
        if (session_active_) {
            return TF_E_LOCKED;
        }
        Microsoft::WRL::ComPtr<ITfContext> context;
        HRESULT result = GetFocusedContext(&context);
        if (FAILED(result)) {
            return result;
        }
        result = AdviseTextEditSink(context.Get());
        if (FAILED(result)) return result;
        active_sequence_ = sequence;
        ++generation_;
        losing_session_ = false;
        ClearCorrectionTracking();
        if (session_cancel_event_) CloseHandle(session_cancel_event_);
        session_cancel_event_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE,
            SessionCancelEventName(instance_id_, sequence).c_str());
        if (!session_cancel_event_ && pending) return E_ACCESSDENIED;
        return RequestOperation(context.Get(), EditOperation::kBegin, L"", pending);
    }

    if (!session_active_ || composition_context_ == nullptr) {
        if (command == Command::kCancel && sequence == last_terminal_sequence_ &&
            last_terminal_operation_ == EditOperation::kCancel) return last_terminal_result_;
        if (command == Command::kCancel) return E_ABORT;
        return S_FALSE;
    }
    if (sequence != active_sequence_) {
        return S_FALSE;
    }
    if (command != Command::kCancel && target_process_id != GetCurrentProcessId()) {
        CancelActiveComposition();
        return S_FALSE;
    }
    if (!has_thread_focus && command != Command::kCancel) {
        CancelActiveComposition();
        return S_FALSE;
    }

    switch (command) {
    case Command::kUpdate:
        return RequestOperation(composition_context_.Get(), EditOperation::kUpdate, text, pending);
    case Command::kCommit:
        return RequestOperation(composition_context_.Get(), EditOperation::kCommit, text, pending);
    case Command::kCancel:
        return RequestOperation(composition_context_.Get(), EditOperation::kCancel, L"", pending);
    default:
        return E_INVALIDARG;
    }
}

HRESULT VoiceTextService::GetFocusedContext(Microsoft::WRL::ComPtr<ITfContext> *context) {
    if (context == nullptr) {
        return E_POINTER;
    }
    context->Reset();
    Microsoft::WRL::ComPtr<ITfDocumentMgr> document_manager;
    HRESULT result = thread_manager_->GetFocus(&document_manager);
    if (FAILED(result)) {
        return result;
    }
    if (document_manager == nullptr) {
        return TF_E_DISCONNECTED;
    }
    return document_manager->GetTop(context->ReleaseAndGetAddressOf());
}

HRESULT VoiceTextService::RequestOperation(ITfContext *context,
                                           EditOperation operation,
                                           const std::wstring &text,
                                           const std::shared_ptr<PendingCommand> &pending) {
    if (context == nullptr || client_id_ == TF_CLIENTID_NULL) {
        return E_INVALIDARG;
    }
    auto *edit_session = new (std::nothrow) EditSession(this, context, operation, text, generation_, pending);
    if (edit_session == nullptr) {
        return E_OUTOFMEMORY;
    }
    HRESULT edit_result = E_FAIL;
    HRESULT result = context->RequestEditSession(client_id_,
                                                 edit_session,
                                                 TF_ES_SYNC | TF_ES_READWRITE,
                                                 &edit_result);
    if (result == TF_E_SYNCHRONOUS) {
        edit_result = E_PENDING;
        result = context->RequestEditSession(client_id_,
                                             edit_session,
                                             TF_ES_ASYNC | TF_ES_READWRITE,
                                             &edit_result);
    }
    edit_session->Release();
    if (FAILED(result)) {
        Trace(L"request-edit-session", result);
        return result;
    }
    if (edit_result == TF_S_ASYNC) {
        return pending ? E_PENDING : TF_S_ASYNC;
    }
    if (FAILED(edit_result)) {
        Trace(L"edit-session", edit_result);
    }
    return edit_result;
}

HRESULT VoiceTextService::ExecuteCheckedEdit(TfEditCookie cookie, ITfContext *context,
    EditOperation operation, const std::wstring &text, std::uint64_t generation,
    const std::shared_ptr<PendingCommand> &pending) {
    if (!thread_manager_ || generation != generation_ ||
        (pending && pending->cancelled.load())) return E_ABORT;
    if (operation != EditOperation::kCancel && session_cancel_event_ &&
        WaitForSingleObject(session_cancel_event_, 0) == WAIT_OBJECT_0) return E_ABORT;
    if (operation != EditOperation::kCancel) {
        if (pending && pending->header.expected_foreground_window &&
            pending->header.expected_foreground_window != reinterpret_cast<std::uint64_t>(GetForegroundWindow())) return TF_E_DISCONNECTED;
        BOOL focused = FALSE;
        Microsoft::WRL::ComPtr<ITfContext> focused_context;
        if (FAILED(thread_manager_->IsThreadFocus(&focused)) || !focused ||
            FAILED(GetFocusedContext(&focused_context)) || focused_context.Get() != context) return TF_E_DISCONNECTED;
    }
    if (operation != EditOperation::kBegin && context != composition_context_.Get()) return E_ABORT;
    ServiceEvent applied = NewEvent(ServiceEventKind::kEditApplied);
    applied.command = static_cast<std::uint32_t>(operation) + 1;
    const HRESULT result = ExecuteEditOperation(cookie, context, operation, text);
    applied.result = result;
    if (result == S_OK) QueueEvent(std::move(applied));
    if ((operation == EditOperation::kBegin || operation == EditOperation::kUpdate) && result == S_OK) {
        SampleAnchor(cookie, context, generation);
        ScheduleAnchor();
    }
    return result;
}

void VoiceTextService::CancelActiveComposition() {
    if (!session_active_ || composition_context_ == nullptr) {
        ClearCompositionState();
        return;
    }
    const HRESULT result = RequestOperation(composition_context_.Get(), EditOperation::kCancel, L"");
    if (FAILED(result)) {
        Trace(L"cancel-active", result);
        ClearCompositionState();
    }
}

HRESULT VoiceTextService::ExecuteEditOperation(TfEditCookie edit_cookie,
                                               ITfContext *context,
                                               EditOperation operation,
                                               const std::wstring &text) {
    if (operation == EditOperation::kBegin) {
        return BeginComposition(edit_cookie, context);
    }
    if (context == nullptr) {
        return S_FALSE;
    }
    switch (operation) {
    case EditOperation::kUpdate:
        return UpdateComposition(edit_cookie, context, text);
    case EditOperation::kCommit:
        return CommitComposition(edit_cookie, context, text);
    case EditOperation::kCancel:
        return CancelComposition(edit_cookie, context);
    case EditOperation::kBegin:
        break;
    }
    return E_INVALIDARG;
}

HRESULT VoiceTextService::BeginComposition(TfEditCookie edit_cookie, ITfContext *context) {
    if (context == nullptr) {
        return E_INVALIDARG;
    }
    if (composition_ != nullptr) {
        return S_FALSE;
    }
    TF_STATUS status = {};
    if (FAILED(context->GetStatus(&status)) || (status.dwStaticFlags & TF_SD_READONLY)) return E_ACCESSDENIED;

    Microsoft::WRL::ComPtr<ITfInsertAtSelection> insert_at_selection;
    HRESULT result = context->QueryInterface(IID_PPV_ARGS(&insert_at_selection));
    if (FAILED(result)) {
        return result;
    }
    Microsoft::WRL::ComPtr<ITfRange> insertion_range;
    result = insert_at_selection->InsertTextAtSelection(edit_cookie,
                                                        TF_IAS_QUERYONLY,
                                                        nullptr,
                                                        0,
                                                        &insertion_range);
    if (FAILED(result)) {
        return result;
    }
    if (!insertion_range) return E_FAIL;
    if (IsPrivateInput(context, insertion_range.Get(), edit_cookie)) return E_ACCESSDENIED;
    if (!ReadRange(insertion_range.Get(), edit_cookie, &initial_text_)) return E_FAIL;
    owned_text_ = initial_text_;
    initial_selection_style_ = {};
    TF_SELECTION original = {};
    ULONG selected = 0;
    if (SUCCEEDED(context->GetSelection(edit_cookie, TF_DEFAULT_SELECTION, 1, &original, &selected)) && selected) {
        initial_selection_style_ = original.style;
        if (original.range) original.range->Release();
    }
    Microsoft::WRL::ComPtr<ITfContextComposition> context_composition;
    result = context->QueryInterface(IID_PPV_ARGS(&context_composition));
    if (FAILED(result)) {
        return result;
    }
    Microsoft::WRL::ComPtr<IEnumITfCompositionView> existing;
    if (SUCCEEDED(context_composition->EnumCompositions(&existing)) && existing) {
        ITfCompositionView *other = nullptr;
        ULONG count = 0;
        if (existing->Next(1, &other, &count) == S_OK && count) {
            if (other) other->Release();
            return TF_E_LOCKED;
        }
    }
    Microsoft::WRL::ComPtr<ITfComposition> composition;
    result = context_composition->StartComposition(edit_cookie,
                                                   insertion_range.Get(),
                                                   static_cast<ITfCompositionSink *>(this),
                                                   &composition);
    if (FAILED(result)) {
        return result;
    }
    if (composition == nullptr) {
        return E_FAIL;
    }

    composition_context_ = context;
    composition_ = std::move(composition);
    session_active_ = true;

    TF_SELECTION selection = {};
    selection.range = insertion_range.Get();
    selection.style.ase = TF_AE_NONE;
    selection.style.fInterimChar = FALSE;
    result = context->SetSelection(edit_cookie, 1, &selection);
    if (SUCCEEDED(result)) insertion_range->Clone(&expected_selection_);
    if (FAILED(result)) {
        const HRESULT selection_result = result;
        CancelComposition(edit_cookie, context);
        return selection_result;
    }
    Trace(L"begin", result);
    return result;
}

HRESULT VoiceTextService::UpdateComposition(TfEditCookie edit_cookie,
                                            ITfContext *context,
                                            const std::wstring &text) {
    if (!session_active_ || composition_ == nullptr) {
        return S_FALSE;
    }
    const HRESULT result = SetCompositionText(edit_cookie, context, text);
    Trace(L"update", result);
    return result;
}

HRESULT VoiceTextService::CommitComposition(TfEditCookie edit_cookie,
                                            ITfContext *context,
                                            const std::wstring &text) {
    if (!session_active_ || composition_ == nullptr) {
        return S_FALSE;
    }
    if (!text.empty()) {
        const HRESULT update_result = SetCompositionText(edit_cookie, context, text);
        if (FAILED(update_result)) {
            return update_result;
        }
    }

    Microsoft::WRL::ComPtr<ITfComposition> composition = composition_;
    Microsoft::WRL::ComPtr<ITfRange> range;
    if (SUCCEEDED(composition->GetRange(&range)) && range != nullptr) {
        ClearDisplayAttribute(edit_cookie, context, range.Get());
        range->Clone(&correction_range_);
        correction_range_->SetGravity(edit_cookie, TF_GRAVITY_BACKWARD, TF_GRAVITY_FORWARD);
        correction_context_ = context;
        correction_text_ = owned_text_;
        correction_sequence_ = active_sequence_;
        correction_started_ = GetTickCount64();
        if (command_window_) SetTimer(command_window_, 0x509, 120000, nullptr);
    }
    const auto committed_sequence = active_sequence_;
    session_active_ = false;
    active_sequence_ = 0;
    const HRESULT result = composition->EndComposition(edit_cookie);
    if (SUCCEEDED(result)) {
        ClearCompositionState();
    } else {
        session_active_ = true;
        active_sequence_ = committed_sequence;
        ClearCorrectionTracking();
    }
    last_terminal_sequence_ = committed_sequence;
    last_terminal_operation_ = EditOperation::kCommit;
    last_terminal_result_ = result;
    Trace(L"commit", result);
    return result;
}

HRESULT VoiceTextService::CancelComposition(TfEditCookie edit_cookie, ITfContext *context) {
    if (composition_ == nullptr) {
        ClearCompositionState();
        return S_FALSE;
    }
    Microsoft::WRL::ComPtr<ITfComposition> composition = composition_;
    Microsoft::WRL::ComPtr<ITfRange> range;
    HRESULT result = composition->GetRange(&range);
    if (SUCCEEDED(result) && range != nullptr) {
        std::wstring current;
        // Only undo text that is still ours. Never overwrite an intervening user edit.
        if (ReadRange(range.Get(), edit_cookie, &current) && current == owned_text_) {
            result = range->SetText(edit_cookie, 0, initial_text_.data(), static_cast<LONG>(initial_text_.size()));
            if (SUCCEEDED(result)) owned_text_ = initial_text_;
            if (SUCCEEDED(result) && !losing_session_) {
                TF_SELECTION selection = {range.Get(), initial_selection_style_};
                context->SetSelection(edit_cookie, 1, &selection);
            }
        } else {
            ServiceEvent conflict = NewEvent(ServiceEventKind::kSessionLost);
            conflict.flags = kTextConflict; conflict.result = E_ABORT; QueueEvent(std::move(conflict));
            result = HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
        }
        ClearDisplayAttribute(edit_cookie, context, range.Get());
    }
    ClearCorrectionTracking();
    const auto cancelled_sequence = active_sequence_;
    session_active_ = false;
    active_sequence_ = 0;
    const HRESULT end_result = composition->EndComposition(edit_cookie);
    if (SUCCEEDED(end_result)) {
        ClearCompositionState();
    } else {
        session_active_ = true;
        active_sequence_ = cancelled_sequence;
    }
    if (SUCCEEDED(result)) {
        result = end_result;
    }
    last_terminal_sequence_ = cancelled_sequence;
    last_terminal_operation_ = EditOperation::kCancel;
    last_terminal_result_ = result;
    Trace(L"cancel", result);
    return result;
}

HRESULT VoiceTextService::SetCompositionText(TfEditCookie edit_cookie,
                                             ITfContext *context,
                                             const std::wstring &text) {
    Microsoft::WRL::ComPtr<ITfRange> range;
    HRESULT result = composition_->GetRange(&range);
    if (FAILED(result)) {
        return result;
    }
    result = range->SetText(edit_cookie,
                            0,
                            text.empty() ? nullptr : text.data(),
                            static_cast<LONG>(text.size()));
    if (FAILED(result)) {
        return result;
    }
    owned_text_ = text;
    result = SetDisplayAttribute(edit_cookie, context, range.Get());
    if (FAILED(result)) {
        return result;
    }

    Microsoft::WRL::ComPtr<ITfRange> caret;
    result = range->Clone(&caret);
    if (FAILED(result)) {
        return result;
    }
    result = caret->Collapse(edit_cookie, TF_ANCHOR_END);
    if (FAILED(result)) {
        return result;
    }
    TF_SELECTION selection = {};
    selection.range = caret.Get();
    selection.style.ase = TF_AE_NONE;
    selection.style.fInterimChar = FALSE;
    result = context->SetSelection(edit_cookie, 1, &selection);
    if (SUCCEEDED(result)) caret->Clone(&expected_selection_);
    return result;
}

HRESULT VoiceTextService::SetDisplayAttribute(TfEditCookie edit_cookie,
                                              ITfContext *context,
                                              ITfRange *range) {
    if (display_attribute_atom_ == TF_INVALID_GUIDATOM) {
        return E_UNEXPECTED;
    }
    Microsoft::WRL::ComPtr<ITfProperty> property;
    HRESULT result = context->GetProperty(GUID_PROP_ATTRIBUTE, &property);
    if (FAILED(result)) {
        return result;
    }
    VARIANT value = {};
    value.vt = VT_I4;
    value.lVal = display_attribute_atom_;
    return property->SetValue(edit_cookie, range, &value);
}

void VoiceTextService::ClearDisplayAttribute(TfEditCookie edit_cookie,
                                             ITfContext *context,
                                             ITfRange *range) {
    Microsoft::WRL::ComPtr<ITfProperty> property;
    if (SUCCEEDED(context->GetProperty(GUID_PROP_ATTRIBUTE, &property))) {
        property->Clear(edit_cookie, range);
    }
}

void VoiceTextService::ClearCompositionState() {
    composition_.Reset();
    composition_context_.Reset();
    session_active_ = false;
    active_sequence_ = 0;
    expected_selection_.Reset();
    initial_text_.clear(); owned_text_.clear();
    if (session_cancel_event_) CloseHandle(session_cancel_event_);
    session_cancel_event_ = nullptr;
}

void VoiceTextService::ClearCorrectionTracking() {
    if (command_window_) KillTimer(command_window_, 0x508);
    if (command_window_) KillTimer(command_window_, 0x509);
    correction_context_.Reset(); correction_range_.Reset(); correction_text_.clear();
    correction_sequence_ = correction_started_ = 0;
}

void VoiceTextService::LoseSession(HRESULT reason) {
    ClearCorrectionTracking();
    if (!session_active_ || losing_session_) return;
    losing_session_ = true;
    if (session_cancel_event_) SetEvent(session_cancel_event_);
    ServiceEvent event = NewEvent(ServiceEventKind::kSessionLost);
    event.result = reason;
    QueueEvent(std::move(event));
    CancelActiveComposition();
}

void VoiceTextService::ScheduleAnchor() {
    if (!anchor_pending_ && session_active_ && command_window_) {
        anchor_pending_ = PostMessageW(command_window_, kSampleAnchorMessage, 0, 0) != FALSE;
    }
}

HRESULT VoiceTextService::SampleAnchor(TfEditCookie cookie, ITfContext *context, std::uint64_t generation) {
    if (!thread_manager_ || generation != generation_) return S_FALSE;
    if (!session_active_ && correction_context_.Get() == context && correction_range_) {
        BOOL focused = FALSE;
        if (FAILED(thread_manager_->IsThreadFocus(&focused)) || !focused ||
            GetTickCount64() - correction_started_ > 120000 ||
            IsPrivateInput(context, correction_range_.Get(), cookie)) {
            ClearCorrectionTracking(); return S_FALSE;
        }
        Microsoft::WRL::ComPtr<ITfContextComposition> compositions;
        Microsoft::WRL::ComPtr<IEnumITfCompositionView> views;
        if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&compositions))) &&
            SUCCEEDED(compositions->EnumCompositions(&views)) && views) {
            ITfCompositionView *other = nullptr; ULONG count = 0;
            const bool composing = views->Next(1, &other, &count) == S_OK && count;
            if (other) other->Release();
            if (composing) { SetTimer(command_window_, 0x508, 650, nullptr); return S_FALSE; }
        }
        std::wstring after;
        if (!ReadRange(correction_range_.Get(), cookie, &after)) { ClearCorrectionTracking(); return E_FAIL; }
        if (after != correction_text_) {
            auto event = NewEvent(ServiceEventKind::kUserCorrection);
            event.sequence = correction_sequence_;
            event.before = correction_text_; event.after = after;
            correction_text_ = after;
            QueueEvent(std::move(event));
        }
        return S_OK;
    }
    if (!session_active_ || losing_session_ || generation != generation_ ||
        context != composition_context_.Get() || !composition_) return S_FALSE;
    ServiceEvent event = NewEvent(ServiceEventKind::kCaret);
    if (!candidate_ui_.empty()) event.flags |= kCandidateVisible;
    Microsoft::WRL::ComPtr<ITfContextView> view;
    Microsoft::WRL::ComPtr<ITfRange> range, caret;
    if (FAILED(context->GetActiveView(&view)) || !view) return S_FALSE;
    HWND window = nullptr;
    view->GetWnd(&window);
    event.source_hwnd = reinterpret_cast<std::uint64_t>(window);
    event.source_dpi = window ? GetDpiForWindow(window) : 96;
    view->GetScreenExt(&event.view_rect);
    if (FAILED(composition_->GetRange(&range)) || FAILED(range->Clone(&caret))) return S_FALSE;
    caret->Collapse(cookie, TF_ANCHOR_END);
    BOOL clipped = FALSE;
    HRESULT result = view->GetTextExt(cookie, caret.Get(), &event.caret_rect, &clipped);
    if (SUCCEEDED(result) && event.caret_rect.bottom > event.caret_rect.top) {
        event.quality = AnchorQuality::kExact;
        if (event.caret_rect.right <= event.caret_rect.left) event.caret_rect.right = event.caret_rect.left + 1;
    } else {
        event.flags |= kLayoutPending;
        event.quality = event.view_rect.bottom > event.view_rect.top ? AnchorQuality::kViewFallback : AnchorQuality::kUnavailable;
    }
    if (clipped) event.flags |= kClipped;
    // TSF providers execute in the host's awareness context. Normalize only
    // legacy hosts; per-monitor-aware providers already report physical pixels.
    if (window && GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(window)) != DPI_AWARENESS_PER_MONITOR_AWARE) {
        for (RECT *rect : {&event.caret_rect, &event.view_rect}) {
            POINT a = {rect->left, rect->top}, b = {rect->right, rect->bottom};
            if (LogicalToPhysicalPointForPerMonitorDPI(window, &a) && LogicalToPhysicalPointForPerMonitorDPI(window, &b))
                *rect = {a.x, a.y, b.x, b.y};
        }
    }
    QueueEvent(std::move(event));
    return result;
}

HRESULT VoiceTextService::OnLayoutChange(ITfContext *context, TfLayoutCode code, ITfContextView *) {
    if (context != text_edit_sink_context_.Get()) return S_OK;
    if (code == TF_LC_DESTROY) LoseSession(TF_E_DISCONNECTED);
    else ScheduleAnchor();
    return S_OK;
}

HRESULT VoiceTextService::BeginUIElement(DWORD id, BOOL *) {
    // Observe only; never suppress another input method's candidate UI.
    return UpdateUIElement(id);
}
HRESULT VoiceTextService::UpdateUIElement(DWORD id) {
    Microsoft::WRL::ComPtr<ITfUIElementMgr> manager;
    Microsoft::WRL::ComPtr<ITfUIElement> element;
    Microsoft::WRL::ComPtr<IUnknown> candidate;
    bool visible = false;
    if (thread_manager_ && SUCCEEDED(thread_manager_.As(&manager)) &&
        SUCCEEDED(manager->GetUIElement(id, &element)) && element &&
        SUCCEEDED(element->QueryInterface(kCandidateUiIid, reinterpret_cast<void **>(candidate.GetAddressOf())))) {
        BOOL shown = FALSE; visible = SUCCEEDED(element->IsShown(&shown)) && shown;
    }
    const auto found = std::find(candidate_ui_.begin(), candidate_ui_.end(), id);
    if (visible && found == candidate_ui_.end() && candidate_ui_.size() < 16) candidate_ui_.push_back(id);
    if (!visible && found != candidate_ui_.end()) candidate_ui_.erase(found);
    ScheduleAnchor(); return S_OK;
}
HRESULT VoiceTextService::EndUIElement(DWORD id) {
    candidate_ui_.erase(std::remove(candidate_ui_.begin(), candidate_ui_.end(), id), candidate_ui_.end());
    ScheduleAnchor(); return S_OK;
}

HRESULT VoiceTextService::OnInitDocumentMgr(ITfDocumentMgr *) {
    return S_OK;
}

HRESULT VoiceTextService::OnUninitDocumentMgr(ITfDocumentMgr *) {
    return S_OK;
}

HRESULT VoiceTextService::OnSetFocus(ITfDocumentMgr *focused, ITfDocumentMgr *previous) {
    if (session_active_ && focused != previous) {
        LoseSession(TF_E_DISCONNECTED);
    }
    if (focused != previous) ClearCorrectionTracking();
    const HRESULT result = RefreshTextEditSink(focused);
    if (FAILED(result)) {
        Trace(L"refresh-text-edit-sink", result);
    }
    return S_OK;
}

HRESULT VoiceTextService::OnPushContext(ITfContext *context) {
    if (session_active_ && context != composition_context_.Get()) LoseSession(TF_E_DISCONNECTED);
    const HRESULT result = RefreshTextEditSink();
    if (FAILED(result)) {
        Trace(L"push-context-text-edit-sink", result);
    }
    return S_OK;
}

HRESULT VoiceTextService::OnPopContext(ITfContext *context) {
    if (session_active_ && context == composition_context_.Get()) {
        LoseSession(TF_E_DISCONNECTED);
    }
    const HRESULT result = RefreshTextEditSink();
    if (FAILED(result)) {
        Trace(L"pop-context-text-edit-sink", result);
    }
    return S_OK;
}

HRESULT VoiceTextService::OnSetThreadFocus() {
    return S_OK;
}

HRESULT VoiceTextService::OnKillThreadFocus() {
    LoseSession(TF_E_DISCONNECTED);
    return S_OK;
}

HRESULT VoiceTextService::OnEndEdit(ITfContext *context,
                                    TfEditCookie cookie,
                                    ITfEditRecord *edit_record) {
    if (context == nullptr || edit_record == nullptr ||
        context != text_edit_sink_context_.Get()) {
        return S_OK;
    }

    BOOL has_thread_focus = FALSE;
    if (thread_manager_ == nullptr ||
        FAILED(thread_manager_->IsThreadFocus(&has_thread_focus)) ||
        !has_thread_focus) {
        return S_OK;
    }

    if (session_active_ && !losing_session_ && composition_) {
        Microsoft::WRL::ComPtr<ITfRange> range;
        std::wstring current;
        bool external = FAILED(composition_->GetRange(&range)) || !ReadRange(range.Get(), cookie, &current) || current != owned_text_;
        BOOL selection_changed = FALSE;
        if (SUCCEEDED(edit_record->GetSelectionStatus(&selection_changed)) && selection_changed && expected_selection_) {
            TF_SELECTION selection = {}; ULONG fetched = 0;
            if (SUCCEEDED(context->GetSelection(cookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) && fetched && selection.range) {
                BOOL start_equal = FALSE, end_equal = FALSE;
                selection.range->IsEqualStart(cookie, expected_selection_.Get(), TF_ANCHOR_START, &start_equal);
                selection.range->IsEqualEnd(cookie, expected_selection_.Get(), TF_ANCHOR_END, &end_equal);
                external = external || !start_equal || !end_equal;
                selection.range->Release();
            }
        }
        if (external) LoseSession(E_ABORT);
        else ScheduleAnchor();
    } else if (!session_active_ && correction_context_.Get() == context && correction_range_) {
        if (GetTickCount64() - correction_started_ > 120000 || IsPrivateInput(context, correction_range_.Get(), cookie)) {
            ClearCorrectionTracking();
        } else {
            bool composing = false;
            Microsoft::WRL::ComPtr<ITfContextComposition> compositions;
            Microsoft::WRL::ComPtr<IEnumITfCompositionView> views;
            if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&compositions))) &&
                SUCCEEDED(compositions->EnumCompositions(&views)) && views) {
                ITfCompositionView *other = nullptr; ULONG count = 0;
                composing = views->Next(1, &other, &count) == S_OK && count;
                if (other) other->Release();
            }
            std::wstring after;
            if (!composing && ReadRange(correction_range_.Get(), cookie, &after) && after != correction_text_) {
                SetTimer(command_window_, 0x508, 650, nullptr);
            }
        }
    }

    Microsoft::WRL::ComPtr<IEnumTfRanges> enumerator;
    const HRESULT result = edit_record->GetTextAndPropertyUpdates(TF_GTP_INCL_TEXT,
                                                                  nullptr,
                                                                  0,
                                                                  &enumerator);
    if (FAILED(result) || enumerator == nullptr) {
        return S_OK;
    }

    std::vector<EditEventRange> ranges;
    while (ranges.size() < kMaxEditEventRanges) {
        ITfRange *raw_range = nullptr;
        ULONG fetched = 0;
        const HRESULT next_result = enumerator->Next(1, &raw_range, &fetched);
        Microsoft::WRL::ComPtr<ITfRange> range;
        range.Attach(raw_range);
        if (next_result != S_OK || fetched != 1 || range == nullptr) {
            break;
        }

        EditEventRange event_range = {-1, -1};
        Microsoft::WRL::ComPtr<ITfRangeACP> acp_range;
        if (SUCCEEDED(range.As(&acp_range))) {
            LONG start = 0;
            LONG length = 0;
            if (SUCCEEDED(acp_range->GetExtent(&start, &length))) {
                event_range.start = start;
                event_range.length = length;
            }
        }
        ranges.push_back(event_range);
    }

    PublishTextEditEvent(ranges);
    return S_OK;
}

HRESULT VoiceTextService::OnCompositionTerminated(TfEditCookie edit_cookie,
                                                  ITfComposition *composition) {
    if (composition_ == nullptr || composition != composition_.Get()) {
        return S_OK;
    }
    if (session_active_) {
        ClearCorrectionTracking();
        ServiceEvent event = NewEvent(ServiceEventKind::kSessionLost);
        event.result = E_ABORT; QueueEvent(std::move(event));
    }
    Microsoft::WRL::ComPtr<ITfRange> range;
    if (composition_context_ != nullptr && SUCCEEDED(composition_->GetRange(&range)) && range != nullptr) {
        ClearDisplayAttribute(edit_cookie, composition_context_.Get(), range.Get());
    }
    ClearCompositionState();
    Trace(L"composition-terminated-by-host", S_OK);
    return S_OK;
}

HRESULT VoiceTextService::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo **enumerator) {
    if (enumerator == nullptr) {
        return E_POINTER;
    }
    *enumerator = new (std::nothrow) DisplayAttributeEnumerator();
    return *enumerator == nullptr ? E_OUTOFMEMORY : S_OK;
}

HRESULT VoiceTextService::GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo **info) {
    if (info == nullptr) {
        return E_POINTER;
    }
    *info = nullptr;
    if (!IsEqualGUID(guid, kDisplayAttributeGuid)) {
        return E_INVALIDARG;
    }
    *info = new (std::nothrow) DisplayAttributeInfo();
    return *info == nullptr ? E_OUTOFMEMORY : S_OK;
}

} // namespace voice_tsf_poc
