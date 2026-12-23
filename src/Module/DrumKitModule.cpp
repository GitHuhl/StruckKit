//
//  DrumKitModule.cpp — StruckKit's kit: PMU's DrumKit routing with physically modelled drums.
//
//  Note->drum routing (the StruckKit pitch-class map, or General MIDI) and the cross-voice hi-hat choke
//  handshake come from PMU's DrumKitModule. The drums themselves are physical models, voiced for
//  an authentic acoustic sound rather than to match PMU:
//
//      snare  two-headed membrane model with snare wires (MembraneModes.hpp, SnareWires.hpp)
//      toms   the same two-headed model without wires, with tension-modulation pitch bend
//      crash  cymbal plate model with the nonlinear cascade (Cymbal.hpp); ride in the GM map
//      hats   cymbal plate model with the two-cymbal contact
//      kick   PMU's additive kick — a swept sine; still to be modelled
//      hand   congas, bongos, timbales: single-headed open drums on the same membrane physics
//      perc   cowbell, agogo, claves, wood blocks, triangle: struck bars and bells on the modal bank
//

#include "DrumKitModule.hpp"
#include "ChokeGroupState.hpp"
#include "MembraneModes.hpp"
#include "StickContact.hpp"
#include "Radiation.hpp"
#include "Cymbal.hpp"
#include "ShellCymbal.hpp"
#include "ModalBank.hpp"
#include "SnareWires.hpp"
#include "HatAir.hpp"

#include <algorithm>
#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#define DRUMKIT_FTZ 1
#endif
#include <cmath>
#include <cstdio>
#include <cstdint>

// ---- Note -> drum mapping ----

// The drums. Order is not significant; DrumNone marks "voice not yet assigned" (and a key the
// current map leaves silent).
enum DrumVoiceType : int {
    DrumNone = 0,
    DrumKick, DrumKick2,
    DrumSnare, DrumSnare2,            // Snare2 is the rimshot
    DrumSnareCross, DrumSnareRimClick, // the rim key's other strokes (Rim Key)
    DrumTomLow, DrumTomMid, DrumTomHigh,
    DrumCrash1, DrumCrash2,
    DrumHatOpen, DrumHatHalf, DrumHatClosed,
    DrumRide, DrumRideBell,           // General MIDI map only
    DrumCongaLow, DrumCongaHigh, DrumCongaMute,
    DrumBongoLow, DrumBongoHigh,
    DrumTimbaleLow, DrumTimbaleHigh,
    DrumCowbell, DrumClaves, DrumWoodBlockHigh,
    DrumTriangleMute, DrumTriangleOpen,
    DrumAgogoHigh, DrumAgogoLow, DrumWoodBlockLow,   // General MIDI map only
};

enum DrumKeyMap : int { DrumKeyMapStruckKit = 0, DrumKeyMapGM = 1 };

// The three hi-hats choke each other, and so do the two triangles (a mute is the hand closing on
// a ringing triangle). != ChokeGroupState::NoChokeGroup.
static constexpr uint32_t kHatChokeGroup      = 1;
static constexpr uint32_t kTriangleChokeGroup = 2;

// StruckKit map: two octaves that repeat every 24 notes, anchored so C1 (36) and middle C (60) start
// the kit octave: 36-47, 60-71, ... are the kit, 48-59, 72-83, ... the percussion. In both, white
// keys are drums; in the kit the black keys are crashes (C#,D#) and hats (F#,G#,A#), in the
// percussion the small metal and wood instruments.
static inline DrumVoiceType drumForNotePercussion(int pitchClass) {
    switch (pitchClass) {
        case 0:  return DrumCongaLow;     // C   tumba, open tone
        case 1:  return DrumCowbell;      // C#
        case 2:  return DrumCongaHigh;    // D   conga, open tone
        case 3:  return DrumClaves;       // D#
        case 4:  return DrumCongaMute;    // E   conga, muted
        case 5:  return DrumBongoLow;     // F   hembra
        case 6:  return DrumWoodBlockHigh;// F#
        case 7:  return DrumBongoHigh;    // G   macho
        case 8:  return DrumTriangleMute; // G#
        case 9:  return DrumTimbaleLow;   // A
        case 10: return DrumTriangleOpen; // A#
        case 11: return DrumTimbaleHigh;  // B
    }
    return DrumNone;
}

static inline DrumVoiceType drumForNoteStruckKit(uint8_t noteNumber) {
    const int k = ((int)noteNumber + 12) % 24;
    if (k >= 12) return drumForNotePercussion(k - 12);
    switch (k) {
        case 0:  return DrumKick;        // C
        case 1:  return DrumCrash1;      // C#
        case 2:  return DrumKick2;       // D
        case 3:  return DrumCrash2;      // D#
        case 4:  return DrumSnare;       // E
        case 5:  return DrumSnare2;      // F
        case 6:  return DrumHatOpen;     // F#
        case 7:  return DrumTomLow;      // G
        case 8:  return DrumHatHalf;     // G#
        case 9:  return DrumTomMid;      // A
        case 10: return DrumHatClosed;   // A#
        case 11: return DrumTomHigh;     // B
    }
    return DrumNone;
}

// General MIDI percussion map (GM1 key numbers). Kit pieces StruckKit has map to themselves;
// GM's variants map to the nearest piece (a pedal hat is a closed hat, splash and china are the
// smaller and larger crash, side stick is the rimshot). Percussion it has no model for — clap,
// tambourine, maracas, cabasa, guiro, whistles, cuica, vibraslap — stays silent.
static inline DrumVoiceType drumForNoteGM(uint8_t noteNumber) {
    switch (noteNumber) {
        case 35: return DrumKick2;       // Acoustic Bass Drum
        case 36: return DrumKick;        // Bass Drum 1
        case 37: return DrumSnare2;      // Side Stick
        case 38: return DrumSnare;       // Acoustic Snare
        case 40: return DrumSnare;       // Electric Snare
        case 41: return DrumTomLow;      // Low Floor Tom
        case 42: return DrumHatClosed;   // Closed Hi-Hat
        case 43: return DrumTomLow;      // High Floor Tom
        case 44: return DrumHatClosed;   // Pedal Hi-Hat
        case 45: return DrumTomMid;      // Low Tom
        case 46: return DrumHatOpen;     // Open Hi-Hat
        case 47: return DrumTomMid;      // Low-Mid Tom
        case 48: return DrumTomHigh;     // Hi-Mid Tom
        case 49: return DrumCrash1;      // Crash Cymbal 1
        case 50: return DrumTomHigh;     // High Tom
        case 51: return DrumRide;        // Ride Cymbal 1
        case 52: return DrumCrash1;      // Chinese Cymbal
        case 53: return DrumRideBell;    // Ride Bell
        case 55: return DrumCrash2;      // Splash Cymbal
        case 57: return DrumCrash2;      // Crash Cymbal 2
        case 56: return DrumCowbell;     // Cowbell
        case 59: return DrumRide;        // Ride Cymbal 2
        case 60: return DrumBongoHigh;   // Hi Bongo
        case 61: return DrumBongoLow;    // Low Bongo
        case 62: return DrumCongaMute;   // Mute Hi Conga
        case 63: return DrumCongaHigh;   // Open Hi Conga
        case 64: return DrumCongaLow;    // Low Conga
        case 65: return DrumTimbaleHigh; // High Timbale
        case 66: return DrumTimbaleLow;  // Low Timbale
        case 67: return DrumAgogoHigh;   // High Agogo
        case 68: return DrumAgogoLow;    // Low Agogo
        case 75: return DrumClaves;      // Claves
        case 76: return DrumWoodBlockHigh; // Hi Wood Block
        case 77: return DrumWoodBlockLow;  // Low Wood Block
        case 80: return DrumTriangleMute;  // Mute Triangle
        case 81: return DrumTriangleOpen;  // Open Triangle
        default: return DrumNone;
    }
}

static inline DrumVoiceType drumForNote(uint8_t noteNumber, int keyMap) {
    return (keyMap == DrumKeyMapGM) ? drumForNoteGM(noteNumber) : drumForNoteStruckKit(noteNumber);
}

// Choke group a drum belongs to. Only the hats and the triangles choke; everything else rings.
static inline uint32_t chokeGroupForDrum(DrumVoiceType drum) {
    switch (drum) {
        case DrumHatOpen:
        case DrumHatHalf:
        case DrumHatClosed:
            return kHatChokeGroup;
        case DrumTriangleMute:
        case DrumTriangleOpen:
            return kTriangleChokeGroup;
        default:
            return ChokeGroupState::NoChokeGroup;
    }
}

// ---- Kick synthesis ----

static constexpr double kOutScale      = 0.8;     // leave a little headroom (the coupling and shells add a little)
// Per-hit variation (set by ear: a steady player, not a sloppy one): +-2% of the stroke's force and
// +-0.03 of the head's radius between strokes.
static constexpr float  kHitVelJitter  = 0.02f;
static constexpr float  kHitPosJitter  = 0.03f;

// Bipolar white noise in [-1, 1), for the beater click.
static inline float lcgBipolar(uint32_t& s) {
    s = s * 1664525u + 1013904223u;
    return (float)((int32_t)(s >> 8) - 8388608) / 8388608.0f;
}

// ---- Filters ----

// RBJ bandpass (constant 0 dB peak gain), normalised, b1 == 0. Processed with a
// transposed-direct-form-II tick using two state variables.
struct BiquadBP { double b0, b2, a1, a2; };

static inline BiquadBP makeBandpass(double fc, double Q, double sr) {
    const double w0    = 2.0 * M_PI * fc / sr;
    const double cw    = std::cos(w0);
    const double sw    = std::sin(w0);
    const double alpha = sw / (2.0 * Q);
    const double a0    = 1.0 + alpha;
    return { alpha / a0, -alpha / a0, (-2.0 * cw) / a0, (1.0 - alpha) / a0 };
}

static inline double biquadTick(const BiquadBP& bp, double x, double& z1, double& z2) {
    const double y = bp.b0 * x + z1;
    z1 = -bp.a1 * y + z2;      // b1 == 0
    z2 =  bp.b2 * x - bp.a2 * y;
    return y;
}

// ---- Knob mapping ----

// Map a 0..1 knob to a real range (linear or log).
static inline double mapLin(float v, double lo, double hi) { return lo + (double)v * (hi - lo); }
static inline double mapExp(float v, double lo, double hi) { return lo * std::pow(hi / lo, (double)v); }

// ---- State ----

struct DrumKitState {
    double sampleRate = 44100.0;

    // The drum this voice is currently sounding (set at note-on).
    DrumVoiceType drum = DrumNone;

    // Pending note-on, consumed at the top of the next process block.
    bool  pendingTrigger = false;
    float pendingVel     = 1.0f;   // 0..1
    uint8_t pendingNote  = 60;

    // Choke bookkeeping for THIS voice.
    uint32_t chokeGroup   = ChokeGroupState::NoChokeGroup;
    uint64_t ownedChokeGen = 0;    // generation this voice claimed at its strike
    bool     choked        = false; // superseded by a newer hit in the group
    bool     footChick     = false; // hats: started by the pedal closing, no stick
    double   pedal         = 0.0;   // hats: this voice's pedal position, following the CC (see renderCymbal)
    double   pedalMid      = 0.0;   // the first of the pedal's two lags (so its speed changes smoothly)

    // Active-voice synthesis state.
    bool     playing = false;
    uint64_t agePos  = 0;          // samples since the current strike
    float    velAmp  = 1.0f;       // velocity-scaled amplitude latched at strike
    uint32_t rng     = 0x1234567u; // noise generator
    float    chokeGain = 1.0f;     // hi-hat fast-release multiplier (1 → 0 on choke)
    float    physGain  = 1.0f;     // the body's model units -> pressure at 1 m (headPressureGain)
    double   physKey[8] = {};      // what physGain was computed for
    double   pairXB[2] = {};       // the (0,1) pair: the real stroke's N s per unit of the bank's burst, at each
    double   wireMeters = 0.0;     // snare: metres of snare-side head motion per unit of the wire bank's head signal
    // Per-hit variation: no stick lands twice on the same spot or with exactly the same force.
    // Latched at each strike: a small offset of the strike radius (heads), and of the velocity.
    float    posJitter = 0.0f;
    float    kickBeater = 0.0f;    // latched at the strike: felt (0) .. hard plastic / wood (1)

    // The drum's shell: its ring modes (see Shells), driven by the head pulling on the bearing edge.
    struct ShellRing {
        static constexpr int kModes = 12;
        int   n = 0;
        float a1[kModes] = {}, a2[kModes] = {}, b[kModes] = {}, w[kModes] = {};
        float x1[kModes] = {}, x0[kModes] = {};
        void  reset() { for (int k = 0; k < kModes; ++k) x1[k] = x0[k] = 0.0f; }
        float tick(float F) {
            float y = 0.0f;
            for (int k = 0; k < n; ++k) {
                const float xn = a1[k] * x1[k] + a2[k] * x0[k] + b[k] * F;
                x0[k] = x1[k]; x1[k] = xn;
                y += w[k] * xn;
            }
            return y;
        }
    } shellRing;
    ShellRing hoopRing;     // snare: the steel hoop's own ring modes (rim strokes)
    ShellRing stickModes;   // snare: the stick's own bending modes (rim strokes)

    // Noise bandpass filter states (stick tick / rim crack).
    double   nz1 = 0.0, nz2 = 0.0;
    double   nz3 = 0.0, nz4 = 0.0;

    // Toms: the head's dense upper modes, as band-split noise (see renderTom).
    static constexpr int kResidualBands = 8;
    double   residZ[kResidualBands][2] = {};


    // Modal body: this voice's resonator, the per-strike mode table it rings, and the strike
    // burst that excites it. The bank is NOT cleared on a re-strike of the same drum: a new hit
    // adds energy to a head that is still ringing, as a real one does.
    ModalBank     bank;
    ModalMode     bodyModes[ModalBank::kMaxModes] = {};
    ModalMaterial bodyMaterial { bodyModes, 0, "DrumBody" };
    DrumVoiceType bankDrum    = DrumNone;   // drum whose ring the bank currently holds
    int           strikePos   = -1;         // sample within the burst; -1 = idle
    int           strikeLen   = 1;
    float         strikeScale = 0.0f;
    // Kick: the beater's force on the head, simulated at the strike (see simulateBeater); when
    // beaterLen > 0 it replaces the Hann burst, and its spectrum shapes the residual.
    static constexpr int kBeaterMax = 4096;
    float         beaterF[kBeaterMax] = {};
    // what the patch under the face passes on to the rest of the head (same units as beaterF): the
    // patch's own inertia is its own source (beaterPatch), so the head's modes are credited with this
    float         beaterFc[kBeaterMax] = {};
    // Each m = 0 mode's energy (J) when the beater has left: the (0,1) pair, then (0,2), (0,3) ...
    // The stretching that throws the beater back is the head's own force, not a drive: what the
    // head keeps is what the simulation leaves in it, not the linear response to the contact force.
    static constexpr int kBeaterModesMax = 200;
    double        beaterModeE[kBeaterModesMax] = {};
    int           beaterModes = 0;
    int           beaterSimOf[64] = {};       // a table mode with m >= 1: its index in beaterModeE (or -1)
    double        beaterJ     = 0.0;          // N s
    int           beaterLen   = 0;
    double        beaterArea  = 0.0;          // sum of the burst (the drive, as the Hann's area)
    float         beaterAir[kBeaterMax] = {}; // the air squeezed from under the face, radiated (output units)
    float         beaterPatch[kBeaterMax] = {};   // the patch under the face, its own radiation (output units)
    double        beaterHfLo  = -1.0;         // residual bands the cached spectrum is for
    double        beaterH[16] = {};           // the pulse's spectrum per residual band, DC = 1

    // Snare only: a second bank ringing the same strike, observed at the resonant head instead of
    // the batter (just the air-coupled pair has motion there), whose displacement drives the
    // wires. The strike weights are cached per strike radius (they cost a Bessel series each).
    ModalBank     wireBank;
    ModalMode     wireModes[2] = {};
    ModalMaterial wireMaterial { wireModes, 2, "SnareHead" };
    SnareWires    wires;
    double        cachedRho = -1.0;
    double        strikeWeights[kMembraneIndexCount] = {};

    // Timbales: the metal shell's ring modes, on wireBank (unused by every drum but the snare).
    ModalMode     shellModes[8] = {};
    ModalMaterial shellMaterial { shellModes, 0, "TimbaleShell" };

    // Crashes and hi-hats: the plate model (see Cymbal.hpp). Rebuilt only when its configuration
    // changes; like the drum banks it keeps ringing through a re-strike of the same cymbal.
    Cymbal        cymbal;
    // Crashes and the open hat: the shallow-shell model (ShellCymbal.hpp). The ride and the
    // closed / half-open hats stay on Cymbal until the shell's hi-hat contact is ready.
    ShellCymbal   shell;
    HatAir        hatAir;   // the air between the hi-hat cymbals (pedal mode)
};

static inline void resetVoiceDSP(DrumKitState* st) {
    st->nz1 = st->nz2 = st->nz3 = st->nz4 = 0.0;
    for (auto& z : st->residZ) { z[0] = z[1] = 0.0; }
    st->chokeGain = 1.0f;
}

// ---- Modal bodies ----

static constexpr int    kModalSubBlock = 32;     // pitch-glide update granularity, samples
static constexpr double kLn1000        = 6.907755278982137;   // T60 = tau * ln(1000)
static constexpr float  kModalSpread   = 0.3f;   // modes fanned a little across the field
static constexpr float  kModalPanComp  = 1.41421356f;   // undo the -3 dB of equal-power centre pan
static constexpr float  kModalSilence  = 2.0e-5f;       // bank state below this = rung out

// Strike contact time. A hard hit is a near-impulse (flat spectrum); a soft one is a longer
// Hann bump that rolls the upper modes off — velocity changes timbre, not just level, which the
// additive bodies could not do. A snare stick's tip on a tight head is a briefer contact than on a
// tom's looser one (set by ear, ~0.25-1 ms vs ~0.3-1.2 ms); a rimshot drives the stick into head and rim at once, so it
// is always hard.
// A rimshot also lands harder: the stick is driven into head and rim together, with the full arm
// behind it (force set by ear).
static inline void contactRange(DrumVoiceType drum, double& hardSec, double& softSec, double& force) {
    force = 1.0;
    switch (drum) {
        // A felt beater is soft and heavy: it stays on the head for milliseconds, and the felt
        // stiffens as it is crushed, so a hard stroke is a markedly briefer (brighter) contact.
        case DrumKick: case DrumKick2:
                         hardSec = 0.0009;  softSec = 0.0030; break;
        case DrumSnare:  hardSec = 0.0005;  softSec = 0.0015; break;
        case DrumSnare2: hardSec = 0.00025; softSec = 0.00025; force = 2.3; break;
        // Wood on steel: the shaft across the hoop (cross-stick) and the tip on its edge (rim
        // click) are far briefer contacts than tip on head (set by ear).
        case DrumSnareCross:    hardSec = 0.00012; softSec = 0.00030; force = 1.0; break;
        case DrumSnareRimClick: hardSec = 0.00008; softSec = 0.00020; force = 0.8; break;
        // Hands are soft and heavy next to a stick: fingers on a conga stay in contact a few ms,
        // the bongo's quick finger snap less. Timbales, cowbell, agogo and blocks are stick on
        // something hard; claves are wood on wood, the triangle a steel beater on steel (set by ear).
        case DrumCongaLow: case DrumCongaHigh: case DrumCongaMute:
                         hardSec = 0.0006;  softSec = 0.0025; break;
        case DrumBongoLow: case DrumBongoHigh:
                         hardSec = 0.0004;  softSec = 0.0015; break;
        case DrumCowbell: case DrumAgogoHigh: case DrumAgogoLow:
        case DrumWoodBlockHigh: case DrumWoodBlockLow:
                         hardSec = 0.00015; softSec = 0.0006; break;
        case DrumClaves: hardSec = 0.00012; softSec = 0.0003; break;
        case DrumTriangleMute: case DrumTriangleOpen:
                         hardSec = 0.00005; softSec = 0.00015; break;
        default:         hardSec = 0.0003;  softSec = 0.0012; break;   // toms, timbales: stick on a head
    }
}

// Start the strike burst. Its area is velAmp (times the drum's force), so the bank's low modes are
// driven in proportion to velocity; contact length only shapes the highs.
static inline void startStrike(DrumKitState* st) {
    double hardSec, softSec, force;
    contactRange(st->drum, hardSec, softSec, force);
    const double contact = softSec + (hardSec - softSec) * (double)st->velAmp;
    st->strikeLen   = std::max(1, (int)std::lround(contact * st->sampleRate));
    const double area = (st->strikeLen <= 1) ? 1.0 : 0.5 * (double)st->strikeLen;
    st->strikeScale = (float)((double)st->velAmp * force / area);
    st->strikePos   = 0;
    st->beaterLen   = 0;   // the kick replaces the burst with its beater's (simulateBeater)
}

// Next n samples of the strike burst (zeros once it is spent).
static inline void renderStrike(DrumKitState* st, float* ex, int n) {
    for (int i = 0; i < n; ++i) {
        float v = 0.0f;
        if (st->strikePos >= 0 && st->beaterLen > 0) {
            v = st->beaterF[st->strikePos];
            if (++st->strikePos >= st->beaterLen) { st->strikePos = -1; }
        } else if (st->strikePos >= 0) {
            const int L = st->strikeLen;
            const float w = (L <= 1)
                ? 1.0f
                : 0.5f * (1.0f - std::cos(2.0f * (float)M_PI * ((float)st->strikePos + 0.5f) / (float)L));
            v = st->strikeScale * w;
            if (++st->strikePos >= L) { st->strikePos = -1; }
        }
        ex[i] = v;
    }
}

// ---- Drum heads ----

// Fill the body bank's mode table for a two-headed drum observed at the batter: the (0,1) mode
// replaced by the pair it forms with the resonant head through the enclosed air (MembraneModes.hpp,
// coupleHeads), then every other batter mode, each weighted by its shape at the strike radius.
// Ratios are relative to the batter's in-vacuo (0,1) frequency, so the bank's fundamental is that
// frequency and the pair lands wherever the coupling puts it.
//
// m = 0 modes move the head like a piston and radiate as monopoles, so they are louder in the
// sound (monopoleGain) and lose their energy to the air sooner (axisymDamp, a T60 factor). Each
// pair mode can carry an extra T60 factor (e.g. snare wires damping the resonant head). Returns the
// table's total squared amplitude, which ModalBank normalises away.
static inline void cacheStrikeWeights(DrumKitState* st, double rho) {
    if (rho == st->cachedRho) return;
    for (int k = 0; k < kMembraneIndexCount; ++k) {
        st->strikeWeights[k] = Membrane::strikeWeight(kMembraneIndex[k], rho);
    }
    st->cachedRho = rho;
}

// higherMonopoleGain: the boost for the (0,2), (0,3), ... modes. Their ring-shaped nodes cancel
// much of their volume flow, so on a big, low drum they radiate far less than the (0,1) pair; a
// negative value (the default) means the same boost as the pair.
static double fillHeadModes(DrumKitState* st, double rho, const Membrane::CoupledMode pair[2],
                            const double pairExtraDamp[2], double monopoleGain, double axisymDamp,
                            double higherMonopoleGain = -1.0) {
    const double higherGain = (higherMonopoleGain < 0.0) ? monopoleGain : higherMonopoleGain;
    cacheStrikeWeights(st, rho);
    const double j01 = kMembraneIndex[0].j;
    double energy = 0.0;
    int nb = 0;
    for (int i = 0; i < 2; ++i) {
        const double amp = st->strikeWeights[0] * pair[i].b * pair[i].b * monopoleGain;
        st->bodyModes[nb++] = { (float)pair[i].ratio, (float)amp, (float)(axisymDamp * pairExtraDamp[i]) };
        energy += amp * amp;
    }
    for (int k = 1; k < kMembraneIndexCount && nb < ModalBank::kMaxModes; ++k) {
        const MembraneModeIndex& m = kMembraneIndex[k];
        const double amp = st->strikeWeights[k] * ((m.m == 0) ? higherGain : 1.0);
        st->bodyModes[nb++] = { (float)(m.j / j01), (float)amp, (float)((m.m == 0) ? axisymDamp : 1.0) };
        energy += amp * amp;
    }
    st->bodyMaterial.count = nb;
    return energy;
}

// A single-headed drum open at the bottom (conga, bongo, timbale): no enclosed air, so no coupled
// pair; every mode is the batter's own. The (0,1) mode is the one that pumps air down the shell
// and out of the open end, so it loses its energy quickly (axisymDamp), which is why such a drum's
// pitch is heard in its (1,1) mode rather than its lowest.
static double fillSingleHeadModes(DrumKitState* st, double rho, double monopoleGain, double axisymDamp) {
    cacheStrikeWeights(st, rho);
    double energy = 0.0;
    int nb = 0;
    for (int k = 0; k < kMembraneIndexCount && nb < ModalBank::kMaxModes; ++k) {
        const MembraneModeIndex& m = kMembraneIndex[k];
        const double amp = st->strikeWeights[k] * ((m.m == 0) ? monopoleGain : 1.0);
        st->bodyModes[nb++] = { (float)(m.j / kMembraneIndex[0].j), (float)amp, (float)((m.m == 0) ? axisymDamp : 1.0) };
        energy += amp * amp;
    }
    st->bodyMaterial.count = nb;
    return energy;
}


// ---- Radiation: the heads' sound at 1 m ----
//
// The kit's output is sound pressure at one listening point, 1 m from each piece (kListenR), in
// pascals scaled by one kit-wide constant (kPaToOut). Nothing per piece is set by ear: how loud a
// drum is against a cymbal follows from the stick, the masses and how each surface radiates.
//
// A drum's body bank is ModalBank (unit-energy amplitudes, set by its own radiation and damping
// choices, which shape its timbre). Its level is set here from the physics, once per change of
// tuning or strike point (never per sample): for the stroke's impulse J at the strike radius,
// each table mode of the batter moves at  v = J phi(rho) / M  (M = sigma a^2 for shapes with
// integral phi^2 = 1 on the unit disc, plus the outside air the m = 0 modes carry, 8/3 rho a^3
// I0^2 / pi as a piston's), and radiates:
//
//   m = 0    a monopole: |p| = rho c k Q / (4 pi r), Q = a^2 I0 v (I0 = integral phi = 2 sqrt(pi) / j).
//            The (0,1) pair moves both heads (b, s): their sum is the monopole, their difference a
//            dipole across the shell's depth L, (k L)^2 / 3 as strong in power;
//   m >= 1   as much head moving out as in: radiation efficiency sigma_m ~ (ka/2)^(2m+2) at low ka,
//            -> 1 above, |p|^2 = (rho c a)^2 sigma v^2 / (4 pi r^2) (power over the sphere);
//
// and no mode radiates more than its surface can (sigma = 1, the same form). The bank is scaled so
// its total radiated energy (sum of |p|^2 T60 over the modes) equals the physics'. Spherical
// averages throughout: 1 m from a piece, round it, not on one axis.
//
// PROVENANCE: textbook radiation (Morse and Ingard; Fletcher and Rossing ch. 18). Estimates: the
// stick (kStickMass, kStickSpeed, its tip), the shells' depths, and sigma_m's corner. The stick's
// impulse is simulated against the head (StickContact), as the kick's beater is.
static constexpr double kRhoAir  = 1.2;      // kg/m^3
static constexpr double kCAir    = 343.0;    // m/s
static constexpr double kListenR = 1.0;      // m
// One kit-wide number: output 1.0 = this many pascals at 1 m (~137.5 dB SPL): the hardest strokes
// (a full rim click, the loudest kick tunings) peak at about -1 dBFS. Kick Mic at its top is a mic
// at 5 cm, not 1 m: a hard beater there can exceed it, as a real close mic's preamp would.
static constexpr double kPaFullScale = 150.0;
static constexpr double kPaToOut = 1.0 / kPaFullScale;
// A stick stroke on a drum head: effective tip mass with the hand behind it, tip speed at velocity 1
// (measured strokes: ~2-10 m/s) (estimates).
static constexpr double kStickMass        = 0.04;   // kg
static constexpr double kStickSpeed       = 9.0;    // m/s
static constexpr double kHeadFilmSigma    = 0.30;   // kg/m^2, a coated single-ply film (Head Type scales it)
// The tip on a head (StickContact): hickory into a film that wraps round it, softer than on bronze;
// the head's modes above kStickHeadTopHz barely take momentum (estimates).
static constexpr StickContact::Tip kStickHeadTip = { 5.0e8, 1.5, 0.2 };
static constexpr double kStickHeadTopHz = 3000.0;

struct HeadGeom { double radius, depth, sigma; };   // m, m, kg/m^2

// Pressure at 1 m per unit of the bank's drive, for the table fillHeadModes left in st->bodyModes
// (the (0,1) pair first, then kMembraneIndex[1..]). impulsePerArea: N s per unit of the burst the bank
// is driven with (1 for a stick, whose simulated force is the burst, in N s per sample). modelLevel: the gain the render already gives the bank
// (divided out: the result scales the voice's whole output). Cached on its inputs.
// The heads' banks are scaled by physGain after rendering: "rung out" is judged at the output, as
// before (kModalSilence there), so a loud head is not cut off sooner, nor a quiet one kept longer.
static inline float headSilence(const DrumKitState* st) {
    return st->physGain > 0.0f ? kModalSilence / st->physGain : kModalSilence;
}
// ShellCymbal's output is in pascals: the same output level as before as its silence.
static constexpr float kShellQuietPa = (float)(1.0e-6 * kPaFullScale);
static inline double hannContactGain(double f, double T);
static constexpr double kResidualTopHz = 12000.0;
static constexpr int    kResidualTopModes = 12;
static constexpr double kResidualRadiation = 0.35;
static constexpr double kResidualDampTilt  = 1.6;
static float headPressureGain(DrumKitState* st, const Membrane::CoupledMode pair[2], double f0, double t60,
                              double tilt, double bodyEnergy, const HeadGeom& g, double impulsePerArea,
                              double modelLevel, double stickSpeed = 0.0) {
    const double a = g.radius, rc = kRhoAir * kCAir, r = kListenR;
    const double ceil2 = rc * rc * a * a / (4.0 * M_PI * r * r);   // |p|^2 per v^2 at sigma = 1, one face
    const double nyq = 0.45 * st->sampleRate;
    const int nb = st->bodyMaterial.count;
    const double key[8] = { f0, t60, tilt, bodyEnergy, pair[0].b, pair[1].b, g.radius * g.sigma,
                            impulsePerArea + stickSpeed + 1e-3 * st->strikeLen + st->beaterArea };
    if (std::equal(key, key + 8, st->physKey)) return st->physGain;
    std::copy(key, key + 8, st->physKey);

    // A stick stroke: simulated against the head's modes (StickContact), for the energy it really
    // gives each of them. The bank keeps its own burst (the tone as voiced); the voice is scaled so
    // the energy it radiates is the simulated stroke's (sum over modes of |p|^2 T60).
    double stickJ = 0.0;
    float stick[DrumKitState::kBeaterMax];
    int   stickLen = 0;
    if (stickSpeed > 0.0) {
        StickContact::Mode sm[ModalBank::kMaxModes];
        int ns = 0;
        for (int i = 0; i < nb && i < kMembraneIndexCount + 1; ++i) {
            const int k = (i < 2) ? 0 : i - 1;
            const MembraneModeIndex& mi = kMembraneIndex[k];
            const double f = f0 * (double)st->bodyModes[i].ratio, phi = st->strikeWeights[k];
            if (f >= kStickHeadTopHz || phi == 0.0) continue;
            const double I0 = (mi.m == 0) ? 2.0 * std::sqrt(M_PI) / mi.j : 0.0;
            const double M = g.sigma * a * a + 8.0 / 3.0 * kRhoAir * a * a * a * I0 * I0 / M_PI;
            sm[ns++] = { 2.0 * M_PI * f, M, phi * ((i < 2) ? pair[i].b : 1.0) };
        }
        stickJ = StickContact::impulse(kStickMass, stickSpeed, kStickHeadTip, sm, ns, st->sampleRate,
                                       stick, DrumKitState::kBeaterMax, &stickLen);
    }

    double num = 0.0, den = 0.0;
    for (int i = 0; i < nb; ++i) {
        const int k = (i < 2) ? 0 : i - 1;
        if (k >= kMembraneIndexCount) break;
        const MembraneModeIndex& mi = kMembraneIndex[k];
        const ModalMode& md = st->bodyModes[i];
        const double f = f0 * (double)md.ratio;
        if (f >= nyq) continue;
        const double T = std::max(1e-4, t60 * (double)md.damp * std::pow((double)md.ratio, -tilt));
        const double A = (double)md.amp / std::sqrt(bodyEnergy);          // the bank's peak per unit area
        const double kw = 2.0 * M_PI * f / kCAir;
        const double phi = st->strikeWeights[k];
        // the head's waves are slower than sound (c_m = 2 pi a f0 / j01): only its rim radiates
        // beyond low ka (Radiation.hpp)
        const double sEdge = Radiation::cap(Radiation::edge(2.0 * M_PI * a * f0 / kMembraneIndex[0].j / kCAir, kw,
                                                            2.0 * M_PI * a, M_PI * a * a), kw * a);
        // what drives this mode: the bank's burst (per unit area), and the real stroke (N s)
        const double w = 2.0 * M_PI * f / st->sampleRate;
        double B2, X2;
        if (st->beaterLen > 0 && st->beaterArea > 0.0) {         // the kick: its burst is its beater's force
            B2 = StickContact::power(st->beaterF, st->beaterLen, w) / (st->beaterArea * st->beaterArea);
            // the head is driven by what the patch passes on, not the face's force on the patch
            X2 = StickContact::power(st->beaterFc, st->beaterLen, w) / (st->beaterArea * st->beaterArea)
               * impulsePerArea * impulsePerArea;
            // an m = 0 mode the beater simulation carried: the linear impulse that leaves it the
            // energy the simulation left it, E = (phi b X)^2 / 2M (per unit of the burst's area)
            int sim = -1;
            if (i < 2) sim = i;
            else if (mi.m == 0) sim = mi.n;   // (0,2) -> 2, after the pair's two
            else sim = st->beaterSimOf[k];
            if (sim >= 0 && sim < st->beaterModes && st->beaterJ > 0.0) {
                const double I0 = (mi.m == 0) ? 2.0 * std::sqrt(M_PI) / mi.j : 0.0;
                const double M = g.sigma * a * a + 8.0 / 3.0 * kRhoAir * a * a * a * I0 * I0 / M_PI;
                const double sh = phi * ((i < 2) ? pair[i].b : 1.0);
                const double Xe = (std::fabs(sh) > 1e-9) ? std::sqrt(2.0 * M * st->beaterModeE[sim]) / std::fabs(sh) : 0.0;
                const double perArea = Xe * impulsePerArea / st->beaterJ;
                X2 = perArea * perArea;
            }
        } else {
            const double hg = hannContactGain(f, (double)st->strikeLen / st->sampleRate);
            B2 = hg * hg;
            // the simulated contact's own spectrum: what it really gives the mode (an instantaneous
            // impulse would hand a light head more energy than the stick has)
            X2 = (stickLen > 0) ? StickContact::power(stick, stickLen, w) : 0.0;
        }
        if (i < 2) st->pairXB[i] = (B2 > 0.0) ? std::sqrt(X2 / B2) : 0.0;
        double p2;
        if (mi.m == 0) {
            const double I0 = 2.0 * std::sqrt(M_PI) / mi.j;
            const double M = g.sigma * a * a + 8.0 / 3.0 * kRhoAir * a * a * a * I0 * I0 / M_PI;
            const double mono = rc * kw / (4.0 * M_PI * r);
            double p0, p1;
            if (i < 2) {
                const double q = phi * pair[i].b / M;                       // modal velocity per N s
                const double vb = pair[i].b * q, vs = pair[i].s * q;
                const double Qb = -vb * a * a * I0, Qs = vs * a * a * I0;   // outward volume flows
                const double Qm = Qb + Qs, Qd = 0.5 * (Qs - Qb), kL = kw * g.depth;
                p0 = mono * mono * (Qm * Qm + kL * kL * Qd * Qd / 3.0);
                p1 = ceil2 * sEdge * (vb * vb + vs * vs);
            } else {
                const double v = phi / M, Q = v * a * a * I0;
                p0 = mono * mono * Q * Q;
                p1 = ceil2 * sEdge * v * v;
            }
            p2 = (p0 > 0.0 && p1 > 0.0) ? p0 * p1 / (p0 + p1) : 0.0;
        } else {
            const double v = phi / (g.sigma * a * a);
            const double x = std::pow(0.5 * kw * a, 2.0 * (mi.m + 1));
            p2 = ceil2 * v * v * Radiation::combine(x / (1.0 + x), sEdge);
        }
        num += p2 * T * X2;
        den += A * A * T * B2;
    }
    // The modes above the table (the residual bands, see Residual): as many as Weyl's law gives, each
    // at the residual's own amplitude and decay on the model's side; on the physics' side each moves
    // at phi / M with phi^2 at its mean over the head (1 / pi), radiates from the rim (sEdge), and
    // gets the stroke's spectrum there. Both sides, or the head's crack would be left out of the match.
    {
        const double j01  = kMembraneIndex[0].j;
        const double rTop = kMembraneIndex[kMembraneIndexCount - 1].j / j01;
        const double fLo = f0 * rTop, fHi = std::min(kResidualTopHz, nyq);
        double topAmp2 = 0.0;
        int topCount = 0;
        for (int i = nb - 1; i >= 0 && topCount < kResidualTopModes; --i) {
            if (st->bodyModes[i].damp != 1.0f) continue;
            topAmp2 += (double)st->bodyModes[i].amp * st->bodyModes[i].amp;
            ++topCount;
        }
        if (fLo * 1.1 < fHi && topCount > 0) {
            const double modeA2 = topAmp2 / topCount / bodyEnergy * kResidualRadiation * kResidualRadiation;
            const double M = g.sigma * a * a;
            const double cm = 2.0 * M_PI * a * f0 / j01;
            constexpr int kBands = 24;
            const double step = std::log(fHi / fLo) / kBands;
            for (int b = 0; b < kBands; ++b) {
                const double f  = fLo * std::exp((b + 0.5) * step);
                const double df = f * step;
                const double dN = j01 * j01 * (f / f0) * df / (4.0 * f0);
                const double T  = t60 * std::pow(rTop, -tilt) * std::pow(f / fLo, -kResidualDampTilt);
                const double kw = 2.0 * M_PI * f / kCAir, w = 2.0 * M_PI * f / st->sampleRate;
                const double sE = Radiation::cap(Radiation::edge(cm / kCAir, kw, 2.0 * M_PI * a, M_PI * a * a), kw * a);
                const double p2 = ceil2 * sE / (M_PI * M * M);             // per (N s)^2
                double B2, X2;
                if (st->beaterLen > 0 && st->beaterArea > 0.0) {
                    B2 = StickContact::power(st->beaterF, st->beaterLen, w) / (st->beaterArea * st->beaterArea);
                    X2 = StickContact::power(st->beaterFc, st->beaterLen, w) / (st->beaterArea * st->beaterArea)
                       * impulsePerArea * impulsePerArea;
                } else {
                    const double hg = hannContactGain(f, (double)st->strikeLen / st->sampleRate);
                    B2 = hg * hg;
                    X2 = (stickLen > 0) ? StickContact::power(stick, stickLen, w) : 0.0;
                }
                num += dN * p2 * T * X2;
                den += dN * modeA2 * T * B2;
            }
        }
    }
    // per unit of the bank's drive: a stick's burst has area velAmp x force (startStrike)
    const double drive = (st->beaterLen > 0) ? 1.0 : (double)st->strikeScale * (st->strikeLen <= 1 ? 1.0 : 0.5 * st->strikeLen);
    st->physGain = (den > 0.0 && drive > 0.0) ? (float)(std::sqrt(num / den) / drive * kPaToOut / modelLevel) : 0.0f;
    return st->physGain;
}

// ---- Residual: the head's modes above the table ----
//
// The mode table stops at ~7.5 f0 (40 modes, the bank holds 64), but a head keeps having modes all
// the way up, and ever more of them: by Weyl's law the count below ratio r grows as r^2, here
// (j01 r)^2 / 8 (half the full count, since a strike on one diameter drives only the cos(m theta)
// twin of each degenerate pair; that gives the table's 40 at 7.5). Without them a drum is a cluster
// of low sines with nothing above ~1-2 kHz, the "pong" of a lowpassed synth tom.
//
// Up there the modes are too dense to hear one by one, so they are rendered as what their sum
// sounds like: noise, split into bands, each band decaying at the bank's own damping law for its
// frequency (T60 r^-tilt) and as loud as the modes it stands for. Its level follows from the table
// rather than by ear: a band holding dN modes, each ringing at the amplitude of the table's top
// modes (A^2 = mean top amp^2 / table energy, as ModalBank normalises), has variance A^2 dN / 2;
// dN per Hz is j01^2 r / (4 f0); and the strike's contact spectrum (a Hann bump, so a soft hit's
// longer contact darkens it, as in the bank) and force scale it the same way they scale the modes.

// kResidualTopHz : declared above headPressureGain
// kResidualTopModes : declared above headPressureGain
// Two departures from the table's physics up here, both set by ear. Radiation: the head's waves
// (34-72 m/s) are far slower than sound, so a high mode's many out-of-phase patches largely cancel
// in the air; the table, all ~1 radiators, ignores this, and down there it barely matters. Damping:
// the head's losses climb faster with frequency than the table's tilt, so a stick's bright attack is
// gone within a few tens of milliseconds.
// kResidualRadiation : declared above headPressureGain
// kResidualDampTilt : declared above headPressureGain

// Magnitude spectrum of a Hann contact of length T at frequency f, normalised to 1 at DC.
static inline double hannContactGain(double f, double T) {
    const double x = f * T;
    if (x < 1e-6) return 1.0;
    if (std::fabs(x - 1.0) < 1e-6) return 0.5;
    return std::fabs(std::sin(M_PI * x) / (M_PI * x * (1.0 - x * x)));
}

// Plan the residual bands for this block: log-spaced from the table's top to kResidualTopHz.
// Returns the number of bands (0 when the table already reaches the top).
static int setupResidual(DrumKitState* st, double f0, double tableEnergy, double t60, double dampTilt,
                         BiquadBP bp[], double gain[], double tau[]) {
    const double sr    = st->sampleRate;
    const double j01   = kMembraneIndex[0].j;
    const double rTop  = kMembraneIndex[kMembraneIndexCount - 1].j / j01;
    const double fLo   = f0 * rTop;
    const double fHi   = std::min(kResidualTopHz, 0.45 * sr);
    const int    nb    = st->bodyMaterial.count;
    if (fLo * 1.1 >= fHi || tableEnergy <= 0.0 || nb < kResidualTopModes) return 0;

    // m >= 1 modes only: the residual is almost all of them, and the table's m = 0 entries carry
    // the monopole boost (their damping factor is the one that differs from 1).
    double topAmp2 = 0.0;
    int    topCount = 0;
    for (int i = nb - 1; i >= 0 && topCount < kResidualTopModes; --i) {
        if (st->bodyModes[i].damp != 1.0f) continue;
        topAmp2 += (double)st->bodyModes[i].amp * st->bodyModes[i].amp;
        ++topCount;
    }
    if (topCount == 0) return 0;
    const double modeAmp2 = topAmp2 / topCount / tableEnergy * kResidualRadiation * kResidualRadiation;

    const double contact = (double)st->strikeLen / sr;
    const bool   beater  = st->beaterLen > 0;
    const double drive   = beater ? st->beaterArea
                                  : (double)st->strikeScale * (st->strikeLen <= 1 ? 1.0 : 0.5 * (double)st->strikeLen);
    const int    n       = DrumKitState::kResidualBands;
    const double bwOct   = std::log2(fHi / fLo) / n;
    const double q       = std::sqrt(std::exp2(bwOct)) / (std::exp2(bwOct) - 1.0);
    // A simulated beater: the contact spectrum is its force pulse's own (cached per strike and band plan).
    if (beater && st->beaterHfLo != fLo) {
        st->beaterHfLo = fLo;
        for (int k = 0; k < n; ++k) {
            const double fc = fLo * std::exp2(bwOct * (k + 0.5));
            double h = 0.0;
            for (int p = 0; p < 5; ++p) {
                const double w = 2.0 * M_PI * fc * std::exp2(bwOct * (p - 2) / 4.0) / sr;
                double re = 0.0, im = 0.0;
                for (int i = 0; i < st->beaterLen; ++i) { re += st->beaterF[i] * std::cos(w * i); im -= st->beaterF[i] * std::sin(w * i); }
                h += std::sqrt(re * re + im * im) / st->beaterArea;
            }
            st->beaterH[k] = h / 5.0;
        }
    }
    // Uniform noise in [-1, 1) has variance 1/3; through the 0 dB-peak bandpass, about pi B / (3 sr).
    for (int k = 0; k < n; ++k) {
        const double fc  = fLo * std::exp2(bwOct * (k + 0.5));
        const double bw  = fc / q;
        const double r   = fc / f0;
        const double dN  = j01 * j01 * r * bw / (4.0 * f0);
        const double var = modeAmp2 * dN * 0.5;
        // The contact spectrum, averaged across the band (it has nulls a single point could hit).
        double h = 0.0;
        if (beater) h = 5.0 * st->beaterH[k];
        else for (int p = 0; p < 5; ++p) h += hannContactGain(fc * std::exp2(bwOct * (p - 2) / 4.0), contact);
        bp[k]   = makeBandpass(fc, q, sr);
        gain[k] = std::sqrt(var / (M_PI * bw / (3.0 * sr))) * (h / 5.0) * drive;
        // The table's tilt law up to its top, steeper beyond it.
        tau[k]  = t60 * std::pow(rTop, -dampTilt) * std::pow(r / rTop, -kResidualDampTilt) / kLn1000;
    }
    return n;
}

// One sample of the residual at time t after the strike, rising over the contact like the force.
static inline double renderResidual(DrumKitState* st, int n, const BiquadBP bp[], const double gain[],
                                    const double tau[], double t, double contactSec) {
    if (n == 0) return 0.0;
    const double x    = (double)lcgBipolar(st->rng);
    const double rise = (contactSec > 0.0) ? std::min(1.0, t / contactSec) : 1.0;
    double y = 0.0;
    for (int k = 0; k < n; ++k) {
        const double env = std::exp(-t / tau[k]);
        if (env < 1e-5) continue;   // bands are ordered by frequency, but tau need not be monotone
        y += biquadTick(bp[k], x, st->residZ[k][0], st->residZ[k][1]) * gain[k] * env;
    }
    return y * rise;
}

// ---- Heads ----
//
// The batter heads of the snare, toms and kick are one type, chosen kit-wide (Head Type):
//
//   clear single-ply (0)   a bare 7-10 mil film: the lightest head, so for the same tension the
//                          highest pitch, and the least internal loss: the longest, brightest ring;
//   coated single-ply (0.5) the same film with a sprayed coating: ~15% more mass and a lossy skin
//                          that eats the highs first (a steeper damping tilt);
//   coated two-ply (1)     two films with a layer of air and oil between them that rub as the head
//                          bends: ~70% more mass and a lot of loss, most of it at high frequencies:
//                          short, fat and dark.
//
// Mass lowers every mode by 1 / sqrt(mass) at the same tension; the losses shorten the ring (a T60
// factor) and tilt it (added to each drum's damping tilt). Values set by ear around those masses.
struct HeadType { double fMul, t60Mul, tiltAdd; };
static inline HeadType headType(Module* module) {
    const double v = (double)module->getParamValue(DrumKitParamItemHeadType);
    const double mass = v < 0.5 ? 1.0 + 0.30 * v : 1.15 + 1.10 * (v - 0.5);   // 1, 1.15, 1.7
    return { 1.0 / std::sqrt(mass / 1.15),                                     // coated single = as before
             v < 0.5 ? 1.25 - 0.5 * v : 1.0 - 0.8 * (v - 0.5),                  // 1.25, 1, 0.6
             v < 0.5 ? -0.25 + 0.5 * v : 1.0 * (v - 0.5) };                     // -0.25, 0, +0.5
}

// Tension modulation (the pitch bend of a hard hit) goes as amplitude^2 / tension, and tension as
// f0^2: a slacker head bends further. Each drum's bend is set at a reference tuning; this scales it.
static inline double bendForTuning(double f0, double f0Ref) { const double r = f0Ref / f0; return r * r; }

// ---- Shells ----
//
// A drum's shell is a short cylinder, and it rings: its lowest modes are the ring's bending modes,
// the circle flexing into an oval (n = 2), a rounded triangle (n = 3), and so on, at
//
//     f_n = c h / (2 pi a^2 sqrt 12) * n (n^2 - 1) / sqrt(n^2 + 1)
//
// for a thin ring of radius a, wall h and bending wave speed c (sqrt(E / rho)). The heads pull on
// the bearing edge with every vibration, so the shell is driven by the head's motion, and a
// rimshot's stick drives it through the hoop directly. What the material changes:
//
//   wood   (maple ~7 mm, c ~ 4000 m/s) a thick, lossy wall: a few modes, low and short (Q ~ 25):
//          the warm "body" under the head;
//   metal  (brass ~1.2 mm, c ~ 3400 m/s) a thin wall that barely loses anything (Q ~ 300, the
//          lugs and heads being most of it): many modes up through the kHz, the ring of a metal
//          snare.
//
// The modes' radiation grows with frequency (a ring's low modes mostly cancel themselves, like the
// head's m >= 1 modes). Levels set by ear.

static constexpr double kShellWoodC = 4000.0, kShellWoodH = 0.0070, kShellWoodQ = 25.0;
static constexpr double kShellMetalC = 3400.0, kShellMetalH = 0.0012, kShellMetalQ = 300.0;
static constexpr double kShellLevel   = 0.5;    // shell output against the body (set by ear)
static constexpr double kShellRimDrive = 6.0;   // a rimshot's stick on the hoop, against the head's pull

// metal: 0 = wood, 1 = metal (in between: a thinner, livelier wall)
static void setupShellRing(DrumKitState* st, double radiusInch, double metal) {
    DrumKitState::ShellRing& R = st->shellRing;
    const double sr = st->sampleRate;
    const double a  = radiusInch * 0.0254;
    const double c  = kShellWoodC + (kShellMetalC - kShellWoodC) * metal;
    const double h  = kShellWoodH * std::pow(kShellMetalH / kShellWoodH, metal);
    const double Q  = kShellWoodQ * std::pow(kShellMetalQ / kShellWoodQ, metal);
    const double base = c * h / (2.0 * M_PI * a * a * std::sqrt(12.0));
    int k = 0;
    for (int n = 2; k < DrumKitState::ShellRing::kModes; ++n) {
        const double f = base * n * (n * n - 1.0) / std::sqrt(n * n + 1.0);
        if (f > std::min(9000.0, 0.45 * sr)) break;
        if (f < 40.0) continue;
        const double w  = 2.0 * M_PI * f / sr;
        const double r  = std::exp(-w / (2.0 * Q));
        R.a1[k] = (float)(2.0 * r * std::cos(w));
        R.a2[k] = (float)(-r * r);
        R.b[k]  = (float)(2.0 * (1.0 - r) * std::sin(w));   // unit gain at resonance
        R.w[k]  = (float)(f / (f + 600.0));                  // radiation
        ++k;
    }
    R.n = k;
}

// ---- Hoop and stick (the snare's rim strokes) ----
//
// The counter hoop is a second ring, steel and thin (a 2.3 mm triple flange, ~14.2" across): the
// same bending-mode law as the shell, so its modes are spread like n (n^2 - 1), from a few tens of
// Hz up through the kHz, and it barely loses energy except into the lugs and the head (Q ~ 120,
// set by ear). A thin ring radiates poorly at low frequency, more so than the shell.
//
// The stick is a free-free bar while it rings (hickory, 406 x 14.5 mm): bending modes at
// 22.37 / (2 pi L^2) * sqrt(E / rho) * d / 4 times 1, 2.756, 5.404, 8.933, about 340, 930, 1820,
// 3000 Hz. The hand holding it damps it hard (T60s set by ear); it is a thin radiator, so its
// fundamental is weak. On a normal stroke the stick barely sounds; laid across the hoop it is a
// large part of the cross-stick's "knock".

static constexpr double kHoopC = 5100.0, kHoopH = 0.0023, kHoopRadiusInch = 7.1, kHoopQ = 120.0;

static void setupHoopRing(DrumKitState* st) {
    DrumKitState::ShellRing& R = st->hoopRing;
    const double sr = st->sampleRate;
    const double a  = kHoopRadiusInch * 0.0254;
    const double base = kHoopC * kHoopH / (2.0 * M_PI * a * a * std::sqrt(12.0));
    int k = 0;
    for (int n = 2; k < DrumKitState::ShellRing::kModes; ++n) {
        const double f = base * n * (n * n - 1.0) / std::sqrt(n * n + 1.0);
        if (f > std::min(12000.0, 0.45 * sr)) break;
        if (f < 40.0) continue;
        const double w = 2.0 * M_PI * f / sr;
        const double r = std::exp(-w / (2.0 * kHoopQ));
        R.a1[k] = (float)(2.0 * r * std::cos(w));
        R.a2[k] = (float)(-r * r);
        R.b[k]  = (float)std::sin(w);   // struck directly: unit impulse -> unit ring amplitude
        R.w[k]  = (float)(f / (f + 1500.0)) / std::sqrt((double)(n - 1));   // fewer high modes per blow
        ++k;
    }
    R.n = k;
}

// grip: how hard the hand damps the stick, 1 = a cross-stick's palm-and-fingers hold
static void setupStickModes(DrumKitState* st, double grip) {
    static constexpr double kRatio[4] = { 1.0, 2.756, 5.404, 8.933 };
    static constexpr double kT60[4]   = { 0.035, 0.050, 0.040, 0.030 };   // set by ear
    const double L = 0.406, d = 0.0145, E = 15.0e9, rho = 800.0;
    const double f1 = 22.37 / (2.0 * M_PI * L * L) * std::sqrt(E / rho) * d / 4.0;
    DrumKitState::ShellRing& R = st->stickModes;
    const double sr = st->sampleRate;
    int k = 0;
    for (int i = 0; i < 4; ++i) {
        const double f = f1 * kRatio[i];
        if (f > 0.45 * sr) break;
        const double w = 2.0 * M_PI * f / sr;
        const double r = std::exp(-kLn1000 / (kT60[i] / grip * sr));
        R.a1[k] = (float)(2.0 * r * std::cos(w));
        R.a2[k] = (float)(-r * r);
        R.b[k]  = (float)std::sin(w);   // struck directly: unit impulse -> unit ring amplitude
        R.w[k]  = (float)(f / (f + 500.0));
        ++k;
    }
    R.n = k;
}

// ---- Snare ----
//
// A two-headed drum with wires on the bottom head, built from the physics in MembraneModes.hpp
// and SnareWires.hpp rather than voiced to match anything:
//
//   batter head   the ideal membrane's modes up to ~7.5 f0, each driven by its mode shape at the
//                 strike radius (centre = round and dark, out towards the edge = ring and
//                 overtones);
//   air + bottom  the (0,1) mode is replaced by the pair it forms with the resonant head through
//                 the enclosed air, and that pair is what moves the wires;
//   wires         a contact model on the resonant head's motion: they rattle in step with it,
//                 harder with a harder hit, and stop on their own when the head can no longer
//                 lift them;
//   stick         the stick's contact time follows velocity, and a faint broadband tick covers
//                 the head's modes above the table and the stick's own impact.
//
// E is a normal stroke at the Position knob's radius; F, the rim key, is one of three (Rim Key):
//
//   rimshot      struck at the edge, head and hoop together, always a hard contact, with the
//                stick's crack on the rim;
//   cross-stick  the stick laid across the head, palm resting on it, the shaft knocked down onto
//                the hoop: the hoop, the shell and the stick ring; the head is driven only through
//                the stick lying on it, and the palm mutes it;
//   rim click    the tip on the hoop's edge with the head untouched: hoop, shell and stick, and
//                the head (and so the wires) only through the bearing edge, faintly.

// Set by ear (see coupleHeads): the snare-side head is thinner than the batter and conventionally
// tuned well above it; a shallow shell makes the air spring stiff.
static constexpr double kSnareSideRing = 0.8;   // snare-side head's T60 against the batter's
static constexpr double kSnareResonantRatio = 1.5;    // wr / wb, Snare Reso's centre
// Snare Reso: the bottom (snare-side) head's tuning against the batter. Drummers keep it well above
// the batter (a thin head, tight, so the wires respond); lower and the pair closes up: a fatter,
// longer, less crisp drum.
static inline double snareResoRatio(Module* module) {
    return mapExp(module->getParamValue(DrumKitParamItemSnareReso), 1.1, 2.05);   // 0.5 -> ~1.5
}
static constexpr double kSnareResonantMass  = 0.6;    // mu
static constexpr double kSnareAirSpring     = 0.5;    // ka / wb^2

// Radiation. Axisymmetric (m = 0) modes move the head like a piston and radiate as monopoles;
// every m >= 1 mode has as much head moving out as in, so heard from any distance it partly
// cancels itself (dipole, quadrupole, ...). That is why a drum's low end is its m = 0 modes. Two
// consequences, both set by ear in size: m = 0 modes are louder in the sound than their share of
// the head's motion, and they lose their energy to the air sooner (the short life of a drum's
// (0,1) "thud").
static constexpr double kSnareMonopoleGain = 6.0;
static constexpr double kSnareDriveRefMonopole = 2.2;   // see the wire drive in renderSnare
static constexpr double kSnareAxisymDamp   = 0.7;
// Set by ear: higher modes lose energy faster in general; wires pressing on the resonant head
// damp whatever moves it, in proportion to that head's share of the mode's energy (mu s^2), more
// so the tighter they are.
static constexpr float  kSnareDampTilt     = 0.8f;
static inline double snareWireDamping(double tension) { return 0.3 + 0.9 * tension; }

static constexpr double kSnareRimshotRho  = 0.92;
static constexpr double kSnarePitchDrop   = 0.04;   // tension modulation at a full-velocity hit
static constexpr double kSnarePitchTau    = 0.025;
static constexpr double kSnareBodyLevel   = 0.44;   // the body against the wires, shell, ticks (set by ear)
static constexpr double kSnareDepth       = 0.14;   // m (5.5")
static constexpr double kSnareWireLevel   = 1.0;    // at Wires = 1: the wires as they are (SI, SnareWires)
static constexpr double kStickTickTau     = 0.0004; // s
static constexpr double kStickTickLevel   = 0.10;
static constexpr double kRimCrackTau      = 0.003;  // s
static constexpr double kRimCrackLevel    = 0.40;

// Rim strokes (set by ear): how much of the strike reaches the head, where, how the palm mutes it,
// and how hard the hoop, shell and stick are driven.
struct RimStroke { double headDrive, rho, t60Mul, shellDrive, hoopLevel, stickLevel, grip, tickHz, tickQ, tickTau, tickLevel; };
static constexpr RimStroke kCrossStick = { 0.30, 0.45, 0.30, 8.0, 0.15, 0.6, 1.0, 1600.0, 1.0, 0.0012, 0.07 };
static constexpr RimStroke kRimClick   = { 0.04, 0.97, 1.00, 3.0, 0.25, 0.3, 0.6, 4200.0, 1.2, 0.0006, 0.20 };

static void renderSnare(DrumKitState* st, Module* module, float level,
                        float* outL, float* outR, uint32_t count) {
    const double sr      = st->sampleRate;
    const bool   rimshot = (st->drum == DrumSnare2);
    const RimStroke* rs  = (st->drum == DrumSnareCross) ? &kCrossStick
                         : (st->drum == DrumSnareRimClick) ? &kRimClick : nullptr;

    // --- controls ---
    const HeadType head  = headType(module);
    const double f0Tune  = mapExp(module->getParamValue(DrumKitParamItemSnareTune), 150.0, 300.0);
    const double f0      = f0Tune * head.fMul;   // batter (0,1), in vacuo
    const double t60     = mapExp(module->getParamValue(DrumKitParamItemSnareRing), 0.12, 1.5) * head.t60Mul
                         * (rs ? rs->t60Mul : 1.0);
    const float  tilt    = (float)(kSnareDampTilt + head.tiltAdd);
    const double resoRatio = snareResoRatio(module);
    const double pos     = (double)module->getParamValue(DrumKitParamItemSnarePosition);
    const float  tension = module->getParamValue(DrumKitParamItemSnareTension);
    const double wiresLv = mapLin(module->getParamValue(DrumKitParamItemSnareWires), 0.0, kSnareWireLevel);
    const double rho     = rs ? rs->rho : rimshot ? kSnareRimshotRho : std::max(0.02, std::min(0.9, 0.05 + 0.85 * pos + st->posJitter));
    setupShellRing(st, 7.0, (double)module->getParamValue(DrumKitParamItemSnareShell));   // 14"
    const float  shellGain = (float)(kShellLevel * kSnareBodyLevel * kOutScale) * level;
    const float  rimDrive  = rimshot ? (float)kShellRimDrive : rs ? (float)rs->shellDrive : 0.0f;
    const float  headDrive = rs ? (float)rs->headDrive : 1.0f;
    float hoopGain = 0.0f, stickGain = 0.0f;
    if (rs) {
        setupHoopRing(st);
        setupStickModes(st, rs->grip);
        hoopGain  = (float)(rs->hoopLevel  * kSnareBodyLevel * kOutScale) * level;
        stickGain = (float)(rs->stickLevel * kSnareBodyLevel * kOutScale) * level;
    }

    // --- mode tables ---
    Membrane::CoupledMode pair[2];
    Membrane::coupleHeads(resoRatio, kSnareResonantMass, kSnareAirSpring, pair);
    const double wireDamp = snareWireDamping(tension);
    double pairDamp[2];
    for (int i = 0; i < 2; ++i) {
        pairDamp[i] = 1.0 / (1.0 + wireDamp * kSnareResonantMass * pair[i].s * pair[i].s);
    }
    // The wire drive is calibrated against the body's energy at the original monopole gain (2.2):
    // the monopole boost is how loudly the head RADIATES, not how far it moves, so it must not
    // shrink the head motion the wires see.
    const double driveEnergy = fillHeadModes(st, rho, pair, pairDamp, kSnareDriveRefMonopole, kSnareAxisymDamp);
    const double bodyEnergy = fillHeadModes(st, rho, pair, pairDamp, kSnareMonopoleGain, kSnareAxisymDamp);
    const int    nb         = st->bodyMaterial.count;
    {
        const HeadGeom geom = { 7.0 * 0.0254, kSnareDepth, kHeadFilmSigma / (head.fMul * head.fMul) };
        headPressureGain(st, pair, f0, t60, (double)tilt, bodyEnergy, geom, 1.0,
                         kSnareBodyLevel * kOutScale, kStickSpeed * std::max(0.01, (double)st->velAmp));
    }

    // The wires see the resonant head: just the coupled pair moves it.
    for (int i = 0; i < 2; ++i) {
        st->wireModes[i] = { (float)pair[i].ratio, (float)(st->strikeWeights[0] * pair[i].b * pair[i].s),
                             (float)(kSnareAxisymDamp * pairDamp[i]) };
    }

    // ModalBank normalises each bank's amplitudes to unit energy. The body should be normalised
    // (position is timbre, not level), but the wire drive must keep its size RELATIVE to the body,
    // or the separation threshold would mean different things at different strike radii.
    double wireEnergy = 0.0;
    for (int i = 0; i < 2; ++i) wireEnergy += (double)st->wireModes[i].amp * st->wireModes[i].amp;
    const double wireScale = (driveEnergy > 0.0) ? std::sqrt(wireEnergy / driveEnergy) : 0.0;
    const double headScale = wireScale * 1.41421356;   // undo the wire bank's centre pan (spread 0)
    // The wires' head signal in metres: each pair mode moves the snare-side head's centre by
    // phi(0) s q / w, q = phi(rho) b X / M the modal velocity the real stroke (X, N s) gives it;
    // against the signal the wire bank makes of the same mode (amp / sqrt(energy) x headScale per
    // unit burst). The two modes' ratios, weighted by how much each carries.
    {
        const double a = 7.0 * 0.0254, j01 = kMembraneIndex[0].j;
        const double I0 = 2.0 * std::sqrt(M_PI) / j01;
        const double M = kHeadFilmSigma / (head.fMul * head.fMul) * a * a + 8.0 / 3.0 * kRhoAir * a * a * a * I0 * I0 / M_PI;
        const double phi0 = 1.0 / (std::sqrt(M_PI) * std::fabs(std::cyl_bessel_j(1, j01)));
        double num = 0.0, den = 0.0;
        for (int i = 0; i < 2; ++i) {
            const double Hm = std::fabs((double)st->wireModes[i].amp) / std::sqrt(std::max(1e-30, wireEnergy)) * headScale;
            const double w = 2.0 * M_PI * f0 * pair[i].ratio;
            const double r = phi0 * std::sqrt(std::max(1e-30, wireEnergy)) * st->pairXB[i] / (M * w * headScale);
            num += r * Hm * Hm; den += Hm * Hm;
        }
        st->wireMeters = (den > 0.0) ? num / den : 0.0;
    }

    for (ModalBank* b : { &st->bank, &st->wireBank }) {
        b->invalidate();   // tables change under stable pointers
        b->setDecayT60((float)t60);
        b->setDampTilt(tilt);
        b->setBrightness(0.0f);
    }
    st->bank.setMaterial(st->bodyMaterial);
    st->bank.setModeCount(nb);
    st->wireBank.setMaterial(st->wireMaterial);
    st->wireBank.setModeCount(2);
    st->wires.setTension(tension);
    // the snare-side head's higher modes, which the wires sit on and slap (a thin head: rings a
    // little shorter than the batter, set by ear)
    st->wires.setHead(f0 * resoRatio, t60 * kSnareSideRing, (double)tilt);

    // Upper modes of the batter, above the table (see Residual): the head's dense crack.
    BiquadBP residBP[DrumKitState::kResidualBands];
    double   residGain[DrumKitState::kResidualBands], residTau[DrumKitState::kResidualBands];
    const int nr = setupResidual(st, f0, bodyEnergy, t60, (double)tilt, residBP, residGain, residTau);
    const double residScale = kSnareBodyLevel * kOutScale * (double)level;
    const double contactSec = (double)st->strikeLen / sr;

    // --- render ---
    const float bodyGain = (float)(kSnareBodyLevel * kOutScale) * level * kModalPanComp;
    // the wires return Pa at 1 m; physGain is applied to the whole voice after this, so divide it out
    const float wireGain = (st->physGain > 0.0f) ? (float)(wiresLv * kPaToOut) * level / st->physGain : 0.0f;
    const BiquadBP tickBP = rs ? makeBandpass(rs->tickHz, rs->tickQ, sr)
                               : makeBandpass(rimshot ? 3200.0 : 5000.0, rimshot ? 1.4 : 0.6, sr);
    const double   tickTau   = rs ? rs->tickTau : rimshot ? kRimCrackTau : kStickTickTau;
    const double   tickLevel = rs ? rs->tickLevel : rimshot ? kRimCrackLevel : kStickTickLevel;
    const double   drop      = kSnarePitchDrop * bendForTuning(f0Tune, 205.0) * (double)st->velAmp * (double)st->velAmp;

    float ex[kModalSubBlock], exHead[kModalSubBlock], bL[kModalSubBlock], bR[kModalSubBlock], wL[kModalSubBlock], wR[kModalSubBlock];
    double t = (double)st->agePos / sr;

    for (uint32_t base = 0; base < count; base += kModalSubBlock) {
        const int n = (int)std::min<uint32_t>(kModalSubBlock, count - base);
        const double tMid  = ((double)st->agePos + 0.5 * n) / sr;
        const float  fNow  = (float)(f0 * (1.0 + drop * std::exp(-tMid / kSnarePitchTau)));
        st->bank.setFundamental(fNow);
        st->wireBank.setFundamental(fNow);

        renderStrike(st, ex, n);
        for (int i = 0; i < n; ++i) exHead[i] = ex[i] * headDrive;
        st->bank.processBlock(exHead, bL, bR, n);
        st->wireBank.processBlock(exHead, wL, wR, n);

        for (int i = 0; i < n; ++i) {
            t = (double)st->agePos / sr;
            const double head = (double)wL[i] * headScale * st->wireMeters;   // m
            const float  wire = st->wires.process(head) * wireGain;

            double tick = 0.0;
            if (t < 8.0 * tickTau) {
                tick = biquadTick(tickBP, lcgBipolar(st->rng), st->nz1, st->nz2)
                     * std::exp(-t / tickTau) * tickLevel * st->velAmp;
            }
            const float hit = (float)(tick * level * kOutScale
                                      + renderResidual(st, nr, residBP, residGain, residTau, t, contactSec) * residScale);

            float shell = st->shellRing.tick(0.5f * (bL[i] + bR[i]) + rimDrive * ex[i]) * shellGain;
            if (rs) {   // the hoop and the stick ring under the blow
                shell += st->hoopRing.tick(ex[i]) * hoopGain + st->stickModes.tick(ex[i]) * stickGain;
            }
            outL[base + i] = bL[i] * bodyGain + wire + hit + shell;
            outR[base + i] = bR[i] * bodyGain + wire + hit + shell;
            st->agePos++;
        }
    }

    if (st->strikePos < 0 && t > 0.3 && st->bank.isSilent(headSilence(st))
        && st->wireBank.isSilent(headSilence(st)) && st->wires.isQuiet()) {
        st->playing = false;
    }
}

// ---- Toms ----
//
// The snare's two-headed drum without the wires (see Drum heads above): batter modes driven by
// their shapes at the strike radius, the (0,1) pair formed with the resonant head through the air,
// and monopole radiation. What makes a tom a tom rather than a pitched snare:
//
//   size     a 16" floor tom, 12" and 10" rack toms (G / A / B). An ideal membrane's frequency is
//            (wave speed) / radius, so one Tune knob (the heads' tension) moves all three together
//            and keeps their size-given intervals; drummers do tune smaller toms relatively tighter,
//            which the per-size tension offsets reproduce (set by ear);
//   shell    deep shells hold more air, so the air spring between the heads is softer than a
//            snare's — weaker coupling, a closer pair, longer sustain;
//   reso     the resonant (bottom) head's tuning against the batter, a real drummer's control:
//            near unison the two heads trade energy and sustain longest; apart, the pair splits
//            and the note gets shorter and more "tuned";
//   bend     the head's tension rises with how far it is stretched, so a hard stroke starts sharp
//            and falls as the vibration dies — the tom's "doom". Tension modulation goes as the
//            square of the amplitude, so the bend scales with velocity^2 and decays at twice the
//            rate the (0,1) pair does.

struct TomSize { double radiusInch; double tensionOffset; double airSpring; double ringScale; };
static inline TomSize tomSize(DrumVoiceType drum) {
    //                                    radius  tension  air spring  ring (set by ear)
    if (drum == DrumTomLow) return {        8.0,    1.00,     0.18,     1.4 };   // 16" floor
    if (drum == DrumTomMid) return {        6.0,    1.08,     0.24,     1.0 };   // 12" rack
    return                         {        5.0,    1.18,     0.28,     0.8 };   // 10" rack
}

// Effective wave speed (m/s) on the heads, from Tune: f(0,1) = 2.405 c / (2 pi a). "Effective"
// because a real head also has to move the air on both sides of it, which lowers its modes a
// great deal (most of all the low ones); the range is set by ear to land typical tunings, the 16"
// floor tom's (0,1) at about 65 .. 135 Hz and the 10" at about 125 .. 255 Hz.
static constexpr double kTomWaveSpeedLo   = 34.0;
static constexpr double kTomWaveSpeedHi   = 72.0;
static constexpr double kTomResonantMass  = 1.0;    // same weight of head top and bottom
static constexpr double kTomMonopoleGain  = 2.8;
// The batter head is the damped one (the stick, any muffling: what Ring sets); the resonant head
// rings almost free. A mode loses energy from each head in proportion to its share of energy there
// (b^2 batter, mu s^2 resonant), so modes that put more of themselves into the resonant head last
// longer — which is why a tom rings longest with its heads tuned near each other (set by ear).
static constexpr double kTomResoSustain   = 3.0;    // resonant head's T60 relative to the batter's
static constexpr double kTomAxisymDamp    = 0.6;
static constexpr float  kTomDampTilt      = 0.6f;
static constexpr double kTomBend          = 0.07;   // fractional pitch rise of a full stroke (set by ear)
static constexpr double kTomBodyLevel     = 0.42;
static constexpr double kTomTickTau       = 0.0005;
static constexpr double kTomTickLevel     = 0.06;

static void renderTom(DrumKitState* st, Module* module, float level,
                      float* outL, float* outR, uint32_t count) {
    const double  sr   = st->sampleRate;
    const TomSize size = tomSize(st->drum);

    // --- controls ---
    const double c    = mapExp(module->getParamValue(DrumKitParamItemTomTune), kTomWaveSpeedLo, kTomWaveSpeedHi)
                      * size.tensionOffset;
    const double a    = size.radiusInch * 0.0254;
    const HeadType head = headType(module);
    const double f0   = 2.40483 * c / (2.0 * M_PI * a) * head.fMul;   // batter (0,1), in vacuo
    const double t60  = mapExp(module->getParamValue(DrumKitParamItemTomRing), 0.25, 2.5) * size.ringScale * head.t60Mul;
    const float  tilt = (float)(kTomDampTilt + head.tiltAdd);
    const double rho  = std::max(0.02, std::min(0.9, 0.05 + 0.85 * (double)module->getParamValue(DrumKitParamItemTomPosition) + st->posJitter));
    const double reso = mapExp(module->getParamValue(DrumKitParamItemTomReso), 0.75, 1.5);   // wr / wb
    setupShellRing(st, size.radiusInch, 0.0);   // maple
    const float shellGain = (float)(kShellLevel * kTomBodyLevel * kOutScale) * level;

    // --- mode table ---
    Membrane::CoupledMode pair[2];
    Membrane::coupleHeads(reso, kTomResonantMass, size.airSpring, pair);
    double resoSustain[2];
    for (int i = 0; i < 2; ++i) {
        const double shareBatter = pair[i].b * pair[i].b;
        const double shareReso   = kTomResonantMass * pair[i].s * pair[i].s;
        // Loss rates add: 1 / T60 = share_b / T60_b + share_r / (kTomResoSustain T60_b).
        resoSustain[i] = 1.0 / (shareBatter + shareReso / kTomResoSustain);
    }
    const double bodyEnergy = fillHeadModes(st, rho, pair, resoSustain, kTomMonopoleGain, kTomAxisymDamp);
    {
        const HeadGeom geom = { a, 1.6 * a, kHeadFilmSigma / (head.fMul * head.fMul) };   // depth ~0.8 x diameter
        headPressureGain(st, pair, f0, t60, (double)tilt, bodyEnergy, geom, 1.0,
                         kTomBodyLevel * kOutScale, kStickSpeed * std::max(0.01, (double)st->velAmp));
    }
    st->bank.setMaterial(st->bodyMaterial);
    st->bank.invalidate();                      // table contents change under a stable pointer
    st->bank.setModeCount(st->bodyMaterial.count);
    st->bank.setDecayT60((float)t60);
    st->bank.setDampTilt(tilt);
    st->bank.setBrightness(0.0f);

    // Bend: amplitude^2 of the (0,1) pair decays with time constant T60 / (2 ln 1000).
    const double pairT60 = t60 * kTomAxisymDamp * std::pow(pair[0].ratio, -(double)tilt);
    const double bendTau = pairT60 / (2.0 * kLn1000);
    const double bend    = kTomBend * bendForTuning(c / size.tensionOffset, std::sqrt(kTomWaveSpeedLo * kTomWaveSpeedHi))
                         * (double)st->velAmp * (double)st->velAmp;

    const float    bodyGain = (float)(kTomBodyLevel * kOutScale) * level * kModalPanComp;
    const BiquadBP tickBP   = makeBandpass(4000.0, 0.7, sr);

    // Upper modes, above the table (see Residual above).
    BiquadBP residBP[DrumKitState::kResidualBands];
    double   residGain[DrumKitState::kResidualBands], residTau[DrumKitState::kResidualBands];
    const int nr = setupResidual(st, f0, bodyEnergy, t60, (double)tilt, residBP, residGain, residTau);
    const double residScale = kTomBodyLevel * kOutScale * (double)level;
    const double contactSec = (double)st->strikeLen / sr;

    float ex[kModalSubBlock], bL[kModalSubBlock], bR[kModalSubBlock];
    double t = (double)st->agePos / sr;

    for (uint32_t base = 0; base < count; base += kModalSubBlock) {
        const int n = (int)std::min<uint32_t>(kModalSubBlock, count - base);
        const double tMid = ((double)st->agePos + 0.5 * n) / sr;
        st->bank.setFundamental((float)(f0 * (1.0 + bend * std::exp(-tMid / bendTau))));

        renderStrike(st, ex, n);
        st->bank.processBlock(ex, bL, bR, n);

        for (int i = 0; i < n; ++i) {
            t = (double)st->agePos / sr;
            double tick = 0.0;
            if (t < 8.0 * kTomTickTau) {
                tick = biquadTick(tickBP, lcgBipolar(st->rng), st->nz1, st->nz2)
                     * std::exp(-t / kTomTickTau) * kTomTickLevel * st->velAmp;
            }
            const float hit = (float)(tick * level * kOutScale
                                      + renderResidual(st, nr, residBP, residGain, residTau, t, contactSec) * residScale);
            const float shell = st->shellRing.tick(0.5f * (bL[i] + bR[i])) * shellGain;
            outL[base + i] = bL[i] * bodyGain + hit + shell;
            outR[base + i] = bR[i] * bodyGain + hit + shell;
            st->agePos++;
        }
    }

    // The residual's slowest band lives far shorter than the (0,1) pair, so the bank decides.
    if (st->strikePos < 0 && t > 0.1 && st->bank.isSilent(headSilence(st))) { st->playing = false; }
}

// ---- Kick ----
//
// The toms' two-headed drum (see Toms), made big and pillowed: a 22" (C) or 20" (D) shell, a
// felt beater, a ported front head. What makes it a kick:
//
//   size     the (0,1) pair lands at ~50-60 Hz; the deep shell holds a lot of air, so the air
//            spring between the heads is soft and the pair close together;
//   port     the front head's hole lets the enclosed air leak, softening the spring further and
//            taking energy out of the out-of-phase partner of the pair (the "boom" stays, the
//            "boing" goes);
//   pillow   a pillow resting on the heads: short T60 and a steep damping tilt, so the upper
//            modes die fast and the low monopole pair carries the note;
//   beater   felt: a long contact (see contactRange) that shortens with force, so soft strokes
//            are round and hard ones grow a beater slap; plus the felt's own brief slap noise;
//   bend     tension modulation, as on the toms but stronger: a big, slack head stretched hard.

struct KickSpec {
    double f0;           // batter (0,1) in vacuo, Hz
    double airSpring;    // ka / wb^2 (with the port's leak)
    double reso;         // front head's tuning against the batter
    double t60;          // s, the pillowed pair's ring
    double bend;         // fractional pitch rise of a full stroke
};
static inline KickSpec kickSpec(DrumVoiceType drum) {
    //                              f0    air   reso   T60   bend   (set by ear)
    if (drum == DrumKick2) return { 60.0, 0.16, 1.10, 0.45, 0.24 };   // 20", tighter
    return                        { 50.0, 0.12, 1.05, 0.60, 0.30 };   // 22", deeper
}
static constexpr double kKickResonantMass = 1.0;
// The knobs on the spec: Kick Tune (batter tension, +-4 semitones around the spec), Kick Reso (the
// front head against the batter), and the kit's head type. A slacker batter bends further.
static inline KickSpec kickTuned(Module* module, DrumVoiceType drum) {
    KickSpec k = kickSpec(drum);
    const HeadType head = headType(module);
    const double tune = mapExp(module->getParamValue(DrumKitParamItemKickTune), 0.794, 1.26);
    k.f0   *= tune * head.fMul;
    k.t60  *= head.t60Mul;
    k.bend *= bendForTuning(tune, 1.0);
    k.reso *= mapExp(module->getParamValue(DrumKitParamItemKickReso), 0.85, 1.18);   // 0.5 -> x1.0
    return k;
}
static constexpr double kKickPortLoss     = 0.45;   // T60 factor on the pair's out-of-phase mode
static constexpr double kKickMonopoleGain = 9.0;
static constexpr double kKickHigherMonopole = 1.0;   // no boost: the (0,2), (0,3) rings largely cancel
static constexpr double kKickAxisymDamp   = 0.85;
static constexpr float  kKickDampTilt     = 1.1f;   // the pillow eats the highs
static constexpr double kKickStrikeRho    = 0.12;   // the beater hits near the centre
static constexpr double kKickBodyLevel    = 0.85;   // the beater's long push leaves more headroom than the old burst

// ---- Kick beater ----
//
// The beater is simulated against the head at each stroke, and the force it puts on the head (not a
// fixed-shape burst) is what drives the drum. A mass (the beater with its share of the pedal, ~0.08
// kg) arrives at the stroke's speed and presses into the head through its face, a nonlinear spring
// with losses:
//
//     F = K d^p (1 + lambda d')          d = the face's compression (beater minus head, > 0)
//
//   felt          soft and lossy, and it stiffens as it is crushed (p ~ 2.5, as piano-hammer felt):
//                 a long contact that shortens with force, so a hard stroke grows its own slap;
//   hard plastic  a solid face, Hertz contact (p = 1.5), far stiffer: a short, bright click.
//
// The head gives way under it: its m = 0 modes at the beater's radius, the (0,1) as the pair it forms
// with the front head (see coupleHeads), each with its modal mass (sigma pi a^2 J1(j0n)^2) and
// frequency from the same knobs as the sound. That is what makes the contact longer on a slack,
// heavy head and shorter on a tight one, and why the beater leaves at all.
//
// The whole contact (a few ms) is integrated at the strike, 4x oversampled; the force becomes the
// burst. Its area is the impulse the beater delivered, so the drum's low end follows momentum, and
// its spectrum sets the head's upper modes (the residual): the slap comes out of the contact rather
// than a noise burst.
//
// PROVENANCE: the equations are standard (Stulov / Hunt-Crossley hammer contact on a modal
// membrane). The masses, speeds, face stiffnesses and losses are estimates, marked.

static constexpr double kBeaterMass     = 0.08;    // kg at the face: head, shaft and pedal referred to it (estimate)
static constexpr double kBeaterSpeedMax = 4.5;     // m/s at velocity 1 (estimate)
static constexpr double kHeadSigma      = kHeadFilmSigma;
static constexpr double kHeadEh         = 1.1e6;   // N/m: Mylar, E 4.5 GPa x 0.25 mm (scales with the film)
static constexpr double kBeaterHeadTopHz = 1500.0;  // head modes simulated under the beater
static constexpr double kBeaterFaceRadius = 0.02;  // m: the face's contact patch (estimate)
static constexpr double kBeaterApproach   = 0.5e-3; // m: the simulation starts this far out (the air needs it)
// The air under the face (estimates): what stays trapped when it meets the head (a flat face's
// texture; a felt dome's hollow), and what escapes regardless (felt is porous; plastic barely).
static constexpr double kAirFaceVolFlat = 0.05e-6, kAirFaceVolFelt = 2.0e-6;   // m^3
static constexpr double kAirLeakFlat    = 2.0e-7,  kAirLeakFelt    = 3.0e-4;   // m^2
// Air radiation, dQ/dt -> pressure at 1 m: a monopole, rho / (4 pi r).
static constexpr double kAirRadiation   = kRhoAir / (4.0 * M_PI * kListenR);
static constexpr double kKickMicCloseGain = 20.0;   // 1 m / 5 cm: the near-field lift at Kick Mic = 1
// faces (estimates: felt in piano-hammer felt's range, hard plastic as Hertz on a ~2 cm face). The
// head's stretching, not the face, sets most of the contact: ~10 ms at full strength to ~15 ms
// soft, in line with measured stick-on-head contacts of 5-10 ms for a lighter striker.
static constexpr double kFeltK = 2.0e9, kFeltP = 2.5, kFeltLambda = 0.6;      // N/m^p, s/m
static constexpr double kHardK = 6.0e8, kHardP = 1.5, kHardLambda = 0.15;
static constexpr double kBeaterRefImpulse = kBeaterMass * kBeaterSpeedMax * 1.6;   // full felt stroke ~ area 1

static void simulateBeater(DrumKitState* st, Module* module) {
    const double sr = st->sampleRate;
    const KickSpec spec = kickTuned(module, st->drum);
    const HeadType head = headType(module);
    const double a = (st->drum == DrumKick2 ? 10.0 : 11.0) * 0.0254;
    const double sigma = kHeadSigma / (head.fMul * head.fMul);   // fMul = 1/sqrt(mass / coated)
    const double headMass = sigma * M_PI * a * a;
    Membrane::CoupledMode pair[2];
    Membrane::coupleHeads(spec.reso, kKickResonantMass, spec.airSpring, pair);

    // the head at the beater: m = 0 modes, the (0,1) split into the air-coupled pair
    // up to kBeaterHeadTopHz: the contact is several ms long, so the head above that only
    // shaves the start (checked: 6 kHz changes the result by < 1 dB anywhere)
    struct HM { double w, m, phi, g; };   // g: the mode's slope energy, int |grad phi|^2 / (pi a^2)
    static constexpr int kHM = 128;
    HM hm[kHM + 1 + kMembraneIndexCount];
    for (int k = 0; k < kMembraneIndexCount; ++k) st->beaterSimOf[k] = -1;
    double kJ0[kHM];
    int nModes = 0;
    for (int n = 0; n < kHM; ++n) {
        // zeros of J0: McMahon's expansion, then two Newton steps (J0' = -J1)
        double j = (n + 0.75) * M_PI;
        j += 1.0 / (8.0 * j) - 31.0 / (384.0 * j * j * j);
        if (n == 0) j = 2.404825557695773;
        for (int it = 0; it < 2; ++it) j += std::cyl_bessel_j(0.0, j) / std::cyl_bessel_j(1.0, j);
        kJ0[n] = j;
        if (spec.f0 * j / 2.404825557695773 > kBeaterHeadTopHz) break;
        ++nModes;
    }
    int nm = 0;
    for (int n = 0; n < nModes; ++n) {
        const double J1 = std::cyl_bessel_j(1.0, kJ0[n]);
        const double J1sq = J1 * J1;
        const double M = headMass * J1sq;
        const double phi = std::cyl_bessel_j(0.0, kJ0[n] * kKickStrikeRho);
        if (n == 0) {
            for (int i = 0; i < 2; ++i) {
                const double b2 = std::max(1e-3, pair[i].b * pair[i].b);   // the batter's share of the pair mode
                hm[nm++] = { 2.0 * M_PI * spec.f0 * pair[i].ratio, M / b2, phi, kJ0[0] * kJ0[0] * J1sq / (a * a) };
            }
        } else {
            hm[nm++] = { 2.0 * M_PI * spec.f0 * kJ0[n] / kJ0[0], M, phi, kJ0[n] * kJ0[n] * J1sq / (a * a) };
        }
    }
    // and the m >= 1 modes the off-centre stroke drives (their cos twins, phi = J_m(j rho)): they
    // stiffen with the stretch as the rest do, so they give back to the beater too
    const int nm0 = nm;
    for (int k = 1; k < kMembraneIndexCount && nm < kHM + 1 + kMembraneIndexCount; ++k) {
        const MembraneModeIndex& mi = kMembraneIndex[k];
        if (mi.m == 0) continue;
        const double f = spec.f0 * mi.j / kJ0[0];
        if (f > kBeaterHeadTopHz) continue;
        const double Jn = std::cyl_bessel_j(mi.m + 1, mi.j);
        const double M = headMass * Jn * Jn / 2.0;   // int (J_m cos m theta)^2 = pi a^2 J_{m+1}^2 / 2
        const double phi = std::cyl_bessel_j(mi.m, mi.j * kKickStrikeRho);
        st->beaterSimOf[k] = nm;
        hm[nm++] = { 2.0 * M_PI * f, M, phi, mi.j * mi.j * Jn * Jn / (2.0 * a * a) };
    }
    (void)nm0;

    // the face, felt -> hard plastic
    const double hard = (double)st->kickBeater;
    const double K   = std::exp(std::log(kFeltK) + (std::log(kHardK) - std::log(kFeltK)) * hard);
    const double P   = kFeltP + (kHardP - kFeltP) * hard;
    const double lam = kFeltLambda + (kHardLambda - kFeltLambda) * hard;

    // Stretching: a hard stroke pushes a kick head centimetres, and the film's tension rises with
    // its mean squared slope (Berger): T = T0 (1 + s), s = E h / (2 T0 (1 - nu)) <|grad w|^2>. All
    // its modes stiffen together, which, far more than the felt, is what throws the beater back.
    const double T0 = sigma * std::pow(2.0 * M_PI * spec.f0 * a / kJ0[0], 2.0);
    const double Eh = kHeadEh * sigma / kHeadSigma;
    const double stretch = Eh / (2.0 * T0 * (1.0 - 0.38));
    // The patch under the face: the film there and the air on it (~0.6 g), the head's response above
    // the simulated modes, as a local mass held to them at the cutoff (the usual correction for a
    // truncated modal series), losing its motion as waves (2 pi b sigma c). The face meets this mass
    // first: a brief collision whose length the face sets (a hard face a few hundredths of a ms, a
    // broadband click; felt a few tenths, a soft knock) before the long push.
    const double b  = kBeaterFaceRadius;
    const double mp = sigma * M_PI * b * b + 8.0 / 3.0 * 1.2 * b * b * b;
    const double kc0 = mp * std::pow(2.0 * M_PI * kBeaterHeadTopHz, 2.0);
    const double zc  = 2.0 * M_PI * b * std::sqrt(T0 * sigma);
    const int    os = 8;
    const double dt = 1.0 / (sr * os);
    double v = kBeaterSpeedMax * (double)st->velAmp;   // beater speed, towards the head
    double y = -kBeaterApproach;                        // the face starts just short of the head
    double z = 0.0, zv = 0.0;                           // the patch

    // The air under the face. A flat face closing on the film traps a thin disc of air that has to
    // leave through the ring between them; as the ring closes it is squeezed and escapes as a jet
    // (the same physics as the hi-hat's air pocket, HatAir.hpp): a sharp click, and a pop of inrush
    // as the face leaves. A felt face is domed and porous: its air mostly gets out through the felt.
    const double faceArea = M_PI * b * b;
    const double airVol   = kAirFaceVolFlat + (kAirFaceVolFelt - kAirFaceVolFlat) * (1.0 - hard);
    const double airLeak  = kAirLeakFlat * std::pow(kAirLeakFelt / kAirLeakFlat, 1.0 - hard);   // m^2
    const double slitPer  = 0.6 * 2.0 * M_PI * b;
    double airP = 0.0, airQ = faceArea * v, airAcc = 0.0;   // in steady outflow as it arrives
    double patchAcc = 0.0;
    {
        const double slit = slitPer * kBeaterApproach + airLeak;
        const double u = airQ / slit;
        airP = 0.5 * 1.2 * u * u;
    }
    double x[kHM + 1 + kMembraneIndexCount] = {}, xv[kHM + 1 + kMembraneIndexCount] = {};
    double acc = 0.0, accC = 0.0, area = 0.0, prevD = 0.0;
    int out = 0, sub = 0;
    bool touched = false;
    while (out < DrumKitState::kBeaterMax) {
        double w = 0.0, wv = 0.0;
        for (int k = 0; k < nm; ++k) { w += hm[k].phi * x[k]; wv += hm[k].phi * xv[k]; }
        const double d = y - z;
        double F = 0.0;
        if (d > 0.0) {
            const double dd = (d - prevD) / dt;
            F = std::max(0.0, K * std::pow(d, P) * (1.0 + lam * dd));
            touched = true;
        }
        prevD = std::max(0.0, d);
        double grad = 0.0;
        for (int k = 0; k < nm; ++k) grad += hm[k].g * x[k] * x[k];
        const double tens = 1.0 + stretch * grad;
        const double Fc = kc0 * tens * (z - w) + zc * (zv - wv);   // patch -> the rest of the head
        // semi-implicit Euler: the beater, the patch, then the head modes
        v -= F / kBeaterMass * dt;
        y += v * dt;
        const double zacc = (F - Fc) / mp;
        patchAcc += faceArea * zacc;   // the patch's volume acceleration
        zv += zacc * dt;
        z  += zv * dt;
        for (int k = 0; k < nm; ++k) {
            xv[k] += (Fc * hm[k].phi / hm[k].m - hm[k].w * hm[k].w * tens * x[k]) * dt;
            x[k]  += xv[k] * dt;
        }
        acc += F;
        accC += Fc;
        // the air: V = trapped volume + face area x gap; Q through the ring (Bernoulli), implicit
        {
            const double gap = std::max(0.0, z - y);
            const double V   = airVol + faceArea * gap;
            const double dV  = -(v - zv) * faceArea * (gap > 0.0 ? 1.0 : 0.0) * dt;
            const double slit = slitPer * gap + airLeak;
            // the air in the ring has mass (inertance rho l / S, l ~ the face's half radius): its flow
            // cannot stop the instant the face lands (as a massless Bernoulli jet would, in one step).
            // Q implicit against the jet's loss; then the trapped air's pressure, adiabatic at its
            // absolute pressure (never below vacuum).
            const double l  = 0.5 * b;
            const double c1 = dt * slit / (1.2 * l);
            const double c2 = dt / (2.0 * l * slit);
            // and viscosity: a slit a fraction of a millimetre high is a Poiseuille channel, its
            // resistance 12 mu l / (w h^3) (w the ring's length, h the gap): it damps the trapped
            // air's ringing to a thud, as felt and the head's own rough surface do
            const double hg = std::max(gap, 1e-5);
            const double Rv = 12.0 * 1.8e-5 * l / (2.0 * M_PI * b * hg * hg * hg);
            const double den = 1.0 + c1 * Rv;
            const double R  = (airQ + c1 * airP) / den;
            const double c2v = c2 / den;
            const double Q  = (R >= 0.0 ? 1.0 : -1.0) * (-1.0 + std::sqrt(1.0 + 4.0 * c2v * std::fabs(R))) / (2.0 * c2v);
            const double Kp = 1.4 * std::max(0.0, 1.013e5 + airP) / V;
            airP = std::max(-0.99 * 1.013e5, airP - Kp * (dV + Q * dt));
            airAcc += (Q - airQ) / dt;
            airQ = Q;
        }
        if (++sub == os) {
            st->beaterAir[out]   = (float)(airAcc / os * kAirRadiation);
            st->beaterPatch[out] = (float)(patchAcc / os * kAirRadiation);
            airAcc = patchAcc = 0.0;
            st->beaterFc[out] = (float)(accC / os);
            st->beaterF[out++] = (float)(acc / os);
            area += acc / os;
            acc = accC = 0.0; sub = 0;
            // the beater has left the head (and a few ms more for the inrush to settle)
            if (touched && d <= 0.0 && v < 0.0 && z - y > 0.003) break;
        }
    }
    // what each mode is left with (at rest tension: the stretch has relaxed)
    st->beaterModes = std::min(nm, DrumKitState::kBeaterModesMax);
    for (int k = 0; k < st->beaterModes; ++k)
        st->beaterModeE[k] = 0.5 * hm[k].m * (xv[k] * xv[k] + hm[k].w * hm[k].w * x[k] * x[k]);
    // to the burst's units: the impulse against a full felt stroke's, as the Hann burst's area was
    const double J = area / sr;   // N s
    st->beaterJ = J;
    const double scale = (area > 0.0) ? (J / kBeaterRefImpulse) / area : 0.0;
    for (int i = 0; i < out; ++i) { st->beaterF[i] = (float)(st->beaterF[i] * scale); st->beaterFc[i] = (float)(st->beaterFc[i] * scale); }
    st->beaterLen  = std::max(1, out);
    st->beaterArea = area * scale;
    st->beaterHfLo = -1.0;
    st->strikeLen  = st->beaterLen;
}

static void renderKick(DrumKitState* st, Module* module, float level, float* outL, float* outR, uint32_t count) {
    const double   sr   = st->sampleRate;
    const KickSpec spec = kickTuned(module, st->drum);
    const float    tilt = (float)(kKickDampTilt + headType(module).tiltAdd);

    Membrane::CoupledMode pair[2];
    Membrane::coupleHeads(spec.reso, kKickResonantMass, spec.airSpring, pair);
    // Mode 0 moves both heads together (air barely compressed); mode 1 pumps air through the port.
    const double pairDamp[2] = { 1.0, kKickPortLoss };
    const double bodyEnergy = fillHeadModes(st, kKickStrikeRho, pair, pairDamp, kKickMonopoleGain, kKickAxisymDamp,
                                            kKickHigherMonopole);
    {
        const HeadGeom geom = { (st->drum == DrumKick2 ? 10.0 : 11.0) * 0.0254, 0.40,
                                kHeadSigma / (headType(module).fMul * headType(module).fMul) };
        headPressureGain(st, pair, spec.f0, spec.t60, (double)tilt, bodyEnergy, geom, kBeaterRefImpulse,
                         kKickBodyLevel * kOutScale);
    }
    // the beater's air and patch are in pascals at 1 m: to output units, against the voice's gain
    const float airScale = (st->physGain > 0.0f) ? (float)kPaToOut / st->physGain : 0.0f;
    st->bank.setMaterial(st->bodyMaterial);
    st->bank.invalidate();
    st->bank.setModeCount(st->bodyMaterial.count);
    st->bank.setDecayT60((float)spec.t60);
    st->bank.setDampTilt(tilt);
    st->bank.setBrightness(0.0f);

    const double pairT60 = spec.t60 * kKickAxisymDamp * std::pow(pair[0].ratio, -(double)tilt);
    const double bendTau = pairT60 / (2.0 * kLn1000);
    const double bend    = spec.bend * (double)st->velAmp * (double)st->velAmp;

    const float    bodyGain = (float)(kKickBodyLevel * kOutScale) * level * kModalPanComp;
    setupShellRing(st, st->drum == DrumKick2 ? 10.0 : 11.0, 0.0);   // 20" / 22" maple
    const float    shellGain = (float)(kShellLevel * kKickBodyLevel * kOutScale) * level;

    BiquadBP residBP[DrumKitState::kResidualBands];
    double   residGain[DrumKitState::kResidualBands], residTau[DrumKitState::kResidualBands];
    const int nr = setupResidual(st, spec.f0, bodyEnergy, spec.t60, (double)tilt, residBP, residGain, residTau);
    const double residScale = kKickBodyLevel * kOutScale * (double)level;
    const double contactSec = (double)st->strikeLen / sr;
    // Kick Mic: the beater's own sources (the air jet, the patch under the face) are small and local,
    // so they fall off as 1/r right down to the mic, while the head's boom comes from a 0.24 m^2
    // surface whose sound barely grows closer than its own size. A mic at the beater (5 cm) against
    // the room (~1 m) lifts them ~26 dB: the click of a close-miked kick. The patch's radiation is
    // already in the head's sound at a distance, so only the near-field excess of it is added.
    const float micGain = (float)std::pow(kKickMicCloseGain, (double)module->getParamValue(DrumKitParamItemKickMic));

    float ex[kModalSubBlock], bL[kModalSubBlock], bR[kModalSubBlock];
    double t = (double)st->agePos / sr;

    for (uint32_t base = 0; base < count; base += kModalSubBlock) {
        const int n = (int)std::min<uint32_t>(kModalSubBlock, count - base);
        const double tMid = ((double)st->agePos + 0.5 * n) / sr;
        st->bank.setFundamental((float)(spec.f0 * (1.0 + bend * std::exp(-tMid / bendTau))));

        renderStrike(st, ex, n);
        st->bank.processBlock(ex, bL, bR, n);

        for (int i = 0; i < n; ++i) {
            t = (double)st->agePos / sr;
            // the slap is the beater's own contact, through the head's upper modes, and the air it
            // squeezes from under its face (simulateBeater)
            float hit = (float)(renderResidual(st, nr, residBP, residGain, residTau, t, contactSec) * residScale);
            if (st->agePos < (uint64_t)st->beaterLen)
                hit += (st->beaterAir[st->agePos] * micGain + st->beaterPatch[st->agePos] * (micGain - 1.0f)) * level * airScale;
            const float shell = st->shellRing.tick(0.5f * (bL[i] + bR[i])) * shellGain;
            outL[base + i] = bL[i] * bodyGain + hit + shell;
            outR[base + i] = bR[i] * bodyGain + hit + shell;
            st->agePos++;
        }
    }

    if (st->strikePos < 0 && t > 0.1 && st->bank.isSilent(headSilence(st))) { st->playing = false; }
}

// ---- Hand drums: congas, bongos, timbales ----
//
// Single-headed drums open at the bottom (see fillSingleHeadModes): the head's own modes, the
// residual above them, and the tension-modulation bend the toms have. What tells them apart:
//
//   congas    tall staves, rawhide-like heads (high-frequency loss: a steep damping tilt), played
//             with the fingers near the edge, so the m >= 1 modes carry the tone. The mute is the
//             open conga with the hand left on the head: everything dies within ~0.1 s;
//   bongos    small and tight, the same hand on a smaller head: higher, shorter, snappier;
//   timbales  thin plastic heads on metal shells, played with sticks: a longer ring, a gentler
//             tilt, and the shell itself rings (a handful of inharmonic shell modes on wireBank).
//
// Each family's Tune knob is head tension, moving its drums together and keeping their sizes'
// interval. The ranges put typical tunings' open tones (the (1,1) mode, ~1.59 f0) at: tumba
// ~150-220 Hz, conga ~215-320, hembra ~350-510, macho ~490-720, timbales ~270-510 (set by ear).

struct HandDrumSpec {
    double f0Lo, f0Hi;      // batter (0,1) in vacuo across the Tune knob, Hz
    double rho;             // strike radius
    double ringScale;       // T60 relative to Hand Ring's
    float  tilt;            // damping tilt
    double monopoleGain;
    double axisymDamp;
    double bend;            // fractional pitch rise of a full stroke
    double level;
    double shellHz;         // 0 = no shell ring (timbales only)
};

static inline HandDrumSpec handDrumSpec(DrumVoiceType drum) {
    switch (drum) {
        //                                 f0 range      rho   ring  tilt  mono  axis  bend   level shell
        case DrumCongaLow:    return {  95.0, 140.0,  0.82,  1.3,  1.0f, 2.0,  0.3,  0.03,  0.47,    0.0 };
        case DrumCongaMute:   return { 135.0, 200.0,  0.78,  0.08, 1.6f, 2.0,  0.3,  0.02,  0.85,    0.0 };
        case DrumBongoLow:    return { 220.0, 320.0,  0.88,  0.7,  0.9f, 1.6,  0.35, 0.04,  0.65,    0.0 };
        case DrumBongoHigh:   return { 310.0, 450.0,  0.88,  0.6,  0.9f, 1.6,  0.35, 0.04,  0.72,    0.0 };
        case DrumTimbaleLow:  return { 170.0, 250.0,  0.60,  1.4,  0.5f, 2.0,  0.4,  0.05,  0.33,  950.0 };
        case DrumTimbaleHigh: return { 220.0, 320.0,  0.60,  1.3,  0.5f, 2.0,  0.4,  0.05,  0.33, 1080.0 };
        default:              return { 135.0, 200.0,  0.82,  1.2,  1.0f, 2.0,  0.3,  0.03,  0.63,    0.0 };   // conga
    }
}

static inline bool isHandDrum(DrumVoiceType d) {
    return d == DrumCongaLow || d == DrumCongaHigh || d == DrumCongaMute
        || d == DrumBongoLow || d == DrumBongoHigh || d == DrumTimbaleLow || d == DrumTimbaleHigh;
}

static inline DrumKitParamItem handTuneParam(DrumVoiceType d) {
    if (d == DrumBongoLow || d == DrumBongoHigh)     return DrumKitParamItemBongoTune;
    if (d == DrumTimbaleLow || d == DrumTimbaleHigh) return DrumKitParamItemTimbaleTune;
    return DrumKitParamItemCongaTune;
}

// A thin metal shell's ring modes, relative to its lowest. APPROXIMATE: the shape of the series
// (inharmonic, rising a little faster than linear) is a cylindrical shell's, but the values and
// amplitudes are set by ear, pending measurements of a real timbale.
static constexpr ModalMode kTimbaleShellModes[] = {
    { 1.00f, 1.00f, 1.0f }, { 1.47f, 0.80f, 1.0f }, { 2.09f, 0.60f, 1.0f },
    { 2.81f, 0.45f, 1.0f }, { 3.62f, 0.30f, 1.0f }, { 4.55f, 0.20f, 1.0f },
};
static constexpr int    kTimbaleShellCount = (int)(sizeof(kTimbaleShellModes) / sizeof(kTimbaleShellModes[0]));
static constexpr double kTimbaleShellLevel = 0.12;   // against the head (set by ear)
static constexpr double kTimbaleShellT60   = 1.4;    // at Hand Ring's centre

static void renderHandDrum(DrumKitState* st, Module* module, float level,
                           float* outL, float* outR, uint32_t count) {
    const double       sr   = st->sampleRate;
    const HandDrumSpec spec = handDrumSpec(st->drum);

    // --- controls ---
    const double f0       = mapExp(module->getParamValue(handTuneParam(st->drum)), spec.f0Lo, spec.f0Hi);
    const float  ringKnob = module->getParamValue(DrumKitParamItemHandRing);
    const double t60      = mapExp(ringKnob, 0.3, 2.5) * spec.ringScale;

    // --- head ---
    const double bodyEnergy = fillSingleHeadModes(st, spec.rho, spec.monopoleGain, spec.axisymDamp);
    st->bank.setMaterial(st->bodyMaterial);
    st->bank.invalidate();
    st->bank.setModeCount(st->bodyMaterial.count);
    st->bank.setDecayT60((float)t60);
    st->bank.setDampTilt(spec.tilt);
    st->bank.setBrightness(0.0f);

    // --- shell (timbales) ---
    const bool shell = spec.shellHz > 0.0;
    if (shell) {
        std::copy(std::begin(kTimbaleShellModes), std::end(kTimbaleShellModes), st->shellModes);
        st->shellMaterial.count = kTimbaleShellCount;
        st->wireBank.setMaterial(st->shellMaterial);
        st->wireBank.invalidate();
        st->wireBank.setModeCount(kTimbaleShellCount);
        st->wireBank.setDecayT60((float)(kTimbaleShellT60 * mapExp(ringKnob, 0.5, 2.0)));
        st->wireBank.setDampTilt(0.3f);
        st->wireBank.setBrightness(0.0f);
        st->wireBank.setFundamental((float)spec.shellHz);
    }

    // Bend as the toms': the (1,1) carries the pitch here, so follow its decay.
    const double pitchT60 = t60 * std::pow(kMembraneIndex[1].j / kMembraneIndex[0].j, -(double)spec.tilt);
    const double bendTau  = pitchT60 / (2.0 * kLn1000);
    const double bend     = spec.bend * (double)st->velAmp * (double)st->velAmp;

    const float  bodyGain  = (float)(spec.level * kOutScale) * level * kModalPanComp;
    const float  shellGain = (float)(spec.level * kTimbaleShellLevel * kOutScale) * level * kModalPanComp;

    BiquadBP residBP[DrumKitState::kResidualBands];
    double   residGain[DrumKitState::kResidualBands], residTau[DrumKitState::kResidualBands];
    const int    nr         = setupResidual(st, f0, bodyEnergy, t60, (double)spec.tilt, residBP, residGain, residTau);
    const double residScale = spec.level * kOutScale * (double)level;
    const double contactSec = (double)st->strikeLen / sr;

    float ex[kModalSubBlock], bL[kModalSubBlock], bR[kModalSubBlock], sL[kModalSubBlock], sR[kModalSubBlock];
    double t = (double)st->agePos / sr;

    for (uint32_t base = 0; base < count; base += kModalSubBlock) {
        const int n = (int)std::min<uint32_t>(kModalSubBlock, count - base);
        const double tMid = ((double)st->agePos + 0.5 * n) / sr;
        st->bank.setFundamental((float)(f0 * (1.0 + bend * std::exp(-tMid / bendTau))));

        renderStrike(st, ex, n);
        st->bank.processBlock(ex, bL, bR, n);
        if (shell) st->wireBank.processBlock(ex, sL, sR, n);

        for (int i = 0; i < n; ++i) {
            t = (double)st->agePos / sr;
            const float hit = (float)(renderResidual(st, nr, residBP, residGain, residTau, t, contactSec) * residScale);
            float l = bL[i] * bodyGain + hit, r = bR[i] * bodyGain + hit;
            if (shell) { l += sL[i] * shellGain; r += sR[i] * shellGain; }
            outL[base + i] = l;
            outR[base + i] = r;
            st->agePos++;
        }
    }

    if (st->strikePos < 0 && t > 0.05 && st->bank.isSilent(kModalSilence)
        && (!shell || st->wireBank.isSilent(kModalSilence))) {
        st->playing = false;
    }
}

// ---- Percussion: cowbell, agogo, claves, wood blocks, triangle ----
//
// Struck idiophones: a mode table rung by the strike burst, no head and no residual (their modes
// are sparse enough to hold in the bank). Perc Tune scales all their sizes together (+-5
// semitones), Perc Decay their ring (x0.5 .. x2).
//
//   cowbell, agogo  a bent-sheet bell and a cone bell: two strong low modes about a fifth apart,
//                   the cowbell's "clank", then weaker inharmonic ones. APPROXIMATE, set by ear
//                   pending measurement; the agogo bells use the same series, smaller and freer;
//   claves          a hardwood rod: the free-free bar (ModalMaterials kBarModes), but held so that
//                   only its first mode really rings, and wood kills the rest;
//   wood blocks     a slotted hollow block: one strong cavity-coupled mode and a few weak ones,
//                   very short. APPROXIMATE, set by ear;
//   triangle        a bent steel rod: free-free bar ratios (bL = (2n+1) pi / 2 beyond the first
//                   few roots) out to ~15 kHz, each split into a close pair (the rod bends in and
//                   out of its plane at almost the same frequency, which is the shimmer). A thin
//                   rod radiates its low modes poorly (it is far smaller than their wavelength), so
//                   amplitude rises up the series, as sqrt(ratio) (set by ear): the 180 Hz
//                   fundamental is barely there, and the sound is its 1-10 kHz partials. The mute is the hand closing on it, and chokes an open triangle.

struct PercSpec {
    const ModalMode* modes;   // null = the triangle, generated
    int              count;
    double           f0;      // Hz at Perc Tune centre
    double           t60;     // s at Perc Decay centre
    float            tilt;
    double           level;
};

static constexpr ModalMode kCowbellModes[] = {
    { 1.00f, 1.00f, 1.0f }, { 1.50f, 0.90f, 1.0f }, { 2.07f, 0.35f, 1.0f },
    { 2.62f, 0.30f, 1.0f }, { 3.30f, 0.20f, 1.0f }, { 4.25f, 0.15f, 1.0f }, { 5.50f, 0.10f, 1.0f },
};
static constexpr ModalMode kClavesModes[] = {
    { 1.0000f, 1.00f, 1.0f }, { 2.7565f, 0.15f, 1.0f }, { 5.4039f, 0.05f, 1.0f },
};
static constexpr ModalMode kWoodBlockModes[] = {
    { 1.00f, 1.00f, 1.0f }, { 1.92f, 0.35f, 1.0f }, { 2.85f, 0.25f, 1.0f }, { 3.90f, 0.15f, 1.0f },
};
#define PERC_TABLE(t) t, (int)(sizeof(t) / sizeof(t[0]))

static inline PercSpec percSpec(DrumVoiceType drum) {
    switch (drum) {
        //                                              f0      t60    tilt   level
        case DrumAgogoHigh:     return { PERC_TABLE(kCowbellModes),   1000.0, 0.90,  0.5f,  0.30 };
        case DrumAgogoLow:      return { PERC_TABLE(kCowbellModes),    760.0, 1.00,  0.5f,  0.30 };
        case DrumClaves:        return { PERC_TABLE(kClavesModes),    2500.0, 0.25,  1.5f,  0.55 };
        case DrumWoodBlockHigh: return { PERC_TABLE(kWoodBlockModes), 1150.0, 0.09,  1.2f,  0.52 };
        case DrumWoodBlockLow:  return { PERC_TABLE(kWoodBlockModes),  820.0, 0.10,  1.2f,  0.52 };
        case DrumTriangleOpen:  return { nullptr, 0,                    180.0, 4.00,  0.15f, 0.22 };
        case DrumTriangleMute:  return { nullptr, 0,                    180.0, 0.12,  0.15f, 0.22 };
        default:                return { PERC_TABLE(kCowbellModes),    560.0, 0.35,  0.6f,  0.38 };   // cowbell
    }
}
#undef PERC_TABLE

static inline bool isPerc(DrumVoiceType d) {
    return d == DrumCowbell || d == DrumAgogoHigh || d == DrumAgogoLow || d == DrumClaves
        || d == DrumWoodBlockHigh || d == DrumWoodBlockLow || d == DrumTriangleMute || d == DrumTriangleOpen;
}

static constexpr double kTriangleSplit    = 0.004;   // in/out-of-plane pair, fractional (set by ear)
static constexpr double kTriangleTopRatio = 85.0;    // ~15 kHz at the centre tuning
static constexpr double kTriangleChokeTau = 0.03;    // s

// The triangle's table: free-free bar roots, each mode as a close pair. Returns the mode count.
static int fillTriangleModes(ModalMode* out, int maxModes) {
    static constexpr double kRoots[] = { 4.73004, 7.85320, 10.99561, 14.13717 };
    int n = 0;
    for (int k = 0; n + 2 <= maxModes; ++k) {
        const double bl    = (k < 4) ? kRoots[k] : (2.0 * k + 3.0) * M_PI / 2.0;
        const double ratio = (bl / kRoots[0]) * (bl / kRoots[0]);
        if (ratio > kTriangleTopRatio) break;
        const float amp = (float)std::sqrt(ratio);   // radiation rising with frequency
        out[n++] = { (float)(ratio * (1.0 - kTriangleSplit)), amp, 1.0f };
        out[n++] = { (float)(ratio * (1.0 + kTriangleSplit)), amp, 1.0f };
    }
    return n;
}

static void renderPerc(DrumKitState* st, Module* module, float level,
                       float* outL, float* outR, uint32_t count) {
    const PercSpec spec  = percSpec(st->drum);
    const double   tune  = mapExp(module->getParamValue(DrumKitParamItemPercTune), 0.7491535, 1.3348399);  // +-5 st
    const double   decay = mapExp(module->getParamValue(DrumKitParamItemPercDecay), 0.5, 2.0);

    int nb;
    if (spec.modes) {
        nb = std::min(spec.count, ModalBank::kMaxModes);
        std::copy(spec.modes, spec.modes + nb, st->bodyModes);
    } else {
        nb = fillTriangleModes(st->bodyModes, ModalBank::kMaxModes);
    }
    st->bodyMaterial.count = nb;
    st->bank.setMaterial(st->bodyMaterial);
    st->bank.invalidate();
    st->bank.setModeCount(nb);
    st->bank.setFundamental((float)(spec.f0 * tune));
    st->bank.setDecayT60((float)(spec.t60 * decay));
    st->bank.setDampTilt(spec.tilt);
    st->bank.setBrightness(0.0f);

    const float gain = (float)(spec.level * kOutScale) * level * kModalPanComp;
    const float chokePerSample = (float)std::exp(-1.0 / (st->sampleRate * kTriangleChokeTau));
    float ex[kModalSubBlock], bL[kModalSubBlock], bR[kModalSubBlock];

    for (uint32_t base = 0; base < count; base += kModalSubBlock) {
        const int n = (int)std::min<uint32_t>(kModalSubBlock, count - base);
        renderStrike(st, ex, n);
        st->bank.processBlock(ex, bL, bR, n);
        for (int i = 0; i < n; ++i) {
            if (st->choked) st->chokeGain *= chokePerSample;
            outL[base + i] = bL[i] * gain * st->chokeGain;
            outR[base + i] = bR[i] * gain * st->chokeGain;
        }
        st->agePos += (uint64_t)n;
    }

    if (st->strikePos < 0 && (st->bank.isSilent(kModalSilence) || (st->choked && st->chokeGain < 1.0e-4f))) {
        st->playing = false;
    }
}

// ---- Cymbals: crashes, ride and hi-hats ----
//
// Plate models (Cymbal.hpp); the knobs are physical quantities:
//
//   crashes  Crash 1 / Crash 2 Size (each cymbal's diameter), Thin (thickness: thinner cymbals
//            swing further for the same hit, so they bloom into a wash sooner), Decay (the
//            bronze's loss factor), Stroke (stick shoulder on the edge, the crash, through to the
//            tip on the bow, a ride-like ping). The two are different cymbals, not one cymbal at
//            two sizes: Crash 2 is also thinner and more domed, which lifts its low clang well
//            above Crash 1's;
//   ride     (GM map) a big, heavy cymbal played with the tip on the bow, or on the bell; it
//            shares the crashes' Decay;
//   hats     Size, Thin, and Sizzle: how close the half-open cymbals sit, i.e. how much they
//            chatter. Open never touches; closed is clamped.

static constexpr double kCrashMinInch    = 13.0;    // Crash 1 / 2 Size knobs span 13" .. 22"
static constexpr double kCrashMaxInch    = 22.0;
static constexpr double kCrash1Dome      = 0.07;    // profile rise / radius (set by ear)
static constexpr double kCrash2Dome      = 0.11;
static constexpr double kCrash2Thinner   = 0.9;     // (thinner alone would LOWER its pitch)
static constexpr double kCrashMaxT60     = 6.0;     // felts and stand
static constexpr double kRideInch        = 21.0;
static constexpr double kRideHeavier     = 1.7;     // times the crash thickness
static constexpr double kRideDome        = 0.06;
static constexpr double kRideLonger      = 0.7;     // times the crash loss factor
static constexpr double kRideBowRadius   = 0.62;
static constexpr double kRideBellRadius  = 0.12;
// Resonators per cymbal: every mode in the lower half of the budget is kept, the rest sampled
// (see Cymbal::Config::maxModes). CPU cost goes with the budget; 512 was chosen by ear against
// the bank's full 1024 (about half the cost).
static constexpr int    kCymbalModeBudget = 512;
static constexpr double kHatLoss         = 0.0003;
static constexpr double kHatOpenMaxT60   = 4.0;
static constexpr double kHatHalfMaxT60   = 1.5;
static constexpr double kHatClosedMaxT60 = 0.12;    // clamped together: the "chick"
static constexpr double kHatOpenGap      = 50.0;    // thicknesses: never touches
static constexpr double kHatStrikeRadius = 0.7;     // stick tip on the top cymbal's bow
static constexpr double kHatChokeTau     = 0.006;   // ~6 ms fast-release when a newer hat chokes us
// Output levels, set by ear so full-velocity strokes peak just under full scale.
// Shell model (crashes, open hat): its output is in physical units, so its own levels (set by ear
// so full-velocity strokes peak like the rest of the kit), and its stick (estimates): the crash
// shoulder with the arm behind it, the tip for hats and bow strokes.
static constexpr double kShellHatPressN     = 60.0;   // N: a foot holding the hat closed (estimate)
static constexpr double kShellHatTiltMm     = 0.25;   // the clutch's tilt across the rim (estimate)
static constexpr double kShellShoulderMass  = 0.08;   // kg
static constexpr double kShellShoulderSpeed = 10.0;   // m/s at velocity 1
static constexpr double kShellTipMass       = 0.03;
static constexpr double kShellTipSpeed      = 7.0;

static inline bool isHiHat(DrumVoiceType d) {
    return d == DrumHatOpen || d == DrumHatHalf || d == DrumHatClosed;
}
static inline bool isRide(DrumVoiceType d) { return d == DrumRide || d == DrumRideBell; }
static inline bool isCymbal(DrumVoiceType d) {
    return d == DrumCrash1 || d == DrumCrash2 || isRide(d) || isHiHat(d);
}

// The cymbal's configuration and the stick contact time (velocity 0 -> soft, 1 -> hard) from the
// current knobs.
static void cymbalSetup(Module* module, DrumVoiceType drum, Cymbal::Config& c,
                        double& softSec, double& hardSec) {
    if (isHiHat(drum)) {
        c.hat          = true;
        c.diameterInch = mapLin(module->getParamValue(DrumKitParamItemHatSize), 12.0, 15.0);
        c.thicknessMm  = mapExp(module->getParamValue(DrumKitParamItemHatThin), 1.4, 0.8);
        c.lossFactor   = kHatLoss;
        c.strikeRadius = kHatStrikeRadius;
        c.seed         = 37;
        c.maxModes     = kCymbalModeBudget;
        const double sizzle = (double)module->getParamValue(DrumKitParamItemHatSizzle);
        if (drum == DrumHatOpen)      { c.hatGap = kHatOpenGap;                  c.maxT60 = kHatOpenMaxT60; }
        else if (drum == DrumHatHalf) { c.hatGap = 0.05 + 1.2 * (1.0 - sizzle); c.maxT60 = kHatHalfMaxT60; }
        else                          { c.hatGap = 0.0;                          c.maxT60 = kHatClosedMaxT60; }
        // Stick tip on bronze: a brief, stiff (Hertzian) contact. Hertz puts its length at
        // velocity^(-1/5), so a stroke 10x softer stays on only ~1.6x longer: soft hats are
        // quieter but nearly as bright, not dull (lengths set by ear).
        softSec = 0.00008;
        hardSec = 0.00005;
        return;
    }
    c.maxModes = kCymbalModeBudget;
    const double thick = mapExp(module->getParamValue(DrumKitParamItemCrashThin), 1.2, 0.6);
    const double loss  = mapExp(module->getParamValue(DrumKitParamItemCrashDecay), 0.0006, 0.00009);
    c.hat    = false;
    c.maxT60 = kCrashMaxT60;
    if (isRide(drum)) {
        c.diameterInch = kRideInch;
        c.thicknessMm  = thick * kRideHeavier;
        c.domeRise     = kRideDome;
        c.lossFactor   = loss * kRideLonger;
        c.strikeRadius = (drum == DrumRideBell) ? kRideBellRadius : kRideBowRadius;
        c.seed         = 51;
        softSec        = 0.00008;   // tip on bronze: Hertzian, soft ~1.6x the hard
        hardSec        = 0.00005;
        return;
    }
    const bool   two    = (drum == DrumCrash2);
    const double stroke = (double)module->getParamValue(DrumKitParamItemCrashStroke);
    const float  size   = module->getParamValue(two ? DrumKitParamItemCrashSize2 : DrumKitParamItemCrashSize);
    c.diameterInch = mapLin(size, kCrashMinInch, kCrashMaxInch);
    c.thicknessMm  = thick * (two ? kCrash2Thinner : 1.0);
    c.domeRise     = two ? kCrash2Dome : kCrash1Dome;
    c.lossFactor   = loss;
    c.strikeRadius = 0.95 + (0.6 - 0.95) * stroke;
    c.seed         = two ? 23 : 11;
    // Shoulder on the edge (stroke 0) through tip on the bow (1). Hertzian: a soft stroke stays on
    // ~1.6x as long as a hard one, not several times, so soft crashes are quieter, not muffled.
    softSec        = 0.00016 + (0.00008 - 0.00016) * stroke;
    hardSec        = 0.00010 + (0.00005 - 0.00010) * stroke;
}

// Which cymbals run on the shell model.
static inline bool usesShell(DrumVoiceType d) {
    return isCymbal(d);   // all of them: crashes, ride, and the hi-hat in every pedal position
}

// ---- Hi-hat pedal ----
//
// Once the host sends the hi-hat pedal (MIDI CC 4: 0 open, 127 closed) the hat stops being three
// fixed positions: every hat key strikes one cymbal pair whose rest gap the pedal moves live,
// while it rings. Open: the rims ~15 mm apart (never touching); closing, the gap shrinks in step
// with the pedal (the half-open wash is the last millimetre or so); the last part of the travel
// is the foot pressing the top cymbal down onto the bottom.
// Everything in between comes from the contact model: the wash, a ringing open hat closed by the
// foot (the rims clamp and the ring dies, no choke), and the foot chick itself (the top landing on
// the bottom at the pedal's speed). Without CC 4 the keys keep their fixed positions.
static constexpr double kPedalMeet    = 0.82;   // pedal travel where the rims meet (estimate)
static constexpr double kPedalOpenMm  = 15.0;   // rim gap fully open
static constexpr double kPedalPressMm = 0.8;    // overlap fully pressed: the foot's load (set by ear)
static constexpr double kPedalTau     = 0.003;  // s: the pedal, rod and spring's lag behind the CC
// A foot on the pedal moves the rim at most ~1 m/s (estimate: a fast close from fully open takes
// ~15 ms), whatever the controller does; the gap per unit of pedal travel (open -> touching).
static constexpr double kPedalMaxSpeed   = 1.0;                         // m/s
static constexpr double kPedalGapPerUnit = kPedalOpenMm / kPedalMeet;   // mm per unit of CC
static constexpr double kPedalChickMm = 2.0;    // closing through this gap with no hat ringing: a foot chick
static inline double hatGapForPedal(double p) {
    p = std::max(0.0, std::min(1.0, p));
    if (p >= kPedalMeet) return -kPedalPressMm * (p - kPedalMeet) / (1.0 - kPedalMeet);
    // the rod pulls the top cymbal straight down: its travel follows the pedal's, so a fast foot
    // lands the rims fast (the chick's loudness is the foot's speed)
    return kPedalOpenMm * (kPedalMeet - p) / kPedalMeet;
}
// Pressing past the meeting point clamps the rims all round (see ShellCymbal::setHatClamp): the
// harder the foot, the shorter the ring, down to the closed key's (~0.1 s) at full press. A light
// foot just past touching leaves the loose, sloshy closed sound (set by ear).
static constexpr double kPedalClampT60 = 0.10;
static constexpr float  kHatAirLevel   = (float)(kRhoAir / (4.0 * M_PI * kListenR));   // dQ/dt -> Pa at 1 m (a monopole)
static constexpr double kPedalClamped  = 0.88;   // beyond this the rims cannot part: contacts skipped
static inline double hatClampT60(double p) {
    if (p <= kPedalMeet) return 0.0;
    const double press = std::min(1.0, (p - kPedalMeet) / (1.0 - kPedalMeet));
    return kPedalClampT60 / std::max(1e-3, press * press);
}
// The pedal lives in the kit's shared state (DrumKitShared, below).
static bool hatPedalLive(Module* module);
static double hatPedalTarget(Module* module);
static double hatPedalNow(Module* module);
static void hatMarkLive(Module* module);

// The shell model's configuration from the same knobs (and the Cymbal setup they map to).
static void shellSetup(Module* module, DrumVoiceType drum, const Cymbal::Config& cc, ShellCymbal::Config& c) {
    c.diameterInch = cc.diameterInch;
    c.thicknessMm  = cc.thicknessMm;
    c.domeRise     = cc.domeRise;
    c.lossFactor   = cc.lossFactor;
    c.maxT60       = cc.maxT60;
    c.strikeRadius = cc.strikeRadius;
    c.seed         = cc.seed;
    c.hat          = false;   // the open hat never touches its bottom cymbal: no contact to run
    if (isHiHat(drum)) {
        c.tipMass = kShellTipMass;
        c.maxStickSpeed = kShellTipSpeed;
        // The felts and the contact shape the decay, not a T60 cap: give every pedal position the
        // open hat's cap and let the physics close it down.
        c.maxT60 = kHatOpenMaxT60;
        const double sizzle = (double)module->getParamValue(DrumKitParamItemHatSizzle);
        const bool pedal = hatPedalLive(module);
        if (pedal || drum == DrumHatHalf) {
            // Half-open key: the rims a fraction of a millimetre apart, the clutch's tilt bringing
            // one side to just touching (so no settling is needed: the rest state is untouched),
            // and the foot light. Sizzle: a smaller gap and a looser clutch (the top rocks lower
            // and longer, so it clatters in bursts rather than buzzing). With the pedal, every hat
            // key is this pair, and the pedal sets the gap live (see renderCymbal).
            c.hat = true;
            c.hatTiltMm  = kShellHatTiltMm;
            c.hatGapMm   = pedal ? 0.0 : kShellHatTiltMm + 0.6 * (1.0 - sizzle);
            // Rocking: I = m a^2 / 4 (~0.007 kg m^2 for a 14" top) on the clutch felts' angular
            // stiffness k r^2 (felt ~1e5 N/m at ~2 cm): ~12 Hz, ~30 Hz with the nut cranked down.
            // Lightly damped, so once tipped the cymbal keeps rocking and the rim keeps
            // re-landing: the rapid rattle. Q and stiffness estimates; the range set by ear.
            c.hatLiftHz  = 30.0 + (12.0 - 30.0) * sizzle;
            c.hatTiltHz  = 30.0 + (8.0 - 30.0) * sizzle;
            c.hatClutchQ = 6.0 + (15.0 - 6.0) * sizzle;
        } else if (drum == DrumHatClosed) {
            c.hat = true;
            c.hatPressN = kShellHatPressN;
        }
    } else if (isRide(drum)) {
        c.tipMass = kShellTipMass;          // tip on the bow / bell
        c.maxStickSpeed = kShellTipSpeed;
    } else {
        // Stroke: the shoulder on the edge with the arm behind it (0) to the tip on the bow (1).
        const double stroke = (double)module->getParamValue(DrumKitParamItemCrashStroke);
        c.tipMass       = kShellShoulderMass + (kShellTipMass - kShellShoulderMass) * stroke;
        c.maxStickSpeed = kShellShoulderSpeed + (kShellTipSpeed - kShellShoulderSpeed) * stroke;
    }
}

static void strikeCymbal(DrumKitState* st, Module* module) {
    Cymbal::Config c;
    double softSec, hardSec;
    cymbalSetup(module, st->drum, c, softSec, hardSec);
    const double contact = softSec + (hardSec - softSec) * (double)st->velAmp;
    if (usesShell(st->drum)) {
        ShellCymbal::Config sc;
        shellSetup(module, st->drum, c, sc);
        st->shell.configure(sc);
        if (isHiHat(st->drum) && hatPedalLive(module)) {
            if (st->shell.isQuiet(kShellQuietPa)) {   // a fresh pair: at rest where the foot holds it
                if (!st->footChick) st->pedal = hatPedalNow(module);
                st->pedalMid = st->pedal;
                st->hatAir.setup(st->sampleRate, sc.diameterInch);
                st->shell.setHatGap(hatGapForPedal(st->pedal));
                st->shell.restOnGap();
            }   // a fresh pair: at rest where the foot holds it
            if (st->footChick) return;   // no stick: the pedal's own motion lands the top
        }
        st->shell.strike(st->velAmp, contact);
        return;
    }
    st->cymbal.configure(c);
    st->cymbal.strike(st->velAmp, contact, 1.0);
}
static void renderCymbal(DrumKitState* st, Module* module, float level,
                         float* outL, float* outR, uint32_t count) {
    Cymbal::Config c;
    double softSec, hardSec;
    cymbalSetup(module, st->drum, c, softSec, hardSec);
    const bool shell = usesShell(st->drum);
    if (shell) {
        ShellCymbal::Config sc;
        shellSetup(module, st->drum, c, sc);
        st->shell.configure(sc);        // no-op unless a knob moved
        if (isHiHat(st->drum) && hatPedalLive(module)) {
            // the pedal moves the gap through the block in short steps, lagging the CC by the
            // pedal's own response (independent of the host's block size)
            const double target = hatPedalTarget(module);
            hatMarkLive(module);
            constexpr uint32_t kStep = 16;
            // two lags of half the pedal's time each: the rim accelerates rather than leaping to speed
            const double k = 1.0 - std::exp(-(double)kStep / (0.5 * kPedalTau * st->sampleRate));
            for (uint32_t b = 0; b < count; b += kStep) {
                const uint32_t n = std::min(kStep, count - b);
                // a foot moves the rim at most kPedalMaxSpeed: however fast the CC jumps, the cymbal
                // takes its time to shut (and the air between them is squeezed out at that rate)
                const double maxStep = kPedalMaxSpeed * 1e3 * n / st->sampleRate / kPedalGapPerUnit;
                st->pedalMid += (target - st->pedalMid) * k;
                st->pedal += std::max(-maxStep, std::min(maxStep, (st->pedalMid - st->pedal) * k));
                st->shell.setHatGap(hatGapForPedal(st->pedal));
                st->shell.setHatClamp(hatClampT60(st->pedal), st->pedal > kPedalClamped);
                st->shell.process(outL + b, outR + b, (int)n);
                // the air squeezed out between the cymbals (and drawn back in), centred. Wide open
                // and settled it does nothing: skipped.
                if (hatGapForPedal(st->pedal) > 3.0 && st->hatAir.isQuiet()) { st->hatAir.reset(); continue; }
                double gaps[HatAir::kPoints];
                st->shell.rimGaps(gaps);
                // a pair not yet built reports "far apart" (1 m): no air to squeeze
                const double cav = st->shell.cavityGap();
                if (cav > 0.05) { st->hatAir.reset(); continue; }
                float air[kStep] = {};
                st->hatAir.process(gaps, cav, air, (int)n, kHatAirLevel);
                for (uint32_t i = 0; i < n; ++i) { outL[b + i] += air[i]; outR[b + i] += air[i]; }
            }
        } else {
            st->shell.process(outL, outR, (int)count);
        }
    } else {
        st->cymbal.configure(c);        // no-op unless a knob moved
        st->cymbal.process(outL, outR, (int)count);
    }

    // ShellCymbal's output is pressure at 1 m already (its own physics sets each size and stroke)
    const float gain = (float)kPaToOut * level;
    const float chokePerSample = (float)std::exp(-1.0 / (st->sampleRate * kHatChokeTau));
    for (uint32_t i = 0; i < count; ++i) {
        // Choke: a newer hi-hat (the pedal closing, or another stroke) fast-releases this one.
        if (st->choked) st->chokeGain *= chokePerSample;
        outL[i] *= gain * st->chokeGain;
        outR[i] *= gain * st->chokeGain;
    }
    st->agePos += count;
    const bool quiet = shell ? st->shell.isQuiet(kShellQuietPa) : st->cymbal.isQuiet();
    // a foot chick starts silent: give the pedal time to bring the rims together
    const bool landing = st->footChick && (double)st->agePos < 0.1 * st->sampleRate;
    if ((quiet && !landing) || (st->choked && st->chokeGain < 1.0e-4f)) st->playing = false;
}

// ---- Coupling between the drums ----
//
// In a real kit nothing rings alone. A kick or a tom pushes air at every other drum, and the
// rack toms sit on the kick's shell; every drum is also a resonator waiting to be driven. The
// effect everyone hears is the snare's wires buzzing under the kick and the toms, but the toms
// ring in sympathy too (the "tom ring" drummers tape down), and the kick booms faintly under a
// floor tom.
//
// Each voice is a separate copy of this module, so the coupling runs through state shared by all
// of them (the same object that holds the hi-hat choke):
//
//   sources    every sounding voice adds its output to a bus for its drum (kick, snare, each tom,
//              and everything else together), as the sound pressure it radiates;
//   receivers  the kit's resting drums (snare, the three toms, the kick) as their low modes only,
//              the (0,1) pair each head forms with its resonant head through the air (see
//              coupleHeads), tuned from the same knobs as the struck drums. Each is pushed by the
//              pressure from every OTHER drum; the snare's resonant head moves its own set of
//              wires (SnareWires, the same contact model as a struck snare).
//
// Their sound (the heads' radiation and the wires' buzz) is mixed in by whichever voice runs first
// in each block. The bus is read one host block late (fixed at the largest block seen), a few ms:
// about the time sound takes to cross a kit. When nothing is driving them and they have rung out
// the receivers are skipped, so an idle kit costs nothing.
//
// The coupling is one way (a resting drum does not push back on the one that drove it): a drum's
// sympathetic motion is a small fraction of the driving drum's own, so the reaction is far smaller
// still. Gains set by ear: the buzz under a full-velocity kick sits well below a ghost note.

static constexpr int    kCoupleSrcKick   = 0;
static constexpr int    kCoupleSrcSnare  = 1;
static constexpr int    kCoupleSrcTom    = 2;    // 2, 3, 4: low, mid, high
static constexpr int    kCoupleSrcOther  = 5;    // cymbals, hand drums, percussion
static constexpr int    kCoupleSources   = 6;
static constexpr int    kCoupleReceivers = 5;    // snare, tom low / mid / high, kick (as source indices 1..4, 0)
// Pressure from source s on receiver r (set by ear). Air: all alike. The rack toms also sit on the
// kick's shell (a mount: more of the kick reaches them); cymbals put little low end into the air.
static constexpr float  kCoupleAir       = 1.0f;
static constexpr float  kCoupleKickMount = 1.6f;
static constexpr float  kCoupleCymbals   = 0.3f;
static constexpr double kCoupleDrive     = 6.0e-6; // bus -> head force scale (set by ear)
static constexpr double kCoupleHeadOut   = 0.6;   // receiver head velocity -> output (set by ear)
static constexpr double kCoupleWireDrive = 1.0;   // snare resonant head -> wires (set by ear)
static constexpr float  kCoupleSilence   = 1.0e-7f;

static inline int coupleSourceOf(DrumVoiceType d) {
    switch (d) {
        case DrumKick: case DrumKick2:   return kCoupleSrcKick;
        case DrumSnare: case DrumSnare2:
        case DrumSnareCross: case DrumSnareRimClick: return kCoupleSrcSnare;
        case DrumTomLow:                 return kCoupleSrcTom;
        case DrumTomMid:                 return kCoupleSrcTom + 1;
        case DrumTomHigh:                return kCoupleSrcTom + 2;
        default:                         return kCoupleSrcOther;
    }
}

struct DrumKitShared : ChokeGroupState {
    static constexpr int kRing = 8192, kMaxBlock = 4096;
    float    bus[kCoupleSources][kRing] = {};
    uint32_t writeHead = 0, blockStart = 0, frames = 0, delay = 0;
    uint64_t block = 0, renderedBlock = 0;
    double   wiresRate = 0.0;   // the rate the shared wires were set to (a note-on sets sampleRate first)

    // A resting drum: its (0,1) pair, batter-driven, observed at the batter (radiation) and at
    // the resonant head (the snare's wires).
    struct Receiver {
        double a1[2] = {}, a2[2] = {}, c[2] = {}, b[2] = {}, s[2] = {};
        double x1[2] = {}, x0[2] = {};
        bool   live = false;
    } rx[kCoupleReceivers];
    SnareWires wires;
    double   sampleRate = 0.0;
    float    driveBuf[kMaxBlock] = {};
    float    srcBuf[kCoupleSources][kMaxBlock] = {};   // scratch: this block's delayed bus, contiguous
    float    resoBuf[kMaxBlock] = {};

    void reset() override {
        ChokeGroupState::reset();
        for (auto& b : bus) std::fill_n(b, kRing, 0.0f);
        for (Receiver& r : rx) { r = Receiver(); }
        wires.reset();
        renderedBlock = block;
    }

    // Hi-hat pedal (see hatGapForPedal): the CC as sent, and as the pedal follows it.
    bool     pedalSeen = false;
    double   pedalTarget = 0.0, pedalNow = 0.0;   // pedalNow: where a pedal lagging the CC is now (block steps)
    uint64_t hatLiveBlock = 0;     // the last block a hat voice rendered with the pedal
    bool     footPending = false;  // a foot chick was asked for; the next hat note-on takes it
    double   footFrom = 0.0;       // the pedal just before that close
    int      keyMap = 0;           // the current key map (voices keep it current), for that note

    bool controlChange(uint8_t cc, float value, uint8_t& note, uint16_t& velocity) override {
        if (cc != 4) return false;
        const double prev = pedalSeen ? pedalTarget : (double)value;
        if (!pedalSeen) { pedalSeen = true; pedalNow = value; }
        pedalTarget = value;
        // closing through the chick gap with no hat sounding: the pedal makes its own sound
        if (hatGapForPedal(prev) > kPedalChickMm && hatGapForPedal(value) <= kPedalChickMm
            && block > hatLiveBlock + 1) {
            footPending = true;
            footFrom = prev;   // the chick starts where the foot was, still open
            note = (keyMap == DrumKeyMapGM) ? 44 : 70;   // Pedal Hi-Hat / the StruckKit A# hat
            velocity = 0x8000;
            return true;
        }
        return false;
    }

    void beginBlock(uint32_t /*activeVoices*/, uint32_t n) override {
        pedalNow = pedalTarget + (pedalNow - pedalTarget) * std::exp(-(double)n / (kPedalTau * (sampleRate > 0.0 ? sampleRate : 48000.0)));
        n = std::min<uint32_t>(n, kMaxBlock);
        blockStart = writeHead;
        frames = n;
        delay = std::max(delay, n);
        for (auto& b : bus)
            for (uint32_t i = 0; i < n; ++i) b[(blockStart + i) % kRing] = 0.0f;
        writeHead = (writeHead + n) % kRing;
        ++block;
    }

    void addSource(int src, const float* L, const float* R, uint32_t n, float invLevel) {
        n = std::min(n, frames);
        float* b = bus[src];
        for (uint32_t i = 0; i < n; ++i) b[(blockStart + i) % kRing] += 0.5f * (L[i] + R[i]) * invLevel;
    }
    float delayed(int src, uint32_t i) const { return bus[src][(blockStart + kRing - delay + i) % kRing]; }
};

ModuleSharedState* CreateDrumKitSharedState() { return new DrumKitShared(); }

// One receiver's pair from its tuning: in-vacuo batter (0,1) f0, the coupled pair, and each mode's
// T60. Impulse-invariant two-pole update per mode, as ShellCymbal's (x[n+1] = a1 x + a2 x[n-1] + c F).
static void setReceiver(DrumKitShared::Receiver& r, double sr, double f0, const Membrane::CoupledMode pair[2],
                        const double t60[2]) {
    for (int i = 0; i < 2; ++i) {
        const double w  = 2.0 * M_PI * std::min(f0 * pair[i].ratio, 0.45 * sr) / sr;
        const double rr = std::exp(-kLn1000 / (std::max(0.01, t60[i]) * sr));
        r.a1[i] = 2.0 * rr * std::cos(w);
        r.a2[i] = -rr * rr;
        r.c[i]  = std::sin(w) / w;     // unit-mass force gain, per-sample units
        r.b[i]  = pair[i].b;
        r.s[i]  = pair[i].s;
    }
}

// The resting drums from the current knobs (cheap: a few cos / exp per block).
static bool hatPedalLive(Module* module) {
    auto* ks = static_cast<DrumKitShared*>(module->sharedState);
    return ks && ks->pedalSeen;
}
static double hatPedalTarget(Module* module) {
    auto* ks = static_cast<DrumKitShared*>(module->sharedState);
    return ks ? ks->pedalTarget : 0.0;
}
static double hatPedalNow(Module* module) {
    auto* ks = static_cast<DrumKitShared*>(module->sharedState);
    return ks ? ks->pedalNow : 0.0;
}
static void hatMarkLive(Module* module) {
    if (auto* ks = static_cast<DrumKitShared*>(module->sharedState)) ks->hatLiveBlock = ks->block;
}

static void tuneReceivers(DrumKitShared* ks, Module* module) {
    const double sr = ks->sampleRate;
    Membrane::CoupledMode pair[2];
    double t60[2];
    {   // snare
        const HeadType hd = headType(module);
        const double f0  = mapExp(module->getParamValue(DrumKitParamItemSnareTune), 150.0, 300.0) * hd.fMul;
        const double t   = mapExp(module->getParamValue(DrumKitParamItemSnareRing), 0.12, 1.5) * hd.t60Mul;
        const double wd  = snareWireDamping(module->getParamValue(DrumKitParamItemSnareTension));
        Membrane::coupleHeads(snareResoRatio(module), kSnareResonantMass, kSnareAirSpring, pair);
        for (int i = 0; i < 2; ++i)
            t60[i] = t * kSnareAxisymDamp / (1.0 + wd * kSnareResonantMass * pair[i].s * pair[i].s)
                   * std::pow(pair[i].ratio, -(double)kSnareDampTilt);
        setReceiver(ks->rx[0], sr, f0, pair, t60);
    }
    const DrumVoiceType toms[3] = { DrumTomLow, DrumTomMid, DrumTomHigh };
    for (int k = 0; k < 3; ++k) {
        const TomSize size = tomSize(toms[k]);
        const double c   = mapExp(module->getParamValue(DrumKitParamItemTomTune), kTomWaveSpeedLo, kTomWaveSpeedHi)
                         * size.tensionOffset;
        const HeadType hd = headType(module);
        const double f0  = 2.40483 * c / (2.0 * M_PI * size.radiusInch * 0.0254) * hd.fMul;
        const double t   = mapExp(module->getParamValue(DrumKitParamItemTomRing), 0.25, 2.5) * size.ringScale * hd.t60Mul;
        const double reso = mapExp(module->getParamValue(DrumKitParamItemTomReso), 0.75, 1.5);
        Membrane::coupleHeads(reso, kTomResonantMass, size.airSpring, pair);
        for (int i = 0; i < 2; ++i) {
            const double share = pair[i].b * pair[i].b + kTomResonantMass * pair[i].s * pair[i].s / kTomResoSustain;
            t60[i] = t / share * kTomAxisymDamp * std::pow(pair[i].ratio, -(double)kTomDampTilt);
        }
        setReceiver(ks->rx[1 + k], sr, f0, pair, t60);
    }
    {   // kick (the 22")
        const KickSpec spec = kickTuned(module, DrumKick);
        Membrane::coupleHeads(spec.reso, kKickResonantMass, spec.airSpring, pair);
        const double damp[2] = { 1.0, kKickPortLoss };
        for (int i = 0; i < 2; ++i)
            t60[i] = spec.t60 * kKickAxisymDamp * damp[i] * std::pow(pair[i].ratio, -(double)kKickDampTilt);
        setReceiver(ks->rx[4], sr, spec.f0, pair, t60);
    }
    ks->wires.setTension(module->getParamValue(DrumKitParamItemSnareTension));
    {
        const HeadType hd = headType(module);
        const double f0 = mapExp(module->getParamValue(DrumKitParamItemSnareTune), 150.0, 300.0) * hd.fMul;
        const double t  = mapExp(module->getParamValue(DrumKitParamItemSnareRing), 0.12, 1.5) * hd.t60Mul;
        ks->wires.setHead(f0 * snareResoRatio(module), t * kSnareSideRing, kSnareDampTilt + hd.tiltAdd);
    }
}

// Run the resting drums for this block and add their sound to out (the first voice to run in a
// block calls this; see the section comment).
static void renderCoupling(DrumKitShared* ks, Module* module, float level, float* outL, float* outR, uint32_t count) {
    count = std::min(count, ks->frames);
    if (ks->wiresRate != module->mSampleRate) {
        ks->sampleRate = ks->wiresRate = module->mSampleRate;
        ks->wires.setSampleRate(ks->sampleRate);
        ks->wires.reset();
    }
    const float sympathy = module->getParamValue(DrumKitParamItemSympathy);
    if (!(sympathy > 0.0f)) return;

    // This block's (delayed) pressure from each drum, contiguous, and its peak.
    float (*src)[DrumKitShared::kMaxBlock] = ks->srcBuf;
    float peak[kCoupleSources] = {};
    for (int q = 0; q < kCoupleSources; ++q) {
        for (uint32_t i = 0; i < count; ++i) src[q][i] = ks->delayed(q, i);
        for (uint32_t i = 0; i < count; ++i) peak[q] = std::max(peak[q], std::fabs(src[q][i]));
    }
    // receiver r: 0 snare, 1..3 toms, 4 kick; its own drum does not drive it
    static constexpr int kOwnSrc[kCoupleReceivers] = { kCoupleSrcSnare, kCoupleSrcTom, kCoupleSrcTom + 1,
                                                       kCoupleSrcTom + 2, kCoupleSrcKick };
    auto weight = [](int q, int r) {
        if (q == kOwnSrc[r]) return 0.0f;
        if (q == kCoupleSrcOther) return r == 0 ? kCoupleCymbals : 0.0f;   // cymbals: only the wires notice
        if (q == kCoupleSrcKick && (r == 2 || r == 3)) return kCoupleKickMount;   // rack toms on the kick
        return kCoupleAir;
    };
    const double driveScale = kCoupleDrive * 2.0 * sympathy;   // Sympathy 0.5 = as set by ear, 1 = twice that
    bool any = !ks->wires.isQuiet();
    bool live[kCoupleReceivers];
    for (int r = 0; r < kCoupleReceivers; ++r) {
        const DrumKitShared::Receiver& R = ks->rx[r];
        float d = 0.0f;
        for (int q = 0; q < kCoupleSources; ++q) d += weight(q, r) * peak[q];
        live[r] = d > kCoupleSilence || std::fabs(R.x1[0]) + std::fabs(R.x1[1]) > kCoupleSilence * driveScale;
        any |= live[r];
    }
    if (!any) return;
    tuneReceivers(ks, module);

    const float  wiresLv = (float)mapLin(module->getParamValue(DrumKitParamItemSnareWires), 0.0, kSnareWireLevel);
    const double outG    = kCoupleHeadOut * kOutScale * (double)level;
    float* drive = ks->driveBuf;
    float* reso  = ks->resoBuf;
    for (int r = 0; r < kCoupleReceivers; ++r) {
        DrumKitShared::Receiver& R = ks->rx[r];
        if (!live[r] && !(r == 0 && !ks->wires.isQuiet())) continue;
        std::fill_n(drive, count, 0.0f);
        for (int q = 0; q < kCoupleSources; ++q) {
            const float g = weight(q, r) * (float)driveScale;
            if (g == 0.0f || peak[q] == 0.0f) continue;
            for (uint32_t i = 0; i < count; ++i) drive[i] += g * src[q][i];
        }
        float resoPeak = 0.0f;
        for (uint32_t i = 0; i < count; ++i) {
            const double F = drive[i];
            double vel = 0.0, rs = 0.0;
            for (int m = 0; m < 2; ++m) {
                const double xn = R.a1[m] * R.x1[m] + R.a2[m] * R.x0[m] + R.c[m] * R.b[m] * F;
                vel += R.b[m] * (xn - R.x1[m]);
                rs  += R.s[m] * xn;
                R.x0[m] = R.x1[m];
                R.x1[m] = xn;
            }
            const float o = (float)(vel * outG);
            outL[i] += o;
            outR[i] += o;
            reso[i] = (float)(rs * kCoupleWireDrive);
            resoPeak = std::max(resoPeak, std::fabs(reso[i]));
        }
        // The snare's wires: only worth running while the head could lift a strand (a tenth of the
        // lightest preload) or the wires are still settling.
        if (r == 0 && (resoPeak > 1.0e-4f || !ks->wires.isQuiet())) {
            // a resting snare's head: the default snare's head units -> m (renderSnare's wireMeters)
            constexpr double kCoupleWireMeters = 0.0143;
            const float wg = wiresLv * (float)kPaToOut * level;
            for (uint32_t i = 0; i < count; ++i) {
                const float w = ks->wires.process(reso[i] * kCoupleWireMeters) * wg;
                outL[i] += w;
                outR[i] += w;
            }
        }
    }
}

// ---- Lifecycle ----

const void InitDrumKitModule(uint32_t /*count*/, Module* module)
{
    auto* st = new DrumKitState();
    st->sampleRate = module->mSampleRate;
    st->bank.setSampleRate(st->sampleRate);
    st->bank.setPositionWeighting(false);   // 1-D strike law doesn't fit a membrane
    st->bank.setSpread(kModalSpread);
    st->wireBank.setSampleRate(st->sampleRate);
    st->wireBank.setPositionWeighting(false);
    st->wireBank.setSpread(0.0f);
    st->wires.setSampleRate(st->sampleRate);
    st->cymbal.setSampleRate(st->sampleRate);
    st->shell.setSampleRate(st->sampleRate);
    module->state = st;
}

const void DeinitDrumKitModule(Module* module)
{
    delete static_cast<DrumKitState*>(module->state);
    module->state = nullptr;
}

const void ResetDrumKitModule(Module* module)
{
    if (auto* st = static_cast<DrumKitState*>(module->state)) {
        st->drum = DrumNone;
        st->pendingTrigger = false;
        st->chokeGroup = ChokeGroupState::NoChokeGroup;
        st->ownedChokeGen = 0;
        st->choked = false;
        st->playing = false;
        st->agePos = 0;
        resetVoiceDSP(st);
        st->bank.reset();
        st->wireBank.reset();
        st->wires.reset();
        st->cymbal.reset();
        st->shell.reset();
        st->bankDrum = DrumNone;
        st->strikePos = -1;
    }
}

// ---- MIDI ----

// Note-on assigns this voice a drum and, for hi-hats, claims the choke group so
// any older hi-hat voice will fast-release. The strike itself is started in the
// process block. Note-off is ignored: a drum hit does not sustain.
void MIDIDrumKitModule(const pm::UmpMessage& message, Module* module)
{
    auto* st = static_cast<DrumKitState*>(module->state);
    if (!st) { return; }

    if (!pm::isNoteOn(message)) {   // note-on with non-zero velocity only
        return;
    }

    st->pendingNote    = (uint8_t)message.note;
    st->pendingVel     = (float)message.velocity / 65535.0f;   // MIDI 2.0 16-bit

    st->drum = drumForNote(st->pendingNote, module->getParamValueAsInt(DrumKitParamItemKeyMap));
    if (st->drum == DrumSnare2) {   // the rim key: rimshot, cross-stick or rim click
        const int rk = (int)std::lround(module->getParamValue(DrumKitParamItemRimKey));
        if (rk == 1) st->drum = DrumSnareCross;
        else if (rk == 2) st->drum = DrumSnareRimClick;
    }
    if (st->drum == DrumNone) {      // a key this map leaves silent
        st->pendingTrigger = false;
        st->playing = false;
        return;
    }
    st->pendingTrigger = true;

    st->chokeGroup = chokeGroupForDrum(st->drum);
    st->choked     = false;
    st->footChick  = false;
    if (auto* ks = static_cast<DrumKitShared*>(module->sharedState)) {
        ks->keyMap = module->getParamValueAsInt(DrumKitParamItemKeyMap);
        ks->sampleRate = st->sampleRate;
        if (ks->footPending && isHiHat(st->drum)) { st->footChick = true; st->pedal = ks->footFrom; st->pedalMid = st->pedal; ks->footPending = false; }
    }

    // Claim the choke group so older voices in it release. triggerChoke is a
    // no-op for NoChokeGroup, so non-hats simply skip this.
    if (st->chokeGroup != ChokeGroupState::NoChokeGroup) {
        if (auto* choke = static_cast<ChokeGroupState*>(module->sharedState)) {
            st->ownedChokeGen = choke->triggerChoke(st->chokeGroup);
        }
    }
}

// ---- Process ----

static const KPBuffPair* processDrumKit(uint32_t count, Module* module);

// Every drum here is decaying resonators, which pass through denormal floats on their way to
// silence (the CPU handles those ~100x slower): flush them to zero while the kit runs, restoring
// the caller's mode after.
const KPBuffPair* ProcessDrumKitModule(uint64_t /*processCallID*/, uint32_t count, Module* module)
{
#ifdef DRUMKIT_FTZ
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040);   // FTZ | DAZ
    const KPBuffPair* out = processDrumKit(count, module);
    _mm_setcsr(csr);
    return out;
#else
    return processDrumKit(count, module);
#endif
}

static const KPBuffPair* processDrumKit(uint32_t count, Module* module)
{
    auto* st = static_cast<DrumKitState*>(module->state);
    if (!st) { return KPBuffPairHelper::zeroes(); }

    float* outL = module->output.first->data;
    float* outR = module->output.second->data;

    const float  level = module->getParamValue(DrumKitParamItemLevel);

    // Begin a strike. The assigned drum and velocity were latched in the MIDI
    // handler; the voice itself starts here so it reads current params.
    if (st->pendingTrigger) {
        st->pendingTrigger = false;
        st->playing = true;
        st->agePos  = 0;
        // (from the voice's own running noise generator, so renders stay deterministic)
        st->velAmp  = std::max(0.0f, std::min(1.0f, st->pendingVel * (1.0f + kHitVelJitter * lcgBipolar(st->rng))));
        st->posJitter = kHitPosJitter * lcgBipolar(st->rng);
        st->kickBeater = module->getParamValue(DrumKitParamItemKickBeater);
        resetVoiceDSP(st);

        // A different drum on this voice (a steal) must not inherit the old one's ring.
        if (st->drum != st->bankDrum) {
            st->bank.reset();
            st->wireBank.reset();
            st->wires.reset();
            st->cymbal.reset();
            st->shell.reset();
            st->shellRing.reset();
            st->hoopRing.reset();
            st->stickModes.reset();
            st->bankDrum = st->drum;
        }
        startStrike(st);
        if (st->drum == DrumKick || st->drum == DrumKick2) simulateBeater(st, module);
        if (isCymbal(st->drum)) strikeCymbal(st, module);
    }

    // Cross-voice choke: a newer hi-hat in our group supersedes us.
    if (st->chokeGroup != ChokeGroupState::NoChokeGroup) {
        if (auto* choke = static_cast<ChokeGroupState*>(module->sharedState)) {
            if (choke->isChoked(st->chokeGroup, st->ownedChokeGen)) {
                st->choked = true;
            }
        }
    }

    // ---- Per-drum synthesis --------------------------------------------------
    const bool isKick  = (st->drum == DrumKick  || st->drum == DrumKick2);
    const bool isSnare = (st->drum == DrumSnare || st->drum == DrumSnare2
                          || st->drum == DrumSnareCross || st->drum == DrumSnareRimClick);
    const bool isTom   = (st->drum == DrumTomLow || st->drum == DrumTomMid || st->drum == DrumTomHigh);

    if (st->playing && isKick) {
        renderKick(st, module, level, outL, outR, count);
    } else if (st->playing && isSnare) {
        renderSnare(st, module, level, outL, outR, count);
    } else if (st->playing && isTom) {
        renderTom(st, module, level, outL, outR, count);
    } else if (st->playing && isCymbal(st->drum)) {
        renderCymbal(st, module, level, outL, outR, count);
    } else if (st->playing && isHandDrum(st->drum)) {
        renderHandDrum(st, module, level, outL, outR, count);
    } else if (st->playing && isPerc(st->drum)) {
        renderPerc(st, module, level, outL, outR, count);
    } else {
        // Idle / unassigned voice.
        std::fill_n(outL, count, 0.0f);
        std::fill_n(outR, count, 0.0f);
    }

    // The heads' banks to pressure at 1 m (headPressureGain); the cymbals are there already.
    if (st->playing && (isKick || isSnare || isTom)) {
        const float g = st->physGain;
        for (uint32_t i = 0; i < count; ++i) { outL[i] *= g; outR[i] *= g; }
    }
    // Coupling: this voice's sound pushes on the other drums; the first voice in a block runs them.
    if (auto* ks = static_cast<DrumKitShared*>(module->sharedState)) {
        if (st->playing || st->drum != DrumNone)
            ks->addSource(coupleSourceOf(st->drum), outL, outR, count, level > 0.0f ? 1.0f / level : 0.0f);
    }
    if (auto* ks = static_cast<DrumKitShared*>(module->sharedState)) {
        if (ks->renderedBlock != ks->block) {
            ks->renderedBlock = ks->block;
            renderCoupling(ks, module, level, outL, outR, count);
        }
    }

    return &module->output;
}
