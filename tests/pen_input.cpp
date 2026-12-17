#include "input/pen_hold.h"
#include <cassert>
#include <iostream>

using namespace voice_tsf_poc;
using A = PenHold::Action;
constexpr PenSample hover{true,false,false,false}, held{true,true,false,false};
constexpr PenSample off{false,false,false,false}, touch{true,true,true,false}, eraser{true,true,false,true};

int main() {
    PenHold state;
    // Replay the two real hover gestures, including range loss while held.
    assert(state.Feed(hover,12234)==A::None);
    assert(state.Feed(hover,13250)==A::None);
    assert(state.Feed(held,13266)==A::Arm);
    for(unsigned t=13267;t<13566;++t)assert(state.Feed(held,t)==A::None);
    assert(state.Feed(held,13566)==A::Start);
    for(unsigned t=13567;t<15172;++t)assert(state.Feed(held,t)==A::None);
    assert(state.Feed(hover,15172)==A::Stop);
    assert(state.Feed(hover,16531)==A::None);
    assert(state.Feed(held,16547)==A::Arm);
    assert(state.Feed(held,16875)==A::Start);
    assert(state.Feed(held,17400)==A::None);
    assert(state.Feed(off,17797)==A::Stop);
    assert(state.Feed(held,17830)==A::None);
    assert(state.Feed(held,18140)==A::None);
    assert(!state.Busy());

    for(const auto sample:{hover,off,touch,eraser}){
        state.Reset();
        assert(state.Feed(hover,0)==A::None);
        assert(state.Feed(held,10)==A::Arm);
        assert(state.Feed(sample,309)==A::None);
        assert(!state.Busy());
        state.Reset();
        assert(state.Feed(hover,0)==A::None);
        assert(state.Feed(held,10)==A::Arm);
        assert(state.Feed(held,310)==A::Start);
        assert(state.Feed(sample,311)==(sample.Hover()||!sample.in_range?A::Stop:A::Cancel));
        assert(state.Reset()==A::None);
    }

    // No initial hotkey from a button already held on entry, tip contact,
    // a stale previous hover, or a disconnected device.
    for(const auto sample:{held,touch,off,eraser}){
        state.Reset();
        assert(state.Feed(sample,5)==A::None);
        assert(state.Feed(held,10)==A::None);
        assert(state.Feed(held,400)==A::None);
    }
    state.Feed(hover,500);
    assert(state.Feed(held,1300)==A::None);
    state.Feed(hover,1350);
    assert(state.Feed(held,1360)==A::Arm);
    assert(state.Feed(held,3000)==A::None && !state.Busy());
    state.Feed(hover,3010);
    state.Feed(held,3020);
    assert(state.Feed(held,3320)==A::Start);
    assert(!state.Expired(4069) && state.Expired(4070));
    assert(state.Feed(held,4070)==A::Cancel);
    assert(!state.Busy());

    // Tick rollover and a sentence longer than the tail pairing timeout.
    state.Feed(hover,0xfffffff0u);
    assert(state.Feed(held,0xfffffff6u)==A::Arm);
    assert(state.Feed(held,289)==A::None);
    assert(state.Feed(held,290)==A::Start);
    for(unsigned t=291;t<15000;t+=4)assert(state.Feed(held,t)==A::None);
    assert(state.Feed(off,15000)==A::Stop);
    std::cout<<"Pen hover, release, departure, writing, timeout and rollover passed\n";
}
