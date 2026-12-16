//
//  SnareWires.hpp
//
//  Snare wires as a contact problem, not a noise generator.
//
//  A set of steel strands is stretched between the strainer and the butt end, across the resonant
//  (bottom) head, and pushed against it. Each strand behaves like a pre-loaded spring:
//
//    - Its tension pulls it towards a rest line a distance p inside the head's rest plane, so at
//      rest it presses on the head (the preload). The restoring force grows with displacement, as
//      a stretched string's does: stiffness k = (2 pi fw)^2, fw the strand's own transverse
//      frequency.
//    - It stays on the head while the head's acceleration away from it is less than the spring can
//      supply. Once the head drops away faster than that (roughly A w^2 > k p, or the head simply
//      retreats past p), the strand is left behind, in flight.
//    - It swings back and lands on the head. The landing is an impact whose strength is the
//      closing speed, and it rings the strand's own bright, many-stranded resonances.
//
//  One strand alone gives a regular tick; a real snare has 20-42, lying at different radii (so they
//  see different head amplitudes) and with slightly different tensions, so their impacts interleave
//  into a dense rattle. This class runs kStrands (16) of them, and each landing rings that
//  strand's own coil modes (damped hard while it lies on the head), so the rattle is steel, not hiss.
//
//  What falls out, without scripting any of it: the rattle is locked to the head's vibration; it
//  grows with how hard the drum is hit; and it stops on its own, fairly abruptly, once the head's
//  motion decays below the threshold. Tension moves the threshold and the strands' own speed:
//  loose strands are lifted by small motions and swing back lazily, so the buzz is long and
//  sloppy; tight ones only leave the head on the first big cycles of a hard hit and snap straight
//  back, a short crisp burst.
//
//  Framework-free, like ModalBank. The caller supplies the resonant head's displacement per sample
//  (positive = out of the drum, towards the wires) and mixes the returned wire sound.
//
//  PROVENANCE: the contact mechanics are physical. The strand count, spreads, wire resonance
//  coil mode table, contact time and the tension -> (fw, p) mapping are set by ear, and marked.
//

#ifndef SnareWires_hpp
#define SnareWires_hpp

#include <cmath>
#include <cstdint>

#include "MembraneModes.hpp"

class SnareWires {
public:
    static constexpr int kStrands = 16;

    void setSampleRate(double sr) {
        mSampleRate = sr;
        updateFilters();
        updatePreload();
    }

    // 0 = loose (soft strands, light preload: long sloppy buzz), 1 = tight (stiff strands, heavy
    // preload: short crisp burst, and only a hard hit lifts them at all).
    void setTension(float t) {
        t = std::fmin(1.0f, std::fmax(0.0f, t));
        if (t == mTension) return;
        mTension = t;
        updatePreload();
    }

    // The snare-side head's own modes above its (0,1) (which the caller's coupled pair carries):
    // fReso is that head's in-vacuo (0,1) frequency, t60 its ring at the (0,1), tilt how much
    // faster the higher modes die. The wires sit on this head and slap it, so these are what their
    // landings ring, and the head's motion at each strand is what lifts it (see process).
    void setHead(double fReso, double t60, double tilt) {
        if (fReso == mHeadF && t60 == mHeadT60 && tilt == mHeadTilt) return;
        mHeadF = fReso; mHeadT60 = t60; mHeadTilt = tilt;
        updateHead();
    }

    void reset() {
        for (int k = 0; k < kHeadModes; ++k) mX1[k] = mX0[k] = 0.0;
        for (Strand& s : mStrands) { s.pos = 0.0; s.vel = 0.0; s.inContact = true; }
        mHeadPrev = 0.0;
        for (int i = 0; i < kCoilModes; ++i)
            for (int k = 0; k < kStrands; ++k) mY1[i][k] = mY2[i][k] = 0.0f;
        for (int k = 0; k < kStrands; ++k) mHit[k] = 0.0f;
    }

    // Is the rattle over (no strand in flight, no impact energy left ringing)?
    bool isQuiet(double threshold = 1.0e-6) const {
        for (const Strand& s : mStrands) if (!s.inContact) return false;
        for (int i = 0; i < kCoilModes; ++i)
            for (int k = 0; k < kStrands; ++k) if (std::fabs(mY1[i][k]) >= threshold) return false;
        for (int k = 0; k < mNHead; ++k) if (std::fabs(mX1[k]) >= threshold) return false;
        return true;
    }

    // One sample. `head` is the resonant head's displacement (out of the drum, towards the wires).
    float process(double head) {
        const double headVel = head - mHeadPrev;
        mHeadPrev = head;

        // The head's higher modes at each strand (their displacement and velocity this sample).
        // (float, in 16-wide rows, so it vectorises: 20 modes x 16 strands each way per sample)
        float hm[kStrands] = {}, hmv[kStrands] = {};
        for (int q = 0; q < mNHead; ++q) {
            const float x = mX1[q], v = mX1[q] - mX0[q];
            const float* ph = mPhi[q];
            for (int k = 0; k < kStrands; ++k) { hm[k] += ph[k] * x; hmv[k] += ph[k] * v; }
        }
        float react[kStrands] = {};   // what the head gave each strand this sample (beyond the rest load)

        for (int k = 0; k < kStrands; ++k) {
            Strand& s = mStrands[k];
            // Where this strand lies, the (0,1) pair moves the head by a fraction of its centre
            // motion; the higher modes add their own shape there.
            const double h  = head * kReach[k] + hm[k];
            const double hv = headVel * kReach[k] + hmv[k];

            // The strand's own spring, rest line p inside the head's rest plane, lightly damped.
            // Semi-implicit Euler in per-sample units.
            s.vel += -mK[k] * (s.pos + mPreload[k]) - mDamp[k] * s.vel;
            s.pos += s.vel;

            // Contact: a strand cannot be inside the head (pos >= h). One resting on the head is
            // carried with it; only one that had been thrown clear makes an impact on landing, with
            // strength = closing speed (per second, so independent of sample rate).
            if (s.pos <= h) {
                if (!s.inContact) {
                    const double closing = (hv - s.vel) * mSampleRate;
                    if (closing > 0.0) {
                        mHit[k] += (float)(closing * kImpactGain);
                    }
                }
                // The head carries the strand: whatever changes the strand's velocity to the head's
                // is an impulse the head gives it, and the strand gives back (less the steady load
                // of the preload, which the head's rest shape already holds).
                react[k] = (hv - s.vel) - mK[k] * mPreload[k];
                s.pos = h;
                s.vel = hv;
                s.inContact = true;
            } else {
                s.inContact = false;
            }
        }

        // The strands' reactions on the head's higher modes (two-pole update per mode, the reaction
        // as a velocity kick of mass ratio kStrandMass), and what those modes radiate.
        // (the force on every mode as strand-by-strand rows: no per-mode horizontal sums)
        alignas(32) float fq[kHeadModesPad] = {};
        for (int k = 0; k < kStrands; ++k) {
            const float rk = react[k];
            const float* pt = mPhiT[k];
            for (int q = 0; q < kHeadModesPad; ++q) fq[q] += pt[q] * rk;
        }
        double headOut = 0.0;
        for (int q = 0; q < mNHead; ++q) {
            const float f = fq[q];
            float xn = mA1[q] * mX1[q] + mA2[q] * mX0[q] - (float)kStrandMass * mB[q] * f;
            if (std::fabs(xn) < 1.0e-20f) xn = 0.0f;   // no denormals while it rings out
            headOut += mRad[q] * (xn - mX1[q]);
            mX0[q] = mX1[q];
            mX1[q] = xn;
        }

        // Each landing rings that strand's own coil: steel hitting a plastic film for tens of
        // microseconds (a contact that flat to ~10 kHz, rolled off above: see updateFilters), so
        // an impulse into the strand's modes. A strand lying on the head is damped by it; one in
        // flight rings freely (the buzz's tails). Laid out mode by mode across the 16 strands, so
        // each row vectorises.
        float coil = 0.0f;
        alignas(32) float onHead[kStrands];
        for (int k = 0; k < kStrands; ++k) onHead[k] = mStrands[k].inContact ? 1.0f : 0.0f;
        for (int i = 0; i < kCoilModes; ++i) {
            float* __restrict y1 = mY1[i]; float* __restrict y2 = mY2[i];
            const float* a1f = mA1f[i]; const float* a2f = mA2f[i]; const float* a1c = mA1c[i]; const float* a2c = mA2c[i];
            const float* bi = mBi[i];
            float acc = 0.0f;
            for (int k = 0; k < kStrands; ++k) {
                const float c  = onHead[k];
                const float a1 = a1f[k] + c * (a1c[k] - a1f[k]);
                const float a2 = a2f[k] + c * (a2c[k] - a2f[k]);
                float y = bi[k] * mHit[k] + a1 * y1[k] - a2 * y2[k];
                if (std::fabs(y) < 1.0e-20f) y = 0.0f;
                y2[k] = y1[k];
                y1[k] = y;
                acc += mSign[k] * y;
            }
            coil += acc;
        }
        for (int k = 0; k < kStrands; ++k) mHit[k] = 0.0f;
        return (float)(kCoilMix * coil + kHeadMix * headOut);
    }

private:
    struct Strand { double pos = 0.0, vel = 0.0; bool inContact = true; };




    void updateFilters() {
        // Each strand's coil modes: the shared set, detuned strand to strand by its own tension
        // and its own length and winding (each mode takes one of the strands' spreads, +-20%),
        // driven through the contact's spectrum: a Hann force pulse of kContactSec.
        for (int i = 0; i < kCoilModes; ++i)
            for (int k = 0; k < kStrands; ++k) {
                const double f  = std::fmin(kCoilHz[i] * kTuneSpread[(k + 5 * i) % kStrands], 0.45 * mSampleRate);
                const double w  = 2.0 * M_PI * f / mSampleRate;
                const double rf = std::exp(-6.9078 / (kCoilT60[i] * mSampleRate));
                const double rc = std::exp(-6.9078 / (kCoilT60[i] * kOnHeadT60 * mSampleRate));
                mA1f[i][k] = (float)(2.0 * rf * std::cos(w)); mA2f[i][k] = (float)(rf * rf);
                mA1c[i][k] = (float)(2.0 * rc * std::cos(w)); mA2c[i][k] = (float)(rc * rc);
                const double x = f * kContactSec;   // Hann pulse spectrum, 1 at DC
                const double hann = (x < 1e-6) ? 1.0
                    : std::fabs(std::sin(M_PI * x) / (M_PI * x * (1.0 - x * x + 1e-9)));
                mBi[i][k] = (float)((1.0 - rf * rf) * std::sin(w) * kCoilGain[i] * hann);
            }
        for (int k = 0; k < kStrands; ++k) mSign[k] = (k & 1) ? -1.0f : 1.0f;   // either side of the bundle
    }


    // Set by ear: tension raises the strands' own frequency and their preload together, as
    // tightening the strainer does. Displacements are in the head units DrumKit feeds in (~0.1 at
    // a full-velocity stroke).
    void updatePreload() {
        const double fw = 60.0 * std::pow(5.0, (double)mTension);     // Hz: 60 .. 300
        const double p  = 0.0015 * std::pow(10.0, (double)mTension);  // 0.0015 .. 0.015
        for (int k = 0; k < kStrands; ++k) {
            const double w = 2.0 * M_PI * fw * kTuneSpread[k] / mSampleRate;
            mK[k]       = w * w;
            mDamp[k]    = 2.0 * 0.15 * w;                               // zeta = 0.15
            mPreload[k] = p * kPreloadSpread[k];
        }
    }

    // Set by ear: strands lie across the middle of the head, so they see between about half and all
    // of its centre motion; their tensions differ by about +-20% and their preloads by +-30%.
    static constexpr double kReach[kStrands]         = { 1.00, 0.98, 0.95, 0.92, 0.88, 0.85, 0.82, 0.78,
                                                         0.75, 0.72, 0.68, 0.65, 0.61, 0.58, 0.55, 0.52 };
    static constexpr double kTuneSpread[kStrands]    = { 0.84, 1.02, 1.13, 0.91, 0.95, 1.17, 1.21, 0.86,
                                                         1.00, 1.09, 0.88, 0.97, 1.07, 1.19, 0.80, 0.93 };
    static constexpr double kPreloadSpread[kStrands] = { 0.70, 1.05, 1.20, 0.92, 0.85, 1.25, 1.30, 0.75,
                                                         1.00, 1.15, 0.78, 0.96, 1.12, 1.22, 0.93, 0.82 };

    // The snare-side head's modes above its (0,1): every (m, n) up to kHeadModes, the cos(m theta)
    // twin about the wires' line (the strands lie along it, so the sin twins are neither driven
    // nor felt by them). Mass-normalised shapes at each strand's place: strands across the middle,
    // alternate ones either side of centre, at the radius whose (0,1) height matches its reach.
    static constexpr int kHeadModes = 12;
    static constexpr int kHeadModesPad = 16;
    // Each strand's radius, from its reach: J0(j01 r) = reach (solved once).
    static double strandRadius(int k) {
        static const auto table = [] {
            struct T { double r[kStrands]; } t{};
            const double j01 = kMembraneIndex[0].j;
            for (int i = 0; i < kStrands; ++i) {
                double lo = 0.0, hi = 1.0;
                for (int it = 0; it < 40; ++it) {
                    const double mid = 0.5 * (lo + hi);
                    if (std::cyl_bessel_j(0, j01 * mid) > kReach[i]) lo = mid; else hi = mid;
                }
                t.r[i] = 0.5 * (lo + hi);
            }
            return t;
        }();
        return table.r[k];
    }
    void updateHead() {
        mNHead = 0;
        if (!(mHeadF > 0.0)) return;
        const double j01 = kMembraneIndex[0].j;
        for (int i = 1; i < kMembraneIndexCount && mNHead < kHeadModes; ++i) {
            const MembraneModeIndex& md = kMembraneIndex[i];
            const double f = mHeadF * md.j / j01;
            if (f > 0.45 * mSampleRate) break;
            const double w = 2.0 * M_PI * f / mSampleRate;
            const double t60 = mHeadT60 * std::pow(md.j / j01, -mHeadTilt);
            const double r = std::exp(-6.9078 / (std::fmax(0.005, t60) * mSampleRate));
            const int q = mNHead++;
            mA1[q] = (float)(2.0 * r * std::cos(w));
            mA2[q] = (float)(-r * r);
            mB[q]  = (float)(std::sin(w) / w);                      // a velocity kick, per-sample units
            const double norm = 1.0 / (std::sqrt(M_PI) * std::fabs(std::cyl_bessel_j(md.m + 1, md.j)))
                              * (md.m == 0 ? 1.0 : std::sqrt(2.0));
            for (int k = 0; k < kStrands; ++k) {
                const double rr = strandRadius(k);
                const double side = (k & 1) ? -1.0 : 1.0;   // cos(m * pi) on the far side
                mPhi[q][k] = (float)(norm * std::cyl_bessel_j(md.m, md.j * rr) * ((md.m & 1) ? side : 1.0)
                           * kHeadShapeScale);
            }
            for (int k = 0; k < kStrands; ++k) mPhiT[k][q] = mPhi[q][k];
            // radiation: m = 0 modes pump air (monopole), the rest largely cancel (set by ear)
            mRad[q] = (float)((md.m == 0 ? 1.0 : 0.35) * norm);
        }
    }
    // Set by ear: the strands' share of the head's moving mass, the head-shape units against the
    // caller's head units, and the head modes' radiation against the noise and coils.
    static constexpr double kStrandMass     = 0.06;
    static constexpr double kHeadShapeScale = 0.3;
    static constexpr double kHeadMix        = 150.0;
    double   mHeadF = 0.0, mHeadT60 = 0.0, mHeadTilt = 0.0;
    int      mNHead = 0;
    float    mA1[kHeadModes] = {}, mA2[kHeadModes] = {}, mB[kHeadModes] = {}, mRad[kHeadModes] = {};
    alignas(32) float mPhi[kHeadModes][kStrands] = {};
    alignas(32) float mPhiT[kStrands][kHeadModesPad] = {};   // the same, transposed
    float    mX1[kHeadModes] = {}, mX0[kHeadModes] = {};

    // Set by ear: the coiled strands' own ringing. Inharmonic (a helix under tension is a stiff,
    // dispersive spring), bright, and short: steel in contact with a damped head rings for tens
    // of milliseconds, not seconds.
    static constexpr int    kCoilModes = 10;
    static constexpr double kCoilHz[kCoilModes]   = { 2350.0, 3170.0, 4480.0, 5730.0, 7390.0, 9610.0,
                                                      11200.0, 12900.0, 14600.0, 16500.0 };
    static constexpr double kCoilT60[kCoilModes]  = { 0.090, 0.075, 0.060, 0.050, 0.040, 0.030,
                                                      0.026, 0.023, 0.020, 0.018 };
    static constexpr double kCoilGain[kCoilModes] = { 1.00, 0.95, 0.95, 0.90, 0.90, 0.85,
                                                      0.85, 0.80, 0.75, 0.70 };
    static constexpr double kCoilMix    = 70.0;    // set by ear: the strands' radiation
    static constexpr double kContactSec = 6.0e-5;  // steel on a plastic film (Hertz, estimate)
    static constexpr double kOnHeadT60  = 0.3;     // a strand lying on the head: its ring times this

    static constexpr double kImpactGain = 1.0 / 800.0;   // set by ear: per (unit/s) of closing speed

    double   mSampleRate = 48000.0;
    float    mTension    = -1.0f;   // forces the first setTension through
    double   mK[kStrands] = {}, mDamp[kStrands] = {}, mPreload[kStrands] = {};
    Strand   mStrands[kStrands];
    double   mHeadPrev = 0.0;
    // per coil mode, per strand: free and on-head coefficients, drive, state
    alignas(32) float mA1f[kCoilModes][kStrands] = {}, mA2f[kCoilModes][kStrands] = {};
    alignas(32) float mA1c[kCoilModes][kStrands] = {}, mA2c[kCoilModes][kStrands] = {};
    alignas(32) float mBi[kCoilModes][kStrands] = {};
    alignas(32) float mY1[kCoilModes][kStrands] = {}, mY2[kCoilModes][kStrands] = {};
    alignas(32) float mHit[kStrands] = {}, mSign[kStrands] = {};
};

#endif /* SnareWires_hpp */
