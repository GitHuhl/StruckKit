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
constexpr double kHuntCrossley = 2.0;    // s/m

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

void ShellCymbal::configure(const Config& c) {
    mConfig = c;
    mConfigured = true;
    rebuild();
}

void ShellCymbal::reset() {
    mNextL = mNextP = 0.0f;
    for (int j = 0; j < kContacts; ++j) { mGap[j] = mGapTarget[j]; mPrevPen[j] = 0.0; }
    mMaxRim = 0.0; mContactOn = mContactSamples = 0;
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
    const double fRad  = kRadiationKa * kSpeedOfSound / (2.0 * M_PI * a);
    const double dt    = 1.0 / mSampleRate;
    const double mass  = kDensity * h * a * a;                 // modal mass, every mode

    auto freqOf = [&](int m, int n, double lam) {
        const double fp = cp * lam * lam;
        const double nn = (double)(n + 1);
        const double g  = nn * nn / (nn * nn + 0.25 * m * m);
        return std::sqrt(fp * fp + g * fRing * fRing);
    };

    struct Cand { double f; int m; int n; double lam; int table; };
    std::vector<Cand> all;
    for (int k = 0; k < kPlateModeCount; ++k) {
        const PlateModeIndex& p = kPlateModes[k];
        const double f = freqOf(p.m, p.n, p.lam);
        if (f < fMax) all.push_back({ f, p.m, p.n, p.lam, k });
    }
    for (int m = 0; ; ++m) {
        bool any = false;
        for (int n = 0; ; ++n) {
            const double lam = Plate::wkbLambda(m, n);
            if (lam < kPlateTableLamMax) continue;
            const double f = freqOf(m, n, lam);
            if (f >= fMax) break;
            all.push_back({ f, m, n, lam, -1 });
            any = true;
        }
        if (!any && (double)m > kPlateTableLamMax) break;
    }
    std::sort(all.begin(), all.end(), [](const Cand& x, const Cand& y) { return x.f < y.f; });

    std::vector<float> A1, A2, C, St, Ak, Bk, OL, OR;
    const double rS = std::min(c.strikeRadius, 0.999);
    mTopHz = 0.0;
    for (const Cand& x : all) {
        const int need = (x.m == 0) ? 1 : 2;
        if ((int)A1.size() + need > std::min(c.maxModes, kMaxModes)) break;
        mTopHz = x.f;

        const double phiS = shapeAt(x.table, x.m, x.lam, rS);
        // integral over the unit disc of phi (axisymmetric modes only: the others integrate to 0)
        double mean = 0.0;
        if (x.m == 0) {
            const int Q = 256;
            for (int q = 0; q < Q; ++q) {
                const double r = (q + 0.5) / Q;
                mean += shapeAt(x.table, 0, x.lam, r) * r;
            }
            mean *= 2.0 * M_PI / Q;
        }
        const double ak  = 2.0 / (M_PI * Rc) * mean;
        const double bk  = x.lam * x.lam / (2.0 * M_PI * a * a);
        const double rad = (x.f / fRad) / std::sqrt(1.0 + (x.f / fRad) * (x.f / fRad));
        const double t60 = std::max(0.02, std::min(c.maxT60, 2.2 / (c.lossFactor * x.f)));
        const uint32_t hsh = hashMode(c.seed, x.m, x.n);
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
            C.push_back((float)(dt * std::sin(w * dt) / (mass * w)));
            St.push_back((float)(phiS * ang(0.0)));
            Ak.push_back((float)ak);            // m = 0 only, so no angular factor
            Bk.push_back((float)bk);
            // Output: velocity (x[n] - x[n-1]) / dt; fold 1/dt into the gain.
            const double g = kOutputGain * rad / dt;
            OL.push_back((float)(g * ang(+kMicAngle)));
            OR.push_back((float)(g * ang(-kMicAngle)));
        }
    }
    // Hi-hat: each mode's shape at the contact points (the rim, at angles spread around it).
    std::vector<float> Rim[kContacts];
    if (c.hat) {
        for (const Cand& x : all) {
            const int need = (x.m == 0) ? 1 : 2;
            if ((int)Rim[0].size() + need > (int)A1.size()) break;
            const double phiR = shapeAt(x.table, x.m, x.lam, 0.999);
            const uint32_t hsh = hashMode(c.seed, x.m, x.n);
            const double psi = 2.0 * M_PI * unit(hsh);
            for (int part = 0; part < need; ++part)
                for (int j = 0; j < kContacts; ++j) {
                    const double th = 2.0 * M_PI * j / kContacts + 0.4;   // off the stroke line
                    const double ph = x.m * (th - psi);
                    const double ang = (x.m == 0) ? 1.0 : (part == 0 ? std::cos(ph) : std::sin(ph));
                    Rim[j].push_back((float)(phiR * ang));
                }
        }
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
        if (c.hat) std::copy(Rim[j].begin(), Rim[j].end(), mRim[j]);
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
    if (mConfig.hat) run<true>(outL, outR, n); else run<false>(outL, outR, n);
}

void ShellCymbal::settle() {
    if (!mConfig.hat) return;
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
    mMaxRim = 0.0; mContactOn = mContactSamples = 0;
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
        float Fs = 0.0f;
        if (mStrikePos >= 0) {
            const int L = mStrikeLen;
            const double w = (L <= 1) ? 1.0 : 0.5 * (1.0 - std::cos(2.0 * M_PI * (mStrikePos + 0.5) / L));
            Fs = (float)(mStrikeForce * w);
            if (++mStrikePos >= L) mStrikePos = -1;
        }

        // stretch at x[n]: L = sum a_k x_k, P = sum b_k x_k^2, summed in the previous sample's
        // update pass (one pass over the modes per sample, not two).
        const float sL = mNextL, sP = mNextP;
        mLastStrain = (double)(sL + sP);
        // f_k = -2C [ P a_k + 2 (L + P) b_k x_k ]
        const float kA = nl ? (float)(-mTwoC) * sP : 0.0f;
        const float kB = nl ? (float)(-mTwoC) * 2.0f * (sL + sP) : 0.0f;

        float accOL[8] = {}, accOR[8] = {}, accL[8] = {}, accP[8] = {};
        float accW[kContacts][8] = {};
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
            if (any) {
                ++mContactOn;
                // The contact pushes the rim back (up, away from the bottom cymbal): correct every
                // mode's new position, and the stretch sums with it.
                for (int j = 0; j < kContacts; ++j) {
                    if (Fc[j] <= 0.0f) continue;
                    const float fj = Fc[j];
                    const float* rj = mRim[j];
                    for (int k = 0; k < N; ++k) x1[k] -= cc[k] * fj * rj[k];
                }
                float cL[8] = {}, cP[8] = {};
                for (int i = 0; i < N; i += 8)
                    for (int l = 0; l < 8; ++l) {
                        const float xn = x1[i + l];
                        cL[l] += ak[i + l] * xn;
                        cP[l] += bk[i + l] * xn * xn;
                    }
                mNextL = 0.0f; mNextP = 0.0f;
                for (int l = 0; l < 8; ++l) { mNextL += cL[l]; mNextP += cP[l]; }
                for (int j = 0; j < kContacts; ++j) {
                    corrL -= (float)(Fc[j] * mDL[j]);
                    corrR -= (float)(Fc[j] * mDR[j]);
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
