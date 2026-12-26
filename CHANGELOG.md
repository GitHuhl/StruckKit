# Changelog

All notable changes to StruckKit. Versions follow the git tags; the format is
[Keep a Changelog](https://keepachangelog.com/).

## [Unreleased]

### Added

- struckkit-dsp (the Rust crate): cymbal chokes. `Event::Choke` / `Instrument::choke` (and key
  pressure past half, as electronic kits send) put a hand on the cymbal's edge: a damper over a
  patch of rim, so each mode dies by how much it moves under the hand. A new stroke lets go.
- struckkit-dsp: a china cymbal on General MIDI 52 (it played the crash), its own shell model with
  an upturned flange that stiffens and couples the edge's modes; its own piece, and a `chinaSize`
  knob (14" to 22").

## [0.9.2] - 2026-12-08

No changes; released with the other products at 0.9.2.

## [0.9.1] - 2026-11-26

### Added

- VST® 3 and, on the Mac, AUv2 in the download, beside the CLAP.

### Changed

- Help opens the help page in a window of the plugin's own, not in the web browser. Nothing is
  written to the temp folder, and on Linux no web server runs in the host any more.

## [0.9.0] - 2026-11-14

First public preview.

### Added

- Physically modelled drum kit in one instance: snare with wires, two-headed toms, crashes, ride and
  hi-hats, plus an octave of hand drums and percussion.
- Controls in physical quantities: cymbal size and thickness, snare wire tension, tom tuning.
- Its own key map, a whole kit on one track.
- CLAP plugin for Linux (x86-64) and macOS 26 or later (Apple Silicon).

### Known gaps

- See the README's Known gaps section.

VST is a registered trademark of Steinberg Media Technologies GmbH.
