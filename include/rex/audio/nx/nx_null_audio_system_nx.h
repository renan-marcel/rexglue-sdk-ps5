/**
 * @file        rex/audio/nx/nx_null_audio_system_nx.h
 * @brief       Horizon (NX) clocked null audio: silence, but frames are consumed in real time
 *
 * NopAudioSystem refuses CreateDriver, so XAudioRegisterRenderDriverClient fails and the guest's
 * render callback is never pumped (R1-14 on PC; N2 Eden run15 stalls right after
 * "RwAudioCore Dac").  This system's driver drops every submitted frame (silence) and releases
 * the client semaphore once per frame at the hardware rate (256 samples at 48 kHz), exactly where
 * the SDL driver releases it after mixing.  It is the NX audio until nn::audio lands.
 */

#pragma once

#include <rex/audio/audio_system.h>

namespace rex::audio::nx {

class NxNullAudioSystem : public AudioSystem {
 public:
  explicit NxNullAudioSystem(runtime::FunctionDispatcher* function_dispatcher);
  ~NxNullAudioSystem() override;

  static bool IsAvailable() { return true; }
  static std::unique_ptr<AudioSystem> Create(runtime::FunctionDispatcher* function_dispatcher);

  X_STATUS CreateDriver(size_t index, rex::thread::Semaphore* semaphore,
                        AudioDriver** out_driver) override;
  void DestroyDriver(AudioDriver* driver) override;
};

}  // namespace rex::audio::nx
