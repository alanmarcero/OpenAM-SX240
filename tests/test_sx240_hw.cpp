#include "dsp/AnalogEngine.h"
#include "emu/Sx240Board.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace sx240;

static int gFails = 0;
static void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what);
    if (!ok) ++gFails;
}

static void renderAudioMs(Sx240Board& board, AnalogEngine& analog, int ms, double sr,
                          double& rmsL, double& rmsR, double& peak, double& stereoDiff) {
    int samples = int(sr * ms / 1000.0);
    double sumL = 0.0, sumR = 0.0, sumDiff = 0.0;
    peak = 0.0;
    double usAccum = 0.0;
    double usPerSample = 1000000.0 / sr;
    VoiceBoardState hw = board.getVoiceBoardState();
    int decimate = 0;

    for (int i = 0; i < samples; ++i) {
        usAccum += usPerSample;
        int stepUs = int(usAccum);
        if (stepUs > 0) {
            board.stepMicroseconds(stepUs);
            usAccum -= stepUs;
        }
        if ((++decimate & 3) == 0) {
            hw = board.getVoiceBoardState();
        }
        float l = 0.0f, r = 0.0f;
        analog.processSample(hw, l, r);
        sumL += double(l) * l;
        sumR += double(r) * r;
        sumDiff += double(l - r) * (l - r);
        peak = std::max(peak, std::max(std::abs(double(l)), std::abs(double(r))));
    }
    rmsL = std::sqrt(sumL / std::max(1, samples));
    rmsR = std::sqrt(sumR / std::max(1, samples));
    stereoDiff = std::sqrt(sumDiff / std::max(1, samples));
}

int main() {
    std::printf("=== Kawai SX-240 Hardware-Level Dual-8031 + Analog Verification ===\n");

    Sx240Board board;
    AnalogEngine analog;
    analog.setSampleRate(48000.0);

    bool syxOk = board.loadSysexFileToNvram("roms/factpres.syx");
    check(syxOk, "Loaded factpres.syx (48 factory patches) into 8 KB NVRAM");
    std::printf("    NVRAM Patch 0 name: '%s'\n", board.readNvramPatchName(0).c_str());
    std::printf("    NVRAM Patch 1 name: '%s'\n", board.readNvramPatchName(1).c_str());
    std::printf("    NVRAM Patch 5 name: '%s'\n", board.readNvramPatchName(5).c_str());

    bool romOk = board.loadRomFiles("roms/sx240mst.bin", "roms/sx240slv.bin");
    check(romOk, "Loaded real Tauntek Master (16 KB) & Slave (8 KB) 8031 ROMs");
    if (!romOk) return 1;

    // Give firmware extra settling time after reset (e.g., MIDI channel boot splash on Tauntek!)
    board.stepMicroseconds(800000);

    std::string vfd0 = board.decodeVfdAscii();
    std::printf("    VFD after boot:   '%s'\n", vfd0.c_str());
    std::printf("    Master PC=0x%04X  Slave PC=0x%04X\n", board.masterCpu().pc(), board.slaveCpu().pc());
    std::printf("    Panel LEDs (0x2400..07): %02X %02X %02X %02X %02X %02X %02X %02X\n",
                board.panelState().panelLeds[0], board.panelState().panelLeds[1],
                board.panelState().panelLeds[2], board.panelState().panelLeds[3],
                board.panelState().panelLeds[4], board.panelState().panelLeds[5],
                board.panelState().panelLeds[6], board.panelState().panelLeds[7]);

    // Press Bank A (row 3 bit 7) + Program 1 (row 4 bit 7) to explicitly select Patch 0 (*MOVIN*)
    board.pressPanelButtonBriefly(3, 7, 40);
    board.stepMicroseconds(100000);
    board.pressPanelButtonBriefly(4, 7, 40);
    board.stepMicroseconds(150000);
    std::string vfdA1 = board.decodeVfdAscii();
    std::printf("    VFD after A-1:    '%s'\n", vfdA1.c_str());
    check(vfdA1.find("MOVIN") != std::string::npos, "Real Master 8031 displays '*MOVIN*' on 16-seg VFD for Bank A-1");

    // Press Program 2 (row 4 bit 6) -> Patch 1 (*STRING*)
    board.pressPanelButtonBriefly(4, 6, 40);
    board.stepMicroseconds(150000);
    std::string vfdA2 = board.decodeVfdAscii();
    std::printf("    VFD after A-2:    '%s'\n", vfdA2.c_str());
    check(vfdA2.find("STRING") != std::string::npos, "Real Master 8031 displays '*STRING*' on 16-seg VFD for Bank A-2");

    // Verify Ensemble LED/Latch turned ON for *STRING*!
    VoiceBoardState hwStr = board.getVoiceBoardState();
    std::printf("    *STRING* HW state: presc=%u/%u latch2030=0x%02X latch2038=0x%02X VCA_U=%u SAW_U=%u\n",
                hwStr.upperPrescaler, hwStr.lowerPrescaler, hwStr.latch2030, hwStr.latch2038,
                hwStr.shDac[0x2D], hwStr.shDac[0x19]);
    check((hwStr.latch2030 & 0x80) != 0, "Slave CPU enabled Upper ST-17 Ensemble latch (0x2030.7) for *STRING*");
    check(hwStr.upperPrescaler == 4, "Slave CPU set Upper 8253 prescaler to /4 (8' footage) for *STRING*");

    // Test Front Panel Parameter Scroll (RIGHT = row 0 bit 4) + Data Wheel!
    board.pressPanelButtonBriefly(0, 4, 40);
    board.stepMicroseconds(120000);
    std::string vfdParam = board.decodeVfdAscii();
    int activeP = board.activeParamMatrixIndex();
    std::printf("    VFD after PARAM->: '%s' (active matrix LED idx=%d)\n", vfdParam.c_str(), activeP);
    check(activeP >= 0, "Real Master 8031 lit Parameter Matrix LED on PARAM RIGHT press");

    board.queueWheelDelta(+5);
    board.stepMicroseconds(120000);
    std::string vfdWheel = board.decodeVfdAscii();
    std::printf("    VFD after WHEEL+5: '%s'\n", vfdWheel.c_str());

    // Play A4 (MIDI note 69) via MIDI IN on Channel 1 (0x90 0x45 0x64) on *STRING* (8' footage)!
    uint8_t noteOnA4[3] = { 0x90, 69, 100 };
    board.sendMidiMessage(noteOnA4, 3);
    board.stepMicroseconds(60000);

    VoiceBoardState hwNote = board.getVoiceBoardState();
    std::printf("    After MIDI A4 ON: gateLatch=0x%02X\n", hwNote.gateLatch);
    check(hwNote.gateLatch != 0, "Slave CPU asserted Voice Gate Latch (0x3000) for MIDI Note On");

    // Verify EXACT Hz frequency of the active voice's DCO1!
    double measuredHz = 0.0;
    for (int v = 0; v < 8; ++v) {
        if (hwNote.gateLatch & (1u << v)) {
            double pitClk = AnalogEngine::kDcoMasterClockHz / double(hwNote.upperPrescaler);
            measuredHz = pitClk / double(hwNote.dco1Div[v]);
            std::printf("    Voice %d active: dco1Div=%u -> %.2f Hz, dco2Div=%u, cutoffDac=%u, resDac=%u\n",
                        v, hwNote.dco1Div[v], measuredHz, hwNote.dco2Div[v],
                        hwNote.shDac[0x08 + v], hwNote.shDac[0x23]);
        }
    }
    check(std::abs(measuredHz - 440.0) < 1.5, "Active voice DCO1 frequency for MIDI A4 (8') matches 440.0 Hz");

    // Play a lush C-major chord on *STRING* (with MN3009 Ensemble ON!) and verify stereo audio!
    // *STRING* has VCA Attack=63 (~350ms swell), so render 700ms to capture the full lush pad swell.
    uint8_t chord[] = { 0x90, 60, 100, 0x90, 64, 100, 0x90, 67, 100 };
    board.sendMidiMessage(chord, sizeof(chord));
    double rmsL = 0, rmsR = 0, peak = 0, sDiff = 0;
    renderAudioMs(board, analog, 700, 48000.0, rmsL, rmsR, peak, sDiff);
    std::printf("    *STRING* chord audio: rmsL=%.4f rmsR=%.4f peak=%.4f stereoDiff=%.4f\n",
                rmsL, rmsR, peak, sDiff);
    check(rmsL > 0.02 && rmsR > 0.02 && peak < 1.15, "Analog voice + SSM2044 + VCA renders strong clean audio");
    check(sDiff > 0.005, "ST-17 Triple-Phase MN3009 BBD Ensemble produces rich stereo width");

    // Release all notes and verify release tail decays cleanly
    uint8_t notesOff[] = { 0x80, 69, 0, 0x80, 60, 0, 0x80, 64, 0, 0x80, 67, 0 };
    board.sendMidiMessage(notesOff, sizeof(notesOff));
    board.stepMicroseconds(80000);
    check(board.getVoiceBoardState().gateLatch == 0, "MIDI Note Off clears Voice Gate Latch (0x3000 == 0)");

    // Switch back to Bank A-1 (*MOVIN*, which has DCO Bender Amt=30; *STRING* has Bender=0!)
    board.pressPanelButtonBriefly(4, 7, 40);
    board.stepMicroseconds(150000);

    // Test Pitch Bender via Slave's real SAR ADC (P3.2 comparator)!
    board.sendMidiMessage(noteOnA4, 3);
    board.stepMicroseconds(80000);
    double baseHz = 0.0;
    int activeV = -1;
    {
        auto st = board.getVoiceBoardState();
        for (int v = 0; v < 8; ++v) if (st.gateLatch & (1u << v)) {
            activeV = v;
            baseHz = (AnalogEngine::kDcoMasterClockHz / st.upperPrescaler) / st.dco1Div[v];
            break;
        }
    }
    board.setPitchBendLever(1.0f);
    board.stepMicroseconds(80000);
    double bentHz = 0.0;
    if (activeV >= 0) {
        auto st = board.getVoiceBoardState();
        bentHz = (AnalogEngine::kDcoMasterClockHz / st.upperPrescaler) / st.dco1Div[activeV];
    }
    std::printf("    Pitch Bender SAR ADC test: center=%.2f Hz -> full up=%.2f Hz\n", baseHz, bentHz);
    check(bentHz > baseHz * 1.05, "Slave 8031 SAR ADC reads analog Pitch Bender and bends DCO1 pitch up");
    board.setPitchBendLever(0.0f);

    // Test Tauntek MIDI CC 71 (VCF Resonance = 99 -> self-oscillation!) & CC 74 (Cutoff)
    uint8_t ccRes99[3] = { 0xB0, 71, 99 };
    uint8_t ccCut55[3] = { 0xB0, 74, 55 };
    board.sendMidiMessage(ccRes99, 3);
    board.stepMicroseconds(30000);
    board.sendMidiMessage(ccCut55, 3);
    board.stepMicroseconds(30000);
    auto stRes = board.getVoiceBoardState();
    std::printf("    After Tauntek CC 71=99: resDac=%u (expect <= 10 for Res=99 self-osc)\n", stRes.shDac[0x23]);
    check(stRes.shDac[0x23] <= 10, "Tauntek MIDI CC 71=99 drives SSM2044 Pin 2 DAC to full self-oscillation");

    // Verify SSM2044 actually self-oscillates cleanly with all DCOs off when Res=99!
    uint8_t ccSawOff[3] = { 0xB0, 14, 0 };
    uint8_t ccPlsOff[3] = { 0xB0, 15, 0 };
    uint8_t ccDco2Off[3] = { 0xB0, 21, 0 };
    uint8_t ccBrassOff[3] = { 0xB0, 22, 0 };
    board.sendMidiMessage(ccSawOff, 3); board.stepMicroseconds(25000);
    board.sendMidiMessage(ccPlsOff, 3); board.stepMicroseconds(25000);
    board.sendMidiMessage(ccDco2Off, 3); board.stepMicroseconds(25000);
    board.sendMidiMessage(ccBrassOff, 3); board.stepMicroseconds(25000);
    double oscL = 0, oscR = 0, oscPeak = 0, oscDiff = 0;
    renderAudioMs(board, analog, 150, 48000.0, oscL, oscR, oscPeak, oscDiff);
    std::printf("    SSM2044 Res=99 pure self-oscillation (all DCOs OFF): rms=%.4f peak=%.4f\n", oscL, oscPeak);
    check(oscL > 0.01 && oscPeak > 0.02, "SSM2044 self-oscillates cleanly into sine wave at Resonance=99 with all DCOs off");

    // Verify Release Cancel Pedal (Master P1.6) clamps slow release divisor on SLOSTRNG (A-4)
    board.pressPanelButtonBriefly(4, 4, 40); // Program 4 = SLOSTRNG (VCA Rel=62)
    board.stepMicroseconds(150000);
    uint32_t relNormal = board.getVoiceBoardState().upperVcaEgDiv[2];
    board.setReleaseCancelPedal(true);
    board.stepMicroseconds(50000);
    uint32_t relClamped = board.getVoiceBoardState().upperVcaEgDiv[2];
    board.setReleaseCancelPedal(false);
    board.stepMicroseconds(40000);
    std::printf("    Release Cancel Pedal (P1.6) on SLOSTRNG: normal relDiv=%u -> clamped=%u\n", relNormal, relClamped);
    check(relNormal > 500 && relClamped < 150, "Master 8031 P1.6 Release Cancel pedal clamps 8253 release divisor");

    // Verify full MachineSnapshot preserves active patch (A-4 SLOSTRNG) and unsaved live edits across restart!
    uint8_t ccCutoffEdit[3] = { 0xB0, 74, 88 };
    board.sendMidiMessage(ccCutoffEdit, 3);
    board.stepMicroseconds(30000);
    const auto beforeSnap = board.saveSnapshot();
    const auto beforeVb = board.getVoiceBoardState();
    const std::string beforeVfd = board.decodeVfdAscii();

    Sx240Board restoredBoard;
    restoredBoard.loadSysexFileToNvram("roms/factpres.syx");
    restoredBoard.loadRomFiles("roms/sx240mst.bin", "roms/sx240slv.bin");
    restoredBoard.loadSnapshot(beforeSnap);
    restoredBoard.stepMicroseconds(5000);
    const auto afterVb = restoredBoard.getVoiceBoardState();
    const std::string afterVfd = restoredBoard.decodeVfdAscii();
    std::printf("    Snapshot check: VFD '%s'->'%s', resDac %u->%u, cutDac %u->%u, latch2030 0x%02X->0x%02X, gate 0x%02X->0x%02X\n",
                beforeVfd.c_str(), afterVfd.c_str(), beforeVb.shDac[0x23], afterVb.shDac[0x23],
                beforeVb.shDac[0x22], afterVb.shDac[0x22], beforeVb.latch2030, afterVb.latch2030,
                beforeVb.gateLatch, afterVb.gateLatch);
    check(afterVfd == beforeVfd, "MachineSnapshot preserves active VFD / patch across restart");
    check(afterVb.upperVcaEgDiv[2] == beforeVb.upperVcaEgDiv[2], "MachineSnapshot preserves 8253 EG divisors across restart");
    check(afterVb.shDac[0x23] == beforeVb.shDac[0x23]
          && afterVb.shDac[0x22] == beforeVb.shDac[0x22]
          && (afterVb.latch2030 & 0xF0) == (beforeVb.latch2030 & 0xF0),
          "MachineSnapshot preserves static filter/latch live edits across restart");
    check(afterVb.gateLatch == 0, "MachineSnapshot clears gateLatch on restore to prevent stuck notes");

    // Verify Stock Kawai Master ROM also boots cleanly!
    Sx240Board stockBoard;
    stockBoard.loadSysexFileToNvram("roms/factpres.syx");
    bool stockOk = stockBoard.loadRomFiles("roms/sx240mst_stock.bin", "roms/sx240slv.bin");
    check(stockOk, "Loaded Stock Kawai Master ROM (Kawai SX-240 ROM Firmware Binary.bin)");
    stockBoard.stepMicroseconds(400000);
    std::string stockVfd = stockBoard.decodeVfdAscii();
    std::printf("    Stock ROM VFD after boot: '%s'\n", stockVfd.c_str());
    check(stockVfd.find("MOVIN") != std::string::npos || stockVfd.find("        ") == std::string::npos,
          "Stock Kawai Master ROM boots and drives 16-segment VFD display");

    std::printf("=== SX-240 Hardware Verification finished: %d failures ===\n", gFails);
    return gFails;
}
