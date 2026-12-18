#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <cmath>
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
                      bool poweredOn, bool lowerActive = false, bool emissiveOnly = false) {
        const float hdrH = 14.0f;
        const float valStripH = 12.0f;
        const auto glass = juce::Rectangle<float>(
            bounds.getX() + 4.5f, bounds.getY() + hdrH + 2.5f,
            bounds.getWidth() - 9.0f, bounds.getHeight() - hdrH - valStripH - 5.5f);

        if (!emissiveOnly) {
            g.setColour(juce::Colour(0xFF070809));
            g.fillRect(bounds.expanded(1.2f));
            g.setColour(juce::Colour(0xFFE4E0D6));
            g.drawRect(bounds, 1.35f);

            const auto hdrRect = bounds.withHeight(hdrH).reduced(1.2f, 1.2f);
            g.setColour(juce::Colour(0xFFE7E3D8));
            g.fillRect(hdrRect);
            g.setColour(juce::Colour(0xFF16181C));
            g.setFont(juce::FontOptions(8.6f, juce::Font::bold));
            g.drawText("IDENTIFIER", hdrRect.toNearestInt(), juce::Justification::centred, false);

            g.setColour(juce::Colour(0xFF050304));
            g.fillRect(glass.expanded(1.2f));
            juce::ColourGradient glassGrad(juce::Colour(0xFF1C0A0C), glass.getX(), glass.getY(),
                                           juce::Colour(0xFF070203), glass.getX(), glass.getBottom(), false);
            g.setGradientFill(glassGrad);
            g.fillRect(glass);
        }

        if (!emissiveOnly) {
            juce::Graphics::ScopedSaveState clipState(g);
            g.reduceClipRegion(glass.toNearestInt());
            juce::Path sheen;
            sheen.startNewSubPath(glass.getX() + glass.getWidth() * 0.58f, glass.getY());
            sheen.lineTo(glass.getRight(), glass.getY());
            sheen.lineTo(glass.getRight() - glass.getWidth() * 0.18f, glass.getBottom());
            sheen.lineTo(glass.getX() + glass.getWidth() * 0.40f, glass.getBottom());
            sheen.closeSubPath();
            g.setColour(juce::Colour(0x14FFFFFF));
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
            if (emissiveOnly) {
                if (poweredOn) {
                    g.setColour(lowerActive ? juce::Colour(0xFFFF9A28) : juce::Colour(0xFFFF2A1C));
                    g.fillRect(indRect);
                }
            } else {
                const juce::Colour tagCol = poweredOn
                    ? (lowerActive ? juce::Colour(0xFFE88A20) : juce::Colour(0xFFD82B22))
                    : juce::Colour(0xFF2B1212);
                g.setColour(tagCol);
                g.fillPath(tag);
                g.setColour(poweredOn ? juce::Colour(0xFFFFF0EC) : juce::Colour(0xFF552525));
                g.setFont(juce::FontOptions(7.2f, juce::Font::bold));
                g.drawText(lowerActive ? "LOWER" : "UPPER", indRect.toNearestInt(), juce::Justification::centred, false);
            }
        }

        // 8 characters, kept near the real VFD aspect (about 1 : 1.5) and centered
        // in the glass. Stretching them to the full window turns the segments into
        // hairlines and the patch name stops reading.
        const float cellW = (glass.getWidth() - 8.0f) / 8.0f;
        const float glyphW = cellW * 0.86f;
        const float glyphH = std::min(glass.getHeight() - 16.0f, glyphW * 1.52f);
        const float rowY = glass.getY() + (glass.getHeight() - glyphH) * 0.58f;
        const float rowX = glass.getX() + 4.0f;

        for (int pos = 0; pos < 8; ++pos) {
            const int col = 7 - pos;
            const uint8_t hi = poweredOn ? vfdHi[col] : 0;
            const uint8_t lo = poweredOn ? vfdLo[col] : 0;
            const juce::Rectangle<float> cell(rowX + float(pos) * cellW + (cellW - glyphW) * 0.5f,
                                              rowY, glyphW, glyphH);
            drawDigit16(g, cell, hi, lo, emissiveOnly);
        }

        if (emissiveOnly) return;

        g.setColour(juce::Colour(0x08000000));
        for (float y = glass.getY() + 2.0f; y < glass.getBottom(); y += 3.0f)
            g.drawHorizontalLine(int(y), glass.getX() + 1.0f, glass.getRight() - 1.0f);
        g.setColour(juce::Colour(0x66000000));
        g.drawHorizontalLine(int(glass.getY()) + 1, glass.getX(), glass.getRight());
        g.setColour(juce::Colour(0xFF3A2426));
        g.drawRect(glass, 0.8f);

        const auto valRect = juce::Rectangle<float>(bounds.getX() + 5.0f, glass.getBottom() + 2.0f, 58.0f, 10.0f);
        juce::Path badge;
        badge.startNewSubPath(valRect.getX(), valRect.getY());
        badge.lineTo(valRect.getRight() - 6.0f, valRect.getY());
        badge.lineTo(valRect.getRight(), valRect.getBottom());
        badge.lineTo(valRect.getX(), valRect.getBottom());
        badge.closeSubPath();
        g.setColour(juce::Colour(0xFFE2B43A));
        g.fillPath(badge);
        g.setColour(juce::Colour(0xFF1A1812));
        g.setFont(juce::FontOptions(7.4f, juce::Font::bold));
        g.drawText("VALUE", valRect.withTrimmedRight(5.0f).toNearestInt(), juce::Justification::centred, false);
    }

private:
    static void fillSegment(juce::Graphics& g, juce::Point<float> a, juce::Point<float> b, float thick) {
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 0.4f) return;
        const float px = -dy / len * thick * 0.5f;
        const float py = dx / len * thick * 0.5f;
        const float ex = dx / len * thick * 0.42f;
        const float ey = dy / len * thick * 0.42f;
        juce::Path path;
        path.startNewSubPath(a.x + px, a.y + py);
        path.lineTo(a.x - ex, a.y - ey);
        path.lineTo(a.x - px, a.y - py);
        path.lineTo(b.x - px, b.y - py);
        path.lineTo(b.x + ex, b.y + ey);
        path.lineTo(b.x + px, b.y + py);
        path.closeSubPath();
        g.fillPath(path);
    }

    static void drawSegLine(juce::Graphics& g, juce::Point<float> a, juce::Point<float> b,
                            float thick, bool lit, bool emissive) {
        if (emissive && !lit) return;
        if (!lit) {
            g.setColour(juce::Colour(0xFF16090B));
            fillSegment(g, a, b, thick * 0.62f);
            return;
        }
        if (emissive) {
            g.setColour(juce::Colour(0xFFFF2C18));
            fillSegment(g, a, b, thick);
            g.setColour(juce::Colour(0xFFFFF0E8));
            fillSegment(g, a, b, thick * 0.28f);
            return;
        }
        g.setColour(juce::Colour(0xFFE02418));
        fillSegment(g, a, b, thick);
        g.setColour(juce::Colour(0xFFFFCDBF));
        fillSegment(g, a, b, thick * 0.34f);
    }

    static void drawDigit16(juce::Graphics& g, juce::Rectangle<float> r, uint8_t hi, uint8_t lo, bool emissive) {
        const float slant = r.getHeight() * 0.07f;
        const float xL = r.getX();
        const float xM = r.getCentreX();
        const float xR = r.getRight();
        const float yT = r.getY();
        const float yM = r.getCentreY();
        const float yB = r.getBottom();
        const float t = std::clamp(r.getWidth() * 0.172f, 2.5f, 5.4f);
        const float pad = t * 0.62f;

        const auto pt = [&](float x, float y) -> juce::Point<float> {
            const float ny = (yB - y) / std::max(1.0f, r.getHeight());
            return { x + slant * ny, y };
        };

        for (int pass = 0; pass < 2; ++pass) {
            const bool wantLit = (pass == 1);
            const auto seg = [&](bool bit, juce::Point<float> p1, juce::Point<float> p2) {
                if (bit == wantLit)
                    drawSegLine(g, p1, p2, t, wantLit, emissive);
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
