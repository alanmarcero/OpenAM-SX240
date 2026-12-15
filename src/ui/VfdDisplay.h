#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <cstdint>

namespace sx240ui {

// Authentic 1984 Kawai SX-240 8-character 16-segment crimson-red LED IDENTIFIER display.
// Draws every segment bit directly from the Master 8031 hardware output latches:
//   vfdHi[col] (0x2700+col): bit0=a2, bit1=a1, bit2=k, bit3=j, bit4=b, bit5=h, bit6=g2, bit7=f
//   vfdLo[col] (0x2600+col): bit0=d2, bit1=m, bit2=d1, bit3=l, bit4=n, bit5=c, bit6=e, bit7=g1
// Column 7 is the leftmost character; Column 0 is the rightmost character.
class VfdDisplay {
public:
    static void paint(juce::Graphics& g, juce::Rectangle<float> bounds,
                      const std::array<uint8_t, 8>& vfdHi,
                      const std::array<uint8_t, 8>& vfdLo,
                      bool poweredOn, bool lowerActive = false) {
        // Outer recessed well + authentic crisp white silkscreen frame
        g.setColour(juce::Colour(0xFF0A0B0D));
        g.fillRoundedRectangle(bounds.expanded(1.5f), 3.0f);
        g.setColour(juce::Colour(0xFFE6EAEE));
        g.drawRoundedRectangle(bounds, 2.0f, 1.5f);

        // Authentic solid white top header strip ("IDENTIFIER")
        const float hdrH = 14.0f;
        const auto hdrRect = bounds.withHeight(hdrH).reduced(1.0f, 1.0f);
        g.setColour(juce::Colour(0xFFE8ECEF));
        g.fillRect(hdrRect);
        g.setColour(juce::Colour(0xFF161A1E));
        g.setFont(juce::FontOptions(9.2f, juce::Font::bold));
        g.drawText("IDENTIFIER", hdrRect.toNearestInt(), juce::Justification::centred, false);

        // Deeply inset dark smoked-acrylic LED window (reserves clean bottom bezel strip for VALUE badge)
        const float valStripH = 12.0f;
        const auto glass = juce::Rectangle<float>(
            bounds.getX() + 4.5f, bounds.getY() + hdrH + 2.5f,
            bounds.getWidth() - 9.0f, bounds.getHeight() - hdrH - valStripH - 5.5f);

        g.setColour(juce::Colour(0xFF050405));
        g.fillRoundedRectangle(glass.expanded(1.5f), 2.5f);
        juce::ColourGradient glassGrad(juce::Colour(0xFF1A090A), glass.getX(), glass.getY(),
                                       juce::Colour(0xFF0A0304), glass.getX(), glass.getBottom(), false);
        g.setGradientFill(glassGrad);
        g.fillRoundedRectangle(glass, 2.0f);

        if (poweredOn) {
            juce::ColourGradient glow(juce::Colour(0x1EFF2A1E), glass.getCentreX(), glass.getCentreY(),
                                      juce::Colour(0x00FF2A1E), glass.getX(), glass.getY(), true);
            g.setGradientFill(glow);
            g.fillRoundedRectangle(glass, 2.0f);
        }

        // Authentic diagonal glass specular reflection
        {
            juce::Graphics::ScopedSaveState clipState(g);
            g.reduceClipRegion(glass.toNearestInt());
            juce::Path sheen;
            sheen.startNewSubPath(glass.getX() + glass.getWidth() * 0.54f, glass.getY());
            sheen.lineTo(glass.getRight(), glass.getY());
            sheen.lineTo(glass.getRight() - glass.getWidth() * 0.14f, glass.getBottom());
            sheen.lineTo(glass.getX() + glass.getWidth() * 0.34f, glass.getBottom());
            sheen.closeSubPath();
            juce::ColourGradient sheenGrad(juce::Colour(0x16FFFFFF), glass.getRight(), glass.getY(),
                                           juce::Colour(0x02FFFFFF), glass.getX() + glass.getWidth() * 0.34f, glass.getBottom(), false);
            g.setGradientFill(sheenGrad);
            g.fillPath(sheen);
        }

        // Glowing UPPER / LOWER indicator neatly tucked into top-right above digits (zero digit overlap)
        {
            const auto indRect = juce::Rectangle<float>(glass.getRight() - 48.0f, glass.getY() + 1.8f, 43.0f, 8.8f);
            juce::Path tag;
            tag.startNewSubPath(indRect.getX() + 4.0f, indRect.getY());
            tag.lineTo(indRect.getRight(), indRect.getY());
            tag.lineTo(indRect.getRight(), indRect.getBottom());
            tag.lineTo(indRect.getX(), indRect.getBottom());
            tag.closeSubPath();
            const juce::Colour tagCol = poweredOn
                ? (lowerActive ? juce::Colour(0xFFE88A20) : juce::Colour(0xFFD82B22))
                : juce::Colour(0xFF2B1212);
            g.setColour(tagCol);
            g.fillPath(tag);
            g.setColour(poweredOn ? juce::Colour(0xFFFFF0EC) : juce::Colour(0xFF552525));
            g.setFont(juce::FontOptions(7.6f, juce::Font::bold));
            g.drawText(lowerActive ? "LOWER" : "UPPER", indRect.toNearestInt(), juce::Justification::centred, false);
        }

        // 8-character 16-segment crimson-red LED array with clean vertical margins
        const auto charArea = juce::Rectangle<float>(
            glass.getX() + 14.0f, glass.getY() + 16.5f,
            glass.getWidth() - 28.0f, glass.getHeight() - 21.5f);
        const float cellW = charArea.getWidth() / 8.0f;
        const float cellH = charArea.getHeight();

        for (int pos = 0; pos < 8; ++pos) {
            const int col = 7 - pos;
            const uint8_t hi = poweredOn ? vfdHi[col] : 0;
            const uint8_t lo = poweredOn ? vfdLo[col] : 0;
            const juce::Rectangle<float> cell(charArea.getX() + float(pos) * cellW + cellW * 0.14f,
                                              charArea.getY(),
                                              cellW * 0.72f, cellH);
            drawDigit16(g, cell, hi, lo);
        }

        // Subtle scanline diffuser & recessed inner lip shadow
        g.setColour(juce::Colour(0x0A000000));
        for (float y = glass.getY() + 2.0f; y < glass.getBottom(); y += 3.0f) {
            g.drawHorizontalLine(int(y), glass.getX() + 1.0f, glass.getRight() - 1.0f);
        }
        g.setColour(juce::Colour(0x55000000));
        g.drawHorizontalLine(int(glass.getY()) + 1, glass.getX(), glass.getRight());
        g.setColour(juce::Colour(0xFF3A2426));
        g.drawRoundedRectangle(glass, 2.0f, 0.9f);

        // Authentic Kawai warm yellow angled VALUE badge cleanly seated on bottom bezel below glass
        {
            const auto valRect = juce::Rectangle<float>(bounds.getX() + 5.0f, glass.getBottom() + 2.0f, 64.0f, 10.5f);
            juce::Path badge;
            badge.startNewSubPath(valRect.getX(), valRect.getY());
            badge.lineTo(valRect.getRight() - 6.0f, valRect.getY());
            badge.lineTo(valRect.getRight(), valRect.getBottom());
            badge.lineTo(valRect.getX(), valRect.getBottom());
            badge.closeSubPath();
            g.setColour(juce::Colour(0xFFE5BC34));
            g.fillPath(badge);
            g.setColour(juce::Colour(0xFF1A1812));
            g.setFont(juce::FontOptions(7.8f, juce::Font::bold));
            g.drawText("VALUE", valRect.withTrimmedRight(5.0f).toNearestInt(), juce::Justification::centred, false);

            // Subtle click-hint micro-label at bottom-right of bezel
            g.setColour(juce::Colour(0xFF7B8590));
            g.setFont(juce::FontOptions(7.4f, juce::Font::bold));
            g.drawText("48-PATCH BROWSER", int(bounds.getRight() - 108.0f), int(glass.getBottom() + 1.5f),
                       102, 11, juce::Justification::centredRight, false);
        }
    }

private:
    static void drawSegLine(juce::Graphics& g, juce::Point<float> a, juce::Point<float> b,
                            float thick, bool lit) {
        juce::Path p;
        p.startNewSubPath(a);
        p.lineTo(b);
        if (!lit) {
            g.setColour(juce::Colour(0xFF281113));
            g.strokePath(p, juce::PathStrokeType(thick * 0.78f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            return;
        }
        g.setColour(juce::Colour(0x32FF2216));
        g.strokePath(p, juce::PathStrokeType(thick * 2.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour(juce::Colour(0x90FF301E));
        g.strokePath(p, juce::PathStrokeType(thick * 1.42f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour(juce::Colour(0xFFFFB29E));
        g.strokePath(p, juce::PathStrokeType(thick * 0.62f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    static void drawDigit16(juce::Graphics& g, juce::Rectangle<float> r, uint8_t hi, uint8_t lo) {
        const float slant = r.getWidth() * 0.065f;
        const float xL = r.getX();
        const float xM = r.getCentreX();
        const float xR = r.getRight();
        const float yT = r.getY();
        const float yM = r.getCentreY();
        const float yB = r.getBottom();
        const float pad = std::max(1.4f, r.getWidth() * 0.09f);
        const float t = std::max(1.8f, r.getWidth() * 0.11f);

        const auto pt = [&](float x, float y) -> juce::Point<float> {
            const float ny = (yB - y) / std::max(1.0f, r.getHeight());
            return { x + slant * ny, y };
        };

        for (int pass = 0; pass < 2; ++pass) {
            const bool wantLit = (pass == 1);
            const auto seg = [&](bool bit, juce::Point<float> p1, juce::Point<float> p2) {
                if (bit == wantLit)
                    drawSegLine(g, p1, p2, t, wantLit);
            };

            seg((hi & 0x02) != 0, pt(xL + pad, yT),       pt(xM - pad * 0.5f, yT));
            seg((hi & 0x01) != 0, pt(xM + pad * 0.5f, yT), pt(xR - pad, yT));
            seg((lo & 0x80) != 0, pt(xL + pad, yM),       pt(xM - pad * 0.5f, yM));
            seg((hi & 0x40) != 0, pt(xM + pad * 0.5f, yM), pt(xR - pad, yM));
            seg((lo & 0x04) != 0, pt(xL + pad, yB),       pt(xM - pad * 0.5f, yB));
            seg((lo & 0x01) != 0, pt(xM + pad * 0.5f, yB), pt(xR - pad, yB));

            seg((hi & 0x80) != 0, pt(xL, yT + pad), pt(xL, yM - pad));
            seg((hi & 0x08) != 0, pt(xM, yT + pad), pt(xM, yM - pad));
            seg((hi & 0x10) != 0, pt(xR, yT + pad), pt(xR, yM - pad));
            seg((lo & 0x40) != 0, pt(xL, yM + pad), pt(xL, yB - pad));
            seg((lo & 0x02) != 0, pt(xM, yM + pad), pt(xM, yB - pad));
            seg((lo & 0x20) != 0, pt(xR, yM + pad), pt(xR, yB - pad));

            seg((hi & 0x20) != 0, pt(xL + pad * 1.15f, yT + pad * 1.15f),
                                  pt(xM - pad * 0.85f, yM - pad * 1.15f));
            seg((hi & 0x04) != 0, pt(xR - pad * 1.15f, yT + pad * 1.15f),
                                  pt(xM + pad * 0.85f, yM - pad * 1.15f));
            seg((lo & 0x10) != 0, pt(xM - pad * 0.85f, yM + pad * 1.15f),
                                  pt(xL + pad * 1.15f, yB - pad * 1.15f));
            seg((lo & 0x08) != 0, pt(xM + pad * 0.85f, yM + pad * 1.15f),
                                  pt(xR - pad * 1.15f, yB - pad * 1.15f));
        }
    }
};

} // namespace sx240ui
