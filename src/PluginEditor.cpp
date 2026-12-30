#include "PluginEditor.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <vector>

namespace {

int mapQwertyToKey0to60(int keyCode) {
    switch (std::toupper(keyCode)) {
        case 'Z': return 12; case 'S': return 13; case 'X': return 14; case 'D': return 15;
        case 'C': return 16; case 'V': return 17; case 'G': return 18; case 'B': return 19;
        case 'H': return 20; case 'N': return 21; case 'J': return 22; case 'M': return 23;
        case 'Q': return 24; case '2': return 25; case 'W': return 26; case '3': return 27;
        case 'E': return 28; case 'R': return 29; case '5': return 30; case 'T': return 31;
        case '6': return 32; case 'Y': return 33; case '7': return 34; case 'U': return 35;
        case 'I': return 36;
        default:  return -1;
    }
}

int computeFittedWidth(const juce::Component* comp, int logicalW, int logicalH, int preferredWidth) {
    const auto& displays = juce::Desktop::getInstance().getDisplays();
    const auto* disp = (comp != nullptr && comp->isShowing())
        ? displays.getDisplayForRect(comp->getScreenBounds())
        : displays.getPrimaryDisplay();
    if (disp == nullptr) disp = displays.getPrimaryDisplay();
    if (disp != nullptr) {
        const auto area = disp->userArea;
        if (area.getWidth() > 0 && area.getHeight() > 0) {
            const double maxW = std::max(960.0, double(area.getWidth()) - 64.0);
            const double maxH = std::max(420.0, double(area.getHeight()) - 72.0);
            const double fitScale = std::min({ 1.0, maxW / double(logicalW), maxH / double(logicalH) });
            const int maxFittedW = std::clamp(int(std::lround(double(logicalW) * fitScale)), 960, logicalW);
            return std::min(preferredWidth, maxFittedW);
        }
    }
    return preferredWidth;
}

struct OverlayParamMeta {
    const char* id;
    const char* label;
};

constexpr OverlayParamMeta kOverlayParams[] = {
    { "dco1_pw",     "DCO1 PW/PWM" },
    { "dco2_coarse", "DCO2 Coarse" },
    { "dco2_fine",   "DCO2 Fine" },
    { "noise",       "Noise" },
    { "hpf",         "HPF Cutoff" },
    { "ensemble",    "Ensemble" },
    { "vcf_cutoff",  "VCF Cutoff" },
    { "vcf_res",     "VCF Res" },
    { "vcf_eg_amt",  "VCF EG Amt" },
    { "vcf_kcv",     "VCF KCV" },
    { "vcf_lfo",     "VCF LFO" },
    { "vcf_atk",     "VCF Atk" },
    { "vcf_dec",     "VCF Dec" },
    { "vcf_sus",     "VCF Sus" },
    { "vcf_rel",     "VCF Rel" },
    { "vca_amt",     "VCA EG Amt" },
    { "vca_atk",     "VCA Atk" },
    { "vca_dec",     "VCA Dec" },
    { "vca_sus",     "VCA Sus" },
    { "vca_rel",     "VCA Rel" },
    { "vca_lfo",     "VCA LFO" },
    { "lfo_speed",   "LFO Speed" },
    { "lfo_delay",   "LFO Delay" },
    { "dco_lfo",     "DCO LFO" },
    { "auto_bend",   "Auto Bend" },
    { "porta_speed", "Porta Spd" }
};

} // namespace

// Interactive visual parameter editor overlay for SX-240 CC/NVRAM parameters & Upper/Lower layers
class OpenAmSx240Editor::ParamOverlayComponent : public juce::Component, private juce::Timer {
public:
    using HoverFn = std::function<void(const juce::String&, const juce::String&, int, bool, bool, const juce::String&)>;

    ParamOverlayComponent(OpenAmSx240Processor& proc, std::function<void()> onClose,
                          bool scrollWheelEnabled, HoverFn onHover)
        : proc_(proc), onClose_(std::move(onClose)), onHover_(std::move(onHover)) {
        titleLbl_.setText("SX-240 INTERACTIVE PARAMETER EDITOR & LAYER TOOLS", juce::dontSendNotification);
        titleLbl_.setFont(juce::FontOptions(14.0f, juce::Font::bold));
        titleLbl_.setColour(juce::Label::textColourId, juce::Colour(0xFF44D8EE));
        addAndMakeVisible(titleLbl_);

        copyU2LBtn_.setButtonText("Copy Upper -> Lower");
        copyU2LBtn_.onClick = [this] { proc_.copyUpperToLower(); };
        addAndMakeVisible(copyU2LBtn_);

        copyL2UBtn_.setButtonText("Copy Lower -> Upper");
        copyL2UBtn_.onClick = [this] { proc_.copyLowerToUpper(); };
        addAndMakeVisible(copyL2UBtn_);

        swapBtn_.setButtonText("Swap Upper <-> Lower");
        swapBtn_.onClick = [this] { proc_.swapUpperLower(); };
        addAndMakeVisible(swapBtn_);

        closeBtn_.setButtonText("Close");
        closeBtn_.onClick = [this] { if (onClose_) onClose_(); };
        addAndMakeVisible(closeBtn_);

        for (const auto& meta : kOverlayParams) {
            auto row = std::make_unique<ParamCell>();
            row->id = meta.id;
            row->label = meta.label;
            row->lbl.setText(meta.label, juce::dontSendNotification);
            row->lbl.setFont(juce::FontOptions(11.0f, juce::Font::bold));
            row->lbl.setColour(juce::Label::textColourId, juce::Colour(0xFFDCE4EC));
            addAndMakeVisible(row->lbl);

            row->slider.setSliderStyle(juce::Slider::LinearHorizontal);
            row->slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 44, 18);
            row->slider.setTitle(meta.label);
            row->slider.setWantsKeyboardFocus(false);
            row->slider.setScrollWheelEnabled(scrollWheelEnabled);
            row->slider.addMouseListener(this, false);
            addAndMakeVisible(row->slider);
            row->attach = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                proc_.apvts(), meta.id, row->slider);
            cells_.push_back(std::move(row));
        }
        startTimerHz(15);
    }

    ~ParamOverlayComponent() override { stopTimer(); }

    void setScrollWheelEnabled(bool enabled) {
        for (const auto& c : cells_)
            c->slider.setScrollWheelEnabled(enabled);
    }

    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xEC10141A));
        g.setColour(juce::Colour(0xFF36C2DA));
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(4.0f), 6.0f, 1.5f);
    }

    void resized() override {
        auto area = getLocalBounds().reduced(14);
        auto hdr = area.removeFromTop(30);
        closeBtn_.setBounds(hdr.removeFromRight(72));
        hdr.removeFromRight(8);
        swapBtn_.setBounds(hdr.removeFromRight(146));
        hdr.removeFromRight(6);
        copyL2UBtn_.setBounds(hdr.removeFromRight(140));
        hdr.removeFromRight(6);
        copyU2LBtn_.setBounds(hdr.removeFromRight(140));
        titleLbl_.setBounds(hdr);
        area.removeFromTop(10);

        constexpr int kCols = 3;
        const int colW = area.getWidth() / kCols;
        const int rows = (int(cells_.size()) + kCols - 1) / kCols;
        const int rowH = std::max(28, std::min(40, area.getHeight() / std::max(1, rows)));

        for (size_t i = 0; i < cells_.size(); ++i) {
            const int c = int(i) / rows;
            const int r = int(i) % rows;
            auto cell = juce::Rectangle<int>(area.getX() + c * colW, area.getY() + r * rowH, colW - 10, rowH - 4);
            cells_[i]->lbl.setBounds(cell.removeFromLeft(96));
            cells_[i]->slider.setBounds(cell);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (!e.mods.isPopupMenu() && !e.mods.isAltDown()) return;
        for (const auto& c : cells_) {
            if (e.eventComponent == &c->slider || e.originalComponent == &c->slider) {
                proc_.midiCc().showMenu(c->id, c->slider);
                return;
            }
        }
    }

    void mouseEnter(const juce::MouseEvent& e) override {
        if (!onHover_) return;
        for (const auto& c : cells_) {
            if (e.eventComponent == &c->slider || e.originalComponent == &c->slider) {
                onHover_(c->label, c->slider.getTextFromValue(c->slider.getValue()),
                         proc_.midiCc().assignment(c->id), proc_.midiCc().isLocked(c->id),
                         proc_.midiCc().isLearning(c->id), "Drag to edit, right-click for MIDI Learn / Lock");
                return;
            }
        }
    }

    void mouseExit(const juce::MouseEvent&) override {
        if (onHover_) onHover_({}, {}, -1, false, false, {});
    }

private:
    void timerCallback() override {
        for (const auto& c : cells_) {
            if (c->slider.isMouseButtonDown()) continue;
            auto* raw = proc_.apvts().getRawParameterValue(c->id);
            if (raw == nullptr) continue;
            const float eff = proc_.midiCc().valueFor(raw);
            if (std::fabs(eff - float(c->slider.getValue())) > 0.25f)
                c->slider.setValue(eff, juce::dontSendNotification);
        }
    }

    // Right-click and Alt-click open the MIDI menu, so the slider ignores them.
    class MenuGuardSlider final : public juce::Slider {
    public:
        void mouseDown(const juce::MouseEvent& e) override {
            menuClick_ = e.mods.isPopupMenu() || e.mods.isAltDown();
            if (!menuClick_) juce::Slider::mouseDown(e);
        }
        void mouseDrag(const juce::MouseEvent& e) override {
            if (!menuClick_) juce::Slider::mouseDrag(e);
        }
        void mouseUp(const juce::MouseEvent& e) override {
            if (!menuClick_) juce::Slider::mouseUp(e);
            menuClick_ = false;
        }

    private:
        bool menuClick_ = false;
    };

    struct ParamCell {
        juce::String id;
        juce::String label;
        juce::Label lbl;
        MenuGuardSlider slider;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attach;
    };

    OpenAmSx240Processor& proc_;
    std::function<void()> onClose_;
    HoverFn onHover_;
    juce::Label titleLbl_;
    suite::NoMenuClick<juce::TextButton> copyU2LBtn_, copyL2UBtn_, swapBtn_, closeBtn_;
    std::vector<std::unique_ptr<ParamCell>> cells_;
};

OpenAmSx240Editor::OpenAmSx240Editor(OpenAmSx240Processor& proc)
    : AudioProcessorEditor(&proc), processor_(proc), panel_(proc) {
    setTitle("OpenAM-SX240");
    setDescription("Hardware-Level 1984 SX-240 Synthesizer Emulator");
    setWantsKeyboardFocus(false);

    addAndMakeVisible(panel_);
    addAndMakeVisible(hoverBar_);

    panel_.onHoverInfo = [this](const juce::String& n, const juce::String& v, int cc, bool lck, bool lrn, const juce::String& d) {
        if (processor_.midiCc().isLearning())
            return;
        if (n.isEmpty()) { hoverBar_.clearInfo(); return; }
        hoverBar_.setInfo(n, v, cc, lck, lrn, d);
    };
    panel_.onToggleParamOverlay = [this] { toggleParamOverlay(); };

    suite::SuiteToolbar::Callbacks cb;
    cb.onPrevPatch = [this] {
        const int cur = processor_.getCurrentProgram();
        processor_.setCurrentProgram((cur + 47) % 48);
    };
    cb.onNextPatch = [this] {
        const int cur = processor_.getCurrentProgram();
        processor_.setCurrentProgram((cur + 1) % 48);
    };
    cb.onOpenBrowser = [this] { togglePatchBrowserOverlay(); };
    cb.onUndo = [this] { processor_.performUndo(); };
    cb.onRedo = [this] { processor_.performRedo(); };
    cb.onSelectAb = [this](int slot) { processor_.selectAbSlot(slot); };
    cb.onCopyAb = [this] { processor_.copyActiveAbSlot(); };
    cb.onPanic = [this] {
        stopAuditionAndPerformance();
        processor_.allNotesOff();
    };
    cb.onMasterVolumeChanged = [this](float db) {
        auto s = processor_.getExtendedSettings();
        s.rt.masterVolumeDb = db;
        processor_.applyExtendedSettings(s);
    };
    cb.onLimiterModeChanged = [this](int mode) {
        auto s = processor_.getExtendedSettings();
        s.rt.limiterMode = mode;
        processor_.applyExtendedSettings(s);
    };
    cb.onMasterLockToggled = [this](bool locked) {
        auto s = processor_.getExtendedSettings();
        s.rt.lockMasterSection = locked;
        processor_.applyExtendedSettings(s);
    };
    cb.onRenderWav = [this]() -> juce::File { return processor_.renderPreviewWav(); };
    cb.onToggleKeyboard = [this] {
        auto s = processor_.getExtendedSettings();
        s.keyboardVisible = !keyboardVisible_;
        processor_.applyExtendedSettings(s);
        setKeyboardVisible(s.keyboardVisible);
    };
    cb.onZoomSelected = [this](float factor) {
        const int totalH = panel_.currentLogicalH() + kToolbarH + (showHoverBar_ ? kHoverH : 0);
        if (factor <= 0.0f) {
            applyAspectAndSize(computeFittedWidth(this, sx240ui::Sx240Panel::kLogicalW, totalH, sx240ui::Sx240Panel::kLogicalW));
            return;
        }
        applyAspectAndSize(juce::roundToInt(sx240ui::Sx240Panel::kLogicalW * std::clamp(factor, 0.50f, 2.00f)));
    };
    cb.onOpenSettings = [this] { toggleExtendedSettingsOverlay(); };

    suiteToolbar_ = std::make_unique<suite::SuiteToolbar>(std::move(cb), false, false, true);
    addAndMakeVisible(*suiteToolbar_);

    const auto& initSettings = processor_.getExtendedSettings();
    keyboardVisible_ = initSettings.keyboardVisible;
    panel_.setKeyboardVisible(keyboardVisible_);
    applyUiPreferences(initSettings);

    setResizable(true, true);
    const int totalH = panel_.currentLogicalH() + kToolbarH + (showHoverBar_ ? kHoverH : 0);
    const int sw = processor_.savedEditorWidth();
    const int initW = (sw >= 960) ? sw : computeFittedWidth(this, sx240ui::Sx240Panel::kLogicalW, totalH, 1280);
    applyAspectAndSize(initW);

    timerCallback();
    startTimerHz(20);
}

OpenAmSx240Editor::~OpenAmSx240Editor() {
    stopTimer();
    stopAuditionAndPerformance();
    fileChooser_.reset();
    paramOverlay_.reset();
    patchBrowser_.reset();
    settingsDialog_.reset();
    suiteToolbar_.reset();
}

void OpenAmSx240Editor::applyUiPreferences(const suite::ExtendedSettings& s) {
    uiTheme_ = s.theme;
    qwertyEnabled_ = (processor_.wrapperType == juce::AudioProcessor::wrapperType_Standalone) || s.qwertyCaptureEnabled;
    showHoverBar_ = s.hoverBarEnabled;
    setWantsKeyboardFocus(qwertyEnabled_);
    panel_.setQwertyEnabled(qwertyEnabled_);
    panel_.setScrollWheelEnabled(s.scrollWheelEnabled);
    if (paramOverlay_) paramOverlay_->setScrollWheelEnabled(s.scrollWheelEnabled);
    tooltipWindow_.setMillisecondsBeforeTipAppears(s.tooltipsEnabled ? 550 : 1000000);
    hoverBar_.setVisible(showHoverBar_);
    const auto th = suite::ToolbarTheme::forTheme(uiTheme_, juce::Colour(0xFF36C2DA));
    if (suiteToolbar_) {
        suiteToolbar_->setMasterState(s.rt.masterVolumeDb, s.rt.limiterMode, s.rt.lockMasterSection);
        suiteToolbar_->setTheme(th);
        suiteToolbar_->setKeyboardVisibleState(keyboardVisible_);
    }
    hoverBar_.setTheme(th);
    if (patchBrowser_) patchBrowser_->setTheme(th);
    if (settingsDialog_) settingsDialog_->setTheme(th);
    resized();
    repaint();
}

void OpenAmSx240Editor::applyAspectAndSize(int preferredWidth) {
    const int logW = sx240ui::Sx240Panel::kLogicalW;
    const int logH = panel_.currentLogicalH() + kToolbarH + (showHoverBar_ ? kHoverH : 0);
    const double ratio = double(logW) / double(logH);
    const int minW = 960;
    const int minH = int(std::lround(double(minW) / ratio));
    const int maxW = 3040;
    const int maxH = int(std::lround(double(maxW) / ratio));

    if (auto* c = getConstrainer()) c->setFixedAspectRatio(ratio);
    setResizeLimits(minW, minH, maxW, maxH);

    const int w = std::clamp(preferredWidth, minW, maxW);
    const int h = int(std::lround(double(w) / ratio));
    setSize(w, h);
}

void OpenAmSx240Editor::setKeyboardVisible(bool visible) {
    if (!visible) stopAuditionAndPerformance();
    keyboardVisible_ = visible;
    panel_.setKeyboardVisible(visible);
    if (suiteToolbar_) suiteToolbar_->setKeyboardVisibleState(visible);
    const int curW = (getWidth() >= 960) ? getWidth() : 1280;
    applyAspectAndSize(curW);
}

void OpenAmSx240Editor::setBrowserOverlayVisible(bool show) {
    if (show && !patchBrowser_) { togglePatchBrowserOverlay(); return; }
    if (!show && patchBrowser_) {
        stopAuditionAndPerformance();
        patchBrowser_.reset();
        repaint();
    }
}

void OpenAmSx240Editor::setSettingsOverlayVisible(bool show) {
    if (show && !settingsDialog_) { toggleExtendedSettingsOverlay(); return; }
    if (!show && settingsDialog_) { settingsDialog_.reset(); repaint(); }
}

void OpenAmSx240Editor::setParamOverlayVisible(bool show) {
    if (show && !paramOverlay_) { toggleParamOverlay(); return; }
    if (!show && paramOverlay_) { paramOverlay_.reset(); repaint(); }
}

void OpenAmSx240Editor::toggleParamOverlay() {
    if (paramOverlay_) { paramOverlay_.reset(); repaint(); return; }
    patchBrowser_.reset();
    settingsDialog_.reset();
    paramOverlay_ = std::make_unique<ParamOverlayComponent>(
        processor_,
        [this] {
            paramOverlay_.reset();
            repaint();
        },
        processor_.getExtendedSettings().scrollWheelEnabled,
        [this](const juce::String& n, const juce::String& v, int cc, bool lck, bool lrn, const juce::String& d) {
            if (processor_.midiCc().isLearning())
                return;
            if (n.isEmpty()) { hoverBar_.clearInfo(); return; }
            hoverBar_.setInfo(n, v, cc, lck, lrn, d);
        });
    addAndMakeVisible(*paramOverlay_);
    resized();
}

void OpenAmSx240Editor::togglePatchBrowserOverlay() {
    if (patchBrowser_) {
        stopAuditionAndPerformance();
        patchBrowser_.reset();
        repaint();
        return;
    }
    settingsDialog_.reset();
    paramOverlay_.reset();
    processor_.rebuildPatchManagerBanks();

    suite::PatchBrowserComponent::Callbacks cb;
    cb.onLoadPatch = [this](const suite::PatchRecord& r) { processor_.loadPatchRecord(r); };
    cb.onAutoAudition = [this] {
        const uint64_t gen = ++auditionGen_;
        if (auditionActive_) {
            processor_.uiSetKey(24, false);
            processor_.uiSetKey(28, false);
            processor_.uiSetKey(31, false);
        }
        processor_.uiSetKey(24, true);
        processor_.uiSetKey(28, true);
        processor_.uiSetKey(31, true);
        auditionActive_ = true;
        juce::Timer::callAfterDelay(550, [safe = juce::Component::SafePointer<OpenAmSx240Editor>(this), gen] {
            if (safe == nullptr || safe->auditionGen_ != gen) return;
            safe->auditionActive_ = false;
            safe->processor_.uiSetKey(24, false);
            safe->processor_.uiSetKey(28, false);
            safe->processor_.uiSetKey(31, false);
        });
    };
    cb.onSavePatch = [this](const juce::String& n, const juce::String& cat) {
        processor_.saveCurrentPatchToUserBank(n, "user_default", cat);
    };
    cb.onSavePatchAs = cb.onSavePatch;
    cb.onRevertPatch = [this] { processor_.revertToSavedPatch(); };
    cb.onInitPatch = [this] { processor_.initPatch(); };
    cb.onMutatePatch = [this](float amt) { processor_.mutateCurrentPatch(amt); };
    cb.onCopyPatch = [this] { processor_.copyPatchToClipboard(); };
    cb.onPastePatch = [this] { processor_.pastePatchFromClipboard(); };
    cb.onImportFiles = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Import SX-240 Patches / SysEx / ROM",
            juce::File::getSpecialLocation(juce::File::userHomeDirectory),
            "*.syx;*.sx240patch;*.bin;*.rom");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectMultipleItems,
                                  [safe = juce::Component::SafePointer<OpenAmSx240Editor>(this)](const juce::FileChooser& fc) {
                                      if (safe == nullptr) return;
                                      for (const auto& f : fc.getResults()) safe->processor_.importPatchFile(f);
                                      safe->processor_.rebuildPatchManagerBanks();
                                      if (safe->patchBrowser_) safe->patchBrowser_->reload();
                                  });
    };
    cb.onExportSyx = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Export SX-240 48-Patch Bank (.syx)",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("sx240_bank.syx"),
            "*.syx");
        fileChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                                  [safe = juce::Component::SafePointer<OpenAmSx240Editor>(this)](const juce::FileChooser& fc) {
                                      if (safe == nullptr) return;
                                      const auto f = fc.getResult();
                                      if (f != juce::File()) safe->processor_.savePatchesSysexFile(f);
                                  });
    };
    cb.onExportZip = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Export SX-240 Patch Pack (.zip)",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("OpenAM-SX240-Pack.zip"),
            "*.zip");
        fileChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                                  [safe = juce::Component::SafePointer<OpenAmSx240Editor>(this)](const juce::FileChooser& fc) {
                                      if (safe == nullptr) return;
                                      const auto f = fc.getResult();
                                      if (f != juce::File()) safe->processor_.exportPatchPackZip(f);
                                  });
    };
    cb.onCreateUserBank = [this](const juce::String& n) { processor_.createUserPatchBank(n); if (patchBrowser_) patchBrowser_->reload(); };
    cb.onRenameUserBank = [this](const juce::String& id, const juce::String& n) { processor_.renameUserPatchBank(id, n); if (patchBrowser_) patchBrowser_->reload(); };
    cb.onDuplicateUserBank = [this](const juce::String& id) { processor_.duplicateUserPatchBank(id); if (patchBrowser_) patchBrowser_->reload(); };
    cb.onDeleteUserBank = [this](const juce::String& id) { processor_.deleteUserPatchBank(id); if (patchBrowser_) patchBrowser_->reload(); };
    cb.onRescan = [this] { processor_.rebuildPatchManagerBanks(); };
    cb.onStopAudition = [this] { stopAuditionAndPerformance(); };
    cb.onClose = [this] {
        stopAuditionAndPerformance();
        patchBrowser_.reset();
        repaint();
    };

    patchBrowser_ = std::make_unique<suite::PatchBrowserComponent>(processor_.patchManager(), std::move(cb));
    patchBrowser_->setTheme(suite::ToolbarTheme::forTheme(uiTheme_, juce::Colour(0xFF36C2DA)));
    addAndMakeVisible(*patchBrowser_);
    resized();
}

void OpenAmSx240Editor::toggleExtendedSettingsOverlay() {
    if (settingsDialog_) { settingsDialog_.reset(); repaint(); return; }
    patchBrowser_.reset();
    paramOverlay_.reset();

    suite::ExtendedSettingsDialog::Callbacks cb;
    cb.onSettingsChanged = [this](const suite::ExtendedSettings& next) {
        const bool kbChanged = (next.keyboardVisible != keyboardVisible_);
        processor_.applyExtendedSettings(next);
        if (kbChanged) setKeyboardVisible(next.keyboardVisible);
        applyUiPreferences(next);
    };
    cb.onSaveDefaults = [this]() { processor_.getExtendedSettings().saveDefaults("OpenAM-SX240"); };
    cb.onSaveCcProfile = [this](const juce::File& f) { processor_.midiCc().saveProfile(f); };
    cb.onLoadCcProfile = [this](const juce::File& f) {
        if (processor_.midiCc().loadProfile(f)) {
            processor_.markSessionStateDirty();
            if (settingsDialog_) settingsDialog_->refreshCcSummary();
        }
    };
    cb.onClose = [this] { settingsDialog_.reset(); repaint(); };

    auto romInfo = processor_.buildHardwareRomInfo();
    romInfo.onBrowseRom = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Select SX-240 Master (16KB) or Slave (8KB) EPROM",
            juce::File::getSpecialLocation(juce::File::userHomeDirectory), "*.bin;*.rom");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [safe = juce::Component::SafePointer<OpenAmSx240Editor>(this)](const juce::FileChooser& fc) {
                                      if (safe == nullptr) return;
                                      const auto f = fc.getResult();
                                      if (f.existsAsFile()) safe->processor_.importPatchFile(f);
                                  });
    };
    romInfo.onBackupNvram = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Save SX-240 8 KB NVRAM Backup",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("sx240_nvram.bin"), "*.bin");
        fileChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                                  [safe = juce::Component::SafePointer<OpenAmSx240Editor>(this)](const juce::FileChooser& fc) {
                                      if (safe == nullptr) return;
                                      const auto f = fc.getResult();
                                      if (f != juce::File()) safe->processor_.exportNvramBackup(f);
                                  });
    };
    romInfo.onRestoreNvram = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Restore SX-240 8 KB NVRAM Backup",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.bin");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [safe = juce::Component::SafePointer<OpenAmSx240Editor>(this)](const juce::FileChooser& fc) {
                                      if (safe == nullptr) return;
                                      const auto f = fc.getResult();
                                      if (f.existsAsFile()) safe->processor_.importNvramBackup(f);
                                  });
    };

    suite::ExtendedSettingsCapabilities caps;
    caps.showQuality = false;
    caps.showSafetyBuffer = false;
    caps.showMulticore = false;
    caps.showOpenGl = false;
    caps.showVelocityAftertouch = false;
    caps.showPitchBendOverride = false;
    caps.showMpe = false;
    caps.showMacros = false;
    caps.showTuningControls = false;
    caps.showVoiceControls = false;
    caps.showVoiceSpread = false;
    caps.showAuthenticDac = false;
    caps.showPostFxTab = false;
    caps.turboMidiLabel = "Fast CC Pacing (2.4 ms vs 4.5 ms; 31.25 kbps UART)";
    caps.sustainInvertLabel = "Invert CC 64 Polarity (Release Cancel)";

    settingsDialog_ = std::make_unique<suite::ExtendedSettingsDialog>(
        processor_.getExtendedSettings(), &processor_.midiCc(), &processor_.mtsClient(),
        romInfo, std::move(cb), "OpenAM-SX240", std::move(caps));
    settingsDialog_->setTheme(suite::ToolbarTheme::forTheme(uiTheme_, juce::Colour(0xFF36C2DA)));
    addAndMakeVisible(*settingsDialog_);
    resized();
}

void OpenAmSx240Editor::timerCallback() {
    if (processor_.midiCc().isLearning()) {
        hoverBar_.setInfo(processor_.midiCc().learningDisplayName(), "", -1, false, true,
                          "Listening for incoming MIDI CC (Esc or click banner to cancel)");
        wasLearning_ = true;
    }
    if (!processor_.midiCc().isLearning() && wasLearning_) {
        wasLearning_ = false;
        hoverBar_.clearInfo();
    }
    if (!suiteToolbar_) return;
    const auto s = processor_.getUiSnapshot();
    suiteToolbar_->setPatchDisplay(processor_.getProgramName(s.currentProgram), processor_.isPatchDirty());
    suiteToolbar_->setUndoState(processor_.canUndo(), processor_.canRedo());
    suiteToolbar_->setAbState(processor_.abActiveSlot());
    const auto& ext = processor_.getExtendedSettings();
    suiteToolbar_->setMasterState(ext.rt.masterVolumeDb, ext.rt.limiterMode, ext.rt.lockMasterSection);
    suiteToolbar_->setKeyboardVisibleState(keyboardVisible_);
    suiteToolbar_->setZoomPercent(juce::roundToInt(100.0f * float(getWidth()) / float(sx240ui::Sx240Panel::kLogicalW)));
    int activeVoices = 0;
    for (int v = 0; v < OpenAmSx240Processor::kTotalVoices; ++v)
        if (s.activeVoices & (1u << v)) ++activeVoices;
    suiteToolbar_->updateTelemetry(s.peakL, s.peakR, s.limiterGrDb, s.clipped, activeVoices, s.cpuLoadPct);
}

void OpenAmSx240Editor::paint(juce::Graphics& g) {
    g.fillAll(suite::ToolbarTheme::forTheme(uiTheme_, juce::Colour(0xFF36C2DA)).bg);
}

void OpenAmSx240Editor::paintOverChildren(juce::Graphics& g) {
    if (!dragHover_) return;
    const auto b = getLocalBounds().toFloat().reduced(8.0f);
    g.setColour(juce::Colour(0xCC0C1216));
    g.fillRoundedRectangle(b, 10.0f);
    g.setColour(juce::Colour(0xFF36C2DA));
    g.drawRoundedRectangle(b, 10.0f, 2.5f);
    g.setFont(juce::Font(juce::FontOptions(22.0f).withStyle("Bold")));
    g.setColour(juce::Colours::white);
    g.drawText("DROP SX-240 ROM (.BIN / .ROM) OR SYSEX (.SYX)",
               b.toNearestInt(), juce::Justification::centred);
}

void OpenAmSx240Editor::resized() {
    if (getWidth() >= 960 && getHeight() >= 360) {
        processor_.setSavedEditorSize(getWidth(), getHeight());
    }
    auto area = getLocalBounds();
    if (suiteToolbar_) suiteToolbar_->setBounds(area.removeFromTop(kToolbarH));
    if (showHoverBar_) hoverBar_.setBounds(area.removeFromBottom(kHoverH));
    else               hoverBar_.setBounds(0, 0, 0, 0);
    panel_.setBounds(area);

    auto overlayArea = getLocalBounds().withTrimmedTop(kToolbarH);
    if (patchBrowser_) patchBrowser_->setBounds(overlayArea);
    if (settingsDialog_) settingsDialog_->setBounds(overlayArea);
    if (paramOverlay_) paramOverlay_->setBounds(overlayArea.reduced(16, 12));
}

bool OpenAmSx240Editor::isInterestedInFileDrag(const juce::StringArray& files) {
    for (const auto& f : files) {
        const auto ext = juce::File(f).getFileExtension().toLowerCase();
        if (ext == ".bin" || ext == ".rom" || ext == ".syx" || ext == ".sx240patch") return true;
    }
    return false;
}

void OpenAmSx240Editor::filesDropped(const juce::StringArray& files, int, int) {
    dragHover_ = false;
    for (const auto& f : files) processor_.importPatchFile(juce::File(f));
    panel_.refreshSnapshot();
    repaint();
}

void OpenAmSx240Editor::releaseAllQwertyNotes() {
    for (size_t k = 0; k < qwertyDown_.size(); ++k) {
        if (qwertyDown_[k]) {
            qwertyDown_[k] = false;
            processor_.uiSetKey(int(k), false);
        }
    }
}

void OpenAmSx240Editor::stopAuditionAndPerformance() {
    ++auditionGen_;
    if (auditionActive_) {
        auditionActive_ = false;
        processor_.uiSetKey(24, false);
        processor_.uiSetKey(28, false);
        processor_.uiSetKey(31, false);
    }
    releaseAllQwertyNotes();
    panel_.releasePerformanceInputs();
}

void OpenAmSx240Editor::focusLost(FocusChangeType /*cause*/) {
    stopAuditionAndPerformance();
}

bool OpenAmSx240Editor::keyPressed(const juce::KeyPress& key) {
    if (juce::Component::getCurrentlyModalComponent() != nullptr) return false;
    if (key == juce::KeyPress::escapeKey) {
        if (processor_.midiCc().isLearning()) { processor_.midiCc().cancelLearn(); return true; }
        stopAuditionAndPerformance();
        if (patchBrowser_ != nullptr) { setBrowserOverlayVisible(false); return true; }
        if (settingsDialog_ != nullptr) { setSettingsOverlayVisible(false); return true; }
        if (paramOverlay_ != nullptr) { setParamOverlayVisible(false); return true; }
        processor_.allNotesOff();
        return true;
    }
    if (patchBrowser_ != nullptr || settingsDialog_ != nullptr || paramOverlay_ != nullptr) return false;
    if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr)
        return false;
    const auto mods = key.getModifiers();
    if (mods.isCommandDown() && !mods.isAltDown() && (key.getKeyCode() == 'Z' || key.getKeyCode() == 'z')) {
        if (mods.isShiftDown()) processor_.performRedo();
        else                    processor_.performUndo();
        return true;
    }
    if (!qwertyEnabled_ || mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown())
        return false;
    const int k = mapQwertyToKey0to60(key.getKeyCode());
    if (k >= 0 && !qwertyDown_[size_t(k)]) {
        qwertyDown_[size_t(k)] = true;
        processor_.uiSetKey(k, true);
        return true;
    }
    return false;
}

bool OpenAmSx240Editor::keyStateChanged(bool /*isKeyDown*/) {
    if (!qwertyEnabled_) return false;
    static constexpr int kKeys[] = {
        'Z','S','X','D','C','V','G','B','H','N','J','M',
        'Q','2','W','3','E','R','5','T','6','Y','7','U','I'
    };
    bool handled = false;
    for (int kc : kKeys) {
        const int k = mapQwertyToKey0to60(kc);
        if (k < 0) continue;
        const bool down = juce::KeyPress::isKeyCurrentlyDown(kc);
        if (qwertyDown_[size_t(k)] && !down) {
            qwertyDown_[size_t(k)] = false;
            processor_.uiSetKey(k, false);
            handled = true;
        }
    }
    return handled;
}
