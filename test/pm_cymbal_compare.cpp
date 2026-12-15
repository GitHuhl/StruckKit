// pm_cymbal_compare — an 18" crash through Cymbal (statistical cascade, sampled modes) and through
// ShellCymbal (every mode, physical shell nonlinearity), side by side. Not a CTest: it renders,
// measures and reports.
//
// Usage:  pm-cymbal-compare [out-dir] [maxModes] [maxFreqHz]
//         pm-cymbal-compare out-dir hats [halfGapMm] [closedPressN] [tiltMm]
//
// For each model: modes used, real-time CPU cost of one ringing cymbal, and per time window the
// level, spectral centroid and share above 6 kHz of a full-velocity crash. Each file plays the
// crash at velocity 1, 0.5 and 0.15, 3 s apart, scaled so the hardest hit peaks at 0.7 (the scale
// is printed; levels between the three hits are the model's own).

#include "Cymbal.hpp"
#include "ShellCymbal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static constexpr double kSR = 48000.0;
static constexpr int    kBlock = 256;

struct Stereo { std::vector<float> L, R; };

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

static void stats(const Stereo& s, double t0, double len, double& db, double& cen, double& hi) {
   const size_t i0 = (size_t)(t0 * kSR), n = (size_t)(len * kSR);
   size_t N = 1; while (N < n) N <<= 1;
   std::vector<std::complex<double>> a(N, 0.0);
   double ms = 0.0;
   for (size_t i = 0; i < n && i0 + i < s.L.size(); ++i) {
      const double m = 0.5 * ((double)s.L[i0 + i] + (double)s.R[i0 + i]);
      ms += m * m;
      a[i] = m * (0.5 - 0.5 * std::cos(2.0 * M_PI * (double)i / (double)n));
   }
   fft(a);
   double tot = 0, c = 0, h = 0;
   for (size_t k = 1; k < N / 2; ++k) {
      const double f = (double)k * kSR / (double)N;
      if (f < 100.0 || f >= 18000.0) continue;
      const double p = std::norm(a[k]); tot += p; c += p * f; if (f > 6000.0) h += p;
   }
   db = 10.0 * std::log10(ms / (double)n + 1e-24);
   cen = tot > 0 ? c / tot : 0; hi = tot > 0 ? 100 * h / tot : 0;
}

static void writeWav(const std::string& path, const Stereo& s) {
   FILE* f = std::fopen(path.c_str(), "wb");
   if (!f) return;
   const uint32_t n = (uint32_t)s.L.size(), bytes = n * 2 * 2, sr = (uint32_t)kSR, br = sr * 4;
   const uint16_t fmt = 1, ch = 2, ba = 4, bits = 16;
   const uint32_t riff = 36 + bytes, fmtLen = 16;
   std::fwrite("RIFF", 1, 4, f); std::fwrite(&riff, 4, 1, f); std::fwrite("WAVEfmt ", 1, 8, f);
   std::fwrite(&fmtLen, 4, 1, f); std::fwrite(&fmt, 2, 1, f); std::fwrite(&ch, 2, 1, f);
   std::fwrite(&sr, 4, 1, f); std::fwrite(&br, 4, 1, f); std::fwrite(&ba, 2, 1, f); std::fwrite(&bits, 2, 1, f);
   std::fwrite("data", 1, 4, f); std::fwrite(&bytes, 4, 1, f);
   for (uint32_t i = 0; i < n; ++i)
      for (float v : { s.L[i], s.R[i] }) {
         const int16_t q = (int16_t)std::lround(std::max(-1.0f, std::min(1.0f, v)) * 32767.0f);
         std::fwrite(&q, 2, 1, f);
      }
   std::fclose(f);
}

// Render three hits (vel 1, .5, .15) 3 s apart; returns the audio and the CPU seconds spent.
template <class Model, class Strike>
static Stereo renderHits(Model& m, Strike strike, double& cpuSec) {
   const double gap = 3.0;
   const size_t total = (size_t)(3 * gap * kSR);
   Stereo out; out.L.assign(total, 0.0f); out.R.assign(total, 0.0f);
   const float vels[3] = { 1.0f, 0.5f, 0.15f };
   cpuSec = 0.0;
   for (size_t pos = 0; pos < total; pos += kBlock) {
      for (int h = 0; h < 3; ++h) if (pos == (size_t)(h * gap * kSR) / kBlock * kBlock) { m.reset(); strike(m, vels[h]); }
      const int n = (int)std::min<size_t>(kBlock, total - pos);
      const auto t0 = std::chrono::steady_clock::now();
      m.process(&out.L[pos], &out.R[pos], n);
      cpuSec += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
   }
   return out;
}

static void report(const char* name, Stereo s, double cpuSec, int modes, double topHz, const std::string& path) {
   double peak = 0.0;
   for (size_t i = 0; i < 3 * kSR; ++i) peak = std::max(peak, (double)std::max(std::fabs(s.L[i]), std::fabs(s.R[i])));
   const double scale = peak > 0 ? 0.7 / peak : 1.0;
   for (auto& v : s.L) v *= (float)scale;
   for (auto& v : s.R) v *= (float)scale;
   const double audioSec = (double)s.L.size() / kSR;
   std::printf("%s\n  %d resonators up to %.0f Hz; CPU %.2f%% of one core while ringing; output scale %.3g\n",
               name, modes, topHz, 100.0 * cpuSec / audioSec, scale);
   static const double win[][2] = { { 0, .01 }, { .01, .05 }, { .05, .15 }, { .15, .4 }, { .4, 1 }, { 1, 2.5 } };
   for (int h = 0; h < 3; ++h) {
      std::printf("  vel %-4s", h == 0 ? "1" : h == 1 ? ".5" : ".15");
      for (const auto& w : win) {
         double db, cen, hi;
         stats(s, 3.0 * h + w[0], w[1] - w[0], db, cen, hi);
         std::printf(" [%4.0f-%4.0fms %4.0fdB %5.0fHz %2.0f%%]", 1000 * w[0], 1000 * w[1], db, cen, hi);
      }
      std::printf("\n");
   }
   if (!path.empty()) writeWav(path, s);
}

// Hi-hats: closed, half-open and open, current model at the plugin's defaults (14", 1.09 mm,
// Sizzle 0.6) and the shell model with a rigid bottom cymbal.
static void hats(const std::string& dir, double halfGapMm, double closedPressN, double tiltMm) {
   const double contact = 0.00005;   // tip on bronze, hard
   struct State { const char* name; double curGap, curT60, shellGap; };
   const State states[3] = {
      { "closed", 0.0, 0.12, 0.0 },
      { "half",   0.05 + 1.2 * 0.4, 1.5, halfGapMm },
      { "open",   50.0, 4.0, 20.0 },
   };
   for (const State& st : states) {
      {
         Cymbal c; c.setSampleRate(kSR);
         Cymbal::Config cf; cf.hat = true; cf.diameterInch = 14.0; cf.thicknessMm = 1.088; cf.lossFactor = 0.0003;
         cf.strikeRadius = 0.7; cf.seed = 37; cf.hatGap = st.curGap; cf.maxT60 = st.curT60; cf.maxModes = 512;
         c.configure(cf);
         double cpu; Stereo s = renderHits(c, [&](Cymbal& m, float v) { m.strike(v, contact, 1.0); }, cpu);
         const std::string nm = std::string("CURRENT hat ") + st.name;
         report(nm.c_str(), s, cpu, c.modeCount(), 18000.0, dir.empty() ? "" : dir + "/hat_" + st.name + "_current.wav");
      }
      {
         ShellCymbal c; c.setSampleRate(kSR);
         ShellCymbal::Config cf; cf.hat = true; cf.diameterInch = 14.0; cf.thicknessMm = 1.088; cf.lossFactor = 0.0003;
         cf.maxT60 = 4.0; cf.domeRise = 0.08; cf.strikeRadius = 0.7; cf.seed = 37; cf.hatGapMm = st.shellGap; cf.hatTiltMm = tiltMm;
         if (std::string(st.name) == "closed") cf.hatPressN = closedPressN;
         cf.tipMass = 0.03; cf.maxStickSpeed = 7.0;
         c.configure(cf);
         double cpu; Stereo s = renderHits(c, [&](ShellCymbal& m, float v) { m.settle(); m.strike(v, contact); }, cpu);
         const std::string nm = std::string("SHELL   hat ") + st.name + " (gap " + std::to_string(st.shellGap) + " mm)";
         report(nm.c_str(), s, cpu, c.modeCount(), c.topFrequency(), dir.empty() ? "" : dir + "/hat_" + st.name + "_shell.wav");
         std::printf("  last hit: largest rim swing %.3f mm, in contact %.0f%% of samples, %ld separate collisions\n",
                     c.maxRimMm(), 100.0 * c.contactShare(), c.impacts());
         std::printf("  mean contact force %.2f N, mean friction %.3f N (summed over contact points)\n", c.meanNormalN(), c.meanFrictionN());
      }
   }
}

int main(int argc, char** argv) {
   if (argc > 2 && std::string(argv[2]) == "hats") {
      hats(argv[1], argc > 3 ? std::atof(argv[3]) : 0.3, argc > 4 ? std::atof(argv[4]) : 60.0,
           argc > 5 ? std::atof(argv[5]) : 0.3);
      return 0;
   }
   const std::string dir = argc > 1 ? argv[1] : "";
   const int    maxModes = argc > 2 ? std::atoi(argv[2]) : 8192;
   const double maxFreq  = argc > 3 ? std::atof(argv[3]) : 16000.0;
   const double contact  = 0.0001;   // s: the crashes' hard shoulder contact

   {
      Cymbal c; c.setSampleRate(kSR);
      Cymbal::Config cf; cf.diameterInch = 18; cf.thicknessMm = 0.85; cf.domeRise = 0.07;
      cf.lossFactor = 0.00023; cf.strikeRadius = 0.88; cf.seed = 11; cf.maxModes = 512;
      c.configure(cf);
      double cpu; Stereo s = renderHits(c, [&](Cymbal& m, float v) { m.strike(v, contact, 1.0); }, cpu);
      report("CURRENT  Cymbal (512 sampled modes, statistical cascade)", s, cpu, c.modeCount(), 18000.0,
             dir.empty() ? "" : dir + "/crash18_current.wav");
   }
   for (int nl = 1; nl >= 0; --nl) {
      ShellCymbal c; c.setSampleRate(kSR);
      ShellCymbal::Config cf; cf.maxModes = maxModes; cf.maxFreq = maxFreq; cf.nonlinear = nl;
      c.configure(cf);
      double cpu; Stereo s = renderHits(c, [&](ShellCymbal& m, float v) { m.strike(v, contact); }, cpu);
      report(nl ? "NEW      ShellCymbal (every mode, shell nonlinearity)"
                : "NEW, nonlinearity off (linear plate: what the stretch adds)",
             s, cpu, c.modeCount(), c.topFrequency(),
             dir.empty() ? "" : dir + (nl ? "/crash18_shell.wav" : "/crash18_shell_linear.wav"));
   }
}
