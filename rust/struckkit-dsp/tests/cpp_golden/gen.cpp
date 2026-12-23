// Writes the C++ modules' outputs for fixed inputs, for the Rust port's parity tests
// (tests/parity.rs). Build and run from this directory:
//   g++ -O2 -std=c++17 -I../../../../src/Module gen.cpp -o /tmp/gen && /tmp/gen
#include <cstdio>
#include <cmath>
#include <vector>
#include "MembraneModes.hpp"
#include "Radiation.hpp"
#include "StickContact.hpp"
#include "HatAir.hpp"
#include "SnareWires.hpp"
#include "ModalBank.hpp"
#include "PlateModes.hpp"
#include "ShellCymbal.hpp"

static void put(const char* name, const std::vector<double>& v) {
    FILE* f = std::fopen(name, "wb");
    std::fwrite(v.data(), sizeof(double), v.size(), f);
    std::fclose(f);
}

int main() {
    std::vector<double> o;
    // membrane: strike weights and coupled pairs
    for (int i = 0; i < kMembraneIndexCount; ++i)
        for (double rho : { 0.0, 0.12, 0.5, 0.9 }) o.push_back(Membrane::strikeWeight(kMembraneIndex[i], rho));
    for (double wr : { 0.8, 1.05, 1.4 }) for (double ak : { 0.0, 0.16, 0.5 }) {
        Membrane::CoupledMode p[2]; Membrane::coupleHeads(wr, 1.0, ak, p);
        for (auto& c : p) { o.push_back(c.ratio); o.push_back(c.b); o.push_back(c.s); }
    }
    put("membrane.bin", o); o.clear();

    // radiation
    for (double al : { 0.1, 0.27, 0.6, 0.995 }) for (double k : { 1.0, 20.0, 90.0 }) {
        const double e = Radiation::edge(al, k, 1.1, 0.1);
        o.push_back(e); o.push_back(Radiation::cap(e, k * 0.18)); o.push_back(Radiation::combine(e, 0.3));
    }
    put("radiation.bin", o); o.clear();

    // stick contact: a stick on a 30-mode head
    {
        StickContact::Mode m[30];
        for (int i = 0; i < 30; ++i) m[i] = { 2.0 * M_PI * 200.0 * (1.0 + 0.7 * i), 0.02 * (1.0 + 0.1 * i), std::cos(0.3 * i) };
        const StickContact::Tip tip = { 5e8, 1.5, 0.2 };
        float out[2048]; int len = 0;
        const double J = StickContact::impulse(0.04, 7.0, tip, m, 30, 48000.0, out, 2048, &len, 1e-3, 2.0 * M_PI * 3000.0);
        o.push_back(J); o.push_back(len);
        for (int i = 0; i < len; ++i) o.push_back(out[i]);
        o.push_back(StickContact::power(out, len, 0.05));
    }
    put("stick.bin", o); o.clear();

    // hat air: a pedal closing and opening
    {
        HatAir h; h.setup(48000.0, 14.0);
        for (int b = 0; b < 200; ++b) {
            const double t = b * 64 / 48000.0;
            const double g = 0.004 * (0.5 + 0.5 * std::cos(2.0 * M_PI * 3.0 * t));
            double gaps[HatAir::kPoints];
            for (int j = 0; j < HatAir::kPoints; ++j) gaps[j] = g * (1.0 + 0.1 * std::sin(j + t * 9.0));
            float out[64] = {};
            h.process(gaps, g * 0.6, out, 64, 1.0f);
            for (float v : out) o.push_back(v);
        }
    }
    put("hat_air.bin", o); o.clear();

    // snare wires: three tensions under a decaying head motion
    for (float tn : { 0.0f, 0.5f, 1.0f }) {
        SnareWires w; w.setSampleRate(48000.0); w.setTension(tn); w.setHead(330.0, 0.4, 1.0); w.reset();
        for (int i = 0; i < 9600; ++i) {
            const double h = 0.0005 * std::sin(2.0 * M_PI * 233.0 * i / 48000.0) * std::exp(-i / 4800.0);
            o.push_back(w.process(h));
        }
        o.push_back(w.isQuiet() ? 1.0 : 0.0);
    }
    put("snare_wires.bin", o); o.clear();
    // modal bank: 20 modes, struck, retuned while ringing, spread, bell damping
    {
        static ModalMode modes[20];
        for (int i = 0; i < 20; ++i) modes[i] = { 1.0f + 0.83f * i + 0.05f * i * i, 1.0f / (1.0f + i), 1.0f - 0.02f * i };
        ModalMaterial mat = { modes, 20, "test" };
        ModalBank b; b.setSampleRate(48000.0); b.setMaterial(mat); b.setModeCount(20);
        b.setFundamental(180.0f); b.setDecayT60(0.8f); b.setDampTilt(0.7f); b.setBrightness(0.2f);
        b.setSpread(0.6f); b.setStrikePosition(0.3f); b.setDampBellAmount(1.0f);
        float ex[256] = {}, l[256], r[256];
        ex[0] = 1.0f; ex[1] = 0.5f;
        for (int blk = 0; blk < 40; ++blk) {
            if (blk == 10) { b.setFundamental(200.0f); b.setDecayT60(0.5f); }
            b.processBlock(blk == 0 ? ex : nullptr, l, r, 256);
            for (int i = 0; i < 256; ++i) { o.push_back(l[i]); o.push_back(r[i]); }
        }
        o.push_back(b.isSilent(1e-5f) ? 1.0 : 0.0);
    }
    put("modal_bank.bin", o); o.clear();
    // plate: Bessel functions, table and WKB shapes
    for (int m : { 0, 1, 3, 12 }) for (double x : { 0.0, 0.7, 5.3, 31.0, 80.0 }) { o.push_back(Plate::besselJ(m, x)); o.push_back(Plate::besselI(m, x * 0.3)); }
    for (int k = 0; k < kPlateModeCount; k += 7) for (double r : { 0.0, 0.3, 0.88, 0.999 }) o.push_back(Plate::tableShape(kPlateModes[k], r));
    for (int m : { 0, 2, 9, 30 }) for (int n : { 0, 5, 14 }) {
        const double lam = Plate::wkbLambda(m, n);
        o.push_back(lam);
        for (double r : { 0.2, 0.6, 0.95 }) o.push_back(Plate::wkbShape(m, lam, r));
    }
    put("plate.bin", o); o.clear();
    // shell cymbal: a crash hit hard, a ride, a half-open hat (rim contacts), a pressed hat
    for (int cs = 0; cs < 4; ++cs) {
        ShellCymbal::Config c;
        float vel = 1.0f;
        if (cs == 0) { c.diameterInch = 16.0; c.thicknessMm = 0.6; }
        if (cs == 1) { c.diameterInch = 21.0; c.thicknessMm = 1.3; c.strikeRadius = 0.6; c.maxFreq = 12000.0; vel = 0.6f; }
        if (cs == 2) { c.diameterInch = 14.0; c.thicknessMm = 1.0; c.hat = true; c.hatGapMm = 0.4; c.maxFreq = 12000.0; }
        if (cs == 3) { c.diameterInch = 14.0; c.thicknessMm = 1.0; c.hat = true; c.hatPressN = 40.0; c.maxFreq = 12000.0; vel = 0.7f; }
        ShellCymbal sc; sc.setSampleRate(48000.0); sc.configure(c); sc.reset();
        if (cs == 2) sc.settle();
        sc.strike(vel, 0.0008);
        float l[128], r[128];
        for (int b = 0; b < 150; ++b) {
            if (cs == 2 && b == 60) sc.setHatGap(0.1);
            sc.process(l, r, 128);
            for (int i = 0; i < 128; ++i) { o.push_back(l[i]); o.push_back(r[i]); }
        }
        o.push_back(sc.modeCount()); o.push_back(sc.topFrequency()); o.push_back((double)sc.impacts());
        if (cs == 2) { double g[8]; sc.rimGaps(g); for (double x : g) o.push_back(x); o.push_back(sc.cavityGap()); }
    }
    put("shell_cymbal.bin", o); o.clear();
    return 0;
}
