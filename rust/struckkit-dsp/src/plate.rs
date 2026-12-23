//! A free circular Kirchhoff plate's modes (port of PlateModes.hpp): the exact table below
//! lam = 40 (plate_table.rs), a WKB rule above it.

pub use crate::plate_table::*;
use std::f64::consts::PI;

/// J_m(x) by Miller's downward recurrence, normalised by the sum rule J0 + 2 sum J_2k = 1.
pub fn bessel_j(m: i32, x: f64) -> f64 {
    if x == 0.0 {
        return if m == 0 { 1.0 } else { 0.0 };
    }
    let big = (m as f64).max(x);
    let mut start = (big + 30.0 + 3.0 * big.sqrt()) as i32;
    start += start & 1;
    let (mut jp1, mut j, mut sum_even, mut result) = (0.0f64, 1.0e-30f64, 0.0f64, 0.0f64);
    let mut k = start;
    while k > 0 {
        let jm1 = (2.0 * k as f64 / x) * j - jp1;
        jp1 = j;
        j = jm1;
        if j.abs() > 1.0e200 {
            j *= 1.0e-200;
            jp1 *= 1.0e-200;
            sum_even *= 1.0e-200;
            result *= 1.0e-200;
        }
        if k - 1 == m {
            result = j;
        }
        if ((k - 1) & 1) == 0 && k - 1 > 0 {
            sum_even += j;
        }
        k -= 1;
    }
    result / (j + 2.0 * sum_even)
}

/// I_m(x) by its power series.
pub fn bessel_i(m: i32, x: f64) -> f64 {
    let h = 0.5 * x;
    let mut term = 1.0;
    for i in 1..=m {
        term *= h / i as f64;
    }
    let mut sum = term;
    let h2 = h * h;
    for k in 1..400 {
        term *= h2 / (k as f64 * (k + m) as f64);
        sum += term;
        if term < 1e-17 * sum {
            break;
        }
    }
    sum
}

/// A table mode's radial shape at r (0..1), mass-normalised.
pub fn table_shape(p: &PlateModeIndex, r: f64) -> f64 {
    let edge = if p.c != 0.0 { p.c * bessel_i(p.m, p.lam * r) / bessel_i(p.m, p.lam) } else { 0.0 };
    (bessel_j(p.m, p.lam * r) + edge) * p.inv_norm
}

pub fn radial_phase(m: i32, lam: f64) -> f64 {
    (lam * lam - (m as f64) * (m as f64)).sqrt() - m as f64 * (m as f64 / lam).acos()
}

pub fn wkb_delta(mu: f64) -> f64 {
    PLATE_WKB_DELTA0 + PLATE_WKB_DELTA1 * mu + PLATE_WKB_DELTA2 * mu * mu
}

/// lam for (m, n) above the table: Phi_m(lam) = pi (n + delta), by Newton's method.
pub fn wkb_lambda(m: i32, n: i32) -> f64 {
    let mut lam = (m as f64 + 1.0).max(PI * (n as f64 + 0.5 * m as f64) + 1.0);
    for _ in 0..30 {
        let mu = m as f64 / lam;
        let f = radial_phase(m, lam) - PI * (n as f64 + wkb_delta(mu));
        let d = (1.0 - mu * mu).max(1e-6).sqrt();
        let next = (m as f64 + 1e-6).max(lam - f / d);
        if (next - lam).abs() < 1e-9 * lam {
            lam = next;
            break;
        }
        lam = next;
    }
    lam
}

/// A WKB mode's radial shape at r, mass-normalised.
pub fn wkb_shape(m: i32, lam: f64, r: f64) -> f64 {
    let x = lam * r;
    let mf = m as f64;
    if x <= mf {
        return 0.0;
    }
    let kappa = (x * x - mf * mf).sqrt().max(0.6 * (mf + 1.0).cbrt());
    let j = (2.0 / (PI * kappa)).sqrt() * (radial_phase(m, x.max(mf + 1e-9)) - PI / 4.0).cos();
    let mu = mf / lam;
    let ang = if m == 0 { 2.0 * PI } else { PI };
    let mass = ang * (1.0 - mu * mu).max(1e-6).sqrt() / (PI * lam);
    j / mass.sqrt()
}
