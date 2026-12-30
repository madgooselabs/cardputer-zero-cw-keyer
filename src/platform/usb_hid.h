// USB-HID keyboard output for the CardputerZero.
//
// Writes the decoded CW text to a host PC as USB keyboard keystrokes via a
// configfs HID gadget's /dev/hidgN node (set up out-of-band by
// scripts/cw-usb-gadget.sh, which needs root). This class is only the writer:
// type() enqueues a character from any thread (e.g. the keyer's on_char edge),
// and a dedicated worker drains the queue and writes HID reports, so USB
// latency never stalls the keyer. On the desktop preview it is a no-op stub.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace platform {

struct UsbHidConfig {
  std::string device    = "/dev/hidg0";  // configfs HID gadget node
  bool        enabled   = true;
  unsigned    raw_usage = 0x2C;          // key held in raw mode (default space, matches Adv)
};

class UsbHid {
 public:
  explicit UsbHid(UsbHidConfig cfg = {});
  ~UsbHid();
  UsbHid(const UsbHid&) = delete;
  UsbHid& operator=(const UsbHid&) = delete;

  // Opens the hidg node and starts the worker. Returns false + error when the
  // node is missing or not writable (gadget not set up); the app still runs.
  bool start(std::string& error);
  void stop();

  void type(char c);                     // decoded mode: enqueue a character
  void key_raw(bool down);               // raw mode: hold/release the raw key
  void set_enabled(bool e) { enabled_.store(e); }
  bool enabled() const     { return enabled_.load(); }

 private:
  using Report = std::array<uint8_t, 8>;
  void run();
  void enqueue(const Report& r);

  UsbHidConfig            cfg_;
  int                     fd_ = -1;
  uint8_t                 raw_mod_ = 0, raw_key_ = 0;  // resolved from raw_usage
  std::atomic<bool>       enabled_{true};
  std::atomic<bool>       running_{false};
  std::thread             thread_;
  std::mutex              mu_;
  std::condition_variable cv_;
  std::deque<Report>      queue_;
};

}  // namespace platform
