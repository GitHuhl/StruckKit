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
    };

    void setSampleRate(double sr);
    void configure(const Config& c);
    void reset();

    // velocity 0..1 maps to a stick speed of 0 .. kMaxStickSpeed; contact in seconds.
    void strike(float velocity, double contactSec);

    void process(float* outL, float* outR, int n);

    int    modeCount() const { return mCount; }
    double topFrequency() const { return mTopHz; }
    double strain() const { return mLastStrain; }   // |e|, for inspection

private:
    void rebuild();

    double mSampleRate = 48000.0;
    Config mConfig;
    bool   mConfigured = false;

    int    mCount = 0, mPadded = 0;
    double mTopHz = 0.0;
    // per mode (structure of arrays, fixed and aligned so the per-sample loops vectorise)
public:
    static constexpr int kMaxModes = 4096;
private:
    alignas(32) float mA1[kMaxModes] = {}, mA2[kMaxModes] = {}, mC[kMaxModes] = {};  // x[n+1] = A1 x[n] + A2 x[n-1] + C F[n]
    alignas(32) float mX1[kMaxModes] = {}, mX0[kMaxModes] = {};                     // x[n], x[n-1] (metres)
    alignas(32) float mStrike[kMaxModes] = {};                                      // phi_k at the strike point
    alignas(32) float mAk[kMaxModes] = {}, mBk[kMaxModes] = {};                     // stretch coupling
    alignas(32) float mOutL[kMaxModes] = {}, mOutR[kMaxModes] = {};                 // velocity -> output
    double mTwoC = 0.0;                   // 2 C (N/m^2 * m^2 = N.m): force scale of the stretch

    // stroke
    int    mStrikePos = -1, mStrikeLen = 1;
    double mStrikeForce = 0.0;            // peak of the Hann force pulse (N)
    double mLastStrain = 0.0;
    float  mNextL = 0.0f, mNextP = 0.0f;  // stretch sums of the latest x, for the next sample
};

#endif /* ShellCymbal_hpp */
