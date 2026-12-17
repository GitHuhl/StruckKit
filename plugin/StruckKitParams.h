// StruckKitParams.h — the plugin's parameter table, shared by the DSP and UI. One master Level plus
// each drum family's "finalized" controls, carried over from PMU's DrumKit module. Every param
// routes to the matching DrumKit module item (see the DSP's vmAddress); all but Level are 0..1
// knobs that DrumKitModule.cpp maps onto real ranges. Defaults mirror drumKitConstants in
// pm_param_data.cpp.

#ifndef STRUCKKIT_PARAMS_H
#define STRUCKKIT_PARAMS_H

namespace struckkit {

enum ParamIndex {
   // --- Master ---
   kParamLevel = 0,      // master output gain
   kParamKeyMap,         // 0 = StruckKit (repeats every two octaves), 1 = General MIDI
   // --- Crash ---
   kParamCrashSize,      // C# crash diameter
   kParamCrashSize2,     // D# crash diameter
   kParamCrashThin,      // thickness: heavy <-> thin (thin blooms into a wash sooner)
   kParamCrashDecay,     // short <-> long ring
   kParamCrashStroke,    // shoulder on the edge (crash) <-> tip on the bow (ride ping)
   // --- Snare (stroke, rimshot) ---
   kParamSnareTune,      // batter-head tension (pitch)
   kParamSnareRing,      // head damping: muffled <-> open ring
   kParamSnarePosition,  // strike radius: centre <-> edge
   kParamSnareTension,   // snare-wire tension: loose long buzz <-> tight crisp burst
   kParamSnareWires,     // wire level
   // --- Toms (floor, mid, high) ---
   kParamTomTune,        // batter-head tension: all three move together
   kParamTomRing,        // head damping: muffled <-> open ring
   kParamTomPosition,    // strike radius: centre <-> edge
   kParamTomReso,        // resonant-head tuning relative to the batter
   // --- Hi-hats (open, half, closed) ---
   kParamHatSize,        // diameter
   kParamHatThin,        // thickness: heavy <-> thin
   kParamHatSizzle,      // half-open chatter
   // --- Hand drums (congas, bongos, timbales) ---
   kParamCongaTune,      // head tension, all three congas
   kParamBongoTune,      // head tension, both bongos
   kParamTimbaleTune,    // head tension, both timbales
   kParamHandRing,       // head damping: muffled <-> open ring
   // --- Percussion (cowbell, agogo, claves, wood blocks, triangle) ---
   kParamPercTune,       // size, all together (+-5 semitones)
   kParamPercDecay,      // short <-> long ring
   // --- Master (appended: the CLAP param id is the index) ---
   kParamVoices,         // polyphony: index into kVoiceCounts (10 / 16 / 20 / 32)
   kParamSympathy,       // coupling between the drums: none, 0.5 as a real kit rings (snare buzz, tom ring), 1 twice that
   kParamSnareShell,     // snare shell: wood (maple) <-> metal (brass)
   kParamKickBeater,     // kick beater face: felt <-> hard plastic / wood
   kParamKickTune,       // kick batter tension, +-4 semitones
   kParamKickReso,       // kick front head against the batter
   kParamSnareReso,      // snare-side head against the batter
   kParamHeadType,       // batter heads: clear single-ply <-> coated <-> coated two-ply
   kParamRimKey,         // what the snare's rim key plays: rimshot / cross-stick / rim click
   kParamKickMic,        // where the kick is heard from: room distance <-> close at the beater
   kParamCount
};

struct ParamSpec {
   const char* name;
   const char* symbol;
   const char* unit;
   float       min;
   float       max;
   float       def;
   bool        logarithmic;
   bool        integer;
};

static constexpr ParamSpec kParams[kParamCount] = {
   // Master
   {"Level",          "level",         "", 0.0f, 2.0f, 1.0f,   false, false},
   {"Key Map",        "keyMap",        "", 0.0f, 1.0f, 0.0f,   false, true },
   // Crash
   {"Crash 1 Size",   "crashSize",     "", 0.0f, 1.0f, 0.778f, false, false},
   {"Crash 2 Size",   "crashSize2",    "", 0.0f, 1.0f, 0.111f, false, false},
   {"Crash Thin",     "crashThin",     "", 0.0f, 1.0f, 0.50f,  false, false},
   {"Crash Decay",    "crashDecay",    "", 0.0f, 1.0f, 0.50f,  false, false},
   {"Crash Stroke",   "crashStroke",   "", 0.0f, 1.0f, 0.20f,  false, false},
   // Snare
   {"Snare Tune",     "snareTune",     "", 0.0f, 1.0f, 0.45f,  false, false},
   {"Snare Ring",     "snareRing",     "", 0.0f, 1.0f, 0.55f,  false, false},
   {"Snare Position", "snarePosition", "", 0.0f, 1.0f, 0.35f,  false, false},
   {"Snare Tension",  "snareTension",  "", 0.0f, 1.0f, 0.50f,  false, false},
   {"Snare Wires",    "snareWires",    "", 0.0f, 1.0f, 0.60f,  false, false},
   // Toms
   {"Tom Tune",       "tomTune",       "", 0.0f, 1.0f, 0.50f,  false, false},
   {"Tom Ring",       "tomRing",       "", 0.0f, 1.0f, 0.65f,  false, false},
   {"Tom Position",   "tomPosition",   "", 0.0f, 1.0f, 0.35f,  false, false},
   {"Tom Reso",       "tomReso",       "", 0.0f, 1.0f, 0.50f,  false, false},
   // Hi-hats
   {"Hat Size",       "hatSize",       "", 0.0f, 1.0f, 0.67f,  false, false},
   {"Hat Thin",       "hatThin",       "", 0.0f, 1.0f, 0.45f,  false, false},
   {"Hat Sizzle",     "hatSizzle",     "", 0.0f, 1.0f, 0.60f,  false, false},
   // Hand drums
   {"Conga Tune",     "congaTune",     "", 0.0f, 1.0f, 0.50f,  false, false},
   {"Bongo Tune",     "bongoTune",     "", 0.0f, 1.0f, 0.50f,  false, false},
   {"Timbale Tune",   "timbaleTune",   "", 0.0f, 1.0f, 0.50f,  false, false},
   {"Hand Ring",      "handRing",      "", 0.0f, 1.0f, 0.50f,  false, false},
   // Percussion
   {"Perc Tune",      "percTune",      "", 0.0f, 1.0f, 0.50f,  false, false},
   {"Perc Decay",     "percDecay",     "", 0.0f, 1.0f, 0.50f,  false, false},
   // Master (appended)
   {"Voices",         "voices",        "", 0.0f, 3.0f, 1.0f,   false, true },
   {"Sympathy",       "sympathy",      "", 0.0f, 1.0f, 0.6f,   false, false},
   {"Snare Shell",    "snareShell",    "", 0.0f, 1.0f, 0.3f,   false, false},
   {"Kick Beater",    "kickBeater",    "", 0.0f, 1.0f, 0.25f,   false, false},
   {"Kick Tune",      "kickTune",      "", 0.0f, 1.0f, 0.5f,   false, false},
   {"Kick Reso",      "kickReso",      "", 0.0f, 1.0f, 0.5f,   false, false},
   {"Snare Reso",     "snareReso",     "", 0.0f, 1.0f, 0.42f,   false, false},
   {"Head Type",      "headType",      "", 0.0f, 1.0f, 0.35f,   false, false},
   {"Rim Key",        "rimKey",        "", 0.0f, 2.0f, 0.0f,    false, true },
   {"Kick Mic",       "kickMic",       "", 0.0f, 1.0f, 0.5f,    false, false},
};

// Polyphony choices for kParamVoices; the oldest voice is stolen beyond the count. 16 (the default)
// is enough for rolls under ringing crashes. The engine allocates all MAX_VOICES (32) voices when the
// VoiceManager is built, so changing this never allocates.
static constexpr float       kVoiceCounts[]      = { 10.0f, 16.0f, 20.0f, 32.0f };
static constexpr const char* kVoiceChoiceNames[] = { "10", "16", "20", "32" };
static constexpr int         kVoiceChoiceCount   = 4;

inline float voiceCountFor(float choice)
{
   int i = static_cast<int>(choice + 0.5f);
   if (i < 0) i = 0;
   if (i >= kVoiceChoiceCount) i = kVoiceChoiceCount - 1;
   return kVoiceCounts[i];
}

} // namespace struckkit

#endif // STRUCKKIT_PARAMS_H
