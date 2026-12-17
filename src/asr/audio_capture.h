// SPDX-License-Identifier: GPL-3.0-only
// Based on MetasequoiaImeServer voice-input. Adapted for VoiceTSF by ssine, 2026-12-18.
// See THIRD_PARTY_NOTICES.md for provenance and changes.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>

namespace voice_tsf_poc {

class AudioCapture final {
  public:
    using Callback = std::function<void(const float *, std::size_t)>;

    AudioCapture();
    ~AudioCapture();

    AudioCapture(const AudioCapture &) = delete;
    AudioCapture &operator=(const AudioCapture &) = delete;

    bool Start(Callback callback);
    void Stop();
    bool IsRunning() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace voice_tsf_poc
