//! One kit voice: the drum it is sounding and every model it plays through (port of DrumKitState
//! and the per-drum render functions of DrumKitModule.cpp; see there for the physics).

use super::params::{Param, Params};
use super::shared::Shared;
use crate::hat_air::{self, HatAir};
use crate::membrane::{self, CoupledMode, COUNT as MEMBRANE_COUNT, INDEX as MEMBRANE};
use crate::modal_bank::{ModalBank, ModalMode, MAX_MODES as BANK_MAX};
use crate::radiation;
use crate::shell_cymbal::{self, ShellCymbal};
use crate::snare_wires::SnareWires;
use crate::stick_contact::{self, Mode as StickMode, Tip};
use std::f64::consts::PI;

// ---- Note -> drum mapping ----

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Drum {
    None,
    Kick,
    Kick2,
    Snare,
    Snare2,
    SnareCross,
    SnareRimClick,
    TomLow,
    TomMid,
    TomHigh,
    Crash1,
    Crash2,
    China,
    HatOpen,
    HatHalf,
    HatClosed,
    Ride,
    RideBell,
    CongaLow,
    CongaHigh,
    CongaMute,
    BongoLow,
    BongoHigh,
    TimbaleLow,
    TimbaleHigh,
    Cowbell,
    Claves,
    WoodBlockHigh,
    TriangleMute,
    TriangleOpen,
    AgogoHigh,
    AgogoLow,
    WoodBlockLow,
}

pub const KEY_MAP_GM: i32 = 1;
pub const HAT_CHOKE_GROUP: u32 = 1;
pub const TRIANGLE_CHOKE_GROUP: u32 = 2;
pub const NO_CHOKE_GROUP: u32 = 0;

fn drum_for_note_percussion(pc: i32) -> Drum {
    match pc {
        0 => Drum::CongaLow,
        1 => Drum::Cowbell,
        2 => Drum::CongaHigh,
        3 => Drum::Claves,
        4 => Drum::CongaMute,
        5 => Drum::BongoLow,
        6 => Drum::WoodBlockHigh,
        7 => Drum::BongoHigh,
        8 => Drum::TriangleMute,
        9 => Drum::TimbaleLow,
        10 => Drum::TriangleOpen,
        11 => Drum::TimbaleHigh,
        _ => Drum::None,
    }
}

fn drum_for_note_struckkit(note: u8) -> Drum {
    let k = (note as i32 + 12) % 24;
    if k >= 12 {
        return drum_for_note_percussion(k - 12);
    }
    match k {
        0 => Drum::Kick,
        1 => Drum::Crash1,
        2 => Drum::Kick2,
        3 => Drum::Crash2,
        4 => Drum::Snare,
        5 => Drum::Snare2,
        6 => Drum::HatOpen,
        7 => Drum::TomLow,
        8 => Drum::HatHalf,
        9 => Drum::TomMid,
        10 => Drum::HatClosed,
        11 => Drum::TomHigh,
        _ => Drum::None,
    }
}

/// General MIDI percussion map (GM1 keys); what StruckKit has no model for stays silent.
pub fn drum_for_note_gm(note: u8) -> Drum {
    match note {
        35 => Drum::Kick2,
        36 => Drum::Kick,
        37 => Drum::Snare2,
        38 | 40 => Drum::Snare,
        41 | 43 => Drum::TomLow,
        42 | 44 => Drum::HatClosed,
        45 | 47 => Drum::TomMid,
        46 => Drum::HatOpen,
        48 | 50 => Drum::TomHigh,
        49 => Drum::Crash1,
        52 => Drum::China,
        51 | 59 => Drum::Ride,
        53 => Drum::RideBell,
        55 | 57 => Drum::Crash2,
        56 => Drum::Cowbell,
        60 => Drum::BongoHigh,
        61 => Drum::BongoLow,
        62 => Drum::CongaMute,
        63 => Drum::CongaHigh,
        64 => Drum::CongaLow,
        65 => Drum::TimbaleHigh,
        66 => Drum::TimbaleLow,
        67 => Drum::AgogoHigh,
        68 => Drum::AgogoLow,
        75 => Drum::Claves,
        76 => Drum::WoodBlockHigh,
        77 => Drum::WoodBlockLow,
        80 => Drum::TriangleMute,
        81 => Drum::TriangleOpen,
        _ => Drum::None,
    }
}

pub fn drum_for_note(note: u8, key_map: i32) -> Drum {
    if key_map == KEY_MAP_GM { drum_for_note_gm(note) } else { drum_for_note_struckkit(note) }
}

fn choke_group_for_drum(d: Drum) -> u32 {
    match d {
        Drum::HatOpen | Drum::HatHalf | Drum::HatClosed => HAT_CHOKE_GROUP,
        Drum::TriangleMute | Drum::TriangleOpen => TRIANGLE_CHOKE_GROUP,
        _ => NO_CHOKE_GROUP,
    }
}

pub fn is_kick(d: Drum) -> bool {
    matches!(d, Drum::Kick | Drum::Kick2)
}
pub fn is_snare(d: Drum) -> bool {
    matches!(d, Drum::Snare | Drum::Snare2 | Drum::SnareCross | Drum::SnareRimClick)
}
pub fn is_tom(d: Drum) -> bool {
    matches!(d, Drum::TomLow | Drum::TomMid | Drum::TomHigh)
}
pub fn is_hi_hat(d: Drum) -> bool {
    matches!(d, Drum::HatOpen | Drum::HatHalf | Drum::HatClosed)
}
fn is_ride(d: Drum) -> bool {
    matches!(d, Drum::Ride | Drum::RideBell)
}
pub fn is_cymbal(d: Drum) -> bool {
    matches!(d, Drum::Crash1 | Drum::Crash2 | Drum::China) || is_ride(d) || is_hi_hat(d)
}
fn is_hand_drum(d: Drum) -> bool {
    matches!(d, Drum::CongaLow | Drum::CongaHigh | Drum::CongaMute | Drum::BongoLow | Drum::BongoHigh | Drum::TimbaleLow | Drum::TimbaleHigh)
}
fn is_perc(d: Drum) -> bool {
    matches!(
        d,
        Drum::Cowbell | Drum::AgogoHigh | Drum::AgogoLow | Drum::Claves | Drum::WoodBlockHigh | Drum::WoodBlockLow | Drum::TriangleMute | Drum::TriangleOpen
    )
}

// ---- shared constants ----

pub(crate) const OUT_SCALE: f64 = 0.8;
const HIT_VEL_JITTER: f32 = 0.02;
const HIT_POS_JITTER: f32 = 0.03;

pub(crate) fn lcg_bipolar(s: &mut u32) -> f32 {
    *s = s.wrapping_mul(1664525).wrapping_add(1013904223);
    ((*s >> 8) as i32 - 8388608) as f32 / 8388608.0
}

#[derive(Clone, Copy, Default)]
pub(crate) struct BiquadBP {
    b0: f64,
    b2: f64,
    a1: f64,
    a2: f64,
}

fn make_bandpass(fc: f64, q: f64, sr: f64) -> BiquadBP {
    let w0 = 2.0 * PI * fc / sr;
    let (cw, sw) = (w0.cos(), w0.sin());
    let alpha = sw / (2.0 * q);
    let a0 = 1.0 + alpha;
    BiquadBP { b0: alpha / a0, b2: -alpha / a0, a1: (-2.0 * cw) / a0, a2: (1.0 - alpha) / a0 }
}

fn biquad_tick(bp: &BiquadBP, x: f64, z1: &mut f64, z2: &mut f64) -> f64 {
    let y = bp.b0 * x + *z1;
    *z1 = -bp.a1 * y + *z2;
    *z2 = bp.b2 * x - bp.a2 * y;
    y
}

pub(crate) fn map_lin(v: f32, lo: f64, hi: f64) -> f64 {
    lo + v as f64 * (hi - lo)
}
pub(crate) fn map_exp(v: f32, lo: f64, hi: f64) -> f64 {
    lo * (hi / lo).powf(v as f64)
}

pub(crate) const LN1000: f64 = 6.907755278982137;
const MODAL_SUB_BLOCK: usize = 32;
const MODAL_SPREAD: f32 = 0.3;
const MODAL_PAN_COMP: f32 = 1.41421356;
const MODAL_SILENCE: f32 = 2.0e-5;

pub(crate) const RHO_AIR: f64 = 1.2;
const C_AIR: f64 = 343.0;
pub(crate) const LISTEN_R: f64 = 1.0;
pub(crate) const PA_FULL_SCALE: f64 = 150.0;
pub(crate) const PA_TO_OUT: f64 = 1.0 / PA_FULL_SCALE;
const STICK_MASS: f64 = 0.04;
const STICK_SPEED: f64 = 9.0;
const HEAD_FILM_SIGMA: f64 = 0.30;
const STICK_HEAD_TIP: Tip = Tip { k: 5.0e8, p: 1.5, lambda: 0.2 };
const STICK_HEAD_TOP_HZ: f64 = 3000.0;
const SHELL_QUIET_PA: f32 = (1.0e-6 * PA_FULL_SCALE) as f32;
const RESIDUAL_TOP_HZ: f64 = 12000.0;
const RESIDUAL_TOP_MODES: usize = 12;
const RESIDUAL_RADIATION: f64 = 0.35;
const RESIDUAL_DAMP_TILT: f64 = 1.6;
pub(crate) const RESIDUAL_BANDS: usize = 8;
pub(crate) const BEATER_MAX: usize = 4096;
const BEATER_MODES_MAX: usize = 200;

struct HeadGeom {
    radius: f64,
    depth: f64,
    sigma: f64,
}

// ---- rings (shell, hoop, stick) ----

const RING_MODES: usize = 12;

#[derive(Clone, Default)]
pub(crate) struct Ring {
    n: usize,
    a1: [f32; RING_MODES],
    a2: [f32; RING_MODES],
    b: [f32; RING_MODES],
    w: [f32; RING_MODES],
    x1: [f32; RING_MODES],
    x0: [f32; RING_MODES],
}

impl Ring {
    fn reset(&mut self) {
        self.x1 = [0.0; RING_MODES];
        self.x0 = [0.0; RING_MODES];
    }
    fn tick(&mut self, f: f32) -> f32 {
        let mut y = 0.0f32;
        for k in 0..self.n {
            let xn = self.a1[k] * self.x1[k] + self.a2[k] * self.x0[k] + self.b[k] * f;
            self.x0[k] = self.x1[k];
            self.x1[k] = xn;
            y += self.w[k] * xn;
        }
        y
    }
}

const SHELL_WOOD_C: f64 = 4000.0;
const SHELL_WOOD_H: f64 = 0.0070;
const SHELL_WOOD_Q: f64 = 25.0;
const SHELL_METAL_C: f64 = 3400.0;
const SHELL_METAL_H: f64 = 0.0012;
const SHELL_METAL_Q: f64 = 300.0;
const SHELL_LEVEL: f64 = 0.5;
const SHELL_RIM_DRIVE: f64 = 6.0;
const HOOP_C: f64 = 5100.0;
const HOOP_H: f64 = 0.0023;
const HOOP_RADIUS_INCH: f64 = 7.1;
const HOOP_Q: f64 = 120.0;

fn setup_shell_ring(r: &mut Ring, sr: f64, radius_inch: f64, metal: f64) {
    let a = radius_inch * 0.0254;
    let c = SHELL_WOOD_C + (SHELL_METAL_C - SHELL_WOOD_C) * metal;
    let h = SHELL_WOOD_H * (SHELL_METAL_H / SHELL_WOOD_H).powf(metal);
    let q = SHELL_WOOD_Q * (SHELL_METAL_Q / SHELL_WOOD_Q).powf(metal);
    let base = c * h / (2.0 * PI * a * a * 12f64.sqrt());
    let mut k = 0;
    let mut n = 2i32;
    while k < RING_MODES {
        let nf = n as f64;
        let f = base * nf * (nf * nf - 1.0) / (nf * nf + 1.0).sqrt();
        if f > 9000f64.min(0.45 * sr) {
            break;
        }
        n += 1;
        if f < 40.0 {
            continue;
        }
        let w = 2.0 * PI * f / sr;
        let rr = (-w / (2.0 * q)).exp();
        r.a1[k] = (2.0 * rr * w.cos()) as f32;
        r.a2[k] = (-rr * rr) as f32;
        r.b[k] = (2.0 * (1.0 - rr) * w.sin()) as f32;
        r.w[k] = (f / (f + 600.0)) as f32;
        k += 1;
    }
    r.n = k;
}

fn setup_hoop_ring(r: &mut Ring, sr: f64) {
    let a = HOOP_RADIUS_INCH * 0.0254;
    let base = HOOP_C * HOOP_H / (2.0 * PI * a * a * 12f64.sqrt());
    let mut k = 0;
    let mut n = 2i32;
    while k < RING_MODES {
        let nf = n as f64;
        let f = base * nf * (nf * nf - 1.0) / (nf * nf + 1.0).sqrt();
        if f > 12000f64.min(0.45 * sr) {
            break;
        }
        n += 1;
        if f < 40.0 {
            continue;
        }
        let w = 2.0 * PI * f / sr;
        let rr = (-w / (2.0 * HOOP_Q)).exp();
        r.a1[k] = (2.0 * rr * w.cos()) as f32;
        r.a2[k] = (-rr * rr) as f32;
        r.b[k] = w.sin() as f32;
        r.w[k] = (((f / (f + 1500.0)) as f32) as f64 / (nf - 1.0).sqrt()) as f32;
        k += 1;
    }
    r.n = k;
}

fn setup_stick_modes(r: &mut Ring, sr: f64, grip: f64) {
    const RATIO: [f64; 4] = [1.0, 2.756, 5.404, 8.933];
    const T60: [f64; 4] = [0.035, 0.050, 0.040, 0.030];
    let (l, d, e, rho) = (0.406f64, 0.0145f64, 15.0e9f64, 800.0f64);
    let f1 = 22.37 / (2.0 * PI * l * l) * (e / rho).sqrt() * d / 4.0;
    let mut k = 0;
    for i in 0..4 {
        let f = f1 * RATIO[i];
        if f > 0.45 * sr {
            break;
        }
        let w = 2.0 * PI * f / sr;
        let rr = (-LN1000 / (T60[i] / grip * sr)).exp();
        r.a1[k] = (2.0 * rr * w.cos()) as f32;
        r.a2[k] = (-rr * rr) as f32;
        r.b[k] = w.sin() as f32;
        r.w[k] = (f / (f + 500.0)) as f32;
        k += 1;
    }
    r.n = k;
}

// ---- the voice ----

pub struct DrumVoice {
    pub(crate) sample_rate: f64,
    pub(crate) drum: Drum,
    pending_trigger: bool,
    pending_vel: f32,
    pending_note: u8,
    pub(crate) choke_group: u32,
    owned_choke_gen: u64,
    pub(crate) choked: bool,
    foot_chick: bool,
    pedal: f64,
    pedal_mid: f64,
    pub(crate) playing: bool,
    age_pos: u64,
    vel_amp: f32,
    rng: u32,
    choke_gain: f32,
    /// a hand on a cymbal's edge: its damping now and where it is closing to (N·s/m)
    grip: f64,
    grip_target: f64,
    phys_gain: f32,
    phys_key: [f64; 8],
    pair_xb: [f64; 2],
    wire_meters: f64,
    pos_jitter: f32,
    kick_beater: f32,
    shell_ring: Ring,
    hoop_ring: Ring,
    stick_modes: Ring,
    nz1: f64,
    nz2: f64,
    resid_z: [[f64; 2]; RESIDUAL_BANDS],
    bank: ModalBank,
    body_modes: [ModalMode; BANK_MAX],
    body_count: usize,
    bank_drum: Drum,
    strike_pos: i32,
    strike_len: i32,
    strike_scale: f32,
    beater_f: Vec<f32>,
    beater_fc: Vec<f32>,
    beater_mode_e: [f64; BEATER_MODES_MAX],
    beater_modes: usize,
    beater_sim_of: [i32; 64],
    beater_j: f64,
    beater_len: usize,
    beater_area: f64,
    beater_air: Vec<f32>,
    beater_patch: Vec<f32>,
    beater_hf_lo: f64,
    beater_h: [f64; 16],
    wire_bank: ModalBank,
    wire_modes: [ModalMode; 2],
    wires: SnareWires,
    cached_rho: f64,
    strike_weights: [f64; MEMBRANE_COUNT],
    shell: ShellCymbal,
    hat_air: HatAir,
    stick_scratch: Vec<f32>,
}

impl DrumVoice {
    pub fn new(sample_rate: f64) -> Self {
        let mut v = DrumVoice {
            sample_rate,
            drum: Drum::None,
            pending_trigger: false,
            pending_vel: 1.0,
            pending_note: 60,
            choke_group: NO_CHOKE_GROUP,
            owned_choke_gen: 0,
            choked: false,
            foot_chick: false,
            pedal: 0.0,
            pedal_mid: 0.0,
            playing: false,
            age_pos: 0,
            vel_amp: 1.0,
            rng: 0x1234567,
            choke_gain: 1.0,
            grip: 0.0,
            grip_target: 0.0,
            phys_gain: 1.0,
            phys_key: [0.0; 8],
            pair_xb: [0.0; 2],
            wire_meters: 0.0,
            pos_jitter: 0.0,
            kick_beater: 0.0,
            shell_ring: Ring::default(),
            hoop_ring: Ring::default(),
            stick_modes: Ring::default(),
            nz1: 0.0,
            nz2: 0.0,
            resid_z: [[0.0; 2]; RESIDUAL_BANDS],
            bank: ModalBank::default(),
            body_modes: [ModalMode::default(); BANK_MAX],
            body_count: 0,
            bank_drum: Drum::None,
            strike_pos: -1,
            strike_len: 1,
            strike_scale: 0.0,
            beater_f: vec![0.0; BEATER_MAX],
            beater_fc: vec![0.0; BEATER_MAX],
            beater_mode_e: [0.0; BEATER_MODES_MAX],
            beater_modes: 0,
            beater_sim_of: [0; 64],
            beater_j: 0.0,
            beater_len: 0,
            beater_area: 0.0,
            beater_air: vec![0.0; BEATER_MAX],
            beater_patch: vec![0.0; BEATER_MAX],
            beater_hf_lo: -1.0,
            beater_h: [0.0; 16],
            wire_bank: ModalBank::default(),
            wire_modes: [ModalMode::default(); 2],
            wires: SnareWires::default(),
            cached_rho: -1.0,
            strike_weights: [0.0; MEMBRANE_COUNT],
            shell: ShellCymbal::default(),
            hat_air: HatAir::default(),
            stick_scratch: vec![0.0; BEATER_MAX],
        };
        v.bank.set_sample_rate(sample_rate);
        v.bank.set_position_weighting(false);
        v.bank.set_spread(MODAL_SPREAD);
        v.wire_bank.set_sample_rate(sample_rate);
        v.wire_bank.set_position_weighting(false);
        v.wire_bank.set_spread(0.0);
        v.wires.set_sample_rate(sample_rate);
        v.shell.set_sample_rate(sample_rate);
        v
    }

    fn reset_dsp(&mut self) {
        self.nz1 = 0.0;
        self.nz2 = 0.0;
        self.resid_z = [[0.0; 2]; RESIDUAL_BANDS];
        self.choke_gain = 1.0;
        self.grip = 0.0;
        self.grip_target = 0.0;
        self.shell.set_grip(0.0);
    }

    /// ResetDrumKitModule.
    pub fn reset(&mut self) {
        self.drum = Drum::None;
        self.pending_trigger = false;
        self.choke_group = NO_CHOKE_GROUP;
        self.owned_choke_gen = 0;
        self.choked = false;
        self.playing = false;
        self.age_pos = 0;
        self.reset_dsp();
        self.bank.reset();
        self.wire_bank.reset();
        self.wires.reset();
        self.shell.reset();
        self.bank_drum = Drum::None;
        self.strike_pos = -1;
    }

    // ---- strike ----

    fn contact_range(&self) -> (f64, f64, f64) {
        // (hard, soft, force)
        match self.drum {
            Drum::Kick | Drum::Kick2 => (0.0009, 0.0030, 1.0),
            Drum::Snare => (0.0005, 0.0015, 1.0),
            Drum::Snare2 => (0.00025, 0.00025, 2.3),
            Drum::SnareCross => (0.00012, 0.00030, 1.0),
            Drum::SnareRimClick => (0.00008, 0.00020, 0.8),
            Drum::CongaLow | Drum::CongaHigh | Drum::CongaMute => (0.0006, 0.0025, 1.0),
            Drum::BongoLow | Drum::BongoHigh => (0.0004, 0.0015, 1.0),
            Drum::Cowbell | Drum::AgogoHigh | Drum::AgogoLow | Drum::WoodBlockHigh | Drum::WoodBlockLow => (0.00015, 0.0006, 1.0),
            Drum::Claves => (0.00012, 0.0003, 1.0),
            Drum::TriangleMute | Drum::TriangleOpen => (0.00005, 0.00015, 1.0),
            _ => (0.0003, 0.0012, 1.0),
        }
    }

    fn start_strike(&mut self) {
        let (hard, soft, force) = self.contact_range();
        let contact = soft + (hard - soft) * self.vel_amp as f64;
        self.strike_len = 1i32.max((contact * self.sample_rate).round() as i32);
        let area = if self.strike_len <= 1 { 1.0 } else { 0.5 * self.strike_len as f64 };
        self.strike_scale = (self.vel_amp as f64 * force / area) as f32;
        self.strike_pos = 0;
        self.beater_len = 0;
    }

    fn render_strike(&mut self, ex: &mut [f32]) {
        for e in ex.iter_mut() {
            let mut v = 0.0f32;
            if self.strike_pos >= 0 && self.beater_len > 0 {
                v = self.beater_f[self.strike_pos as usize];
                self.strike_pos += 1;
                if self.strike_pos as usize >= self.beater_len {
                    self.strike_pos = -1;
                }
            } else if self.strike_pos >= 0 {
                let l = self.strike_len;
                let w = if l <= 1 {
                    1.0f32
                } else {
                    0.5f32 * (1.0f32 - (2.0f32 * std::f32::consts::PI * (self.strike_pos as f32 + 0.5) / l as f32).cos())
                };
                v = self.strike_scale * w;
                self.strike_pos += 1;
                if self.strike_pos >= l {
                    self.strike_pos = -1;
                }
            }
            *e = v;
        }
    }

    // ---- heads ----

    fn cache_strike_weights(&mut self, rho: f64) {
        if rho == self.cached_rho {
            return;
        }
        for k in 0..MEMBRANE_COUNT {
            self.strike_weights[k] = membrane::strike_weight(&MEMBRANE[k], rho);
        }
        self.cached_rho = rho;
    }

    fn fill_head_modes(&mut self, rho: f64, pair: &[CoupledMode; 2], pair_damp: &[f64; 2], mono: f64, axisym: f64, higher: f64) -> f64 {
        let higher_gain = if higher < 0.0 { mono } else { higher };
        self.cache_strike_weights(rho);
        let j01 = MEMBRANE[0].j;
        let mut energy = 0.0;
        let mut nb = 0;
        for i in 0..2 {
            let amp = self.strike_weights[0] * pair[i].b * pair[i].b * mono;
            self.body_modes[nb] = ModalMode { ratio: pair[i].ratio as f32, amp: amp as f32, damp: (axisym * pair_damp[i]) as f32 };
            nb += 1;
            energy += amp * amp;
        }
        let mut k = 1;
        while k < MEMBRANE_COUNT && nb < BANK_MAX {
            let m = &MEMBRANE[k];
            let amp = self.strike_weights[k] * if m.m == 0 { higher_gain } else { 1.0 };
            self.body_modes[nb] = ModalMode { ratio: (m.j / j01) as f32, amp: amp as f32, damp: (if m.m == 0 { axisym } else { 1.0 }) as f32 };
            nb += 1;
            energy += amp * amp;
            k += 1;
        }
        self.body_count = nb;
        energy
    }

    fn fill_single_head_modes(&mut self, rho: f64, mono: f64, axisym: f64) -> f64 {
        self.cache_strike_weights(rho);
        let mut energy = 0.0;
        let mut nb = 0;
        let mut k = 0;
        while k < MEMBRANE_COUNT && nb < BANK_MAX {
            let m = &MEMBRANE[k];
            let amp = self.strike_weights[k] * if m.m == 0 { mono } else { 1.0 };
            self.body_modes[nb] = ModalMode { ratio: (m.j / MEMBRANE[0].j) as f32, amp: amp as f32, damp: (if m.m == 0 { axisym } else { 1.0 }) as f32 };
            nb += 1;
            energy += amp * amp;
            k += 1;
        }
        self.body_count = nb;
        energy
    }

    fn head_silence(&self) -> f32 {
        if self.phys_gain > 0.0 { MODAL_SILENCE / self.phys_gain } else { MODAL_SILENCE }
    }

    /// The bank's model units -> pressure at 1 m (see headPressureGain in the C++).
    #[allow(clippy::too_many_arguments)]
    fn head_pressure_gain(&mut self, pair: &[CoupledMode; 2], f0: f64, t60: f64, tilt: f64, body_energy: f64, g: &HeadGeom, impulse_per_area: f64, model_level: f64, stick_speed: f64) -> f32 {
        let a = g.radius;
        let rc = RHO_AIR * C_AIR;
        let r = LISTEN_R;
        let ceil2 = rc * rc * a * a / (4.0 * PI * r * r);
        let nyq = 0.45 * self.sample_rate;
        let nb = self.body_count;
        let key = [f0, t60, tilt, body_energy, pair[0].b, pair[1].b, g.radius * g.sigma, impulse_per_area + stick_speed + 1e-3 * self.strike_len as f64 + self.beater_area];
        if key == self.phys_key {
            return self.phys_gain;
        }
        self.phys_key = key;

        let mut stick_len = 0usize;
        if stick_speed > 0.0 {
            let mut sm = [StickMode { w: 0.0, m: 0.0, phi: 0.0 }; BANK_MAX];
            let mut ns = 0;
            for i in 0..nb.min(MEMBRANE_COUNT + 1) {
                let k = if i < 2 { 0 } else { i - 1 };
                let mi = &MEMBRANE[k];
                let f = f0 * self.body_modes[i].ratio as f64;
                let phi = self.strike_weights[k];
                if f >= STICK_HEAD_TOP_HZ || phi == 0.0 {
                    continue;
                }
                let i0 = if mi.m == 0 { 2.0 * PI.sqrt() / mi.j } else { 0.0 };
                let m = g.sigma * a * a + 8.0 / 3.0 * RHO_AIR * a * a * a * i0 * i0 / PI;
                sm[ns] = StickMode { w: 2.0 * PI * f, m, phi: phi * if i < 2 { pair[i].b } else { 1.0 } };
                ns += 1;
            }
            let (_, len) = stick_contact::impulse(STICK_MASS, stick_speed, &STICK_HEAD_TIP, &sm[..ns], self.sample_rate, Some(&mut self.stick_scratch[..]), 0.0, 0.0);
            stick_len = len;
        }
        let stick = &self.stick_scratch[..stick_len];
        let beater = self.beater_len > 0 && self.beater_area > 0.0;
        let (bf, bfc) = (&self.beater_f[..self.beater_len], &self.beater_fc[..self.beater_len]);

        let (mut num, mut den) = (0.0f64, 0.0f64);
        for i in 0..nb {
            let k = if i < 2 { 0 } else { i - 1 };
            if k >= MEMBRANE_COUNT {
                break;
            }
            let mi = &MEMBRANE[k];
            let md = self.body_modes[i];
            let f = f0 * md.ratio as f64;
            if f >= nyq {
                continue;
            }
            let t = 1e-4f64.max(t60 * md.damp as f64 * (md.ratio as f64).powf(-tilt));
            let amp_a = md.amp as f64 / body_energy.sqrt();
            let kw = 2.0 * PI * f / C_AIR;
            let phi = self.strike_weights[k];
            let s_edge = radiation::cap(radiation::edge(2.0 * PI * a * f0 / MEMBRANE[0].j / C_AIR, kw, 2.0 * PI * a, PI * a * a), kw * a);
            let w = 2.0 * PI * f / self.sample_rate;
            let (b2, mut x2);
            if beater {
                b2 = stick_contact::power(bf, w) / (self.beater_area * self.beater_area);
                x2 = stick_contact::power(bfc, w) / (self.beater_area * self.beater_area) * impulse_per_area * impulse_per_area;
                let sim: i32 = if i < 2 {
                    i as i32
                } else if mi.m == 0 {
                    mi.n
                } else {
                    self.beater_sim_of[k]
                };
                if sim >= 0 && (sim as usize) < self.beater_modes && self.beater_j > 0.0 {
                    let i0 = if mi.m == 0 { 2.0 * PI.sqrt() / mi.j } else { 0.0 };
                    let m = g.sigma * a * a + 8.0 / 3.0 * RHO_AIR * a * a * a * i0 * i0 / PI;
                    let sh = phi * if i < 2 { pair[i].b } else { 1.0 };
                    let xe = if sh.abs() > 1e-9 { (2.0 * m * self.beater_mode_e[sim as usize]).sqrt() / sh.abs() } else { 0.0 };
                    let per_area = xe * impulse_per_area / self.beater_j;
                    x2 = per_area * per_area;
                }
            } else {
                let hg = hann_contact_gain(f, self.strike_len as f64 / self.sample_rate);
                b2 = hg * hg;
                x2 = if stick_len > 0 { stick_contact::power(stick, w) } else { 0.0 };
            }
            if i < 2 {
                self.pair_xb[i] = if b2 > 0.0 { (x2 / b2).sqrt() } else { 0.0 };
            }
            let p2;
            if mi.m == 0 {
                let i0 = 2.0 * PI.sqrt() / mi.j;
                let m = g.sigma * a * a + 8.0 / 3.0 * RHO_AIR * a * a * a * i0 * i0 / PI;
                let mono = rc * kw / (4.0 * PI * r);
                let (p0, p1);
                if i < 2 {
                    let q = phi * pair[i].b / m;
                    let (vb, vs) = (pair[i].b * q, pair[i].s * q);
                    let (qb, qs) = (-vb * a * a * i0, vs * a * a * i0);
                    let (qm, qd, kl) = (qb + qs, 0.5 * (qs - qb), kw * g.depth);
                    p0 = mono * mono * (qm * qm + kl * kl * qd * qd / 3.0);
                    p1 = ceil2 * s_edge * (vb * vb + vs * vs);
                } else {
                    let v = phi / m;
                    let q = v * a * a * i0;
                    p0 = mono * mono * q * q;
                    p1 = ceil2 * s_edge * v * v;
                }
                p2 = if p0 > 0.0 && p1 > 0.0 { p0 * p1 / (p0 + p1) } else { 0.0 };
            } else {
                let v = phi / (g.sigma * a * a);
                let x = (0.5 * kw * a).powf(2.0 * (mi.m + 1) as f64);
                p2 = ceil2 * v * v * radiation::combine(x / (1.0 + x), s_edge);
            }
            num += p2 * t * x2;
            den += amp_a * amp_a * t * b2;
        }
        {
            let j01 = MEMBRANE[0].j;
            let r_top = MEMBRANE[MEMBRANE_COUNT - 1].j / j01;
            let (f_lo, f_hi) = (f0 * r_top, RESIDUAL_TOP_HZ.min(nyq));
            let (mut top_amp2, mut top_count) = (0.0f64, 0usize);
            let mut i = nb as i64 - 1;
            while i >= 0 && top_count < RESIDUAL_TOP_MODES {
                let md = self.body_modes[i as usize];
                i -= 1;
                if md.damp != 1.0 {
                    continue;
                }
                top_amp2 += md.amp as f64 * md.amp as f64;
                top_count += 1;
            }
            if f_lo * 1.1 < f_hi && top_count > 0 {
                let mode_a2 = top_amp2 / top_count as f64 / body_energy * RESIDUAL_RADIATION * RESIDUAL_RADIATION;
                let m = g.sigma * a * a;
                let cm = 2.0 * PI * a * f0 / j01;
                const BANDS: usize = 24;
                let step = (f_hi / f_lo).ln() / BANDS as f64;
                for b in 0..BANDS {
                    let f = f_lo * ((b as f64 + 0.5) * step).exp();
                    let df = f * step;
                    let dn = j01 * j01 * (f / f0) * df / (4.0 * f0);
                    let t = t60 * r_top.powf(-tilt) * (f / f_lo).powf(-RESIDUAL_DAMP_TILT);
                    let (kw, w) = (2.0 * PI * f / C_AIR, 2.0 * PI * f / self.sample_rate);
                    let s_e = radiation::cap(radiation::edge(cm / C_AIR, kw, 2.0 * PI * a, PI * a * a), kw * a);
                    let p2 = ceil2 * s_e / (PI * m * m);
                    let (b2, x2);
                    if beater {
                        b2 = stick_contact::power(bf, w) / (self.beater_area * self.beater_area);
                        x2 = stick_contact::power(bfc, w) / (self.beater_area * self.beater_area) * impulse_per_area * impulse_per_area;
                    } else {
                        let hg = hann_contact_gain(f, self.strike_len as f64 / self.sample_rate);
                        b2 = hg * hg;
                        x2 = if stick_len > 0 { stick_contact::power(stick, w) } else { 0.0 };
                    }
                    num += dn * p2 * t * x2;
                    den += dn * mode_a2 * t * b2;
                }
            }
        }
        let drive = if self.beater_len > 0 {
            1.0
        } else {
            self.strike_scale as f64 * if self.strike_len <= 1 { 1.0 } else { 0.5 * self.strike_len as f64 }
        };
        self.phys_gain = if den > 0.0 && drive > 0.0 { ((num / den).sqrt() / drive * PA_TO_OUT / model_level) as f32 } else { 0.0 };
        self.phys_gain
    }
}

fn hann_contact_gain(f: f64, t: f64) -> f64 {
    let x = f * t;
    if x < 1e-6 {
        return 1.0;
    }
    if (x - 1.0).abs() < 1e-6 {
        return 0.5;
    }
    ((PI * x).sin() / (PI * x * (1.0 - x * x))).abs()
}

// ---- residual: the head's modes above the table ----

#[derive(Clone, Copy, Default)]
struct Residual {
    n: usize,
    bp: [BiquadBP; RESIDUAL_BANDS],
    gain: [f64; RESIDUAL_BANDS],
    tau: [f64; RESIDUAL_BANDS],
}

// ---- snare ----

const SNARE_SIDE_RING: f64 = 0.8;
const SNARE_RESONANT_MASS: f64 = 0.6;
const SNARE_AIR_SPRING: f64 = 0.5;
const SNARE_MONOPOLE_GAIN: f64 = 6.0;
const SNARE_DRIVE_REF_MONOPOLE: f64 = 2.2;
const SNARE_AXISYM_DAMP: f64 = 0.7;
const SNARE_DAMP_TILT: f32 = 0.8;
const SNARE_RIMSHOT_RHO: f64 = 0.92;
const SNARE_PITCH_DROP: f64 = 0.04;
const SNARE_PITCH_TAU: f64 = 0.025;
const SNARE_BODY_LEVEL: f64 = 0.44;
const SNARE_DEPTH: f64 = 0.14;
const SNARE_WIRE_LEVEL: f64 = 1.0;
const STICK_TICK_TAU: f64 = 0.0004;
const STICK_TICK_LEVEL: f64 = 0.10;
const RIM_CRACK_TAU: f64 = 0.003;
const RIM_CRACK_LEVEL: f64 = 0.40;

pub(crate) fn snare_reso_ratio(p: &Params) -> f64 {
    map_exp(p.get(Param::SnareReso), 1.1, 2.05)
}
pub(crate) fn snare_wire_damping(tension: f64) -> f64 {
    0.3 + 0.9 * tension
}

struct RimStroke {
    head_drive: f64,
    rho: f64,
    t60_mul: f64,
    shell_drive: f64,
    hoop_level: f64,
    stick_level: f64,
    grip: f64,
    tick_hz: f64,
    tick_q: f64,
    tick_tau: f64,
    tick_level: f64,
}
const CROSS_STICK: RimStroke = RimStroke { head_drive: 0.30, rho: 0.45, t60_mul: 0.30, shell_drive: 8.0, hoop_level: 0.15, stick_level: 0.6, grip: 1.0, tick_hz: 1600.0, tick_q: 1.0, tick_tau: 0.0012, tick_level: 0.07 };
const RIM_CLICK: RimStroke = RimStroke { head_drive: 0.04, rho: 0.97, t60_mul: 1.00, shell_drive: 3.0, hoop_level: 0.25, stick_level: 0.3, grip: 0.6, tick_hz: 4200.0, tick_q: 1.2, tick_tau: 0.0006, tick_level: 0.20 };

#[derive(Clone, Copy)]
pub(crate) struct HeadType {
    pub f_mul: f64,
    pub t60_mul: f64,
    pub tilt_add: f64,
}
pub(crate) fn head_type(p: &Params) -> HeadType {
    let v = p.get(Param::HeadType) as f64;
    let mass = if v < 0.5 { 1.0 + 0.30 * v } else { 1.15 + 1.10 * (v - 0.5) };
    HeadType {
        f_mul: 1.0 / (mass / 1.15).sqrt(),
        t60_mul: if v < 0.5 { 1.25 - 0.5 * v } else { 1.0 - 0.8 * (v - 0.5) },
        tilt_add: if v < 0.5 { -0.25 + 0.5 * v } else { 1.0 * (v - 0.5) },
    }
}
fn bend_for_tuning(f0: f64, f0_ref: f64) -> f64 {
    let r = f0_ref / f0;
    r * r
}

// ---- toms ----

pub(crate) struct TomSize {
    pub radius_inch: f64,
    pub tension_offset: f64,
    pub air_spring: f64,
    pub ring_scale: f64,
}
pub(crate) fn tom_size(d: Drum) -> TomSize {
    match d {
        Drum::TomLow => TomSize { radius_inch: 8.0, tension_offset: 1.00, air_spring: 0.18, ring_scale: 1.4 },
        Drum::TomMid => TomSize { radius_inch: 6.0, tension_offset: 1.08, air_spring: 0.24, ring_scale: 1.0 },
        _ => TomSize { radius_inch: 5.0, tension_offset: 1.18, air_spring: 0.28, ring_scale: 0.8 },
    }
}
pub(crate) const TOM_WAVE_SPEED_LO: f64 = 34.0;
pub(crate) const TOM_WAVE_SPEED_HI: f64 = 72.0;
pub(crate) const TOM_RESONANT_MASS: f64 = 1.0;
const TOM_MONOPOLE_GAIN: f64 = 2.8;
pub(crate) const TOM_RESO_SUSTAIN: f64 = 3.0;
pub(crate) const TOM_AXISYM_DAMP: f64 = 0.6;
pub(crate) const TOM_DAMP_TILT: f32 = 0.6;
const TOM_BEND: f64 = 0.07;
const TOM_BODY_LEVEL: f64 = 0.42;
const TOM_TICK_TAU: f64 = 0.0005;
const TOM_TICK_LEVEL: f64 = 0.06;

impl DrumVoice {
    fn setup_residual(&mut self, f0: f64, table_energy: f64, t60: f64, damp_tilt: f64) -> Residual {
        let mut out = Residual::default();
        let sr = self.sample_rate;
        let j01 = MEMBRANE[0].j;
        let r_top = MEMBRANE[MEMBRANE_COUNT - 1].j / j01;
        let f_lo = f0 * r_top;
        let f_hi = RESIDUAL_TOP_HZ.min(0.45 * sr);
        let nb = self.body_count;
        if f_lo * 1.1 >= f_hi || table_energy <= 0.0 || nb < RESIDUAL_TOP_MODES {
            return out;
        }
        let (mut top_amp2, mut top_count) = (0.0f64, 0usize);
        let mut i = nb as i64 - 1;
        while i >= 0 && top_count < RESIDUAL_TOP_MODES {
            let md = self.body_modes[i as usize];
            i -= 1;
            if md.damp != 1.0 {
                continue;
            }
            top_amp2 += md.amp as f64 * md.amp as f64;
            top_count += 1;
        }
        if top_count == 0 {
            return out;
        }
        let mode_amp2 = top_amp2 / top_count as f64 / table_energy * RESIDUAL_RADIATION * RESIDUAL_RADIATION;
        let contact = self.strike_len as f64 / sr;
        let beater = self.beater_len > 0;
        let drive = if beater {
            self.beater_area
        } else {
            self.strike_scale as f64 * if self.strike_len <= 1 { 1.0 } else { 0.5 * self.strike_len as f64 }
        };
        let n = RESIDUAL_BANDS;
        let bw_oct = (f_hi / f_lo).log2() / n as f64;
        let q = bw_oct.exp2().sqrt() / (bw_oct.exp2() - 1.0);
        if beater && self.beater_hf_lo != f_lo {
            self.beater_hf_lo = f_lo;
            for k in 0..n {
                let fc = f_lo * (bw_oct * (k as f64 + 0.5)).exp2();
                let mut h = 0.0;
                for p in 0..5 {
                    let w = 2.0 * PI * fc * (bw_oct * (p as f64 - 2.0) / 4.0).exp2() / sr;
                    let (mut re, mut im) = (0.0f64, 0.0f64);
                    for i in 0..self.beater_len {
                        re += self.beater_f[i] as f64 * (w * i as f64).cos();
                        im -= self.beater_f[i] as f64 * (w * i as f64).sin();
                    }
                    h += (re * re + im * im).sqrt() / self.beater_area;
                }
                self.beater_h[k] = h / 5.0;
            }
        }
        for k in 0..n {
            let fc = f_lo * (bw_oct * (k as f64 + 0.5)).exp2();
            let bw = fc / q;
            let r = fc / f0;
            let dn = j01 * j01 * r * bw / (4.0 * f0);
            let var = mode_amp2 * dn * 0.5;
            let mut h = 0.0;
            if beater {
                h = 5.0 * self.beater_h[k];
            } else {
                for p in 0..5 {
                    h += hann_contact_gain(fc * (bw_oct * (p as f64 - 2.0) / 4.0).exp2(), contact);
                }
            }
            out.bp[k] = make_bandpass(fc, q, sr);
            out.gain[k] = (var / (PI * bw / (3.0 * sr))).sqrt() * (h / 5.0) * drive;
            out.tau[k] = t60 * r_top.powf(-damp_tilt) * (r / r_top).powf(-RESIDUAL_DAMP_TILT) / LN1000;
        }
        out.n = n;
        out
    }

    fn render_residual(&mut self, r: &Residual, t: f64, contact_sec: f64) -> f64 {
        if r.n == 0 {
            return 0.0;
        }
        let x = lcg_bipolar(&mut self.rng) as f64;
        let rise = if contact_sec > 0.0 { (t / contact_sec).min(1.0) } else { 1.0 };
        let mut y = 0.0;
        for k in 0..r.n {
            let env = (-t / r.tau[k]).exp();
            if env < 1e-5 {
                continue;
            }
            let (z1, z2) = self.resid_z[k].split_at_mut(1);
            y += biquad_tick(&r.bp[k], x, &mut z1[0], &mut z2[0]) * r.gain[k] * env;
        }
        y * rise
    }

    fn render_snare(&mut self, p: &Params, level: f32, out_l: &mut [f32], out_r: &mut [f32]) {
        let sr = self.sample_rate;
        let rimshot = self.drum == Drum::Snare2;
        let rs = match self.drum {
            Drum::SnareCross => Some(&CROSS_STICK),
            Drum::SnareRimClick => Some(&RIM_CLICK),
            _ => None,
        };
        let head = head_type(p);
        let f0_tune = map_exp(p.get(Param::SnareTune), 150.0, 300.0);
        let f0 = f0_tune * head.f_mul;
        let t60 = map_exp(p.get(Param::SnareRing), 0.12, 1.5) * head.t60_mul * rs.map_or(1.0, |r| r.t60_mul);
        let tilt = (SNARE_DAMP_TILT as f64 + head.tilt_add) as f32;
        let reso_ratio = snare_reso_ratio(p);
        let pos = p.get(Param::SnarePosition) as f64;
        let tension = p.get(Param::SnareTension);
        let wires_lv = map_lin(p.get(Param::SnareWires), 0.0, SNARE_WIRE_LEVEL);
        let rho = match rs {
            Some(r) => r.rho,
            None if rimshot => SNARE_RIMSHOT_RHO,
            None => 0.02f64.max(0.9f64.min(0.05 + 0.85 * pos + self.pos_jitter as f64)),
        };
        setup_shell_ring(&mut self.shell_ring, sr, 7.0, p.get(Param::SnareShell) as f64);
        let shell_gain = (SHELL_LEVEL * SNARE_BODY_LEVEL * OUT_SCALE) as f32 * level;
        let rim_drive = if rimshot { SHELL_RIM_DRIVE as f32 } else { rs.map_or(0.0, |r| r.shell_drive as f32) };
        let head_drive = rs.map_or(1.0, |r| r.head_drive as f32);
        let (mut hoop_gain, mut stick_gain) = (0.0f32, 0.0f32);
        if let Some(r) = rs {
            setup_hoop_ring(&mut self.hoop_ring, sr);
            setup_stick_modes(&mut self.stick_modes, sr, r.grip);
            hoop_gain = (r.hoop_level * SNARE_BODY_LEVEL * OUT_SCALE) as f32 * level;
            stick_gain = (r.stick_level * SNARE_BODY_LEVEL * OUT_SCALE) as f32 * level;
        }

        let pair = membrane::couple_heads(reso_ratio, SNARE_RESONANT_MASS, SNARE_AIR_SPRING);
        let wire_damp = snare_wire_damping(tension as f64);
        let mut pair_damp = [0.0; 2];
        for i in 0..2 {
            pair_damp[i] = 1.0 / (1.0 + wire_damp * SNARE_RESONANT_MASS * pair[i].s * pair[i].s);
        }
        let drive_energy = self.fill_head_modes(rho, &pair, &pair_damp, SNARE_DRIVE_REF_MONOPOLE, SNARE_AXISYM_DAMP, -1.0);
        let body_energy = self.fill_head_modes(rho, &pair, &pair_damp, SNARE_MONOPOLE_GAIN, SNARE_AXISYM_DAMP, -1.0);
        let nb = self.body_count;
        {
            let geom = HeadGeom { radius: 7.0 * 0.0254, depth: SNARE_DEPTH, sigma: HEAD_FILM_SIGMA / (head.f_mul * head.f_mul) };
            self.head_pressure_gain(&pair, f0, t60, tilt as f64, body_energy, &geom, 1.0, SNARE_BODY_LEVEL * OUT_SCALE, STICK_SPEED * 0.01f64.max(self.vel_amp as f64));
        }
        for i in 0..2 {
            self.wire_modes[i] = ModalMode {
                ratio: pair[i].ratio as f32,
                amp: (self.strike_weights[0] * pair[i].b * pair[i].s) as f32,
                damp: (SNARE_AXISYM_DAMP * pair_damp[i]) as f32,
            };
        }
        let mut wire_energy = 0.0f64;
        for i in 0..2 {
            wire_energy += self.wire_modes[i].amp as f64 * self.wire_modes[i].amp as f64;
        }
        let wire_scale = if drive_energy > 0.0 { (wire_energy / drive_energy).sqrt() } else { 0.0 };
        let head_scale = wire_scale * 1.41421356;
        {
            let a = 7.0 * 0.0254;
            let j01 = MEMBRANE[0].j;
            let i0 = 2.0 * PI.sqrt() / j01;
            let m = HEAD_FILM_SIGMA / (head.f_mul * head.f_mul) * a * a + 8.0 / 3.0 * RHO_AIR * a * a * a * i0 * i0 / PI;
            let phi0 = 1.0 / (PI.sqrt() * membrane::cyl_bessel_j(1, j01).abs());
            let (mut num, mut den) = (0.0f64, 0.0f64);
            for i in 0..2 {
                let hm = (self.wire_modes[i].amp as f64).abs() / 1e-30f64.max(wire_energy).sqrt() * head_scale;
                let w = 2.0 * PI * f0 * pair[i].ratio;
                let r = phi0 * 1e-30f64.max(wire_energy).sqrt() * self.pair_xb[i] / (m * w * head_scale);
                num += r * hm * hm;
                den += hm * hm;
            }
            self.wire_meters = if den > 0.0 { num / den } else { 0.0 };
        }
        for b in [&mut self.bank, &mut self.wire_bank] {
            b.invalidate();
            b.set_decay_t60(t60 as f32);
            b.set_damp_tilt(tilt);
            b.set_brightness(0.0);
        }
        self.bank.set_material(&self.body_modes[..nb]);
        self.bank.set_mode_count(nb);
        self.wire_bank.set_material(&self.wire_modes);
        self.wire_bank.set_mode_count(2);
        self.wires.set_tension(tension);
        self.wires.set_head(f0 * reso_ratio, t60 * SNARE_SIDE_RING, tilt as f64);

        let resid = self.setup_residual(f0, body_energy, t60, tilt as f64);
        let resid_scale = SNARE_BODY_LEVEL * OUT_SCALE * level as f64;
        let contact_sec = self.strike_len as f64 / sr;

        let body_gain = (SNARE_BODY_LEVEL * OUT_SCALE) as f32 * level * MODAL_PAN_COMP;
        let wire_gain = if self.phys_gain > 0.0 { (wires_lv * PA_TO_OUT) as f32 * level / self.phys_gain } else { 0.0 };
        let tick_bp = match rs {
            Some(r) => make_bandpass(r.tick_hz, r.tick_q, sr),
            None => make_bandpass(if rimshot { 3200.0 } else { 5000.0 }, if rimshot { 1.4 } else { 0.6 }, sr),
        };
        let tick_tau = rs.map_or(if rimshot { RIM_CRACK_TAU } else { STICK_TICK_TAU }, |r| r.tick_tau);
        let tick_level = rs.map_or(if rimshot { RIM_CRACK_LEVEL } else { STICK_TICK_LEVEL }, |r| r.tick_level);
        let drop = SNARE_PITCH_DROP * bend_for_tuning(f0_tune, 205.0) * self.vel_amp as f64 * self.vel_amp as f64;

        let mut ex = [0.0f32; MODAL_SUB_BLOCK];
        let mut ex_head = [0.0f32; MODAL_SUB_BLOCK];
        let (mut bl, mut br, mut wl, mut wr) = ([0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK]);
        let mut t = self.age_pos as f64 / sr;
        let count = out_l.len();
        let mut base = 0;
        while base < count {
            let n = MODAL_SUB_BLOCK.min(count - base);
            let t_mid = (self.age_pos as f64 + 0.5 * n as f64) / sr;
            let f_now = (f0 * (1.0 + drop * (-t_mid / SNARE_PITCH_TAU).exp())) as f32;
            self.bank.set_fundamental(f_now);
            self.wire_bank.set_fundamental(f_now);
            self.render_strike(&mut ex[..n]);
            for i in 0..n {
                ex_head[i] = ex[i] * head_drive;
            }
            self.bank.process_block(Some(&ex_head[..n]), &mut bl[..n], &mut br[..n]);
            self.wire_bank.process_block(Some(&ex_head[..n]), &mut wl[..n], &mut wr[..n]);
            for i in 0..n {
                t = self.age_pos as f64 / sr;
                let headm = wl[i] as f64 * head_scale * self.wire_meters;
                let wire = self.wires.process(headm) * wire_gain;
                let mut tick = 0.0;
                if t < 8.0 * tick_tau {
                    tick = biquad_tick(&tick_bp, lcg_bipolar(&mut self.rng) as f64, &mut self.nz1, &mut self.nz2) * (-t / tick_tau).exp() * tick_level * self.vel_amp as f64;
                }
                let hit = (tick * level as f64 * OUT_SCALE + self.render_residual(&resid, t, contact_sec) * resid_scale) as f32;
                let mut shell = self.shell_ring.tick(0.5 * (bl[i] + br[i]) + rim_drive * ex[i]) * shell_gain;
                if rs.is_some() {
                    shell += self.hoop_ring.tick(ex[i]) * hoop_gain + self.stick_modes.tick(ex[i]) * stick_gain;
                }
                out_l[base + i] = bl[i] * body_gain + wire + hit + shell;
                out_r[base + i] = br[i] * body_gain + wire + hit + shell;
                self.age_pos += 1;
            }
            base += n;
        }
        if self.strike_pos < 0 && t > 0.3 && self.bank.is_silent(self.head_silence()) && self.wire_bank.is_silent(self.head_silence()) && self.wires.is_quiet() {
            self.playing = false;
        }
    }

    fn render_tom(&mut self, p: &Params, level: f32, out_l: &mut [f32], out_r: &mut [f32]) {
        let sr = self.sample_rate;
        let size = tom_size(self.drum);
        let c = map_exp(p.get(Param::TomTune), TOM_WAVE_SPEED_LO, TOM_WAVE_SPEED_HI) * size.tension_offset;
        let a = size.radius_inch * 0.0254;
        let head = head_type(p);
        let f0 = 2.40483 * c / (2.0 * PI * a) * head.f_mul;
        let t60 = map_exp(p.get(Param::TomRing), 0.25, 2.5) * size.ring_scale * head.t60_mul;
        let tilt = (TOM_DAMP_TILT as f64 + head.tilt_add) as f32;
        let rho = 0.02f64.max(0.9f64.min(0.05 + 0.85 * p.get(Param::TomPosition) as f64 + self.pos_jitter as f64));
        let reso = map_exp(p.get(Param::TomReso), 0.75, 1.5);
        setup_shell_ring(&mut self.shell_ring, sr, size.radius_inch, 0.0);
        let shell_gain = (SHELL_LEVEL * TOM_BODY_LEVEL * OUT_SCALE) as f32 * level;

        let pair = membrane::couple_heads(reso, TOM_RESONANT_MASS, size.air_spring);
        let mut reso_sustain = [0.0; 2];
        for i in 0..2 {
            let share_b = pair[i].b * pair[i].b;
            let share_r = TOM_RESONANT_MASS * pair[i].s * pair[i].s;
            reso_sustain[i] = 1.0 / (share_b + share_r / TOM_RESO_SUSTAIN);
        }
        let body_energy = self.fill_head_modes(rho, &pair, &reso_sustain, TOM_MONOPOLE_GAIN, TOM_AXISYM_DAMP, -1.0);
        {
            let geom = HeadGeom { radius: a, depth: 1.6 * a, sigma: HEAD_FILM_SIGMA / (head.f_mul * head.f_mul) };
            self.head_pressure_gain(&pair, f0, t60, tilt as f64, body_energy, &geom, 1.0, TOM_BODY_LEVEL * OUT_SCALE, STICK_SPEED * 0.01f64.max(self.vel_amp as f64));
        }
        let nb = self.body_count;
        self.bank.set_material(&self.body_modes[..nb]);
        self.bank.invalidate();
        self.bank.set_mode_count(nb);
        self.bank.set_decay_t60(t60 as f32);
        self.bank.set_damp_tilt(tilt);
        self.bank.set_brightness(0.0);

        let pair_t60 = t60 * TOM_AXISYM_DAMP * pair[0].ratio.powf(-(tilt as f64));
        let bend_tau = pair_t60 / (2.0 * LN1000);
        let bend = TOM_BEND * bend_for_tuning(c / size.tension_offset, (TOM_WAVE_SPEED_LO * TOM_WAVE_SPEED_HI).sqrt()) * self.vel_amp as f64 * self.vel_amp as f64;
        let body_gain = (TOM_BODY_LEVEL * OUT_SCALE) as f32 * level * MODAL_PAN_COMP;
        let tick_bp = make_bandpass(4000.0, 0.7, sr);
        let resid = self.setup_residual(f0, body_energy, t60, tilt as f64);
        let resid_scale = TOM_BODY_LEVEL * OUT_SCALE * level as f64;
        let contact_sec = self.strike_len as f64 / sr;

        let (mut ex, mut bl, mut br) = ([0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK]);
        let mut t = self.age_pos as f64 / sr;
        let count = out_l.len();
        let mut base = 0;
        while base < count {
            let n = MODAL_SUB_BLOCK.min(count - base);
            let t_mid = (self.age_pos as f64 + 0.5 * n as f64) / sr;
            self.bank.set_fundamental((f0 * (1.0 + bend * (-t_mid / bend_tau).exp())) as f32);
            self.render_strike(&mut ex[..n]);
            self.bank.process_block(Some(&ex[..n]), &mut bl[..n], &mut br[..n]);
            for i in 0..n {
                t = self.age_pos as f64 / sr;
                let mut tick = 0.0;
                if t < 8.0 * TOM_TICK_TAU {
                    tick = biquad_tick(&tick_bp, lcg_bipolar(&mut self.rng) as f64, &mut self.nz1, &mut self.nz2) * (-t / TOM_TICK_TAU).exp() * TOM_TICK_LEVEL * self.vel_amp as f64;
                }
                let hit = (tick * level as f64 * OUT_SCALE + self.render_residual(&resid, t, contact_sec) * resid_scale) as f32;
                let shell = self.shell_ring.tick(0.5 * (bl[i] + br[i])) * shell_gain;
                out_l[base + i] = bl[i] * body_gain + hit + shell;
                out_r[base + i] = br[i] * body_gain + hit + shell;
                self.age_pos += 1;
            }
            base += n;
        }
        if self.strike_pos < 0 && t > 0.1 && self.bank.is_silent(self.head_silence()) {
            self.playing = false;
        }
    }
}

// ---- kick ----

pub(crate) struct KickSpec {
    pub f0: f64,
    pub air_spring: f64,
    pub reso: f64,
    pub t60: f64,
    pub bend: f64,
}
fn kick_spec(d: Drum) -> KickSpec {
    if d == Drum::Kick2 {
        KickSpec { f0: 60.0, air_spring: 0.16, reso: 1.10, t60: 0.45, bend: 0.24 }
    } else {
        KickSpec { f0: 50.0, air_spring: 0.12, reso: 1.05, t60: 0.60, bend: 0.30 }
    }
}
pub(crate) const KICK_RESONANT_MASS: f64 = 1.0;
pub(crate) fn kick_tuned(p: &Params, d: Drum) -> KickSpec {
    let mut k = kick_spec(d);
    let head = head_type(p);
    let tune = map_exp(p.get(Param::KickTune), 0.794, 1.26);
    k.f0 *= tune * head.f_mul;
    k.t60 *= head.t60_mul;
    k.bend *= bend_for_tuning(tune, 1.0);
    k.reso *= map_exp(p.get(Param::KickReso), 0.85, 1.18);
    k
}
pub(crate) const KICK_PORT_LOSS: f64 = 0.45;
const KICK_MONOPOLE_GAIN: f64 = 9.0;
const KICK_HIGHER_MONOPOLE: f64 = 1.0;
pub(crate) const KICK_AXISYM_DAMP: f64 = 0.85;
pub(crate) const KICK_DAMP_TILT: f32 = 1.1;
const KICK_STRIKE_RHO: f64 = 0.12;
const KICK_BODY_LEVEL: f64 = 0.85;

const BEATER_MASS: f64 = 0.08;
const BEATER_SPEED_MAX: f64 = 4.5;
const HEAD_SIGMA: f64 = HEAD_FILM_SIGMA;
const HEAD_EH: f64 = 1.1e6;
const BEATER_HEAD_TOP_HZ: f64 = 1500.0;
const BEATER_FACE_RADIUS: f64 = 0.02;
const BEATER_APPROACH: f64 = 0.5e-3;
const AIR_FACE_VOL_FLAT: f64 = 0.05e-6;
const AIR_FACE_VOL_FELT: f64 = 2.0e-6;
const AIR_LEAK_FLAT: f64 = 2.0e-7;
const AIR_LEAK_FELT: f64 = 3.0e-4;
const AIR_RADIATION: f64 = RHO_AIR / (4.0 * PI * LISTEN_R);
const KICK_MIC_CLOSE_GAIN: f64 = 20.0;
const FELT_K: f64 = 2.0e9;
const FELT_P: f64 = 2.5;
const FELT_LAMBDA: f64 = 0.6;
const HARD_K: f64 = 6.0e8;
const HARD_P: f64 = 1.5;
const HARD_LAMBDA: f64 = 0.15;
const BEATER_REF_IMPULSE: f64 = BEATER_MASS * BEATER_SPEED_MAX * 1.6;
const HM_MAX: usize = 128;

#[derive(Clone, Copy, Default)]
struct HeadModeB {
    w: f64,
    m: f64,
    phi: f64,
    g: f64,
}

// ---- hand drums ----

struct HandDrumSpec {
    f0_lo: f64,
    f0_hi: f64,
    rho: f64,
    ring_scale: f64,
    tilt: f32,
    monopole_gain: f64,
    axisym_damp: f64,
    bend: f64,
    level: f64,
    shell_hz: f64,
}
fn hand_drum_spec(d: Drum) -> HandDrumSpec {
    let s = |f0_lo, f0_hi, rho, ring_scale, tilt, monopole_gain, axisym_damp, bend, level, shell_hz| HandDrumSpec { f0_lo, f0_hi, rho, ring_scale, tilt, monopole_gain, axisym_damp, bend, level, shell_hz };
    match d {
        Drum::CongaLow => s(95.0, 140.0, 0.82, 1.3, 1.0, 2.0, 0.3, 0.03, 0.47, 0.0),
        Drum::CongaMute => s(135.0, 200.0, 0.78, 0.08, 1.6, 2.0, 0.3, 0.02, 0.85, 0.0),
        Drum::BongoLow => s(220.0, 320.0, 0.88, 0.7, 0.9, 1.6, 0.35, 0.04, 0.65, 0.0),
        Drum::BongoHigh => s(310.0, 450.0, 0.88, 0.6, 0.9, 1.6, 0.35, 0.04, 0.72, 0.0),
        Drum::TimbaleLow => s(170.0, 250.0, 0.60, 1.4, 0.5, 2.0, 0.4, 0.05, 0.33, 950.0),
        Drum::TimbaleHigh => s(220.0, 320.0, 0.60, 1.3, 0.5, 2.0, 0.4, 0.05, 0.33, 1080.0),
        _ => s(135.0, 200.0, 0.82, 1.2, 1.0, 2.0, 0.3, 0.03, 0.63, 0.0),
    }
}
fn hand_tune_param(d: Drum) -> Param {
    match d {
        Drum::BongoLow | Drum::BongoHigh => Param::BongoTune,
        Drum::TimbaleLow | Drum::TimbaleHigh => Param::TimbaleTune,
        _ => Param::CongaTune,
    }
}
const fn mm(ratio: f32, amp: f32, damp: f32) -> ModalMode {
    ModalMode { ratio, amp, damp }
}
const TIMBALE_SHELL_MODES: [ModalMode; 6] = [mm(1.00, 1.00, 1.0), mm(1.47, 0.80, 1.0), mm(2.09, 0.60, 1.0), mm(2.81, 0.45, 1.0), mm(3.62, 0.30, 1.0), mm(4.55, 0.20, 1.0)];
const TIMBALE_SHELL_LEVEL: f64 = 0.12;
const TIMBALE_SHELL_T60: f64 = 1.4;

// ---- percussion ----

const COWBELL_MODES: [ModalMode; 7] = [mm(1.00, 1.00, 1.0), mm(1.50, 0.90, 1.0), mm(2.07, 0.35, 1.0), mm(2.62, 0.30, 1.0), mm(3.30, 0.20, 1.0), mm(4.25, 0.15, 1.0), mm(5.50, 0.10, 1.0)];
const CLAVES_MODES: [ModalMode; 3] = [mm(1.0000, 1.00, 1.0), mm(2.7565, 0.15, 1.0), mm(5.4039, 0.05, 1.0)];
const WOOD_BLOCK_MODES: [ModalMode; 4] = [mm(1.00, 1.00, 1.0), mm(1.92, 0.35, 1.0), mm(2.85, 0.25, 1.0), mm(3.90, 0.15, 1.0)];

struct PercSpec {
    modes: Option<&'static [ModalMode]>,
    f0: f64,
    t60: f64,
    tilt: f32,
    level: f64,
}
fn perc_spec(d: Drum) -> PercSpec {
    let s = |modes, f0, t60, tilt, level| PercSpec { modes, f0, t60, tilt, level };
    match d {
        Drum::AgogoHigh => s(Some(&COWBELL_MODES[..]), 1000.0, 0.90, 0.5, 0.30),
        Drum::AgogoLow => s(Some(&COWBELL_MODES[..]), 760.0, 1.00, 0.5, 0.30),
        Drum::Claves => s(Some(&CLAVES_MODES[..]), 2500.0, 0.25, 1.5, 0.55),
        Drum::WoodBlockHigh => s(Some(&WOOD_BLOCK_MODES[..]), 1150.0, 0.09, 1.2, 0.52),
        Drum::WoodBlockLow => s(Some(&WOOD_BLOCK_MODES[..]), 820.0, 0.10, 1.2, 0.52),
        Drum::TriangleOpen => s(None, 180.0, 4.00, 0.15, 0.22),
        Drum::TriangleMute => s(None, 180.0, 0.12, 0.15, 0.22),
        _ => s(Some(&COWBELL_MODES[..]), 560.0, 0.35, 0.6, 0.38),
    }
}
const TRIANGLE_SPLIT: f64 = 0.004;
const TRIANGLE_TOP_RATIO: f64 = 85.0;
const TRIANGLE_CHOKE_TAU: f64 = 0.03;

fn fill_triangle_modes(out: &mut [ModalMode]) -> usize {
    const ROOTS: [f64; 4] = [4.73004, 7.85320, 10.99561, 14.13717];
    let mut n = 0;
    let mut k = 0;
    while n + 2 <= out.len() {
        let bl = if k < 4 { ROOTS[k] } else { (2.0 * k as f64 + 3.0) * PI / 2.0 };
        let ratio = (bl / ROOTS[0]) * (bl / ROOTS[0]);
        if ratio > TRIANGLE_TOP_RATIO {
            break;
        }
        let amp = ratio.sqrt() as f32;
        out[n] = mm((ratio * (1.0 - TRIANGLE_SPLIT)) as f32, amp, 1.0);
        out[n + 1] = mm((ratio * (1.0 + TRIANGLE_SPLIT)) as f32, amp, 1.0);
        n += 2;
        k += 1;
    }
    n
}

impl DrumVoice {
    fn simulate_beater(&mut self, p: &Params) {
        let sr = self.sample_rate;
        let spec = kick_tuned(p, self.drum);
        let head = head_type(p);
        let a = (if self.drum == Drum::Kick2 { 10.0 } else { 11.0 }) * 0.0254;
        let sigma = HEAD_SIGMA / (head.f_mul * head.f_mul);
        let head_mass = sigma * PI * a * a;
        let pair = membrane::couple_heads(spec.reso, KICK_RESONANT_MASS, spec.air_spring);
        let mut hm = [HeadModeB::default(); HM_MAX + 1 + MEMBRANE_COUNT];
        for k in 0..MEMBRANE_COUNT {
            self.beater_sim_of[k] = -1;
        }
        let mut k_j0 = [0.0f64; HM_MAX];
        let mut n_modes = 0;
        for n in 0..HM_MAX {
            let mut j = (n as f64 + 0.75) * PI;
            j += 1.0 / (8.0 * j) - 31.0 / (384.0 * j * j * j);
            if n == 0 {
                j = 2.404825557695773;
            }
            for _ in 0..2 {
                j += membrane::cyl_bessel_j(0, j) / membrane::cyl_bessel_j(1, j);
            }
            k_j0[n] = j;
            if spec.f0 * j / 2.404825557695773 > BEATER_HEAD_TOP_HZ {
                break;
            }
            n_modes += 1;
        }
        let mut nm = 0;
        for n in 0..n_modes {
            let j1 = membrane::cyl_bessel_j(1, k_j0[n]);
            let j1sq = j1 * j1;
            let m = head_mass * j1sq;
            let phi = membrane::cyl_bessel_j(0, k_j0[n] * KICK_STRIKE_RHO);
            if n == 0 {
                for i in 0..2 {
                    let b2 = 1e-3f64.max(pair[i].b * pair[i].b);
                    hm[nm] = HeadModeB { w: 2.0 * PI * spec.f0 * pair[i].ratio, m: m / b2, phi, g: k_j0[0] * k_j0[0] * j1sq / (a * a) };
                    nm += 1;
                }
            } else {
                hm[nm] = HeadModeB { w: 2.0 * PI * spec.f0 * k_j0[n] / k_j0[0], m, phi, g: k_j0[n] * k_j0[n] * j1sq / (a * a) };
                nm += 1;
            }
        }
        let mut k = 1;
        while k < MEMBRANE_COUNT && nm < HM_MAX + 1 + MEMBRANE_COUNT {
            let mi = &MEMBRANE[k];
            k += 1;
            if mi.m == 0 {
                continue;
            }
            let f = spec.f0 * mi.j / k_j0[0];
            if f > BEATER_HEAD_TOP_HZ {
                continue;
            }
            let jn = membrane::cyl_bessel_j(mi.m + 1, mi.j);
            let m = head_mass * jn * jn / 2.0;
            let phi = membrane::cyl_bessel_j(mi.m, mi.j * KICK_STRIKE_RHO);
            self.beater_sim_of[k - 1] = nm as i32;
            hm[nm] = HeadModeB { w: 2.0 * PI * f, m, phi, g: mi.j * mi.j * jn * jn / (2.0 * a * a) };
            nm += 1;
        }

        let hard = self.kick_beater as f64;
        let kf = (FELT_K.ln() + (HARD_K.ln() - FELT_K.ln()) * hard).exp();
        let pf = FELT_P + (HARD_P - FELT_P) * hard;
        let lam = FELT_LAMBDA + (HARD_LAMBDA - FELT_LAMBDA) * hard;
        let t0 = sigma * (2.0 * PI * spec.f0 * a / k_j0[0]).powf(2.0);
        let eh = HEAD_EH * sigma / HEAD_SIGMA;
        let stretch = eh / (2.0 * t0 * (1.0 - 0.38));
        let b = BEATER_FACE_RADIUS;
        let mp = sigma * PI * b * b + 8.0 / 3.0 * 1.2 * b * b * b;
        let kc0 = mp * (2.0 * PI * BEATER_HEAD_TOP_HZ).powf(2.0);
        let zc = 2.0 * PI * b * (t0 * sigma).sqrt();
        let os = 8;
        let dt = 1.0 / (sr * os as f64);
        let mut v = BEATER_SPEED_MAX * self.vel_amp as f64;
        let mut y = -BEATER_APPROACH;
        let (mut z, mut zv) = (0.0f64, 0.0f64);
        let face_area = PI * b * b;
        let air_vol = AIR_FACE_VOL_FLAT + (AIR_FACE_VOL_FELT - AIR_FACE_VOL_FLAT) * (1.0 - hard);
        let air_leak = AIR_LEAK_FLAT * (AIR_LEAK_FELT / AIR_LEAK_FLAT).powf(1.0 - hard);
        let slit_per = 0.6 * 2.0 * PI * b;
        let mut air_p;
        let mut air_q = face_area * v;
        let mut air_acc = 0.0f64;
        let mut patch_acc = 0.0f64;
        {
            let slit = slit_per * BEATER_APPROACH + air_leak;
            let u = air_q / slit;
            air_p = 0.5 * 1.2 * u * u;
        }
        let mut x = [0.0f64; HM_MAX + 1 + MEMBRANE_COUNT];
        let mut xv = [0.0f64; HM_MAX + 1 + MEMBRANE_COUNT];
        let (mut acc, mut acc_c, mut area, mut prev_d) = (0.0f64, 0.0f64, 0.0f64, 0.0f64);
        let (mut out, mut sub) = (0usize, 0);
        let mut touched = false;
        while out < BEATER_MAX {
            let (mut w, mut wv) = (0.0f64, 0.0f64);
            for k in 0..nm {
                w += hm[k].phi * x[k];
                wv += hm[k].phi * xv[k];
            }
            let d = y - z;
            let mut f = 0.0;
            if d > 0.0 {
                let dd = (d - prev_d) / dt;
                f = 0.0f64.max(kf * d.powf(pf) * (1.0 + lam * dd));
                touched = true;
            }
            prev_d = d.max(0.0);
            let mut grad = 0.0;
            for k in 0..nm {
                grad += hm[k].g * x[k] * x[k];
            }
            let tens = 1.0 + stretch * grad;
            let fc = kc0 * tens * (z - w) + zc * (zv - wv);
            v -= f / BEATER_MASS * dt;
            y += v * dt;
            let zacc = (f - fc) / mp;
            patch_acc += face_area * zacc;
            zv += zacc * dt;
            z += zv * dt;
            for k in 0..nm {
                xv[k] += (fc * hm[k].phi / hm[k].m - hm[k].w * hm[k].w * tens * x[k]) * dt;
                x[k] += xv[k] * dt;
            }
            acc += f;
            acc_c += fc;
            {
                let gap = (z - y).max(0.0);
                let vol = air_vol + face_area * gap;
                let dv = -(v - zv) * face_area * (if gap > 0.0 { 1.0 } else { 0.0 }) * dt;
                let slit = slit_per * gap + air_leak;
                let l = 0.5 * b;
                let c1 = dt * slit / (1.2 * l);
                let c2 = dt / (2.0 * l * slit);
                let hg = gap.max(1e-5);
                let rv = 12.0 * 1.8e-5 * l / (2.0 * PI * b * hg * hg * hg);
                let den = 1.0 + c1 * rv;
                let r = (air_q + c1 * air_p) / den;
                let c2v = c2 / den;
                let q = (if r >= 0.0 { 1.0 } else { -1.0 }) * (-1.0 + (1.0 + 4.0 * c2v * r.abs()).sqrt()) / (2.0 * c2v);
                let kp = 1.4 * (1.013e5 + air_p).max(0.0) / vol;
                air_p = (-0.99 * 1.013e5f64).max(air_p - kp * (dv + q * dt));
                air_acc += (q - air_q) / dt;
                air_q = q;
            }
            sub += 1;
            if sub == os {
                self.beater_air[out] = (air_acc / os as f64 * AIR_RADIATION) as f32;
                self.beater_patch[out] = (patch_acc / os as f64 * AIR_RADIATION) as f32;
                air_acc = 0.0;
                patch_acc = 0.0;
                self.beater_fc[out] = (acc_c / os as f64) as f32;
                self.beater_f[out] = (acc / os as f64) as f32;
                out += 1;
                area += acc / os as f64;
                acc = 0.0;
                acc_c = 0.0;
                sub = 0;
                if touched && d <= 0.0 && v < 0.0 && z - y > 0.003 {
                    break;
                }
            }
        }
        self.beater_modes = nm.min(BEATER_MODES_MAX);
        for k in 0..self.beater_modes {
            self.beater_mode_e[k] = 0.5 * hm[k].m * (xv[k] * xv[k] + hm[k].w * hm[k].w * x[k] * x[k]);
        }
        let j = area / sr;
        self.beater_j = j;
        let scale = if area > 0.0 { (j / BEATER_REF_IMPULSE) / area } else { 0.0 };
        for i in 0..out {
            self.beater_f[i] = (self.beater_f[i] as f64 * scale) as f32;
            self.beater_fc[i] = (self.beater_fc[i] as f64 * scale) as f32;
        }
        self.beater_len = out.max(1);
        self.beater_area = area * scale;
        self.beater_hf_lo = -1.0;
        self.strike_len = self.beater_len as i32;
    }

    fn render_kick(&mut self, p: &Params, level: f32, out_l: &mut [f32], out_r: &mut [f32]) {
        let sr = self.sample_rate;
        let spec = kick_tuned(p, self.drum);
        let ht = head_type(p);
        let tilt = (KICK_DAMP_TILT as f64 + ht.tilt_add) as f32;
        let pair = membrane::couple_heads(spec.reso, KICK_RESONANT_MASS, spec.air_spring);
        let pair_damp = [1.0, KICK_PORT_LOSS];
        let body_energy = self.fill_head_modes(KICK_STRIKE_RHO, &pair, &pair_damp, KICK_MONOPOLE_GAIN, KICK_AXISYM_DAMP, KICK_HIGHER_MONOPOLE);
        {
            let geom = HeadGeom { radius: (if self.drum == Drum::Kick2 { 10.0 } else { 11.0 }) * 0.0254, depth: 0.40, sigma: HEAD_SIGMA / (ht.f_mul * ht.f_mul) };
            self.head_pressure_gain(&pair, spec.f0, spec.t60, tilt as f64, body_energy, &geom, BEATER_REF_IMPULSE, KICK_BODY_LEVEL * OUT_SCALE, 0.0);
        }
        let air_scale = if self.phys_gain > 0.0 { PA_TO_OUT as f32 / self.phys_gain } else { 0.0 };
        let nb = self.body_count;
        self.bank.set_material(&self.body_modes[..nb]);
        self.bank.invalidate();
        self.bank.set_mode_count(nb);
        self.bank.set_decay_t60(spec.t60 as f32);
        self.bank.set_damp_tilt(tilt);
        self.bank.set_brightness(0.0);
        let pair_t60 = spec.t60 * KICK_AXISYM_DAMP * pair[0].ratio.powf(-(tilt as f64));
        let bend_tau = pair_t60 / (2.0 * LN1000);
        let bend = spec.bend * self.vel_amp as f64 * self.vel_amp as f64;
        let body_gain = (KICK_BODY_LEVEL * OUT_SCALE) as f32 * level * MODAL_PAN_COMP;
        setup_shell_ring(&mut self.shell_ring, sr, if self.drum == Drum::Kick2 { 10.0 } else { 11.0 }, 0.0);
        let shell_gain = (SHELL_LEVEL * KICK_BODY_LEVEL * OUT_SCALE) as f32 * level;
        let resid = self.setup_residual(spec.f0, body_energy, spec.t60, tilt as f64);
        let resid_scale = KICK_BODY_LEVEL * OUT_SCALE * level as f64;
        let contact_sec = self.strike_len as f64 / sr;
        let mic_gain = KICK_MIC_CLOSE_GAIN.powf(p.get(Param::KickMic) as f64) as f32;

        let (mut ex, mut bl, mut br) = ([0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK]);
        let mut t = self.age_pos as f64 / sr;
        let count = out_l.len();
        let mut base = 0;
        while base < count {
            let n = MODAL_SUB_BLOCK.min(count - base);
            let t_mid = (self.age_pos as f64 + 0.5 * n as f64) / sr;
            self.bank.set_fundamental((spec.f0 * (1.0 + bend * (-t_mid / bend_tau).exp())) as f32);
            self.render_strike(&mut ex[..n]);
            self.bank.process_block(Some(&ex[..n]), &mut bl[..n], &mut br[..n]);
            for i in 0..n {
                t = self.age_pos as f64 / sr;
                let mut hit = (self.render_residual(&resid, t, contact_sec) * resid_scale) as f32;
                if self.age_pos < self.beater_len as u64 {
                    let ap = self.age_pos as usize;
                    hit += (self.beater_air[ap] * mic_gain + self.beater_patch[ap] * (mic_gain - 1.0)) * level * air_scale;
                }
                let shell = self.shell_ring.tick(0.5 * (bl[i] + br[i])) * shell_gain;
                out_l[base + i] = bl[i] * body_gain + hit + shell;
                out_r[base + i] = br[i] * body_gain + hit + shell;
                self.age_pos += 1;
            }
            base += n;
        }
        if self.strike_pos < 0 && t > 0.1 && self.bank.is_silent(self.head_silence()) {
            self.playing = false;
        }
    }

    fn render_hand_drum(&mut self, p: &Params, level: f32, out_l: &mut [f32], out_r: &mut [f32]) {
        let sr = self.sample_rate;
        let spec = hand_drum_spec(self.drum);
        let f0 = map_exp(p.get(hand_tune_param(self.drum)), spec.f0_lo, spec.f0_hi);
        let ring_knob = p.get(Param::HandRing);
        let t60 = map_exp(ring_knob, 0.3, 2.5) * spec.ring_scale;
        let body_energy = self.fill_single_head_modes(spec.rho, spec.monopole_gain, spec.axisym_damp);
        let nb = self.body_count;
        self.bank.set_material(&self.body_modes[..nb]);
        self.bank.invalidate();
        self.bank.set_mode_count(nb);
        self.bank.set_decay_t60(t60 as f32);
        self.bank.set_damp_tilt(spec.tilt);
        self.bank.set_brightness(0.0);
        let shell = spec.shell_hz > 0.0;
        if shell {
            self.wire_bank.set_material(&TIMBALE_SHELL_MODES);
            self.wire_bank.invalidate();
            self.wire_bank.set_mode_count(TIMBALE_SHELL_MODES.len());
            self.wire_bank.set_decay_t60((TIMBALE_SHELL_T60 * map_exp(ring_knob, 0.5, 2.0)) as f32);
            self.wire_bank.set_damp_tilt(0.3);
            self.wire_bank.set_brightness(0.0);
            self.wire_bank.set_fundamental(spec.shell_hz as f32);
        }
        let pitch_t60 = t60 * (MEMBRANE[1].j / MEMBRANE[0].j).powf(-(spec.tilt as f64));
        let bend_tau = pitch_t60 / (2.0 * LN1000);
        let bend = spec.bend * self.vel_amp as f64 * self.vel_amp as f64;
        let body_gain = (spec.level * OUT_SCALE) as f32 * level * MODAL_PAN_COMP;
        let shell_gain = (spec.level * TIMBALE_SHELL_LEVEL * OUT_SCALE) as f32 * level * MODAL_PAN_COMP;
        let resid = self.setup_residual(f0, body_energy, t60, spec.tilt as f64);
        let resid_scale = spec.level * OUT_SCALE * level as f64;
        let contact_sec = self.strike_len as f64 / sr;

        let (mut ex, mut bl, mut br, mut sl, mut srr) = ([0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK]);
        let mut t = self.age_pos as f64 / sr;
        let count = out_l.len();
        let mut base = 0;
        while base < count {
            let n = MODAL_SUB_BLOCK.min(count - base);
            let t_mid = (self.age_pos as f64 + 0.5 * n as f64) / sr;
            self.bank.set_fundamental((f0 * (1.0 + bend * (-t_mid / bend_tau).exp())) as f32);
            self.render_strike(&mut ex[..n]);
            self.bank.process_block(Some(&ex[..n]), &mut bl[..n], &mut br[..n]);
            if shell {
                self.wire_bank.process_block(Some(&ex[..n]), &mut sl[..n], &mut srr[..n]);
            }
            for i in 0..n {
                t = self.age_pos as f64 / sr;
                let hit = (self.render_residual(&resid, t, contact_sec) * resid_scale) as f32;
                let (mut l, mut r) = (bl[i] * body_gain + hit, br[i] * body_gain + hit);
                if shell {
                    l += sl[i] * shell_gain;
                    r += srr[i] * shell_gain;
                }
                out_l[base + i] = l;
                out_r[base + i] = r;
                self.age_pos += 1;
            }
            base += n;
        }
        if self.strike_pos < 0 && t > 0.05 && self.bank.is_silent(MODAL_SILENCE) && (!shell || self.wire_bank.is_silent(MODAL_SILENCE)) {
            self.playing = false;
        }
    }

    fn render_perc(&mut self, p: &Params, level: f32, out_l: &mut [f32], out_r: &mut [f32]) {
        let spec = perc_spec(self.drum);
        let tune = map_exp(p.get(Param::PercTune), 0.7491535, 1.3348399);
        let decay = map_exp(p.get(Param::PercDecay), 0.5, 2.0);
        let nb = match spec.modes {
            Some(m) => {
                let nb = m.len().min(BANK_MAX);
                self.body_modes[..nb].copy_from_slice(&m[..nb]);
                nb
            }
            None => fill_triangle_modes(&mut self.body_modes),
        };
        self.body_count = nb;
        self.bank.set_material(&self.body_modes[..nb]);
        self.bank.invalidate();
        self.bank.set_mode_count(nb);
        self.bank.set_fundamental((spec.f0 * tune) as f32);
        self.bank.set_decay_t60((spec.t60 * decay) as f32);
        self.bank.set_damp_tilt(spec.tilt);
        self.bank.set_brightness(0.0);
        let gain = (spec.level * OUT_SCALE) as f32 * level * MODAL_PAN_COMP;
        let choke_per_sample = (-1.0 / (self.sample_rate * TRIANGLE_CHOKE_TAU)).exp() as f32;
        let (mut ex, mut bl, mut br) = ([0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK], [0.0f32; MODAL_SUB_BLOCK]);
        let count = out_l.len();
        let mut base = 0;
        while base < count {
            let n = MODAL_SUB_BLOCK.min(count - base);
            self.render_strike(&mut ex[..n]);
            self.bank.process_block(Some(&ex[..n]), &mut bl[..n], &mut br[..n]);
            for i in 0..n {
                if self.choked {
                    self.choke_gain *= choke_per_sample;
                }
                out_l[base + i] = bl[i] * gain * self.choke_gain;
                out_r[base + i] = br[i] * gain * self.choke_gain;
            }
            self.age_pos += n as u64;
            base += n;
        }
        if self.strike_pos < 0 && (self.bank.is_silent(MODAL_SILENCE) || (self.choked && self.choke_gain < 1.0e-4)) {
            self.playing = false;
        }
    }
}

// ---- cymbals ----

const CRASH_MIN_INCH: f64 = 13.0;
const CRASH_MAX_INCH: f64 = 22.0;
const CRASH1_DOME: f64 = 0.07;
const CRASH2_DOME: f64 = 0.11;
const CRASH2_THINNER: f64 = 0.9;
const CRASH_MAX_T60: f64 = 6.0;
const RIDE_INCH: f64 = 21.0;
// A china: an upturned flange round a thin, low-domed bow; the flange's curvature (its upturn of
// about 12 mm over the outer 40 mm of an 18" gives a radius near 65 mm) stiffens and scrambles
// the edge's modes and couples them strongly through the stretch: the trashy sound.
const CHINA_MIN_INCH: f64 = 14.0;
const CHINA_MAX_INCH: f64 = 22.0;
const CHINA_DOME: f64 = 0.05;
const CHINA_THINNER: f64 = 0.85;
const CHINA_FLANGE_START: f64 = 0.84;
const CHINA_FLANGE_RADIUS_MM: f64 = 65.0;
/// Hammered and lathed for a short, dirty decay.
const CHINA_LOSSIER: f64 = 1.6;
/// A hand gripping a cymbal's edge to choke it: the flesh of palm and fingers on both faces as a
/// damper (N·s/m), closing over a few milliseconds.
pub(crate) const GRIP_DAMPING: f64 = 120.0;
const GRIP_TAU: f64 = 0.012;
const RIDE_HEAVIER: f64 = 1.7;
const RIDE_DOME: f64 = 0.06;
const RIDE_LONGER: f64 = 0.7;
const RIDE_BOW_RADIUS: f64 = 0.62;
const RIDE_BELL_RADIUS: f64 = 0.12;
const HAT_LOSS: f64 = 0.0003;
const HAT_OPEN_MAX_T60: f64 = 4.0;
const HAT_STRIKE_RADIUS: f64 = 0.7;
const HAT_CHOKE_TAU: f64 = 0.006;
const SHELL_HAT_PRESS_N: f64 = 60.0;
const SHELL_HAT_TILT_MM: f64 = 0.25;
const SHELL_SHOULDER_MASS: f64 = 0.08;
const SHELL_SHOULDER_SPEED: f64 = 10.0;
const SHELL_TIP_MASS: f64 = 0.03;
const SHELL_TIP_SPEED: f64 = 7.0;

pub(crate) const PEDAL_MEET: f64 = 0.82;
const PEDAL_OPEN_MM: f64 = 15.0;
const PEDAL_PRESS_MM: f64 = 0.8;
pub(crate) const PEDAL_TAU: f64 = 0.003;
const PEDAL_MAX_SPEED: f64 = 1.0;
const PEDAL_GAP_PER_UNIT: f64 = PEDAL_OPEN_MM / PEDAL_MEET;
pub(crate) const PEDAL_CHICK_MM: f64 = 2.0;
const PEDAL_CLAMP_T60: f64 = 0.10;
const HAT_AIR_LEVEL: f32 = (RHO_AIR / (4.0 * PI * LISTEN_R)) as f32;
const PEDAL_CLAMPED: f64 = 0.88;

pub(crate) fn hat_gap_for_pedal(p: f64) -> f64 {
    let p = p.clamp(0.0, 1.0);
    if p >= PEDAL_MEET {
        return -PEDAL_PRESS_MM * (p - PEDAL_MEET) / (1.0 - PEDAL_MEET);
    }
    PEDAL_OPEN_MM * (PEDAL_MEET - p) / PEDAL_MEET
}
fn hat_clamp_t60(p: f64) -> f64 {
    if p <= PEDAL_MEET {
        return 0.0;
    }
    let press = ((p - PEDAL_MEET) / (1.0 - PEDAL_MEET)).min(1.0);
    PEDAL_CLAMP_T60 / 1e-3f64.max(press * press)
}

/// The geometry the knobs give (the old plate model's Config, as the shell model reads it), and the
/// stick's contact time range.
struct CymbalGeom {
    diameter_inch: f64,
    thickness_mm: f64,
    dome_rise: f64,
    loss_factor: f64,
    max_t60: f64,
    strike_radius: f64,
    seed: u32,
    soft_sec: f64,
    hard_sec: f64,
}

fn cymbal_setup(p: &Params, d: Drum) -> CymbalGeom {
    let mut c = CymbalGeom { diameter_inch: 18.0, thickness_mm: 0.85, dome_rise: 0.08, loss_factor: 0.00015, max_t60: 6.0, strike_radius: 0.95, seed: 1, soft_sec: 0.0, hard_sec: 0.0 };
    if is_hi_hat(d) {
        c.diameter_inch = map_lin(p.get(Param::HatSize), 12.0, 15.0);
        c.thickness_mm = map_exp(p.get(Param::HatThin), 1.4, 0.8);
        c.loss_factor = HAT_LOSS;
        c.strike_radius = HAT_STRIKE_RADIUS;
        c.seed = 37;
        c.max_t60 = match d {
            Drum::HatOpen => HAT_OPEN_MAX_T60,
            Drum::HatHalf => 1.5,
            _ => 0.12,
        };
        c.soft_sec = 0.00008;
        c.hard_sec = 0.00005;
        return c;
    }
    let thick = map_exp(p.get(Param::CrashThin), 1.2, 0.6);
    let loss = map_exp(p.get(Param::CrashDecay), 0.0006, 0.00009);
    c.max_t60 = CRASH_MAX_T60;
    if is_ride(d) {
        c.diameter_inch = RIDE_INCH;
        c.thickness_mm = thick * RIDE_HEAVIER;
        c.dome_rise = RIDE_DOME;
        c.loss_factor = loss * RIDE_LONGER;
        c.strike_radius = if d == Drum::RideBell { RIDE_BELL_RADIUS } else { RIDE_BOW_RADIUS };
        c.seed = 51;
        c.soft_sec = 0.00008;
        c.hard_sec = 0.00005;
        return c;
    }
    if d == Drum::China {
        let stroke = p.get(Param::CrashStroke) as f64;
        c.diameter_inch = map_lin(p.get(Param::ChinaSize), CHINA_MIN_INCH, CHINA_MAX_INCH);
        c.thickness_mm = thick * CHINA_THINNER;
        c.dome_rise = CHINA_DOME;
        c.loss_factor = loss * CHINA_LOSSIER;
        c.strike_radius = 0.80 + (0.55 - 0.80) * stroke;
        c.seed = 61;
        c.soft_sec = 0.00016 + (0.00008 - 0.00016) * stroke;
        c.hard_sec = 0.00010 + (0.00005 - 0.00010) * stroke;
        return c;
    }
    let two = d == Drum::Crash2;
    let stroke = p.get(Param::CrashStroke) as f64;
    let size = p.get(if two { Param::CrashSize2 } else { Param::CrashSize });
    c.diameter_inch = map_lin(size, CRASH_MIN_INCH, CRASH_MAX_INCH);
    c.thickness_mm = thick * if two { CRASH2_THINNER } else { 1.0 };
    c.dome_rise = if two { CRASH2_DOME } else { CRASH1_DOME };
    c.loss_factor = loss;
    c.strike_radius = 0.95 + (0.6 - 0.95) * stroke;
    c.seed = if two { 23 } else { 11 };
    c.soft_sec = 0.00016 + (0.00008 - 0.00016) * stroke;
    c.hard_sec = 0.00010 + (0.00005 - 0.00010) * stroke;
    c
}

fn shell_setup(p: &Params, d: Drum, cc: &CymbalGeom, pedal_live: bool) -> shell_cymbal::Config {
    let mut c = shell_cymbal::Config::default();
    c.diameter_inch = cc.diameter_inch;
    c.thickness_mm = cc.thickness_mm;
    c.dome_rise = cc.dome_rise;
    c.loss_factor = cc.loss_factor;
    c.max_t60 = cc.max_t60;
    c.strike_radius = cc.strike_radius;
    c.seed = cc.seed;
    c.hat = false;
    if d == Drum::China {
        c.flange_start = CHINA_FLANGE_START;
        c.flange_radius_mm = CHINA_FLANGE_RADIUS_MM;
    }
    if is_hi_hat(d) {
        c.tip_mass = SHELL_TIP_MASS;
        c.max_stick_speed = SHELL_TIP_SPEED;
        c.max_t60 = HAT_OPEN_MAX_T60;
        let sizzle = p.get(Param::HatSizzle) as f64;
        if pedal_live || d == Drum::HatHalf {
            c.hat = true;
            c.hat_tilt_mm = SHELL_HAT_TILT_MM;
            c.hat_gap_mm = if pedal_live { 0.0 } else { SHELL_HAT_TILT_MM + 0.6 * (1.0 - sizzle) };
            c.hat_lift_hz = 30.0 + (12.0 - 30.0) * sizzle;
            c.hat_tilt_hz = 30.0 + (8.0 - 30.0) * sizzle;
            c.hat_clutch_q = 6.0 + (15.0 - 6.0) * sizzle;
        } else if d == Drum::HatClosed {
            c.hat = true;
            c.hat_press_n = SHELL_HAT_PRESS_N;
        }
    } else if is_ride(d) {
        c.tip_mass = SHELL_TIP_MASS;
        c.max_stick_speed = SHELL_TIP_SPEED;
    } else {
        let stroke = p.get(Param::CrashStroke) as f64;
        c.tip_mass = SHELL_SHOULDER_MASS + (SHELL_TIP_MASS - SHELL_SHOULDER_MASS) * stroke;
        c.max_stick_speed = SHELL_SHOULDER_SPEED + (SHELL_TIP_SPEED - SHELL_SHOULDER_SPEED) * stroke;
    }
    c
}

/// The cymbal setups the kit can need, each with its own tables (with the pedal live, the three
/// hat drums share one).
pub(crate) const CYMBAL_KINDS: usize = 9;
const KIND_DRUM: [(Drum, bool); CYMBAL_KINDS] = [
    (Drum::Crash1, false),
    (Drum::Crash2, false),
    (Drum::Ride, false),
    (Drum::RideBell, false),
    (Drum::HatOpen, false),
    (Drum::HatHalf, false),
    (Drum::HatClosed, false),
    (Drum::HatOpen, true),
    (Drum::China, false),
];
pub(crate) fn cymbal_kind(d: Drum, pedal_live: bool) -> usize {
    match d {
        Drum::Crash1 => 0,
        Drum::Crash2 => 1,
        Drum::Ride => 2,
        Drum::RideBell => 3,
        Drum::China => 8,
        _ if pedal_live => 7,
        Drum::HatOpen => 4,
        Drum::HatHalf => 5,
        _ => 6,
    }
}
/// The shell config the knobs give for setup `kind`.
pub(crate) fn cymbal_config(p: &Params, kind: usize) -> shell_cymbal::Config {
    let (d, live) = KIND_DRUM[kind];
    shell_setup(p, d, &cymbal_setup(p, d), live)
}

impl DrumVoice {
    pub(crate) fn uses_tables(&self, t: &shell_cymbal::Prepared) -> bool {
        t.same_tables(&self.shell)
    }
    pub(crate) fn release_cymbal(&mut self) {
        self.shell.release();
        self.playing = self.playing && !is_cymbal(self.drum);
    }

    fn strike_cymbal(&mut self, p: &Params, sh: &Shared) {
        let c = cymbal_setup(p, self.drum);
        let contact = c.soft_sec + (c.hard_sec - c.soft_sec) * self.vel_amp as f64;
        let sc = shell_setup(p, self.drum, &c, sh.pedal_seen);
        self.shell.configure_prepared(&sc, &sh.cymbals[cymbal_kind(self.drum, sh.pedal_seen)]);
        if is_hi_hat(self.drum) && sh.pedal_seen {
            if self.shell.is_quiet(SHELL_QUIET_PA) {
                if !self.foot_chick {
                    self.pedal = sh.pedal_now;
                }
                self.pedal_mid = self.pedal;
                self.hat_air.setup(self.sample_rate, sc.diameter_inch);
                self.shell.set_hat_gap(hat_gap_for_pedal(self.pedal));
                self.shell.rest_on_gap();
            }
            if self.foot_chick {
                return;
            }
        }
        self.shell.strike(self.vel_amp, contact);
    }

    fn render_cymbal(&mut self, p: &Params, sh: &mut Shared, level: f32, out_l: &mut [f32], out_r: &mut [f32]) {
        let c = cymbal_setup(p, self.drum);
        let sc = shell_setup(p, self.drum, &c, sh.pedal_seen);
        self.shell.configure_prepared(&sc, &sh.cymbals[cymbal_kind(self.drum, sh.pedal_seen)]);
        let count = out_l.len();
        if is_hi_hat(self.drum) && sh.pedal_seen {
            let target = sh.pedal_target;
            sh.hat_live_block = sh.block;
            const STEP: usize = 16;
            let k = 1.0 - (-(STEP as f64) / (0.5 * PEDAL_TAU * self.sample_rate)).exp();
            let mut b = 0;
            while b < count {
                let n = STEP.min(count - b);
                let max_step = PEDAL_MAX_SPEED * 1e3 * n as f64 / self.sample_rate / PEDAL_GAP_PER_UNIT;
                self.pedal_mid += (target - self.pedal_mid) * k;
                self.pedal += (-max_step).max(max_step.min((self.pedal_mid - self.pedal) * k));
                self.shell.set_hat_gap(hat_gap_for_pedal(self.pedal));
                self.shell.set_hat_clamp(hat_clamp_t60(self.pedal), self.pedal > PEDAL_CLAMPED);
                self.shell.process(&mut out_l[b..b + n], &mut out_r[b..b + n]);
                let bb = b;
                b += n;
                if hat_gap_for_pedal(self.pedal) > 3.0 && self.hat_air.is_quiet() {
                    self.hat_air.reset();
                    continue;
                }
                let mut gaps = [0.0f64; hat_air::POINTS];
                self.shell.rim_gaps(&mut gaps);
                let cav = self.shell.cavity_gap();
                if cav > 0.05 {
                    self.hat_air.reset();
                    continue;
                }
                let mut air = [0.0f32; STEP];
                self.hat_air.process(&gaps, cav, &mut air[..n], HAT_AIR_LEVEL);
                for i in 0..n {
                    out_l[bb + i] += air[i];
                    out_r[bb + i] += air[i];
                }
            }
        } else {
            if self.grip_target > 0.0 || self.grip > 0.0 {
                self.grip += (self.grip_target - self.grip) * (1.0 - (-(count as f64) / (GRIP_TAU * self.sample_rate)).exp());
                self.shell.set_grip(self.grip);
            }
            self.shell.process(out_l, out_r);
        }
        let gain = PA_TO_OUT as f32 * level;
        let choke_per_sample = (-1.0 / (self.sample_rate * HAT_CHOKE_TAU)).exp() as f32;
        for i in 0..count {
            if self.choked {
                self.choke_gain *= choke_per_sample;
            }
            out_l[i] *= gain * self.choke_gain;
            out_r[i] *= gain * self.choke_gain;
        }
        self.age_pos += count as u64;
        let quiet = self.shell.is_quiet(SHELL_QUIET_PA);
        let landing = self.foot_chick && (self.age_pos as f64) < 0.1 * self.sample_rate;
        if (quiet && !landing) || (self.choked && self.choke_gain < 1.0e-4) {
            self.playing = false;
        }
    }

    // ---- MIDI and process ----

    /// A hand grabs this voice's cymbal (a choke): its edge is damped until it is struck again.
    /// Other drums with a choke group stop as the hats' and triangle's do.
    pub fn choke(&mut self) {
        if !self.playing && !self.pending_trigger {
            return;
        }
        if is_cymbal(self.drum) && !is_hi_hat(self.drum) {
            self.grip_target = GRIP_DAMPING;
        } else if self.choke_group != NO_CHOKE_GROUP {
            self.choked = true;
        }
    }

    /// Note-on (velocity 16-bit, > 0): assign the drum and claim its choke group; the strike starts
    /// at the next process call.
    pub fn note_on(&mut self, note: u8, velocity16: u16, p: &Params, sh: &mut Shared) {
        self.pending_note = note;
        self.pending_vel = velocity16 as f32 / 65535.0;
        self.drum = drum_for_note(self.pending_note, p.get_int(Param::KeyMap));
        if self.drum == Drum::Snare2 {
            let rk = p.get(Param::RimKey).round() as i32;
            if rk == 1 {
                self.drum = Drum::SnareCross;
            } else if rk == 2 {
                self.drum = Drum::SnareRimClick;
            }
        }
        if self.drum == Drum::None {
            self.pending_trigger = false;
            self.playing = false;
            return;
        }
        self.pending_trigger = true;
        self.choke_group = choke_group_for_drum(self.drum);
        self.choked = false;
        self.foot_chick = false;
        sh.key_map = p.get_int(Param::KeyMap);
        sh.sample_rate = self.sample_rate;
        if sh.foot_pending && is_hi_hat(self.drum) {
            self.foot_chick = true;
            self.pedal = sh.foot_from;
            self.pedal_mid = self.pedal;
            sh.foot_pending = false;
        }
        if self.choke_group != NO_CHOKE_GROUP {
            self.owned_choke_gen = sh.trigger_choke(self.choke_group);
        }
    }

    /// One block (ProcessDrumKitModule): overwrites out.
    pub fn process(&mut self, p: &Params, sh: &mut Shared, out_l: &mut [f32], out_r: &mut [f32]) {
        let count = out_l.len();
        let level = p.get(Param::Level);
        if self.pending_trigger {
            self.pending_trigger = false;
            self.playing = true;
            self.age_pos = 0;
            self.vel_amp = (self.pending_vel * (1.0 + HIT_VEL_JITTER * lcg_bipolar(&mut self.rng))).clamp(0.0, 1.0);
            self.pos_jitter = HIT_POS_JITTER * lcg_bipolar(&mut self.rng);
            self.kick_beater = p.get(Param::KickBeater);
            self.reset_dsp();
            if self.drum != self.bank_drum {
                self.bank.reset();
                self.wire_bank.reset();
                self.wires.reset();
                self.shell.reset();
                self.shell_ring.reset();
                self.hoop_ring.reset();
                self.stick_modes.reset();
                self.bank_drum = self.drum;
            }
            self.start_strike();
            if is_kick(self.drum) {
                self.simulate_beater(p);
            }
            if is_cymbal(self.drum) {
                self.strike_cymbal(p, sh);
            }
        }
        if self.choke_group != NO_CHOKE_GROUP && sh.is_choked(self.choke_group, self.owned_choke_gen) {
            self.choked = true;
        }
        let d = self.drum;
        if self.playing && is_kick(d) {
            self.render_kick(p, level, out_l, out_r);
        } else if self.playing && is_snare(d) {
            self.render_snare(p, level, out_l, out_r);
        } else if self.playing && is_tom(d) {
            self.render_tom(p, level, out_l, out_r);
        } else if self.playing && is_cymbal(d) {
            self.render_cymbal(p, sh, level, out_l, out_r);
        } else if self.playing && is_hand_drum(d) {
            self.render_hand_drum(p, level, out_l, out_r);
        } else if self.playing && is_perc(d) {
            self.render_perc(p, level, out_l, out_r);
        } else {
            out_l.fill(0.0);
            out_r.fill(0.0);
        }
        if self.playing && (is_kick(d) || is_snare(d) || is_tom(d)) {
            let g = self.phys_gain;
            for i in 0..count {
                out_l[i] *= g;
                out_r[i] *= g;
            }
        }
        if self.playing || self.drum != Drum::None {
            sh.add_source(super::shared::couple_source_of(self.drum), out_l, out_r, if level > 0.0 { 1.0 / level } else { 0.0 });
        }
    }
}
