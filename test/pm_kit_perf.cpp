// pm_kit_perf — what the drum kit costs, for planning how many instruments can run beside it.
// Not a CTest (it asserts nothing): it renders through the VoiceManager, as a host would, and
// times every process() call.
//
// Usage:  pm-kit-perf [runs]          (default 3; each figure is the best of the runs)
//
//   per piece   every kit piece hit once a second at full velocity, each ringing out until the
//               next. "mean" is the average load (time spent / audio time, % of one core); "worst
//               block" is the slowest single 512-sample block against its real-time budget
//               (10.7 ms at 48 kHz), which is what decides dropouts; "note-on" is the slowest
//               block that started a stroke (a rebuild after a setting change shows up there).
//   grooves     whole patterns: a rock beat (closed / half-open / open hats, crash), a ride
//               pattern, and a "worst moment" (every cymbal struck at once): mean, worst block,
//               and the most voices sounding at once.
//   cymbal builds  how many shell-cymbal table sets were built for that row (cache misses: each is
//               a ~1-2 ms rebuild inside an audio block). Settings already seen cost none.

#include "VoiceManager.hpp"
#include "ShellCymbal.hpp"
#include "pm_addresses.h"
#include "pm_midi.h"
#include "pm_params.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

static constexpr double   kSR = 48000.0;
static constexpr uint32_t kN  = 512;

struct Hit { double at; uint8_t note; uint16_t vel; };
using Params = std::vector<std::pair<DrumKitParamItem, float>>;

struct Load {
   double meanPct = 0.0;        // % of one core over the whole render
   double worstBlockPct = 0.0;  // slowest block, % of its real-time budget
   double noteOnPct = 0.0;      // slowest block that began with a stroke, % of budget
   uint32_t maxVoices = 0;
};

static void setVM(VoiceManager& vm, MIDIParamItem item, float v) {
   vm.setVoiceManagerParameter(MODULE_PARAM_ADDRESS(ModuleParamKindMIDI, ModuleInstance1, item), v);
}

// Render in whole 512-sample blocks (strokes land on block starts, as a host would deliver them
// at block granularity) and time each block.
static Load renderTimed(const std::vector<Hit>& hitsIn, double seconds, const Params& params) {
   std::vector<Hit> hits = hitsIn;
   std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.at < b.at; });
   VoiceManager vm(kSR, kN);
   setVM(vm, MIDIParamItemVoiceCount, 16);
   setVM(vm, MIDIParamItemChannelFilterValue, 0);
   setVM(vm, MIDIParamItemGroupFilterValue, 0);
   setVM(vm, MIDIParamItemVoiceStealAlgorithm, VoiceStealAlgorithmQuietest);
   setVM(vm, MIDIParamItemFreeRun, 0);
   setVM(vm, MIDIParamItemLegato, 0);
   for (const auto& p : params)
      vm.setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindDrumKit, ModuleInstance1, p.first), p.second);

   std::vector<float> L(kN), R(kN);
   const size_t blocks = (size_t)(seconds * kSR) / kN;
   const double budget = (double)kN / kSR;
   Load ld;
   double total = 0.0;
   size_t next = 0;
   for (size_t b = 0; b < blocks; ++b) {
      const double tBlockEnd = (double)(b + 1) * kN / kSR;
      bool stroke = false;
      const auto t0 = std::chrono::steady_clock::now();
      while (next < hits.size() && hits[next].at < tBlockEnd) {
         vm.handleMIDIMessage(pm::makeNoteOn(hits[next].note, hits[next].vel));
         vm.handleMIDIMessage(pm::makeNoteOff(hits[next].note));
         ++next;
         stroke = true;
      }
      vm.process(kN, L.data(), R.data());
      const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      total += sec;
      ld.worstBlockPct = std::max(ld.worstBlockPct, 100.0 * sec / budget);
      if (stroke) ld.noteOnPct = std::max(ld.noteOnPct, 100.0 * sec / budget);
      ld.maxVoices = std::max(ld.maxVoices, vm.activeCount());
   }
   ld.meanPct = 100.0 * total / ((double)blocks * budget);
   return ld;
}

// Best of `runs`, figure by figure (scheduler noise only ever adds time).
static Load best(int runs, const std::vector<Hit>& hits, double seconds, const Params& params) {
   Load b; b.meanPct = b.worstBlockPct = b.noteOnPct = 1e9;
   for (int r = 0; r < runs; ++r) {
      const Load l = renderTimed(hits, seconds, params);
      b.meanPct = std::min(b.meanPct, l.meanPct);
      b.worstBlockPct = std::min(b.worstBlockPct, l.worstBlockPct);
      b.noteOnPct = std::min(b.noteOnPct, l.noteOnPct);
      b.maxVoices = std::max(b.maxVoices, l.maxVoices);
   }
   return b;
}

static long gBuildsBefore = 0;
static void row(const char* name, const Load& l) {
   const long builds = ShellCymbal::buildCount() - gBuildsBefore;
   gBuildsBefore = ShellCymbal::buildCount();
   std::printf("  %-26s %7.2f%%   %7.1f%%   %7.1f%%   %3u     %ld\n", name, l.meanPct, l.worstBlockPct, l.noteOnPct, l.maxVoices, builds);
}

int main(int argc, char** argv) {
   const int runs = argc > 1 ? std::max(1, std::atoi(argv[1])) : 3;
   const Params gm = { { DrumKitParamItemKeyMap, 1.0f } };   // the ride is on the GM map only

   std::printf("Drum kit cost, 48 kHz, 512-sample blocks, best of %d runs.\n", runs);
   std::printf("  mean: %% of one core. worst block / note-on: %% of the block's real-time budget (10.7 ms).\n\n");
   std::printf("  %-26s %8s   %8s   %8s   %s   %s\n", "piece (1 hit/s, full vel)", "mean", "worst blk", "note-on", "voices", "cymbal builds");

   struct Piece { const char* name; uint8_t note; bool gmMap; };
   // StruckKit map (C3 = 60): C kick, C# crash 1, D kick 2, D# crash 2, E snare, F rimshot,
   // F# open hat, G floor tom, G# half-open hat, A mid tom, A# closed hat, B high tom.
   const Piece pieces[] = {
      { "kick",          60, false }, { "kick 2",        62, false },
      { "snare",         64, false }, { "rimshot",       65, false },
      { "floor tom",     67, false }, { "mid tom",       69, false }, { "high tom", 71, false },
      { "hat closed",    70, false }, { "hat half-open", 68, false }, { "hat open", 66, false },
      { "crash 1 (20\")", 61, false }, { "crash 2 (14\")", 63, false },
      { "ride (bow)",    51, true  }, { "ride (bell)",   53, true  },
   };
   const int n = 10;
   for (const Piece& p : pieces) {
      std::vector<Hit> h;
      for (int i = 0; i < n; ++i) h.push_back({ (double)i, p.note, 0xFFFF });
      row(p.name, best(runs, h, (double)n, p.gmMap ? gm : Params{}));
   }

   std::printf("\n  %-26s %8s   %8s   %8s   %s   %s\n", "groove", "mean", "worst blk", "note-on", "voices", "cymbal builds");
   const double e8 = 60.0 / 100.0 / 2.0;   // eighths at 100 BPM
   {
      // rock: 4 bars; closed eighths, a half-open bar, an open hat closed by the pedal, crash on 1
      std::vector<Hit> g;
      for (int bar = 0; bar < 4; ++bar) {
         const double b0 = bar * 8 * e8;
         for (int i = 0; i < 8; ++i) {
            const uint8_t hat = (bar == 2) ? 68 : (bar == 3 && i == 7) ? 66 : 70;
            g.push_back({ b0 + i * e8 + 0.004, hat, (uint16_t)(i % 2 ? 0x8000 : 0xD800) });
         }
         g.push_back({ b0, 60, 0xF000 });
         g.push_back({ b0 + 4 * e8, 60, 0xE000 });
         g.push_back({ b0 + 2 * e8 + 0.002, 64, 0xF000 });
         g.push_back({ b0 + 6 * e8 + 0.002, 64, 0xFFFF });
      }
      g.push_back({ 0.008, 61, 0xF000 });
      row("rock beat (100 BPM)", best(runs, g, 32 * e8 + 2.0, {}));
   }
   {
      // ride: swing on the bow over kick and snare, two bars, then the bell
      std::vector<Hit> g;
      for (int bar = 0; bar < 4; ++bar) {
         const double b0 = bar * 2.4;
         for (double b : { 0.0, 0.6, 0.8, 1.2, 1.8, 2.0 })
            g.push_back({ b0 + b + 0.004, (uint8_t)(bar == 3 ? 53 : 51), (uint16_t)(b == 0.0 || b == 1.2 ? 0xC000 : 0x8000) });
         g.push_back({ b0, 36, 0xE000 });
         g.push_back({ b0 + 0.6, 38, 0xE000 });
         g.push_back({ b0 + 1.8, 38, 0xE000 });
      }
      row("ride pattern (GM)", best(runs, g, 4 * 2.4 + 2.0, gm));
   }
   {
      // worst moment: crash 1 and 2, ride and a half-open hat at once (GM: 49, 57, 51, and the
      // half-open hat on the StruckKit map is not on GM, so this uses an open hat, 46)
      std::vector<Hit> g = { { 0.0, 49, 0xFFFF }, { 0.0, 57, 0xFFFF }, { 0.0, 51, 0xFFFF }, { 0.0, 46, 0xFFFF } };
      row("every cymbal at once (GM)", best(runs, g, 4.0, gm));
   }
   {
      std::vector<Hit> g = { { 0.0, 61, 0xFFFF }, { 0.0, 63, 0xFFFF }, { 0.0, 68, 0xFFFF } };
      row("crashes + half-open at once", best(runs, g, 4.0, {}));
   }
   return 0;
}
