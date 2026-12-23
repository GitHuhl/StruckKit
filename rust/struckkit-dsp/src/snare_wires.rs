//! Snare wires as a contact problem (port of SnareWires.hpp; see there for the physics).
//!
//! Eight strings of eight pieces each, held by their tension and the beds, land on the
//! snare-side head inelastically (momentum-conserving, restitution 0.3). Each landing rings the
//! head's higher modes and radiates as a point force on the film. Input: the head's (0,1)-pair
//! displacement at its centre (m); output: pressure at 1 m (Pa).

use crate::membrane::{bessel_j, COUNT as MEMBRANE_COUNT, INDEX as MEMBRANE};
use crate::radiation;
use std::f64::consts::PI;

pub const STRINGS: usize = 8;
pub const POINTS: usize = 8;
pub const N: usize = STRINGS * POINTS;
const HEAD_MODES: usize = 12;

const TUNE_SPREAD: [f64; STRINGS] = [0.84, 1.02, 1.13, 0.91, 0.95, 1.17, 1.21, 0.86];
const PRELOAD_SPREAD: [f64; STRINGS] = [0.70, 1.05, 1.20, 0.92, 0.85, 1.25, 1.30, 0.75];

const HEAD_RADIUS: f64 = 7.0 * 0.0254;
const RESO_SIGMA: f64 = 0.11; // 3 mil film (estimate)
const STRAND_KG: f64 = 0.0018; // estimate
const STRANDS_PER: f64 = 20.0 / STRINGS as f64;
const POINT_KG: f64 = STRAND_KG * STRANDS_PER / POINTS as f64;
const MASS_RATIO: f64 = POINT_KG / (RESO_SIGMA * HEAD_RADIUS * HEAD_RADIUS);
const STRAND_LENGTH: f64 = 0.30;
const SET_WIDTH: f64 = 0.07;
const C: f64 = 343.0;
const RHO_C: f64 = 1.2 * 343.0;
const LISTEN_R: f64 = 1.0;
const RESTITUTION: f32 = 0.3; // steel coil on a Mylar film (estimate)
const POINT_RAD: f64 = 1.2 / (2.0 * 1.41421356 * PI * RESO_SIGMA * LISTEN_R); // Pa per N

#[derive(Clone, Debug)]
pub struct SnareWires {
    sample_rate: f64,
    tension: f32,
    k: [f64; STRINGS],
    preload: [f64; STRINGS],
    damp: f64,
    pos: [f32; N + 2], // a spare either side
    end_l: [f32; N],
    end_r: [f32; N],
    vel: [f32; N],
    reach: [f32; N],
    mu_f: [f32; N],
    kp: [f32; N],
    a0: [f32; N],
    bed: [f32; N],
    steady: [f32; N],
    on: [f32; N],
    head_prev: f64,
    pf_x: f64,
    pf_h: f64,
    pf_l: f64,
    pf_ha: f64,
    pf_la: f64,
    head_f: f64,
    head_t60: f64,
    head_tilt: f64,
    n_head: usize,
    a1: [f32; HEAD_MODES],
    a2: [f32; HEAD_MODES],
    rad: [f32; HEAD_MODES],
    kick: [f32; HEAD_MODES],
    phi: [[f32; N]; HEAD_MODES],
    x1: [f32; HEAD_MODES],
    x0: [f32; HEAD_MODES],
    hm_prev: [f32; N],
}

impl Default for SnareWires {
    fn default() -> Self {
        SnareWires {
            sample_rate: 48000.0,
            tension: -1.0,
            k: [0.0; STRINGS],
            preload: [0.0; STRINGS],
            damp: 0.0,
            pos: [0.0; N + 2],
            end_l: [0.0; N],
            end_r: [0.0; N],
            vel: [0.0; N],
            reach: [0.0; N],
            mu_f: [0.0; N],
            kp: [0.0; N],
            a0: [0.0; N],
            bed: [0.0; N],
            steady: [0.0; N],
            on: [1.0; N],
            head_prev: 0.0,
            pf_x: 0.0,
            pf_h: 0.0,
            pf_l: 0.0,
            pf_ha: 1.0,
            pf_la: 1.0,
            head_f: 0.0,
            head_t60: 0.0,
            head_tilt: 0.0,
            n_head: 0,
            a1: [0.0; HEAD_MODES],
            a2: [0.0; HEAD_MODES],
            rad: [0.0; HEAD_MODES],
            kick: [0.0; HEAD_MODES],
            phi: [[0.0; N]; HEAD_MODES],
            x1: [0.0; HEAD_MODES],
            x0: [0.0; HEAD_MODES],
            hm_prev: [0.0; N],
        }
    }
}

impl SnareWires {
    pub fn set_sample_rate(&mut self, sr: f64) {
        self.sample_rate = sr;
        self.pf_ha = (-2.0 * PI * (C / (2.0 * PI * HEAD_RADIUS)) / sr).exp();
        self.pf_la = 1.0 - (-2.0 * PI * 10000.0 / sr).exp();
        self.update_preload();
        self.update_head();
    }

    /// 0 = loose, 1 = tight.
    pub fn set_tension(&mut self, t: f32) {
        let t = t.clamp(0.0, 1.0);
        if t == self.tension {
            return;
        }
        self.tension = t;
        self.update_preload();
    }

    /// The snare-side head's (0,1) in-vacuo frequency, its ring there, and how much faster the
    /// higher modes die.
    pub fn set_head(&mut self, f_reso: f64, t60: f64, tilt: f64) {
        if f_reso == self.head_f && t60 == self.head_t60 && tilt == self.head_tilt {
            return;
        }
        self.head_f = f_reso;
        self.head_t60 = t60;
        self.head_tilt = tilt;
        self.update_head();
    }

    pub fn reset(&mut self) {
        self.x1 = [0.0; HEAD_MODES];
        self.x0 = [0.0; HEAD_MODES];
        self.pos = [0.0; N + 2];
        self.vel = [0.0; N];
        self.on = [1.0; N];
        self.head_prev = 0.0;
        self.pf_x = 0.0;
        self.pf_h = 0.0;
        self.pf_l = 0.0;
        self.hm_prev = [0.0; N];
    }

    pub fn is_quiet(&self) -> bool {
        self.on.iter().all(|&i| i != 0.0)
            && self.x1[..self.n_head].iter().all(|x| x.abs() < 1.0e-10)
            && self.pf_l.abs() <= 1.0e-6
            && self.pf_h.abs() <= 1.0e-6
    }

    /// One sample.
    pub fn process(&mut self, head: f64) -> f32 {
        let head_vel = head - self.head_prev;
        self.head_prev = head;

        let mut hm = [0.0f32; N];
        let mut hmv = [0.0f32; N];
        for q in 0..self.n_head {
            let x = self.x1[q];
            for (a, p) in hm.iter_mut().zip(self.phi[q].iter()) {
                *a += p * x;
            }
        }
        for k in 0..N {
            hmv[k] = hm[k] - self.hm_prev[k];
            self.hm_prev[k] = hm[k];
        }

        let mut lft = [0.0f32; N];
        let mut rgt = [0.0f32; N];
        for k in 0..N {
            lft[k] = self.end_l[k] * self.bed[k] + (1.0 - self.end_l[k]) * self.pos[k];
            rgt[k] = self.end_r[k] * self.bed[k] + (1.0 - self.end_r[k]) * self.pos[k + 2];
        }
        let (hd, hdv, dmp) = (head as f32, head_vel as f32, self.damp as f32);
        let mut react = [0.0f32; N];
        let mut slap = 0.0f32;
        for k in 0..N {
            let p = self.pos[k + 1];
            let v = self.vel[k] + self.kp[k] * (lft[k] + rgt[k] - 2.0 * p) - self.a0[k] - dmp * self.vel[k];
            let x = p + v;
            let h = hd * self.reach[k] + hm[k];
            let hv = hdv * self.reach[k] + hmv[k];
            let inn = if x <= h + 1.0e-10 { 1.0f32 } else { 0.0 };
            let land = inn * (1.0 - self.on[k]);
            let sv = v + self.steady[k];
            let vc = hv + (sv - hv) * self.mu_f[k];
            let e = land * RESTITUTION;
            let rk = inn * (1.0 + e) * (vc - sv);
            react[k] = rk;
            slap += land * rk;
            self.pos[k + 1] = x + inn * (h - x);
            self.vel[k] = v + inn * (vc - v) + e * (vc - sv);
            self.on[k] = inn;
        }

        {
            let f = slap as f64 * POINT_KG * self.sample_rate * self.sample_rate; // N
            let hp = f - self.pf_x;
            self.pf_x = f;
            self.pf_h = self.pf_ha * (self.pf_h + hp);
            self.pf_l += self.pf_la * (self.pf_h - self.pf_l);
            if self.pf_h.abs() < 1.0e-15 && self.pf_l.abs() < 1.0e-15 {
                self.pf_h = 0.0;
                self.pf_l = 0.0;
            }
        }

        let mut head_out = 0.0f64;
        for q in 0..self.n_head {
            let mut acc = [0.0f32; 8];
            for k in (0..N).step_by(8) {
                for l in 0..8 {
                    acc[l] += self.phi[q][k + l] * react[k + l];
                }
            }
            let fq = ((acc[0] + acc[1]) + (acc[2] + acc[3])) + ((acc[4] + acc[5]) + (acc[6] + acc[7]));
            let mut xn = self.a1[q] * self.x1[q] + self.a2[q] * self.x0[q] - self.kick[q] * fq;
            if xn.abs() < 1.0e-20 {
                xn = 0.0;
            }
            head_out += (self.rad[q] * (xn - self.x1[q])) as f64;
            self.x0[q] = self.x1[q];
            self.x1[q] = xn;
        }
        (head_out + POINT_RAD * self.pf_l) as f32
    }

    fn update_preload(&mut self) {
        let t = self.tension.max(0.0) as f64;
        let fw = 50.0 * 3f64.powf(t); // Hz (estimate)
        let p = 3.0e-5 * 10f64.powf(t); // m: bed depth (estimate)
        let sn = (PI / (2.0 * (POINTS as f64 + 1.0))).sin();
        for s in 0..STRINGS {
            let w = 2.0 * PI * fw * TUNE_SPREAD[s] / self.sample_rate;
            let sq = w / (2.0 * sn);
            self.k[s] = sq * sq;
            self.preload[s] = p * PRELOAD_SPREAD[s];
        }
        self.damp = 2.0 * 6.9078 / (0.15 * self.sample_rate);
        for k in 0..N {
            let (st, j) = (k / POINTS, k % POINTS);
            let end = j == 0 || j == POINTS - 1;
            self.kp[k] = self.k[st] as f32;
            self.a0[k] = (2.0 * self.k[st] * self.preload[st] / POINTS as f64) as f32;
            self.bed[k] = (-self.preload[st]) as f32;
            self.end_l[k] = if j == 0 { 1.0 } else { 0.0 };
            self.end_r[k] = if j == POINTS - 1 { 1.0 } else { 0.0 };
            self.steady[k] = self.a0[k] + if end { (self.k[st] * self.preload[st]) as f32 } else { 0.0 };
        }
    }

    fn point_place(k: usize) -> (f64, f64) {
        let (s, j) = (k / POINTS, k % POINTS);
        let x = (-0.5 + (j as f64 + 1.0) / (POINTS as f64 + 1.0)) * STRAND_LENGTH;
        let y = (-0.5 + (s as f64 + 0.5) / STRINGS as f64) * SET_WIDTH;
        ((x * x + y * y).sqrt() / HEAD_RADIUS, y.atan2(x))
    }

    fn update_head(&mut self) {
        let j01 = MEMBRANE[0].j;
        for k in 0..N {
            let (r, _) = Self::point_place(k);
            self.reach[k] = bessel_j(0, j01 * r.min(1.0)) as f32;
        }
        self.n_head = 0;
        if !(self.head_f > 0.0) {
            return;
        }
        for md in MEMBRANE.iter().take(MEMBRANE_COUNT).skip(1) {
            if self.n_head >= HEAD_MODES {
                break;
            }
            let f = self.head_f * md.j / j01;
            if f > 0.45 * self.sample_rate {
                break;
            }
            let w = 2.0 * PI * f / self.sample_rate;
            let t60 = self.head_t60 * (md.j / j01).powf(-self.head_tilt);
            let rr = (-6.9078 / (t60.max(0.005) * self.sample_rate)).exp();
            let q = self.n_head;
            self.n_head += 1;
            self.a1[q] = (2.0 * rr * w.cos()) as f32;
            self.a2[q] = (-rr * rr) as f32;
            let b = (w.sin() / w) as f32;
            let norm = 1.0 / (PI.sqrt() * bessel_j(md.m + 1, md.j).abs()) * if md.m == 0 { 1.0 } else { 2f64.sqrt() };
            let mut s2 = 0.0;
            for k in 0..N {
                let (r, th) = Self::point_place(k);
                self.phi[q][k] = (norm * bessel_j(md.m, md.j * r.min(1.0)) * (md.m as f64 * th).cos()) as f32;
                s2 += self.phi[q][k] as f64 * self.phi[q][k] as f64;
            }
            self.kick[q] = (b as f64 * MASS_RATIO / (1.0 + MASS_RATIO * s2)) as f32;
            let (a, kw) = (HEAD_RADIUS, 2.0 * PI * f / C);
            let cm = 2.0 * PI * a * self.head_f / j01;
            let se = radiation::edge(cm / C, kw, 2.0 * PI * a, PI * a * a);
            let sig = if md.m == 0 {
                let i0 = 2.0 * PI.sqrt() / md.j;
                radiation::combine(kw * kw * a * a * i0 * i0 / (4.0 * PI), se)
            } else {
                let x = (0.5 * kw * a).powf(2.0 * (md.m as f64 + 1.0));
                radiation::combine(x / (1.0 + x), se)
            };
            self.rad[q] = (RHO_C * a * (sig / (4.0 * PI)).sqrt() / LISTEN_R * self.sample_rate) as f32;
        }
        for k in 0..N {
            let s2: f64 = (0..self.n_head).map(|q| self.phi[q][k] as f64 * self.phi[q][k] as f64).sum();
            let mu = MASS_RATIO * s2;
            self.mu_f[k] = (mu / (1.0 + mu)) as f32;
        }
    }
}
