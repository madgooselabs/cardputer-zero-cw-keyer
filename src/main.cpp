/*
 * SPDX-License-Identifier: MIT
 *
 * cardputer_cw_keyer - slim on-device CW (Morse) keyer/decoder UI for the
 * CardputerZero's 1.9" ST7789v3 LCD (/dev/fb0), on LVGL v9.5.
 *
 * A straight key or paddle wired to the Grove port (UART-mux position -> BCM
 * GPIO15 = dit, GPIO14 = dah) is read via libgpiod on a worker thread
 * (platform::CwInput). This process shows the live dits/dahs, the decoded
 * text, the keyer mode + WPM, and a key-down dot. The Cardputer keypad cycles
 * the keyer mode, nudges WPM, and exits.
 *
 * Build (see README.md):
 *   desktop preview (SDL):  cmake -DUSE_DESKTOP=ON    (develop on WSL/Linux)
 *   device (fbdev):         cmake -DUSE_DESKTOP=OFF   (build/run on the Zero)
 */
#include "lvgl.h"

#if defined(USE_DESKTOP) && USE_DESKTOP
#  include "src/drivers/sdl/lv_sdl_window.h"
#else
#  include "src/drivers/display/fb/lv_linux_fbdev.h"
#  include <linux/input.h>   /* evdev keypad (mode/WPM/exit) on the device */
#  include <linux/fb.h>      /* FBIOGET_FSCREENINFO for the direct fb blank  */
#  include <sys/ioctl.h>
#  include <sys/mman.h>
#  include <sys/file.h>      /* flock() for APPLaunch's page UI lock         */
#  include <fcntl.h>
#  include <dirent.h>
#  include <cerrno>
#endif

#include <unistd.h>  /* usleep */

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "cw_input.h"
#include "sidetone.h"
#include "usb_output.h"
#include "usb_gadget.h"

/* ---- display geometry (CardputerZero native) ------------------------- */
static const int kScreenW = 320;
static const int kScreenH = 170;

/* ---- app state -------------------------------------------------------- */
static platform::CwInput*  g_cw   = nullptr;
static platform::Sidetone* g_tone = nullptr;
static platform::UsbOutput* g_usb = nullptr;
static platform::UsbGadget* g_gadget = nullptr;
static lv_obj_t* g_mode    = nullptr;
static lv_obj_t* g_wpm     = nullptr;
static lv_obj_t* g_tonelbl = nullptr;
static lv_obj_t* g_usblbl  = nullptr;
static lv_obj_t* g_element = nullptr;
static lv_obj_t* g_decoded = nullptr;
static lv_obj_t* g_dot     = nullptr;

/* Gadget-control overlay. The helper runs asynchronously (it can take a few
 * seconds), so the overlay has two phases: Working (job running, UI stays live)
 * and Entry (collecting the device password for sudo — see usb_gadget). */
static lv_obj_t* g_pw_panel = nullptr;
static lv_obj_t* g_pw_title = nullptr;
static lv_obj_t* g_pw_field = nullptr;
static lv_obj_t* g_pw_msg   = nullptr;
enum class PwPhase  { Off, Working, Entry };
enum class PwAction { Up, Down };
static PwPhase             g_pw_phase   = PwPhase::Off;
static PwAction            g_pw_action  = PwAction::Up;
static platform::UsbTarget g_pw_pending = platform::UsbTarget::Hid;
static std::string         g_pw_buf;
static bool                g_pw_shift   = false;

/* Help overlay (key legend), toggled by H. */
static lv_obj_t* g_help_panel = nullptr;
static bool      g_help_open  = false;

/* ---- persisted settings: $XDG_CONFIG_HOME/<app>/<app>.conf, else
 *      ~/.config/<app>/<app>.conf; the desktop preview just uses a bare file
 *      in the working dir ------------------------------------------------ */
static const char* kAppName = "cardputer-cw-keyer";

static std::string settings_path() {
#if defined(USE_DESKTOP) && USE_DESKTOP
    return std::string(kAppName) + ".conf";
#else
    namespace fs = std::filesystem;
    if (const char* xdg = getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        const fs::path root(xdg);
        if (root.is_absolute())
            return (root / kAppName / (std::string(kAppName) + ".conf")).string();
    }
    if (const char* home = getenv("HOME"); home && *home) {
        const fs::path root(home);
        if (root.is_absolute())
            return (root / ".config" / kAppName / (std::string(kAppName) + ".conf")).string();
    }
    return std::string(kAppName) + ".conf";
#endif
}

static void load_settings(platform::CwInputConfig& cfg, platform::SidetoneConfig& st,
                          platform::UsbOutputConfig& usb) {
    std::ifstream in(settings_path());
    std::string line;
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const int v = atoi(line.c_str() + eq + 1);
        if      (k == "mode"      && v >= 0 && v <= 3)      cfg.mode = (cw::KeyerMode)v;
        else if (k == "wpm"       && v >= 5 && v <= 40)     cfg.wpm = v;
        else if (k == "tone")                              st.enabled = (v != 0);
        else if (k == "tonehz"    && v >= 200 && v <= 1200) st.freq_hz = (unsigned)v;
        else if (k == "vol"       && v >= 0 && v <= 100)    st.amplitude = v / 100.0f;
        else if (k == "usbtarget" && v >= 0 && v <= 3)      usb.target = (platform::UsbTarget)v;
        else if (k == "usbraw")                            usb.content = v ? platform::UsbContent::Raw
                                                                           : platform::UsbContent::Decoded;
        else if (k == "usbkeying")                         usb.serial.keying = v ? platform::UsbSerialKeying::Ascii
                                                                                 : platform::UsbSerialKeying::Rts;
    }
}

static void save_settings(cw::KeyerMode mode, int wpm, bool tone, unsigned tonehz, int volpct,
                          int usbtarget, int usbraw, int usbkeying) {
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(settings_path()).parent_path(), ec);
    std::ofstream out(settings_path(), std::ios::trunc);
    out << "mode=" << (int)mode << "\nwpm=" << wpm
        << "\ntone=" << (tone ? 1 : 0) << "\ntonehz=" << tonehz
        << "\nvol=" << volpct
        << "\nusbtarget=" << usbtarget << "\nusbraw=" << usbraw
        << "\nusbkeying=" << usbkeying << "\n";
}

/* Persist the current mode/WPM/tone/USB state from the live objects. */
static void persist_settings() {
    if (!g_cw) return;
    platform::CwUiSnapshot s = g_cw->snapshot();
    const bool     tone = g_tone ? g_tone->enabled() : true;
    const unsigned hz   = g_tone ? g_tone->freq()    : 700;
    const int      vol  = g_tone ? (int)(g_tone->volume() * 100 + 0.5f) : 50;
    const int      utgt = g_usb ? (int)g_usb->target() : (int)platform::UsbTarget::Hid;
    const int      uraw = g_usb && g_usb->content() == platform::UsbContent::Raw ? 1 : 0;
    const int      ukey = g_usb && g_usb->serial_keying() == platform::UsbSerialKeying::Ascii ? 1 : 0;
    save_settings(s.mode, s.wpm, tone, hz, vol, utgt, uraw, ukey);
}

/* ---- tick source ------------------------------------------------------ */
static uint32_t tick_cb(void) {
    using namespace std::chrono;
    static const auto t0 = steady_clock::now();
    return (uint32_t)duration_cast<milliseconds>(steady_clock::now() - t0).count();
}

/* ---- UI construction -------------------------------------------------- */
static void build_ui(lv_obj_t* scr) {
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x101418), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(0xE6E6E6), 0);
    lv_obj_set_style_pad_all(scr, 6, 0);

    /* Row 1: keyer mode (cyan) + WPM (grey), key-down dot far right. */
    g_mode = lv_label_create(scr);
    lv_obj_set_style_text_font(g_mode, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(g_mode, lv_palette_main(LV_PALETTE_CYAN), 0);
    lv_obj_align(g_mode, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_label_set_text(g_mode, "");

    g_wpm = lv_label_create(scr);
    lv_obj_set_style_text_font(g_wpm, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(g_wpm, lv_color_hex(0xAEB6BC), 0);
    lv_obj_align(g_wpm, LV_ALIGN_TOP_RIGHT, -22, 1);
    lv_label_set_text(g_wpm, "");

    g_dot = lv_obj_create(scr);
    lv_obj_remove_style_all(g_dot);
    lv_obj_clear_flag(g_dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(g_dot, 14, 14);
    lv_obj_set_style_radius(g_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(g_dot, lv_color_hex(0xFF4D4D), 0);
    lv_obj_set_style_bg_opa(g_dot, LV_OPA_TRANSP, 0);
    lv_obj_align(g_dot, LV_ALIGN_TOP_RIGHT, 0, 2);

    /* Row 2: tone (left) + USB target/content (right), small grey. */
    g_tonelbl = lv_label_create(scr);
    lv_obj_set_style_text_font(g_tonelbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(g_tonelbl, lv_color_hex(0x8B9398), 0);
    lv_obj_align(g_tonelbl, LV_ALIGN_TOP_LEFT, 0, 26);
    lv_label_set_text(g_tonelbl, "");

    g_usblbl = lv_label_create(scr);
    lv_obj_set_style_text_font(g_usblbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(g_usblbl, lv_color_hex(0x8B9398), 0);
    lv_obj_align(g_usblbl, LV_ALIGN_TOP_RIGHT, 0, 26);
    lv_label_set_text(g_usblbl, "");

    /* Live dit/dah line (big, amber), centered. */
    g_element = lv_label_create(scr);
    lv_obj_set_width(g_element, kScreenW - 12);
    lv_obj_set_style_text_align(g_element, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(g_element, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(g_element, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(g_element, lv_color_hex(0xFFB020), 0);
    lv_label_set_text(g_element, "");
    lv_obj_align(g_element, LV_ALIGN_TOP_MID, 0, 48);

    /* Decoded text (cyan), two lines of scrollback. */
    g_decoded = lv_label_create(scr);
    lv_obj_set_width(g_decoded, kScreenW - 12);
    lv_label_set_long_mode(g_decoded, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(g_decoded, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(g_decoded, lv_palette_main(LV_PALETTE_CYAN), 0);
    lv_label_set_text(g_decoded, "> ");
    lv_obj_align(g_decoded, LV_ALIGN_BOTTOM_LEFT, 0, -18);

    lv_obj_t* hint = lv_label_create(scr);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x6A6A6A), 0);
    lv_label_set_text(hint, "H  help");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    /* Password-prompt overlay: full-screen, hidden until the gadget needs root. */
    g_pw_panel = lv_obj_create(scr);
    lv_obj_remove_style_all(g_pw_panel);
    lv_obj_set_size(g_pw_panel, kScreenW, kScreenH);
    lv_obj_align(g_pw_panel, LV_ALIGN_TOP_LEFT, -6, -6);   /* cancel the screen's pad */
    lv_obj_clear_flag(g_pw_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(g_pw_panel, lv_color_hex(0x0A0C0E), 0);
    lv_obj_set_style_bg_opa(g_pw_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(g_pw_panel, 14, 0);
    lv_obj_add_flag(g_pw_panel, LV_OBJ_FLAG_HIDDEN);

    g_pw_title = lv_label_create(g_pw_panel);
    lv_obj_set_style_text_font(g_pw_title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(g_pw_title, lv_palette_main(LV_PALETTE_CYAN), 0);
    lv_label_set_text(g_pw_title, "USB gadget");
    lv_obj_align(g_pw_title, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t* pe = lv_label_create(g_pw_panel);
    lv_obj_set_width(pe, kScreenW - 28);
    lv_label_set_long_mode(pe, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(pe, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(pe, lv_color_hex(0x9AA0A6), 0);
    lv_label_set_text(pe, "Needed once to control the USB port. Not saved.");
    lv_obj_align(pe, LV_ALIGN_TOP_LEFT, 0, 22);

    g_pw_field = lv_label_create(g_pw_panel);
    lv_obj_set_style_text_font(g_pw_field, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(g_pw_field, lv_color_hex(0xE6E6E6), 0);
    lv_label_set_text(g_pw_field, "");
    lv_obj_align(g_pw_field, LV_ALIGN_LEFT_MID, 0, 0);

    g_pw_msg = lv_label_create(g_pw_panel);
    lv_obj_set_width(g_pw_msg, kScreenW - 28);
    lv_label_set_long_mode(g_pw_msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(g_pw_msg, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(g_pw_msg, lv_color_hex(0xFF6060), 0);
    lv_label_set_text(g_pw_msg, "");
    lv_obj_align(g_pw_msg, LV_ALIGN_BOTTOM_LEFT, 0, -16);

    lv_obj_t* ph = lv_label_create(g_pw_panel);
    lv_obj_set_style_text_font(ph, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ph, lv_color_hex(0x6A6A6A), 0);
    lv_label_set_text(ph, "Enter: OK    Esc: cancel");
    lv_obj_align(ph, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    /* Help overlay: full-screen key legend, toggled by H (Esc/H closes). */
    g_help_panel = lv_obj_create(scr);
    lv_obj_remove_style_all(g_help_panel);
    lv_obj_set_size(g_help_panel, kScreenW, kScreenH);
    lv_obj_align(g_help_panel, LV_ALIGN_TOP_LEFT, -6, -6);   /* cancel the screen's pad */
    lv_obj_clear_flag(g_help_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(g_help_panel, lv_color_hex(0x0A0C0E), 0);
    lv_obj_set_style_bg_opa(g_help_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(g_help_panel, 12, 0);
    lv_obj_add_flag(g_help_panel, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* ht = lv_label_create(g_help_panel);
    lv_obj_set_style_text_font(ht, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(ht, lv_palette_main(LV_PALETTE_CYAN), 0);
    lv_label_set_text(ht, "Help");
    lv_obj_align(ht, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t* hc = lv_label_create(g_help_panel);
    lv_obj_set_style_text_font(hc, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hc, lv_color_hex(0x6A6A6A), 0);
    lv_label_set_text(hc, "H / Esc  close");
    lv_obj_align(hc, LV_ALIGN_TOP_RIGHT, 0, 2);

    const lv_color_t help_key = lv_palette_main(LV_PALETTE_CYAN);
    const lv_color_t help_dsc = lv_color_hex(0xC8CDD2);

    lv_obj_t* lk = lv_label_create(g_help_panel);
    lv_obj_set_style_text_font(lk, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lk, help_key, 0);
    lv_label_set_text(lk, "k\n[ ]\n- =\n, .\ns");
    lv_obj_align(lk, LV_ALIGN_TOP_LEFT, 0, 30);

    lv_obj_t* ld = lv_label_create(g_help_panel);
    lv_obj_set_style_text_font(ld, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ld, help_dsc, 0);
    lv_label_set_text(ld, "keyer mode\nWPM -/+\ntone pitch\ntone volume\nmute tone");
    lv_obj_align(ld, LV_ALIGN_TOP_LEFT, 44, 30);

    lv_obj_t* rk = lv_label_create(g_help_panel);
    lv_obj_set_style_text_font(rk, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(rk, help_key, 0);
    lv_label_set_text(rk, "u\nr\ny\ng\nESC");
    lv_obj_align(rk, LV_ALIGN_TOP_LEFT, 150, 30);

    lv_obj_t* rd = lv_label_create(g_help_panel);
    lv_obj_set_style_text_font(rd, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(rd, help_dsc, 0);
    lv_label_set_text(rd, "USB output\ndecoded / raw\nserial keying\ngadget on/off\nhold to quit");
    lv_obj_align(rd, LV_ALIGN_TOP_LEFT, 186, 30);
}

/* ---- repaint from the input service's snapshot ----------------------- */
static void refresh_ui(void) {
    if (!g_cw) return;
    platform::CwUiSnapshot s = g_cw->snapshot();

    /* Row 1: mode + WPM. */
    static int last_mode = -1, last_wpm = -1;
    if ((int)s.mode != last_mode) {
        last_mode = (int)s.mode;
        lv_label_set_text(g_mode, cw::keyer_mode_name(s.mode));
    }
    if (s.wpm != last_wpm) {
        last_wpm = s.wpm;
        lv_label_set_text_fmt(g_wpm, "%d WPM", s.wpm);
    }

    /* Row 2a: tone pitch/volume (or muted). */
    static int last_tone = -2, last_vol = -1;
    const int tone = (g_tone && g_tone->enabled()) ? (int)g_tone->freq() : 0;
    const int vol  = g_tone ? (int)(g_tone->volume() * 100 + 0.5f) : 0;
    if (tone != last_tone || vol != last_vol) {
        last_tone = tone;
        last_vol = vol;
        if (tone > 0) lv_label_set_text_fmt(g_tonelbl, "tone %d Hz  %d%%", tone, vol);
        else          lv_label_set_text(g_tonelbl, "tone muted");
    }

    /* Row 2b: USB target/content, with a cue if the node isn't open. In
     * serial + raw the keying method (RTS line vs 1/0 bytes) is shown too. */
    static int last_utgt = -1, last_uraw = -1, last_uok = -1, last_ukey = -1;
    const int utgt = g_usb ? (int)g_usb->target() : 0;
    const int uraw = (g_usb && g_usb->content() == platform::UsbContent::Raw) ? 1 : 0;
    const int uok  = (g_usb && g_usb->active_ok()) ? 1 : 0;
    const int ukey = (g_usb && g_usb->serial_keying() == platform::UsbSerialKeying::Ascii) ? 1 : 0;
    if (utgt != last_utgt || uraw != last_uraw || uok != last_uok || ukey != last_ukey) {
        last_utgt = utgt; last_uraw = uraw; last_uok = uok; last_ukey = ukey;
        if (utgt == (int)platform::UsbTarget::Off) {
            lv_label_set_text(g_usblbl, "USB off");
        } else if (utgt == (int)platform::UsbTarget::WinKeyer) {
            lv_label_set_text(g_usblbl, uok ? "USB WK" : "USB WK (no dev)");
        } else {
            const char* tn = utgt == (int)platform::UsbTarget::Hid ? "HID" : "ser";
            const char* cn = uraw ? "raw" : "dec";
            const bool  ser_raw = (utgt == (int)platform::UsbTarget::Serial) && uraw;
            const char* km = ser_raw ? (ukey ? " 1/0" : " RTS") : "";
            if (uok) lv_label_set_text_fmt(g_usblbl, "USB %s %s%s", tn, cn, km);
            else     lv_label_set_text_fmt(g_usblbl, "USB %s %s (no dev)", tn, cn);
        }
    }

    static std::string last_sym = "\x01";
    if (s.symbol != last_sym) {
        last_sym = s.symbol;
        lv_label_set_text(g_element, s.symbol.c_str());
    }

    static std::string last_decoded = "\x01";
    if (s.decoded != last_decoded) {
        last_decoded = s.decoded;
        std::string line = "> " + s.decoded;
        lv_label_set_text(g_decoded, line.c_str());
    }

    static int last_key = -1;
    int key = s.key_down ? 1 : 0;
    if (key != last_key) {
        last_key = key;
        lv_obj_set_style_bg_opa(g_dot, key ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void refresh_cb(lv_timer_t* /*t*/) {
    /* The UI lock pauses the launcher's page, but its status-bar widgets (clock,
     * battery, signal bars) still repaint on their own timers, landing on our
     * top edge. Re-assert the whole screen every tick (~50 ms, like Mountable's
     * continuous full-frame writes) so anything the launcher draws is painted
     * back over within one refresh. */
    lv_obj_invalidate(lv_screen_active());
    refresh_ui();
}

/* ---- keypad: mode / WPM / exit (device evdev) ------------------------- */
static volatile sig_atomic_t g_running = 1;

#if !(defined(USE_DESKTOP) && USE_DESKTOP)
/* APPLaunch forks apps without a TTY and stops them with SIGTERM; catch it (and
 * SIGINT) so the main loop still breaks and we reach the fb blank on the way
 * out - that blank is APPLaunch's cue to repaint its own home screen. */
static void on_signal(int) { g_running = 0; }

static int g_kbd_fds[16];
static int g_kbd_n = 0;

static void open_keypads(void) {
    DIR* d = opendir("/dev/input");
    if (!d) { LV_LOG_WARN("no /dev/input: %s", strerror(errno)); return; }
    struct dirent* e;
    while ((e = readdir(d)) != NULL && g_kbd_n < 16) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[64];
        snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) g_kbd_fds[g_kbd_n++] = fd;
    }
    closedir(d);
}

/* hold-ESC-to-quit exit gesture (guards against an accidental tap on the
 * small keypad). A short tap does nothing. */
static int64_t g_esc_down_us = 0;             /* 0 = ESC not currently held */
static const int64_t kExitHoldUs = 600000;    /* 600 ms */

static int64_t now_us(void) {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

/* ---- password prompt + gadget escalation ----------------------------- */
/* Map an evdev key code to a US-layout character for the in-app password
 * field (best-effort: covers letters, digits and common symbols). */
static int evdev_char(int code, bool shift) {
    switch (code) {
        case KEY_A: return shift ? 'A' : 'a';  case KEY_B: return shift ? 'B' : 'b';
        case KEY_C: return shift ? 'C' : 'c';  case KEY_D: return shift ? 'D' : 'd';
        case KEY_E: return shift ? 'E' : 'e';  case KEY_F: return shift ? 'F' : 'f';
        case KEY_G: return shift ? 'G' : 'g';  case KEY_H: return shift ? 'H' : 'h';
        case KEY_I: return shift ? 'I' : 'i';  case KEY_J: return shift ? 'J' : 'j';
        case KEY_K: return shift ? 'K' : 'k';  case KEY_L: return shift ? 'L' : 'l';
        case KEY_M: return shift ? 'M' : 'm';  case KEY_N: return shift ? 'N' : 'n';
        case KEY_O: return shift ? 'O' : 'o';  case KEY_P: return shift ? 'P' : 'p';
        case KEY_Q: return shift ? 'Q' : 'q';  case KEY_R: return shift ? 'R' : 'r';
        case KEY_S: return shift ? 'S' : 's';  case KEY_T: return shift ? 'T' : 't';
        case KEY_U: return shift ? 'U' : 'u';  case KEY_V: return shift ? 'V' : 'v';
        case KEY_W: return shift ? 'W' : 'w';  case KEY_X: return shift ? 'X' : 'x';
        case KEY_Y: return shift ? 'Y' : 'y';  case KEY_Z: return shift ? 'Z' : 'z';
        case KEY_1: return shift ? '!' : '1';  case KEY_2: return shift ? '@' : '2';
        case KEY_3: return shift ? '#' : '3';  case KEY_4: return shift ? '$' : '4';
        case KEY_5: return shift ? '%' : '5';  case KEY_6: return shift ? '^' : '6';
        case KEY_7: return shift ? '&' : '7';  case KEY_8: return shift ? '*' : '8';
        case KEY_9: return shift ? '(' : '9';  case KEY_0: return shift ? ')' : '0';
        case KEY_SPACE:      return ' ';
        case KEY_MINUS:      return shift ? '_' : '-';
        case KEY_EQUAL:      return shift ? '+' : '=';
        case KEY_LEFTBRACE:  return shift ? '{' : '[';
        case KEY_RIGHTBRACE: return shift ? '}' : ']';
        case KEY_SEMICOLON:  return shift ? ':' : ';';
        case KEY_APOSTROPHE: return shift ? '"' : '\'';
        case KEY_GRAVE:      return shift ? '~' : '`';
        case KEY_BACKSLASH:  return shift ? '|' : '\\';
        case KEY_COMMA:      return shift ? '<' : ',';
        case KEY_DOT:        return shift ? '>' : '.';
        case KEY_SLASH:      return shift ? '?' : '/';
        default:             return -1;
    }
}

static void pw_render(void) {
    if (g_pw_phase == PwPhase::Working) {
        if (g_pw_title) lv_label_set_text(g_pw_title, "USB gadget");
        if (g_pw_field) lv_label_set_text(g_pw_field, "working...");
    } else {  /* Entry */
        if (g_pw_title) lv_label_set_text(g_pw_title, "Device password");
        if (g_pw_field) {
            std::string dots(g_pw_buf.size(), '*');
            lv_label_set_text(g_pw_field, dots.c_str());
        }
    }
}

static void pw_set_status(const char* s) {
    if (g_pw_msg) lv_label_set_text(g_pw_msg, s ? s : "");
}

static void pw_show(void) {
    g_esc_down_us = 0;             /* don't let a stale ESC-hold leak into the prompt */
    if (g_pw_panel) {
        lv_obj_clear_flag(g_pw_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_pw_panel);
    }
}

static void pw_close(void) {
    g_pw_phase = PwPhase::Off;
    g_pw_buf.clear();
    g_pw_shift = false;
    if (g_pw_panel) lv_obj_add_flag(g_pw_panel, LV_OBJ_FLAG_HIDDEN);
}

/* Apply a successful gadget up/down: reopen (or close) the USB nodes and set
 * the logical target accordingly. */
static void gadget_apply_ok(PwAction act, platform::UsbTarget pending) {
    if (!g_usb) return;
    if (act == PwAction::Up) {
        std::string s;
        g_usb->reopen(s);          /* nodes now exist; open the ones that were missing */
        g_usb->set_target(pending);
    } else {
        g_usb->set_target(platform::UsbTarget::Off);
        g_usb->stop();             /* release the (now-gone) nodes */
    }
    persist_settings();
}

/* Kick off an up/down. Starts the helper passwordless (sudo -n) in the
 * background; the prompt shows "working..." and gadget_pump() handles the
 * result — switching to password entry if sudo needs one. Never blocks. */
static void request_gadget(PwAction act, platform::UsbTarget pending) {
    if (!g_gadget || g_gadget->busy()) return;
    g_pw_action  = act;
    g_pw_pending = pending;
    g_pw_buf.clear();
    g_pw_shift   = false;
    if (!g_gadget->begin(act == PwAction::Up ? "up" : "down", "")) {
        g_pw_phase = PwPhase::Entry; pw_render(); pw_set_status("could not start helper"); pw_show();
        return;
    }
    g_pw_phase = PwPhase::Working;
    pw_render();
    pw_set_status(act == PwAction::Up ? "Bringing USB up..." : "Releasing USB...");
    pw_show();
}

static void pw_submit(void) {
    if (!g_gadget || g_pw_buf.empty()) return;
    if (!g_gadget->begin(g_pw_action == PwAction::Up ? "up" : "down", g_pw_buf)) {
        pw_set_status("could not start helper");
        return;
    }
    g_pw_phase = PwPhase::Working;
    pw_render();
    pw_set_status("Working...");
}

/* Poll the in-flight helper job each tick; apply its result when it finishes. */
static void gadget_pump(void) {
    if (!g_gadget || g_pw_phase != PwPhase::Working) return;
    platform::GadgetOutcome o;
    if (!g_gadget->poll(o)) return;
    if (o.result == platform::GadgetResult::Ok) {
        gadget_apply_ok(g_pw_action, g_pw_pending);
        pw_close();
    } else if (o.result == platform::GadgetResult::NeedPassword) {
        g_pw_phase = PwPhase::Entry; g_pw_buf.clear(); pw_render(); pw_set_status("");
    } else {
        g_pw_phase = PwPhase::Entry; g_pw_buf.clear(); pw_render();
        pw_set_status(o.message.empty() ? "Failed" : o.message.c_str());
    }
}

static void help_toggle(void) {
    g_help_open = !g_help_open;
    g_esc_down_us = 0;
    if (!g_help_panel) return;
    if (g_help_open) { lv_obj_clear_flag(g_help_panel, LV_OBJ_FLAG_HIDDEN); lv_obj_move_foreground(g_help_panel); }
    else             { lv_obj_add_flag(g_help_panel, LV_OBJ_FLAG_HIDDEN); }
}

static void help_close(void) {
    g_help_open = false;
    g_esc_down_us = 0;
    if (g_help_panel) lv_obj_add_flag(g_help_panel, LV_OBJ_FLAG_HIDDEN);
}

static void pw_handle_event(const struct input_event& ev) {
    if (ev.code == KEY_LEFTSHIFT || ev.code == KEY_RIGHTSHIFT) {
        g_pw_shift = (ev.value != 0);
        return;
    }
    if (ev.value != 1 && !(ev.value == 2 && ev.code == KEY_BACKSPACE)) return;
    if (ev.code == KEY_ESC) {            /* cancel in any phase (aborts a running job) */
        if (g_pw_phase == PwPhase::Working && g_gadget) g_gadget->cancel();
        pw_close();
        return;
    }
    if (g_pw_phase != PwPhase::Entry) return;   /* ignore typing while the job runs */
    switch (ev.code) {
        case KEY_ENTER: case KEY_KPENTER: pw_submit(); return;
        case KEY_BACKSPACE:
            if (!g_pw_buf.empty()) { g_pw_buf.pop_back(); pw_render(); }
            return;
        default: {
            int c = evdev_char(ev.code, g_pw_shift);
            if (c > 0 && g_pw_buf.size() < 128) { g_pw_buf.push_back((char)c); pw_render(); }
            return;
        }
    }
}

static void poll_keys(void) {
    /* checked every poll so it fires even if the device has key-repeat off */
    if (g_esc_down_us && now_us() - g_esc_down_us >= kExitHoldUs) {
        g_running = false;
        return;
    }
    struct input_event ev;
    for (int i = 0; i < g_kbd_n; ++i) {
        while (read(g_kbd_fds[i], &ev, sizeof ev) == (ssize_t)sizeof ev) {
            if (ev.type != EV_KEY) continue;
            if (g_pw_phase != PwPhase::Off) { pw_handle_event(ev); continue; }
            if (g_help_open) {   /* help is a modal overlay: H or Esc closes, swallow the rest */
                if (ev.value == 1 && (ev.code == KEY_H || ev.code == KEY_ESC)) help_close();
                continue;
            }
            if (ev.code == KEY_ESC) {
                if (ev.value == 1)      g_esc_down_us = now_us();  /* press  */
                else if (ev.value == 0) g_esc_down_us = 0;         /* release: too short, no quit */
                continue;
            }
            if (ev.value != 1) continue;  /* other keys: key-down only */
            switch (ev.code) {
                case KEY_K:          if (g_cw) { g_cw->cycle_mode();   persist_settings(); } break;
                case KEY_LEFTBRACE:  if (g_cw) { g_cw->adjust_wpm(-1); persist_settings(); } break;
                case KEY_RIGHTBRACE: if (g_cw) { g_cw->adjust_wpm(+1); persist_settings(); } break;
                case KEY_S:          if (g_tone) { g_tone->set_enabled(!g_tone->enabled()); persist_settings(); } break;
                case KEY_MINUS:      if (g_tone) { g_tone->set_freq(g_tone->freq() - 50);   persist_settings(); } break;
                case KEY_EQUAL:      if (g_tone) { g_tone->set_freq(g_tone->freq() + 50);   persist_settings(); } break;
                case KEY_COMMA:      if (g_tone) { g_tone->set_volume(g_tone->volume() - 0.1f); persist_settings(); } break;
                case KEY_DOT:        if (g_tone) { g_tone->set_volume(g_tone->volume() + 0.1f); persist_settings(); } break;
                case KEY_U:          if (g_usb) {  /* Off -> HID -> Serial -> WinKeyer -> Off */
                                        using T = platform::UsbTarget;
                                        T t = g_usb->target();
                                        g_usb->set_target(t == T::Off ? T::Hid : t == T::Hid ? T::Serial
                                                          : t == T::Serial ? T::WinKeyer : T::Off);
                                        persist_settings();
                                     } break;
                case KEY_R:          if (g_usb) {  /* toggle decoded <-> raw */
                                        using C = platform::UsbContent;
                                        g_usb->set_content(g_usb->content() == C::Raw ? C::Decoded : C::Raw);
                                        persist_settings();
                                     } break;
                case KEY_Y:          if (g_usb) {  /* serial raw: RTS line <-> 1/0 bytes */
                                        using K = platform::UsbSerialKeying;
                                        g_usb->set_serial_keying(g_usb->serial_keying() == K::Ascii ? K::Rts : K::Ascii);
                                        persist_settings();
                                     } break;
                case KEY_G:          if (g_gadget) {  /* bring the USB gadget up / release it */
                                        if (g_gadget->up())
                                            request_gadget(PwAction::Down,
                                                           g_usb ? g_usb->target() : platform::UsbTarget::Off);
                                        else
                                            request_gadget(PwAction::Up,
                                                           g_usb ? g_usb->target() : platform::UsbTarget::Hid);
                                     } break;
                case KEY_H:          help_toggle(); break;
                default: break;
            }
        }
    }
}

static void close_keypads(void) {
    for (int i = 0; i < g_kbd_n; ++i) close(g_kbd_fds[i]);
}
#endif

/* ---- display bring-up ----------------------------------------------- */
#if !(defined(USE_DESKTOP) && USE_DESKTOP)
static const char* fbdev_path(void) {
    /* Device selection, following the Mountable app. The CardputerZero exposes
     * the physical 1.9" panel as its own node, /dev/fb_lcd, separate from
     * /dev/fb0 (which the launcher composites - status bar and all). Drawing to
     * /dev/fb_lcd takes the panel directly, so the launcher's status bar does
     * not sit on top of us.
     *   1. CW_KEYER_FBDEV                - explicit override for SSH testing
     *   2. /dev/fb_lcd                   - the LCD's own node, when present
     *   3. APPLAUNCH_LINUX_FBDEV_DEVICE  - whatever the launcher handed us
     *   4. /dev/fb0                      - last-resort default */
    const char* p = getenv("CW_KEYER_FBDEV");
    if (p && *p) return p;
    if (access("/dev/fb_lcd", F_OK) == 0) return "/dev/fb_lcd";
    p = getenv("APPLAUNCH_LINUX_FBDEV_DEVICE");
    return (p && *p) ? p : "/dev/fb0";
}

/* Write the whole panel to black, straight to the framebuffer. LVGL only
 * repaints its own (dirty) regions, so anything it doesn't cover keeps the
 * launcher/desktop pixels that were there before - that's the bleed-through.
 * We blank the full fb once at startup (clean slate under the UI) and again on
 * exit (leave the screen clear when the process ends, so the launcher comes
 * back to blank rather than to our leftover frame). */
static void fb_blank(void) {
    int fd = open(fbdev_path(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return;
    struct fb_fix_screeninfo fi;
    if (ioctl(fd, FBIOGET_FSCREENINFO, &fi) == 0 && fi.smem_len > 0) {
        void* p = mmap(nullptr, fi.smem_len, PROT_WRITE, MAP_SHARED, fd, 0);
        if (p != MAP_FAILED) {
            memset(p, 0, fi.smem_len);
            munmap(p, fi.smem_len);
        }
    }
    close(fd);
}

/* APPLaunch's "page UI lock": an exclusive flock on a lock file. While an app
 * holds it, the launcher pauses its own UI (no status bar drawn over us); when
 * released, the launcher resumes and repaints its home screen. An app that
 * writes the framebuffer directly (as we do) must hold this lock, or the
 * launcher keeps drawing on top of it and never cleanly resumes on exit. We
 * take it natively (non-blocking) rather than spawning the ui_lock.py wrapper,
 * resolving the path exactly as the launcher does. */
static int g_ui_lock_fd = -1;

static bool dir_usable(const char* d) {
    return d && d[0] && access(d, W_OK | X_OK) == 0;
}

static std::string ui_lock_path(void) {
    const char* kName = "M5CardputerZero-APPLaunch_fcntl.lock";
    const char* xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] == '/' && dir_usable(xdg))
        return std::string(xdg) + "/" + kName;
    std::string run_user = "/run/user/" + std::to_string((unsigned)geteuid());
    if (dir_usable(run_user.c_str()))
        return run_user + "/" + kName;
    return std::string("/tmp/") + kName;   /* legacy fallback */
}

static void ui_lock_acquire(void) {
    const std::string path = ui_lock_path();
    int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) { fprintf(stderr, "cw_keyer: UI lock open failed: %s\n", strerror(errno)); return; }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        fprintf(stderr, "cw_keyer: UI lock busy (%s); launcher may draw on top\n", strerror(errno));
        close(fd);
        return;
    }
    g_ui_lock_fd = fd;   /* held for the process lifetime */
}

static void ui_lock_release(void) {
    if (g_ui_lock_fd < 0) return;
    flock(g_ui_lock_fd, LOCK_UN);
    close(g_ui_lock_fd);
    g_ui_lock_fd = -1;
}
#endif

static lv_display_t* create_display(void) {
#if defined(USE_DESKTOP) && USE_DESKTOP
    return lv_sdl_window_create(kScreenW, kScreenH);
#else
    lv_display_t* d = lv_linux_fbdev_create();
    if (!d) return nullptr;
    if (lv_linux_fbdev_set_file(d, fbdev_path()) != LV_RESULT_OK) {
        lv_display_delete(d);
        return nullptr;
    }
    return d;
#endif
}

int main(int argc, char** argv) {
    platform::CwInputConfig cfg;
    platform::SidetoneConfig st_cfg;
    platform::UsbOutputConfig usb_cfg;
    cfg.decoded_history = 40;            /* ~two lines of scrollback */
    load_settings(cfg, st_cfg, usb_cfg); /* restore keyer/tone/USB state */
    if (const char* pcm = getenv("CW_KEYER_PCM");   pcm && *pcm) st_cfg.device = pcm;
    if (const char* hid = getenv("CW_KEYER_HIDG");  hid && *hid) usb_cfg.hid.device = hid;
    if (const char* tty = getenv("CW_KEYER_TTYGS"); tty && *tty) usb_cfg.serial.device = tty;
    for (int i = 1; i < argc; ++i) {     /* explicit flags override saved values */
        if      (!strncmp(argv[i], "--wpm=", 6))     cfg.wpm = atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "--dit=", 6))     cfg.dit_offset = (unsigned)atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "--dah=", 6))     cfg.dah_offset = (unsigned)atoi(argv[i] + 6);
        else if (!strncmp(argv[i], "--chip=", 7))    cfg.chip_path = argv[i] + 7;
        else if (!strncmp(argv[i], "--tone=", 7))    st_cfg.freq_hz = (unsigned)atoi(argv[i] + 7);
        else if (!strncmp(argv[i], "--vol=", 6))     st_cfg.amplitude = atoi(argv[i] + 6) / 100.0f;
        else if (!strncmp(argv[i], "--pcm=", 6))     st_cfg.device = argv[i] + 6;
        else if (!strncmp(argv[i], "--hidg=", 7))    usb_cfg.hid.device = argv[i] + 7;
        else if (!strncmp(argv[i], "--ttygs=", 8))   usb_cfg.serial.device = argv[i] + 8;
        else if (!strncmp(argv[i], "--raw-key=", 10)) usb_cfg.hid.raw_usage = (unsigned)strtol(argv[i] + 10, nullptr, 0);
        else if (!strcmp(argv[i], "--usb=hid"))      usb_cfg.target = platform::UsbTarget::Hid;
        else if (!strcmp(argv[i], "--usb=serial"))   usb_cfg.target = platform::UsbTarget::Serial;
        else if (!strcmp(argv[i], "--usb=winkeyer")) usb_cfg.target = platform::UsbTarget::WinKeyer;
        else if (!strcmp(argv[i], "--usb=off") ||
                 !strcmp(argv[i], "--no-usb"))       usb_cfg.target = platform::UsbTarget::Off;
        else if (!strcmp(argv[i], "--usb-raw"))      usb_cfg.content = platform::UsbContent::Raw;
        else if (!strcmp(argv[i], "--usb-decoded"))  usb_cfg.content = platform::UsbContent::Decoded;
        else if (!strcmp(argv[i], "--serial-key=rts"))   usb_cfg.serial.keying = platform::UsbSerialKeying::Rts;
        else if (!strcmp(argv[i], "--serial-key=ascii")) usb_cfg.serial.keying = platform::UsbSerialKeying::Ascii;
        else if (!strcmp(argv[i], "--no-tone"))      st_cfg.enabled = false;
        else if (!strcmp(argv[i], "--paddle"))       cfg.mode = cw::KeyerMode::IambicB;
        else if (!strcmp(argv[i], "--straight"))     cfg.mode = cw::KeyerMode::Straight;
    }

#if !(defined(USE_DESKTOP) && USE_DESKTOP)
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    ui_lock_acquire();   /* pause the launcher's UI while we own the screen */
#endif

    lv_init();
    lv_tick_set_cb(tick_cb);

    lv_display_t* disp = create_display();
    if (!disp) {
        fprintf(stderr, "cw_keyer: failed to initialize display\n");
        return 1;
    }

#if !(defined(USE_DESKTOP) && USE_DESKTOP)
    fb_blank();                 /* clear stale desktop before the first paint */
#endif

    build_ui(lv_screen_active());

    /* Sidetone + USB HID first so they outlive the input worker that drives them. */
    platform::Sidetone tone(st_cfg);
    g_tone = &tone;
    std::string terr;
    if (!tone.start(terr))
        fprintf(stderr, "cw_keyer: sidetone off: %s\n", terr.c_str());

    platform::UsbOutput usb(usb_cfg);
    g_usb = &usb;
    /* WinKeyer mode: route the engine's keyed output to the local sidetone. */
    usb.set_winkeyer_sinks([&tone](bool down)   { tone.set_key(down); },
                           [&tone](unsigned hz) { tone.set_freq(hz);  });
    std::string uerr;
    usb.start(uerr);
    if (!uerr.empty())
        fprintf(stderr, "cw_keyer: USB %s (press 'g' to bring the gadget up)\n", uerr.c_str());

    /* Gadget escalation helper: the app brings the configfs gadget up/down on
     * demand via sudo (device password typed in-app), so no root service ships
     * in the package. Override the helper path for SSH dev with CW_KEYER_GADGET. */
    const char* ghelp = getenv("CW_KEYER_GADGET");
    std::string helper = (ghelp && *ghelp)
        ? std::string(ghelp)
        : std::string("/usr/lib/cardputer-cw-keyer/cw-usb-gadget.sh");
    platform::UsbGadget gadget(helper, usb_cfg.hid.device, usb_cfg.serial.device);
    g_gadget = &gadget;

    platform::CwInput cw(cfg);
    g_cw = &cw;
    cw.set_key_listener([&tone, &usb](bool down) { tone.set_key(down); usb.on_key(down); });
    cw.set_char_listener([&usb](char c) { usb.on_char(c); });
    std::string err;
    if (!cw.start(err)) {
        fprintf(stderr, "cw_keyer: key input unavailable: %s (UI only)\n", err.c_str());
    }

    lv_timer_create(refresh_cb, 50, nullptr);
    refresh_ui();

    fprintf(stderr, "cw_keyer: %dx%d, keyer=%s %d wpm\n",
            kScreenW, kScreenH, cw::keyer_mode_name(cfg.mode), cfg.wpm);

#if !(defined(USE_DESKTOP) && USE_DESKTOP)
    open_keypads();
#endif
    while (g_running) {
        lv_timer_handler();
        usb.pump(tick_cb());   /* WinKeyer: drain CDC RX -> engine, advance sender */
#if !(defined(USE_DESKTOP) && USE_DESKTOP)
        poll_keys();
        gadget_pump();   /* advance any in-flight gadget up/down without blocking */
#endif
        usleep(5000);
    }

#if !(defined(USE_DESKTOP) && USE_DESKTOP)
    close_keypads();
    g_cw = nullptr;      /* stop UI reads before cw is destroyed */
    g_tone = nullptr;
    g_usb = nullptr;
    g_gadget = nullptr;
    fb_blank();          /* leave the panel clear, not our last frame */
    ui_lock_release();   /* release last: the launcher resumes + repaints */
#else
    g_cw = nullptr;
    g_tone = nullptr;
    g_usb = nullptr;
    g_gadget = nullptr;
#endif
    return 0;
}
