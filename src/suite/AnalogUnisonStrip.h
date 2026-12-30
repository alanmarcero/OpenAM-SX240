/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "AnalogUnisonEnsemble.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>

namespace suite
{

inline constexpr const char *kParamUnisonOn = "openam_unison_on";
inline constexpr const char *kParamUnisonModel = "openam_unison_model";
inline constexpr const char *kParamUnisonVoices = "openam_unison_voices";
inline constexpr const char *kParamUnisonDetune = "openam_unison_detune";
inline constexpr const char *kParamUnisonSpread = "openam_unison_spread";
inline constexpr const char *kParamUnisonBody = "openam_unison_body";
inline constexpr const char *kParamUnisonVintage = "openam_unison_vintage";

inline std::unique_ptr<juce::AudioProcessorParameterGroup> createAnalogUnisonParamGroup()
{
    auto grp = std::make_unique<juce::AudioProcessorParameterGroup>("openam_unison", "Analog Unison", "|");

    grp->addChild(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{kParamUnisonOn, 1}, "Unison", false));

    grp->addChild(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID{kParamUnisonModel, 1}, "Unison Model", 0, 2, 1,
        juce::AudioParameterIntAttributes()
            .withStringFromValueFunction([](int v, int) -> juce::String {
                if (v <= 0) return "Classic";
                if (v == 1) return "Analog 60%";
                return "Analog Full";
            })
            .withValueFromStringFunction([](const juce::String &t) -> int {
                const auto s = t.trim();
                if (s.equalsIgnoreCase("Classic")) return 0;
                if (s.equalsIgnoreCase("Analog 60%") || s.equalsIgnoreCase("Analog 60")) return 1;
                if (s.equalsIgnoreCase("Analog Full") || s.equalsIgnoreCase("Full")) return 2;
                return s.getIntValue();
            })));

    grp->addChild(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID{kParamUnisonVoices, 1}, "Unison Voices", 2, 12, 4));

    grp->addChild(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{kParamUnisonDetune, 1}, "Unison Detune",
        juce::NormalisableRange<float>(0.0f, 50.0f, 0.1f), 14.0f,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction(
            [](float v, int) { return juce::String(v, 1) + " ct"; })));

    grp->addChild(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{kParamUnisonSpread, 1}, "Unison Spread",
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.5f), 75.0f,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction(
            [](float v, int) { return juce::String(juce::roundToInt(v)) + "%"; })));

    grp->addChild(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{kParamUnisonBody, 1}, "Unison Body Anchor",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction(
            [](float v, int) { return juce::String(juce::roundToInt(v)) + "%"; })));

    grp->addChild(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{kParamUnisonVintage, 1}, "Unison Vintage Drift",
        juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction(
            [](float v, int) { return juce::String(juce::roundToInt(v)) + "%"; })));

    return grp;
}

// Resets missing openam_unison_* parameters to clean defaults when loading older project XML states.
inline void resetMissingUnisonParams(juce::AudioProcessorValueTreeState &apvts,
                                     const juce::XmlElement *apvtsXml)
{
    struct DefItem { const char *id; float plain; };
    static constexpr DefItem kDefs[] = {
        {kParamUnisonOn, 0.0f},
        {kParamUnisonModel, 1.0f},
        {kParamUnisonVoices, 4.0f},
        {kParamUnisonDetune, 14.0f},
        {kParamUnisonSpread, 75.0f},
        {kParamUnisonBody, 100.0f},
        {kParamUnisonVintage, 100.0f},
    };
    auto hasParamInXml = [&](const char *id) noexcept -> bool {
        if (apvtsXml == nullptr)
            return false;
        for (const auto *child : apvtsXml->getChildIterator()) {
            if (child->hasTagName("PARAM") && child->getStringAttribute("id") == id)
                return true;
        }
        return false;
    };
    for (const auto &d : kDefs) {
        if (hasParamInXml(d.id))
            continue;
        if (auto *p = apvts.getParameter(d.id))
            p->setValueNotifyingHost(std::clamp(p->convertTo0to1(d.plain), 0.0f, 1.0f));
    }
}

struct AnalogUnisonParamRefs
{
    std::atomic<float> *on = nullptr;
    std::atomic<float> *model = nullptr;
    std::atomic<float> *voices = nullptr;
    std::atomic<float> *detune = nullptr;
    std::atomic<float> *spread = nullptr;
    std::atomic<float> *body = nullptr;
    std::atomic<float> *vintage = nullptr;

    void bind(juce::AudioProcessorValueTreeState &apvts) noexcept
    {
        on = apvts.getRawParameterValue(kParamUnisonOn);
        model = apvts.getRawParameterValue(kParamUnisonModel);
        voices = apvts.getRawParameterValue(kParamUnisonVoices);
        detune = apvts.getRawParameterValue(kParamUnisonDetune);
        spread = apvts.getRawParameterValue(kParamUnisonSpread);
        body = apvts.getRawParameterValue(kParamUnisonBody);
        vintage = apvts.getRawParameterValue(kParamUnisonVintage);
    }

    template <typename ReadFn>
    AnalogUnisonEnsemble::Params readWith(ReadFn &&get) const noexcept
    {
        AnalogUnisonEnsemble::Params p;
        p.enabled = (on != nullptr) && (get(on) >= 0.5f);
        p.model = (model != nullptr) ? std::clamp(static_cast<int>(std::lround(get(model))), 0, 2) : 1;
        p.voices = (voices != nullptr) ? std::clamp(static_cast<int>(std::lround(get(voices))), 2, 12) : 4;
        p.detuneCents = (detune != nullptr) ? std::clamp(get(detune), 0.0f, 50.0f) : 14.0f;
        p.spread = (spread != nullptr) ? std::clamp(get(spread) * 0.01f, 0.0f, 1.0f) : 0.75f;
        p.body = (body != nullptr) ? std::clamp(get(body) * 0.01f, 0.0f, 1.0f) : 1.0f;
        p.vintage = (vintage != nullptr) ? std::clamp(get(vintage) * 0.01f, 0.0f, 1.0f) : 1.0f;
        return p;
    }

    AnalogUnisonEnsemble::Params read() const noexcept
    {
        return readWith([](const std::atomic<float> *raw) noexcept {
            return raw->load(std::memory_order_relaxed);
        });
    }
};

// Period-authentic hardware UNISON control strip / module shared across subtractive instruments.
// Provides [UNISON] On/Off button + LED, [ANALOG] mode switch with right-click Model/Body/Vintage
// popup menu, and VOICES / DETUNE / SPREAD faders or rotary knobs with 1:1 gesture pairing.
class AnalogUnisonStrip final : public juce::Component
{
public:
    enum class LayoutKind : uint8_t { WideStrip = 0, CompactBox = 1 };
    enum class ControlKind : uint8_t { HorizontalFader = 0, RotaryKnob = 1 };

    struct Theme
    {
        LayoutKind layout = LayoutKind::WideStrip;
        ControlKind controlKind = ControlKind::HorizontalFader;
        bool drawWell = true;
        bool roundLed = false;
        float cornerRadius = 2.5f;

        juce::Colour wellTop{0xff252421};
        juce::Colour wellBot{0xff191816};
        juce::Colour wellBorder{0x44d6d4ce};
        juce::Colour ruleCol{0xffd84733};
        juce::Colour headerInk{0xffe3e1dc};
        juce::Colour labelInk{0xffcfcdc7};
        juce::Colour valueInk{0xffb4e8eb};

        juce::Colour btnOffTop{0xff6f757c};
        juce::Colour btnOffBot{0xff595e65};
        juce::Colour btnOnTop{0xffdc4834};
        juce::Colour btnOnBot{0xffab3222};
        juce::Colour analogOnTop{0xff3aaee6};
        juce::Colour analogOnBot{0xff237ba8};
        juce::Colour btnInkDark{0xff111315};
        juce::Colour btnInkLight{0xfff4f2ee};

        juce::Colour ledOff{0xff3a1012};
        juce::Colour ledOn{0xffff3030};
        juce::Colour ledCore{0xffffe4e4};

        juce::Colour slotBg{0xff09090b};
        juce::Colour trackFill{0xff49a9d8};
        juce::Colour capTop{0xff3d3f44};
        juce::Colour capBot{0xff212226};
        juce::Colour capAccent{0xffe64430};
    };

    explicit AnalogUnisonStrip(juce::AudioProcessorValueTreeState &apvts)
        : AnalogUnisonStrip(apvts, Theme{})
    {
    }

    AnalogUnisonStrip(juce::AudioProcessorValueTreeState &apvts, const Theme &theme)
        : apvts_(apvts), theme_(theme)
    {
        refs_.bind(apvts_);
        setRepaintsOnMouseActivity(false);
        setWantsKeyboardFocus(false);
        setTitle("Analog Unison Controls");
    }

    ~AnalogUnisonStrip() override
    {
        cancelActiveGesture();
        if (menuOpen_)
            juce::PopupMenu::dismissAllActiveMenus();
    }

    std::function<void(const juce::String &paramId, juce::Component &anchor, const juce::MouseEvent &e)> onParamContextMenu;
    std::function<void(juce::Component &anchor)> onAnalogMidiMenu;
    std::function<void(const char *label)> onUndoCheckpoint;
    std::function<juce::Font(float heightPx, bool mono)> fontProvider;
    std::function<float(const std::atomic<float> *raw)> valueReader;

    void setTheme(const Theme &t)
    {
        theme_ = t;
        resized();
        repaint();
    }

    void setScrollWheelEnabled(bool enabled) noexcept { scrollEnabled_ = enabled; }
    bool isUnisonEnabled() const noexcept { return cached_.enabled; }
    int unisonModel() const noexcept { return cached_.model; }

    void syncFromProcessor()
    {
        const auto next = valueReader ? refs_.readWith([this](const std::atomic<float> *raw) { return valueReader(raw); })
                                      : refs_.read();
        const bool changed = (next.enabled != cached_.enabled)
                          || (next.model != cached_.model)
                          || (next.voices != cached_.voices)
                          || (std::abs(next.detuneCents - cached_.detuneCents) > 0.02f)
                          || (std::abs(next.spread - cached_.spread) > 0.002f)
                          || (std::abs(next.body - cached_.body) > 0.005f)
                          || (std::abs(next.vintage - cached_.vintage) > 0.005f);
        if (!changed)
            return;
        cached_ = next;
        repaint();
    }

    void cancelActiveGesture()
    {
        draggingKnob_ = -1;
        if (!gestureOpen_ || gestureParamId_.isEmpty())
            return;
        gestureOpen_ = false;
        if (auto *p = apvts_.getParameter(gestureParamId_))
            p->endChangeGesture();
        gestureParamId_.clear();
    }

    void visibilityChanged() override
    {
        if (!isVisible())
            cancelActiveGesture();
    }

    void buildAnalogModeMenu(juce::PopupMenu &menu) const
    {
        const auto cur = valueReader ? refs_.readWith([this](const std::atomic<float> *raw) { return valueReader(raw); })
                                     : refs_.read();
        menu.addSectionHeader("UNISON MODEL");
        menu.addItem(101, "Classic Digital", true, cur.model == 0);
        menu.addItem(102, "Analog 60% (Calibrated)", true, cur.model == 1);
        menu.addItem(103, "Analog Full (Wide Drift)", true, cur.model == 2);

        juce::PopupMenu bodyMenu;
        static constexpr int kPcts[5] = {100, 75, 50, 25, 0};
        const int curBody = juce::roundToInt(cur.body * 100.0f);
        for (int i = 0; i < 5; ++i) {
            const juce::String lbl = (kPcts[i] == 100) ? "100% (Full ZDF Low Anchor)"
                                   : ((kPcts[i] == 0) ? "0% (Unanchored)" : juce::String(kPcts[i]) + "%");
            bodyMenu.addItem(200 + i, lbl, true, std::abs(curBody - kPcts[i]) <= 12);
        }
        menu.addSeparator();
        menu.addSubMenu("Body (Low-End Anchor)", bodyMenu);

        juce::PopupMenu vintMenu;
        const int curVint = juce::roundToInt(cur.vintage * 100.0f);
        for (int i = 0; i < 5; ++i) {
            const juce::String lbl = (kPcts[i] == 100) ? "100% (Authentic Card Drift)"
                                   : ((kPcts[i] == 0) ? "0% (Matched Cards)" : juce::String(kPcts[i]) + "%");
            vintMenu.addItem(300 + i, lbl, true, std::abs(curVint - kPcts[i]) <= 12);
        }
        menu.addSubMenu("Vintage (Drift & Trim)", vintMenu);
        if (onAnalogMidiMenu) {
            menu.addSeparator();
            menu.addItem(400, "Lock / MIDI CC...");
        }
    }

    void applyAnalogModeMenuResult(int result)
    {
        static constexpr float kPcts[5] = {100.0f, 75.0f, 50.0f, 25.0f, 0.0f};
        if (result >= 101 && result <= 103) {
            setParamWithGesture(kParamUnisonModel, static_cast<float>(result - 101));
            return;
        }
        if (result >= 200 && result < 205) {
            setParamWithGesture(kParamUnisonBody, kPcts[result - 200]);
            return;
        }
        if (result >= 300 && result < 305)
            setParamWithGesture(kParamUnisonVintage, kPcts[result - 300]);
        if (result == 400 && onAnalogMidiMenu)
            onAnalogMidiMenu(*this);
    }

    juce::Rectangle<float> unisonButtonBounds() const noexcept { return unisonBtnRect_; }
    juce::Rectangle<float> analogButtonBounds() const noexcept { return analogBtnRect_; }
    juce::Rectangle<float> dialBounds(int index) const noexcept
    {
        return (index >= 0 && index < 3) ? paramRects_[static_cast<size_t>(index)] : juce::Rectangle<float>{};
    }

    void resized() override
    {
        const auto b = getLocalBounds().toFloat();
        if (theme_.layout == LayoutKind::CompactBox || b.getWidth() < 360.0f) {
            const float padX = 8.0f;
            const float topY = 17.0f;
            const float btnH = std::clamp(b.getHeight() * 0.24f, 17.0f, 22.0f);
            const float halfW = (b.getWidth() - padX * 2.0f - 6.0f) * 0.5f;
            unisonBtnRect_ = {padX, topY, halfW, btnH};
            analogBtnRect_ = {padX + halfW + 6.0f, topY, halfW, btnH};
            ledRect_ = {unisonBtnRect_.getX() + 5.0f, unisonBtnRect_.getCentreY() - 2.5f, 8.0f, 5.0f};

            const float rowY = topY + btnH + 4.0f;
            const float rowH = std::max(24.0f, b.getBottom() - rowY - 4.0f);
            const float cellW = (b.getWidth() - padX * 2.0f - 8.0f) / 3.0f;
            for (int i = 0; i < 3; ++i)
                paramRects_[static_cast<size_t>(i)] = {padX + static_cast<float>(i) * (cellW + 4.0f), rowY, cellW, rowH};
            return;
        }

        const float padX = 10.0f;
        const float topHeader = 12.5f;
        const float availH = std::max(20.0f, b.getHeight() - topHeader - 4.0f);
        const float btnW1 = std::clamp(b.getWidth() * 0.108f, 50.0f, 64.0f);
        const float btnW2 = std::clamp(b.getWidth() * 0.128f, 58.0f, 76.0f);
        const float btnH = std::clamp(availH - 9.0f, 17.0f, 23.0f);
        const float btnY = b.getBottom() - 5.5f - btnH;

        unisonBtnRect_ = {padX, btnY, btnW1, btnH};
        analogBtnRect_ = {unisonBtnRect_.getRight() + 6.0f, btnY, btnW2, btnH};
        ledRect_ = {unisonBtnRect_.getCentreX() - 6.0f, btnY - 6.2f, 12.0f, 4.0f};

        const float slidersX = analogBtnRect_.getRight() + 10.0f;
        const float slidersW = std::max(90.0f, b.getRight() - padX - slidersX);
        const float gap = 8.0f;
        const float cellW = (slidersW - gap * 2.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            paramRects_[static_cast<size_t>(i)] = {
                slidersX + static_cast<float>(i) * (cellW + gap),
                topHeader + 0.5f,
                cellW,
                availH
            };
        }
    }

    void paint(juce::Graphics &g) override
    {
        const auto b = getLocalBounds().toFloat();
        if (theme_.drawWell) {
            g.setColour(juce::Colour(0x78000000));
            g.fillRoundedRectangle(b.expanded(0.6f), theme_.cornerRadius + 0.5f);
            juce::ColourGradient wg(theme_.wellTop, b.getX(), b.getY(),
                                    theme_.wellBot, b.getX(), b.getBottom(), false);
            g.setGradientFill(wg);
            g.fillRoundedRectangle(b, theme_.cornerRadius);
            g.setColour(juce::Colour(0x78000000));
            g.fillRect(b.getX() + 1.0f, b.getY() + 0.8f, b.getWidth() - 2.0f, 1.8f);
            g.setColour(theme_.wellBorder);
            g.drawRoundedRectangle(b.reduced(0.5f), theme_.cornerRadius, 0.9f);
        }

        // Ruled section header: ---- UNISON ----
        {
            const auto hdrFont = makeFont(7.8f, false);
            g.setFont(hdrFont);
            const juce::String title = "UNISON";
            const float tw = juce::GlyphArrangement::getStringWidth(hdrFont, title) + 8.0f;
            const float cx = b.getCentreX();
            const float ry = 6.8f;
            g.setColour(theme_.ruleCol.withAlpha(0.88f));
            if (cx - tw * 0.5f > b.getX() + 8.0f)
                g.drawLine(b.getX() + 8.0f, ry, cx - tw * 0.5f, ry, 1.0f);
            if (cx + tw * 0.5f < b.getRight() - 8.0f)
                g.drawLine(cx + tw * 0.5f, ry, b.getRight() - 8.0f, ry, 1.0f);
            g.setColour(theme_.headerInk);
            g.drawText(title, juce::Rectangle<float>(cx - tw * 0.5f, ry - 5.2f, tw, 10.4f),
                       juce::Justification::centred, false);
        }

        // [UNISON] button + LED
        const bool compact = (theme_.layout == LayoutKind::CompactBox || b.getWidth() < 360.0f);
        if (!compact)
            drawLed(g, ledRect_, cached_.enabled);
        drawPadButton(g, unisonBtnRect_, cached_.enabled, false,
                      compact ? (cached_.enabled ? "UNISON ON" : "UNISON") : "UNISON",
                      hoveredItem_ == 0, pressedItem_ == 0);
        if (compact)
            drawLed(g, ledRect_, cached_.enabled);

        // [ANALOG] mode button (+ "MODE" micro-label above in WideStrip)
        if (!compact) {
            g.setColour(theme_.labelInk.withAlpha(0.75f));
            g.setFont(makeFont(6.1f, false));
            g.drawText("MODE", juce::Rectangle<float>(analogBtnRect_.getX(), ledRect_.getY() - 1.5f,
                       analogBtnRect_.getWidth(), 7.5f), juce::Justification::centred, false);
        }
        const char *modeTxt = (cached_.model == 0) ? "CLASSIC"
                            : ((cached_.model == 1) ? "ANALOG 60" : "ANA FULL");
        drawPadButton(g, analogBtnRect_, cached_.model > 0, true, modeTxt,
                      hoveredItem_ == 1, pressedItem_ == 1);

        // VOICES, DETUNE, SPREAD controls
        static constexpr const char *kLabels[3] = {"VOICES", "DETUNE", "SPREAD"};
        const juce::String vals[3] = {
            juce::String(cached_.voices),
            juce::String(cached_.detuneCents, cached_.detuneCents < 10.0f ? 1 : 0) + "c",
            juce::String(juce::roundToInt(cached_.spread * 100.0f)) + "%"
        };
        const float norms[3] = {
            static_cast<float>(cached_.voices - 2) / 10.0f,
            std::clamp(cached_.detuneCents / 50.0f, 0.0f, 1.0f),
            std::clamp(cached_.spread, 0.0f, 1.0f)
        };

        for (int i = 0; i < 3; ++i) {
            const auto &pr = paramRects_[static_cast<size_t>(i)];
            const bool hi = (hoveredItem_ == 2 + i) || (draggingKnob_ == i);
            if (theme_.controlKind == ControlKind::RotaryKnob)
                drawRotaryCell(g, pr, kLabels[i], vals[i], norms[i], hi);
            else
                drawFaderCell(g, pr, kLabels[i], vals[i], norms[i], i == 0 ? 11 : 7, hi);
        }
    }

    void mouseMove(const juce::MouseEvent &e) override
    {
        const int hit = hitTestItem(e.position);
        if (hit != hoveredItem_) {
            hoveredItem_ = hit;
            repaint();
        }
    }

    void mouseExit(const juce::MouseEvent &) override
    {
        if (hoveredItem_ != -1) {
            hoveredItem_ = -1;
            repaint();
        }
    }

    void mouseDown(const juce::MouseEvent &e) override
    {
        const int hit = hitTestItem(e.position);
        if (hit < 0)
            return;

        if (e.mods.isPopupMenu() || e.mods.isAltDown()) {
            if (hit == 1) {
                showAnalogModePopup();
                return;
            }
            if (onParamContextMenu)
                onParamContextMenu(paramIdForItem(hit), *this, e);
            return;
        }
        if (!e.mods.isLeftButtonDown())
            return;

        if (hit == 0) {
            pressedItem_ = 0;
            setParamWithGesture(kParamUnisonOn, cached_.enabled ? 0.0f : 1.0f);
            syncFromProcessor();
            repaint();
            return;
        }
        if (hit == 1) {
            pressedItem_ = 1;
            setParamWithGesture(kParamUnisonModel, static_cast<float>((cached_.model + 1) % 3));
            syncFromProcessor();
            repaint();
            return;
        }

        const int idx = hit - 2;
        draggingKnob_ = idx;
        dragLastPos_ = e.position;
        const auto pid = paramIdForItem(hit);
        if (auto *p = apvts_.getParameter(pid)) {
            dragAccumNorm_ = p->getValue();
            gestureParamId_ = pid;
            gestureOpen_ = true;
            p->beginChangeGesture();
        }
        repaint();
    }

    void mouseDrag(const juce::MouseEvent &e) override
    {
        if (draggingKnob_ < 0 || !gestureOpen_)
            return;
        auto *p = apvts_.getParameter(gestureParamId_);
        if (p == nullptr)
            return;

        const auto &pr = paramRects_[static_cast<size_t>(draggingKnob_)];
        const float fine = e.mods.isShiftDown() ? 0.22f : 1.0f;
        float delta = 0.0f;
        if (theme_.controlKind == ControlKind::RotaryKnob) {
            delta = ((dragLastPos_.y - e.position.y) + (e.position.x - dragLastPos_.x) * 0.35f) / 110.0f;
        } else {
            const float trackW = std::max(36.0f, pr.getWidth() - 14.0f);
            delta = (e.position.x - dragLastPos_.x) / trackW;
        }
        dragLastPos_ = e.position;
        dragAccumNorm_ = std::clamp(dragAccumNorm_ + delta * fine, 0.0f, 1.0f);
        float targetNorm = dragAccumNorm_;
        if (draggingKnob_ == 0) {
            const int v = std::clamp(2 + static_cast<int>(std::lround(targetNorm * 10.0f)), 2, 12);
            targetNorm = p->convertTo0to1(static_cast<float>(v));
        }
        if (std::abs(p->getValue() - targetNorm) > 1e-5f)
            p->setValueNotifyingHost(targetNorm);
        syncFromProcessor();
    }

    void mouseUp(const juce::MouseEvent &) override
    {
        pressedItem_ = -1;
        const bool wasGesture = gestureOpen_;
        cancelActiveGesture();
        if (wasGesture && onUndoCheckpoint)
            onUndoCheckpoint("unison");
        repaint();
    }

    void mouseDoubleClick(const juce::MouseEvent &e) override
    {
        if (e.mods.isPopupMenu() || e.mods.isAltDown())
            return;
        const int hit = hitTestItem(e.position);
        if (hit < 2)
            return;
        static constexpr float kDefaults[3] = {4.0f, 14.0f, 75.0f};
        setParamWithGesture(paramIdForItem(hit), kDefaults[hit - 2]);
        syncFromProcessor();
    }

    void mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) override
    {
        if (!scrollEnabled_ || w.deltaY == 0.0f)
            return;
        const int hit = hitTestItem(e.position);
        if (hit < 2)
            return;
        const auto pid = paramIdForItem(hit);
        auto *p = apvts_.getParameter(pid);
        if (p == nullptr)
            return;
        const float dir = (w.deltaY > 0.0f) ? 1.0f : -1.0f;
        float nextNorm = p->getValue();
        if (hit == 2) {
            const int nxt = std::clamp(cached_.voices + (dir > 0.0f ? 1 : -1), 2, 12);
            nextNorm = p->convertTo0to1(static_cast<float>(nxt));
        } else {
            const float step = e.mods.isShiftDown() ? 0.01f : 0.04f;
            nextNorm = std::clamp(nextNorm + dir * step, 0.0f, 1.0f);
        }
        if (std::abs(nextNorm - p->getValue()) < 1e-5f)
            return;
        p->beginChangeGesture();
        p->setValueNotifyingHost(nextNorm);
        p->endChangeGesture();
        if (onUndoCheckpoint)
            onUndoCheckpoint("unison");
        syncFromProcessor();
    }

private:
    static const char *paramIdForItem(int item) noexcept
    {
        static constexpr const char *kIds[5] = {
            kParamUnisonOn, kParamUnisonModel, kParamUnisonVoices, kParamUnisonDetune, kParamUnisonSpread
        };
        return (item >= 0 && item < 5) ? kIds[item] : kParamUnisonOn;
    }

    int hitTestItem(juce::Point<float> pt) const noexcept
    {
        if (unisonBtnRect_.expanded(1.5f).contains(pt))
            return 0;
        if (analogBtnRect_.expanded(1.5f).contains(pt))
            return 1;
        for (int i = 0; i < 3; ++i) {
            if (paramRects_[static_cast<size_t>(i)].expanded(1.5f).contains(pt))
                return 2 + i;
        }
        return -1;
    }

    void setParamWithGesture(const char *id, float plainVal)
    {
        auto *p = apvts_.getParameter(id);
        if (p == nullptr)
            return;
        const float norm = std::clamp(p->convertTo0to1(plainVal), 0.0f, 1.0f);
        p->beginChangeGesture();
        p->setValueNotifyingHost(norm);
        p->endChangeGesture();
        if (onUndoCheckpoint)
            onUndoCheckpoint("unison");
    }

    void showAnalogModePopup()
    {
        juce::PopupMenu menu;
        buildAnalogModeMenu(menu);
        menuOpen_ = true;
        juce::Component::SafePointer<AnalogUnisonStrip> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
            [safe](int res) {
                if (safe == nullptr)
                    return;
                safe->menuOpen_ = false;
                if (res > 0) {
                    safe->applyAnalogModeMenuResult(res);
                    safe->syncFromProcessor();
                }
            });
    }

    juce::Font makeFont(float h, bool mono) const
    {
        if (fontProvider)
            return fontProvider(h, mono);
        return juce::Font(juce::FontOptions(h, juce::Font::bold));
    }

    void drawLed(juce::Graphics &g, juce::Rectangle<float> r, bool lit) const
    {
        g.setColour(juce::Colour(0xff0a0a0c));
        if (theme_.roundLed) {
            g.fillEllipse(r.expanded(0.9f));
            if (!lit) {
                g.setColour(theme_.ledOff);
                g.fillEllipse(r);
                return;
            }
            g.setColour(theme_.ledOn.withAlpha(0.32f));
            g.fillEllipse(r.expanded(2.5f));
            g.setColour(theme_.ledOn);
            g.fillEllipse(r);
            g.setColour(theme_.ledCore);
            g.fillEllipse(r.reduced(r.getWidth() * 0.28f));
            return;
        }
        g.fillRoundedRectangle(r.expanded(0.8f), 1.0f);
        if (!lit) {
            g.setColour(theme_.ledOff);
            g.fillRect(r);
            return;
        }
        g.setColour(theme_.ledOn.withAlpha(0.28f));
        g.fillRoundedRectangle(r.expanded(2.2f, 1.8f), 2.0f);
        g.setColour(theme_.ledOn);
        g.fillRect(r);
        g.setColour(theme_.ledCore.withAlpha(0.88f));
        g.fillRect(r.reduced(r.getWidth() * 0.18f, r.getHeight() * 0.24f));
    }

    void drawPadButton(juce::Graphics &g, juce::Rectangle<float> r, bool active, bool isAnalog,
                       const char *text, bool hovered, bool pressed) const
    {
        const auto body = pressed ? r.translated(0.0f, 0.6f) : r;
        g.setColour(juce::Colour(0x88000000));
        g.fillRoundedRectangle(r.expanded(0.6f), 2.0f);

        juce::Colour topC = active ? (isAnalog ? theme_.analogOnTop : theme_.btnOnTop) : theme_.btnOffTop;
        juce::Colour botC = active ? (isAnalog ? theme_.analogOnBot : theme_.btnOnBot) : theme_.btnOffBot;
        if (hovered) {
            topC = topC.brighter(0.08f);
            botC = botC.brighter(0.06f);
        }
        juce::ColourGradient bg(topC, body.getX(), body.getY(), botC, body.getX(), body.getBottom(), false);
        g.setGradientFill(bg);
        g.fillRoundedRectangle(body, 1.8f);

        g.setColour(juce::Colour(0x40ffffff));
        g.drawRoundedRectangle(body.reduced(0.4f), 1.6f, 0.75f);

        const bool useDarkInk = isAnalog && active && theme_.analogOnTop.getPerceivedBrightness() > 0.56f;
        g.setColour(useDarkInk ? theme_.btnInkDark : theme_.btnInkLight);
        g.setFont(makeFont(7.5f, false));
        const float leftPad = (theme_.layout == LayoutKind::CompactBox && !isAnalog) ? 14.0f : 2.0f;
        g.drawText(text, body.withTrimmedLeft(leftPad).reduced(1.0f, 0.0f),
                   juce::Justification::centred, false);
    }

    void drawFaderCell(juce::Graphics &g, juce::Rectangle<float> r, const char *label,
                       const juce::String &valTxt, float norm01, int ticks, bool hi) const
    {
        const auto topRow = juce::Rectangle<float>(r.getX(), r.getY(), r.getWidth(), 11.0f);
        g.setColour(theme_.labelInk);
        g.setFont(makeFont(7.2f, false));
        g.drawText(label, topRow, juce::Justification::centredLeft, false);
        g.setColour(theme_.valueInk);
        g.setFont(makeFont(7.4f, true));
        g.drawText(valTxt, topRow, juce::Justification::centredRight, false);

        const float padX = 6.5f;
        const float slotY = r.getY() + 19.5f;
        const juce::Rectangle<float> slot(r.getX() + padX, slotY, std::max(20.0f, r.getWidth() - padX * 2.0f), 4.0f);

        if (ticks >= 2) {
            for (int i = 0; i < ticks; ++i) {
                const float f = static_cast<float>(i) / static_cast<float>(ticks - 1);
                const float tx = slot.getX() + f * slot.getWidth();
                const bool major = (i == 0 || i == ticks - 1 || i == ticks / 2);
                g.setColour(theme_.labelInk.withAlpha(major ? 0.65f : 0.35f));
                g.fillRect(tx - 0.35f, slot.getY() - (major ? 3.8f : 2.4f), 0.75f, major ? 2.6f : 1.5f);
            }
        }

        g.setColour(theme_.slotBg);
        g.fillRoundedRectangle(slot, 1.2f);
        g.setColour(juce::Colour(0x2affffff));
        g.fillRect(slot.getX(), slot.getBottom(), slot.getWidth(), 0.6f);

        if (cached_.enabled) {
            g.setColour(theme_.trackFill.withAlpha(0.75f));
            g.fillRoundedRectangle(slot.getX() + 0.5f, slot.getY() + 0.8f,
                                   std::max(1.5f, (slot.getWidth() - 1.0f) * norm01), slot.getHeight() - 1.6f, 0.8f);
        }

        // Hardware molded slide-potentiometer cap with accent indicator dot/line
        const float capW = 11.0f;
        const float capH = 15.0f;
        const float cx = slot.getX() + norm01 * slot.getWidth();
        const juce::Rectangle<float> cap(cx - capW * 0.5f, slot.getCentreY() - capH * 0.5f, capW, capH);
        g.setColour(juce::Colour(0x88000000));
        g.fillRoundedRectangle(cap.translated(1.2f, 1.8f), 1.5f);
        g.setColour(juce::Colour(0xff131417));
        g.fillRoundedRectangle(cap, 1.4f);
        const auto face = cap.reduced(1.0f);
        juce::ColourGradient cg(theme_.capTop.brighter(hi ? 0.12f : 0.0f), face.getX(), face.getY(),
                                theme_.capBot, face.getX(), face.getBottom(), false);
        g.setGradientFill(cg);
        g.fillRoundedRectangle(face, 1.0f);
        g.setColour(juce::Colour(hi ? 0x58ffffff : 0x34ffffff));
        g.fillRect(face.getX() + 0.5f, face.getY() + 0.5f, face.getWidth() - 1.0f, 0.9f);

        g.setColour(theme_.capAccent);
        g.fillEllipse(face.getCentreX() - 1.3f, face.getCentreY() - 1.3f, 2.6f, 2.6f);
    }

    void drawRotaryCell(juce::Graphics &g, juce::Rectangle<float> r, const char *label,
                        const juce::String &valTxt, float norm01, bool hi) const
    {
        g.setColour(theme_.labelInk);
        g.setFont(makeFont(7.0f, false));
        g.drawText(label, juce::Rectangle<float>(r.getX(), r.getY(), r.getWidth(), 9.5f),
                   juce::Justification::centred, false);

        const float avail = std::max(14.0f, r.getHeight() - 19.0f);
        const float rad = std::min(r.getWidth() * 0.42f, avail * 0.46f);
        const float cx = r.getCentreX();
        const float cy = r.getY() + 9.5f + avail * 0.5f;

        constexpr float kStartAng = -2.35619449f;
        constexpr float kEndAng = 2.35619449f;
        const float ang = kStartAng + norm01 * (kEndAng - kStartAng);

        juce::Path bgArc, valArc;
        bgArc.addCentredArc(cx, cy, rad + 2.2f, rad + 2.2f, 0.0f, kStartAng, kEndAng, true);
        g.setColour(theme_.slotBg.brighter(0.18f));
        g.strokePath(bgArc, juce::PathStrokeType(1.6f));
        if (norm01 > 0.005f) {
            valArc.addCentredArc(cx, cy, rad + 2.2f, rad + 2.2f, 0.0f, kStartAng, ang, true);
            g.setColour(cached_.enabled ? theme_.trackFill : theme_.trackFill.withAlpha(0.45f));
            g.strokePath(valArc, juce::PathStrokeType(1.7f));
        }

        const juce::Rectangle<float> knob(cx - rad, cy - rad, rad * 2.0f, rad * 2.0f);
        g.setColour(juce::Colour(0x88000000));
        g.fillEllipse(knob.translated(1.0f, 1.6f));
        juce::ColourGradient kg(theme_.capTop.brighter(hi ? 0.12f : 0.0f), knob.getX(), knob.getY(),
                                theme_.capBot, knob.getRight(), knob.getBottom(), false);
        g.setGradientFill(kg);
        g.fillEllipse(knob);
        g.setColour(juce::Colour(0x40ffffff));
        g.drawEllipse(knob.reduced(0.5f), 0.8f);

        const float px1 = cx + std::sin(ang) * (rad * 0.28f);
        const float py1 = cy - std::cos(ang) * (rad * 0.28f);
        const float px2 = cx + std::sin(ang) * (rad * 0.84f);
        const float py2 = cy - std::cos(ang) * (rad * 0.84f);
        g.setColour(theme_.capAccent);
        g.drawLine(px1, py1, px2, py2, 1.6f);

        g.setColour(theme_.valueInk);
        g.setFont(makeFont(7.0f, true));
        g.drawText(valTxt, juce::Rectangle<float>(r.getX(), r.getBottom() - 9.5f, r.getWidth(), 9.5f),
                   juce::Justification::centred, false);
    }

    juce::AudioProcessorValueTreeState &apvts_;
    AnalogUnisonParamRefs refs_;
    Theme theme_;
    AnalogUnisonEnsemble::Params cached_{};

    juce::Rectangle<float> unisonBtnRect_;
    juce::Rectangle<float> analogBtnRect_;
    juce::Rectangle<float> ledRect_;
    std::array<juce::Rectangle<float>, 3> paramRects_{};

    bool scrollEnabled_ = true;
    int hoveredItem_ = -1;
    int pressedItem_ = -1;
    int draggingKnob_ = -1;
    bool gestureOpen_ = false;
    bool menuOpen_ = false;
    juce::String gestureParamId_;
    juce::Point<float> dragLastPos_{};
    float dragAccumNorm_ = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AnalogUnisonStrip)
};

} // namespace suite
