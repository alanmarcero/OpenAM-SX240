// Headless host verification + high-resolution PNG screenshot renderer for OpenAM-SX240.
// When ROMs are present, boots the real SX-240 Dual-8031 firmware and plays a C-maj9 chord on
// *STRING* (Bank A-2). When proprietary ROMs are absent (e.g. clean CI/BYOR checkout), populates an
// exact hardware-bit preview snapshot so the real JUCE UI renders crisply for visual verification.
#include "PluginEditor.h"
#include "PluginProcessor.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>

namespace {

struct SegGlyph {
    char ch;
    uint8_t hi;
    uint8_t lo;
};

constexpr SegGlyph kGlyphs[] = {
    { ' ', 0x00, 0x00 },
    { '*', 0x6C, 0x9A },
    { 'S', 0xC3, 0xA5 },
    { 'T', 0x0B, 0x02 },
    { 'R', 0xD3, 0xC8 },
    { 'I', 0x0B, 0x07 },
    { 'N', 0xB0, 0x68 },
    { 'G', 0xC3, 0x65 },
    { 'C', 0x83, 0x45 },
    { 'U', 0x90, 0x65 },
    { 'O', 0x93, 0x65 },
    { 'F', 0x83, 0xC0 },
    { '5', 0xC3, 0xA5 },
    { '4', 0xD0, 0xA0 }
};

void encodeDisplayText(const char* text8, std::array<uint8_t, 8>& hi, std::array<uint8_t, 8>& lo) {
    hi.fill(0);
    lo.fill(0);
    for (int pos = 0; pos < 8 && text8[pos] != '\0'; ++pos) {
        const int col = 7 - pos;
        for (const auto& g : kGlyphs) {
            if (g.ch == text8[pos]) {
                hi[col] = g.hi;
                lo[col] = g.lo;
                break;
            }
        }
    }
}

OpenAmSx240Processor::UiSnapshot makeHardwarePreviewSnapshot(const char* displayText) {
    OpenAmSx240Processor::UiSnapshot snap;
    snap.romsLoaded = true;
    snap.hasStockRom = true;
    snap.memProtectRelease = true;
    snap.hostClockSync = false;
    snap.firmware = OpenAmSx240Processor::FirmwareVariant::Tauntek;
    snap.masterVolume = 0.90f;
    snap.lowerVolume = 0.78f;
    snap.pitchBendLever = 0.0f;
    snap.modWheel = 0.28f;
    snap.statusText = "2x8031 TAUNTEK OK";
    snap.vfdAscii = displayText;
    snap.activeParamIdx = 11; // CUTOFF

    encodeDisplayText(displayText, snap.panel.vfdHi, snap.panel.vfdLo);

    // Bank A (panelLeds[3] bit 7) + Program 2 (panelLeds[4] bit 6)
    snap.panel.panelLeds[3] = 0x80;
    snap.panel.panelLeds[4] = 0x40;

    // CUTOFF parameter LED lit (paramLeds[1] bit 2)
    snap.panel.paramLeds[1] = 0x04;

    // 5 live SSM2044 voices + lush stereo MN3009 ensemble waveform
    snap.activeVoices = 0x1F;
    snap.voiceEnvs = { 0.88f, 0.82f, 0.76f, 0.84f, 0.79f, 0.0f, 0.0f, 0.0f };
    for (int i = 0; i < 128; ++i) {
        const float t = float(i) / 127.0f * 6.283185f;
        snap.scopeL[i] = 0.48f * std::sin(t * 2.0f) + 0.24f * std::sin(t * 5.0f + 0.7f) + 0.12f * std::sin(t * 9.0f);
        snap.scopeR[i] = 0.46f * std::sin(t * 2.0f + 0.9f) + 0.25f * std::sin(t * 5.0f + 2.1f) + 0.11f * std::cos(t * 8.0f);
    }

    // C-maj9 chord pressed on the 61-key keyboard (C3, G3, B3, D4, E4 -> indices 12, 19, 23, 26, 28)
    constexpr int kChordKeys[] = { 12, 19, 23, 26, 28 };
    for (int k : kChordKeys) {
        snap.keysDown[k] = true;
    }
    snap.peakL = 0.62f;
    snap.peakR = 0.58f;
    return snap;
}

int runUiSuiteVerification(OpenAmSx240Processor& proc) {
    int fails = 0;
    auto check = [&](bool cond, const char* msg) {
        if (!cond) {
            std::printf("SX240 VERIFY FAIL: %s\n", msg);
            ++fails;
        }
    };

    // 1. Phase 0: Mono buffer safety (128 & 2048 samples under stereo Bus 0 — never crash / OOB!)
    {
        for (int n : {128, 2048}) {
            juce::AudioBuffer<float> monoBuf(1, n);
            juce::MidiBuffer midi;
            midi.addEvent(juce::MidiMessage::noteOn(1, 60, uint8_t(100)), 0);
            proc.processBlock(monoBuf, midi);
            bool finite = true;
            for (int i = 0; i < n; ++i) {
                if (!std::isfinite(monoBuf.getSample(0, i))) finite = false;
            }
            check(finite, "Phase 0: Mono AudioBuffer (128 & 2048) processed safely without OOB");
        }
    }

    // 2. Phase 0: CC 120 / CC 123 intercepted IMMEDIATELY (not queued in ccRing_) and clears midiKeys_
    {
        juce::AudioBuffer<float> buf(2, 128);
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::noteOn(1, 48, uint8_t(100)), 0);
        proc.processBlock(buf, midi);
        check(proc.getUiSnapshot().keysDown[12], "Note On lights key 12 in snapshot");

        const size_t qBefore = proc.pendingCcQueueSizeForTesting();
        midi.clear();
        midi.addEvent(juce::MidiMessage::controllerEvent(1, 123, 0), 0);
        midi.addEvent(juce::MidiMessage::controllerEvent(1, 120, 0), 16);
        midi.addEvent(juce::MidiMessage::controllerEvent(1, 121, 0), 32);
        proc.processBlock(buf, midi);
        check(!proc.getUiSnapshot().keysDown[12], "Phase 0: CC 120/123 clears midiKeys_ immediately");
        check(proc.pendingCcQueueSizeForTesting() == qBefore,
              "Phase 0: CC 120/121/123 are never delayed through paced ccQueue_");
    }

    // 3. Phase 0: MidiOutFramer split SysEx + clock + CC
    {
        suite::MidiOutFramer<> framer;
        juce::MidiBuffer outMidi;
        const uint8_t stream[] = { 0xF0, 0x40, 0x00, 0xF8, 0x06, 0x01, 0xF7, 0xB0, 0x4A, 0x3F };
        for (uint8_t b : stream) framer.pushByteToMidiBuffer(b, 0, outMidi);
        int syxCount = 0, rtCount = 0, ccCount = 0;
        for (const auto meta : outMidi) {
            const auto msg = meta.getMessage();
            if (msg.isSysEx() && msg.getRawDataSize() == 6) ++syxCount;
            else if (msg.isMidiClock()) ++rtCount;
            else if (msg.isController() && msg.getControllerNumber() == 74 && msg.getControllerValue() == 63) ++ccCount;
        }
        check(syxCount == 1 && rtCount == 1 && ccCount == 1,
              "Phase 0: MidiOutFramer frames split SX-240 SysEx + clock + CC cleanly");
    }

    // 4. Phase 0-1: Clean v3 XML state + Undo/Redo + A/B + MIDI CC + Lock + ExtendedSettings round-trip
    proc.uiSetMasterVolume(0.72f);
    proc.uiSetLowerVolume(0.45f);
    if (auto* p = proc.apvts().getParameter("vcf_cutoff")) p->setValueNotifyingHost(p->convertTo0to1(82.0f));
    proc.pushUndoSnapshot("Cut 82");
    if (auto* p = proc.apvts().getParameter("vcf_cutoff")) p->setValueNotifyingHost(p->convertTo0to1(31.0f));
    proc.pushUndoSnapshot("Cut 31");
    check(proc.canUndo(), "Undo records SX-240 state snapshots");
    proc.performUndo();
    check(juce::roundToInt(proc.apvts().getRawParameterValue("vcf_cutoff")->load()) == 82,
          "Undo restores VCF Cutoff to 82");
    proc.performRedo();
    check(juce::roundToInt(proc.apvts().getRawParameterValue("vcf_cutoff")->load()) == 31,
          "Redo restores VCF Cutoff to 31");

    proc.selectAbSlot(1);
    if (auto* p = proc.apvts().getParameter("vcf_res")) p->setValueNotifyingHost(p->convertTo0to1(77.0f));
    proc.selectAbSlot(0);
    check(juce::roundToInt(proc.apvts().getRawParameterValue("vcf_res")->load()) == 10,
          "A/B Compare restores Slot A VCF Resonance");

    if (auto* coarse = proc.apvts().getParameter("dco2_coarse")) {
        check(coarse->getText(coarse->convertTo0to1(49.0f), 8) == "0"
                  && coarse->getText(coarse->convertTo0to1(50.0f), 8) == "+1"
                  && coarse->getText(coarse->convertTo0to1(0.0f), 8) == "-49"
                  && juce::roundToInt(coarse->convertFrom0to1(coarse->getValueForText("+3"))) == 52,
              "DCO2 Coarse reads as the offset from 49 that the display shows");
    }

    proc.midiCc().assignCc("vcf_cutoff", 74);
    proc.midiCc().setLocked("vcf_res", true);
    auto ext = proc.getExtendedSettings();
    ext.rt.ignoreProgramChange = true;
    ext.rt.midiChannelFilter = 2;
    ext.rt.vintageDrift = 0.50f;
    ext.theme = suite::UiTheme::HighContrast;
    proc.applyExtendedSettings(ext);
    proc.setCurrentProgram(19);
    proc.swapUpperLower();

    juce::MemoryBlock stateBlob;
    proc.getStateInformation(stateBlob);
    auto xml = juce::AudioProcessor::getXmlFromBinary(stateBlob.getData(), int(stateBlob.getSize()));
    check(xml != nullptr && xml->hasTagName("OpenSX240State"), "State serializes clean v3 <OpenSX240State> XML");

    OpenAmSx240Processor proc2;
    proc2.prepareToPlay(48000.0, 256);
    proc2.setStateInformation(stateBlob.getData(), int(stateBlob.getSize()));
    check(proc2.getCurrentProgram() == 19, "v3 state restores program 19");
    check(juce::roundToInt(proc2.apvts().getRawParameterValue("vcf_cutoff")->load()) == 31,
          "v3 state restores APVTS VCF Cutoff");
    check(proc2.midiCc().assignment("vcf_cutoff") == 74 && proc2.midiCc().isLocked("vcf_res"),
          "v3 state restores MIDI CC mapping and parameter lock");
    check(proc2.getExtendedSettings().rt.ignoreProgramChange
          && proc2.getExtendedSettings().rt.midiChannelFilter == 2
          && proc2.getExtendedSettings().theme == suite::UiTheme::HighContrast,
          "v3 state restores ExtendedSettings");
    proc2.selectAbSlot(1);
    check(juce::roundToInt(proc2.apvts().getRawParameterValue("vcf_res")->load()) == 77,
          "v3 state restores A/B Compare Slot B");

    // 5. Phase 1: PatchBankManager, .syx export, .zip pack export
    {
        const auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sx240_verify_tmp");
        tmpDir.createDirectory();
        const auto syxFile = tmpDir.getChildFile("sx240.syx");
        const auto zipFile = tmpDir.getChildFile("sx240.zip");
        check(proc.savePatchesSysexFile(syxFile) && syxFile.getSize() > 1000,
              "Phase 1: savePatchesSysexFile exports full 48-patch SX-240 SysEx bank");
        check(proc.exportPatchPackZip(zipFile) && zipFile.existsAsFile() && zipFile.getSize() > 64,
              "Phase 1: exportPatchPackZip writes valid .zip archive");
        proc.patchManager().setDatabaseFile(tmpDir.getChildFile("patch-db.json"));
        proc.rebuildPatchManagerBanks();
        const auto& banks = proc.patchManager().banks();
        const bool hasBundledFirst = banks.size() >= 3
            && banks[0].name == "Alan M Bank A"
            && banks[0].readOnly
            && banks[0].patches.size() == 48
            && banks[0].patches[0].name == "A-1 BA01A101"
            && banks[0].patches[0].stdCategory == "Bass"
            && banks[0].patches[47].name == "F-8 PLJP0864"
            && banks[1].id == "hw_nvram"
            && banks[1].patches.size() == 48;
        check(hasBundledFirst,
              "Phase 1: PatchBankManager exposes read-only Alan M Bank A (48) ahead of NVRAM (48) and User banks");

        juce::File discoveredFactSyx;
        {
            const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
            const juce::File dirs[] = {
                exeDir.getChildFile("roms"),
                exeDir,
                juce::File::getCurrentWorkingDirectory().getChildFile("roms"),
                juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                    .getChildFile("OpenAM-SX240").getChildFile("roms"),
                juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("Downloads")
            };
            for (const auto& d : dirs) {
                for (const char* name : { "factpres.syx", "patches1.syx" }) {
                    const auto candidate = d.getChildFile(name);
                    if (candidate.existsAsFile() && candidate.getSize() > 0) {
                        discoveredFactSyx = candidate;
                        break;
                    }
                }
                if (discoveredFactSyx.existsAsFile()) break;
            }
        }
        if (discoveredFactSyx.existsAsFile()) {
            const size_t expectedSyx = size_t(sx240::Sx240Board::kNumPatches) * sx240::Sx240Board::kPatchFrameBytes;
            const bool hasSx240Factory = banks.size() >= 4
                && banks[2].id == "factory_sx240"
                && banks[2].name == "SX-240 Factory (" + discoveredFactSyx.getFileName() + ")"
                && banks[2].kind == suite::BankKind::Factory
                && banks[2].readOnly
                && (size_t(discoveredFactSyx.getSize()) < expectedSyx || banks[2].patches.size() == 48);
            check(hasSx240Factory,
                  "Phase 1: PatchBankManager exposes discovered factpres.syx/patches1.syx as read-only factory_sx240");
            if (hasSx240Factory) {
                check(!proc.renameUserPatchBank("factory_sx240", "Renamed")
                      && !proc.deleteUserPatchBank("factory_sx240"),
                      "Phase 1: Discovered factory_sx240 bank cannot be renamed or deleted");
            }
        }

        if (hasBundledFirst) {
            const auto bundledId = banks[0].id;
            const auto bundledPatch = banks[0].patches[0];
            check(!proc.renameUserPatchBank(bundledId, "Renamed")
                  && !proc.deleteUserPatchBank(bundledId),
                  "Phase 1: Bundled Alan M Bank A cannot be renamed or deleted");
            const auto prevNames = proc.getAllPatchNames();
            const int activeSlot = proc.getCurrentProgram();
            check(proc.loadPatchRecord(bundledPatch),
                  "Phase 1: Loading a bundled Alan M Bank A patch succeeds");
            const auto nextNames = proc.getAllPatchNames();
            bool othersIntact = true;
            for (int i = 0; i < 48; ++i) {
                if (i != activeSlot && nextNames[size_t(i)] != prevNames[size_t(i)]) othersIntact = false;
            }
            check(activeSlot >= 0 && activeSlot < 48
                  && nextNames[size_t(activeSlot)] == "BA01A101"
                  && othersIntact
                  && !proc.patchManager().banks().empty()
                  && proc.patchManager().banks()[0].name == "Alan M Bank A",
                  "Phase 1: Loading a bundled patch updates only the active NVRAM slot and preserves bank order");

            const auto& postBanks = proc.patchManager().banks();
            if (discoveredFactSyx.existsAsFile() && postBanks.size() >= 4
                && postBanks[2].id == "factory_sx240" && !postBanks[2].patches.empty()) {
                const auto factPatch = postBanks[2].patches[0];
                check(proc.loadPatchRecord(factPatch),
                      "Phase 1: Loading a discovered factory_sx240 patch succeeds");
                const auto afterFact = proc.getAllPatchNames();
                bool factOthersIntact = true;
                for (int i = 0; i < 48; ++i) {
                    if (i != activeSlot && afterFact[size_t(i)] != nextNames[size_t(i)]) factOthersIntact = false;
                }
                check(juce::String(afterFact[size_t(activeSlot)]).trim()
                          == factPatch.name.fromFirstOccurrenceOf(" ", false, false)
                      && factOthersIntact,
                      "Phase 1: Loading a factory_sx240 patch updates only the active NVRAM slot");
            }
        }

        // Fresh boot NVRAM seeding with Alan M Bank A, frame-0 toolbar sync, program stepping,
        // loadSysexFile() hw_nvram refresh, and setStateInformation() overriding startup NVRAM.
        {
            auto freshPtr = std::make_unique<OpenAmSx240Processor>();
            auto& fresh = *freshPtr;
            fresh.prepareToPlay(48000.0, 256);
            const auto freshNames = fresh.getAllPatchNames();
            const auto& freshBanks = fresh.patchManager().banks();
            check(fresh.getCurrentProgram() == 0
                  && fresh.getProgramName(0) == "A-1 BA01A101"
                  && freshNames[0] == "BA01A101"
                  && freshBanks.size() >= 2 && freshBanks[1].id == "hw_nvram"
                  && freshBanks[1].patches.size() == 48
                  && freshBanks[1].patches[0].name == "A-1 BA01A101"
                  && fresh.patchManager().recents().isEmpty()
                  && !fresh.lastSessionForTesting().isDirty(),
                  "Startup: Fresh processor boots at program 0 with Alan M Bank A (BA01A101) cleanly");
            if (fresh.getUiSnapshot().romsLoaded) {
                check(fresh.getUiSnapshot().vfdAscii == "BA01A101",
                      "Startup: Fresh processor VFD displays BA01A101 with live ROMs");
            }
            {
                std::unique_ptr<OpenAmSx240Editor> freshEd(static_cast<OpenAmSx240Editor*>(fresh.createEditor()));
                juce::String toolbarPatchText;
                for (int i = 0; freshEd && i < freshEd->getNumChildComponents() && toolbarPatchText.isEmpty(); ++i) {
                    const auto* child = freshEd->getChildComponent(i);
                    for (int j = 0; j < child->getNumChildComponents(); ++j) {
                        if (const auto* btn = dynamic_cast<const juce::TextButton*>(child->getChildComponent(j));
                            btn != nullptr && btn->getTitle() == "Patch Browser") {
                            toolbarPatchText = btn->getButtonText();
                            break;
                        }
                    }
                }
                check(toolbarPatchText == "A-1 BA01A101  v",
                      "Startup: Editor frame 0 toolbar displays 'A-1 BA01A101  v' before first timer tick");
            }

            fresh.setCurrentProgram(1);
            check(fresh.getCurrentProgram() == 1 && fresh.getProgramName(1) == "A-2 BA01A102",
                  "Startup: setCurrentProgram(1) selects Alan M Bank A A-2 BA01A102");
            fresh.setCurrentProgram(47);
            check(fresh.getCurrentProgram() == 47 && fresh.getProgramName(47) == "F-8 PLJP0864",
                  "Startup: setCurrentProgram(47) selects Alan M Bank A F-8 PLJP0864");

            juce::MemoryBlock altSyxBytes;
            const size_t frameBytes = sx240::Sx240Board::kPatchFrameBytes;
            const size_t bankBytes = size_t(sx240::Sx240Board::kNumPatches) * frameBytes;
            const bool loadedAlt = syxFile.loadFileAsData(altSyxBytes) && altSyxBytes.getSize() >= bankBytes;
            check(loadedAlt, "Startup: Exported 48-patch SysEx bank loaded for state-override check");
            if (loadedAlt) {
                // Copy slot 47 (PLJP0864) into slot 0 so the test works with or without factpres.syx.
                auto* dst = static_cast<uint8_t*>(altSyxBytes.getData());
                std::memcpy(dst, dst + 47 * frameBytes, frameBytes);
                dst[4] = 0;
                const auto altSyxFile = tmpDir.getChildFile("alt_slot0.syx");
                altSyxFile.replaceWithData(altSyxBytes.getData(), altSyxBytes.getSize());

                auto altProcPtr = std::make_unique<OpenAmSx240Processor>();
                auto& altProc = *altProcPtr;
                altProc.prepareToPlay(48000.0, 256);
                check(altProc.loadSysexFile(altSyxFile)
                      && altProc.getProgramName(0) == "A-1 PLJP0864"
                      && altProc.patchManager().banks()[1].patches[0].name == "A-1 PLJP0864",
                      "Phase 1: loadSysexFile refreshes hw_nvram bank in PatchBankManager");
                altProc.setCurrentProgram(3);
                juce::MemoryBlock altState;
                altProc.getStateInformation(altState);

                fresh.setStateInformation(altState.getData(), int(altState.getSize()));
                check(fresh.getCurrentProgram() == 3
                      && fresh.getProgramName(0) == "A-1 PLJP0864"
                      && fresh.patchManager().banks()[1].patches[0].name == "A-1 PLJP0864",
                      "Startup: setStateInformation overrides startup NVRAM and refreshes hw_nvram");
            }
        }
        tmpDir.deleteRecursively();
    }

    // 5b. Regressions: zeroLatencyMode PDC, parameter lock protection on initPatch, LastSessionState restart recall
    {
        auto sLat = proc2.getExtendedSettings();
        sLat.rt.limiterMode = int(suite::SafetyLimiter::Mode::Lookahead);
        sLat.rt.zeroLatencyMode = false;
        proc2.applyExtendedSettings(sLat);
        check(proc2.getLatencySamples() == suite::SafetyLimiter::kLookaheadSamples,
              "Regression: Lookahead limiter reports 64-sample PDC latency");
        sLat.rt.zeroLatencyMode = true;
        proc2.applyExtendedSettings(sLat);
        check(proc2.getLatencySamples() == 0,
              "Regression: zeroLatencyMode forces 0-sample PDC latency");

        // Multi-bus Lookahead PDC alignment: Output, Upper Voices, and Lower Voices must align to 0 samples
        // (64-sample delay in Lookahead vs 0 samples in Brickwall/Off) across 44.1, 48, and 96 kHz.
        if (proc.getUiSnapshot().romsLoaded) {
            for (double testSr : { 44100.0, 48000.0, 96000.0 }) {
                auto measureFirstActive = [&](suite::SafetyLimiter::Mode mode, int& latOut,
                                              int& mainIdx, int& upperIdx, int& lowerIdx) {
                    OpenAmSx240Processor p;
                    auto layout = p.getBusesLayout();
                    layout.outputBuses.getReference(0) = juce::AudioChannelSet::stereo();
                    layout.outputBuses.getReference(1) = juce::AudioChannelSet::stereo();
                    layout.outputBuses.getReference(2) = juce::AudioChannelSet::stereo();
                    p.setBusesLayout(layout);
                    p.prepareToPlay(testSr, 256);
                    auto s = p.getExtendedSettings();
                    s.rt.limiterMode = int(mode);
                    s.rt.zeroLatencyMode = false;
                    s.rt.masterVolumeDb = 0.0f;
                    p.applyExtendedSettings(s);
                    latOut = p.getLatencySamples();

                    // Switch to Split 6-2 (nvram[0x0046] = 0x44) so both Upper and Lower voices emit audio.
                    juce::MemoryBlock st;
                    p.getStateInformation(st);
                    if (auto stXml = juce::AudioProcessor::getXmlFromBinary(st.getData(), int(st.getSize()))) {
                        juce::MemoryOutputStream nvStream;
                        if (juce::Base64::convertFromBase64(nvStream, stXml->getStringAttribute("nvramB64"))
                            && nvStream.getDataSize() == 8192) {
                            auto* nvBytes = static_cast<uint8_t*>(const_cast<void*>(nvStream.getData()));
                            nvBytes[0x0046] = 0x44;
                            stXml->setAttribute("nvramB64", juce::Base64::toBase64(nvBytes, 8192));
                            stXml->removeAttribute("machineSnapB64");
                            juce::MemoryBlock patched;
                            juce::AudioProcessor::copyXmlToBinary(*stXml, patched);
                            p.setStateInformation(patched.getData(), int(patched.getSize()));
                        }
                    }
                    juce::AudioBuffer<float> warm(6, 256);
                    juce::MidiBuffer emptyMidi;
                    const int warmBlocks = std::max(16, int(testSr * 0.25 / 256.0));
                    for (int b = 0; b < warmBlocks; ++b) {
                        p.processBlock(warm, emptyMidi);
                    }

                    const int totalSamples = 2048;
                    juce::AudioBuffer<float> buf(6, totalSamples);
                    juce::MidiBuffer midi;
                    for (int ch : { 1, 2 }) {
                        for (int note : { 36, 48, 60, 72, 84 }) {
                            midi.addEvent(juce::MidiMessage::noteOn(ch, note, uint8_t(110)), 0);
                        }
                    }
                    p.uiSetKey(4, true);
                    p.uiSetKey(40, true);
                    p.processBlock(buf, midi);

                    auto firstOnset = [&](int ch0, int ch1) {
                        for (int i = 0; i < totalSamples; ++i) {
                            if (std::fabs(buf.getSample(ch0, i)) > 1e-5f || std::fabs(buf.getSample(ch1, i)) > 1e-5f) {
                                return i;
                            }
                        }
                        return -1;
                    };
                    mainIdx = firstOnset(0, 1);
                    upperIdx = firstOnset(2, 3);
                    lowerIdx = firstOnset(4, 5);
                };
                int latLook = -1, mLook = -1, uLook = -1, lLook = -1;
                int latBrk = -1, mBrk = -1, uBrk = -1, lBrk = -1;
                measureFirstActive(suite::SafetyLimiter::Mode::Lookahead, latLook, mLook, uLook, lLook);
                measureFirstActive(suite::SafetyLimiter::Mode::Brickwall, latBrk, mBrk, uBrk, lBrk);
                const bool lookOk = (latLook == suite::SafetyLimiter::kLookaheadSamples)
                                 && (latBrk == 0)
                                 && (mBrk >= 0 && uBrk >= 0 && lBrk >= 0)
                                 && (mLook - mBrk == suite::SafetyLimiter::kLookaheadSamples)
                                 && (uLook - uBrk == suite::SafetyLimiter::kLookaheadSamples)
                                 && (lLook - lBrk == suite::SafetyLimiter::kLookaheadSamples);
                if (!lookOk) {
                    std::printf("  PDC detail sr=%.0f: lat=%d/%d main=%d/%d upper=%d/%d lower=%d/%d\n",
                                testSr, latLook, latBrk, mLook, mBrk, uLook, uBrk, lLook, lBrk);
                }
                check(lookOk, "Regression: Multi-bus Lookahead PDC delays Upper/Lower aux buses identically to Main");
            }
        }

        if (auto* p = proc2.apvts().getParameter("vcf_res")) p->setValueNotifyingHost(p->convertTo0to1(68.0f));
        proc2.midiCc().setLocked("vcf_res", true);
        proc2.initPatch();
        check(juce::roundToInt(proc2.apvts().getRawParameterValue("vcf_res")->load()) == 68,
              "Regression: initPatch preserves locked vcf_res parameter");

        // lockMasterSection preservation across setStateInformation()
        auto sLock = proc2.getExtendedSettings();
        sLock.rt.lockMasterSection = true;
        sLock.rt.masterVolumeDb = -5.5f;
        sLock.rt.limiterMode = int(suite::SafetyLimiter::Mode::SoftClip);
        sLock.rt.limiterCeilingDb = -1.2f;
        proc2.applyExtendedSettings(sLock);
        proc2.uiSetMasterVolume(0.38f);
        proc2.setStateInformation(stateBlob.getData(), int(stateBlob.getSize()));
        const auto afterLock = proc2.getExtendedSettings();
        check(afterLock.rt.lockMasterSection
                  && std::fabs(afterLock.rt.masterVolumeDb - (-5.5f)) < 0.05f
                  && afterLock.rt.limiterMode == int(suite::SafetyLimiter::Mode::SoftClip)
                  && std::fabs(afterLock.rt.limiterCeilingDb - (-1.2f)) < 0.05f
                  && std::fabs(proc2.apvts().getRawParameterValue("master_vol")->load() - 0.38f) < 0.02f,
              "Regression: lockMasterSection preserves master volume, limiter, ceiling, and APVTS master_vol across setStateInformation()");

        const auto tmpSess = juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("sx240_sess_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()) + ".bin");
        {
            OpenAmSx240Processor pA;
            pA.lastSessionForTesting().enableForTesting(tmpSess);
            pA.setCurrentProgram(11);
            if (auto* p = pA.apvts().getParameter("vcf_cutoff")) p->setValueNotifyingHost(p->convertTo0to1(74.0f));
            check(pA.lastSessionForTesting().isDirty(), "Regression: LastSessionState marked dirty on edit");
        }
        check(tmpSess.existsAsFile(), "Regression: LastSessionState flushed on shutdown");
        {
            OpenAmSx240Processor pB;
            pB.lastSessionForTesting().enableForTesting(tmpSess);
            check(pB.getCurrentProgram() == 11, "Regression: LastSessionState recalled program 11");
            check(juce::roundToInt(pB.apvts().getRawParameterValue("vcf_cutoff")->load()) == 74,
                  "Regression: LastSessionState recalled vcf_cutoff=74");
        }
        tmpSess.deleteFile();
#if JUCE_MAC
        check(proc.lastSessionForTesting().standaloneSettingsFile()
                  == juce::File("~/Library/Application Support/OpenAM-SX240.settings"),
              "Regression: LastSessionState checks the settings file that the Standalone app writes");
#endif
        check(suite::LastSessionState::isPluginHelperProcessName("auvaltool")
                  && suite::LastSessionState::isPluginHelperProcessName("pluginval")
                  && suite::LastSessionState::isPluginHelperProcessName("vst3plugintesthost")
                  && suite::LastSessionState::isPluginHelperProcessName("python")
                  && suite::LastSessionState::isPluginHelperProcessName("python3")
                  && suite::LastSessionState::isPluginHelperProcessName("python3.12")
                  && suite::LastSessionState::isPluginHelperProcessName("pythonw")
                  && !suite::LastSessionState::isPluginHelperProcessName("reaper"),
              "Regression: auval, pluginval, VST3 test host, and python helpers do not write the last session");
    }

    {
        std::unique_ptr<OpenAmSx240Editor> ed(static_cast<OpenAmSx240Editor*>(proc.createEditor()));
        check(ed != nullptr, "Geometry editor creates");
        if (ed) {
            ed->setKeyboardVisible(true);
            const int chromeH = OpenAmSx240Editor::kToolbarH + OpenAmSx240Editor::kHoverH;
            ed->setSize(sx240ui::Sx240Panel::kLogicalW, sx240ui::Sx240Panel::kLogicalH + chromeH);
            const auto report = ed->panel().runGeometrySelfTest();
            check(report.isEmpty(), report.toRawUTF8());
            // Right-click the master volume slider (logical rect 56, 60, 24, 102 at scale 1).
            auto& panel = ed->panel();
            const juce::Point<float> volCentre(68.0f, 111.0f);
            const auto now = juce::Time::getCurrentTime();
            panel.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), volCentre,
                                             juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier),
                                             juce::MouseInputSource::defaultPressure, 0.0f, 0.0f, 0.0f, 0.0f,
                                             &panel, &panel, now, volCentre, now, 1, false));
            const auto visibleMenu = []() -> juce::Component* {
                auto& desktop = juce::Desktop::getInstance();
                for (int i = 0; i < desktop.getNumComponents(); ++i)
                    if (auto* c = desktop.getComponent(i); c->getName() == "menu" && c->isVisible()) return c;
                return nullptr;
            };
            const int menuX = visibleMenu() != nullptr ? visibleMenu()->getScreenX() : -1;
            const int sliderX = panel.getScreenX() + 56;
            if (std::abs(menuX - sliderX) > 1)
                std::printf("  Volume menu x=%d, slider x=%d\n", menuX, sliderX);
            check(std::abs(menuX - sliderX) <= 1, "Volume slider menu opens at the slider, not at the panel edge");
            juce::PopupMenu::dismissAllActiveMenus();

            suite::AnalogUnisonStrip* strip = nullptr;
            for (auto* child : panel.getChildren())
                if (auto* s = dynamic_cast<suite::AnalogUnisonStrip*>(child)) strip = s;
            juce::PopupMenu quick;
            if (strip != nullptr) strip->buildAnalogModeMenu(quick);
            int midiItem = 0;
            for (juce::PopupMenu::MenuItemIterator it(quick); it.next();)
                if (it.getItem().text == "Lock / MIDI CC...") midiItem = it.getItem().itemID;
            if (midiItem != 0) strip->applyAnalogModeMenuResult(midiItem);
            check(midiItem != 0 && visibleMenu() != nullptr, "ANALOG quick menu opens the Lock / MIDI CC menu");
            juce::PopupMenu::dismissAllActiveMenus();

            // A stretched logical-size frame only doubles its pixels at 2x, so every 2x2 block is flat.
            juce::Image img(juce::Image::ARGB, panel.getWidth() * 2, panel.getHeight() * 2, true);
            {
                juce::Graphics g(img);
                g.addTransform(juce::AffineTransform::scale(2.0f));
                panel.paintEntireComponent(g, false);
            }
            int blocks = 0, flat = 0;
            for (int y = 0; y + 1 < img.getHeight(); y += 2)
                for (int x = 0; x + 1 < img.getWidth(); x += 2, ++blocks) {
                    const auto c = img.getPixelAt(x, y);
                    if (img.getPixelAt(x + 1, y) == c && img.getPixelAt(x, y + 1) == c && img.getPixelAt(x + 1, y + 1) == c) ++flat;
                }
            std::printf("  2x paint: %d of %d 2x2 blocks flat\n", flat, blocks);
            check(flat < blocks * 9 / 10, "Panel paints at 2x device pixels instead of doubling a 1x frame");
        }
    }

    // 6. Phase 1 & 3: QWERTY default OFF, collapsible keyboard, overlays open/paint/close cleanly
    {
        std::unique_ptr<OpenAmSx240Editor> ed(static_cast<OpenAmSx240Editor*>(proc2.createEditor()));
        check(ed != nullptr, "Editor creates cleanly");
        if (ed) {
            check(!ed->getWantsKeyboardFocus() && !ed->panel().getWantsKeyboardFocus(),
                  "Phase 1: QWERTY keyboard capture defaults OFF in plugin editor");
            ed->setKeyboardVisible(false);
            check(!ed->panel().isKeyboardVisible()
                  && ed->panel().currentLogicalH() == sx240ui::Sx240Panel::kNoKbH,
                  "Phase 1: Collapsible on-screen keyboard hides cleanly");
            ed->setKeyboardVisible(true);
            ed->setBrowserOverlayVisible(true);
            { juce::Image img(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true); juce::Graphics g(img); ed->paintEntireComponent(g, false); }
            ed->setBrowserOverlayVisible(false);
            ed->setSettingsOverlayVisible(true);
            { juce::Image img(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true); juce::Graphics g(img); ed->paintEntireComponent(g, false); }
            ed->setSettingsOverlayVisible(false);
            ed->setParamOverlayVisible(true);
            { juce::Image img(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true); juce::Graphics g(img); ed->paintEntireComponent(g, false); }
            juce::Slider* cutoff = nullptr;
            for (auto* child : ed->getChildren())
                for (auto* grandChild : child->getChildren())
                    if (auto* s = dynamic_cast<juce::Slider*>(grandChild); s != nullptr && s->getTitle() == "VCF Cutoff") cutoff = s;
            check(cutoff != nullptr, "Param overlay shows a VCF Cutoff slider");
            if (cutoff != nullptr) {
                const auto mouse = [&](juce::ModifierKeys mods, float x) {
                    const juce::Point<float> pos(x, float(cutoff->getHeight()) * 0.5f);
                    const auto now = juce::Time::getCurrentTime();
                    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), pos, mods,
                                            juce::MouseInputSource::defaultPressure, 0.0f, 0.0f, 0.0f, 0.0f,
                                            cutoff, cutoff, now, pos, now, 1, false);
                };
                const juce::ModifierKeys rightClick(juce::ModifierKeys::rightButtonModifier);
                const juce::ModifierKeys altClick(juce::ModifierKeys::altModifier | juce::ModifierKeys::leftButtonModifier);
                auto* param = proc2.apvts().getParameter("vcf_cutoff");
                const float before = param->getValue();
                cutoff->mouseDown(mouse(rightClick, 2.0f));
                cutoff->mouseUp(mouse(rightClick, 2.0f));
                cutoff->mouseDown(mouse(altClick, 40.0f));
                cutoff->mouseDrag(mouse(altClick, 140.0f));
                cutoff->mouseUp(mouse(altClick, 140.0f));
                if (param->getValue() != before)
                    std::printf("  Param overlay: vcf_cutoff %.4f -> %.4f\n", double(before), double(param->getValue()));
                check(param->getValue() == before, "Param overlay: right-click and Alt-drag leave the slider value unchanged");
            }
            ed->setParamOverlayVisible(false);

            // Verify PatchBrowser Close ignores right-click and Alt-click + 2px drag (TX81Z-c13)
            ed->setBrowserOverlayVisible(true);
            juce::Component* browserClose = nullptr;
            for (auto* c : ed->getChildren())
                for (auto* sub : c->getChildren())
                    if (auto* tb = dynamic_cast<juce::TextButton*>(sub); tb != nullptr && tb->getButtonText() == "Close")
                        browserClose = tb;
            check(browserClose != nullptr, "PatchBrowser Close button found");
            if (browserClose != nullptr) {
                juce::Component::SafePointer<juce::Component> safeClose(browserClose);
                const auto now = juce::Time::getCurrentTime();
                for (const auto mod : { juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier),
                                        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier) }) {
                    if (safeClose == nullptr) break;
                    safeClose->mouseDown({ juce::Desktop::getInstance().getMainMouseSource(), { 8.0f, 8.0f }, mod,
                                           1.0f, 0.0f, 0.0f, 0.0f, 0.0f, safeClose, safeClose, now, { 8.0f, 8.0f }, now, 1, false });
                    safeClose->mouseDrag({ juce::Desktop::getInstance().getMainMouseSource(), { 10.0f, 9.0f }, mod,
                                           1.0f, 0.0f, 0.0f, 0.0f, 0.0f, safeClose, safeClose, now, { 8.0f, 8.0f }, now, 1, false });
                    safeClose->mouseUp({ juce::Desktop::getInstance().getMainMouseSource(), { 10.0f, 9.0f }, mod,
                                         1.0f, 0.0f, 0.0f, 0.0f, 0.0f, safeClose, safeClose, now, { 8.0f, 8.0f }, now, 1, false });
                }
                const bool stayedOpen = (safeClose != nullptr && safeClose->isVisible());
                if (safeClose != nullptr) {
                    const juce::ModifierKeys leftMod(juce::ModifierKeys::leftButtonModifier);
                    safeClose->mouseDown({ juce::Desktop::getInstance().getMainMouseSource(), { 8.0f, 8.0f }, leftMod,
                                           1.0f, 0.0f, 0.0f, 0.0f, 0.0f, safeClose, safeClose, now, { 8.0f, 8.0f }, now, 1, false });
                    safeClose->mouseUp({ juce::Desktop::getInstance().getMainMouseSource(), { 8.0f, 8.0f }, leftMod,
                                         1.0f, 0.0f, 0.0f, 0.0f, 0.0f, safeClose, safeClose, now, { 8.0f, 8.0f }, now, 1, false });
                }
                check(stayedOpen && (safeClose == nullptr || !safeClose->isVisible()),
                      "PatchBrowser Close ignores right-click and Alt-click + 2px drag");
            }
            ed->setBrowserOverlayVisible(false);
        }

        // Verify VFD decoder (SX240-c9), formatted text parsing (ATC1-c11), bipolar center Value menu (VA-c11), and panel LEDs (SX240-c7/c8)
        {
            sx240::Sx240Board vfdBoard;
            auto vfdSnap = vfdBoard.saveSnapshot();
            vfdSnap.panel.vfdHi = { 0x20, 0x04, 0x0D, 0xCE, 0xCB, 0x18, 0x00, 0x00 };
            vfdSnap.panel.vfdLo = { 0x10, 0x08, 0x37, 0xB3, 0xA7, 0x00, 0x00, 0x00 };
            vfdBoard.loadSnapshot(vfdSnap);
            check(vfdBoard.decodeVfdAscii() == "  \"$%&<>",
                  "SX240-c9: VFD 16-segment decoder maps double quote and naming symbols accurately");

            auto* cut = proc2.apvts().getParameter("vcf_cutoff");
            auto* crs = proc2.apvts().getParameter("dco2_coarse");
            auto* mv = proc2.apvts().getParameter("master_vol");
            check(cut != nullptr && juce::roundToInt(cut->convertFrom0to1(cut->getValueForText("50 / 99"))) == 50,
                  "vcf_cutoff parses formatted '50 / 99' text without concatenating digits");
            check(crs != nullptr && juce::roundToInt(crs->convertFrom0to1(crs->getValueForText("-12"))) == 37
                      && juce::roundToInt(crs->convertFrom0to1(crs->getValueForText("12"))) == 61
                      && juce::roundToInt(crs->convertFrom0to1(crs->getValueForText("0"))) == 49,
                  "Bipolar dco2_coarse parses signed and unsigned formatted values");
            check(mv != nullptr && std::fabs(mv->convertFrom0to1(mv->getValueForText("85 %")) - 0.85f) < 0.01f,
                  "master_vol parses formatted percentage text accurately");

            juce::PopupMenu valMenu;
            std::vector<float> vals;
            proc2.midiCc().addValueMenuItems(valMenu, "dco2_coarse", vals);
            bool hasZeroCenter = false;
            for (juce::PopupMenu::MenuItemIterator it(valMenu); it.next();)
                if (it.getItem().text == "0") hasZeroCenter = true;
            check(hasZeroCenter, "Bipolar 0..99 Value submenu includes center 0 (49)");

            if (proc.getUiSnapshot().romsLoaded) {
                OpenAmSx240Processor ledProc;
                ledProc.setPlayConfigDetails(0, 2, 48000.0, 512);
                ledProc.prepareToPlay(48000.0, 512);
                juce::AudioBuffer<float> ledBuf(2, 512);
                juce::MidiBuffer ledMidi;
                auto pumpLed = [&](int blocks) {
                    for (int b = 0; b < blocks; ++b) {
                        ledBuf.clear();
                        ledProc.processBlock(ledBuf, ledMidi);
                    }
                };
                pumpLed(10);

                // Master ROM 0x188D (JB 2E, 0x1891; RET) lights LFO START (panelLeds[2] bit 7) while held
                // whenever LFO DISABLE (bit 2E = panelLeds[2] bit 6, lit on startup patch A-1) is active.
                check((ledProc.getUiSnapshot().panel.panelLeds[2] & 0x40) != 0,
                      "Startup patch A-1 begins with LFO DISABLE (panelLeds[2] bit 6) active");
                ledProc.uiSetPanelButton(2, 7, true);
                pumpLed(15);
                const bool lfoStartLit = (ledProc.getUiSnapshot().panel.panelLeds[2] & 0x80) != 0;
                ledProc.uiSetPanelButton(2, 7, false);
                pumpLed(15);
                const bool lfoStartOff = (ledProc.getUiSnapshot().panel.panelLeds[2] & 0x80) == 0;
                ledProc.uiPressPanelButton(2, 6, 80);
                pumpLed(24);
                const bool lfoDisableCleared = (ledProc.getUiSnapshot().panel.panelLeds[2] & 0x40) == 0;
                check(lfoStartLit && lfoStartOff && lfoDisableCleared,
                      "SX240-c7: LFO START lights panelLeds[2] bit 7 while held and LFO DISABLE toggles bit 6");

                // TAPE ENABLE enters tape mode (lighting panelLeds[0] bit 2) and pressing TAPE ENABLE again displays BREAK (1.5 s) and exits.
                ledProc.uiSetMemoryProtectRelease(true);
                pumpLed(4);
                ledProc.uiPressPanelButton(0, 2, 80);
                pumpLed(24);
                const bool tapeLit = (ledProc.getUiSnapshot().panel.panelLeds[0] & 0x04) != 0;
                ledProc.uiPressPanelButton(0, 2, 80);
                pumpLed(165);
                const bool tapeOff = (ledProc.getUiSnapshot().panel.panelLeds[0] & 0x04) == 0;
                check(tapeLit && tapeOff, "SX240-c8: TAPE ENABLE toggles hardware panelLeds[0] bit 2");
            }
        }
    }

    {
        suite::SuiteToolbar bar(suite::SuiteToolbar::Callbacks{});
        juce::TextButton* lim = nullptr;
        for (auto* child : bar.getChildren())
            if (auto* b = dynamic_cast<juce::TextButton*>(child); b != nullptr && b->getTitle() == "Safety Limiter") lim = b;
        check(lim != nullptr, "Toolbar has a Safety Limiter button");
        if (lim != nullptr) {
            const auto lit = suite::ToolbarTheme{}.accent.withAlpha(0.85f);
            bar.setMasterState(0.0f, 0, false);
            const bool offUnlit = lim->findColour(juce::TextButton::buttonColourId) != lit;
            lim->onClick();
            check(offUnlit && lim->findColour(juce::TextButton::buttonColourId) == lit,
                  "Toolbar: LIM is unlit after a state sets the limiter Off and lit after a click turns it on");
        }
        bar.setSize(sx240ui::Sx240Panel::kLogicalW, OpenAmSx240Editor::kToolbarH);
        juce::TextButton* abCopy = nullptr;
        for (auto* child : bar.getChildren())
            if (auto* b = dynamic_cast<juce::TextButton*>(child); b != nullptr && b->getTitle() == "Copy A/B") abCopy = b;
        check(abCopy != nullptr, "Toolbar has a Copy A/B button");
        if (abCopy != nullptr) {
            // Same font, indents and 0.7 minimum squash as LookAndFeel_V2::drawButtonText; Verdana is the Windows default.
            const float fontH = std::min(16.0f, float(abCopy->getHeight()) * 0.6f);
            const int indent = std::min(juce::roundToInt(fontH * 0.6f), 2 + std::min(abCopy->getWidth(), abCopy->getHeight()) / 4);
            const float need = juce::GlyphArrangement::getStringWidth(juce::Font(juce::FontOptions("Verdana", fontH, juce::Font::plain)), "A>B") * 0.7f;
            const int room = abCopy->getWidth() - 2 * indent;
            if (need > float(room))
                std::printf("  A>B label needs %.1f px, button has %d px\n", double(need), room);
            check(need <= float(room), "Toolbar: the A>B label fits its button in the Windows default font");
        }

        suite::HoverInfoBar hoverBar;
        hoverBar.setSize(sx240ui::Sx240Panel::kLogicalW, OpenAmSx240Editor::kHoverH);
        const juce::String expectedVersion = juce::String("v") + JucePlugin_VersionString;
        check(hoverBar.versionText() == expectedVersion, "HoverInfoBar defaults to plugin version text");
        const auto hasNonBgPixels = [&](int xStart, int xEnd) {
            juce::Image img(juce::Image::ARGB, hoverBar.getWidth(), hoverBar.getHeight(), true);
            {
                juce::Graphics g(img);
                hoverBar.paintEntireComponent(g, false);
            }
            const auto bg = suite::ToolbarTheme{}.bg;
            for (int y = 2; y < hoverBar.getHeight() - 2; ++y)
                for (int x = xStart; x < xEnd; ++x)
                    if (img.getPixelAt(x, y) != bg) return true;
            return false;
        };
        const int w = hoverBar.getWidth();
        const bool paintedVersion = hasNonBgPixels(w - 72, w - 26);
        const bool gripClear = !hasNonBgPixels(w - 18, w);
        hoverBar.setVersionText({});
        const bool clearedVersion = !hasNonBgPixels(w - 72, w - 26);
        check(paintedVersion && gripClear && clearedVersion,
              "HoverInfoBar renders version text clear of the resize grip and clears when empty");
    }

    // 7. Stuck notes: once every note is released and the release has ended, no voice may sound.
    // Events use absolute sample positions, so one list plays at every block size.
    {
        using Events = std::vector<std::pair<int, juce::MidiMessage>>;
        const auto makeProcessor = [](int blockSize) {
            auto p = std::make_unique<OpenAmSx240Processor>();
            p->setPlayConfigDetails(0, 2, 48000.0, blockSize);
            p->prepareToPlay(48000.0, blockSize);
            return p;
        };
        const auto render = [](OpenAmSx240Processor& p, int blockSize, int numSamples, const Events& events) {
            juce::AudioBuffer<float> buf(2, blockSize);
            float tailPeak = 0.0f;
            for (int start = 0; start < numSamples; start += blockSize) {
                juce::MidiBuffer midi;
                for (const auto& e : events) {
                    if (e.first >= start && e.first < start + blockSize) midi.addEvent(e.second, e.first - start);
                }
                p.processBlock(buf, midi);
                if (start + blockSize > numSamples - 4800) tailPeak = std::max(tailPeak, buf.getMagnitude(0, 0, blockSize));
            }
            return tailPeak;
        };
        // Four seconds outlast the release of the startup patch.
        const auto expectSilentAfter = [&](OpenAmSx240Processor& p, int blockSize, const char* name) {
            const float peak = render(p, blockSize, 48000 * 4, {});
            const uint32_t voices = p.getUiSnapshot().activeVoices;
            if (peak >= 1.0e-4f || voices != 0u) {
                std::printf("  %s: block=%d tail peak=%.6f voices=0x%06X\n", name, blockSize, double(peak), voices);
            }
            check(peak < 1.0e-4f && voices == 0u, name);
        };
        const auto expectSilent = [&](const char* name, int blockSize, const Events& events) {
            const auto p = makeProcessor(blockSize);
            int lastSample = 0;
            for (const auto& e : events) lastSample = std::max(lastSample, e.first);
            render(*p, blockSize, lastSample + 1, events);
            expectSilentAfter(*p, blockSize, name);
        };
        const auto on = [](int note, int sample, int ch = 1) { return std::make_pair(sample, juce::MidiMessage::noteOn(ch, note, uint8_t(100))); };
        const auto off = [](int note, int sample, int ch = 1) { return std::make_pair(sample, juce::MidiMessage::noteOff(ch, note, uint8_t(64))); };
        const auto cc = [](int num, int val, int sample, int ch = 1) { return std::make_pair(sample, juce::MidiMessage::controllerEvent(ch, num, val)); };
        const auto bend = [](int val, int sample) { return std::make_pair(sample, juce::MidiMessage::pitchWheel(1, val)); };

        Events chord10, burst16, poly, gliss;
        for (int n = 0; n < 10; ++n) {
            chord10.push_back(on(48 + n * 3, 10 + n));
            chord10.push_back(off(48 + n * 3, 100 + n));
        }
        for (int n = 0; n < 16; ++n) {
            burst16.push_back(on(40 + n * 2, n));
            burst16.push_back(cc(1, n * 8, n));
            burst16.push_back(bend(8192 + n * 300, n));
            burst16.push_back(off(40 + n * 2, 200 + n));
            burst16.push_back(cc(74, n * 8, 200 + n));
            burst16.push_back(bend(8192 - n * 300, 200 + n));
        }
        burst16.push_back(bend(8192, 300));
        burst16.push_back(cc(1, 0, 300));
        for (int n = 0; n < 12; ++n) {
            poly.push_back(on(36 + n * 4, n * 100));
            poly.push_back(off(36 + n * 4, 30000 + n * 50));
        }
        for (int n = 0; n < 48; ++n) {
            gliss.push_back(on(36 + n, n * 240));
            gliss.push_back(off(36 + n, n * 240 + 200 + (n % 3) * 100));
            gliss.push_back(on(60, n * 240 + 7));
            gliss.push_back(off(60, n * 240 + 120));
        }
        for (int bs : { 1, 7, 64, 512, 4096 }) {
            expectSilent("Stuck notes: note on/off", bs, { on(60, 0), off(60, 24000) });
            expectSilent("Stuck notes: note-on velocity 0", bs, { on(60, 0), { 24000, juce::MidiMessage::noteOn(1, 60, uint8_t(0)) } });
            expectSilent("Stuck notes: same key twice", bs, { on(60, 0), on(60, 4800), off(60, 9600), off(60, 14400) });
            expectSilent("Stuck notes: note-off then note-on at one sample", bs, { on(60, 0), off(60, 24000), on(60, 24000), off(60, 48000) });
            expectSilent("Stuck notes: note-on then note-off at one sample", bs, { on(60, 0), on(60, 24000), off(60, 24000) });
            expectSilent("Stuck notes: note-off before a note-on in one block", bs, { on(60, 0), off(60, 24000), on(60, 24010), off(60, 48000) });
            expectSilent("Stuck notes: events on block edges", bs, { on(60, bs - 1), off(60, 11 * bs - 1), on(62, 20 * bs), off(62, 30 * bs) });
            expectSilent("Stuck notes: 10-note chord", bs, chord10);
            expectSilent("Stuck notes: 16-note burst with CC and pitch bend", bs, burst16);
            expectSilent("Stuck notes: 12 notes on 8 voices", bs, poly);
            expectSilent("Stuck notes: glissando and fast repeats", bs, gliss);
            expectSilent("Stuck notes: CC 64 toggles", bs, { cc(64, 127, 0), on(60, 100), off(60, 24000), cc(64, 0, 30000), cc(64, 127, 30100), cc(64, 30, 30200), on(62, 30300), cc(64, 100, 30400), off(62, 40000), cc(64, 0, 40100) });
            expectSilent("Stuck notes: CC 123", bs, { on(60, 0), on(64, 0, 2), cc(123, 0, 24000) });
            expectSilent("Stuck notes: CC 120", bs, { on(60, 0), on(64, 0, 2), cc(120, 0, 24000) });
            expectSilent("Stuck notes: CC 121 while held", bs, { on(60, 0), cc(121, 0, 12000), off(60, 24000) });
            expectSilent("Stuck notes: program change while held", bs, { on(60, 0), { 4800, juce::MidiMessage::programChange(1, 5) }, off(60, 24000) });
            expectSilent("Stuck notes: other channels", bs, { on(60, 0, 2), on(64, 0, 3), on(67, 0, 16), off(60, 24000, 2), off(64, 24000, 3), off(67, 24000, 16) });
        }

        // Host and setting changes while two notes are held.
        const auto expectReleasedAfter = [&](const char* name, const std::function<void(OpenAmSx240Processor&)>& whileHeld, bool sendNoteOffs) {
            const auto p = makeProcessor(512);
            render(*p, 512, 24000, { on(60, 0), on(64, 0) });
            whileHeld(*p);
            if (sendNoteOffs) render(*p, 512, 512, { off(60, 0), off(64, 0) });
            expectSilentAfter(*p, 512, name);
        };
        expectReleasedAfter("Stuck notes: prepareToPlay while held", [](OpenAmSx240Processor& p) {
            p.releaseResources();
            p.prepareToPlay(48000.0, 512);
        }, true);
        expectReleasedAfter("Stuck notes: reset while held", [](OpenAmSx240Processor& p) { p.reset(); }, false);
        expectReleasedAfter("Stuck notes: program select while held", [&](OpenAmSx240Processor& p) {
            p.setCurrentProgram(5);
            render(p, 512, 12000, {});
        }, true);
        expectReleasedAfter("Stuck notes: firmware switch while held", [&](OpenAmSx240Processor& p) {
            p.uiSwitchFirmware(OpenAmSx240Processor::FirmwareVariant::Stock);
            render(p, 512, 12000, {});
        }, true);
        expectReleasedAfter("Stuck notes: scale lock change while held", [](OpenAmSx240Processor& p) {
            auto s = p.getExtendedSettings();
            s.rt.scaleLockType = 1;
            p.applyExtendedSettings(s);
        }, true);
        expectReleasedAfter("Stuck notes: MIDI channel filter change while held", [](OpenAmSx240Processor& p) {
            auto s = p.getExtendedSettings();
            s.rt.midiChannelFilter = 2;
            p.applyExtendedSettings(s);
        }, true);
        expectReleasedAfter("Stuck notes: note-offs sent while bypassed", [](OpenAmSx240Processor& p) {
            juce::AudioBuffer<float> buf(2, 512);
            juce::MidiBuffer midi;
            midi.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
            midi.addEvent(juce::MidiMessage::noteOff(1, 64), 0);
            p.processBlockBypassed(buf, midi);
        }, false);
        expectReleasedAfter("Stuck notes: note-offs in a zero-sample block", [](OpenAmSx240Processor& p) {
            juce::AudioBuffer<float> buf(2, 0);
            juce::MidiBuffer midi;
            midi.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
            midi.addEvent(juce::MidiMessage::noteOff(1, 64), 0);
            p.processBlock(buf, midi);
        }, false);
        expectReleasedAfter("Stuck notes: deferred note-on before a bypass", [](OpenAmSx240Processor& p) {
            juce::AudioBuffer<float> empty(2, 0), buf(2, 512);
            juce::MidiBuffer noteOn, noteOff;
            noteOn.addEvent(juce::MidiMessage::noteOn(1, 67, uint8_t(100)), 0);
            noteOff.addEvent(juce::MidiMessage::noteOff(1, 67), 0);
            p.processBlock(empty, noteOn);
            p.processBlockBypassed(buf, noteOff);
        }, false);

        // UI commands queue up while the host does not call processBlock.
        {
            const auto p = makeProcessor(512);
            p->uiSetKey(24, true);
            render(*p, 512, 24000, {});
            for (int i = 0; i < 300; ++i) p->uiSetPitchBendLever(0.0f);
            p->uiSetKey(24, false);
            expectSilentAfter(*p, 512, "Stuck notes: on-screen key-up after a full UI queue");
        }
    }

    // 8. Analog Unison APVTS defaults, legacy state recall, and finite stereo DSP
    {
        auto uProc = std::make_unique<OpenAmSx240Processor>();
        uProc->setPlayConfigDetails(0, 2, 48000.0, 256);
        uProc->prepareToPlay(48000.0, 256);
        check(uProc->apvts().getRawParameterValue(suite::kParamUnisonOn)->load() < 0.5f
              && juce::roundToInt(uProc->apvts().getRawParameterValue(suite::kParamUnisonModel)->load()) == 1
              && juce::roundToInt(uProc->apvts().getRawParameterValue(suite::kParamUnisonVoices)->load()) == 4,
              "Analog Unison: default state is Off, Analog 60%, 4 voices");

        if (auto* p = uProc->apvts().getParameter(suite::kParamUnisonOn)) p->setValueNotifyingHost(1.0f);
        if (auto* p = uProc->apvts().getParameter(suite::kParamUnisonVoices)) p->setValueNotifyingHost(p->convertTo0to1(8.0f));
        juce::AudioBuffer<float> uBuf(2, 256);
        juce::MidiBuffer uMidi;
        uMidi.addEvent(juce::MidiMessage::noteOn(1, 60, uint8_t(100)), 0);
        uProc->processBlock(uBuf, uMidi);
        bool uFinite = true;
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 256; ++i)
                if (!std::isfinite(uBuf.getSample(c, i))) uFinite = false;
        check(uFinite, "Analog Unison: 8-voice processing produces finite stereo audio");

        juce::MemoryBlock legacyBlob;
        uProc->getStateInformation(legacyBlob);
        if (auto* p = uProc->apvts().getParameter(suite::kParamUnisonOn)) {
            p->setValueNotifyingHost(0.6f);
            uProc->setStateInformation(legacyBlob.getData(), int(legacyBlob.getSize()));
            check(p->getValue() == 1.0f, "Analog Unison: state recall sets a raw 0.6 Unison switch back to 1");
            uProc->copyActiveAbSlot();
            p->setValueNotifyingHost(0.6f);
            uProc->selectAbSlot(1);
            check(p->getValue() == 1.0f, "Analog Unison: A/B recall sets a raw 0.6 Unison switch back to 1");
        }
        if (auto lXml = juce::AudioProcessor::getXmlFromBinary(legacyBlob.getData(), int(legacyBlob.getSize()))) {
            if (auto* pXml = lXml->getChildByName(uProc->apvts().state.getType())) {
                for (int i = pXml->getNumChildElements() - 1; i >= 0; --i) {
                    if (pXml->getChildElement(i)->getStringAttribute("id").startsWith("openam_unison_"))
                        pXml->removeChildElement(pXml->getChildElement(i), true);
                }
            }
            juce::MemoryBlock stripped;
            juce::AudioProcessor::copyXmlToBinary(*lXml, stripped);
            uProc->setStateInformation(stripped.getData(), int(stripped.getSize()));
            check(uProc->apvts().getRawParameterValue(suite::kParamUnisonOn)->load() < 0.5f
                  && juce::roundToInt(uProc->apvts().getRawParameterValue(suite::kParamUnisonModel)->load()) == 1,
                  "Analog Unison: legacy state without openam_unison_* recalls cleanly as Off / Analog 60%");
        }
    }

    // 9. 24-voice (3x stacked board) routing, per-(channel, note) ownership, Mono guard, and idle sleep
    {
        auto p24 = std::make_unique<OpenAmSx240Processor>();
        p24->setPlayConfigDetails(0, 2, 48000.0, 512);
        p24->prepareToPlay(48000.0, 512);
        juce::AudioBuffer<float> buf(2, 512);
        const auto pump = [&](int blocks, juce::MidiBuffer* firstMidi = nullptr) {
            float maxPk = 0.0f;
            for (int b = 0; b < blocks; ++b) {
                buf.clear();
                juce::MidiBuffer m;
                if (b == 0 && firstMidi != nullptr) m = *firstMidi;
                p24->processBlock(buf, m);
                maxPk = std::max(maxPk, buf.getMagnitude(0, 512));
            }
            return maxPk;
        };

        // Startup patch A-1 (BA01A101) is Mono (0x3B == 0x09): all notes stay on Board 0 and extra boards sleep.
        juce::MidiBuffer monoChord;
        for (int n = 48; n < 58; ++n) monoChord.addEvent(juce::MidiMessage::noteOn(1, n, uint8_t(100)), 0);
        pump(4, &monoChord);
        bool monoAllBoard0 = !p24->isBoardAwakeForTesting(1) && !p24->isBoardAwakeForTesting(2);
        for (int n = 48; n < 58; ++n) {
            if (p24->noteBoardOwnerForTesting(0, n) != 0) monoAllBoard0 = false;
        }
        check(monoAllBoard0, "24-voice: Mono patch routes all notes to Board 0 and keeps Boards 1-2 asleep");
        p24->allNotesOff();
        pump(4);

        // Load Poly-8 slot 28 (D-5 SY01A403: fast attack/release, high sustain) into active slot 0.
        const auto& banks = p24->patchManager().banks();
        const bool loadedPoly = !banks.empty() && banks[0].patches.size() > 28
                             && p24->loadPatchRecord(banks[0].patches[28]);
        check(loadedPoly, "24-voice: loaded Poly-8 patch SY01A403 for 3-board routing test");
        pump(20);

        // Single-voice play keeps Boards 1-2 asleep (idle CPU and single-voice loudness parity).
        juce::MidiBuffer singleOn, singleOff;
        singleOn.addEvent(juce::MidiMessage::noteOn(1, 60, uint8_t(100)), 0);
        singleOff.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
        const float singlePk = pump(10, &singleOn);
        check(p24->noteBoardOwnerForTesting(0, 60) == 0
              && !p24->isBoardAwakeForTesting(1) && !p24->isBoardAwakeForTesting(2)
              && (!p24->getUiSnapshot().romsLoaded || singlePk > 0.01f),
              "24-voice: single note plays on Board 0 while Boards 1-2 stay asleep");
        pump(16, &singleOff);

        // 24 simultaneous Note Ons distribute 8 + 8 + 8 across Boards 0, 1, 2.
        juce::MidiBuffer chord24;
        for (int n = 48; n < 72; ++n) chord24.addEvent(juce::MidiMessage::noteOn(1, n, uint8_t(100)), 0);
        const float chordPk = pump(20, &chord24);
        bool ownersOk = p24->isBoardAwakeForTesting(0)
                     && p24->isBoardAwakeForTesting(1)
                     && p24->isBoardAwakeForTesting(2);
        for (int n = 48; n < 72; ++n) {
            if (p24->noteBoardOwnerForTesting(0, n) != (n - 48) / 8) ownersOk = false;
        }
        const uint32_t active24 = p24->getUiSnapshot().activeVoices;
        check(ownersOk, "24-voice: 24 simultaneous Note Ons route 8+8+8 across Boards 0, 1, 2");
        if (p24->getUiSnapshot().romsLoaded) {
            check(active24 == 0xFFFFFFu && chordPk > 0.02f && std::isfinite(chordPk),
                  "24-voice: all 24 hardware voices gate and sound simultaneously across 3 stacked boards");
        }

        // Release ONLY Board 1's 8 notes: Board 1 sleeps while Boards 0 and 2 keep their 16 voices held.
        juce::MidiBuffer offBoard1;
        for (int n = 56; n < 64; ++n) offBoard1.addEvent(juce::MidiMessage::noteOff(1, n), 0);
        pump(26, &offBoard1);
        bool board1ReleasedOnly = !p24->isBoardAwakeForTesting(1)
                               && p24->isBoardAwakeForTesting(2);
        for (int n = 48; n < 56; ++n) if (p24->noteBoardOwnerForTesting(0, n) != 0) board1ReleasedOnly = false;
        for (int n = 56; n < 64; ++n) if (p24->noteBoardOwnerForTesting(0, n) != -1) board1ReleasedOnly = false;
        for (int n = 64; n < 72; ++n) if (p24->noteBoardOwnerForTesting(0, n) != 2) board1ReleasedOnly = false;
        check(board1ReleasedOnly, "24-voice: Note Off hits exact owning board and sleeps idle Board 1");
        if (p24->getUiSnapshot().romsLoaded) {
            check(p24->getUiSnapshot().activeVoices == 0xFF00FFu,
                  "24-voice: Boards 0 and 2 retain all 16 voices after Board 1 releases");
        }

        // Release remaining 16 notes: all 24 voices silence and Boards 1-2 return to sleep.
        juce::MidiBuffer offRest;
        for (int n = 48; n < 56; ++n) offRest.addEvent(juce::MidiMessage::noteOff(1, n), 0);
        for (int n = 64; n < 72; ++n) offRest.addEvent(juce::MidiMessage::noteOff(1, n), 0);
        pump(30, &offRest);
        check(p24->getUiSnapshot().activeVoices == 0u
              && !p24->isBoardAwakeForTesting(1)
              && !p24->isBoardAwakeForTesting(2),
              "24-voice: releasing all 24 notes silences every voice and puts Boards 1-2 back to sleep");

        // Multi-channel ownership: same note on ch 1 and ch 2 tracks independently without cross-releasing.
        juce::MidiBuffer chFill, ch1Off, ch2Off;
        for (int n = 48; n < 56; ++n) chFill.addEvent(juce::MidiMessage::noteOn(1, n, uint8_t(100)), 0);
        chFill.addEvent(juce::MidiMessage::noteOn(2, 48, uint8_t(100)), 0);
        pump(4, &chFill);
        const int ownerCh1 = p24->noteBoardOwnerForTesting(0, 48);
        const int ownerCh2 = p24->noteBoardOwnerForTesting(1, 48);
        ch1Off.addEvent(juce::MidiMessage::noteOff(1, 48), 0);
        pump(2, &ch1Off);
        const bool ch1ReleasedOnly = (ownerCh1 == 0 && ownerCh2 == 1
                                   && p24->noteBoardOwnerForTesting(0, 48) == -1
                                   && p24->noteBoardOwnerForTesting(1, 48) == 1);
        check(ch1ReleasedOnly, "24-voice: (channel, note) ownership isolates Note Off per MIDI channel");
        p24->allNotesOff();
        pump(4);
    }

    // 10. Interactive MIDI Learn: arm, ignore CC 120/121/123, capture CC 0-119 through processBlock,
    //     immediate value apply, flushHostNotification(), unlearn, unison CC routing, and banner + Esc cancel.
    {
        auto mlProc = std::make_unique<OpenAmSx240Processor>();
        mlProc->setPlayConfigDetails(0, 2, 48000.0, 256);
        mlProc->prepareToPlay(48000.0, 256);
        std::unique_ptr<OpenAmSx240Editor> mlEd(static_cast<OpenAmSx240Editor*>(mlProc->createEditor()));
        auto* cutParam = mlProc->apvts().getParameter("vcf_cutoff");
        if (cutParam != nullptr)
            cutParam->setValueNotifyingHost(cutParam->convertTo0to1(40.0f));
        const int baseChildren = mlEd->getNumChildComponents();
        mlProc->midiCc().startLearn("vcf_cutoff", mlEd.get());
        const bool armedOk = mlProc->midiCc().isLearning("vcf_cutoff")
                          && cutParam != nullptr
                          && mlProc->midiCc().learningDisplayName() == cutParam->getName(64)
                          && mlEd->getNumChildComponents() == baseChildren + 1;

        juce::AudioBuffer<float> buf(2, 256);
        juce::MidiBuffer modeMsgs;
        modeMsgs.addEvent(juce::MidiMessage::controllerEvent(1, 120, 0), 0);
        modeMsgs.addEvent(juce::MidiMessage::controllerEvent(1, 121, 0), 1);
        modeMsgs.addEvent(juce::MidiMessage::controllerEvent(1, 123, 0), 2);
        mlProc->processBlock(buf, modeMsgs);
        const bool ignoredModeMsgs = mlProc->midiCc().isLearning("vcf_cutoff")
                                  && mlProc->midiCc().assignment("vcf_cutoff") == -1;

        juce::MidiBuffer learnCc0;
        learnCc0.addEvent(juce::MidiMessage::controllerEvent(1, 0, 127), 0);
        mlProc->processBlock(buf, learnCc0);
        const bool learnedCc0 = !mlProc->midiCc().isLearning()
                             && mlProc->midiCc().assignment("vcf_cutoff") == 0
                             && mlProc->midiCc().hasMapping(0)
                             && juce::roundToInt(mlProc->midiCc().valueFor("vcf_cutoff")) == 99
                             && mlProc->midiCc().flushHostNotification()
                             && !mlProc->midiCc().flushHostNotification();

        mlProc->midiCc().startLearn("vcf_cutoff", mlEd.get());
        juce::MidiBuffer learnCc74;
        learnCc74.addEvent(juce::MidiMessage::controllerEvent(1, 74, 0), 0);
        mlProc->processBlock(buf, learnCc74);
        const bool learnedCc74 = !mlProc->midiCc().isLearning()
                              && mlProc->midiCc().assignment("vcf_cutoff") == 74
                              && juce::roundToInt(mlProc->midiCc().valueFor("vcf_cutoff")) == 0
                              && mlProc->midiCc().flushHostNotification()
                              && !mlProc->midiCc().hasMapping(0);

        mlProc->midiCc().assignCc("vcf_cutoff", -1);
        const bool unlearnedOk = mlProc->midiCc().assignment("vcf_cutoff") == -1
                              && !mlProc->midiCc().hasMapping(74)
                              && juce::roundToInt(mlProc->midiCc().valueFor("vcf_cutoff")) == 40;

        // Analog Unison CC learn routes directly through MidiCcMapping.
        mlProc->midiCc().startLearn(suite::kParamUnisonOn, mlEd.get());
        juce::MidiBuffer learnUnison;
        learnUnison.addEvent(juce::MidiMessage::controllerEvent(1, 103, 127), 0);
        mlProc->processBlock(buf, learnUnison);
        const bool unisonOk = mlProc->midiCc().assignment(suite::kParamUnisonOn) == 103
                           && mlProc->midiCc().valueFor(suite::kParamUnisonOn) >= 0.5f;
        mlProc->midiCc().assignCc(suite::kParamUnisonOn, -1);

        // Esc cancels MIDI Learn and detaches the banner without closing an open overlay.
        mlProc->midiCc().cancelLearn();
        mlEd->setParamOverlayVisible(true);
        const int overlayChildren = mlEd->getNumChildComponents();
        mlProc->midiCc().startLearn("vcf_cutoff", mlEd.get());
        const bool bannerWithOverlay = mlEd->getNumChildComponents() == overlayChildren + 1;
        const bool escConsumed = mlEd->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        const bool escCancelled = escConsumed
                               && !mlProc->midiCc().isLearning()
                               && mlEd->getNumChildComponents() == overlayChildren;
        mlEd->setParamOverlayVisible(false);

        check(armedOk && ignoredModeMsgs && learnedCc0 && learnedCc74
                  && unlearnedOk && unisonOk && bannerWithOverlay && escCancelled,
              "MIDI Learn ignores CC 120/121/123, captures CC 0-119 with immediate apply, flushHostNotification, unlearn, unison CC, and Esc banner cancel");
    }

    std::printf("SX240 UI & Suite Verification: %s (%d failures)\n", fails == 0 ? "ALL PASSED" : "FAILED", fails);
    return fails;
}

} // namespace

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI gui;
    bool verifyUi = false;
    juce::String outPath = "docs/screenshots/preview.png";
    for (int i = 1; i < argc; ++i) {
        if (juce::String(argv[i]) == "--verify-ui" || juce::String(argv[i]) == "--test-ui") {
            verifyUi = true;
            continue;
        }
        outPath = juce::String(argv[i]);
    }

    OpenAmSx240Processor proc;
    proc.setPlayConfigDetails(0, 2, 48000.0, 512);
    proc.prepareToPlay(48000.0, 512);

    if (verifyUi) {
        return runUiSuiteVerification(proc) == 0 ? 0 : 1;
    }

    const bool hasLiveRoms = proc.getUiSnapshot().romsLoaded;
    juce::AudioBuffer<float> buf(2, 512);
    const auto pumpBlocks = [&](int numBlocks, juce::MidiBuffer* midi = nullptr) {
        for (int b = 0; b < numBlocks; ++b) {
            buf.clear();
            juce::MidiBuffer m;
            if (b == 0 && midi != nullptr) m = *midi;
            proc.processBlock(buf, m);
        }
    };

    if (hasLiveRoms) {
        proc.uiSelectProgram(1);
        pumpBlocks(22);
        proc.uiSelectParamMatrixCell(11);
        pumpBlocks(25);

        juce::MidiBuffer chord;
        constexpr int notes[] = { 48, 55, 59, 62, 64 };
        for (int n : notes) {
            chord.addEvent(juce::MidiMessage::noteOn(1, n, uint8_t(100)), 0);
        }
        pumpBlocks(65, &chord);
    }

    const auto renderPng = [&](const juce::String& path,
                               const std::optional<OpenAmSx240Processor::UiSnapshot>& overrideSnap) -> bool {
        std::unique_ptr<OpenAmSx240Editor> ed(static_cast<OpenAmSx240Editor*>(proc.createEditor()));
        ed->setKeyboardVisible(true);
        const int chromeH = OpenAmSx240Editor::kToolbarH + OpenAmSx240Editor::kHoverH;
        ed->setSize(sx240ui::Sx240Panel::kLogicalW, sx240ui::Sx240Panel::kLogicalH + chromeH);
        ed->panel().setSnapshotOverride(overrideSnap);

        const auto snap = overrideSnap.has_value() ? *overrideSnap : proc.getUiSnapshot();
        const float peak = buf.getMagnitude(0, 512);
        std::printf("Snapshot [%s]: VFD='%s' activeParam=%d voices=0x%06X peak=%.4f liveRoms=%d\n",
                    path.toRawUTF8(), snap.vfdAscii.c_str(), snap.activeParamIdx, snap.activeVoices,
                    peak, hasLiveRoms ? 1 : 0);

        juce::Image img(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true);
        {
            juce::Graphics g(img);
            ed->paintEntireComponent(g, false);
        }

        const juce::File outFile = juce::File::getCurrentWorkingDirectory().getChildFile(path);
        outFile.getParentDirectory().createDirectory();
        juce::FileOutputStream fos(outFile);
        if (!fos.openedOk()) {
            std::printf("ERROR: failed to open %s\n", outFile.getFullPathName().toRawUTF8());
            return false;
        }
        fos.setPosition(0);
        fos.truncate();
        juce::PNGImageFormat png;
        const bool ok = png.writeImageToStream(img, fos);
        std::printf("Wrote screenshot (%dx%d): %s [%s]\n",
                    img.getWidth(), img.getHeight(), outFile.getFullPathName().toRawUTF8(),
                    ok ? "OK" : "FAIL");
        return ok;
    };

    const auto paramSnap = hasLiveRoms
        ? std::optional<OpenAmSx240Processor::UiSnapshot>{}
        : std::optional<OpenAmSx240Processor::UiSnapshot>{ makeHardwarePreviewSnapshot("54CUTOFF") };
    const bool ok1 = renderPng("docs/screenshots/param_edit.png", paramSnap);

    if (hasLiveRoms) {
        pumpBlocks(420);
    }
    const auto heroSnap = hasLiveRoms
        ? std::optional<OpenAmSx240Processor::UiSnapshot>{}
        : std::optional<OpenAmSx240Processor::UiSnapshot>{ makeHardwarePreviewSnapshot("*STRING*") };
    const bool ok2 = renderPng(outPath, heroSnap);
    return (ok1 && ok2) ? 0 : 1;
}
