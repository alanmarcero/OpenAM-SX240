#include "Sx240Panel.h"
#include <algorithm>
#include <cmath>

namespace sx240ui {

namespace {

constexpr uint32_t kColWhite = 0xFFE6E2D8;
constexpr uint32_t kColCyan  = 0xFF2EB6CC;
constexpr uint32_t kColGold  = 0xFFE6C04A;

constexpr uint32_t kLedRed    = 0xFFFF3626;
constexpr uint32_t kLedGreen  = 0xFF3AE56A;
constexpr uint32_t kLedYellow = 0xFFFFD23A;

constexpr float kCheekW = 36.0f;

struct ParamCellInfo {
    const char* line1;
    const char* line2;
    uint8_t ledByte;
    uint8_t ledBit;
    bool cyanFrame;
    uint8_t iconKind;
    const char* paramId;
};

// Exact 42-parameter SX-240 matrix (Master ROM 0x22FC & 0x2060..0x22DF)
constexpr ParamCellInfo kParamCells[42] = {
    { "CHORD",  "MEMORY", 6, 7, false, 0, nullptr },
    { "KYBD",   "ASSIGN", 5, 7, false, 0, nullptr },
    { "PORTA",  "SPEED",  1, 7, false, 0, "porta_speed" },
    { "SAW",    "",       6, 6, true,  1, nullptr },
    { "PULSE",  "",       5, 6, true,  2, nullptr },
    { "PW/PWM", "",       1, 6, true,  0, "dco1_pw" },
    { "SUB",    "OSC",    6, 5, true,  0, nullptr },
    { "COARSE", "",       1, 4, true,  0, "dco2_coarse" },
    { "FINE",   "",       1, 5, true,  0, "dco2_fine" },
    { "LEVEL",  "NOISE",  1, 3, true,  0, "noise" },
    { "BRASS",  "",       6, 4, true,  0, nullptr },
    { "CUTOFF", "",       1, 2, false, 0, "vcf_cutoff" },
    { "RESO",   "",       1, 1, false, 0, "vcf_res" },
    { "EG",     "",       1, 0, false, 0, "vcf_eg_amt" },
    { "KCV",    "",       2, 7, false, 0, "vcf_kcv" },
    { "LFO",    "",       2, 6, false, 0, "vcf_lfo" },
    { "BENDER", "",       2, 5, false, 0, nullptr },
    { "LFO",    "",       2, 4, true,  0, "vca_lfo" },
    { "EG",     "",       2, 3, true,  0, "vca_amt" },
    { "HPF",    "",       2, 2, false, 0, "hpf" },
    { "ENSEM",  "",       6, 3, false, 0, "ensemble" },

    { "SPLIT",  "ASSIGN", 5, 5, false, 0, nullptr },
    { "BEAT",   "",       5, 4, false, 0, nullptr },
    { "TEMPO",  "",       3, 7, false, 0, nullptr },
    { "RANGE",  "",       5, 3, true,  0, nullptr },
    { "LFO",    "",       3, 6, true,  0, "dco_lfo" },
    { "AUTO",   "BEND",   3, 5, true,  0, "auto_bend" },
    { "BENDER", "",       3, 4, true,  0, nullptr },
    { "DCO 2",  "ON/OFF", 6, 2, true,  0, nullptr },
    { "SPEED",  "",       3, 3, false, 0, "lfo_speed" },
    { "DELAY",  "",       3, 2, false, 0, "lfo_delay" },
    { "WAVE",   "FORM",   5, 2, false, 0, nullptr },
    { "REVERSE","",       6, 1, false, 0, nullptr },
    { "ATTACK", "",       3, 1, false, 0, "vcf_atk" },
    { "DECAY",  "",       3, 0, false, 0, "vcf_dec" },
    { "SUSTAIN","",       4, 7, false, 0, "vcf_sus" },
    { "RELEASE","",       4, 6, false, 0, "vcf_rel" },
    { "LFO",    "TRIG",   6, 0, false, 0, nullptr },
    { "ATTACK", "",       4, 5, true,  0, "vca_atk" },
    { "DECAY",  "",       4, 4, true,  0, "vca_dec" },
    { "SUSTAIN","",       4, 3, true,  0, "vca_sus" },
    { "RELEASE","",       4, 2, true,  0, "vca_rel" }
};

juce::Colour paramLedColour(uint8_t ledByte) {
    if (ledByte == 6) return juce::Colour(kLedGreen);
    if (ledByte == 5) return juce::Colour(kLedYellow);
    return juce::Colour(kLedRed);
}

// Add the section legend: some cells share silk text.
juce::String paramCellName(int idx) {
    const auto& info = kParamCells[idx];
    const char* section = "";
    if ((idx >= 11 && idx <= 16) || (idx >= 33 && idx <= 36)) section = "VCF ";
    else if (idx == 17 || idx == 18 || idx >= 38) section = "VCA ";
    else if (idx >= 24 && idx <= 27) section = "DCO ";
    else if (idx >= 29 && idx <= 32) section = "LFO ";
    return section + ((info.line2[0] != '\0') ? (juce::String(info.line1) + " " + info.line2) : juce::String(info.line1));
}

// Cursor caps have no text. Some switches share silk text.
juce::String switchName(const juce::String& label, const juce::String& subLabel, int idx) {
    if (idx < 3) return juce::StringArray{ "CURSOR LEFT", "CURSOR UP/DOWN", "CURSOR RIGHT" }[idx];
    const juce::String name = subLabel.isEmpty() ? label
                            : label.endsWithChar('-') ? label.dropLastCharacters(1) + subLabel
                            : label + (label.endsWithChar('/') ? "" : " ") + subLabel;
    if (idx == 7 || idx == 8) return "LOWER " + name;
    if (idx >= 9 && idx <= 11) return "UPPER " + name;
    if (idx == 32 || idx == 33) return "LFO " + name;
    return name;
}

bool isBlackKeyInOctave(int noteInOct) {
    return noteInOct == 1 || noteInOct == 3 || noteInOct == 6 || noteInOct == 8 || noteInOct == 10;
}

// In naming mode, key k enters character k.
float keyCentreX(juce::Rectangle<float> kb, int key) {
    int whites = 0;
    for (int k = 0; k < key; ++k)
        if (!isBlackKeyInOctave(k % 12)) ++whites;
    return kb.getX() + kb.getWidth() / 36.0f * (float(whites) + (isBlackKeyInOctave(key % 12) ? 0.0f : 0.5f));
}

uint32_t hash2d(int x, int y) {
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

uint8_t clamp8(float v) {
    return uint8_t(std::clamp(int(std::lround(v)), 0, 255));
}

void blurAxis(juce::Image& src, juce::Image& dst, int radius, bool horizontal) {
    const int w = src.getWidth();
    const int h = src.getHeight();
    const int win = radius * 2 + 1;
    juce::Image::BitmapData srcData(src, juce::Image::BitmapData::readOnly);
    juce::Image::BitmapData dstData(dst, juce::Image::BitmapData::writeOnly);

    if (horizontal) {
        for (int y = 0; y < h; ++y) {
            const auto* row = reinterpret_cast<const juce::PixelARGB*>(srcData.getLinePointer(y));
            auto* out = reinterpret_cast<juce::PixelARGB*>(dstData.getLinePointer(y));
            int accR = 0;
            int accG = 0;
            int accB = 0;
            for (int i = -radius; i <= radius; ++i) {
                const auto& px = row[std::clamp(i, 0, w - 1)];
                accR += px.getRed();
                accG += px.getGreen();
                accB += px.getBlue();
            }
            for (int x = 0; x < w; ++x) {
                out[x].setARGB(255,
                               uint8_t((accR + win / 2) / win),
                               uint8_t((accG + win / 2) / win),
                               uint8_t((accB + win / 2) / win));
                const auto& removePx = row[std::clamp(x - radius, 0, w - 1)];
                const auto& addPx = row[std::clamp(x + radius + 1, 0, w - 1)];
                accR += addPx.getRed() - removePx.getRed();
                accG += addPx.getGreen() - removePx.getGreen();
                accB += addPx.getBlue() - removePx.getBlue();
            }
        }
        return;
    }

    for (int x = 0; x < w; ++x) {
        int accR = 0;
        int accG = 0;
        int accB = 0;
        for (int i = -radius; i <= radius; ++i) {
            const auto* row = reinterpret_cast<const juce::PixelARGB*>(srcData.getLinePointer(std::clamp(i, 0, h - 1)));
            accR += row[x].getRed();
            accG += row[x].getGreen();
            accB += row[x].getBlue();
        }
        for (int y = 0; y < h; ++y) {
            auto* out = reinterpret_cast<juce::PixelARGB*>(dstData.getLinePointer(y));
            out[x].setARGB(255,
                           uint8_t((accR + win / 2) / win),
                           uint8_t((accG + win / 2) / win),
                           uint8_t((accB + win / 2) / win));
            const auto* removeRow = reinterpret_cast<const juce::PixelARGB*>(
                srcData.getLinePointer(std::clamp(y - radius, 0, h - 1)));
            const auto* addRow = reinterpret_cast<const juce::PixelARGB*>(
                srcData.getLinePointer(std::clamp(y + radius + 1, 0, h - 1)));
            accR += addRow[x].getRed() - removeRow[x].getRed();
            accG += addRow[x].getGreen() - removeRow[x].getGreen();
            accB += addRow[x].getBlue() - removeRow[x].getBlue();
        }
    }
}

void compositeBloom(juce::Image& frame, const juce::Image& bloom, float gain) {
    const int fw = frame.getWidth();
    const int fh = frame.getHeight();
    const int bw = bloom.getWidth();
    const int bh = bloom.getHeight();
    juce::Image::BitmapData frameData(frame, juce::Image::BitmapData::readWrite);
    juce::Image::BitmapData bloomData(bloom, juce::Image::BitmapData::readOnly);
    // A frame row that samples only dark bloom rows gets no glow.
    constexpr int kMinGlow = 36;
    std::vector<bool> lit(size_t(bh), false);
    for (int y = 0; y < bh; ++y) {
        const auto* row = reinterpret_cast<const juce::PixelARGB*>(bloomData.getLinePointer(y));
        for (int x = 0; x < bw && !lit[size_t(y)]; ++x)
            lit[size_t(y)] = row[x].getRed() + row[x].getGreen() + row[x].getBlue() >= kMinGlow;
    }

    for (int y = 0; y < fh; ++y) {
        auto* frameRow = reinterpret_cast<juce::PixelARGB*>(frameData.getLinePointer(y));
        const float sy = (float(y) + 0.5f) * float(bh) / float(fh) - 0.5f;
        const int y0 = std::clamp(int(std::floor(sy)), 0, bh - 1);
        const int y1 = std::min(y0 + 1, bh - 1);
        const float fy = std::clamp(sy - std::floor(sy), 0.0f, 1.0f);
        if (!lit[size_t(y0)] && !lit[size_t(y1)]) continue;
        const auto* row0 = reinterpret_cast<const juce::PixelARGB*>(bloomData.getLinePointer(y0));
        const auto* row1 = reinterpret_cast<const juce::PixelARGB*>(bloomData.getLinePointer(y1));
        for (int x = 0; x < fw; ++x) {
            const float sx = (float(x) + 0.5f) * float(bw) / float(fw) - 0.5f;
            const int x0 = std::clamp(int(std::floor(sx)), 0, bw - 1);
            const int x1 = std::min(x0 + 1, bw - 1);
            const float fx = std::clamp(sx - std::floor(sx), 0.0f, 1.0f);
            const float w00 = (1.0f - fx) * (1.0f - fy);
            const float w10 = fx * (1.0f - fy);
            const float w01 = (1.0f - fx) * fy;
            const float w11 = fx * fy;
            const float br = (row0[x0].getRed() * w00) + (row0[x1].getRed() * w10)
                           + (row1[x0].getRed() * w01) + (row1[x1].getRed() * w11);
            const float bg = (row0[x0].getGreen() * w00) + (row0[x1].getGreen() * w10)
                           + (row1[x0].getGreen() * w01) + (row1[x1].getGreen() * w11);
            const float bb = (row0[x0].getBlue() * w00) + (row0[x1].getBlue() * w10)
                           + (row1[x0].getBlue() * w01) + (row1[x1].getBlue() * w11);
            if (br + bg + bb < float(kMinGlow)) continue;
            frameRow[x].setARGB(255,
                                uint8_t(std::min(255, int(frameRow[x].getRed()) + int(br * gain))),
                                uint8_t(std::min(255, int(frameRow[x].getGreen()) + int(bg * gain))),
                                uint8_t(std::min(255, int(frameRow[x].getBlue()) + int(bb * gain))));
        }
    }
}

void drawSignalArrow(juce::Graphics& g, float cx, float cy, float size, juce::Colour col) {
    juce::Path tri;
    tri.addTriangle(cx - size * 0.42f, cy - size * 0.55f,
                    cx - size * 0.42f, cy + size * 0.55f,
                    cx + size * 0.62f, cy);
    g.setColour(col);
    g.fillPath(tri);
}

void fillInkBar(juce::Graphics& g, juce::Rectangle<float> r, const char* text, juce::Colour bar, juce::Colour ink) {
    g.setColour(juce::Colour(0x66000000));
    g.fillRect(r.translated(0.0f, 1.0f));
    g.setColour(bar);
    g.fillRect(r);
    g.setColour(ink);
    g.setFont(juce::FontOptions(7.4f, juce::Font::bold));
    g.drawText(text, r.toNearestInt(), juce::Justification::centred, false);
}

float verticalSliderNorm(juce::Rectangle<float> track, float y) {
    return std::clamp((track.getBottom() - 10.0f - y) / std::max(1.0f, track.getHeight() - 20.0f), 0.0f, 1.0f);
}

float benderLeverNorm(juce::Rectangle<float> rect, float x) {
    return std::clamp((x - rect.getCentreX()) / (rect.getWidth() * 0.36f), -1.0f, 1.0f);
}

float modWheelNorm(juce::Rectangle<float> rect, float y) {
    const float inset = std::min(8.0f, rect.getHeight() * 0.2f);
    const float slotTop = rect.getY() + inset;
    const float slotBot = rect.getBottom() - inset;
    return std::clamp((slotBot - y) / std::max(1.0f, slotBot - slotTop), 0.0f, 1.0f);
}

juce::Point<float> voiceLedPoint(juce::Rectangle<float> area, int index) {
    const float x = area.getX() + 16.0f + float(index) * ((area.getWidth() - 22.0f) / 7.0f);
    return { x, area.getCentreY() + 1.0f };
}

suite::AnalogUnisonStrip::Theme makeSx240UnisonTheme() {
    suite::AnalogUnisonStrip::Theme t;
    t.layout = suite::AnalogUnisonStrip::LayoutKind::WideStrip;
    t.controlKind = suite::AnalogUnisonStrip::ControlKind::HorizontalFader;
    t.drawWell = true;
    t.roundLed = false;
    t.cornerRadius = 2.0f;

    t.wellTop = juce::Colour(0xFF1A1D22);
    t.wellBot = juce::Colour(0xFF131519);
    t.wellBorder = juce::Colour(0xD82EB6CC);
    t.ruleCol = juce::Colour(kColCyan);
    t.headerInk = juce::Colour(kColWhite);
    t.labelInk = juce::Colour(0xFFDAD5C8);
    t.valueInk = juce::Colour(0xFF53DCF2);

    t.btnOffTop = juce::Colour(0xFF3E444D);
    t.btnOffBot = juce::Colour(0xFF262A31);
    t.btnOnTop = juce::Colour(0xFFE08C14);
    t.btnOnBot = juce::Colour(0xFFA85C06);
    t.analogOnTop = juce::Colour(0xFF2BA8BE);
    t.analogOnBot = juce::Colour(0xFF116D80);
    t.btnInkDark = juce::Colour(0xFF111316);
    t.btnInkLight = juce::Colour(0xFFF5F2EA);

    t.ledOff = juce::Colour(0xFF3A1A18);
    t.ledOn = juce::Colour(kLedRed);
    t.ledCore = juce::Colour(0xFFFFEAE2);

    t.slotBg = juce::Colour(0xFF070809);
    t.trackFill = juce::Colour(kColCyan);
    t.capTop = juce::Colour(0xFFFFD84A);
    t.capBot = juce::Colour(0xFFE0A010);
    t.capAccent = juce::Colour(0xFF1E1706);
    return t;
}

} // namespace

Sx240Panel::Sx240Panel(OpenAmSx240Processor& proc)
    : proc_(proc), unisonStrip_(proc.apvts(), makeSx240UnisonTheme()) {
    setWantsKeyboardFocus(false);
    unisonStrip_.onParamContextMenu = [this](const juce::String& pid, juce::Component& anchor, const juce::MouseEvent&) {
        proc_.midiCc().showMenu(pid, anchor);
    };
    unisonStrip_.onAnalogMidiMenu = [this](juce::Component& anchor) {
        proc_.midiCc().showMenu({ suite::kParamUnisonModel, suite::kParamUnisonBody, suite::kParamUnisonVintage }, anchor);
    };
    unisonStrip_.onUndoCheckpoint = [this](const char* lbl) {
        proc_.pushUndoSnapshot(lbl);
        proc_.markSessionStateDirty();
    };
    unisonStrip_.valueReader = [this](const std::atomic<float>* raw) {
        return proc_.midiCc().valueFor(raw);
    };
    addAndMakeVisible(unisonStrip_);
    buildGeometry();
    buildSurfaceCache();
    layoutUnisonStrip();
    refreshSnapshot();
    startTimerHz(30);
}

Sx240Panel::~Sx240Panel() {
    stopTimer();
    releasePerformanceInputs();
}

void Sx240Panel::releasePerformanceInputs() {
    draggingVol_ = false;
    draggingLowerVol_ = false;
    draggingWheel_ = false;
    draggingMod_ = false;
    endGesture();
    if (draggingBender_ || std::abs(snap_.pitchBendLever) > 1e-4f) {
        draggingBender_ = false;
        proc_.uiSetPitchBendLever(0.0f);
    }
    if (activeHwBtn_ >= 0 && size_t(activeHwBtn_) < hwButtons_.size()) {
        proc_.uiSetPanelButton(hwButtons_[size_t(activeHwBtn_)].row, hwButtons_[size_t(activeHwBtn_)].bit, false);
        activeHwBtn_ = -1;
    }
    if (mouseKeyDown_ >= 0) {
        proc_.uiSetKey(mouseKeyDown_, false);
        mouseKeyDown_ = -1;
    }
}

void Sx240Panel::beginGestureFor(const char* paramId) {
    auto* p = proc_.apvts().getParameter(paramId);
    if (activeGestureParam_ == p && p != nullptr) return;
    endGesture();
    if (p != nullptr) {
        activeGestureParam_ = p;
        p->beginChangeGesture();
    }
}

void Sx240Panel::endGesture() {
    if (activeGestureParam_ != nullptr) {
        activeGestureParam_->endChangeGesture();
        activeGestureParam_ = nullptr;
    }
}

void Sx240Panel::refreshSnapshot() {
    const auto next = snapshotOverride_.has_value() ? *snapshotOverride_ : proc_.getUiSnapshot();
    const bool hasAudioNow = (next.activeVoices != 0)
                          || next.peakL > 0.002f
                          || next.peakR > 0.002f;
    const bool changed = !hasPaintedOnce_
                      || hasAudioNow
                      || prevHadAudio_
                      || next.panel.vfdHi != snap_.panel.vfdHi
                      || next.panel.vfdLo != snap_.panel.vfdLo
                      || next.panel.panelLeds != snap_.panel.panelLeds
                      || next.panel.paramLeds != snap_.panel.paramLeds
                      || next.activeParamIdx != snap_.activeParamIdx
                      || next.activeVoices != snap_.activeVoices
                      || next.lowerVoiceMask != snap_.lowerVoiceMask
                      || next.romsLoaded != snap_.romsLoaded
                      || next.hasStockRom != snap_.hasStockRom
                      || next.memProtectRelease != snap_.memProtectRelease
                      || next.hostClockSync != snap_.hostClockSync
                      || next.firmware != snap_.firmware
                      || std::abs(next.pitchBendLever - snap_.pitchBendLever) > 0.002f
                      || std::abs(next.modWheel - snap_.modWheel) > 0.002f
                      || std::abs(next.masterVolume - snap_.masterVolume) > 0.002f
                      || std::abs(next.lowerVolume - snap_.lowerVolume) > 0.002f
                      || next.keysDown != snap_.keysDown
                      || next.statusText != snap_.statusText;
    snap_ = next;
    prevHadAudio_ = hasAudioNow;
    unisonStrip_.syncFromProcessor();
    if (changed)
        markFrameDirty();
}

void Sx240Panel::setSnapshotOverride(std::optional<OpenAmSx240Processor::UiSnapshot> snap) {
    snapshotOverride_ = std::move(snap);
    hasPaintedOnce_ = false;
    refreshSnapshot();
}

void Sx240Panel::timerCallback() {
    refreshSnapshot();
}

void Sx240Panel::setKeyboardVisible(bool visible) {
    if (!visible) releasePerformanceInputs();
    if (keyboardVisible_ == visible) return;
    keyboardVisible_ = visible;
    placeUtilityStrip();
    layoutUnisonStrip();
    markFrameDirty();
}

float Sx240Panel::utilStripY() const {
    return float(currentLogicalH() - kUtilH);
}

void Sx240Panel::buildSurfaceCache() {
    surfaceCache_ = juce::Image(juce::Image::ARGB, kLogicalW, kLogicalH, true, juce::SoftwareImageType());
    {
        juce::Image::BitmapData bd(surfaceCache_, juce::Image::BitmapData::writeOnly);

        for (int y = 0; y < kLogicalH; ++y) {
            const float ny = float(y) / float(kLogicalH);
            for (int x = 0; x < kLogicalW; ++x) {
                const bool leftCheek = x < int(kCheekW);
                const bool rightCheek = x >= int(kLogicalW - kCheekW);
                if (leftCheek || rightCheek) {
                    const float localX = leftCheek ? (float(x) / kCheekW)
                                                   : (float(kLogicalW - 1 - x) / kCheekW);
                    const float bevel = 0.78f + 0.22f * std::sin(localX * 3.1415926f);
                    const float edge = (localX > 0.86f) ? (0.55f + 0.45f * (1.0f - (localX - 0.86f) / 0.14f)) : 1.0f;
                    const float along = float(y) * 0.09f;
                    const float wave = std::sin(along + std::sin(float(x) * 0.47f) * 1.6f);
                    const float band = std::sin(along * 0.33f + float(x) * 0.07f);
                    const uint32_t n = hash2d(x, y);
                    const float pore = ((n & 255) < 20) ? -24.0f : 0.0f;
                    const float fleck = float((n >> 8) & 255) / 255.0f - 0.5f;
                    const float shade = bevel * edge * (1.0f - 0.08f * ny);
                    const float rr = (108.0f + wave * 16.0f + band * 9.0f + fleck * 7.0f + pore) * shade;
                    const float gg = (62.0f + wave * 9.0f + band * 5.0f + fleck * 4.0f + pore * 0.55f) * shade;
                    const float bb = (38.0f + wave * 5.0f + band * 3.0f + fleck * 2.0f + pore * 0.35f) * shade;
                    bd.setPixelColour(x, y, juce::Colour::fromRGB(clamp8(rr), clamp8(gg), clamp8(bb)));
                    continue;
                }

                const float nx = (float(x) - kCheekW) / float(kLogicalW - 2.0f * kCheekW);
                const float key = std::exp(-((nx - 0.18f) * (nx - 0.18f) * 2.4f + (ny - 0.05f) * (ny - 0.05f) * 4.0f)) * 16.0f;
                const float grain = (float(hash2d(x, y) & 255) / 255.0f - 0.5f) * 3.4f;
                const float base = 24.0f - ny * 5.0f + key;
                bd.setPixelColour(x, y, juce::Colour::fromRGB(
                    clamp8(base + 1.4f + grain),
                    clamp8(base + 1.1f + grain),
                    clamp8(base + 0.7f + grain)));
            }
        }
    }

    juce::Graphics g(surfaceCache_);
    g.setColour(juce::Colour(0xCC050607));
    g.fillRect(kCheekW - 2.0f, 0.0f, 3.0f, float(kLogicalH));
    g.fillRect(float(kLogicalW) - kCheekW - 1.0f, 0.0f, 3.0f, float(kLogicalH));
    g.setColour(juce::Colour(0x33FFFFFF));
    g.drawVerticalLine(1, 0.0f, float(kLogicalH));
    g.drawVerticalLine(kLogicalW - 2, 0.0f, float(kLogicalH));
}

void Sx240Panel::buildGeometry() {
    hwButtons_.clear();
    brandLogoRect_ = { 48.0f, 26.0f, 156.0f, 26.0f };
    volSliderRect_ = { 56.0f, 60.0f, 24.0f, 102.0f };
    lowerSliderRect_ = { 124.0f, 60.0f, 24.0f, 102.0f };
    wheelRect_ = { 248.0f, 52.0f, 82.0f, 82.0f };
    vfdRect_ = { 396.0f, 34.0f, 284.0f, 104.0f };
    unisonRect_ = { 988.0f, 158.0f, 480.0f, 49.0f };
    sxLogoRect_ = { 988.0f, 222.0f, 470.0f, 76.0f };
    benderRect_ = { 48.0f, 304.0f, 126.0f, 44.0f };
    memProtectRect_ = { 988.0f, 306.0f, 64.0f, 78.0f };
    namingStripRect_ = { 44.0f, 396.0f, float(kLogicalW) - 88.0f, 16.0f };
    keyboardRect_ = { 44.0f, 414.0f, float(kLogicalW) - 88.0f, 270.0f };

    const auto addHw = [&](const char* lbl, const char* sub, float x, float y, float w, float h,
                           int row, int bit, int ledByte, int ledBit, CapStyle style) {
        hwButtons_.push_back({ lbl, sub, { x, y, w, h }, row, bit, ledByte, ledBit, style, false });
    };

    addHw("", "", 212.0f, 30.0f, 36.0f, 20.0f, 0, 6, -1, -1, CapStyle::CursorLeft);
    addHw("", "", 254.0f, 30.0f, 36.0f, 20.0f, 0, 5, -1, -1, CapStyle::CursorUpDown);
    addHw("", "", 296.0f, 30.0f, 36.0f, 20.0f, 0, 4, -1, -1, CapStyle::CursorRight);
    // Master ROM 0x11C1 sets bit 0x3F only while held and never drives 0x2400.7; FAST VIEW has no hardware LED.
    addHw("FAST", "VIEW", 206.0f, 150.0f, 36.0f, 38.0f, 0, 7, -1, -1, CapStyle::Cyan);
    addHw("UPPER", "LOWER", 340.0f, 150.0f, 42.0f, 38.0f, 1, 7, 1, 7, CapStyle::Amber);

    const float row1 = 230.0f;
    const float capH = 40.0f;
    addHw("SPLIT", "", 300.0f, row1, 32.0f, capH, 1, 6, 1, 6, CapStyle::Taupe);
    addHw("DUAL", "", 354.0f, row1, 32.0f, capH, 1, 5, 1, 5, CapStyle::Taupe);
    addHw("OCT UP", "", 424.0f, row1, 32.0f, capH, 1, 4, 1, 4, CapStyle::Cream);
    addHw("HOLD", "", 478.0f, row1, 32.0f, capH, 1, 3, 1, 3, CapStyle::Cream);
    addHw("HOLD", "", 548.0f, row1, 32.0f, capH, 1, 2, 1, 2, CapStyle::Cream);
    addHw("PORTA-", "MENTO", 608.0f, row1, 32.0f, capH, 1, 1, 1, 1, CapStyle::Cream);
    addHw("GLISSANDO", "", 668.0f, row1, 32.0f, capH, 1, 0, 1, 0, CapStyle::Cream);

    constexpr const char* kBankLbl[6] = { "A", "B", "C", "D", "E", "F" };
    for (int i = 0; i < 6; ++i) {
        addHw(kBankLbl[i], "", 740.0f + float(i) * 40.0f, row1, 30.0f, capH, 3, 7 - i, 3, 7 - i, CapStyle::Cream);
    }

    const float row2 = 308.0f;
    addHw("SEQ.", "", 300.0f, row2, 30.0f, 38.0f, 2, 5, 2, 5, CapStyle::Taupe);
    addHw("START/", "STOP", 350.0f, row2, 30.0f, 38.0f, 2, 4, 2, 4, CapStyle::Taupe);
    addHw("BREAK", "", 400.0f, row2, 30.0f, 38.0f, 2, 3, 2, 3, CapStyle::Cream);
    addHw("REPEAT", "", 450.0f, row2, 30.0f, 38.0f, 2, 2, 2, 2, CapStyle::Cream);
    addHw("OFFSET", "", 500.0f, row2, 30.0f, 38.0f, 2, 1, 2, 1, CapStyle::Cream);
    addHw("LINK", "", 550.0f, row2, 30.0f, 38.0f, 2, 0, 2, 0, CapStyle::Cream);

    constexpr const char* kMemSub[8] = { "", "", "", "", "SEQ LD", "TONE LD", "SAVE", "VERIFY" };
    for (int i = 0; i < 8; ++i) {
        addHw(juce::String(i + 1).toRawUTF8(), kMemSub[i], 608.0f + float(i) * 44.0f, row2, 28.0f, 38.0f,
              4, 7 - i, 4, 7 - i, CapStyle::Cream);
    }

    addHw("START", "", 186.0f, row2, 34.0f, 40.0f, 2, 7, 2, 7, CapStyle::Cream);
    addHw("DISABLE", "", 228.0f, row2, 42.0f, 40.0f, 2, 6, 2, 6, CapStyle::Cream);
    addHw("MEMORY", "WRITE", 1064.0f, row2, 34.0f, 40.0f, 0, 3, 0, 3, CapStyle::Amber);
    // Master ROM 0x251F writes 0x04 to 0x0070 (0x2400 bit 2) on entering Tape Enable mode.
    addHw("TAPE", "ENABLE", 1122.0f, row2, 34.0f, 40.0f, 0, 2, 0, 2, CapStyle::Cream);
    addHw("MEMORY", "EXCHANGE", 1184.0f, row2, 34.0f, 40.0f, 0, 1, 0, 1, CapStyle::Cream);
    addHw("TUNE", "", 1246.0f, row2, 34.0f, 40.0f, 5, 0, 5, 0, CapStyle::Cream);

    const float matrixX = 688.0f;
    const float matrixRight = 1470.0f;
    const float pitch = (matrixRight - matrixX) / 21.0f;
    const float cellW = pitch - 3.2f;
    const float topY = 34.0f;
    const float botY = 104.0f;
    const float cellH = 48.0f;
    for (int col = 0; col < 21; ++col) {
        const float x = matrixX + float(col) * pitch;
        paramCellRects_[size_t(col)] = { x, topY, cellW, cellH };
        paramCellRects_[size_t(21 + col)] = { x, botY, cellW, cellH };
    }
    matrixAreaRect_ = paramCellRects_[0].getUnion(paramCellRects_[20]).getUnion(paramCellRects_[41]);

    placeUtilityStrip();
}

void Sx240Panel::placeUtilityStrip() {
    utilButtons_.clear();
    const float y = utilStripY();
    const float by = y + 6.0f;
    const float bh = 22.0f;
    float x = 44.0f;
    const auto add = [&](const char* id, const char* label, float w) {
        utilButtons_.push_back({ id, label, { x, by, w, bh } });
        x += w + 4.0f;
    };
    const bool stock = snap_.firmware == OpenAmSx240Processor::FirmwareVariant::Stock;
    add("fw", stock ? "STOCK OS" : "TAUNTEK", 78.0f);
    add("rom", "LOAD ROM", 72.0f);
    add("loadsyx", "LOAD SYX", 70.0f);
    add("savesyx", "SAVE SYX", 70.0f);
    add("clksync", "CLK SYNC", 64.0f);
    add("reboot", "REBOOT", 62.0f);
    add("editor", "PARAMS", 60.0f);
    add("swap", "SWAP", 48.0f);

    voiceLedsRect_ = { 860.0f, y + 4.0f, 168.0f, 26.0f };
    scopeRect_ = { 1040.0f, y + 5.0f, 250.0f, 24.0f };
    modWheelRect_ = { 1462.0f, y + 4.0f, 18.0f, 26.0f };
}

void Sx240Panel::layoutUnisonStrip() {
    const int uw = juce::roundToInt(unisonRect_.getWidth());
    const int uh = juce::roundToInt(unisonRect_.getHeight());
    unisonStrip_.setBounds(0, 0, uw, uh);
    const float sx = float(std::max(1, getWidth())) / float(kLogicalW);
    const float sy = float(std::max(1, getHeight())) / float(std::max(1, currentLogicalH()));
    unisonStrip_.setTransform(
        juce::AffineTransform::translation(unisonRect_.getX(), unisonRect_.getY()).scaled(sx, sy));
}

void Sx240Panel::resized() {
    layoutUnisonStrip();
}

juce::Point<float> Sx240Panel::toLogical(juce::Point<float> p) const {
    return { p.x * float(kLogicalW) / float(std::max(1, getWidth())),
             p.y * float(currentLogicalH()) / float(std::max(1, getHeight())) };
}

juce::Rectangle<int> Sx240Panel::logicalToScreenRect(juce::Rectangle<float> logicalRect) const {
    const auto toLocal = juce::AffineTransform::scale(float(getWidth()) / float(kLogicalW),
                                                      float(getHeight()) / float(std::max(1, currentLogicalH())));
    return localAreaToGlobal(logicalRect.transformedBy(toLocal).getSmallestIntegerContainer());
}

void Sx240Panel::paintLed(juce::Graphics& g, juce::Point<float> c, float r, bool on, juce::Colour onColor) {
    g.setColour(juce::Colour(0xFF07080A));
    g.fillEllipse(c.x - r - 1.6f, c.y - r - 1.6f, (r + 1.6f) * 2.0f, (r + 1.6f) * 2.0f);
    g.setColour(juce::Colour(0x55C8C2B4));
    g.drawEllipse(c.x - r - 1.15f, c.y - r - 1.15f, (r + 1.15f) * 2.0f, (r + 1.15f) * 2.0f, 0.7f);

    if (!on) {
        juce::ColourGradient offGrad(onColor.darker(0.55f).withAlpha(0.55f), c.x - r * 0.3f, c.y - r * 0.4f,
                                     juce::Colour(0xFF12080A), c.x + r * 0.4f, c.y + r * 0.6f, true);
        g.setGradientFill(offGrad);
        g.fillEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f);
        g.setColour(juce::Colour(0x22FFFFFF));
        g.fillEllipse(c.x - r * 0.42f, c.y - r * 0.55f, r * 0.5f, r * 0.36f);
        return;
    }

    juce::ColourGradient dome(onColor.brighter(0.55f), c.x - r * 0.35f, c.y - r * 0.45f,
                              onColor.darker(0.35f), c.x + r * 0.2f, c.y + r * 0.55f, true);
    g.setGradientFill(dome);
    g.fillEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f);
    g.setColour(juce::Colour(0xEEFFF6F2));
    g.fillEllipse(c.x - r * 0.28f, c.y - r * 0.42f, r * 0.42f, r * 0.32f);
}

void Sx240Panel::paintHwButton(juce::Graphics& g, const HwButton& b, bool pressed, bool hovered) {
    const auto r = b.rect;
    bool ledOn = false;
    if (b.ledByte >= 0 && b.ledByte < 8 && b.ledBit >= 0 && b.ledBit < 8)
        ledOn = (snap_.panel.panelLeds[b.ledByte] & (1u << b.ledBit)) != 0;

    const bool isCursor = b.style == CapStyle::CursorLeft
                       || b.style == CapStyle::CursorUpDown
                       || b.style == CapStyle::CursorRight;

    g.setColour(juce::Colour(0xFF050607));
    g.fillRoundedRectangle(r.expanded(1.4f), 1.6f);
    g.setColour(juce::Colour(0x50000000));
    g.fillRoundedRectangle(r.translated(1.2f, 2.0f), 1.5f);

    const auto cap = pressed ? r.reduced(0.6f).translated(0.0f, 1.3f) : r;
    juce::Colour top(0xFFF4F0E4);
    juce::Colour bot(0xFFD4CBB8);
    if (b.style == CapStyle::Taupe) {
        top = juce::Colour(0xFFC9C2B2);
        bot = juce::Colour(0xFF8E8778);
    }
    if (b.style == CapStyle::Cyan || isCursor) {
        top = juce::Colour(0xFF49D0E4);
        bot = juce::Colour(0xFF128197);
    }
    if (b.style == CapStyle::Amber) {
        top = juce::Colour(0xFFFFB02A);
        bot = juce::Colour(0xFFD07008);
    }
    if (hovered && !pressed) {
        top = top.brighter(0.08f);
        bot = bot.brighter(0.05f);
    }
    if (pressed) {
        top = top.darker(0.18f);
        bot = bot.darker(0.08f);
    }

    juce::ColourGradient body(top, cap.getX(), cap.getY(), bot, cap.getX(), cap.getBottom(), false);
    g.setGradientFill(body);
    g.fillRoundedRectangle(cap, 1.5f);
    g.setColour(juce::Colour(pressed ? 0x18FFFFFF : 0x66FFFFFF));
    g.drawHorizontalLine(int(cap.getY()) + 1, cap.getX() + 2.0f, cap.getRight() - 2.0f);
    g.setColour(juce::Colour(0x55000000));
    g.drawHorizontalLine(int(cap.getBottom()) - 1, cap.getX() + 2.0f, cap.getRight() - 2.0f);

    if (isCursor) {
        g.setColour(juce::Colour(0xFFF7FBFC));
        const float cx = cap.getCentreX();
        const float cy = cap.getCentreY();
        juce::Path glyph;
        if (b.style == CapStyle::CursorLeft)
            glyph.addTriangle(cx + 5.0f, cy - 4.5f, cx + 5.0f, cy + 4.5f, cx - 5.5f, cy);
        else if (b.style == CapStyle::CursorRight)
            glyph.addTriangle(cx - 5.0f, cy - 4.5f, cx - 5.0f, cy + 4.5f, cx + 5.5f, cy);
        else {
            glyph.addTriangle(cx - 4.6f, cy - 1.2f, cx + 4.6f, cy - 1.2f, cx, cy - 6.2f);
            glyph.addTriangle(cx - 4.6f, cy + 1.2f, cx + 4.6f, cy + 1.2f, cx, cy + 6.2f);
        }
        g.fillPath(glyph);
        return;
    }

    if (b.ledByte >= 0 && b.ledBit >= 0) {
        const auto slit = juce::Rectangle<float>(cap.getCentreX() - 6.0f, cap.getY() + 5.2f, 12.0f, 2.6f);
        if (ledOn) {
            g.setColour(juce::Colour(0xFFFF3A22));
            g.fillRoundedRectangle(slit, 0.8f);
            g.setColour(juce::Colour(0xFFFFE6DC));
            g.fillRoundedRectangle(slit.reduced(3.2f, 0.7f), 0.4f);
        } else {
            g.setColour(juce::Colour(0xFF3A2A24));
            g.fillRoundedRectangle(slit, 0.6f);
        }
    }

    if (b.label.isEmpty()) return;
    const float lblW = 64.0f;
    const float lblX = r.getCentreX() - lblW * 0.5f;
    g.setColour(juce::Colour(kColWhite));
    g.setFont(juce::FontOptions(6.7f, juce::Font::bold));
    g.drawText(b.label, int(lblX), int(r.getBottom() + 2.0f), int(lblW), 9, juce::Justification::centred, false);
    if (b.subLabel.isNotEmpty()) {
        g.setColour(juce::Colour(0xFFC8C2B6));
        g.setFont(juce::FontOptions(6.2f, juce::Font::bold));
        g.drawText(b.subLabel, int(lblX), int(r.getBottom() + 11.0f), int(lblW), 9, juce::Justification::centred, false);
    }
}

void Sx240Panel::paintRearLegend(juce::Graphics& g) {
    struct Item { float x; const char* text; bool arrow; };
    constexpr Item kRear[] = {
        { 210.0f, "MIDI THRU", true },
        { 330.0f, "OUT/PATCH", false },
        { 430.0f, "IN", false },
        { 530.0f, "RELEASE", true },
        { 640.0f, "PROG UP", true },
        { 750.0f, "SEQ STOP", true },
        { 890.0f, "CLOCK OUT/IN", true },
        { 1050.0f, "TAPE TO/FROM", true },
        { 1210.0f, "SIGNAL OUT", true },
        { 1360.0f, "POWER", true }
    };
    g.setFont(juce::FontOptions(6.6f, juce::Font::bold));
    for (const auto& item : kRear) {
        if (item.arrow) {
            juce::Path up;
            up.addTriangle(item.x - 2.2f, 5.2f, item.x + 2.2f, 5.2f, item.x, 2.2f);
            g.setColour(juce::Colour(0xFFB7B1A6));
            g.fillPath(up);
        }
        g.setColour(juce::Colour(0xFFC8C2B6));
        g.drawText(item.text, int(item.x - 46.0f), 6, 92, 10, juce::Justification::centred, false);
    }
}

void Sx240Panel::paintBrandLogo(juce::Graphics& g, juce::Rectangle<float> r) {
    g.setColour(juce::Colour(0xFFF3F0E8));
    auto font = juce::Font(juce::FontOptions("Georgia", 24.0f, juce::Font::bold)).withExtraKerningFactor(0.06f);
    g.setFont(font);
    g.drawText("OPENAM", r.toNearestInt(), juce::Justification::centredLeft, false);
}

void Sx240Panel::paintSx240Logo(juce::Graphics& g, juce::Rectangle<float> r) {
    const float wordW = 330.0f;
    const auto wordRect = juce::Rectangle<float>(r.getRight() - wordW, r.getY() + 6.0f, wordW, 68.0f);
    {
        juce::Graphics::ScopedSaveState ss(g);
        g.reduceClipRegion(wordRect.toNearestInt());
        const float y0 = wordRect.getY() + 4.0f;
        const float h = 56.0f;
        const float t = 11.0f;
        g.setColour(juce::Colour(0xFFF2F0EA));

        const float sx = wordRect.getX() + 2.0f;
        juce::Path pS;
        pS.addRoundedRectangle(sx, y0, 50.0f, t, 3.0f);
        pS.addRoundedRectangle(sx, y0, t, h * 0.54f, 3.0f);
        pS.addRoundedRectangle(sx, y0 + h * 0.43f, 50.0f, t, 3.0f);
        pS.addRoundedRectangle(sx + 50.0f - t, y0 + h * 0.43f, t, h * 0.57f, 3.0f);
        pS.addRoundedRectangle(sx, y0 + h - t, 50.0f, t, 3.0f);
        g.fillPath(pS);

        const float xx = sx + 58.0f;
        juce::Path pX;
        pX.startNewSubPath(xx, y0);
        pX.lineTo(xx + 13.5f, y0);
        pX.lineTo(xx + 52.0f, y0 + h);
        pX.lineTo(xx + 38.5f, y0 + h);
        pX.closeSubPath();
        pX.startNewSubPath(xx + 38.5f, y0);
        pX.lineTo(xx + 52.0f, y0);
        pX.lineTo(xx + 13.5f, y0 + h);
        pX.lineTo(xx, y0 + h);
        pX.closeSubPath();
        g.fillPath(pX);
        g.fillRect(xx + 60.0f, y0 + h * 0.40f, 9.5f, 9.5f);

        const float x2 = xx + 78.0f;
        juce::Path p2;
        p2.addRoundedRectangle(x2, y0, 52.0f, t, 3.0f);
        p2.addRoundedRectangle(x2 + 52.0f - t, y0, t, h * 0.54f, 3.0f);
        p2.addRoundedRectangle(x2, y0 + h * 0.43f, 52.0f, t, 3.0f);
        p2.addRoundedRectangle(x2, y0 + h * 0.43f, t, h * 0.57f, 3.0f);
        p2.addRoundedRectangle(x2, y0 + h - t, 52.0f, t, 3.0f);
        g.fillPath(p2);

        const float x4 = x2 + 60.0f;
        juce::Path p4;
        p4.startNewSubPath(x4 + 32.0f, y0);
        p4.lineTo(x4 + 45.0f, y0);
        p4.lineTo(x4 + 13.0f, y0 + h * 0.66f);
        p4.lineTo(x4, y0 + h * 0.66f);
        p4.closeSubPath();
        p4.addRectangle(x4, y0 + h * 0.58f, 52.0f, t);
        p4.addRectangle(x4 + 34.0f, y0, t, h);
        g.fillPath(p4);

        const float x0 = x4 + 60.0f;
        juce::Path p0;
        p0.addRoundedRectangle(x0, y0, 52.0f, h, 13.0f);
        g.fillPath(p0);
        g.setColour(juce::Colour(0xFF1A1C1F));
        juce::Path hole;
        hole.startNewSubPath(x0 + 32.0f, y0 + 10.0f);
        hole.lineTo(x0 + 40.0f, y0 + 10.0f);
        hole.lineTo(x0 + 20.0f, y0 + h - 10.0f);
        hole.lineTo(x0 + 12.0f, y0 + h - 10.0f);
        hole.closeSubPath();
        g.fillPath(hole);

        g.setColour(juce::Colour(0x59181C20));
        for (float sy = y0 + 3.5f; sy < y0 + h; sy += 5.6f)
            g.fillRect(wordRect.getX(), sy, wordRect.getWidth(), 1.35f);
    }

    const float subRight = wordRect.getX() - 8.0f;
    const float subLeft = r.getX();
    g.setColour(juce::Colour(kColGold));
    g.setFont(juce::FontOptions(8.4f, juce::Font::bold));
    constexpr const char* kSub[4] = { "8-VOICE", "PROGRAMMABLE", "POLYPHONIC", "SYNTHESIZER" };
    for (int i = 0; i < 4; ++i) {
        g.drawText(kSub[i], int(subLeft), int(r.getY() + 10.0f + float(i) * 16.0f),
                   int(subRight - subLeft), 14, juce::Justification::centredRight, false);
    }
}

void Sx240Panel::paintFaderCap(juce::Graphics& g, juce::Rectangle<float> track, float norm01, bool dragging) {
    const float topY = track.getY() + 10.0f;
    const float botY = track.getBottom() - 10.0f;
    const float cy = botY - std::clamp(norm01, 0.0f, 1.0f) * (botY - topY);
    const float cx = track.getCentreX();
    const auto slot = juce::Rectangle<float>(cx - 1.6f, track.getY() + 6.0f, 3.2f, track.getHeight() - 12.0f);
    g.setColour(juce::Colour(0xFF070809));
    g.fillRoundedRectangle(slot, 1.2f);

    const auto cap = juce::Rectangle<float>(cx - 11.0f, cy - 6.5f, 22.0f, 13.0f);
    g.setColour(juce::Colour(0x66000000));
    g.fillRoundedRectangle(cap.translated(1.0f, 2.2f), 1.4f);
    juce::ColourGradient grad(dragging ? juce::Colour(0xFFFFE36A) : juce::Colour(0xFFFFD84A),
                              cap.getX(), cap.getY(),
                              juce::Colour(0xFFE0A010), cap.getX(), cap.getBottom(), false);
    g.setGradientFill(grad);
    g.fillRoundedRectangle(cap, 1.3f);
    g.setColour(juce::Colour(0x88FFFFFF));
    g.fillRect(cap.getX() + 1.5f, cap.getY() + 1.0f, cap.getWidth() - 3.0f, 1.6f);
    g.setColour(juce::Colour(0xFF8A5A08));
    g.drawRoundedRectangle(cap, 1.3f, 0.7f);
}

void Sx240Panel::paintFaderSection(juce::Graphics& g) {
    paintBrandLogo(g, brandLogoRect_);
    const float topY = volSliderRect_.getY() + 10.0f;
    const float botY = volSliderRect_.getBottom() - 10.0f;
    const float tickL = volSliderRect_.getX() - 8.0f;
    const float tickR = lowerSliderRect_.getRight() + 8.0f;
    for (int step = 0; step <= 10; ++step) {
        const float y = botY - (float(step) / 10.0f) * (botY - topY);
        const bool major = (step % 2) == 0;
        g.setColour(major ? juce::Colour(0xFFD9D3C6) : juce::Colour(0xFF6E6A62));
        g.drawHorizontalLine(int(std::lround(y)), major ? tickL : tickL + 5.0f, major ? tickR : tickR - 5.0f);
    }
    const float volNorm = std::clamp(snap_.masterVolume / 1.25f, 0.0f, 1.0f);
    const float lowNorm = std::clamp(snap_.lowerVolume, 0.0f, 1.0f);
    paintFaderCap(g, volSliderRect_, volNorm, draggingVol_);
    paintFaderCap(g, lowerSliderRect_, lowNorm, draggingLowerVol_);

    g.setColour(juce::Colour(kColWhite));
    g.setFont(juce::FontOptions(8.0f, juce::Font::bold));
    g.drawText("VOLUME", int(volSliderRect_.getCentreX() - 28.0f), int(volSliderRect_.getBottom() + 2.0f),
               56, 12, juce::Justification::centred, false);
    g.drawText("LOWER", int(lowerSliderRect_.getCentreX() - 24.0f), int(lowerSliderRect_.getBottom() + 2.0f),
               48, 12, juce::Justification::centred, false);
}

void Sx240Panel::paintDataWheel(juce::Graphics& g) {
    const auto r = wheelRect_;
    const float cx = r.getCentreX();
    const float cy = r.getCentreY();
    const float rad = r.getWidth() * 0.5f;

    juce::Path arc;
    const float ringR = rad + 8.0f;
    arc.addCentredArc(cx, cy, ringR, ringR, 3.1415926f, 0.42f, 6.283185f - 0.42f, true);
    g.setColour(juce::Colour(kColCyan));
    g.strokePath(arc, juce::PathStrokeType(3.1f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
    g.setColour(juce::Colour(0xFFF4F1EA));
    g.fillRect(cx - 0.8f, cy + rad + 1.0f, 1.6f, 6.0f);

    g.setColour(juce::Colour(0x88000000));
    g.fillEllipse(r.translated(2.5f, 4.0f));
    g.setColour(juce::Colour(0xFF070809));
    g.fillEllipse(r.expanded(3.0f));

    juce::ColourGradient skirt(juce::Colour(0xFF3A414A), r.getX(), r.getY(),
                               juce::Colour(0xFF121418), r.getRight(), r.getBottom(), false);
    g.setGradientFill(skirt);
    g.fillEllipse(r);
    for (int i = 0; i < 32; ++i) {
        const float a = wheelAngle_ + float(i) * (6.283185f / 32.0f);
        const float cA = std::cos(a);
        const float sA = std::sin(a);
        const float light = 0.35f + 0.65f * std::max(0.0f, -cA * 0.6f - sA * 0.8f);
        g.setColour(juce::Colour::fromFloatRGBA(1.0f, 1.0f, 1.0f, 0.05f + 0.22f * light));
        g.drawLine(cx + cA * (rad - 7.0f), cy + sA * (rad - 7.0f),
                   cx + cA * (rad - 1.2f), cy + sA * (rad - 1.2f), 1.35f);
    }

    const auto inner = r.reduced(9.0f);
    juce::ColourGradient cap(juce::Colour(0xFF2C3238), inner.getX(), inner.getY(),
                             juce::Colour(0xFF101316), inner.getCentreX(), inner.getBottom(), true);
    g.setGradientFill(cap);
    g.fillEllipse(inner);
    g.setColour(juce::Colour(0x28FFFFFF));
    g.drawEllipse(inner.reduced(2.0f), 0.8f);

    const float dimp = rad * 0.42f;
    const float a = wheelAngle_ - 1.570796f;
    const float dx = cx + std::cos(a) * dimp;
    const float dy = cy + std::sin(a) * dimp;
    g.setColour(juce::Colour(0xFF0C0E11));
    g.fillEllipse(dx - 7.0f, dy - 7.0f, 14.0f, 14.0f);
    g.setColour(juce::Colour(0xFFD7D3CA));
    g.fillEllipse(dx - 1.5f, dy - 1.5f, 3.0f, 3.0f);
}

void Sx240Panel::paintMemProtectSwitch(juce::Graphics& g) {
    const auto r = memProtectRect_;
    const float cx = r.getCentreX();
    const bool releaseOn = snap_.memProtectRelease;
    const juce::Point<float> led(cx, r.getY() + 5.0f);
    paintLed(g, led, 3.1f, releaseOn, juce::Colour(kLedRed));
    g.setColour(juce::Colour(kColWhite));
    g.setFont(juce::FontOptions(6.2f, juce::Font::bold));
    g.drawText("RELEASE", int(r.getX()), int(r.getY() + 11.0f), int(r.getWidth()), 8, juce::Justification::centred, false);

    const auto slot = juce::Rectangle<float>(cx - 7.0f, r.getY() + 21.0f, 14.0f, 28.0f);
    g.setColour(juce::Colour(0xFF070809));
    g.fillRoundedRectangle(slot, 1.5f);
    g.setColour(juce::Colour(0xFF3A4038));
    g.drawRoundedRectangle(slot, 1.5f, 0.8f);
    const auto thumb = releaseOn
        ? juce::Rectangle<float>(slot.getX() + 2.0f, slot.getY() + 2.0f, slot.getWidth() - 4.0f, 14.0f)
        : juce::Rectangle<float>(slot.getX() + 2.0f, slot.getBottom() - 16.0f, slot.getWidth() - 4.0f, 14.0f);
    juce::ColourGradient tg(juce::Colour(0xFF4A515A), thumb.getX(), thumb.getY(),
                            juce::Colour(0xFF1A1E24), thumb.getX(), thumb.getBottom(), false);
    g.setGradientFill(tg);
    g.fillRoundedRectangle(thumb, 1.2f);
    g.setColour(releaseOn ? juce::Colour(kColWhite) : juce::Colour(0xFFB7B1A6));
    g.drawText("MEMORY", int(r.getX() - 6.0f), int(slot.getBottom() + 3.0f), int(r.getWidth() + 12.0f), 9,
               juce::Justification::centred, false);
    g.drawText("PROTECT", int(r.getX() - 6.0f), int(slot.getBottom() + 12.0f), int(r.getWidth() + 12.0f), 9,
               juce::Justification::centred, false);
}

void Sx240Panel::paintParameterMatrix(juce::Graphics& g) {
    const juce::Colour cyan(kColCyan);
    const juce::Colour white(kColWhite);
    const auto cell = [&](int col, int row) {
        return paramCellRects_[size_t(row * 21 + col)];
    };
    const float m = 1.35f;

    const auto strokeRow = [&](int row, int c0, int c1, juce::Colour col) {
        const auto a = cell(c0, row);
        const auto b = cell(c1, row);
        g.setColour(col);
        g.drawRect(a.getX() - m, a.getY() - m, b.getRight() - a.getX() + m * 2.0f, a.getHeight() + m * 2.0f, 1.15f);
    };
    const auto strokeStepped = [&](int topL, int topR, int botL, int botR, juce::Colour col) {
        const auto tl = cell(topL, 0);
        const auto tr = cell(topR, 0);
        const auto bl = cell(botL, 1);
        const auto br = cell(botR, 1);
        const float xTL = tl.getX() - m;
        const float xTR = tr.getRight() + m;
        const float xBL = bl.getX() - m;
        const float xBR = br.getRight() + m;
        const float yT = tl.getY() - m;
        const float yTM = tl.getBottom() + m;
        const float yBM = bl.getY() - m;
        const float yB = bl.getBottom() + m;
        juce::Path p;
        p.startNewSubPath(xTL, yT);
        p.lineTo(xTR, yT);
        if (xTR > xBR + 0.5f) {
            p.lineTo(xTR, yTM);
            p.lineTo(xBR, yTM);
            p.lineTo(xBR, yB);
        } else if (xBR > xTR + 0.5f) {
            p.lineTo(xTR, yBM);
            p.lineTo(xBR, yBM);
            p.lineTo(xBR, yB);
        } else {
            p.lineTo(xTR, yB);
        }
        p.lineTo(xBL, yB);
        if (xBL > xTL + 0.5f) {
            p.lineTo(xBL, yBM);
            p.lineTo(xTL, yBM);
            p.lineTo(xTL, yT);
        } else if (xTL > xBL + 0.5f) {
            p.lineTo(xBL, yTM);
            p.lineTo(xTL, yTM);
            p.lineTo(xTL, yT);
        } else {
            p.lineTo(xTL, yT);
        }
        p.closeSubPath();
        g.setColour(col);
        g.strokePath(p, juce::PathStrokeType(1.15f));
    };

    for (int i = 0; i < 42; ++i) {
        const auto& info = kParamCells[i];
        const auto r = paramCellRects_[size_t(i)];
        const bool ledOn = (snap_.panel.paramLeds[info.ledByte] & (1u << info.ledBit)) != 0;
        const bool hov = hoverParamCell_ == i;
        const auto ledCol = paramLedColour(info.ledByte);
        g.setColour(hov ? juce::Colour(0xFF24282E) : juce::Colour(0xFF16181C));
        g.fillRoundedRectangle(r, 1.4f);
        g.setColour(juce::Colour(0x66000000));
        g.drawHorizontalLine(int(r.getY()) + 1, r.getX() + 1.0f, r.getRight() - 1.0f);
        g.setColour(info.cyanFrame ? cyan : white.withAlpha(0.82f));
        g.drawRoundedRectangle(r, 1.5f, ledOn ? 1.25f : 0.9f);
        paintLed(g, { r.getCentreX(), r.getY() + 8.0f }, 2.5f, ledOn, ledCol);

        g.setColour(ledOn ? juce::Colour(0xFFF7F4EE) : juce::Colour(0xFFE4E0D6));
        if (info.iconKind != 0) {
            juce::Path wave;
            const float x0 = r.getCentreX() - 10.0f;
            const float y0 = r.getCentreY() + 6.0f;
            if (info.iconKind == 1) {
                wave.startNewSubPath(x0, y0 + 4.0f);
                wave.lineTo(x0 + 18.0f, y0 - 8.0f);
                wave.lineTo(x0 + 18.0f, y0 + 4.0f);
            } else {
                wave.startNewSubPath(x0, y0 + 3.0f);
                wave.lineTo(x0 + 4.0f, y0 + 3.0f);
                wave.lineTo(x0 + 4.0f, y0 - 6.0f);
                wave.lineTo(x0 + 14.0f, y0 - 6.0f);
                wave.lineTo(x0 + 14.0f, y0 + 3.0f);
                wave.lineTo(x0 + 20.0f, y0 + 3.0f);
            }
            g.strokePath(wave, juce::PathStrokeType(1.15f));
            g.setFont(juce::FontOptions(6.2f, juce::Font::bold));
            g.drawText(info.line1, r.withTrimmedTop(r.getHeight() - 13.0f).toNearestInt(), juce::Justification::centred, false);
            continue;
        }
        if (info.line2[0] == '\0') {
            g.setFont(juce::FontOptions(6.6f, juce::Font::bold));
            g.drawText(info.line1, r.withTrimmedTop(16.0f).withTrimmedBottom(2.0f).toNearestInt(),
                       juce::Justification::centred, false);
            continue;
        }
        g.setFont(juce::FontOptions(6.1f, juce::Font::bold));
        g.drawText(info.line1, int(r.getX()), int(r.getY() + 15.0f), int(r.getWidth()), 10, juce::Justification::centred, false);
        g.drawText(info.line2, int(r.getX()), int(r.getY() + 25.0f), int(r.getWidth()), 10, juce::Justification::centred, false);
    }

    strokeStepped(3, 10, 3, 7, cyan);
    strokeRow(1, 8, 11, white);
    strokeStepped(11, 16, 12, 16, white);
    strokeStepped(17, 18, 17, 20, cyan);
    strokeRow(0, 19, 20, white);

    const auto title = [&](juce::Rectangle<float> span, const char* text, juce::Colour col, float y) {
        g.setFont(juce::FontOptions(7.0f, juce::Font::bold));
        const int tw = juce::String(text).length() * 6 + 10;
        const int tx = int(span.getCentreX()) - tw / 2;
        g.setColour(juce::Colour(0xFF1A1C1F));
        g.fillRect(tx, int(y), tw, 10);
        g.setColour(col);
        g.drawText(text, tx, int(y), tw, 10, juce::Justification::centred, false);
    };
    title(cell(3, 0).getUnion(cell(10, 0)), "TONE GENERATOR", cyan, cell(3, 0).getY() - 6.0f);
    title(cell(11, 0).getUnion(cell(16, 0)), "VCF", white, cell(11, 0).getY() - 6.0f);
    title(cell(17, 0).getUnion(cell(18, 0)), "VCA", cyan, cell(17, 0).getY() - 6.0f);
    title(cell(19, 0).getUnion(cell(20, 0)), "HPF/ENSEM", white, cell(19, 0).getY() - 6.0f);
    title(cell(8, 1).getUnion(cell(11, 1)), "LFO", white, cell(8, 1).getY() - 11.0f);

    g.setColour(cyan);
    g.setFont(juce::FontOptions(6.4f, juce::Font::bold));
    const auto dco1 = cell(3, 1).getUnion(cell(6, 1));
    g.drawText("DCO 1", int(dco1.getX()), int(dco1.getY() - 12.0f), int(dco1.getWidth()), 10, juce::Justification::centred, false);
    g.drawText("DCO 2", cell(7, 1).withY(cell(7, 1).getY() - 12.0f).withHeight(10.0f).toNearestInt(),
               juce::Justification::centred, false);
    g.setColour(white);
    g.drawText("SEQ.", cell(0, 1).getUnion(cell(2, 1)).withY(cell(0, 1).getY() - 12.0f).withHeight(10.0f).toNearestInt(),
               juce::Justification::centred, false);
    g.drawText("VCF EG", cell(12, 1).getUnion(cell(16, 1)).withY(cell(12, 1).getY() - 12.0f).withHeight(10.0f).toNearestInt(),
               juce::Justification::centred, false);
    g.setColour(cyan);
    // Centre on cells 19 and 20 so the VCA frame line at the right edge of cell 18 does not cross the text.
    g.drawText("VCA EG", cell(19, 1).getUnion(cell(20, 1)).withY(cell(19, 1).getY() - 12.0f).withHeight(10.0f).toNearestInt(),
               juce::Justification::centred, false);

    drawSignalArrow(g, (cell(10, 0).getRight() + cell(11, 0).getX()) * 0.5f, cell(10, 0).getCentreY(), 4.2f, white);
    drawSignalArrow(g, (cell(16, 0).getRight() + cell(17, 0).getX()) * 0.5f, cell(16, 0).getCentreY(), 4.2f, white);
}

void Sx240Panel::paintPitchBender(juce::Graphics& g) {
    const auto r = benderRect_;
    const float cx = r.getCentreX();
    for (int t = -3; t <= 3; ++t) {
        const float tx = cx + float(t) * (r.getWidth() * 0.11f);
        const bool center = t == 0;
        g.setColour(center ? juce::Colour(kColWhite) : juce::Colour(0xFF6E6A62));
        g.fillRect(tx - (center ? 0.8f : 0.45f), r.getY() + (center ? 0.0f : 2.0f),
                   center ? 1.6f : 0.9f, center ? 6.0f : 4.0f);
    }
    const auto slot = juce::Rectangle<float>(r.getX() + 4.0f, r.getY() + 10.0f, r.getWidth() - 8.0f, 22.0f);
    g.setColour(juce::Colour(0xFF050607));
    g.fillRoundedRectangle(slot.expanded(1.2f), 2.0f);
    const auto drum = slot.reduced(2.0f, 2.5f);
    juce::ColourGradient drumGrad(juce::Colour(0xFF101317), drum.getX(), drum.getCentreY(),
                                  juce::Colour(0xFF101317), drum.getRight(), drum.getCentreY(), false);
    drumGrad.addColour(0.18, juce::Colour(0xFF1C2228));
    drumGrad.addColour(0.5, juce::Colour(0xFF3A424C));
    drumGrad.addColour(0.82, juce::Colour(0xFF1A1F26));
    g.setGradientFill(drumGrad);
    g.fillRoundedRectangle(drum, 2.0f);

    const float bend = std::clamp(snap_.pitchBendLever, -1.0f, 1.0f);
    const float shift = bend * (drum.getWidth() - 16.0f) * 0.48f;
    {
        juce::Graphics::ScopedSaveState ss(g);
        g.reduceClipRegion(drum.toNearestInt());
        for (float rx = drum.getX() - 20.0f; rx < drum.getRight() + 20.0f; rx += 4.6f) {
            g.setColour(juce::Colour(0x66000000));
            g.drawVerticalLine(int(rx + shift), drum.getY(), drum.getBottom());
            g.setColour(juce::Colour(0x22FFFFFF));
            g.drawVerticalLine(int(rx + shift + 1.0f), drum.getY(), drum.getBottom());
        }
    }
    const float tabX = drum.getCentreX() + shift;
    const auto tab = juce::Rectangle<float>(tabX - 6.0f, slot.getY() - 3.0f, 12.0f, slot.getHeight() + 6.0f);
    g.setColour(juce::Colour(0x70000000));
    g.fillRoundedRectangle(tab.translated(1.4f, 2.0f), 1.6f);
    juce::ColourGradient tabGrad(juce::Colour(0xFF4C545E), tab.getX(), tab.getY(),
                                 juce::Colour(0xFF16191E), tab.getX(), tab.getBottom(), false);
    g.setGradientFill(tabGrad);
    g.fillRoundedRectangle(tab, 1.6f);
    g.setColour(juce::Colour(0xFFE8E4DC));
    g.fillRect(tab.getCentreX() - 0.7f, tab.getY() + 2.0f, 1.4f, tab.getHeight() - 4.0f);

    g.setColour(juce::Colour(kColWhite));
    g.setFont(juce::FontOptions(7.2f, juce::Font::bold));
    g.drawText("BENDER", int(r.getX()), int(r.getBottom() + 2.0f), int(r.getWidth()), 11, juce::Justification::centred, false);
}

void Sx240Panel::paintModWheel(juce::Graphics& g) {
    const auto r = modWheelRect_;
    const float norm = std::clamp(snap_.modWheel, 0.0f, 1.0f);
    const float inset = std::min(8.0f, r.getHeight() * 0.2f);
    const float top = r.getY() + inset;
    const float bot = r.getBottom() - inset;
    const float cy = bot - norm * (bot - top);
    g.setColour(juce::Colour(0xFFB7B1A6));
    g.setFont(juce::FontOptions(6.2f, juce::Font::bold));
    g.drawText("MOD", int(r.getX() - 28.0f), int(r.getY()), 26, int(r.getHeight()), juce::Justification::centredRight, false);
    g.setColour(juce::Colour(0xFF070809));
    g.fillRoundedRectangle(r, 2.0f);
    const auto cap = juce::Rectangle<float>(r.getX() + 2.0f, cy - 3.5f, r.getWidth() - 4.0f, 7.0f);
    juce::ColourGradient grad(juce::Colour(0xFF5A626C), cap.getX(), cap.getY(),
                              juce::Colour(0xFF1A1E24), cap.getX(), cap.getBottom(), false);
    g.setGradientFill(grad);
    g.fillRoundedRectangle(cap, 1.2f);
    g.setColour(juce::Colour(0xFFE8E4DC));
    g.fillRect(cap.getX() + 1.5f, cap.getCentreY() - 0.6f, cap.getWidth() - 3.0f, 1.2f);
}

void Sx240Panel::paintNamingStrip(juce::Graphics& g) {
    const auto r = namingStripRect_;
    constexpr const char* kChars[51] = {
        "0","1","2","3","4","5","6","7","8","9",
        "A","B","C","D","E","F","G","H","I","J","K","L","M",
        "N","O","P","Q","R","S","T","U","V","W","X","Y","Z",
        "[","]","\"","$","%","&","<",">","*","+","-",".","/","=","?"
    };
    g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
    for (int k = 0; k < 51; ++k) {
        const float cx = keyCentreX(keyboardRect_, k);
        const bool letter = k >= 10 && k <= 35;
        g.setColour(letter ? juce::Colour(kColCyan) : juce::Colour(kColWhite));
        g.drawText(kChars[k], int(cx - 8.0f), int(r.getY()), 16, int(r.getHeight()), juce::Justification::centred, false);
    }
    const auto cmd = [&](int firstKey, int lastKey, const char* text, juce::Colour bar) {
        const float x = keyCentreX(keyboardRect_, firstKey) - 8.0f;
        const float w = keyCentreX(keyboardRect_, lastKey) + 8.0f - x;
        g.setColour(juce::Colour(kColWhite));
        g.setFont(juce::FontOptions(7.2f, juce::Font::bold));
        g.drawText(text, int(x), int(r.getY()), int(w), 10, juce::Justification::centred, false);
        g.setColour(bar);
        g.fillRect(x + 6.0f, r.getBottom() - 2.4f, w - 12.0f, 2.0f);
    };
    cmd(51, 53, "SPACE", juce::Colour(kColCyan));
    cmd(54, 56, "CLEAR", juce::Colour(kColGold));
    cmd(57, 60, "BACK", juce::Colour(kColWhite));
}

void Sx240Panel::paintKeyboard(juce::Graphics& g) {
    const auto kb = keyboardRect_;
    g.setColour(juce::Colour(0xFF07080A));
    g.fillRect(kb.expanded(1.0f, 2.0f));
    juce::ColourGradient felt(juce::Colour(0xFF2A1012), kb.getX(), kb.getY(),
                              juce::Colour(0xFF5A181C), kb.getX(), kb.getY() + 5.0f, false);
    g.setGradientFill(felt);
    g.fillRect(kb.getX(), kb.getY(), kb.getWidth(), 5.0f);

    const float whiteW = kb.getWidth() / 36.0f;
    const float keyY = kb.getY() + 5.0f;
    const float whiteH = kb.getHeight() - 5.0f;
    const float blackH = whiteH * 0.62f;
    const float blackW = whiteW * 0.58f;
    const float lipH = 12.0f;

    int wIdx = 0;
    for (int k = 0; k < 61; ++k) {
        if (isBlackKeyInOctave(k % 12)) continue;
        const bool down = snap_.keysDown[size_t(k)];
        const float x = kb.getX() + float(wIdx) * whiteW;
        const auto kr = juce::Rectangle<float>(x + 0.6f, keyY + (down ? 2.0f : 0.0f), whiteW - 1.2f, whiteH - (down ? 2.0f : 0.5f));
        juce::ColourGradient body(down ? juce::Colour(0xFFE4DCCE) : juce::Colour(0xFFF7F4EE), kr.getX(), kr.getY(),
                                  down ? juce::Colour(0xFFC8BEAE) : juce::Colour(0xFFE4DDD0), kr.getX(), kr.getBottom() - lipH, false);
        g.setGradientFill(body);
        g.fillRect(kr);
        const auto lip = kr.withTop(kr.getBottom() - lipH);
        juce::ColourGradient lipG(down ? juce::Colour(0xFFB2A894) : juce::Colour(0xFFD5CDBE), lip.getX(), lip.getY(),
                                  down ? juce::Colour(0xFF8C8476) : juce::Colour(0xFFB7AFA0), lip.getX(), lip.getBottom(), false);
        g.setGradientFill(lipG);
        g.fillRect(lip);
        g.setColour(juce::Colour(0x22000000));
        g.fillRect(kr.withHeight(8.0f));
        g.setColour(juce::Colour(0xFF1A1C1F));
        g.drawRect(kr, 0.6f);
        if ((k % 12) == 0) {
            g.setColour(juce::Colour(0x886E6A62));
            g.setFont(juce::FontOptions(7.0f, juce::Font::bold));
            g.drawText("C" + juce::String(2 + k / 12), int(kr.getX()), int(kr.getBottom() - lipH - 12.0f),
                       int(kr.getWidth()), 10, juce::Justification::centred, false);
        }
        ++wIdx;
    }

    wIdx = 0;
    for (int k = 0; k < 61; ++k) {
        if (!isBlackKeyInOctave(k % 12)) {
            ++wIdx;
            continue;
        }
        const bool down = snap_.keysDown[size_t(k)];
        const float x = kb.getX() + float(wIdx) * whiteW - blackW * 0.5f;
        const auto kr = juce::Rectangle<float>(x, keyY, blackW, blackH - (down ? 3.0f : 0.0f));
        g.setColour(juce::Colour(0x50000000));
        g.fillRect(kr.translated(1.6f, down ? 1.0f : 3.0f));
        juce::ColourGradient body(juce::Colour(0xFF2A2E34), kr.getX(), kr.getY(),
                                  juce::Colour(0xFF0A0C0F), kr.getX(), kr.getBottom(), false);
        g.setGradientFill(body);
        g.fillRect(kr);
        const auto face = kr.reduced(1.6f, 1.2f).withTrimmedBottom(8.0f);
        juce::ColourGradient top(juce::Colour(0xFF3A4048), face.getX(), face.getY(),
                                 juce::Colour(0xFF14181C), face.getX(), face.getBottom(), false);
        g.setGradientFill(top);
        g.fillRect(face);
        g.setColour(juce::Colour(0x30FFFFFF));
        g.drawHorizontalLine(int(face.getY()) + 1, face.getX(), face.getRight());
    }
}

void Sx240Panel::paintUtilityStrip(juce::Graphics& g) {
    const float y = utilStripY();
    g.setColour(juce::Colour(0xFF101114));
    g.fillRect(0.0f, y, float(kLogicalW), float(kUtilH));
    g.setColour(juce::Colour(0xFF2A2E34));
    g.drawHorizontalLine(int(y), 0.0f, float(kLogicalW));

    for (auto& b : utilButtons_) {
        if (b.id == "fw") {
            b.label = snap_.firmware == OpenAmSx240Processor::FirmwareVariant::Stock ? "STOCK OS" : "TAUNTEK";
        }
        const bool on = (b.id == "clksync" && snap_.hostClockSync)
                     || (b.id == "fw" && snap_.hasStockRom && snap_.firmware == OpenAmSx240Processor::FirmwareVariant::Stock);
        g.setColour(on ? juce::Colour(0xFF243038) : juce::Colour(0xFF1A1E24));
        g.fillRoundedRectangle(b.rect, 2.0f);
        g.setColour(hoverUtilBtn_ >= 0 && utilButtons_[size_t(hoverUtilBtn_)].id == b.id
                        ? juce::Colour(0xFF8FD8E6)
                        : juce::Colour(0xFF8E98A2));
        g.drawRoundedRectangle(b.rect, 2.0f, 0.8f);
        g.setColour(juce::Colour(0xFFD5D8DE));
        g.setFont(juce::FontOptions(7.2f, juce::Font::bold));
        g.drawText(b.label, b.rect.toNearestInt(), juce::Justification::centred, false);
    }

    g.setColour(snap_.romsLoaded ? juce::Colour(kLedGreen) : juce::Colour(0xFF5A3030));
    g.fillEllipse(28.0f, y + 12.0f, 7.0f, 7.0f);

    g.setColour(juce::Colour(0xFF9AA3AD));
    g.setFont(juce::FontOptions(7.4f));
    g.drawText(snap_.statusText, 620, int(y + 8.0f), 220, 16, juce::Justification::centredLeft, true);

    g.setColour(juce::Colour(0xFF8E98A2));
    g.setFont(juce::FontOptions(6.2f, juce::Font::bold));
    g.drawText("VOICE", voiceLedsRect_.withWidth(36.0f).toNearestInt(), juce::Justification::centredLeft, false);
    const uint32_t foldedVoices = snap_.activeVoices | (snap_.activeVoices >> 8) | (snap_.activeVoices >> 16);
    for (int i = 0; i < 8; ++i) {
        const bool on = (foldedVoices & (1u << i)) != 0;
        const auto p = voiceLedPoint(voiceLedsRect_, i);
        paintLed(g, p, 3.1f, on, juce::Colour(kLedGreen));
    }

    g.setColour(juce::Colour(0xFF070809));
    g.fillRoundedRectangle(scopeRect_, 2.0f);
    g.setColour(juce::Colour(0xFF17323A));
    juce::Path trace;
    const auto plot = scopeRect_.reduced(3.0f, 3.0f);
    for (int i = 0; i < 128; ++i) {
        const float x = plot.getX() + plot.getWidth() * float(i) / 127.0f;
        const float s = std::clamp(snap_.scopeL[size_t(i)], -1.0f, 1.0f);
        const float py = plot.getCentreY() - s * plot.getHeight() * 0.46f;
        if (i == 0) trace.startNewSubPath(x, py);
        else trace.lineTo(x, py);
    }
    g.strokePath(trace, juce::PathStrokeType(1.05f));
    paintModWheel(g);
}

void Sx240Panel::paintEmitters(juce::Graphics& g) const {
    for (int i = 0; i < 42; ++i) {
        const auto& info = kParamCells[i];
        if ((snap_.panel.paramLeds[info.ledByte] & (1u << info.ledBit)) == 0) continue;
        const auto r = paramCellRects_[size_t(i)];
        const auto c = juce::Point<float>(r.getCentreX(), r.getY() + 8.0f);
        g.setColour(paramLedColour(info.ledByte));
        g.fillEllipse(c.x - 2.4f, c.y - 2.4f, 4.8f, 4.8f);
        g.setColour(juce::Colour(0xFFFFF4F0));
        g.fillEllipse(c.x - 1.0f, c.y - 1.0f, 2.0f, 2.0f);
    }

    for (const auto& b : hwButtons_) {
        if (b.ledByte < 0 || b.ledByte >= 8 || b.ledBit < 0) continue;
        if ((snap_.panel.panelLeds[b.ledByte] & (1u << b.ledBit)) == 0) continue;
        const auto slit = juce::Rectangle<float>(b.rect.getCentreX() - 6.0f, b.rect.getY() + 5.2f, 12.0f, 2.8f);
        g.setColour(juce::Colour(0xFFFF2E1C));
        g.fillRoundedRectangle(slit.expanded(0.6f), 0.8f);
        g.setColour(juce::Colour(0xFFFFF0EA));
        g.fillRoundedRectangle(slit.reduced(3.0f, 0.6f), 0.4f);
    }

    if (snap_.memProtectRelease) {
        const auto c = juce::Point<float>(memProtectRect_.getCentreX(), memProtectRect_.getY() + 5.0f);
        g.setColour(juce::Colour(0xFFFF2418));
        g.fillEllipse(c.x - 3.2f, c.y - 3.2f, 6.4f, 6.4f);
        g.setColour(juce::Colour(0xFFFFF1EA));
        g.fillEllipse(c.x - 1.2f, c.y - 1.2f, 2.4f, 2.4f);
    }

    const bool lowerEdit = (snap_.panel.panelLeds[1] & 0x80) != 0;
    VfdDisplay::paint(g, vfdRect_, snap_.panel.vfdHi, snap_.panel.vfdLo, snap_.romsLoaded, lowerEdit, true);

    const uint32_t foldedVoices = snap_.activeVoices | (snap_.activeVoices >> 8) | (snap_.activeVoices >> 16);
    for (int i = 0; i < 8; ++i) {
        if ((foldedVoices & (1u << i)) == 0) continue;
        const auto p = voiceLedPoint(voiceLedsRect_, i);
        g.setColour(juce::Colour(kLedGreen));
        g.fillEllipse(p.x - 2.6f, p.y - 2.6f, 5.2f, 5.2f);
        g.setColour(juce::Colour(0xFFF4FFF6));
        g.fillEllipse(p.x - 1.0f, p.y - 1.0f, 2.0f, 2.0f);
    }

    if (snap_.romsLoaded) {
        g.setColour(juce::Colour(kLedGreen));
        g.fillEllipse(28.0f, utilStripY() + 12.0f, 7.0f, 7.0f);
    }
}

void Sx240Panel::addEmissiveBloom(juce::Image& frame) {
    // The glow is soft, so half the logical size is enough at any display scale.
    const int bw = std::max(1, kLogicalW / 2);
    const int bh = std::max(1, currentLogicalH() / 2);
    if (bloomSrc_.getWidth() != bw || bloomSrc_.getHeight() != bh) {
        bloomSrc_ = juce::Image(juce::Image::ARGB, bw, bh, true, juce::SoftwareImageType());
        bloomTmp_ = juce::Image(juce::Image::ARGB, bw, bh, true, juce::SoftwareImageType());
    }
    struct BloomPass { int radius; float gain; };
    constexpr BloomPass passes[] = { { 2, 0.28f }, { 1, 0.62f } };
    for (const auto& pass : passes) {
        bloomSrc_.clear(bloomSrc_.getBounds(), juce::Colours::black);
        {
            juce::Graphics emitters(bloomSrc_);
            emitters.addTransform(juce::AffineTransform::scale(0.5f));
            paintEmitters(emitters);
        }
        blurAxis(bloomSrc_, bloomTmp_, pass.radius, true);
        blurAxis(bloomTmp_, bloomSrc_, pass.radius, false);
        blurAxis(bloomSrc_, bloomTmp_, pass.radius, true);
        blurAxis(bloomTmp_, bloomSrc_, pass.radius, false);
        compositeBloom(frame, bloomSrc_, pass.gain);
    }
}

void Sx240Panel::paint(juce::Graphics& windowG) {
    const int lh = currentLogicalH();
    // Paint at device pixels. Stretching a logical-size image drops pixel columns from text.
    const float ds = windowG.getInternalContext().getPhysicalPixelScaleFactor();
    const int fw = std::max(1, juce::roundToInt(float(getWidth()) * ds));
    const int fh = std::max(1, juce::roundToInt(float(getHeight()) * ds));
    // Software images: Direct2D defers Graphics draws until destruction, hiding them from bloom BitmapData.
    if (frameImage_.getWidth() != fw || frameImage_.getHeight() != fh) {
        frameImage_ = juce::Image(juce::Image::ARGB, fw, fh, true, juce::SoftwareImageType());
        frameDirty_ = true;
    }
    // Rescale once per size. Resampling on each repaint is slow at 2x.
    const int sh = juce::roundToInt(float(kLogicalH) * float(fh) / float(lh));
    if (surfaceScaled_.getWidth() != fw || surfaceScaled_.getHeight() != sh)
        surfaceScaled_ = surfaceCache_.rescaled(fw, sh, juce::Graphics::highResamplingQuality);

    if (frameDirty_) {
    {
    juce::Graphics g(frameImage_);
    g.drawImageAt(surfaceScaled_, 0, 0);
    g.addTransform(juce::AffineTransform::scale(float(fw) / float(kLogicalW), float(fh) / float(lh)));

    paintRearLegend(g);
    const auto rule = [&](float y) {
        g.setColour(juce::Colour(0xFF070809));
        g.fillRect(kCheekW, y - 1.0f, float(kLogicalW) - kCheekW * 2.0f, 1.0f);
        g.setColour(juce::Colour(0xFFE8E4DC));
        g.fillRect(kCheekW + 8.0f, y, float(kLogicalW) - kCheekW * 2.0f - 16.0f, 1.5f);
        juce::ColourGradient shade(juce::Colour(0x50000000), 0.0f, y + 2.0f,
                                   juce::Colour(0x00000000), 0.0f, y + 14.0f, false);
        g.setGradientFill(shade);
        g.fillRect(kCheekW, y + 2.0f, float(kLogicalW) - kCheekW * 2.0f, 12.0f);
    };
    rule(18.0f);
    rule(214.0f);

    paintFaderSection(g);
    g.setColour(juce::Colour(kColWhite));
    g.setFont(juce::FontOptions(7.2f, juce::Font::bold));
    g.drawText("PARAMETER CURSOR", 200, 20, 144, 10, juce::Justification::centred, false);
    g.drawText("INCREMENT", int(wheelRect_.getX() - 10.0f), int(wheelRect_.getBottom() + 8.0f),
               int(wheelRect_.getWidth() + 20.0f), 11, juce::Justification::centred, false);
    paintDataWheel(g);
    const bool lowerEdit = (snap_.panel.panelLeds[1] & 0x80) != 0;
    VfdDisplay::paint(g, vfdRect_, snap_.panel.vfdHi, snap_.panel.vfdLo, snap_.romsLoaded, lowerEdit, false);
    paintParameterMatrix(g);
    paintSx240Logo(g, sxLogoRect_);
    paintPitchBender(g);
    paintMemProtectSwitch(g);

    if (hwButtons_.size() >= 38) {
        const juce::Colour ink(0xFF16181C);
        const auto span = [&](int a, int b) {
            auto r = hwButtons_[size_t(a)].rect;
            for (int i = a + 1; i <= b; ++i)
                r = r.getUnion(hwButtons_[size_t(i)].rect);
            return r;
        };
        const auto above = [](juce::Rectangle<float> u) {
            return juce::Rectangle<float>(u.getX() - 1.0f, u.getY() - 13.0f, u.getWidth() + 2.0f, 10.0f);
        };
        const auto below = [](juce::Rectangle<float> u) {
            return juce::Rectangle<float>(u.getX() - 1.0f, u.getBottom() + 21.0f, u.getWidth() + 2.0f, 9.0f);
        };
        fillInkBar(g, above(span(5, 6)), "KEY MODE", juce::Colour(kColGold), ink);
        fillInkBar(g, above(span(7, 8)), "LOWER", juce::Colour(kColCyan), ink);
        fillInkBar(g, above(span(9, 11)), "UPPER", juce::Colour(kColGold), ink);
        fillInkBar(g, above(span(12, 17)), "BANK", juce::Colour(kColCyan), ink);
        fillInkBar(g, below(span(18, 23)), "SEQUENCER", juce::Colour(kColCyan), ink);
        fillInkBar(g, below(span(24, 31)), "TONE/SEQ. MEMORY", juce::Colour(kColGold), ink);
        fillInkBar(g, below(span(32, 33)), "LFO", juce::Colour(kColGold), ink);
    }

    for (int i = 0; i < int(hwButtons_.size()); ++i)
        paintHwButton(g, hwButtons_[size_t(i)], activeHwBtn_ == i, hoverHwBtn_ == i);

    if (keyboardVisible_) {
        g.setColour(juce::Colour(0xFFD9D3C6));
        g.fillRect(kCheekW + 8.0f, namingStripRect_.getY() - 3.0f, float(kLogicalW) - kCheekW * 2.0f - 16.0f, 1.1f);
        paintNamingStrip(g);
        paintKeyboard(g);
    }
    paintUtilityStrip(g);
    }
    addEmissiveBloom(frameImage_);
    frameDirty_ = false;
    hasPaintedOnce_ = true;
    }

    windowG.setImageResamplingQuality(juce::Graphics::lowResamplingQuality);
    windowG.drawImageTransformed(frameImage_, juce::AffineTransform::scale(1.0f / ds));
}

int Sx240Panel::hitTestHwButton(juce::Point<float> p) const {
    for (int i = 0; i < int(hwButtons_.size()); ++i) {
        if (!keyboardVisible_ && hwButtons_[size_t(i)].rect.getY() >= float(kNoKbH)) continue;
        if (hwButtons_[size_t(i)].rect.expanded(2.0f).contains(p)) return i;
    }
    return -1;
}

int Sx240Panel::hitTestUtilButton(juce::Point<float> p) const {
    for (int i = 0; i < int(utilButtons_.size()); ++i) {
        if (utilButtons_[size_t(i)].rect.contains(p)) return i;
    }
    return -1;
}

int Sx240Panel::hitTestParamCell(juce::Point<float> p) const {
    for (int i = 0; i < 42; ++i) {
        if (paramCellRects_[size_t(i)].contains(p)) return i;
    }
    return -1;
}

int Sx240Panel::hitTestKey(juce::Point<float> p) const {
    if (!keyboardVisible_) return -1;
    const auto kb = keyboardRect_;
    if (!kb.contains(p)) return -1;
    const float whiteW = kb.getWidth() / 36.0f;
    const float keyY = kb.getY() + 5.0f;
    const float blackH = (kb.getHeight() - 5.0f) * 0.62f;
    const float blackW = whiteW * 0.58f;
    if (p.y <= keyY + blackH) {
        int wIdx = 0;
        for (int k = 0; k < 61; ++k) {
            if (!isBlackKeyInOctave(k % 12)) { ++wIdx; continue; }
            const float x = kb.getX() + float(wIdx) * whiteW - blackW * 0.5f;
            if (p.x >= x && p.x <= x + blackW) return k;
        }
    }
    const int targetWhite = std::clamp(int((p.x - kb.getX()) / whiteW), 0, 35);
    int wIdx = 0;
    for (int k = 0; k < 61; ++k) {
        if (isBlackKeyInOctave(k % 12)) continue;
        if (wIdx == targetWhite) return k;
        ++wIdx;
    }
    return -1;
}

void Sx240Panel::mouseDown(const juce::MouseEvent& e) {
    const auto p = toLogical(e.position);
    const bool contextClick = e.mods.isPopupMenu() || e.mods.isAltDown();

    if (volSliderRect_.expanded(6.0f).contains(p)) {
        if (contextClick) {
            proc_.midiCc().showMenu("master_vol", *this, logicalToScreenRect(volSliderRect_));
            return;
        }
        draggingVol_ = true;
        beginGestureFor("master_vol");
        sliderDragNorm_ = verticalSliderNorm(volSliderRect_, p.y);
        sliderDragLastY_ = p.y;
        proc_.uiSetMasterVolume(sliderDragNorm_ * 1.25f);
        return;
    }
    if (lowerSliderRect_.expanded(6.0f).contains(p)) {
        if (contextClick) {
            proc_.midiCc().showMenu("lower_vol", *this, logicalToScreenRect(lowerSliderRect_));
            return;
        }
        draggingLowerVol_ = true;
        beginGestureFor("lower_vol");
        sliderDragNorm_ = verticalSliderNorm(lowerSliderRect_, p.y);
        sliderDragLastY_ = p.y;
        proc_.uiSetLowerVolume(sliderDragNorm_);
        return;
    }
    if (contextClick) {
        if (const int pc = hitTestParamCell(p); pc >= 0 && kParamCells[pc].paramId != nullptr)
            proc_.midiCc().showMenu(kParamCells[pc].paramId, *this, logicalToScreenRect(paramCellRects_[size_t(pc)]));
        return;
    }

    if (const int u = hitTestUtilButton(p); u >= 0) {
        handleUtilAction(utilButtons_[size_t(u)].id);
        return;
    }
    if (vfdRect_.contains(p)) {
        showPatchPopupMenu();
        return;
    }
    if (memProtectRect_.contains(p)) {
        proc_.uiSetMemoryProtectRelease(!snap_.memProtectRelease);
        return;
    }
    if (wheelRect_.expanded(6.0f).contains(p)) {
        draggingWheel_ = true;
        wheelDragAccum_ = 0.0f;
        lastDragY_ = p.y;
        return;
    }
    if (benderRect_.expanded(4.0f).contains(p)) {
        draggingBender_ = true;
        proc_.uiSetPitchBendLever(benderLeverNorm(benderRect_, p.x));
        return;
    }
    if (modWheelRect_.expanded(4.0f).contains(p)) {
        draggingMod_ = true;
        sliderDragNorm_ = modWheelNorm(modWheelRect_, p.y);
        sliderDragLastY_ = p.y;
        proc_.uiSetModWheel(sliderDragNorm_);
        return;
    }
    if (const int hb = hitTestHwButton(p); hb >= 0) {
        activeHwBtn_ = hb;
        const auto& btn = hwButtons_[size_t(hb)];
        // Guarantee >= 40 ms switch scan dwell for quick clicks while keeping holds active until mouseUp.
        proc_.uiPressPanelButton(btn.row, btn.bit, 40);
        proc_.uiSetPanelButton(btn.row, btn.bit, true);
        markFrameDirty();
        return;
    }
    if (const int pc = hitTestParamCell(p); pc >= 0) {
        proc_.uiSelectParamMatrixCell(pc);
        return;
    }
    if (const int k = hitTestKey(p); k >= 0) {
        mouseKeyDown_ = k;
        proc_.uiSetKey(k, true);
    }
}

void Sx240Panel::mouseDrag(const juce::MouseEvent& e) {
    const auto p = toLogical(e.position);
    if (draggingVol_) {
        if (e.mods.isShiftDown()) {
            const float dy = sliderDragLastY_ - p.y;
            sliderDragNorm_ = std::clamp(sliderDragNorm_ + (dy / std::max(1.0f, volSliderRect_.getHeight())) * 0.25f, 0.0f, 1.0f);
        } else {
            sliderDragNorm_ = verticalSliderNorm(volSliderRect_, p.y);
        }
        sliderDragLastY_ = p.y;
        proc_.uiSetMasterVolume(sliderDragNorm_ * 1.25f);
        return;
    }
    if (draggingLowerVol_) {
        if (e.mods.isShiftDown()) {
            const float dy = sliderDragLastY_ - p.y;
            sliderDragNorm_ = std::clamp(sliderDragNorm_ + (dy / std::max(1.0f, lowerSliderRect_.getHeight())) * 0.25f, 0.0f, 1.0f);
        } else {
            sliderDragNorm_ = verticalSliderNorm(lowerSliderRect_, p.y);
        }
        sliderDragLastY_ = p.y;
        proc_.uiSetLowerVolume(sliderDragNorm_);
        return;
    }
    if (draggingWheel_) {
        const float dy = lastDragY_ - p.y;
        lastDragY_ = p.y;
        wheelDragAccum_ += dy;
        const float pxPerDetent = e.mods.isShiftDown() ? 16.5f : 5.5f;
        const int steps = int(wheelDragAccum_ / pxPerDetent);
        if (steps != 0) {
            wheelDragAccum_ -= float(steps) * pxPerDetent;
            wheelAngle_ += float(steps) * 0.24f;
            proc_.uiQueueWheel(steps);
            markFrameDirty();
        }
        return;
    }
    if (draggingBender_) {
        proc_.uiSetPitchBendLever(benderLeverNorm(benderRect_, p.x));
        return;
    }
    if (draggingMod_) {
        if (e.mods.isShiftDown()) {
            const float dy = sliderDragLastY_ - p.y;
            sliderDragNorm_ = std::clamp(sliderDragNorm_ + (dy / std::max(1.0f, modWheelRect_.getHeight())) * 0.25f, 0.0f, 1.0f);
        } else {
            sliderDragNorm_ = modWheelNorm(modWheelRect_, p.y);
        }
        sliderDragLastY_ = p.y;
        proc_.uiSetModWheel(sliderDragNorm_);
        return;
    }
    if (mouseKeyDown_ >= 0) {
        const int k = hitTestKey(p);
        if (k < 0) {
            proc_.uiSetKey(mouseKeyDown_, false);
            mouseKeyDown_ = -1;
            return;
        }
        if (k != mouseKeyDown_) {
            proc_.uiSetKey(mouseKeyDown_, false);
            mouseKeyDown_ = k;
            proc_.uiSetKey(mouseKeyDown_, true);
        }
    }
}

void Sx240Panel::mouseUp(const juce::MouseEvent& e) {
    if (e.mods.isRightButtonDown() && !e.mods.isLeftButtonDown()) return;
    draggingVol_ = false;
    draggingLowerVol_ = false;
    draggingWheel_ = false;
    draggingMod_ = false;
    endGesture();
    if (draggingBender_) {
        draggingBender_ = false;
        proc_.uiSetPitchBendLever(0.0f);
    }
    if (activeHwBtn_ >= 0) {
        proc_.uiSetPanelButton(hwButtons_[size_t(activeHwBtn_)].row, hwButtons_[size_t(activeHwBtn_)].bit, false);
        activeHwBtn_ = -1;
        markFrameDirty();
    }
    if (mouseKeyDown_ >= 0) {
        proc_.uiSetKey(mouseKeyDown_, false);
        mouseKeyDown_ = -1;
    }
}

void Sx240Panel::mouseDoubleClick(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu() || e.mods.isAltDown()) return;
    const auto p = toLogical(e.position);
    if (modWheelRect_.expanded(4.0f).contains(p)) {
        draggingMod_ = false;
        proc_.uiSetModWheel(0.0f);
        return;
    }
    if (volSliderRect_.expanded(6.0f).contains(p)) {
        draggingVol_ = false;
        beginGestureFor("master_vol");
        proc_.uiSetMasterVolume(0.85f);
        endGesture();
        return;
    }
    if (lowerSliderRect_.expanded(6.0f).contains(p)) {
        draggingLowerVol_ = false;
        beginGestureFor("lower_vol");
        proc_.uiSetLowerVolume(0.35f);
        endGesture();
    }
}

void Sx240Panel::mouseMove(const juce::MouseEvent& e) {
    const auto p = toLogical(e.position);
    const int nh = hitTestHwButton(p);
    const int nu = hitTestUtilButton(p);
    const int np = hitTestParamCell(p);
    if (nh != hoverHwBtn_ || nu != hoverUtilBtn_ || np != hoverParamCell_) {
        hoverHwBtn_ = nh;
        hoverUtilBtn_ = nu;
        hoverParamCell_ = np;
        markFrameDirty();
    }
    auto emitHover = [this](const juce::String& name, const juce::String& val,
                            int cc, bool locked, bool learning, const juce::String& desc) {
        if (onHoverInfo)
            onHoverInfo(name, val, cc, locked, learning, desc);
        if (name.isEmpty()) {
            setTooltip({});
            return;
        }
        juce::String tip = name;
        if (val.isNotEmpty()) tip += ": " + val;
        if (cc >= 0) tip += " [CC " + juce::String(cc) + "]";
        if (desc.isNotEmpty()) tip += " — " + desc;
        setTooltip(tip);
    };

    if (volSliderRect_.expanded(6.0f).contains(p)) {
        emitHover("Master Volume", juce::String(juce::roundToInt(snap_.masterVolume * 100.0f)) + "%",
                  proc_.midiCc().assignment("master_vol"), proc_.midiCc().isLocked("master_vol"),
                  proc_.midiCc().isLearning("master_vol"), "Drag to adjust, Shift=fine, double-click=reset, right-click=Lock/CC");
        return;
    }
    if (lowerSliderRect_.expanded(6.0f).contains(p)) {
        emitHover("Lower Volume", juce::String(juce::roundToInt(snap_.lowerVolume * 100.0f)) + "%",
                  proc_.midiCc().assignment("lower_vol"), proc_.midiCc().isLocked("lower_vol"),
                  proc_.midiCc().isLearning("lower_vol"), "Lower layer output balance (double-click=reset, right-click=Lock/CC)");
        return;
    }
    if (wheelRect_.expanded(6.0f).contains(p)) {
        emitHover("Increment Wheel", snap_.vfdAscii, -1, false, false, "Drag or scroll to adjust selected parameter (Shift=fine)");
        return;
    }
    if (np >= 0) {
        if (const char* pid = kParamCells[np].paramId; pid != nullptr) {
            juce::String valStr;
            if (auto* param = proc_.apvts().getParameter(pid))
                valStr = param->getText(param->convertTo0to1(proc_.midiCc().valueFor(pid)), 32);
            emitHover(paramCellName(np), valStr,
                      proc_.midiCc().assignment(pid), proc_.midiCc().isLocked(pid),
                      proc_.midiCc().isLearning(pid), "Click to select, right-click for MIDI Learn / Lock");
            return;
        }
        emitHover("SX-240 Parameter", paramCellName(np), -1, false, false, "Click to select parameter on the front panel");
        return;
    }
    if (nh >= 0) {
        const auto& b = hwButtons_[size_t(nh)];
        emitHover("Panel Switch", switchName(b.label, b.subLabel, nh), -1, false, false, "SX-240 front-panel switch");
        return;
    }
    if (nu >= 0) {
        emitHover("Utility", utilButtons_[size_t(nu)].label, -1, false, false, "SX-240 utility action");
        return;
    }
    if (vfdRect_.contains(p)) {
        emitHover("VFD Display", snap_.vfdAscii, -1, false, false, "Click for patch menu; scroll to increment/decrement");
        return;
    }
    if (memProtectRect_.contains(p)) {
        emitHover("Memory Protect", snap_.memProtectRelease ? "Release (Write Enabled)" : "Protected",
                  -1, false, false, "Click to toggle NVRAM write protect");
        return;
    }
    if (benderRect_.expanded(4.0f).contains(p)) {
        emitHover("Pitch Bender", juce::String(juce::roundToInt(snap_.pitchBendLever * 100.0f)) + "%",
                  -1, false, false, "Drag left/right to bend pitch");
        return;
    }
    if (modWheelRect_.expanded(4.0f).contains(p)) {
        emitHover("Modulation Slider", juce::String(juce::roundToInt(snap_.modWheel * 100.0f)) + "%",
                  1, false, false, "Drag or scroll for LFO modulation (double-click=reset)");
        return;
    }
    emitHover({}, {}, -1, false, false, {});
}

void Sx240Panel::mouseExit(const juce::MouseEvent&) {
    setTooltip({});
    if (onHoverInfo) onHoverInfo({}, {}, -1, false, false, {});
    if (hoverHwBtn_ < 0 && hoverUtilBtn_ < 0 && hoverParamCell_ < 0)
        return;
    hoverHwBtn_ = hoverUtilBtn_ = hoverParamCell_ = -1;
    markFrameDirty();
}

void Sx240Panel::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    if (!scrollWheelEnabled_ || std::fabs(wheel.deltaY) < 1e-4f) return;
    if (draggingVol_ || draggingLowerVol_ || draggingMod_ || draggingWheel_ || draggingBender_) return;
    const auto p = toLogical(e.position);
    const float fineScale = e.mods.isShiftDown() ? 0.25f : 1.0f;
    if (volSliderRect_.expanded(8.0f).contains(p)) {
        beginGestureFor("master_vol");
        proc_.uiSetMasterVolume(std::clamp(snap_.masterVolume + wheel.deltaY * 0.1f * fineScale, 0.0f, 1.25f));
        endGesture();
        return;
    }
    if (lowerSliderRect_.expanded(8.0f).contains(p)) {
        beginGestureFor("lower_vol");
        proc_.uiSetLowerVolume(std::clamp(snap_.lowerVolume + wheel.deltaY * 0.1f * fineScale, 0.0f, 1.0f));
        endGesture();
        return;
    }
    if (modWheelRect_.expanded(6.0f).contains(p)) {
        proc_.uiSetModWheel(std::clamp(snap_.modWheel + wheel.deltaY * 0.12f * fineScale, 0.0f, 1.0f));
        return;
    }
    if (wheelRect_.expanded(16.0f).contains(p) || vfdRect_.contains(p) || matrixAreaRect_.contains(p)) {
        const int dir = (wheel.deltaY > 0.0f) ? 1 : ((wheel.deltaY < 0.0f) ? -1 : 0);
        if (dir != 0) {
            wheelAngle_ += float(dir) * 0.28f;
            proc_.uiQueueWheel(dir);
            markFrameDirty();
        }
    }
}

bool Sx240Panel::keyPressed(const juce::KeyPress&) { return false; }

bool Sx240Panel::keyStateChanged(bool) { return false; }

void Sx240Panel::handleUtilAction(const juce::String& id) {
    if (id == "fw") {
        if (!snap_.hasStockRom) return;
        const auto next = (snap_.firmware == OpenAmSx240Processor::FirmwareVariant::Tauntek)
                        ? OpenAmSx240Processor::FirmwareVariant::Stock
                        : OpenAmSx240Processor::FirmwareVariant::Tauntek;
        proc_.uiSwitchFirmware(next);
        return;
    }
    if (id == "rom") { openRomChooser(); return; }
    if (id == "loadsyx") { openSysexLoadChooser(); return; }
    if (id == "savesyx") { openSysexSaveChooser(); return; }
    if (id == "clksync") { proc_.uiSetHostClockSync(!snap_.hostClockSync); return; }
    if (id == "reboot") { proc_.uiReboot(false); return; }
    if (id == "editor") { if (onToggleParamOverlay) onToggleParamOverlay(); return; }
    if (id == "swap") proc_.swapUpperLower();
}

void Sx240Panel::showPatchPopupMenu() {
    const auto names = proc_.getAllPatchNames();
    juce::PopupMenu menu;
    for (int bank = 0; bank < 6; ++bank) {
        juce::PopupMenu sub;
        const char bChar = char('A' + bank);
        for (int n = 0; n < 8; ++n) {
            const int p = bank * 8 + n;
            sub.addItem(p + 1, juce::String::formatted("%c-%d  ", bChar, n + 1) + juce::String(names[size_t(p)]));
        }
        menu.addSubMenu(juce::String("Bank ") + bChar, sub);
    }
    auto opts = juce::PopupMenu::Options()
                    .withTargetComponent(this)
                    .withTargetScreenArea(logicalToScreenRect(vfdRect_));
    menu.showMenuAsync(opts,
                       [safe = juce::Component::SafePointer<Sx240Panel>(this)](int chosen) {
                           if (safe != nullptr && chosen >= 1 && chosen <= 48)
                               safe->proc_.uiSelectProgram(chosen - 1);
                       });
}

void Sx240Panel::openRomChooser() {
    fileChooser_ = std::make_unique<juce::FileChooser>(
        "Select SX-240 Master (16KB) or Slave (8KB) EPROM Binary",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("Downloads"),
        "*.bin;*.rom");
    fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [safe = juce::Component::SafePointer<Sx240Panel>(this)](const juce::FileChooser& fc) {
                                  if (safe == nullptr) return;
                                  const auto f = fc.getResult();
                                  if (!f.existsAsFile()) return;
                                  const auto sz = f.getSize();
                                  if (sz == 8192) {
                                      safe->proc_.loadRomsFromFiles({}, f, false);
                                      return;
                                  }
                                  if (sz == 16384 || sz == 32768) {
                                      const bool looksStock = f.getFileName().containsIgnoreCase("stock")
                                                           || f.getFileName().containsIgnoreCase("Binary");
                                      safe->proc_.loadRomsFromFiles(f, {}, looksStock);
                                  }
                              });
}

void Sx240Panel::openSysexLoadChooser() {
    fileChooser_ = std::make_unique<juce::FileChooser>(
        "Load SX-240 SysEx Patch / Sequence Dump (.syx)",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
        "*.syx");
    fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [safe = juce::Component::SafePointer<Sx240Panel>(this)](const juce::FileChooser& fc) {
                                  if (safe == nullptr) return;
                                  const auto f = fc.getResult();
                                  if (f.existsAsFile()) safe->proc_.loadSysexFile(f);
                              });
}

void Sx240Panel::openSysexSaveChooser() {
    fileChooser_ = std::make_unique<juce::FileChooser>(
        "Export All 48 Patches to SX-240 SysEx (.syx)",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("sx240_bank.syx"),
        "*.syx");
    fileChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                              [safe = juce::Component::SafePointer<Sx240Panel>(this)](const juce::FileChooser& fc) {
                                  if (safe == nullptr) return;
                                  const auto f = fc.getResult();
                                  if (f != juce::File{}) safe->proc_.savePatchesSysexFile(f);
                              });
}

juce::String Sx240Panel::runGeometrySelfTest() {
    juce::String fail;
    const auto bad = [&](bool ok, const char* msg) {
        if (ok) return;
        if (fail.isNotEmpty()) fail << "; ";
        fail << msg;
    };

    bad(getWidth() >= kLogicalW - 2 && getHeight() >= currentLogicalH() - 2, "panel is not at logical size");
    bad(hwButtons_.size() == 38, "expected 38 hardware buttons");
    bad(utilButtons_.size() == 8, "expected 8 utility buttons");
    bad(matrixAreaRect_.getX() + 4.0f >= vfdRect_.getRight(), "matrix overlaps the display");
    bad(benderRect_.getRight() + 4.0f < hwButtons_[5].rect.getX(), "bender overlaps key mode");

    bool lowButton = false;
    bool cellHitButton = false;
    bool unisonOverlap = unisonRect_.intersects(vfdRect_)
                      || unisonRect_.intersects(wheelRect_)
                      || unisonRect_.intersects(sxLogoRect_)
                      || unisonRect_.getBottom() > 212.5f;
    for (const auto& cell : paramCellRects_) {
        if (unisonRect_.intersects(cell.expanded(2.0f))) unisonOverlap = true;
    }
    for (const auto& b : hwButtons_) {
        if (b.rect.getBottom() > namingStripRect_.getY() - 18.0f) lowButton = true;
        if (unisonRect_.intersects(b.rect.expanded(2.0f))) unisonOverlap = true;
        for (const auto& cell : paramCellRects_) {
            if (b.rect.intersects(cell)) cellHitButton = true;
        }
    }
    bad(!lowButton, "a hardware button falls into the naming strip");
    bad(!cellHitButton, "a parameter cell overlaps a button");
    bad(!unisonOverlap, "unison strip overlaps another control or rule");

    const float uy = utilStripY();
    bool utilOut = false;
    for (const auto& b : utilButtons_) {
        if (b.rect.getY() < uy || b.rect.getBottom() > uy + float(kUtilH) + 0.5f) utilOut = true;
    }
    bad(!utilOut, "a utility button sits outside the strip");
    bad(modWheelRect_.getBottom() <= uy + float(kUtilH) + 0.5f, "mod slider is outside the strip");

    const auto bank = hwButtons_[12].rect.getCentre();
    bad(hitTestHwButton(bank) == 12, "bank A hit target");
    bad(hitTestParamCell(paramCellRects_[11].getCentre()) == 11, "cutoff cell hit target");
    bad(hitTestUtilButton(utilButtons_[0].rect.getCentre()) == 0, "utility hit target");
    bad(volSliderRect_.contains(volSliderRect_.getCentre()), "volume track");
    bad(wheelRect_.contains(wheelRect_.getCentre()), "increment wheel");

    const float whiteW = keyboardRect_.getWidth() / 36.0f;
    const auto keyPt = juce::Point<float>(keyboardRect_.getX() + whiteW * 0.5f, keyboardRect_.getBottom() - 24.0f);
    bad(hitTestKey(keyPt) == 0, "key 0 hit target");

    juce::StringArray names;
    for (int i = 0; i < 42; ++i) names.addIfNotAlreadyThere(paramCellName(i));
    for (size_t i = 0; i < hwButtons_.size(); ++i)
        names.addIfNotAlreadyThere(switchName(hwButtons_[i].label, hwButtons_[i].subLabel, int(i)));
    bad(names.size() == 42 + int(hwButtons_.size()), "two controls share a hover name");
    bool legendOffKey = false;
    for (int k = 0; k < 61; ++k)
        if (hitTestKey({ keyCentreX(keyboardRect_, k), keyboardRect_.getY() + 20.0f }) != k) legendOffKey = true;
    bad(!legendOffKey, "a naming legend is not over the key that enters it");

    const auto modPt = juce::Point<float>(modWheelRect_.getCentreX(), modWheelRect_.getY() + 3.0f);
    bad(hitTestUtilButton(modPt) < 0, "mod slider overlaps a utility button");

    const auto eventAt = [this](juce::Point<float> logical, bool dragged) {
        const juce::Point<float> comp(logical.x * float(getWidth()) / float(kLogicalW),
                                      logical.y * float(getHeight()) / float(std::max(1, currentLogicalH())));
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                                comp, juce::ModifierKeys(),
                                juce::MouseInputSource::defaultPressure,
                                juce::MouseInputSource::defaultOrientation,
                                juce::MouseInputSource::defaultRotation,
                                juce::MouseInputSource::defaultTiltX,
                                juce::MouseInputSource::defaultTiltY,
                                this, this, now, comp, now, 1, dragged);
    };
    const auto pump = [this]() {
        juce::AudioBuffer<float> buf(2, 64);
        juce::MidiBuffer midi;
        proc_.processBlock(buf, midi);
        refreshSnapshot();
    };

    const float volBefore = proc_.apvts().getRawParameterValue("master_vol")->load();
    const auto volHigh = juce::Point<float>(volSliderRect_.getCentreX(), volSliderRect_.getY() + 12.0f);
    const auto volLow = juce::Point<float>(volSliderRect_.getCentreX(), volSliderRect_.getBottom() - 12.0f);
    mouseDown(eventAt(volBefore > 0.7f ? volLow : volHigh, false));
    const float volAfter = proc_.apvts().getRawParameterValue("master_vol")->load();
    bad(std::abs(volAfter - volBefore) > 0.15f, "volume drag did not move master_vol");
    mouseUp(eventAt(volHigh, true));

    mouseDown(eventAt(keyPt, false));
    pump();
    bad(snap_.keysDown[0], "key 0 did not register");
    mouseUp(eventAt(keyPt, false));
    pump();
    bad(!snap_.keysDown[0], "key 0 stayed down");

    mouseDown(eventAt(modPt, false));
    pump();
    bad(snap_.modWheel > 0.45f, "mod slider did not move");
    mouseUp(eventAt(modPt, true));
    proc_.uiSetModWheel(0.0f);
    pump();

    const auto bendPt = juce::Point<float>(benderRect_.getRight() - 8.0f, benderRect_.getCentreY());
    mouseDown(eventAt(bendPt, false));
    pump();
    bad(snap_.pitchBendLever > 0.35f, "bender did not move");
    mouseUp(eventAt(bendPt, true));
    pump();
    bad(std::abs(snap_.pitchBendLever) < 0.08f, "bender did not spring home");

    proc_.uiSetMasterVolume(volBefore);
    proc_.uiSetKey(0, false);
    proc_.uiSetModWheel(0.0f);
    proc_.uiSetPitchBendLever(0.0f);
    pump();
    return fail;
}

} // namespace sx240ui
