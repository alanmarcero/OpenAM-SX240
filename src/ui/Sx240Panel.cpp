#include "Sx240Panel.h"
#include <algorithm>
#include <cmath>

namespace sx240ui {

namespace {

constexpr uint32_t kColWhite = 0xFFDCE2E8;
constexpr uint32_t kColCyan  = 0xFF1EC0DA;
constexpr uint32_t kColGold  = 0xFFE5BC38;

constexpr uint32_t kLedRed    = 0xFFFF3626;
constexpr uint32_t kLedGreen  = 0xFF34E870;
constexpr uint32_t kLedYellow = 0xFFFFD238;

constexpr float kCheekW = 32.0f;
constexpr float kInnerL = kCheekW;
constexpr float kInnerR = float(Sx240Panel::kLogicalW) - kCheekW;

struct ParamCellInfo {
    const char* line1;
    const char* line2;
    uint8_t ledByte; // 1..6 in panel_.paramLeds[]
    uint8_t ledBit;  // 0..7
    bool cyanFrame;
    uint8_t iconKind; // 0=text, 1=sawtooth, 2=pulse
};

// Exact 42-parameter Kawai SX-240 matrix (Master ROM 0x22FC & 0x2060..0x22DF)
constexpr ParamCellInfo kParamCells[42] = {
    // ROW 0 (Top row, cols 0..20)
    { "CHORD",  "MEMORY", 6, 7, false, 0 }, // 0  (0x86)
    { "KYBD",   "ASSIGN", 5, 7, false, 0 }, // 1  (0x85)
    { "PORTA",  "SPEED",  1, 7, false, 0 }, // 2  (0x81)
    { "SAW",    "",       6, 6, true,  1 }, // 3  (0x76)
    { "PULSE",  "",       5, 6, true,  2 }, // 4  (0x75)
    { "PW/PWM", "",       1, 6, true,  0 }, // 5  (0x71)
    { "SUB",    "OSC",    6, 5, true,  0 }, // 6  (0x66)
    { "COARSE", "",       1, 4, true,  0 }, // 7  (0x51)
    { "FINE",   "",       1, 5, true,  0 }, // 8  (0x61)
    { "LEVEL",  "NOISE",  1, 3, true,  0 }, // 9  (0x41)
    { "BRASS",  "",       6, 4, true,  0 }, // 10 (0x56)
    { "CUTOFF", "",       1, 2, false, 0 }, // 11 (0x31)
    { "RESO",   "",       1, 1, false, 0 }, // 12 (0x21)
    { "EG",     "",       1, 0, false, 0 }, // 13 (0x11)
    { "KCV",    "",       2, 7, false, 0 }, // 14 (0x82)
    { "LFO",    "",       2, 6, false, 0 }, // 15 (0x72)
    { "BENDER", "",       2, 5, false, 0 }, // 16 (0x62)
    { "LFO",    "",       2, 4, true,  0 }, // 17 (0x52)
    { "EG",     "",       2, 3, true,  0 }, // 18 (0x42)
    { "HPF",    "",       2, 2, false, 0 }, // 19 (0x32)
    { "ENSEM",  "",       6, 3, false, 0 }, // 20 (0x46)

    // ROW 1 (Bottom row, cols 0..20)
    { "SPLIT",  "ASSIGN", 5, 5, false, 0 }, // 21 (0x65)
    { "BEAT",   "",       5, 4, false, 0 }, // 22 (0x55)
    { "TEMPO",  "",       3, 7, false, 0 }, // 23 (0x83)
    { "RANGE",  "",       5, 3, true,  0 }, // 24 (0x45)
    { "LFO",    "",       3, 6, true,  0 }, // 25 (0x73)
    { "AUTO",   "BEND",   3, 5, true,  0 }, // 26 (0x63)
    { "BENDER", "",       3, 4, true,  0 }, // 27 (0x53)
    { "DCO 2",  "ON/OFF", 6, 2, true,  0 }, // 28 (0x36)
    { "SPEED",  "",       3, 3, false, 0 }, // 29 (0x43)
    { "DELAY",  "",       3, 2, false, 0 }, // 30 (0x33)
    { "WAVE",   "FORM",   5, 2, false, 0 }, // 31 (0x35)
    { "REVERSE","",       6, 1, false, 0 }, // 32 (0x26)
    { "ATTACK", "",       3, 1, false, 0 }, // 33 (0x23)
    { "DECAY",  "",       3, 0, false, 0 }, // 34 (0x13)
    { "SUSTAIN","",       4, 7, false, 0 }, // 35 (0x84)
    { "RELEASE","",       4, 6, false, 0 }, // 36 (0x74)
    { "LFO",    "TRIG",   6, 0, false, 0 }, // 37 (0x16)
    { "ATTACK", "",       4, 5, true,  0 }, // 38 (0x64)
    { "DECAY",  "",       4, 4, true,  0 }, // 39 (0x54)
    { "SUSTAIN","",       4, 3, true,  0 }, // 40 (0x44)
    { "RELEASE","",       4, 2, true,  0 }  // 41 (0x34)
};

juce::Colour paramLedColour(uint8_t ledByte) {
    if (ledByte == 6) return juce::Colour(kLedGreen);
    if (ledByte == 5) return juce::Colour(kLedYellow);
    return juce::Colour(kLedRed);
}

bool isBlackKeyInOctave(int noteInOct) {
    return noteInOct == 1 || noteInOct == 3 || noteInOct == 6 || noteInOct == 8 || noteInOct == 10;
}

uint32_t hash2d(int x, int y) {
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

void drawSignalArrow(juce::Graphics& g, float cx, float cy, float size, juce::Colour col) {
    juce::Path tri;
    tri.addTriangle(cx - size * 0.45f, cy - size * 0.6f,
                    cx - size * 0.45f, cy + size * 0.6f,
                    cx + size * 0.65f, cy);
    g.setColour(col);
    g.fillPath(tri);
}

void drawSectionBanner(juce::Graphics& g, juce::Rectangle<float> r, const char* text,
                       juce::Colour barCol, juce::Colour textCol) {
    g.setColour(barCol);
    g.fillRoundedRectangle(r, 1.5f);
    g.setColour(textCol);
    g.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    g.drawText(text, r.toNearestInt(), juce::Justification::centred, false);
}

float verticalSliderNorm(juce::Rectangle<float> track, float y) {
    return std::clamp((track.getBottom() - 10.0f - y) / std::max(1.0f, track.getHeight() - 20.0f), 0.0f, 1.0f);
}

float benderLeverNorm(juce::Rectangle<float> rect, float x) {
    return std::clamp((x - rect.getCentreX()) / (rect.getWidth() * 0.36f), -1.0f, 1.0f);
}

float modWheelNorm(juce::Rectangle<float> rect, float y) {
    const float slotTop = rect.getY() + 8.0f;
    const float slotBot = rect.getBottom() - 22.0f;
    return std::clamp((slotBot - y) / std::max(1.0f, slotBot - slotTop), 0.0f, 1.0f);
}

} // namespace

Sx240Panel::Sx240Panel(OpenAmSx240Processor& proc) : proc_(proc) {
    setWantsKeyboardFocus(false);
    buildGeometry();
    buildSurfaceCache();
    refreshSnapshot();
    startTimerHz(30);
}

Sx240Panel::~Sx240Panel() {
    stopTimer();
    endGesture();
}

void Sx240Panel::beginGestureFor(const char* paramId) {
    endGesture();
    if (auto* p = proc_.apvts().getParameter(paramId)) {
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
    if (snapshotOverride_.has_value()) {
        snap_ = *snapshotOverride_;
        return;
    }
    snap_ = proc_.getUiSnapshot();
}

void Sx240Panel::setSnapshotOverride(std::optional<OpenAmSx240Processor::UiSnapshot> snap) {
    snapshotOverride_ = std::move(snap);
    refreshSnapshot();
    repaint();
}

void Sx240Panel::timerCallback() {
    refreshSnapshot();
    repaint();
}

void Sx240Panel::buildSurfaceCache() {
    surfaceCache_ = juce::Image(juce::Image::ARGB, kLogicalW, kLogicalH, true);
    juce::Image::BitmapData bd(surfaceCache_, juce::Image::BitmapData::writeOnly);
    const auto clamp8 = [](float v) {
        return uint8_t(std::clamp(int(std::lround(v)), 0, 255));
    };

    for (int y = 0; y < kLogicalH; ++y) {
        const float ny = float(y) / float(kLogicalH);
        const float topLight = std::max(0.0f, 1.0f - ny * 1.45f) * 14.0f;

        for (int x = 0; x < kLogicalW; ++x) {
            const bool isLeftCheek = x < int(kCheekW);
            const bool isRightCheek = x >= int(kInnerR);

            if (isLeftCheek || isRightCheek) {
                // Warm satin brushed metallic bronze / champagne-walnut side cheeks
                const float localX = isLeftCheek ? (float(x) / kCheekW)
                                                 : (float(kLogicalW - 1 - x) / kCheekW);
                const float bevel = std::sin(localX * 3.14159f);
                const float innerEdge = (localX > 0.84f) ? (1.0f - (localX - 0.84f) / 0.16f) : 1.0f;
                const float outerBevel = (localX < 0.12f) ? (0.72f + 0.28f * (localX / 0.12f)) : 1.0f;
                const float grainStreak = float((hash2d(x * 3, y / 18) & 0xFF)) / 255.0f - 0.5f;
                const float fineNoise = float((hash2d(x, y) & 0xFF)) / 255.0f - 0.5f;
                const float vGrad = 1.0f - 0.18f * ny;
                const float shade = (0.74f + 0.26f * bevel) * innerEdge * outerBevel * vGrad;
                const float gAmt = grainStreak * 11.0f + fineNoise * 3.5f;

                const uint8_t r = clamp8(136.0f * shade + gAmt + topLight * 0.55f);
                const uint8_t g = clamp8(104.0f * shade + gAmt * 0.82f + topLight * 0.42f);
                const uint8_t b = clamp8(76.0f * shade + gAmt * 0.65f + topLight * 0.28f);
                bd.setPixelColour(x, y, juce::Colour::fromRGB(r, g, b));
                continue;
            }

            // Matte charcoal-slate powder-coated steel faceplate with subtle directional sheen
            const float nx = (float(x) - kInnerL) / (kInnerR - kInnerL);
            const float diagSheen = std::max(0.0f, 1.0f - std::hypot(nx - 0.28f, ny - 0.16f) * 1.15f) * 11.0f;
            const float microGrain = (float(hash2d(x, y) & 0xFF) / 255.0f - 0.5f) * 5.2f;
            const float base = (y < 40) ? (22.0f + (1.0f - float(y) / 40.0f) * 9.0f)
                                        : (29.0f - ny * 7.5f + diagSheen);
            const uint8_t r = clamp8(base + microGrain);
            const uint8_t g = clamp8(base + 3.0f + microGrain);
            const uint8_t b = clamp8(base + 5.5f + microGrain);
            bd.setPixelColour(x, y, juce::Colour::fromRGB(r, g, b));
        }
    }

    // Subtle chassis seam grooves & inner bevels next to the bronze cheeks
    juce::Graphics g(surfaceCache_);
    g.setColour(juce::Colour(0xCC06080A));
    g.fillRect(kInnerL, 0.0f, 2.5f, float(kLogicalH));
    g.fillRect(kInnerR - 2.5f, 0.0f, 2.5f, float(kLogicalH));
    g.setColour(juce::Colour(0x28FFFFFF));
    g.drawVerticalLine(int(kCheekW) - 1, 0.0f, float(kLogicalH));
    g.drawVerticalLine(int(kInnerR), 0.0f, float(kLogicalH));
}

void Sx240Panel::buildGeometry() {
    hwButtons_.clear();
    utilButtons_.clear();

    topBarRect_ = { kInnerL, 0.0f, kInnerR - kInnerL, 40.0f };

    // Top VSTi studio bar pills (cleanly spaced x=228..809, leaving x=816..944 for status text)
    utilButtons_.push_back({ "fw",      "TAUNTEK OS", { 228.0f, 9.0f, 84.0f, 22.0f } });
    utilButtons_.push_back({ "rom",     "LOAD ROM",   { 317.0f, 9.0f, 70.0f, 22.0f } });
    utilButtons_.push_back({ "loadsyx", "LOAD .SYX",  { 392.0f, 9.0f, 70.0f, 22.0f } });
    utilButtons_.push_back({ "savesyx", "SAVE .SYX",  { 467.0f, 9.0f, 70.0f, 22.0f } });
    utilButtons_.push_back({ "clksync", "CLKI SYNC",  { 542.0f, 9.0f, 72.0f, 22.0f } });
    utilButtons_.push_back({ "reboot",  "REBOOT",     { 619.0f, 9.0f, 58.0f, 22.0f } });
    utilButtons_.push_back({ "editor",  "PARAMS",     { 682.0f, 9.0f, 64.0f, 22.0f } });
    utilButtons_.push_back({ "swap",    "U<->L",      { 751.0f, 9.0f, 52.0f, 22.0f } });

    voiceLedsRect_ = { 948.0f, 5.0f, 214.0f, 30.0f };
    scopeRect_     = { 1176.0f, 5.0f, 218.0f, 30.0f };

    // Band 1 Left: Authentic VOLUME and LOWER vertical sliders
    volSliderRect_   = { 76.0f, 166.0f, 42.0f, 148.0f };
    lowerSliderRect_ = { 152.0f, 166.0f, 42.0f, 148.0f };

    // Band 1 Left-Center: Data Entry Increment Wheel + Parameter Cursor + FAST/VIEW + UPPER/LOWER
    wheelRect_ = { 303.0f, 178.0f, 88.0f, 88.0f };

    const auto addHw = [&](const char* lbl, const char* sub, float x, float y, float w, float h,
                           int row, int bit, int ledByte, int ledBit,
                           CapStyle style, bool hold = false) {
        hwButtons_.push_back({ lbl, sub, { x, y, w, h }, row, bit, ledByte, ledBit, style, hold });
    };

    // Parameter Cursor (Row 0: LEFT=6, UP/DOWN=5, RIGHT=4)
    addHw("", "", 264.0f, 102.0f, 46.0f, 28.0f, 0, 6, -1, -1, CapStyle::CursorLeft);
    addHw("", "", 324.0f, 102.0f, 46.0f, 28.0f, 0, 5, -1, -1, CapStyle::CursorUpDown);
    addHw("", "", 384.0f, 102.0f, 46.0f, 28.0f, 0, 4, -1, -1, CapStyle::CursorRight);

    // FAST/VIEW (Row 0 bit 7) & UPPER/LOWER (Row 1 bit 7)
    addHw("FAST/VIEW",   "", 256.0f, 276.0f, 32.0f, 44.0f, 0, 7, 0, 7, CapStyle::Cyan, true);
    addHw("UPPER/LOWER", "", 406.0f, 276.0f, 32.0f, 44.0f, 1, 7, 1, 7, CapStyle::Amber);

    // Band 1 Center-Top: 8-char 16-segment IDENTIFIER display
    vfdRect_ = { 484.0f, 76.0f, 356.0f, 86.0f };

    // Band 1 Row A (y = 194..234): KEY MODE, LOWER, UPPER, BANK A-F
    const float rowAY = 194.0f;
    const float capW = 30.0f;
    const float capH = 40.0f;

    // KEY MODE (Row 1: SPLIT=6, DUAL=5)
    addHw("SPLIT", "", 490.0f, rowAY, capW, capH, 1, 6, 1, 6, CapStyle::Taupe);
    addHw("DUAL",  "", 536.0f, rowAY, capW, capH, 1, 5, 1, 5, CapStyle::Taupe);

    // LOWER (Row 1: OCT UP=4, HOLD=3)
    addHw("OCT UP", "", 614.0f, rowAY, capW, capH, 1, 4, 1, 4, CapStyle::Cream);
    addHw("HOLD",   "", 660.0f, rowAY, capW, capH, 1, 3, 1, 3, CapStyle::Cream);

    // UPPER (Row 1: HOLD=2, PORTAMENTO=1, GLISSANDO=0)
    addHw("HOLD",       "", 740.0f, rowAY, capW, capH, 1, 2, 1, 2, CapStyle::Cream);
    addHw("PORTAMENTO", "", 804.0f, rowAY, capW, capH, 1, 1, 1, 1, CapStyle::Cream);
    addHw("GLISSANDO",  "", 870.0f, rowAY, capW, capH, 1, 0, 1, 0, CapStyle::Cream);

    // BANK A-F (Row 3 bits 7..2)
    constexpr const char* kBankLbl[6] = { "A", "B", "C", "D", "E", "F" };
    for (int i = 0; i < 6; ++i) {
        addHw(kBankLbl[i], "", 958.0f + float(i) * 52.0f, rowAY, capW, capH,
              3, 7 - i, 3, 7 - i, CapStyle::Cream);
    }

    // Band 1 Row B (y = 280..320): SEQUENCER, TONE/SEQ. MEMORY 1-8, MEM PROTECT, WRITE, TAPE, EXCHANGE, TUNE
    const float rowBY = 280.0f;

    // SEQUENCER (Row 2 bits 5..0: SEQ.=5, START/STOP=4, BREAK=3, REPEAT=2, OFFSET=1, LINK=0)
    addHw("SEQ.",       "", 486.0f, rowBY, 28.0f, 38.0f, 2, 5, 2, 5, CapStyle::Taupe);
    addHw("START/STOP", "", 526.0f, rowBY, 28.0f, 38.0f, 2, 4, 2, 4, CapStyle::Taupe);
    addHw("BREAK",      "", 572.0f, rowBY, 28.0f, 38.0f, 2, 3, 2, 3, CapStyle::Cream);
    addHw("REPEAT",     "", 612.0f, rowBY, 28.0f, 38.0f, 2, 2, 2, 2, CapStyle::Cream);
    addHw("OFFSET",     "", 652.0f, rowBY, 28.0f, 38.0f, 2, 1, 2, 1, CapStyle::Cream);
    addHw("LINK",       "", 692.0f, rowBY, 28.0f, 38.0f, 2, 0, 2, 0, CapStyle::Cream);

    // TONE/SEQ. MEMORY 1-8 (Row 4 bits 7..0)
    constexpr const char* kMemSub[8] = { "", "", "", "", "SEQ LD", "TONE LD", "SAVE", "VERIFY" };
    for (int i = 0; i < 8; ++i) {
        addHw(juce::String(i + 1).toRawUTF8(), kMemSub[i], 746.0f + float(i) * 38.0f, rowBY, 28.0f, 38.0f,
              4, 7 - i, 4, 7 - i, CapStyle::Cream);
    }

    // MEMORY PROTECT vertical slide switch + RELEASE red LED
    memProtectRect_ = { 1058.0f, 260.0f, 68.0f, 82.0f };

    // MEMORY WRITE, TAPE ENABLE, MEMORY EXCHANGE, TUNE
    addHw("MEMORY", "WRITE",    1140.0f, rowBY, 30.0f, 38.0f, 0, 3, 0, 3, CapStyle::Amber);
    addHw("TAPE",   "ENABLE",   1202.0f, rowBY, 30.0f, 38.0f, 0, 2, -1, -1, CapStyle::Cream);
    addHw("MEMORY", "EXCHANGE", 1268.0f, rowBY, 30.0f, 38.0f, 0, 1, 0, 1, CapStyle::Cream);
    addHw("TUNE",   "",         1336.0f, rowBY, 30.0f, 38.0f, 5, 0, 5, 0, CapStyle::Cream);

    // Band 2: Full-Width 2 x 21 Kawai Signal-Flow Parameter Matrix (y = 358..516)
    // Exact hardware signal-flow column alignment:
    //   [48..232]   Cols 0..2:  CHORD/KYBD/PORTA (row 0), SPLIT/BEAT/TEMPO (row 1)
    //   [242..736]  Tone Gen (row 0: 8 cells 3..10) | Tone Gen (row 1: 5 cells 24..28) + LFO (row 1: 4 cells 29..32)
    //   [754..1124] VCF (row 0: 6 cells 11..16) | VCF EG (row 1: 4 cells 33..36) + LFO TRIG (row 1: cell 37)
    //   [1142..1394] VCA + HPF/ENSEM (row 0: 4 cells 17..20) | VCA EG (row 1: 4 cells 38..41)
    matrixAreaRect_ = { 46.0f, 358.0f, 1348.0f, 158.0f };
    const float rowH = 56.0f;
    const float r0Y = 378.0f;
    const float r1Y = 457.0f;

    // Group 0 (48..232, 3 cells x 60 + 2 gaps of 2)
    for (int i = 0; i < 3; ++i) {
        const float x = 48.0f + float(i) * 62.0f;
        paramCellRects_[i]      = { x, r0Y, 60.0f, rowH };
        paramCellRects_[21 + i] = { x, r1Y, 60.0f, rowH };
    }

    // Group 1 (242..736, span = 494px)
    for (int i = 0; i < 8; ++i) {
        paramCellRects_[3 + i] = { 242.0f + float(i) * 62.0f, r0Y, 60.0f, rowH };
    }
    const float r1TgW = 52.44f;
    for (int i = 0; i < 5; ++i) {
        paramCellRects_[24 + i] = { 242.0f + float(i) * (r1TgW + 2.0f), r1Y, r1TgW, rowH };
    }
    const float lfoStartX = paramCellRects_[28].getRight() + 8.0f;
    const float lfoCellW = (736.0f - lfoStartX - 6.0f) / 4.0f;
    for (int i = 0; i < 4; ++i) {
        paramCellRects_[29 + i] = { lfoStartX + float(i) * (lfoCellW + 2.0f), r1Y, lfoCellW, rowH };
    }

    // Group 2 (754..1124, span = 370px)
    for (int i = 0; i < 6; ++i) {
        paramCellRects_[11 + i] = { 754.0f + float(i) * 62.0f, r0Y, 60.0f, rowH };
    }
    for (int i = 0; i < 4; ++i) {
        paramCellRects_[33 + i] = { 754.0f + float(i) * 73.0f, r1Y, 71.0f, rowH };
    }
    paramCellRects_[37] = { 1058.0f, r1Y, 66.0f, rowH };

    // Group 3 (1142..1394, span = 252px)
    paramCellRects_[17] = { 1142.0f, r0Y, 60.0f, rowH };
    paramCellRects_[18] = { 1204.0f, r0Y, 60.0f, rowH };
    paramCellRects_[19] = { 1270.0f, r0Y, 61.0f, rowH };
    paramCellRects_[20] = { 1333.0f, r0Y, 61.0f, rowH };
    for (int i = 0; i < 4; ++i) {
        paramCellRects_[38 + i] = { 1142.0f + float(i) * 63.5f, r1Y, 61.5f, rowH };
    }

    // Band 3 Left Controller Bay: LFO START/DISABLE + Horizontal Kawai BENDER + Vertical MOD Wheel
    addHw("START",   "", 58.0f,  557.0f, 32.0f, 38.0f, 2, 7, 2, 7, CapStyle::Cream, true);
    addHw("DISABLE", "", 102.0f, 557.0f, 32.0f, 38.0f, 2, 6, 2, 6, CapStyle::Cream);

    benderRect_   = { 52.0f, 646.0f, 94.0f, 58.0f };
    modWheelRect_ = { 158.0f, 592.0f, 48.0f, 112.0f };

    // Band 3 Right: 16-segment Character Naming Strip + Full 61-Key Synth Keyboard
    namingStripRect_ = { 226.0f, 526.0f, 1172.0f, 19.0f };
    keyboardRect_    = { 226.0f, 545.0f, 1172.0f, 194.0f };
}

void Sx240Panel::resized() {}

juce::Point<float> Sx240Panel::toLogical(juce::Point<float> p) const {
    return { p.x * float(kLogicalW) / float(std::max(1, getWidth())),
             p.y * float(currentLogicalH()) / float(std::max(1, getHeight())) };
}

void Sx240Panel::paintLed(juce::Graphics& g, juce::Point<float> c, float r, bool on, juce::Colour onColor) {
    // Machined dark recessed bezel socket
    g.setColour(juce::Colour(0xFF0A0C0E));
    g.fillEllipse(c.x - r - 1.5f, c.y - r - 1.5f, (r + 1.5f) * 2.0f, (r + 1.5f) * 2.0f);
    g.setColour(juce::Colour(0x28FFFFFF));
    g.drawEllipse(c.x - r - 1.1f, c.y - r - 1.1f, (r + 1.1f) * 2.0f, (r + 1.1f) * 2.0f, 0.7f);

    if (!on) {
        juce::ColourGradient offGrad(onColor.darker(3.0f).withAlpha(0.88f), c.x - r * 0.4f, c.y - r * 0.4f,
                                     onColor.darker(6.5f).withAlpha(0.95f), c.x + r, c.y + r, true);
        g.setGradientFill(offGrad);
        g.fillEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f);
        g.setColour(juce::Colour(0x30FFFFFF));
        g.fillEllipse(c.x - r * 0.48f, c.y - r * 0.52f, r * 0.55f, r * 0.45f);
        return;
    }

    // Soft multi-layer optical bloom
    juce::ColourGradient bloom(onColor.withAlpha(0.45f), c.x, c.y,
                               onColor.withAlpha(0.0f), c.x + r * 3.0f, c.y, true);
    g.setGradientFill(bloom);
    g.fillEllipse(c.x - r * 3.0f, c.y - r * 3.0f, r * 6.0f, r * 6.0f);

    // 3D glass-domed glowing LED lens
    juce::ColourGradient dome(onColor.brighter(0.65f), c.x - r * 0.35f, c.y - r * 0.35f,
                              onColor.darker(0.25f), c.x + r, c.y + r, true);
    g.setGradientFill(dome);
    g.fillEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f);

    // Specular glass pinpoint highlight
    g.setColour(juce::Colour(0xDDFFFFFF));
    g.fillEllipse(c.x - r * 0.48f, c.y - r * 0.56f, r * 0.62f, r * 0.52f);
}

void Sx240Panel::paintHwButton(juce::Graphics& g, const HwButton& b, bool pressed, bool hovered) {
    const auto r = b.rect;
    bool ledOn = false;
    if (b.ledByte >= 0 && b.ledByte < 8 && b.ledBit >= 0 && b.ledBit < 8) {
        ledOn = (snap_.panel.panelLeds[b.ledByte] & (1u << b.ledBit)) != 0;
    }

    const bool isCursor = (b.style == CapStyle::CursorLeft ||
                           b.style == CapStyle::CursorUpDown ||
                           b.style == CapStyle::CursorRight);

    // Recessed chassis switch well + cast bottom-right drop shadow
    g.setColour(juce::Colour(0xFF07090B));
    g.fillRoundedRectangle(r.expanded(2.0f), 3.0f);
    g.setColour(juce::Colour(0x70000000));
    g.fillRoundedRectangle(r.translated(1.5f, 2.5f), 2.5f);

    const auto cap = pressed ? r.reduced(0.8f, 0.8f).translated(0.0f, 1.2f) : r;

    juce::Colour baseTop(0xFFEBE4D4);
    juce::Colour baseBot(0xFFCFC6B2);
    if (b.style == CapStyle::Taupe) {
        baseTop = juce::Colour(0xFF969082);
        baseBot = juce::Colour(0xFF726D60);
    }
    if (b.style == CapStyle::Cyan || isCursor) {
        baseTop = juce::Colour(0xFF28C6DC);
        baseBot = juce::Colour(0xFF128DA2);
    }
    if (b.style == CapStyle::Amber) {
        baseTop = juce::Colour(0xFFF3A220);
        baseBot = juce::Colour(0xFFC8740C);
    }

    if (hovered && !pressed) {
        baseTop = baseTop.brighter(0.10f);
        baseBot = baseBot.brighter(0.08f);
    }
    if (pressed) {
        baseTop = baseTop.darker(0.16f);
        baseBot = baseBot.darker(0.10f);
    }

    // 3D molded Japanese synth keycap body + inner face bevel
    juce::ColourGradient bodyGrad(baseTop, cap.getX(), cap.getY(), baseBot, cap.getX(), cap.getBottom(), false);
    g.setGradientFill(bodyGrad);
    g.fillRoundedRectangle(cap, 2.5f);

    // Sculpted top face slightly inset (classic Kawai beveled keycap)
    const auto face = cap.reduced(2.2f, 2.2f).translated(0.0f, -0.5f);
    juce::ColourGradient faceGrad(baseTop.brighter(0.08f), face.getX(), face.getY(),
                                  baseBot.brighter(0.05f), face.getX(), face.getBottom(), false);
    g.setGradientFill(faceGrad);
    g.fillRoundedRectangle(face, 1.8f);

    // Top specular edge & bottom rim shading
    g.setColour(juce::Colour(pressed ? 0x22FFFFFF : 0x58FFFFFF));
    g.drawHorizontalLine(int(cap.getY()) + 1, cap.getX() + 2.0f, cap.getRight() - 2.0f);
    g.setColour(juce::Colour(0x45000000));
    g.drawHorizontalLine(int(cap.getBottom()) - 1, cap.getX() + 2.0f, cap.getRight() - 2.0f);

    // Parameter cursor white vector glyphs
    if (isCursor) {
        g.setColour(juce::Colour(0xFFF6FAFC));
        const float cx = cap.getCentreX();
        const float cy = cap.getCentreY();
        if (b.style == CapStyle::CursorLeft) {
            juce::Path p;
            p.addTriangle(cx + 4.5f, cy - 5.5f, cx + 4.5f, cy + 5.5f, cx - 5.5f, cy);
            g.fillPath(p);
            return;
        }
        if (b.style == CapStyle::CursorRight) {
            juce::Path p;
            p.addTriangle(cx - 4.5f, cy - 5.5f, cx - 4.5f, cy + 5.5f, cx + 5.5f, cy);
            g.fillPath(p);
            return;
        }
        juce::Path pUp, pDn;
        pUp.addTriangle(cx - 5.5f, cy - 1.5f, cx + 5.5f, cy - 1.5f, cx, cy - 7.5f);
        pDn.addTriangle(cx - 5.5f, cy + 1.5f, cx + 5.5f, cy + 1.5f, cx, cy + 7.5f);
        g.fillPath(pUp);
        g.fillPath(pDn);
        return;
    }

    // Authentic recessed horizontal red slit LED near top of Kawai keycap
    if (b.ledByte >= 0 && b.style != CapStyle::Cyan && b.style != CapStyle::Amber) {
        const auto slit = juce::Rectangle<float>(cap.getCentreX() - 6.5f, cap.getY() + 6.0f, 13.0f, 3.6f);
        if (ledOn) {
            g.setColour(juce::Colour(0x52FF3020));
            g.fillRoundedRectangle(slit.expanded(4.0f, 3.0f), 3.5f);
            g.setColour(juce::Colour(0xFFFF3622));
            g.fillRoundedRectangle(slit, 1.2f);
            g.setColour(juce::Colour(0xDDFFD2C2));
            g.fillRoundedRectangle(slit.reduced(2.5f, 0.9f), 0.8f);
        }
        if (!ledOn) {
            g.setColour(juce::Colour(0xFF4B3732));
            g.fillRoundedRectangle(slit, 1.0f);
            g.setColour(juce::Colour(0x30FFFFFF));
            g.drawHorizontalLine(int(slit.getBottom()), slit.getX(), slit.getRight());
        }
    }
    if (b.ledByte >= 0 && (b.style == CapStyle::Amber || b.style == CapStyle::Cyan)) {
        const auto slit = juce::Rectangle<float>(cap.getCentreX() - 6.0f, cap.getY() + 6.0f, 12.0f, 3.4f);
        g.setColour(ledOn ? juce::Colour(0xFFFFF4C8) : juce::Colour(0x55221608));
        g.fillRoundedRectangle(slit, 1.0f);
        if (ledOn) {
            g.setColour(juce::Colour(0x55FFE080));
            g.fillRoundedRectangle(slit.expanded(3.5f, 2.5f), 3.0f);
        }
    }

    // Crisp silkscreen label printed cleanly BELOW each Kawai pushbutton (just like the real synth!)
    if (b.label.isNotEmpty()) {
        const float lblW = std::max(r.getWidth() + 26.0f, 52.0f);
        const float lblX = r.getCentreX() - lblW * 0.5f;
        const float lblY = r.getBottom() + 4.0f;
        g.setColour(juce::Colour(0xFFE4E9EE));
        g.setFont(juce::FontOptions(8.8f, juce::Font::bold));
        g.drawText(b.label, int(lblX), int(lblY), int(lblW), 11, juce::Justification::centred, false);

        if (b.subLabel.isNotEmpty()) {
            g.setColour(juce::Colour(0xFFB4BFC9));
            g.setFont(juce::FontOptions(7.6f, juce::Font::bold));
            g.drawText(b.subLabel, int(lblX), int(lblY + 10.0f), int(lblW), 10, juce::Justification::centred, false);
        }
    }
}

void Sx240Panel::paintTopBar(juce::Graphics& g) {
    // Machined dark groove beneath top studio bar
    g.setColour(juce::Colour(0xFF07090B));
    g.fillRect(kInnerL, 38.5f, kInnerR - kInnerL, 2.5f);
    g.setColour(juce::Colour(0x20FFFFFF));
    g.drawHorizontalLine(0, kInnerL, kInnerR);
    g.drawHorizontalLine(41, kInnerL, kInnerR);

    // ROM health glass LED + OPENAM-SX240 branding
    paintLed(g, { 54.0f, 20.0f }, 4.6f, snap_.romsLoaded,
             snap_.romsLoaded ? juce::Colour(0xFF34EB78) : juce::Colour(0xFFFF3A2E));

    const auto titleFont = juce::Font(juce::FontOptions(17.0f, juce::Font::bold));
    g.setFont(titleFont);
    const float openAmW = juce::GlyphArrangement::getStringWidth(titleFont, "OPENAM");
    g.setColour(juce::Colour(0xFFF0F4F8));
    g.drawText("OPENAM", 68, 6, int(std::ceil(openAmW)) + 2, 28, juce::Justification::centredLeft, false);
    g.setColour(juce::Colour(kColCyan));
    g.drawText("-SX240", int(std::lround(68.0f + openAmW)), 6, 98, 28, juce::Justification::centredLeft, false);

    // Sleek recessed flat pill utility buttons
    for (int i = 0; i < int(utilButtons_.size()); ++i) {
        const auto& ub = utilButtons_[i];
        juce::String lbl = ub.label;
        bool active = false;
        if (ub.id == "fw") {
            lbl = (snap_.firmware == OpenAmSx240Processor::FirmwareVariant::Tauntek)
                ? "TAUNTEK OS" : "STOCK 1984";
            active = true;
        }
        if (ub.id == "clksync") {
            active = snap_.hostClockSync;
        }
        const bool hov = (hoverUtilBtn_ == i);
        const float radius = ub.rect.getHeight() * 0.5f;

        g.setColour(juce::Colour(0x80000000));
        g.fillRoundedRectangle(ub.rect.translated(0.0f, 1.0f), radius);

        const juce::Colour fillCol = active
            ? juce::Colour(0xFF142E38)
            : (hov ? juce::Colour(0xFF282E36) : juce::Colour(0xFF1A1E24));
        g.setColour(fillCol);
        g.fillRoundedRectangle(ub.rect, radius);

        const juce::Colour strokeCol = active
            ? juce::Colour(0xFF2CCEE6)
            : (hov ? juce::Colour(0xFF6A7482) : juce::Colour(0xFF424A56));
        g.setColour(strokeCol);
        g.drawRoundedRectangle(ub.rect.reduced(0.5f), radius, active ? 1.25f : 0.95f);

        g.setColour(active ? juce::Colour(0xFFB4F8FF) : juce::Colour(0xFFD6DEE8));
        g.setFont(juce::FontOptions(9.8f, juce::Font::bold));
        g.drawText(lbl, ub.rect.toNearestInt(), juce::Justification::centred, false);
    }

    // Subtle status text (cleanly separated from pills and voice LEDs)
    g.setColour(juce::Colour(0xFF8B97A4));
    g.setFont(juce::FontOptions(9.2f, juce::Font::plain));
    g.drawFittedText(snap_.statusText, 812, 8, 130, 24, juce::Justification::centredLeft, 1);

    // 8 numbered glass-domed Voice LEDs (1..8)
    for (int v = 0; v < 8; ++v) {
        const float vx = voiceLedsRect_.getX() + 14.0f + float(v) * 26.0f;
        const float env = std::clamp(snap_.voiceEnvs[v], 0.0f, 1.0f);
        const bool active = ((snap_.activeVoices >> v) & 1) != 0 || env > 0.02f;
        const bool isLower = (v >= 4 && ((snap_.panel.panelLeds[1] & 0x60) != 0));
        const juce::Colour ledCol = isLower ? juce::Colour(0xFF2ED8EE) : juce::Colour(0xFFFFB038);

        g.setColour(juce::Colour(0xFF9DA7B2));
        g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
        g.drawText(juce::String(v + 1), int(vx - 8.0f), 4, 16, 10, juce::Justification::centred, false);

        paintLed(g, { vx, 24.5f }, 4.2f, active, ledCol.withAlpha(0.45f + 0.55f * env));
    }

    // Recessed dark-glass Stereo Ensemble Oscilloscope
    const auto sr = scopeRect_;
    g.setColour(juce::Colour(0xFF06090C));
    g.fillRoundedRectangle(sr.expanded(1.0f), 3.5f);
    juce::ColourGradient sg(juce::Colour(0xFF091318), sr.getX(), sr.getY(),
                            juce::Colour(0xFF050A0D), sr.getX(), sr.getBottom(), false);
    g.setGradientFill(sg);
    g.fillRoundedRectangle(sr, 3.0f);
    g.setColour(juce::Colour(0x1E2EC8E0));
    g.drawHorizontalLine(int(sr.getCentreY()), sr.getX() + 2.0f, sr.getRight() - 2.0f);

    juce::Path pathL, pathR;
    for (int i = 0; i < 128; ++i) {
        const float x = sr.getX() + 3.0f + (sr.getWidth() - 6.0f) * (float(i) / 127.0f);
        const float yL = sr.getCentreY() - std::clamp(snap_.scopeL[i], -1.0f, 1.0f) * (sr.getHeight() * 0.42f);
        const float yR = sr.getCentreY() - std::clamp(snap_.scopeR[i], -1.0f, 1.0f) * (sr.getHeight() * 0.42f);
        if (i == 0) {
            pathL.startNewSubPath(x, yL);
            pathR.startNewSubPath(x, yR);
            continue;
        }
        pathL.lineTo(x, yL);
        pathR.lineTo(x, yR);
    }
    g.setColour(juce::Colour(0xBBFFB038));
    g.strokePath(pathR, juce::PathStrokeType(1.15f));
    g.setColour(juce::Colour(0xEE34DCF2));
    g.strokePath(pathL, juce::PathStrokeType(1.35f));

    g.setColour(juce::Colour(0x18FFFFFF));
    g.fillRect(sr.getX() + 2.0f, sr.getY() + 1.0f, sr.getWidth() - 4.0f, 5.0f);
    g.setColour(juce::Colour(0xFF2B3842));
    g.drawRoundedRectangle(sr, 3.0f, 0.9f);
}

void Sx240Panel::paintRearLegend(juce::Graphics& g) {
    struct RearItem { float x; const char* text; bool arrow; };
    constexpr RearItem kRear[] = {
        { 496.0f, "MIDI THRU",    true  },
        { 584.0f, "OUT/PATCH",    false },
        { 658.0f, "IN",           false },
        { 736.0f, "RELEASE",      true  },
        { 812.0f, "PROG UP",      true  },
        { 884.0f, "SEQ STOP",     true  },
        { 986.0f, "CLOCK OUT/IN", true  },
        { 1104.0f,"TAPE TO/FROM", true  },
        { 1216.0f,"SIGNAL OUT",   true  },
        { 1336.0f,"POWER",        true  }
    };
    g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
    for (const auto& item : kRear) {
        g.setColour(juce::Colour(0xFFB4BDC6));
        g.drawText(item.text, int(item.x - 42.0f), 46, 84, 13, juce::Justification::centred, false);
        if (item.arrow) {
            juce::Path up;
            up.addTriangle(item.x - 2.6f, 46.5f, item.x + 2.6f, 46.5f, item.x, 43.0f);
            g.setColour(juce::Colour(0xFF8C96A0));
            g.fillPath(up);
        }
    }

    // 1st signature crisp white horizontal Kawai structural rail
    g.setColour(juce::Colour(0xFFE5EAEF));
    g.fillRect(kInnerL + 8.0f, 62.5f, (kInnerR - kInnerL) - 16.0f, 2.4f);
}

void Sx240Panel::paintKawaiLogo(juce::Graphics& g, juce::Rectangle<float> r) {
    // Classic wide bold Kawai serif-slab white silkscreen wordmark
    g.setColour(juce::Colour(0xFFF2F5F8));
    auto font = juce::Font(juce::FontOptions("Georgia", 31.0f, juce::Font::bold))
                    .withExtraKerningFactor(0.06f);
    g.setFont(font);
    g.drawText("KAWAI", r.toNearestInt(), juce::Justification::centred, false);
}

void Sx240Panel::paintSx240Logo(juce::Graphics& g, juce::Rectangle<float> r) {
    // Iconic 1984 Kawai SX·240 geometric futuristic logo + warm gold subtitle
    const auto wordRect = juce::Rectangle<float>(r.getX(), r.getY() + 4.0f, 336.0f, 70.0f);

    // Draw bold geometric SX·240 with crisp authentic horizontal dark pinstripes
    {
        juce::Graphics::ScopedSaveState ss(g);
        g.reduceClipRegion(wordRect.toNearestInt());

        const float y0 = wordRect.getY() + 6.0f;
        const float h = 58.0f;
        const float t = 11.5f;
        const juce::Colour white(0xFFEDF1F5);
        g.setColour(white);

        // 'S' (sleek futuristic geometric S)
        const float sx = wordRect.getX() + 4.0f;
        juce::Path pS;
        pS.addRoundedRectangle(sx, y0, 52.0f, t, 4.0f);
        pS.addRoundedRectangle(sx, y0, t, h * 0.54f, 4.0f);
        pS.addRoundedRectangle(sx, y0 + h * 0.43f, 52.0f, t, 4.0f);
        pS.addRoundedRectangle(sx + 52.0f - t, y0 + h * 0.43f, t, h * 0.57f, 4.0f);
        pS.addRoundedRectangle(sx, y0 + h - t, 52.0f, t, 4.0f);
        g.fillPath(pS);

        // 'X' (wide slanted geometric diagonals)
        const float xx = sx + 62.0f;
        juce::Path pX;
        pX.startNewSubPath(xx, y0);
        pX.lineTo(xx + 14.5f, y0);
        pX.lineTo(xx + 56.0f, y0 + h);
        pX.lineTo(xx + 41.5f, y0 + h);
        pX.closeSubPath();
        pX.startNewSubPath(xx + 41.5f, y0);
        pX.lineTo(xx + 56.0f, y0);
        pX.lineTo(xx + 14.5f, y0 + h);
        pX.lineTo(xx, y0 + h);
        pX.closeSubPath();
        g.fillPath(pX);

        // Square mid-dot '·'
        g.fillRect(xx + 64.0f, y0 + h * 0.40f, 10.5f, 10.5f);

        // '2' (futuristic geometric 2)
        const float x2 = xx + 84.0f;
        juce::Path p2;
        p2.addRoundedRectangle(x2, y0, 54.0f, t, 4.0f);
        p2.addRoundedRectangle(x2 + 54.0f - t, y0, t, h * 0.54f, 4.0f);
        p2.addRoundedRectangle(x2, y0 + h * 0.43f, 54.0f, t, 4.0f);
        p2.addRoundedRectangle(x2, y0 + h * 0.43f, t, h * 0.57f, 4.0f);
        p2.addRoundedRectangle(x2, y0 + h - t, 54.0f, t, 4.0f);
        g.fillPath(p2);

        // '4' (authentic angular 1984 Kawai 4 with diagonal left stroke)
        const float x4 = x2 + 64.0f;
        juce::Path p4;
        p4.startNewSubPath(x4 + 34.0f, y0);
        p4.lineTo(x4 + 48.0f, y0);
        p4.lineTo(x4 + 14.0f, y0 + h * 0.66f);
        p4.lineTo(x4, y0 + h * 0.66f);
        p4.closeSubPath();
        p4.addRectangle(x4, y0 + h * 0.58f, 56.0f, t);
        p4.addRectangle(x4 + 38.0f, y0, t, h);
        g.fillPath(p4);

        // '0' (rounded geometric 0 with authentic dark diagonal inner aperture from real SX-240 logo!)
        const float x0 = x4 + 64.0f;
        juce::Path p0;
        p0.addRoundedRectangle(x0, y0, 56.0f, h, 14.0f);
        g.fillPath(p0);
        g.setColour(juce::Colour(0xFF1D2226));
        juce::Path hole;
        hole.startNewSubPath(x0 + 35.0f, y0 + 11.0f);
        hole.lineTo(x0 + 43.0f, y0 + 11.0f);
        hole.lineTo(x0 + 21.0f, y0 + h - 11.0f);
        hole.lineTo(x0 + 13.0f, y0 + h - 11.0f);
        hole.closeSubPath();
        g.fillPath(hole);

        // Signature crisp horizontal silkscreen stripes across the SX·240 emblem
        g.setColour(juce::Colour(0x4A181C20));
        for (float sy = y0 + 4.5f; sy < y0 + h; sy += 6.0f) {
            g.fillRect(wordRect.getX(), sy, wordRect.getWidth(), 1.4f);
        }
    }

    // Stacked warm gold subtitle right beside SX·240
    const float subX = wordRect.getRight() + 12.0f;
    const float subW = r.getRight() - subX;
    g.setColour(juce::Colour(kColGold));
    g.setFont(juce::FontOptions(12.2f, juce::Font::bold));
    constexpr const char* kSubLines[4] = { "8-VOICE", "PROGRAMMABLE", "POLYPHONIC", "SYNTHESIZER" };
    for (int i = 0; i < 4; ++i) {
        g.drawText(kSubLines[i], int(subX), int(r.getY() + 11.0f + float(i) * 15.0f),
                   int(subW), 15, juce::Justification::centredLeft, false);
    }
}

void Sx240Panel::paintFaderCap(juce::Graphics& g, juce::Rectangle<float> track, float norm01, bool dragging) {
    const float topY = track.getY() + 10.0f;
    const float botY = track.getBottom() - 10.0f;
    const float cy = botY - std::clamp(norm01, 0.0f, 1.0f) * (botY - topY);
    const float cx = track.getCentreX();

    // Recessed fader slot
    const auto slot = juce::Rectangle<float>(cx - 3.5f, track.getY(), 7.0f, track.getHeight());
    g.setColour(juce::Colour(0xFF060709));
    g.fillRoundedRectangle(slot, 2.5f);
    g.setColour(juce::Colour(0x28FFFFFF));
    g.drawRoundedRectangle(slot.expanded(0.5f), 2.5f, 0.7f);

    // Sculpted 3D matte-black Kawai slider cap with bright yellow horizontal center stripe
    const auto cap = juce::Rectangle<float>(cx - 17.0f, cy - 9.5f, 34.0f, 19.0f);
    g.setColour(juce::Colour(0x88000000));
    g.fillRoundedRectangle(cap.translated(2.0f, 3.5f), 2.5f);

    juce::ColourGradient capGrad(juce::Colour(dragging ? 0xFF474E57 : 0xFF393F47), cap.getX(), cap.getY(),
                                 juce::Colour(0xFF14171B), cap.getX(), cap.getBottom(), false);
    g.setGradientFill(capGrad);
    g.fillRoundedRectangle(cap, 2.2f);

    // Top chamfer & bottom chamfer highlights
    g.setColour(juce::Colour(0x40FFFFFF));
    g.fillRect(cap.getX() + 1.5f, cap.getY() + 1.0f, cap.getWidth() - 3.0f, 2.2f);
    g.setColour(juce::Colour(0xFF0A0C0E));
    g.drawRoundedRectangle(cap, 2.2f, 0.9f);

    // Iconic Kawai bright yellow horizontal center indicator stripe
    g.setColour(juce::Colour(0xFFF3CA2C));
    g.fillRect(cap.getX() + 2.0f, cy - 1.6f, cap.getWidth() - 4.0f, 3.2f);
}

void Sx240Panel::paintFaderSection(juce::Graphics& g) {
    paintKawaiLogo(g, { 50.0f, 80.0f, 166.0f, 44.0f });

    g.setColour(juce::Colour(0xFFE0E5EA));
    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    g.drawText("VOLUME", int(volSliderRect_.getCentreX() - 32.0f), 144, 64, 14, juce::Justification::centred, false);
    g.drawText("LOWER",  int(lowerSliderRect_.getCentreX() - 32.0f), 144, 64, 14, juce::Justification::centred, false);

    // Authentic 10-step horizontal ladder tick scale (10, 8, 6, 4, 2, 0) bridging both sliders
    const float topY = volSliderRect_.getY() + 10.0f;
    const float botY = volSliderRect_.getBottom() - 10.0f;
    for (int step = 0; step <= 10; ++step) {
        const float y = botY - (float(step) / 10.0f) * (botY - topY);
        const bool major = (step % 2) == 0;
        g.setColour(major ? juce::Colour(0xFFD0D8E0) : juce::Colour(0xFF707A84));
        const float tickL = major ? 68.0f : 74.0f;
        const float tickR = major ? 200.0f : 194.0f;
        g.drawHorizontalLine(int(std::lround(y)), tickL, tickR);
        if (major) {
            g.setColour(juce::Colour(0xFFC8D0D8));
            g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
            g.drawText(juce::String(step), 48, int(y - 6.0f), 18, 12, juce::Justification::centredRight, false);
            g.drawText(juce::String(step), 202, int(y - 6.0f), 18, 12, juce::Justification::centredLeft, false);
        }
    }

    const float volNorm = std::clamp(snap_.masterVolume / 1.25f, 0.0f, 1.0f);
    const float lowNorm = std::clamp(snap_.lowerVolume, 0.0f, 1.0f);
    paintFaderCap(g, volSliderRect_, volNorm, draggingVol_);
    paintFaderCap(g, lowerSliderRect_, lowNorm, draggingLowerVol_);
}

void Sx240Panel::paintDataWheel(juce::Graphics& g) {
    const auto r = wheelRect_;
    const float cx = r.getCentreX();
    const float cy = r.getCentreY();
    const float rad = r.getWidth() * 0.5f;

    // Iconic bright Kawai cyan 300-degree halo ring around INCREMENT dial (gap at bottom 6 o'clock)
    {
        juce::Path arc;
        const float ringR = rad + 9.0f;
        constexpr float kStart = 0.38f;
        constexpr float kEnd = 6.283185f - 0.38f;
        arc.addCentredArc(cx, cy, ringR, ringR, 3.1415926f, kStart, kEnd, true);
        g.setColour(juce::Colour(0x3820C6E0));
        g.strokePath(arc, juce::PathStrokeType(6.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour(juce::Colour(0xFF22C6E0));
        g.strokePath(arc, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        // Signature crisp white vertical index line at 6 o'clock
        g.setColour(juce::Colour(0xFFE8EEF2));
        g.fillRect(cx - 1.2f, cy + rad + 1.0f, 2.4f, 17.0f);
    }

    // Cast directional studio drop shadow
    g.setColour(juce::Colour(0x88000000));
    g.fillEllipse(r.expanded(2.0f).translated(3.0f, 5.0f));

    // Recessed dark aluminum bezel well
    g.setColour(juce::Colour(0xFF0A0C0E));
    g.fillEllipse(r.expanded(3.0f));

    // Outer knurled black aluminum dial skirt
    juce::ColourGradient skirtGrad(juce::Colour(0xFF424952), r.getX(), r.getY(),
                                   juce::Colour(0xFF14171B), r.getRight(), r.getBottom(), false);
    g.setGradientFill(skirtGrad);
    g.fillEllipse(r);

    // 28 rotating machined knurl serrations
    for (int i = 0; i < 28; ++i) {
        const float a = wheelAngle_ + float(i) * (6.283185f / 28.0f);
        const float cA = std::cos(a);
        const float sA = std::sin(a);
        const float light = 0.5f - 0.5f * (cA * 0.7f + sA * 0.7f);
        g.setColour(juce::Colour::fromFloatRGBA(1.0f, 1.0f, 1.0f, 0.08f + 0.24f * light));
        g.drawLine(cx + cA * (rad - 6.5f), cy + sA * (rad - 6.5f),
                   cx + cA * (rad - 0.8f), cy + sA * (rad - 0.8f), 1.5f);
    }

    // Concave spun-metal top cap with subtle radial sheen
    const auto inner = r.reduced(8.0f);
    juce::ColourGradient capGrad(juce::Colour(0xFF333941), inner.getX(), inner.getY(),
                                 juce::Colour(0xFF161A1E), inner.getRight(), inner.getBottom(), false);
    g.setGradientFill(capGrad);
    g.fillEllipse(inner);
    g.setColour(juce::Colour(0x50FFFFFF));
    g.drawEllipse(inner, 1.0f);

    // Subtle concentric spun-aluminum rings
    g.setColour(juce::Colour(0x14FFFFFF));
    g.drawEllipse(inner.reduced(6.0f), 0.7f);
    g.drawEllipse(inner.reduced(13.0f), 0.7f);

    // Rotating machined finger dimple + crisp metallic index dot
    const float dimpDist = rad * 0.48f;
    const float a = wheelAngle_ - 1.570796f;
    const float dx = cx + std::cos(a) * dimpDist;
    const float dy = cy + std::sin(a) * dimpDist;
    juce::ColourGradient dimpGrad(juce::Colour(0xFF0C0F12), dx - 6.0f, dy - 6.0f,
                                  juce::Colour(0xFF424A56), dx + 6.0f, dy + 6.0f, false);
    g.setGradientFill(dimpGrad);
    g.fillEllipse(dx - 8.5f, dy - 8.5f, 17.0f, 17.0f);
    g.setColour(juce::Colour(draggingWheel_ ? 0xDD34E2F6 : 0x6622C0DA));
    g.drawEllipse(dx - 8.5f, dy - 8.5f, 17.0f, 17.0f, 1.15f);
    g.setColour(juce::Colour(0xDDE8F2F6));
    g.fillEllipse(dx - 1.8f, dy - 1.8f, 3.6f, 3.6f);
}

void Sx240Panel::paintMemProtectSwitch(juce::Graphics& g) {
    const auto r = memProtectRect_;
    const float cx = r.getCentreX();
    const bool releaseOn = snap_.memProtectRelease;

    // Labels above & below matching real SX-240 (`logo.jpg` / `v5`)
    g.setColour(juce::Colour(0xFFE0E5EA));
    g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
    g.drawText("MEMORY",  int(r.getX()), int(r.getY()),      int(r.getWidth()), 10, juce::Justification::centred, false);
    g.drawText("PROTECT", int(r.getX()), int(r.getY() + 9),  int(r.getWidth()), 10, juce::Justification::centred, false);

    // Authentic round red RELEASE LED directly above vertical slide switch
    paintLed(g, { cx, r.getY() + 26.0f }, 3.8f, releaseOn, juce::Colour(kLedRed));

    // Recessed vertical black micro-slide switch housing
    const auto slot = juce::Rectangle<float>(cx - 8.0f, r.getY() + 34.0f, 16.0f, 32.0f);
    g.setColour(juce::Colour(0xFF080A0C));
    g.fillRoundedRectangle(slot, 2.0f);
    g.setColour(juce::Colour(0xFF3B434D));
    g.drawRoundedRectangle(slot, 2.0f, 0.9f);

    // Grooved black thumb slider (UP = RELEASE / write enabled, DOWN = PROTECTED)
    const auto thumb = releaseOn
        ? juce::Rectangle<float>(slot.getX() + 2.0f, slot.getY() + 2.5f, slot.getWidth() - 4.0f, 13.0f)
        : juce::Rectangle<float>(slot.getX() + 2.0f, slot.getBottom() - 15.5f, slot.getWidth() - 4.0f, 13.0f);
    juce::ColourGradient tg(juce::Colour(0xFF4B525C), thumb.getX(), thumb.getY(),
                            juce::Colour(0xFF1C2026), thumb.getX(), thumb.getBottom(), false);
    g.setGradientFill(tg);
    g.fillRoundedRectangle(thumb, 1.5f);
    g.setColour(juce::Colour(0x45FFFFFF));
    for (float gy = thumb.getY() + 3.0f; gy < thumb.getBottom() - 2.0f; gy += 3.0f) {
        g.drawHorizontalLine(int(gy), thumb.getX() + 2.0f, thumb.getRight() - 2.0f);
    }

    g.setColour(releaseOn ? juce::Colour(0xFFFFA090) : juce::Colour(0xFF9EA8B4));
    g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
    g.drawText("RELEASE", int(r.getX()), int(slot.getBottom() + 4.0f), int(r.getWidth()), 11,
               juce::Justification::centred, false);
}

void Sx240Panel::paintMainDeck(juce::Graphics& g) {
    // Subtle vertical hairline dividers separating Left Sliders | Data Entry | Display & Buttons
    g.setColour(juce::Colour(0x36FFFFFF));
    g.drawVerticalLine(228, 74.0f, 342.0f);
    g.drawVerticalLine(466, 74.0f, 342.0f);

    paintFaderSection(g);

    // PARAMETER CURSOR & INCREMENT headings
    g.setColour(juce::Colour(0xFFE0E5EA));
    g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    g.drawText("PARAMETER CURSOR", 252, 82, 190, 14, juce::Justification::centred, false);
    g.drawText("INCREMENT", 280, 148, 134, 14, juce::Justification::centred, false);

    paintDataWheel(g);

    // Authentic 8-character 16-segment crimson-red LED IDENTIFIER display
    const bool lowerEdit = (snap_.panel.panelLeds[1] & 0x80) != 0;
    VfdDisplay::paint(g, vfdRect_, snap_.panel.vfdHi, snap_.panel.vfdLo, snap_.romsLoaded, lowerEdit);

    // Iconic futuristic geometric striped SX·240 emblem + gold subtitle
    paintSx240Logo(g, { 862.0f, 76.0f, 534.0f, 86.0f });

    // Color-coded Kawai section banner bars above Button Row A
    const juce::Colour darkInk(0xFF14181C);
    drawSectionBanner(g, { 484.0f, 176.0f, 88.0f,  13.0f }, "KEY MODE", juce::Colour(kColGold), darkInk);
    drawSectionBanner(g, { 608.0f, 176.0f, 88.0f,  13.0f }, "LOWER",    juce::Colour(kColCyan), darkInk);
    drawSectionBanner(g, { 734.0f, 176.0f, 172.0f, 13.0f }, "UPPER",    juce::Colour(kColGold), darkInk);
    drawSectionBanner(g, { 952.0f, 176.0f, 302.0f, 13.0f }, "BANK",     juce::Colour(kColCyan), darkInk);

    // Subtle vintage silkscreen hardware spec badge beside BANK F to balance Row A cleanly
    {
        const juce::Rectangle<float> spec(1272.0f, 176.0f, 120.0f, 70.0f);
        g.setColour(juce::Colour(0xFF15191D));
        g.fillRoundedRectangle(spec, 2.5f);
        g.setColour(juce::Colour(0xFF38414B));
        g.drawRoundedRectangle(spec, 2.5f, 0.9f);
        g.setColour(juce::Colour(kColGold));
        g.fillRect(spec.getX() + 6.0f, spec.getY() + 6.0f, spec.getWidth() - 12.0f, 1.5f);
        g.setColour(juce::Colour(0xFFCCD4DC));
        g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
        g.drawText("DUAL P8031AH", int(spec.getX()), int(spec.getY() + 12.0f), int(spec.getWidth()), 13, juce::Justification::centred, false);
        g.setColour(juce::Colour(kColCyan));
        g.drawText("8x SSM2044 VCF", int(spec.getX()), int(spec.getY() + 27.0f), int(spec.getWidth()), 13, juce::Justification::centred, false);
        g.setColour(juce::Colour(0xFFAEB8C2));
        g.drawText("10x 8253 PIT", int(spec.getX()), int(spec.getY() + 41.0f), int(spec.getWidth()), 13, juce::Justification::centred, false);
        g.setColour(juce::Colour(kColGold));
        g.drawText("ST-17 BBD CHORUS", int(spec.getX()), int(spec.getY() + 54.0f), int(spec.getWidth()), 12, juce::Justification::centred, false);
    }

    // Color-coded Kawai section banner bars above Button Row B
    drawSectionBanner(g, { 484.0f, 262.0f, 238.0f, 13.0f }, "SEQUENCER",        juce::Colour(kColCyan), darkInk);
    drawSectionBanner(g, { 744.0f, 262.0f, 298.0f, 13.0f }, "TONE/SEQ. MEMORY", juce::Colour(kColGold), darkInk);

    paintMemProtectSwitch(g);

    // 2nd signature crisp white horizontal Kawai structural rail
    g.setColour(juce::Colour(0xFFE5EAEF));
    g.fillRect(kInnerL + 8.0f, 351.0f, (kInnerR - kInnerL) - 16.0f, 2.4f);
}

void Sx240Panel::paintParameterMatrix(juce::Graphics& g) {
    const juce::Colour darkInk(0xFF14181C);
    const juce::Colour cyanCol(kColCyan);
    const juce::Colour whiteCol(kColWhite);

    // Top row group banners (y = 360..373)
    const auto spanRect = [&](int c0, int c1, float y, float h) -> juce::Rectangle<float> {
        const float x0 = paramCellRects_[c0].getX();
        const float x1 = paramCellRects_[c1].getRight();
        return { x0, y, x1 - x0, h };
    };

    drawSectionBanner(g, spanRect(3, 10, 360.0f, 13.5f), "TONE GENERATOR", cyanCol, darkInk);
    drawSectionBanner(g, spanRect(11, 16, 360.0f, 13.5f), "VCF", whiteCol, darkInk);
    drawSectionBanner(g, spanRect(17, 18, 360.0f, 13.5f), "VCA", cyanCol, darkInk);
    drawSectionBanner(g, spanRect(19, 20, 360.0f, 13.5f), "HPF / ENSEM", whiteCol, darkInk);

    // Middle row group banners (y = 439..452) aligned cleanly to Row 1 cell groups
    const auto spanRow1 = [&](int idx0, int idx1, float y, float h) -> juce::Rectangle<float> {
        const float x0 = paramCellRects_[idx0].getX();
        const float x1 = paramCellRects_[idx1].getRight();
        return { x0, y, x1 - x0, h };
    };

    drawSectionBanner(g, spanRow1(22, 23, 439.0f, 13.0f), "SEQ.", whiteCol, darkInk);

    // DCO 1 / DCO 2 sub-labels bridging Tone Generator rows
    const float dco1L = paramCellRects_[24].getX();
    const float dco1R = paramCellRects_[27].getRight();
    g.setColour(cyanCol);
    g.fillRect(dco1L, 445.0f, dco1R - dco1L, 1.2f);
    g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
    g.setColour(juce::Colour(0xFF1C2024));
    g.fillRect((dco1L + dco1R) * 0.5f - 22.0f, 439.0f, 44.0f, 12.0f);
    g.setColour(cyanCol.brighter(0.25f));
    g.drawText("DCO 1", int(dco1L), 439, int(dco1R - dco1L), 12, juce::Justification::centred, false);

    g.setColour(cyanCol.brighter(0.25f));
    g.drawText("DCO 2", int(paramCellRects_[28].getX()), 439, int(paramCellRects_[28].getWidth()), 12,
               juce::Justification::centred, false);

    drawSectionBanner(g, spanRow1(29, 32, 439.0f, 13.0f), "LFO",    whiteCol, darkInk);
    drawSectionBanner(g, spanRow1(33, 36, 439.0f, 13.0f), "VCF EG", whiteCol, darkInk);
    drawSectionBanner(g, spanRow1(38, 41, 439.0f, 13.0f), "VCA EG", cyanCol,  darkInk);

    // Authentic white signal-flow arrows (Tone Gen -> VCF, VCF -> VCA, LFO TRIG -> VCF EG & VCA EG)
    const float arrow1X = (paramCellRects_[10].getRight() + paramCellRects_[11].getX()) * 0.5f;
    const float arrow2X = (paramCellRects_[16].getRight() + paramCellRects_[17].getX()) * 0.5f;
    const float trigLeftArrowX = (paramCellRects_[36].getRight() + paramCellRects_[37].getX()) * 0.5f;
    drawSignalArrow(g, arrow1X, paramCellRects_[10].getCentreY(), 7.5f, whiteCol);
    drawSignalArrow(g, arrow2X, paramCellRects_[16].getCentreY(), 7.5f, whiteCol);
    drawSignalArrow(g, arrow2X, paramCellRects_[37].getCentreY(), 6.5f, whiteCol);
    {
        juce::Path leftTri;
        const float cy = paramCellRects_[37].getCentreY();
        leftTri.addTriangle(trigLeftArrowX + 3.0f, cy - 3.8f,
                            trigLeftArrowX + 3.0f, cy + 3.8f,
                            trigLeftArrowX - 3.5f, cy);
        g.setColour(whiteCol);
        g.fillPath(leftTri);
    }

    // Render all 42 parameter cells with LIVE Master 8031 tri-color glass LEDs
    for (int i = 0; i < 42; ++i) {
        const auto& info = kParamCells[i];
        const auto& r = paramCellRects_[i];
        const bool ledOn = (snap_.panel.paramLeds[info.ledByte] & (1u << info.ledBit)) != 0;
        const bool hov = (hoverParamCell_ == i);
        const juce::Colour ledCol = paramLedColour(info.ledByte);
        const juce::Colour frameCol = info.cyanFrame ? cyanCol : whiteCol;

        // Cell background fill
        const juce::Colour bgCol = ledOn
            ? juce::Colour(0xFF1A1E22).interpolatedWith(ledCol, 0.16f)
            : (hov ? juce::Colour(0xFF252B32) : juce::Colour(0xFF181C20));
        g.setColour(bgCol);
        g.fillRoundedRectangle(r, 2.0f);

        // Crisp Kawai hardware silkscreen box outline
        const juce::Colour borderCol = ledOn
            ? ledCol.brighter(0.2f)
            : (hov ? frameCol.brighter(0.25f) : frameCol.withAlpha(0.72f));
        g.setColour(borderCol);
        g.drawRoundedRectangle(r.reduced(0.5f), 2.0f, ledOn ? 1.5f : 1.0f);

        // Authentic 3D glass-domed tri-color LED at top-center
        paintLed(g, { r.getCentreX(), r.getY() + 13.0f }, 4.2f, ledOn, ledCol);

        // Waveform icons for SAW (cell 3) & PULSE (cell 4)
        if (info.iconKind == 1) {
            juce::Path saw;
            const float x0 = r.getCentreX() - 12.0f;
            const float y0 = r.getY() + 39.0f;
            saw.startNewSubPath(x0, y0);
            saw.lineTo(x0 + 22.0f, y0 - 11.5f);
            saw.lineTo(x0 + 22.0f, y0);
            g.setColour(ledOn ? juce::Colour(0xFFFFFFFF) : juce::Colour(0xFFDDE5EC));
            g.strokePath(saw, juce::PathStrokeType(1.6f));
            g.setFont(juce::FontOptions(7.6f, juce::Font::bold));
            g.setColour(juce::Colour(0xFFA0B0BC));
            g.drawText("SAW", int(r.getX()), int(r.getY() + 42.0f), int(r.getWidth()), 11,
                       juce::Justification::centred, false);
            continue;
        }
        if (info.iconKind == 2) {
            juce::Path pls;
            const float x0 = r.getCentreX() - 13.0f;
            const float y0 = r.getY() + 39.0f;
            pls.startNewSubPath(x0, y0);
            pls.lineTo(x0 + 5.0f, y0);
            pls.lineTo(x0 + 5.0f, y0 - 11.0f);
            pls.lineTo(x0 + 17.0f, y0 - 11.0f);
            pls.lineTo(x0 + 17.0f, y0);
            pls.lineTo(x0 + 26.0f, y0);
            g.setColour(ledOn ? juce::Colour(0xFFFFFFFF) : juce::Colour(0xFFDDE5EC));
            g.strokePath(pls, juce::PathStrokeType(1.6f));
            g.setFont(juce::FontOptions(7.6f, juce::Font::bold));
            g.setColour(juce::Colour(0xFFA0B0BC));
            g.drawText("PULSE", int(r.getX()), int(r.getY() + 42.0f), int(r.getWidth()), 11,
                       juce::Justification::centred, false);
            continue;
        }

        // Crisp 1- or 2-line authentic Kawai silkscreen parameter names
        const juce::Colour txtCol = ledOn ? juce::Colour(0xFFFFFFFF) : juce::Colour(0xFFE0E7EE);
        g.setColour(txtCol);
        if (info.line2[0] == '\0') {
            g.setFont(juce::FontOptions(9.0f, juce::Font::bold));
            g.drawText(info.line1, int(r.getX() + 1.0f), int(r.getY() + 26.0f),
                       int(r.getWidth() - 2.0f), 20, juce::Justification::centred, false);
            continue;
        }
        g.setFont(juce::FontOptions(8.6f, juce::Font::bold));
        g.drawText(info.line1, int(r.getX() + 1.0f), int(r.getY() + 25.0f),
                   int(r.getWidth() - 2.0f), 13, juce::Justification::centred, false);
        g.setColour(ledOn ? txtCol : juce::Colour(0xFFB5C0CA));
        g.setFont(juce::FontOptions(8.0f, juce::Font::bold));
        g.drawText(info.line2, int(r.getX() + 1.0f), int(r.getY() + 37.0f),
                   int(r.getWidth() - 2.0f), 13, juce::Justification::centred, false);
    }

    // 3rd signature crisp white horizontal Kawai structural rail above keyboard & wheels
    g.setColour(juce::Colour(0xFFE5EAEF));
    g.fillRect(kInnerL + 8.0f, 521.0f, (kInnerR - kInnerL) - 16.0f, 2.4f);
}

void Sx240Panel::paintPitchBender(juce::Graphics& g) {
    const auto r = benderRect_;
    const float cx = r.getCentreX();

    // Zero-center white tick & subtle +/- graduation marks above slot
    for (int t = -3; t <= 3; ++t) {
        const float tx = cx + float(t) * 11.5f;
        const bool center = (t == 0);
        g.setColour(center ? juce::Colour(0xFFE6ECF2) : juce::Colour(0xFF6B7580));
        g.fillRect(tx - (center ? 1.0f : 0.6f), r.getY() + (center ? 1.0f : 4.0f),
                   center ? 2.0f : 1.2f, center ? 8.0f : 5.0f);
    }

    // Deeply recessed horizontal black Kawai SX-240 wheel slot
    const auto slot = juce::Rectangle<float>(r.getX() + 3.0f, r.getY() + 13.0f, r.getWidth() - 6.0f, 26.0f);
    g.setColour(juce::Colour(0xFF050608));
    g.fillRoundedRectangle(slot.expanded(1.5f), 3.0f);
    g.setColour(juce::Colour(0x28FFFFFF));
    g.drawRoundedRectangle(slot.expanded(1.5f), 3.0f, 0.8f);

    // Curved matte-black cylindrical wheel drum inside the slot
    const auto drum = slot.reduced(3.0f, 3.0f);
    juce::ColourGradient drumGrad(juce::Colour(0xFF101317), drum.getX(), drum.getY(),
                                  juce::Colour(0xFF101317), drum.getRight(), drum.getY(), false);
    drumGrad.addColour(0.25, juce::Colour(0xFF282E36));
    drumGrad.addColour(0.50, juce::Colour(0xFF3A414B));
    drumGrad.addColour(0.75, juce::Colour(0xFF242930));
    g.setGradientFill(drumGrad);
    g.fillRoundedRectangle(drum, 2.0f);

    // Vertical knurled ribs shifting with bender angle
    const float bend = std::clamp(snap_.pitchBendLever, -1.0f, 1.0f);
    const float travel = (drum.getWidth() - 18.0f) * 0.48f;
    const float shiftPx = bend * travel;
    {
        juce::Graphics::ScopedSaveState ss(g);
        g.reduceClipRegion(drum.toNearestInt());
        for (float rx = drum.getX() - 28.0f; rx < drum.getRight() + 28.0f; rx += 5.5f) {
            const float x = rx + shiftPx;
            g.setColour(juce::Colour(0x60000000));
            g.drawVerticalLine(int(x), drum.getY(), drum.getBottom());
            g.setColour(juce::Colour(0x24FFFFFF));
            g.drawVerticalLine(int(x + 1.0f), drum.getY(), drum.getBottom());
        }
    }

    // Authentic protruding sculpted black center thumb tab (exact `panel_left.jpg` Kawai bender!)
    const float tabX = drum.getCentreX() + shiftPx;
    const auto tab = juce::Rectangle<float>(tabX - 6.5f, slot.getY() - 3.0f, 13.0f, slot.getHeight() + 6.0f);
    g.setColour(juce::Colour(0x80000000));
    g.fillRoundedRectangle(tab.translated(2.0f, 2.5f), 2.5f);
    juce::ColourGradient tabGrad(juce::Colour(draggingBender_ ? 0xFF565E6A : 0xFF474E58), tab.getX(), tab.getY(),
                                 juce::Colour(0xFF181B20), tab.getX(), tab.getBottom(), false);
    g.setGradientFill(tabGrad);
    g.fillRoundedRectangle(tab, 2.2f);
    g.setColour(juce::Colour(0x45FFFFFF));
    g.drawRoundedRectangle(tab.reduced(0.5f), 2.2f, 0.8f);
    g.setColour(juce::Colour(0xFFE6ECF0));
    g.fillRect(tab.getCentreX() - 0.9f, tab.getY() + 3.0f, 1.8f, tab.getHeight() - 6.0f);

    // - / + scale markers and BENDER silkscreen label
    g.setColour(juce::Colour(0xFFA8B2BC));
    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    g.drawText("-", int(slot.getX()), int(slot.getBottom() + 2.0f), 14, 12, juce::Justification::centredLeft, false);
    g.drawText("+", int(slot.getRight() - 14.0f), int(slot.getBottom() + 2.0f), 14, 12, juce::Justification::centredRight, false);

    g.setColour(juce::Colour(0xFFE0E5EA));
    g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    g.drawText("BENDER", int(r.getX()), 714, int(r.getWidth()), 14,
               juce::Justification::centred, false);
}

void Sx240Panel::paintModWheel(juce::Graphics& g) {
    const auto r = modWheelRect_;
    const auto slot = juce::Rectangle<float>(r.getX() + 2.0f, r.getY() + 2.0f, 26.0f, r.getHeight() - 16.0f);

    // Recessed vertical wheel well
    g.setColour(juce::Colour(0xFF050608));
    g.fillRoundedRectangle(slot.expanded(1.5f), 3.0f);
    g.setColour(juce::Colour(0x28FFFFFF));
    g.drawRoundedRectangle(slot.expanded(1.5f), 3.0f, 0.8f);

    // 3D cylindrical shaded ribbed black modulation wheel
    const auto wheel = slot.reduced(2.5f, 3.0f);
    juce::ColourGradient cylGrad(juce::Colour(0xFF101317), wheel.getX(), wheel.getY(),
                                 juce::Colour(0xFF101317), wheel.getX(), wheel.getBottom(), false);
    cylGrad.addColour(0.24, juce::Colour(0xFF282E36));
    cylGrad.addColour(0.50, juce::Colour(draggingMod_ ? 0xFF444C57 : 0xFF3A414B));
    cylGrad.addColour(0.76, juce::Colour(0xFF242930));
    g.setGradientFill(cylGrad);
    g.fillRoundedRectangle(wheel, 2.0f);

    const float mod = std::clamp(snap_.modWheel, 0.0f, 1.0f);
    const float barY = wheel.getBottom() - 8.0f - mod * (wheel.getHeight() - 16.0f);

    // Horizontal knurled rubber ribs scrolling smoothly with modWheel
    {
        juce::Graphics::ScopedSaveState ss(g);
        g.reduceClipRegion(wheel.toNearestInt());
        const float ribOffset = -mod * 36.0f;
        for (float ry = wheel.getY() - 36.0f; ry < wheel.getBottom() + 36.0f; ry += 5.5f) {
            const float y = ry + ribOffset;
            g.setColour(juce::Colour(0x68000000));
            g.drawHorizontalLine(int(y), wheel.getX(), wheel.getRight());
            g.setColour(juce::Colour(0x22FFFFFF));
            g.drawHorizontalLine(int(y + 1.0f), wheel.getX(), wheel.getRight());
        }
    }

    // Crisp recessed white/cyan position marker bar on the wheel face
    const auto bar = juce::Rectangle<float>(wheel.getX() + 2.0f, barY - 2.2f, wheel.getWidth() - 4.0f, 4.4f);
    g.setColour(mod > 0.04f ? juce::Colour(0xFF7CF2FF) : juce::Colour(0xFFE0E6EC));
    g.fillRoundedRectangle(bar, 1.2f);

    // Tapered Kawai cyan depth wedge directly beside the Mod Wheel
    const float wx = slot.getRight() + 5.0f;
    const float wTop = slot.getY() + 3.0f;
    const float wBot = slot.getBottom() - 3.0f;
    juce::Path wedge;
    wedge.startNewSubPath(wx, wTop);
    wedge.lineTo(wx + 11.0f, wTop);
    wedge.lineTo(wx + 2.0f, wBot);
    wedge.lineTo(wx, wBot);
    wedge.closeSubPath();
    g.setColour(juce::Colour(0xFF19353E));
    g.fillPath(wedge);

    // Active illuminated cyan portion of wedge up to current modWheel depth
    if (mod > 0.01f) {
        juce::Graphics::ScopedSaveState ss(g);
        const float fillY = wBot - mod * (wBot - wTop);
        g.reduceClipRegion(int(wx), int(fillY), 14, int(wBot - fillY + 2.0f));
        g.setColour(juce::Colour(kColCyan));
        g.fillPath(wedge);
    }
    g.setColour(juce::Colour(0x8022C4DC));
    g.strokePath(wedge, juce::PathStrokeType(0.8f));

    // Fine horizontal graduation ticks along the cyan Mod wedge
    for (int s = 0; s <= 4; ++s) {
        const float gy = wBot - (float(s) / 4.0f) * (wBot - wTop);
        g.setColour(juce::Colour(0x88D8E4EE));
        g.drawHorizontalLine(int(std::lround(gy)), wx - 2.0f, wx + 2.0f);
    }

    g.setColour(juce::Colour(0xFFE0E5EA));
    g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    g.drawText("MOD", int(r.getX() - 4.0f), 714, int(r.getWidth() + 4.0f), 14,
               juce::Justification::centred, false);
}

void Sx240Panel::paintNamingStrip(juce::Graphics& g) {
    // Authentic 1984 Kawai SX-240 patch-naming legend printed directly above the 61 keys!
    const auto r = namingStripRect_;
    g.setColour(juce::Colour(0xFF121518));
    g.fillRect(r);

    constexpr const char* kKeyChars[51] = {
        "0","1","2","3","4","5","6","7","8","9",
        "A","B","C","D","E","F","G","H","I","J","K","L","M",
        "N","O","P","Q","R","S","T","U","V","W","X","Y","Z",
        "[","]","\"","$","%","&","<",">","*","+","-",".","/","=","?"
    };

    // Evenly distribute all 51 authentic patch-naming symbols across keys 0..50 (matching real SX-240 faceplate!)
    const float charSpanW = r.getWidth() - 196.0f;
    const float charPitch = charSpanW / 51.0f;
    g.setFont(juce::FontOptions(9.6f, juce::Font::bold));
    for (int k = 0; k < 51; ++k) {
        const float cx = r.getX() + 4.0f + (float(k) + 0.5f) * charPitch;
        const bool isLetter = (k >= 10 && k <= 35);
        g.setColour(isLetter ? juce::Colour(kColCyan) : juce::Colour(0xFFD6DCE2));
        g.drawText(kKeyChars[k], int(cx - 9.0f), int(r.getY() + 1.0f), 18, 15,
                   juce::Justification::centred, false);
    }

    // Authentic SPACE (cyan bar), CLEAR (yellow bar), BACK (white bar) over the top keys
    const auto drawCmd = [&](float x0, float w, const char* txt, juce::Colour barCol) {
        g.setColour(juce::Colour(0xFFDDE3E9));
        g.setFont(juce::FontOptions(8.2f, juce::Font::bold));
        g.drawText(txt, int(x0), int(r.getY() + 1.0f), int(w), 12, juce::Justification::centred, false);
        g.setColour(barCol);
        g.fillRect(x0 + 4.0f, r.getBottom() - 3.2f, w - 8.0f, 2.2f);
    };
    drawCmd(r.getRight() - 188.0f, 60.0f, "SPACE", juce::Colour(kColCyan));
    drawCmd(r.getRight() - 124.0f, 60.0f, "CLEAR", juce::Colour(kColGold));
    drawCmd(r.getRight() - 60.0f,  58.0f, "BACK",  juce::Colour(kColWhite));
}

void Sx240Panel::paintKeyboard(juce::Graphics& g) {
    const auto kb = keyboardRect_;

    // Recessed ebony keybed frame
    g.setColour(juce::Colour(0xFF07080A));
    g.fillRect(kb.expanded(2.0f, 2.0f));

    // Rich crimson velvet keybed felt strip at hinge (6px)
    const float feltH = 6.0f;
    juce::ColourGradient feltGrad(juce::Colour(0xFF3A070A), kb.getX(), kb.getY(),
                                  juce::Colour(0xFF7D161C), kb.getX(), kb.getY() + feltH, false);
    g.setGradientFill(feltGrad);
    g.fillRect(kb.getX(), kb.getY(), kb.getWidth(), feltH);

    const float whiteW = kb.getWidth() / 36.0f;
    const float keyY = kb.getY() + feltH;
    const float whiteH = kb.getHeight() - feltH;
    const float blackH = whiteH * 0.61f;
    const float blackW = whiteW * 0.60f;
    const float lipH = 11.0f;

    // Pass 1: 36 sculpted 3D vintage ivory white keys (C2..C7)
    int wIdx = 0;
    for (int k = 0; k < 61; ++k) {
        if (isBlackKeyInOctave(k % 12)) continue;
        const float x = kb.getX() + float(wIdx) * whiteW;
        const bool down = snap_.keysDown[k];
        const float pressShift = down ? 2.5f : 0.0f;
        const juce::Rectangle<float> kr(x + 0.65f, keyY, whiteW - 1.3f, whiteH - (down ? 0.0f : 1.0f));

        // Main key top surface
        juce::ColourGradient bodyGrad(
            down ? juce::Colour(0xFFFFE4A8) : juce::Colour(0xFFF6F2E9), kr.getX(), kr.getY(),
            down ? juce::Colour(0xFFE7AA44) : juce::Colour(0xFFE7E2D4), kr.getX(), kr.getBottom() - lipH, false);
        g.setGradientFill(bodyGrad);
        g.fillRoundedRectangle(kr, 2.0f);

        // Front beveled key lip (creates unmistakable 3D piano key depth!)
        const auto lip = juce::Rectangle<float>(kr.getX(), kr.getBottom() - lipH + pressShift * 0.5f,
                                                kr.getWidth(), lipH - pressShift * 0.5f);
        juce::ColourGradient lipGrad(
            down ? juce::Colour(0xFFD0902C) : juce::Colour(0xFFD2CBB9), lip.getX(), lip.getY(),
            down ? juce::Colour(0xFFA8701E) : juce::Colour(0xFFB7AF9C), lip.getX(), lip.getBottom(), false);
        g.setGradientFill(lipGrad);
        g.fillRoundedRectangle(lip, 1.5f);

        // Soft warm hinge shadow under red felt strip
        juce::ColourGradient topShad(juce::Colour(down ? 0x55221204 : 0x3C000000), kr.getX(), kr.getY(),
                                     juce::Colour(0x00000000), kr.getX(), kr.getY() + 18.0f, false);
        g.setGradientFill(topShad);
        g.fillRect(kr.withHeight(18.0f));

        // Crisp subtle specular ridge on left edge & key divider border
        g.setColour(juce::Colour(0x38FFFFFF));
        g.drawVerticalLine(int(kr.getX() + 1.0f), kr.getY() + 2.0f, kr.getBottom() - lipH);
        g.setColour(juce::Colour(0xFF1A1D21));
        g.drawRoundedRectangle(kr, 2.0f, 0.75f);

        // Subtle octave labels C2..C7
        if ((k % 12) == 0) {
            g.setColour(down ? juce::Colour(0xFF543008) : juce::Colour(0xFF7F7A6E));
            g.setFont(juce::FontOptions(8.4f, juce::Font::bold));
            g.drawText("C" + juce::String(2 + k / 12), int(kr.getX()), int(kr.getBottom() - lipH - 14.0f),
                       int(kr.getWidth()), 12, juce::Justification::centred, false);
        }
        ++wIdx;
    }

    // Pass 2: 25 sculpted 3D beveled obsidian-ebony black keys with cast shadows
    wIdx = 0;
    for (int k = 0; k < 61; ++k) {
        if (!isBlackKeyInOctave(k % 12)) {
            ++wIdx;
            continue;
        }
        const float x = kb.getX() + float(wIdx) * whiteW - blackW * 0.5f;
        const bool down = snap_.keysDown[k];
        const juce::Rectangle<float> kr(x, keyY, blackW, blackH);

        // Soft directional cast shadow onto adjacent white keys
        g.setColour(juce::Colour(down ? 0x26000000 : 0x50000000));
        g.fillRoundedRectangle(kr.translated(2.4f, down ? 1.5f : 4.0f), 2.0f);

        // Outer beveled ebony skirt
        juce::ColourGradient outerGrad(
            down ? juce::Colour(0xFF6B4C1E) : juce::Colour(0xFF2A2E35), kr.getX(), kr.getY(),
            down ? juce::Colour(0xFF2E1E0A) : juce::Colour(0xFF0A0C0F), kr.getX(), kr.getBottom(), false);
        g.setGradientFill(outerGrad);
        g.fillRoundedRectangle(kr, 2.0f);

        // Narrower top face catching studio light
        const auto topFace = juce::Rectangle<float>(kr.getX() + 2.2f, kr.getY() + 1.0f,
                                                    kr.getWidth() - 4.4f, kr.getHeight() - 12.0f);
        juce::ColourGradient topGrad(
            down ? juce::Colour(0xFFC88C34) : juce::Colour(0xFF3E444E), topFace.getX(), topFace.getY(),
            down ? juce::Colour(0xFF6E4A16) : juce::Colour(0xFF15181E), topFace.getX(), topFace.getBottom(), false);
        g.setGradientFill(topGrad);
        g.fillRoundedRectangle(topFace, 1.4f);

        // Crisp sloped front highlight on black key nose
        g.setColour(down ? juce::Colour(0x99FFD888) : juce::Colour(0x36FFFFFF));
        g.drawHorizontalLine(int(topFace.getBottom()), topFace.getX() + 1.0f, topFace.getRight() - 1.0f);
        g.setColour(juce::Colour(0xFF050608));
        g.drawRoundedRectangle(kr, 2.0f, 0.8f);
    }
}

void Sx240Panel::paintBottomKeyboardDeck(juce::Graphics& g) {
    // Recessed brushed left-cheek controller bay beside the 61-key keyboard
    const juce::Rectangle<float> cheek(42.0f, 529.0f, 174.0f, 210.0f);
    g.setColour(juce::Colour(0xFF14181C));
    g.fillRoundedRectangle(cheek, 3.0f);
    g.setColour(juce::Colour(0xFF2D343C));
    g.drawRoundedRectangle(cheek, 3.0f, 1.0f);

    // Warm Kawai yellow LFO bar above START & DISABLE buttons
    drawSectionBanner(g, { 54.0f, 538.0f, 84.0f, 13.0f }, "LFO", juce::Colour(kColGold), juce::Colour(0xFF14181C));

    paintPitchBender(g);
    paintModWheel(g);
    paintNamingStrip(g);
    paintKeyboard(g);
}

void Sx240Panel::paint(juce::Graphics& g) {
    const float sx = float(getWidth()) / float(kLogicalW);
    const float sy = float(getHeight()) / float(currentLogicalH());
    g.saveState();
    g.addTransform(juce::AffineTransform::scale(sx, sy));

    if (keyboardVisible_) {
        g.drawImageAt(surfaceCache_, 0, 0);
    } else {
        g.drawImage(surfaceCache_, 0, 0, kLogicalW, kNoKbH, 0, 0, kLogicalW, kNoKbH);
    }

    paintTopBar(g);
    paintRearLegend(g);
    paintMainDeck(g);
    paintParameterMatrix(g);
    if (keyboardVisible_) {
        paintBottomKeyboardDeck(g);
    }

    // Render all tactile 3D Kawai pushbuttons on top of panel & cheek decks
    for (int i = 0; i < int(hwButtons_.size()); ++i) {
        if (!keyboardVisible_ && hwButtons_[i].rect.getY() >= float(kNoKbH)) continue;
        paintHwButton(g, hwButtons_[i], activeHwBtn_ == i, hoverHwBtn_ == i);
    }

    g.restoreState();
}

int Sx240Panel::hitTestHwButton(juce::Point<float> p) const {
    for (int i = 0; i < int(hwButtons_.size()); ++i) {
        if (!keyboardVisible_ && hwButtons_[i].rect.getY() >= float(kNoKbH)) continue;
        if (hwButtons_[i].rect.expanded(2.0f).contains(p)) return i;
    }
    return -1;
}

int Sx240Panel::hitTestUtilButton(juce::Point<float> p) const {
    for (int i = 0; i < int(utilButtons_.size()); ++i) {
        if (utilButtons_[i].rect.contains(p)) return i;
    }
    return -1;
}

int Sx240Panel::hitTestParamCell(juce::Point<float> p) const {
    for (int i = 0; i < 42; ++i) {
        if (paramCellRects_[i].contains(p)) return i;
    }
    return -1;
}

int Sx240Panel::hitTestKey(juce::Point<float> p) const {
    if (!keyboardVisible_) return -1;
    const auto kb = keyboardRect_;
    if (!kb.contains(p)) return -1;
    const float whiteW = kb.getWidth() / 36.0f;
    const float keyY = kb.getY() + 6.0f;
    const float blackH = (kb.getHeight() - 6.0f) * 0.61f;
    const float blackW = whiteW * 0.60f;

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
    if (qwertyEnabled_) grabKeyboardFocus();
    const auto p = toLogical(e.position);
    const bool contextClick = e.mods.isPopupMenu() || e.mods.isAltDown();

    if (const int u = hitTestUtilButton(p); u >= 0) {
        handleUtilAction(utilButtons_[u].id);
        return;
    }

    if (volSliderRect_.expanded(6.0f).contains(p)) {
        if (contextClick) {
            proc_.midiCc().showMenu("master_vol", *this);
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
            proc_.midiCc().showMenu("lower_vol", *this);
            return;
        }
        draggingLowerVol_ = true;
        beginGestureFor("lower_vol");
        sliderDragNorm_ = verticalSliderNorm(lowerSliderRect_, p.y);
        sliderDragLastY_ = p.y;
        proc_.uiSetLowerVolume(sliderDragNorm_);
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

    if (wheelRect_.expanded(10.0f).contains(p)) {
        draggingWheel_ = true;
        wheelDragAccum_ = 0.0f;
        lastDragY_ = p.y;
        return;
    }

    if (keyboardVisible_ && benderRect_.expanded(4.0f).contains(p)) {
        draggingBender_ = true;
        proc_.uiSetPitchBendLever(benderLeverNorm(benderRect_, p.x));
        return;
    }

    if (keyboardVisible_ && modWheelRect_.expanded(4.0f).contains(p)) {
        draggingMod_ = true;
        sliderDragNorm_ = modWheelNorm(modWheelRect_, p.y);
        sliderDragLastY_ = p.y;
        proc_.uiSetModWheel(sliderDragNorm_);
        return;
    }

    if (const int hb = hitTestHwButton(p); hb >= 0) {
        activeHwBtn_ = hb;
        proc_.uiSetPanelButton(hwButtons_[hb].row, hwButtons_[hb].bit, true);
        repaint();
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
        // Phase 1 fix: Shift = FINE drag (3x slower detent precision), never 5x coarse!
        const float pxPerDetent = e.mods.isShiftDown() ? 16.5f : 5.5f;
        const int steps = int(wheelDragAccum_ / pxPerDetent);
        if (steps != 0) {
            wheelDragAccum_ -= float(steps) * pxPerDetent;
            wheelAngle_ += float(steps) * 0.24f;
            proc_.uiQueueWheel(steps);
            repaint();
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
        if (k >= 0 && k != mouseKeyDown_) {
            proc_.uiSetKey(mouseKeyDown_, false);
            mouseKeyDown_ = k;
            proc_.uiSetKey(mouseKeyDown_, true);
        }
    }
}

void Sx240Panel::mouseUp(const juce::MouseEvent&) {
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
        proc_.uiSetPanelButton(hwButtons_[activeHwBtn_].row, hwButtons_[activeHwBtn_].bit, false);
        activeHwBtn_ = -1;
        repaint();
    }
    if (mouseKeyDown_ >= 0) {
        proc_.uiSetKey(mouseKeyDown_, false);
        mouseKeyDown_ = -1;
    }
}

void Sx240Panel::mouseDoubleClick(const juce::MouseEvent& e) {
    const auto p = toLogical(e.position);
    if (keyboardVisible_ && modWheelRect_.expanded(4.0f).contains(p)) {
        proc_.uiSetModWheel(0.0f);
        return;
    }
    if (volSliderRect_.expanded(6.0f).contains(p)) {
        beginGestureFor("master_vol");
        proc_.uiSetMasterVolume(0.85f);
        endGesture();
        return;
    }
    if (lowerSliderRect_.expanded(6.0f).contains(p)) {
        beginGestureFor("lower_vol");
        proc_.uiSetLowerVolume(1.0f);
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
        repaint();
    }
    if (!onHoverInfo) return;
    if (volSliderRect_.expanded(6.0f).contains(p)) {
        onHoverInfo("Master Volume", juce::String(juce::roundToInt(snap_.masterVolume * 100.0f)) + "%",
                    proc_.midiCc().assignment("master_vol"), proc_.midiCc().isLocked("master_vol"),
                    proc_.midiCc().isLearning("master_vol"), "Drag to adjust, Shift=fine, double-click=reset, right-click=Lock/CC");
        return;
    }
    if (lowerSliderRect_.expanded(6.0f).contains(p)) {
        onHoverInfo("Lower Volume", juce::String(juce::roundToInt(snap_.lowerVolume * 100.0f)) + "%",
                    proc_.midiCc().assignment("lower_vol"), proc_.midiCc().isLocked("lower_vol"),
                    proc_.midiCc().isLearning("lower_vol"), "Lower layer output balance");
        return;
    }
    if (wheelRect_.expanded(10.0f).contains(p)) {
        onHoverInfo("Increment Wheel", snap_.vfdAscii, -1, false, false, "Drag or scroll to adjust selected parameter (Shift=fine)");
        return;
    }
    if (np >= 0) {
        const auto& info = kParamCells[np];
        const juce::String nm = (info.line2[0] != '\0') ? (juce::String(info.line1) + " " + info.line2) : juce::String(info.line1);
        onHoverInfo("SX-240 Parameter", nm, -1, false, false, "Click to select parameter on hardware front panel");
        return;
    }
    onHoverInfo({}, {}, -1, false, false, {});
}

void Sx240Panel::mouseExit(const juce::MouseEvent&) {
    hoverHwBtn_ = hoverUtilBtn_ = hoverParamCell_ = -1;
    if (onHoverInfo) onHoverInfo({}, {}, -1, false, false, {});
    repaint();
}

void Sx240Panel::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    if (!scrollWheelEnabled_ || std::fabs(wheel.deltaY) < 1e-4f) return;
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
    if (keyboardVisible_ && modWheelRect_.expanded(6.0f).contains(p)) {
        proc_.uiSetModWheel(std::clamp(snap_.modWheel + wheel.deltaY * 0.12f * fineScale, 0.0f, 1.0f));
        return;
    }
    if (wheelRect_.expanded(24.0f).contains(p) || vfdRect_.contains(p) || matrixAreaRect_.contains(p)) {
        const int dir = (wheel.deltaY > 0.0f) ? 1 : ((wheel.deltaY < 0.0f) ? -1 : 0);
        if (dir != 0) {
            wheelAngle_ += float(dir) * 0.28f;
            proc_.uiQueueWheel(dir);
            repaint();
        }
    }
}

bool Sx240Panel::keyPressed(const juce::KeyPress&) {
    return false;
}

bool Sx240Panel::keyStateChanged(bool /*isKeyDown*/) {
    if (!qwertyEnabled_) return false;
    struct KeyMap { int vk; int keyIdx; };
    static constexpr KeyMap kMap[] = {
        {'Z', 12}, {'S', 13}, {'X', 14}, {'D', 15}, {'C', 16}, {'V', 17},
        {'G', 18}, {'B', 19}, {'H', 20}, {'N', 21}, {'J', 22}, {'M', 23},
        {'Q', 24}, {'2', 25}, {'W', 26}, {'3', 27}, {'E', 28}, {'R', 29},
        {'5', 30}, {'T', 31}, {'6', 32}, {'Y', 33}, {'7', 34}, {'U', 35}, {'I', 36}
    };
    bool changed = false;
    for (const auto& km : kMap) {
        const bool down = juce::KeyPress::isKeyCurrentlyDown(km.vk);
        if (down != qwertyKeys_[km.keyIdx]) {
            qwertyKeys_[km.keyIdx] = down;
            proc_.uiSetKey(km.keyIdx, down);
            changed = true;
        }
    }
    return changed;
}

void Sx240Panel::handleUtilAction(const juce::String& id) {
    if (id == "fw") {
        if (!snap_.hasStockRom) return;
        const auto next = (snap_.firmware == OpenAmSx240Processor::FirmwareVariant::Tauntek)
                        ? OpenAmSx240Processor::FirmwareVariant::Stock
                        : OpenAmSx240Processor::FirmwareVariant::Tauntek;
        proc_.uiSwitchFirmware(next);
        return;
    }
    if (id == "rom")     { openRomChooser(); return; }
    if (id == "loadsyx") { openSysexLoadChooser(); return; }
    if (id == "savesyx") { openSysexSaveChooser(); return; }
    if (id == "clksync") { proc_.uiSetHostClockSync(!snap_.hostClockSync); return; }
    if (id == "reboot")  { proc_.uiReboot(false); return; }
    if (id == "editor")  { if (onToggleParamOverlay) onToggleParamOverlay(); return; }
    if (id == "swap")    { proc_.swapUpperLower(); }
}

void Sx240Panel::showPatchPopupMenu() {
    const auto names = proc_.getAllPatchNames();
    juce::PopupMenu menu;
    for (int bank = 0; bank < 6; ++bank) {
        juce::PopupMenu sub;
        const char bChar = char('A' + bank);
        for (int n = 0; n < 8; ++n) {
            const int p = bank * 8 + n;
            const juce::String item = juce::String::formatted("%c-%d  %s", bChar, n + 1, names[p].c_str());
            sub.addItem(p + 1, item);
        }
        menu.addSubMenu(juce::String("Bank ") + bChar, sub);
    }
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                       [this](int chosen) {
                           if (chosen >= 1 && chosen <= 48) {
                               proc_.uiSelectProgram(chosen - 1);
                           }
                       });
}

void Sx240Panel::openRomChooser() {
    fileChooser_ = std::make_unique<juce::FileChooser>(
        "Select Kawai SX-240 Master (16KB) or Slave (8KB) EPROM Binary",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("Downloads"),
        "*.bin;*.rom");
    fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this](const juce::FileChooser& fc) {
                                  const auto f = fc.getResult();
                                  if (!f.existsAsFile()) return;
                                  const auto sz = f.getSize();
                                  if (sz == 8192) {
                                      proc_.loadRomsFromFiles({}, f, false);
                                      return;
                                  }
                                  if (sz == 16384 || sz == 32768) {
                                      const bool looksStock = f.getFileName().containsIgnoreCase("stock") ||
                                                              f.getFileName().containsIgnoreCase("Binary");
                                      proc_.loadRomsFromFiles(f, {}, looksStock);
                                  }
                              });
}

void Sx240Panel::openSysexLoadChooser() {
    fileChooser_ = std::make_unique<juce::FileChooser>(
        "Load Kawai SX-240 SysEx Patch / Sequence Dump (.syx)",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
        "*.syx");
    fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this](const juce::FileChooser& fc) {
                                  const auto f = fc.getResult();
                                  if (f.existsAsFile()) proc_.loadSysexFile(f);
                              });
}

void Sx240Panel::openSysexSaveChooser() {
    fileChooser_ = std::make_unique<juce::FileChooser>(
        "Export All 48 Patches to Kawai SX-240 SysEx (.syx)",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("sx240_bank.syx"),
        "*.syx");
    fileChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                              [this](const juce::FileChooser& fc) {
                                  const auto f = fc.getResult();
                                  if (f != juce::File{}) proc_.savePatchesSysexFile(f);
                              });
}

} // namespace sx240ui
