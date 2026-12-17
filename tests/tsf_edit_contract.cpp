// Isolated COM/text-store contract regression. No registration, focus changes,
// keyboard injection, real document, microphone or network access.
#include "tsf/text_service.h"
#include "tsf/module.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace voice_tsf_poc;
using Microsoft::WRL::ComPtr;

namespace voice_tsf_poc {
HINSTANCE g_module_instance = nullptr;
void ModuleAddRef() {}
void ModuleRelease() {}
long ModuleRefCount() { return 0; }
struct TsfTestAccess {
    static void Prepare(VoiceTextService *s, ITfThreadMgr *manager = nullptr) {
        s->client_id_ = 1; s->thread_manager_ = manager;
    }
    static HRESULT Queue(VoiceTextService *s, ITfContext *c, const std::shared_ptr<PendingCommand> &p) {
        return s->RequestOperation(c, EditOperation::kBegin, L"", p);
    }
    static void Invalidate(VoiceTextService *s) { ++s->generation_; }
    static void ResetEvents(VoiceTextService *s, std::uint64_t current) {
        s->event_queue_.clear(); s->active_sequence_ = current;
    }
    static void Event(VoiceTextService *s, ServiceEventKind kind, std::uint64_t sequence,
                      std::uint32_t flags = 0) {
        auto event = s->NewEvent(kind); event.sequence = sequence;
        event.command = static_cast<std::uint32_t>(Command::kUpdate); event.flags = flags;
        s->QueueEvent(std::move(event));
    }
    static std::size_t EventCount(VoiceTextService *s) { return s->event_queue_.size(); }
    static void Track(VoiceTextService* s,ITfContext* c,ITfRange* range,std::uint64_t session,const std::wstring& text){
        s->text_edit_sink_context_=c;s->context_token_=7;
        VoiceTextService::TrackedText t;t.range=range;t.sequence=session;t.text=text;s->tracked_.push_back(std::move(t));
    }
    static void Sample(VoiceTextService* s,ITfContext* c,bool stable=false,bool force=false){s->SampleObservations(0,c,stable,force);}
    static std::vector<ObservationEvent> Observations(VoiceTextService* s){return s->observations_.SnapshotForTest();}
    static void EndTracking(VoiceTextService* s){s->ClearCorrectionTracking(ObservationReason::kFocusChanged);}

    static bool HasLoss(VoiceTextService *s, std::uint64_t sequence, std::uint32_t flags = 0) {
        return std::any_of(s->event_queue_.begin(), s->event_queue_.end(), [&](const auto &event) {
            return event.kind == ServiceEventKind::kSessionLost && event.sequence == sequence &&
                   (event.flags & flags) == flags;
        });
    }
};
}

static void Check(bool ok, const char *message) {
    if (!ok) { std::fprintf(stderr, "FAIL %s\n", message); std::exit(1); }
}

class TestContext;
class TestUIElement final : public ITfUIElement {
  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ITfUIElement) return E_NOINTERFACE;
        *out = static_cast<ITfUIElement *>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { auto n = --refs_; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE GetDescription(BSTR *out) override { *out = SysAllocString(L"Synthetic IME UI"); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetGUID(GUID *out) override { *out = GUID_NULL; return S_OK; }
    HRESULT STDMETHODCALLTYPE Show(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE IsShown(BOOL *out) override { *out = FALSE; return S_OK; }
  private:
    ULONG refs_ = 1;
};

static void CheckUIVisibility(VoiceTextService *service) {
    Check(service->BeginUIElement(1, nullptr) == E_POINTER, "UI sink rejects null output");
    BOOL show = FALSE;
    Check(service->BeginUIElement(1, &show) == S_OK && show == TRUE,
        "inactive voice service allows another IME UI even when ID lookup is unavailable");
    // Exercise real Windows UI-manager dispatch, not just the callback: TSF
    // initializes each observer's OUT value to FALSE. .5 hid the synthetic UI.
    // No installed TIP or keyboard layout is activated in this isolated thread.
    ComPtr<ITfThreadMgrEx> thread;
    Check(SUCCEEDED(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&thread))), "UI contract thread manager");
    TfClientId client = TF_CLIENTID_NULL;
    Check(SUCCEEDED(thread->ActivateEx(&client, TF_TMAE_NOACTIVATETIP | TF_TMAE_NOACTIVATEKEYBOARDLAYOUT)), "UI-only thread activation");
    ComPtr<ITfSource> source; ComPtr<ITfUIElementMgr> ui;
    Check(SUCCEEDED(thread.As(&source)) && SUCCEEDED(thread.As(&ui)), "UI-manager interfaces");
    ComPtr<TestUIElement> element; element.Attach(new TestUIElement());
    DWORD id = 0, cookie = TF_INVALID_COOKIE; show = FALSE;
    Check(SUCCEEDED(ui->BeginUIElement(element.Get(), &show, &id)) && show == TRUE, "Windows UI visible without voice observer");
    Check(SUCCEEDED(ui->EndUIElement(id)), "baseline UI ends");
    Check(SUCCEEDED(source->AdviseSink(IID_ITfUIElementSink, static_cast<ITfUIElementSink *>(service), &cookie)), "subscribe passive UI observer");
    TsfTestAccess::Prepare(service, thread.Get());
    for (unsigned i = 0; i < 4; ++i) {
        show = FALSE;
        Check(SUCCEEDED(ui->BeginUIElement(element.Get(), &show, &id)) && show == TRUE,
            "voice observer preserves IME UI through repeated open/close");
        Check(SUCCEEDED(ui->UpdateUIElement(id)) && SUCCEEDED(ui->EndUIElement(id)), "IME UI update/end remains independent");
    }
    source->UnadviseSink(cookie);
    TsfTestAccess::Prepare(service);
    ui.Reset(); source.Reset(); thread->Deactivate();
}

class TestRange final : public ITfRange {
  public:
    TestRange(std::wstring *text, LONG start, LONG end) : text(text), start(start), end(end) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ITfRange) return E_NOINTERFACE;
        *out = static_cast<ITfRange *>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { auto n = --refs; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE GetText(TfEditCookie, DWORD flags, WCHAR *out, ULONG max, ULONG *read) override {
        const auto available = std::max<LONG>(0, std::min<LONG>(end, static_cast<LONG>(text->size())) - start);
        *read = std::min<ULONG>(max, available);
        std::memcpy(out, text->data() + start, *read * sizeof(wchar_t));
        if (flags & TF_TF_MOVESTART) start += *read;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetText(TfEditCookie, DWORD, const WCHAR *value, LONG size) override {
        text->replace(start, end - start, value ? std::wstring(value, size) : std::wstring());
        end = start + size; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(ITfRange **out) override { *out = new TestRange(text, start, end); return S_OK; }
    HRESULT STDMETHODCALLTYPE Collapse(TfEditCookie, TfAnchor anchor) override {
        if (anchor == TF_ANCHOR_END) start = end; else end = start; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsEmpty(TfEditCookie, BOOL *out) override { *out = start == end; return S_OK; }
    HRESULT STDMETHODCALLTYPE IsEqualStart(TfEditCookie, ITfRange *other, TfAnchor anchor, BOOL *out) override {
        auto *r = static_cast<TestRange *>(other); *out = start == (anchor == TF_ANCHOR_START ? r->start : r->end); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsEqualEnd(TfEditCookie, ITfRange *other, TfAnchor anchor, BOOL *out) override {
        auto *r = static_cast<TestRange *>(other); *out = end == (anchor == TF_ANCHOR_START ? r->start : r->end); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetGravity(TfEditCookie, TfGravity, TfGravity) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetGravity(TfGravity *, TfGravity *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFormattedText(TfEditCookie, IDataObject **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetEmbedded(TfEditCookie, REFGUID, REFIID, IUnknown **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE InsertEmbedded(TfEditCookie, DWORD, IDataObject *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftStart(TfEditCookie, LONG, LONG *, const TF_HALTCOND *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftEnd(TfEditCookie, LONG, LONG *, const TF_HALTCOND *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftStartToRange(TfEditCookie, ITfRange *, TfAnchor) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftEndToRange(TfEditCookie, ITfRange *, TfAnchor) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftStartRegion(TfEditCookie, TfShiftDir, BOOL *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftEndRegion(TfEditCookie, TfShiftDir, BOOL *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CompareStart(TfEditCookie, ITfRange *, TfAnchor, LONG *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CompareEnd(TfEditCookie, ITfRange *, TfAnchor, LONG *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AdjustForInsert(TfEditCookie, ULONG, BOOL *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetContext(ITfContext **) override { return E_NOTIMPL; }
    std::wstring *text; LONG start, end;
  private:
    ULONG refs = 1;
};

class TestComposition final : public ITfComposition {
  public:
    explicit TestComposition(ITfRange *range) : range(range) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ITfComposition) return E_NOINTERFACE;
        *out = static_cast<ITfComposition *>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { auto n = --refs; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE GetRange(ITfRange **out) override { *out = range.Get(); (*out)->AddRef(); return S_OK; }
    HRESULT STDMETHODCALLTYPE EndComposition(TfEditCookie) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ShiftStart(TfEditCookie, ITfRange *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftEnd(TfEditCookie, ITfRange *) override { return E_NOTIMPL; }
  private:
    ULONG refs = 1;
    ComPtr<ITfRange> range;
};

class TestContext final : public ITfContext, public ITfInsertAtSelection, public ITfContextComposition {
  public:
    std::wstring text = L"original";
    bool readonly = false;
    unsigned writes = 0;
    ComPtr<ITfEditSession> queued;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_ITfContext) *out = static_cast<ITfContext *>(this);
        else if (iid == IID_ITfInsertAtSelection) *out = static_cast<ITfInsertAtSelection *>(this);
        else if (iid == IID_ITfContextComposition) *out = static_cast<ITfContextComposition *>(this);
        if (!*out) return E_NOINTERFACE;
        AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { auto n = --refs; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE RequestEditSession(TfClientId, ITfEditSession *session, DWORD flags, HRESULT *result) override {
        if (flags & TF_ES_SYNC) return TF_E_SYNCHRONOUS;
        queued = session; *result = TF_S_ASYNC; return S_OK;
    }
    HRESULT RunQueued() { auto operation = queued; queued.Reset(); return operation->DoEditSession(1); }
    HRESULT STDMETHODCALLTYPE GetSelection(TfEditCookie, ULONG, ULONG, TF_SELECTION *out, ULONG *count) override {
        out->range = new TestRange(&text, 0, static_cast<LONG>(text.size()));
        out->style = {}; *count = 1; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSelection(TfEditCookie, ULONG, const TF_SELECTION *) override { ++writes; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetStatus(TF_STATUS *out) override { *out = {}; out->dwStaticFlags = readonly ? TF_SD_READONLY : 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE InsertTextAtSelection(TfEditCookie, DWORD, const WCHAR *, LONG, ITfRange **out) override {
        *out = new TestRange(&text, 0, static_cast<LONG>(text.size())); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE StartComposition(TfEditCookie, ITfRange *range, ITfCompositionSink *, ITfComposition **out) override {
        *out = new TestComposition(range); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InWriteSession(TfClientId, BOOL *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetStart(TfEditCookie, ITfRange **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetEnd(TfEditCookie, ITfRange **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetActiveView(ITfContextView **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumViews(IEnumTfContextViews **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetProperty(REFGUID, ITfProperty **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetAppProperty(REFGUID, ITfReadOnlyProperty **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TrackProperties(const GUID **, ULONG, const GUID **, ULONG, ITfReadOnlyProperty **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumProperties(IEnumTfProperties **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDocumentMgr(ITfDocumentMgr **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateRangeBackup(TfEditCookie, ITfRange *, ITfRangeBackup **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE InsertEmbeddedAtSelection(TfEditCookie, DWORD, IDataObject *, ITfRange **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumCompositions(IEnumITfCompositionView **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE FindComposition(TfEditCookie, ITfRange *, IEnumITfCompositionView **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TakeOwnership(TfEditCookie, ITfCompositionView *, ITfCompositionSink *, ITfComposition **) override { return E_NOTIMPL; }
  private:
    ULONG refs = 1;
};

int main() {
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "COM apartment");
    ComPtr<ITfThreadMgr> manager;
    Check(SUCCEEDED(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&manager))), "local thread manager");
    auto *service = new VoiceTextService();
    CheckUIVisibility(service);
    ComPtr<TestContext> context; context.Attach(new TestContext());
    TsfTestAccess::Prepare(service, manager.Get());
    auto pending = std::make_shared<PendingCommand>();
    Check(TsfTestAccess::Queue(service, context.Get(), pending) == E_PENDING, "queued edit is not applied ACK");
    Check(WaitForSingleObject(pending->done, 0) == WAIT_TIMEOUT, "no ACK before DoEditSession");
    const HRESULT execution_result = context->RunQueued();
    Check(WaitForSingleObject(pending->done, 0) == WAIT_OBJECT_0 &&
        pending->result == execution_result && FAILED(execution_result), "ACK carries actual execution failure");
    pending = std::make_shared<PendingCommand>();
    Check(TsfTestAccess::Queue(service, context.Get(), pending) == E_PENDING, "second queued edit");
    pending->cancelled.store(true);
    Check(context->RunQueued() == E_ABORT && context->writes == 0, "cancelled queued edit cannot write");
    pending = std::make_shared<PendingCommand>();
    Check(TsfTestAccess::Queue(service, context.Get(), pending) == E_PENDING, "generation queued edit");
    TsfTestAccess::Invalidate(service);
    Check(context->RunQueued() == E_ABORT && context->writes == 0, "stale generation cannot write");
    pending.reset();
    TsfTestAccess::Prepare(service);

    Check(service->ExecuteEditOperation(1, context.Get(), EditOperation::kBegin, L"") == S_OK, "selected range begin");
    // The mock has no display attribute provider. This intentionally exercises
    // cancellation after text was replaced but a later update step failed.
    Check(FAILED(service->ExecuteEditOperation(1, context.Get(), EditOperation::kUpdate, L"preview")), "partial update failure");
    Check(context->text == L"preview", "preview actually replaced selection");
    Check(service->ExecuteEditOperation(1, context.Get(), EditOperation::kCancel, L"") == S_OK &&
        context->text == L"original", "cancel restores original selected text");
    Check(service->ExecuteEditOperation(1, context.Get(), EditOperation::kBegin, L"") == S_OK, "conflict begin");
    service->ExecuteEditOperation(1, context.Get(), EditOperation::kUpdate, L"preview");
    context->text = L"manual!";
    Check(FAILED(service->ExecuteEditOperation(1, context.Get(), EditOperation::kCancel, L"")) &&
        context->text == L"manual!", "cancel preserves intervening user edit");
    context->readonly = true;
    Check(service->ExecuteEditOperation(1, context.Get(), EditOperation::kBegin, L"") == E_ACCESSDENIED,
        "readonly input rejected before mutation");
    constexpr std::uint64_t current = 777;
    TsfTestAccess::ResetEvents(service, current);
    TsfTestAccess::Event(service, ServiceEventKind::kSessionLost, current);
    for (std::uint64_t i = 1; i <= 100; ++i)
        TsfTestAccess::Event(service, ServiceEventKind::kEditApplied, i);
    Check(TsfTestAccess::EventCount(service) <= 16 && TsfTestAccess::HasLoss(service, current),
        "update observation saturation preserves current session loss");
    TsfTestAccess::ResetEvents(service, current);
    for (unsigned i = 0; i < 100; ++i)
        TsfTestAccess::Event(service, ServiceEventKind::kEditApplied, current);
    Check(TsfTestAccess::EventCount(service) == 1, "same-session applied updates coalesce");
    TsfTestAccess::ResetEvents(service, current);
    for (std::uint64_t i = 1; i <= 16; ++i)
        TsfTestAccess::Event(service, ServiceEventKind::kSessionLost, i);
    TsfTestAccess::Event(service, ServiceEventKind::kSessionLost, current);
    for (std::uint64_t i = 17; i <= 100; ++i) {
        TsfTestAccess::Event(service, ServiceEventKind::kSessionLost, i);
        TsfTestAccess::Event(service, ServiceEventKind::kEditApplied, i);
    }
    TsfTestAccess::Event(service, ServiceEventKind::kSessionLost, current, kTextConflict);
    Check(TsfTestAccess::EventCount(service) == 16 && TsfTestAccess::HasLoss(service, current, kTextConflict),
        "control-only saturation evicts old sessions and merges current loss flags");
    // Every readable transaction is retained, including changes that revert
    // before a stable checkpoint, and edits to an earlier dictation range.
    std::wstring first=L"old",second=L"two";
    ComPtr<TestRange> first_range,second_range;
    first_range.Attach(new TestRange(&first,0,3));second_range.Attach(new TestRange(&second,0,3));
    TsfTestAccess::Track(service,context.Get(),first_range.Get(),101,first);
    TsfTestAccess::Track(service,context.Get(),second_range.Get(),102,second);
    first=L"Codex";first_range->end=5;TsfTestAccess::Sample(service,context.Get());
    first=L"Codex extra";first_range->end=11;TsfTestAccess::Sample(service,context.Get());
    first=L"Codex";first_range->end=5;TsfTestAccess::Sample(service,context.Get());
    second=L"";second_range->end=0;TsfTestAccess::Sample(service,context.Get());
    TsfTestAccess::Sample(service,context.Get(),true);
    const auto observed=TsfTestAccess::Observations(service);
    unsigned changes=0,stable=0;bool transient=false,deletion=false;
    for(const auto& event:observed){if(event.kind==ObservationKind::kChanged){++changes;transient|=event.session==101&&event.after==L"Codex extra";deletion|=event.session==102&&event.after.empty();}stable+=event.kind==ObservationKind::kStable;}
    Check(changes==4&&stable==2&&transient&&deletion,"multi-range complete rapid edits, revert, deletion and separate stable checkpoints");
    TsfTestAccess::Sample(service,context.Get(),true);
    Check(TsfTestAccess::Observations(service).size()==observed.size(),"idle stable checkpoint is not duplicated");
    TsfTestAccess::Sample(service,context.Get(),true,true);
    const auto refreshed=TsfTestAccess::Observations(service);
    Check(refreshed.size()==observed.size()+2&&refreshed.back().kind==ObservationKind::kStable&&refreshed.back().after.empty(),
        "new Begin refreshes unchanged and empty ranges after observer reconnect");
    TsfTestAccess::EndTracking(service);
    const auto ended=TsfTestAccess::Observations(service);
    Check(ended[ended.size()-1].kind==ObservationKind::kEnded&&ended[ended.size()-1].reason==ObservationReason::kFocusChanged,"observation termination reason retained");
    service->Release(); context.Reset(); manager.Reset(); CoUninitialize();
    std::puts("PASS Windows UI-manager candidate visibility, actual async ACK, queued cancellation, stale generation, selection rollback, conflict preservation, readonly input, bounded loss-preserving events");
    return 0;
}
