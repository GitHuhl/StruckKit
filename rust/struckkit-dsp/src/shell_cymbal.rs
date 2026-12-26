//! A cymbal as a shallow spherical shell (port of ShellCymbal.cpp; see there for the physics).
//!
//! Every mode of a free Kirchhoff plate below `max_freq`, raised by the dome's membrane stiffness,
//! as explicit two-pole resonators, coupled through Berger stretching (the energy-stable SAV form
//! when the stretch is strong). Struck through a simulated stick contact. Hi-hats add a bottom
//! cymbal, the top's rigid motion on its clutch, Hertz rim contacts with friction, and the felt
//! clutch's dashpots. Output is pressure at 1 m (Pa).
//!
//! Tables (everything fixed by the config and the sample rate) are built off the audio path and
//! shared by every voice with the same settings; each voice keeps only its moving state.

use crate::plate::{self, PLATE_MODES, PLATE_TABLE_LAM_MAX};
use crate::radiation;
use crate::stick_contact::{self, Mode as StickMode, Tip};
use std::f64::consts::PI;
use std::sync::{Arc, Mutex, OnceLock};

pub const MAX_MODES: usize = 4096;
pub const CONTACTS: usize = 8;

const YOUNG: f64 = 1.0e11;
const DENSITY: f64 = 8600.0;
const POISSON: f64 = 0.33;
fn bending_speed() -> f64 {
    (YOUNG / (12.0 * DENSITY * (1.0 - POISSON * POISSON))).sqrt()
}
fn sheet_speed() -> f64 {
    (YOUNG / DENSITY).sqrt()
}
const SPEED_OF_SOUND: f64 = 343.0;
const IN_PLANE_FACTOR: f64 = 0.3;
const STICK_TIP: Tip = Tip { k: 1.2e9, p: 1.5, lambda: 0.2 };
const STICK_TOP_HZ: f64 = 3000.0;
const STICK_MODES: usize = 48;
const SPLIT: f64 = 0.004;
const MIC_ANGLE: f64 = 0.35;
const LISTEN_R: f64 = 1.0;
const PRESSURE_PER_VEL: f64 = 1.2 * SPEED_OF_SOUND / (2.5066282746 * LISTEN_R);
const RIM_RADIUS: f64 = 0.001;
const FRICTION: f64 = 0.25;
const SLIP_EPS: f64 = 1.0e-3;
const CLUTCH_TRANS: f64 = 30.0;
const CLUTCH_TILT: f64 = 0.02;
const HAT_STRIKE_ANGLE: f64 = 0.6;
const HUNT_CROSSLEY: f64 = 2.0;
const LINE_NORMAL_LOSS: f64 = 0.5;
const LINE_SLIP_EPS: f64 = 6.7e-3;
const BOTTOM_THICK: f64 = 1.25;
const BOTTOM_MAX_HZ: f64 = 12000.0;
const CONTACT_MAX_HZ: f64 = 5000.0;
const BOTTOM_RADIATION: f64 = 0.6;
const BOTTOM_BUDGET: usize = 1024;
const STRIKE_MAX: usize = 4096;
const CACHE_SIZE: usize = 24;
/// The gripping hand: the patch of edge it covers (its angular span, about 9 cm of a 20" rim, both
/// faces), from this radius out, centred on the strike's side.
/// How much of a flange's curvature stiffening its modes feel: a narrow band, it lets most
/// modes bend round it without stretching (an inextensional share, as the in-plane factor).
const FLANGE_STRETCH: f64 = IN_PLANE_FACTOR * IN_PLANE_FACTOR;
const GRIP_SPAN: f64 = 0.35;
const GRIP_R0: f64 = 0.88;
const GRIP_RADIAL: usize = 4;
const GRIP_ANGLE: f64 = 0.0;

#[derive(Clone, Debug, PartialEq)]
pub struct Config {
    pub diameter_inch: f64,
    pub thickness_mm: f64,
    pub dome_rise: f64,
    pub loss_factor: f64,
    pub max_t60: f64,
    pub strike_radius: f64,
    pub max_freq: f64,
    pub max_modes: i32,
    pub nonlinear: bool,
    pub seed: u32,
    pub tip_mass: f64,
    pub max_stick_speed: f64,
    pub hat: bool,
    pub hat_gap_mm: f64,
    pub hat_tilt_mm: f64,
    pub hat_press_n: f64,
    pub hat_lift_hz: f64,
    pub hat_tilt_hz: f64,
    pub hat_clutch_q: f64,
    /// A china's flange: where its upturned edge starts (fraction of the radius; 1: no flange).
    pub flange_start: f64,
    /// The flange's radius of curvature (mm; its upturn bends the opposite way to the dome).
    pub flange_radius_mm: f64,
}

impl Default for Config {
    fn default() -> Self {
        Config {
            diameter_inch: 18.0,
            thickness_mm: 0.85,
            dome_rise: 0.07,
            loss_factor: 0.00023,
            max_t60: 6.0,
            strike_radius: 0.88,
            max_freq: 16000.0,
            max_modes: 8192,
            nonlinear: true,
            seed: 11,
            tip_mass: 0.08,
            max_stick_speed: 10.0,
            hat: false,
            hat_gap_mm: 20.0,
            hat_tilt_mm: 0.3,
            hat_press_n: 0.0,
            hat_lift_hz: 30.0,
            hat_tilt_hz: 60.0,
            hat_clutch_q: 2.0,
            flange_start: 1.0,
            flange_radius_mm: 0.0,
        }
    }
}

#[derive(Default, Debug)]
struct Sparse {
    idx: Vec<usize>,
    g: Vec<f32>,
    big_g: f64,
    c: f64,
}

/// Everything fixed by the config and sample rate (read-only once built).
#[derive(Debug)]
struct Tables {
    count: usize,
    padded: usize,
    n_top: usize,
    top_hz: f64,
    a1: Vec<f32>,
    a2: Vec<f32>,
    c: Vec<f32>,
    strike: Vec<f32>,
    ak: Vec<f32>,
    bk: Vec<f32>,
    out_l: Vec<f32>,
    out_r: Vec<f32>,
    /// each mode's decay rate (1/s) per N·s/m of a hand gripping the edge ([`ShellCymbal::set_grip`])
    grip: Vec<f32>,
    kb_min: f32,
    kb_max: f32,
    two_c: f64,
    n_contact: usize,
    lift_idx: Option<usize>,
    rim: Vec<Vec<f32>>,
    slip: Vec<Vec<f32>>,
    gt: [f64; CONTACTS],
    clutch: [Sparse; 3],
    gap_target: [f64; CONTACTS],
    g: [[f64; CONTACTS]; CONTACTS],
    hertz_k: f64,
    hunt_crossley: f64,
    stick_y: f64,
    stick_w: Vec<f64>,
    stick_m: Vec<f64>,
    stick_phi: Vec<f64>,
    stick_ot: Vec<f64>,
}

impl Tables {
    fn empty() -> Self {
        Tables {
            count: 0,
            padded: 0,
            n_top: 0,
            top_hz: 0.0,
            a1: vec![0.0; 8],
            a2: vec![0.0; 8],
            c: vec![0.0; 8],
            strike: vec![0.0; 8],
            ak: vec![0.0; 8],
            bk: vec![0.0; 8],
            grip: vec![0.0; 8],
            out_l: vec![0.0; 8],
            out_r: vec![0.0; 8],
            kb_min: -1.0e30,
            kb_max: 1.0e30,
            two_c: 0.0,
            n_contact: 0,
            lift_idx: None,
            rim: vec![vec![0.0; 8]; CONTACTS],
            slip: vec![vec![0.0; 8]; CONTACTS],
            gt: [0.0; CONTACTS],
            clutch: Default::default(),
            gap_target: [0.0; CONTACTS],
            g: [[0.0; CONTACTS]; CONTACTS],
            hertz_k: 0.0,
            hunt_crossley: 0.0,
            stick_y: 0.0,
            stick_w: Vec::new(),
            stick_m: Vec::new(),
            stick_phi: Vec::new(),
            stick_ot: Vec::new(),
        }
    }
}

fn hash_mode(seed: u32, m: i32, n: i32) -> u32 {
    let mut h = seed.wrapping_mul(0x9E3779B1) ^ (m as u32).wrapping_mul(0x85EBCA77) ^ (n as u32).wrapping_mul(0xC2B2AE3D);
    h ^= h >> 15;
    h = h.wrapping_mul(0x2C1B3C6D);
    h ^= h >> 12;
    h = h.wrapping_mul(0x297A2D39);
    h ^= h >> 15;
    h
}
fn unit(h: u32) -> f64 {
    (h & 0xFFFFFF) as f64 / 0x1000000 as f64
}

fn shape_at(table: Option<usize>, m: i32, lam: f64, r: f64) -> f64 {
    match table {
        Some(k) => plate::table_shape(&PLATE_MODES[k], r),
        None => plate::wkb_shape(m, lam, r.min(0.999)),
    }
}

#[derive(Clone, Copy)]
struct Cand {
    f: f64,
    m: i32,
    n: i32,
    lam: f64,
    table: Option<usize>,
}

/// A mode's radial integrals on the unit disc: (∫φ² r dr, the part of it beyond `r0`,
/// ∫φ r dr inside `r0`, ∫φ r dr beyond it).
fn radial_moments(table: Option<usize>, m: i32, lam: f64, r0: f64) -> (f64, f64, f64, f64) {
    const Q: usize = 64;
    let (mut all, mut out, mut m_in, mut m_out) = (0.0, 0.0, 0.0, 0.0);
    for q in 0..Q {
        let r = (q as f64 + 0.5) / Q as f64;
        let phi = shape_at(table, m, lam, r);
        let w = r / Q as f64;
        all += phi * phi * w;
        if r >= r0 {
            out += phi * phi * w;
            m_out += phi * w;
        } else {
            m_in += phi * w;
        }
    }
    (all, out, m_in, m_out)
}

/// A china's upturned edge: where it starts (fraction of the radius) and its ring frequency
/// (sheet speed / 2π R, R its radius of curvature).
#[derive(Clone, Copy)]
struct Flange {
    start: f64,
    f_ring: f64,
}

/// Every mode of a plate below f_top, frequency-sorted. The membrane stiffening of each mode is
/// its curvature-squared share: the dome's over the bow, the flange's (if any) over the edge
/// (the shell's strain energy κ²φ², integrated over where each curvature holds).
fn collect(cp: f64, f_ring: f64, f_top: f64, flange: Option<Flange>) -> Vec<Cand> {
    let f_of = |m: i32, n: i32, lam: f64, table: Option<usize>| {
        let fp = cp * lam * lam;
        let nn = (n + 1) as f64;
        let g = nn * nn / (nn * nn + 0.25 * (m * m) as f64);
        let ring2 = match flange {
            None => f_ring * f_ring,
            Some(fl) => {
                let (all, edge, _, _) = radial_moments(table, m, lam, fl.start);
                let e = if all > 0.0 { edge / all } else { 0.0 };
                f_ring * f_ring * (1.0 - e) + FLANGE_STRETCH * fl.f_ring * fl.f_ring * e
            }
        };
        (fp * fp + g * ring2).sqrt()
    };
    let mut v = Vec::new();
    for (k, p) in PLATE_MODES.iter().enumerate() {
        let f = f_of(p.m, p.n, p.lam, Some(k));
        if f < f_top {
            v.push(Cand { f, m: p.m, n: p.n, lam: p.lam, table: Some(k) });
        }
    }
    let mut m = 0;
    loop {
        let mut any = false;
        for n in 0..2000 {
            let lam = plate::wkb_lambda(m, n);
            if lam < PLATE_TABLE_LAM_MAX {
                continue;
            }
            let f = f_of(m, n, lam, None);
            if !(f < f_top) {
                break;
            }
            v.push(Cand { f, m, n, lam, table: None });
            any = true;
        }
        if !any && m as f64 > PLATE_TABLE_LAM_MAX {
            break;
        }
        if m > 2000 {
            break;
        }
        m += 1;
    }
    // stable, as std::sort is not: equal frequencies never occur between distinct modes here
    v.sort_by(|x, y| x.f.partial_cmp(&y.f).unwrap_or(std::cmp::Ordering::Equal));
    v
}

#[derive(Default)]
struct Raw {
    a1: Vec<f32>,
    a2: Vec<f32>,
    c: Vec<f32>,
    st: Vec<f32>,
    ak: Vec<f32>,
    bk: Vec<f32>,
    ol: Vec<f32>,
    or: Vec<f32>,
    rc: Vec<f32>,
    rs: Vec<f32>,
    sc: Vec<f32>,
    ss: Vec<f32>,
    mo: Vec<i32>,
    fq: Vec<f64>,
    gp: Vec<f32>,
}

fn build(c: &Config, sr: f64) -> Tables {
    let mut t = Tables::empty();
    if !(c.diameter_inch >= 4.0 && c.diameter_inch <= 40.0) || !(c.thickness_mm >= 0.1 && c.thickness_mm <= 10.0) || !(sr > 0.0) {
        return t;
    }
    let kb = bending_speed();
    let a = 0.5 * c.diameter_inch * 0.0254;
    let h = c.thickness_mm * 1e-3;
    let area = PI * a * a;
    let cp = h * kb / (2.0 * PI * a * a);
    let rc = a / (2.0 * c.dome_rise);
    let f_ring = sheet_speed() / (2.0 * PI * rc);
    let f_max = c.max_freq.min(0.45 * sr);
    let dt = 1.0 / sr;

    let flange = if c.flange_start < 1.0 && c.flange_radius_mm > 0.0 {
        Some(Flange { start: c.flange_start.max(0.5), f_ring: sheet_speed() / (2.0 * PI * c.flange_radius_mm * 1e-3) })
    } else {
        None
    };
    let all = collect(cp, f_ring, f_max, flange);
    let pressed = c.hat && c.hat_press_n > 0.0;
    let bottom = c.hat && !pressed;
    let mut raw = Raw::default();
    let mut raw_lift: Option<usize> = None;
    let r_s = c.strike_radius.min(0.999);
    t.top_hz = 0.0;
    let budget = (c.max_modes.max(0) as usize).min(MAX_MODES);

    let emit = |raw: &mut Raw, top_hz: &mut f64, list: &[Cand], hx: f64, ax: f64, t60_cap: f64, rad_gain: f64, seed: u32, is_bottom: bool, cap: usize| {
        let mass_x = DENSITY * hx * ax * ax;
        let p_line = if pressed { c.hat_press_n / (2.0 * PI * ax) } else { 0.0 };
        let c_t = FRICTION * p_line / LINE_SLIP_EPS;
        let c_n = LINE_NORMAL_LOSS * p_line;
        for x in list {
            let need = if x.m == 0 { 1 } else { 2 };
            if raw.a1.len() + need > cap {
                break;
            }
            if !is_bottom {
                *top_hz = x.f;
            }
            let phi_s = if is_bottom { 0.0 } else { shape_at(x.table, x.m, x.lam, r_s) };
            let mut mean = 0.0;
            let mut mean_edge = 0.0;
            if x.m == 0 && !is_bottom {
                let q_n = 256;
                let r0 = flange.map_or(2.0, |f| f.start);
                for q in 0..q_n {
                    let r = (q as f64 + 0.5) / q_n as f64;
                    let v = shape_at(x.table, 0, x.lam, r) * r;
                    if r >= r0 {
                        mean_edge += v;
                    } else {
                        mean += v;
                    }
                }
                mean *= 2.0 * PI / q_n as f64;
                mean_edge *= 2.0 * PI / q_n as f64;
            }
            // the stretch each mode drives: the curvature times its mean displacement (the flange
            // curls the other way, so its share opposes the dome's)
            let k_flange = if c.flange_radius_mm > 0.0 { 1.0 / (c.flange_radius_mm * 1e-3) } else { 0.0 };
            let ak = if is_bottom { 0.0 } else { 2.0 / PI * (mean / rc - IN_PLANE_FACTOR * mean_edge * k_flange) };
            // a hand on the edge: a damper spread over a patch of rim, so each mode loses
            // D <ψ²>_patch / 2M per second (per N·s/m of D), M its modal mass
            let (grip_norm, grip_edge) = if is_bottom {
                (1.0, 0.0)
            } else {
                let (all, _, _, _) = radial_moments(x.table, x.m, x.lam, 2.0);
                let mut e = 0.0;
                for q in 0..GRIP_RADIAL {
                    let r = GRIP_R0 + (1.0 - GRIP_R0) * (q as f64 + 0.5) / GRIP_RADIAL as f64;
                    let v = shape_at(x.table, x.m, x.lam, r.min(0.999));
                    e += v * v / GRIP_RADIAL as f64;
                }
                (all, e)
            };
            let bk = if is_bottom { 0.0 } else { x.lam * x.lam / (2.0 * PI * ax * ax) };
            let k_ac = 2.0 * PI * x.f / SPEED_OF_SOUND;
            let alpha = (2.0 * PI * x.f * kb * hx).sqrt() / SPEED_OF_SOUND;
            let xr = (0.5 * k_ac * ax).powf(2.0 * x.m as f64 + 4.0);
            let rad = radiation::combine(xr / (1.0 + xr), radiation::edge(alpha, k_ac, 2.0 * PI * ax, PI * ax * ax)).sqrt();
            let mut t60 = 0.02f64.max(t60_cap.min(2.2 / (c.loss_factor * x.f)));
            let phi_r = if c.hat { shape_at(x.table, x.m, x.lam, 0.999) } else { 0.0 };
            let d_phi_r = if c.hat { (phi_r - shape_at(x.table, x.m, x.lam, 0.989)) / 0.010 } else { 0.0 };
            let slip_k = 0.5 * hx * d_phi_r / ax;
            if pressed && !is_bottom {
                let ring = (if x.m == 0 { 2.0 } else { 1.0 }) * PI * ax;
                let d = (c_t * slip_k * slip_k + c_n * phi_r * phi_r) * ring;
                let sigma = d / (2.0 * mass_x);
                t60 = 1.0 / (1.0 / t60 + sigma / 6.907755);
            }
            let hsh = hash_mode(seed, x.m, x.n);
            let psi = 2.0 * PI * unit(hsh);
            let eps = SPLIT * (2.0 * unit(hsh >> 7 ^ 0x5A5A5A) - 1.0);
            for part in 0..need {
                let ang = |th: f64| {
                    if x.m == 0 {
                        return 1.0;
                    }
                    let ph = x.m as f64 * (th - psi);
                    if part == 0 { ph.cos() } else { ph.sin() }
                };
                let f = if x.m == 0 { x.f } else { x.f * if part == 0 { 1.0 - eps } else { 1.0 + eps } };
                let w = 2.0 * PI * f;
                let r = (-6.907755 / (t60 * sr)).exp();
                raw.a1.push((2.0 * r * (w * dt).cos()) as f32);
                raw.a2.push((-r * r) as f32);
                raw.c.push((dt * (w * dt).sin() / (mass_x * w)) as f32);
                raw.st.push((phi_s * ang(0.0)) as f32);
                raw.ak.push(ak as f32);
                raw.bk.push(bk as f32);
                let g = PRESSURE_PER_VEL * ax * (if x.m == 0 { 1.0 } else { 1.41421356 }) * rad_gain * rad / dt;
                raw.ol.push((g * ang(MIC_ANGLE)) as f32);
                raw.or.push((g * ang(-MIC_ANGLE)) as f32);
                let mp = x.m as f64 * psi;
                let bc = if x.m == 0 { 1.0 } else if part == 0 { mp.cos() } else { -mp.sin() };
                let bs = if x.m == 0 { 0.0 } else if part == 0 { mp.sin() } else { mp.cos() };
                let rr = if bottom { if is_bottom { -phi_r } else { phi_r } } else { 0.0 };
                let ss = if bottom { slip_k } else { 0.0 };
                raw.rc.push((rr * bc) as f32);
                raw.rs.push((rr * bs) as f32);
                raw.sc.push((ss * bc) as f32);
                raw.ss.push((ss * bs) as f32);
                raw.mo.push(x.m);
                raw.fq.push(f);
                let (ang_mean, ang_int) = if x.m == 0 {
                    (1.0, 2.0 * PI)
                } else {
                    let md = x.m as f64 * GRIP_SPAN;
                    let sinc = (md).sin() / md;
                    let c2 = (2.0 * x.m as f64 * (GRIP_ANGLE - psi)).cos() * 0.5 * sinc;
                    (if part == 0 { 0.5 + c2 } else { 0.5 - c2 }, PI)
                };
                let modal_mass = DENSITY * hx * ax * ax * ang_int * grip_norm;
                raw.gp.push(if modal_mass > 0.0 { (grip_edge * ang_mean / (2.0 * modal_mass)) as f32 } else { 0.0 });
            }
        }
    };
    let top_cap = if bottom { 8usize.max(budget.saturating_sub(BOTTOM_BUDGET)) } else { budget };
    let mut top_hz = 0.0;
    emit(&mut raw, &mut top_hz, &all, h, a, c.max_t60, 1.0, c.seed, false, top_cap);
    if bottom {
        let mass_x = DENSITY * h * a * a;
        let lift = 1.0 / PI.sqrt();
        let tilt = 2.0 / PI.sqrt();
        let rig = [(c.hat_lift_hz, c.hat_clutch_q, 0), (c.hat_tilt_hz, c.hat_clutch_q, 1), (c.hat_tilt_hz * 1.07, c.hat_clutch_q, 2)];
        for &(gf, gq, kind) in &rig {
            if kind == 0 {
                raw_lift = Some(raw.a1.len());
            }
            let w = 2.0 * PI * gf;
            let r = (-w / (2.0 * gq) * dt).exp();
            let shape = |rr: f64, th: f64| if kind == 0 { lift } else { tilt * rr * if kind == 1 { th.cos() } else { th.sin() } };
            raw.a1.push((2.0 * r * (w * dt).cos()) as f32);
            raw.a2.push((-r * r) as f32);
            raw.c.push((dt * (w * dt).sin() / (mass_x * w)) as f32);
            raw.st.push(shape(r_s, HAT_STRIKE_ANGLE) as f32);
            raw.ak.push(0.0);
            raw.bk.push(0.0);
            raw.ol.push(0.0);
            raw.or.push(0.0);
            raw.rc.push((if kind == 0 { lift } else if kind == 1 { tilt } else { 0.0 }) as f32);
            raw.rs.push((if kind == 2 { tilt } else { 0.0 }) as f32);
            raw.sc.push(0.0);
            raw.ss.push(0.0);
            raw.mo.push(if kind == 0 { 0 } else { 1 });
            raw.fq.push(gf);
            raw.gp.push(0.0);
        }
    }
    t.n_top = raw.a1.len();
    if bottom {
        let hb = h * BOTTOM_THICK;
        let cpb = hb * kb / (2.0 * PI * a * a);
        let all_b = collect(cpb, f_ring, f_max.min(BOTTOM_MAX_HZ), None);
        let mut dummy = 0.0;
        emit(&mut raw, &mut dummy, &all_b, hb, a, c.max_t60, BOTTOM_RADIATION, c.seed.wrapping_mul(7).wrapping_add(3), true, budget);
    }
    t.top_hz = top_hz;
    let count = raw.a1.len();
    t.count = count;
    t.padded = (count + 7) / 8 * 8;
    let pad = t.padded.max(8);
    let in_contact = |k: usize| bottom && raw.fq[k] < CONTACT_MAX_HZ;
    let mut order: Vec<usize> = (0..count).filter(|&k| in_contact(k)).collect();
    let n_contact = order.len();
    order.extend((0..count).filter(|&k| !in_contact(k)));
    let mut inv = vec![0usize; count];
    for (k, &o) in order.iter().enumerate() {
        inv[o] = k;
    }
    t.n_contact = (n_contact + 7) / 8 * 8;
    t.lift_idx = raw_lift.map(|l| inv[l]);
    let perm = |v: &[f32]| {
        let mut d = vec![0.0f32; pad];
        for k in 0..count {
            d[k] = v[order[k]];
        }
        d
    };
    t.a1 = perm(&raw.a1);
    t.a2 = perm(&raw.a2);
    t.c = perm(&raw.c);
    t.strike = perm(&raw.st);
    t.ak = perm(&raw.ak);
    t.bk = perm(&raw.bk);
    t.out_l = perm(&raw.ol);
    t.out_r = perm(&raw.or);
    t.grip = perm(&raw.gp);
    let mut rim = vec![vec![0.0f32; pad]; CONTACTS];
    let mut slip = vec![vec![0.0f32; pad]; CONTACTS];
    for j in 0..CONTACTS {
        let th = 2.0 * PI * j as f64 / CONTACTS as f64 + 0.4;
        for k in 0..n_contact {
            let o = order[k];
            let (cs, sn) = ((raw.mo[o] as f64 * th).cos(), (raw.mo[o] as f64 * th).sin());
            rim[j][k] = (raw.rc[o] as f64 * cs + raw.rs[o] as f64 * sn) as f32;
            slip[j][k] = (raw.sc[o] as f64 * cs + raw.ss[o] as f64 * sn) as f32;
        }
    }
    for j in 0..CONTACTS {
        t.gt[j] = 0.0;
        for k in 0..count {
            t.gt[j] += t.c[k] as f64 * slip[j][k] as f64 * slip[j][k] as f64;
        }
    }
    if bottom {
        t.clutch[0].c = CLUTCH_TRANS;
        t.clutch[1].c = CLUTCH_TILT;
        t.clutch[2].c = CLUTCH_TILT;
        let mut k = 0usize;
        for x in &all {
            let need = if x.m == 0 { 1 } else { 2 };
            if k + need > t.n_top {
                break;
            }
            if x.m == 0 {
                let g0 = shape_at(x.table, 0, x.lam, 0.0);
                t.clutch[0].idx.push(k);
                t.clutch[0].g.push(g0 as f32);
            } else if x.m == 1 {
                let d0 = shape_at(x.table, 1, x.lam, 0.01) / 0.01 / a;
                let psi = 2.0 * PI * unit(hash_mode(c.seed, x.m, x.n));
                for part in 0..2 {
                    let gx = if part == 0 { psi.cos() } else { -psi.sin() };
                    let gy = if part == 0 { psi.sin() } else { psi.cos() };
                    t.clutch[1].idx.push(k + part);
                    t.clutch[1].g.push((d0 * gx) as f32);
                    t.clutch[2].idx.push(k + part);
                    t.clutch[2].g.push((d0 * gy) as f32);
                }
            }
            k += need;
        }
        for sp in t.clutch.iter_mut() {
            for k in sp.idx.iter_mut() {
                *k = inv[*k];
            }
            sp.big_g = 0.0;
            for q in 0..sp.idx.len() {
                sp.big_g += t.c[sp.idx[q]] as f64 * sp.g[q] as f64 * sp.g[q] as f64;
            }
        }
    }
    for j in 0..CONTACTS {
        for i in 0..CONTACTS {
            t.g[j][i] = 0.0;
        }
        for k in 0..count {
            for i in 0..CONTACTS {
                t.g[j][i] += t.c[k] as f64 * rim[j][k] as f64 * rim[i][k] as f64;
            }
        }
        let th = 2.0 * PI * j as f64 / CONTACTS as f64 + 0.4;
        t.gap_target[j] = (c.hat_gap_mm + c.hat_tilt_mm * th.cos()) * 1e-3;
    }
    t.rim = rim;
    t.slip = slip;
    let e_star = YOUNG / (2.0 * (1.0 - POISSON * POISSON));
    t.hertz_k = (4.0 / 3.0) * e_star * RIM_RADIUS.sqrt();
    t.hunt_crossley = HUNT_CROSSLEY;
    t.two_c = if c.nonlinear { 2.0 * IN_PLANE_FACTOR * YOUNG * h * area / (4.0 * (1.0 - POISSON)) } else { 0.0 };
    t.kb_min = -1.0e30;
    t.kb_max = 1.0e30;
    for k in 0..count {
        let cb = t.c[k] as f64 * t.bk[k] as f64;
        if cb <= 0.0 {
            continue;
        }
        let r2 = -(t.a2[k] as f64);
        t.kb_min = t.kb_min.max((-0.9 * (1.0 + r2 + t.a1[k] as f64) / cb) as f32);
        t.kb_max = t.kb_max.min((0.9 * (1.0 + r2 - t.a1[k] as f64) / cb) as f32);
    }
    for k in 0..t.n_top {
        if t.strike[k] == 0.0 || t.c[k] <= 0.0 {
            continue;
        }
        let r = (-(t.a2[k] as f64)).max(1e-12).sqrt();
        let wdt = (t.a1[k] as f64 / (2.0 * r)).clamp(-1.0, 1.0).acos();
        let w = wdt / dt;
        let o = 0.5 * (t.out_l[k] as f64 * t.out_l[k] as f64 + t.out_r[k] as f64 * t.out_r[k] as f64) * dt * dt;
        t.stick_w.push(w);
        t.stick_m.push(dt * wdt.sin() / (t.c[k] as f64 * w));
        t.stick_phi.push(t.strike[k] as f64);
        t.stick_ot.push(o * dt / 1e-12f64.max(-r.ln()));
    }
    t.stick_y = 1.0 / (8.0 * DENSITY * h * h * kb);
    t
}

struct Entry {
    key: Config,
    sr: f64,
    t: Arc<Tables>,
}

/// No tables: one shared copy, never freed (so a voice letting go of it frees nothing).
fn empty_tables() -> Arc<Tables> {
    static E: OnceLock<Arc<Tables>> = OnceLock::new();
    E.get_or_init(|| Arc::new(Tables::empty())).clone()
}

fn cache() -> &'static Mutex<Vec<Entry>> {
    static C: OnceLock<Mutex<Vec<Entry>>> = OnceLock::new();
    C.get_or_init(|| Mutex::new(Vec::new()))
}

/// The tables for (config, rate): from the cache, or built now (outside the lock) and cached.
fn acquire(c: &Config, sr: f64) -> Arc<Tables> {
    let mut key = c.clone();
    key.tip_mass = 0.0;
    key.max_stick_speed = 0.0;
    {
        let mut g = cache().lock().unwrap_or_else(|e| e.into_inner());
        if let Some(i) = g.iter().position(|e| e.sr == sr && e.key == key) {
            let e = g.remove(i);
            let t = e.t.clone();
            g.push(e);
            return t;
        }
    }
    let t = Arc::new(build(&key, sr));
    let mut g = cache().lock().unwrap_or_else(|e| e.into_inner());
    g.push(Entry { key, sr, t: t.clone() });
    if g.len() > CACHE_SIZE {
        g.remove(0);
    }
    t
}

/// One cymbal setup's tables, built ahead of time (allocates and may lock: never on the audio
/// thread). [`ShellCymbal::configure_prepared`] then switches to them without either.
#[derive(Clone)]
pub struct Prepared {
    key: Config,
    sr: f64,
    t: Arc<Tables>,
}

fn table_key(c: &Config) -> Config {
    let mut key = c.clone();
    key.tip_mass = 0.0;
    key.max_stick_speed = 0.0;
    key
}

impl Prepared {
    pub fn build(c: &Config, sr: f64) -> Prepared {
        Prepared { key: table_key(c), sr, t: acquire(c, sr) }
    }
    /// The tables are the ones `c` at `sr` needs.
    pub fn matches(&self, c: &Config, sr: f64) -> bool {
        self.sr == sr && self.key == table_key(c)
    }
    pub(crate) fn same_tables(&self, s: &ShellCymbal) -> bool {
        Arc::ptr_eq(&self.t, &s.t)
    }
}

pub struct ShellCymbal {
    sample_rate: f64,
    config: Config,
    configured: bool,
    t: Arc<Tables>,
    x1: Vec<f32>,
    x0: Vec<f32>,
    pu: Vec<f32>,
    force: Vec<f32>,
    sav_on: bool,
    sav_e: f64,
    strong_samples: u64,
    strike_pos: i64,
    strike_len: i64,
    strike_force: f64,
    last_strain: f64,
    next_l: f32,
    next_p: f32,
    last_peak: f32,
    prev_slip_pos: [f64; CONTACTS],
    clutch_prev: [f64; 3],
    gap: [f64; CONTACTS],
    prev_pen: [f64; CONTACTS],
    max_rim: f64,
    contact_on: u64,
    contact_samples: u64,
    impacts: u64,
    was_in_contact: bool,
    sum_n: f64,
    sum_t: f64,
    clamp_rate: f64,
    clamped: bool,
    grip: f64,
}

impl Default for ShellCymbal {
    fn default() -> Self {
        ShellCymbal {
            sample_rate: 48000.0,
            config: Config::default(),
            configured: false,
            t: empty_tables(),
            x1: vec![0.0; MAX_MODES],
            x0: vec![0.0; MAX_MODES],
            pu: vec![0.0; MAX_MODES],
            force: vec![0.0; STRIKE_MAX],
            sav_on: false,
            sav_e: 0.0,
            strong_samples: 0,
            strike_pos: -1,
            strike_len: 1,
            strike_force: 0.0,
            last_strain: 0.0,
            next_l: 0.0,
            next_p: 0.0,
            last_peak: 0.0,
            prev_slip_pos: [0.0; CONTACTS],
            clutch_prev: [0.0; 3],
            gap: [0.0; CONTACTS],
            prev_pen: [0.0; CONTACTS],
            max_rim: 0.0,
            contact_on: 0,
            contact_samples: 0,
            impacts: 0,
            was_in_contact: false,
            sum_n: 0.0,
            sum_t: 0.0,
            clamp_rate: 0.0,
            clamped: false,
            grip: 0.0,
        }
    }
}

#[cfg(target_arch = "x86_64")]
struct FlushDenormals(u32);
#[cfg(target_arch = "x86_64")]
impl FlushDenormals {
    #[allow(deprecated)]
    fn new() -> Self {
        use std::arch::x86_64::{_mm_getcsr, _mm_setcsr};
        // SAFETY: MXCSR only changes how this thread rounds denormals; restored on drop.
        unsafe {
            let csr = _mm_getcsr();
            _mm_setcsr(csr | 0x8040);
            FlushDenormals(csr)
        }
    }
}
#[cfg(target_arch = "x86_64")]
impl Drop for FlushDenormals {
    #[allow(deprecated)]
    fn drop(&mut self) {
        // SAFETY: restores the caller's MXCSR.
        unsafe { std::arch::x86_64::_mm_setcsr(self.0) }
    }
}
#[cfg(not(target_arch = "x86_64"))]
struct FlushDenormals;
#[cfg(not(target_arch = "x86_64"))]
impl FlushDenormals {
    fn new() -> Self {
        FlushDenormals
    }
}

/// The modes as lanes of 8 (their arrays are padded to a multiple of 8): indexing lanes, not
/// modes, leaves one bounds check per 8 modes, so the loops vectorise.
#[inline(always)]
fn lanes(x: &[f32]) -> &[[f32; 8]] {
    // SAFETY: [f32; 8] has f32's alignment and no padding; the length is rounded down.
    unsafe { std::slice::from_raw_parts(x.as_ptr() as *const [f32; 8], x.len() / 8) }
}
#[inline(always)]
fn lanes_mut(x: &mut [f32]) -> &mut [[f32; 8]] {
    // SAFETY: as `lanes`, and the borrow is unique.
    unsafe { std::slice::from_raw_parts_mut(x.as_mut_ptr() as *mut [f32; 8], x.len() / 8) }
}

#[allow(clippy::too_many_arguments)]
#[inline(always)]
fn step_modes(
    range: std::ops::Range<usize>, fs: f32, k_a: f32, k_b: f32, a1: &[f32], a2: &[f32], cc: &[f32], sk: &[f32], ak: &[f32], bk: &[f32],
    o_l: &[f32], o_r: &[f32], x1: &mut [f32], x0: &mut [f32], acc_ol: &mut [f32; 8], acc_or: &mut [f32; 8], acc_l: &mut [f32; 8], acc_p: &mut [f32; 8],
) {
    let (s, e) = (range.start, range.end);
    let m = (e - s) / 8;
    let (a1, a2, cc, sk) = (&lanes(&a1[s..e])[..m], &lanes(&a2[s..e])[..m], &lanes(&cc[s..e])[..m], &lanes(&sk[s..e])[..m]);
    let (ak, bk, o_l, o_r) = (&lanes(&ak[s..e])[..m], &lanes(&bk[s..e])[..m], &lanes(&o_l[s..e])[..m], &lanes(&o_r[s..e])[..m]);
    let (x1, x0) = (&mut lanes_mut(&mut x1[s..e])[..m], &mut lanes_mut(&mut x0[s..e])[..m]);
    for i in 0..m {
        let (a1, a2, cc, sk, ak, bk, o_l, o_r) = (&a1[i], &a2[i], &cc[i], &sk[i], &ak[i], &bk[i], &o_l[i], &o_r[i]);
        let (x1, x0) = (&mut x1[i], &mut x0[i]);
        for l in 0..8 {
            let x = x1[l];
            let f = fs * sk[l] + k_a * ak[l] + k_b * bk[l] * x;
            let xn = a1[l] * x + a2[l] * x0[l] + cc[l] * f;
            x0[l] = x;
            x1[l] = xn;
            let v = xn - x;
            acc_ol[l] += v * o_l[l];
            acc_or[l] += v * o_r[l];
            acc_l[l] += ak[l] * xn;
            acc_p[l] += bk[l] * xn * xn;
        }
    }
}

impl ShellCymbal {
    pub fn set_sample_rate(&mut self, sr: f64) {
        if sr <= 0.0 || sr == self.sample_rate {
            return;
        }
        self.sample_rate = sr;
        if self.configured {
            self.rebuild();
        }
    }

    /// Rebuilds (or fetches) the tables only if the config changed.
    pub fn configure(&mut self, c: &Config) {
        if self.configured && *c == self.config {
            return;
        }
        self.config = c.clone();
        self.configured = true;
        self.rebuild();
    }

    /// Real time (no lock, no allocation): play with `p`'s tables, and `c`'s stick (its tip mass
    /// and speed). Where `c`'s geometry differs from `p`'s, `p`'s is used. As [`Self::configure`],
    /// a change resets the motion. `p` must outlive its use here: the caller keeps it, so dropping
    /// the old tables never frees them on this thread.
    pub fn configure_prepared(&mut self, c: &Config, p: &Prepared) {
        let mut cfg = p.key.clone();
        cfg.tip_mass = c.tip_mass;
        cfg.max_stick_speed = c.max_stick_speed;
        if self.configured && cfg == self.config && Arc::ptr_eq(&self.t, &p.t) {
            return;
        }
        self.config = cfg;
        self.configured = true;
        self.t = p.t.clone();
        self.reset();
    }

    /// Let go of the tables (not real time: may free them).
    pub fn release(&mut self) {
        self.configured = false;
        self.t = empty_tables();
        self.reset();
    }

    fn rebuild(&mut self) {
        self.t = acquire(&self.config, self.sample_rate);
        self.reset();
    }

    /// Build (or find) the tables ahead of time, so a later note-on only resets state.
    pub fn prewarm(c: &Config, sr: f64) -> bool {
        if !(sr > 0.0 && sr < 1.0e6)
            || !(c.diameter_inch >= 4.0 && c.diameter_inch <= 40.0)
            || !(c.thickness_mm >= 0.1 && c.thickness_mm <= 10.0)
            || !(c.dome_rise >= 0.0 && c.dome_rise <= 0.5)
            || !(c.loss_factor > 0.0 && c.loss_factor < 1.0)
            || !(c.strike_radius >= 0.0 && c.strike_radius <= 1.0)
        {
            return false;
        }
        acquire(c, sr);
        true
    }

    pub fn reset(&mut self) {
        self.grip = 0.0;
        self.clamp_rate = 0.0;
        self.clamped = false;
        self.last_peak = 0.0;
        self.next_l = 0.0;
        self.next_p = 0.0;
        for j in 0..CONTACTS {
            self.gap[j] = self.t.gap_target[j];
            self.prev_pen[j] = 0.0;
            self.prev_slip_pos[j] = 0.0;
        }
        self.clutch_prev = [0.0; 3];
        self.max_rim = 0.0;
        self.contact_on = 0;
        self.contact_samples = 0;
        self.impacts = 0;
        self.was_in_contact = false;
        self.sum_n = 0.0;
        self.sum_t = 0.0;
        self.x1.fill(0.0);
        self.x0.fill(0.0);
        self.strike_pos = -1;
        self.sav_on = false;
    }

    pub fn is_quiet(&self, threshold: f32) -> bool {
        self.strike_pos < 0 && self.last_peak < threshold
    }
    pub fn mode_count(&self) -> usize {
        self.t.count
    }
    pub fn top_frequency(&self) -> f64 {
        self.t.top_hz
    }
    pub fn strain(&self) -> f64 {
        self.last_strain
    }
    pub fn impacts(&self) -> u64 {
        self.impacts
    }
    pub fn strong_samples(&self) -> u64 {
        self.strong_samples
    }
    pub fn max_rim_mm(&self) -> f64 {
        self.max_rim * 1e3
    }

    /// velocity 0..1 maps to a stick speed of 0 .. max_stick_speed; contact in seconds.
    pub fn strike(&mut self, velocity: f32, contact_sec: f64) {
        let velocity = velocity.clamp(0.0, 1.0);
        let mut j_imp = 0.0;
        if self.configured && velocity > 0.0 {
            let t = &*self.t;
            let dt = 1.0 / self.sample_rate;
            let mut md = [StickMode { w: 0.0, m: 0.0, phi: 0.0 }; STICK_MODES];
            let n = t.stick_w.len();
            let mut n_sim = 0;
            while n_sim < n && n_sim < STICK_MODES && t.stick_w[n_sim] < 2.0 * PI * STICK_TOP_HZ {
                md[n_sim] = StickMode { w: t.stick_w[n_sim], m: t.stick_m[n_sim], phi: t.stick_phi[n_sim] };
                n_sim += 1;
            }
            let w_cut = if n_sim > 0 { t.stick_w[n_sim - 1] } else { 2.0 * PI * STICK_TOP_HZ };
            let (_, len) = stick_contact::impulse(
                self.config.tip_mass,
                self.config.max_stick_speed * velocity as f64,
                &STICK_TIP,
                &md[..n_sim],
                self.sample_rate,
                Some(&mut self.force[..]),
                t.stick_y,
                w_cut,
            );
            const GRID: usize = 32;
            let (f_lo, f_hi) = (20.0f64, 0.45 * self.sample_rate);
            let step = (f_hi / f_lo).ln() / (GRID - 1) as f64;
            let mut lp = [0.0f64; GRID];
            for (g, v) in lp.iter_mut().enumerate() {
                *v = 1e-30f64.max(stick_contact::power(&self.force[..len], 2.0 * PI * f_lo * (g as f64 * step).exp() * dt)).ln();
            }
            let (mut e_sim, mut e_hann) = (0.0, 0.0);
            for i in 0..n {
                let f = t.stick_w[i] / (2.0 * PI);
                let x = f * contact_sec;
                let hh = if x < 1e-6 {
                    1.0
                } else if (x - 1.0).abs() < 1e-6 {
                    0.5
                } else {
                    ((PI * x).sin() / (PI * x * (1.0 - x * x))).abs()
                };
                let u = 0.0f64.max(((GRID - 1) as f64 - 1e-9).min((f / f_lo).ln() / step));
                let g = u as usize;
                let x2 = (lp[g] + (u - g as f64) * (lp[g + 1] - lp[g])).exp();
                let g2 = t.stick_phi[i] * t.stick_phi[i] / (t.stick_m[i] * t.stick_m[i]) * t.stick_ot[i];
                e_sim += g2 * x2;
                e_hann += g2 * hh * hh;
            }
            j_imp = if e_hann > 0.0 { (e_sim / e_hann).sqrt() } else { 0.0 };
        }
        self.strike_len = 1i64.max((contact_sec * self.sample_rate).round() as i64);
        let area = if self.strike_len <= 1 { 1.0 } else { 0.5 * self.strike_len as f64 };
        self.strike_force = j_imp * self.sample_rate / area;
        self.strike_pos = 0;
    }

    pub fn process(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        let n = out_l.len();
        if !self.configured {
            out_l.fill(0.0);
            out_r.fill(0.0);
            self.last_peak = 0.0;
            return;
        }
        if self.config.hat && self.config.hat_press_n <= 0.0 && !self.clamped {
            self.run::<true>(out_l, out_r);
        } else {
            self.run::<false>(out_l, out_r);
        }
        if self.clamp_rate > 0.0 {
            let g = (-self.clamp_rate * n as f64 / self.sample_rate).exp() as f32;
            let c = self.t.count;
            for k in 0..c {
                self.x1[k] *= g;
                self.x0[k] *= g;
            }
        }
        if self.grip > 0.0 {
            let s = -(self.grip * n as f64 / self.sample_rate) as f32;
            let c = self.t.count;
            let gr = &self.t.grip;
            for k in 0..c {
                let g = (s * gr[k]).exp();
                self.x1[k] *= g;
                self.x0[k] *= g;
            }
        }
        let mut pk = 0.0f32;
        for i in 0..n {
            pk = pk.max(out_l[i].abs().max(out_r[i].abs()));
        }
        self.last_peak = pk;
    }

    /// A hand gripping the edge (a choke): its damping, N·s/m (0: let go). Takes effect from the
    /// next block; each mode decays by how much it moves under the hand.
    pub fn set_grip(&mut self, damping: f64) {
        self.grip = damping.max(0.0);
    }

    /// Hats, live: the rest gap between the rims (mm at the clutch's centre line; < 0 pressed).
    pub fn set_hat_gap(&mut self, gap_mm: f64) {
        if !self.configured || !self.config.hat {
            return;
        }
        let d = (gap_mm - self.config.hat_gap_mm) * 1e-3;
        for j in 0..CONTACTS {
            self.gap[j] = self.t.gap_target[j] + d;
        }
    }

    /// Hats, live: the foot clamping the rims, as a loss on every mode (T60 s, 0 = none).
    pub fn set_hat_clamp(&mut self, t60: f64, clamped: bool) {
        self.clamp_rate = if t60 > 0.0 { 6.907755278982137 / t60 } else { 0.0 };
        if self.clamped && !clamped {
            self.rest_on_gap();
        }
        self.clamped = clamped;
    }

    /// Hats: the gap between the rims at each contact point now (m; < 0 pressed into each other).
    pub fn rim_gaps(&self, gaps: &mut [f64; CONTACTS]) {
        if !self.configured || !self.config.hat {
            gaps.fill(1.0);
            return;
        }
        let t = &*self.t;
        for j in 0..CONTACTS {
            let mut w = 0.0;
            for k in 0..t.n_contact {
                w += t.rim[j][k] as f64 * self.x1[k] as f64;
            }
            gaps[j] = self.gap[j] - w;
        }
    }

    /// Hats: the mean gap the air between the pair sees (m).
    pub fn cavity_gap(&self) -> f64 {
        if !self.configured || !self.config.hat {
            return 1.0;
        }
        let t = &*self.t;
        let (mut g, mut lift) = (0.0, 0.0);
        for j in 0..CONTACTS {
            g += self.gap[j];
            if let Some(li) = t.lift_idx {
                lift += t.rim[j][li] as f64;
            }
        }
        g /= CONTACTS as f64;
        lift /= CONTACTS as f64;
        match t.lift_idx {
            Some(li) => g - lift * self.x1[li] as f64,
            None => g,
        }
    }

    /// Put a cymbal at rest onto a pressed gap (once, at the start of a voice).
    pub fn rest_on_gap(&mut self) {
        if !self.configured || !self.config.hat {
            return;
        }
        let Some(k) = self.t.lift_idx else { return };
        let (mut g, mut r) = (0.0, 0.0);
        for j in 0..CONTACTS {
            g += self.gap[j];
            r += self.t.rim[j][k] as f64;
        }
        g /= CONTACTS as f64;
        r /= CONTACTS as f64;
        if g >= 0.0 || r.abs() < 1e-9 {
            return;
        }
        let x = (g / r) as f32;
        self.x1[k] = x;
        self.x0[k] = x;
    }

    /// Hats: bring the top cymbal down onto its rest position silently. Call after reset().
    pub fn settle(&mut self) {
        if !self.config.hat || self.config.hat_press_n > 0.0 {
            return;
        }
        let ramp = (0.2 * self.sample_rate) as usize;
        let hold = (0.4 * self.sample_rate) as usize;
        let (mut l, mut r) = ([0.0f32; 64], [0.0f32; 64]);
        let mut s = 0;
        while s < ramp + hold {
            let u = (s as f64 / ramp as f64).min(1.0);
            for j in 0..CONTACTS {
                let gt = self.t.gap_target[j];
                self.gap[j] = gt + (1.0 - u) * (2e-3 - gt).max(0.0);
            }
            self.run::<true>(&mut l, &mut r);
            s += 64;
        }
        for j in 0..CONTACTS {
            self.gap[j] = self.t.gap_target[j];
        }
        self.max_rim = 0.0;
        self.contact_on = 0;
        self.contact_samples = 0;
        self.impacts = 0;
        self.was_in_contact = false;
        self.sum_n = 0.0;
        self.sum_t = 0.0;
    }

    /// Contact forces this sample, implicit: Newton per point, Gauss-Seidel across them.
    fn solve_contacts(&mut self, w_free: &[f32; CONTACTS], out: &mut [f32; CONTACTS]) {
        let t = &*self.t;
        let near = (0..CONTACTS).any(|j| w_free[j] as f64 - self.gap[j] > 0.0);
        if !near {
            out.fill(0.0);
            self.prev_pen.fill(0.0);
            return;
        }
        let kk = t.hertz_k;
        let lam = t.hunt_crossley * self.sample_rate;
        let mut f = [0.0f64; CONTACTS];
        for _ in 0..4 {
            for j in 0..CONTACTS {
                let mut others = 0.0;
                for i in 0..CONTACTS {
                    if i != j {
                        others += t.g[j][i] * f[i];
                    }
                }
                let pen0 = w_free[j] as f64 - others - self.gap[j];
                if pen0 <= 0.0 {
                    f[j] = 0.0;
                    continue;
                }
                let mut fj = f[j];
                for _ in 0..12 {
                    let p = pen0 - t.g[j][j] * fj;
                    if p <= 0.0 {
                        fj *= 0.5;
                        continue;
                    }
                    let sp = p.sqrt();
                    let hc = (1.0 + lam * (p - self.prev_pen[j])).max(0.0);
                    let g = fj - kk * p * sp * hc;
                    let dpd = -t.g[j][j];
                    let dg = 1.0 - kk * (1.5 * sp * hc + p * sp * lam) * dpd;
                    let nf = (fj - g / dg).max(0.0);
                    if (nf - fj).abs() < 1e-9 * (1.0 + nf) {
                        fj = nf;
                        break;
                    }
                    fj = nf;
                }
                f[j] = fj;
            }
        }
        for j in 0..CONTACTS {
            let mut others = 0.0;
            for i in 0..CONTACTS {
                others += t.g[j][i] * f[i];
            }
            self.prev_pen[j] = (w_free[j] as f64 - others - self.gap[j]).max(0.0);
            out[j] = f[j] as f32;
        }
    }

    fn strike_force_at(&self, pos: i64) -> f32 {
        if pos < 0 {
            return 0.0;
        }
        let l = self.strike_len;
        let w = if l <= 1 { 1.0 } else { 0.5 * (1.0 - (2.0 * PI * (pos as f64 + 0.5) / l as f64).cos()) };
        (self.strike_force * w) as f32
    }

    fn run<const HAT: bool>(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        let _ftz = FlushDenormals::new();
        let tables = self.t.clone();
        let t = &*tables;
        let (nn, nc) = (t.padded, t.n_contact);
        let (a1, a2, cc, sk, ak, bk, o_l, o_r) = (&t.a1[..], &t.a2[..], &t.c[..], &t.strike[..], &t.ak[..], &t.bk[..], &t.out_l[..], &t.out_r[..]);
        let nl = t.two_c > 0.0;
        for s in 0..out_l.len() {
            let fs = self.strike_force_at(self.strike_pos);
            if self.strike_pos >= 0 {
                self.strike_pos += 1;
                if self.strike_pos >= self.strike_len {
                    self.strike_pos = -1;
                }
            }
            let (s_l, s_p) = (self.next_l, self.next_p);
            self.last_strain = (s_l + s_p) as f64;
            let k_a = if nl { (-t.two_c) as f32 * s_p } else { 0.0 };
            let k_braw = if nl { (-t.two_c) as f32 * 2.0 * (s_l + s_p) } else { 0.0 };
            let k_b = t.kb_max.min(t.kb_min.max(k_braw));
            let (mut acc_ol, mut acc_or, mut acc_l, mut acc_p) = ([0.0f32; 8], [0.0f32; 8], [0.0f32; 8], [0.0f32; 8]);
            let mut acc_w = [[0.0f32; 8]; CONTACTS];
            let th_in = if self.sav_on { 0.2f32 } else { 0.5 };
            let strong = nl && (k_braw < th_in * t.kb_min || k_braw > th_in * t.kb_max);
            if !strong {
                self.sav_on = false;
            }
            let (x1, x0) = (&mut self.x1[..], &mut self.x0[..]);
            if !HAT && strong {
                let c_c = (0.5 * t.two_c) as f32;
                let k_l = t.two_c as f32 * s_l;
                if !self.sav_on {
                    self.sav_e = s_l as f64 + s_p as f64;
                    self.sav_on = true;
                }
                let (mut acc_d, mut acc_g) = ([0.0f32; 8], [0.0f32; 8]);
                let m = nn / 8;
                let (la1, la2, lcc, lsk, lak, lbk) = (&lanes(a1)[..m], &lanes(a2)[..m], &lanes(cc)[..m], &lanes(sk)[..m], &lanes(ak)[..m], &lanes(bk)[..m]);
                let (lo_l, lo_r) = (&lanes(o_l)[..m], &lanes(o_r)[..m]);
                let (lx1, lx0) = (&mut lanes_mut(x1)[..m], &mut lanes_mut(x0)[..m]);
                for i in 0..m {
                    let (a1, a2, cc, sk, ak, bk) = (&la1[i], &la2[i], &lcc[i], &lsk[i], &lak[i], &lbk[i]);
                    let (x1, x0) = (&lx1[i], &mut lx0[i]);
                    for l in 0..8 {
                        let x = x1[l];
                        let g = ak[l] + 2.0 * bk[l] * x;
                        let xf = a1[l] * x + a2[l] * x0[l] + cc[l] * (fs * sk[l] + k_l * ak[l]);
                        acc_d[l] += cc[l] * g * g;
                        acc_g[l] += g * (xf - x0[l]);
                        x0[l] = xf;
                    }
                }
                let (mut d, mut gsum) = (0.0f32, 0.0f32);
                for l in 0..8 {
                    d += acc_d[l];
                    gsum += acc_g[l];
                }
                let em = self.sav_e;
                let z = (-(c_c as f64) * (2.0 * em + 0.5 * gsum as f64) / (1.0 + 0.5 * c_c as f64 * d as f64)) as f32;
                self.sav_e = em + 0.5 * (gsum as f64 + z as f64 * d as f64);
                for i in 0..m {
                    let (cc, ak, bk, o_l, o_r) = (&lcc[i], &lak[i], &lbk[i], &lo_l[i], &lo_r[i]);
                    let (x1, x0) = (&mut lx1[i], &mut lx0[i]);
                    for l in 0..8 {
                        let x = x1[l];
                        let g = ak[l] + 2.0 * bk[l] * x;
                        let xn = x0[l] + z * cc[l] * g;
                        x0[l] = x;
                        x1[l] = xn;
                        let v = xn - x;
                        acc_ol[l] += v * o_l[l];
                        acc_or[l] += v * o_r[l];
                        acc_l[l] += ak[l] * xn;
                        acc_p[l] += bk[l] * xn * xn;
                    }
                }
                self.strong_samples += 1;
            } else if HAT {
                // the contact modes, with the rim heights at every contact point in the same pass
                let m = nc / 8;
                let (la1, la2, lcc, lsk, lak, lbk) = (&lanes(a1)[..m], &lanes(a2)[..m], &lanes(cc)[..m], &lanes(sk)[..m], &lanes(ak)[..m], &lanes(bk)[..m]);
                let (lo_l, lo_r) = (&lanes(o_l)[..m], &lanes(o_r)[..m]);
                let rim: [&[[f32; 8]]; CONTACTS] = std::array::from_fn(|j| &lanes(&t.rim[j])[..m]);
                {
                    let (lx1, lx0) = (&mut lanes_mut(x1)[..m], &mut lanes_mut(x0)[..m]);
                    for i in 0..m {
                        let (a1, a2, cc, sk, ak, bk, o_l, o_r) = (&la1[i], &la2[i], &lcc[i], &lsk[i], &lak[i], &lbk[i], &lo_l[i], &lo_r[i]);
                        let (x1, x0) = (&mut lx1[i], &mut lx0[i]);
                        let rw: [&[f32; 8]; CONTACTS] = std::array::from_fn(|j| &rim[j][i]);
                        for l in 0..8 {
                            let x = x1[l];
                            let f = fs * sk[l] + k_a * ak[l] + k_b * bk[l] * x;
                            let xn = a1[l] * x + a2[l] * x0[l] + cc[l] * f;
                            x0[l] = x;
                            x1[l] = xn;
                            let v = xn - x;
                            acc_ol[l] += v * o_l[l];
                            acc_or[l] += v * o_r[l];
                            acc_l[l] += ak[l] * xn;
                            acc_p[l] += bk[l] * xn * xn;
                            for j in 0..CONTACTS {
                                acc_w[j][l] += rw[j][l] * xn;
                            }
                        }
                    }
                }
                if nn > nc {
                    step_modes(nc..nn, fs, k_a, k_b, a1, a2, cc, sk, ak, bk, o_l, o_r, x1, x0, &mut acc_ol, &mut acc_or, &mut acc_l, &mut acc_p);
                }
            } else {
                step_modes(0..nn, fs, k_a, k_b, a1, a2, cc, sk, ak, bk, o_l, o_r, x1, x0, &mut acc_ol, &mut acc_or, &mut acc_l, &mut acc_p);
            }
            self.next_l = 0.0;
            self.next_p = 0.0;
            for l in 0..8 {
                self.next_l += acc_l[l];
                self.next_p += acc_p[l];
            }

            let (mut corr_l, mut corr_r) = (0.0f32, 0.0f32);
            if HAT {
                let mut w = [0.0f32; CONTACTS];
                let mut fc = [0.0f32; CONTACTS];
                for j in 0..CONTACTS {
                    let mut a = 0.0f32;
                    for l in 0..8 {
                        a += acc_w[j][l];
                    }
                    w[j] = a;
                }
                for j in 0..CONTACTS {
                    self.max_rim = self.max_rim.max(w[j].abs() as f64);
                }
                self.solve_contacts(&w, &mut fc);
                self.contact_samples += 1;
                let any = fc.iter().any(|&f| f > 0.0);
                if any && !self.was_in_contact {
                    self.impacts += 1;
                }
                self.was_in_contact = any;
                let (x1, x0) = (&mut self.x1[..], &mut self.x0[..]);
                if any {
                    self.contact_on += 1;
                    let mut ft = [0.0f32; CONTACTS];
                    let dt = 1.0 / self.sample_rate;
                    for j in 0..CONTACTS {
                        if fc[j] <= 0.0 {
                            continue;
                        }
                        let (mut a, mut b) = ([0.0f32; 8], [0.0f32; 8]);
                        let sl = &t.slip[j];
                        for i in (0..nc).step_by(8) {
                            for l in 0..8 {
                                a[l] += sl[i + l] * x1[i + l];
                                b[l] += sl[i + l] * x0[i + l];
                            }
                        }
                        let (mut qf, mut qn) = (0.0f64, 0.0f64);
                        for l in 0..8 {
                            qf += a[l] as f64;
                            qn += b[l] as f64;
                        }
                        let cap = FRICTION * fc[j] as f64;
                        let c = cap / SLIP_EPS;
                        let v = (qf - qn) / dt;
                        let f = -c * v / (1.0 + c * t.gt[j] / dt);
                        ft[j] = f.clamp(-cap, cap) as f32;
                        self.sum_n += fc[j] as f64;
                        self.sum_t += ft[j].abs() as f64;
                    }
                    let f = &mut self.pu[..nc];
                    f.fill(0.0);
                    for j in 0..CONTACTS {
                        if fc[j] <= 0.0 {
                            continue;
                        }
                        let g = -fc[j];
                        for (fk, r) in f.iter_mut().zip(&t.rim[j][..nc]) {
                            *fk += g * r;
                        }
                        if ft[j] != 0.0 {
                            let g = ft[j];
                            for (fk, r) in f.iter_mut().zip(&t.slip[j][..nc]) {
                                *fk += g * r;
                            }
                        }
                    }
                    let (mut b0, mut b1, mut b2, mut b3) = ([0.0f32; 8], [0.0f32; 8], [0.0f32; 8], [0.0f32; 8]);
                    for i in (0..nc).step_by(8) {
                        for l in 0..8 {
                            let k = i + l;
                            let d = cc[k] * f[k];
                            let x = x1[k];
                            x1[k] = x + d;
                            b0[l] += d * o_l[k];
                            b1[l] += d * o_r[k];
                            b2[l] += ak[k] * d;
                            b3[l] += bk[k] * d * (2.0 * x + d);
                        }
                    }
                    let mut acc4 = [0.0f32; 4];
                    for l in 0..8 {
                        acc4[0] += b0[l];
                        acc4[1] += b1[l];
                        acc4[2] += b2[l];
                        acc4[3] += b3[l];
                    }
                    corr_l += acc4[0];
                    corr_r += acc4[1];
                    self.next_l += acc4[2];
                    self.next_p += acc4[3];
                }
                {
                    let dt = 1.0 / self.sample_rate;
                    let (mut c_l, mut c_r, mut n_l, mut n_p) = (0.0f32, 0.0f32, 0.0f32, 0.0f32);
                    for ci in 0..3 {
                        let sp = &t.clutch[ci];
                        if sp.idx.is_empty() {
                            continue;
                        }
                        let mut q = 0.0f32;
                        for (i, &k) in sp.idx.iter().enumerate() {
                            q += sp.g[i] * x1[k];
                        }
                        let prev = self.clutch_prev[ci];
                        let f = (-sp.c * ((q as f64 - prev) / dt) / (1.0 + sp.c * sp.big_g / dt)) as f32;
                        let mut q_new = 0.0f32;
                        for (i, &k) in sp.idx.iter().enumerate() {
                            let before = x1[k];
                            let d = cc[k] * f * sp.g[i];
                            let after = before + d;
                            x1[k] = after;
                            c_l += d * o_l[k];
                            c_r += d * o_r[k];
                            n_l += ak[k] * d;
                            n_p += bk[k] * (after * after - before * before);
                            q_new += sp.g[i] * after;
                        }
                        self.clutch_prev[ci] = q_new as f64;
                    }
                    corr_l += c_l;
                    corr_r += c_r;
                    self.next_l += n_l;
                    self.next_p += n_p;
                }
            }
            let (mut l_sum, mut r_sum) = (0.0f32, 0.0f32);
            for l in 0..8 {
                l_sum += acc_ol[l];
                r_sum += acc_or[l];
            }
            out_l[s] = l_sum + corr_l;
            out_r[s] = r_sum + corr_r;
        }
    }
}
