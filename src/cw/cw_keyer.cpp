#include "cw_keyer.h"

#include "morse.h"

namespace cw {

const char* keyer_mode_name(KeyerMode m) {
  switch (m) {
    case KeyerMode::Straight: return "straight";
    case KeyerMode::Paddle:   return "paddle";
    case KeyerMode::IambicA:  return "iambic-A";
    default:                  return "iambic-B";
  }
}

void CwKeyer::set_wpm(int wpm) {
  if (wpm < 5) wpm = 5;
  if (wpm > 40) wpm = 40;
  wpm_ = wpm;
  dit_ms_ = 1200.0 / wpm_;
}

void CwKeyer::set_mode(KeyerMode m) {
  if (key_down_) emit_key(false);
  k_phase_ = KPhase::Idle;
  dit_mem_ = dah_mem_ = false;
  sym_.clear();
  letter_pending_ = word_pending_ = false;
  mode_ = m;
  if (on_symbol) on_symbol(sym_);
}

void CwKeyer::emit_key(bool on) {
  key_down_ = on;
  if (on) down_start_us_ = now_us_;
  else    up_start_us_ = now_us_;
  if (on_key) on_key(on);
}

void CwKeyer::feed_element(char e) {
  sym_.push_back(e);
  letter_pending_ = word_pending_ = true;
  if (on_symbol) on_symbol(sym_);
}

void CwKeyer::update_straight(bool contact) {
  if (contact != key_down_ && (now_us_ - last_edge_us_) > kDebounceUs) {
    last_edge_us_ = now_us_;
    if (contact) {
      emit_key(true);
    } else {
      double mark_ms = (now_us_ - down_start_us_) / 1000.0;
      emit_key(false);
      bool dah = mark_ms > dit_ms_ * 2.0;
      if (!dah && mark_ms > 5.0) dit_ms_ = dit_ms_ * 0.7 + mark_ms * 0.3;  // adapt from dits
      feed_element(dah ? '-' : '.');
    }
  }
}

void CwKeyer::start_element(char e, uint64_t dit_us) {
  k_elem_ = e;
  k_len_us_ = (e == '.') ? dit_us : 3 * dit_us;
  k_phase_ = KPhase::Mark;
  emit_key(true);
  feed_element(e);
}

void CwKeyer::update_keyer(bool dit, bool dah) {
  const uint64_t du = static_cast<uint64_t>(dit_ms_ * 1000.0);
  const bool iambic = (mode_ == KeyerMode::IambicA || mode_ == KeyerMode::IambicB);

  // iambic squeeze memory: A samples during the mark; B also during the space
  if (iambic && k_phase_ != KPhase::Idle) {
    bool window = (k_phase_ == KPhase::Mark) ||
                  (mode_ == KeyerMode::IambicB && k_phase_ == KPhase::Space);
    if (window) {
      if (k_elem_ == '.' && dah) dah_mem_ = true;
      if (k_elem_ == '-' && dit) dit_mem_ = true;
    }
  }

  switch (k_phase_) {
    case KPhase::Idle: {
      char e = dit ? '.' : (dah ? '-' : 0);
      if (e) start_element(e, du);
      break;
    }
    case KPhase::Mark:
      if (now_us_ - down_start_us_ >= k_len_us_) {
        emit_key(false);
        k_phase_ = KPhase::Space;
      }
      break;
    case KPhase::Space:
      if (now_us_ - up_start_us_ >= du) {
        char next = 0;
        if (iambic) {
          if (k_elem_ == '.') next = (dah || dah_mem_) ? '-' : (dit ? '.' : 0);
          else                next = (dit || dit_mem_) ? '.' : (dah ? '-' : 0);
          dit_mem_ = dah_mem_ = false;
        } else {  // non-iambic paddle: hold a lever to repeat its element
          if      (k_elem_ == '.' && dit) next = '.';
          else if (k_elem_ == '-' && dah) next = '-';
          else if (dit)                   next = '.';
          else if (dah)                   next = '-';
        }
        if (next) start_element(next, du);
        else      k_phase_ = KPhase::Idle;
      }
      break;
  }
}

void CwKeyer::gap_update() {
  if (key_down_) return;
  double gap_ms = (now_us_ - up_start_us_) / 1000.0;
  if (letter_pending_ && !sym_.empty() && gap_ms > dit_ms_ * 2.0) {  // ~letter gap
    char ch = decode_morse(sym_.c_str());
    if (on_char) on_char(ch);
    sym_.clear();
    letter_pending_ = false;
    if (on_symbol) on_symbol(sym_);
  }
  if (word_pending_ && !letter_pending_ && gap_ms > dit_ms_ * 5.0) {  // ~word gap
    if (on_char) on_char(' ');
    word_pending_ = false;
  }
}

void CwKeyer::poll(uint64_t now_us, bool dit_closed, bool dah_closed) {
  now_us_ = now_us;
  if (mode_ == KeyerMode::Straight) update_straight(dit_closed);
  else                             update_keyer(dit_closed, dah_closed);
  gap_update();
}

} // namespace cw
