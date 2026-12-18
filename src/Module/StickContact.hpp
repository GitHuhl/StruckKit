//
//  StickContact.hpp
//
//  The impulse a stick delivers to a modal surface (a drum head, a cymbal), simulated once per
//  stroke rather than assumed. A stick of effective mass m arrives at speed v and presses into the
//  surface through its tip, a Hertz contact with losses (Hunt-Crossley):
//
//      F = K d^p (1 + lambda d'),   d = stick - surface at the contact point (> 0 in contact)
//
//  while the surface answers with its modes, each a mass M_k on a spring, driven by phi_k F:
//
//      m y'' = -F,     M_k q_k'' + M_k w_k^2 q_k = phi_k F,     surface = sum_k phi_k q_k
//
//  The contact ends when the stick leaves. Its integral is the impulse: how much momentum the
//  stroke really gave the surface. A wall would take m v (1 + e); a light head or a cymbal's edge
//  yields under the stick and takes less, and how much less depends on all of its modes at once,
//  which is what this settles.
//
//  Cost: ~10-30 us per stroke (a few hundred steps over <= 48 modes); nothing per sample.
//
//  PROVENANCE: standard (Hunt-Crossley contact on a modal structure). The stick's mass and tip
//  constants are estimates, marked where they are set.
//
//  Framework-free.
//

#ifndef StickContact_hpp
#define StickContact_hpp

#include <algorithm>
#include <cmath>

namespace StickContact {

struct Mode { double w, M, phi; };   // rad/s, kg (modal mass), shape at the contact point
struct Tip  { double K, p, lambda; };
constexpr int kMaxModes = 512;

// Impulse (N s) of a stick of mass m arriving at speed v (m/s). Pass modes with w < ~2 sampleRate.
// out (optional): the contact at the audio rate, each sample the impulse delivered during it (N s),
// up to maxOut samples; *outLen gets the count. yHigh (s/kg): the surface's point mobility above the
// modes passed in (a plate's 1 / (8 sqrt(D rho h))): those modes yield as a dashpot under the tip and
// carry their displacement away as waves (it relaxes at wCut, the highest mode passed).
inline double impulse(double m, double v, const Tip& tip, const Mode* modes, int n, double sampleRate,
                      float* out = nullptr, int maxOut = 0, int* outLen = nullptr,
                      double yHigh = 0.0, double wCut = 0.0) {
    if (outLen) *outLen = 0;
    if (v <= 0.0 || n <= 0 || m <= 0.0) return 0.0;
    n = std::min(n, kMaxModes);
    double q[kMaxModes], qd[kMaxModes];
    std::fill_n(q, n, 0.0);
    std::fill_n(qd, n, 0.0);
    // 8x the audio rate; the caller passes only modes well below it (w dt < ~0.3)
    constexpr int kOs = 4;   // the contact (ms) and the modes passed in (kHz) are slow against this
    const double dt = 1.0 / (kOs * sampleRate);
    double acc = 0.0;
    int nOut = 0;
    double y = 0.0, yd = v, J = 0.0, uHigh = 0.0, F = 0.0;
    bool touched = false;
    const int maxSteps = (int)(0.03 / dt);   // 30 ms: no stick stays longer
    for (int s = 0; s < maxSteps; ++s) {
        double u = 0.0, ud = 0.0;
        for (int k = 0; k < n; ++k) { u += modes[k].phi * q[k]; ud += modes[k].phi * qd[k]; }
        // the high modes: velocity yHigh F (last step's force), displacement relaxing at wCut
        const double udHigh = yHigh * F;
        uHigh += (udHigh - wCut * uHigh) * dt;
        u += uHigh; ud += udHigh;
        const double d = y - u;
        F = 0.0;
        if (d > 0.0) {
            touched = true;
            const double dp = (tip.p == 1.5) ? d * std::sqrt(d) : std::pow(d, tip.p);
            F = tip.K * dp * std::max(0.0, 1.0 + tip.lambda * (yd - ud));
        } else if (touched && yd < 0.0) {
            break;   // the stick is on its way back up and clear (brief chatter as the surface's fast
                     // modes shudder under it is part of the contact, so a gap alone does not end it)
        }
        J += F * dt;
        acc += F * dt;
        if ((s + 1) % kOs == 0) {
            if (out && nOut < maxOut) out[nOut] = (float)acc;
            ++nOut;
            acc = 0.0;
        }
        yd -= F / m * dt;
        y  += yd * dt;
        for (int k = 0; k < n; ++k) {
            const Mode& md = modes[k];
            qd[k] += (md.phi * F / md.M - md.w * md.w * q[k]) * dt;   // symplectic Euler
            q[k]  += qd[k] * dt;
        }
    }
    if (out && nOut < maxOut && acc != 0.0) out[nOut++] = (float)acc;
    if (outLen) *outLen = std::min(nOut, maxOut);
    return J;
}

// |sum_n x[n] e^{-i w n}|^2 (Goertzel): a contact's spectrum at one mode, w in radians per sample.
inline double power(const float* x, int n, double w) {
    const double c = 2.0 * std::cos(w);
    double s1 = 0.0, s2 = 0.0;
    for (int i = 0; i < n; ++i) { const double s0 = x[i] + c * s1 - s2; s2 = s1; s1 = s0; }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

}   // namespace StickContact

#endif
