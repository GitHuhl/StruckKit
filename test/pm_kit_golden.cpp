// Golden output for the Rust port's opt-in C++ comparison (rust/struckkit-dsp/tests/cpp_golden,
// tests/cpp_kit_parity.rs): the real VoiceManager (the plugin's settings:
// 16 voices, quietest steal) playing scripted hits; each scenario is written as interleaved f32 LE
// (L, R) to <dir>/kit_<name>.bin.
#include "VoiceManager.hpp"
#include "pm_addresses.h"
#include "pm_midi.h"
#include "pm_params.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

static constexpr double   kSR = 48000.0;
static constexpr uint32_t kN  = 512;
static constexpr uint8_t  kPedalCC = 255;
struct Hit { double at; uint8_t note; uint16_t vel; };
using Params = std::vector<std::pair<DrumKitParamItem, float>>;

static void setVM(VoiceManager& vm, MIDIParamItem item, float v) {
    vm.setVoiceManagerParameter(MODULE_PARAM_ADDRESS(ModuleParamKindMIDI, ModuleInstance1, item), v);
}

static void run(const std::string& dir, const char* name, const std::vector<Hit>& hits, double seconds, const Params& params) {
    VoiceManager vm(kSR, kN);
    setVM(vm, MIDIParamItemVoiceCount, 16);
    setVM(vm, MIDIParamItemChannelFilterValue, 0);
    setVM(vm, MIDIParamItemGroupFilterValue, 0);
    setVM(vm, MIDIParamItemVoiceStealAlgorithm, VoiceStealAlgorithmQuietest);
    setVM(vm, MIDIParamItemFreeRun, 0);
    setVM(vm, MIDIParamItemLegato, 0);
    for (const auto& p : params)
        vm.setParameter(MODULE_PARAM_ADDRESS(ModuleParamKindDrumKit, ModuleInstance1, p.first), p.second);
    const size_t total = (size_t)(seconds * kSR);
    std::vector<float> L(total), R(total);
    size_t next = 0;
    for (size_t pos = 0; pos < total;) {
        size_t end = std::min(total, pos + kN);
        if (next < hits.size()) {
            const size_t hitPos = (size_t)(hits[next].at * kSR);
            if (hitPos <= pos) {
                if (hits[next].note == kPedalCC) {
                    pm::UmpMessage cc = pm::makeNoteOn(0, 1);
                    cc.status = pm::ump::Status::ControlChange;
                    cc.note = 0; cc.velocity = 0; cc.ccIndex = 4;
                    cc.ccData = (uint32_t)hits[next].vel * 65537u;
                    vm.handleMIDIMessage(cc);
                } else {
                    vm.handleMIDIMessage(pm::makeNoteOn(hits[next].note, hits[next].vel));
                    vm.handleMIDIMessage(pm::makeNoteOff(hits[next].note));
                }
                ++next;
                continue;
            }
            end = std::min(end, hitPos);
        }
        vm.process((uint32_t)(end - pos), &L[pos], &R[pos]);
        pos = end;
    }
    FILE* f = std::fopen((dir + "/kit_" + name + ".bin").c_str(), "wb");
    for (size_t i = 0; i < total; ++i) {
        std::fwrite(&L[i], 4, 1, f);
        std::fwrite(&R[i], 4, 1, f);
    }
    std::fclose(f);
}

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : ".";
    const Params gm = { { DrumKitParamItemKeyMap, 1.0f } };
    // the GM drums one at a time (the keys Corinzia plays), 16-bit velocity
    run(dir, "kick", { { 0.0, 36, 50000 } }, 0.8, gm);
    run(dir, "snare", { { 0.0, 38, 52000 } }, 0.8, gm);
    run(dir, "rimshot", { { 0.0, 40, 60000 } }, 0.5, gm);
    run(dir, "cross", { { 0.0, 37, 40000 } }, 0.3, gm);
    run(dir, "toms", { { 0.0, 41, 45000 }, { 0.15, 45, 45000 }, { 0.3, 48, 45000 } }, 0.9, gm);
    run(dir, "hats", { { 0.0, 42, 40000 }, { 0.1, 46, 40000 }, { 0.3, 42, 30000 }, { 0.4, 44, 30000 } }, 0.8, gm);
    run(dir, "pedal", { { 0.0, kPedalCC, 0 }, { 0.0, 46, 45000 }, { 0.12, kPedalCC, 0xFFFF }, { 0.3, kPedalCC, 0 }, { 0.45, kPedalCC, 0xFFFF } }, 0.7, gm);
    run(dir, "crash", { { 0.0, 49, 55000 } }, 0.6, gm);
    run(dir, "ride", { { 0.0, 51, 40000 }, { 0.2, 53, 45000 } }, 0.5, gm);
    run(dir, "hand", { { 0.0, 60, 40000 }, { 0.1, 63, 40000 }, { 0.2, 64, 40000 }, { 0.3, 65, 40000 } }, 0.7, gm);
    run(dir, "perc", { { 0.0, 56, 40000 }, { 0.1, 75, 40000 }, { 0.2, 76, 40000 }, { 0.3, 81, 40000 }, { 0.32, 80, 40000 } }, 0.6, gm);
    run(dir, "beat", { { 0.0, 36, 50000 }, { 0.0, 42, 35000 }, { 0.25, 42, 30000 }, { 0.5, 38, 52000 }, { 0.5, 42, 35000 },
                       { 0.75, 42, 30000 }, { 0.75, 36, 40000 }, { 1.0, 36, 50000 }, { 1.0, 49, 50000 } }, 1.4, gm);
    run(dir, "knobs", { { 0.0, 36, 50000 }, { 0.2, 38, 50000 }, { 0.4, 47, 50000 } }, 0.8,
        { { DrumKitParamItemKeyMap, 1.0f }, { DrumKitParamItemHeadType, 0.8f }, { DrumKitParamItemKickBeater, 1.0f },
          { DrumKitParamItemSnareTension, 0.2f }, { DrumKitParamItemTomTune, 0.8f }, { DrumKitParamItemSympathy, 1.0f },
          { DrumKitParamItemKickMic, 1.0f }, { DrumKitParamItemLevel, 1.3f } });
    run(dir, "skmap", { { 0.0, 36, 50000 }, { 0.1, 38, 50000 } }, 0.4, { });
    return 0;
}
