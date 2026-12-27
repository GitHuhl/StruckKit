//! The drum kit as one instrument: voices, the kit's shared state, and the output stage (port of
//! DrumKitModule.cpp with the plugin's VoiceManager and Final module around it).
//!
//! ```
//! use struckkit_dsp::kit::{Event, Instrument};
//! let mut kit = Instrument::new(48000.0);          // allocates everything: not on the audio thread
//! let (mut l, mut r) = (vec![0.0; 512], vec![0.0; 512]);
//! let mut src = vec![vec![0.0f32; 512]; kit.source_count()];
//! let mut sources: Vec<&mut [f32]> = src.iter_mut().map(|b| &mut b[..]).collect();
//! kit.render(&[Event::NoteOn { offset: 0, key: 36, velocity: 0.8 },     // kick (General MIDI)
//!              Event::NoteOn { offset: 240, key: 42, velocity: 0.5 }],  // closed hat, 5 ms later
//!            &mut l, &mut r, &mut sources);
//! ```
//!
//! # Outputs
//!
//! [`Instrument::render`] writes the close-mic stereo mix and, into buffers the caller provides,
//! up to [`MAX_SOURCES`] dry mono sources: the kit's [`Piece`]s grouped as [`Instrument::set_source`]
//! sets (the default groups the ten pieces into eight). A source is the piece's own sound, with no
//! panning, room or reverb; the sources add up to the mix's mid, (L + R) / 2 (until a voice
//! reaches the output stage's ceiling at 1.0). The mix keeps the plugin's stereo image (each drum's modes spread across it).
//!
//! Units: 1.0 is [`PASCALS_PER_UNIT`] Pa of sound pressure at 1 m from the piece, at the Level
//! knob's default (1). The kit is calibrated physically: each piece at the loudness it has at 1 m.
//!
//! # Real time
//!
//! After [`Instrument::new`], [`Instrument::render`] (and `process`, `note_on`, `note_off`, `cc`,
//! `all_notes_off`, `p.set` / `set_key`) neither allocate, lock nor do I/O. The exceptions are
//! the cymbals' geometry knobs ([`params::CYMBAL_GEOMETRY_KEYS`]): their modes are tables built
//! ahead of time, so a change to one takes effect at the next [`Instrument::prepare`], which
//! allocates (call it off the audio thread when [`Instrument::needs_prepare`]). Until then those
//! cymbals keep their old geometry. [`Instrument::set_sample_rate`] rebuilds everything.

pub mod params;
mod shared;
mod voice;

pub use params::{Param, Params, PARAM_COUNT, PARAM_INFO};
pub use voice::{drum_for_note_gm, Drum};
use shared::{Shared, MAX_BLOCK, RECEIVERS};
use voice::DrumVoice;

/// Voices (the plugin's default polyphony).
pub const VOICES: usize = 16;
/// The longest block processed in one pass (longer calls are split).
pub const BLOCK: usize = 512;
/// The most dry sources [`Instrument::render`] writes.
pub const MAX_SOURCES: usize = 8;
/// Sound pressure at 1 m (Pa) per unit of output, at Level 1.
pub const PASCALS_PER_UNIT: f32 = 150.0 / FINAL_LEVEL;
const MIN_SILENT_FRAMES: u32 = 256;
const FINAL_LEVEL: f32 = 0.7;
const FINAL_SPREAD: f32 = 0.7;
const FINAL_CLIP: f32 = 1.0;

// ---- pieces ----

/// A piece of the kit: a source of sound in the room.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Piece {
    Kick,
    Snare,
    TomHigh,
    TomMid,
    TomLow,
    HiHat,
    Crash1,
    Crash2,
    Ride,
    /// the china, upturned edge and all
    China,
    /// the hand drums and the small percussion (congas, bongos, timbales, cowbell, claves,
    /// wood blocks, triangle, agogo), set up together in front of the kit
    Percussion,
}
pub const PIECES: usize = 11;

/// Where a piece sits and how big it is, for seating it in a room. Metres, from the kit's centre
/// on the floor (the middle of its footprint, about 0.5 m in front of the drummer's seat): `x`
/// to the drummer's right, `y` away from the drummer (towards an audience in front of the kit),
/// `z` up. A typical right-handed setup, not measurements.
#[derive(Clone, Copy, Debug)]
pub struct PieceInfo {
    /// a stable name (as the source of a sound in a score)
    pub key: &'static str,
    pub name: &'static str,
    /// its diameter (the drums' heads, the cymbals' size; the percussion: the spread of the set)
    pub diameter: f32,
    /// a drum's shell depth (cymbals and the percussion: 0)
    pub depth: f32,
    /// its centre (the struck head, the cymbal's bow)
    pub position: [f32; 3],
}

impl Piece {
    pub const ALL: [Piece; PIECES] = [Piece::Kick, Piece::Snare, Piece::TomHigh, Piece::TomMid, Piece::TomLow, Piece::HiHat, Piece::Crash1, Piece::Crash2, Piece::Ride, Piece::China, Piece::Percussion];

    pub fn index(self) -> usize {
        self as usize
    }

    /// The piece a drum belongs to.
    pub fn of(d: Drum) -> Option<Piece> {
        use Drum::*;
        Some(match d {
            None => return Option::None,
            Kick | Kick2 => Piece::Kick,
            Snare | Snare2 | SnareCross | SnareRimClick => Piece::Snare,
            TomHigh => Piece::TomHigh,
            TomMid => Piece::TomMid,
            TomLow => Piece::TomLow,
            HatOpen | HatHalf | HatClosed => Piece::HiHat,
            Crash1 => Piece::Crash1,
            Crash2 => Piece::Crash2,
            Ride | RideBell => Piece::Ride,
            China => Piece::China,
            _ => Piece::Percussion,
        })
    }

    pub fn info(self) -> &'static PieceInfo {
        &PIECE_INFO[self as usize]
    }
}

const fn pi(key: &'static str, name: &'static str, diameter_inch: f32, depth: f32, position: [f32; 3]) -> PieceInfo {
    PieceInfo { key, name, diameter: diameter_inch * 0.0254, depth, position }
}
/// Every piece's size and place (at the knobs' defaults), in [`Piece`] order.
pub const PIECE_INFO: [PieceInfo; PIECES] = [
    pi("kick", "Kick (22\")", 22.0, 0.40, [0.0, 0.30, 0.28]),
    pi("snare", "Snare (14\")", 14.0, 0.14, [-0.20, -0.15, 0.65]),
    pi("tom_high", "Rack tom, high (10\")", 10.0, 0.20, [-0.15, 0.25, 0.85]),
    pi("tom_mid", "Rack tom, mid (12\")", 12.0, 0.24, [0.15, 0.25, 0.85]),
    pi("tom_low", "Floor tom (16\")", 16.0, 0.41, [0.45, -0.10, 0.55]),
    pi("hihat", "Hi-hat (14\")", 14.0, 0.0, [-0.50, 0.0, 0.95]),
    pi("crash1", "Crash (20\")", 20.0, 0.0, [-0.40, 0.45, 1.35]),
    pi("crash2", "Crash (14\")", 14.0, 0.0, [0.30, 0.55, 1.40]),
    pi("ride", "Ride (21\")", 21.0, 0.0, [0.65, 0.25, 1.10]),
    pi("china", "China (18\")", 18.0, 0.0, [0.75, 0.55, 1.45]),
    pi("percussion", "Percussion", 40.0, 0.0, [0.0, 0.80, 0.95]),
];

/// The default grouping into eight sources: kick, snare, rack toms, floor tom, hi-hat, crashes
/// (and the china), ride, percussion.
pub const DEFAULT_SOURCES: [Option<u8>; PIECES] = [Some(0), Some(1), Some(2), Some(2), Some(3), Some(4), Some(5), Some(5), Some(6), Some(5), Some(7)];

// ---- events ----

/// Something that happens at a sample of a [`Instrument::render`] call.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Event {
    /// A hit: key (General MIDI by default, see the `keyMap` parameter), velocity 0..=1 (0: none).
    NoteOn { offset: u32, key: u8, velocity: f32 },
    /// Its note let go (the drum rings on; its voice is freed once silent).
    NoteOff { offset: u32, key: u8 },
    /// A hand grabs the piece this key plays (a choke): a crash, china or ride is damped at its
    /// edge until struck again; the hats and the triangle stop as their choke groups do.
    Choke { offset: u32, key: u8 },
    /// A controller, value 0..=1: 4 is the hi-hat pedal (0 open, 1 closed); 120 and 123 silence.
    Cc { offset: u32, number: u8, value: f32 },
    /// A parameter set (clamped to its range).
    Param { offset: u32, param: Param, value: f32 },
}

impl Event {
    pub fn offset(&self) -> u32 {
        match *self {
            Event::NoteOn { offset, .. } | Event::NoteOff { offset, .. } | Event::Choke { offset, .. } | Event::Cc { offset, .. } | Event::Param { offset, .. } => offset,
        }
    }
}

// ---- the output stage ----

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
    fn clear(&mut self) {
        let dc_r = self.dc_r;
        *self = Final { dc_r, ..Final::default() };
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
    /// Mono: the DC block and the level.
    fn process_mono(&mut self, x: &mut [f32]) {
        for v in x.iter_mut() {
            let y = (*v - self.x1l) + self.dc_r * self.y1l;
            self.x1l = *v;
            self.y1l = y;
            *v = y * FINAL_LEVEL;
        }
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

impl Slot {
    fn can_be_stolen(&self) -> bool {
        matches!(self.state, State::Active | State::Deactivating)
    }
}

/// The resting drums the others set ringing: their pieces, in the coupling's order.
const RECEIVER_PIECE: [Piece; RECEIVERS] = [Piece::Snare, Piece::TomLow, Piece::TomMid, Piece::TomHigh, Piece::Kick];

pub struct Instrument {
    /// The parameters, by [`Param`] or stable key ([`PARAM_INFO`]); see the module's notes on
    /// the cymbals' geometry.
    pub p: Params,
    pub sr: f32,
    shared: Shared,
    slots: Vec<Slot>,
    routing: [Option<u8>; PIECES],
    couple_final: [Final; RECEIVERS],
    couple_live: bool,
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
    /// A kit at this sample rate, General MIDI keys, the default sources. Allocates (about
    /// 3 MB, and the cymbals' tables, shared between kits with the same cymbals): not on the
    /// audio thread.
    pub fn new(sample_rate: f32) -> Box<Instrument> {
        Instrument::with_params(sample_rate, {
            let mut p = Params::default();
            p.set(Param::KeyMap, 1.0);
            p
        })
    }

    /// A kit with these parameters.
    pub fn with_params(sample_rate: f32, p: Params) -> Box<Instrument> {
        let mut couple_final = [Final::default(); RECEIVERS];
        for f in couple_final.iter_mut() {
            f.set_sample_rate(sample_rate as f64);
        }
        let mut inst = Box::new(Instrument { p, sr: sample_rate, shared: Shared::default(), slots: Vec::with_capacity(VOICES), routing: DEFAULT_SOURCES, couple_final, couple_live: false });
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
        inst.prepare();
        inst
    }

    /// Rebuild for a new rate (silences everything). Allocates: not on the audio thread.
    pub fn set_sample_rate(&mut self, sample_rate: f32) {
        let routing = self.routing;
        *self = *Instrument::with_params(sample_rate, self.p.clone());
        self.routing = routing;
    }

    /// A parameter by its stable key; false if there is none.
    pub fn set_key(&mut self, key: &str, value: f32) -> bool {
        self.p.set_key(key, value)
    }

    /// A cymbal's geometry knob changed since the last [`Self::prepare`].
    pub fn needs_prepare(&self) -> bool {
        self.shared.stale_cymbals(&self.p, self.sr as f64)
    }

    /// Build the cymbals' tables for the current knobs (allocates: not on the audio thread). A
    /// cymbal still ringing with tables that changed stops.
    pub fn prepare(&mut self) {
        self.shared.prepare_cymbals(&self.p, self.sr as f64);
        for s in self.slots.iter_mut() {
            if !self.shared.cymbals.iter().any(|t| s.dsp.uses_tables(t)) {
                s.dsp.release_cymbal();
            }
        }
    }

    // ---- sources ----

    /// Send `piece` to source `source` (< [`MAX_SOURCES`]), or to none.
    pub fn set_source(&mut self, piece: Piece, source: Option<usize>) {
        self.routing[piece as usize] = source.filter(|&s| s < MAX_SOURCES).map(|s| s as u8);
    }

    pub fn source_of(&self, piece: Piece) -> Option<usize> {
        self.routing[piece as usize].map(|s| s as usize)
    }

    /// How many sources the grouping uses (one more than the highest in use).
    pub fn source_count(&self) -> usize {
        self.routing.iter().flatten().map(|&s| s as usize + 1).max().unwrap_or(0)
    }

    /// The pieces in `source`.
    pub fn source_pieces(&self, source: usize) -> impl Iterator<Item = Piece> + '_ {
        Piece::ALL.into_iter().filter(move |p| self.source_of(*p) == Some(source))
    }

    /// Where `source` sits: the middle of its pieces (None if it has none).
    pub fn source_position(&self, source: usize) -> Option<[f32; 3]> {
        let (mut c, mut n) = ([0.0f32; 3], 0);
        for p in self.source_pieces(source) {
            for k in 0..3 {
                c[k] += p.info().position[k];
            }
            n += 1;
        }
        (n > 0).then(|| c.map(|x| x / n as f32))
    }

    // ---- events ----

    /// A hit: key (MIDI note), velocity 1..127 (0 is ignored).
    pub fn note_on(&mut self, key: i32, velocity: i32) {
        if !(0..128).contains(&key) || velocity <= 0 {
            return;
        }
        self.note_on16(key as u8, ((velocity.min(127) as u32 * 65535 + 63) / 127) as u16);
    }

    /// A hit with a 16-bit (MIDI 2.0) velocity.
    pub fn note_on16(&mut self, note: u8, vel16: u16) {
        if vel16 == 0 || note > 127 {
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

    /// A choke: a hand grabs the piece `key` plays (every voice sounding on it, e.g. the ride's
    /// bow and bell together), damping its edge until it is struck again.
    pub fn choke(&mut self, key: i32) {
        if !(0..128).contains(&key) {
            return;
        }
        let Some(piece) = Piece::of(voice::drum_for_note(key as u8, self.p.get_int(Param::KeyMap))) else { return };
        for s in self.slots.iter_mut() {
            if matches!(s.state, State::Active | State::Deactivating) && Piece::of(s.dsp.drum) == Some(piece) {
                s.dsp.choke();
            }
        }
    }

    /// Polyphonic key pressure (aftertouch), 0..1: the electronic kits' choke, a hand squeezing the
    /// cymbal's edge pad. Pressure past half chokes the piece the key plays.
    pub fn key_pressure(&mut self, key: i32, value: f32) {
        if value > 0.5 {
            self.choke(key);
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
            s.out.clear();
        }
        for f in self.couple_final.iter_mut() {
            f.clear();
        }
        self.couple_live = false;
        self.shared.reset();
    }

    fn apply(&mut self, e: &Event) {
        match *e {
            Event::NoteOn { key, velocity, .. } => {
                if velocity > 0.0 {
                    self.note_on16(key, ((velocity.min(1.0) * 65535.0).round() as u16).max(1));
                }
            }
            Event::NoteOff { key, .. } => self.note_off(key as i32),
            Event::Choke { key, .. } => self.choke(key as i32),
            Event::Cc { number, value, .. } => self.cc(number as i32, value),
            Event::Param { param, value, .. } => self.p.set(param, value),
        }
    }

    // ---- rendering ----

    /// Render the stereo mix only (overwrites both channels; any length).
    pub fn process(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        self.render(&[], out_l, out_r, &mut []);
    }

    /// Render `out_l.len()` samples: the stereo close-mic mix into `out_l` / `out_r`, and source
    /// `s` into `sources[s]` (each at least as long; a source past `sources.len()` is not
    /// written). Everything is overwritten. `events` happen at their offsets, in order (offsets
    /// out of order are taken as the latest so far; past the end, at the end).
    pub fn render(&mut self, events: &[Event], out_l: &mut [f32], out_r: &mut [f32], sources: &mut [&mut [f32]]) {
        let n = out_l.len().min(out_r.len());
        let nsrc = sources.len().min(MAX_SOURCES);
        let (mut at, mut e) = (0usize, 0usize);
        loop {
            while e < events.len() && (events[e].offset() as usize).max(at) <= at {
                let ev = events[e];
                self.apply(&ev);
                e += 1;
            }
            if at >= n {
                break;
            }
            let next = if e < events.len() { (events[e].offset() as usize).clamp(at + 1, n) } else { n };
            while at < next {
                let m = BLOCK.min(next - at);
                self.process_block(&mut out_l[at..at + m], &mut out_r[at..at + m], &mut sources[..nsrc], at);
                at += m;
            }
        }
        for ev in &events[e..] {
            self.apply(ev);
        }
    }

    fn process_block(&mut self, out_l: &mut [f32], out_r: &mut [f32], sources: &mut [&mut [f32]], at: usize) {
        let n = out_l.len();
        out_l.fill(0.0);
        out_r.fill(0.0);
        for s in sources.iter_mut() {
            s[at..at + n].fill(0.0);
        }
        let any_voice = self.slots.iter().any(|s| s.state != State::Inactive);
        if !any_voice && !self.couple_live {
            self.shared.begin_block(n);
            return;
        }
        self.shared.begin_block(n);
        let sr = self.sr as f64;
        let routing = self.routing;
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
            let dst = Piece::of(s.dsp.drum).and_then(|p| routing[p as usize]).map(|x| x as usize).filter(|&x| x < sources.len());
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
                            s.out.clear();
                            continue;
                        }
                    }
                    for k in 0..n {
                        out_l[k] += l[k];
                        out_r[k] += r[k];
                    }
                    if let Some(d) = dst {
                        let o = &mut sources[d][at..at + n];
                        for k in 0..n {
                            o[k] += 0.5 * (l[k] + r[k]);
                        }
                    }
                }
                State::Stealing => {
                    let mut duck = s.duck;
                    for k in 0..n {
                        duck -= s.duck_per_sample;
                        if duck <= 0.0 {
                            duck = 0.0;
                            break;
                        }
                        out_l[k] += l[k] * duck;
                        out_r[k] += r[k] * duck;
                        if let Some(d) = dst {
                            sources[d][at + k] += 0.5 * (l[k] + r[k]) * duck;
                        }
                    }
                    s.duck = duck;
                    if s.duck <= 0.0 {
                        s.out.clear();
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
        // the resting drums the others set ringing, each from its own place
        let level = self.p.get(Param::Level);
        let mask = self.shared.render_coupling(&self.p, sr, level, n);
        self.couple_live = mask != 0;
        for r in 0..RECEIVERS {
            if mask & (1 << r) == 0 {
                self.couple_final[r].clear();
                continue;
            }
            let x = &mut self.shared.couple_out[r][..n];
            self.couple_final[r].process_mono(x);
            for k in 0..n {
                out_l[k] += x[k];
                out_r[k] += x[k];
            }
            if let Some(d) = routing[RECEIVER_PIECE[r] as usize].map(|x| x as usize).filter(|&x| x < sources.len()) {
                let o = &mut sources[d][at..at + n];
                for k in 0..n {
                    o[k] += x[k];
                }
            }
        }
    }

    /// Voices sounding now.
    pub fn active_voices(&self) -> usize {
        self.slots.iter().filter(|s| s.state != State::Inactive).count()
    }
}
