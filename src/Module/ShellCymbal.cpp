//
//  ShellCymbal.cpp
//

#include "ShellCymbal.hpp"
#include "PlateModes.hpp"

#include <algorithm>
#include <cmath>
#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#define SHELL_FTZ 1
#endif

namespace {

// B20 bronze (textbook), as in Cymbal.
constexpr double kYoung   = 1.0e11;
constexpr double kDensity = 8600.0;
constexpr double kPoisson = 0.33;
const double kBendingSpeed = std::sqrt(kYoung / (12.0 * kDensity * (1.0 - kPoisson * kPoisson)));
const double kSheetSpeed   = std::sqrt(kYoung / kDensity);

constexpr double kSpeedOfSound = 343.0;
constexpr double kRadiationKa  = 2.0;     // as Cymbal

// --- set by ear ---
constexpr double kInPlaneFactor = 0.3;    // free edge: real mid-surface strain vs Berger's uniform
// A crash stroke is the stick's shoulder with the arm behind it, not a light tip tap: an effective
// mass of ~80 g at up to ~10 m/s (estimates). At that, an 18" rim swings several thicknesses and
// the stretching matters; a soft stroke stays nearly linear.
constexpr double kRestitution   = 0.5;
constexpr double kSplit         = 0.004;  // +- imperfection splitting of m > 0 pairs, as Cymbal
constexpr double kMicAngle      = 0.35;   // rad, as Cymbal
constexpr double kOutputGain    = 0.012;  // m/s of modal velocity -> output units

// Hi-hat contact: Hertz, F = K pen^1.5 (1 + lambda dpen/dt), K = (4/3) E* sqrt(R) for bronze on
// bronze (E* = E / (2 (1 - nu^2))) with R the rounding of the rims where they meet (estimate), and
// lambda the Hunt-Crossley loss of a bronze-on-bronze impact (restitution ~0.7 at ~0.1 m/s; estimate).
constexpr double kRimRadius   = 0.001;   // m
// Rim friction: dry bronze on bronze, Coulomb, smoothed to viscous below kSlipEps (estimate).
constexpr double kFriction    = 0.25;
constexpr double kSlipEps     = 1.0e-3;  // m/s
// Felt clutch (estimates): dashpots on the centre's up-down motion and on its tilt.
constexpr double kClutchTrans = 30.0;    // N s / m
constexpr double kClutchTilt  = 0.02;    // N m s / rad
constexpr double kHuntCrossley = 2.0;    // s/m
// Closed hat line contact: normal micro-impact loss per unit line load (s/m, set by ear).
constexpr double kLineNormalLoss = 0.5;
// Under the line load most of the rim sticks and only part of it slips (partial slip), so the
// friction acts as a softer dashpot than the point contacts' kSlipEps (set by ear, so a pressed
// hat dies in ~0.1 s as a closed hat does).
constexpr double kLineSlipEps    = 6.7e-3;   // m/s
// Bottom hat cymbal (estimates): thickness relative to the top, how far up its modes go, how
// much it radiates past the top cymbal, and how many resonators it takes from the budget.
constexpr double kBottomThick     = 1.25;
constexpr double kBottomMaxHz     = 12000.0;
constexpr double kBottomRadiation = 0.6;
constexpr int    kBottomBudget    = 1024;
// Top hat cymbal on its clutch (estimates): the lift against the foot on the pedal spring, the
// rocking on the clutch felts, and how damped the felt leaves them.
constexpr double kRigidLiftHz = 30.0;
constexpr double kRigidTiltHz = 60.0;
constexpr double kRigidQ      = 2.0;

inline uint32_t hashMode(uint32_t seed, int m, int n) {
    uint32_t h = seed * 0x9E3779B1u ^ (uint32_t)(m * 0x85EBCA77u) ^ (uint32_t)(n * 0xC2B2AE3Du);
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return h;
}
inline double unit(uint32_t h) { return (double)(h & 0xFFFFFF) / (double)0x1000000; }

// Shape of a mode at radius r on the unit disc (table or WKB), normalised: integral_unit phi^2 = 1
// (the cos(m theta) factor included).
inline double shapeAt(int table, int m, double lam, double r) {
    return (table >= 0) ? Plate::tableShape(kPlateModes[table], r) : Plate::wkbShape(m, lam, std::min(r, 0.999));
}

} // namespace

void ShellCymbal::setSampleRate(double sr) {
    if (sr <= 0.0 || sr == mSampleRate) return;
    mSampleRate = sr;
    if (mConfigured) rebuild();
}

bool ShellCymbal::Config::operator==(const Config& o) const {
    return diameterInch == o.diameterInch && thicknessMm == o.thicknessMm && domeRise == o.domeRise
        && lossFactor == o.lossFactor && maxT60 == o.maxT60 && strikeRadius == o.strikeRadius
        && maxFreq == o.maxFreq && maxModes == o.maxModes && nonlinear == o.nonlinear && seed == o.seed
        && tipMass == o.tipMass && maxStickSpeed == o.maxStickSpeed && hat == o.hat
        && hatGapMm == o.hatGapMm && hatTiltMm == o.hatTiltMm && hatPressN == o.hatPressN;
}

void ShellCymbal::configure(const Config& c) {
    if (mConfigured && c == mConfig) return;
    mConfig = c;
    mConfigured = true;
    rebuild();
}

void ShellCymbal::reset() {
    mLastPeak = 0.0f;
    mNextL = mNextP = 0.0f;
    for (int j = 0; j < kContacts; ++j) { mGap[j] = mGapTarget[j]; mPrevPen[j] = 0.0; mPrevSlipPos[j] = 0.0; }
    for (Sparse& sp : mClutch) sp.prev = 0.0;
    mMaxRim = 0.0; mContactOn = mContactSamples = 0; mImpacts = 0; mWasInContact = false; mSumN = mSumT = 0.0;
    std::fill_n(mX1, kMaxModes, 0.0f);
    std::fill_n(mX0, kMaxModes, 0.0f);
    mStrikePos = -1;
}

void ShellCymbal::rebuild() {
    const Config& c = mConfig;
    const double a   = 0.5 * c.diameterInch * 0.0254;
    const double h   = c.thicknessMm * 1e-3;
    const double A   = M_PI * a * a;
    const double cp  = h * kBendingSpeed / (2.0 * M_PI * a * a);
    const double Rc  = a / (2.0 * c.domeRise);
    const double fRing = kSheetSpeed / (2.0 * M_PI * Rc);
    const double fMax  = std::min(c.maxFreq, 0.45 * mSampleRate);
    const double dt    = 1.0 / mSampleRate;


    struct Cand { double f; int m; int n; double lam; int table; };
    // Every mode of a plate below fTop, frequency-sorted. cpX / fRingX: that plate's bending and
    // ring constants.
    auto collect = [&](double cpX, double fRingX, double fTop) {
        auto fOf = [&](int m, int n, double lam) {
            const double fp = cpX * lam * lam;
            const double nn = (double)(n + 1);
            const double g  = nn * nn / (nn * nn + 0.25 * m * m);
            return std::sqrt(fp * fp + g * fRingX * fRingX);
        };
        std::vector<Cand> v;
        for (int k = 0; k < kPlateModeCount; ++k) {
            const PlateModeIndex& p = kPlateModes[k];
            const double f = fOf(p.m, p.n, p.lam);
            if (f < fTop) v.push_back({ f, p.m, p.n, p.lam, k });
        }
        for (int m = 0; ; ++m) {
            bool any = false;
            for (int n = 0; ; ++n) {
                const double lam = Plate::wkbLambda(m, n);
                if (lam < kPlateTableLamMax) continue;
                const double f = fOf(m, n, lam);
                if (f >= fTop) break;
                v.push_back({ f, m, n, lam, -1 });
                any = true;
            }
            if (!any && (double)m > kPlateTableLamMax) break;
        }
        std::sort(v.begin(), v.end(), [](const Cand& x, const Cand& y) { return x.f < y.f; });
        return v;
    };
    const std::vector<Cand> all = collect(cp, fRing, fMax);
    const bool pressed = c.hat && c.hatPressN > 0.0;
    const bool bottom  = c.hat && !pressed;   // a free bottom cymbal only matters while they can part

    std::vector<float> A1, A2, C, St, Ak, Bk, OL, OR;
    std::vector<float> Rim[kContacts], Slip[kContacts];
    const double rS = std::min(c.strikeRadius, 0.999);
    mTopHz = 0.0;
    const int budget = std::min(c.maxModes, kMaxModes);

    // One plate's modes into the arrays. isBottom: the lower hat cymbal (no stick, no stretch:
    // it is only ever pushed by the rim contact, gently), its rim seen from the top cymbal's side
    // (the contact acts on the gap, top minus bottom, so its rim and slip enter with the other sign).
    auto emit = [&](const std::vector<Cand>& list, double hX, double aX, double t60Cap, double radGain,
                    uint32_t seed, bool isBottom, int cap) {
        const double massX = kDensity * hX * aX * aX;
        const double fRadX = kRadiationKa * kSpeedOfSound / (2.0 * M_PI * aX);
        // Closed hat: the pedal presses the rims together all the way round. Bronze on bronze
        // under that line load micro-slips as the plate bends: dry friction, mu p, regularised to a
        // dashpot below kLineSlipEps, on each mode's in-plane slip at the rim ((h/2) dphi/dr), plus the
        // loss of the normal micro-impacts along the line (kLineNormalLoss, set by ear). Round a
        // full circle the line integral is diagonal in m, so each mode just gets its own extra
        // loss (cross terms between modes of equal m, different n, dropped).
        const double pLine = pressed ? c.hatPressN / (2.0 * M_PI * aX) : 0.0;   // N per metre of rim
        const double cT = kFriction * pLine / kLineSlipEps;                          // N s / m^2
        const double cN = kLineNormalLoss * pLine;                               // N s / m^2
        for (const Cand& x : list) {
            const int need = (x.m == 0) ? 1 : 2;
            if ((int)A1.size() + need > cap) break;
            if (!isBottom) mTopHz = x.f;

            const double phiS = isBottom ? 0.0 : shapeAt(x.table, x.m, x.lam, rS);
            double mean = 0.0;
            if (x.m == 0 && !isBottom) {
                const int Q = 256;
                for (int q = 0; q < Q; ++q) {
                    const double r = (q + 0.5) / Q;
                    mean += shapeAt(x.table, 0, x.lam, r) * r;
                }
                mean *= 2.0 * M_PI / Q;
            }
            const double ak  = isBottom ? 0.0 : 2.0 / (M_PI * Rc) * mean;
            const double bk  = isBottom ? 0.0 : x.lam * x.lam / (2.0 * M_PI * aX * aX);
            const double rad = (x.f / fRadX) / std::sqrt(1.0 + (x.f / fRadX) * (x.f / fRadX));
            double t60 = std::max(0.02, std::min(t60Cap, 2.2 / (c.lossFactor * x.f)));
            const double phiR  = (c.hat) ? shapeAt(x.table, x.m, x.lam, 0.999) : 0.0;
            const double dPhiR = (c.hat) ? (phiR - shapeAt(x.table, x.m, x.lam, 0.989)) / 0.010 : 0.0;
            const double slipK = 0.5 * hX * dPhiR / aX;      // in-plane slip at the rim per unit x
            if (pressed && !isBottom) {
                // line integral of (shape)^2 round the rim: 2 pi a (m = 0), pi a (each twin)
                const double ring = (x.m == 0 ? 2.0 : 1.0) * M_PI * aX;
                const double d = (cT * slipK * slipK + cN * phiR * phiR) * ring;    // N s / m
                const double sigma = d / (2.0 * massX);                               // 1/s
                t60 = 1.0 / (1.0 / t60 + sigma / 6.907755);
            }
            const uint32_t hsh = hashMode(seed, x.m, x.n);
            const double psi = 2.0 * M_PI * unit(hsh);
            const double eps = kSplit * (2.0 * unit(hsh >> 7 ^ 0x5A5A5A) - 1.0);

            for (int part = 0; part < need; ++part) {
                auto ang = [&](double th) {
                    if (x.m == 0) return 1.0;
                    const double ph = x.m * (th - psi);
                    return part == 0 ? std::cos(ph) : std::sin(ph);
                };
                const double f = (x.m == 0) ? x.f : x.f * (part == 0 ? 1.0 - eps : 1.0 + eps);
                const double w = 2.0 * M_PI * f;
                const double r = std::exp(-6.907755 / (t60 * mSampleRate));
                A1.push_back((float)(2.0 * r * std::cos(w * dt)));
                A2.push_back((float)(-r * r));
                // impulse-invariant force gain: a force F held for one sample (impulse F dt) rings the
                // mode at amplitude F dt / (M w), and the first sample is that times sin(w dt).
                C.push_back((float)(dt * std::sin(w * dt) / (massX * w)));
                St.push_back((float)(phiS * ang(0.0)));
                Ak.push_back((float)ak);            // m = 0 only, so no angular factor
                Bk.push_back((float)bk);
                // Output: velocity (x[n] - x[n-1]) / dt; fold 1/dt into the gain.
                const double g = kOutputGain * radGain * rad / dt;
                OL.push_back((float)(g * ang(+kMicAngle)));
                OR.push_back((float)(g * ang(-kMicAngle)));
                const double sgn = isBottom ? -1.0 : 1.0;
                for (int j = 0; j < kContacts; ++j) {
                    const double th = 2.0 * M_PI * j / kContacts + 0.4;   // off the stroke line
                    Rim[j].push_back((float)(bottom ? sgn * phiR * ang(th) : 0.0));
                    // the top's underside and the bottom's top side slip opposite ways for the
                    // same bend, so the bottom's slip adds to the relative slip with this sign
                    Slip[j].push_back((float)(bottom ? slipK * ang(th) : 0.0));
                }
            }
        }
    };
    emit(all, h, a, c.maxT60, 1.0, c.seed, false, bottom ? std::max(8, budget - kBottomBudget) : budget);
    if (bottom) {
        // The top hat cymbal's rigid-body motion on its clutch: it lifts and sinks against the
        // pedal spring (the foot) and rocks on the clutch felts. A stick on the edge tips the
        // whole cymbal, and that, more than its bending, is what slaps the rim onto the bottom
        // cymbal in a half-open hat. Shapes on the unit disc normalised like the plate modes
        // (integral phi^2 = 1): lift 1/sqrt(pi), tilt (2/sqrt(pi)) r cos / sin theta. No
        // stretch, no slip, barely any sound of their own (they radiate as a tiny dipole).
        const double massX = kDensity * h * a * a;
        const double lift = 1.0 / std::sqrt(M_PI), tilt = 2.0 / std::sqrt(M_PI);
        struct Rigid { double f, q; int kind; };   // kind 0 lift, 1 tilt cos, 2 tilt sin
        const Rigid rig[3] = { { kRigidLiftHz, kRigidQ, 0 }, { kRigidTiltHz, kRigidQ, 1 }, { kRigidTiltHz * 1.07, kRigidQ, 2 } };
        for (const Rigid& g : rig) {
            const double w = 2.0 * M_PI * g.f;
            const double r = std::exp(-w / (2.0 * g.q) * dt);
            auto shape = [&](double rr, double th) {
                return g.kind == 0 ? lift : tilt * rr * (g.kind == 1 ? std::cos(th) : std::sin(th));
            };
            A1.push_back((float)(2.0 * r * std::cos(w * dt)));
            A2.push_back((float)(-r * r));
            C.push_back((float)(dt * std::sin(w * dt) / (massX * w)));
            St.push_back((float)shape(rS, 0.0));
            Ak.push_back(0.0f); Bk.push_back(0.0f);
            OL.push_back(0.0f); OR.push_back(0.0f);
            for (int j = 0; j < kContacts; ++j) {
                const double th = 2.0 * M_PI * j / kContacts + 0.4;
                Rim[j].push_back((float)shape(1.0, th));
                Slip[j].push_back(0.0f);
            }
        }
    }
    mNTop = (int)A1.size();
    if (bottom) {
        // The bottom cymbal: same size, heavier (hat pairs: a heavier bottom), held by its cup on
        // the stand's felt; below the top cymbal, so it radiates partly shadowed (set by ear).
        const double hB = h * kBottomThick;
        const double cpB = hB * kBendingSpeed / (2.0 * M_PI * a * a);
        const std::vector<Cand> allB = collect(cpB, fRing, std::min(fMax, kBottomMaxHz));
        emit(allB, hB, a, c.maxT60, kBottomRadiation, c.seed * 7 + 3, true, budget);
    }
    mCount  = (int)A1.size();
    mPadded = (mCount + 7) / 8 * 8;
    const std::vector<float>* src[8] = { &A1, &A2, &C, &St, &Ak, &Bk, &OL, &OR };
    float* dst[8] = { mA1, mA2, mC, mStrike, mAk, mBk, mOutL, mOutR };
    for (int j = 0; j < 8; ++j) {
        std::fill_n(dst[j], kMaxModes, 0.0f);
        std::copy(src[j]->begin(), src[j]->end(), dst[j]);
    }
    for (int j = 0; j < kContacts; ++j) {
        std::fill_n(mRim[j], kMaxModes, 0.0f);
        std::fill_n(mSlip[j], kMaxModes, 0.0f);
        if (bottom) {
            std::copy(Rim[j].begin(), Rim[j].end(), mRim[j]);
            std::copy(Slip[j].begin(), Slip[j].end(), mSlip[j]);
        }
        mGt[j] = 0.0;
        for (int k = 0; k < mCount; ++k) mGt[j] += (double)mC[k] * mSlip[j][k] * mSlip[j][k];
    }
    // Felt clutch: which modes move the centre (m = 0: up-down) or tilt it (m = 1, about the x and
    // y axes), and by how much. Only on hats.
    for (Sparse& sp : mClutch) { sp.idx.clear(); sp.g.clear(); sp.G = 0.0; sp.prev = 0.0; }
    if (bottom) {
        mClutch[0].c = kClutchTrans;
        mClutch[1].c = mClutch[2].c = kClutchTilt;
        int k = 0;
        for (const Cand& x : all) {
            const int need = (x.m == 0) ? 1 : 2;
            if (k + need > mNTop) break;
            if (x.m == 0) {
                const double g0 = shapeAt(x.table, 0, x.lam, 0.0);
                mClutch[0].idx.push_back(k); mClutch[0].g.push_back((float)g0);
            } else if (x.m == 1) {
                // slope at the centre (per metre), split into the two tilt axes by orientation
                const double d0 = shapeAt(x.table, 1, x.lam, 0.01) / 0.01 / a;
                const uint32_t hsh = hashMode(c.seed, x.m, x.n);
                const double psi = 2.0 * M_PI * unit(hsh);
                for (int part = 0; part < 2; ++part) {
                    // cos(theta - psi) / sin(theta - psi) as a gradient: x-component and y-component
                    const double gx = part == 0 ? std::cos(psi) : -std::sin(psi);
                    const double gy = part == 0 ? std::sin(psi) :  std::cos(psi);
                    mClutch[1].idx.push_back(k + part); mClutch[1].g.push_back((float)(d0 * gx));
                    mClutch[2].idx.push_back(k + part); mClutch[2].g.push_back((float)(d0 * gy));
                }
            }
            k += need;
        }
        for (Sparse& sp : mClutch)
            for (size_t q = 0; q < sp.idx.size(); ++q) sp.G += (double)mC[sp.idx[q]] * sp.g[q] * sp.g[q];
    }
    for (int j = 0; j < kContacts; ++j) {
        mDL[j] = mDR[j] = mDA[j] = 0.0;
        for (int i = 0; i < kContacts; ++i) mG[j][i] = 0.0;
        for (int k = 0; k < mCount; ++k) {
            mDL[j] += (double)mC[k] * mRim[j][k] * mOutL[k];
            mDR[j] += (double)mC[k] * mRim[j][k] * mOutR[k];
            mDA[j] += (double)mC[k] * mRim[j][k] * mAk[k];
            for (int i = 0; i < kContacts; ++i) mG[j][i] += (double)mC[k] * mRim[j][k] * mRim[i][k];
        }
        // rest gap around the rim, tilted by the clutch
        const double th = 2.0 * M_PI * j / kContacts + 0.4;
        mGapTarget[j] = (c.hatGapMm + c.hatTiltMm * std::cos(th)) * 1e-3;
    }
    const double Estar = kYoung / (2.0 * (1.0 - kPoisson * kPoisson));
    mHertzK = (4.0 / 3.0) * Estar * std::sqrt(kRimRadius);
    mHuntCrossley = kHuntCrossley;
    reset();
    mTwoC = c.nonlinear ? 2.0 * kInPlaneFactor * kYoung * h * A / (4.0 * (1.0 - kPoisson)) : 0.0;
    // Stability bound on the stretch stiffness. The tension term adds 2C*2(L+P)*b_k to each mode's
    // stiffness; at very large amplitude (a thin crash hit hard) that pushes the stiffest modes past
    // what the explicit update can hold (|a1'| < 1 + r^2) and it diverges. A real cymbal's highest
    // modes are no stiffer than the sheet can carry before it yields, so clamping the stretch
    // gain there is a stand-in for that, and inaudible below it.
    mKbMin = -1.0e30f; mKbMax = 1.0e30f;
    for (int k = 0; k < mCount; ++k) {
        const double cb = (double)mC[k] * mBk[k];
        if (cb <= 0.0) continue;
        const double r2 = -(double)mA2[k];
        mKbMin = std::max(mKbMin, (float)(-0.9 * (1.0 + r2 + mA1[k]) / cb));
        mKbMax = std::min(mKbMax, (float)( 0.9 * (1.0 + r2 - mA1[k]) / cb));
    }
}

void ShellCymbal::strike(float velocity, double contactSec) {
    velocity = std::max(0.0f, std::min(1.0f, velocity));
    const double J = mConfig.tipMass * mConfig.maxStickSpeed * (double)velocity * (1.0 + kRestitution);   // N s
    mStrikeLen = std::max(1, (int)std::lround(contactSec * mSampleRate));
    // Hann pulse of length L samples has mean 1/2: peak force so that sum F dt = J.
    const double area = (mStrikeLen <= 1) ? 1.0 : 0.5 * (double)mStrikeLen;
    mStrikeForce = J * mSampleRate / area;
    mStrikePos = 0;
}

void ShellCymbal::process(float* outL, float* outR, int n) {
    if (!mConfigured) {
        std::fill_n(outL, n, 0.0f);
        std::fill_n(outR, n, 0.0f);
        mLastPeak = 0.0f;
        return;
    }
    // A pressed (closed) hat's contact is the line loss built into its modes: no point contacts.
    if (mConfig.hat && mConfig.hatPressN <= 0.0) run<true>(outL, outR, n); else run<false>(outL, outR, n);
    float pk = 0.0f;
    for (int i = 0; i < n; ++i) pk = std::max(pk, std::max(std::fabs(outL[i]), std::fabs(outR[i])));
    mLastPeak = pk;
}

void ShellCymbal::settle() {
    if (!mConfig.hat || mConfig.hatPressN > 0.0) return;
    // Ramp the gap from open-enough-to-be-free down to the rest gap over 0.2 s, then let the plate
    // come to rest for 0.4 s: the pedal closing slowly, unheard.
    const int ramp = (int)(0.2 * mSampleRate), hold = (int)(0.4 * mSampleRate);
    float l[64], r[64];
    for (int s = 0; s < ramp + hold; s += 64) {
        const double u = std::min(1.0, (double)s / ramp);
        for (int j = 0; j < kContacts; ++j)
            mGap[j] = mGapTarget[j] + (1.0 - u) * std::max(0.0, 2e-3 - mGapTarget[j]);
        run<true>(l, r, 64);
    }
    for (int j = 0; j < kContacts; ++j) mGap[j] = mGapTarget[j];
    mMaxRim = 0.0; mContactOn = mContactSamples = 0; mImpacts = 0; mWasInContact = false; mSumN = mSumT = 0.0; mImpacts = 0;
}

// Solve the contact forces for this sample, implicitly: the rim's position at the end of the
// sample is its free motion minus what the forces themselves push it back (G F), and each force is
// Hertz-Hunt-Crossley in that final penetration. Newton per point, Gauss-Seidel across the points.
void ShellCymbal::solveContacts(const float wFree[kContacts], float F[kContacts]) {
    const double K = mHertzK, lam = mHuntCrossley * mSampleRate;   // lambda / dt
    double f[kContacts] = {};
    for (int sweep = 0; sweep < 4; ++sweep) {
        for (int j = 0; j < kContacts; ++j) {
            double others = 0.0;
            for (int i = 0; i < kContacts; ++i) if (i != j) others += mG[j][i] * f[i];
            const double pen0 = (double)wFree[j] - others - mGap[j];   // penetration with f_j = 0
            if (pen0 <= 0.0) { f[j] = 0.0; continue; }
            // g(fj) = fj - K p^1.5 (1 + lam (p - prev)), p = pen0 - G_jj fj
            double fj = f[j];
            for (int it = 0; it < 12; ++it) {
                const double p = pen0 - mG[j][j] * fj;
                if (p <= 0.0) { fj *= 0.5; continue; }
                const double sp  = std::sqrt(p);
                const double hc  = std::max(0.0, 1.0 + lam * (p - mPrevPen[j]));
                const double g   = fj - K * p * sp * hc;
                const double dpd = -mG[j][j];
                const double dg  = 1.0 - K * (1.5 * sp * hc + p * sp * lam) * dpd;
                const double nf  = std::max(0.0, fj - g / dg);
                if (std::fabs(nf - fj) < 1e-9 * (1.0 + nf)) { fj = nf; break; }
                fj = nf;
            }
            f[j] = fj;
        }
    }
    for (int j = 0; j < kContacts; ++j) {
        double others = 0.0;
        for (int i = 0; i < kContacts; ++i) others += mG[j][i] * f[i];
        mPrevPen[j] = std::max(0.0, (double)wFree[j] - others - mGap[j]);
        F[j] = (float)f[j];
    }
}

float ShellCymbal::strikeForceAt(int pos) const {
    if (pos < 0) return 0.0f;
    const int L = mStrikeLen;
    const double w = (L <= 1) ? 1.0 : 0.5 * (1.0 - std::cos(2.0 * M_PI * (pos + 0.5) / L));
    return (float)(mStrikeForce * w);
}

template <bool kHat>
void ShellCymbal::run(float* outL, float* outR, int n) {
#ifdef SHELL_FTZ
    // A decaying mode passes through denormal floats, which the CPU handles ~100x slower: flush
    // them to zero while we run (restoring the caller's mode after).
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040);   // FTZ | DAZ
#endif
    const int N = mPadded;
    const float* a1 = mA1; const float* a2 = mA2; const float* cc = mC;
    float* x1 = mX1; float* x0 = mX0;
    const float* sk = mStrike; const float* ak = mAk; const float* bk = mBk;
    const float* oL = mOutL; const float* oR = mOutR;
    const bool nl = mTwoC > 0.0;

    for (int s = 0; s < n; ++s) {
        // stick force this sample
        const float Fs = strikeForceAt(mStrikePos);
        if (mStrikePos >= 0 && ++mStrikePos >= mStrikeLen) mStrikePos = -1;

        // stretch at x[n]: L = sum a_k x_k, P = sum b_k x_k^2, summed in the previous sample's
        // update pass (one pass over the modes per sample, not two).
        const float sL = mNextL, sP = mNextP;
        mLastStrain = (double)(sL + sP);
        // f_k = -2C [ P a_k + 2 (L + P) b_k x_k ]
        const float kA = nl ? (float)(-mTwoC) * sP : 0.0f;
        const float kBraw = nl ? (float)(-mTwoC) * 2.0f * (sL + sP) : 0.0f;
        // (hats keep the explicit update; there the clamp is the guard)
        const float kB = std::min(mKbMax, std::max(mKbMin, kBraw));

        float accOL[8] = {}, accOR[8] = {}, accL[8] = {}, accP[8] = {};
        float accW[kContacts][8] = {};
        // Strong stretch (a thin crash hit hard): the explicit update below goes unstable once the
        // tension stiffens the top modes past what it can hold, so while the stretch is within
        // half of that limit of it, switch to the energy-conserving form. V = C(e^2 - L^2),
        // e = L + P: the e^2 part is taken as -C (e[n+1] + e[n-1]) grad e(x[n]) with e[n+-1]
        // linearised about x[n] (the standard conservative scheme for a tension nonlinearity,
        // stable at any amplitude), implicit along the one direction g = grad e and solved
        // exactly (Sherman-Morrison); the -L^2 part is linear and stays explicit. It costs a
        // second pass over the modes, so only the loud first moments pay for it.
        const bool strong = nl && (kBraw < 0.5f * mKbMin || kBraw > 0.5f * mKbMax);
        if (!kHat && strong) {
            const float Cc = (float)(0.5 * mTwoC);
            const float kL = (float)mTwoC * sL;           // +2 C L a_k
            float accD[8] = {}, accG[8] = {};
            for (int i = 0; i < N; i += 8)
                for (int l = 0; l < 8; ++l) {
                    const int k = i + l;
                    const float x  = x1[k];
                    const float g  = ak[k] + 2.0f * bk[k] * x;
                    const float xf = a1[k] * x + a2[k] * x0[k] + cc[k] * (Fs * sk[k] + kL * ak[k]);
                    accD[l] += cc[k] * g * g;
                    accG[l] += g * (xf + x0[k] - 2.0f * x);
                    x0[k] = xf;                           // x[n-1] is no longer needed
                }
            float D = 0.0f, G = 0.0f;
            for (int l = 0; l < 8; ++l) { D += accD[l]; G += accG[l]; }
            const float Z = -Cc * (2.0f * (sL + sP) + G) / (1.0f + Cc * D);
            for (int i = 0; i < N; i += 8)
                for (int l = 0; l < 8; ++l) {
                    const int k = i + l;
                    const float x  = x1[k];
                    const float g  = ak[k] + 2.0f * bk[k] * x;
                    const float xn = x0[k] + Z * cc[k] * g;
                    x0[k] = x;
                    x1[k] = xn;
                    const float v = xn - x;
                    accOL[l] += v * oL[k];
                    accOR[l] += v * oR[k];
                    accL[l]  += ak[k] * xn;
                    accP[l]  += bk[k] * xn * xn;
                }
            ++mStrongSamples;
        } else
        for (int i = 0; i < N; i += 8)
            for (int l = 0; l < 8; ++l) {
                const int k = i + l;
                const float x  = x1[k];
                const float F  = Fs * sk[k] + kA * ak[k] + kB * bk[k] * x;
                const float xn = a1[k] * x + a2[k] * x0[k] + cc[k] * F;
                x0[k] = x;
                x1[k] = xn;
                const float v = xn - x;
                accOL[l] += v * oL[k];
                accOR[l] += v * oR[k];
                accL[l]  += ak[k] * xn;
                accP[l]  += bk[k] * xn * xn;
            }
        if (kHat)   // the rim at the contact points: separate passes keep each loop vectorised
            for (int j = 0; j < kContacts; ++j) {
                const float* rj = mRim[j];
                for (int i = 0; i < N; i += 8)
                    for (int l = 0; l < 8; ++l) accW[j][l] += rj[i + l] * x1[i + l];
            }
        mNextL = 0.0f; mNextP = 0.0f;
        for (int l = 0; l < 8; ++l) { mNextL += accL[l]; mNextP += accP[l]; }

        float corrL = 0.0f, corrR = 0.0f;
        if (kHat) {
            float w[kContacts] = {}, Fc[kContacts];
            for (int j = 0; j < kContacts; ++j) for (int l = 0; l < 8; ++l) w[j] += accW[j][l];
            for (int j = 0; j < kContacts; ++j) mMaxRim = std::max(mMaxRim, (double)std::fabs(w[j]));
            solveContacts(w, Fc);
            ++mContactSamples;
            bool any = false;
            for (int j = 0; j < kContacts; ++j) any |= Fc[j] > 0.0f;
            if (any && !mWasInContact) ++mImpacts;
            mWasInContact = any;
            if (any) {
                ++mContactOn;
                // Friction where the rims press: the slip coordinate's free motion this sample
                // (q = sum slip_k x_k), then the implicit viscous-below-eps Coulomb force,
                // F = -c v / (1 + c G / dt), capped at mu N.
                float Ft[kContacts] = {};
                const double dt = 1.0 / mSampleRate;
                for (int j = 0; j < kContacts; ++j) {
                    if (Fc[j] <= 0.0f) continue;
                    const float* sj = mSlip[j];
                    float q1[8] = {}, q0[8] = {};
                    for (int i = 0; i < N; i += 8)
                        for (int l = 0; l < 8; ++l) { q1[l] += sj[i + l] * x1[i + l]; q0[l] += sj[i + l] * x0[i + l]; }
                    double qf = 0.0, qn = 0.0;
                    for (int l = 0; l < 8; ++l) { qf += q1[l]; qn += q0[l]; }
                    const double cap = kFriction * (double)Fc[j];
                    const double c   = cap / kSlipEps;
                    const double v   = (qf - qn) / dt;
                    const double f   = -c * v / (1.0 + c * mGt[j] / dt);
                    Ft[j] = (float)std::max(-cap, std::min(cap, f));
                    mSumN += Fc[j]; mSumT += std::fabs(Ft[j]);
                }
                // Apply both: the contact pushes the rim up (away from the bottom cymbal), friction
                // along its slip; correct every mode's new position, the output and the stretch sums.
                float dL[8] = {}, dR[8] = {};
                for (int j = 0; j < kContacts; ++j) {
                    if (Fc[j] <= 0.0f) continue;
                    const float fn = Fc[j], ft = Ft[j];
                    const float* rj = mRim[j];
                    const float* sj = mSlip[j];
                    for (int i = 0; i < N; i += 8)
                        for (int l = 0; l < 8; ++l) {
                            const int k = i + l;
                            const float d = cc[k] * (ft * sj[k] - fn * rj[k]);
                            x1[k] += d;
                            dL[l] += d * oL[k];
                            dR[l] += d * oR[k];
                        }
                }
                for (int l = 0; l < 8; ++l) { corrL += dL[l]; corrR += dR[l]; }
                // stretch sums of the corrected positions, for the next sample
                float cL[8] = {}, cP[8] = {};
                for (int i = 0; i < N; i += 8)
                    for (int l = 0; l < 8; ++l) {
                        const float xn = x1[i + l];
                        cL[l] += ak[i + l] * xn;
                        cP[l] += bk[i + l] * xn * xn;
                    }
                mNextL = 0.0f; mNextP = 0.0f;
                for (int l = 0; l < 8; ++l) { mNextL += cL[l]; mNextP += cP[l]; }
            }

            // Felt clutch: three implicit dashpots on sparse coordinates (centre up-down, two tilts).
            {
                const double dt = 1.0 / mSampleRate;
                for (Sparse& sp : mClutch) {
                    const size_t m = sp.idx.size();
                    if (m == 0) continue;
                    double q = 0.0;
                    for (size_t i = 0; i < m; ++i) q += (double)sp.g[i] * x1[sp.idx[i]];
                    const double f = -sp.c * ((q - sp.prev) / dt) / (1.0 + sp.c * sp.G / dt);
                    double qNew = 0.0;
                    for (size_t i = 0; i < m; ++i) {
                        const int k = sp.idx[i];
                        const float before = x1[k];
                        const float d = (float)(cc[k] * f * sp.g[i]);
                        x1[k] = before + d;
                        corrL += d * oL[k];
                        corrR += d * oR[k];
                        // keep the stretch sums current (only a few modes change here)
                        mNextL += ak[k] * d;
                        mNextP += bk[k] * (x1[k] * x1[k] - before * before);
                        qNew += (double)sp.g[i] * x1[k];
                    }
                    sp.prev = qNew;
                }
            }

        }
        float L = 0.0f, R = 0.0f;
        for (int l = 0; l < 8; ++l) { L += accOL[l]; R += accOR[l]; }
        outL[s] = L + corrL;
        outR[s] = R + corrR;
    }
#ifdef SHELL_FTZ
    _mm_setcsr(csr);
#endif
}
