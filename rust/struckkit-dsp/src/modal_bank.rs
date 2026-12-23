//! A bank of two-pole resonators, one per mode, energy-normalised (port of ModalBank.cpp).

use std::f64::consts::PI;

pub const MAX_MODES: usize = 64;
const LN1000: f64 = 6.907755278982137;
const DENORMAL_FLOOR: f32 = 1e-20;
const NYQUIST_MARGIN: f64 = 0.98;
const MAX_POLE_RADIUS: f64 = 0.9999995;

/// A mode: frequency ratio to the fundamental, amplitude, and T60 factor.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct ModalMode {
    pub ratio: f32,
    pub amp: f32,
    pub damp: f32,
}

#[derive(Clone, Debug)]
pub struct ModalBank {
    a1: [f32; MAX_MODES],
    a2: [f32; MAX_MODES],
    gain: [f32; MAX_MODES],
    y1: [f32; MAX_MODES],
    y2: [f32; MAX_MODES],
    pan_l: [f32; MAX_MODES],
    pan_r: [f32; MAX_MODES],
    material: [ModalMode; MAX_MODES],
    material_count: usize,
    sample_rate: f64,
    fundamental: f32,
    mode_count: usize,
    requested_modes: usize,
    stretch: f32,
    decay_t60: f32,
    damp_tilt: f32,
    brightness: f32,
    bell_amount: f32,
    bell_centre: f32,
    bell_width: f32,
    strike_pos: f32,
    spread: f32,
    position_weighting: bool,
    dirty: bool,
}

impl Default for ModalBank {
    fn default() -> Self {
        ModalBank {
            a1: [0.0; MAX_MODES],
            a2: [0.0; MAX_MODES],
            gain: [0.0; MAX_MODES],
            y1: [0.0; MAX_MODES],
            y2: [0.0; MAX_MODES],
            pan_l: [0.0; MAX_MODES],
            pan_r: [0.0; MAX_MODES],
            material: [ModalMode::default(); MAX_MODES],
            material_count: 0,
            sample_rate: 44100.0,
            fundamental: 220.0,
            mode_count: 0,
            requested_modes: MAX_MODES,
            stretch: 0.0,
            decay_t60: 1.0,
            damp_tilt: 0.9,
            brightness: 0.0,
            bell_amount: 0.0,
            bell_centre: 2.0,
            bell_width: 0.4,
            strike_pos: 0.25,
            spread: 0.0,
            position_weighting: true,
            dirty: true,
        }
    }
}

macro_rules! setter {
    ($name:ident, $field:ident, $lo:expr, $hi:expr) => {
        pub fn $name(&mut self, v: f32) {
            let v = v.clamp($lo, $hi);
            if v != self.$field {
                self.$field = v;
                self.dirty = true;
            }
        }
    };
}

impl ModalBank {
    pub fn set_sample_rate(&mut self, sr: f64) {
        if sr <= 0.0 || sr == self.sample_rate {
            return;
        }
        self.sample_rate = sr;
        self.reset();
        self.dirty = true;
    }

    /// Flush the resonators' state.
    pub fn reset(&mut self) {
        self.y1 = [0.0; MAX_MODES];
        self.y2 = [0.0; MAX_MODES];
    }

    pub fn invalidate(&mut self) {
        self.dirty = true;
    }

    /// The modes (copied; the bank recomputes when they change).
    pub fn set_material(&mut self, modes: &[ModalMode]) {
        let n = modes.len().min(MAX_MODES);
        if n != self.material_count || self.material[..n] != modes[..n] {
            self.material[..n].copy_from_slice(&modes[..n]);
            self.material_count = n;
            self.dirty = true;
        }
    }

    pub fn set_fundamental(&mut self, hz: f32) {
        let hz = hz.clamp(0.1, 20000.0);
        if hz != self.fundamental {
            self.fundamental = hz;
            self.dirty = true;
        }
    }

    pub fn set_mode_count(&mut self, n: usize) {
        let n = n.clamp(1, MAX_MODES);
        if n != self.requested_modes {
            self.requested_modes = n;
            self.dirty = true;
        }
    }

    setter!(set_stretch, stretch, -0.5, 1.0);
    setter!(set_decay_t60, decay_t60, 0.01, 60.0);
    setter!(set_damp_tilt, damp_tilt, 0.0, 3.0);
    setter!(set_brightness, brightness, -1.0, 1.0);
    setter!(set_strike_position, strike_pos, 0.0, 1.0);
    setter!(set_spread, spread, 0.0, 1.0);
    setter!(set_damp_bell_amount, bell_amount, -4.0, 4.0);
    setter!(set_damp_bell_centre, bell_centre, 0.0, 7.0);
    setter!(set_damp_bell_width, bell_width, 0.1, 4.0);

    pub fn set_position_weighting(&mut self, on: bool) {
        if on != self.position_weighting {
            self.position_weighting = on;
            self.dirty = true;
        }
    }

    pub fn prepare(&mut self) {
        self.recompute_if_dirty();
    }

    pub fn active_modes(&self) -> usize {
        self.mode_count
    }

    pub fn mode_frequency(&self, i: usize) -> f32 {
        if i >= self.mode_count {
            return 0.0;
        }
        let ratio = (self.material[i].ratio as f64).powf(1.0 + self.stretch as f64);
        (self.fundamental as f64 * ratio) as f32
    }

    pub fn mode_t60(&self, i: usize) -> f32 {
        if i >= self.mode_count {
            return 0.0;
        }
        let r = (-(self.a2[i] as f64)).max(0.0).sqrt();
        if r <= 0.0 || r >= 1.0 {
            return 0.0;
        }
        (-LN1000 / (r.ln() * self.sample_rate)) as f32
    }

    fn recompute_if_dirty(&mut self) {
        if !self.dirty {
            return;
        }
        self.dirty = false;
        let old_count = self.mode_count;
        let old_a1 = self.a1;
        let old_a2 = self.a2;
        if self.material_count == 0 {
            self.mode_count = 0;
            return;
        }
        self.mode_count = self.requested_modes.min(self.material_count);
        let fs = self.sample_rate;
        let nyquist = 0.5 * fs * NYQUIST_MARGIN;
        let stretch = 1.0 + self.stretch as f64;
        let mut amps = [0.0f32; MAX_MODES];
        let mut energy = 0.0f64;
        for i in 0..self.mode_count {
            let m = self.material[i];
            let ratio = (m.ratio as f64).powf(stretch);
            let freq = self.fundamental as f64 * ratio;
            if freq >= nyquist || freq <= 0.0 {
                self.a1[i] = 0.0;
                self.a2[i] = 0.0;
                self.gain[i] = 0.0;
                amps[i] = 0.0;
                continue;
            }
            let w = 2.0 * PI * freq / fs;
            let mut t60 = self.decay_t60 as f64 * m.damp as f64 * ratio.powf(-(self.damp_tilt as f64));
            if self.bell_amount != 0.0 {
                let oct = ratio.log2();
                let d = (oct - self.bell_centre as f64) / (self.bell_width as f64).max(1.0e-3);
                let g = (-0.5 * d * d).exp();
                t60 *= 2f64.powf(self.bell_amount as f64 * g);
            }
            let t60 = t60.max(1.0e-4);
            let r = (-LN1000 / (t60 * fs)).exp().min(MAX_POLE_RADIUS);
            self.a1[i] = (2.0 * r * w.cos()) as f32;
            self.a2[i] = (-r * r) as f32;
            let pos_gain = if self.position_weighting { (PI * ratio * self.strike_pos as f64).sin().abs() } else { 1.0 };
            let tilt = ratio.powf(0.5 * self.brightness as f64);
            let a = m.amp as f64 * pos_gain * tilt;
            amps[i] = a as f32;
            energy += a * a;
        }
        for i in 0..old_count.min(self.mode_count) {
            self.retune_state(i, old_a1[i], old_a2[i]);
        }
        let norm = if energy > 0.0 { 1.0 / energy.sqrt() } else { 0.0 };
        for i in 0..self.mode_count {
            if self.gain[i] == 0.0 && self.a1[i] == 0.0 && self.a2[i] == 0.0 {
                continue;
            }
            let freq = self.mode_frequency(i) as f64;
            let w = 2.0 * PI * freq / self.sample_rate;
            self.gain[i] = (amps[i] as f64 * norm * w.sin()) as f32;
            let t = if self.mode_count > 1 { i as f32 / (self.mode_count - 1) as f32 } else { 0.5 };
            let pos = 0.5 + (t - 0.5) * self.spread;
            let ang = pos * std::f32::consts::PI * 0.5;
            self.pan_l[i] = ang.cos();
            self.pan_r[i] = ang.sin();
        }
    }

    /// A mode retuned while ringing: keep its amplitude and phase (no click).
    fn retune_state(&mut self, i: usize, old_a1: f32, old_a2: f32) {
        if self.y1[i] == 0.0 && self.y2[i] == 0.0 {
            return;
        }
        if old_a2 >= 0.0 || self.a2[i] >= 0.0 {
            return;
        }
        let r_old = (-(old_a2 as f64)).sqrt();
        let r_new = (-(self.a2[i] as f64)).sqrt();
        let c_old = old_a1 as f64 / (2.0 * r_old);
        let c_new = self.a1[i] as f64 / (2.0 * r_new);
        let s_old = (1.0 - c_old * c_old).max(0.0).sqrt();
        let s_new = (1.0 - c_new * c_new).max(0.0).sqrt();
        if s_old < 1.0e-6 {
            return;
        }
        let y1 = self.y1[i] as f64;
        let a_cos = (y1 * c_old - r_old * self.y2[i] as f64) / s_old;
        self.y2[i] = ((y1 * c_new - a_cos * s_new) / r_new) as f32;
    }

    /// Excitation in (None: silence), stereo out (overwritten).
    pub fn process_block(&mut self, excitation: Option<&[f32]>, out_l: &mut [f32], out_r: &mut [f32]) {
        self.recompute_if_dirty();
        let n = out_l.len();
        if self.mode_count == 0 {
            out_l.fill(0.0);
            out_r.fill(0.0);
            return;
        }
        let modes = self.mode_count;
        for s in 0..n {
            let x = excitation.map_or(0.0, |e| e[s]);
            let (mut acc_l, mut acc_r) = (0.0f32, 0.0f32);
            for i in 0..modes {
                let y = self.gain[i] * x + self.a1[i] * self.y1[i] + self.a2[i] * self.y2[i];
                self.y2[i] = self.y1[i];
                self.y1[i] = y;
                acc_l += y * self.pan_l[i];
                acc_r += y * self.pan_r[i];
            }
            out_l[s] = acc_l;
            out_r[s] = acc_r;
        }
        for i in 0..self.mode_count {
            if self.y1[i].abs() < DENORMAL_FLOOR {
                self.y1[i] = 0.0;
            }
            if self.y2[i].abs() < DENORMAL_FLOOR {
                self.y2[i] = 0.0;
            }
        }
    }

    pub fn is_silent(&self, threshold: f32) -> bool {
        (0..self.mode_count).all(|i| self.y1[i].abs() <= threshold && self.y2[i].abs() <= threshold)
    }
}
