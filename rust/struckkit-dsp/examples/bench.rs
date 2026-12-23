//! What the kit costs: `cargo run --release --example bench`.
//!
//! Each piece struck alone, the whole kit playing, every piece ringing at once, and the kit idle,
//! rendered with all eight dry sources and the stereo mix (as a room uses it) in 512-sample
//! blocks at 48 kHz. "% core" is the share of one core real time needs: the mean over the piece's
//! sound, and the worst single block (a stroke's first block costs most: the contact). Each
//! block's time is its best over a few identical runs, so scheduling noise does not count.

use std::time::Instant;
use struckkit_dsp::kit::{Event, Instrument, MAX_SOURCES, PIECE_INFO};

const SR: f32 = 48000.0;
const N: usize = 512;

struct Cost {
    mean: f64,
    worst: f64,
}

/// `seconds` of the kit after `hits` (seconds, key, velocity), repeated `reps` times.
fn measure(hits: &[(f32, u8, f32)], seconds: f32, reps: usize) -> Cost {
    let blocks = (seconds * SR) as usize / N;
    // each block's best time over the repetitions (they do the same work), against jitter
    let mut best = vec![f64::MAX; blocks];
    let (mut l, mut r) = (vec![0.0f32; N], vec![0.0f32; N]);
    let mut bufs = vec![vec![0.0f32; N]; MAX_SOURCES];
    for _ in 0..reps {
        let mut kit = Instrument::new(SR);
        let mut ev = Vec::with_capacity(hits.len());
        for b in 0..blocks {
            ev.clear();
            for &(t, key, v) in hits {
                let o = (t * SR) as usize;
                if o / N == b {
                    ev.push(Event::NoteOn { offset: (o % N) as u32, key, velocity: v });
                }
            }
            let mut src: Vec<&mut [f32]> = bufs.iter_mut().map(|x| &mut x[..]).collect();
            let t = Instant::now();
            kit.render(&ev, &mut l, &mut r, &mut src);
            let dt = t.elapsed().as_secs_f64();
            std::hint::black_box((&l, &r, &bufs));
            best[b] = best[b].min(dt);
        }
    }
    let block_time = N as f64 / SR as f64;
    let total: f64 = best.iter().sum();
    let worst = best.iter().cloned().fold(0.0, f64::max);
    Cost { mean: 100.0 * total / blocks as f64 / block_time, worst: 100.0 * worst / block_time }
}

fn main() {
    println!("StruckKit kit, 48 kHz, 512-sample blocks, stereo mix + 8 dry sources\n");
    let t = Instant::now();
    let kit = Instrument::new(SR);
    let first = t.elapsed();
    let t = Instant::now();
    let _k2 = Instrument::new(SR);
    println!("Instrument::new: {:.1} ms the first time (building the cymbals' tables), {:.2} ms after (tables shared)", first.as_secs_f64() * 1e3, t.elapsed().as_secs_f64() * 1e3);
    drop(kit);

    println!("\n  {:<28} {:>9} {:>11}   (over)", "piece (General MIDI key)", "% core", "worst blk");
    let pieces: [(&str, u8, f32); 14] = [
        ("kick (36)", 36, 1.0),
        ("snare (38)", 38, 1.0),
        ("snare rimshot (40)", 40, 1.0),
        ("tom high (50)", 50, 1.5),
        ("tom mid (47)", 47, 1.5),
        ("tom low (41)", 41, 2.0),
        ("hi-hat closed (42)", 42, 0.5),
        ("hi-hat open (46)", 46, 3.0),
        ("crash 20\" (49)", 49, 4.0),
        ("crash 14\" (57)", 57, 3.0),
        ("ride bow (51)", 51, 4.0),
        ("ride bell (53)", 53, 3.0),
        ("conga (63)", 63, 1.0),
        ("cowbell (56)", 56, 1.0),
    ];
    for (name, key, secs) in pieces {
        let c = measure(&[(0.0, key, 0.8)], secs, 5);
        println!("  {:<28} {:>8.2}% {:>10.1}%   ({secs} s)", name, c.mean, c.worst);
    }

    println!("\n  {:<28} {:>9} {:>11}", "the kit", "% core", "worst blk");
    let mut beat = Vec::new();
    for bar in 0..4 {
        let t0 = bar as f32 * 2.0;
        for e in 0..8 {
            beat.push((t0 + e as f32 * 0.25, 42, 0.5));
        }
        for t in [0.0, 0.75, 1.0] {
            beat.push((t0 + t, 36, 0.8));
        }
        for t in [0.5, 1.5] {
            beat.push((t0 + t, 38, 0.8));
        }
    }
    beat.push((0.0, 49, 0.8));
    beat.push((6.0, 49, 0.8));
    beat.push((7.5, 47, 0.7));
    beat.push((7.75, 41, 0.7));
    let c = measure(&beat, 8.0, 3);
    println!("  {:<28} {:>8.2}% {:>10.1}%", "rock beat, 2 crashes (8 s)", c.mean, c.worst);
    let mut ride = Vec::new();
    for e in 0..32 {
        ride.push((e as f32 * 0.25, 51, 0.5));
        if e % 4 == 0 {
            ride.push((e as f32 * 0.25, 36, 0.7));
        }
        if e % 4 == 2 {
            ride.push((e as f32 * 0.25, 38, 0.7));
        }
    }
    let c = measure(&ride, 8.0, 3);
    println!("  {:<28} {:>8.2}% {:>10.1}%", "ride pattern (8 s)", c.mean, c.worst);
    let all: Vec<(f32, u8, f32)> = [36, 38, 50, 47, 41, 46, 49, 57, 51, 63].iter().map(|&k| (0.0, k, 0.8)).collect();
    let c = measure(&all, 3.0, 3);
    println!("  {:<28} {:>8.2}% {:>10.1}%", "every piece at once (3 s)", c.mean, c.worst);
    let c = measure(&[], 4.0, 3);
    println!("  {:<28} {:>8.3}% {:>10.2}%", "idle (no notes)", c.mean, c.worst);
    let idle_ns = c.mean / 100.0 * (N as f64 / SR as f64) * 1e9;
    println!("\nIdle: {:.0} ns per 512-sample block (outputs are zeroed, nothing else runs).", idle_ns);
    println!("Pieces: {}", PIECE_INFO.iter().map(|p| p.key).collect::<Vec<_>>().join(", "));
}
