#include "ui/overlay_model.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

using namespace voice_tsf_poc::overlay_model;
static PlacementInput Input() {
    PlacementInput in;
    in.caret = {500, 400, 501, 420};
    in.view = {100, 100, 1200, 900};
    in.work = {0, 0, 1920, 1080};
    in.has_caret = true;
    return in;
}
static void Geometry() {
    auto in = Input();
    auto p = Place(in);
    assert(p.visible && p.precise && p.side == Side::kBelow);
    assert(p.bounds.left == 480 && p.bounds.top == 432);
    assert(p.bounds.right - p.bounds.left == 122 && p.bounds.bottom - p.bounds.top == 32);
    in.candidate_visible = true;
    p = Place(in);
    assert(p.visible && p.side == Side::kAbove && p.bounds.bottom == 388);
    in = Input(); in.scale = 1.5;
    p = Place(in);
    assert(p.bounds.right - p.bounds.left == 183 && p.bounds.bottom - p.bounds.top == 48);
    assert(p.bounds.top == 438);
    in = Input();
    in.work = {-1920, -1080, 0, 0}; in.view = {-1800, -900, -100, -100};
    in.caret = {-1300, -500, -1299, -480};
    p = Place(in);
    assert(p.visible && p.bounds.left < 0 && p.bounds.bottom < 0 && Contains(in.work, p.bounds));
    in = Input(); p = Place(in); in.previous = p;
    in.caret.left += 25; in.caret.right += 25;
    auto held = Place(in);
    assert(held.bounds.left == p.bounds.left);
    in.previous = held; in.caret.left += 25; in.caret.right += 25;
    auto moved = Place(in);
    assert(moved.bounds.left > held.bounds.left); // Cannot drift indefinitely inside a per-event dead zone.
    in = Input(); in.caret = {1900, 1020, 1901, 1040};
    p = Place(in);
    assert(p.visible && p.side == Side::kAbove && Contains(in.work, p.bounds));
    in.previous = p; in.caret = {1900, 990, 1901, 1010};
    p = Place(in); assert(p.side == Side::kAbove);
    in.previous = p; in.caret = {1900, 960, 1901, 980};
    p = Place(in); assert(p.side == Side::kBelow);
    in = Input(); in.has_caret = false;
    p = Place(in);
    assert(p.visible && !p.precise && p.side == Side::kViewEdge && Contains(in.view, p.bounds));
    in.view = {}; assert(!Place(in).visible);
    in = Input(); in.work = {0, 0, 100, 50}; assert(!Place(in).visible);
    in = Input(); in.scale = 2;
    in.view = {0, 0, 2880, 1920}; in.work = {0, 0, 2880, 1824};
    p = FullscreenFallback(in);
    assert(p.visible && !p.precise && p.bounds.left == 1318 && p.bounds.right == 1562);
    assert(p.bounds.top == 1648 && p.bounds.bottom == 1712);
    in.view = {-2880, -1920, 0, 0}; in.work = {-2880, -1920, 0, -96};
    p = FullscreenFallback(in);
    assert(p.visible && Contains(in.work, p.bounds) && p.bounds.left + p.bounds.right == -2880);
    in.view = {0, 0, 2880, 1920}; assert(!FullscreenFallback(in).visible);
    in.work = {0, 0, 200, 100}; assert(!FullscreenFallback(in).visible);
    // Sweep all edges, negative desktops, small work areas and mixed scaling.
    for (double scale : {.75, 1., 1.5, 2., 3.}) {
        for (int origin : {-2500, 0, 1500}) {
            for (int h : {70, 160, 700, 1080}) {
                for (int x = -100; x < 1400; x += 61) {
                    for (int y = -20; y < h + 40; y += 37) {
                        in = Input(); in.scale = scale;
                        in.work = {origin, -300, origin + 1280, -300 + h};
                        in.view = {origin+50, -280, origin+1200, -320+h};
                        in.caret = {origin+x, -300+y, origin+x+1, -280+y};
                        in.candidate_visible = (x % 2) != 0;
                        p = Place(in);
                        if (!p.visible) continue;
                        const int margin = static_cast<int>(std::lround(12*scale));
                        const Rect allowed{in.work.left+margin, in.work.top+margin,
                                            in.work.right-margin, in.work.bottom-margin};
                        assert(Contains(allowed, p.bounds));
                        const int guard = static_cast<int>(std::lround(2*scale));
                        const Rect line{in.view.left, in.caret.top-guard, in.view.right, in.caret.bottom+guard};
                        assert(!Intersects(line, p.bounds));
                    }
                }
            }
        }
    }
}
static void Meter() {
    assert(RmsToLevel(0) == 0 && RmsToLevel(-1) == 0);
    assert(RmsToLevel(std::numeric_limits<float>::quiet_NaN()) == 0);
    assert(RmsToLevel(std::numeric_limits<float>::infinity()) == 0);
    assert(RmsToLevel(.001f) == 0);
    assert(RmsToLevel(.01f) > .1f && RmsToLevel(.01f) < .5f);
    assert(RmsToLevel(.08f) > .99f && RmsToLevel(1) == 1);
    assert(RmsToLevel(.02f, -20, -30) == 0);
    float previous = 0;
    for (int i = 1; i <= 1000; ++i) {
        const float level = RmsToLevel(i / 1000.f);
        assert(level >= previous && level <= 1); previous = level;
    }
}
static void Wave() {
    WaveModel silent;
    for (int i = 0; i < 300; ++i) silent.Advance(.02, 0);
    for (float b : silent.Bars()) assert(b == 0 && WaveModel::Height(b) == 4.f);
    WaveModel regular, irregular;
    for (int i = 0; i < 30; ++i) regular.Advance(.02, .8f);
    for (int i = 0; i < 30; ++i) { irregular.Advance(.007, .8f); irregular.Advance(.013, .8f); }
    for (std::size_t i = 0; i < 21; ++i) assert(std::abs(regular.Bars()[i]-irregular.Bars()[i]) < 1e-5);
    WaveModel delayed, fine;
    delayed.Advance(.18, .7f);
    for (int i = 0; i < 9; ++i) fine.Advance(.02, .7f);
    for (std::size_t i = 0; i < 21; ++i) assert(std::abs(delayed.Bars()[i]-fine.Bars()[i]) < 1e-5);
    WaveModel onset;
    onset.Advance(.04, 1);
    float center = 0, sides = 0;
    for (std::size_t i = 0; i < 21; ++i) {
        if (i >= 7 && i < 14) center = std::max(center, onset.Bars()[i]);
        else sides = std::max(sides, onset.Bars()[i]);
    }
    assert(center > 0 && sides == 0); // Center triggers before side groups.
    for (int i = 0; i < 300; ++i) {
        regular.Advance(.02, i < 100 ? 1.f : 0.f);
        for (float b : regular.Bars()) {
            assert(std::isfinite(b) && b >= 0 && b <= 1);
            assert(WaveModel::Height(b) >= 4 && WaveModel::Height(b) <= 18);
        }
    }
    for (float b : regular.Bars()) assert(WaveModel::Height(b) == 4);
    regular.Advance(10, 0);
    for (float b : regular.Bars()) assert(b == 0);
    regular.Advance(.02, std::numeric_limits<float>::quiet_NaN());
    assert(std::isfinite(regular.Envelope()));
}
int main() {
    Geometry(); Meter(); Wave();
    std::cout << "overlay model: geometry sweep, RMS calibration and timed wave checks passed\n";
}
