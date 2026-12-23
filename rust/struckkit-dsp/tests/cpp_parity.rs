//! The port against the C++: tests/golden/*.bin are the C++ modules' outputs for the inputs
//! below (written by tests/golden/gen.cpp; regenerate there when the C++ changes).

use std::f64::consts::PI;
use struckkit_dsp::*;

fn golden(name: &str) -> Vec<f64> {
    let b = std::fs::read(format!("{}/tests/cpp_golden/{name}", env!("CARGO_MANIFEST_DIR"))).unwrap();
    b.chunks_exact(8).map(|c| f64::from_le_bytes(c.try_into().unwrap())).collect()
}

/// Equal within `rel` of the larger, or within `abs`.
fn close(a: f64, b: f64, rel: f64, abs: f64) -> bool {
    (a - b).abs() <= abs.max(rel * a.abs().max(b.abs()))
}

fn check(name: &str, got: &[f64], want: &[f64], rel: f64, abs: f64) {
    assert_eq!(got.len(), want.len(), "{name}: length");
    let mut worst = (0usize, 0.0f64);
    for (i, (g, w)) in got.iter().zip(want).enumerate() {
        let e = (g - w).abs();
        if e > worst.1 {
            worst = (i, e);
        }
        assert!(close(*g, *w, rel, abs), "{name}[{i}]: rust {g} vs c++ {w}");
    }
    eprintln!("{name}: {} values, worst |diff| {:.3e} at {}", got.len(), worst.1, worst.0);
}

#[test]
#[ignore = "compares with the C++ build: cargo test --release -- --ignored"]
fn membrane_matches() {
    let mut o = Vec::new();
    for m in membrane::INDEX.iter() {
        for rho in [0.0, 0.12, 0.5, 0.9] {
            o.push(membrane::strike_weight(m, rho));
        }
    }
    for wr in [0.8, 1.05, 1.4] {
        for ak in [0.0, 0.16, 0.5] {
            for c in membrane::couple_heads(wr, 1.0, ak) {
                o.extend([c.ratio, c.b, c.s]);
            }
        }
    }
    check("membrane", &o, &golden("membrane.bin"), 1e-12, 1e-14);
}

#[test]
#[ignore = "compares with the C++ build: cargo test --release -- --ignored"]
fn radiation_matches() {
    let mut o = Vec::new();
    for al in [0.1, 0.27, 0.6, 0.995] {
        for k in [1.0, 20.0, 90.0] {
            let e = radiation::edge(al, k, 1.1, 0.1);
            o.extend([e, radiation::cap(e, k * 0.18), radiation::combine(e, 0.3)]);
        }
    }
    check("radiation", &o, &golden("radiation.bin"), 1e-12, 1e-15);
}

#[test]
#[ignore = "compares with the C++ build: cargo test --release -- --ignored"]
fn stick_contact_matches() {
    let modes: Vec<_> = (0..30)
        .map(|i| stick_contact::Mode {
            w: 2.0 * PI * 200.0 * (1.0 + 0.7 * i as f64),
            m: 0.02 * (1.0 + 0.1 * i as f64),
            phi: (0.3 * i as f64).cos(),
        })
        .collect();
    let tip = stick_contact::Tip { k: 5e8, p: 1.5, lambda: 0.2 };
    let mut out = vec![0.0f32; 2048];
    let (j, len) = stick_contact::impulse(0.04, 7.0, &tip, &modes, 48000.0, Some(&mut out), 1e-3, 2.0 * PI * 3000.0);
    let mut o = vec![j, len as f64];
    o.extend(out[..len].iter().map(|&x| x as f64));
    o.push(stick_contact::power(&out[..len], 0.05));
    check("stick", &o, &golden("stick.bin"), 1e-6, 1e-12);
}

#[test]
#[ignore = "compares with the C++ build: cargo test --release -- --ignored"]
fn hat_air_matches() {
    let mut h = hat_air::HatAir::default();
    h.setup(48000.0, 14.0);
    let mut o = Vec::new();
    for b in 0..200 {
        let t = b as f64 * 64.0 / 48000.0;
        let g = 0.004 * (0.5 + 0.5 * (2.0 * PI * 3.0 * t).cos());
        let mut gaps = [0.0; hat_air::POINTS];
        for (j, x) in gaps.iter_mut().enumerate() {
            *x = g * (1.0 + 0.1 * (j as f64 + t * 9.0).sin());
        }
        let mut out = [0.0f32; 64];
        h.process(&gaps, g * 0.6, &mut out, 1.0);
        o.extend(out.iter().map(|&x| x as f64));
    }
    let want = golden("hat_air.bin");
    let peak = want.iter().fold(0.0f64, |m, x| m.max(x.abs()));
    check("hat_air", &o, &want, 1e-5, 1e-6 * peak);
}

#[test]
#[ignore = "compares with the C++ build: cargo test --release -- --ignored"]
fn snare_wires_match() {
    let mut o = Vec::new();
    for tn in [0.0f32, 0.5, 1.0] {
        let mut w = snare_wires::SnareWires::default();
        w.set_sample_rate(48000.0);
        w.set_tension(tn);
        w.set_head(330.0, 0.4, 1.0);
        w.reset();
        for i in 0..9600 {
            let h = 0.0005 * (2.0 * PI * 233.0 * i as f64 / 48000.0).sin() * (-(i as f64) / 4800.0).exp();
            o.push(w.process(h) as f64);
        }
        o.push(if w.is_quiet() { 1.0 } else { 0.0 });
    }
    check("snare_wires", &o, &golden("snare_wires.bin"), 1e-5, 1e-7);
}

#[test]
#[ignore = "compares with the C++ build: cargo test --release -- --ignored"]
fn modal_bank_matches() {
    use modal_bank::{ModalBank, ModalMode};
    let modes: Vec<ModalMode> = (0..20)
        .map(|i| {
            let f = i as f32;
            ModalMode { ratio: 1.0 + 0.83 * f + 0.05 * f * f, amp: 1.0 / (1.0 + f), damp: 1.0 - 0.02 * f }
        })
        .collect();
    let mut b = ModalBank::default();
    b.set_sample_rate(48000.0);
    b.set_material(&modes);
    b.set_mode_count(20);
    b.set_fundamental(180.0);
    b.set_decay_t60(0.8);
    b.set_damp_tilt(0.7);
    b.set_brightness(0.2);
    b.set_spread(0.6);
    b.set_strike_position(0.3);
    b.set_damp_bell_amount(1.0);
    let mut ex = [0.0f32; 256];
    ex[0] = 1.0;
    ex[1] = 0.5;
    let (mut l, mut r) = ([0.0f32; 256], [0.0f32; 256]);
    let mut o = Vec::new();
    for blk in 0..40 {
        if blk == 10 {
            b.set_fundamental(200.0);
            b.set_decay_t60(0.5);
        }
        b.process_block(if blk == 0 { Some(&ex) } else { None }, &mut l, &mut r);
        for i in 0..256 {
            o.push(l[i] as f64);
            o.push(r[i] as f64);
        }
    }
    o.push(if b.is_silent(1e-5) { 1.0 } else { 0.0 });
    check("modal_bank", &o, &golden("modal_bank.bin"), 1e-5, 1e-9);
}

#[test]
#[ignore = "compares with the C++ build: cargo test --release -- --ignored"]
fn plate_matches() {
    let mut o = Vec::new();
    for m in [0, 1, 3, 12] {
        for x in [0.0, 0.7, 5.3, 31.0, 80.0] {
            o.push(plate::bessel_j(m, x));
            o.push(plate::bessel_i(m, x * 0.3));
        }
    }
    for k in (0..plate::PLATE_MODE_COUNT).step_by(7) {
        for r in [0.0, 0.3, 0.88, 0.999] {
            o.push(plate::table_shape(&plate::PLATE_MODES[k], r));
        }
    }
    for m in [0, 2, 9, 30] {
        for n in [0, 5, 14] {
            let lam = plate::wkb_lambda(m, n);
            o.push(lam);
            for r in [0.2, 0.6, 0.95] {
                o.push(plate::wkb_shape(m, lam, r));
            }
        }
    }
    check("plate", &o, &golden("plate.bin"), 1e-12, 1e-15);
}

#[test]
#[ignore = "compares with the C++ build: cargo test --release -- --ignored"]
fn shell_cymbal_matches() {
    use shell_cymbal::{Config, ShellCymbal};
    let want = golden("shell_cymbal.bin");
    let mut at = 0;
    for cs in 0..4 {
        let mut c = Config::default();
        let mut vel = 1.0f32;
        match cs {
            0 => {
                c.diameter_inch = 16.0;
                c.thickness_mm = 0.6;
            }
            1 => {
                c.diameter_inch = 21.0;
                c.thickness_mm = 1.3;
                c.strike_radius = 0.6;
                c.max_freq = 12000.0;
                vel = 0.6;
            }
            2 => {
                c.diameter_inch = 14.0;
                c.thickness_mm = 1.0;
                c.hat = true;
                c.hat_gap_mm = 0.4;
                c.max_freq = 12000.0;
            }
            _ => {
                c.diameter_inch = 14.0;
                c.thickness_mm = 1.0;
                c.hat = true;
                c.hat_press_n = 40.0;
                c.max_freq = 12000.0;
                vel = 0.7;
            }
        }
        let mut sc = ShellCymbal::default();
        sc.set_sample_rate(48000.0);
        sc.configure(&c);
        sc.reset();
        if cs == 2 {
            sc.settle();
        }
        sc.strike(vel, 0.0008);
        let mut o = Vec::new();
        let (mut l, mut r) = ([0.0f32; 128], [0.0f32; 128]);
        for b in 0..150 {
            if cs == 2 && b == 60 {
                sc.set_hat_gap(0.1);
            }
            sc.process(&mut l, &mut r);
            for i in 0..128 {
                o.push(l[i] as f64);
                o.push(r[i] as f64);
            }
        }
        o.extend([sc.mode_count() as f64, sc.top_frequency(), sc.impacts() as f64]);
        if cs == 2 {
            let mut g = [0.0; 8];
            sc.rim_gaps(&mut g);
            o.extend(g);
            o.push(sc.cavity_gap());
        }
        let w = &want[at..at + o.len()];
        at += o.len();
        let peak = w.iter().take(300 * 128).fold(0.0f64, |m, x| m.max(x.abs()));
        check(&format!("shell_cymbal case {cs}"), &o, w, 1e-4, 1e-5 * peak);
    }
    assert_eq!(at, want.len());
}
