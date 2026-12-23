//
//  SnareWires.hpp
//
//  Snare wires as a contact problem, not a noise generator.
//
//  A set of coiled steel strands is stretched between the strainer and the butt end, across the
//  resonant (bottom) head, and pushed against it. Each strand is a string:
//
//    - It is a chain of kPoints masses along its length, joined by its tension (wave speed c, so
//      its fundamental fw = c / 2L), anchored at the snare beds a distance p inside the head's rest
//      plane. Pressed onto a flat head, a straight string carries its load at the beds; what keeps
//      the middle on the head is the tension pulling it back whenever it is bowed away.
//    - Every point meets the head where it lies (its own place on the head, so the head's shape
//      along the strand matters, not one number per strand). Where the head drops away faster
//      than the bowed string can follow, that part of the strand is left in flight; it lands
//      again a moment later, somewhere else along it, while other parts are still flying. A
//      strand chatters along its length many times per head cycle: the buzz's density.
//    - A landing is a momentum-conserving inelastic contact between that piece of strand and the
//      head's local mass. It rings the head's higher modes, it radiates as a point force on the
//      film (Cremer & Heckl), and it rings the strand's own coil modes.
//
//  What falls out, without scripting any of it: the rattle is locked to the head's vibration; it
//  grows with how hard the drum is hit; and it stops on its own once the head's motion decays.
//  Tension moves both the strings' speed and how far the beds press them in: loose strands are
//  lifted by small motions and swing back lazily, so the buzz is long and sloppy; tight ones only
//  leave the head on the first big cycles of a hard hit and snap straight back.
//
//  Framework-free, like ModalBank. The caller supplies the resonant head's (0,1)-pair displacement
//  at its centre per sample in metres (positive = out of the drum, towards the wires); the returned
//  sound is pressure at 1 m (Pa).
//
//  PROVENANCE: the contact mechanics and the radiation are physical. Estimates, marked: the number
//  of strings modelled and their spreads, the strands' mass and size, the coil mode table and
//  contact time, the snare-side film, and the tension -> (fw, bed depth) mapping.
//

#ifndef SnareWires_hpp
#define SnareWires_hpp

#include <cmath>
#include <cstdint>
#include "MembraneModes.hpp"
#include "Radiation.hpp"

class SnareWires {
public:
    static constexpr int kStrings = 8;               // each stands for kStrandsPer real strands
    static constexpr int kPoints  = 8;               // contact points along each
    static constexpr int kN       = kStrings * kPoints;

    void setSampleRate(double sr) {
        mSampleRate = sr;
        mPfHa = std::exp(-2.0 * M_PI * (kC / (2.0 * M_PI * kHeadRadius)) / sr);
        mPfLa = 1.0 - std::exp(-2.0 * M_PI * 10000.0 / sr);
        updateFilters();
        updatePreload();
        updateHead();
    }

    // 0 = loose (slow strings, shallow beds: long sloppy buzz), 1 = tight (fast strings, deep beds:
    // short crisp burst, and only a hard hit lifts them at all).
    void setTension(float t) {
        t = std::fmin(1.0f, std::fmax(0.0f, t));
        if (t == mTension) return;
        mTension = t;
        updatePreload();
    }

    // The snare-side head's own modes above its (0,1) (which the caller's coupled pair carries):
    // fReso is that head's in-vacuo (0,1) frequency, t60 its ring at the (0,1), tilt how much
    // faster the higher modes die.
    void setHead(double fReso, double t60, double tilt) {
        if (fReso == mHeadF && t60 == mHeadT60 && tilt == mHeadTilt) return;
        mHeadF = fReso; mHeadT60 = t60; mHeadTilt = tilt;
        updateHead();
    }

    void reset() {
        for (int k = 0; k < kHeadModes; ++k) mX1[k] = mX0[k] = 0.0f;
        for (int k = 0; k < kN; ++k) { mPos[k] = 0.0; mVel[k] = 0.0; mIn[k] = 1; }
        mHeadPrev = 0.0;
        mPfX = mPfH = mPfL = 0.0;
        for (int i = 0; i < kCoilModes; ++i)
            for (int s = 0; s < kStrings; ++s) mY1[i][s] = mY2[i][s] = 0.0f;
        for (int s = 0; s < kStrings; ++s) mHit[s] = 0.0f;
    }

    // Is the rattle over? (coil modes in m/s, head modes in m)
    bool isQuiet(double coilThreshold = 1.0e-5, double headThreshold = 1.0e-10) const {
        for (int k = 0; k < kN; ++k) if (!mIn[k]) return false;
        for (int i = 0; i < kCoilModes; ++i)
            for (int s = 0; s < kStrings; ++s) if (std::fabs(mY1[i][s]) >= coilThreshold) return false;
        for (int k = 0; k < mNHead; ++k) if (std::fabs(mX1[k]) >= headThreshold) return false;
        if (std::fabs(mPfL) > 1.0e-6 || std::fabs(mPfH) > 1.0e-6) return false;
        return true;
    }

    // One sample. `head` is the resonant head's (0,1)-pair displacement at its centre (m).
    float process(double head) {
        const double headVel = head - mHeadPrev;
        mHeadPrev = head;

        // The head's higher modes at each point (displacement and velocity this sample).
        alignas(32) float hm[kN] = {}, hmv[kN] = {};
        for (int q = 0; q < mNHead; ++q) {
            const float x = mX1[q], v = mX1[q] - mX0[q];
            const float* ph = mPhi[q];
            for (int k = 0; k < kN; ++k) { hm[k] += ph[k] * x; hmv[k] += ph[k] * v; }
        }

        // The strings: each point pulled by its neighbours (tension), the beds at -p (semi-implicit
        // Euler, per-sample units, neighbours from the last sample).
        double prev[kN];
        for (int k = 0; k < kN; ++k) prev[k] = mPos[k];
        alignas(32) float react[kN] = {};
        double slap = 0.0;
        for (int s = 0; s < kStrings; ++s) {
            const double K = mK[s], d = mDamp, bed = -mPreload[s];
            // the load the beds put on the head, spread along the strand: the head dents under the
            // wires (its rest shape follows them), so every piece presses on it, not just the ends
            const double a0 = 2.0 * K * mPreload[s] / kPoints;
            float hitS = 0.0f;
            for (int j = 0; j < kPoints; ++j) {
                const int k = s * kPoints + j;
                const double l = (j == 0) ? bed : prev[k - 1];
                const double r = (j == kPoints - 1) ? bed : prev[k + 1];
                mVel[k] += K * (l + r - 2.0 * prev[k]) - a0 - d * mVel[k];
                mPos[k] += mVel[k];

                const double h  = head * mReach[k] + hm[k];
                const double hv = headVel * mReach[k] + hmv[k];
                if (mPos[k] <= h + 1.0e-12) {   // (within a picometre: one resting with no net force on it)
                    // the steady load (the beds' pull on the end points, the spread load on all),
                    // which the head's rest shape holds
                    const double sv = mVel[k] + a0 + ((j == 0 || j == kPoints - 1) ? K * mPreload[s] : 0.0);
                    if (!mIn[k]) {
                        const double closing = (hv - sv) * mSampleRate;
                        if (closing > 0.0) hitS += (float)closing;   // m/s
                    }
                    // inelastic, momentum-conserving: the piece and the head's local mass end at a
                    // common speed (the (0,1) pair, driven by the whole drum, does not feel it)
                    const double vc = hv + (sv - hv) * mMu[k] / (1.0 + mMu[k]);
                    react[k] = (float)(vc - sv);
                    if (!mIn[k]) slap += vc - sv;
                    mPos[k] = h;
                    mVel[k] = vc;
                    mIn[k] = 1;
                } else {
                    mIn[k] = 0;
                }
            }
            mHit[s] += hitS * (float)(1.0 / kPoints);   // a piece of 1/kPoints of the strand
        }

        // The slaps radiate straight from where they land: a point force F on a film whose waves
        // are slower than sound, |p| = rho F / (2 sqrt2 pi m'' r) (Cremer & Heckl, the infinite
        // plate below coincidence), above ka ~ 1, rolled off by the contact (~10 kHz).
        {
            const double F = slap * kPointKg * mSampleRate * mSampleRate;   // N
            const double hp = F - mPfX;  mPfX = F;
            mPfH = mPfHa * (mPfH + hp);
            mPfL += mPfLa * (mPfH - mPfL);
        }

        // The reactions on the head's higher modes, and what those modes radiate.
        alignas(32) float fq[kHeadModesPad] = {};
        for (int k = 0; k < kN; ++k) {
            const float rk = react[k];
            if (rk == 0.0f) continue;
            const float* pt = mPhiT[k];
            for (int q = 0; q < kHeadModesPad; ++q) fq[q] += pt[q] * rk;
        }
        double headOut = 0.0;
        for (int q = 0; q < mNHead; ++q) {
            float xn = mA1[q] * mX1[q] + mA2[q] * mX0[q] - mKick[q] * fq[q];
            if (std::fabs(xn) < 1.0e-20f) xn = 0.0f;
            headOut += mRad[q] * (xn - mX1[q]);         // mRad: Pa per (m per sample)
            mX0[q] = mX1[q];
            mX1[q] = xn;
        }

        // Each string's coil modes: rung by its landings, damped while it lies on the head.
        float coil = 0.0f;
        alignas(32) float onHead[kStrings];
        for (int s = 0; s < kStrings; ++s) {
            int c = 0;
            for (int j = 0; j < kPoints; ++j) c += mIn[s * kPoints + j];
            onHead[s] = (float)c * (1.0f / kPoints);
        }
        for (int i = 0; i < kCoilModes; ++i) {
            float* __restrict y1 = mY1[i]; float* __restrict y2 = mY2[i];
            const float* a1f = mA1f[i]; const float* a2f = mA2f[i]; const float* a1c = mA1c[i]; const float* a2c = mA2c[i];
            const float* bi = mBi[i];
            float acc = 0.0f;
            for (int s = 0; s < kStrings; ++s) {
                const float c  = onHead[s];
                const float a1 = a1f[s] + c * (a1c[s] - a1f[s]);
                const float a2 = a2f[s] + c * (a2c[s] - a2f[s]);
                float y = bi[s] * mHit[s] + a1 * y1[s] - a2 * y2[s];
                if (std::fabs(y) < 1.0e-20f) y = 0.0f;
                y2[s] = y1[s];
                y1[s] = y;
                acc += mSign[s] * y;
            }
            coil += acc * mCoilRad[i];
        }
        for (int s = 0; s < kStrings; ++s) mHit[s] = 0.0f;
        return (float)(coil + headOut + kPointRad * mPfL);
    }

private:
    void updateFilters() {
        for (int i = 0; i < kCoilModes; ++i)
            for (int s = 0; s < kStrings; ++s) {
                const double f  = std::fmin(kCoilHz[i] * kTuneSpread[(s + 5 * i) % kStrings], 0.45 * mSampleRate);
                const double w  = 2.0 * M_PI * f / mSampleRate;
                const double rf = std::exp(-6.9078 / (kCoilT60[i] * mSampleRate));
                const double rc = std::exp(-6.9078 / (kCoilT60[i] * kOnHeadT60 * mSampleRate));
                mA1f[i][s] = (float)(2.0 * rf * std::cos(w)); mA2f[i][s] = (float)(rf * rf);
                mA1c[i][s] = (float)(2.0 * rc * std::cos(w)); mA2c[i][s] = (float)(rc * rc);
                const double x = f * kContactSec;   // Hann pulse spectrum, 1 at DC
                const double hann = (x < 1e-6) ? 1.0
                    : std::fabs(std::sin(M_PI * x) / (M_PI * x * (1.0 - x * x + 1e-9)));
                mBi[i][s] = (float)(std::sin(w) * kCoilGain[i] / coilNorm() * hann);
            }
        // a thin cylinder, a dipole across it, sigma = (pi^2/4)(ka)^3 (capped at 1), over its
        // surface 2 pi a L; |p| at 1 m (sphere average) per m/s. Each string stands for
        // kStrandsPer strands, ringing independently: sqrt(kStrandsPer).
        for (int i = 0; i < kCoilModes; ++i) {
            const double ka = 2.0 * M_PI * kCoilHz[i] / kC * kCoilRadius;
            const double sig = std::fmin(1.0, 0.25 * M_PI * M_PI * ka * ka * ka);
            const double S = 2.0 * M_PI * kCoilRadius * kStrandLength;
            mCoilRad[i] = (float)(kRhoC * std::sqrt(sig * S / (4.0 * M_PI)) / kListenR * std::sqrt(kStrandsPer));
        }
        for (int s = 0; s < kStrings; ++s) mSign[s] = (s & 1) ? -1.0f : 1.0f;
    }

    // Estimates: the strainer's tension sets the strings' fundamental and how deep the beds press
    // them in together. A chain of kPoints with fixed ends has its lowest mode at
    // 2 sqrt(K) sin(pi / 2(kPoints+1)) (per sample): K from fw.
    void updatePreload() {
        const double fw = 50.0 * std::pow(3.0, (double)mTension);     // Hz: 50 .. 150 (a 0.3 m strand, ~5-45 N)
        const double p  = 3.0e-5 * std::pow(10.0, (double)mTension);  // m: bed depth 0.03 .. 0.3 mm
        const double sn = std::sin(M_PI / (2.0 * (kPoints + 1)));
        for (int s = 0; s < kStrings; ++s) {
            const double w = 2.0 * M_PI * fw * kTuneSpread[s] / mSampleRate;
            const double sq = w / (2.0 * sn);
            mK[s]       = sq * sq;
            mPreload[s] = p * kPreloadSpread[s];
        }
        // a coiled strand in air, lightly damped: T60 ~ 0.15 s
        mDamp = 2.0 * 6.9078 / (0.15 * mSampleRate);
    }

    // Estimates: the strings' tensions differ by about +-20% and their bed depths by +-30%.
    static constexpr double kTuneSpread[kStrings]    = { 0.84, 1.02, 1.13, 0.91, 0.95, 1.17, 1.21, 0.86 };
    static constexpr double kPreloadSpread[kStrings] = { 0.70, 1.05, 1.20, 0.92, 0.85, 1.25, 1.30, 0.75 };

    // Where each point lies on the head (unit disc): strands along x across the middle, spanning
    // kStrandLength between the beds, the set kSetWidth wide.
    void pointPlace(int k, double& r, double& th) const {
        const int s = k / kPoints, j = k % kPoints;
        const double x = (-0.5 + (j + 1.0) / (kPoints + 1.0)) * kStrandLength;
        const double y = (-0.5 + (s + 0.5) / kStrings) * kSetWidth;
        r = std::sqrt(x * x + y * y) / kHeadRadius;
        th = std::atan2(y, x);
    }

    static constexpr int kHeadModes = 12;
    static constexpr int kHeadModesPad = 16;
    void updateHead() {
        const double j01 = kMembraneIndex[0].j;
        for (int k = 0; k < kN; ++k) {
            double r, th; pointPlace(k, r, th);
            mReach[k] = std::cyl_bessel_j(0, j01 * std::fmin(1.0, r));
        }
        mNHead = 0;
        if (!(mHeadF > 0.0)) return;
        for (int i = 1; i < kMembraneIndexCount && mNHead < kHeadModes; ++i) {
            const MembraneModeIndex& md = kMembraneIndex[i];
            const double f = mHeadF * md.j / j01;
            if (f > 0.45 * mSampleRate) break;
            const double w = 2.0 * M_PI * f / mSampleRate;
            const double t60 = mHeadT60 * std::pow(md.j / j01, -mHeadTilt);
            const double rr = std::exp(-6.9078 / (std::fmax(0.005, t60) * mSampleRate));
            const int q = mNHead++;
            mA1[q] = (float)(2.0 * rr * std::cos(w));
            mA2[q] = (float)(-rr * rr);
            mB[q]  = (float)(std::sin(w) / w);
            // shapes with integral phi^2 = 1 on the unit disc (modal mass sigma a^2); the cos twin
            // about the wires' line (the sin twins are near-symmetric to them and barely driven)
            const double norm = 1.0 / (std::sqrt(M_PI) * std::fabs(std::cyl_bessel_j(md.m + 1, md.j)))
                              * (md.m == 0 ? 1.0 : std::sqrt(2.0));
            double s2 = 0.0;
            for (int k = 0; k < kN; ++k) {
                double r, th; pointPlace(k, r, th);
                mPhi[q][k] = (float)(norm * std::cyl_bessel_j(md.m, md.j * std::fmin(1.0, r)) * std::cos(md.m * th));
                mPhiT[k][q] = mPhi[q][k];
                s2 += (double)mPhi[q][k] * mPhi[q][k];
            }
            // the pieces' momentum into the mode, mass ratio m_pt / (sigma a^2) per unit shape,
            // shared among the pieces that land on it together (the rigid limit: passive)
            mKick[q] = (float)(mB[q] * kMassRatio / (1.0 + kMassRatio * s2));
            // radiation, |p| at 1 m per modal velocity (sphere average): multipoles at low ka, the
            // rim beyond (the film's waves are slower than sound: Radiation.hpp)
            const double a = kHeadRadius, kw = 2.0 * M_PI * f / kC;
            const double cm = 2.0 * M_PI * a * mHeadF / j01;
            const double sE = Radiation::edge(cm / kC, kw, 2.0 * M_PI * a, M_PI * a * a);
            double sig;
            if (md.m == 0) {
                const double I0 = 2.0 * std::sqrt(M_PI) / md.j;
                sig = Radiation::combine(kw * kw * a * a * I0 * I0 / (4.0 * M_PI), sE);
            } else {
                const double x = std::pow(0.5 * kw * a, 2.0 * (md.m + 1));
                sig = Radiation::combine(x / (1.0 + x), sE);
            }
            mRad[q] = (float)(kRhoC * a * std::sqrt(sig / (4.0 * M_PI)) / kListenR * mSampleRate);
        }
        for (int k = 0; k < kN; ++k) {
            double s2 = 0.0;
            for (int q = 0; q < mNHead; ++q) s2 += (double)mPhi[q][k] * mPhi[q][k];
            mMu[k] = kMassRatio * s2;
        }
    }

    // The snare-side head (a 14" drum) and the strands (estimates): a 3 mil film (~0.11 kg/m^2);
    // a 20-strand set (~1.8 g a strand, its end plates aside), each strand a coil ~2 mm across
    // spanning 0.3 m; the set ~7 cm wide. kStrings strings stand for it, each carrying
    // kStrandsPer strands' mass, in kPoints pieces.
    static constexpr double kHeadRadius   = 7.0 * 0.0254;
    static constexpr double kResoSigma    = 0.11;
    static constexpr double kStrandKg     = 0.0018;
    static constexpr double kStrandsPer   = 20.0 / kStrings;
    static constexpr double kPointKg      = kStrandKg * kStrandsPer / kPoints;
    static constexpr double kMassRatio    = kPointKg / (kResoSigma * kHeadRadius * kHeadRadius);
    static constexpr double kCoilRadius   = 0.001;
    static constexpr double kStrandLength = 0.30;
    static constexpr double kSetWidth     = 0.07;
    static constexpr double kC = 343.0, kRhoC = 1.2 * 343.0, kListenR = 1.0;
    static constexpr double kPointRad = 1.2 / (2.0 * 1.41421356 * M_PI * kResoSigma * kListenR);   // Pa per N

    // Estimates: the coiled strands' own ringing. Inharmonic (a helix under tension is a stiff,
    // dispersive spring), bright, and short.
    static constexpr int    kCoilModes = 10;
    static constexpr double kCoilHz[kCoilModes]   = { 2350.0, 3170.0, 4480.0, 5730.0, 7390.0, 9610.0,
                                                      11200.0, 12900.0, 14600.0, 16500.0 };
    static constexpr double kCoilT60[kCoilModes]  = { 0.090, 0.075, 0.060, 0.050, 0.040, 0.030,
                                                      0.026, 0.023, 0.020, 0.018 };
    static constexpr double kCoilGain[kCoilModes] = { 1.00, 0.95, 0.95, 0.90, 0.90, 0.85,
                                                      0.85, 0.80, 0.75, 0.70 };
    static double coilNorm() {
        double e = 0.0;
        for (int i = 0; i < kCoilModes; ++i) e += kCoilGain[i] * kCoilGain[i];
        return std::sqrt(e);
    }
    static constexpr double kContactSec = 6.0e-5;  // steel on a plastic film (Hertz, estimate)
    static constexpr double kOnHeadT60  = 0.3;     // a string lying on the head: its ring times this

    double   mSampleRate = 48000.0;
    float    mTension    = -1.0f;   // forces the first setTension through
    double   mK[kStrings] = {}, mPreload[kStrings] = {}, mDamp = 0.0;
    double   mPos[kN] = {}, mVel[kN] = {}, mReach[kN] = {}, mMu[kN] = {};
    uint8_t  mIn[kN] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                         1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
    double   mHeadPrev = 0.0;
    double   mPfX = 0.0, mPfH = 0.0, mPfL = 0.0, mPfHa = 1.0, mPfLa = 1.0;
    double   mHeadF = 0.0, mHeadT60 = 0.0, mHeadTilt = 0.0;
    int      mNHead = 0;
    float    mA1[kHeadModes] = {}, mA2[kHeadModes] = {}, mB[kHeadModes] = {}, mRad[kHeadModes] = {}, mKick[kHeadModes] = {};
    alignas(32) float mPhi[kHeadModes][kN] = {};
    alignas(32) float mPhiT[kN][kHeadModesPad] = {};
    float    mX1[kHeadModes] = {}, mX0[kHeadModes] = {};
    float    mCoilRad[kCoilModes] = {};
    alignas(32) float mA1f[kCoilModes][kStrings] = {}, mA2f[kCoilModes][kStrings] = {};
    alignas(32) float mA1c[kCoilModes][kStrings] = {}, mA2c[kCoilModes][kStrings] = {};
    alignas(32) float mBi[kCoilModes][kStrings] = {};
    alignas(32) float mY1[kCoilModes][kStrings] = {}, mY2[kCoilModes][kStrings] = {};
    alignas(32) float mHit[kStrings] = {}, mSign[kStrings] = {};
};

#endif /* SnareWires_hpp */
