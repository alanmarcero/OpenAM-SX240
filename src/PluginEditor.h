#pragma once

#include "PluginProcessor.h"
#include "suite/ExtendedSettingsDialog.h"
#include "suite/PatchBrowserComponent.h"
#include "suite/SuiteToolbar.h"
#include "ui/Sx240Panel.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <memory>

class OpenAmSx240Editor : public juce::AudioProcessorEditor,
                          public juce::FileDragAndDropTarget,
                          private juce::Timer {
public:
    static constexpr int kToolbarH = 30;
    static constexpr int kHoverH   = 20;

    explicit OpenAmSx240Editor(OpenAmSx240Processor& proc);
    ~OpenAmSx240Editor() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void focusLost(FocusChangeType cause) override;
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray&, int, int) override { dragHover_ = true; repaint(); }
    void fileDragExit(const juce::StringArray&) override { dragHover_ = false; repaint(); }
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    sx240ui::Sx240Panel& panel() { return panel_; }
    void setKeyboardVisible(bool visible);
    void setBrowserOverlayVisible(bool show);
    void setSettingsOverlayVisible(bool show);
    void setParamOverlayVisible(bool show);

private:
    class ParamOverlayComponent;

    void timerCallback() override;
    void applyAspectAndSize(int preferredWidth);
    void applyUiPreferences(const suite::ExtendedSettings& s);
    void releaseAllQwertyNotes();
    void stopAuditionAndPerformance();
    void togglePatchBrowserOverlay();
    void toggleExtendedSettingsOverlay();
    void toggleParamOverlay();

    OpenAmSx240Processor& processor_;
    sx240ui::Sx240Panel panel_;
    std::unique_ptr<suite::SuiteToolbar> suiteToolbar_;
    suite::HoverInfoBar hoverBar_;
    std::unique_ptr<suite::PatchBrowserComponent> patchBrowser_;
    std::unique_ptr<suite::ExtendedSettingsDialog> settingsDialog_;
    std::unique_ptr<ParamOverlayComponent> paramOverlay_;
    std::unique_ptr<juce::FileChooser> fileChooser_;
    juce::TooltipWindow tooltipWindow_{ this, 550 };
    suite::UiTheme uiTheme_ = suite::UiTheme::Original;
    bool keyboardVisible_ = true;
    bool qwertyEnabled_ = false;
    bool showHoverBar_ = true;
    bool dragHover_ = false;
    bool wasLearning_ = false;
    bool auditionActive_ = false;
    uint64_t auditionGen_ = 0;
    std::array<bool, 61> qwertyDown_{};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OpenAmSx240Editor)
};
