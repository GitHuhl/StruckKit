//! StruckKit: a physically modelled acoustic drum kit, DSP only.
//!
//! A port of StruckKit's C++ DSP (src/Module in the StruckKit repository), module by module,
//! each checked against the C++ (tests/parity.rs). Output is sound pressure at 1 m.

pub mod hat_air;
pub mod membrane;
pub mod radiation;
pub mod snare_wires;
pub mod stick_contact;
