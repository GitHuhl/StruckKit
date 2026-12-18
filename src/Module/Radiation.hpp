//
//  Radiation.hpp
//
//  How well a vibrating panel's mode radiates: its radiation efficiency sigma (radiated power over
//  rho c S <v^2>). Two limits, and the smaller governs:
//
//   low ka      the panel is small against the wavelength: it is a monopole (if the mode moves net
//               volume) or a multipole, worked out by the caller;
//   edges       a wave slower than sound (a cymbal's bending waves below coincidence, ~19 kHz for
//               1 mm bronze; a drum head's, always) cancels itself over the panel's face: only a
//               strip along the edge radiates. Maidanik's edge-mode term, as Beranek gives it:
//
//                   sigma = P lambda_c / (4 pi^2 S) G(alpha),   lambda_c = 2 pi alpha^2 / k,
//                   G = ((1 - alpha^2) ln((1 + alpha) / (1 - alpha)) + 2 alpha) / (1 - alpha^2)^1.5
//
//               with alpha = k / k_structure (< 1), P the perimeter, S the face's area.
//
//  PROVENANCE: Maidanik (1962); Beranek and Ver, "Noise and Vibration Control Engineering". The
//  corner-mode term (below half coincidence) is left out: smaller than the edges' for round panels.
//
//  Framework-free.
//

#ifndef Radiation_hpp
#define Radiation_hpp

#include <algorithm>
#include <cmath>

namespace Radiation {

inline double edge(double alpha, double k, double perimeter, double area) {
    if (alpha >= 0.99) return 1.0;
    if (alpha <= 0.0 || k <= 0.0) return 0.0;
    const double a2 = alpha * alpha;
    const double G = ((1.0 - a2) * std::log((1.0 + alpha) / (1.0 - alpha)) + 2.0 * alpha) / std::pow(1.0 - a2, 1.5);
    return std::min(1.0, perimeter * a2 * G / (2.0 * M_PI * area * k));
}

// The edges' limit holds once the panel spans a wavelength; at low ka the multipole the caller works
// out is exact, so the limit lifts towards 1 there: sigma_cap = max(edge, 1 / (1 + (ka)^2)).
inline double cap(double edgeSigma, double ka) { return std::max(edgeSigma, 1.0 / (1.0 + ka * ka)); }

// the smaller of two efficiencies, smoothly
inline double combine(double a, double b) { return (a > 0.0 && b > 0.0) ? a * b / (a + b) : 0.0; }

}   // namespace Radiation

#endif
