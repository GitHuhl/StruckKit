//! State every voice of the kit shares (port of DrumKitShared and ChokeGroupState): the choke
//! groups, the hi-hat pedal, and the coupling between the drums (the resting drums and the snare's
//! wires driven by the others' sound).

use super::params::{Param, Params};
use super::voice::*;
use crate::membrane::{self, CoupledMode};
use crate::shell_cymbal::Prepared;
use crate::snare_wires::SnareWires;
use std::f64::consts::PI;

const MAX_CHOKE_GROUPS: usize = 16;

pub(crate) const SRC_KICK: usize = 0;
pub(crate) const SRC_SNARE: usize = 1;
pub(crate) const SRC_TOM: usize = 2;
pub(crate) const SRC_OTHER: usize = 5;
const SOURCES: usize = 6;
pub(crate) const RECEIVERS: usize = 5;
const COUPLE_AIR: f32 = 1.0;
const COUPLE_KICK_MOUNT: f32 = 1.6;
const COUPLE_CYMBALS: f32 = 0.3;
const COUPLE_DRIVE: f64 = 6.0e-6;
const COUPLE_HEAD_OUT: f64 = 0.6;
const COUPLE_WIRE_DRIVE: f64 = 1.0;
const COUPLE_SILENCE: f32 = 1.0e-7;
const RING: usize = 8192;
pub const MAX_BLOCK: usize = 4096;
const OWN_SRC: [usize; RECEIVERS] = [SRC_SNARE, SRC_TOM, SRC_TOM + 1, SRC_TOM + 2, SRC_KICK];

pub(crate) fn couple_source_of(d: Drum) -> usize {
    match d {
        Drum::Kick | Drum::Kick2 => SRC_KICK,
        Drum::Snare | Drum::Snare2 | Drum::SnareCross | Drum::SnareRimClick => SRC_SNARE,
        Drum::TomLow => SRC_TOM,
        Drum::TomMid => SRC_TOM + 1,
        Drum::TomHigh => SRC_TOM + 2,
        _ => SRC_OTHER,
    }
}

#[derive(Clone, Copy, Default)]
struct Receiver {
    a1: [f64; 2],
    a2: [f64; 2],
    c: [f64; 2],
    b: [f64; 2],
    s: [f64; 2],
    x1: [f64; 2],
    x0: [f64; 2],
}

pub struct Shared {
    /// every cymbal setup's tables, built by `prepare` (never on the audio thread)
    pub(crate) cymbals: Vec<Prepared>,
    generations: [u64; MAX_CHOKE_GROUPS],
    bus: Vec<Vec<f32>>,
    write_head: usize,
    block_start: usize,
    frames: usize,
    delay: usize,
    pub(crate) block: u64,
    pub(crate) couple_out: Vec<Vec<f32>>,
    rx: [Receiver; RECEIVERS],
    wires: SnareWires,
    pub(crate) sample_rate: f64,
    wires_rate: f64,
    drive_buf: Vec<f32>,
    src_buf: Vec<Vec<f32>>,
    reso_buf: Vec<f32>,
    pub(crate) pedal_seen: bool,
    pub(crate) pedal_target: f64,
    pub(crate) pedal_now: f64,
    pub(crate) hat_live_block: u64,
    pub(crate) foot_pending: bool,
    pub(crate) foot_from: f64,
    pub(crate) key_map: i32,
}

impl Default for Shared {
    fn default() -> Self {
        Shared {
            cymbals: Vec::new(),
            generations: [0; MAX_CHOKE_GROUPS],
            bus: vec![vec![0.0; RING]; SOURCES],
            write_head: 0,
            block_start: 0,
            frames: 0,
            delay: 0,
            block: 0,
            couple_out: vec![vec![0.0; MAX_BLOCK]; RECEIVERS],
            rx: [Receiver::default(); RECEIVERS],
            wires: SnareWires::default(),
            sample_rate: 0.0,
            wires_rate: 0.0,
            drive_buf: vec![0.0; MAX_BLOCK],
            src_buf: vec![vec![0.0; MAX_BLOCK]; SOURCES],
            reso_buf: vec![0.0; MAX_BLOCK],
            pedal_seen: false,
            pedal_target: 0.0,
            pedal_now: 0.0,
            hat_live_block: 0,
            foot_pending: false,
            foot_from: 0.0,
            key_map: 0,
        }
    }
}

impl Shared {
    /// The cymbal setups whose tables no longer match the knobs (or the rate).
    pub(crate) fn stale_cymbals(&self, p: &Params, sr: f64) -> bool {
        self.cymbals.len() != CYMBAL_KINDS || (0..CYMBAL_KINDS).any(|k| !self.cymbals[k].matches(&cymbal_config(p, k), sr))
    }
    /// Build the tables of every setup that needs them (allocates: not real time).
    pub(crate) fn prepare_cymbals(&mut self, p: &Params, sr: f64) {
        if self.cymbals.len() != CYMBAL_KINDS {
            self.cymbals = (0..CYMBAL_KINDS).map(|k| Prepared::build(&cymbal_config(p, k), sr)).collect();
            return;
        }
        for k in 0..CYMBAL_KINDS {
            let c = cymbal_config(p, k);
            if !self.cymbals[k].matches(&c, sr) {
                self.cymbals[k] = Prepared::build(&c, sr);
            }
        }
    }

    pub fn reset(&mut self) {
        self.generations = [0; MAX_CHOKE_GROUPS];
        for b in self.bus.iter_mut() {
            b.fill(0.0);
        }
        self.rx = [Receiver::default(); RECEIVERS];
        self.wires.reset();
    }

    pub(crate) fn trigger_choke(&mut self, group: u32) -> u64 {
        if group == 0 || group as usize >= MAX_CHOKE_GROUPS {
            return 0;
        }
        self.generations[group as usize] += 1;
        self.generations[group as usize]
    }
    pub(crate) fn is_choked(&self, group: u32, owned: u64) -> bool {
        let g = if group == 0 || group as usize >= MAX_CHOKE_GROUPS { 0 } else { self.generations[group as usize] };
        g > owned
    }

    /// A controller (value 0..1). Returns the note to start (with its 16-bit velocity) when the
    /// hi-hat pedal closing with nothing ringing makes a foot chick.
    pub fn control_change(&mut self, cc: u8, value: f32) -> Option<(u8, u16)> {
        if cc != 4 {
            return None;
        }
        let prev = if self.pedal_seen { self.pedal_target } else { value as f64 };
        if !self.pedal_seen {
            self.pedal_seen = true;
            self.pedal_now = value as f64;
        }
        self.pedal_target = value as f64;
        if hat_gap_for_pedal(prev) > PEDAL_CHICK_MM && hat_gap_for_pedal(value as f64) <= PEDAL_CHICK_MM && self.block > self.hat_live_block + 1 {
            self.foot_pending = true;
            self.foot_from = prev;
            let note = if self.key_map == KEY_MAP_GM { 44 } else { 70 };
            return Some((note, 0x8000));
        }
        None
    }

    /// Once per block, before any voice.
    pub fn begin_block(&mut self, n: usize) {
        let sr = if self.sample_rate > 0.0 { self.sample_rate } else { 48000.0 };
        self.pedal_now = self.pedal_target + (self.pedal_now - self.pedal_target) * (-(n as f64) / (PEDAL_TAU * sr)).exp();
        let n = n.min(MAX_BLOCK);
        self.block_start = self.write_head;
        self.frames = n;
        self.delay = self.delay.max(n);
        for b in self.bus.iter_mut() {
            for i in 0..n {
                b[(self.block_start + i) % RING] = 0.0;
            }
        }
        self.write_head = (self.write_head + n) % RING;
        self.block += 1;
    }

    pub(crate) fn add_source(&mut self, src: usize, l: &[f32], r: &[f32], inv_level: f32) {
        let n = l.len().min(self.frames);
        let b = &mut self.bus[src];
        for i in 0..n {
            b[(self.block_start + i) % RING] += 0.5 * (l[i] + r[i]) * inv_level;
        }
    }

    fn delayed(&self, src: usize, i: usize) -> f32 {
        self.bus[src][(self.block_start + RING - self.delay + i) % RING]
    }

    fn tune_receivers(&mut self, p: &Params) {
        let sr = self.sample_rate;
        let mut t60 = [0.0f64; 2];
        {
            let hd = head_type(p);
            let f0 = map_exp(p.get(Param::SnareTune), 150.0, 300.0) * hd.f_mul;
            let t = map_exp(p.get(Param::SnareRing), 0.12, 1.5) * hd.t60_mul;
            let wd = snare_wire_damping(p.get(Param::SnareTension) as f64);
            let pair = membrane::couple_heads(snare_reso_ratio(p), 0.6, 0.5);
            for i in 0..2 {
                t60[i] = t * 0.7 / (1.0 + wd * 0.6 * pair[i].s * pair[i].s) * pair[i].ratio.powf(-(0.8f32 as f64));
            }
            set_receiver(&mut self.rx[0], sr, f0, &pair, &t60);
        }
        let toms = [Drum::TomLow, Drum::TomMid, Drum::TomHigh];
        for k in 0..3 {
            let size = tom_size(toms[k]);
            let c = map_exp(p.get(Param::TomTune), TOM_WAVE_SPEED_LO, TOM_WAVE_SPEED_HI) * size.tension_offset;
            let hd = head_type(p);
            let f0 = 2.40483 * c / (2.0 * PI * size.radius_inch * 0.0254) * hd.f_mul;
            let t = map_exp(p.get(Param::TomRing), 0.25, 2.5) * size.ring_scale * hd.t60_mul;
            let reso = map_exp(p.get(Param::TomReso), 0.75, 1.5);
            let pair = membrane::couple_heads(reso, TOM_RESONANT_MASS, size.air_spring);
            for i in 0..2 {
                let share = pair[i].b * pair[i].b + TOM_RESONANT_MASS * pair[i].s * pair[i].s / TOM_RESO_SUSTAIN;
                t60[i] = t / share * TOM_AXISYM_DAMP * pair[i].ratio.powf(-(TOM_DAMP_TILT as f64));
            }
            set_receiver(&mut self.rx[1 + k], sr, f0, &pair, &t60);
        }
        {
            let spec = kick_tuned(p, Drum::Kick);
            let pair = membrane::couple_heads(spec.reso, KICK_RESONANT_MASS, spec.air_spring);
            let damp = [1.0, KICK_PORT_LOSS];
            for i in 0..2 {
                t60[i] = spec.t60 * KICK_AXISYM_DAMP * damp[i] * pair[i].ratio.powf(-(KICK_DAMP_TILT as f64));
            }
            set_receiver(&mut self.rx[4], sr, spec.f0, &pair, &t60);
        }
        self.wires.set_tension(p.get(Param::SnareTension));
        {
            let hd = head_type(p);
            let f0 = map_exp(p.get(Param::SnareTune), 150.0, 300.0) * hd.f_mul;
            let t = map_exp(p.get(Param::SnareRing), 0.12, 1.5) * hd.t60_mul;
            self.wires.set_head(f0 * snare_reso_ratio(p), t * 0.8, 0.8f32 as f64 + hd.tilt_add);
        }
    }

    /// The resting drums for this block, each into its own `couple_out` (mono): a bit set in the
    /// result for each one rendered (0 snare with its wires, 1-3 the low, mid and high toms, 4 kick).
    pub(crate) fn render_coupling(&mut self, p: &Params, voice_sr: f64, level: f32, n: usize) -> u8 {
        let count = n.min(self.frames);
        let mut mask = 0u8;
        if self.wires_rate != voice_sr {
            self.sample_rate = voice_sr;
            self.wires_rate = voice_sr;
            self.wires.set_sample_rate(self.sample_rate);
            self.wires.reset();
        }
        let sympathy = p.get(Param::Sympathy);
        if !(sympathy > 0.0) {
            return 0;
        }
        let mut peak = [0.0f32; SOURCES];
        for q in 0..SOURCES {
            for i in 0..count {
                let v = self.delayed(q, i);
                self.src_buf[q][i] = v;
            }
            for i in 0..count {
                peak[q] = peak[q].max(self.src_buf[q][i].abs());
            }
        }
        let weight = |q: usize, r: usize| -> f32 {
            if q == OWN_SRC[r] {
                return 0.0;
            }
            if q == SRC_OTHER {
                return if r == 0 { COUPLE_CYMBALS } else { 0.0 };
            }
            if q == SRC_KICK && (r == 2 || r == 3) {
                return COUPLE_KICK_MOUNT;
            }
            COUPLE_AIR
        };
        let drive_scale = COUPLE_DRIVE * 2.0 * sympathy as f64;
        let mut any = !self.wires.is_quiet();
        let mut live = [false; RECEIVERS];
        for r in 0..RECEIVERS {
            let rx = &self.rx[r];
            let mut d = 0.0f32;
            for q in 0..SOURCES {
                d += weight(q, r) * peak[q];
            }
            live[r] = d > COUPLE_SILENCE || ((rx.x1[0].abs() + rx.x1[1].abs()) > (COUPLE_SILENCE as f64 * drive_scale));
            any |= live[r];
        }
        if !any {
            return 0;
        }
        self.tune_receivers(p);
        let wires_lv = map_lin(p.get(Param::SnareWires), 0.0, 1.0) as f32;
        let out_g = COUPLE_HEAD_OUT * OUT_SCALE * level as f64;
        for r in 0..RECEIVERS {
            if !live[r] && !(r == 0 && !self.wires.is_quiet()) {
                continue;
            }
            self.drive_buf[..count].fill(0.0);
            for q in 0..SOURCES {
                let g = weight(q, r) * drive_scale as f32;
                if g == 0.0 || peak[q] == 0.0 {
                    continue;
                }
                for i in 0..count {
                    self.drive_buf[i] += g * self.src_buf[q][i];
                }
            }
            let mut reso_peak = 0.0f32;
            mask |= 1 << r;
            let rx = &mut self.rx[r];
            let out = &mut self.couple_out[r];
            for i in 0..count {
                let f = self.drive_buf[i] as f64;
                let (mut vel, mut rs) = (0.0f64, 0.0f64);
                for m in 0..2 {
                    let xn = rx.a1[m] * rx.x1[m] + rx.a2[m] * rx.x0[m] + rx.c[m] * rx.b[m] * f;
                    vel += rx.b[m] * (xn - rx.x1[m]);
                    rs += rx.s[m] * xn;
                    rx.x0[m] = rx.x1[m];
                    rx.x1[m] = xn;
                }
                out[i] = (vel * out_g) as f32;
                self.reso_buf[i] = (rs * COUPLE_WIRE_DRIVE) as f32;
                reso_peak = reso_peak.max(self.reso_buf[i].abs());
            }
            if r == 0 && (reso_peak > 1.0e-4 || !self.wires.is_quiet()) {
                const COUPLE_WIRE_METERS: f64 = 0.0143;
                let wg = wires_lv * PA_TO_OUT as f32 * level;
                for i in 0..count {
                    let w = self.wires.process(self.reso_buf[i] as f64 * COUPLE_WIRE_METERS) * wg;
                    self.couple_out[0][i] += w;
                }
            }
        }
        mask
    }
}

fn set_receiver(r: &mut Receiver, sr: f64, f0: f64, pair: &[CoupledMode; 2], t60: &[f64; 2]) {
    for i in 0..2 {
        let w = 2.0 * PI * (f0 * pair[i].ratio).min(0.45 * sr) / sr;
        let rr = (-LN1000 / (0.01f64.max(t60[i]) * sr)).exp();
        r.a1[i] = 2.0 * rr * w.cos();
        r.a2[i] = -rr * rr;
        r.c[i] = w.sin() / w;
        r.b[i] = pair[i].b;
        r.s[i] = pair[i].s;
    }
}
