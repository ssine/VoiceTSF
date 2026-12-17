// SPDX-License-Identifier: GPL-3.0-only
// Based on MetasequoiaImeServer voice-input. Adapted for VoiceTSF by ssine, 2026-12-18.
// See THIRD_PARTY_NOTICES.md for provenance and changes.
#pragma once
#include <array>
#include <atomic>
#include <algorithm>
#include <cstddef>
#include <cstdint>
namespace voice_tsf_poc {
// Single audio callback producer / coordinator consumer. No allocations or
// locks on the device thread. Reset only with the audio device stopped.
template<std::size_t Capacity> class AudioRing {
 public:
  bool Write(const float* data, std::size_t count) {
    const auto w=write_.load(std::memory_order_relaxed);
    const auto r=read_.load(std::memory_order_acquire);
    if(count>Capacity || w-r>Capacity-count) return false;
    for(std::size_t i=0;i<count;++i) data_[(w+i)%Capacity]=data[i];
    write_.store(w+count,std::memory_order_release); return true;
  }
  std::size_t Read(float* out,std::size_t capacity) {
    const auto r=read_.load(std::memory_order_relaxed);
    const auto w=write_.load(std::memory_order_acquire);
    const auto n=std::min<std::size_t>(capacity,w-r);
    for(std::size_t i=0;i<n;++i) out[i]=data_[(r+i)%Capacity];
    read_.store(r+n,std::memory_order_release);return n;
  }
  void Reset(){read_.store(0);write_.store(0);}
 private:
  std::array<float,Capacity> data_{};
  alignas(64) std::atomic<std::uint64_t> read_{0};
  alignas(64) std::atomic<std::uint64_t> write_{0};
};
}
