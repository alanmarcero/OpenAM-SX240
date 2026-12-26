#pragma once

#include "PluginProcessor.h"
#include "VfdDisplay.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace sx240ui {

// 1984 SX-240 front panel measured from the instrument: wood cheeks, upper-right
// parameter matrix, and the performance controls that are actually on the face.
// Every LED and every 16-segment display character reflects the live Master 8031 ports.
class Sx240Panel : public juce::Component,
                   public juce::SettableTooltipClient,
                   private juce::Timer {
public:
    static constexpr int kLogicalW = 1520;
    static constexpr int kLogicalH = 722;
    static constexpr int kNoKbH    = 498;
    static constexpr int kUtilH    = 34;

    explicit Sx240Panel(OpenAmSx240Processor& proc);
    ~Sx240Panel() override;

    std::function<void(const juce::String&, const juce::String&, int, bool, bool, const juce::String&)> onHoverInfo;
    std::function<void()> onToggleParamOverlay;

    void setQwertyEnabled(bool) noexcept { setWantsKeyboardFocus(false); }
    void setScrollWheelEnabled(bool enabled) noexcept {
        scrollWheelEnabled_ = enabled;
        unisonStrip_.setScrollWheelEnabled(enabled);
    }
    void setKeyboardVisible(bool visible);
    void releasePerformanceInputs();
    // Empty when the face, hit targets, and the volume / key / mod paths check out.
    juce::String runGeometrySelfTest();
    bool isKeyboardVisible() const noexcept { return keyboardVisible_; }
    int currentLogicalH() const noexcept { return keyboardVisible_ ? kLogicalH : kNoKbH; }

    void paint(juce::Graphics& g) override;
    void resized() override;

    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

    void refreshSnapshot();
    void setSnapshotOverride(std::optional<OpenAmSx240Processor::UiSnapshot> snap);

private:
    enum class CapStyle { Cream, Taupe, Cyan, Amber, CursorLeft, CursorUpDown, CursorRight };

    struct HwButton {
        juce::String label;
        juce::String subLabel;
        juce::Rectangle<float> rect;
        int row = -1;
        int bit = -1;
        int ledByte = -1;
        int ledBit = -1;
        CapStyle style = CapStyle::Cream;
        bool isMomentaryHold = false;
    };

    struct UtilButton {
        juce::String id;
        juce::String label;
        juce::Rectangle<float> rect;
    };

    void markFrameDirty() noexcept { frameDirty_ = true; repaint(); }
    void timerCallback() override;
    void buildGeometry();
    void buildSurfaceCache();
    void placeUtilityStrip();
    void layoutUnisonStrip();
    float utilStripY() const;

    void paintRearLegend(juce::Graphics& g);
    void paintBrandLogo(juce::Graphics& g, juce::Rectangle<float> r);
    void paintSx240Logo(juce::Graphics& g, juce::Rectangle<float> r);
    void paintFaderSection(juce::Graphics& g);
    void paintFaderCap(juce::Graphics& g, juce::Rectangle<float> track, float norm01, bool dragging);
    void paintDataWheel(juce::Graphics& g);
    void paintMemProtectSwitch(juce::Graphics& g);
    void paintParameterMatrix(juce::Graphics& g);
    void paintPitchBender(juce::Graphics& g);
    void paintModWheel(juce::Graphics& g);
    void paintNamingStrip(juce::Graphics& g);
    void paintKeyboard(juce::Graphics& g);
    void paintUtilityStrip(juce::Graphics& g);
    void paintLed(juce::Graphics& g, juce::Point<float> c, float radius, bool on, juce::Colour onColor);
    void paintHwButton(juce::Graphics& g, const HwButton& b, bool pressed, bool hovered);
    void paintEmitters(juce::Graphics& g) const;
    void addEmissiveBloom(juce::Image& frame);

    // Hit testing & coordinate conversion
    juce::Point<float> toLogical(juce::Point<float> p) const;
    juce::Rectangle<int> logicalToScreenRect(juce::Rectangle<float> logicalRect) const;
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
    std::optional<OpenAmSx240Processor::UiSnapshot> snapshotOverride_;

    // Charcoal faceplate and walnut end cheeks. Bloom buffers are emissive pixels only.
    juce::Image surfaceCache_;
    juce::Image surfaceScaled_;
    juce::Image frameImage_;
    juce::Image bloomSrc_;
    juce::Image bloomTmp_;
    bool frameDirty_ = true;
    bool hasPaintedOnce_ = false;
    bool prevHadAudio_ = false;

    juce::Rectangle<float> vfdRect_;
    juce::Rectangle<float> brandLogoRect_;
    juce::Rectangle<float> sxLogoRect_;
    juce::Rectangle<float> unisonRect_;
    juce::Rectangle<float> wheelRect_;
    juce::Rectangle<float> volSliderRect_;
    juce::Rectangle<float> lowerSliderRect_;
    juce::Rectangle<float> memProtectRect_;
    juce::Rectangle<float> benderRect_;
    juce::Rectangle<float> modWheelRect_;
    juce::Rectangle<float> scopeRect_;
    juce::Rectangle<float> voiceLedsRect_;
    juce::Rectangle<float> matrixAreaRect_;
    juce::Rectangle<float> namingStripRect_;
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
    bool draggingMod_ = false;
    bool draggingVol_ = false;
    bool draggingLowerVol_ = false;
    float sliderDragNorm_ = 0.0f;
    float sliderDragLastY_ = 0.0f;
    bool scrollWheelEnabled_ = true;
    bool keyboardVisible_ = true;
    juce::RangedAudioParameter* activeGestureParam_ = nullptr;

    void beginGestureFor(const char* paramId);
    void endGesture();

    int mouseKeyDown_ = -1;

    suite::AnalogUnisonStrip unisonStrip_;
    std::unique_ptr<juce::FileChooser> fileChooser_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Sx240Panel)
};

} // namespace sx240ui
