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
    return 0;
}
