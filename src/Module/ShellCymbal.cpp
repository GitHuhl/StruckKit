//
//  ShellCymbal.cpp
//

#include "ShellCymbal.hpp"
#include "StickContact.hpp"
#include "Radiation.hpp"
#include "PlateModes.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <cstdlib>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <cstdio>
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
// The stick's tip on bronze (StickContact): Hertz, K = 4/3 E* sqrt(R), hickory (E ~12 GPa) on bronze,
// tip radius ~6 mm; a little loss (estimates). Modes above kStickTopHz barely take momentum in a
// contact this long, and are left out of it.
constexpr StickContact::Tip kStickTip = { 1.2e9, 1.5, 0.2 };
constexpr double kStickTopHz = 3000.0;
constexpr int    kStickModes = 48;     // the lowest only (a contact of ms takes little from the rest)
constexpr double kSplit         = 0.004;  // +- imperfection splitting of m > 0 pairs, as Cymbal
constexpr double kMicAngle      = 0.35;   // rad, as Cymbal
// Output: pressure at 1 m (Pa), averaged over the sphere round the cymbal. A mode of modal velocity v
// (shapes with integral phi^2 = 1 on the unit disc, so the surface's mean-square velocity is v^2 / pi)
// radiates from both faces W = rho c sigma 2 pi a^2 v^2 / pi; at r, |p|^2 = rho c W / (4 pi r^2), so
// |p| = rho c a sqrt(sigma) v / (sqrt(2 pi) r), with sqrt(sigma) the radiation corner `rad` below.
// An m > 0 mode's pattern round the rim (cos m theta at the mic angle) has mean square 1/2: x sqrt 2.
constexpr double kListenR       = 1.0;    // m
constexpr double kPressurePerVel = 1.2 * kSpeedOfSound / (2.5066282746 * kListenR);   // rho c / (sqrt(2 pi) r), x a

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
constexpr double kHatStrikeAngle = 0.6;  // rad from the first rocking axis (set by ear)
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
// Hats: only modes below this take part in the rim contact (rim heights, friction, contact force).
// Above it, a mode's rim motion is tiny next to the low modes' and a soft, millisecond-long rim
// contact barely drives it; those modes still ring from the stick and the stretch coupling.
#ifndef SHELL_CONTACT_MAX_HZ
#define SHELL_CONTACT_MAX_HZ 5000.0
#endif
constexpr double kContactMaxHz    = SHELL_CONTACT_MAX_HZ;
constexpr double kBottomRadiation = 0.6;
constexpr int    kBottomBudget    = 1024;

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
        && hatGapMm == o.hatGapMm && hatTiltMm == o.hatTiltMm && hatPressN == o.hatPressN
        && hatLiftHz == o.hatLiftHz && hatTiltHz == o.hatTiltHz && hatClutchQ == o.hatClutchQ;
}

void ShellCymbal::configure(const Config& c) {
    if (mConfigured && c == mConfig) return;
    mConfig = c;
    mConfigured = true;
    rebuild();
}

// The tables for (config, sample rate): from the cache if another voice (or an earlier note) already
// built them, otherwise built now and cached. Everything in them is read-only once built, so any
// number of voices share one set; each voice keeps only its own moving state. The stick (tip mass,
// speed) only scales the stroke, so it is not part of the key. Guarded by a mutex (taken here, on
// a configuration change, never per sample) because plugin instances may run on different threads.
static std::atomic<long>   sBuilds { 0 };
static std::atomic<double> sLastBuildMs { 0.0 };
long   ShellCymbal::buildCount()  { return sBuilds.load(); }
double ShellCymbal::lastBuildMs() { return sLastBuildMs.load(); }

std::shared_ptr<const ShellCymbal::Tables> ShellCymbal::acquire(const Config& c, double sr) {
    Config key = c;
    key.tipMass = 0.0; key.maxStickSpeed = 0.0;
    struct Entry { Config key; double sr; std::shared_ptr<const Tables> t; };
    static std::mutex lock;
    static std::vector<Entry> cache;   // most recently used last
    {
        std::lock_guard<std::mutex> g(lock);
        for (size_t i = 0; i < cache.size(); ++i)
            if (cache[i].sr == sr && cache[i].key == key) {
                Entry e = cache[i];
                cache.erase(cache.begin() + (long)i);
                cache.push_back(e);
                return e.t;
            }
    }
    const auto t0 = std::chrono::steady_clock::now();
    std::shared_ptr<const Tables> t = build(key, sr);   // outside the lock: other voices keep going
    sLastBuildMs.store(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    sBuilds.fetch_add(1);
    std::lock_guard<std::mutex> g(lock);
    cache.push_back({ key, sr, t });
    if (cache.size() > kCacheSize) cache.erase(cache.begin());   // voices still holding it keep it alive
    return t;
}

void ShellCymbal::rebuild() {
    mT = acquire(mConfig, mSampleRate);
    const Tables& T = *mT;
    reset();
}

bool ShellCymbal::prewarm(const Config& c, double sr) {
    // Only a real cymbal: at voice set-up the host may not have set the parameters yet, and a
    // garbage size would build (and cache) a table set nobody plays. The first stroke builds then.
    if (!(sr > 0.0 && sr < 1.0e6) || !(c.diameterInch >= 4.0 && c.diameterInch <= 40.0)
        || !(c.thicknessMm >= 0.1 && c.thicknessMm <= 10.0) || !(c.domeRise >= 0.0 && c.domeRise <= 0.5)
        || !(c.lossFactor > 0.0 && c.lossFactor < 1.0) || !(c.strikeRadius >= 0.0 && c.strikeRadius <= 1.0))
        return false;
    return (bool)acquire(c, sr);
}

void ShellCymbal::reset() {
    mClampRate = 0.0;
    mClamped = false;
    static const Tables kNone;                 // before the first configure: nothing to read
    const Tables& T = mT ? *mT : kNone;
    mLastPeak = 0.0f;
    mNextL = mNextP = 0.0f;
    for (int j = 0; j < kContacts; ++j) { mGap[j] = T.mGapTarget[j]; mPrevPen[j] = 0.0; mPrevSlipPos[j] = 0.0; }
    for (double& p : mClutchPrev) p = 0.0;
    mMaxRim = 0.0; mContactOn = mContactSamples = 0; mImpacts = 0; mWasInContact = false; mSumN = mSumT = 0.0;
    std::fill_n(mX1, kMaxModes, 0.0f);
    std::fill_n(mX0, kMaxModes, 0.0f);
    mStrikePos = -1;
    mSavOn = false;
}

std::shared_ptr<const ShellCymbal::Tables> ShellCymbal::build(const Config& c, double mSampleRate) {
    const double sr = mSampleRate;
    auto nt = std::make_shared<Tables>();
    Tables& T = *nt;
    if (!(c.diameterInch >= 4.0 && c.diameterInch <= 40.0) || !(c.thicknessMm >= 0.1 && c.thicknessMm <= 10.0)
        || !(sr > 0.0))
        return nt;   // not a cymbal (a parameter not set yet): no modes, silence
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
            for (int n = 0; n < 2000; ++n) {   // (bounded: a guard against bad input)
                const double lam = Plate::wkbLambda(m, n);
                if (lam < kPlateTableLamMax) continue;
                const double f = fOf(m, n, lam);
                if (!(f < fTop)) break;   // also stops on NaN (a setting not yet valid)
                v.push_back({ f, m, n, lam, -1 });
                any = true;
            }
            if (!any && (double)m > kPlateTableLamMax) break;
            if (m > 2000) break;   // never reached by a real cymbal; a guard against bad input
        }
        std::sort(v.begin(), v.end(), [](const Cand& x, const Cand& y) { return x.f < y.f; });
        return v;
    };
    const std::vector<Cand> all = collect(cp, fRing, fMax);
    const bool pressed = c.hat && c.hatPressN > 0.0;
    const bool bottom  = c.hat && !pressed;   // a free bottom cymbal only matters while they can part

    std::vector<float> A1, A2, C, St, Ak, Bk, OL, OR;
    // Hats: each mode's rim and rim-slip shape as coefficients on cos(m theta) and sin(m theta),
    // its order m, and which cymbal it is on (0 top, 1 bottom), for grouping by m (see below).
    std::vector<float> RC, RS, SC, SS;
    std::vector<int>   Mo;
    std::vector<double> Fq;   // each mode's frequency (Hz)
    int rawLift = -1;         // hats: the top cymbal's rigid lift, before the contact reorder
    const double rS = std::min(c.strikeRadius, 0.999);
    T.mTopHz = 0.0;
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
            if (!isBottom) T.mTopHz = x.f;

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
            // sqrt(sigma): the plate's size against the wavelength (low ka), and below coincidence only
            // its rim radiates (Radiation.hpp; the bending wave's speed sqrt(w kB h) against c's)
            const double kAc = 2.0 * M_PI * x.f / kSpeedOfSound;
            const double alpha = std::sqrt(2.0 * M_PI * x.f * kBendingSpeed * hX) / kSpeedOfSound;
            const double xr = (x.f / fRadX) * (x.f / fRadX);
            const double rad = std::sqrt(Radiation::combine(xr / (1.0 + xr),
                                                            Radiation::cap(Radiation::edge(alpha, kAc, 2.0 * M_PI * aX, M_PI * aX * aX),
                                                                           kAc * aX)));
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
                const double g = kPressurePerVel * aX * (x.m == 0 ? 1.0 : 1.41421356) * radGain * rad / dt;
                OL.push_back((float)(g * ang(+kMicAngle)));
                OR.push_back((float)(g * ang(-kMicAngle)));
                // cos(m(th - psi)) = cos(m th) cos(m psi) + sin(m th) sin(m psi);
                // sin(m(th - psi)) = sin(m th) cos(m psi) - cos(m th) sin(m psi)
                const double mp = x.m * psi;
                const double bc = (x.m == 0) ? 1.0 : (part == 0 ? std::cos(mp) : -std::sin(mp));
                const double bs = (x.m == 0) ? 0.0 : (part == 0 ? std::sin(mp) :  std::cos(mp));
                // the contact acts on the gap (top minus bottom): the bottom's rim enters with the
                // other sign; the top's underside and the bottom's top side slip opposite ways for
                // the same bend, so the bottom's slip adds to the relative slip as it is
                const double rr = bottom ? (isBottom ? -phiR : phiR) : 0.0;
                const double ss = bottom ? slipK : 0.0;
                RC.push_back((float)(rr * bc)); RS.push_back((float)(rr * bs));
                SC.push_back((float)(ss * bc)); SS.push_back((float)(ss * bs));
                Mo.push_back(x.m); Fq.push_back(f);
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
        const Rigid rig[3] = { { c.hatLiftHz, c.hatClutchQ, 0 }, { c.hatTiltHz, c.hatClutchQ, 1 }, { c.hatTiltHz * 1.07, c.hatClutchQ, 2 } };
        for (const Rigid& g : rig) {
            if (g.kind == 0) rawLift = (int)A1.size();
            const double w = 2.0 * M_PI * g.f;
            const double r = std::exp(-w / (2.0 * g.q) * dt);
            auto shape = [&](double rr, double th) {
                return g.kind == 0 ? lift : tilt * rr * (g.kind == 1 ? std::cos(th) : std::sin(th));
            };
            (void)shape;
            A1.push_back((float)(2.0 * r * std::cos(w * dt)));
            A2.push_back((float)(-r * r));
            C.push_back((float)(dt * std::sin(w * dt) / (massX * w)));
            // The stick lands off both rocking axes (kHatStrikeAngle): it tips the cymbal about
            // both, and the slightly different axis stiffnesses make the tilt precess round the
            // rim like a spun coin, so the touching point walks round instead of slapping in place.
            St.push_back((float)shape(rS, kHatStrikeAngle));
            Ak.push_back(0.0f); Bk.push_back(0.0f);
            OL.push_back(0.0f); OR.push_back(0.0f);
            RC.push_back((float)(g.kind == 0 ? lift : g.kind == 1 ? tilt : 0.0));
            RS.push_back((float)(g.kind == 2 ? tilt : 0.0));
            SC.push_back(0.0f); SS.push_back(0.0f);
            Mo.push_back(g.kind == 0 ? 0 : 1); Fq.push_back(g.f);
        }
    }
    T.mNTop = (int)A1.size();
    if (bottom) {
        // The bottom cymbal: same size, heavier (hat pairs: a heavier bottom), held by its cup on
        // the stand's felt; below the top cymbal, so it radiates partly shadowed (set by ear).
        const double hB = h * kBottomThick;
        const double cpB = hB * kBendingSpeed / (2.0 * M_PI * a * a);
        const std::vector<Cand> allB = collect(cpB, fRing, std::min(fMax, kBottomMaxHz));
        emit(allB, hB, a, c.maxT60, kBottomRadiation, c.seed * 7 + 3, true, budget);
    }
    T.mCount  = (int)A1.size();
    T.mPadded = (T.mCount + 7) / 8 * 8;
    // Hats: the modes that take part in the rim contact (below kContactMaxHz) first, so the
    // contact passes run over [0, mNContact) only; the rest keep their order after them.
    std::vector<int> order(T.mCount), inv(T.mCount);
    for (int k = 0; k < T.mCount; ++k) order[k] = k;
    auto inContact = [&](int k) { return bottom && Fq[k] < kContactMaxHz; };
    std::stable_partition(order.begin(), order.end(), inContact);
    int nContact = 0;
    for (int k = 0; k < T.mCount; ++k) nContact += inContact(k) ? 1 : 0;
    T.mNContact = (nContact + 7) / 8 * 8;
    for (int k = 0; k < T.mCount; ++k) inv[order[k]] = k;
    T.mLiftIdx = (rawLift >= 0) ? inv[rawLift] : -1;
    auto perm = [&](const std::vector<float>& v, float* dst) {
        std::fill_n(dst, kMaxModes, 0.0f);
        if ((int)v.size() < T.mCount) return;
        for (int k = 0; k < T.mCount; ++k) dst[k] = v[order[k]];
    };
    perm(A1, T.mA1); perm(A2, T.mA2); perm(C, T.mC); perm(St, T.mStrike);
    perm(Ak, T.mAk); perm(Bk, T.mBk); perm(OL, T.mOutL); perm(OR, T.mOutR);
    // The rim and slip at each contact point, per mode (zero outside the contact modes).
    std::vector<std::vector<float>> Rim(kContacts, std::vector<float>(T.mCount, 0.0f)), Slip = Rim;
    for (int j = 0; j < kContacts; ++j) {
        const double th = 2.0 * M_PI * j / kContacts + 0.4;   // off the stroke line
        for (int k = 0; k < nContact; ++k) {
            const int o = order[k];
            const double cs = std::cos(Mo[o] * th), sn = std::sin(Mo[o] * th);
            Rim[j][k]  = (float)(RC[o] * cs + RS[o] * sn);
            Slip[j][k] = (float)(SC[o] * cs + SS[o] * sn);
        }
        std::fill_n(T.mRim[j], kMaxModes, 0.0f); std::fill_n(T.mSlip[j], kMaxModes, 0.0f);
        for (int k = 0; k < nContact; ++k) { T.mRim[j][k] = Rim[j][k]; T.mSlip[j][k] = Slip[j][k]; }
    }
    for (int j = 0; j < kContacts; ++j) {
        T.mGt[j] = 0.0;
        for (int k = 0; k < T.mCount; ++k) T.mGt[j] += (double)T.mC[k] * Slip[j][k] * Slip[j][k];
    }
    // Felt clutch: which modes move the centre (m = 0: up-down) or tilt it (m = 1, about the x and
    // y axes), and by how much. Only on hats.
    for (Sparse& sp : T.mClutch) { sp.idx.clear(); sp.g.clear(); sp.G = 0.0; }
    if (bottom) {
        T.mClutch[0].c = kClutchTrans;
        T.mClutch[1].c = T.mClutch[2].c = kClutchTilt;
        int k = 0;
        for (const Cand& x : all) {
            const int need = (x.m == 0) ? 1 : 2;
            if (k + need > T.mNTop) break;
            if (x.m == 0) {
                const double g0 = shapeAt(x.table, 0, x.lam, 0.0);
                T.mClutch[0].idx.push_back(k); T.mClutch[0].g.push_back((float)g0);
            } else if (x.m == 1) {
                // slope at the centre (per metre), split into the two tilt axes by orientation
                const double d0 = shapeAt(x.table, 1, x.lam, 0.01) / 0.01 / a;
                const uint32_t hsh = hashMode(c.seed, x.m, x.n);
                const double psi = 2.0 * M_PI * unit(hsh);
                for (int part = 0; part < 2; ++part) {
                    // cos(theta - psi) / sin(theta - psi) as a gradient: x-component and y-component
                    const double gx = part == 0 ? std::cos(psi) : -std::sin(psi);
                    const double gy = part == 0 ? std::sin(psi) :  std::cos(psi);
                    T.mClutch[1].idx.push_back(k + part); T.mClutch[1].g.push_back((float)(d0 * gx));
                    T.mClutch[2].idx.push_back(k + part); T.mClutch[2].g.push_back((float)(d0 * gy));
                }
            }
            k += need;
        }
        for (Sparse& sp : T.mClutch)
            for (int& k : sp.idx) k = inv[k];       // into the stored order
        for (Sparse& sp : T.mClutch)
            for (size_t q = 0; q < sp.idx.size(); ++q) sp.G += (double)T.mC[sp.idx[q]] * sp.g[q] * sp.g[q];
    }
    for (int j = 0; j < kContacts; ++j) {
        T.mDL[j] = T.mDR[j] = T.mDA[j] = 0.0;
        for (int i = 0; i < kContacts; ++i) T.mG[j][i] = 0.0;
        for (int k = 0; k < T.mCount; ++k) {
            T.mDL[j] += (double)T.mC[k] * Rim[j][k] * T.mOutL[k];
            T.mDR[j] += (double)T.mC[k] * Rim[j][k] * T.mOutR[k];
            T.mDA[j] += (double)T.mC[k] * Rim[j][k] * T.mAk[k];
            for (int i = 0; i < kContacts; ++i) T.mG[j][i] += (double)T.mC[k] * Rim[j][k] * Rim[i][k];
        }
        // rest gap around the rim, tilted by the clutch
        const double th = 2.0 * M_PI * j / kContacts + 0.4;
        T.mGapTarget[j] = (c.hatGapMm + c.hatTiltMm * std::cos(th)) * 1e-3;
    }
    const double Estar = kYoung / (2.0 * (1.0 - kPoisson * kPoisson));
    T.mHertzK = (4.0 / 3.0) * Estar * std::sqrt(kRimRadius);
    T.mHuntCrossley = kHuntCrossley;
    T.mTwoC = c.nonlinear ? 2.0 * kInPlaneFactor * kYoung * h * A / (4.0 * (1.0 - kPoisson)) : 0.0;
    // Stability bound on the stretch stiffness. The tension term adds 2C*2(L+P)*b_k to each mode's
    // stiffness; at very large amplitude (a thin crash hit hard) that pushes the stiffest modes past
    // what the explicit update can hold (|a1'| < 1 + r^2) and it diverges. A real cymbal's highest
    // modes are no stiffer than the sheet can carry before it yields, so clamping the stretch
    // gain there is a stand-in for that, and inaudible below it.
    T.mKbMin = -1.0e30f; T.mKbMax = 1.0e30f;
    for (int k = 0; k < T.mCount; ++k) {
        const double cb = (double)T.mC[k] * T.mBk[k];
        if (cb <= 0.0) continue;
        const double r2 = -(double)T.mA2[k];
        T.mKbMin = std::max(T.mKbMin, (float)(-0.9 * (1.0 + r2 + T.mA1[k]) / cb));
        T.mKbMax = std::min(T.mKbMax, (float)( 0.9 * (1.0 + r2 - T.mA1[k]) / cb));
    }
    // What the stick sees (strike): each top mode's frequency, modal mass, shape at the stick, and
    // its output^2 x decay time; and the plate's point mobility for the modes above what the contact
    // simulation carries (an infinite plate's: Z = 8 sqrt(D rho h) = 8 rho h^2 c_B).
    {
        const double dt = 1.0 / mSampleRate;
        int n = 0;
        for (int k = 0; k < T.mNTop; ++k) {
            if (T.mStrike[k] == 0.0f || T.mC[k] <= 0.0f) continue;
            const double r = std::sqrt(std::max(1e-12, -(double)T.mA2[k]));
            const double wdt = std::acos(std::max(-1.0, std::min(1.0, (double)T.mA1[k] / (2.0 * r))));
            const double w = wdt / dt;
            const double o = 0.5 * ((double)T.mOutL[k] * T.mOutL[k] + (double)T.mOutR[k] * T.mOutR[k]) * dt * dt;
            T.mStickW[n]   = w;
            T.mStickM[n]   = dt * std::sin(wdt) / ((double)T.mC[k] * w);   // C = dt sin(w dt) / (M w)
            T.mStickPhi[n] = T.mStrike[k];
            T.mStickOT[n]  = o * dt / std::max(1e-12, -std::log(r));
            ++n;
        }
        T.mStickN = n;
        T.mStickY = 1.0 / (8.0 * kDensity * h * h * kBendingSpeed);
    }
    return nt;
}

void ShellCymbal::strike(float velocity, double contactSec) {
    velocity = std::max(0.0f, std::min(1.0f, velocity));
    // The impulse is the stick's contact with the plate's modes, simulated (StickContact): an
    // edge, light where the stick lands, takes far less than the m v (1 + e) a wall would.
    double J = 0.0;
    if (mT && velocity > 0.0f) {
        const Tables& T = *mT;
        const double dt = 1.0 / mSampleRate;
        // the contact is settled by the lowest modes (tables are in frequency order), plus the plate's
        // point mobility for the rest
        static thread_local StickContact::Mode md[kStickModes];
        const int n = T.mStickN;
        int nSim = 0;
        while (nSim < n && nSim < kStickModes && T.mStickW[nSim] < 2.0 * M_PI * kStickTopHz) {
            md[nSim] = { T.mStickW[nSim], T.mStickM[nSim], T.mStickPhi[nSim] };
            ++nSim;
        }
        const double wCut = (nSim > 0) ? T.mStickW[nSim - 1] : 2.0 * M_PI * kStickTopHz;
        static thread_local float force[kStrikeMax];
        int len = 0;
        StickContact::impulse(mConfig.tipMass, mConfig.maxStickSpeed * (double)velocity, kStickTip, md, nSim, mSampleRate,
                              force, kStrikeMax, &len, T.mStickY, wCut);
        // The stroke keeps its voiced shape (a Hann of contactSec); its size is set so that, over EVERY
        // mode, the energy radiated is what the simulated contact would give: sum_k g_k^2 T_k |X(f_k)|^2
        // matched between the two (g_k: mode k's output per unit impulse, T_k its decay time). The
        // contact's spectrum is smooth: taken on a log grid and interpolated (log-log) to the modes.
        constexpr int kGrid = 32;
        const double fLo = 20.0, fHi = 0.45 * mSampleRate, step = std::log(fHi / fLo) / (kGrid - 1);
        double lp[kGrid];
        for (int g = 0; g < kGrid; ++g)
            lp[g] = std::log(std::max(1e-30, StickContact::power(force, len, 2.0 * M_PI * fLo * std::exp(g * step) * dt)));
        double eSim = 0.0, eHann = 0.0;
        for (int i = 0; i < n; ++i) {
            const double f = T.mStickW[i] / (2.0 * M_PI);
            const double x = f * contactSec;
            const double h = (x < 1e-6) ? 1.0 : (std::fabs(x - 1.0) < 1e-6) ? 0.5
                           : std::fabs(std::sin(M_PI * x) / (M_PI * x * (1.0 - x * x)));
            const double u = std::max(0.0, std::min((double)(kGrid - 1) - 1e-9, std::log(f / fLo) / step));
            const int g = (int)u;
            const double X2 = std::exp(lp[g] + (u - g) * (lp[g + 1] - lp[g]));
            const double g2 = T.mStickPhi[i] * T.mStickPhi[i] / (T.mStickM[i] * T.mStickM[i]) * T.mStickOT[i];
            eSim  += g2 * X2;
            eHann += g2 * h * h;
        }
        J = (eHann > 0.0) ? std::sqrt(eSim / eHann) : 0.0;
    }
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
    // Clamped hard (see setHatClamp's clamped flag): the rims cannot part, so the point contacts
    // carry only the static load; skip them, leaving the clamp's loss to shape the sound.
    if (mConfig.hat && mConfig.hatPressN <= 0.0 && !mClamped) run<true>(outL, outR, n); else run<false>(outL, outR, n);
    if (mClampRate > 0.0) {
        // the rims clamped together by the foot (see setHatClamp): every mode loses alike
        const float g = (float)std::exp(-mClampRate * (double)n / mSampleRate);
        const int N = mT->mCount;
        for (int k = 0; k < N; ++k) { mX1[k] *= g; mX0[k] *= g; }
    }
    float pk = 0.0f;
    for (int i = 0; i < n; ++i) pk = std::max(pk, std::max(std::fabs(outL[i]), std::fabs(outR[i])));
    mLastPeak = pk;
}

void ShellCymbal::setHatGap(double gapMm) {
    if (!mT || !mConfig.hat) return;
    const Tables& T = *mT;
    const double d = (gapMm - mConfig.hatGapMm) * 1e-3;
    for (int j = 0; j < kContacts; ++j) mGap[j] = T.mGapTarget[j] + d;
}

void ShellCymbal::setHatClamp(double t60, bool clamped) {
    mClampRate = (t60 > 0.0) ? 6.907755278982137 / t60 : 0.0;
    if (mClamped && !clamped) restOnGap();   // released: the top resting on the bottom, no pop
    mClamped = clamped;
}

void ShellCymbal::rimGaps(double* gaps) const {
    if (!mT || !mConfig.hat) { for (int j = 0; j < kContacts; ++j) gaps[j] = 1.0; return; }
    const Tables& T = *mT;
    for (int j = 0; j < kContacts; ++j) {
        double w = 0.0;
        for (int k = 0; k < T.mNContact; ++k) w += (double)T.mRim[j][k] * mX1[k];
        gaps[j] = mGap[j] - w;
    }
}

double ShellCymbal::cavityGap() const {
    if (!mT || !mConfig.hat) return 1.0;
    const Tables& T = *mT;
    // the pedal's gap and the top cymbal's rigid lift: what changes the air's volume between the
    // pair. The plates' bending moves the rim far more than their mean, and its volume is in their
    // own sound; tilt only shifts the air from side to side.
    double g = 0.0, lift = 0.0;
    for (int j = 0; j < kContacts; ++j) { g += mGap[j]; if (T.mLiftIdx >= 0) lift += T.mRim[j][T.mLiftIdx]; }
    g /= kContacts; lift /= kContacts;
    return (T.mLiftIdx >= 0) ? g - lift * mX1[T.mLiftIdx] : g;
}

void ShellCymbal::restOnGap() {
    if (!mT || !mConfig.hat) return;
    const Tables& T = *mT;
    const int k = T.mLiftIdx;
    if (k < 0) return;
    // Pressed (the mean gap below zero): the foot has pulled the top cymbal down onto the bottom
    // one, so it rests on it, lifted against the pedal spring by the overlap. Placing the lift
    // there (at rest) starts it at equilibrium to within the Hertz compression, micrometres: no
    // press transient, no settling run.
    double g = 0.0, r = 0.0;
    for (int j = 0; j < kContacts; ++j) { g += mGap[j]; r += T.mRim[j][k]; }
    g /= kContacts; r /= kContacts;
    if (g >= 0.0 || std::fabs(r) < 1e-9) return;
    const float x = (float)(g / r);
    mX1[k] = mX0[k] = x;
}

void ShellCymbal::settle() {
    const Tables& T = *mT;
    if (!mConfig.hat || mConfig.hatPressN > 0.0) return;
    // Ramp the gap from open-enough-to-be-free down to the rest gap over 0.2 s, then let the plate
    // come to rest for 0.4 s: the pedal closing slowly, unheard.
    const int ramp = (int)(0.2 * mSampleRate), hold = (int)(0.4 * mSampleRate);
    float l[64], r[64];
    for (int s = 0; s < ramp + hold; s += 64) {
        const double u = std::min(1.0, (double)s / ramp);
        for (int j = 0; j < kContacts; ++j)
            mGap[j] = T.mGapTarget[j] + (1.0 - u) * std::max(0.0, 2e-3 - T.mGapTarget[j]);
        run<true>(l, r, 64);
    }
    for (int j = 0; j < kContacts; ++j) mGap[j] = T.mGapTarget[j];
    mMaxRim = 0.0; mContactOn = mContactSamples = 0; mImpacts = 0; mWasInContact = false; mSumN = mSumT = 0.0; mImpacts = 0;
}

// Solve the contact forces for this sample, implicitly: the rim's position at the end of the
// sample is its free motion minus what the forces themselves push it back (G F), and each force is
// Hertz-Hunt-Crossley in that final penetration. Newton per point, Gauss-Seidel across the points.
void ShellCymbal::solveContacts(const float wFree[kContacts], float F[kContacts]) {
    const Tables& T = *mT;
    // Nothing touching even with no force anywhere (the usual case, between collisions): done.
    bool near = false;
    for (int j = 0; j < kContacts; ++j) near |= (double)wFree[j] - mGap[j] > 0.0;
    if (!near) {
        for (int j = 0; j < kContacts; ++j) { F[j] = 0.0f; mPrevPen[j] = 0.0; }
        return;
    }
    const double K = T.mHertzK, lam = T.mHuntCrossley * mSampleRate;   // lambda / dt
    double f[kContacts] = {};
    for (int sweep = 0; sweep < 4; ++sweep) {
        for (int j = 0; j < kContacts; ++j) {
            double others = 0.0;
            for (int i = 0; i < kContacts; ++i) if (i != j) others += T.mG[j][i] * f[i];
            const double pen0 = (double)wFree[j] - others - mGap[j];   // penetration with f_j = 0
            if (pen0 <= 0.0) { f[j] = 0.0; continue; }
            // g(fj) = fj - K p^1.5 (1 + lam (p - prev)), p = pen0 - G_jj fj
            double fj = f[j];
            for (int it = 0; it < 12; ++it) {
                const double p = pen0 - T.mG[j][j] * fj;
                if (p <= 0.0) { fj *= 0.5; continue; }
                const double sp  = std::sqrt(p);
                const double hc  = std::max(0.0, 1.0 + lam * (p - mPrevPen[j]));
                const double g   = fj - K * p * sp * hc;
                const double dpd = -T.mG[j][j];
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
        for (int i = 0; i < kContacts; ++i) others += T.mG[j][i] * f[i];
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

// One explicit step of every mode: x[n+1] = A1 x + A2 x[n-1] + C F, F the stick, the stretch's
// a-term and its b-term; and the output and stretch sums of the new x. A
// function of its own so the "no overlap" (__restrict) promises hold: the tables are shared
// between voices, so the compiler cannot see that they never overlap a voice's state, and would
// otherwise re-check at run time on every 8 modes (about twice the cost).
static inline void stepModes(int N, float Fs, float kA, float kB,
                             const float* __restrict a1, const float* __restrict a2, const float* __restrict cc,
                             const float* __restrict sk, const float* __restrict ak, const float* __restrict bk,
                             const float* __restrict oL, const float* __restrict oR,
                             float* __restrict x1, float* __restrict x0,
                             float* __restrict accOL, float* __restrict accOR, float* __restrict accL, float* __restrict accP) {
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
}

// The explicit step (as stepModes) and the rim's height at every contact point of the new
// positions, summed in the same pass (8 points x 8 lanes of register accumulators).
static inline void stepModesRim(int N, float Fs, float kA, float kB,
                                const float* __restrict a1, const float* __restrict a2, const float* __restrict cc,
                                const float* __restrict sk, const float* __restrict ak, const float* __restrict bk,
                                const float* __restrict oL, const float* __restrict oR,
                                const float (* __restrict rim)[ShellCymbal::kMaxModes],
                                float* __restrict x1, float* __restrict x0,
                                float* __restrict accOL, float* __restrict accOR, float* __restrict accL,
                                float* __restrict accP, float (* __restrict accW)[8]) {
    constexpr int J = ShellCymbal::kContacts;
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
            for (int j = 0; j < J; ++j) accW[j][l] += rim[j][k] * xn;
        }
}

// sum_k s_k x1_k and sum_k s_k x0_k (one contact point's slip, now and a sample ago)
static inline void dot2(int N, const float* __restrict s, const float* __restrict x1, const float* __restrict x0,
                        double& q1, double& q0) {
    float a[8] = {}, b[8] = {};
    for (int i = 0; i < N; i += 8)
        for (int l = 0; l < 8; ++l) { a[l] += s[i + l] * x1[i + l]; b[l] += s[i + l] * x0[i + l]; }
    q1 = q0 = 0.0;
    for (int l = 0; l < 8; ++l) { q1 += a[l]; q0 += b[l]; }
}

// f_k += g r_k (one contact point's force shape into the per-mode force)
static inline void axpy(int N, float g, const float* __restrict r, float* __restrict f) {
    for (int k = 0; k < N; ++k) f[k] += g * r[k];
}

// Apply the per-mode contact force f to the contact modes: position, and the changes it makes
// to the output and the stretch sums.
static inline void applyForce(int N, const float* __restrict f, const float* __restrict cc,
                              const float* __restrict oL, const float* __restrict oR,
                              const float* __restrict ak, const float* __restrict bk,
                              float* __restrict x1, float* __restrict acc) {
    float a0[8] = {}, a1[8] = {}, a2[8] = {}, a3[8] = {};
    for (int i = 0; i < N; i += 8)
        for (int l = 0; l < 8; ++l) {
            const int k = i + l;
            const float d = cc[k] * f[k];
            const float x = x1[k];
            x1[k] = x + d;
            a0[l] += d * oL[k];
            a1[l] += d * oR[k];
            a2[l] += ak[k] * d;                    // change of L
            a3[l] += bk[k] * d * (2.0f * x + d);   // change of P
        }
    acc[0] = acc[1] = acc[2] = acc[3] = 0.0f;
    for (int l = 0; l < 8; ++l) { acc[0] += a0[l]; acc[1] += a1[l]; acc[2] += a2[l]; acc[3] += a3[l]; }
}

template <bool kHat>
void ShellCymbal::run(float* outL, float* outR, int n) {
    const Tables& T = *mT;
#ifdef SHELL_FTZ
    // A decaying mode passes through denormal floats, which the CPU handles ~100x slower: flush
    // them to zero while we run (restoring the caller's mode after).
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040);   // FTZ | DAZ
#endif
    const int N = T.mPadded, Nc = T.mNContact;
    // (the hot loops are in stepModes / stepModesRim / applyForce, where __restrict on parameters holds)
    const float* __restrict a1 = T.mA1; const float* __restrict a2 = T.mA2; const float* __restrict cc = T.mC;
    float* __restrict x1 = mX1; float* __restrict x0 = mX0;
    const float* __restrict sk = T.mStrike; const float* __restrict ak = T.mAk; const float* __restrict bk = T.mBk;
    const float* __restrict oL = T.mOutL; const float* __restrict oR = T.mOutR;
    const bool nl = T.mTwoC > 0.0;

    for (int s = 0; s < n; ++s) {
        // stick force this sample
        const float Fs = strikeForceAt(mStrikePos);
        if (mStrikePos >= 0 && ++mStrikePos >= mStrikeLen) mStrikePos = -1;

        // stretch at x[n]: L = sum a_k x_k, P = sum b_k x_k^2, summed in the previous sample's
        // update pass (one pass over the modes per sample, not two).
        const float sL = mNextL, sP = mNextP;
        mLastStrain = (double)(sL + sP);
        // f_k = -2C [ P a_k + 2 (L + P) b_k x_k ]
        const float kA = nl ? (float)(-T.mTwoC) * sP : 0.0f;
        const float kBraw = nl ? (float)(-T.mTwoC) * 2.0f * (sL + sP) : 0.0f;
        // (hats keep the explicit update; there the clamp is the guard)
        const float kB = std::min(T.mKbMax, std::max(T.mKbMin, kBraw));

        float accOL[8] = {}, accOR[8] = {}, accL[8] = {}, accP[8] = {};
        alignas(32) float accW[kContacts][8] = {};
        // Strong stretch (a thin crash hit hard): the explicit update below goes unstable once the
        // tension stiffens the top modes past what it can hold, so while the stretch is within
        // half of that limit, switch to the energy-stable form. V = C(e^2 - L^2), e = L + P.
        // The e^2 part uses an auxiliary variable (the "scalar auxiliary variable" scheme for
        // tension nonlinearities): the stretch E is carried from step to step, at half steps,
        // and moved only by the motion, E[n+1/2] = E[n-1/2] + g.(x[n+1] - x[n-1]) / 2 with
        // g = grad e(x[n]); the force is -2C g (E[n+1/2] + E[n-1/2]) / 2. That keeps a discrete
        // energy that cannot grow, at any amplitude (recomputing E from x each step, as a first
        // version did, loses that and can run away on a small, thin cymbal hit hard). Implicit
        // along the one direction g, solved exactly (Sherman-Morrison). The -L^2 part is linear
        // and stays explicit. It costs a second pass over the modes, so only the loud first
        // moments pay for it.
        // Hysteresis: in at half the limit, out only at a fifth of it, so the update does not
        // flicker between the two forms (each re-entry re-seeds E from x, a small energy kick).
        const float in = mSavOn ? 0.2f : 0.5f;
        const bool strong = nl && (kBraw < in * T.mKbMin || kBraw > in * T.mKbMax);
        if (!strong) mSavOn = false;   // on the explicit update E is x's own; re-seed on return
        if (!kHat && strong) {
            const float Cc = (float)(0.5 * T.mTwoC);
            const float kL = (float)T.mTwoC * sL;           // +2 C L a_k
            if (!mSavOn) { mSavE = (double)sL + sP; mSavOn = true; }   // entering: E from x
            float accD[8] = {}, accG[8] = {};
            for (int i = 0; i < N; i += 8)
                for (int l = 0; l < 8; ++l) {
                    const int k = i + l;
                    const float x  = x1[k];
                    const float g  = ak[k] + 2.0f * bk[k] * x;
                    const float xf = a1[k] * x + a2[k] * x0[k] + cc[k] * (Fs * sk[k] + kL * ak[k]);
                    accD[l] += cc[k] * g * g;
                    accG[l] += g * (xf - x0[k]);
                    x0[k] = xf;                           // x[n-1] is no longer needed
                }
            float D = 0.0f, G = 0.0f;
            for (int l = 0; l < 8; ++l) { D += accD[l]; G += accG[l]; }
            // x+ = xf + Z c g,  Z = -C (E+ + E-),  E+ = E- + (G + Z D) / 2,  G = g.(xf - x-)
            const double Em = mSavE;
            const float Z = (float)(-Cc * (2.0 * Em + 0.5 * G) / (1.0 + 0.5 * Cc * D));
            mSavE = Em + 0.5 * ((double)G + (double)Z * D);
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
        } else if (kHat) {
            // as below, and the rim's height at every contact point, in the same pass
            // (the contact modes first, with the rim sums; the rest plain)
            stepModesRim(Nc, Fs, kA, kB, a1, a2, cc, sk, ak, bk, oL, oR, T.mRim,
                         x1, x0, accOL, accOR, accL, accP, accW);
            if (N > Nc)
                stepModes(N - Nc, Fs, kA, kB, a1 + Nc, a2 + Nc, cc + Nc, sk + Nc, ak + Nc, bk + Nc,
                          oL + Nc, oR + Nc, x1 + Nc, x0 + Nc, accOL, accOR, accL, accP);
        } else {
            stepModes(N, Fs, kA, kB, a1, a2, cc, sk, ak, bk, oL, oR, x1, x0, accOL, accOR, accL, accP);
        }
        mNextL = 0.0f; mNextP = 0.0f;
        for (int l = 0; l < 8; ++l) { mNextL += accL[l]; mNextP += accP[l]; }

        float corrL = 0.0f, corrR = 0.0f;
        if (kHat) {
            float w[kContacts] = {}, Fc[kContacts];
            for (int j = 0; j < kContacts; ++j) {
                float a = 0.0f;
                for (int l = 0; l < 8; ++l) a += accW[j][l];
                w[j] = a;
            }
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
                // (only the points actually touching: usually one or two of them)
                for (int j = 0; j < kContacts; ++j) {
                    if (Fc[j] <= 0.0f) continue;
                    double qf, qn;
                    dot2(Nc, T.mSlip[j], x1, x0, qf, qn);
                    const double cap = kFriction * (double)Fc[j];
                    const double c   = cap / kSlipEps;
                    const double v   = (qf - qn) / dt;
                    const double f   = -c * v / (1.0 + c * T.mGt[j] / dt);
                    Ft[j] = (float)std::max(-cap, std::min(cap, f));
                    mSumN += Fc[j]; mSumT += std::fabs(Ft[j]);
                }
                // Apply both: the contact pushes the rim up (away from the bottom cymbal), friction
                // along its slip. The per-mode force from the touching points, then one pass:
                // correct every mode's new position, the output, and the stretch sums.
                float* f = mPu;
                std::fill_n(f, Nc, 0.0f);
                for (int j = 0; j < kContacts; ++j) {
                    if (Fc[j] <= 0.0f) continue;
                    axpy(Nc, -Fc[j], T.mRim[j], f);
                    if (Ft[j] != 0.0f) axpy(Nc, Ft[j], T.mSlip[j], f);
                }
                float acc4[4];
                applyForce(Nc, f, cc, oL, oR, ak, bk, x1, acc4);
                const float dL = acc4[0], dR = acc4[1], cLs = acc4[2], cPs = acc4[3];
                corrL += dL; corrR += dR;
                mNextL += cLs; mNextP += cPs;
            }

            // Felt clutch: three implicit dashpots on sparse coordinates (centre up-down, two tilts).
            {
                const double dt = 1.0 / mSampleRate;
                // (running sums in locals: written to members inside the loop, they could alias
                // x1 and would be stored on every step)
                float cL = 0.0f, cR = 0.0f, nL = 0.0f, nP = 0.0f;
                for (int ci = 0; ci < 3; ++ci) {
                    const Sparse& sp = T.mClutch[ci];
                    double& prev = mClutchPrev[ci];
                    const size_t m = sp.idx.size();
                    if (m == 0) continue;
                    const int* idx = sp.idx.data(); const float* gg = sp.g.data();
                    float q = 0.0f;
                    for (size_t i = 0; i < m; ++i) q += gg[i] * x1[idx[i]];
                    const float f = (float)(-sp.c * (((double)q - prev) / dt) / (1.0 + sp.c * sp.G / dt));
                    float qNew = 0.0f;
                    for (size_t i = 0; i < m; ++i) {
                        const int k = idx[i];
                        const float before = x1[k];
                        const float d = cc[k] * f * gg[i];
                        const float after = before + d;
                        x1[k] = after;
                        cL += d * oL[k];
                        cR += d * oR[k];
                        // keep the stretch sums current (only a few modes change here)
                        nL += ak[k] * d;
                        nP += bk[k] * (after * after - before * before);
                        qNew += gg[i] * after;
                    }
                    prev = qNew;
                }
                corrL += cL; corrR += cR; mNextL += nL; mNextP += nP;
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
