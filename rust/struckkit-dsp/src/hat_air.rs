//! The air squeezed between a hi-hat's cymbals (port of HatAir.hpp): the cup volume, the
//! rim's slit (inertance, Bernoulli jet loss, Poiseuille viscosity), adiabatic stiffness.

use std::f64::consts::PI;

pub const POINTS: usize = 8;

const RHO: f64 = 1.2;
const GAMMA: f64 = 1.4;
const P0: f64 = 1.013e5;
const DISCHARGE: f64 = 0.6; // estimate
const CUP_VOLUME: f64 = 30.0e-6; // estimate
const LEAK: f64 = 20.0e-6; // estimate
const SUB: usize = 2;
const SLIT_DEPTH: f64 = 5.0e-3; // estimate

#[derive(Clone, Debug)]
pub struct HatAir {
    dt: f64,
    a: f64,
    p: f64,
    q: f64,
    prev: [f64; POINTS],
    prev_cav: f64,
    have: bool,
}

impl Default for HatAir {
    fn default() -> Self {
        HatAir { dt: 1.0 / 48000.0, a: 0.178, p: 0.0, q: 0.0, prev: [0.0; POINTS], prev_cav: 0.0, have: false }
    }
}

impl HatAir {
    pub fn setup(&mut self, sample_rate: f64, diameter_inch: f64) {
        self.dt = 1.0 / sample_rate;
        self.a = 0.5 * diameter_inch * 0.0254;
        self.reset();
    }

    pub fn reset(&mut self) {
        self.p = 0.0;
        self.q = 0.0;
        self.have = false;
    }

    /// `gaps`: the rim's gap at POINTS places (m); `cavity`: the mean gap over the cup (m).
    /// Adds level x (volume acceleration) to `out`.
    pub fn process(&mut self, gaps: &[f64; POINTS], cavity: f64, out: &mut [f32], level: f32) {
        if self.have && (cavity - self.prev_cav).abs() > 1.0e-3 {
            self.reset();
        }
        if !self.have {
            self.prev = *gaps;
            self.prev_cav = cavity;
            self.have = true;
        }
        let n = out.len();
        let area = PI * self.a * self.a;
        let slit_per = DISCHARGE * 2.0 * PI * self.a / POINTS as f64;
        let (mean_prev, mean) = (self.prev_cav, cavity);
        for (i, o) in out.iter_mut().enumerate() {
            let u0 = i as f64 / n as f64;
            let u1 = (i + 1) as f64 / n as f64;
            let g0 = mean_prev + (mean - mean_prev) * u0;
            let g1 = mean_prev + (mean - mean_prev) * u1;
            let v = CUP_VOLUME + area * (0.5 * (g0 + g1)).max(0.0);
            let dv = area * (g1.max(0.0) - g0.max(0.0));
            let mut slit = 0.0;
            for j in 0..POINTS {
                slit += LEAK.max(self.prev[j] + (gaps[j] - self.prev[j]) * (0.5 * (u0 + u1)));
            }
            slit *= slit_per;
            let q0 = self.q;
            let mut q = self.q;
            for _ in 0..SUB {
                let dt = self.dt / SUB as f64;
                let c1 = dt * slit / (RHO * SLIT_DEPTH);
                let c2 = dt / (2.0 * SLIT_DEPTH * slit);
                let w = 2.0 * PI * self.a;
                let hs = (slit / (DISCHARGE * w)).max(1e-5);
                let rv = 12.0 * 1.8e-5 * SLIT_DEPTH / (w * hs * hs * hs);
                let den = 1.0 + c1 * rv;
                let r = (q + c1 * self.p) / den;
                let c2v = c2 / den;
                q = r.signum() * (-1.0 + (1.0 + 4.0 * c2v * r.abs()).sqrt()) / (2.0 * c2v);
                if r == 0.0 {
                    q = 0.0;
                }
                let k = GAMMA * (P0 + self.p).max(0.0) / v;
                self.p = (-0.99 * P0).max(self.p - k * (dv / SUB as f64 + q * dt));
            }
            *o += level * ((q - q0) / self.dt) as f32;
            self.q = q;
        }
        self.prev = *gaps;
        self.prev_cav = cavity;
    }

    pub fn is_quiet(&self) -> bool {
        self.p.abs() < 1e-3 && self.q.abs() < 1e-7
    }
}
