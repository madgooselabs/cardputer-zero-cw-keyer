#include "cw_input.h"

#include <chrono>
#include <cstdio>

#if !USE_DESKTOP
#include <gpiod.h>
#endif

namespace platform {
namespace {
using steady = std::chrono::steady_clock;
}

CwInput::CwInput(CwInputConfig cfg) : cfg_(cfg) {
  keyer_.set_mode(cfg_.mode);
  keyer_.set_wpm(cfg_.wpm);
  ui_.mode = cfg_.mode;
  ui_.wpm = cfg_.wpm;
  // Callbacks fire from inside keyer_.poll()/set_*(), always while mu_ is held
  // by the caller, so they update ui_ directly and must not lock again.
  keyer_.on_key    = [this](bool down) {
    ui_.key_down = down;
    if (key_listener_) key_listener_(down);  // fast/atomic only (sidetone)
  };
  keyer_.on_symbol = [this](const std::string& s) { ui_.symbol = s; };
  keyer_.on_char   = [this](char c) {
    ui_.decoded.push_back(c);
    if (ui_.decoded.size() > cfg_.decoded_history)
      ui_.decoded.erase(0, ui_.decoded.size() - cfg_.decoded_history);
    if (char_listener_) char_listener_(c);  // fast/enqueue only (USB HID)
  };
}

CwInput::~CwInput() { stop(); }

bool CwInput::start(std::string& error) {
  if (running_.load()) return true;
  if (cfg_.set_grove_uart_mode) apply_grove_mode();
  if (!open_gpio(error)) return false;
  running_.store(true);
  worker_ = std::thread([this] { worker(); });
  return true;
}

void CwInput::stop() {
  if (running_.exchange(false)) {
    if (worker_.joinable()) worker_.join();
  }
  close_gpio();
}

void CwInput::inject(bool dit, bool dah) {
  inj_dit_.store(dit);
  inj_dah_.store(dah);
}

CwUiSnapshot CwInput::snapshot() {
  std::lock_guard<std::mutex> lk(mu_);
  CwUiSnapshot s = ui_;
  s.mode = keyer_.mode();
  s.wpm = keyer_.wpm();
  return s;
}

void CwInput::cycle_mode() {
  std::lock_guard<std::mutex> lk(mu_);
  int next = (static_cast<int>(keyer_.mode()) + 1) & 3;
  keyer_.set_mode(static_cast<cw::KeyerMode>(next));
}

void CwInput::set_mode(cw::KeyerMode m) {
  std::lock_guard<std::mutex> lk(mu_);
  keyer_.set_mode(m);
}

void CwInput::adjust_wpm(int delta) {
  std::lock_guard<std::mutex> lk(mu_);
  keyer_.set_wpm(keyer_.wpm() + delta);
}

void CwInput::worker() {
  const auto t0 = steady::now();
  while (running_.load()) {
    uint64_t us = std::chrono::duration_cast<std::chrono::microseconds>(steady::now() - t0).count();
    bool dit = false, dah = false;
    read_contacts(dit, dah);
    {
      std::lock_guard<std::mutex> lk(mu_);
      keyer_.poll(us, dit, dah);
    }
    std::this_thread::sleep_for(std::chrono::microseconds(cfg_.poll_interval_us));
  }
}

bool CwInput::read_contacts(bool& dit, bool& dah) {
#if !USE_DESKTOP
  if (gpio_request_) {
    gpiod_line_value vals[2] = {GPIOD_LINE_VALUE_INACTIVE, GPIOD_LINE_VALUE_INACTIVE};
    if (gpiod_line_request_get_values(static_cast<gpiod_line_request*>(gpio_request_), vals) == 0) {
      // pull-up bias: open contact reads high (ACTIVE); key closed to GND reads
      // low (INACTIVE). offsets order is {dit, dah}.
      dit = (vals[0] == GPIOD_LINE_VALUE_INACTIVE);
      dah = (vals[1] == GPIOD_LINE_VALUE_INACTIVE);
      return true;
    }
  }
  dit = dah = false;
  return false;
#else
  dit = inj_dit_.load();
  dah = inj_dah_.load();
  return true;
#endif
}

bool CwInput::open_gpio(std::string& error) {
#if !USE_DESKTOP
  gpiod_chip* chip = gpiod_chip_open(cfg_.chip_path);
  if (!chip) {
    error = std::string("gpiod_chip_open(") + cfg_.chip_path + ") failed";
    return false;
  }

  gpiod_line_settings* settings = gpiod_line_settings_new();
  gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT);
  gpiod_line_settings_set_bias(settings, GPIOD_LINE_BIAS_PULL_UP);

  gpiod_line_config* lcfg = gpiod_line_config_new();
  unsigned int offsets[2] = {cfg_.dit_offset, cfg_.dah_offset};
  gpiod_line_config_add_line_settings(lcfg, offsets, 2, settings);

  gpiod_request_config* rcfg = gpiod_request_config_new();
  gpiod_request_config_set_consumer(rcfg, cfg_.consumer);

  gpiod_line_request* req = gpiod_chip_request_lines(chip, rcfg, lcfg);

  gpiod_request_config_free(rcfg);
  gpiod_line_config_free(lcfg);
  gpiod_line_settings_free(settings);

  if (!req) {
    gpiod_chip_close(chip);
    error = "gpiod_chip_request_lines failed (lines busy? free ttyS0 / run as root)";
    return false;
  }
  gpio_chip_ = chip;
  gpio_request_ = req;
  return true;
#else
  (void)error;
  return true;
#endif
}

void CwInput::close_gpio() {
#if !USE_DESKTOP
  if (gpio_request_) {
    gpiod_line_request_release(static_cast<gpiod_line_request*>(gpio_request_));
    gpio_request_ = nullptr;
  }
  if (gpio_chip_) {
    gpiod_chip_close(static_cast<gpiod_chip*>(gpio_chip_));
    gpio_chip_ = nullptr;
  }
#endif
}

void CwInput::apply_grove_mode() {
#if !USE_DESKTOP
  // Best-effort: put the Grove port in UART mux position so its pins route to
  // GPIO14/15. Needs write permission (root / a udev rule); failure is non-fatal.
  if (std::FILE* f = std::fopen(cfg_.grove_fun_path, "w")) {
    std::fputc('0', f);
    std::fclose(f);
  }
#endif
}

} // namespace platform
