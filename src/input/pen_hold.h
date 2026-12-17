#pragma once
#include <cstdint>

namespace voice_tsf_poc {

// No coordinates, stroke data or serial numbers are needed for dictation.
struct PenSample {
    bool in_range, barrel, contact, eraser;
    bool Hover() const { return in_range && !contact && !eraser; }
};

class PenHold {
public:
    enum class Action { None, Arm, Start, Stop, Cancel };
    static constexpr std::uint32_t kHoldMs = 300;
    static constexpr std::uint32_t kTimeoutMs = 750;

    // Message times are 32-bit milliseconds. Subtract before comparing to
    // handle tick rollover. Start only on fresh, continuing input, never on
    // a timer firing after an isolated button-down packet.
    Action Feed(PenSample sample, std::uint32_t stamp) {
        if (Busy() && stamp - last_ >= kTimeoutMs) return Reset();
        if (ready_ && stamp - last_ >= kTimeoutMs) ready_ = false;
        last_ = stamp;
        const bool rising = ready_ && sample.Hover() && sample.barrel;
        ready_ = sample.Hover() && !sample.barrel;
        if (!sample.Hover() || !sample.barrel) {
            const bool stop = Active();
            state_ = State::Idle;
            if (!stop) return Action::None;
            // A writing/erase gesture must not commit text at a new caret.
            return sample.contact || sample.eraser ? Action::Cancel : Action::Stop;
        }
        if (rising) {
            down_ = stamp;
            state_ = State::Pending;
            return Action::Arm;
        }
        if (Pending() && stamp - down_ >= kHoldMs) {
            state_ = State::Active;
            return Action::Start;
        }
        return Action::None;
    }

    Action Reset() {
        const bool cancel = Active();
        *this = PenHold{};
        return cancel ? Action::Cancel : Action::None;
    }
    bool Expired(std::uint32_t now) const {
        return Busy() && static_cast<std::int32_t>(now - last_) >= static_cast<std::int32_t>(kTimeoutMs);
    }
    bool Active() const { return state_ == State::Active; }
    bool Pending() const { return state_ == State::Pending; }
    bool Busy() const { return state_ != State::Idle; }

private:
    enum class State { Idle, Pending, Active };
    State state_ = State::Idle;
    std::uint32_t last_ = 0, down_ = 0;
    bool ready_ = false;
};

} // namespace voice_tsf_poc
