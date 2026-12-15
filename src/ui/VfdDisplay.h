#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <cstdint>

namespace sx240ui {

// Authentic 8-character 16-segment Vacuum Fluorescent Display (VFD) renderer.
// Draws every segment bit directly from the Master 8031 hardware output latches:
//   vfdHi[col] (0x2700+col): bit0=a2, bit1=a1, bit2=k, bit3=j, bit4=b, bit5=h, bit6=g2, bit7=f
//   vfdLo[col] (0x2600+col): bit0=d2, bit1=m, bit2=d1, bit3=l, bit4=n, bit5=c, bit6=e, bit7=g1
// Column 7 is the leftmost character; Column 0 is the rightmost character.
class VfdDisplay {
public:
    static void paint(juce::Graphics& g, juce::Rectangle<float> bounds,
                      const std::array<uint8_t, 8>& vfdHi,
                      const std::array<uint8_t, 8>& vfdLo,
                      bool poweredOn) {
        // Outer recessed aluminum/plastic bezel
        g.setColour(juce::Colour(0xFF0A0C0F));
        g.fillRoundedRectangle(bounds, 6.0f);
        g.setColour(juce::Colour(0xFF2B313B));
        g.drawRoundedRectangle(bounds.reduced(0.5f), 6.0f, 1.2f);

        auto glass = bounds.reduced(5.0f, 5.0f);
        // Dark smoky cyan-tinted VFD glass interior
        juce::ColourGradient glassGrad(juce::Colour(0xFF051114), glass.getX(), glass.getY(),
                                       juce::Colour(0xFF030B0D), glass.getX(), glass.getBottom(), false);
        g.setGradientFill(glassGrad);
        g.fillRoundedRectangle(glass, 4.0f);

        // Subtle inner shadow + glass reflection at top edge
        g.setColour(juce::Colour(0x18FFFFFF));
        g.fillRoundedRectangle(glass.withHeight(glass.getHeight() * 0.28f).reduced(2.0f, 1.5f), 3.0f);

        auto charArea = glass.reduced(12.0f, 9.0f);
        float cellW = charArea.getWidth() / 8.0f;
        float cellH = charArea.getHeight();

        for (int pos = 0; pos < 8; ++pos) {
            int col = 7 - pos; // Col 7 = leftmost digit!
            uint8_t hi = poweredOn ? vfdHi[col] : 0;
            uint8_t lo = poweredOn ? vfdLo[col] : 0;
            juce::Rectangle<float> cell(charArea.getX() + pos * cellW + cellW * 0.11f,
                                        charArea.getY(),
                                        cellW * 0.78f, cellH);
            drawDigit16(g, cell, hi, lo);
        }

        // Faint VFD cathode wire & mesh grid overlay for unmistakable realism
        g.setColour(juce::Colour(0x09000000));
        for (float y = glass.getY() + 2.0f; y < glass.getBottom(); y += 3.0f) {
            g.drawHorizontalLine(int(y), glass.getX() + 2.0f, glass.getRight() - 2.0f);
        }
        g.setColour(juce::Colour(0xFF182C31));
        g.drawRoundedRectangle(glass, 4.0f, 1.0f);
    }

private:
    static void drawSegLine(juce::Graphics& g, juce::Point<float> a, juce::Point<float> b,
                            float thick, bool lit) {
        juce::Path p;
        p.startNewSubPath(a);
        p.lineTo(b);
        if (lit) {
            // Soft cyan-green Futaba VFD phosphor bloom
            g.setColour(juce::Colour(0x322CF7D5));
            g.strokePath(p, juce::PathStrokeType(thick * 2.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.setColour(juce::Colour(0x953CFCE0));
            g.strokePath(p, juce::PathStrokeType(thick * 1.35f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            // Bright crisp phosphor core
            g.setColour(juce::Colour(0xFFD8FFF8));
            g.strokePath(p, juce::PathStrokeType(thick * 0.72f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        } else {
            // Faint unlit phosphor bar ghost
            g.setColour(juce::Colour(0xFF0C2024));
            g.strokePath(p, juce::PathStrokeType(thick * 0.78f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }

    static void drawDigit16(juce::Graphics& g, juce::Rectangle<float> r, uint8_t hi, uint8_t lo) {
        // Subtle rightward italic slant (~5 deg) typical of 1980s Futaba VFD tubes
        const float slant = r.getWidth() * 0.06f;
        const float xL = r.getX();
        const float xM = r.getCentreX();
        const float xR = r.getRight();
        const float yT = r.getY();
        const float yM = r.getCentreY();
        const float yB = r.getBottom();
        const float pad = std::max(1.6f, r.getWidth() * 0.09f);
        const float t = std::max(2.0f, r.getWidth() * 0.115f);

        auto pt = [&](float x, float y) -> juce::Point<float> {
            float ny = (yB - y) / std::max(1.0f, r.getHeight());
            return { x + slant * ny, y };
        };

        // Two passes: unlit ghosts first, then glowing lit segments on top!
        for (int pass = 0; pass < 2; ++pass) {
            bool wantLit = (pass == 1);
            auto seg = [&](bool bit, juce::Point<float> p1, juce::Point<float> p2) {
                if (bit == wantLit) drawSegLine(g, p1, p2, t, wantLit);
            };

            // Horizontal segments
            seg((hi & 0x02) != 0, pt(xL + pad, yT),       pt(xM - pad * 0.5f, yT));       // a1 (top-left)
            seg((hi & 0x01) != 0, pt(xM + pad * 0.5f, yT), pt(xR - pad, yT));             // a2 (top-right)
            seg((lo & 0x80) != 0, pt(xL + pad, yM),       pt(xM - pad * 0.5f, yM));       // g1 (mid-left)
            seg((hi & 0x40) != 0, pt(xM + pad * 0.5f, yM), pt(xR - pad, yM));             // g2 (mid-right)
            seg((lo & 0x04) != 0, pt(xL + pad, yB),       pt(xM - pad * 0.5f, yB));       // d1 (bot-left)
            seg((lo & 0x01) != 0, pt(xM + pad * 0.5f, yB), pt(xR - pad, yB));             // d2 (bot-right)

            // Vertical segments
            seg((hi & 0x80) != 0, pt(xL, yT + pad),       pt(xL, yM - pad));              // f (top-left vert)
            seg((hi & 0x08) != 0, pt(xM, yT + pad),       pt(xM, yM - pad));              // j (top-mid vert)
            seg((hi & 0x10) != 0, pt(xR, yT + pad),       pt(xR, yM - pad));              // b (top-right vert)
            seg((lo & 0x40) != 0, pt(xL, yM + pad),       pt(xL, yB - pad));              // e (bot-left vert)
            seg((lo & 0x02) != 0, pt(xM, yM + pad),       pt(xM, yB - pad));              // m (bot-mid vert)
            seg((lo & 0x20) != 0, pt(xR, yM + pad),       pt(xR, yB - pad));              // c (bot-right vert)

            // Diagonal segments
            seg((hi & 0x20) != 0, pt(xL + pad * 1.15f, yT + pad * 1.15f),
                                  pt(xM - pad * 0.85f, yM - pad * 1.15f));                // h (top-left diag)
            seg((hi & 0x04) != 0, pt(xR - pad * 1.15f, yT + pad * 1.15f),
                                  pt(xM + pad * 0.85f, yM - pad * 1.15f));                // k (top-right diag)
            seg((lo & 0x10) != 0, pt(xM - pad * 0.85f, yM + pad * 1.15f),
                                  pt(xL + pad * 1.15f, yB - pad * 1.15f));                // n (bot-left diag)
            seg((lo & 0x08) != 0, pt(xM + pad * 0.85f, yM + pad * 1.15f),
                                  pt(xR - pad * 1.15f, yB - pad * 1.15f));                // l (bot-right diag)
        }
    }
};

} // namespace sx240ui
