#include "dsp/AnalogEngine.h"
#include "emu/Sx240Board.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace sx240;

static int gFails = 0;
static void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what);
    if (!ok) ++gFails;
}

static bool readBinaryFile(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize sz = f.tellg();
    if (sz <= 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize(size_t(sz));
    return bool(f.read(reinterpret_cast<char*>(out.data()), sz));
}

static bool fileExists(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return bool(f);
}

static bool isMidiHeldBitmapClear(const Sx240Board& board) {
    const auto& nv = board.nvram();
    for (size_t a = 0x0F20; a < 0x0F30; ++a) {
        if (nv[a] != 0) return false;
    }
    return true;
}

static void renderAudioMs(Sx240Board& board, AnalogEngine& analog, int ms, double sr,
                          double& rmsL, double& rmsR, double& peak, double& stereoDiff) {
    int samples = int(sr * ms / 1000.0);
    double sumL = 0.0, sumR = 0.0, sumDiff = 0.0;
    peak = 0.0;
    double usAccum = 0.0;
    double usPerSample = 1000000.0 / sr;

    for (int i = 0; i < samples; ++i) {
        usAccum += usPerSample;
        int stepUs = int(usAccum);
        if (stepUs > 0) {
            board.stepMicroseconds(stepUs);
            usAccum -= stepUs;
        }
        const VoiceBoardState hw = board.getVoiceBoardState();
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
    std::printf("=== SX-240 Hardware-Level Dual-8031 + Analog Verification ===\n");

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

    // Press Program 2 (row 4 bit 6) -> Patch 1 (*STRING*) & verify INH mute strobe increments
    const uint32_t inhBeforeSwitch = board.getVoiceBoardState().inhStrobeCount;
    board.pressPanelButtonBriefly(4, 6, 40);
    board.stepMicroseconds(150000);
    std::string vfdA2 = board.decodeVfdAscii();
    const uint32_t inhAfterSwitch = board.getVoiceBoardState().inhStrobeCount;
    std::printf("    VFD after A-2:    '%s' (inhStrobeCount %u->%u)\n",
                vfdA2.c_str(), inhBeforeSwitch, inhAfterSwitch);
    check(vfdA2.find("STRING") != std::string::npos, "Real Master 8031 displays '*STRING*' on 16-seg VFD for Bank A-2");
    check(inhAfterSwitch > inhBeforeSwitch, "Slave CPU pulses INH mute strobe (latch2030.0) on patch switch");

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

    // Verify smooth 10 ms RMS release tail on booted 8051+8031 *MOVIN* patch (no 2SA798 cutoff cliff)
    {
        AnalogEngine relAnalog;
        relAnalog.setSampleRate(48000.0);
        board.sendMidiMessage(noteOnA4, 3);
        double holdL = 0.0, holdR = 0.0, holdPk = 0.0, holdDiff = 0.0;
        renderAudioMs(board, relAnalog, 220, 48000.0, holdL, holdR, holdPk, holdDiff);
        const uint8_t relOffA4[3] = { 0x80, 69, 0 };
        board.sendMidiMessage(relOffA4, 3);
        double firstRms = 0.0, lastRms = 0.0, prevRms = -1.0, maxDropDb = 0.0;
        int quietWins = 0;
        bool cliff = false;
        int w = 0;
        while (w < 75) {
            double wL = 0.0, wR = 0.0, wPk = 0.0, wDiff = 0.0;
            renderAudioMs(board, relAnalog, 10, 48000.0, wL, wR, wPk, wDiff);
            const double wrms = std::sqrt(0.5 * (wL * wL + wR * wR));
            if (w == 0) firstRms = wrms;
            lastRms = wrms;
            if (wrms > 1.5e-6 && wrms < 5.0e-4) ++quietWins;
            if (prevRms > 0.0126 && wrms < 1.5e-5) cliff = true;
            if (prevRms > 0.0 && wrms > 1.5e-5)
                maxDropDb = std::max(maxDropDb, 20.0 * std::log10(prevRms / wrms));
            prevRms = wrms;
            ++w;
        }
        std::printf("    *MOVIN* 8051+8031 release: first=%.4f last=%.7f maxDrop=%.2f dB quietWins=%d\n",
                    firstRms, lastRms, maxDropDb, quietWins);
        check(firstRms > 0.03 && !cliff && maxDropDb < 12.0 && quietWins >= 2 && lastRms < 1.0e-5,
              "Booted 8051+8031 *MOVIN* release fades smoothly through <-66 dB tail to silence");
    }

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
                beforeVb.shDac[0x08], afterVb.shDac[0x08], beforeVb.latch2030, afterVb.latch2030,
                beforeVb.gateLatch, afterVb.gateLatch);
    check(afterVfd == beforeVfd, "MachineSnapshot preserves active VFD / patch across restart");
    check(afterVb.upperVcaEgDiv[2] == beforeVb.upperVcaEgDiv[2], "MachineSnapshot preserves 8253 EG divisors across restart");
    check(afterVb.shDac[0x23] == beforeVb.shDac[0x23]
          && afterVb.shDac[0x08] == beforeVb.shDac[0x08]
          && (afterVb.latch2030 & 0xF0) == (beforeVb.latch2030 & 0xF0),
          "MachineSnapshot preserves static filter/latch live edits across restart");
    check(afterVb.gateLatch == 0, "MachineSnapshot clears gateLatch on restore to prevent stuck notes");
    check(restoredBoard.nvram()[0x10] == beforeSnap.nvram[0x10] && beforeSnap.nvram[0x10] != 0
          && afterVb.inhStrobeCount == 0,
          "MachineSnapshot guarded CC 123=0 preserves prior CC nvram_[0x10] and resets inhStrobeCount");

    // Verify cloning a MachineSnapshot from an 8-voice-busy board into an auxiliary board frees all 8 voices cleanly
    {
        for (uint8_t n = 48; n < 56; ++n) {
            const uint8_t onMsg[3] = { 0x90, n, 100 };
            board.sendMidiMessage(onMsg, 3);
        }
        const bool uartQueued = board.hasPendingUart();
        board.stepMicroseconds(120000);
        const uint8_t srcGates = board.gateLatch();
        const auto busySnap = board.saveSnapshot();
        restoredBoard.loadSnapshot(busySnap);
        const uint8_t clonedClear = restoredBoard.gateLatch();
        const uint8_t freshNote[3] = { 0x90, 72, 100 };
        restoredBoard.sendMidiMessage(freshNote, 3);
        restoredBoard.stepMicroseconds(60000);
        const uint8_t clonedGated = restoredBoard.gateLatch();
        const uint8_t freshOff[3] = { 0x80, 72, 0 };
        restoredBoard.sendMidiMessage(freshOff, 3);
        restoredBoard.stepMicroseconds(80000);
        for (uint8_t n = 48; n < 56; ++n) {
            const uint8_t offMsg[3] = { 0x80, n, 0 };
            board.sendMidiMessage(offMsg, 3);
        }
        board.stepMicroseconds(100000);
        check(uartQueued && srcGates == 0xFFu && clonedClear == 0u && clonedGated != 0u
              && restoredBoard.gateLatch() == 0u,
              "Auxiliary board cloned from an 8-voice-busy board clears all gates and plays fresh notes cleanly");
    }

    // Verify CC 64 = 0 clamps release vs CC 64 = 127 restores on SLOSTRNG (A-4) & clearMidiHeldNotes
    {
        board.sendMidiMessage(notesOff, sizeof(notesOff));
        board.stepMicroseconds(80000);
        const uint32_t relFull = board.getVoiceBoardState().upperVcaEgDiv[2];
        const uint8_t cc64Clamp[3] = { 0xB0, 64, 0 };
        const uint8_t cc64Restore[3] = { 0xB0, 64, 127 };
        board.sendMidiMessage(cc64Clamp, 3);
        board.stepMicroseconds(50000);
        const uint32_t relClamp = board.getVoiceBoardState().upperVcaEgDiv[2];
        board.sendMidiMessage(cc64Restore, 3);
        board.stepMicroseconds(50000);
        const uint32_t relRestore = board.getVoiceBoardState().upperVcaEgDiv[2];
        std::printf("    CC 64 on SLOSTRNG: full=%u -> CC64=0 %u -> CC64=127 %u\n", relFull, relClamp, relRestore);
        check(relFull > 500 && relClamp < 150 && relRestore == relFull,
              "MIDI CC 64 = 0 clamps release divisor and CC 64 = 127 restores full release");

        // Guarded Panic/reset sequence (CC 120=0, CC 123=0, CC 64=127) and follow-up CC 120=0, CC 123=0
        // must preserve full release and prior nvram_[0x10] (Tauntek 0x0A70 guard).
        const uint8_t cutBeforePanic = board.nvram()[0x10];
        board.sendMidiMessage(cc64Clamp, 3);
        board.stepMicroseconds(50000);
        const uint8_t panicSeq[9] = { 0xB0, 120, 0, 0xB0, 123, 0, 0xB0, 64, 127 };
        board.sendMidiMessage(panicSeq, sizeof(panicSeq));
        board.stepMicroseconds(50000);
        const uint32_t relAfterPanic = board.getVoiceBoardState().upperVcaEgDiv[2];
        const uint8_t guardedAno[6] = { 0xB0, 120, 0, 0xB0, 123, 0 };
        board.sendMidiMessage(guardedAno, sizeof(guardedAno));
        board.stepMicroseconds(50000);
        const uint32_t relAfterAno = board.getVoiceBoardState().upperVcaEgDiv[2];
        check(relAfterPanic == relFull && relAfterAno == relFull && board.nvram()[0x10] == cutBeforePanic,
              "Guarded CC 120=0 + CC 123=0 preserves CC 64=127 release across Panic/reset and keeps nvram_[0x10]");

        const uint8_t noteC4[3] = { 0x90, 60, 100 };
        board.sendMidiMessage(noteC4, 3);
        board.stepMicroseconds(60000);
        const bool heldBefore = board.getVoiceBoardState().gateLatch != 0 && !isMidiHeldBitmapClear(board);
        board.clearMidiHeldNotes(false);
        const bool mapCleared = isMidiHeldBitmapClear(board);
        board.stepMicroseconds(80000);
        const bool gateReleased = board.getVoiceBoardState().gateLatch == 0;
        board.sendMidiMessage(noteC4, 3);
        board.stepMicroseconds(60000);
        const bool heldAgain = board.getVoiceBoardState().gateLatch != 0;
        board.clearMidiHeldNotes(true);
        const bool gateClearedNow = board.getVoiceBoardState().gateLatch == 0 && isMidiHeldBitmapClear(board);
        check(heldBefore && mapCleared && gateReleased && heldAgain && gateClearedNow,
              "clearMidiHeldNotes clears Upper/Lower MIDI bitmaps and optionally zeroes gateLatch immediately");
    }

    // Verify copyUpperToLower() & swapUpperLower() sync active buffers directly to Slave RAM
    {
        uint8_t upper[70]{}, lower[70]{};
        uint8_t modeByte = 0;
        board.getActivePatchBuffers(upper, lower, modeByte);
        upper[0x10] = 77;
        lower[0x10] = 22;
        board.setActivePatchBuffers(upper, lower, modeByte, false);
        board.copyUpperToLower();
        bool copySynced = board.slaveRam(0x0080 + 0x10) == 77;
        for (size_t k = 0; k < 70; ++k) {
            if (board.slaveRam(uint16_t(0x0080 + k)) != (board.nvram()[0x0080 + k] & 0x7F)) copySynced = false;
        }
        upper[0x10] = 61;
        lower[0x10] = 19;
        board.setActivePatchBuffers(upper, lower, modeByte, false);
        board.swapUpperLower();
        bool swapSynced = board.slaveRam(0x0010) == 19 && board.slaveRam(0x0090) == 61;
        for (size_t k = 0; k < 70; ++k) {
            if (board.slaveRam(uint16_t(k)) != (board.nvram()[k] & 0x7F)) swapSynced = false;
            if (board.slaveRam(uint16_t(0x0080 + k)) != (board.nvram()[0x0080 + k] & 0x7F)) swapSynced = false;
        }
        check(copySynced && swapSynced,
              "copyUpperToLower() and swapUpperLower() recompute checksums and sync Slave RAM 0x0000/0x0080");
    }

    // Verify factseq.syx (8726 B) does not overwrite active Upper/Lower buffers 0x0000..0x0045 / 0x0080..0x00C5
    const bool hasFactSeq = fileExists("roms/factseq.syx");
    if (hasFactSeq) {
        std::vector<uint8_t> seqRaw;
        const bool seqRead = readBinaryFile("roms/factseq.syx", seqRaw);
        Sx240Board seqBoard;
        seqBoard.loadSysexFileToNvram("roms/factpres.syx");
        uint8_t upperBefore[70]{}, lowerBefore[70]{};
        uint8_t modeBefore = 0;
        seqBoard.getActivePatchBuffers(upperBefore, lowerBefore, modeBefore);
        upperBefore[0x10] = 73;
        lowerBefore[0x10] = 31;
        seqBoard.setActivePatchBuffers(upperBefore, lowerBefore, modeBefore, false);
        seqBoard.getActivePatchBuffers(upperBefore, lowerBefore, modeBefore);
        const int blocks = seqBoard.loadSysexToNvram(seqRaw.data(), seqRaw.size());
        const bool activeUntouched = std::memcmp(&seqBoard.nvram()[0x0000], upperBefore, 70) == 0
                                  && std::memcmp(&seqBoard.nvram()[0x0080], lowerBefore, 70) == 0;
        check(seqRead && seqRaw.size() == 8726 && blocks == 9 && activeUntouched && seqBoard.nvram()[0x0E20] == 0x80,
              "factseq.syx (8726 B) loads sequences without overwriting active Upper/Lower buffers");
    }
    if (!hasFactSeq) {
        std::printf("  [skip] roms/factseq.syx not present; skipping sequence-only SysEx & EXT CLOCK checks\n");
    }

    // Verify initDefaultNvram() without factpres.syx displays INIT, cold reset finishes to BASIC240,
    // full 7008 B factpres.syx arrives via one sendMidiMessage call, Split 6-2 SWAP ON, & EXT CLOCK 24 PPQN
    {
        Sx240Board initBoard;
        const auto& defNv = initBoard.nvram();
        const bool defBytesOk = defNv[0x0F61] == 0x32 && defNv[0x0100 + 0x3B] == 0x03
                             && defNv[0x0100 + 0x3C] == 0x54 && defNv[0x0100 + 0x3F] == 0x62
                             && defNv[0x0046] == 0x01;
        initBoard.loadRomFiles("roms/sx240mst.bin", "roms/sx240slv.bin");
        initBoard.stepMicroseconds(400000);
        const std::string initVfd = initBoard.decodeVfdAscii();
        std::printf("    initDefaultNvram() VFD: '%s'\n", initVfd.c_str());
        check(defBytesOk && initVfd.find("INIT") != std::string::npos && initVfd.find("BASIC240") == std::string::npos,
              "initDefaultNvram() boots to INIT (not BASIC240) with 0x0F61=0x32 and slot[0x3B]=0x03");

        initBoard.reset(true); // 4.2 s fast-forward covers Tauntek RESET + MIDI-ch splash (~3.83 s)
        const std::string coldVfd = initBoard.decodeVfdAscii();
        std::printf("    Tauntek cold reset VFD: '%s'\n", coldVfd.c_str());
        check(coldVfd.find("BASIC240") != std::string::npos,
              "Tauntek cold reset reset(true) completes directly to BASIC240");

        std::vector<uint8_t> presRaw;
        if (readBinaryFile("roms/factpres.syx", presRaw)) {
            initBoard.setMemoryProtectRelease(true);
            initBoard.sendMidiMessage(presRaw.data(), presRaw.size());
            initBoard.stepMicroseconds(2800000); // 7008 B @ 31,250 bps (~2.25 s) + margin
            Sx240Board refSyx;
            refSyx.loadSysexFileToNvram("roms/factpres.syx");
            const bool all48Match = std::memcmp(&initBoard.nvram()[0x0100], &refSyx.nvram()[0x0100], 48 * 70) == 0;
            check(presRaw.size() == 7008 && all48Match,
                  "Full 7008 B factpres.syx transfers intact in one sendMidiMessage() call without truncation");
        }

        // Split 6-2 SWAP ON via persisted mode byte 0x0046 = 0x44 (Split + 6-2)
        auto nv = initBoard.nvram();
        nv[0x0046] = 0x44;
        initBoard.setNvram(nv.data(), nv.size());
        initBoard.reset(false);
        initBoard.stepMicroseconds(200000);
        const auto stSplit = initBoard.getVoiceBoardState();
        std::printf("    Split 6-2 HW: shDac[0x1F]=%u shDac[0x2F]=%u latch2038=0x%02X\n",
                    stSplit.shDac[0x1F], stSplit.shDac[0x2F], stSplit.latch2038);
        check(stSplit.shDac[0x1F] < 512 && stSplit.shDac[0x2F] < 512 && (stSplit.latch2038 & 0x08) == 0,
              "Split 6-2 enables SPLIT (shDac[0x1F] < 512) and SWAP ON (shDac[0x2F] < 512)");

        if (hasFactSeq) {
            initBoard.loadSysexFileToNvram("roms/factseq.syx");
            nv = initBoard.nvram();
            nv[0x0046] = 0x01;
            nv[0x0F61] = 0x00; // Select EXT CLOCK
            initBoard.setNvram(nv.data(), nv.size());
            initBoard.reset(false);
            initBoard.stepMicroseconds(200000);
            initBoard.pressPanelButtonBriefly(2, 5, 40); // SEQ.
            initBoard.stepMicroseconds(100000);
            initBoard.pressPanelButtonBriefly(4, 7, 40); // Sequence 1
            initBoard.stepMicroseconds(100000);
            initBoard.pressPanelButtonBriefly(2, 4, 40); // START/STOP
            initBoard.stepMicroseconds(100000);
            const bool extClkActive = (initBoard.masterCpu().iram(0x2C) & 0x01) != 0;
            const uint8_t clkBefore = initBoard.masterCpu().iram(0x2B);
            initBoard.stepMicroseconds(100000);
            const uint8_t clkFrozen = initBoard.masterCpu().iram(0x2B);
            for (int i = 0; i < 24; ++i) {
                initBoard.pulseExtClock();
                initBoard.stepMicroseconds(10000);
            }
            const uint8_t clkAfter = initBoard.masterCpu().iram(0x2B);
            std::printf("    EXT CLOCK (0x0F61=0x00): active=%d 0x2B=0x%02X->0x%02X->0x%02X\n",
                        extClkActive ? 1 : 0, clkBefore, clkFrozen, clkAfter);
            check(extClkActive && clkFrozen == clkBefore && clkAfter == 0x20,
                  "EXT CLOCK holds frozen without pulses and advances 24 PPQN ticks (0x2B -> 0x20) on 24 pulses");
        }
    }

    // Verify Stock 1984 Master ROM (boot, patch switch + INH, note-on/audio, initDefaultNvram, C+E+G)
    const bool hasStockRom = fileExists("roms/sx240mst_stock.bin");
    if (hasStockRom) {
        Sx240Board stockBoard;
        stockBoard.loadSysexFileToNvram("roms/factpres.syx");
        const bool stockOk = stockBoard.loadRomFiles("roms/sx240mst_stock.bin", "roms/sx240slv.bin");
        check(stockOk, "Loaded Stock 1984 Master ROM (roms/sx240mst_stock.bin)");
        if (stockOk) {
            stockBoard.stepMicroseconds(400000);
            const std::string stockVfd = stockBoard.decodeVfdAscii();
            std::printf("    Stock ROM VFD after boot: '%s'\n", stockVfd.c_str());
            check(stockVfd.find("MOVIN") != std::string::npos || stockVfd.find("        ") == std::string::npos,
                  "Stock 1984 Master ROM boots and drives 16-segment VFD display");

            const uint32_t stockInh0 = stockBoard.getVoiceBoardState().inhStrobeCount;
            stockBoard.pressPanelButtonBriefly(4, 6, 40); // A-2 (*STRING*)
            stockBoard.stepMicroseconds(150000);
            const std::string stockA2 = stockBoard.decodeVfdAscii();
            const uint32_t stockInh1 = stockBoard.getVoiceBoardState().inhStrobeCount;
            check(stockA2.find("STRING") != std::string::npos && stockInh1 > stockInh0,
                  "Stock 1984 Master ROM switches to A-2 (*STRING*) and pulses INH mute strobe");

            stockBoard.pressPanelButtonBriefly(4, 7, 40); // A-1 (*MOVIN*)
            stockBoard.stepMicroseconds(150000);
            AnalogEngine stockAnalog;
            stockAnalog.setSampleRate(48000.0);
            stockBoard.sendMidiMessage(noteOnA4, 3);
            stockBoard.stepMicroseconds(60000);
            const bool stockGated = stockBoard.getVoiceBoardState().gateLatch != 0;
            double sL = 0.0, sR = 0.0, sPk = 0.0, stockDiff = 0.0;
            renderAudioMs(stockBoard, stockAnalog, 300, 48000.0, sL, sR, sPk, stockDiff);
            const uint8_t noteOffA4[3] = { 0x80, 69, 0 };
            stockBoard.sendMidiMessage(noteOffA4, 3);
            stockBoard.stepMicroseconds(80000);
            const bool stockReleased = stockBoard.getVoiceBoardState().gateLatch == 0;
            std::printf("    Stock ROM audio (A4): gated=%d rmsL=%.4f rmsR=%.4f peak=%.4f released=%d\n",
                        stockGated ? 1 : 0, sL, sR, sPk, stockReleased ? 1 : 0);
            check(stockGated && sL > 0.01 && sR > 0.01 && sPk < 1.15 && stockReleased,
                  "Stock 1984 Master ROM gates MIDI note-on, renders audio, and releases cleanly");

            Sx240Board stockInit;
            stockInit.loadRomFiles("roms/sx240mst_stock.bin", "roms/sx240slv.bin");
            stockInit.stepMicroseconds(200000);
            const std::string stockInitVfd = stockInit.decodeVfdAscii();
            check(stockInitVfd.find("INIT") != std::string::npos && stockInitVfd.find("BASIC240") == std::string::npos,
                  "Stock 1984 Master ROM accepts initDefaultNvram() checksum (displays INIT, not BASIC240)");

            // Hold C2 + E2 + G2 (keys 0, 4, 7 -> 0x2108 == 0x91) across boot to enter factory C+E+G test mode
            stockInit.setKeyState(0, true);
            stockInit.setKeyState(4, true);
            stockInit.setKeyState(7, true);
            stockInit.reset(false);
            stockInit.releaseAllKeys();
            stockInit.stepMicroseconds(200000);
            // Advance past animated VFD/LED chase (PC=0x3805) to D/A 0V calibration (PC=0x3821)
            stockInit.setKeyState(0, true);
            stockInit.stepMicroseconds(40000);
            stockInit.setKeyState(0, false);
            stockInit.stepMicroseconds(150000);
            const std::string cegVfd = stockInit.decodeVfdAscii();
            std::printf("    Stock ROM C+E+G test mode VFD: '%s'\n", cegVfd.c_str());
            check(cegVfd.find("D/A") != std::string::npos,
                  "Stock 1984 Master ROM enters C+E+G factory calibration mode (D/A 0V)");
        }
    }
    if (!hasStockRom) {
        std::printf("  [skip] roms/sx240mst_stock.bin not present; skipping Stock Master ROM checks\n");
    }

    std::printf("=== SX-240 Hardware Verification finished: %d failures ===\n", gFails);
    return gFails;
}
