// SPDX-License-Identifier: GPL-3.0-only
// Based on MetasequoiaImeServer voice-input. Adapted for VoiceTSF by ssine, 2026-12-18.
// See THIRD_PARTY_NOTICES.md for provenance and changes.
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_RESOURCE_MANAGER
#include <miniaudio.h>

#include "asr/audio_capture.h"

#include <atomic>
#include <utility>

namespace voice_tsf_poc {

struct AudioCapture::Impl {
    ma_device device = {};
    Callback callback;
    bool initialized = false;
    std::atomic<bool> running{false};
    static void DataCallback(ma_device *device,
                             void *,
                             const void *input,
                             ma_uint32 frame_count) {
        auto *impl = static_cast<Impl *>(device->pUserData);
        if (impl != nullptr && input != nullptr && impl->running.load() && impl->callback) {
            impl->callback(static_cast<const float *>(input), frame_count);
        }
    }
};

AudioCapture::AudioCapture() : impl_(std::make_unique<Impl>()) {}

AudioCapture::~AudioCapture() {
    Stop();
}

bool AudioCapture::Start(Callback callback) {
    Stop();
    impl_->callback = std::move(callback);

    ma_device_config config = ma_device_config_init(ma_device_type_capture);
    config.capture.format = ma_format_f32;
    config.capture.channels = 1;
    config.sampleRate = 16000;
    config.dataCallback = Impl::DataCallback;
    config.pUserData = impl_.get();
    if (ma_device_init(nullptr, &config, &impl_->device) != MA_SUCCESS) {
        impl_->callback = {};
        return false;
    }
    impl_->initialized = true;
    impl_->running.store(true);
    if (ma_device_start(&impl_->device) != MA_SUCCESS) {
        Stop();
        return false;
    }
    return true;
}

void AudioCapture::Stop() {
    if (impl_ == nullptr) {
        return;
    }
    impl_->running.store(false);
    if (impl_->initialized) {
        ma_device_uninit(&impl_->device);
        impl_->initialized = false;
    }
    impl_->callback = {};
}

bool AudioCapture::IsRunning() const {
    return impl_ != nullptr && impl_->running.load();
}

} // namespace voice_tsf_poc
