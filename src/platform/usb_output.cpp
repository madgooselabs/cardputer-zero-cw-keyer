#include "usb_output.h"

#include <cstring>
#include <utility>

#if !(defined(USE_DESKTOP) && USE_DESKTOP)
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <cerrno>
#endif

namespace platform {

// ---- UsbSerial --------------------------------------------------------------
#if !(defined(USE_DESKTOP) && USE_DESKTOP)

UsbSerial::UsbSerial(UsbSerialConfig cfg) : cfg_(cfg) { keying_.store(cfg.keying); }
UsbSerial::~UsbSerial() { stop(); }

bool UsbSerial::start(std::string& error) {
  fd_ = ::open(cfg_.device.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd_ < 0) {
    error = cfg_.device + ": " + std::strerror(errno);
    return false;
  }
  struct termios t;
  if (tcgetattr(fd_, &t) == 0) {
    cfmakeraw(&t);           // 8N1, no echo/translation — bytes pass through
    tcsetattr(fd_, TCSANOW, &t);
  }
  int bits = TIOCM_RTS;      // start with RTS deasserted (key up)
  ioctl(fd_, TIOCMBIC, &bits);
  return true;
}

void UsbSerial::stop() {
  if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
}

void UsbSerial::send_char(char c) {
  if (fd_ < 0) return;
  ssize_t n = ::write(fd_, &c, 1);
  (void)n;  // EAGAIN (host not reading): drop
}

void UsbSerial::set_key(bool down) {
  if (fd_ < 0) return;
  if (keying_.load() == UsbSerialKeying::Ascii) {
    char b = down ? '1' : '0';       // data-byte keying (matches Adv firmware)
    ssize_t n = ::write(fd_, &b, 1);
    (void)n;
  } else {
    int bits = TIOCM_RTS;            // modem-line keying
    ioctl(fd_, down ? TIOCMBIS : TIOCMBIC, &bits);
  }
}

size_t UsbSerial::read_raw(uint8_t* buf, size_t n) {
  if (fd_ < 0) return 0;
  ssize_t r = ::read(fd_, buf, n);     // O_NONBLOCK: EAGAIN when nothing waiting
  return r > 0 ? static_cast<size_t>(r) : 0;
}

void UsbSerial::write_raw(const uint8_t* buf, size_t n) {
  if (fd_ < 0) return;
  ssize_t w = ::write(fd_, buf, n);
  (void)w;                             // best-effort; drop on EAGAIN
}

#else  // desktop preview: no serial gadget

UsbSerial::UsbSerial(UsbSerialConfig cfg) : cfg_(cfg) { keying_.store(cfg.keying); }
UsbSerial::~UsbSerial() {}
bool UsbSerial::start(std::string&) { return true; }
void UsbSerial::stop() {}
void UsbSerial::send_char(char) {}
void UsbSerial::set_key(bool) {}
size_t UsbSerial::read_raw(uint8_t*, size_t) { return 0; }
void   UsbSerial::write_raw(const uint8_t*, size_t) {}

#endif

// ---- UsbOutput --------------------------------------------------------------
UsbOutput::UsbOutput(UsbOutputConfig cfg)
    : hid_(cfg.hid), serial_(cfg.serial),
      target_(cfg.target), content_(cfg.content) {}

void UsbOutput::start(std::string& status) {
  std::string he, se;
  hid_ok_    = hid_.start(he);
  serial_ok_ = serial_.start(se);
  // Report only the sink(s) that failed; an unused sink failing is harmless.
  std::string msg;
  if (!hid_ok_) msg += "HID " + he;
  if (!serial_ok_) msg += (msg.empty() ? "" : "; ") + std::string("serial " + se);
  status = msg;
}

bool UsbOutput::active_ok() const {
  switch (target_.load()) {
    case UsbTarget::Hid:      return hid_ok_;
    case UsbTarget::Serial:   return serial_ok_;
    case UsbTarget::WinKeyer: return serial_ok_;
    default:                  return true;
  }
}

void UsbOutput::reopen(std::string& status) {
  // Called after the gadget has just been brought up: open only the sinks that
  // weren't already open, so a live sink is left untouched.
  std::string he, se;
  if (!hid_ok_)    hid_ok_    = hid_.start(he);
  if (!serial_ok_) serial_ok_ = serial_.start(se);
  std::string msg;
  if (!hid_ok_)    msg += "HID " + he;
  if (!serial_ok_) msg += (msg.empty() ? "" : "; ") + std::string("serial " + se);
  status = msg;
}

void UsbOutput::stop() {
  hid_.stop();
  serial_.stop();
  hid_ok_ = false;      // nodes are closed now; a later reopen() will retry
  serial_ok_ = false;
}

// --- WinKeyer host-mode glue -------------------------------------------------
void UsbOutput::set_winkeyer_sinks(std::function<void(bool)> key,
                                   std::function<void(unsigned)> tone) {
  wk_key_sink_  = std::move(key);
  wk_tone_sink_ = std::move(tone);
}

void UsbOutput::wk_tx_cb(void* ctx, uint8_t b) {
  static_cast<UsbOutput*>(ctx)->serial_.write_raw(&b, 1);
}
void UsbOutput::wk_key_cb(void* ctx, bool down) {
  auto* o = static_cast<UsbOutput*>(ctx);
  if (o->wk_key_sink_) o->wk_key_sink_(down);
}
void UsbOutput::wk_tone_cb(void* ctx, uint16_t hz) {
  auto* o = static_cast<UsbOutput*>(ctx);
  if (o->wk_tone_sink_) o->wk_tone_sink_(hz);
}

void UsbOutput::ensure_wk_begun() {
  if (wk_begun_) return;
  winkeyer::Host h;
  h.tx = &UsbOutput::wk_tx_cb; h.key = &UsbOutput::wk_key_cb;
  h.tone = &UsbOutput::wk_tone_cb; h.ctx = this;
  wk_.begin(h);
  wk_begun_ = true;
}

void UsbOutput::pump(uint32_t now_ms) {
  if (target_.load() != UsbTarget::WinKeyer || !serial_ok_) return;
  ensure_wk_begun();
  uint8_t buf[64];
  for (size_t n; (n = serial_.read_raw(buf, sizeof buf)) > 0; ) wk_.feed(buf, n);
  wk_.tick(now_ms);
}

void UsbOutput::on_key(bool down) {
  if (content_.load() != UsbContent::Raw) return;
  switch (target_.load()) {
    case UsbTarget::Hid:    hid_.key_raw(down);    break;
    case UsbTarget::Serial: serial_.set_key(down); break;
    default: break;
  }
}

void UsbOutput::on_char(char c) {
  if (target_.load() == UsbTarget::WinKeyer) {  // echo a locally-keyed char to host
    if (wk_begun_) wk_.report_paddle_char(c);
    return;
  }
  if (content_.load() != UsbContent::Decoded) return;
  switch (target_.load()) {
    case UsbTarget::Hid:    hid_.type(c);        break;
    case UsbTarget::Serial: serial_.send_char(c); break;
    default: break;
  }
}

}  // namespace platform
