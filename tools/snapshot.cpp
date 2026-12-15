// Headless host verification + high-resolution PNG screenshot renderer for OpenAM-SX240.
// When ROMs are present, boots the real Kawai SX-240 Dual-8031 firmware and plays a C-maj9 chord on
// *STRING* (Bank A-2). When proprietary ROMs are absent (e.g. clean CI/BYOR checkout), populates an
// exact hardware-bit preview snapshot so the real JUCE UI renders crisply for visual verification.
#include "PluginEditor.h"
#include "PluginProcessor.h"
#include <cmath>
#include <cstdio>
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
    return snap;
}

} // namespace

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI gui;
    const juce::String outPath = (argc > 1) ? juce::String(argv[1]) : "docs/screenshots/preview.png";

    OpenAmSx240Processor proc;
    proc.setPlayConfigDetails(0, 2, 48000.0, 512);
    proc.prepareToPlay(48000.0, 512);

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
        ed->setSize(sx240ui::Sx240Panel::kLogicalW, sx240ui::Sx240Panel::kLogicalH);
        ed->panel().setSnapshotOverride(overrideSnap);

        const auto snap = overrideSnap.has_value() ? *overrideSnap : proc.getUiSnapshot();
        const float peak = buf.getMagnitude(0, 512);
        std::printf("Snapshot [%s]: VFD='%s' activeParam=%d voices=0x%02X peak=%.4f liveRoms=%d\n",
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
