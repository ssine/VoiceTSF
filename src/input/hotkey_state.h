#pragma once

namespace voice_tsf_poc {

// Used only on the keyboard-hook thread. Track ownership of each key pair.
class RightAltState {
  public:
    void Start(bool already_down) { inherited_ = already_down; owned_ = false; }
    bool Down(bool enabled, bool injected) {
        if (injected || inherited_) return false;
        if (!owned_ && !enabled) { inherited_ = true; return false; }
        owned_ = true;
        return true;
    }
    bool Up(bool injected) {
        if (injected) return false;
        const bool swallow = owned_;
        owned_ = false;
        inherited_ = false;
        return swallow;
    }
    bool Owned() const { return owned_; }
  private:
    bool inherited_ = false;
    bool owned_ = false;
};

} // namespace voice_tsf_poc
