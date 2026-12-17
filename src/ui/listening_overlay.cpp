#include "ui/listening_overlay.h"

#include <d2d1.h>
#include <dwrite.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>

namespace voice_tsf_poc {
namespace {
constexpr wchar_t kClassName[] = L"VoiceTsf.ListeningOverlay.2B78F506";
constexpr UINT_PTR kTimer = 1;
constexpr UINT kFrameMs = 20;
constexpr ULONGLONG kCachedAnchorMs = 400;
constexpr ULONGLONG kVisibilityCheckMs = 160;
constexpr UINT kRaiseFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE |
                             SWP_NOOWNERZORDER | SWP_SHOWWINDOW;

// A browser may promote its fullscreen window or an associated popup after
// the first frame. A topmost style alone does not order two topmost windows.
// Only respond to obstruction by the input host. Leave IME and system UI alone.
bool CoveredByHost(HWND overlay, HWND target) {
    RECT bounds{};
    DWORD pid = 0;
    if (!GetWindowRect(overlay, &bounds) || !GetWindowThreadProcessId(target, &pid)) return false;
    HWND other = overlay;
    for (int i = 0; i < 128; ++i) {
        other = GetWindow(other, GW_HWNDPREV);
        if (!other) break;
        DWORD owner = 0;
        if (!IsWindowVisible(other) || !GetWindowThreadProcessId(other, &owner) || owner != pid)
            continue;
        RECT r{}, intersection{};
        if (GetWindowRect(other, &r) && IntersectRect(&intersection, &r, &bounds)) return true;
    }
    return false;
}
bool FillsMonitor(const RECT& r, const RECT& m) {
    return r.left <= m.left + 1 && r.top <= m.top + 1 &&
           r.right >= m.right - 1 && r.bottom >= m.bottom - 1;
}

template<class T> void Release(T*& value) { if (value) { value->Release(); value = nullptr; } }
overlay_model::Rect ToRect(const RECT& r) {
    return {static_cast<int>(r.left), static_cast<int>(r.top),
            static_cast<int>(r.right), static_cast<int>(r.bottom)};
}
D2D1_COLOR_F Color(COLORREF c, float alpha = 1.f) {
    return D2D1::ColorF(GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, alpha);
}
UINT MonitorDpi(HMONITOR monitor, HWND fallback) {
    // This API is loaded dynamically to retain a graceful path when unavailable.
    using GetMonitorDpi = HRESULT (WINAPI*)(HMONITOR, MONITOR_DPI_TYPE, UINT*, UINT*);
    static HMODULE shcore = LoadLibraryW(L"shcore.dll");
    static const auto get_dpi = [] {
        GetMonitorDpi function = nullptr;
        const FARPROC address = shcore ? GetProcAddress(shcore, "GetDpiForMonitor") : nullptr;
        static_assert(sizeof(function) == sizeof(address));
        std::memcpy(&function, &address, sizeof(function));
        return function;
    }();
    UINT x = 96, y = 96;
    if (get_dpi && SUCCEEDED(get_dpi(monitor, MDT_EFFECTIVE_DPI, &x, &y)) && x != 0) return x;
    x = fallback ? GetDpiForWindow(fallback) : GetDpiForSystem();
    return x ? x : 96;
}
} // namespace

struct ListeningOverlay::Resources {
    ID2D1Factory* factory = nullptr;
    IDWriteFactory* write_factory = nullptr;
    IDWriteTextFormat* format = nullptr;
    IDWriteTextLayout* text = nullptr;
    IDWriteInlineObject* ellipsis = nullptr;
    ID2D1DCRenderTarget* target = nullptr;
    ID2D1SolidColorBrush* solid = nullptr;
    ID2D1GradientStopCollection* stops = nullptr;
    ID2D1LinearGradientBrush* gradient = nullptr;
    HDC dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ original_bitmap = nullptr;
    void* bits = nullptr;
    int width = 0, height = 0;
    std::wstring text_value;
    void ReleaseTarget() {
        Release(gradient); Release(stops); Release(solid); Release(target);
    }
    void ReleaseBitmap() {
        if (dc && original_bitmap) SelectObject(dc, original_bitmap);
        if (dib) DeleteObject(dib);
        dib = nullptr; bits = nullptr; width = height = 0;
    }
    ~Resources() {
        ReleaseTarget(); Release(text); Release(ellipsis); Release(format);
        Release(write_factory); Release(factory);
        ReleaseBitmap();
        if (dc) DeleteDC(dc);
    }
};

ListeningOverlay::ListeningOverlay() : resources_(std::make_unique<Resources>()) {}
ListeningOverlay::~ListeningOverlay() {
    if (window_) {
        assert(ui_thread_ == GetCurrentThreadId());
        KillTimer(window_, kTimer);
        DestroyWindow(window_);
    }
}

bool ListeningOverlay::Initialize() {
    if (window_) return true;
    ui_thread_ = GetCurrentThreadId();
    QueryPerformanceFrequency(&clock_frequency_);
    QueryPerformanceCounter(&last_tick_);
    RefreshSystemSettings();
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    UpdateDpi(GetDpiForSystem());
    window_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                              WS_EX_LAYERED | WS_EX_TRANSPARENT,
                              kClassName, L"", WS_POPUP, 0, 0, width_, height_,
                              nullptr, nullptr, wc.hInstance, this);
    return window_ != nullptr;
}
void ListeningOverlay::ShowPreparing() {
    wave_.Reset(); audio_level_.store(0.f, std::memory_order_relaxed);
    ChangeState(State::kPreparing, L"准备中");
}
void ListeningOverlay::ShowListening(bool locked) {
    locked_ = locked;
    wave_.Reset();
    ChangeState(State::kListening, L"");
}
void ListeningOverlay::SetLocked(bool locked) {
    assert(!ui_thread_ || ui_thread_ == GetCurrentThreadId());
    locked_ = locked;
    if (state_ == State::kListening) Render();
}
void ListeningOverlay::ShowProcessing() { ChangeState(State::kProcessing, L"整理中"); }
void ListeningOverlay::ShowCommitting() { ChangeState(State::kCommitting, L"正在写入"); }
void ListeningOverlay::ShowSuccess() { ChangeState(State::kSuccess, L"已输入"); }
void ListeningOverlay::ShowCancelled() { ChangeState(State::kCancelled, L"已取消"); }
void ListeningOverlay::ShowFailure(const std::wstring& reason) {
    ChangeState(State::kFailure, reason.empty() ? L"输入失败" : reason.substr(0, 128));
}
void ListeningOverlay::SetAudioLevel(float level) {
    audio_level_.store(std::isfinite(level) ? std::clamp(level, 0.f, 1.f) : 0.f,
                       std::memory_order_relaxed);
}
void ListeningOverlay::SetAudioRms(float rms) {
    SetAudioLevel(overlay_model::RmsToLevel(rms, noise_dbfs_.load(std::memory_order_relaxed),
                                          reference_dbfs_.load(std::memory_order_relaxed)));
}
void ListeningOverlay::SetRmsCalibration(float noise, float reference) {
    assert(!ui_thread_ || ui_thread_ == GetCurrentThreadId());
    if (std::isfinite(noise) && std::isfinite(reference) && noise >= -100.f &&
        reference <= 0.f && reference > noise + 6.f) {
        noise_dbfs_.store(noise, std::memory_order_relaxed);
        reference_dbfs_.store(reference, std::memory_order_relaxed);
    }
}
void ListeningOverlay::SetReducedMotion(bool reduced) {
    assert(!ui_thread_ || ui_thread_ == GetCurrentThreadId());
    motion_override_ = true;
    reduced_motion_ = reduced;
    UpdateTimer(); Render();
}
void ListeningOverlay::RefreshSystemSettings() {
    if (!motion_override_) {
        BOOL enabled = TRUE;
        if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) reduced_motion_ = !enabled;
    }
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    high_contrast_ = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                     (contrast.dwFlags & HCF_HIGHCONTRASTON);
}
void ListeningOverlay::ChangeState(State state, const std::wstring& label) {
    if (!window_ && !Initialize()) return;
    assert(ui_thread_ == GetCurrentThreadId());
    if (state_ == State::kHidden) opening_elapsed_ = 0;
    state_ = state;
    state_elapsed_ = 0;
    label_ = label;
    if (state != State::kListening) {
        locked_ = false;
        audio_level_.store(0.f, std::memory_order_relaxed);
    }
    QueryPerformanceCounter(&last_tick_);
    Reposition();
    Render();
    UpdateTimer();
}
void ListeningOverlay::HideWindow() {
    if (window_) {
        KillTimer(window_, kTimer);
        timer_running_ = false;
        timer_interval_ = 0;
        ShowWindow(window_, SW_HIDE);
    }
    shown_ = false;
}
void ListeningOverlay::Hide() {
    assert(!ui_thread_ || ui_thread_ == GetCurrentThreadId());
    state_ = State::kHidden;
    locked_ = false;
    audio_level_.store(0.f, std::memory_order_relaxed);
    wave_.Reset();
    ClearAnchor();
}
void ListeningOverlay::ClearAnchor() {
    assert(!ui_thread_ || ui_thread_ == GetCurrentThreadId());
    caret_ = view_ = cached_caret_ = {};
    quality_ = displayed_quality_ = AnchorQuality::kUnavailable;
    anchor_flags_ = 0;
    have_cached_caret_ = false;
    missing_since_ = 0;
    fallback_window_ = nullptr;
    placement_ = {};
    monitor_ = nullptr;
    HideWindow();
}
void ListeningOverlay::SetFallbackWindow(HWND target) {
    assert(!ui_thread_ || ui_thread_ == GetCurrentThreadId());
    fallback_window_ = target;
    Reposition(true); Render(); UpdateTimer();
}
void ListeningOverlay::ApplyAnchor(const RECT& caret, const RECT& view, std::uint32_t flags,
                                   AnchorQuality quality) {
    assert(!ui_thread_ || ui_thread_ == GetCurrentThreadId());
    caret_ = caret; view_ = view; anchor_flags_ = flags; quality_ = quality;
    const bool good = (quality == AnchorQuality::kExact || quality == AnchorQuality::kApproximate) &&
        !(flags & kClipped) && overlay_model::HasCaret(ToRect(caret));
    if (good) {
        cached_caret_ = caret;
        have_cached_caret_ = true;
        missing_since_ = 0;
    } else if ((flags & kLayoutPending) && have_cached_caret_) {
        if (!missing_since_) missing_since_ = GetTickCount64();
    } else {
        have_cached_caret_ = false;
        missing_since_ = 0;
    }
    Reposition(); Render(); UpdateTimer();
}
void ListeningOverlay::UpdateDpi(UINT dpi) {
    dpi_ = std::clamp(dpi ? dpi : 96u, 48u, 768u);
    width_ = MulDiv(122, static_cast<int>(dpi_), 96);
    height_ = MulDiv(32, static_cast<int>(dpi_), 96);
}
void ListeningOverlay::Reposition(bool snap) {
    if (!window_ || repositioning_) return;
    repositioning_ = true;
    if (fallback_window_ && (!IsWindow(fallback_window_) || !IsWindowVisible(fallback_window_) ||
                             IsIconic(fallback_window_))) {
        HideWindow(); placement_ = {}; displayed_quality_ = AnchorQuality::kUnavailable;
        repositioning_ = false; return;
    }
    RECT view = view_, caret = caret_, host{};
    const bool have_host = fallback_window_ && GetWindowRect(fallback_window_, &host) &&
                           overlay_model::HasArea(ToRect(host));
    bool precise = (quality_ == AnchorQuality::kExact || quality_ == AnchorQuality::kApproximate) &&
                   !(anchor_flags_ & kClipped) && overlay_model::HasCaret(ToRect(caret));
    displayed_quality_ = precise ? quality_ : AnchorQuality::kViewFallback;
    if (!precise && have_cached_caret_ && missing_since_ &&
        GetTickCount64() - missing_since_ <= kCachedAnchorMs) {
        caret = cached_caret_;
        precise = true;
        displayed_quality_ = AnchorQuality::kApproximate;
    }
    // Fullscreen switches may briefly leave TSF with a stale viewport and
    // caret from the previous window or monitor. Trust the verified host.
    if (have_host) {
        RECT clipped{};
        if (IntersectRect(&clipped, &view, &host)) view = clipped;
        else view = host;
        RECT bounds = host;
        InflateRect(&bounds, 4, 4);
        if (precise && !overlay_model::Contains(ToRect(bounds), ToRect(caret))) precise = false;
    }
    // Never anchor to an invisible target, an unrelated foreground window, or a mouse point.
    if (!precise && !overlay_model::HasArea(ToRect(view))) {
        placement_ = {};
        displayed_quality_ = AnchorQuality::kUnavailable;
        HideWindow();
        repositioning_ = false;
        return;
    }
    if (precise && overlay_model::HasArea(ToRect(view))) {
        RECT sanity = view;
        InflateRect(&sanity, 4, 4);
        const auto r = ToRect(caret);
        if (!overlay_model::Contains(ToRect(sanity), r)) {
            precise = false;
            displayed_quality_ = AnchorQuality::kViewFallback;
        }
    }
    RECT basis = precise ? caret : view;
    if (basis.right == basis.left) ++basis.right;
    HMONITOR monitor = MonitorFromRect(&basis, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) {
        HideWindow(); placement_ = {}; repositioning_ = false; return;
    }
    if (precise && !overlay_model::Intersects(ToRect(basis), ToRect(info.rcMonitor))) {
        precise = false;
        displayed_quality_ = AnchorQuality::kViewFallback;
    }
    const bool fullscreen = have_host && FillsMonitor(host, info.rcMonitor);
    const UINT next_dpi = MonitorDpi(monitor, window_);
    const bool changed_monitor = monitor != monitor_ || dpi_ != next_dpi;
    if (changed_monitor) { UpdateDpi(next_dpi); snap = true; }
    overlay_model::PlacementInput input;
    input.caret = ToRect(caret); input.view = ToRect(view); input.work = ToRect(info.rcWork);
    input.has_caret = precise;
    input.candidate_visible = (anchor_flags_ & kCandidateVisible) != 0;
    input.scale = dpi_ / 96.0;
    if (!changed_monitor) input.previous = placement_;
    auto next = overlay_model::Place(input);
    // Some web editors expose an empty/clipped view or the entire document
    // as a caret. Keep a visible fallback inside the actual host monitor.
    if (fullscreen && (!next.visible || !next.precise)) {
        input.view = ToRect(host);
        input.has_caret = false;
        input.previous = {};
        next = overlay_model::FullscreenFallback(input);
    }
    if (!next.visible) {
        HideWindow(); placement_ = next; displayed_quality_ = AnchorQuality::kUnavailable;
        repositioning_ = false; return;
    }
    if (!next.precise) displayed_quality_ = AnchorQuality::kViewFallback;
    // Vertical changes/side flips are immediate so interpolation cannot cross the text line.
    snap = snap || !placement_.visible || !shown_ || reduced_motion_ ||
           next.side != placement_.side || next.bounds.top != placement_.bounds.top ||
           std::abs(next.bounds.left - x_) > 96.0 * input.scale;
    placement_ = next;
    monitor_ = monitor;
    if (snap) { x_ = next.bounds.left; y_ = next.bounds.top; }
    repositioning_ = false;
}
void ListeningOverlay::RefreshVisibility() {
    if (state_ == State::kHidden || !window_ || !fallback_window_ || rendering_ || repositioning_) return;
    const ULONGLONG now = GetTickCount64();
    if (now < next_visibility_check_) return;
    next_visibility_check_ = now + kVisibilityCheckMs;
    if (!IsWindowVisible(fallback_window_) || IsIconic(fallback_window_)) {
        Reposition(); // Invalidate placement too, so this animation tick cannot re-show it.
        return;
    }
    const auto foreground = GetForegroundWindow();
    if (foreground && foreground != fallback_window_) return;
    Reposition();
    if (!placement_.visible) return;
    if (!shown_ || !IsWindowVisible(window_)) {
        // Never bring back a finished notification after it has expired.
        if (state_ == State::kSuccess || state_ == State::kFailure || state_ == State::kCancelled) return;
        shown_ = false;
        Render();
        UpdateTimer();
        return;
    }
    if (!(GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) ||
        CoveredByHost(window_, fallback_window_)) {
        SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0, kRaiseFlags);
    }
}
void ListeningOverlay::UpdateTimer() {
    if (!window_) return;
    if (state_ == State::kHidden || !placement_.visible || !shown_) {
        KillTimer(window_, kTimer); timer_running_ = false; timer_interval_ = 0; return;
    }
    const UINT interval = reduced_motion_ ? 100 : kFrameMs;
    // Repeated anchor events must not reset the timer and starve animation.
    if (timer_running_ && timer_interval_ == interval) return;
    if (!SetTimer(window_, kTimer, interval, nullptr)) {
        timer_running_ = false; timer_interval_ = 0; return;
    }
    if (!timer_running_) QueryPerformanceCounter(&last_tick_);
    timer_running_ = true;
    timer_interval_ = interval;
}
void ListeningOverlay::Tick() {
    if (state_ == State::kHidden || !placement_.visible) { HideWindow(); return; }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    double dt = clock_frequency_.QuadPart > 0
        ? static_cast<double>(now.QuadPart - last_tick_.QuadPart) / clock_frequency_.QuadPart : .02;
    last_tick_ = now;
    dt = std::max(0.0, dt);
    state_elapsed_ += dt;
    opening_elapsed_ += dt;
    if ((state_ == State::kSuccess && state_elapsed_ >= .35) ||
        (state_ == State::kCancelled && state_elapsed_ >= .15) ||
        (state_ == State::kFailure && state_elapsed_ >= 2.8)) { Hide(); return; }
    RefreshVisibility();
    if (missing_since_ || !monitor_) Reposition();
    if (!placement_.visible) return;
    const double blend = reduced_motion_ ? 1.0 : 1.0 - std::exp(-dt / .04);
    x_ += (placement_.bounds.left - x_) * blend;
    y_ += (placement_.bounds.top - y_) * blend;
    if (std::abs(x_ - placement_.bounds.left) < .2) x_ = placement_.bounds.left;
    if (std::abs(y_ - placement_.bounds.top) < .2) y_ = placement_.bounds.top;
    wave_.Advance(dt, state_ == State::kListening ? audio_level_.load(std::memory_order_relaxed) : 0.f);
    Render();
}

bool ListeningOverlay::EnsureResources() {
    auto& r = *resources_;
    if (!r.factory && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &r.factory))) return false;
    if (!r.write_factory && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&r.write_factory)))) return false;
    if (!r.format) {
        if (FAILED(r.write_factory->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
            DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            12.f, L"zh-cn", &r.format))) return false;
        r.format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        r.format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        r.write_factory->CreateEllipsisTrimmingSign(r.format, &r.ellipsis);
    }
    if (!r.dc) {
        r.dc = CreateCompatibleDC(nullptr);
        if (!r.dc) return false;
    }
    if (!r.dib || r.width != width_ || r.height != height_) {
        r.ReleaseBitmap();
        BITMAPINFO bitmap{};
        bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap.bmiHeader.biWidth = width_;
        bitmap.bmiHeader.biHeight = -height_;
        bitmap.bmiHeader.biPlanes = 1;
        bitmap.bmiHeader.biBitCount = 32;
        bitmap.bmiHeader.biCompression = BI_RGB;
        r.dib = CreateDIBSection(r.dc, &bitmap, DIB_RGB_COLORS, &r.bits, nullptr, 0);
        if (!r.dib || !r.bits) return false;
        const auto previous = SelectObject(r.dc, r.dib);
        if (!previous || previous == HGDI_ERROR) { r.ReleaseBitmap(); return false; }
        if (!r.original_bitmap) r.original_bitmap = previous;
        r.width = width_; r.height = height_;
    }
    if (!r.target) {
        auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(r.factory->CreateDCRenderTarget(&props, &r.target))) return false;
        if (FAILED(r.target->CreateSolidColorBrush(D2D1::ColorF(1.f, 1.f, 1.f), &r.solid))) {
            r.ReleaseTarget(); return false;
        }
        const D2D1_GRADIENT_STOP stops[] = {
            {0.f, D2D1::ColorF(19.f/255, 191.f/255, 204.f/255)},
            {1.f, D2D1::ColorF(79.f/255, 132.f/255, 1.f)},
        };
        if (FAILED(r.target->CreateGradientStopCollection(stops, 2, &r.stops)) ||
            FAILED(r.target->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(20, 0), D2D1::Point2F(102, 0)),
                r.stops, &r.gradient))) { r.ReleaseTarget(); return false; }
        r.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
    RECT bounds{0, 0, width_, height_};
    if (FAILED(r.target->BindDC(r.dc, &bounds))) { r.ReleaseTarget(); return false; }
    if (!label_.empty() && (!r.text || r.text_value != label_)) {
        Release(r.text);
        if (FAILED(r.write_factory->CreateTextLayout(label_.data(), static_cast<UINT32>(label_.size()),
            r.format, 78.f, 30.f, &r.text))) return false;
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        r.text->SetTrimming(&trim, r.ellipsis);
        r.text_value = label_;
    }
    return true;
}
void ListeningOverlay::Render() {
    if (rendering_ || !window_ || state_ == State::kHidden || !placement_.visible) return;
    rendering_ = true;
    struct EndRender { bool& flag; ~EndRender() { flag = false; } } end_render{rendering_};
    assert(ui_thread_ == GetCurrentThreadId());
    if (!EnsureResources()) { HideWindow(); return; }
    auto& r = *resources_;
    auto* draw = r.target;
    const float scale = dpi_ / 96.f;
    draw->BeginDraw();
    draw->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
    draw->Clear(D2D1::ColorF(0, 0.f));
    const float p = reduced_motion_ ? 1.f : static_cast<float>(std::clamp(opening_elapsed_ / .25, 0.0, 1.0));
    const float open = 1.f - (1.f - p) * (1.f - p);
    const float body_width = 60.f + 62.f * open;
    const float left = (122.f - body_width) * .5f;
    const auto outer = D2D1::RoundedRect(D2D1::RectF(left + .5f, .5f, 121.5f - left, 31.5f), 15.5f, 15.5f);
    r.solid->SetColor(high_contrast_ ? Color(GetSysColor(COLOR_WINDOW)) : D2D1::ColorF(.05f, .05f, .05f, .94f));
    draw->FillRoundedRectangle(outer, r.solid);
    r.solid->SetColor(high_contrast_ ? Color(GetSysColor(COLOR_WINDOWTEXT)) : D2D1::ColorF(.24f, .24f, .24f, .95f));
    draw->DrawRoundedRectangle(outer, r.solid, 1.f);
    if (!high_contrast_) {
        r.solid->SetColor(D2D1::ColorF(1.f, 1.f, 1.f, .05f));
        draw->DrawRoundedRectangle(D2D1::RoundedRect(
            D2D1::RectF(left + 1.5f, 1.5f, 120.5f - left, 30.5f), 14.5f, 14.5f), r.solid, 1.f);
    }
    draw->PushAxisAlignedClip(D2D1::RectF(left + 4, 4, 118 - left, 28), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    r.gradient->SetOpacity(open);
    const auto ink = high_contrast_ ? Color(GetSysColor(COLOR_WINDOWTEXT)) : D2D1::ColorF(.9f, .94f, .96f, open);
    r.solid->SetColor(ink);
    if (state_ == State::kListening) {
        const auto& bars = wave_.Bars();
        for (std::size_t i = 0; i < bars.size(); ++i) {
            float level = bars[i];
            if (reduced_motion_) {
                const float position = static_cast<float>(i) / 20.f;
                level = wave_.Envelope() * (1.f - .55f * std::abs(position * 2.f - 1.f));
            }
            const float h = overlay_model::WaveModel::Height(level);
            const float x = 20.f + static_cast<float>(i) * 4.f;
            draw->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, 16.f - h/2, x+2, 16.f+h/2), 1, 1),
                                       high_contrast_ ? static_cast<ID2D1Brush*>(r.solid) : r.gradient);
        }
        if (locked_) {
            draw->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(109, 15, 115, 21), 1, 1), r.solid, .9f);
            draw->DrawLine(D2D1::Point2F(110, 15), D2D1::Point2F(110, 12), r.solid, 1);
            draw->DrawLine(D2D1::Point2F(110, 12), D2D1::Point2F(114, 12), r.solid, 1);
            draw->DrawLine(D2D1::Point2F(114, 12), D2D1::Point2F(114, 15), r.solid, 1);
        }
    } else {
        if (state_ == State::kPreparing || state_ == State::kProcessing) {
            for (int i = 0; i < 3; ++i) {
                const float activity = reduced_motion_ ? .5f : static_cast<float>(.5 + .5 * std::sin(state_elapsed_ * 5 - i));
                if (!high_contrast_) r.solid->SetColor(D2D1::ColorF(19.f/255, 191.f/255, 204.f/255, .4f + .6f*activity));
                const float h = state_ == State::kProcessing ? 3.f + 4.f * activity : 3.f;
                draw->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(16.f+i*5, 16-h/2, 18.f+i*5, 16+h/2), 1, 1), r.solid);
            }
        } else if (state_ == State::kSuccess) {
            if (!high_contrast_) r.solid->SetColor(D2D1::ColorF(.35f, .85f, .68f));
            draw->DrawLine(D2D1::Point2F(16, 16), D2D1::Point2F(20, 20), r.solid, 1.7f);
            draw->DrawLine(D2D1::Point2F(20, 20), D2D1::Point2F(27, 12), r.solid, 1.7f);
        } else if (state_ == State::kCancelled) {
            draw->DrawLine(D2D1::Point2F(17, 12), D2D1::Point2F(25, 20), r.solid, 1.4f);
            draw->DrawLine(D2D1::Point2F(17, 20), D2D1::Point2F(25, 12), r.solid, 1.4f);
        } else if (state_ == State::kFailure) {
            if (!high_contrast_) r.solid->SetColor(D2D1::ColorF(1.f, .72f, .36f));
            draw->DrawLine(D2D1::Point2F(21, 10), D2D1::Point2F(21, 17), r.solid, 1.7f);
            draw->FillEllipse(D2D1::Ellipse(D2D1::Point2F(21, 21), 1, 1), r.solid);
        } else {
            draw->DrawLine(D2D1::Point2F(17, 11), D2D1::Point2F(17, 20), r.solid, 1.5f);
            draw->DrawLine(D2D1::Point2F(17, 20), D2D1::Point2F(27, 20), r.solid, 1.5f);
            draw->DrawLine(D2D1::Point2F(23, 16), D2D1::Point2F(27, 20), r.solid, 1.5f);
        }
        r.solid->SetColor(ink);
        if (r.text) draw->DrawTextLayout(D2D1::Point2F(35, 1), r.text, r.solid, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    draw->PopAxisAlignedClip();
    const HRESULT result = draw->EndDraw();
    if (FAILED(result)) {
        r.ReleaseTarget();
        // Keep the last good frame and rebuild device-dependent objects on the
        // next visible timer tick. Hidden windows never run a recovery timer.
        if (result != D2DERR_RECREATE_TARGET || !shown_) HideWindow();
        return;
    }
    POINT destination{static_cast<LONG>(std::lround(x_)), static_cast<LONG>(std::lround(y_))};
    SIZE size{width_, height_};
    POINT source{};
    double fade = 1;
    if (!reduced_motion_ && state_ == State::kCancelled) fade = std::clamp(1.0 - state_elapsed_ / .15, 0.0, 1.0);
    BLENDFUNCTION blend{AC_SRC_OVER, 0, static_cast<BYTE>(std::lround(255 * fade)), AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(window_, nullptr, &destination, &size, r.dc, &source, 0, &blend, ULW_ALPHA)) {
        HideWindow(); return;
    }
    if (!shown_) {
        shown_ = SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0, kRaiseFlags) != FALSE;
        if (!shown_) return;
        QueryPerformanceCounter(&last_tick_);
    }
}

LRESULT CALLBACK ListeningOverlay::WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* overlay = reinterpret_cast<ListeningOverlay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        overlay = static_cast<ListeningOverlay*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        overlay->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(overlay));
    }
    return overlay ? overlay->HandleMessage(message, wparam, lparam) : DefWindowProcW(window, message, wparam, lparam);
}
LRESULT ListeningOverlay::HandleMessage(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_TIMER:
        if (wparam == kTimer) { Tick(); return 0; }
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(window_, &paint); EndPaint(window_, &paint);
        Render(); return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_DPICHANGED:
        UpdateDpi(HIWORD(wparam));
        // The suggested rectangle is for generic windows. Re-run our anchor
        // geometry with the new monitor size instead of allowing a text overlap.
        if (!repositioning_) { Reposition(true); Render(); UpdateTimer(); }
        return 0;
    case WM_DISPLAYCHANGE:
        Reposition(true); Render(); UpdateTimer(); return 0;
    case WM_SETTINGCHANGE:
        RefreshSystemSettings(); Reposition(true); Render(); UpdateTimer(); return 0;
    case WM_NCDESTROY: {
        const HWND old = window_;
        SetWindowLongPtrW(old, GWLP_USERDATA, 0);
        window_ = nullptr; shown_ = timer_running_ = false;
        return DefWindowProcW(old, message, wparam, lparam);
    }
    default: break;
    }
    return DefWindowProcW(window_, message, wparam, lparam);
}
} // namespace voice_tsf_poc
