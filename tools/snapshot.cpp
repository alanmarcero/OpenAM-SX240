// Headless host verification + high-resolution PNG screenshot renderer for OpenAM-SX240.
// Boots the real Kawai SX-240 Dual-8031 firmware, plays a lush chord on *STRING* (Bank A-2)
// so the VFD, Bank/Program LEDs, Parameter Matrix LED, Voice LEDs, Keyboard, and Oscilloscope
// are all authentically illuminated by the live emulated hardware, and saves a crisp PNG!
#include "PluginEditor.h"
#include "PluginProcessor.h"
#include <cstdio>
#include <memory>

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI gui;
    juce::String outPath = (argc > 1) ? juce::String(argv[1]) : "docs/screenshots/preview.png";

    OpenAmSx240Processor proc;
    proc.setPlayConfigDetails(0, 2, 48000.0, 512);
    proc.prepareToPlay(48000.0, 512);

    juce::AudioBuffer<float> buf(2, 512);
    auto pumpBlocks = [&](int numBlocks, juce::MidiBuffer* midi = nullptr) {
        for (int b = 0; b < numBlocks; ++b) {
            buf.clear();
            juce::MidiBuffer m;
            if (b == 0 && midi != nullptr) m = *midi;
            proc.processBlock(buf, m);
        }
    };

    // Select Bank A-2 (*STRING* — lush 8' dual-DCO + SSM2044 + MN3009 Ensemble!)
    proc.uiSelectProgram(1);
    pumpBlocks(22);

    // Highlight VCF CUTOFF (index 11) briefly, or leave *STRING* on VFD with Cutoff LED lit!
    // Select Cutoff parameter cell so a Parameter Matrix LED is illuminated, then wait for VFD to show CUTOFF 54
    // OR re-trigger Bank A-2 to display '*STRING*' while keeping voices & scope live!
    // Actually: selecting Cutoff shows 'CUTOFF54' with CUTOFF LED glowing; let's select A-2 (*STRING*)
    // and illuminate CUTOFF parameter? Even better: select A-2 (*STRING*), then click CUTOFF?
    // Wait: on real SX-240, when a parameter is selected, the parameter LED stays lit AND after ~4 seconds
    // the VFD automatically returns to '*STRING*' while the parameter LED stays lit!!
    proc.uiSelectParamMatrixCell(11); // CUTOFF
    pumpBlocks(25);

    // Play a lush C-major-9 chord (C3, G3, B3, D4, E4) so 5 voices glow + live stereo waveform appears in scope!
    juce::MidiBuffer chord;
    const int notes[] = { 48, 55, 59, 62, 64 };
    for (int n : notes) {
        chord.addEvent(juce::MidiMessage::noteOn(1, n, uint8_t(100)), 0);
    }
    pumpBlocks(65, &chord); // ~690 ms of real audio -> VFD shows live '54CUTOFF' with CUTOFF LED & 5 voices!

    auto renderPng = [&](const juce::String& path) -> bool {
        float peak = buf.getMagnitude(0, 512);
        auto snap = proc.getUiSnapshot();
        std::printf("Snapshot [%s]: VFD='%s' activeParam=%d voices=0x%02X peak=%.4f\n",
                    path.toRawUTF8(), snap.vfdAscii.c_str(), snap.activeParamIdx, snap.activeVoices, peak);

        std::unique_ptr<OpenAmSx240Editor> ed(static_cast<OpenAmSx240Editor*>(proc.createEditor()));
        ed->setSize(sx240ui::Sx240Panel::kLogicalW, sx240ui::Sx240Panel::kLogicalH);
        ed->panel().refreshSnapshot();

        juce::Image img(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true);
        {
            juce::Graphics g(img);
            ed->paintEntireComponent(g, false);
        }

        juce::File outFile = juce::File::getCurrentWorkingDirectory().getChildFile(path);
        outFile.getParentDirectory().createDirectory();
        juce::FileOutputStream fos(outFile);
        if (!fos.openedOk()) {
            std::printf("ERROR: failed to open %s\n", outFile.getFullPathName().toRawUTF8());
            return false;
        }
        fos.setPosition(0);
        fos.truncate();
        juce::PNGImageFormat png;
        bool ok = png.writeImageToStream(img, fos);
        std::printf("Wrote screenshot (%dx%d): %s [%s]\n",
                    img.getWidth(), img.getHeight(), outFile.getFullPathName().toRawUTF8(),
                    ok ? "OK" : "FAIL");
        return ok;
    };

    // Save parameter-edit screenshot ('54CUTOFF')
    bool ok1 = renderPng("docs/screenshots/param_edit.png");

    // Re-select Bank A-2 (*STRING*) so hero preview.png shows '*STRING*' on the glowing 16-seg VFD
    // while keeping the CUTOFF LED, 5 live voices, stereo ensemble waveform, and C-maj9 chord active!
    // Wait until Master's display auto-returns to patch name (~4.5 s of real emulated time -> ~100ms wall clock!)
    pumpBlocks(420);
    bool ok2 = renderPng(outPath);
    return (ok1 && ok2) ? 0 : 1;
}
