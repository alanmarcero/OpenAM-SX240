#include "Sx240Panel.h"
#include <algorithm>
#include <cmath>

namespace sx240ui {

namespace {

// Exact 42-parameter Kawai SX-240 matrix definition (decoded directly from Master ROM 0x22FC & 0x2060..0x22DF)
struct ParamCellInfo {
    const char* name;
    const char* sub;
    uint8_t ledByte; // 1..6 in panel_.paramLeds[]
    uint8_t ledBit;  // 0..7
    uint32_t groupColor;
};

constexpr uint32_t kColAssign = 0xFF3B82F6; // Kawai Blue
constexpr uint32_t kColDco1   = 0xFF14B8C4; // Electric Cyan
constexpr uint32_t kColDco2   = 0xFFE59A2B; // Warm Amber
constexpr uint32_t kColVcf    = 0xFFE85C3A; // SSM2044 Orange-Red
constexpr uint32_t kColVca    = 0xFF2BC47B; // Ensemble Emerald

constexpr ParamCellInfo kParamCells[42] = {
    // ROW 0 (Top row, cols 0..20)
    { "CHORD",    "ON/OF",  6, 7, kColAssign }, // 0  (0x86)
    { "KEY ASGN", "P8/4/M", 5, 7, kColAssign }, // 1  (0x85)
    { "PORTA",    "SPEED",  1, 7, kColAssign }, // 2  (0x81)
    { "SAW",      "ON/OF",  6, 6, kColDco1   }, // 3  (0x76)
    { "PULSE",    "PW/PWM", 5, 6, kColDco1   }, // 4  (0x75)
    { "PW/PWM",   "0-99",   1, 6, kColDco1   }, // 5  (0x71)
    { "SUB OSC",  "ON/OF",  6, 5, kColDco1   }, // 6  (0x66)
    { "COARSE",   "DCO-2",  1, 4, kColDco2   }, // 7  (0x51)
    { "FINE",     "DCO-2",  1, 5, kColDco2   }, // 8  (0x61)
    { "NOISE",    "LEVEL",  1, 3, kColDco2   }, // 9  (0x41)
    { "BRASS",    "RING",   6, 4, kColDco2   }, // 10 (0x56)
    { "CUTOFF",   "FREQ",   1, 2, kColVcf    }, // 11 (0x31)
    { "RESONA",   "Q/OSC",  1, 1, kColVcf    }, // 12 (0x21)
    { "VCF-EG",   "AMT",    1, 0, kColVcf    }, // 13 (0x11)
    { "F-KCV",    "TRACK",  2, 7, kColVcf    }, // 14 (0x82)
    { "F-LFO",    "AMT",    2, 6, kColVcf    }, // 15 (0x72)
    { "F-BEND",   "AMT",    2, 5, kColVcf    }, // 16 (0x62)
    { "A-LFO",    "TREM",   2, 4, kColVca    }, // 17 (0x52)
    { "VCA-EG",   "LEVEL",  2, 3, kColVca    }, // 18 (0x42)
    { "HPF",      "FREQ",   2, 2, kColVca    }, // 19 (0x32)
    { "ENSEM",    "BBD",    6, 3, kColVca    }, // 20 (0x46)

    // ROW 1 (Bottom row, cols 0..20)
    { "SPLIT",    "6/4/2",  5, 5, kColAssign }, // 21 (0x65)
    { "BEAT",     "4/3/1",  5, 4, kColAssign }, // 22 (0x55)
    { "TEMPO",    "SEQ",    3, 7, kColAssign }, // 23 (0x83)
    { "RANGE",    "16/8/4", 5, 3, kColDco1   }, // 24 (0x45)
    { "O-LFO",    "VIBR",   3, 6, kColDco1   }, // 25 (0x73)
    { "AUTBND",   "PITCH",  3, 5, kColDco1   }, // 26 (0x63)
    { "O-BEND",   "RANGE",  3, 4, kColDco1   }, // 27 (0x53)
    { "DCO-2",    "ON/OF",  6, 2, kColDco2   }, // 28 (0x36)
    { "LFOSPD",   "RATE",   3, 3, kColDco2   }, // 29 (0x43)
    { "DELAY",    "LFO",    3, 2, kColDco2   }, // 30 (0x33)
    { "L-WAVE",   "T/S/P",  5, 2, kColDco2   }, // 31 (0x35)
    { "REVSE",    "LFO",    6, 1, kColVcf    }, // 32 (0x26)
    { "F-ATAK",   "VCF",    3, 1, kColVcf    }, // 33 (0x23)
    { "F-DCAY",   "VCF",    3, 0, kColVcf    }, // 34 (0x13)
    { "F-SUST",   "VCF",    4, 7, kColVcf    }, // 35 (0x84)
    { "F-RLS",    "VCF",    4, 6, kColVcf    }, // 36 (0x74)
    { "L-TRG",    "SYNC",   6, 0, kColVcf    }, // 37 (0x16)
    { "A-ATAK",   "VCA",    4, 5, kColVca    }, // 38 (0x64)
    { "A-DCAY",   "VCA",    4, 4, kColVca    }, // 39 (0x54)
    { "A-SUST",   "VCA",    4, 3, kColVca    }, // 40 (0x44)
    { "A-RLS",    "VCA",    4, 2, kColVca    }  // 41 (0x34)
};

bool isBlackKeyInOctave(int noteInOct) {
    return noteInOct == 1 || noteInOct == 3 || noteInOct == 6 || noteInOct == 8 || noteInOct == 10;
}

} // namespace

Sx240Panel::Sx240Panel(OpenAmSx240Processor& proc) : proc_(proc) {
    setWantsKeyboardFocus(true);
    buildGeometry();
    refreshSnapshot();
    startTimerHz(30);
}

Sx240Panel::~Sx240Panel() {
    stopTimer();
}

void Sx240Panel::refreshSnapshot() {
    snap_ = proc_.getUiSnapshot();
}

void Sx240Panel::timerCallback() {
    refreshSnapshot();
    repaint();
}

void Sx240Panel::buildGeometry() {
    hwButtons_.clear();
    utilButtons_.clear();

    topBarRect_ = { 0.0f, 0.0f, float(kLogicalW), 34.0f };

    // Top studio bar utility buttons
    utilButtons_.push_back({ "fw",      "TAUNTEK OS", { 166.0f, 6.0f, 108.0f, 22.0f } });
    utilButtons_.push_back({ "rom",     "LOAD ROM",   { 282.0f, 6.0f, 76.0f,  22.0f } });
    utilButtons_.push_back({ "loadsyx", "LOAD .SYX",  { 364.0f, 6.0f, 78.0f,  22.0f } });
    utilButtons_.push_back({ "savesyx", "SAVE .SYX",  { 448.0f, 6.0f, 78.0f,  22.0f } });
    utilButtons_.push_back({ "clksync", "CLKI SYNC",  { 532.0f, 6.0f, 78.0f,  22.0f } });
    utilButtons_.push_back({ "reboot",  "REBOOT",     { 616.0f, 6.0f, 62.0f,  22.0f } });

    voiceLedsRect_ = { 808.0f, 5.0f, 186.0f, 24.0f };
    scopeRect_     = { 1004.0f, 5.0f, 134.0f, 24.0f };
    volKnobRect_   = { 1218.0f, 4.0f, 26.0f, 26.0f };

    // ==================== UPPER CONTROL DECK (y = 34..216) ====================
    // Left Section: Mode / Key Assign buttons (Row 1: 0x2101, LEDs in 0x2401)
    auto addHw = [&](const char* lbl, const char* sub, float x, float y, float w, float h,
                     int row, int bit, int ledByte, int ledBit,
                     juce::Colour accent = juce::Colour(0xFF38404B), bool hold = false) {
        hwButtons_.push_back({ lbl, sub, { x, y, w, h }, row, bit, ledByte, ledBit, accent, hold });
    };

    // Row 1 buttons (Performance / Split / Dual / Lower / Oct / Porta / Gliss)
    const float lx = 24.0f;
    const float ly1 = 114.0f;
    const float ly2 = 160.0f;
    const float bw = 64.0f, bh = 38.0f, bg = 6.0f;

    addHw("SPLIT",  "ZONE",  lx + 0*(bw+bg), ly1, bw, bh, 1, 6, 1, 6, juce::Colour(0xFF28558A));
    addHw("DUAL",   "LAYER", lx + 1*(bw+bg), ly1, bw, bh, 1, 5, 1, 5, juce::Colour(0xFF28558A));
    addHw("LOWER",  "EDIT",  lx + 2*(bw+bg), ly1, bw, bh, 1, 7, 1, 7, juce::Colour(0xFF8A4F1E));
    addHw("OCT +1", "LOWER", lx + 3*(bw+bg), ly1, bw, bh, 1, 4, 1, 4, juce::Colour(0xFF424B58));

    addHw("PORTA",  "ON/OF", lx + 0*(bw+bg), ly2, bw, bh, 1, 1, 1, 1);
    addHw("GLISS",  "STEP",  lx + 1*(bw+bg), ly2, bw, bh, 1, 0, 1, 0);
    addHw("HOLD U", "UPPER", lx + 2*(bw+bg), ly2, bw, bh, 1, 2, 1, 2);
    addHw("HOLD L", "LOWER", lx + 3*(bw+bg), ly2, bw, bh, 1, 3, 1, 3);

    // Center-Left: VFD Display + Bank A-F + Program 1-8
    vfdRect_ = { 334.0f, 56.0f, 342.0f, 62.0f };

    // Bank A-F (Row 3 bits 7..2, LEDs in 0x2403 bits 7..2)
    const char* bankLbl[6] = { "A", "B", "C", "D", "E", "F" };
    for (int i = 0; i < 6; ++i) {
        addHw(bankLbl[i], "BANK", 334.0f + i * 44.0f, 128.0f, 39.0f, 32.0f,
              3, 7 - i, 3, 7 - i, juce::Colour(0xFF2D4363));
    }
    // Memory Protect switch + WRITE / COPY / TAPE / TUNE right beside Bank row
    memProtectRect_ = { 606.0f, 128.0f, 70.0f, 32.0f };

    // Program 1-8 (Row 4 bits 7..0, LEDs in 0x2404 bits 7..0)
    for (int i = 0; i < 8; ++i) {
        addHw(juce::String(i + 1).toRawUTF8(), "", 334.0f + i * 43.0f, 166.0f, 38.0f, 34.0f,
              4, 7 - i, 4, 7 - i, juce::Colour(0xFF283445));
    }

    // Center-Right: DATA ENTRY INCREMENT WHEEL + Parameter Scroll + Memory Edit
    wheelRect_ = { 718.0f, 54.0f, 88.0f, 88.0f };

    // Parameter Scroll buttons (Row 0: LEFT=bit6, UP/DN=bit5, RIGHT=bit4, FAST=bit7)
    addHw("<",    "LEFT",  698.0f, 162.0f, 40.0f, 38.0f, 0, 6, -1, -1, juce::Colour(0xFF245468));
    addHw("^/v",  "ROW",   742.0f, 162.0f, 40.0f, 38.0f, 0, 5, -1, -1, juce::Colour(0xFF245468));
    addHw(">",    "RIGHT", 786.0f, 162.0f, 40.0f, 38.0f, 0, 4, -1, -1, juce::Colour(0xFF245468));
    addHw("FAST", "x5",    832.0f, 162.0f, 44.0f, 38.0f, 0, 7, 0, 7, juce::Colour(0xFF7A3528), true);

    // Memory / Utility Hardware Buttons (WRITE, COPY, TAPE/SYX, TUNE)
    addHw("WRITE", "NAME",  832.0f, 60.0f, 56.0f, 38.0f, 0, 3, 0, 3, juce::Colour(0xFF8B2525));
    addHw("COPY",  "EXCH",  894.0f, 60.0f, 52.0f, 38.0f, 0, 1, 0, 1, juce::Colour(0xFF474E5A));
    addHw("TAPE",  "SYSEX", 832.0f, 108.0f, 56.0f, 38.0f, 0, 2, -1, -1, juce::Colour(0xFF3E4A59));
    addHw("TUNE",  "440Hz", 894.0f, 108.0f, 52.0f, 38.0f, 5, 0, 5, 0, juce::Colour(0xFF3E4A59));

    // Right Section: POLYPHONIC SEQUENCER + LFO ON/OFF (Row 2: 0x2102, LEDs in 0x2402)
    const float sx = 978.0f;
    addHw("REC",   "SEQ",   sx + 0*70.0f, 68.0f,  64.0f, 42.0f, 2, 0, 2, 0, juce::Colour(0xFF912424));
    addHw("PLAY",  "SEQ",   sx + 1*70.0f, 68.0f,  64.0f, 42.0f, 2, 1, 2, 1, juce::Colour(0xFF226B46));
    addHw("EX CLK","TEMPO", sx + 2*70.0f, 68.0f,  64.0f, 42.0f, 2, 2, 2, 2, juce::Colour(0xFF384658));
    addHw("LFO",   "ON/OF", sx + 3*70.0f, 68.0f,  64.0f, 42.0f, 2, 6, 2, 6, juce::Colour(0xFF1D626E));

    addHw("REST",  "STEP",  sx + 0*70.0f, 122.0f, 64.0f, 42.0f, 2, 3, -1, -1, juce::Colour(0xFF38404B));
    addHw("CLEAR", "STOP",  sx + 1*70.0f, 122.0f, 64.0f, 42.0f, 2, 4, -1, -1, juce::Colour(0xFF38404B));
    addHw("MEM",   "1-8",   sx + 2*70.0f, 122.0f, 64.0f, 42.0f, 2, 5, 2, 5, juce::Colour(0xFF38404B));
    // Mod trigger is placed down by the Pitch Bender on the left cheek!
    addHw("MOD",   "TRIG",  26.0f, 408.0f, 114.0f, 34.0f, 2, 7, 2, 7, juce::Colour(0xFF1F5D6B), true);

    // ==================== 2 x 21 PARAMETER MATRIX (y = 216..388) ====================
    matrixAreaRect_ = { 18.0f, 218.0f, float(kLogicalW) - 36.0f, 166.0f };
    float cellW = (matrixAreaRect_.getWidth() - 16.0f) / 21.0f;
    float rowH = 58.0f;
    float r0Y = matrixAreaRect_.getY() + 34.0f;
    float r1Y = r0Y + rowH + 8.0f;
    for (int col = 0; col < 21; ++col) {
        float cx = matrixAreaRect_.getX() + 8.0f + col * cellW;
        paramCellRects_[col]      = { cx + 1.5f, r0Y, cellW - 3.0f, rowH };
        paramCellRects_[21 + col] = { cx + 1.5f, r1Y, cellW - 3.0f, rowH };
    }

    // ==================== BOTTOM CONTROLLER + 61-KEY KEYBOARD (y = 392..568) ====================
    benderRect_   = { 26.0f, 456.0f, 114.0f, 62.0f };
    keyboardRect_ = { 156.0f, 398.0f, 1106.0f, 166.0f };
}

void Sx240Panel::resized() {}

void Sx240Panel::paintLed(juce::Graphics& g, juce::Point<float> c, float r, bool on, juce::Colour onColor) {
    // Dark recessed bezel ring
    g.setColour(juce::Colour(0xFF0B0D10));
    g.fillEllipse(c.x - r - 1.2f, c.y - r - 1.2f, (r + 1.2f) * 2.0f, (r + 1.2f) * 2.0f);
    if (on) {
        g.setColour(onColor.withAlpha(0.32f));
        g.fillEllipse(c.x - r * 2.1f, c.y - r * 2.1f, r * 4.2f, r * 4.2f);
        g.setColour(onColor);
        g.fillEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f);
        g.setColour(juce::Colour(0xCCFFFFFF));
        g.fillEllipse(c.x - r * 0.45f, c.y - r * 0.55f, r * 0.6f, r * 0.6f);
    } else {
        g.setColour(onColor.darker(3.6f).withAlpha(0.7f));
        g.fillEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f);
    }
}

void Sx240Panel::paintHwButton(juce::Graphics& g, const HwButton& b, bool pressed, bool hovered) {
    auto r = b.rect;
    bool ledOn = false;
    if (b.ledByte >= 0 && b.ledByte < 8 && b.ledBit >= 0 && b.ledBit < 8) {
        ledOn = (snap_.panel.panelLeds[b.ledByte] & (1u << b.ledBit)) != 0;
    }

    // Shadow / well
    g.setColour(juce::Colour(0xFF0A0C0F));
    g.fillRoundedRectangle(r.expanded(1.0f), 4.0f);

    auto cap = pressed ? r.reduced(1.0f, 1.0f).translated(0.0f, 1.0f) : r;
    juce::Colour topCol = b.accent.brighter(hovered ? 0.18f : 0.05f);
    juce::Colour botCol = b.accent.darker(0.35f);
    if (pressed) {
        topCol = topCol.darker(0.25f);
        botCol = botCol.darker(0.15f);
    }
    juce::ColourGradient grad(topCol, cap.getX(), cap.getY(), botCol, cap.getX(), cap.getBottom(), false);
    g.setGradientFill(grad);
    g.fillRoundedRectangle(cap, 3.5f);

    // Subtle specular top bevel
    g.setColour(juce::Colour(pressed ? 0x18FFFFFF : 0x35FFFFFF));
    g.drawRoundedRectangle(cap.reduced(0.5f), 3.5f, 1.0f);

    // Embedded rectangular hardware LED indicator at top of keycap (classic 1984 Kawai style!)
    if (b.ledByte >= 0) {
        auto ledRect = juce::Rectangle<float>(cap.getCentreX() - 7.0f, cap.getY() + 4.0f, 14.0f, 4.0f);
        if (ledOn) {
            g.setColour(juce::Colour(0x45FF3828));
            g.fillRoundedRectangle(ledRect.expanded(3.0f, 2.5f), 3.0f);
            g.setColour(juce::Colour(0xFFFF3A28));
            g.fillRoundedRectangle(ledRect, 1.5f);
            g.setColour(juce::Colour(0xAAFFD0C0));
            g.fillRoundedRectangle(ledRect.reduced(3.0f, 1.0f), 1.0f);
        } else {
            g.setColour(juce::Colour(0xFF2A1414));
            g.fillRoundedRectangle(ledRect, 1.5f);
        }
    }

    // Crisp silkscreen label
    float textTop = (b.ledByte >= 0) ? cap.getY() + 9.0f : cap.getY() + 3.0f;
    float textH = cap.getBottom() - textTop - 2.0f;
    if (b.subLabel.isEmpty()) {
        g.setColour(juce::Colour(0xFFF0F4F8));
        g.setFont(juce::FontOptions(12.5f, juce::Font::bold));
        g.drawText(b.label, int(cap.getX()), int(textTop), int(cap.getWidth()), int(textH),
                   juce::Justification::centred, false);
    } else {
        g.setColour(juce::Colour(0xFFF2F5F9));
        g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
        g.drawText(b.label, int(cap.getX()), int(textTop), int(cap.getWidth()), int(textH * 0.58f),
                   juce::Justification::centred, false);
        g.setColour(juce::Colour(0xFFA7B4C4));
        g.setFont(juce::FontOptions(8.5f, juce::Font::plain));
        g.drawText(b.subLabel, int(cap.getX()), int(textTop + textH * 0.50f), int(cap.getWidth()), int(textH * 0.48f),
                   juce::Justification::centred, false);
    }
}

void Sx240Panel::paintTopBar(juce::Graphics& g) {
    juce::ColourGradient barGrad(juce::Colour(0xFF13161C), 0.0f, 0.0f,
                                 juce::Colour(0xFF0D0F14), 0.0f, topBarRect_.getBottom(), false);
    g.setGradientFill(barGrad);
    g.fillRect(topBarRect_);
    g.setColour(juce::Colour(0xFF282F3B));
    g.drawHorizontalLine(int(topBarRect_.getBottom()) - 1, 0.0f, float(kLogicalW));

    // Plugin title + ROM health LED
    paintLed(g, { 16.0f, 17.0f }, 4.2f, snap_.romsLoaded,
             snap_.romsLoaded ? juce::Colour(0xFF2CF7B0) : juce::Colour(0xFFFF4040));
    g.setColour(juce::Colour(0xFFE5ECF4));
    g.setFont(juce::FontOptions(12.5f, juce::Font::bold));
    g.drawText("OPENAM-SX240", 28, 6, 128, 22, juce::Justification::centredLeft, false);

    // Utility pills
    for (int i = 0; i < int(utilButtons_.size()); ++i) {
        const auto& ub = utilButtons_[i];
        juce::String lbl = ub.label;
        bool active = false;
        if (ub.id == "fw") {
            lbl = (snap_.firmware == OpenAmSx240Processor::FirmwareVariant::Tauntek)
                ? "TAUNTEK OS" : "STOCK 1984";
            active = true;
        } else if (ub.id == "clksync") {
            active = snap_.hostClockSync;
        }
        bool hov = (hoverUtilBtn_ == i);
        g.setColour(active ? juce::Colour(0xFF1A3A48)
                           : (hov ? juce::Colour(0xFF262D38) : juce::Colour(0xFF1A1F28)));
        g.fillRoundedRectangle(ub.rect, 4.0f);
        g.setColour(active ? juce::Colour(0xFF34D2C8) : juce::Colour(0xFF353E4D));
        g.drawRoundedRectangle(ub.rect, 4.0f, 1.0f);
        g.setColour(active ? juce::Colour(0xFF9DFDF4) : juce::Colour(0xFFC8D3E0));
        g.setFont(juce::FontOptions(10.5f, juce::Font::bold));
        g.drawText(lbl, ub.rect.toNearestInt(), juce::Justification::centred, false);
    }

    // Status text
    g.setColour(juce::Colour(0xFF7B8A9C));
    g.setFont(juce::FontOptions(10.0f, juce::Font::plain));
    g.drawText(snap_.statusText, 686, 6, 118, 22, juce::Justification::centredLeft, true);

    // 8 live SSM2044 Voice LEDs (V1..V8)
    g.setColour(juce::Colour(0xFF101318));
    g.fillRoundedRectangle(voiceLedsRect_, 4.0f);
    g.setColour(juce::Colour(0xFF252C36));
    g.drawRoundedRectangle(voiceLedsRect_, 4.0f, 1.0f);
    g.setColour(juce::Colour(0xFF7C8B9E));
    g.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    g.drawText("VOICES", int(voiceLedsRect_.getX()) + 5, int(voiceLedsRect_.getY()), 42, 24,
               juce::Justification::centredLeft, false);
    for (int v = 0; v < 8; ++v) {
        float vx = voiceLedsRect_.getX() + 52.0f + v * 16.5f;
        float env = std::clamp(snap_.voiceEnvs[v], 0.0f, 1.0f);
        bool active = ((snap_.activeVoices >> v) & 1) != 0 || env > 0.02f;
        juce::Colour c = (v >= 4 && ((snap_.panel.panelLeds[1] & 0x60) != 0))
                       ? juce::Colour(0xFFFFA52E)  // Lower voices amber in Split/Dual!
                       : juce::Colour(0xFF2BF7D2); // Upper voices cyan!
        paintLed(g, { vx, voiceLedsRect_.getCentreY() }, 3.8f, active, c.withAlpha(0.35f + 0.65f * env));
    }

    // Live stereo oscilloscope strip
    g.setColour(juce::Colour(0xFF071114));
    g.fillRoundedRectangle(scopeRect_, 4.0f);
    g.setColour(juce::Colour(0xFF1F3238));
    g.drawRoundedRectangle(scopeRect_, 4.0f, 1.0f);
    g.setColour(juce::Colour(0x222BF7D2));
    g.drawHorizontalLine(int(scopeRect_.getCentreY()), scopeRect_.getX() + 2.0f, scopeRect_.getRight() - 2.0f);
    juce::Path pathL, pathR;
    for (int i = 0; i < 128; ++i) {
        float x = scopeRect_.getX() + 3.0f + (scopeRect_.getWidth() - 6.0f) * (float(i) / 127.0f);
        float yL = scopeRect_.getCentreY() - std::clamp(snap_.scopeL[i], -1.0f, 1.0f) * (scopeRect_.getHeight() * 0.42f);
        float yR = scopeRect_.getCentreY() - std::clamp(snap_.scopeR[i], -1.0f, 1.0f) * (scopeRect_.getHeight() * 0.42f);
        if (i == 0) { pathL.startNewSubPath(x, yL); pathR.startNewSubPath(x, yR); }
        else        { pathL.lineTo(x, yL);        pathR.lineTo(x, yR); }
    }
    g.setColour(juce::Colour(0x88FF9E2E));
    g.strokePath(pathR, juce::PathStrokeType(1.1f));
    g.setColour(juce::Colour(0xEE36F9D8));
    g.strokePath(pathL, juce::PathStrokeType(1.3f));

    // Master Volume mini knob
    g.setColour(juce::Colour(0xFF9AA8B8));
    g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    g.drawText("MASTER", 1146, 6, 66, 22, juce::Justification::centredRight, false);

    auto kr = volKnobRect_;
    g.setColour(juce::Colour(0xFF080A0D));
    g.fillEllipse(kr.expanded(1.0f));
    juce::ColourGradient kGrad(juce::Colour(0xFF4C5564), kr.getX(), kr.getY(),
                               juce::Colour(0xFF1F242C), kr.getRight(), kr.getBottom(), false);
    g.setGradientFill(kGrad);
    g.fillEllipse(kr);
    g.setColour(juce::Colour(0xFF6B7687));
    g.drawEllipse(kr.reduced(0.5f), 1.0f);
    float normVol = std::clamp(snap_.masterVolume / 1.25f, 0.0f, 1.0f);
    float ang = -2.356f + normVol * 4.712f;
    float cx = kr.getCentreX(), cy = kr.getCentreY();
    g.setColour(juce::Colour(0xFF42FFE0));
    g.drawLine(cx + std::sin(ang) * 4.0f, cy - std::cos(ang) * 4.0f,
               cx + std::sin(ang) * 10.5f, cy - std::cos(ang) * 10.5f, 2.0f);
}

void Sx240Panel::paintMainDeck(juce::Graphics& g) {
    // Authentic Kawai SX-240 Logo & Model Silkscreen (Top Left)
    g.setColour(juce::Colour(0xFFE0342F));
    g.setFont(juce::FontOptions(24.0f, juce::Font::bold));
    g.drawText("KAWAI", 24, 46, 112, 28, juce::Justification::centredLeft, false);

    g.setColour(juce::Colour(0xFFF0F4FA));
    g.setFont(juce::FontOptions(24.0f, juce::Font::bold));
    g.drawText("SX-240", 118, 46, 120, 28, juce::Justification::centredLeft, false);

    g.setColour(juce::Colour(0xFF28D6C8));
    g.fillRect(24.0f, 75.0f, 274.0f, 2.0f);

    g.setColour(juce::Colour(0xFF9BA8B8));
    g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    g.drawText("8-VOICE PROGRAMMABLE ANALOG SYNTH  |  DUAL 8031",
               24, 80, 290, 14, juce::Justification::centredLeft, false);

    // Section headers with authentic silkscreen underline bars
    auto sectionTitle = [&](const char* title, float x, float y, float w, juce::Colour col) {
        g.setColour(col);
        g.fillRect(x, y + 12.0f, w, 1.5f);
        g.setColour(juce::Colour(0xFFD5DFEA));
        g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
        g.drawText(title, int(x), int(y), int(w), 12, juce::Justification::centredLeft, false);
    };

    sectionTitle("KEY ASSIGN & PERFORMANCE", 24.0f, 97.0f, 274.0f, juce::Colour(0xFF3B82F6));
    sectionTitle("PROGRAM DISPLAY & MEMORY  (CLICK DISPLAY FOR 48-PATCH LIST)", 334.0f, 40.0f, 342.0f, juce::Colour(0xFF18C4C4));
    sectionTitle("DATA ENTRY", 718.0f, 40.0f, 90.0f, juce::Colour(0xFF18C4C4));
    sectionTitle("MEMORY", 832.0f, 40.0f, 114.0f, juce::Colour(0xFFE03C3C));
    sectionTitle("POLYPHONIC SEQUENCER & LFO", 978.0f, 40.0f, 274.0f, juce::Colour(0xFFE59A2B));

    // Vertical hairline section dividers
    g.setColour(juce::Colour(0xFF272D37));
    g.drawVerticalLine(316, 42.0f, 206.0f);
    g.drawVerticalLine(690, 42.0f, 206.0f);
    g.drawVerticalLine(962, 42.0f, 206.0f);

    // 8-Character 16-Segment VFD Display!
    VfdDisplay::paint(g, vfdRect_, snap_.panel.vfdHi, snap_.panel.vfdLo, snap_.romsLoaded);

    // Memory Protect Hardware Slide Switch
    {
        auto r = memProtectRect_;
        g.setColour(juce::Colour(0xFF0C0F13));
        g.fillRoundedRectangle(r, 4.0f);
        g.setColour(juce::Colour(0xFF313946));
        g.drawRoundedRectangle(r, 4.0f, 1.0f);

        g.setColour(juce::Colour(0xFF8C99AA));
        g.setFont(juce::FontOptions(7.5f, juce::Font::bold));
        g.drawText("MEM PROTECT", int(r.getX()), int(r.getY()) + 1, int(r.getWidth()), 10,
                   juce::Justification::centred, false);

        auto slot = juce::Rectangle<float>(r.getX() + 6.0f, r.getY() + 12.0f, r.getWidth() - 12.0f, 14.0f);
        g.setColour(juce::Colour(0xFF060709));
        g.fillRoundedRectangle(slot, 3.0f);

        bool rel = snap_.memProtectRelease;
        auto thumb = rel ? slot.withLeft(slot.getCentreX()) : slot.withRight(slot.getCentreX());
        g.setColour(rel ? juce::Colour(0xFF288B68) : juce::Colour(0xFFB3322B));
        g.fillRoundedRectangle(thumb.reduced(1.0f), 2.5f);
        g.setColour(juce::Colour(0xFFF4F7FA));
        g.setFont(juce::FontOptions(8.0f, juce::Font::bold));
        g.drawText(rel ? "OFF" : "ON", thumb.toNearestInt(), juce::Justification::centred, false);
    }

    // Sequencer status sub-panel info
    g.setColour(juce::Colour(0xFF101319));
    g.fillRoundedRectangle(978.0f, 174.0f, 274.0f, 28.0f, 4.0f);
    g.setColour(juce::Colour(0xFF262D38));
    g.drawRoundedRectangle(978.0f, 174.0f, 274.0f, 28.0f, 4.0f, 1.0f);
    bool ensemOn = (snap_.panel.panelLeds[6] & 0x01) != 0; // or check mode
    (void)ensemOn;
    g.setColour(juce::Colour(0xFF8C9BAE));
    g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    g.drawText("1,500-NOTE REALTIME / TAUNTEK STEP SEQ  |  8 SLOTS",
               984, 174, 262, 28, juce::Justification::centred, false);

    // Data Entry Rotary Wheel
    paintDataWheel(g);
}

void Sx240Panel::paintDataWheel(juce::Graphics& g) {
    auto r = wheelRect_;
    float cx = r.getCentreX(), cy = r.getCentreY();
    float rad = r.getWidth() * 0.5f;

    // Outer recessed collar & tick marks
    g.setColour(juce::Colour(0xFF0A0C0F));
    g.fillEllipse(r.expanded(5.0f));
    g.setColour(juce::Colour(0xFF313A47));
    g.drawEllipse(r.expanded(4.0f), 1.0f);

    for (int i = 0; i < 24; ++i) {
        float a = float(i) * (6.283185f / 24.0f);
        g.setColour(juce::Colour(0xFF475464));
        g.drawLine(cx + std::cos(a) * (rad + 1.5f), cy + std::sin(a) * (rad + 1.5f),
                   cx + std::cos(a) * (rad + 4.0f), cy + std::sin(a) * (rad + 4.0f), 1.0f);
    }

    // Machined dark aluminum dial body
    juce::ColourGradient dialGrad(juce::Colour(0xFF3B4350), r.getX(), r.getY(),
                                  juce::Colour(0xFF171B22), r.getRight(), r.getBottom(), false);
    g.setGradientFill(dialGrad);
    g.fillEllipse(r);

    // Rotating knurl ridges
    for (int i = 0; i < 18; ++i) {
        float a = wheelAngle_ + float(i) * (6.283185f / 18.0f);
        g.setColour(juce::Colour(0x40FFFFFF));
        g.drawLine(cx + std::cos(a) * (rad - 6.0f), cy + std::sin(a) * (rad - 6.0f),
                   cx + std::cos(a) * (rad - 1.5f), cy + std::sin(a) * (rad - 1.5f), 1.5f);
    }

    // Inner spun metal cap
    auto inner = r.reduced(9.0f);
    juce::ColourGradient capGrad(juce::Colour(0xFF2C333E), inner.getX(), inner.getY(),
                                 juce::Colour(0xFF151920), inner.getRight(), inner.getBottom(), false);
    g.setGradientFill(capGrad);
    g.fillEllipse(inner);
    g.setColour(juce::Colour(0xFF4F5A6A));
    g.drawEllipse(inner, 1.0f);

    // Classic Kawai recessed finger dimple (rotates with wheel!)
    float dimpleDist = rad * 0.48f;
    float dx = cx + std::cos(wheelAngle_ - 1.57f) * dimpleDist;
    float dy = cy + std::sin(wheelAngle_ - 1.57f) * dimpleDist;
    juce::ColourGradient dimpGrad(juce::Colour(0xFF0E1116), dx - 6.0f, dy - 6.0f,
                                  juce::Colour(0xFF394250), dx + 6.0f, dy + 6.0f, false);
    g.setGradientFill(dimpGrad);
    g.fillEllipse(dx - 9.0f, dy - 9.0f, 18.0f, 18.0f);
    g.setColour(juce::Colour(0xFF28D6C8).withAlpha(draggingWheel_ ? 0.9f : 0.45f));
    g.drawEllipse(dx - 9.0f, dy - 9.0f, 18.0f, 18.0f, 1.2f);

    g.setColour(juce::Colour(0xFF8C9BAE));
    g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
    g.drawText("INCREMENT  (DRAG / SCROLL)", int(r.getX()) - 28, int(r.getBottom()) + 4,
               int(r.getWidth()) + 56, 13, juce::Justification::centred, false);
}

void Sx240Panel::paintParameterMatrix(juce::Graphics& g) {
    // Recessed dark brushed matrix plate
    g.setColour(juce::Colour(0xFF111419));
    g.fillRoundedRectangle(matrixAreaRect_, 6.0f);
    g.setColour(juce::Colour(0xFF2D3440));
    g.drawRoundedRectangle(matrixAreaRect_, 6.0f, 1.2f);

    // Color-coded section group header bars across top of the 21 columns
    struct GroupHdr { const char* name; int c0; int c1; uint32_t color; };
    constexpr GroupHdr kGroups[] = {
        { "ASSIGN / SEQUENCER",    0,  2, kColAssign },
        { "DCO-1  (RAMP / PWM)",   3,  6, kColDco1   },
        { "DCO-2 / NOISE / LFO",   7, 10, kColDco2   },
        { "SSM2044 VCF & VCF-EG", 11, 16, kColVcf    },
        { "VCA / HPF / ENSEMBLE", 17, 20, kColVca    }
    };

    for (const auto& grp : kGroups) {
        float x0 = paramCellRects_[grp.c0].getX();
        float x1 = paramCellRects_[grp.c1].getRight();
        float y = matrixAreaRect_.getY() + 7.0f;
        juce::Colour c(grp.color);
        g.setColour(c.withAlpha(0.22f));
        g.fillRoundedRectangle(x0, y, x1 - x0, 19.0f, 3.0f);
        g.setColour(c);
        g.fillRect(x0, y + 18.0f, x1 - x0, 2.0f);
        g.setColour(c.brighter(0.45f));
        g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
        g.drawText(grp.name, int(x0) + 4, int(y), int(x1 - x0) - 8, 18,
                   juce::Justification::centred, false);
    }

    // Draw all 42 parameter cells with LIVE Master 8031 LEDs!
    for (int i = 0; i < 42; ++i) {
        const auto& info = kParamCells[i];
        const auto& r = paramCellRects_[i];
        bool ledOn = (snap_.panel.paramLeds[info.ledByte] & (1u << info.ledBit)) != 0;
        bool hov = (hoverParamCell_ == i);

        juce::Colour grpCol(info.groupColor);
        g.setColour(ledOn ? grpCol.withAlpha(0.20f)
                          : (hov ? juce::Colour(0xFF212732) : juce::Colour(0xFF171B22)));
        g.fillRoundedRectangle(r, 3.5f);

        g.setColour(ledOn ? grpCol.brighter(0.3f)
                          : (hov ? grpCol.withAlpha(0.65f) : juce::Colour(0xFF28303D)));
        g.drawRoundedRectangle(r, 3.5f, ledOn ? 1.4f : 0.9f);

        // Hardware red indicator LED at top center of cell
        paintLed(g, { r.getCentreX(), r.getY() + 10.5f }, 3.8f, ledOn, juce::Colour(0xFFFF3628));

        // Parameter Name
        g.setColour(ledOn ? juce::Colour(0xFFFFFFFF) : juce::Colour(0xFFDCE4EE));
        g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
        g.drawText(info.name, int(r.getX()) + 1, int(r.getY()) + 20, int(r.getWidth()) - 2, 16,
                   juce::Justification::centred, false);

        // Parameter Sub-label
        g.setColour(ledOn ? grpCol.brighter(0.55f) : juce::Colour(0xFF7D8C9F));
        g.setFont(juce::FontOptions(8.0f, juce::Font::plain));
        g.drawText(info.sub, int(r.getX()) + 1, int(r.getY()) + 37, int(r.getWidth()) - 2, 14,
                   juce::Justification::centred, false);
    }
}

void Sx240Panel::paintPitchBender(juce::Graphics& g) {
    auto r = benderRect_;
    g.setColour(juce::Colour(0xFF0C0F13));
    g.fillRoundedRectangle(r, 5.0f);
    g.setColour(juce::Colour(0xFF2E3643));
    g.drawRoundedRectangle(r, 5.0f, 1.0f);

    g.setColour(juce::Colour(0xFF93A2B5));
    g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
    g.drawText("PITCH BEND", int(r.getX()), int(r.getY()) + 3, int(r.getWidth()), 12,
               juce::Justification::centred, false);

    // Recessed horizontal bender slot
    auto slot = juce::Rectangle<float>(r.getX() + 12.0f, r.getY() + 26.0f, r.getWidth() - 24.0f, 16.0f);
    g.setColour(juce::Colour(0xFF040507));
    g.fillRoundedRectangle(slot, 4.0f);
    g.setColour(juce::Colour(0xFF242B35));
    g.drawRoundedRectangle(slot, 4.0f, 1.0f);

    // Center tick
    g.setColour(juce::Colour(0xFF28D6C8));
    g.drawVerticalLine(int(slot.getCentreX()), slot.getY() - 4.0f, slot.getY() - 1.0f);
    g.drawVerticalLine(int(slot.getCentreX()), slot.getBottom() + 1.0f, slot.getBottom() + 4.0f);

    // Sculpted paddle thumb
    float travel = (slot.getWidth() - 22.0f) * 0.5f;
    float tx = slot.getCentreX() + snap_.pitchBendLever * travel;
    auto paddle = juce::Rectangle<float>(tx - 10.0f, slot.getY() - 4.0f, 20.0f, slot.getHeight() + 8.0f);
    juce::ColourGradient pGrad(juce::Colour(0xFF4F5968), paddle.getX(), paddle.getY(),
                               juce::Colour(0xFF1F242C), paddle.getX(), paddle.getBottom(), false);
    g.setGradientFill(pGrad);
    g.fillRoundedRectangle(paddle, 3.0f);
    g.setColour(juce::Colour(0xFF7B8799));
    g.drawRoundedRectangle(paddle, 3.0f, 1.0f);
    g.setColour(juce::Colour(0xFF3BF9DA));
    g.drawVerticalLine(int(paddle.getCentreX()), paddle.getY() + 4.0f, paddle.getBottom() - 4.0f);
}

void Sx240Panel::paintBottomKeyboardDeck(juce::Graphics& g) {
    // Left cheek controller recess
    juce::Rectangle<float> cheek(18.0f, 396.0f, 130.0f, 168.0f);
    g.setColour(juce::Colour(0xFF111419));
    g.fillRoundedRectangle(cheek, 5.0f);
    g.setColour(juce::Colour(0xFF29303C));
    g.drawRoundedRectangle(cheek, 5.0f, 1.0f);

    paintPitchBender(g);

    // Hardware architecture plate under pitch bender
    g.setColour(juce::Colour(0xFF6B7B8F));
    g.setFont(juce::FontOptions(8.0f, juce::Font::bold));
    g.drawText("2x8031  |  10x8253", int(cheek.getX()), 528, int(cheek.getWidth()), 12,
               juce::Justification::centred, false);
    g.drawText("8xSSM2044 | 3xMN3009", int(cheek.getX()), 541, int(cheek.getWidth()), 12,
               juce::Justification::centred, false);

    // 61-key C2..C7 keyboard bed (36 white keys, 25 black keys)
    auto kb = keyboardRect_;
    g.setColour(juce::Colour(0xFF090B0E));
    g.fillRoundedRectangle(kb.expanded(3.0f, 3.0f), 4.0f);
    // Red felt keybed strip at top (authentic 1984 Kawai synth detail!)
    g.setColour(juce::Colour(0xFF7A1D20));
    g.fillRect(kb.getX(), kb.getY(), kb.getWidth(), 4.0f);

    float whiteW = kb.getWidth() / 36.0f;
    float keyY = kb.getY() + 4.0f;
    float whiteH = kb.getHeight() - 4.0f;
    float blackH = whiteH * 0.61f;
    float blackW = whiteW * 0.62f;

    // Pass 1: White keys
    int wIdx = 0;
    for (int k = 0; k < 61; ++k) {
        if (isBlackKeyInOctave(k % 12)) continue;
        float x = kb.getX() + wIdx * whiteW;
        juce::Rectangle<float> kr(x + 0.6f, keyY, whiteW - 1.2f, whiteH);
        bool down = snap_.keysDown[k];
        juce::ColourGradient wg(
            down ? juce::Colour(0xFF8BECE0) : juce::Colour(0xFFF3F4F6), kr.getX(), kr.getY(),
            down ? juce::Colour(0xFF34C4B4) : juce::Colour(0xFFDADEE5), kr.getX(), kr.getBottom(), false);
        g.setGradientFill(wg);
        g.fillRoundedRectangle(kr, 2.0f);
        g.setColour(juce::Colour(0xFF252A33));
        g.drawRoundedRectangle(kr, 2.0f, 0.7f);

        // Subtle octave C labels (C2..C7)
        if ((k % 12) == 0) {
            g.setColour(down ? juce::Colour(0xFF0A2A28) : juce::Colour(0xFF7C8694));
            g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
            g.drawText("C" + juce::String(2 + k / 12), int(kr.getX()), int(kr.getBottom()) - 16,
                       int(kr.getWidth()), 13, juce::Justification::centred, false);
        }
        ++wIdx;
    }

    // Pass 2: Black keys
    wIdx = 0;
    for (int k = 0; k < 61; ++k) {
        if (!isBlackKeyInOctave(k % 12)) {
            ++wIdx;
            continue;
        }
        float x = kb.getX() + wIdx * whiteW - blackW * 0.5f;
        juce::Rectangle<float> kr(x, keyY, blackW, blackH);
        bool down = snap_.keysDown[k];
        juce::ColourGradient bg(
            down ? juce::Colour(0xFF28B8A8) : juce::Colour(0xFF333842), kr.getX(), kr.getY(),
            down ? juce::Colour(0xFF15766C) : juce::Colour(0xFF101318), kr.getX(), kr.getBottom(), false);
        g.setGradientFill(bg);
        g.fillRoundedRectangle(kr, 2.0f);
        g.setColour(down ? juce::Colour(0xFF72FFF0) : juce::Colour(0xFF4B5361));
        g.drawRoundedRectangle(kr.reduced(0.5f), 2.0f, 0.8f);
    }
}

void Sx240Panel::paint(juce::Graphics& g) {
    // Scale logical 1280x576 cleanly to current component size
    float sx = float(getWidth()) / float(kLogicalW);
    float sy = float(getHeight()) / float(kLogicalH);
    g.saveState();
    g.addTransform(juce::AffineTransform::scale(sx, sy));

    // Satin brushed dark-charcoal Kawai chassis background
    juce::ColourGradient bgGrad(juce::Colour(0xFF1C2027), 0.0f, 34.0f,
                                juce::Colour(0xFF14171D), 0.0f, float(kLogicalH), false);
    g.setGradientFill(bgGrad);
    g.fillRect(0.0f, 0.0f, float(kLogicalW), float(kLogicalH));

    // Subtle anodized aluminum side trim cheeks
    g.setColour(juce::Colour(0xFF2A303B));
    g.fillRect(0.0f, 34.0f, 7.0f, float(kLogicalH) - 34.0f);
    g.fillRect(float(kLogicalW) - 7.0f, 34.0f, 7.0f, float(kLogicalH) - 34.0f);

    paintTopBar(g);
    paintMainDeck(g);
    paintParameterMatrix(g);
    paintBottomKeyboardDeck(g);

    // Paint all hardware tactile buttons on top of deck & cheek panels (including MOD TRIG above Pitch Bend!)
    for (int i = 0; i < int(hwButtons_.size()); ++i) {
        paintHwButton(g, hwButtons_[i], activeHwBtn_ == i, hoverHwBtn_ == i);
    }

    g.restoreState();
}

int Sx240Panel::hitTestHwButton(juce::Point<float> p) const {
    for (int i = 0; i < int(hwButtons_.size()); ++i) {
        if (hwButtons_[i].rect.contains(p)) return i;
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
    auto kb = keyboardRect_;
    if (!kb.contains(p)) return -1;
    float whiteW = kb.getWidth() / 36.0f;
    float keyY = kb.getY() + 4.0f;
    float blackH = (kb.getHeight() - 4.0f) * 0.61f;
    float blackW = whiteW * 0.62f;

    // Check black keys first
    if (p.y <= keyY + blackH) {
        int wIdx = 0;
        for (int k = 0; k < 61; ++k) {
            if (!isBlackKeyInOctave(k % 12)) { ++wIdx; continue; }
            float x = kb.getX() + wIdx * whiteW - blackW * 0.5f;
            if (p.x >= x && p.x <= x + blackW) return k;
        }
    }
    // White keys
    int targetWhite = std::clamp(int((p.x - kb.getX()) / whiteW), 0, 35);
    int wIdx = 0;
    for (int k = 0; k < 61; ++k) {
        if (isBlackKeyInOctave(k % 12)) continue;
        if (wIdx == targetWhite) return k;
        ++wIdx;
    }
    return -1;
}

void Sx240Panel::mouseDown(const juce::MouseEvent& e) {
    grabKeyboardFocus();
    juce::Point<float> p(e.position.x * float(kLogicalW) / std::max(1, getWidth()),
                         e.position.y * float(kLogicalH) / std::max(1, getHeight()));

    if (int u = hitTestUtilButton(p); u >= 0) {
        handleUtilAction(utilButtons_[u].id);
        return;
    }

    if (volKnobRect_.expanded(6.0f).contains(p)) {
        draggingVol_ = true;
        volDragStartVal_ = snap_.masterVolume;
        volDragStartY_ = p.y;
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

    if (benderRect_.contains(p)) {
        draggingBender_ = true;
        float norm = std::clamp((p.x - benderRect_.getCentreX()) / (benderRect_.getWidth() * 0.38f), -1.0f, 1.0f);
        proc_.uiSetPitchBendLever(norm);
        return;
    }

    if (int hb = hitTestHwButton(p); hb >= 0) {
        activeHwBtn_ = hb;
        proc_.uiSetPanelButton(hwButtons_[hb].row, hwButtons_[hb].bit, true);
        repaint();
        return;
    }

    if (int pc = hitTestParamCell(p); pc >= 0) {
        proc_.uiSelectParamMatrixCell(pc);
        return;
    }

    if (int k = hitTestKey(p); k >= 0) {
        mouseKeyDown_ = k;
        proc_.uiSetKey(k, true);
        return;
    }
}

void Sx240Panel::mouseDrag(const juce::MouseEvent& e) {
    juce::Point<float> p(e.position.x * float(kLogicalW) / std::max(1, getWidth()),
                         e.position.y * float(kLogicalH) / std::max(1, getHeight()));

    if (draggingVol_) {
        float nv = std::clamp(volDragStartVal_ + (volDragStartY_ - p.y) * 0.008f, 0.0f, 1.25f);
        proc_.uiSetMasterVolume(nv);
        return;
    }

    if (draggingWheel_) {
        float dy = lastDragY_ - p.y;
        lastDragY_ = p.y;
        wheelDragAccum_ += dy;
        constexpr float kPxPerDetent = 5.5f;
        int steps = int(wheelDragAccum_ / kPxPerDetent);
        if (steps != 0) {
            wheelDragAccum_ -= float(steps) * kPxPerDetent;
            wheelAngle_ += float(steps) * 0.24f;
            bool fast = e.mods.isShiftDown();
            proc_.uiQueueWheel(fast ? steps * 5 : steps);
            repaint();
        }
        return;
    }

    if (draggingBender_) {
        float norm = std::clamp((p.x - benderRect_.getCentreX()) / (benderRect_.getWidth() * 0.38f), -1.0f, 1.0f);
        proc_.uiSetPitchBendLever(norm);
        return;
    }

    if (mouseKeyDown_ >= 0) {
        int k = hitTestKey(p);
        if (k >= 0 && k != mouseKeyDown_) {
            proc_.uiSetKey(mouseKeyDown_, false);
            mouseKeyDown_ = k;
            proc_.uiSetKey(mouseKeyDown_, true);
        }
    }
}

void Sx240Panel::mouseUp(const juce::MouseEvent&) {
    if (draggingVol_) { draggingVol_ = false; }
    if (draggingWheel_) { draggingWheel_ = false; }
    if (draggingBender_) {
        draggingBender_ = false;
        proc_.uiSetPitchBendLever(0.0f); // authentic spring return to center!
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

void Sx240Panel::mouseMove(const juce::MouseEvent& e) {
    juce::Point<float> p(e.position.x * float(kLogicalW) / std::max(1, getWidth()),
                         e.position.y * float(kLogicalH) / std::max(1, getHeight()));
    int nh = hitTestHwButton(p);
    int nu = hitTestUtilButton(p);
    int np = hitTestParamCell(p);
    if (nh != hoverHwBtn_ || nu != hoverUtilBtn_ || np != hoverParamCell_) {
        hoverHwBtn_ = nh;
        hoverUtilBtn_ = nu;
        hoverParamCell_ = np;
        repaint();
    }
}

void Sx240Panel::mouseExit(const juce::MouseEvent&) {
    hoverHwBtn_ = hoverUtilBtn_ = hoverParamCell_ = -1;
    repaint();
}

void Sx240Panel::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    juce::Point<float> p(e.position.x * float(kLogicalW) / std::max(1, getWidth()),
                         e.position.y * float(kLogicalH) / std::max(1, getHeight()));
    if (volKnobRect_.expanded(8.0f).contains(p)) {
        float nv = std::clamp(snap_.masterVolume + wheel.deltaY * 0.1f, 0.0f, 1.25f);
        proc_.uiSetMasterVolume(nv);
        return;
    }
    // Scrolling anywhere over the Data Wheel, VFD, or Parameter Matrix turns the real quadrature Data Wheel!
    if (wheelRect_.expanded(24.0f).contains(p) || vfdRect_.contains(p) || matrixAreaRect_.contains(p)) {
        int dir = (wheel.deltaY > 0.0f) ? 1 : ((wheel.deltaY < 0.0f) ? -1 : 0);
        if (dir != 0) {
            int mult = e.mods.isShiftDown() ? 5 : 1;
            wheelAngle_ += float(dir) * 0.28f;
            proc_.uiQueueWheel(dir * mult);
            repaint();
        }
    }
}

bool Sx240Panel::keyPressed(const juce::KeyPress&) {
    return false;
}

bool Sx240Panel::keyStateChanged(bool /*isKeyDown*/) {
    // Classic QWERTY 2-octave playable keyboard (Z..M = C3..B3, Q..I = C4..C5 -> MIDI 48..72 -> key 12..36)
    struct KeyMap { int vk; int keyIdx; };
    static constexpr KeyMap kMap[] = {
        {'Z', 12}, {'S', 13}, {'X', 14}, {'D', 15}, {'C', 16}, {'V', 17},
        {'G', 18}, {'B', 19}, {'H', 20}, {'N', 21}, {'J', 22}, {'M', 23},
        {'Q', 24}, {'2', 25}, {'W', 26}, {'3', 27}, {'E', 28}, {'R', 29},
        {'5', 30}, {'T', 31}, {'6', 32}, {'Y', 33}, {'7', 34}, {'U', 35}, {'I', 36}
    };
    bool changed = false;
    for (const auto& km : kMap) {
        bool down = juce::KeyPress::isKeyCurrentlyDown(km.vk);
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
        if (snap_.hasStockRom) {
            auto next = (snap_.firmware == OpenAmSx240Processor::FirmwareVariant::Tauntek)
                      ? OpenAmSx240Processor::FirmwareVariant::Stock
                      : OpenAmSx240Processor::FirmwareVariant::Tauntek;
            proc_.uiSwitchFirmware(next);
        }
    } else if (id == "rom") {
        openRomChooser();
    } else if (id == "loadsyx") {
        openSysexLoadChooser();
    } else if (id == "savesyx") {
        openSysexSaveChooser();
    } else if (id == "clksync") {
        proc_.uiSetHostClockSync(!snap_.hostClockSync);
    } else if (id == "reboot") {
        proc_.uiReboot(false);
    }
}

void Sx240Panel::showPatchPopupMenu() {
    auto names = proc_.getAllPatchNames();
    juce::PopupMenu menu;
    for (int bank = 0; bank < 6; ++bank) {
        juce::PopupMenu sub;
        char bChar = char('A' + bank);
        for (int n = 0; n < 8; ++n) {
            int p = bank * 8 + n;
            juce::String item = juce::String::formatted("%c-%d  %s", bChar, n + 1, names[p].c_str());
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
                                  auto f = fc.getResult();
                                  if (!f.existsAsFile()) return;
                                  auto sz = f.getSize();
                                  if (sz == 8192) {
                                      proc_.loadRomsFromFiles({}, f, false);
                                  } else if (sz == 16384 || sz == 32768) {
                                      bool looksStock = f.getFileName().containsIgnoreCase("stock") ||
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
                                  auto f = fc.getResult();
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
                                  auto f = fc.getResult();
                                  if (f != juce::File{}) proc_.savePatchesSysexFile(f);
                              });
}

} // namespace sx240ui
