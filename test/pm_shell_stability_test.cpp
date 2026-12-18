// pm_shell_stability_test — every cymbal setting the kit can reach must ring down, not run away.
//
// ShellCymbal's stretch nonlinearity is strong on a thin or small cymbal hit hard; an update that
// is not energy-stable can blow up (NaN) or sustain itself there. This sweeps the kit's crash
// range (crash 1 and 2: 13-22", 0.6-1.2 mm (crash 2 x0.9), shoulder and tip strokes) and the
// ride, at full velocity, and requires every one to stay finite and fall below 3% of its start
// within 6 s (a thin 20" crash, heard as its radiation weights its modes, rings past 3% at 3 s:
// decaying, as a real one does, not running away).

#include "ShellCymbal.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    static ShellCymbal s;   // large (fixed mode arrays): not on the stack
    s.setSampleRate(48000.0);
    std::vector<float> L(512), R(512);
    int bad = 0, n = 0;
    auto check = [&](const ShellCymbal::Config& k, const char* what) {
        s.configure(k);
        s.reset();
        s.strike(1.0f, 0.0001);
        float start = 0.0f, end = 0.0f;
        bool finite = true;
        for (int b = 0; b < 560; ++b) {   // ~6 s
            s.process(L.data(), R.data(), 512);
            float m = 0.0f;
            for (float x : L) m = std::fmax(m, std::fabs(x));
            if (!(m < 1.0e3f)) { finite = false; break; }
            if (b < 10) start = std::fmax(start, m);
            if (b == 559) end = m;
        }
        ++n;
        if (!finite || end > 0.03f * start) {
            ++bad;
            std::printf("FAIL %s %.0f\" %.2f mm: start %.3f end %.3f%s\n", what, k.diameterInch, k.thicknessMm,
                        start, end, finite ? "" : " (blew up)");
        }
    };
    for (int two = 0; two < 2; ++two)
        for (double d : { 13.0, 14.0, 16.0, 18.0, 20.0, 22.0 })
            for (double h0 : { 0.6, 0.85, 1.2 })
                for (int shoulder = 0; shoulder < 2; ++shoulder) {
                    ShellCymbal::Config k;
                    k.diameterInch = d; k.thicknessMm = two ? 0.9 * h0 : h0; k.domeRise = two ? 0.11 : 0.07;
                    k.lossFactor = 0.00023; k.maxT60 = 6.0; k.seed = two ? 23 : 11;
                    k.strikeRadius = shoulder ? 0.95 : 0.6;
                    k.tipMass = shoulder ? 0.08 : 0.03; k.maxStickSpeed = shoulder ? 10.0 : 7.0;
                    check(k, two ? "crash2" : "crash1");
                }
    for (double h0 : { 0.6, 1.2 }) {   // ride: 21", 1.7x the crash thickness, tip on the bow
        ShellCymbal::Config k;
        k.diameterInch = 21.0; k.thicknessMm = 1.7 * h0; k.domeRise = 0.06; k.lossFactor = 0.00016;
        k.maxT60 = 6.0; k.seed = 51; k.strikeRadius = 0.62; k.tipMass = 0.03; k.maxStickSpeed = 7.0;
        check(k, "ride");
    }
    std::printf("%d of %d cymbal settings failed\n", bad, n);
    return bad == 0 ? 0 : 1;
}
