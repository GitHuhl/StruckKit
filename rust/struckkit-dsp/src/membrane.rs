//! A circular membrane's modes (port of MembraneModes.hpp).

#[derive(Clone, Copy, Debug)]
pub struct ModeIndex {
    pub m: i32,
    pub n: i32,
    pub j: f64,
}

const fn mi(m: i32, n: i32, j: f64) -> ModeIndex {
    ModeIndex { m, n, j }
}

/// The (m, n) modes in order of frequency, with the Bessel zero j_mn.
pub const INDEX: [ModeIndex; 40] = [
    mi(0, 1, 2.40483), mi(1, 1, 3.83171), mi(2, 1, 5.13562),
    mi(0, 2, 5.52008), mi(3, 1, 6.38016), mi(1, 2, 7.01559),
    mi(4, 1, 7.58834), mi(2, 2, 8.41724), mi(0, 3, 8.65373),
    mi(5, 1, 8.77148), mi(3, 2, 9.76102), mi(6, 1, 9.93611),
    mi(1, 3, 10.17347), mi(4, 2, 11.06471), mi(7, 1, 11.08637),
    mi(2, 3, 11.61984), mi(0, 4, 11.79153), mi(8, 1, 12.22509),
    mi(5, 2, 12.33860), mi(3, 3, 13.01520), mi(1, 4, 13.32369),
    mi(9, 1, 13.35430), mi(6, 2, 13.58929), mi(4, 3, 14.37254),
    mi(10, 1, 14.47550), mi(2, 4, 14.79595), mi(7, 2, 14.82127),
    mi(0, 5, 14.93092), mi(11, 1, 15.58985), mi(5, 3, 15.70017),
    mi(8, 2, 16.03777), mi(3, 4, 16.22347), mi(1, 5, 16.47063),
    mi(12, 1, 16.69825), mi(6, 3, 17.00382), mi(9, 2, 17.24122),
    mi(4, 4, 17.61597), mi(13, 1, 17.80144), mi(2, 5, 17.95982),
    mi(0, 6, 18.07106),
];
pub const COUNT: usize = INDEX.len();

/// J_m(x), integer m, by its power series (exact to double precision for the arguments here).
pub fn bessel_j(m: i32, x: f64) -> f64 {
    let h = 0.5 * x;
    let mut term = 1.0;
    for i in 1..=m {
        term *= h / i as f64;
    }
    let mut sum = term;
    let h2 = h * h;
    for k in 1..80 {
        term *= -h2 / (k as f64 * (k + m) as f64);
        sum += term;
        if term.abs() < 1e-17 * sum.abs() && k > h as i32 {
            break;
        }
    }
    sum
}

/// J_m(x) accurate at any x (as std::cyl_bessel_j, to ~1e-14): Miller's backward recurrence,
/// normalised by J0 + 2 (J2 + J4 + ...) = 1. [`bessel_j`] is the power series MembraneModes.hpp
/// uses, which cancels catastrophically past x ~ 10 (its terms grow as e^x).
pub fn cyl_bessel_j(m: i32, x: f64) -> f64 {
    let sign = if x < 0.0 && m % 2 == 1 { -1.0 } else { 1.0 };
    let x = x.abs();
    let top = m.max(x as i32) as f64;
    let mut n = (top + 60.0 + (200.0 * top).sqrt()) as i32;
    n += n & 1;
    let (mut jp, mut j) = (0.0f64, 1e-300f64);
    let (mut sum, mut ans) = (0.0f64, 0.0f64);
    let mut k = n;
    while k > 0 {
        let jm = 2.0 * k as f64 / x * j - jp;
        jp = j;
        j = jm;
        if j.abs() > 1e250 {
            j *= 1e-250;
            jp *= 1e-250;
            ans *= 1e-250;
            sum *= 1e-250;
        }
        k -= 1;
        if k % 2 == 0 && k > 0 {
            sum += j;
        }
        if k == m {
            ans = j;
        }
    }
    sign * ans / (2.0 * sum + j)
}

/// A mode's shape at radius rho (0..1), mass-normalised over the unit disc.
pub fn strike_weight(mode: &ModeIndex, rho: f64) -> f64 {
    let shape = bessel_j(mode.m, mode.j * rho);
    let jn1 = bessel_j(mode.m + 1, mode.j);
    let norm2 = 0.5 * jn1 * jn1 * if mode.m == 0 { 2.0 * std::f64::consts::PI } else { std::f64::consts::PI };
    shape / norm2.sqrt()
}

#[derive(Clone, Copy, Debug, Default)]
pub struct CoupledMode {
    /// Frequency relative to the batter head's in-vacuo frequency.
    pub ratio: f64,
    /// Batter-head participation (mass-normalised).
    pub b: f64,
    /// Resonant-head participation (mass-normalised).
    pub s: f64,
}

/// The two heads' (0,1) modes coupled through the shell's air spring.
pub fn couple_heads(wr_ratio: f64, mu: f64, air_k: f64) -> [CoupledMode; 2] {
    let kb = 1.0 + air_k;
    let ks = mu * wr_ratio * wr_ratio + air_k;
    let kc = -air_k;
    let (a, b, c) = (mu, -(mu * kb + ks), kb * ks - kc * kc);
    let disc = (b * b - 4.0 * a * c).max(0.0).sqrt();
    let lam = [(-b - disc) / (2.0 * a), (-b + disc) / (2.0 * a)];
    let mut out = [CoupledMode::default(); 2];
    for i in 0..2 {
        let bb = 1.0;
        let s = if air_k > 0.0 { (kb - lam[i]) / air_k } else { 0.0 };
        let n = (bb * bb + mu * s * s).sqrt();
        out[i] = CoupledMode { ratio: lam[i].max(0.0).sqrt(), b: bb / n, s: s / n };
    }
    out
}
