// CW sidetone generator for the CardputerZero.
//
// Plays a click-free sine while the key is down, following the keyer's keyed
// output (so iambic/paddle elements beep, not just the raw contacts). On the
// device it writes S16_LE mono to ALSA (which routes through PipeWire on Pi OS
// Trixie); on the desktop preview it compiles to no-op stubs so the SDL build
// needs no audio library. set_key() is called from the keyer edge and only
// stores an atomic, so it is safe to call from the input worker thread.
#pragma once

#include <atomic>
#include <string>
#include <thread>

namespace platform {

struct SidetoneConfig {
  unsigned    freq_hz   = 700;    // sidetone pitch (typical CW is 600-700 Hz)
  unsigned    rate      = 48000;  // ALSA sample rate (PipeWire-native)
  float       amplitude = 0.5f;   // 0..1 output level
  unsigned    ramp_ms   = 5;      // attack/decay ramp to avoid key clicks
  bool        enabled   = true;   // start un-muted
  std::string device;             // explicit ALSA PCM (empty = auto-select the
                                  // onboard ES8389 codec, skipping HDMI)
};

class Sidetone {
 public:
  explicit Sidetone(SidetoneConfig cfg = {});
  ~Sidetone();
  Sidetone(const Sidetone&) = delete;
  Sidetone& operator=(const Sidetone&) = delete;

  // Opens ALSA and starts the audio thread. Returns false + error if no device
  // could be opened; the app still runs, just silent.
  bool start(std::string& error);
  void stop();

  // Called from the keyer's key-edge callback (input worker thread): atomic only.
  void set_key(bool down)      { key_down_.store(down); }

  // UI-thread controls.
  void     set_enabled(bool e) { enabled_.store(e); }
  bool     enabled() const     { return enabled_.load(); }
  void     set_freq(unsigned h){ freq_hz_.store(h < 200 ? 200 : h > 1200 ? 1200 : h); }
  unsigned freq() const        { return freq_hz_.load(); }
  void     set_volume(float v) { amplitude_.store(v < 0.f ? 0.f : v > 1.f ? 1.f : v); }
  float    volume() const      { return amplitude_.load(); }

 private:
  void run();  // audio thread (device build only)

  SidetoneConfig        cfg_;
  std::atomic<bool>     key_down_{false};
  std::atomic<bool>     enabled_{true};
  std::atomic<unsigned> freq_hz_{700};
  std::atomic<float>    amplitude_{0.5f};
  std::atomic<bool>     running_{false};
  std::thread           thread_;
  void*                 pcm_ = nullptr;  // opaque snd_pcm_t* (device only)
};

}  // namespace platform
