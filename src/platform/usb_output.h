// USB output coordinator for the CW keyer.
//
// Routes the keyer's signals to a host PC in any of four modes — the two axes
// mirror the Cardputer-Adv firmware:
//   target  = HID keyboard  or  CDC-ACM serial   (or Off)
//   content = Decoded text   or  Raw keying
//
//   HID    + Decoded : type decoded characters         (/dev/hidg0 reports)
//   HID    + Raw     : hold a key while keyed           (/dev/hidg0 reports)
//   Serial + Decoded : write decoded text bytes         (/dev/ttyGS0)
//   Serial + Raw     : key the host via /dev/ttyGS0, two selectable methods:
//                        Rts   — toggle the RTS modem line (rig/software keying)
//                        Ascii — write '1' (down) / '0' (up) data bytes (= Adv)
//
// Both gadget functions are opened up front so the mode can switch at runtime.
// On the desktop preview the serial side is a no-op stub.
#pragma once

#include <atomic>
#include <string>

#include "usb_hid.h"

namespace platform {

// How raw keying is signalled over the CDC serial link.
enum class UsbSerialKeying { Rts, Ascii };

struct UsbSerialConfig {
  std::string     device  = "/dev/ttyGS0";          // configfs ACM gadget node
  bool            enabled = true;
  UsbSerialKeying keying  = UsbSerialKeying::Rts;    // raw-mode signalling method
};

// CDC-ACM writer: decoded bytes, plus selectable raw-mode keying.
class UsbSerial {
 public:
  explicit UsbSerial(UsbSerialConfig cfg = {});
  ~UsbSerial();
  UsbSerial(const UsbSerial&) = delete;
  UsbSerial& operator=(const UsbSerial&) = delete;

  bool start(std::string& error);
  void stop();
  void send_char(char c);   // decoded: write the byte
  void set_key(bool down);  // raw: RTS line or '1'/'0' byte per keying mode

  void            set_keying(UsbSerialKeying k) { keying_.store(k); }
  UsbSerialKeying keying() const                { return keying_.load(); }

 private:
  UsbSerialConfig              cfg_;
  int                          fd_ = -1;
  std::atomic<UsbSerialKeying> keying_{UsbSerialKeying::Rts};
};

enum class UsbTarget  { Off, Hid, Serial };
enum class UsbContent { Decoded, Raw };

struct UsbOutputConfig {
  UsbTarget       target  = UsbTarget::Hid;
  UsbContent      content = UsbContent::Decoded;
  UsbHidConfig    hid;
  UsbSerialConfig serial;
};

class UsbOutput {
 public:
  explicit UsbOutput(UsbOutputConfig cfg = {});

  void start(std::string& status);   // opens both sinks; status summarizes misses
  void reopen(std::string& status);  // retry opening any sink not yet open (after gadget-up)
  void stop();

  void on_key(bool down);  // from the keyed-edge listener (raw modes)
  void on_char(char c);    // from the decoded-char listener (decoded modes)

  void       set_target(UsbTarget t)   { target_.store(t); }
  UsbTarget  target() const            { return target_.load(); }
  void       set_content(UsbContent c) { content_.store(c); }
  UsbContent content() const           { return content_.load(); }

  void            set_serial_keying(UsbSerialKeying k) { serial_.set_keying(k); }
  UsbSerialKeying serial_keying() const                { return serial_.keying(); }

  // Whether the currently-selected target's gadget node is actually open
  // (true when Off, since nothing is needed).
  bool active_ok() const;

 private:
  UsbHid                  hid_;
  UsbSerial               serial_;
  std::atomic<UsbTarget>  target_;
  std::atomic<UsbContent> content_;
  bool                    hid_ok_ = false;
  bool                    serial_ok_ = false;
};

}  // namespace platform
