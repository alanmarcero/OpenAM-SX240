/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "ExtendedSettings.h"
#include "WavDragButton.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <cmath>
#include <functional>

namespace suite
{

struct ToolbarTheme
{
    juce::Colour bg{0xff14161a};
    juce::Colour border{0xff2a2e36};
    juce::Colour surface{0xff1d2026};
    juce::Colour ink{0xfff1f3f5};
    juce::Colour muted{0xff949ba6};
    juce::Colour accent{0xffd9483b};
    juce::Colour ok{0xff44d482};
    juce::Colour warn{0xfff2b441};
    juce::Colour clip{0xffe63946};

    static ToolbarTheme forTheme(UiTheme t, juce::Colour brandAccent = juce::Colour(0xffd9483b))
    {
        ToolbarTheme p;
        p.accent = brandAccent;
        if (t == UiTheme::DarkGraphite) {
            p.bg = juce::Colour(0xff101114);
            p.surface = juce::Colour(0xff191b20);
            p.border = juce::Colour(0xff2c303a);
            p.ink = juce::Colour(0xffeef0f4);
            p.muted = juce::Colour(0xff8e96a4);
            return p;
        }
        if (t == UiTheme::HighContrast) {
            p.bg = juce::Colour(0xff000000);
            p.surface = juce::Colour(0xff121212);
            p.border = juce::Colour(0xffffffff);
            p.ink = juce::Colour(0xffffffff);
            p.muted = juce::Colour(0xffd0d0d0);
            p.accent = juce::Colour(0xffffdd00);
            return p;
        }
        return p;
    }
};

// Right-click and Alt-click open parameter menus in the suite, so non-parameter controls ignore them.
template <typename Control>
struct NoMenuClick final : Control
{
    using Control::Control;
    static bool isMenuClick(const juce::MouseEvent &e) noexcept
    {
        return e.mods.isPopupMenu() || e.mods.isAltDown();
    }
    void mouseDown(const juce::MouseEvent &e) override
    {
        menuGesture_ = isMenuClick(e);
        if (!menuGesture_)
            Control::mouseDown(e);
    }
    void mouseDrag(const juce::MouseEvent &e) override
    {
        if (!menuGesture_)
            Control::mouseDrag(e);
    }
    void mouseUp(const juce::MouseEvent &e) override
    {
        if (!menuGesture_)
            Control::mouseUp(e);
    }
    void mouseDoubleClick(const juce::MouseEvent &e) override
    {
        if (!isMenuClick(e))
            Control::mouseDoubleClick(e);
    }
    bool menuGesture_ = false;
};

// Unified 30px top commercial toolbar docked above the hardware front panel (zero distortion to panel layout).
class SuiteToolbar final : public juce::Component
{
public:
    static constexpr int kBarHeight = 30;

    struct Callbacks
    {
        std::function<void()> onOpenBrowser;
        std::function<void()> onPrevPatch;
        std::function<void()> onNextPatch;
        std::function<void()> onUndo;
        std::function<void()> onRedo;
        std::function<void(int slot)> onSelectAb;
        std::function<void()> onCopyAb;
        std::function<void()> onPanic;
        std::function<void(float db)> onMasterVolumeChanged;
        std::function<void(int mode)> onLimiterModeChanged;
        std::function<void(bool locked)> onMasterLockToggled;
        std::function<void()> onTogglePostFx;
        std::function<void(float scale)> onZoomSelected;
        std::function<void()> onToggleKeyboard;
        std::function<void()> onOpenSettings;
        std::function<juce::File()> onRenderWav;
        std::function<juce::File()> onRenderMidi;
    };

    explicit SuiteToolbar(Callbacks cb, bool showMidiDrag = true, bool showPostFx = true, bool showKeyboardToggle = true)
        : cb_(std::move(cb)), showMidiDrag_(showMidiDrag), showPostFx_(showPostFx), showKbToggle_(showKeyboardToggle)
    {
        auto styleBtn = [this](juce::TextButton &b, const juce::String &title, const juce::String &tip) {
            b.setTitle(title);
            b.setDescription(tip);
            b.setTooltip(tip);
            b.setWantsKeyboardFocus(false);
            addAndMakeVisible(b);
        };

        styleBtn(prevBtn_, "Previous Patch", "Load previous patch");
        styleBtn(patchBtn_, "Patch Browser", "Open Patch & Bank Browser");
        styleBtn(nextBtn_, "Next Patch", "Load next patch");
        styleBtn(undoBtn_, "Undo", "Undo (Cmd/Ctrl+Z)");
        styleBtn(redoBtn_, "Redo", "Redo (Cmd/Ctrl+Shift+Z)");
        styleBtn(abABtn_, "Slot A", "Switch to Compare Slot A");
        styleBtn(abBBtn_, "Slot B", "Switch to Compare Slot B");
        styleBtn(abCopyBtn_, "Copy A/B", "Copy active slot into the other A/B slot");
        styleBtn(panicBtn_, "MIDI Panic", "All Sound Off / Silence stuck notes (Esc)");
        styleBtn(limBtn_, "Safety Limiter", "Cycle output safety limiter mode (Off / Soft / Brickwall / Lookahead)");
        styleBtn(lockVolBtn_, "Lock Master", "Lock Master Volume & Safety Limiter across preset changes");
        styleBtn(wavBtn_, "Drag WAV", "Drag rendered audio preview clip to DAW");
        if (showMidiDrag_)
            styleBtn(midBtn_, "Drag MIDI", "Drag arpeggiator/sequencer MIDI clip to DAW");
        if (showPostFx_)
            styleBtn(fxBtn_, "Post-FX", "Toggle optional studio Post-FX Rack");
        if (showKbToggle_)
            styleBtn(kbBtn_, "Keyboard", "Show/hide on-screen keyboard");
        styleBtn(settingsBtn_, "Settings", "Open Extended Settings (Audio, MIDI, Tuning, ROM, Interface)");

        volSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
        volSlider_.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
        volSlider_.setRange(-36.0, 6.0, 0.1);
        volSlider_.setValue(0.0, juce::dontSendNotification);
        volSlider_.setDoubleClickReturnValue(true, 0.0);
        volSlider_.setTitle("Master Volume");
        volSlider_.setTooltip("Master Output Volume (dB; double-click for 0 dB)");
        volSlider_.setWantsKeyboardFocus(false);
        volSlider_.onValueChange = [this]() {
            if (cb_.onMasterVolumeChanged)
                cb_.onMasterVolumeChanged(static_cast<float>(volSlider_.getValue()));
        };
        addAndMakeVisible(volSlider_);

        zoomBox_.setTitle("UI Zoom");
        zoomBox_.setTooltip("Window UI Zoom scale");
        zoomBox_.setWantsKeyboardFocus(false);
        zoomBox_.addItem("50%", 50);
        zoomBox_.addItem("75%", 75);
        zoomBox_.addItem("100%", 100);
        zoomBox_.addItem("125%", 125);
        zoomBox_.addItem("150%", 150);
        zoomBox_.addItem("200%", 200);
        zoomBox_.addItem("Fit", 999);
        zoomBox_.setSelectedId(100, juce::dontSendNotification);
        zoomBox_.onChange = [this]() {
            if (!cb_.onZoomSelected)
                return;
            const int id = zoomBox_.getSelectedId();
            if (id == 999)
                cb_.onZoomSelected(-1.0f); // sentinel: fit to screen
            else if (id > 0)
                cb_.onZoomSelected(static_cast<float>(id) / 100.0f);
        };
        addAndMakeVisible(zoomBox_);

        prevBtn_.onClick = [this]() { if (cb_.onPrevPatch) cb_.onPrevPatch(); };
        patchBtn_.onClick = [this]() { if (cb_.onOpenBrowser) cb_.onOpenBrowser(); };
        nextBtn_.onClick = [this]() { if (cb_.onNextPatch) cb_.onNextPatch(); };
        undoBtn_.onClick = [this]() { if (cb_.onUndo) cb_.onUndo(); };
        redoBtn_.onClick = [this]() { if (cb_.onRedo) cb_.onRedo(); };
        abABtn_.onClick = [this]() { if (cb_.onSelectAb) cb_.onSelectAb(0); };
        abBBtn_.onClick = [this]() { if (cb_.onSelectAb) cb_.onSelectAb(1); };
        abCopyBtn_.onClick = [this]() { if (cb_.onCopyAb) cb_.onCopyAb(); };
        panicBtn_.onClick = [this]() {
            panicFlashTicks_ = 10;
            if (cb_.onPanic) cb_.onPanic();
            repaint();
        };
        limBtn_.onClick = [this]() {
            limiterMode_ = (limiterMode_ + 1) % 4;
            updateLimiterLabel();
            updateThemeColors();
            if (cb_.onLimiterModeChanged) cb_.onLimiterModeChanged(limiterMode_);
        };
        lockVolBtn_.onClick = [this]() {
            masterLocked_ = !masterLocked_;
            updateThemeColors();
            if (cb_.onMasterLockToggled) cb_.onMasterLockToggled(masterLocked_);
        };
        fxBtn_.onClick = [this]() { if (cb_.onTogglePostFx) cb_.onTogglePostFx(); };
        kbBtn_.onClick = [this]() { if (cb_.onToggleKeyboard) cb_.onToggleKeyboard(); };
        settingsBtn_.onClick = [this]() { if (cb_.onOpenSettings) cb_.onOpenSettings(); };

        wavBtn_.renderWavFile = [this]() { return cb_.onRenderWav ? cb_.onRenderWav() : juce::File{}; };
        midBtn_.renderMidiFile = [this]() { return cb_.onRenderMidi ? cb_.onRenderMidi() : juce::File{}; };

        updateLimiterLabel();
        updateThemeColors();
    }

    void setTheme(const ToolbarTheme &t)
    {
        theme_ = t;
        updateThemeColors();
        repaint();
    }

    void setPatchDisplay(const juce::String &name, bool dirty)
    {
        const juce::String label = (dirty ? "* " : "") + (name.isEmpty() ? juce::String("Init") : name) + "  v";
        if (patchBtn_.getButtonText() != label)
            patchBtn_.setButtonText(label);
    }

    void setUndoState(bool canUndo, bool canRedo)
    {
        undoBtn_.setEnabled(canUndo);
        redoBtn_.setEnabled(canRedo);
    }

    void setAbState(int activeSlot)
    {
        if (abActive_ == activeSlot)
            return;
        abActive_ = activeSlot;
        abCopyBtn_.setButtonText(abActive_ == 0 ? "A>B" : "B>A");
        updateThemeColors();
    }

    void setMasterState(float db, int limMode, bool locked)
    {
        if (std::abs(static_cast<float>(volSlider_.getValue()) - db) > 0.05f)
            volSlider_.setValue(db, juce::dontSendNotification);
        if (limiterMode_ != limMode) {
            limiterMode_ = std::clamp(limMode, 0, 3);
            updateLimiterLabel();
            updateThemeColors();
        }
        if (masterLocked_ != locked) {
            masterLocked_ = locked;
            updateThemeColors();
        }
    }

    void setPostFxActive(bool active)
    {
        if (postFxActive_ == active)
            return;
        postFxActive_ = active;
        updateThemeColors();
    }

    void setKeyboardVisibleState(bool visible)
    {
        if (kbVisible_ == visible)
            return;
        kbVisible_ = visible;
        updateThemeColors();
    }

    void setZoomPercent(int pct)
    {
        if (pct == 50 || pct == 75 || pct == 100 || pct == 125 || pct == 150 || pct == 200)
            zoomBox_.setSelectedId(pct, juce::dontSendNotification);
    }

    void updateTelemetry(float peakL, float peakR, float grDb, bool clipped, int voices, float cpuPct)
    {
        const float nextPeakL = std::clamp(peakL, 0.0f, 1.5f);
        const float nextPeakR = std::clamp(peakR, 0.0f, 1.5f);
        const float nextGrDb = std::clamp(grDb, 0.0f, 24.0f);
        const int nextVoices = std::max(0, voices);
        const float nextCpuPct = std::clamp(cpuPct, 0.0f, 100.0f);
        const int prevCpuInt = static_cast<int>(std::round(cpuPct_));
        const int nextCpuInt = static_cast<int>(std::round(nextCpuPct));
        const bool prevGr = grDb_ > 0.3f;
        const bool nextGr = nextGrDb > 0.3f;
        const bool changed = std::abs(nextPeakL - peakL_) > 0.004f
                          || std::abs(nextPeakR - peakR_) > 0.004f
                          || (nextPeakL == 0.0f && peakL_ != 0.0f)
                          || (nextPeakR == 0.0f && peakR_ != 0.0f)
                          || prevGr != nextGr
                          || clipped != clipped_
                          || nextVoices != voices_
                          || nextCpuInt != prevCpuInt
                          || panicFlashTicks_ > 0;
        if (panicFlashTicks_ > 0)
            --panicFlashTicks_;
        if (!changed)
            return;
        peakL_ = nextPeakL;
        peakR_ = nextPeakR;
        grDb_ = nextGrDb;
        clipped_ = clipped;
        voices_ = nextVoices;
        cpuPct_ = nextCpuPct;
        if (!meterBounds_.isEmpty())
            repaint(meterBounds_);
    }

    void paint(juce::Graphics &g) override
    {
        const auto b = getLocalBounds();
        g.fillAll(theme_.bg);
        g.setColour(theme_.border);
        g.fillRect(0, b.getBottom() - 1, b.getWidth(), 1);

        // Stereo VU + Limiter GR LED + Voice/CPU readout
        if (!meterBounds_.isEmpty()) {
            const auto mb = meterBounds_.toFloat().reduced(1.0f, 4.0f);
            g.setColour(theme_.surface);
            g.fillRoundedRectangle(mb, 3.0f);
            g.setColour(theme_.border);
            g.drawRoundedRectangle(mb, 3.0f, 1.0f);

            const float meterW = std::max(24.0f, mb.getWidth() - 62.0f);
            const float barX = mb.getX() + 4.0f;
            const float barH = 4.5f;
            const float yL = mb.getY() + 4.0f;
            const float yR = yL + barH + 2.0f;

            auto drawBar = [&](float y, float peak) {
                g.setColour(juce::Colour(0xff0b0d10));
                g.fillRect(barX, y, meterW, barH);
                const float norm = std::clamp(peak, 0.0f, 1.0f);
                const juce::Colour c = (peak >= 0.99f) ? theme_.clip
                                     : (peak >= 0.78f) ? theme_.warn : theme_.ok;
                g.setColour(c);
                g.fillRect(barX, y, meterW * norm, barH);
            };
            drawBar(yL, peakL_);
            drawBar(yR, peakR_);

            // GR LED dot
            const float ledX = barX + meterW + 4.0f;
            const bool grActive = grDb_ > 0.3f;
            g.setColour(clipped_ ? theme_.clip : (grActive ? theme_.warn : theme_.border));
            g.fillEllipse(ledX, mb.getCentreY() - 3.5f, 7.0f, 7.0f);

            // Voices & CPU compact readout
            g.setColour(theme_.muted);
            g.setFont(juce::FontOptions(10.0f));
            const juce::String stat = "V:" + juce::String(voices_) + " " + juce::String(static_cast<int>(std::round(cpuPct_))) + "%";
            g.drawText(stat, static_cast<int>(ledX + 9.0f), b.getY(), 50, b.getHeight(), juce::Justification::centredLeft, false);
        }
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(6, 3);
        const int h = r.getHeight();
        const int gap = 3;

        // Left: Patch browser nav
        prevBtn_.setBounds(r.removeFromLeft(22));
        r.removeFromLeft(2);
        const int patchW = std::clamp(getWidth() / 5, 130, 240);
        patchBtn_.setBounds(r.removeFromLeft(patchW));
        r.removeFromLeft(2);
        nextBtn_.setBounds(r.removeFromLeft(22));
        r.removeFromLeft(gap * 2);

        // Undo / Redo
        undoBtn_.setBounds(r.removeFromLeft(26));
        r.removeFromLeft(2);
        redoBtn_.setBounds(r.removeFromLeft(26));
        r.removeFromLeft(gap * 2);

        // A / B Compare
        abABtn_.setBounds(r.removeFromLeft(22));
        r.removeFromLeft(1);
        abBBtn_.setBounds(r.removeFromLeft(22));
        r.removeFromLeft(2);
        // 42 px fits "A>B" in Verdana, the Windows default font.
        abCopyBtn_.setBounds(r.removeFromLeft(42));
        r.removeFromLeft(gap * 2);

        // Right-aligned utilities
        settingsBtn_.setBounds(r.removeFromRight(58));
        r.removeFromRight(gap);
        if (showKbToggle_) {
            kbBtn_.setBounds(r.removeFromRight(28));
            r.removeFromRight(gap);
        }
        zoomBox_.setBounds(r.removeFromRight(72));
        r.removeFromRight(gap);
        if (showPostFx_) {
            fxBtn_.setBounds(r.removeFromRight(30));
            r.removeFromRight(gap);
        }
        if (showMidiDrag_) {
            midBtn_.setBounds(r.removeFromRight(34));
            r.removeFromRight(2);
        }
        wavBtn_.setBounds(r.removeFromRight(36));
        r.removeFromRight(gap * 2);

        // Panic (always visible)
        panicBtn_.setBounds(r.removeFromRight(46));
        r.removeFromRight(gap * 2);

        // Master Volume + Limiter + Lock
        lockVolBtn_.setBounds(r.removeFromRight(36));
        r.removeFromRight(2);
        limBtn_.setBounds(r.removeFromRight(48));
        r.removeFromRight(2);
        const int volW = std::min(76, std::max(44, r.getWidth() / 3));
        volSlider_.setBounds(r.removeFromRight(volW));
        r.removeFromRight(gap * 2);

        // Remaining center-right space: compact capped Stereo VU + GR + Voices/CPU
        const int meterW = std::min(r.getWidth(), 180);
        meterBounds_ = (meterW >= 96) ? r.removeFromRight(meterW).withHeight(h) : juce::Rectangle<int>{};
    }

private:
    void updateLimiterLabel()
    {
        static constexpr const char *kLabels[4] = {"LIM:-", "SOFT", "BRKW", "LOOK"};
        limBtn_.setButtonText(kLabels[std::clamp(limiterMode_, 0, 3)]);
    }

    void updateThemeColors()
    {
        auto applyBtn = [this](juce::TextButton &b, bool active, bool danger = false) {
            const auto bg = danger ? theme_.clip.withAlpha(0.85f)
                          : active ? theme_.accent.withAlpha(0.85f) : theme_.surface;
            b.setColour(juce::TextButton::buttonColourId, bg);
            b.setColour(juce::TextButton::buttonOnColourId, theme_.accent);
            b.setColour(juce::TextButton::textColourOffId, theme_.ink);
            b.setColour(juce::TextButton::textColourOnId, theme_.ink);
        };
        applyBtn(prevBtn_, false);
        applyBtn(patchBtn_, false);
        applyBtn(nextBtn_, false);
        applyBtn(undoBtn_, false);
        applyBtn(redoBtn_, false);
        applyBtn(abABtn_, abActive_ == 0);
        applyBtn(abBBtn_, abActive_ == 1);
        applyBtn(abCopyBtn_, false);
        applyBtn(panicBtn_, false, true);
        applyBtn(limBtn_, limiterMode_ != 0);
        applyBtn(lockVolBtn_, masterLocked_);
        applyBtn(wavBtn_, false);
        applyBtn(midBtn_, false);
        applyBtn(fxBtn_, postFxActive_);
        applyBtn(kbBtn_, kbVisible_);
        applyBtn(settingsBtn_, false);

        zoomBox_.setColour(juce::ComboBox::backgroundColourId, theme_.surface);
        zoomBox_.setColour(juce::ComboBox::textColourId, theme_.ink);
        zoomBox_.setColour(juce::ComboBox::outlineColourId, theme_.border);
    }

    Callbacks cb_;
    ToolbarTheme theme_;
    bool showMidiDrag_ = true;
    bool showPostFx_ = true;
    bool showKbToggle_ = true;

    NoMenuClick<juce::TextButton> prevBtn_{"<"}, patchBtn_{"Init  v"}, nextBtn_{">"};
    NoMenuClick<juce::TextButton> undoBtn_{"<-"}, redoBtn_{"->"};
    NoMenuClick<juce::TextButton> abABtn_{"A"}, abBBtn_{"B"}, abCopyBtn_{"A>B"};
    NoMenuClick<juce::TextButton> panicBtn_{"PANIC"};
    NoMenuClick<juce::Slider> volSlider_;
    NoMenuClick<juce::TextButton> limBtn_{"SOFT"}, lockVolBtn_{"LCK"};
    WavDragButton wavBtn_{"WAV"};
    MidiDragButton midBtn_{"MID"};
    NoMenuClick<juce::TextButton> fxBtn_{"FX"}, kbBtn_{"KB"}, settingsBtn_{"Setup"};
    juce::ComboBox zoomBox_;

    juce::Rectangle<int> meterBounds_;
    int abActive_ = 0;
    int limiterMode_ = 1;
    bool masterLocked_ = false;
    bool postFxActive_ = false;
    bool kbVisible_ = true;
    float peakL_ = 0.0f;
    float peakR_ = 0.0f;
    float grDb_ = 0.0f;
    bool clipped_ = false;
    int voices_ = 0;
    float cpuPct_ = 0.0f;
    int panicFlashTicks_ = 0;
};

// Docked slim 20px bottom parameter hover/value readout bar.
class HoverInfoBar final : public juce::Component
{
public:
    static constexpr int kBarHeight = 20;

    void setTheme(const ToolbarTheme &t)
    {
        theme_ = t;
        repaint();
    }

    void setVersionText(const juce::String &version)
    {
        if (versionText_ == version)
            return;
        versionText_ = version;
        repaint();
    }

    const juce::String &versionText() const noexcept { return versionText_; }

    void setInfo(const juce::String &paramName, const juce::String &formattedValue,
                 int ccNum, bool locked, bool learning, const juce::String &description)
    {
        if (name_ == paramName && value_ == formattedValue && cc_ == ccNum
            && locked_ == locked && learning_ == learning && desc_ == description) {
            return;
        }
        name_ = paramName;
        value_ = formattedValue;
        cc_ = ccNum;
        locked_ = locked;
        learning_ = learning;
        desc_ = description;
        repaint();
    }

    void clearInfo()
    {
        setInfo({}, {}, -1, false, false, "Hover any control for live value, MIDI CC, and help. Right-click or Alt-click for Lock / CC / Value.");
    }

    void paint(juce::Graphics &g) override
    {
        const auto b = getLocalBounds();
        g.fillAll(theme_.bg);
        g.setColour(theme_.border);
        g.fillRect(0, 0, b.getWidth(), 1);

        auto r = b.reduced(8, 1);
        g.setFont(juce::FontOptions(11.5f));
        if (versionText_.isNotEmpty()) {
            r.removeFromRight(18);
            const int verW = std::max(44, juce::GlyphArrangement::getStringWidthInt(g.getCurrentFont(), versionText_) + 6);
            const auto verRect = r.removeFromRight(verW);
            r.removeFromRight(8);
            g.setColour(theme_.ink.withAlpha(0.72f));
            g.drawText(versionText_, verRect, juce::Justification::centredRight, false);
        }
        if (name_.isNotEmpty()) {
            g.setColour(theme_.ink);
            g.drawText(name_, r.removeFromLeft(160), juce::Justification::centredLeft, true);
            g.setColour(theme_.accent);
            g.drawText(value_, r.removeFromLeft(110), juce::Justification::centredLeft, true);
            if (learning_) {
                g.setColour(theme_.warn);
                g.drawText("[LEARNING CC...]", r.removeFromLeft(110), juce::Justification::centredLeft, false);
            } else if (cc_ >= 0) {
                g.setColour(theme_.ok);
                g.drawText("CC " + juce::String(cc_), r.removeFromLeft(56), juce::Justification::centredLeft, false);
            }
            if (locked_) {
                g.setColour(theme_.warn);
                g.drawText("LOCKED", r.removeFromLeft(58), juce::Justification::centredLeft, false);
            }
        }
        g.setColour(theme_.muted);
        g.drawText(desc_, r, juce::Justification::centredLeft, true);
    }

private:
    ToolbarTheme theme_;
    juce::String name_;
    juce::String value_;
    juce::String desc_{"Hover any control for live value, MIDI CC, and help. Right-click or Alt-click for Lock / CC / Value."};
#ifdef JucePlugin_VersionString
    juce::String versionText_{"v" JucePlugin_VersionString};
#else
    juce::String versionText_;
#endif
    int cc_ = -1;
    bool locked_ = false;
    bool learning_ = false;
};

} // namespace suite
