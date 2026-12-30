#include "usb_hid.h"

#include <cctype>
#include <cstdint>
#include <cstring>

#if !(defined(USE_DESKTOP) && USE_DESKTOP)
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace platform {

namespace {
// Map a decoded character to a USB HID usage (keycode) + modifier.
// Letters type lowercase (CW is case-insensitive); returns false to skip.
constexpr uint8_t kModShift = 0x02;  // Left Shift

bool map_char(char c, uint8_t& mod, uint8_t& key) {
  mod = 0;
  if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  if (c >= 'a' && c <= 'z') { key = static_cast<uint8_t>(0x04 + (c - 'a')); return true; }
  if (c >= '1' && c <= '9') { key = static_cast<uint8_t>(0x1e + (c - '1')); return true; }
  switch (c) {
    case '0': key = 0x27; return true;
    case ' ': key = 0x2c; return true;
    case '-': key = 0x2d; return true;
    case '=': key = 0x2e; return true;
    case '.': key = 0x37; return true;
    case ',': key = 0x36; return true;
    case '/': key = 0x38; return true;
    case '?': key = 0x38; mod = kModShift; return true;  // shift + /
    case '+': key = 0x2e; mod = kModShift; return true;  // shift + =
    case ':': key = 0x33; mod = kModShift; return true;  // shift + ;
    case '@': key = 0x1f; mod = kModShift; return true;  // shift + 2
    case '\'': key = 0x34; return true;                  // apostrophe
    case '\n': key = 0x28; return true;                  // Enter
    default:  return false;                              // skip unmapped
  }
}
}  // namespace

#if !(defined(USE_DESKTOP) && USE_DESKTOP)

UsbHid::UsbHid(UsbHidConfig cfg) : cfg_(cfg) {
  enabled_.store(cfg.enabled);
  // A usage in 0xE0..0xE7 is a modifier (Ctrl/Shift/...); else a normal key.
  if (cfg.raw_usage >= 0xE0 && cfg.raw_usage <= 0xE7)
    raw_mod_ = static_cast<uint8_t>(1u << (cfg.raw_usage - 0xE0));
  else
    raw_key_ = static_cast<uint8_t>(cfg.raw_usage);
}
UsbHid::~UsbHid() { stop(); }

bool UsbHid::start(std::string& error) {
  // Non-blocking so a write never hangs the worker when no host is reading.
  fd_ = ::open(cfg_.device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
  if (fd_ < 0) {
    error = cfg_.device + ": " + std::strerror(errno) +
            " (run scripts/cw-usb-gadget.sh up)";
    return false;
  }
  running_.store(true);
  thread_ = std::thread([this] { run(); });
  return true;
}

void UsbHid::stop() {
  if (running_.exchange(false)) {
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
  }
  if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
}

void UsbHid::enqueue(const Report& r) {
  if (!running_.load()) return;
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (queue_.size() < 256) queue_.push_back(r);  // bound the backlog
  }
  cv_.notify_one();
}

void UsbHid::type(char c) {
  if (!enabled_.load()) return;
  uint8_t mod, key;
  if (!map_char(c, mod, key)) return;
  enqueue({mod, 0, key, 0, 0, 0, 0, 0});  // press
  enqueue({0, 0, 0, 0, 0, 0, 0, 0});       // release
}

void UsbHid::key_raw(bool down) {
  if (!enabled_.load()) return;
  if (down) enqueue({raw_mod_, 0, raw_key_, 0, 0, 0, 0, 0});
  else      enqueue({0, 0, 0, 0, 0, 0, 0, 0});
}

void UsbHid::run() {
  while (running_.load()) {
    Report r;
    {
      std::unique_lock<std::mutex> lk(mu_);
      cv_.wait(lk, [this] { return !running_.load() || !queue_.empty(); });
      if (!running_.load()) break;
      r = queue_.front();
      queue_.pop_front();
    }
    ssize_t n = ::write(fd_, r.data(), r.size());
    (void)n;        // EAGAIN (no host polling) or error: drop this report
    usleep(4000);   // small inter-report gap so the host registers each one
  }
}

#else  // desktop preview: no USB gadget

UsbHid::UsbHid(UsbHidConfig cfg) : cfg_(cfg) { enabled_.store(cfg.enabled); }
UsbHid::~UsbHid() {}
bool UsbHid::start(std::string&) { return true; }
void UsbHid::stop() {}
void UsbHid::type(char) {}
void UsbHid::key_raw(bool) {}
void UsbHid::run() {}
void UsbHid::enqueue(const Report&) {}

#endif

}  // namespace platform
