/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace suite
{

// Optional, bypassable studio post-FX rack for vintage dry synthesizers.
// Bypassed by default (`enabled = false`) to preserve authentic hardware playback.
// Audio path is strictly zero-allocation after prepare().
class PostFxRack final
{
public:
    struct Params
    {
        bool enabled = false;
        float drive = 0.0f;          // 0..1 analog saturation
        float eqLowDb = 0.0f;        // -12..+12 dB (120 Hz low shelf)
        float eqMidDb = 0.0f;        // -12..+12 dB (peak bell)
        float eqMidHz = 1000.0f;     // 250..4000 Hz
        float eqHighDb = 0.0f;       // -12..+12 dB (6500 Hz high shelf)
        bool chorusOn = false;
        float chorusRateHz = 0.65f;  // 0.1..5.0 Hz
        float chorusDepth = 0.35f;   // 0..1
        float chorusMix = 0.30f;     // 0..1
        bool delayOn = false;
        bool delaySync = true;
        float delayMs = 375.0f;      // 20..1200 ms
        int delayDiv = 3;            // 0=1/16, 1=1/8, 2=1/8D, 3=1/4, 4=1/4D, 5=1/2
        float delayFeedback = 0.35f; // 0..0.88
        float delayDamp = 0.45f;     // 0..1
        float delayMix = 0.25f;      // 0..1
        bool reverbOn = false;
        float reverbSize = 0.62f;    // 0.1..0.95
        float reverbDamp = 0.45f;    // 0..1
        float reverbMix = 0.22f;     // 0..1
        float stereoWidth = 1.0f;    // 0..2 (1 = neutral)
    };

    void prepare(double sampleRate)
    {
        sr_ = std::isfinite(sampleRate) ? std::clamp(sampleRate, 8000.0, 768000.0) : 48000.0;
        const int maxDelay = std::max(4096, static_cast<int>(std::ceil(sr_ * 2.1)));
        delayBufL_.assign(static_cast<size_t>(maxDelay), 0.0f);
        delayBufR_.assign(static_cast<size_t>(maxDelay), 0.0f);
        chorusBufL_.assign(static_cast<size_t>(std::max(1024, static_cast<int>(std::ceil(sr_ * 0.06)))), 0.0f);
        chorusBufR_.assign(chorusBufL_.size(), 0.0f);

        static constexpr int kCombBase[4] = {1116, 1188, 1277, 1356};
        static constexpr int kApBase[2] = {556, 441};
        const double scale = sr_ / 44100.0;
        for (int i = 0; i < 4; ++i) {
            const int lenL = std::max(64, static_cast<int>(std::round(kCombBase[i] * scale)));
            const int lenR = std::max(64, static_cast<int>(std::round((kCombBase[i] + 23) * scale)));
            combL_[static_cast<size_t>(i)].assign(static_cast<size_t>(lenL), 0.0f);
            combR_[static_cast<size_t>(i)].assign(static_cast<size_t>(lenR), 0.0f);
        }
        for (int i = 0; i < 2; ++i) {
            const int lenL = std::max(32, static_cast<int>(std::round(kApBase[i] * scale)));
            const int lenR = std::max(32, static_cast<int>(std::round((kApBase[i] + 17) * scale)));
            apL_[static_cast<size_t>(i)].assign(static_cast<size_t>(lenL), 0.0f);
            apR_[static_cast<size_t>(i)].assign(static_cast<size_t>(lenR), 0.0f);
        }
        cachedLow_ = 999.0f;
        cachedMid_ = 999.0f;
        cachedMidHz_ = -1.0f;
        cachedHigh_ = 999.0f;
        reset();
    }

    void reset() noexcept
    {
        std::fill(delayBufL_.begin(), delayBufL_.end(), 0.0f);
        std::fill(delayBufR_.begin(), delayBufR_.end(), 0.0f);
        std::fill(chorusBufL_.begin(), chorusBufL_.end(), 0.0f);
        std::fill(chorusBufR_.begin(), chorusBufR_.end(), 0.0f);
        for (auto &c : combL_) std::fill(c.begin(), c.end(), 0.0f);
        for (auto &c : combR_) std::fill(c.begin(), c.end(), 0.0f);
        for (auto &a : apL_) std::fill(a.begin(), a.end(), 0.0f);
        for (auto &a : apR_) std::fill(a.begin(), a.end(), 0.0f);
        combPosL_.fill(0);
        combPosR_.fill(0);
        combLpL_.fill(0.0f);
        combLpR_.fill(0.0f);
        apPosL_.fill(0);
        apPosR_.fill(0);
        delayPos_ = 0;
        chorusPos_ = 0;
        chorusPhase_ = 0.0;
        delayLpL_ = 0.0f;
        delayLpR_ = 0.0f;
        for (auto &eq : eqL_) eq.reset();
        for (auto &eq : eqR_) eq.reset();
    }

    void process(float *left, float *right, int numSamples, const Params &p, double bpm) noexcept
    {
        if (!p.enabled || left == nullptr || numSamples <= 0 || delayBufL_.empty())
            return;
        if (right == nullptr)
            right = left;
        const bool stereo = (right != left);

        const float eqLowDb = safeClampF(p.eqLowDb, -12.0f, 12.0f, 0.0f);
        const float eqMidDb = safeClampF(p.eqMidDb, -12.0f, 12.0f, 0.0f);
        const float eqMidHz = safeClampF(p.eqMidHz, 250.0f, 4000.0f, 1000.0f);
        const float eqHighDb = safeClampF(p.eqHighDb, -12.0f, 12.0f, 0.0f);
        const bool eqActive = (std::abs(eqLowDb) > 0.05f || std::abs(eqMidDb) > 0.05f || std::abs(eqHighDb) > 0.05f);
        if (eqActive)
            updateEqCoeffs(eqLowDb, eqMidDb, eqMidHz, eqHighDb);

        const float driveAmt = safeClampF(p.drive, 0.0f, 1.0f, 0.0f);
        const float driveGain = 1.0f + driveAmt * 6.0f;
        const float driveNorm = 1.0f / std::tanh(driveGain);

        const double chorusInc = safeClampD(static_cast<double>(p.chorusRateHz), 0.05, 8.0, 0.65) / sr_;
        const float chorusBaseSamp = static_cast<float>(sr_ * 0.012);
        const float chorusModSamp = static_cast<float>(sr_ * 0.006 * safeClampF(p.chorusDepth, 0.0f, 1.0f, 0.35f));
        const float chorusMix = safeClampF(p.chorusMix, 0.0f, 1.0f, 0.30f);

        const float delayTimeSec = computeDelaySeconds(p, bpm);
        const int maxD = static_cast<int>(delayBufL_.size()) - 2;
        const int delaySamplesL = std::clamp(static_cast<int>(std::round(delayTimeSec * sr_)), 1, maxD);
        const int delaySamplesR = std::clamp(static_cast<int>(std::round(delayTimeSec * sr_ * 0.75)), 1, maxD);
        const float delayFb = safeClampF(p.delayFeedback, 0.0f, 0.88f, 0.35f);
        const float delayDampBase = safeClampF(p.delayDamp, 0.0f, 0.92f, 0.45f);
        const float delayMix = safeClampF(p.delayMix, 0.0f, 1.0f, 0.25f);
        const bool delayActive = p.delayOn && delayMix > 0.001f;
        const float delayDamp = (delayActive && delayDampBase > 0.0f)
                                    ? static_cast<float>(std::pow(static_cast<double>(delayDampBase), 44100.0 / sr_))
                                    : 0.0f;

        const float revFb = 0.70f + 0.25f * safeClampF(p.reverbSize, 0.0f, 1.0f, 0.62f);
        const float revDampBase = safeClampF(p.reverbDamp, 0.0f, 0.92f, 0.45f);
        const float revMix = safeClampF(p.reverbMix, 0.0f, 1.0f, 0.22f);
        const bool revActive = p.reverbOn && revMix > 0.001f;
        const float revDamp = (revActive && revDampBase > 0.0f)
                                  ? static_cast<float>(std::pow(static_cast<double>(revDampBase), 44100.0 / sr_))
                                  : 0.0f;
        const float width = safeClampF(p.stereoWidth, 0.0f, 2.0f, 1.0f);

        for (int i = 0; i < numSamples; ++i) {
            float l = sanitizeSample(left[i]);
            float r = stereo ? sanitizeSample(right[i]) : l;

            // 1. Analog Drive
            if (driveAmt > 0.001f) {
                const float dl = std::tanh(l * driveGain) * driveNorm;
                const float dr = std::tanh(r * driveGain) * driveNorm;
                l += driveAmt * (dl - l);
                r += driveAmt * (dr - r);
            }

            // 2. 3-Band EQ
            if (eqActive) {
                l = eqL_[2].process(eqL_[1].process(eqL_[0].process(l)));
                r = eqR_[2].process(eqR_[1].process(eqR_[0].process(r)));
            }

            // 3. Stereo Chorus / Ensemble
            if (p.chorusOn && chorusMix > 0.001f) {
                const int cSize = static_cast<int>(chorusBufL_.size());
                chorusBufL_[static_cast<size_t>(chorusPos_)] = l;
                chorusBufR_[static_cast<size_t>(chorusPos_)] = r;
                const float lfoL = static_cast<float>(std::sin(chorusPhase_ * 6.283185307179586));
                const float lfoR = static_cast<float>(std::cos(chorusPhase_ * 6.283185307179586));
                const float wetL = readLinear(chorusBufL_, chorusPos_, chorusBaseSamp + chorusModSamp * lfoL);
                const float wetR = readLinear(chorusBufR_, chorusPos_, chorusBaseSamp + chorusModSamp * lfoR);
                l = l * (1.0f - 0.5f * chorusMix) + wetL * chorusMix;
                r = r * (1.0f - 0.5f * chorusMix) + wetR * chorusMix;
                chorusPos_ = (chorusPos_ + 1) % cSize;
                chorusPhase_ += chorusInc;
                if (chorusPhase_ >= 1.0)
                    chorusPhase_ -= 1.0;
            }

            // 4. Tempo-Synced Stereo Delay
            if (delayActive) {
                const int dSize = static_cast<int>(delayBufL_.size());
                const int rPosL = (delayPos_ - delaySamplesL + dSize) % dSize;
                const int rPosR = (delayPos_ - delaySamplesR + dSize) % dSize;
                const float tapL = delayBufL_[static_cast<size_t>(rPosL)];
                const float tapR = delayBufR_[static_cast<size_t>(rPosR)];
                delayLpL_ = tapL * (1.0f - delayDamp) + delayLpL_ * delayDamp;
                delayLpR_ = tapR * (1.0f - delayDamp) + delayLpR_ * delayDamp;
                if (std::abs(delayLpL_) < 1e-20f) delayLpL_ = 0.0f;
                if (std::abs(delayLpR_) < 1e-20f) delayLpR_ = 0.0f;
                delayBufL_[static_cast<size_t>(delayPos_)] = l + delayLpR_ * delayFb;
                delayBufR_[static_cast<size_t>(delayPos_)] = r + delayLpL_ * delayFb;
                delayPos_ = (delayPos_ + 1) % dSize;
                l += tapL * delayMix;
                r += tapR * delayMix;
            }

            // 5. Algorithmic Stereo Reverb
            if (revActive) {
                const float inMono = (l + r) * 0.25f;
                float outL = 0.0f;
                float outR = 0.0f;
                for (int c = 0; c < 4; ++c) {
                    const size_t ci = static_cast<size_t>(c);
                    auto &bL = combL_[ci];
                    auto &bR = combR_[ci];
                    const float yL = bL[static_cast<size_t>(combPosL_[ci])];
                    const float yR = bR[static_cast<size_t>(combPosR_[ci])];
                    combLpL_[ci] = yL * (1.0f - revDamp) + combLpL_[ci] * revDamp;
                    combLpR_[ci] = yR * (1.0f - revDamp) + combLpR_[ci] * revDamp;
                    if (std::abs(combLpL_[ci]) < 1e-20f) combLpL_[ci] = 0.0f;
                    if (std::abs(combLpR_[ci]) < 1e-20f) combLpR_[ci] = 0.0f;
                    bL[static_cast<size_t>(combPosL_[ci])] = inMono + combLpL_[ci] * revFb;
                    bR[static_cast<size_t>(combPosR_[ci])] = inMono + combLpR_[ci] * revFb;
                    combPosL_[ci] = (combPosL_[ci] + 1) % static_cast<int>(bL.size());
                    combPosR_[ci] = (combPosR_[ci] + 1) % static_cast<int>(bR.size());
                    outL += yL;
                    outR += yR;
                }
                for (int a = 0; a < 2; ++a) {
                    const size_t ai = static_cast<size_t>(a);
                    auto &aL = apL_[ai];
                    auto &aR = apR_[ai];
                    const float bufOutL = aL[static_cast<size_t>(apPosL_[ai])];
                    const float bufOutR = aR[static_cast<size_t>(apPosR_[ai])];
                    const float vnL = outL + bufOutL * 0.5f;
                    const float vnR = outR + bufOutR * 0.5f;
                    aL[static_cast<size_t>(apPosL_[ai])] = (std::abs(vnL) < 1e-20f) ? 0.0f : vnL;
                    aR[static_cast<size_t>(apPosR_[ai])] = (std::abs(vnR) < 1e-20f) ? 0.0f : vnR;
                    outL = bufOutL - vnL * 0.5f;
                    outR = bufOutR - vnR * 0.5f;
                    apPosL_[ai] = (apPosL_[ai] + 1) % static_cast<int>(aL.size());
                    apPosR_[ai] = (apPosR_[ai] + 1) % static_cast<int>(aR.size());
                }
                l += outL * revMix;
                r += outR * revMix;
            }

            // 6. M/S Stereo Width
            if (stereo && std::abs(width - 1.0f) > 0.001f) {
                const float mid = 0.5f * (l + r);
                const float side = 0.5f * (l - r) * width;
                l = mid + side;
                r = mid - side;
            }

            left[i] = l;
            if (stereo)
                right[i] = r;
        }
    }

    static std::unique_ptr<juce::XmlElement> toXml(const Params &p)
    {
        auto xml = std::make_unique<juce::XmlElement>("PostFxRack");
        xml->setAttribute("enabled", p.enabled);
        xml->setAttribute("drive", static_cast<double>(p.drive));
        xml->setAttribute("eqLowDb", static_cast<double>(p.eqLowDb));
        xml->setAttribute("eqMidDb", static_cast<double>(p.eqMidDb));
        xml->setAttribute("eqMidHz", static_cast<double>(p.eqMidHz));
        xml->setAttribute("eqHighDb", static_cast<double>(p.eqHighDb));
        xml->setAttribute("chorusOn", p.chorusOn);
        xml->setAttribute("chorusRateHz", static_cast<double>(p.chorusRateHz));
        xml->setAttribute("chorusDepth", static_cast<double>(p.chorusDepth));
        xml->setAttribute("chorusMix", static_cast<double>(p.chorusMix));
        xml->setAttribute("delayOn", p.delayOn);
        xml->setAttribute("delaySync", p.delaySync);
        xml->setAttribute("delayMs", static_cast<double>(p.delayMs));
        xml->setAttribute("delayDiv", p.delayDiv);
        xml->setAttribute("delayFeedback", static_cast<double>(p.delayFeedback));
        xml->setAttribute("delayDamp", static_cast<double>(p.delayDamp));
        xml->setAttribute("delayMix", static_cast<double>(p.delayMix));
        xml->setAttribute("reverbOn", p.reverbOn);
        xml->setAttribute("reverbSize", static_cast<double>(p.reverbSize));
        xml->setAttribute("reverbDamp", static_cast<double>(p.reverbDamp));
        xml->setAttribute("reverbMix", static_cast<double>(p.reverbMix));
        xml->setAttribute("stereoWidth", static_cast<double>(p.stereoWidth));
        return xml;
    }

    static Params fromXml(const juce::XmlElement *xml)
    {
        Params p;
        if (xml == nullptr || !xml->hasTagName("PostFxRack"))
            return p;
        p.enabled = xml->getBoolAttribute("enabled", false);
        p.drive = static_cast<float>(safeClampD(xml->getDoubleAttribute("drive", 0.0), 0.0, 1.0, 0.0));
        p.eqLowDb = static_cast<float>(safeClampD(xml->getDoubleAttribute("eqLowDb", 0.0), -12.0, 12.0, 0.0));
        p.eqMidDb = static_cast<float>(safeClampD(xml->getDoubleAttribute("eqMidDb", 0.0), -12.0, 12.0, 0.0));
        p.eqMidHz = static_cast<float>(safeClampD(xml->getDoubleAttribute("eqMidHz", 1000.0), 250.0, 4000.0, 1000.0));
        p.eqHighDb = static_cast<float>(safeClampD(xml->getDoubleAttribute("eqHighDb", 0.0), -12.0, 12.0, 0.0));
        p.chorusOn = xml->getBoolAttribute("chorusOn", false);
        p.chorusRateHz = static_cast<float>(safeClampD(xml->getDoubleAttribute("chorusRateHz", 0.65), 0.1, 5.0, 0.65));
        p.chorusDepth = static_cast<float>(safeClampD(xml->getDoubleAttribute("chorusDepth", 0.35), 0.0, 1.0, 0.35));
        p.chorusMix = static_cast<float>(safeClampD(xml->getDoubleAttribute("chorusMix", 0.30), 0.0, 1.0, 0.30));
        p.delayOn = xml->getBoolAttribute("delayOn", false);
        p.delaySync = xml->getBoolAttribute("delaySync", true);
        p.delayMs = static_cast<float>(safeClampD(xml->getDoubleAttribute("delayMs", 375.0), 20.0, 1200.0, 375.0));
        p.delayDiv = std::clamp(xml->getIntAttribute("delayDiv", 3), 0, 5);
        p.delayFeedback = static_cast<float>(safeClampD(xml->getDoubleAttribute("delayFeedback", 0.35), 0.0, 0.88, 0.35));
        p.delayDamp = static_cast<float>(safeClampD(xml->getDoubleAttribute("delayDamp", 0.45), 0.0, 1.0, 0.45));
        p.delayMix = static_cast<float>(safeClampD(xml->getDoubleAttribute("delayMix", 0.25), 0.0, 1.0, 0.25));
        p.reverbOn = xml->getBoolAttribute("reverbOn", false);
        p.reverbSize = static_cast<float>(safeClampD(xml->getDoubleAttribute("reverbSize", 0.62), 0.1, 0.95, 0.62));
        p.reverbDamp = static_cast<float>(safeClampD(xml->getDoubleAttribute("reverbDamp", 0.45), 0.0, 1.0, 0.45));
        p.reverbMix = static_cast<float>(safeClampD(xml->getDoubleAttribute("reverbMix", 0.22), 0.0, 1.0, 0.22));
        p.stereoWidth = static_cast<float>(safeClampD(xml->getDoubleAttribute("stereoWidth", 1.0), 0.0, 2.0, 1.0));
        return p;
    }

private:
    struct Biquad
    {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
        float z1 = 0.0f, z2 = 0.0f;

        void reset() noexcept { z1 = z2 = 0.0f; }

        float process(float x) noexcept
        {
            const float y = b0 * x + z1;
            const float nz1 = b1 * x - a1 * y + z2;
            const float nz2 = b2 * x - a2 * y;
            z1 = (std::abs(nz1) < 1e-20f) ? 0.0f : nz1;
            z2 = (std::abs(nz2) < 1e-20f) ? 0.0f : nz2;
            return y;
        }

        void setLowShelf(double sr, double freqHz, double gainDb) noexcept
        {
            const double A = std::pow(10.0, gainDb / 40.0);
            const double w0 = 6.283185307179586 * std::clamp(freqHz, 20.0, sr * 0.45) / sr;
            const double cw = std::cos(w0);
            const double alpha = std::sin(w0) * 0.7071067811865476;
            const double twoSqrtA = 2.0 * std::sqrt(A) * alpha;
            const double a0 = (A + 1.0) + (A - 1.0) * cw + twoSqrtA;
            b0 = static_cast<float>((A * ((A + 1.0) - (A - 1.0) * cw + twoSqrtA)) / a0);
            b1 = static_cast<float>((2.0 * A * ((A - 1.0) - (A + 1.0) * cw)) / a0);
            b2 = static_cast<float>((A * ((A + 1.0) - (A - 1.0) * cw - twoSqrtA)) / a0);
            a1 = static_cast<float>((-2.0 * ((A - 1.0) + (A + 1.0) * cw)) / a0);
            a2 = static_cast<float>(((A + 1.0) + (A - 1.0) * cw - twoSqrtA) / a0);
        }

        void setHighShelf(double sr, double freqHz, double gainDb) noexcept
        {
            const double A = std::pow(10.0, gainDb / 40.0);
            const double w0 = 6.283185307179586 * std::clamp(freqHz, 20.0, sr * 0.45) / sr;
            const double cw = std::cos(w0);
            const double alpha = std::sin(w0) * 0.7071067811865476;
            const double twoSqrtA = 2.0 * std::sqrt(A) * alpha;
            const double a0 = (A + 1.0) - (A - 1.0) * cw + twoSqrtA;
            b0 = static_cast<float>((A * ((A + 1.0) + (A - 1.0) * cw + twoSqrtA)) / a0);
            b1 = static_cast<float>((-2.0 * A * ((A - 1.0) + (A + 1.0) * cw)) / a0);
            b2 = static_cast<float>((A * ((A + 1.0) + (A - 1.0) * cw - twoSqrtA)) / a0);
            a1 = static_cast<float>((2.0 * ((A - 1.0) - (A + 1.0) * cw)) / a0);
            a2 = static_cast<float>(((A + 1.0) - (A - 1.0) * cw - twoSqrtA) / a0);
        }

        void setPeak(double sr, double freqHz, double gainDb, double q) noexcept
        {
            const double A = std::pow(10.0, gainDb / 40.0);
            const double w0 = 6.283185307179586 * std::clamp(freqHz, 20.0, sr * 0.45) / sr;
            const double cw = std::cos(w0);
            const double alpha = std::sin(w0) / (2.0 * std::max(0.2, q));
            const double a0 = 1.0 + alpha / A;
            b0 = static_cast<float>((1.0 + alpha * A) / a0);
            b1 = static_cast<float>((-2.0 * cw) / a0);
            b2 = static_cast<float>((1.0 - alpha * A) / a0);
            a1 = static_cast<float>((-2.0 * cw) / a0);
            a2 = static_cast<float>((1.0 - alpha / A) / a0);
        }
    };

    static float readLinear(const std::vector<float> &buf, int writePos, float delaySamp) noexcept
    {
        const int sz = static_cast<int>(buf.size());
        float pos = static_cast<float>(writePos) - delaySamp;
        while (pos < 0.0f) pos += static_cast<float>(sz);
        const int pi = static_cast<int>(pos);
        const int i0 = pi % sz;
        const int i1 = (i0 + 1 < sz) ? (i0 + 1) : 0;
        const float frac = pos - static_cast<float>(pi);
        return buf[static_cast<size_t>(i0)] + frac * (buf[static_cast<size_t>(i1)] - buf[static_cast<size_t>(i0)]);
    }

    static float sanitizeSample(float x) noexcept
    {
        return std::isfinite(x) ? std::clamp(x, -1.0e6f, 1.0e6f) : 0.0f;
    }

    static float safeClampF(float v, float lo, float hi, float def) noexcept
    {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
    }

    static double safeClampD(double v, double lo, double hi, double def) noexcept
    {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
    }

    static float computeDelaySeconds(const Params &p, double bpm) noexcept
    {
        if (!p.delaySync)
            return safeClampF(p.delayMs, 20.0f, 1500.0f, 375.0f) * 0.001f;
        static constexpr double kBeats[6] = {0.25, 0.5, 0.75, 1.0, 1.5, 2.0};
        const double beatSec = 60.0 / safeClampD(bpm, 30.0, 300.0, 120.0);
        return static_cast<float>(std::clamp(beatSec * kBeats[std::clamp(p.delayDiv, 0, 5)], 0.02, 1.9));
    }

    void updateEqCoeffs(float eqLowDb, float eqMidDb, float eqMidHz, float eqHighDb) noexcept
    {
        if (std::abs(eqLowDb - cachedLow_) > 0.01f) {
            cachedLow_ = eqLowDb;
            eqL_[0].setLowShelf(sr_, 120.0, cachedLow_);
            eqR_[0].setLowShelf(sr_, 120.0, cachedLow_);
        }
        if (std::abs(eqMidDb - cachedMid_) > 0.01f || std::abs(eqMidHz - cachedMidHz_) > 1.0f) {
            cachedMid_ = eqMidDb;
            cachedMidHz_ = eqMidHz;
            eqL_[1].setPeak(sr_, cachedMidHz_, cachedMid_, 1.0);
            eqR_[1].setPeak(sr_, cachedMidHz_, cachedMid_, 1.0);
        }
        if (std::abs(eqHighDb - cachedHigh_) > 0.01f) {
            cachedHigh_ = eqHighDb;
            eqL_[2].setHighShelf(sr_, 6500.0, cachedHigh_);
            eqR_[2].setHighShelf(sr_, 6500.0, cachedHigh_);
        }
    }

    double sr_ = 48000.0;
    std::vector<float> delayBufL_, delayBufR_;
    std::vector<float> chorusBufL_, chorusBufR_;
    std::array<std::vector<float>, 4> combL_, combR_;
    std::array<std::vector<float>, 2> apL_, apR_;
    std::array<int, 4> combPosL_{}, combPosR_{};
    std::array<float, 4> combLpL_{}, combLpR_{};
    std::array<int, 2> apPosL_{}, apPosR_{};
    std::array<Biquad, 3> eqL_{}, eqR_{};
    int delayPos_ = 0;
    int chorusPos_ = 0;
    double chorusPhase_ = 0.0;
    float delayLpL_ = 0.0f;
    float delayLpR_ = 0.0f;
    float cachedLow_ = 999.0f;
    float cachedMid_ = 999.0f;
    float cachedMidHz_ = -1.0f;
    float cachedHigh_ = 999.0f;
};

} // namespace suite
