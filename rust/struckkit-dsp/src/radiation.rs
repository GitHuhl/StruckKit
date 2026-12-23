//! Radiation efficiencies (port of Radiation.hpp).

use std::f64::consts::PI;

/// Maidanik's edge efficiency for a panel whose bending (or membrane) waves travel at alpha
/// times the speed of sound, wavenumber k, perimeter and area.
pub fn edge(alpha: f64, k: f64, perimeter: f64, area: f64) -> f64 {
    if alpha >= 0.99 {
        return 1.0;
    }
    if alpha <= 0.0 || k <= 0.0 {
        return 0.0;
    }
    let a2 = alpha * alpha;
    let g = ((1.0 - a2) * ((1.0 + alpha) / (1.0 - alpha)).ln() + 2.0 * alpha) / (1.0 - a2).powf(1.5);
    (perimeter * a2 * g / (2.0 * PI * area * k)).min(1.0)
}

/// The edges' limit, lifting towards 1 at low ka where the caller's multipole is exact.
pub fn cap(edge_sigma: f64, ka: f64) -> f64 {
    edge_sigma.max(1.0 / (1.0 + ka * ka))
}

/// Two limits combined: ab / (a + b).
pub fn combine(a: f64, b: f64) -> f64 {
    if a > 0.0 && b > 0.0 {
        a * b / (a + b)
    } else {
        0.0
    }
}
