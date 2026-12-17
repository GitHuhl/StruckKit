// pm_drumkit_render — a listening and measuring bench for the physically voiced drums. Not a CTest
// (it asserts nothing); it renders and reports, so voicing changes can be judged by numbers as
// well as by ear.
//
// Usage:  pm-drumkit-render [out-dir]
//
// For each snare variant it prints the peak, the decay (time to -20 / -40 / -60 dB), how long the
// wires rattle and how loud they are against the body, the energy split across frequency bands
// over the attack, and the strongest partials in the body. With an out-dir it writes snare_*.wav (32-bit float stereo).

#include "VoiceManager.hpp"
#include "pm_addresses.h"
#include "pm_midi.h"
#include "pm_params.h"

#include <algorithm>
#include <chrono>
#include <complex>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

static constexpr double   kSR = 48000.0;
static constexpr uint32_t kN  = 512;

struct Stereo { std::vector<float> L, R; };
struct Hit    { double at; uint8_t note; uint16_t vel; };
static constexpr uint8_t kPedalCC = 255;   // a Hit with this note is the hi-hat pedal (CC 4)
using Params = std::vector<std::pair<DrumKitParamItem, float>>;

static void setVM(VoiceManager& vm, MIDIParamItem item, float v) {
   vm.setVoiceManagerParameter(MODULE_PARAM_ADDRESS(ModuleParamKindMIDI, ModuleInstance1, item), v);
}

static Stereo render(const std::vector<Hit>& hits, double seconds, const Params& params) {
   VoiceManager vm(kSR, kN);
   setVM(vm, MIDIParamItemVoiceCount, 16);
   setVM(vm, MIDIParamItemChannelFilterValue, 0);
   setVM(vm, MIDIParamItemGroupFilterValue, 0);
   setVM(vm, MIDIParamItemVoiceStealAlgorithm, VoiceStealAlgorithmOldest);
   setVM(vm, MIDIParamItemFreeRun, 0);
   setVM(vm, MIDIParamItemLegato, 0);
   for (const auto& p : params)
      vm.setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindDrumKit, ModuleInstance1, p.first), p.second);

   const size_t total = (size_t)(seconds * kSR);
   Stereo out;
   out.L.assign(total, 0.0f);
   out.R.assign(total, 0.0f);
   size_t next = 0;
   for (size_t pos = 0; pos < total;) {
      size_t end = std::min(total, pos + kN);
      if (next < hits.size()) {
         const size_t hitPos = (size_t)(hits[next].at * kSR);
         if (hitPos <= pos) {
            if (hits[next].note == kPedalCC) {   // the hi-hat pedal: CC 4, vel 0 open .. 0xFFFF closed
               pm::UmpMessage cc = pm::makeNoteOn(0, 1);
               cc.status = pm::ump::Status::ControlChange;
               cc.note = 0; cc.velocity = 0; cc.ccIndex = 4;
               cc.ccData = (uint32_t)hits[next].vel * 65537u;
               vm.handleMIDIMessage(cc);
            } else {
               vm.handleMIDIMessage(pm::makeNoteOn(hits[next].note, hits[next].vel));
               vm.handleMIDIMessage(pm::makeNoteOff(hits[next].note));
            }
            ++next;
            continue;
         }
         end = std::min(end, hitPos);
      }
      vm.process((uint32_t)(end - pos), &out.L[pos], &out.R[pos]);
      pos = end;
   }
   return out;
}

static double mid(const Stereo& s, size_t i) { return 0.5 * ((double)s.L[i] + (double)s.R[i]); }

static double rms(const Stereo& s, double t0, double len) {
   const size_t a = (size_t)(t0 * kSR), b = std::min(s.L.size(), (size_t)((t0 + len) * kSR));
   double acc = 0.0;
   for (size_t i = a; i < b; ++i) acc += mid(s, i) * mid(s, i);
   return (b > a) ? std::sqrt(acc / (double)(b - a)) : 0.0;
}

static double db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

// Time for the 5 ms RMS envelope to fall `drop` dB below its peak.
static double decayTo(const Stereo& s, double drop) {
   double peak = 0.0;
   for (double t = 0.0; t < 0.1; t += 0.001) peak = std::max(peak, rms(s, t, 0.005));
   for (double t = 0.0; t + 0.005 < s.L.size() / kSR; t += 0.001)
      if (t > 0.005 && db(rms(s, t, 0.005) / peak) < -drop) return t;
   return s.L.size() / kSR;
}

// Goertzel power of the mid channel at hz over [t0, t0+len), Hann window.
static double tone(const Stereo& s, double hz, double t0, double len) {
   const long   a = (long)std::lround(t0 * kSR);   // may be negative: zero-padded before the hit
   const size_t n = (size_t)(len * kSR);
   const double w = 2.0 * M_PI * hz / kSR, c = 2.0 * std::cos(w);
   double s1 = 0, s2 = 0;
   for (size_t i = 0; i < n; ++i) {
      const long   at  = a + (long)i;
      const double x   = (at >= 0 && at < (long)s.L.size()) ? mid(s, (size_t)at) : 0.0;
      const double win = 0.5 * (1.0 - std::cos(2.0 * M_PI * i / (n - 1)));
      const double s0 = x * win + c * s1 - s2;
      s2 = s1; s1 = s0;
   }
   return std::max(0.0, s1 * s1 + s2 * s2 - c * s1 * s2);
}

// Energy share in octave-ish bands over [t0, t0+len), via a coarse Goertzel scan.
static void bands(const Stereo& s, double t0, double len, double out[5]) {
   static const double edges[6] = { 40, 400, 1200, 3000, 8000, 20000 };
   for (int b = 0; b < 5; ++b) out[b] = 0.0;
   double total = 0.0;
   for (double f = 40.0; f < 20000.0; f *= 1.02) {
      const double p = tone(s, f, t0, len) * f;   // per log-frequency step
      for (int b = 0; b < 5; ++b)
         if (f >= edges[b] && f < edges[b + 1]) out[b] += p;
      total += p;
   }
   for (int b = 0; b < 5; ++b) out[b] = (total > 0) ? 100.0 * out[b] / total : 0.0;
}

// The few strongest spectral peaks below 2 kHz over [t0, t0+len).
static std::string peaks(const Stereo& s, double t0, double len) {
   std::vector<std::pair<double, double>> spec;
   for (double f = 30.0; f < 2000.0; f += 1.0) spec.push_back({ f, tone(s, f, t0, len) });
   std::vector<std::pair<double, double>> pk;
   for (size_t i = 1; i + 1 < spec.size(); ++i)
      if (spec[i].second > spec[i - 1].second && spec[i].second >= spec[i + 1].second)
         pk.push_back(spec[i]);
   std::sort(pk.begin(), pk.end(), [](auto& a, auto& b) { return a.second > b.second; });
   std::string r;
   const double top = pk.empty() ? 1.0 : pk[0].second;
   for (size_t i = 0; i < pk.size() && i < 6; ++i) {
      char b[48];
      std::snprintf(b, sizeof(b), " %4.0fHz(%+.0f)", pk[i].first, 10.0 * std::log10(pk[i].second / top));
      r += b;
   }
   return r;
}

static void writeWav(const std::string& path, const Stereo& s) {
   FILE* f = std::fopen(path.c_str(), "wb");
   if (!f) return;
   const uint32_t frames = (uint32_t)s.L.size(), bytes = frames * 8;
   auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
   auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
   std::fwrite("RIFF", 1, 4, f); u32(36 + bytes); std::fwrite("WAVE", 1, 4, f);
   std::fwrite("fmt ", 1, 4, f); u32(16); u16(3); u16(2); u32((uint32_t)kSR); u32((uint32_t)kSR * 8); u16(8); u16(32);
   std::fwrite("data", 1, 4, f); u32(bytes);
   for (uint32_t i = 0; i < frames; ++i) { std::fwrite(&s.L[i], 4, 1, f); std::fwrite(&s.R[i], 4, 1, f); }
   std::fclose(f);
}

static void report(const char* name, uint8_t note, uint16_t vel, const Params& p) {
   const Stereo s = render({ { 0.0, note, vel } }, 2.0, p);
   const Stereo noWires = [&] { Params q = p; q.push_back({ DrumKitParamItemSnareWires, 0.0f }); return render({ { 0.0, note, vel } }, 2.0, q); }();
   // Wire-only signal = full minus no-wires (the body and attack layers are identical).
   Stereo w = s;
   for (size_t i = 0; i < w.L.size(); ++i) { w.L[i] -= noWires.L[i]; w.R[i] -= noWires.R[i]; }
   double peak = 0.0;
   for (size_t i = 0; i < s.L.size(); ++i) peak = std::max(peak, std::fabs(mid(s, i)));
   // Bands over a 200 ms window centred on the hit's first 50 ms, so the attack is fully weighted.
   double b[5];
   bands(s, -0.075, 0.2, b);
   std::printf("  %-22s peak %5.2f  decay -20/-40/-60 dB: %3.0f/%3.0f/%3.0f ms  wires -40 dB: %3.0f ms"
               "  wire/body %+5.1f dB\n",
               name, peak, 1000 * decayTo(s, 20), 1000 * decayTo(s, 40), 1000 * decayTo(s, 60),
               1000 * decayTo(w, 40), db(rms(w, 0.0, 0.15) / rms(noWires, 0.0, 0.15)));
   std::printf("  %-22s bands(0-125ms) <400 %4.1f%%  400-1.2k %4.1f%%  1.2-3k %4.1f%%  3-8k %4.1f%%  >8k %4.1f%%"
               "   body peaks:%s\n",
               "", b[0], b[1], b[2], b[3], b[4], peaks(noWires, 0.02, 0.15).c_str());
}

// The strongest spectral peak between lo and hi Hz over [t0, t0+len), to 0.5 Hz.
static double peakHz(const Stereo& s, double lo, double hi, double t0, double len) {
   double best = lo, bestP = -1.0;
   for (double f = lo; f < hi; f += 0.5) {
      const double p = tone(s, f, t0, len);
      if (p > bestP) { bestP = p; best = f; }
   }
   return best;
}

// Toms: level and decay, the main partials, and the pitch bend (the fundamental early in the note
// against late in it).
static void reportTom(const char* name, uint8_t note, uint16_t vel, const Params& p) {
   const Stereo s = render({ { 0.0, note, vel } }, 3.0, p);
   double peak = 0.0;
   for (size_t i = 0; i < s.L.size(); ++i) peak = std::max(peak, std::fabs(mid(s, i)));
   // Follow one partial: the strongest low one late in the note, then the same partial (within
   // +-12%) early on.
   const double late  = peakHz(s, 40.0, 400.0, 0.25, 0.25);
   const double early = peakHz(s, late * 0.97, late * 1.12, 0.0, 0.05);
   std::printf("  %-24s peak %4.2f  decay -20/-40/-60 dB: %4.0f/%4.0f/%4.0f ms  pitch %5.1f -> %5.1f Hz (%+.2f st)\n",
               name, peak, 1000 * decayTo(s, 20), 1000 * decayTo(s, 40), 1000 * decayTo(s, 60),
               early, late, 12.0 * std::log2(early / late));
   std::printf("  %-24s partials:%s\n", "", peaks(s, 0.05, 0.3).c_str());
}

// Percussion octave: peak, decay, the band split over the first 100 ms, and the strongest partials
// early in the note.
static void reportPerc(const char* name, uint8_t note, uint16_t vel, const Params& p) {
   const Stereo s = render({ { 0.0, note, vel } }, 5.0, p);
   double peak = 0.0;
   for (size_t i = 0; i < s.L.size(); ++i) peak = std::max(peak, std::fabs(mid(s, i)));
   double b[5];
   bands(s, 0.0, 0.1, b);
   std::printf("  %-22s peak %4.2f  -20/-40 dB %5.0f/%5.0f ms  <400 %4.1f%% 400-1.2k %4.1f%% 1.2-3k %4.1f%% 3-8k %4.1f%% >8k %4.1f%%\n",
               name, peak, 1000 * decayTo(s, 20), 1000 * decayTo(s, 40), b[0], b[1], b[2], b[3], b[4]);
   std::printf("  %-22s partials:%s\n", "", peaks(s, 0.01, 0.1).c_str());
}

// Cymbals: peak, then per time window the level, spectral centroid and share above 6 kHz — a
// crash's bloom shows as the centroid and the >6k share climbing after the hit.
// In-place radix-2 FFT (n a power of two).
static void fft(std::vector<std::complex<double>>& a) {
   const size_t n = a.size();
   for (size_t i = 1, j = 0; i < n; ++i) {
      size_t bit = n >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(a[i], a[j]);
   }
   for (size_t len = 2; len <= n; len <<= 1) {
      const std::complex<double> w = std::polar(1.0, -2.0 * M_PI / (double)len);
      for (size_t i = 0; i < n; i += len) {
         std::complex<double> u = 1.0;
         for (size_t k = 0; k < len / 2; ++k) {
            const std::complex<double> x = a[i + k], y = a[i + k + len / 2] * u;
            a[i + k] = x + y; a[i + k + len / 2] = x - y; u *= w;
         }
      }
   }
}

// Spectral centroid and share of power above 6 kHz over 100 Hz .. 18 kHz, summing every FFT bin
// of a Hann-windowed stretch (point samples would miss a cymbal's sparse high partials).
static void spectrumStats(const Stereo& s, double t0, double len, double& centroid, double& above6k) {
   const size_t i0 = (size_t)(t0 * kSR), n = (size_t)(len * kSR);
   size_t N = 1;
   while (N < n) N <<= 1;
   std::vector<std::complex<double>> a(N, 0.0);
   for (size_t i = 0; i < n && i0 + i < s.L.size(); ++i)
      a[i] = mid(s, i0 + i) * (0.5 - 0.5 * std::cos(2.0 * M_PI * (double)i / (double)n));
   fft(a);
   double tot = 0.0, cen = 0.0, hi = 0.0;
   for (size_t k = 1; k < N / 2; ++k) {
      const double f = (double)k * kSR / (double)N;
      if (f < 100.0 || f >= 18000.0) continue;
      const double pw = std::norm(a[k]);
      tot += pw; cen += pw * f; if (f > 6000.0) hi += pw;
   }
   centroid = tot > 0.0 ? cen / tot : 0.0;
   above6k  = tot > 0.0 ? 100.0 * hi / tot : 0.0;
}

static void reportCymbal(const char* name, uint8_t note, uint16_t vel, const Params& p) {
   const Stereo s = render({ { 0.0, note, vel } }, 3.0, p);
   double peak = 0.0;
   for (size_t i = 0; i < s.L.size(); ++i) peak = std::max(peak, (double)std::max(std::fabs(s.L[i]), std::fabs(s.R[i])));
   std::printf("  %-26s peak %4.2f  -40 dB at %4.0f ms\n", name, peak, 1000 * decayTo(s, 40));
   static const double win[][2] = { { 0, .01 }, { .01, .05 }, { .05, .15 }, { .15, .4 }, { .4, 1 }, { 1, 2 } };
   std::printf("  %-26s", "");
   for (const auto& w : win) {
      double cen, hi;
      spectrumStats(s, w[0], w[1] - w[0], cen, hi);
      std::printf(" [%3.0f-%4.0fms %4.0fdB %5.0fHz %2.0f%%]", 1000 * w[0], 1000 * w[1],
                  db(rms(s, w[0], w[1] - w[0])), cen, hi);
   }
   std::printf("\n");
}

// CPU cost: render `n` notes one second apart (each rings out fully) back to back and report the time per
// second of audio as a percentage of one core (best of 3 runs, to dodge scheduler noise).
static void reportCost(const char* name, uint8_t note) {
   const int n = 20;
   std::vector<Hit> hits;
   for (int i = 0; i < n; ++i) hits.push_back({ (double)i, note, 0xFFFF });
   double best = 1e9;
   for (int r = 0; r < 3; ++r) {
      const auto t0 = std::chrono::steady_clock::now();
      const Stereo s = render(hits, (double)n, {});
      const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      best = std::min(best, sec);
      (void)s;
   }
   std::printf("  %-22s %.3f%% of one core at one hit per second\n", name, 100.0 * best / (double)n);
}

int main(int argc, char** argv) {
   const std::string outDir = (argc > 1) ? argv[1] : "";
   const uint8_t E = 64, F = 65;

   std::printf("Cost (48 kHz, %u-sample blocks, includes voice-manager overhead):\n", kN);
   reportCost("kick", 60);
   reportCost("snare", E);
   reportCost("rimshot", F);
   reportCost("rack tom", 69);
   reportCost("hat closed", 70);
   reportCost("hat half", 68);
   reportCost("hat open", 66);
   reportCost("crash", 61);

   std::printf("Kick:\n");
   reportTom("kick 22\", vel 1.0", 60, 0xFFFF, {});
   reportTom("kick 22\", vel 0.4", 60, 0x6600, {});
   reportTom("kick 2 20\", vel 1.0", 62, 0xFFFF, {});

   std::printf("Snare:\n");
   report("default, vel 1.0", E, 0xFFFF, {});
   report("default, vel 0.5", E, 0x8000, {});
   report("ghost, vel 0.15", E, 0x2600, {});
   report("tension 0 (loose)", E, 0xC000, { { DrumKitParamItemSnareTension, 0.0f } });
   report("tension 1 (tight)", E, 0xC000, { { DrumKitParamItemSnareTension, 1.0f } });
   report("position 0 (centre)", E, 0xC000, { { DrumKitParamItemSnarePosition, 0.0f } });
   report("position 1 (edge)", E, 0xC000, { { DrumKitParamItemSnarePosition, 1.0f } });
   report("ring 0", E, 0xC000, { { DrumKitParamItemSnareRing, 0.0f } });
   report("ring 1", E, 0xC000, { { DrumKitParamItemSnareRing, 1.0f } });
   report("rimshot, vel 1.0", F, 0xFFFF, {});
   report("cross-stick, vel 1.0", F, 0xFFFF, { { DrumKitParamItemRimKey, 1.0f } });
   report("rim click, vel 1.0", F, 0xFFFF, { { DrumKitParamItemRimKey, 2.0f } });

   std::printf("Toms:\n");
   const uint8_t G = 67, A = 69, B = 71;
   reportTom("floor 16\", vel 1.0", G, 0xFFFF, {});
   reportTom("floor 16\", vel 0.3", G, 0x4C00, {});
   reportTom("rack 12\", vel 1.0", A, 0xFFFF, {});
   reportTom("rack 10\", vel 1.0", B, 0xFFFF, {});
   reportTom("rack 12\", reso 0 (low)", A, 0xFFFF, { { DrumKitParamItemTomReso, 0.0f } });
   reportTom("rack 12\", reso 1 (high)", A, 0xFFFF, { { DrumKitParamItemTomReso, 1.0f } });
   reportTom("rack 12\", centre hit", A, 0xFFFF, { { DrumKitParamItemTomPosition, 0.0f } });
   reportTom("rack 12\", edge hit", A, 0xFFFF, { { DrumKitParamItemTomPosition, 1.0f } });
   reportTom("floor, ring 0", G, 0xFFFF, { { DrumKitParamItemTomRing, 0.0f } });
   reportTom("floor, ring 1", G, 0xFFFF, { { DrumKitParamItemTomRing, 1.0f } });

   std::printf("Percussion octave (vel 1.0):\n");
   static const struct { const char* name; uint8_t note; } kPerc[] = {
      { "tumba (C)", 48 }, { "cowbell (C#)", 49 }, { "conga (D)", 50 }, { "claves (D#)", 51 },
      { "conga mute (E)", 52 }, { "bongo hembra (F)", 53 }, { "wood block (F#)", 54 },
      { "bongo macho (G)", 55 }, { "triangle mute (G#)", 56 }, { "timbale low (A)", 57 },
      { "triangle (A#)", 58 }, { "timbale high (B)", 59 },
   };
   for (const auto& k : kPerc) reportPerc(k.name, k.note, 0xFFFF, {});
   reportPerc("conga (D), vel 0.4", 50, 0x6600, {});
   reportPerc("GM agogo high (67)", 67, 0xFFFF, { { DrumKitParamItemKeyMap, 1.0f } });
   reportPerc("GM agogo low (68)", 68, 0xFFFF, { { DrumKitParamItemKeyMap, 1.0f } });
   reportPerc("GM wood block low (77)", 77, 0xFFFF, { { DrumKitParamItemKeyMap, 1.0f } });

   const uint8_t Cs = 61, Ds = 63, Fs = 66, Gs = 68, As = 70;
   std::printf("Crash contrast (strongest partials, 50-300 ms):\n");
   for (uint8_t n : { Cs, Ds }) {
      const Stereo c = render({ { 0.0, n, 0xC000 } }, 1.0, {});
      double tot = 0.0, cen = 0.0;
      for (double f = 100.0; f < 18000.0; f *= 1.06) { const double pw = tone(c, f, 0.05, 0.25) * f; tot += pw; cen += pw * f; }
      std::printf("  %s: centroid %5.0f Hz, partials:%s\n", n == Cs ? "crash 1" : "crash 2", tot > 0 ? cen / tot : 0.0,
                  peaks(c, 0.05, 0.25).c_str());
   }
   std::printf("Cymbals (window: level, centroid, share above 6 kHz):\n");
   reportCymbal("crash 1 (20\"), vel 1.0", Cs, 0xFFFF, {});
   reportCymbal("crash 1 (20\"), vel 0.5", Cs, 0x8000, {});
   reportCymbal("crash 1 (20\"), vel 0.15", Cs, 0x2600, {});
   reportCymbal("crash 2 (14\"), vel 1.0", Ds, 0xFFFF, {});
   reportCymbal("crash, thin 1", Cs, 0xFFFF, { { DrumKitParamItemCrashThin, 1.0f } });
   reportCymbal("crash, thin 0 (heavy)", Cs, 0xFFFF, { { DrumKitParamItemCrashThin, 0.0f } });
   reportCymbal("crash, stroke 1 (tip/bow)", Cs, 0xB000, { { DrumKitParamItemCrashStroke, 1.0f } });
   // the ride is on the General MIDI map only (51 ride, 53 bell)
   reportCymbal("ride, bow, vel 1.0", 51, 0xFFFF, { { DrumKitParamItemKeyMap, 1.0f } });
   reportCymbal("ride, bell, vel 1.0", 53, 0xFFFF, { { DrumKitParamItemKeyMap, 1.0f } });
   reportCymbal("hat open, vel 1.0", Fs, 0xFFFF, {});
   reportCymbal("hat half, vel 1.0", Gs, 0xFFFF, {});
   reportCymbal("hat closed, vel 1.0", As, 0xFFFF, {});
   reportCymbal("hat closed, vel 0.3", As, 0x4C00, {});

   if (!outDir.empty()) {
      // Cymbal study: crash at rising velocity, the 16", a ride-like tip-on-bow pattern, a heavy
      // vs thin crash; then a hi-hat groove (closed eighths, an open hat closed by the pedal, a
      // half-open wash).
      {
         std::vector<Hit> seq;
         double t = 0.0;
         for (uint16_t v : { 0x2600, 0x8000, 0xFFFF }) { seq.push_back({ t, Cs, v }); t += 3.0; }
         seq.push_back({ t, Ds, 0xFFFF }); t += 3.0;
         writeWav(outDir + "/crash_study.wav", render(seq, t + 0.5, {}));

         std::vector<Hit> ride;
         for (int i = 0; i < 16; ++i) ride.push_back({ 0.25 * i, Cs, (uint16_t)((i % 4 == 0) ? 0xC000 : 0x7000) });
         writeWav(outDir + "/crash_tip_on_bow.wav", render(ride, 6.0, { { DrumKitParamItemCrashStroke, 1.0f } }));
         writeWav(outDir + "/crash_thin.wav",  render({ { 0.0, Cs, 0xFFFF } }, 4.0, { { DrumKitParamItemCrashThin, 1.0f } }));
         writeWav(outDir + "/crash_heavy.wav", render({ { 0.0, Cs, 0xFFFF } }, 4.0, { { DrumKitParamItemCrashThin, 0.0f } }));
      }
      {
         std::vector<Hit> hh;
         double t = 0.0;
         for (int bar = 0; bar < 2; ++bar) {
            for (int i = 0; i < 8; ++i) {
               const bool open = (bar == 1 && i == 3);
               hh.push_back({ t, open ? Fs : As, (uint16_t)(i % 2 == 0 ? 0xC000 : 0x7000) });
               t += 0.2;
            }
         }
         for (int i = 0; i < 8; ++i) { hh.push_back({ t, Gs, (uint16_t)(i % 2 == 0 ? 0xC000 : 0x8000) }); t += 0.2; }
         hh.push_back({ t, Fs, 0xE000 }); t += 0.6;
         hh.push_back({ t, As, 0x9000 });   // the pedal closing it
         writeWav(outDir + "/hihat_groove.wav", render(hh, t + 1.0, {}));
         // the same groove's half-open bar on its own, tight to loose (Sizzle 0, .6, 1)
         for (float sz : { 0.0f, 0.6f, 1.0f }) {
            std::vector<Hit> hb;
            for (int i = 0; i < 8; ++i) hb.push_back({ 0.3 * i, Gs, (uint16_t)(i % 2 == 0 ? 0xE000 : 0x9000) });
            char nm[64]; std::snprintf(nm, sizeof nm, "/hihat_half_sizzle%.1f.wav", sz);
            writeWav(outDir + nm, render(hb, 4.0, { { DrumKitParamItemHatSizzle, sz } }));
         }
      }
      {
         // ride: a swing pattern on the bow, then the bell
         std::vector<Hit> rd;
         double t = 0.0;
         for (int bar = 0; bar < 2; ++bar)
            for (double b : { 0.0, 0.6, 0.8, 1.2, 1.8, 2.0 }) rd.push_back({ t + b, 51, (uint16_t)(b == 0.0 || b == 1.2 ? 0xC000 : 0x8000) });
         t += 2.4 * 2;
         for (int i = 0; i < 4; ++i) rd.push_back({ t + 0.4 * i, 53, 0xC000 });
         writeWav(outDir + "/ride_study.wav", render(rd, t + 4.0, { { DrumKitParamItemKeyMap, 1.0f } }));
      }
   }

   if (!outDir.empty()) {
      // A short groove-free study: single strokes at rising velocity, a rimshot, ghost notes, a
      // roll, then the same backbeat with loose and tight wires and centre vs edge strokes.
      std::vector<Hit> seq;
      double t = 0.0;
      for (uint16_t v : { 0x2600, 0x5000, 0x8000, 0xB000, 0xFFFF }) { seq.push_back({ t, E, v }); t += 0.6; }
      seq.push_back({ t, F, 0xFFFF }); t += 0.8;
      for (int i = 0; i < 8; ++i) { seq.push_back({ t, E, (uint16_t)(i % 4 == 0 ? 0xC000 : 0x2000) }); t += 0.125; }
      t += 0.4;
      for (int i = 0; i < 24; ++i) { seq.push_back({ t, E, (uint16_t)(0x3000 + i * 0x0700) }); t += 0.045; }
      t += 0.8;
      writeWav(outDir + "/snare_study.wav", render(seq, t + 0.5, {}));

      // Kit balance: one stroke of each kit piece at two velocities, 3 s apart, in the order
      // kick, snare, rimshot, floor / mid / high tom, closed / half / open hat, crash 1, crash 2;
      // then (GM map) ride and ride bell. For loudness measurement (see test/kit_balance.py).
      {
         const uint8_t pieces[] = { 60, 64, 65, 67, 69, 71, 70, 68, 66, 61, 63 };
         for (uint16_t vel : { (uint16_t)0xC000, (uint16_t)0x6000 }) {
            std::vector<Hit> b;
            double tb = 0.1;
            for (uint8_t n : pieces) { b.push_back({ tb, n, vel }); tb += 3.0; }
            Stereo all = render(b, tb, {});
            std::vector<Hit> r = { { 0.1, 51, vel }, { 3.1, 53, vel } };
            const Stereo w = render(r, 6.1, { { DrumKitParamItemKeyMap, 1.0f } });
            all.L.insert(all.L.end(), w.L.begin(), w.L.end());
            all.R.insert(all.R.end(), w.R.begin(), w.R.end());
            writeWav(outDir + (vel == 0xC000 ? "/kit_balance_f.wav" : "/kit_balance_mp.wav"), all);
         }
      }

      // Hi-hat pedal (CC 4). Pedal moves are sent as a real pedal's stream, a CC every 10 ms.
      {
         auto pedalMove = [](std::vector<Hit>& h, double t0, double dur, double from, double to) {
            const int n = std::max(1, (int)(dur / 0.01));
            for (int i = 1; i <= n; ++i) {
               const double p = from + (to - from) * i / n;
               h.push_back({ t0 + dur * i / n, kPedalCC, (uint16_t)(p * 65535.0) });
            }
         };
         auto sorted = [](std::vector<Hit> h) {
            std::stable_sort(h.begin(), h.end(), [](const Hit& a, const Hit& b) { return a.at < b.at; });
            return h;
         };
         const uint8_t hat = 70;   // any hat key: with the pedal they are one pair
         // The hi-hat showcase, one take (pedal CC 4 throughout):
         //   A  stick dynamics on the closed hat: eighths from ghost to full
         //   B  the same stroke at every pedal position, a bar each: pressed hard, a light foot,
         //      just touching, the wash, half open, open
         //   C  the foot alone: quarter-note chicks; then foot on 2 and 4 under stick eighths
         //   D  "tsss-chick": an open stroke closed by the foot a beat later, four times
         //   E  a slow pedal sweep under sixteenths, closed -> open -> closed
         //   F  a rock groove: kick, snare, closed eighths, a pedal bark (open on the and-of-4,
         //      foot shut on 1) every bar, the last two bars riding a loose half-open
         //   G  the half-open wash at Sizzle 0, 0.5 and 1 (a looser clutch, a smaller gap)
         const double bpm = 104.0, q = 60.0 / bpm, e = q / 2.0;
         std::vector<Hit> h = { { 0.0, kPedalCC, 0xFFFF } };
         double tt = 0.2;
         auto at = [&](double p) { h.push_back({ tt, kPedalCC, (uint16_t)(p * 65535.0) }); };
         // A
         for (int i = 0; i < 16; ++i) h.push_back({ tt + i * e, hat, (uint16_t)(0x1800 + i * 0x0E80) });
         tt += 16 * e + q;
         // B
         for (double p : { 1.0, 0.9, 0.82, 0.79, 0.7, 0.0 }) {
            pedalMove(h, tt - 0.25, 0.2, 1.0, p);
            for (int i = 0; i < 4; ++i) h.push_back({ tt + i * q, hat, (uint16_t)(i == 0 ? 0xC000 : 0x9000) });
            tt += 4 * q;
            pedalMove(h, tt - 0.25, 0.04, p, 1.0);
            tt += 0.4;
         }
         // C
         at(1.0); tt += q;
         for (int i = 0; i < 8; ++i) { pedalMove(h, tt + i * q - 0.12, 0.08, 1.0, 0.25); pedalMove(h, tt + i * q - 0.025, 0.025, 0.25, 1.0); }
         tt += 8 * q;
         for (int i = 0; i < 16; ++i) {
            h.push_back({ tt + i * e, hat, (uint16_t)(i % 2 ? 0x6000 : 0x9000) });
            if (i % 4 == 2) { pedalMove(h, tt + i * e - 0.12, 0.08, 1.0, 0.25); pedalMove(h, tt + i * e - 0.025, 0.025, 0.25, 1.0); }
         }
         tt += 16 * e + q;
         // D
         for (int i = 0; i < 4; ++i) {
            pedalMove(h, tt - 0.06, 0.04, 1.0, 0.0);
            h.push_back({ tt, hat, 0xD000 });
            pedalMove(h, tt + q - 0.03, 0.03, 0.0, 1.0);
            tt += 2 * q;
         }
         tt += q;
         // E
         {
            const double sx = q / 4.0;
            for (int i = 0; i < 64; ++i) h.push_back({ tt + i * sx, hat, (uint16_t)(i % 4 == 0 ? 0xC000 : 0x7800) });
            pedalMove(h, tt, 32 * sx, 1.0, 0.0);
            pedalMove(h, tt + 32 * sx, 32 * sx, 0.0, 1.0);
            tt += 64 * sx + q;
         }
         // F
         for (int bar = 0; bar < 4; ++bar) {
            const double b0 = tt + bar * 8 * e;
            const bool loose = bar >= 2;
            for (int i = 0; i < 8; ++i) h.push_back({ b0 + i * e, hat, (uint16_t)(i % 2 ? 0x7000 : 0xB000) });
            h.push_back({ b0, 60, 0xC000 }); h.push_back({ b0 + 3 * e, 60, 0x9000 }); h.push_back({ b0 + 4 * e, 60, 0xC000 });
            h.push_back({ b0 + 2 * e, 64, 0xD000 }); h.push_back({ b0 + 6 * e, 64, 0xD000 });
            if (bar == 2) pedalMove(h, b0 - 0.1, 0.05, 1.0, 0.78);
            if (!loose) { pedalMove(h, b0 + 7 * e - 0.04, 0.03, 1.0, 0.1); pedalMove(h, b0 + 8 * e - 0.025, 0.025, 0.1, 1.0); }
         }
         tt += 32 * e;
         h.push_back({ tt, 61, 0xE000 }); h.push_back({ tt, 60, 0xE000 }); h.push_back({ tt, hat, 0xE000 });
         pedalMove(h, tt + 0.5, 0.03, 1.0, 1.0);
         tt += 3.0;
         Stereo show = render(sorted(h), tt, {});
         // G
         for (float sz : { 0.0f, 0.5f, 1.0f }) {
            std::vector<Hit> g = { { 0.0, kPedalCC, (uint16_t)(0.79 * 65535.0) } };
            for (int i = 0; i < 8; ++i) g.push_back({ 0.1 + i * e, hat, (uint16_t)(i % 2 ? 0x8000 : 0xC000) });
            const Stereo w = render(g, 0.1 + 8 * e + 1.2, { { DrumKitParamItemHatSizzle, sz } });
            show.L.insert(show.L.end(), w.L.begin(), w.L.end());
            show.R.insert(show.R.end(), w.R.begin(), w.R.end());
         }
         writeWav(outDir + "/hihat_showcase.wav", show);
      }

      // Rim strokes: the rim key at four velocities as a rimshot, cross-stick and rim click; then a
      // bossa-style cross-stick groove (kick, closed hat eighths, cross-stick on the clave pattern).
      {
         const char* names[3] = { "rimshot", "crossstick", "rimclick" };
         for (int k = 0; k < 3; ++k) {
            std::vector<Hit> rs;
            double tr = 0.0;
            for (uint16_t v : { 0x3000, 0x6000, 0xA000, 0xFFFF }) { rs.push_back({ tr, F, v }); tr += 0.5; }
            writeWav(outDir + "/rim_" + names[k] + ".wav", render(rs, tr + 0.5, { { DrumKitParamItemRimKey, (float)k } }));
         }
         std::vector<Hit> g;
         const double e = 60.0 / 120.0 / 2.0;   // eighths at 120 BPM
         const int clave[] = { 0, 3, 6, 10, 12 };
         for (int bar = 0; bar < 4; ++bar) {
            const double b0 = bar * 8 * e;
            for (int i = 0; i < 8; ++i) g.push_back({ b0 + i * e, 70, (uint16_t)(i % 2 ? 0x5000 : 0x8000) });
            g.push_back({ b0, 60, 0xA000 }); g.push_back({ b0 + 3 * e, 60, 0x6000 });
            g.push_back({ b0 + 4 * e, 60, 0xA000 }); g.push_back({ b0 + 7 * e, 60, 0x6000 });
            for (int c : clave) if ((c / 8) == (bar % 2)) g.push_back({ b0 + (c % 8) * e, F, 0xC000 });
         }
         writeWav(outDir + "/crossstick_groove.wav", render(g, 4 * 8 * e + 1.0, { { DrumKitParamItemRimKey, 1.0f } }));
      }

      // Rock beat: 8 bars at 100 BPM, every hi-hat position. Kick on 1 and 3 (plus the and-of-3
      // in even bars), snare on 2 and 4. Bars 1-4: closed eighths accented on the beat, an open
      // hat on the and-of-4 of bars 2 and 4 closed by the next bar's first hat. Bars 5-6: the
      // half-open wash. Bars 7-8: closed again, an open hat into the end. Crashes on bar 1, bar 5
      // and the final downbeat.
      {
         const double bpm = 100.0, e8 = 30.0 / bpm;   // one eighth note, s
         const uint8_t kick = 60, snare = 64, hatC = 70, hatH = 68, hatO = 66, crash = 61, crash2 = 63;
         const int bars = 8;
         std::vector<Hit> rock;
         for (int bar = 0; bar < bars; ++bar) {
            const double b0 = bar * 8 * e8;
            const bool half = (bar == 4 || bar == 5);
            for (int i = 0; i < 8; ++i) {
               const double t8 = b0 + i * e8;
               const bool openHere = (i == 7 && (bar == 1 || bar == 3 || bar == 7));
               if ((bar == 0 || bar == 4) && i == 0) continue;   // the crash takes the downbeat
               const uint8_t hat = openHere ? hatO : half ? hatH : hatC;
               rock.push_back({ t8, hat, (uint16_t)(openHere ? 0xD000 : (i % 2 ? 0x8000 : 0xD800)) });
            }
            rock.push_back({ b0, kick, 0xF000 });
            rock.push_back({ b0 + 4 * e8, kick, 0xE000 });
            if (bar % 2) rock.push_back({ b0 + 5 * e8, kick, 0xB000 });
            rock.push_back({ b0 + 2 * e8, snare, 0xF000 });
            rock.push_back({ b0 + 6 * e8, snare, 0xFFFF });
         }
         rock.push_back({ 0.0, crash, 0xF000 });
         rock.push_back({ 4 * 8 * e8, crash2, 0xF000 });
         rock.push_back({ bars * 8 * e8, kick, 0xFFFF });
         rock.push_back({ bars * 8 * e8, crash, 0xFFFF });
         // Limbs never land exactly together: hits due at the same time go kick, snare, then
         // hats and crash, and no two land closer than 7 ms.
         auto rank = [&](uint8_t n) { return n == kick ? 0 : n == snare ? 1 : 2; };
         std::stable_sort(rock.begin(), rock.end(), [&](const Hit& a, const Hit& b) {
            return a.at < b.at - 1e-9 || (std::fabs(a.at - b.at) <= 1e-9 && rank(a.note) < rank(b.note));
         });
         for (size_t i = 1; i < rock.size(); ++i)
            rock[i].at = std::max(rock[i].at, rock[i - 1].at + 0.007);
         writeWav(outDir + "/rock_beat.wav", render(rock, bars * 8 * e8 + 3.5, {}));
      }

      // Shell and hardware study: the snare with a maple then a brass shell (strokes, then a
      // rimshot), a tom run, and the kick with a felt then a hard beater.
      {
         std::vector<Hit> sn;
         for (int i = 0; i < 3; ++i) sn.push_back({ 0.1 + 0.7 * i, 64, (uint16_t)(0xFFFF - i * 0x3000) });
         sn.push_back({ 2.2, 65, 0xF000 });
         writeWav(outDir + "/snare_shell_wood.wav",  render(sn, 3.2, { { DrumKitParamItemSnareShell, 0.0f } }));
         writeWav(outDir + "/snare_shell_metal.wav", render(sn, 3.2, { { DrumKitParamItemSnareShell, 1.0f } }));
         std::vector<Hit> kk;
         for (int i = 0; i < 4; ++i) kk.push_back({ 0.1 + 0.5 * i, 60, (uint16_t)(i % 2 ? 0x9000 : 0xFFFF) });
         writeWav(outDir + "/kick_beater_felt.wav", render(kk, 2.6, { { DrumKitParamItemKickBeater, 0.0f } }));
         writeWav(outDir + "/kick_beater_hard.wav", render(kk, 2.6, { { DrumKitParamItemKickBeater, 1.0f } }));
         // Kick Mic: felt then hard face, heard from the room, halfway, and close at the beater
         {
            Stereo all;
            for (float face : { 0.0f, 1.0f })
               for (float mic : { 0.0f, 0.5f, 1.0f }) {
                  const Stereo w = render(kk, 2.6, { { DrumKitParamItemKickBeater, face }, { DrumKitParamItemKickMic, mic } });
                  all.L.insert(all.L.end(), w.L.begin(), w.L.end());
                  all.R.insert(all.R.end(), w.R.begin(), w.R.end());
               }
            writeWav(outDir + "/kick_mic.wav", all);
         }
      }

      // Heads and tuning study: a snare-and-toms phrase with clear single-ply, coated and coated
      // two-ply heads; then the kick tuned low (more bend) and high, with its front head low and high.
      {
         std::vector<Hit> ph;
         const uint8_t notes[6] = { 64, 64, 71, 69, 67, 60 };
         for (int i = 0; i < 6; ++i) ph.push_back({ 0.1 + 0.3 * i, notes[i], (uint16_t)0xF000 });
         const char* names[3] = { "clear", "coated", "twoply" };
         for (int h = 0; h < 3; ++h)
            writeWav(outDir + "/heads_" + names[h] + ".wav", render(ph, 3.5, { { DrumKitParamItemHeadType, 0.5f * h } }));
         std::vector<Hit> kk;
         for (int i = 0; i < 2; ++i) kk.push_back({ 0.1 + 0.8 * i, 60, (uint16_t)0xFFFF });
         writeWav(outDir + "/kick_tune_low.wav",  render(kk, 1.8, { { DrumKitParamItemKickTune, 0.0f } }));
         writeWav(outDir + "/kick_tune_high.wav", render(kk, 1.8, { { DrumKitParamItemKickTune, 1.0f } }));
         writeWav(outDir + "/kick_reso_low.wav",  render(kk, 1.8, { { DrumKitParamItemKickReso, 0.0f } }));
         writeWav(outDir + "/kick_reso_high.wav", render(kk, 1.8, { { DrumKitParamItemKickReso, 1.0f } }));
         writeWav(outDir + "/snare_reso_low.wav", render(ph, 1.0, { { DrumKitParamItemSnareReso, 0.0f } }));
         writeWav(outDir + "/snare_reso_high.wav", render(ph, 1.0, { { DrumKitParamItemSnareReso, 1.0f } }));
      }

      // Coupling study: the kick alone, then a tom fill into the kick, with the drums' coupling
      // (Sympathy) off and on. The difference is what the resting snare (wires) and toms add.
      {
         std::vector<Hit> seq;
         for (int i = 0; i < 4; ++i) seq.push_back({ 0.1 + 0.6 * i, 60, (uint16_t)(i == 3 ? 0xFFFF : 0xC000) });
         const double f0 = 2.8;
         const uint8_t fill[8] = { 71, 71, 69, 69, 67, 67, 67, 60 };
         for (int i = 0; i < 8; ++i) seq.push_back({ f0 + 0.15 * i, fill[i], (uint16_t)0xE000 });
         const Stereo off = render(seq, 6.0, { { DrumKitParamItemSympathy, 0.0f } });
         const Stereo on  = render(seq, 6.0, { { DrumKitParamItemSympathy, 0.5f } });
         Stereo diff = on;
         double eOn = 0.0, eD = 0.0, pk = 0.0;
         for (size_t i = 0; i < on.L.size(); ++i) {
            diff.L[i] -= off.L[i]; diff.R[i] -= off.R[i];
            eOn += (double)on.L[i] * on.L[i]; eD += (double)diff.L[i] * diff.L[i];
            pk = std::max(pk, (double)std::fabs(diff.L[i]));
         }
         std::printf("coupling: sympathetic part %.1f dB below the kit, peak %.4f\n",
                     10.0 * std::log10(eOn / std::max(1e-30, eD)), pk);
         writeWav(outDir + "/coupling_off.wav", off);
         writeWav(outDir + "/coupling_on.wav", on);
         writeWav(outDir + "/coupling_only.wav", diff);
      }

      // Kick study: C then D (kick 2), each at full, medium and soft velocity, then a four-on-the-floor bar.
      std::vector<Hit> kseq;
      double kt = 0.0;
      for (uint8_t note : { (uint8_t)60, (uint8_t)62 })
         for (uint16_t v : { (uint16_t)0xFFFF, (uint16_t)0x9000, (uint16_t)0x4000 }) { kseq.push_back({ kt, note, v }); kt += 0.8; }
      for (int i = 0; i < 8; ++i) { kseq.push_back({ kt, 60, (uint16_t)(i % 2 ? 0xC000 : 0xFFFF) }); kt += 0.45; }
      writeWav(outDir + "/kick_study.wav", render(kseq, kt + 1.0, {}));

      auto backbeat = [&](const Params& p, const std::string& file) {
         std::vector<Hit> b;
         for (int i = 0; i < 4; ++i) b.push_back({ 0.5 * i, E, 0xD000 });
         writeWav(outDir + "/" + file, render(b, 2.5, p));
      };
      backbeat({ { DrumKitParamItemSnareTension, 0.0f } }, "snare_loose.wav");
      backbeat({ { DrumKitParamItemSnareTension, 1.0f } }, "snare_tight.wav");
      backbeat({ { DrumKitParamItemSnarePosition, 0.0f } }, "snare_centre.wav");
      backbeat({ { DrumKitParamItemSnarePosition, 1.0f } }, "snare_edge.wav");
      // Toms: each one hard, then a fill down the kit, then the floor tom soft and hard.
      {
         std::vector<Hit> seq;
         double t = 0.0;
         for (uint8_t n : { B, A, G }) { seq.push_back({ t, n, 0xE000 }); t += 1.2; }
         for (int i = 0; i < 12; ++i) {
            seq.push_back({ t, (uint8_t)(i < 4 ? B : i < 8 ? A : G), (uint16_t)(0x9000 + i * 0x0900) });
            t += 0.11;
         }
         t += 1.5;
         seq.push_back({ t, G, 0x4000 }); t += 1.5;
         seq.push_back({ t, G, 0xFFFF }); t += 2.5;
         writeWav(outDir + "/toms_study.wav", render(seq, t, {}));
      }
      // Percussion: each key of the octave, then a tumbao on the congas with bongo and cowbell.
      {
         std::vector<Hit> seq;
         double t = 0.0;
         for (uint8_t n = 48; n < 60; ++n) { seq.push_back({ t, n, 0xE000 }); t += 0.9; }
         t += 0.5;
         const double e = 0.15;   // eighth notes at 100 bpm
         for (int bar = 0; bar < 4; ++bar) {
            static const struct { int step; uint8_t note; uint16_t vel; } kTumbao[] = {
               { 0, 52, 0x9000 }, { 2, 52, 0x7000 }, { 3, 50, 0xE000 }, { 4, 52, 0x9000 },
               { 6, 50, 0xD000 }, { 7, 48, 0xE000 },
            };
            for (const auto& h : kTumbao) seq.push_back({ t + h.step * e, h.note, h.vel });
            for (int i = 0; i < 8; i += 2) seq.push_back({ t + i * e, 49, (uint16_t)(i == 0 ? 0xE000 : 0xA000) });
            for (int i = 1; i < 8; i += 2) seq.push_back({ t + i * e, 55, 0x9000 });
            t += 8 * e;
         }
         std::sort(seq.begin(), seq.end(), [](const Hit& a, const Hit& b) { return a.at < b.at; });
         writeWav(outDir + "/perc_study.wav", render(seq, t + 2.0, {}));
      }
      std::printf("wrote snare_*.wav, toms_study.wav, perc_study.wav, crash/hihat files to %s\n", outDir.c_str());
   }
   return 0;
}
