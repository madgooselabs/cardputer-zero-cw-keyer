// SPDX-License-Identifier: MIT
//
// winkeyer — platform-agnostic K1EL WinKeyer (WK2/WK3-subset) host-mode engine.
//
// Pure logic: no I/O, no clock, no heap, no STL containers. The platform owns
// the serial endpoint, the key line / sidetone, and the millisecond clock, and
// drives this module through three function-pointer hooks. The same object
// compiles on the CardputerZero (Linux, ttyGS0) and the Cardputer-Adv
// (ESP32-S3, TinyUSB CDC).
//
// A WinKeyer is a CW co-processor: the PC logger opens the serial port, sends
// commands + ASCII text, and the keyer turns text into timed CW on a key line
// while streaming status + echoed characters back. This engine implements the
// host-mode subset that loggers (N1MM+, fldigi, Win-Test) actually exercise.
//
// Status: STUB. The command parser, host-open handshake, config state, send
// FIFO, a basic WPM-timed sender, and status/echo emission are here and
// compile standalone. Integration seams are marked TODO (see winkeyer.cpp):
//   - on_paddle(): wire to the app's existing decoder for the echo-back path.
//   - buffered commands (PTT/wait/merge) are not yet sequenced in the FIFO.
//   - PTT lead-in/tail timing is not yet applied.

#pragma once
#include <cstdint>
#include <cstddef>

namespace winkeyer {

// Revision byte returned in the Host-Open reply (version x10: WK2 v2.3 = 23 = 0x17).
// 0x1F == "WK3 v3.1" (31). K1EL's WK3demo/WK3tools were updated for v3.1 and
// reject an older code (e.g. 0x1E/v3.0); general loggers accept it fine.
constexpr uint8_t kRevision = 0x1F;

enum class KeyMode : uint8_t { IambicB = 0, IambicA = 1, Ultimatic = 2, Bug = 3 };

// The ONLY coupling to a target. Each platform fills these in.
struct Host {
    void (*tx)(void* ctx, uint8_t byte) = nullptr;   // send one byte -> PC
    void (*key)(void* ctx, bool down)   = nullptr;   // key line + sidetone on/off
    void (*tone)(void* ctx, uint16_t hz) = nullptr;  // set sidetone pitch (optional)
    void* ctx = nullptr;
};

class Keyer {
public:
    void begin(const Host& host);

    // Bytes arriving from the PC (commands and data are interleaved). The parser
    // is a byte-at-a-time state machine; feed per-byte or per-chunk.
    void feed(uint8_t byte);
    void feed(const uint8_t* data, size_t n);

    // Call about every 1 ms. Advances the sender, drains the FIFO into CW on the
    // key hook, and emits echo/status bytes to the host.
    void tick(uint32_t now_ms);

    // Local paddle/key edges, for the host-mode echo-back path.
    // TODO: wire to the app's existing keyer/decoder; on a decoded character
    // call report_echo(c) with break-in set.
    void on_paddle(bool dit, bool dah);

    bool    opened() const { return opened_; }
    uint8_t wpm()    const { return wpm_; }

    // Exposed for the platform / tests.
    void report_echo(char c);   // echo one sent/keyed character back to the PC
    void request_status();      // queue a status byte to the host
    void report_paddle_char(char c); // locally-keyed char -> host echo, break-in set

private:
    void dispatch(uint8_t cmd, const uint8_t* p, uint8_t n);
    void admin(uint8_t sub, const uint8_t* p, uint8_t n);
    void reset_parser();

    void enqueue(uint8_t b);
    bool dequeue(uint8_t& b);
    void flush();

    void start_char(uint8_t c, uint32_t now_ms);
    void start_element(uint32_t now_ms);
    void key_set(bool down);
    uint32_t dit_ms() const { return wpm_ ? (1200u / wpm_) : 60u; }

    void emit_status(bool force = false);

    Host host_{};

    // --- parser ---
    bool    admin_ = false;   // collecting an admin subcommand + its params
    uint8_t cmd_   = 0;        // immediate/buffered command in progress (0 = none)
    uint8_t need_  = 0;        // params still to collect for cmd_/admin_
    uint8_t got_   = 0;        // params collected so far
    uint8_t parm_[16]{};       // param scratch (load-defaults is the largest: 15)
    bool    in_cmd_ = false;   // true while collecting an immediate-cmd's params

    // --- config / live state ---
    bool     opened_      = false;
    bool     serial_echo_ = false;   // mode bit 2
    bool     paused_      = false;
    bool     breakin_     = false;
    uint8_t  wpm_         = 20;
    uint16_t tone_hz_     = 600;
    KeyMode  mode_        = KeyMode::IambicB;

    // --- transmit FIFO (host text -> CW) ---
    static constexpr size_t kFifo = 128;
    uint8_t  fifo_[kFifo]{};
    size_t   head_ = 0, tail_ = 0, count_ = 0;

    // --- sender state machine ---
    enum class Snd : uint8_t { Idle, Elem, ElemGap, CharGap };
    Snd         snd_       = Snd::Idle;
    const char* pat_       = nullptr;  // remaining '.'/'-' of the current char
    char        cur_char_  = 0;
    bool        keydown_   = false;
    uint32_t    next_ms_   = 0;        // when the current on/off phase ends

    uint8_t last_status_ = 0;
    bool    status_valid_ = false;
};

} // namespace winkeyer
