//! The kit's knobs (port of the DrumKit params in pm_param_data.cpp): names, ranges, defaults.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(usize)]
pub enum Param {
    Level,
    KeyMap,
    CrashSize,
    CrashSize2,
    CrashThin,
    CrashDecay,
    CrashStroke,
    SnareTune,
    SnareRing,
    SnarePosition,
    SnareTension,
    SnareWires,
    TomTune,
    TomRing,
    TomPosition,
    TomReso,
    HatSize,
    HatThin,
    HatSizzle,
    CongaTune,
    BongoTune,
    TimbaleTune,
    HandRing,
    PercTune,
    PercDecay,
    Sympathy,
    SnareShell,
    KickBeater,
    KickTune,
    KickReso,
    SnareReso,
    HeadType,
    RimKey,
    KickMic,
    ChinaSize,
}

pub const PARAM_COUNT: usize = 35;

/// (key, min, max, default), in Param order.
pub const PARAM_INFO: [(&str, f32, f32, f32); PARAM_COUNT] = [
    ("level", 0.0, 2.0, 1.0),
    ("keyMap", 0.0, 1.0, 0.0),
    ("crashSize", 0.0, 1.0, 0.778),
    ("crashSize2", 0.0, 1.0, 0.111),
    ("crashThin", 0.0, 1.0, 0.50),
    ("crashDecay", 0.0, 1.0, 0.50),
    ("crashStroke", 0.0, 1.0, 0.20),
    ("snareTune", 0.0, 1.0, 0.45),
    ("snareRing", 0.0, 1.0, 0.55),
    ("snarePosition", 0.0, 1.0, 0.35),
    ("snareTension", 0.0, 1.0, 0.50),
    ("snareWires", 0.0, 1.0, 0.60),
    ("tomTune", 0.0, 1.0, 0.50),
    ("tomRing", 0.0, 1.0, 0.65),
    ("tomPosition", 0.0, 1.0, 0.35),
    ("tomReso", 0.0, 1.0, 0.50),
    ("hatSize", 0.0, 1.0, 0.67),
    ("hatThin", 0.0, 1.0, 0.45),
    ("hatSizzle", 0.0, 1.0, 0.60),
    ("congaTune", 0.0, 1.0, 0.50),
    ("bongoTune", 0.0, 1.0, 0.50),
    ("timbaleTune", 0.0, 1.0, 0.50),
    ("handRing", 0.0, 1.0, 0.50),
    ("percTune", 0.0, 1.0, 0.50),
    ("percDecay", 0.0, 1.0, 0.50),
    ("sympathy", 0.0, 1.0, 0.6),
    ("snareShell", 0.0, 1.0, 0.3),
    ("kickBeater", 0.0, 1.0, 0.25),
    ("kickTune", 0.0, 1.0, 0.5),
    ("kickReso", 0.0, 1.0, 0.5),
    ("snareReso", 0.0, 1.0, 0.42),
    ("headType", 0.0, 1.0, 0.35),
    ("rimKey", 0.0, 2.0, 0.0),
    ("kickMic", 0.0, 1.0, 0.5),
    ("chinaSize", 0.0, 1.0, 0.5),
];

#[derive(Clone, Debug)]
pub struct Params {
    v: [f32; PARAM_COUNT],
}

impl Default for Params {
    fn default() -> Self {
        let mut v = [0.0; PARAM_COUNT];
        for (i, info) in PARAM_INFO.iter().enumerate() {
            v[i] = info.3;
        }
        Params { v }
    }
}

impl Params {
    pub fn get(&self, p: Param) -> f32 {
        self.v[p as usize]
    }
    pub fn get_int(&self, p: Param) -> i32 {
        self.v[p as usize] as i32
    }
    /// Set a knob, clamped to its range.
    pub fn set(&mut self, p: Param, value: f32) {
        let (_, lo, hi, _) = PARAM_INFO[p as usize];
        self.v[p as usize] = value.clamp(lo, hi);
    }
    /// Set a knob by its key ("snareTune", ...). Returns false for an unknown key.
    pub fn set_key(&mut self, key: &str, value: f32) -> bool {
        match PARAM_INFO.iter().position(|i| i.0 == key) {
            Some(i) => {
                let (_, lo, hi, _) = PARAM_INFO[i];
                self.v[i] = value.clamp(lo, hi);
                true
            }
            None => false,
        }
    }
    pub fn get_key(&self, key: &str) -> Option<f32> {
        PARAM_INFO.iter().position(|i| i.0 == key).map(|i| self.v[i])
    }
}

/// The cymbals' geometry: their modes are tables built ahead of time, so a change to one of these
/// takes effect at the next `Instrument::prepare` (see the kit's notes on real time).
pub const CYMBAL_GEOMETRY_KEYS: [&str; 9] = ["crashSize", "crashSize2", "crashThin", "crashDecay", "crashStroke", "chinaSize", "hatSize", "hatThin", "hatSizzle"];
