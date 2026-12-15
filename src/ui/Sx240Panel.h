#pragma once

#include "PluginProcessor.h"
#include "VfdDisplay.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <memory>
#include <vector>

namespace sx240ui {

// Complete 1:1 hardware-authentic Kawai SX-240 interactive front panel & 61-key keyboard.
// Every LED and every 16-segment VFD character reflects the live emulated Master 8031 I/O ports!
class Sx240Panel : public juce::Component, private juce::Timer {
public:
    static constexpr int kLogicalW = 1280;
    static constexpr int kLogicalH = 576;

    explicit Sx240Panel(OpenAmSx240Processor& proc);
    ~Sx240Panel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

    // Force immediate snapshot refresh (useful for headless screenshot tool!)
    void refreshSnapshot();

private:
    struct HwButton {
        juce::String label;
        juce::String subLabel;
        juce::Rectangle<float> rect;
        int row = -1;       // Switch matrix row 0..5 (0x2100..0x2105)
        int bit = -1;       // Switch bit 0..7
        int ledByte = -1;   // Panel LED byte 0..7 (0x2400..0x2407)
        int ledBit = -1;    // Panel LED bit 0..7
        juce::Colour accent = juce::Colour(0xFF3A424E);
        bool isMomentaryHold = false; // e.g., FAST or MOD button
    };

    struct UtilButton {
        juce::String id;
        juce::String label;
        juce::Rectangle<float> rect;
    };

    void timerCallback() override;
    void buildGeometry();

    // Drawing helpers
    void paintTopBar(juce::Graphics& g);
    void paintMainDeck(juce::Graphics& g);
    void paintParameterMatrix(juce::Graphics& g);
    void paintBottomKeyboardDeck(juce::Graphics& g);
    void paintDataWheel(juce::Graphics& g);
    void paintPitchBender(juce::Graphics& g);
    void paintLed(juce::Graphics& g, juce::Point<float> c, float radius, bool on,
                  juce::Colour onColor = juce::Colour(0xFFFF3026));
    void paintHwButton(juce::Graphics& g, const HwButton& b, bool pressed, bool hovered);

    // Hit testing
    int hitTestHwButton(juce::Point<float> p) const;
    int hitTestUtilButton(juce::Point<float> p) const;
    int hitTestParamCell(juce::Point<float> p) const;
    int hitTestKey(juce::Point<float> p) const;

    void handleUtilAction(const juce::String& id);
    void showPatchPopupMenu();
    void openRomChooser();
    void openSysexLoadChooser();
    void openSysexSaveChooser();

    OpenAmSx240Processor& proc_;
    OpenAmSx240Processor::UiSnapshot snap_;

    // Layout geometry in logical coordinates (1280 x 576)
    juce::Rectangle<float> topBarRect_;
    juce::Rectangle<float> vfdRect_;
    juce::Rectangle<float> wheelRect_;
    juce::Rectangle<float> memProtectRect_;
    juce::Rectangle<float> benderRect_;
    juce::Rectangle<float> volKnobRect_;
    juce::Rectangle<float> scopeRect_;
    juce::Rectangle<float> voiceLedsRect_;
    juce::Rectangle<float> matrixAreaRect_;
    juce::Rectangle<float> keyboardRect_;

    std::vector<HwButton> hwButtons_;
    std::vector<UtilButton> utilButtons_;
    std::array<juce::Rectangle<float>, 42> paramCellRects_{};

    // Interaction state
    int activeHwBtn_ = -1;
    int hoverHwBtn_ = -1;
    int hoverUtilBtn_ = -1;
    int hoverParamCell_ = -1;

    bool draggingWheel_ = false;
    float wheelDragAccum_ = 0.0f;
    float wheelAngle_ = 0.0f;
    float lastDragY_ = 0.0f;

    bool draggingBender_ = false;
    bool draggingVol_ = false;
    float volDragStartVal_ = 0.85f;
    float volDragStartY_ = 0.0f;

    int mouseKeyDown_ = -1;
    std::array<bool, 61> qwertyKeys_{};

    std::unique_ptr<juce::FileChooser> fileChooser_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Sx240Panel)
};

} // namespace sx240ui
