//! Fingerprints of the kit's sound, from this crate's own code: per scenario, every output's
//! (the stereo mix and the eight sources) loudness in 10 ms windows, in tests/fingerprints/.
//!
//! The check has tolerances, not exact bits: each window within 1 dB where it is within 60 dB of
//! that output's peak, and each output's total energy within 0.25 dB. That holds across
//! platforms whose libm rounds a last bit differently, and across debug and release (which give
//! the same bits: there is no fast-math or fused multiply-add). A change to the sound shows as a
//! failure naming the scenario, the output and the time.
//!
//! After an intended change to the sound, write new ones (and commit them):
//!
//! ```text
//! STRUCKKIT_BLESS=1 cargo test --release --test fingerprints
//! ```

use struckkit_dsp::kit::{Event, Instrument, Param, MAX_SOURCES};

const SR: f32 = 48000.0;
const WINDOW: usize = 480;
const FLOOR_DB: f64 = -140.0;

struct Scenario {
    name: &'static str,
    seconds: f32,
    params: &'static [(Param, f32)],
    /// (seconds, key or 255 for the pedal, velocity 0..1 or the pedal's position)
    hits: &'static [(f32, u8, f32)],
}

const PEDAL: u8 = 255;

const SCENARIOS: &[Scenario] = &[
    Scenario { name: "kick", seconds: 0.6, params: &[], hits: &[(0.0, 36, 0.8)] },
    Scenario { name: "kick_hard_beater_close_mic", seconds: 0.4, params: &[(Param::KickBeater, 1.0), (Param::KickMic, 1.0)], hits: &[(0.0, 35, 1.0)] },
    Scenario { name: "snare", seconds: 0.6, params: &[], hits: &[(0.0, 38, 0.8), (0.3, 38, 0.3)] },
    Scenario { name: "snare_rim", seconds: 0.4, params: &[], hits: &[(0.0, 40, 0.9), (0.2, 37, 0.6)] },
    Scenario { name: "toms", seconds: 0.9, params: &[], hits: &[(0.0, 50, 0.7), (0.15, 47, 0.7), (0.3, 43, 0.7), (0.45, 41, 0.7)] },
    Scenario { name: "hats", seconds: 0.8, params: &[], hits: &[(0.0, 42, 0.6), (0.1, 46, 0.6), (0.4, 42, 0.5), (0.5, 44, 0.5)] },
    Scenario { name: "hat_pedal", seconds: 0.8, params: &[], hits: &[(0.0, PEDAL, 0.0), (0.0, 46, 0.7), (0.15, PEDAL, 1.0), (0.35, PEDAL, 0.0), (0.5, PEDAL, 1.0)] },
    Scenario { name: "crashes", seconds: 0.8, params: &[], hits: &[(0.0, 49, 0.8), (0.3, 57, 0.7)] },
    Scenario { name: "ride", seconds: 0.6, params: &[], hits: &[(0.0, 51, 0.6), (0.2, 53, 0.7), (0.4, 59, 0.5)] },
    Scenario { name: "percussion", seconds: 0.7, params: &[], hits: &[(0.0, 60, 0.6), (0.08, 63, 0.6), (0.16, 64, 0.6), (0.24, 65, 0.6), (0.32, 56, 0.6), (0.4, 75, 0.6), (0.48, 76, 0.6), (0.56, 81, 0.6), (0.6, 80, 0.6)] },
    Scenario {
        name: "beat",
        seconds: 1.6,
        params: &[],
        hits: &[(0.0, 36, 0.8), (0.0, 42, 0.5), (0.25, 42, 0.4), (0.5, 38, 0.8), (0.5, 42, 0.5), (0.75, 42, 0.4), (0.75, 36, 0.6), (1.0, 36, 0.8), (1.0, 49, 0.8), (1.25, 51, 0.5), (1.3, 45, 0.6)],
    },
    Scenario {
        name: "knobs",
        seconds: 0.8,
        params: &[(Param::HeadType, 0.8), (Param::SnareTension, 0.2), (Param::TomTune, 0.8), (Param::Sympathy, 1.0), (Param::Level, 1.3), (Param::CrashThin, 0.8), (Param::HatSize, 0.2)],
        hits: &[(0.0, 36, 0.8), (0.2, 38, 0.8), (0.4, 47, 0.8), (0.5, 49, 0.7), (0.6, 42, 0.6)],
    },
];

/// The scenario rendered, in blocks of 480 with the hits as events: the mix (L, R) and the sources.
fn render(s: &Scenario) -> Vec<(String, Vec<f32>)> {
    let mut kit = Instrument::new(SR);
    for &(p, v) in s.params {
        kit.p.set(p, v);
    }
    kit.prepare();
    let n = (s.seconds * SR) as usize;
    let (mut l, mut r) = (vec![0.0f32; n], vec![0.0f32; n]);
    let mut bufs = vec![vec![0.0f32; n]; MAX_SOURCES];
    let mut at = 0;
    while at < n {
        let m = 480.min(n - at);
        let mut ev = Vec::new();
        for &(t, key, v) in s.hits {
            let o = (t * SR) as usize;
            if o >= at && o < at + m {
                let offset = (o - at) as u32;
                ev.push(if key == PEDAL { Event::Cc { offset, number: 4, value: v } } else { Event::NoteOn { offset, key, velocity: v } });
            }
        }
        let mut src: Vec<&mut [f32]> = bufs.iter_mut().map(|b| &mut b[at..at + m]).collect();
        kit.render(&ev, &mut l[at..at + m], &mut r[at..at + m], &mut src);
        at += m;
    }
    let mut out = vec![("L".to_string(), l), ("R".to_string(), r)];
    for (i, b) in bufs.into_iter().enumerate() {
        out.push((format!("source{i}"), b));
    }
    out
}

fn db(e: f64) -> f64 {
    if e > 0.0 {
        (10.0 * e.log10()).max(FLOOR_DB)
    } else {
        FLOOR_DB
    }
}

/// Per output: its total energy and each window's mean square, in dB.
fn fingerprint(outs: &[(String, Vec<f32>)]) -> Vec<(String, f64, Vec<f64>)> {
    outs.iter()
        .map(|(name, x)| {
            let total: f64 = x.iter().map(|v| (*v as f64).powi(2)).sum();
            let w = x.chunks(WINDOW).map(|c| db(c.iter().map(|v| (*v as f64).powi(2)).sum::<f64>() / c.len() as f64)).collect();
            (name.clone(), db(total), w)
        })
        .collect()
}

fn path(name: &str) -> String {
    format!("{}/tests/fingerprints/{name}.txt", env!("CARGO_MANIFEST_DIR"))
}

fn write(name: &str, f: &[(String, f64, Vec<f64>)]) {
    let mut s = String::from("# output, total energy (dB), then mean square (dB) per 10 ms\n");
    for (o, total, w) in f {
        s += &format!("{o} {total:.3}");
        for v in w {
            s += &format!(" {v:.2}");
        }
        s += "\n";
    }
    std::fs::write(path(name), s).unwrap();
}

fn read(name: &str) -> Vec<(String, f64, Vec<f64>)> {
    let s = std::fs::read_to_string(path(name)).unwrap_or_else(|_| panic!("no fingerprint for {name}: run with STRUCKKIT_BLESS=1"));
    s.lines()
        .filter(|l| !l.starts_with('#'))
        .map(|l| {
            let mut it = l.split(' ');
            let o = it.next().unwrap().to_string();
            let total = it.next().unwrap().parse().unwrap();
            (o, total, it.map(|v| v.parse().unwrap()).collect())
        })
        .collect()
}

fn check(s: &Scenario) {
    let got = fingerprint(&render(s));
    if std::env::var_os("STRUCKKIT_BLESS").is_some() {
        write(s.name, &got);
        return;
    }
    let want = read(s.name);
    assert_eq!(got.len(), want.len(), "{}: outputs", s.name);
    for ((o, gt, gw), (wo, wt, ww)) in got.iter().zip(&want) {
        assert_eq!(o, wo);
        assert_eq!(gw.len(), ww.len(), "{} {o}: length", s.name);
        let silent = *wt <= FLOOR_DB;
        assert_eq!(*gt <= FLOOR_DB, silent, "{} {o}: silent in one only", s.name);
        if silent {
            continue;
        }
        assert!((gt - wt).abs() <= 0.25, "{} {o}: total {gt:.3} dB, fingerprint {wt:.3} dB", s.name);
        let peak = ww.iter().cloned().fold(FLOOR_DB, f64::max);
        for (k, (g, w)) in gw.iter().zip(ww).enumerate() {
            if *w > peak - 60.0 || *g > peak - 60.0 {
                assert!((g - w).abs() <= 1.0, "{} {o} at {} ms: {g:.2} dB, fingerprint {w:.2} dB", s.name, k * 10);
            }
        }
    }
}

macro_rules! scenarios {
    ($($f:ident = $i:expr),*) => { $( #[test] fn $f() { check(&SCENARIOS[$i]); } )* };
}
scenarios!(kick = 0, kick_hard_beater_close_mic = 1, snare = 2, snare_rim = 3, toms = 4, hats = 5, hat_pedal = 6, crashes = 7, ride = 8, percussion = 9, beat = 10, knobs = 11);

#[test]
fn every_scenario_has_a_test() {
    assert_eq!(SCENARIOS.len(), 12);
}

/// Every scenario's output bits, hashed: the same in debug and release on one machine (print
/// with `-- --ignored --nocapture` in both and compare).
#[test]
#[ignore = "prints exact hashes for comparing builds"]
fn exact_hashes() {
    for s in SCENARIOS {
        let mut h: u64 = 0xcbf29ce484222325;
        for (_, x) in render(s) {
            for v in x {
                for b in v.to_bits().to_le_bytes() {
                    h = (h ^ b as u64).wrapping_mul(0x100000001b3);
                }
            }
        }
        println!("{} {h:016x}", s.name);
    }
}
