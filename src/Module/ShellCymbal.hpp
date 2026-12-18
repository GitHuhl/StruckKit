//
//  ShellCymbal.hpp
//
//  A cymbal as a shallow spherical shell with geometric nonlinearity, in physical units, on its
//  own vibration modes. A prototype to compare against Cymbal (which reaches its wash with a
//  statistical energy cascade and noise); nothing here is noise or a scripted envelope.
//
//    modes      the free-edge plate's modes (PlateModes.hpp), every one up to a frequency cap, in
//               order: no sampling, no stand-ins. Frequencies carry the dome's stiffening (the
//               same shallow-shell correction Cymbal uses). Modal mass rho h a^2, loss factor
//               eta (T60 = 2.2 / (eta f)), capped by the felts.
//    stretch    bending a plate also stretches it. Area strain of the mid-surface, kept as a single
//               uniform value (Berger's reduction):
//                   e = L + P,   L = (2 / Rc) mean(w)            the dome: pushing a cap in or out
//                                                               changes its area, linearly
//                                P = (1 / 2A) integral |grad w|^2   stretching from the bend itself
//               with membrane energy V = C (e^2 - L^2), C = E h A / (4 (1 - nu)). The L^2 part is
//               the dome's linear stiffening, already in the frequencies, so it is taken out.
//               Every mode feels  f_k = -dV/dx_k = -2 C [ P a_k + 2 (L + P) b_k x_k ],
//               a_k = (2 / (pi Rc)) integral_unit phi_k  (axisymmetric modes only),
//               b_k = lam_k^2 / (2 pi a^2).
//               This conserves energy (it is a potential), costs two sums over the modes per
//               sample, and is what moves a hard hit's energy into ever-higher modes: L and P carry
//               sums and differences of everything that is ringing, and push every mode with them.
//    stroke     a stick: an impulse J = m_tip v (1 + e) spread over the contact time as a Hann
//               pulse, at the strike radius.
//    output     radiated sound ~ each mode's velocity, times the radiation efficiency of a plate of
//               this size (Cymbal's corner) and its shape at two "mic" angles either side of the
//               stroke line.
//
//  PROVENANCE: physical, from bronze's constants and the geometry, except where marked "set by
//  ear": kInPlaneFactor (a free edge lets the plate pull in, so the real mid-surface strain is
//  lower than Berger's uniform value), the stick's tip mass and restitution, mode splitting, the
//  mic angles and the output level.
//
//  Framework-free.
//

#ifndef ShellCymbal_hpp
#define ShellCymbal_hpp

#include <cstdint>
#include <memory>
#include <vector>

class ShellCymbal {
public:
    struct Config {
        double diameterInch  = 18.0;
        double thicknessMm   = 0.85;
        double domeRise      = 0.07;     // profile height / radius
        double lossFactor    = 0.00023;  // bronze + mount
        double maxT60        = 6.0;      // s, the felts
        double strikeRadius  = 0.88;     // 0 centre .. 1 rim
        double maxFreq       = 16000.0;  // Hz: every mode below this is kept
        int    maxModes      = 8192;     // resonators (an m > 0 mode is two: its cos and sin twins)
        bool   nonlinear     = true;
        uint32_t seed        = 11;

        // stick (the defaults are a crash stroke: shoulder, arm behind it)
        double tipMass       = 0.08;     // kg, effective
        double maxStickSpeed = 10.0;     // m/s at velocity 1

        // hi-hat: a rigid bottom cymbal under the rim (see process): the top rim meets it at
        // kContacts (8) points around the circumference, through a Hertz contact.
        bool   hat           = false;
        double hatGapMm      = 20.0;     // rest gap rim -> bottom; < 0 = pressed together
        double hatTiltMm     = 0.3;      // the clutch's tilt: the gap varies by +- this around the rim
        // Closed: the pedal presses the rims together with this force (N); > 0 replaces the gap
        // and the point contacts with a line contact all round the rim (see rebuild).
        double hatPressN     = 0.0;
        // The top cymbal on its clutch (estimates): lift against the pedal spring, rocking on the
        // felts, and how damped the felts leave that. A loose clutch / light foot: lower, less damped.
        double hatLiftHz     = 30.0;
        double hatTiltHz     = 60.0;
        double hatClutchQ    = 2.0;

        bool operator==(const Config& o) const;
    };

    void setSampleRate(double sr);
    void configure(const Config& c);    // rebuilds the modes only if the config changed
    void reset();

    // velocity 0..1 maps to a stick speed of 0 .. maxStickSpeed; contact in seconds.
    void strike(float velocity, double contactSec);

    // Hats: bring the top cymbal down onto its rest position (the pedal), silently, so a pressed
    // hat starts at equilibrium rather than with the press itself as a click. Call after reset().
    void settle();

    // Hats, live: move the rest gap between the rims (the pedal), in mm at the clutch's centre line
    // (the tilt still varies it round the rim); < 0 = pressed together. Takes effect at the next
    // sample, so ramp it in small steps. restOnGap() puts a cymbal at rest onto a pressed gap (call
    // once, at the start of a voice).
    void setHatGap(double gapMm);
    // Hats, live: the foot clamping the rims together all the way round. Pressed bronze on bronze
    // micro-slips and micro-impacts along the whole line as the plates bend, far more than the
    // point contacts carry: lumped here as a loss on every mode, T60 in seconds (0 = none).
    // clamped: pressed so hard the rims cannot part, so the point contacts are skipped (they only
    // hold the static load; a large saving, the hat's most common state).
    void setHatClamp(double t60, bool clamped = false);
    void restOnGap();
    // Hats: the gap between the rims at each contact point now (m; < 0 = pressed into each other).
    void rimGaps(double* gaps) const;
    // hats: the mean gap the air between the pair sees (the pedal's gap and the top's rigid lift), m
    double cavityGap() const;

    void process(float* outL, float* outR, int n);

    // Stroke over and the last process() call's output stayed below `threshold`.
    bool   isQuiet(float threshold = 1.0e-6f) const { return mStrikePos < 0 && mLastPeak < threshold; }

    int    modeCount() const { return mT ? mT->mCount : 0; }
    double topFrequency() const { return mT ? mT->mTopHz : 0.0; }

    // Build (or find) the tables for this config and rate ahead of time, e.g. when a knob moves or
    // the sample rate is set, so a later note-on only resets state. Returns true when ready.
    static bool prewarm(const Config& c, double sampleRate);
    // How many table sets have been built since the program started (cache misses), and how long
    // the last one took (ms): for performance tooling.
    static long   buildCount();
    static double lastBuildMs();
    double strain() const { return mLastStrain; }   // |e|, for inspection
    double maxRimMm() const { return mMaxRim * 1e3; } // largest rim displacement seen at a contact
    long   impacts() const { return mImpacts; }
    long   strongSamples() const { return mStrongSamples; }   // samples on the conservative update
    double meanNormalN() const { return mContactSamples > 0 ? mSumN / mContactSamples : 0.0; }
    double meanFrictionN() const { return mContactSamples > 0 ? mSumT / mContactSamples : 0.0; }       // separate rim collisions since the strike
    double contactShare() const { return mContactSamples > 0 ? (double)mContactOn / mContactSamples : 0.0; }

private:
    void rebuild();

    double mSampleRate = 48000.0;
    Config mConfig;
    bool   mConfigured = false;

public:
    static constexpr int kMaxModes = 4096;
    #ifndef SHELL_CONTACTS
#define SHELL_CONTACTS 8
#endif
    static constexpr int kContacts = SHELL_CONTACTS;
private:
    struct Sparse { std::vector<int> idx; std::vector<float> g; double G = 0.0; double c = 0.0; };
    // Everything fixed by the config and sample rate: built once, shared read-only by every voice
    // with the same settings (see acquire).
    struct Tables {
        int    mCount = 0, mPadded = 0;
        int    mNTop = 0;                 // modes [0, mNTop) are the (top) cymbal, the rest the hat's bottom
        double mTopHz = 0.0;
        // per mode (structure of arrays, fixed and aligned so the per-sample loops vectorise)
        alignas(32) float mA1[kMaxModes] = {}, mA2[kMaxModes] = {}, mC[kMaxModes] = {};  // x[n+1] = A1 x[n] + A2 x[n-1] + C F[n]
        alignas(32) float mStrike[kMaxModes] = {};                                      // phi_k at the strike point
        alignas(32) float mAk[kMaxModes] = {}, mBk[kMaxModes] = {};                     // stretch coupling
        alignas(32) float mOutL[kMaxModes] = {}, mOutR[kMaxModes] = {};                 // velocity -> output
        float  mKbMin = -1.0e30f, mKbMax = 1.0e30f;   // stability clamp on the stretch stiffness
        double mTwoC = 0.0;               // 2 C (N/m^2 * m^2 = N.m): force scale of the stretch
        // hi-hat contact: modes [0, mNContact) take part (padded to 8; the rest are zero below)
        int    mNContact = 0;
        int    mLiftIdx = -1;             // hats: the top's rigid lift mode (stored order)
        // per contact point, dense (fused into the vectorised update; shared, so no memory per voice)
        alignas(32) float mRim[kContacts][kMaxModes] = {};    // phi_k at each contact point on the rim (gap sign)
        alignas(32) float mSlip[kContacts][kMaxModes] = {};   // in-plane slip there per unit x_k
        double mGt[kContacts] = {};                                 // sum_k c_k slip_jk^2
        Sparse mClutch[3];                // felt clutch: up-down (m = 0 modes), tilt about x and y (m = 1)
        double mGapTarget[kContacts] = {};
        double mG[kContacts][kContacts] = {};   // sum_k c_k rim_jk rim_ik: displacement per N
        double mDL[kContacts] = {}, mDR[kContacts] = {};   // sum_k c_k rim_jk out_k: output per N
        double mDA[kContacts] = {};       // sum_k c_k rim_jk a_k: L per N
        double mHertzK = 0.0, mHuntCrossley = 0.0;
        // the stick's view (strike): the top's modes with a shape at the stick, in table order
        int    mStickN = 0;
        double mStickY = 0.0;             // the plate's point mobility above the simulated modes, 1 / (8 sqrt(D rho h))
        alignas(32) double mStickW[kMaxModes] = {}, mStickM[kMaxModes] = {}, mStickPhi[kMaxModes] = {};
        alignas(32) double mStickOT[kMaxModes] = {};   // output per unit modal velocity, squared, x decay time
    };
    static constexpr size_t kCacheSize = 24;
    static std::shared_ptr<const Tables> build(const Config& c, double sampleRate);
    static std::shared_ptr<const Tables> acquire(const Config& c, double sampleRate);
    std::shared_ptr<const Tables> mT;

    template <bool kHat> void run(float* outL, float* outR, int n);
    void solveContacts(const float wFree[kContacts], float F[kContacts]);
    alignas(32) float mX1[kMaxModes] = {}, mX0[kMaxModes] = {};                     // x[n], x[n-1] (metres)
    bool   mSavOn = false;                // the auxiliary stretch E is live (strong path)
    double mSavE = 0.0;                   // E at the last half step
    long   mStrongSamples = 0;            // samples run on the conservative update (introspection)
    float  strikeForceAt(int pos) const;

    // stroke
    int    mStrikePos = -1, mStrikeLen = 1;
    double mStrikeForce = 0.0;            // peak of the Hann force pulse (N)
    static constexpr int kStrikeMax = 4096;
    double mLastStrain = 0.0;
    float  mNextL = 0.0f, mNextP = 0.0f;  // stretch sums of the latest x, for the next sample
    float  mLastPeak = 0.0f;              // largest |output| of the last process() call

    // hi-hat contact, this voice's own state
    alignas(32) float mPu[kMaxModes] = {};   // scratch: contact force per mode
    double mPrevSlipPos[kContacts] = {};                  // slip coordinate at the end of last sample
    double mClutchPrev[3] = {};                           // each clutch coordinate at the last sample
    double mGap[kContacts] = {};                          // m, current (settle() ramps it)
    double mPrevPen[kContacts] = {};                      // penetration last sample (m)
    double mMaxRim = 0.0;
    long   mContactOn = 0, mContactSamples = 0, mImpacts = 0;
    bool   mWasInContact = false;
    double mSumN = 0.0, mSumT = 0.0;
    double mClampRate = 0.0;              // 1/s, see setHatClamp
    bool   mClamped = false;
};

#endif /* ShellCymbal_hpp */
