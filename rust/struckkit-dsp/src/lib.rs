//! StruckKit: a physically modelled acoustic drum kit, DSP only (no plugin, no UI, no I/O).
//!
//! [`kit::Instrument`] is the whole kit: hits in, a stereo close-mic mix and up to eight dry mono
//! sources (one per piece or group of pieces, for a room) out. See the crate's README for
//! embedding it, and [`kit`] for the API. The other modules are its parts: the heads
//! ([`membrane`]), the cymbals ([`shell_cymbal`], [`plate`]), the stick ([`stick_contact`]),
//! the snare's wires, the hi-hat's air pocket, the modal resonators.
//!
//! A port of StruckKit's C++ DSP (src/Module in the StruckKit repository). Output is physical:
//! sound pressure at 1 m from each piece.

pub mod hat_air;
pub mod kit;
pub mod membrane;
pub mod modal_bank;
pub mod plate;
mod plate_table;
pub mod radiation;
pub mod shell_cymbal;
pub mod snare_wires;
pub mod stick_contact;
