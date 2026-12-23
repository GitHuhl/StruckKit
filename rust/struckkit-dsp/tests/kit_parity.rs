//! The kit against the C++ VoiceManager (golden/kit_*.bin from test/pm_kit_golden.cpp).

use struckkit_dsp::kit::{Instrument, Param};

const SR: f64 = 48000.0;
const PEDAL: u8 = 255;

fn golden(name: &str) -> Vec<f32> {
    let b = std::fs::read(format!("{}/tests/golden/kit_{name}.bin", env!("CARGO_MANIFEST_DIR"))).unwrap();
    b.chunks_exact(4).map(|c| f32::from_le_bytes(c.try_into().unwrap())).collect()
}

fn run(hits: &[(f64, u8, u16)], seconds: f64, params: &[(Param, f32)]) -> Vec<f32> {
    let mut kit = Instrument::new(SR as f32);
    kit.p.set(Param::KeyMap, 0.0);
    for &(p, v) in params {
        kit.p.set(p, v);
    }
    let total = (seconds * SR) as usize;
    let (mut l, mut r) = (vec![0.0f32; total], vec![0.0f32; total]);
    let (mut pos, mut next) = (0usize, 0usize);
    while pos < total {
        let mut end = total.min(pos + 512);
        if next < hits.len() {
            let at = (hits[next].0 * SR) as usize;
            if at <= pos {
                let (_, note, vel) = hits[next];
                if note == PEDAL {
                    kit.cc(4, ((vel as u32 * 65537) as f64 / u32::MAX as f64) as f32);
                } else {
                    kit.note_on16(note, vel);
                    kit.note_off(note as i32);
                }
                next += 1;
                continue;
            }
            end = end.min(at);
        }
        kit.process(&mut l[pos..end], &mut r[pos..end]);
        pos = end;
    }
    l.iter().zip(&r).flat_map(|(a, b)| [*a, *b]).collect()
}

/// Within 1e-4 of full scale (-80 dB) sample by sample, and the error's energy 60 dB under the signal's.
fn compare(name: &str, hits: &[(f64, u8, u16)], seconds: f64, params: &[(Param, f32)]) {
    let got = run(hits, seconds, params);
    let want = golden(name);
    assert_eq!(got.len(), want.len(), "{name}: length");
    let (mut e2, mut s2, mut worst, mut at) = (0.0f64, 0.0f64, 0.0f32, 0usize);
    for (i, (g, w)) in got.iter().zip(&want).enumerate() {
        let d = (g - w).abs();
        if d > worst {
            worst = d;
            at = i;
        }
        e2 += (d as f64).powi(2);
        s2 += (*w as f64).powi(2);
    }
    let snr = 10.0 * (s2 / e2.max(1e-300)).log10();
    let peak = want.iter().fold(0.0f32, |m, x| m.max(x.abs()));
    eprintln!("{name}: peak {peak:.4}, worst |diff| {worst:.3e} at {} ({}), SNR {snr:.1} dB", at / 2, if at % 2 == 0 { "L" } else { "R" });
    assert!(peak > 1e-3, "{name}: silent");
    assert!(worst < 1e-4, "{name}: worst diff {worst:e} at frame {}", at / 2);
    assert!(snr > 60.0, "{name}: SNR {snr}");
}

const GM: &[(Param, f32)] = &[(Param::KeyMap, 1.0)];

#[test]
fn kick() { compare("kick", &[(0.0, 36, 50000)], 0.8, GM); }
#[test]
fn snare() { compare("snare", &[(0.0, 38, 52000)], 0.8, GM); }
#[test]
fn rimshot() { compare("rimshot", &[(0.0, 40, 60000)], 0.5, GM); }
#[test]
fn cross() { compare("cross", &[(0.0, 37, 40000)], 0.3, GM); }
#[test]
fn toms() { compare("toms", &[(0.0, 41, 45000), (0.15, 45, 45000), (0.3, 48, 45000)], 0.9, GM); }
#[test]
fn hats() { compare("hats", &[(0.0, 42, 40000), (0.1, 46, 40000), (0.3, 42, 30000), (0.4, 44, 30000)], 0.8, GM); }
#[test]
fn pedal() { compare("pedal", &[(0.0, PEDAL, 0), (0.0, 46, 45000), (0.12, PEDAL, 0xFFFF), (0.3, PEDAL, 0), (0.45, PEDAL, 0xFFFF)], 0.7, GM); }
#[test]
fn crash() { compare("crash", &[(0.0, 49, 55000)], 0.6, GM); }
#[test]
fn ride() { compare("ride", &[(0.0, 51, 40000), (0.2, 53, 45000)], 0.5, GM); }
#[test]
fn hand() { compare("hand", &[(0.0, 60, 40000), (0.1, 63, 40000), (0.2, 64, 40000), (0.3, 65, 40000)], 0.7, GM); }
#[test]
fn perc() { compare("perc", &[(0.0, 56, 40000), (0.1, 75, 40000), (0.2, 76, 40000), (0.3, 81, 40000), (0.32, 80, 40000)], 0.6, GM); }
#[test]
fn beat() {
    compare("beat", &[(0.0, 36, 50000), (0.0, 42, 35000), (0.25, 42, 30000), (0.5, 38, 52000), (0.5, 42, 35000), (0.75, 42, 30000), (0.75, 36, 40000), (1.0, 36, 50000), (1.0, 49, 50000)], 1.4, GM);
}
#[test]
fn knobs() {
    compare("knobs", &[(0.0, 36, 50000), (0.2, 38, 50000), (0.4, 47, 50000)], 0.8,
        &[(Param::KeyMap, 1.0), (Param::HeadType, 0.8), (Param::KickBeater, 1.0), (Param::SnareTension, 0.2), (Param::TomTune, 0.8), (Param::Sympathy, 1.0), (Param::KickMic, 1.0), (Param::Level, 1.3)]);
}
#[test]
fn skmap() { compare("skmap", &[(0.0, 36, 50000), (0.1, 38, 50000)], 0.4, &[]); }

/// Corinzia's calls: MIDI velocity, any block length, no allocation once made.
#[test]
fn instrument_api() {
    let mut kit = Instrument::new(44100.0);
    kit.note_on(36, 100);
    kit.note_on(42, 80);
    kit.cc(4, 1.0);
    let (mut l, mut r) = (vec![0.0f32; 1500], vec![0.0f32; 1500]);
    kit.process(&mut l, &mut r);
    assert!(l.iter().any(|x| x.abs() > 1e-3));
    kit.all_notes_off();
    kit.process(&mut l[..77], &mut r[..77]);
    assert!(l[..77].iter().all(|x| *x == 0.0));
}

/// The accurate J against the series where the series is exact (x < 6), and at a zero of J0 (std::cyl_bessel_j: 62.048469190227124).
#[test]
fn cyl_bessel_j() {
    use struckkit_dsp::membrane::{bessel_j, cyl_bessel_j};
    for m in 0..8 {
        for k in 1..60 {
            let x = 0.1 * k as f64;
            assert!((cyl_bessel_j(m, x) - bessel_j(m, x)).abs() < 1e-14, "J{m}({x})");
        }
    }
    assert!(cyl_bessel_j(0, 62.048469190227124).abs() < 1e-13);
}

/// What the kit costs: the beat rendered, against real time.
#[test]
fn cost() {
    let beat = [(0.0, 36, 50000), (0.0, 42, 35000), (0.25, 42, 30000), (0.5, 38, 52000), (0.5, 42, 35000), (0.75, 42, 30000), (0.75, 36, 40000), (1.0, 36, 50000), (1.0, 49, 50000)];
    let t = std::time::Instant::now();
    let reps = 10;
    for _ in 0..reps {
        std::hint::black_box(run(&beat, 1.4, GM));
    }
    let x = t.elapsed().as_secs_f64() / (reps as f64 * 1.4);
    eprintln!("kit: {:.1}% of one core at 48 kHz ({:.0}x real time)", 100.0 * x, 1.0 / x);
}
