// SPDX-License-Identifier: MIT
//
// winkeyer — host-mode engine implementation (STUB). See winkeyer.h.
//
// Command values below are from the K1EL WinKeyer3 (WK3) operation manual /
// datasheet host-mode command table. Opcodes are factual protocol data.

#include "winkeyer.h"

namespace winkeyer {

// ---------------------------------------------------------------------------
// Morse table (International). Factual data; pattern as '.'/'-' , nullptr = none.
// ---------------------------------------------------------------------------
static const char* morse(uint8_t c) {
    if (c >= 'a' && c <= 'z') c = static_cast<uint8_t>(c - 'a' + 'A');
    switch (c) {
        case 'A': return ".-";    case 'B': return "-...";  case 'C': return "-.-.";
        case 'D': return "-..";   case 'E': return ".";     case 'F': return "..-.";
        case 'G': return "--.";   case 'H': return "....";  case 'I': return "..";
        case 'J': return ".---";  case 'K': return "-.-";   case 'L': return ".-..";
        case 'M': return "--";    case 'N': return "-.";    case 'O': return "---";
        case 'P': return ".--.";  case 'Q': return "--.-";  case 'R': return ".-.";
        case 'S': return "...";   case 'T': return "-";     case 'U': return "..-";
        case 'V': return "...-";  case 'W': return ".--";   case 'X': return "-..-";
        case 'Y': return "-.--";  case 'Z': return "--..";
        case '0': return "-----"; case '1': return ".----"; case '2': return "..---";
        case '3': return "...--"; case '4': return "....-"; case '5': return ".....";
        case '6': return "-...."; case '7': return "--..."; case '8': return "---..";
        case '9': return "----.";
        case '.': return ".-.-.-"; case ',': return "--..--"; case '?': return "..--..";
        case '/': return "-..-.";  case '=': return "-...-";  case '+': return ".-.-.";
        case '-': return "-....-"; case ':': return "---..."; case '\'': return ".----.";
        case '@': return ".--.-.";
        default:  return nullptr;
    }
}

// Param count for immediate/buffered commands 0x01..0x1F (0x00 = admin, special).
static uint8_t cmd_parm_count(uint8_t cmd) {
    switch (cmd) {
        case 0x01: return 1;  // sidetone
        case 0x02: return 1;  // set WPM
        case 0x03: return 1;  // weighting
        case 0x04: return 2;  // PTT lead/tail
        case 0x05: return 3;  // setup speed pot
        case 0x06: return 1;  // pause
        case 0x07: return 0;  // get speed pot
        case 0x08: return 0;  // backspace
        case 0x09: return 1;  // set PINCFG
        case 0x0A: return 0;  // clear buffer
        case 0x0B: return 1;  // key immediate / tune
        case 0x0C: return 1;  // set HSCW
        case 0x0D: return 1;  // Farnsworth WPM
        case 0x0E: return 1;  // set WinKeyer mode
        case 0x0F: return 15; // load defaults
        case 0x10: return 1;  // extension (ignored on WK3)
        case 0x11: return 1;  // key compensation
        case 0x12: return 1;  // paddle switchpoint
        case 0x13: return 0;  // null
        case 0x14: return 1;  // software paddle
        case 0x15: return 0;  // request status
        case 0x16: return 1;  // pointer cmd (TODO: 0x16 03 takes a 2nd count byte)
        case 0x17: return 1;  // dit/dah ratio
        case 0x18: return 1;  // buffered PTT
        case 0x19: return 1;  // key buffered
        case 0x1A: return 1;  // wait
        case 0x1B: return 2;  // merge letters (prosign)
        default:   return 0;
    }
}

// Admin subcommands that carry a parameter byte (decimal sub value).
static uint8_t admin_parm_count(uint8_t sub) {
    switch (sub) {
        case 4:  return 1;  // echo test: next byte echoed back
        case 14: return 1;  // send standalone message: n = 1..6
        // 12/13 (dump/load EEPROM, 256 bytes) are not expected from loggers; the
        // stub treats them as 0-param and ignores. TODO if ever needed.
        default: return 0;
    }
}

// ---------------------------------------------------------------------------

void Keyer::begin(const Host& host) {
    host_ = host;
    reset_parser();
    flush();
    opened_ = false;
    status_valid_ = false;
}

void Keyer::reset_parser() {
    admin_ = false; in_cmd_ = false; cmd_ = 0; need_ = 0; got_ = 0;
}

void Keyer::feed(const uint8_t* data, size_t n) {
    for (size_t i = 0; i < n; ++i) feed(data[i]);
}

void Keyer::feed(uint8_t b) {
    // Collecting an admin subcommand (+ its params)?
    if (admin_) {
        if (got_ == 0) {                  // first byte after 0x00 = the subcommand
            parm_[0] = b; got_ = 1;
            need_ = static_cast<uint8_t>(1 + admin_parm_count(b));
            if (got_ >= need_) { admin(parm_[0], parm_ + 1, 0); reset_parser(); }
        } else {
            if (got_ < sizeof(parm_)) parm_[got_] = b;
            ++got_;
            if (got_ >= need_) { admin(parm_[0], parm_ + 1, static_cast<uint8_t>(got_ - 1)); reset_parser(); }
        }
        return;
    }

    // Collecting an immediate/buffered command's params?
    if (in_cmd_) {
        if (got_ < sizeof(parm_)) parm_[got_] = b;
        ++got_;
        if (got_ >= need_) { dispatch(cmd_, parm_, got_); reset_parser(); }
        return;
    }

    // Idle: classify the byte.
    if (b == 0x00) { admin_ = true; got_ = 0; need_ = 1; return; }
    if (b < 0x20) {                       // command byte
        cmd_ = b; got_ = 0; need_ = cmd_parm_count(b);
        if (need_ == 0) { dispatch(cmd_, parm_, 0); reset_parser(); }
        else in_cmd_ = true;
        return;
    }
    enqueue(b);                            // 0x20..0xFF = text to send as CW
}

void Keyer::dispatch(uint8_t cmd, const uint8_t* p, uint8_t n) {
    switch (cmd) {
        case 0x01: // sidetone: WK3 freq ~= 62500 / nn
            if (n >= 1 && p[0]) { tone_hz_ = static_cast<uint16_t>(62500u / (p[0] & 0x7F));
                                  if (host_.tone) host_.tone(host_.ctx, tone_hz_); }
            break;
        case 0x02: // set WPM (0 = use speed pot, ignored here)
            if (n >= 1 && p[0] >= 5 && p[0] <= 99) wpm_ = p[0];
            break;
        case 0x06: paused_ = (n >= 1 && p[0]); break;           // pause/unpause
        case 0x0A: flush(); key_set(false); snd_ = Snd::Idle; break; // clear buffer
        case 0x0B: if (n >= 1) key_set(p[0] != 0); break;       // key immediate / tune
        case 0x0E: if (n >= 1) {                                // set keyer mode bits
                       serial_echo_ = (p[0] & 0x04) != 0;
                       mode_ = static_cast<KeyMode>((p[0] >> 4) & 0x03);
                   } break;
        case 0x0F: if (n >= 15) {                               // load defaults block
                       mode_ = static_cast<KeyMode>((p[0] >> 4) & 0x03);
                       serial_echo_ = (p[0] & 0x04) != 0;
                       if (p[1] >= 5 && p[1] <= 99) wpm_ = p[1];
                       if (p[2]) { tone_hz_ = static_cast<uint16_t>(62500u / p[2]);
                                   if (host_.tone) host_.tone(host_.ctx, tone_hz_); }
                   } break;
        case 0x15: request_status(); break;                    // request status
        // TODO: 0x18 buffered PTT, 0x19 key buffered, 0x1A wait, 0x1B merge must
        // be sequenced *in* the FIFO relative to text, not acted on immediately.
        // 0x04 PTT lead/tail timing not yet applied. Remaining commands accepted
        // and ignored for now (weighting, HSCW, Farnsworth, comp, ratio, pot...).
        default: break;
    }
}

void Keyer::admin(uint8_t sub, const uint8_t* p, uint8_t n) {
    switch (sub) {
        case 0:  // Calibrate (historical): real WK pauses ~100 ms and returns 0xFF.
            if (host_.tx) host_.tx(host_.ctx, 0xFF);
            break;
        case 2:  // Host Open: enter host mode, reply ONLY the revision byte.
            opened_ = true;                                // Real WK sends nothing
            if (host_.tx) host_.tx(host_.ctx, kRevision);  // else here; some hosts
            break;                                         // fail the open if a
                                                           // status byte trails it.
        case 3:  // Host Close: back to standalone
            opened_ = false; flush(); key_set(false); snd_ = Snd::Idle;
            break;
        case 4:  // echo test: echo the next byte
            if (n >= 1 && host_.tx) host_.tx(host_.ctx, p[0]);
            break;
        // WK3.1 attach queries. K1EL's WK3demo attach sends admin 0x17 then 0x18
        // right after Host Open and reads ONE byte back from EACH; it reports
        // "Open Failed" if either read is empty. 0x17 -> sub/minor version (free
        // choice); 0x18 -> model type, which must be 1..4 or the host's model
        // lookup rejects it. (These are sub-commands 23/24, not the decimal-17/18
        // baud commands, which arrive as 0x11/0x12 and stay no-ops.)
        case 0x17:
            if (host_.tx) host_.tx(host_.ctx, 0x01);
            break;
        case 0x18:
            if (host_.tx) host_.tx(host_.ctx, 0x01);   // 1 = present as a WKUSB-class model
            break;
        default: break;
    }
}

// --- FIFO ------------------------------------------------------------------
void Keyer::enqueue(uint8_t b) {
    if (count_ >= kFifo) return;           // full: drop (host should heed XOFF)
    fifo_[tail_] = b; tail_ = (tail_ + 1) % kFifo; ++count_;
}
bool Keyer::dequeue(uint8_t& b) {
    if (count_ == 0) return false;
    b = fifo_[head_]; head_ = (head_ + 1) % kFifo; --count_;
    return true;
}
void Keyer::flush() { head_ = tail_ = count_ = 0; pat_ = nullptr; }

// --- sender ----------------------------------------------------------------
void Keyer::key_set(bool down) {
    if (down == keydown_) return;
    keydown_ = down;
    if (host_.key) host_.key(host_.ctx, down);
}

void Keyer::start_char(uint8_t c, uint32_t now_ms) {
    cur_char_ = static_cast<char>(c);
    if (c == ' ') {                        // word gap: ~7 dits (minus the 3 already
        pat_ = nullptr;                    // implied between chars)
        next_ms_ = now_ms + 4 * dit_ms();
        snd_ = Snd::CharGap;
        return;
    }
    pat_ = morse(c);
    if (!pat_ || !*pat_) { snd_ = Snd::Idle; return; }   // unknown char: skip
    start_element(now_ms);
}

void Keyer::start_element(uint32_t now_ms) {
    char e = *pat_++;
    key_set(true);
    next_ms_ = now_ms + (e == '-' ? 3u : 1u) * dit_ms();
    snd_ = Snd::Elem;
}

void Keyer::tick(uint32_t now_ms) {
    if (snd_ == Snd::Idle && !paused_ && !keydown_) {
        uint8_t c;
        if (dequeue(c)) start_char(c, now_ms);
    }

    switch (snd_) {
        case Snd::Idle: break;
        case Snd::Elem:
            if (static_cast<int32_t>(now_ms - next_ms_) >= 0) {
                key_set(false);
                next_ms_ = now_ms + dit_ms();   // 1-dit inter-element gap
                snd_ = Snd::ElemGap;
            }
            break;
        case Snd::ElemGap:
            if (static_cast<int32_t>(now_ms - next_ms_) >= 0) {
                if (pat_ && *pat_) {
                    start_element(now_ms);
                } else {                        // char finished
                    if (serial_echo_) report_echo(cur_char_);
                    next_ms_ = now_ms + 2 * dit_ms();   // +2 dits -> 3-dit char gap
                    snd_ = Snd::CharGap;
                }
            }
            break;
        case Snd::CharGap:
            if (static_cast<int32_t>(now_ms - next_ms_) >= 0) snd_ = Snd::Idle;
            break;
    }

    emit_status();
}

// --- host feedback ---------------------------------------------------------
void Keyer::report_echo(char c) {
    if (host_.tx) host_.tx(host_.ctx, static_cast<uint8_t>(c));
}

void Keyer::on_paddle(bool dit, bool dah) {
    // TODO: integration seam. Feed these edges into the app's existing keyer /
    // decoder; when a character is recognised, set breakin_ and call
    // report_echo(c) so the host sees paddle-sent text (WK "serial echo" with
    // break-in set). Left unwired in the stub.
    (void)dit; (void)dah;
}

void Keyer::emit_status(bool force) {
    const bool busy  = (snd_ != Snd::Idle) || (count_ > 0) || keydown_;
    const bool xoff  = count_ > (kFifo * 2 / 3);
    uint8_t s = 0xC0;                       // WK status: bits 7..5 = 110
    if (busy)      s |= 0x04;               // BUSY  (sending)
    if (breakin_)  s |= 0x02;               // BREAKIN (paddle)
    if (xoff)      s |= 0x01;               // XOFF (buffer > 2/3 full)
    // Send only on an explicit request or a real change — never an unsolicited
    // status on the first tick, which would trail the attach handshake and make
    // picky hosts (e.g. WK3demo) reject the open.
    const bool changed = status_valid_ && (s != last_status_);
    if (opened_ && host_.tx && (force || changed)) host_.tx(host_.ctx, s);
    last_status_ = s; status_valid_ = true;
}

void Keyer::request_status() { emit_status(true); }

// A character the operator keyed locally (decoded by the app). Report it to the
// host the way a WinKeyer echoes paddle-sent text: BREAKIN set during the echo.
void Keyer::report_paddle_char(char c) {
    if (!opened_) return;
    breakin_ = true;
    emit_status(true);
    report_echo(c);
    breakin_ = false;
    emit_status(true);
}

} // namespace winkeyer
