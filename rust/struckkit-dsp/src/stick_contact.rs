//! A striker's contact with a modal surface (port of StickContact.hpp): a Hertz/Hunt-Crossley
//! tip against the surface's modes, simulated at 4x the audio rate.

pub const MAX_MODES: usize = 512;

#[derive(Clone, Copy, Debug, Default)]
pub struct Mode {
    /// rad/s
    pub w: f64,
    /// modal mass, kg
    pub m: f64,
    /// the shape at the contact point
    pub phi: f64,
}

#[derive(Clone, Copy, Debug)]
pub struct Tip {
    pub k: f64,
    pub p: f64,
    pub lambda: f64,
}

/// Impulse (N s) of a striker of mass `m` arriving at speed `v`. `out` (optional) gets the
/// contact at the audio rate, each sample the impulse delivered during it (N s); the count is
/// returned with the impulse. `y_high` (s/kg): the surface's point mobility above the modes
/// passed (a plate's 1 / (8 sqrt(D rho h))), relaxing at `w_cut`.
pub fn impulse(
    m: f64,
    v: f64,
    tip: &Tip,
    modes: &[Mode],
    sample_rate: f64,
    mut out: Option<&mut [f32]>,
    y_high: f64,
    w_cut: f64,
) -> (f64, usize) {
    if v <= 0.0 || modes.is_empty() || m <= 0.0 {
        return (0.0, 0);
    }
    let n = modes.len().min(MAX_MODES);
    let modes = &modes[..n];
    let mut q = [0.0f64; MAX_MODES];
    let mut qd = [0.0f64; MAX_MODES];
    const OS: usize = 4;
    let dt = 1.0 / (OS as f64 * sample_rate);
    let max_out = out.as_ref().map_or(0, |o| o.len());
    let (mut acc, mut n_out) = (0.0f64, 0usize);
    let (mut y, mut yd, mut j, mut u_high, mut f) = (0.0f64, v, 0.0f64, 0.0f64, 0.0f64);
    let mut touched = false;
    let max_steps = (0.03 / dt) as usize;
    for s in 0..max_steps {
        let (mut u, mut ud) = (0.0, 0.0);
        for k in 0..n {
            u += modes[k].phi * q[k];
            ud += modes[k].phi * qd[k];
        }
        let ud_high = y_high * f;
        u_high += (ud_high - w_cut * u_high) * dt;
        u += u_high;
        ud += ud_high;
        let d = y - u;
        f = 0.0;
        if d > 0.0 {
            touched = true;
            let dp = if tip.p == 1.5 { d * d.sqrt() } else { d.powf(tip.p) };
            f = tip.k * dp * (1.0 + tip.lambda * (yd - ud)).max(0.0);
        } else if touched && yd < 0.0 {
            break;
        }
        j += f * dt;
        acc += f * dt;
        if (s + 1) % OS == 0 {
            if let Some(o) = out.as_deref_mut() {
                if n_out < max_out {
                    o[n_out] = acc as f32;
                }
            }
            n_out += 1;
            acc = 0.0;
        }
        yd -= f / m * dt;
        y += yd * dt;
        for k in 0..n {
            let md = &modes[k];
            qd[k] += (md.phi * f / md.m - md.w * md.w * q[k]) * dt;
            q[k] += qd[k] * dt;
        }
    }
    if let Some(o) = out.as_deref_mut() {
        if n_out < max_out && acc != 0.0 {
            o[n_out] = acc as f32;
            n_out += 1;
        }
    }
    (j, n_out.min(max_out))
}

/// |X(w)|^2 of x by Goertzel (w in rad per sample).
pub fn power(x: &[f32], w: f64) -> f64 {
    let c = 2.0 * w.cos();
    let (mut s1, mut s2) = (0.0f64, 0.0f64);
    for &v in x {
        let s0 = v as f64 + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    s1 * s1 + s2 * s2 - c * s1 * s2
}
