// CW key/paddle input service for CardputerZero.
//
// Owns a cw::CwKeyer and drives it from a worker thread. On the device it reads
// the key on GPIO lines via libgpiod v2 (the Grove port in UART-mux position maps
// to BCM GPIO14/15); on the desktop simulator it uses inject() instead, so the UI
// and the keyer can be exercised without hardware. All keyer/UI state is behind a
// mutex; the LVGL thread reads a snapshot and never touches libgpiod or the keyer
// from the event path.
#pragma once

#include "cw_keyer.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace platform {

struct CwInputConfig {
  const char*    chip_path = "/dev/gpiochip0";
  unsigned int   dit_offset = 15;     // Grove UART-mux pin -> BCM GPIO15 (dit / straight key)
  unsigned int   dah_offset = 14;     // Grove UART-mux pin -> BCM GPIO14 (dah paddle)
  bool           set_grove_uart_mode = true;  // write grove_fun=0 so Grove routes to the UART pins
  const char*    grove_fun_path = "/sys/class/leds/grove_fun/brightness";
  const char*    consumer = "cardputer-cw-keyer";
  cw::KeyerMode  mode = cw::KeyerMode::Straight;
  int            wpm = 15;
  unsigned int   poll_interval_us = 500;
  std::size_t    decoded_history = 32;  // chars of decoded text to retain
};

struct CwUiSnapshot {
  std::string   symbol;      // live dit/dah buffer
  std::string   decoded;     // rolling decoded text
  bool          key_down = false;
  cw::KeyerMode mode = cw::KeyerMode::Straight;
  int           wpm = 15;
};

class CwInput {
 public:
  explicit CwInput(CwInputConfig cfg = {});
  ~CwInput();
  CwInput(const CwInput&) = delete;
  CwInput& operator=(const CwInput&) = delete;

  // Opens the GPIO lines (device) and starts the worker. On desktop builds no
  // GPIO is opened; feed contacts with inject(). Returns false + error on a
  // device GPIO failure.
  bool start(std::string& error);
  void stop();
  bool running() const { return running_.load(); }

  CwUiSnapshot snapshot();

  // UI-thread controls.
  void cycle_mode();
  void set_mode(cw::KeyerMode m);
  void adjust_wpm(int delta);

  // Called on every keyed-output edge (down=true/false), from the worker
  // thread, while mu_ is held — the callback must be fast and non-blocking
  // (e.g. an atomic store). Used to drive the sidetone. Set before start().
  void set_key_listener(std::function<void(bool)> cb) { key_listener_ = std::move(cb); }

  // Called for each decoded character, from the worker thread while mu_ is
  // held — must be fast/non-blocking (e.g. enqueue). Drives USB-HID output.
  void set_char_listener(std::function<void(char)> cb) { char_listener_ = std::move(cb); }

  // Desktop/testing only: inject contact state (ignored on device).
  void inject(bool dit_closed, bool dah_closed);

 private:
  void worker();
  bool read_contacts(bool& dit, bool& dah);
  bool open_gpio(std::string& error);
  void close_gpio();
  void apply_grove_mode();

  CwInputConfig cfg_;
  cw::CwKeyer   keyer_;    // guarded by mu_
  std::mutex    mu_;
  CwUiSnapshot  ui_;       // guarded by mu_
  std::function<void(bool)> key_listener_;   // keyed-edge sink (sidetone)
  std::function<void(char)> char_listener_;  // decoded-char sink (USB HID)

  std::thread       worker_;
  std::atomic<bool> running_{false};
  std::atomic<bool> inj_dit_{false};
  std::atomic<bool> inj_dah_{false};

  void* gpio_chip_ = nullptr;     // opaque gpiod_chip* (device only)
  void* gpio_request_ = nullptr;  // opaque gpiod_line_request* (device only)
};

} // namespace platform
