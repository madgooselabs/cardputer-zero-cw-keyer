#include "sidetone.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#if !(defined(USE_DESKTOP) && USE_DESKTOP)
#include <strings.h>   // strncasecmp
#include <alsa/asoundlib.h>
#endif

namespace platform {

namespace {
constexpr double kTwoPi = 6.283185307179586;
}

#if !(defined(USE_DESKTOP) && USE_DESKTOP)

// libasound prints a scary "Unknown PCM pipewire" to stderr whenever a probe
// misses (e.g. the pipewire ALSA plugin isn't installed). Swallow that noise;
// we act on the snd_pcm_open return code, not ALSA's own logging.
static void alsa_silent(const char*, int, const char*, int, const char*, ...) {}

static bool icontains(const char* hay, const char* needle) {
  if (!hay) return false;
  const size_t n = std::strlen(needle);
  for (const char* p = hay; *p; ++p)
    if (strncasecmp(p, needle, n) == 0) return true;
  return false;
}

static snd_pcm_t* try_open(const char* name, unsigned rate) {
  snd_pcm_t* pcm = nullptr;
  if (snd_pcm_open(&pcm, name, SND_PCM_STREAM_PLAYBACK, 0) < 0) return nullptr;
  if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE,
                         SND_PCM_ACCESS_RW_INTERLEAVED,
                         1,            // mono
                         rate,
                         1,            // allow soft resampling
                         30000) < 0) { // ~30 ms target latency
    snd_pcm_close(pcm);
    return nullptr;
  }
  fprintf(stderr, "cw_keyer: sidetone device = %s\n", name);
  return pcm;
}

// On the CardputerZero card 0 is vc4-hdmi (no speaker) and card 1 is the ES8389
// codec that drives the onboard speaker. Find the speaker's card index: first a
// card whose name looks like the ES83xx codec, else the first non-HDMI card.
static int find_speaker_card() {
  for (int pass = 0; pass < 2; ++pass) {
    int card = -1;
    while (snd_card_next(&card) == 0 && card >= 0) {
      char* name = nullptr;
      if (snd_card_get_name(card, &name) != 0 || !name) { free(name); continue; }
      const bool codec = icontains(name, "es83");
      const bool hdmi  = icontains(name, "hdmi") || icontains(name, "vc4");
      free(name);
      if (pass == 0 ? codec : !hdmi) return card;
    }
  }
  return -1;
}

// Device order matters on this platform. The CardputerZero's audio is PipeWire
// + WirePlumber, and WirePlumber applies the ES8389 "speaker port" (output
// routing / amp / volume). Going through PipeWire ("pipewire"/"pulse"/
// "default") gets that; opening the raw hw device (plughw) bypasses it and can
// play into a disconnected DAC (silent). So prefer the PipeWire routes and keep
// raw hw as a last resort. (PipeWire routes need the user's session, so over a
// bare SSH shell they may fail and we fall through to raw hw.)
static snd_pcm_t* open_pcm(unsigned rate, const std::string& prefer) {
  if (!prefer.empty())
    if (snd_pcm_t* p = try_open(prefer.c_str(), rate)) return p;

  for (const char* n : {"pipewire", "pulse", "default"})
    if (snd_pcm_t* p = try_open(n, rate)) return p;

  int card = find_speaker_card();   // raw hw fallback (bypasses WirePlumber)
  if (card >= 0) {
    char dev[32];
    std::snprintf(dev, sizeof dev, "plughw:%d,0", card);
    if (snd_pcm_t* p = try_open(dev, rate)) return p;
  }
  for (const char* n : {"plughw:1,0", "plughw:0,0", "hw:1,0", "hw:0,0"})
    if (snd_pcm_t* p = try_open(n, rate)) return p;
  return nullptr;
}

Sidetone::Sidetone(SidetoneConfig cfg) : cfg_(cfg) {
  enabled_.store(cfg.enabled);
  freq_hz_.store(cfg.freq_hz);
  amplitude_.store(cfg.amplitude);
}

Sidetone::~Sidetone() { stop(); }

bool Sidetone::start(std::string& error) {
  snd_lib_error_set_handler(alsa_silent);   // quiet the probe-miss stderr noise
  snd_pcm_t* pcm = open_pcm(cfg_.rate, cfg_.device);
  if (!pcm) { error = "no ALSA playback device"; return false; }
  pcm_ = pcm;
  running_.store(true);
  thread_ = std::thread([this] { run(); });
  return true;
}

void Sidetone::stop() {
  if (running_.exchange(false) && thread_.joinable()) thread_.join();
  if (pcm_) {
    snd_pcm_close(static_cast<snd_pcm_t*>(pcm_));
    pcm_ = nullptr;
  }
}

// Continuously feed the PCM: a sine when keyed, silence otherwise. An envelope
// ramps the amplitude up/down over ramp_ms so keying has no audible click, and
// the phase runs continuously so there is never a discontinuity.
void Sidetone::run() {
  snd_pcm_t* pcm = static_cast<snd_pcm_t*>(pcm_);
  const unsigned rate   = cfg_.rate;
  const unsigned period = std::max(32u, rate / 200);  // ~5 ms chunks
  const float    step   = 1.0f / std::max(1u, (cfg_.ramp_ms * rate) / 1000u);

  std::vector<int16_t> buf(period);
  double phase = 0.0;
  float  env   = 0.0f;

  while (running_.load()) {
    const bool   on  = key_down_.load() && enabled_.load();
    const float  amp = amplitude_.load();                 // live volume
    const double w   = kTwoPi * static_cast<double>(freq_hz_.load()) / rate;
    for (unsigned i = 0; i < period; ++i) {
      if (on) { env += step; if (env > 1.0f) env = 1.0f; }
      else    { env -= step; if (env < 0.0f) env = 0.0f; }
      float s = (env > 0.0f) ? amp * env * static_cast<float>(std::sin(phase)) : 0.0f;
      phase += w;
      if (phase >= kTwoPi) phase -= kTwoPi;
      int v = static_cast<int>(s * 32767.0f);
      buf[i] = static_cast<int16_t>(std::max(-32768, std::min(32767, v)));
    }
    snd_pcm_sframes_t n = snd_pcm_writei(pcm, buf.data(), period);
    if (n < 0) snd_pcm_recover(pcm, static_cast<int>(n), 1);  // underrun: re-prime
  }
}

#else  // desktop preview: no audio

Sidetone::Sidetone(SidetoneConfig cfg) : cfg_(cfg) {
  enabled_.store(cfg.enabled);
  freq_hz_.store(cfg.freq_hz);
  amplitude_.store(cfg.amplitude);
}
Sidetone::~Sidetone() {}
bool Sidetone::start(std::string&) { return true; }
void Sidetone::stop() {}
void Sidetone::run() {}

#endif

}  // namespace platform
