#pragma once
// Window-free geometry and metering. Coordinates are signed physical pixels;
// only design constants are multiplied by monitor scale.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace voice_tsf_poc::overlay_model {
struct Rect { int left = 0, top = 0, right = 0, bottom = 0; };
inline bool HasArea(Rect r) { return r.right > r.left && r.bottom > r.top; }
inline bool HasCaret(Rect r) { return r.right >= r.left && r.bottom > r.top; }
inline bool Intersects(Rect a, Rect b) {
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}
inline bool Contains(Rect a, Rect b) {
    return b.left >= a.left && b.right <= a.right && b.top >= a.top && b.bottom <= a.bottom;
}
enum class Side { kNone, kBelow, kAbove, kRight, kLeft, kViewEdge };
struct Placement {
    Rect bounds, caret;
    Side side = Side::kNone;
    bool visible = false, precise = false;
};
struct PlacementInput {
    Rect caret, view, work;
    double scale = 1;
    bool has_caret = false, candidate_visible = false;
    Placement previous;
};
inline Placement Place(const PlacementInput& in) {
    Placement out;
    if (!HasArea(in.work)) return out;
    const double scale = std::clamp(in.scale, 0.5, 8.0);
    const auto px = [scale](double dip) { return static_cast<int>(std::lround(dip * scale)); };
    const int width = px(122), height = px(32), gap = px(12), margin = px(12);
    const Rect area{in.work.left + margin, in.work.top + margin,
                    in.work.right - margin, in.work.bottom - margin};
    if (area.right - area.left < width || area.bottom - area.top < height) return out;
    const bool exact = in.has_caret && HasCaret(in.caret);
    const Rect line{HasArea(in.view) ? in.view.left : in.caret.left - gap,
                    in.caret.top - px(2),
                    HasArea(in.view) ? in.view.right : in.caret.right + gap,
                    in.caret.bottom + px(2)};
    const auto candidate = [&](int x, int y, Side side) {
        Placement p;
        x = std::clamp(x, area.left, area.right - width);
        p.bounds = {x, y, x + width, y + height};
        p.caret = in.caret;
        p.side = side;
        p.precise = exact && side != Side::kViewEdge;
        p.visible = Contains(area, p.bounds) && (!exact || !Intersects(p.bounds, line));
        return p;
    };
    if (exact) {
        int x = in.caret.left - px(20);
        const bool same_line = in.previous.visible && in.previous.precise &&
            std::abs(in.caret.top - in.previous.caret.top) <= px(2) &&
            std::abs(in.caret.bottom - in.previous.caret.bottom) <= px(2);
        if (same_line && std::abs(in.caret.left - (in.previous.bounds.left + px(20))) <= px(32))
            x = in.previous.bounds.left;
        auto below = candidate(x, in.caret.bottom + gap, Side::kBelow);
        auto above = candidate(x, in.caret.top - gap - height, Side::kAbove);
        if (same_line && in.previous.side == Side::kBelow && below.visible &&
            std::abs(below.bounds.top - in.previous.bounds.top) <= px(2)) {
            below.bounds.top = in.previous.bounds.top;
            below.bounds.bottom = in.previous.bounds.bottom;
        }
        if (same_line && in.previous.side == Side::kAbove && above.visible &&
            std::abs(above.bounds.top - in.previous.bounds.top) <= px(2)) {
            above.bounds.top = in.previous.bounds.top;
            above.bounds.bottom = in.previous.bounds.bottom;
        }
        const bool keep_above = in.previous.visible && in.previous.side == Side::kAbove &&
                                below.bounds.bottom + px(16) > area.bottom;
        if ((in.candidate_visible || keep_above) && above.visible) return above;
        if (!in.candidate_visible && below.visible) return below;
        if (above.visible) return above;
        if (HasArea(in.view)) {
            auto right = candidate(in.view.right + gap, in.caret.top, Side::kRight);
            if (right.visible) return right;
            auto left = candidate(in.view.left - gap - width, in.caret.top, Side::kLeft);
            if (left.visible) return left;
        }
    }
    if (!HasArea(in.view)) return out;
    const Rect visible_view{std::max(in.view.left, area.left), std::max(in.view.top, area.top),
                            std::min(in.view.right, area.right), std::min(in.view.bottom, area.bottom)};
    if (!HasArea(visible_view)) return out;
    for (int y : {visible_view.bottom - gap - height, visible_view.top + gap,
                  visible_view.bottom + gap, visible_view.top - gap - height}) {
        auto p = candidate(visible_view.right - gap - width, y, Side::kViewEdge);
        if (in.candidate_visible && exact && p.bounds.top >= in.caret.bottom &&
            p.bounds.top < in.caret.bottom + px(160)) continue;
        if (p.visible) return p;
    }
    return out;
}

// With no trustworthy insertion point, keep the waveform easy to find in a
// fullscreen page. Stay inside both the visible host and the work area.
inline Placement FullscreenFallback(const PlacementInput& in) {
    if (!HasArea(in.view) || !HasArea(in.work)) return {};
    Rect usable{std::max(in.view.left, in.work.left), std::max(in.view.top, in.work.top),
                std::min(in.view.right, in.work.right), std::min(in.view.bottom, in.work.bottom)};
    const double scale = std::clamp(in.scale, 0.5, 8.0);
    const auto px = [scale](double dip) { return static_cast<int>(std::lround(dip * scale)); };
    const int w = px(122), h = px(32), margin = px(12);
    const int width = usable.right - usable.left, height = usable.bottom - usable.top;
    if (width < w + 2*margin || height < h + 2*margin) return {};
    const int x = usable.left + (width-w)/2;
    const int y = usable.bottom - h - std::min(px(56), height-h-margin);
    return {{x,y,x+w,y+h}, {}, Side::kViewEdge, true, false};
}

// Display calibration, not ASR gain. Measured microphone settings can replace
// the -58 dBFS noise floor / -22 dBFS full-activity reference.
inline float RmsToLevel(float rms, float noise_dbfs = -58.f, float reference_dbfs = -22.f) {
    if (!std::isfinite(rms) || rms <= 0 || !std::isfinite(noise_dbfs) ||
        !std::isfinite(reference_dbfs) || reference_dbfs <= noise_dbfs + 6.f) return 0;
    const float db = 20.f * std::log10(std::min(rms, 1.f));
    return std::pow(std::clamp((db - noise_dbfs) / (reference_dbfs - noise_dbfs), 0.f, 1.f), 1.8f);
}
class WaveModel {
  public:
    static constexpr std::size_t kBars = 21;
    void Reset() { *this = WaveModel{}; }
    void Advance(double dt, float input) {
        if (!std::isfinite(dt) || dt <= 0) return;
        input = std::isfinite(input) ? std::clamp(input, 0.f, 1.f) : 0.f;
        // Never replay seconds of invisible pulses after a suspended UI.
        if (dt > 1.0) { Reset(); dt = 0.02; }
        remainder_ += dt;
        while (remainder_ + 1e-9 >= .02) {
            remainder_ -= .02;
            time_ += .02;
            envelope_ = input >= envelope_ ? input : envelope_ + .06f * (input - envelope_);
            peak_ = std::max(peak_, envelope_);
            // Immediate speech-onset feedback is our calibrated-meter adaptation.
            if ((!started_ && peak_ > .02f) || (started_ && time_ - current_.start >= .4 - 1e-9)) {
                previous_ = current_;
                current_.start = time_;
                current_.level = peak_;
                for (int group = 0; group < 3; ++group) {
                    seed_ = seed_ * 1664525u + 1013904223u;
                    current_.peaks[group] = 2 + static_cast<int>((seed_ >> 16) % 3);
                    current_.gains[group] = group == 1 ? 1.f : .4f + .1f * ((seed_ & 65535u) / 65535.f);
                }
                started_ = true;
                peak_ = 0;
            }
        }
        const double t = time_ + remainder_;
        for (std::size_t i = 0; i < kBars; ++i)
            bars_[i] = std::clamp(std::max(Pulse(current_, i, t), Pulse(previous_, i, t)), 0.f, 1.f);
    }
    const std::array<float, kBars>& Bars() const { return bars_; }
    float Envelope() const { return envelope_; }
    static float Height(float level) { return 18.f * std::clamp(level * 1.2f, 2.f / 9.f, 1.f); }
  private:
    struct Round {
        double start = -10;
        float level = 0;
        std::array<int, 3> peaks{3, 3, 3};
        std::array<float, 3> gains{.45f, 1.f, .45f};
    };
    static float Pulse(const Round& round, std::size_t index, double time) {
        const auto group = index / 7;
        const int distance = std::abs(static_cast<int>(index % 7) - round.peaks[group]);
        const double delay = (group == 1 ? 0 : .04) + (distance == 0 ? 0 : distance == 1 ? .04 : .08);
        const double t = (time - round.start - delay) / .4;
        if (t < 0 || t >= 1) return 0;
        const float ratio = distance == 0 ? 1.f : distance == 1 ? .7f : .5f;
        const float shape = static_cast<float>(.5 - .5 * std::cos(t * 6.283185307179586));
        return shape * ratio * round.gains[group] * round.level;
    }
    double time_ = 0, remainder_ = 0;
    float envelope_ = 0, peak_ = 0;
    bool started_ = false;
    std::uint32_t seed_ = 0x786f696d;
    Round current_, previous_;
    std::array<float, kBars> bars_{};
};
} // namespace voice_tsf_poc::overlay_model
