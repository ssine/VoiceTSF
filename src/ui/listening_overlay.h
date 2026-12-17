#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include "ui/overlay_model.h"

namespace voice_tsf_poc {
class ListeningOverlay final {
  public:
    enum class State { kHidden, kPreparing, kListening, kProcessing, kCommitting,
                       kSuccess, kCancelled, kFailure };
    enum class AnchorQuality { kUnavailable, kExact, kApproximate, kViewFallback };
    enum AnchorFlags : std::uint32_t {
        kAnchorNone = 0, kCandidateVisible = 1u << 0,
        kLayoutPending = 1u << 1, kClipped = 1u << 2,
    };
    ListeningOverlay();
    ~ListeningOverlay();
    ListeningOverlay(const ListeningOverlay&) = delete;
    ListeningOverlay& operator=(const ListeningOverlay&) = delete;
    // All methods except SetAudioLevel/SetAudioRms belong to the UI thread.
    bool Initialize();
    void ShowPreparing();
    void ShowListening(bool locked);
    void SetLocked(bool locked);
    void ShowProcessing();
    void ShowCommitting();
    void ShowSuccess();
    void ShowCancelled();
    void ShowFailure(const std::wstring& reason = L"输入失败");
    void Hide();
    void SetAudioLevel(float normalized_level); // Compatibility / synthetic demo.
    void SetAudioRms(float rms);                // Raw float PCM RMS, before gain.
    void SetRmsCalibration(float noise_dbfs, float reference_dbfs);
    void SetReducedMotion(bool reduced);
    // Caller validates session/context/generation and normalizes coordinates to
    // signed virtual-desktop physical pixels before publishing this snapshot.
    void ApplyAnchor(const RECT& caret, const RECT& view, std::uint32_t flags,
                     AnchorQuality quality);
    void SetFallbackWindow(HWND verified_target);
    // Called by the existing UI heartbeat even if a transient placement or
    // layered-window failure stopped the animation timer.
    void RefreshVisibility();
    void ClearAnchor();
    State CurrentState() const { return state_; }
    AnchorQuality CurrentAnchorQuality() const { return displayed_quality_; }
  private:
    struct Resources;
    static LRESULT CALLBACK WindowProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT HandleMessage(UINT, WPARAM, LPARAM);
    void ChangeState(State state, const std::wstring& label);
    void Reposition(bool snap = false);
    void Tick();
    void Render();
    bool EnsureResources();
    void RefreshSystemSettings();
    void UpdateTimer();
    void HideWindow();
    void UpdateDpi(UINT dpi);
    HWND window_ = nullptr, fallback_window_ = nullptr;
    DWORD ui_thread_ = 0;
    std::unique_ptr<Resources> resources_;
    State state_ = State::kHidden;
    AnchorQuality quality_ = AnchorQuality::kUnavailable;
    AnchorQuality displayed_quality_ = AnchorQuality::kUnavailable;
    RECT caret_{}, view_{}, cached_caret_{};
    std::uint32_t anchor_flags_ = 0;
    ULONGLONG missing_since_ = 0, next_visibility_check_ = 0;
    bool have_cached_caret_ = false;
    bool locked_ = false, shown_ = false, timer_running_ = false;
    UINT timer_interval_ = 0;
    bool reduced_motion_ = false, motion_override_ = false, repositioning_ = false;
    bool rendering_ = false;
    bool high_contrast_ = false;
    std::atomic<float> audio_level_{0};
    std::atomic<float> noise_dbfs_{-58.f}, reference_dbfs_{-22.f};
    overlay_model::WaveModel wave_;
    overlay_model::Placement placement_;
    HMONITOR monitor_ = nullptr;
    UINT dpi_ = 96;
    int width_ = 122, height_ = 32;
    double x_ = 0, y_ = 0, state_elapsed_ = 0, opening_elapsed_ = 0;
    LARGE_INTEGER clock_frequency_{}, last_tick_{};
    std::wstring label_;
};
} // namespace voice_tsf_poc
