//! The drum kit as one instrument: voices, the kit's shared state, and the output stage (port of
//! DrumKitModule.cpp with the plugin's VoiceManager and Final module around it).
//!
//! ```no_run
//! use struckkit_dsp::kit::Instrument;
//! let mut kit = Instrument::new(48000.0);
//! kit.p.set_key("keyMap", 1.0);           // General MIDI keys (Instrument::new's default)
//! kit.note_on(38, 100);                   // a snare
//! let (mut l, mut r) = (vec![0.0; 512], vec![0.0; 512]);
//! kit.process(&mut l, &mut r);
//! ```
//!
//! Output is the plugin's: pressure at 1 m, 150 Pa = 1.0, through the per-voice output stage (DC
//! block, level 0.7, M/S spread 0.7, a hard ceiling at 1). Nothing allocates after `new`.

pub mod params;
mod shared;
mod voice;

pub use params::{Param, Params, PARAM_INFO};
pub use voice::{drum_for_note_gm, Drum};
use shared::{Shared, MAX_BLOCK};
use voice::DrumVoice;

/// Voices (the plugin's default polyphony).
pub const VOICES: usize = 16;
/// The longest block processed in one pass (longer calls are split).
pub const BLOCK: usize = 512;
const MIN_SILENT_FRAMES: u32 = 256;
const FINAL_LEVEL: f32 = 0.7;
const FINAL_SPREAD: f32 = 0.7;
const FINAL_CLIP: f32 = 1.0;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum State {
    Inactive,
    /// struck, its note held (no note-off yet)
    Active,
    /// its note let go: it retires once silent
    Deactivating,
    Stealing,
}

/// The plugin's Final module, per voice: DC block, level, M/S spread, ceiling.
#[derive(Clone, Copy, Default)]
struct Final {
    x1l: f32,
    y1l: f32,
    x1r: f32,
    y1r: f32,
    dc_r: f32,
}

impl Final {
    fn set_sample_rate(&mut self, sr: f64) {
        let sr = if sr <= 0.0 { 48000.0 } else { sr };
        self.dc_r = (-2.0 * std::f64::consts::PI * 10.0f32 as f64 / sr).exp() as f32;
    }
    fn process(&mut self, l: &mut [f32], r: &mut [f32]) {
        for i in 0..l.len() {
            let (x_l, x_r) = (l[i], r[i]);
            let y_l = (x_l - self.x1l) + self.dc_r * self.y1l;
            let y_r = (x_r - self.x1r) + self.dc_r * self.y1r;
            self.x1l = x_l;
            self.y1l = y_l;
            self.x1r = x_r;
            self.y1r = y_r;
            let (lv, rv) = (y_l * FINAL_LEVEL, y_r * FINAL_LEVEL);
            let m = 0.5 * (lv + rv);
            let s = 0.5 * (lv - rv) * FINAL_SPREAD;
            l[i] = (m + s).clamp(-FINAL_CLIP, FINAL_CLIP);
            r[i] = (m - s).clamp(-FINAL_CLIP, FINAL_CLIP);
        }
    }
}

impl Slot {
    fn can_be_stolen(&self) -> bool {
        matches!(self.state, State::Active | State::Deactivating)
    }
}

struct Slot {
    dsp: DrumVoice,
    state: State,
    note: Option<u8>,
    deferred: Option<(u8, u16)>,
    silent_frames: u32,
    peak_hold: f32,
    duck: f32,
    duck_per_sample: f32,
    out: Final,
    l: Vec<f32>,
    r: Vec<f32>,
}

pub struct Instrument {
    pub p: Params,
    pub sr: f32,
    shared: Shared,
    slots: Vec<Slot>,
}

fn rms_silent(l: &[f32], r: &[f32]) -> bool {
    let (mut sl, mut sr) = (0.0f32, 0.0f32);
    for i in 0..l.len() {
        sl += l[i] * l[i];
        sr += r[i] * r[i];
    }
    let n = l.len() as f32;
    ((sl / n).sqrt() + (sr / n).sqrt()) < 1e-5
}

impl Instrument {
    /// A kit at this sample rate, General MIDI keys.
    pub fn new(sample_rate: f32) -> Box<Instrument> {
        let mut inst = Box::new(Instrument { p: Params::default(), sr: sample_rate, shared: Shared::default(), slots: Vec::with_capacity(VOICES) });
        inst.p.set(Param::KeyMap, 1.0);
        for _ in 0..VOICES {
            let mut out = Final::default();
            out.set_sample_rate(sample_rate as f64);
            inst.slots.push(Slot {
                dsp: DrumVoice::new(sample_rate as f64),
                state: State::Inactive,
                note: None,
                deferred: None,
                silent_frames: 0,
                peak_hold: 0.0,
                duck: 0.0,
                duck_per_sample: (1.0 / (sample_rate as f64 * 0.005)) as f32,
                out,
                l: vec![0.0; MAX_BLOCK],
                r: vec![0.0; MAX_BLOCK],
            });
        }
        inst
    }

    /// Rebuild for a new rate (silences everything). Allocates: not on the audio thread.
    pub fn set_sample_rate(&mut self, sample_rate: f32) {
        let p = self.p.clone();
        *self = *Instrument::new(sample_rate);
        self.p = p;
    }

    /// The plugin's StruckKit key map instead of General MIDI's.
    pub fn use_struckkit_keys(&mut self) {
        self.p.set(Param::KeyMap, 0.0);
    }

    /// A hit: key (MIDI note), velocity 1..127 (0 is ignored).
    pub fn note_on(&mut self, key: i32, velocity: i32) {
        if !(0..128).contains(&key) || velocity <= 0 {
            return;
        }
        self.note_on16(key as u8, ((velocity.min(127) as u32 * 65535 + 63) / 127) as u16);
    }

    /// A hit with a 16-bit (MIDI 2.0) velocity.
    pub fn note_on16(&mut self, note: u8, vel16: u16) {
        if vel16 == 0 {
            return;
        }
        // the voice ringing this note takes the new stroke on its motion
        let mut idx = self.slots.iter().position(|s| s.can_be_stolen() && s.note == Some(note));
        let active = self.slots.iter().filter(|s| s.state != State::Inactive).count();
        if idx.is_none() && active < VOICES {
            idx = self.slots.iter().position(|s| s.note.is_none() || s.note == Some(note) || s.deferred.map(|d| d.0) == Some(note));
        }
        if let Some(i) = idx {
            let s = &mut self.slots[i];
            if s.state == State::Stealing {
                s.deferred = Some((note, vel16));
                return;
            }
            s.state = State::Active;
            s.note = Some(note);
            s.silent_frames = 0;
            s.dsp.note_on(note, vel16, &self.p, &mut self.shared);
            return;
        }
        // steal the quietest
        let mut best: Option<usize> = None;
        for (i, s) in self.slots.iter().enumerate() {
            if !s.can_be_stolen() {
                continue;
            }
            if best.map_or(true, |b| s.peak_hold < self.slots[b].peak_hold) {
                best = Some(i);
            }
        }
        if let Some(i) = best {
            let s = &mut self.slots[i];
            s.state = State::Stealing;
            s.deferred = Some((note, vel16));
            s.duck = 1.0;
        }
    }

    /// A note let go. A drum rings on regardless; its voice retires once it is silent. (A voice
    /// whose note is never let go retires too, once its drum has stopped.)
    pub fn note_off(&mut self, key: i32) {
        for s in self.slots.iter_mut() {
            if s.state == State::Active && s.note.map(|n| n as i32) == Some(key) {
                s.state = State::Deactivating;
            }
        }
    }

    /// A controller, value 0..1. CC 4 is the hi-hat pedal (0 open, 1 closed); 120 / 123 silence.
    pub fn cc(&mut self, number: i32, value: f32) {
        if number == 120 || number == 123 {
            self.all_notes_off();
            return;
        }
        if !(0..128).contains(&number) {
            return;
        }
        if let Some((note, vel)) = self.shared.control_change(number as u8, value.clamp(0.0, 1.0)) {
            self.note_on16(note, vel);
        }
    }

    /// Silence everything at once.
    pub fn all_notes_off(&mut self) {
        for s in self.slots.iter_mut() {
            s.state = State::Inactive;
            s.note = None;
            s.deferred = None;
            s.peak_hold = 0.0;
            s.dsp.reset();
        }
        self.shared.reset();
    }

    /// Render (overwrites both channels; any length).
    pub fn process(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        let n = out_l.len().min(out_r.len());
        let mut at = 0;
        while at < n {
            let m = BLOCK.min(n - at);
            self.process_block(&mut out_l[at..at + m], &mut out_r[at..at + m]);
            at += m;
        }
    }

    fn process_block(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        let n = out_l.len();
        out_l.fill(0.0);
        out_r.fill(0.0);
        self.shared.begin_block(n);
        let sr = self.sr as f64;
        for i in 0..self.slots.len() {
            let s = &mut self.slots[i];
            if s.state == State::Inactive {
                continue;
            }
            let (l, r) = (&mut s.l[..n], &mut s.r[..n]);
            s.dsp.process(&self.p, &mut self.shared, l, r);
            s.out.process(l, r);
            let mut pk = 0.0f32;
            for k in 0..n {
                pk = pk.max(l[k].abs().max(r[k].abs()));
            }
            s.peak_hold = pk.max(s.peak_hold * (-(n as f64) / (0.12 * sr)).exp() as f32);
            match s.state {
                State::Active | State::Deactivating => {
                    let may_retire = s.state == State::Deactivating || !s.dsp.playing;
                    if !may_retire || !rms_silent(l, r) {
                        s.silent_frames = 0;
                    } else {
                        s.silent_frames += n as u32;
                        if s.silent_frames >= MIN_SILENT_FRAMES {
                            s.silent_frames = 0;
                            s.state = State::Inactive;
                            s.note = None;
                            continue;
                        }
                    }
                    for k in 0..n {
                        out_l[k] += l[k];
                        out_r[k] += r[k];
                    }
                }
                State::Stealing => {
                    for k in 0..n {
                        s.duck -= s.duck_per_sample;
                        if s.duck <= 0.0 {
                            s.duck = 0.0;
                            break;
                        }
                        out_l[k] += l[k] * s.duck;
                        out_r[k] += r[k] * s.duck;
                    }
                    if s.duck <= 0.0 {
                        if let Some((note, vel)) = s.deferred.take() {
                            s.state = State::Active;
                            s.note = Some(note);
                            s.silent_frames = 0;
                            s.dsp.note_on(note, vel, &self.p, &mut self.shared);
                        } else {
                            s.state = State::Inactive;
                            s.note = None;
                        }
                    }
                }
                State::Inactive => {}
            }
        }
    }

    /// Voices sounding now.
    pub fn active_voices(&self) -> usize {
        self.slots.iter().filter(|s| s.state != State::Inactive).count()
    }
}
