//! The API's promises: no allocation while rendering, the sources adding up to the mix, events
//! at their offsets, the cymbals' tables built only by `prepare`.

use std::alloc::{GlobalAlloc, Layout, System};
use std::cell::Cell;
use struckkit_dsp::kit::{Event, Instrument, Param, Piece, DEFAULT_SOURCES, MAX_SOURCES, PIECES, PIECE_INFO};

// ---- counting allocations on this thread ----

struct Counting;
thread_local! {
    static ALLOCS: Cell<usize> = const { Cell::new(0) };
}
unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let _ = ALLOCS.try_with(|c| c.set(c.get() + 1));
        System.alloc(l)
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        let _ = ALLOCS.try_with(|c| c.set(c.get() + 1));
        System.dealloc(p, l)
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        let _ = ALLOCS.try_with(|c| c.set(c.get() + 1));
        System.realloc(p, l, n)
    }
}
#[global_allocator]
static A: Counting = Counting;
fn allocs() -> usize {
    ALLOCS.with(|c| c.get())
}

const SR: f32 = 48000.0;

/// Every drum, the pedal, parameters from the score: rendered with no allocation, lock or free.
#[test]
fn render_does_not_allocate() {
    let mut kit = Instrument::new(SR);
    let n = 480;
    let (mut l, mut r) = (vec![0.0f32; n], vec![0.0f32; n]);
    let mut bufs = vec![vec![0.0f32; n]; MAX_SOURCES];
    let mut ev: Vec<Event> = Vec::with_capacity(8);
    let before = allocs();
    for b in 0..400 {
        ev.clear();
        let key = 35 + (b % 47) as u8;
        ev.push(Event::NoteOn { offset: (b * 37 % n) as u32, key, velocity: 0.3 + 0.7 * ((b % 5) as f32 / 4.0) });
        ev.push(Event::NoteOff { offset: n as u32 - 1, key });
        if b % 7 == 3 {
            ev.push(Event::Choke { offset: (b * 11 % n) as u32, key: 35 + ((b + 9) % 47) as u8 });
        }
        if b % 9 == 0 {
            ev.push(Event::Cc { offset: 100, number: 4, value: if b % 18 == 0 { 1.0 } else { 0.0 } });
        }
        if b % 13 == 0 {
            ev.push(Event::Param { offset: 0, param: Param::SnareTune, value: (b % 7) as f32 / 6.0 });
            ev.push(Event::Param { offset: 0, param: Param::CrashSize, value: (b % 3) as f32 / 2.0 });
        }
        let mut src: [&mut [f32]; MAX_SOURCES] = {
            let mut it = bufs.iter_mut();
            std::array::from_fn(|_| &mut it.next().unwrap()[..])
        };
        kit.render(&ev, &mut l, &mut r, &mut src);
    }
    assert_eq!(allocs() - before, 0, "allocations while rendering");
    assert!(kit.needs_prepare(), "a crash size change waits for prepare");
    kit.prepare();
    assert!(!kit.needs_prepare());
}

fn render_all(kit: &mut Instrument, events: &[Event], n: usize) -> (Vec<f32>, Vec<f32>, Vec<Vec<f32>>) {
    let (mut l, mut r) = (vec![0.0f32; n], vec![0.0f32; n]);
    let mut bufs = vec![vec![0.0f32; n]; MAX_SOURCES];
    let mut src: Vec<&mut [f32]> = bufs.iter_mut().map(|b| &mut b[..]).collect();
    kit.render(events, &mut l, &mut r, &mut src);
    (l, r, bufs)
}

fn beat() -> Vec<Event> {
    let mut e = Vec::new();
    for (t, key, v) in [(0.0, 36, 0.8), (0.0, 42, 0.5), (0.25, 42, 0.4), (0.5, 38, 0.8), (0.5, 42, 0.5), (0.75, 45, 0.6), (0.9, 41, 0.6), (1.0, 36, 0.8), (1.0, 49, 0.8), (1.1, 51, 0.5), (1.2, 63, 0.6)] {
        e.push(Event::NoteOn { offset: (t * SR as f64) as u32, key, velocity: v });
    }
    e
}

/// The sources are the mix's mid, piece by piece; and each lands in its own source.
#[test]
fn sources_add_up_to_the_mix() {
    let mut kit = Instrument::new(SR);
    let n = (1.6 * SR) as usize;
    let (l, r, src) = render_all(&mut kit, &beat(), n);
    let (mut e2, mut s2) = (0.0f64, 0.0f64);
    for i in 0..n {
        let mid = 0.5 * (l[i] + r[i]);
        let sum: f32 = src.iter().map(|s| s[i]).sum();
        e2 += ((mid - sum) as f64).powi(2);
        s2 += (mid as f64).powi(2);
    }
    assert!(s2 > 0.0 && e2 < 1e-10 * s2, "sources vs mid: {e2:e} of {s2:e}");
    for s in 0..8 {
        let e: f64 = src[s].iter().map(|x| (*x as f64).powi(2)).sum();
        assert!(e > 1e-6, "source {s} silent");
    }
}

/// A piece alone sounds in its source only, with nothing in the others but sympathy.
#[test]
fn a_piece_sounds_in_its_own_source() {
    let mut kit = Instrument::new(SR);
    kit.p.set(Param::Sympathy, 0.0);
    for (key, piece) in [(36u8, Piece::Kick), (38, Piece::Snare), (50, Piece::TomHigh), (47, Piece::TomMid), (41, Piece::TomLow), (42, Piece::HiHat), (49, Piece::Crash1), (57, Piece::Crash2), (51, Piece::Ride), (52, Piece::China), (56, Piece::Percussion)] {
        kit.all_notes_off();
        let (_, _, src) = render_all(&mut kit, &[Event::NoteOn { offset: 10, key, velocity: 0.8 }], 9600);
        let want = DEFAULT_SOURCES[piece as usize].unwrap() as usize;
        for (s, b) in src.iter().enumerate() {
            let e: f64 = b.iter().map(|x| (*x as f64).powi(2)).sum();
            assert_eq!(e > 0.0, s == want, "key {key}: source {s} energy {e}");
        }
    }
}

/// Events at offsets sound exactly as the same calls made between split renders.
#[test]
fn events_at_offsets_match_split_calls() {
    let ev = beat();
    let n = (1.4 * SR) as usize;
    let mut a = Instrument::new(SR);
    let (al, ar, _) = render_all(&mut a, &ev, n);
    let mut b = Instrument::new(SR);
    let (mut bl, mut br) = (vec![0.0f32; n], vec![0.0f32; n]);
    let mut at = 0;
    for e in &ev {
        let o = e.offset() as usize;
        if o > at {
            b.process(&mut bl[at..o], &mut br[at..o]);
            at = o;
        }
        if let Event::NoteOn { key, velocity, .. } = *e {
            b.note_on16(key, (velocity * 65535.0).round() as u16);
        }
    }
    b.process(&mut bl[at..], &mut br[at..]);
    assert!(al == bl && ar == br);
}

/// MIDI velocity, any block length, silence, Corinzia's GatorBass-shaped calls.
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
    assert!(kit.set_key("snareTune", 0.3) && !kit.set_key("nope", 1.0));
    let mut k2 = Instrument::new(48000.0);
    k2.set_sample_rate(96000.0);
    k2.note_on(49, 90);
    k2.process(&mut l, &mut r);
    assert!(l.iter().any(|x| x.abs() > 1e-4));
}

fn energy(x: &[f32]) -> f64 {
    x.iter().map(|v| (*v as f64).powi(2)).sum()
}

/// A choke grabs the cymbal: it falls far below its free ring within a fifth of a second, and a
/// new stroke lets go of it (it rings as before).
#[test]
fn chokes_damp_the_cymbals() {
    let n = (1.0 * SR) as usize;
    let at = (0.3 * SR) as u32;
    let late = (0.5 * SR) as usize..n;
    for key in [49u8, 57, 51, 52, 53] {
        let mut free = Instrument::new(SR);
        let (fl, _, _) = render_all(&mut free, &[Event::NoteOn { offset: 0, key, velocity: 0.8 }], n);
        let mut held = Instrument::new(SR);
        let (cl, _, _) = render_all(&mut held, &[Event::NoteOn { offset: 0, key, velocity: 0.8 }, Event::Choke { offset: at, key }], n);
        assert_eq!(&fl[..at as usize], &cl[..at as usize], "key {key}: nothing changes before the choke");
        let (ef, ec) = (energy(&fl[late.clone()]), energy(&cl[late.clone()]));
        assert!(ec < 1e-2 * ef, "key {key}: choked {ec:e} vs free {ef:e}");
        // struck again after the choke: the hand has let go
        let (rl, _, _) = render_all(&mut held, &[Event::NoteOn { offset: 0, key, velocity: 0.8 }], n);
        let mut again = Instrument::new(SR);
        let (al, _, _) = render_all(&mut again, &[Event::NoteOn { offset: 0, key, velocity: 0.8 }], n);
        let (er, ea) = (energy(&rl[late.clone()]), energy(&al[late.clone()]));
        assert!(er > 0.3 * ea, "key {key}: restruck {er:e} vs fresh {ea:e}");
    }
    // the ride's bow and bell are one cymbal: choking either grabs both
    let mut kit = Instrument::new(SR);
    let ev = [Event::NoteOn { offset: 0, key: 51, velocity: 0.8 }, Event::NoteOn { offset: 0, key: 53, velocity: 0.8 }, Event::Choke { offset: at, key: 53 }];
    let (l, _, _) = render_all(&mut kit, &ev, n);
    let mut f = Instrument::new(SR);
    let (lf, _, _) = render_all(&mut f, &ev[..2], n);
    assert!(energy(&l[late.clone()]) < 1e-2 * energy(&lf[late.clone()]));
    // key pressure is the electronic kits' choke
    let mut kit = Instrument::new(SR);
    kit.note_on(49, 100);
    let (mut l, mut r) = (vec![0.0f32; at as usize], vec![0.0f32; at as usize]);
    kit.process(&mut l, &mut r);
    kit.key_pressure(49, 1.0);
    let (mut l, mut r) = (vec![0.0f32; n - at as usize], vec![0.0f32; n - at as usize]);
    kit.process(&mut l, &mut r);
    assert!(energy(&l[(0.2 * SR) as usize..]) < 1e-3 * energy(&fl_free_tail(49)));
}

fn fl_free_tail(key: u8) -> Vec<f32> {
    let mut kit = Instrument::new(SR);
    let (l, _, _) = render_all(&mut kit, &[Event::NoteOn { offset: 0, key, velocity: 0.8 }], SR as usize);
    l[(0.5 * SR) as usize..].to_vec()
}

/// The china (General MIDI 52) is its own cymbal, not a crash: another sound, in its own piece,
/// sized by its own knob.
#[test]
fn the_china_is_its_own_cymbal() {
    let n = (0.5 * SR) as usize;
    let hit = |key: u8, kit: &mut Instrument| render_all(kit, &[Event::NoteOn { offset: 0, key, velocity: 0.8 }], n).0;
    let china = hit(52, &mut Instrument::new(SR));
    let crash = hit(49, &mut Instrument::new(SR));
    assert!(energy(&china) > 0.0 && china != crash);
    let mut big = Instrument::new(SR);
    big.p.set(Param::ChinaSize, 1.0);
    big.prepare();
    assert!(hit(52, &mut big) != china, "chinaSize changes the china");
    let mut kit = Instrument::new(SR);
    kit.p.set(Param::ChinaSize, 0.0);
    assert!(kit.needs_prepare(), "chinaSize is cymbal geometry");
}

/// Grouping: sources, their pieces and positions.
#[test]
fn grouping() {
    let mut kit = Instrument::new(SR);
    assert_eq!(kit.source_count(), 8);
    assert_eq!(kit.source_pieces(2).collect::<Vec<_>>(), vec![Piece::TomHigh, Piece::TomMid]);
    let p = kit.source_position(2).unwrap();
    assert!((p[0] - 0.0).abs() < 1e-6 && (p[2] - 0.85).abs() < 1e-6);
    kit.set_source(Piece::Percussion, None);
    assert_eq!(kit.source_count(), 7);
    kit.set_source(Piece::Crash2, Some(7));
    assert_eq!(kit.source_of(Piece::Crash2), Some(7));
    assert_eq!(PIECE_INFO.len(), PIECES);
    for p in Piece::ALL {
        assert_eq!(p.info().key, PIECE_INFO[p.index()].key);
    }
}

/// The accurate J (the beater's) against the series where the series is exact, and at a zero.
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
