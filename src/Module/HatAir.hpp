//
//  HatAir.hpp
//
//  The air between the two hi-hat cymbals. They are near-parallel cones, so the space between them
//  is a thin disc of air (pi a^2 times the rim gap, plus what the cups leave). When the foot brings
//  the top down, that air has to get out through the ring-shaped slit at the rims, and as the slit
//  closes the air can no longer keep up: it is squeezed, its pressure jumps, and it leaves as a jet
//  through what remains of the gap. That brief burst of escaping air is a large part of a hi-hat's
//  "chick" (the reason stands have a bottom-cymbal tilter: a level pair traps a cushion of air).
//  Opening the pedal runs it backwards: a short inrush.
//
//    cavity  V = V0 + pi a^2 g,      its pressure  dp/dt = (gamma P0 / V) (-dV/dt - Q)
//    slit    Q = Cd (2 pi a / N) sum_j max(g_j, g_leak) u,   u = sign(p) sqrt(2 |p| / rho)
//
//  with g the mean rim gap and g_j the gap at each of the N contact points (the tilt opens one
//  side first). Bernoulli flow through the slit makes the system stiff; each sample is solved
//  implicitly (the update is a quadratic in sqrt|p|). The escaping flow Q radiates as a simple
//  source: the output is dQ/dt (rho / 4 pi r, folded into the level).
//
//  One way: the cushion's push back on the cymbals is left out (it is small next to the foot and
//  the pedal spring except in the last few tens of micrometres). Framework-free.
//
//  PROVENANCE: the flow and the compression are textbook (Bernoulli orifice, adiabatic gas). The
//  cup volume, discharge coefficient, leak and the output level are estimates, marked.
//

#ifndef HatAir_hpp
#define HatAir_hpp

#include <algorithm>
#include <cmath>

class HatAir {
public:
    static constexpr int kPoints = 8;

    void setup(double sampleRate, double diameterInch) {
        mDt = 1.0 / sampleRate;
        mA  = 0.5 * diameterInch * 0.0254;
        reset();
    }
    void reset() { mP = 0.0; mQ = 0.0; mHave = false; }

    // gaps: the rim gap at each contact point (m), at the end of this stretch of n samples. The
    // gaps are interpolated linearly from the previous call's. Adds the radiated air to out.
    // cavity: the mean gap the trapped air sees (the pair's rigid separation), m.
    void process(const double gaps[kPoints], double cavity, float* out, int n, float level) {
        // a jump no foot could make in one step (the pair re-seated as a voice starts): start afresh
        if (mHave && std::fabs(cavity - mPrevCav) > 1.0e-3) reset();
        if (!mHave) { std::copy(gaps, gaps + kPoints, mPrev); mPrevCav = cavity; mHave = true; }
        const double area = M_PI * mA * mA;
        const double slitPer = kDischarge * 2.0 * M_PI * mA / kPoints;
        const double meanPrev = mPrevCav, mean = cavity;
        for (int i = 0; i < n; ++i) {
            const double u0 = (double)i / n, u1 = (double)(i + 1) / n;
            const double g0 = meanPrev + (mean - meanPrev) * u0;
            const double g1 = meanPrev + (mean - meanPrev) * u1;
            const double V  = kCupVolume + area * std::max(0.0, 0.5 * (g0 + g1));
            const double dV = area * (std::max(0.0, g1) - std::max(0.0, g0));
            double slit = 0.0;
            for (int j = 0; j < kPoints; ++j)
                slit += std::max(kLeak, mPrev[j] + (gaps[j] - mPrev[j]) * (0.5 * (u0 + u1)));
            slit *= slitPer;
            // The air in the slit has mass (an inertance rho l / S): the flow cannot stop or start
            // faster than the pressure can push it. Per half-step, Q implicit (the Bernoulli loss is
            // stiff as the slit closes), then the cavity's pressure from it:
            //   rho l / S dQ/dt = p - rho Q |Q| / (2 S^2),     dp = -K (dV + Q dt)
            const double Q0 = mQ;
            double Q = mQ;
            for (int h = 0; h < kSub; ++h) {
                const double dt = mDt / kSub;
                const double c1 = dt * slit / (kRho * kSlitDepth);
                const double c2 = dt / (2.0 * kSlitDepth * slit);
                // viscosity in the slit (Poiseuille, 12 mu l / (w h^3), h its mean height)
                const double w  = 2.0 * M_PI * mA;
                const double hs = std::max(slit / (kDischarge * w), 1e-5);
                const double Rv = 12.0 * 1.8e-5 * kSlitDepth / (w * hs * hs * hs);
                const double den = 1.0 + c1 * Rv;
                const double R = (Q + c1 * mP) / den;
                const double c2v = c2 / den;
                Q = (R >= 0.0 ? 1.0 : -1.0) * (-1.0 + std::sqrt(1.0 + 4.0 * c2v * std::fabs(R))) / (2.0 * c2v);
                // adiabatic stiffness at the air's absolute pressure: it stiffens as it is squeezed and
                // goes slack towards vacuum, which it can never pass
                const double K = kGamma * std::max(0.0, kP0 + mP) / V;
                mP = std::max(-0.99 * kP0, mP - K * (dV / kSub + Q * dt));
            }
            out[i] += level * (float)((Q - Q0) / mDt);
            mQ = Q;
        }
        std::copy(gaps, gaps + kPoints, mPrev);
        mPrevCav = cavity;
    }

    bool isQuiet() const { return std::fabs(mP) < 1e-3 && std::fabs(mQ) < 1e-7; }

private:
    static constexpr double kRho       = 1.2;      // kg/m^3
    static constexpr double kGamma     = 1.4;      // air, adiabatic
    static constexpr double kP0        = 1.013e5;  // Pa: the atmosphere
    static constexpr double kDischarge = 0.6;      // sharp-edged slit (estimate)
    static constexpr double kCupVolume = 30.0e-6;  // m^3 between the two cups (estimate)
    static constexpr double kLeak      = 20.0e-6;  // m: bronze never seals (estimate)
    static constexpr int    kSub       = 2;
    static constexpr double kSlitDepth = 5.0e-3;   // m: the length of the air path between the rims' bevels (estimate)

    double mDt = 1.0 / 48000.0, mA = 0.178;
    double mP = 0.0, mQ = 0.0;
    double mPrev[kPoints] = {};
    double mPrevCav = 0.0;
    bool   mHave = false;
};

#endif /* HatAir_hpp */
