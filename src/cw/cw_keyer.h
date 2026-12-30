// Portable CW keyer + decoder core.
//
// No platform dependencies (no LVGL, Arduino, libgpiod, or OS calls). The owner
// drives it by calling poll() with a monotonic microsecond timestamp and the
// current key/paddle contact states, and receives output through callbacks.
// This is the same logic as the Cardputer-Adv firmware, decoupled from hardware
// so it can be unit-tested on the desktop and reused on the device.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace cw {

enum class KeyerMode { Straight, Paddle, IambicA, IambicB };

const char* keyer_mode_name(KeyerMode m);

class CwKeyer {
 public:
  // Callbacks are invoked on whatever thread calls poll(). Keep them light and
  // thread-safe; the LVGL side marshals them onto the UI thread.
  std::function<void(bool /*down*/)>              on_key;     // mark on/off (sidetone, output)
  std::function<void(const std::string& /*sym*/)> on_symbol;  // live dit/dah buffer changed
  std::function<void(char /*c*/)>                 on_char;    // decoded char (letters + ' ')

  CwKeyer() { set_wpm(15); }

  void      set_mode(KeyerMode m);
  KeyerMode mode() const { return mode_; }
  void      set_wpm(int wpm);
  int       wpm() const { return wpm_; }

  // Straight mode: pass the single contact as dit_closed (dah ignored).
  // Paddle/iambic modes: pass both paddle contacts.
  // now_us must be monotonically increasing microseconds.
  void poll(uint64_t now_us, bool dit_closed, bool dah_closed);

 private:
  enum class KPhase { Idle, Mark, Space };

  void emit_key(bool on);
  void feed_element(char e);
  void update_straight(bool contact);
  void update_keyer(bool dit, bool dah);
  void start_element(char e, uint64_t dit_us);
  void gap_update();

  // config
  KeyerMode mode_ = KeyerMode::Straight;
  int       wpm_ = 15;
  double    dit_ms_ = 80.0;        // adaptive in straight mode; exact baseline for keyer

  // shared timing / element state
  uint64_t now_us_ = 0;
  bool     key_down_ = false;
  uint64_t last_edge_us_ = 0;
  uint64_t down_start_us_ = 0;
  uint64_t up_start_us_ = 0;
  std::string sym_;
  bool     letter_pending_ = false;
  bool     word_pending_ = false;

  // paddle keyer state
  KPhase   k_phase_ = KPhase::Idle;
  char     k_elem_ = 0;
  uint64_t k_len_us_ = 0;
  bool     dit_mem_ = false;
  bool     dah_mem_ = false;

  static constexpr uint64_t kDebounceUs = 1500;  // straight-key contact debounce
};

} // namespace cw
