# struckkit-dsp

StruckKit's drum kit as a Rust library: a physically modelled acoustic kit, DSP only. There is no plugin, no UI, no build script and no dependencies. The heads, shells, cymbal shells, snare wires, beater, stick contact and the air between the hi-hat's cymbals are simulated, and the output is the sound pressure each piece makes at 1 m.

## Using it as a git dependency

```toml
[dependencies]
struckkit-dsp = { git = "https://github.com/GitHuhl/StruckKit", rev = "<commit>" }
```

The crate is `rust/struckkit-dsp`. The package name `struckkit-dsp` and version `0.1.0` stay fixed, so a change is a new `rev`. It is an `rlib` with no dependencies and no `build.rs`. It doesn't touch the network, files or system libraries at build time, and it does no I/O when running.

**Optimisation.** The crate sets no profiles. It runs about 7× slower unoptimised, which is too slow for real time in a debug build. A workspace that wants debug builds to play should add:

```toml
[profile.dev.package.struckkit-dsp]
opt-level = 3
```

Debug and release builds give the same output, bit for bit: there is no fast-math or fused multiply-add.

## The API

```rust
use struckkit_dsp::kit::{Event, Instrument, Param, Piece, MAX_SOURCES};

let mut kit = Instrument::new(48000.0);   // allocates everything: off the audio thread
kit.set_key("snareTune", 0.4);           // parameters by stable key (kit::PARAM_INFO)

// per block, on the audio thread:
let events = [Event::NoteOn { offset: 0, key: 36, velocity: 0.8 },   // offsets in samples
              Event::Cc { offset: 128, number: 4, value: 1.0 },      // hi-hat pedal closed
              Event::Param { offset: 256, param: Param::TomTune, value: 0.6 }];
kit.render(&events, &mut left, &mut right, &mut sources);  // sources: &mut [&mut [f32]]
```

- **Events.** `NoteOn` takes a velocity from 0 to 1 and `NoteOff` lets the drum ring on. `Cc 4` is the hi-hat pedal, from 0 (open) to 1 (closed). CC 120 and 123 silence the kit. `Param` sets a parameter. Each event takes effect at its sample `offset`.
- **Simpler calls.** There are also `note_on(key, velocity 1..127)`, `note_off`, `cc`, `all_notes_off` and `process(left, right)`, in the same shape as GatorBass's `Instrument`.
- **Keys.** The kit uses General MIDI keys by default. Setting `keyMap` to 0 switches to StruckKit's own map.
- **Parameters.** `kit::PARAM_INFO` lists each parameter's key, range and default. The keys are the plugin's and don't change.
- **Voices.** There are 16 voices. A re-hit of a ringing drum strikes the same drum again, on its motion. When all voices are busy, the quietest one is taken.

**Real time.** After `new`, nothing on the render path allocates, frees, locks or does I/O. That covers `render`, `process`, the note, CC and parameter calls, and the hi-hat pedal. `tests/api.rs` checks this with a counting allocator. There is one exception: the cymbals' geometry (`kit::params::CYMBAL_GEOMETRY_KEYS`: their sizes, thickness, decay, stroke and the hi-hat's sizzle).
- Each cymbal's modes are tables built ahead of time, so a change to one of these keys only takes effect at the next `prepare()`.
- `prepare()` allocates. Call it off the audio thread when `needs_prepare()` is true.
- Until then, the cymbals keep their old geometry.
- `set_sample_rate` rebuilds everything, so it is not real time either.

## Outputs, for a room

`render` writes two things:
- The **stereo close-mic mix**, the plugin's output.
- Up to **8 dry mono sources**, into buffers the caller provides. These have no panning, room or reverb. Added together they equal the mix's mid, (L + R) / 2.

**Pieces and sources.** The kit has ten pieces (`kit::Piece`). The default grouping (`kit::DEFAULT_SOURCES`) puts them into eight sources. Change it with `set_source(piece, Some(source) / None)`. `source_count()`, `source_pieces(s)` and `source_position(s)` describe the grouping. A source's position is the middle of its pieces.

**Resonance between drums.** When one drum is struck, the others ring in sympathy, and the snare's wires buzz. That sound is part of each resting drum's own source.

**Units.** 1.0 is `kit::PASCALS_PER_UNIT` (≈ 214 Pa) of pressure at 1 m from the piece, at the default Level of 1.

**Where each piece sits.** Positions are metres from the kit's centre on the floor (the middle of its footprint, about 0.5 m in front of the seat):
- `x` is to the drummer's right.
- `y` is away from the drummer, towards an audience in front of the kit.
- `z` is up.

They describe a typical right-handed setup; they are not measurements. `kit::PIECE_INFO` has the same values in code.

| source (default) | piece | size | depth | centre (x, y, z), m |
|---|---|---|---|---|
| 0 | kick | 22" (0.56 m) | 0.40 | 0.00, 0.30, 0.28 |
| 1 | snare | 14" (0.36 m) | 0.14 | −0.20, −0.15, 0.65 |
| 2 | rack tom, high | 10" (0.25 m) | 0.20 | −0.15, 0.25, 0.85 |
| 2 | rack tom, mid | 12" (0.30 m) | 0.24 | 0.15, 0.25, 0.85 |
| 3 | floor tom | 16" (0.41 m) | 0.41 | 0.45, −0.10, 0.55 |
| 4 | hi-hat | 14" (0.36 m) | – | −0.50, 0.00, 0.95 |
| 5 | crash | 20" (0.51 m) | – | −0.40, 0.45, 1.35 |
| 5 | crash | 14" (0.36 m) | – | 0.30, 0.55, 1.40 |
| 6 | ride | 21" (0.53 m) | – | 0.65, 0.25, 1.10 |
| 7 | percussion (congas, bongos, timbales, cowbell, claves, blocks, triangle, agogo) | ~1 m set | – | 0.00, 0.80, 0.95 |

## Cost

`cargo run --release --example bench` measures the cost of:
- each piece struck alone,
- the whole kit playing,
- every piece ringing at once,
- the kit idle.

Each figure is the percentage of one core needed for real time, rendering the mix plus 8 sources in 512-sample blocks at 48 kHz. Below is one machine: a 4-core cloud container, where the same run varies by up to about ±30%.

| | mean % of a core | worst block |
|---|---|---|
| kick | 2–3% | 19–26% (its stroke: the beater's contact is simulated) |
| snare, toms | 2–3% | 5–10% |
| hi-hat | 2–3% | 3–4% |
| crash 20" / 14" | 6–7% / 4–6% | 8–11% |
| ride | 5–7% | 8% |
| percussion | 2–5% | 6–9% |
| rock beat with two crashes | 15–25% | 40–60% |
| every piece struck at once, ringing | 23–36% | 67–100% (the block with ten strokes in it) |
| idle | 0.04% (2–5 µs a block) | |

A stroke's first block costs the most, the kick's above all. Ten strokes in a single block can take most of that block. The cost of a sounding piece is the same whichever mics hear it: the kit renders each source once.

## Tests

`cargo test --release`, in this folder, offline. The tests read only files under `tests/`.

- `tests/fingerprints.rs` holds fingerprints of the sound, written by this crate's own code. They live in `tests/fingerprints/` and cover twelve scenarios, each with the mix and all eight sources, as loudness in 10 ms windows. The comparison has tolerances (1 dB a window, 0.25 dB in total), so it holds on any platform's libm. After a deliberate change to the sound, write new fingerprints with `STRUCKKIT_BLESS=1 cargo test --release --test fingerprints` and commit them.
- `tests/api.rs` covers the API's promises:
  - no allocation while rendering,
  - the sources adding up to the mix,
  - each piece in its own source,
  - events at offsets matching the same calls made between split renders,
  - the grouping.
- `tests/cpp_parity.rs` and `tests/cpp_kit_parity.rs` compare with the C++ build that the port started from: bit for bit, or within about 1e-5 of full scale. They are opt-in: `cargo test --release -- --ignored`. Their reference files in `tests/cpp_golden/` come from the repository's `test/pm_kit_golden.cpp` and `tests/cpp_golden/gen.cpp`.

## Licence

MIT (see `LICENSE`), © Eric Kampman. The crate contains no outside code or data. Its only table, the free plate's modes, is computed by StruckKit's own `tools/gen_plate_modes.py`. The physics uses standard published models (Hertz and Hunt–Crossley contact, Kirchhoff plates, membrane modes by Bessel functions, Bernoulli and Poiseuille flow), named in the comments where they are used. No code is taken from them.
